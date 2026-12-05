#include "Musical.hpp"
#include "xfade/features/fft.hpp"
#include <algorithm>
#include <numbers>
#include <sstream>

namespace lsf {
namespace {
constexpr double pi=std::numbers::pi;
uint32_t randomNext(uint32_t& r){r^=r<<13;r^=r>>17;r^=r<<5;return r;}
using Input=std::array<float,melodyInputs>;
Input context(const std::array<uint8_t,32>& history,uint64_t position) noexcept {
    Input x{};
    constexpr std::array<size_t,3> delays{1,4,16};
    for(size_t i=0;i<3;++i)x[i*melodyTokens+history[(position+32-delays[i])%32]]=1;
    double phase=2*pi*(position%16)/16,bar=2*pi*((position/16)%4)/4;
    x[3*melodyTokens]=std::sin(phase);x[3*melodyTokens+1]=std::cos(phase);
    x[3*melodyTokens+2]=std::sin(bar);x[3*melodyTokens+3]=std::cos(bar);return x;
}
std::array<double,melodyTokens> probabilities(const std::array<float,melodyTokens>& logits) {
    std::array<double,melodyTokens> p{};double maximum=*std::max_element(logits.begin(),logits.end()),sum=0;
    for(size_t i=0;i<melodyTokens;++i){p[i]=std::exp(std::clamp(double(logits[i])-maximum,-50.,0.));sum+=p[i];}
    for(auto& value:p)value/=sum;return p;
}
struct Example {Input input;size_t token;};
double entropy(const DenseNetwork<melodyInputs,melodyTokens>& net,const std::vector<Example>& examples) {
    double sum=0;for(const auto& e:examples){auto p=probabilities(net.infer(e.input));sum-=std::log(std::max(1e-12,p[e.token]));}return sum/std::max<size_t>(1,examples.size());
}
void learn(MusicalModel& model,const std::vector<Example>& examples) {
    auto& net=model.network;uint32_t random=0x54ad312;
    constexpr size_t b1=melodyInputs*neuralHidden,w2=b1+neuralHidden,b2=w2+melodyTokens*neuralHidden;
    for(auto& weight:net.weights)weight=float((double(randomNext(random))/UINT32_MAX*2-1)*.09);
    for(size_t i=b1;i<w2;++i)net.weights[i]=0;
    for(size_t i=b2;i<net.weights.size();++i)net.weights[i]=0;
    model.initialNetwork=net;model.initialCrossEntropy=entropy(net,examples);
    std::vector<float> first(net.parameters),second(net.parameters),gradient(net.parameters);
    size_t update=0;
    for(size_t epoch=0;epoch<180;++epoch)for(size_t start=0;start<examples.size();start+=16) {
        std::fill(gradient.begin(),gradient.end(),0);size_t count=std::min<size_t>(16,examples.size()-start);
        for(size_t n=start;n<start+count;++n) {
            const auto& e=examples[n];std::array<float,neuralHidden> hidden{},delta{};
            for(size_t j=0;j<neuralHidden;++j){float value=net.weights[b1+j];for(size_t i=0;i<melodyInputs;++i)value+=net.weights[j*melodyInputs+i]*e.input[i];hidden[j]=std::tanh(value);}
            auto p=probabilities(net.infer(e.input));
            for(size_t o=0;o<melodyTokens;++o){float error=float((p[o]-(o==e.token?1:0))/count);gradient[b2+o]+=error;for(size_t j=0;j<neuralHidden;++j){gradient[w2+o*neuralHidden+j]+=error*hidden[j];delta[j]+=error*net.weights[w2+o*neuralHidden+j];}}
            for(size_t j=0;j<neuralHidden;++j){float d=delta[j]*(1-hidden[j]*hidden[j]);gradient[b1+j]+=d;for(size_t i=0;i<melodyInputs;++i)gradient[j*melodyInputs+i]+=d*e.input[i];}
        }
        ++update;double c1=1-std::pow(.9,double(update)),c2=1-std::pow(.999,double(update));
        for(size_t i=0;i<net.weights.size();++i){float g=std::clamp(gradient[i],-1.f,1.f);first[i]=.9f*first[i]+.1f*g;second[i]=.999f*second[i]+.001f*g*g;net.weights[i]-=float(.004*(first[i]/c1)/(std::sqrt(second[i]/c2)+1e-8));}
    }
    model.trainedCrossEntropy=entropy(net,examples);
}
}
std::shared_ptr<const MusicalModel> trainMusical(const Track& track,const NeuralModel& neural,double bpm) {
    auto model=std::make_shared<MusicalModel>();model->bpm=std::clamp(bpm,60.,180.);model->stepFrames=uint64_t(rate*60/model->bpm/4);
    const uint64_t phraseEnd=track.lastAudibleFrame?track.lastAudibleFrame:track.frames();
    const uint64_t barFrames=16*model->stepFrames;
    // Preserve closing rests and prime the next bar, rather than cutting off one grid step early.
    model->sourceEnd=std::min<uint64_t>(track.frames(),((phraseEnd+barFrames-1)/barFrames)*barFrames);
    const uint64_t endStep=(model->sourceEnd+model->stepFrames-1)/model->stepFrames;
    const uint64_t beginStep=0;model->sourceBegin=0;
    xfade::features::RealFft fft;constexpr size_t N=8192;fft.prepare(N);
    std::array<float,N> samples{};std::array<float,N/2+1> power{};
    int previousPitch=-1;double previousRms=0;
    size_t voiced=0;
    for(uint64_t step=beginStep;step<endStep;++step) {
        const uint64_t centre=step*model->stepFrames+model->stepFrames/2;
        double energy=0;
        size_t measured=0;
        for(size_t n=0;n<N;++n){int64_t f=int64_t(centre)+int64_t(n)-N/2;double s=f>=0&&size_t(f)<track.frames()?(track.audio[2*f]+track.audio[2*f+1])*.5:0;
            if(std::abs(int64_t(n)-int64_t(N/2))<int64_t(model->stepFrames/2)){energy+=s*s;++measured;}
            samples[n]=float(s*(.5-.5*std::cos(2*pi*n/N)));}
        const double rms=std::sqrt(energy/std::max<size_t>(1,measured));fft.power_spectrum(samples.data(),power.data());
        // Estimate the strongest pitched component; on a full mix this may follow bass.
        size_t peak=12;float strongest=0;
        for(size_t k=12;k<256;++k)if(power[k]>strongest){peak=k;strongest=power[k];}
        double total=0;for(size_t k=8;k<350;++k)total+=power[k];
        double confidence=total>1e-12?(power[peak-1]+power[peak]+power[peak+1])/total:0;
        const double left=std::log(power[peak-1]+1e-20),mid=std::log(power[peak]+1e-20),right=std::log(power[peak+1]+1e-20);
        const double shift=std::clamp(.5*(left-right)/(left-2*mid+right+1e-15),-.5,.5);
        int midi=std::clamp(int(std::lround(69+12*std::log2((peak+shift)*rate/N/440.))),int(melodyFirstNote),int(melodyFirstNote+melodyNotes-1));
        MelodyStep note;note.sourceFrame=std::min<uint64_t>(centre,track.frames()-1);note.velocity=float(std::clamp(rms*5,.35,1.));note.confidence=float(confidence);
        if(rms<.003||confidence<.15){note.token=melodyRest;previousPitch=-1;}
        else {
            ++voiced;note.midi=midi;size_t pitch=size_t(midi)-melodyFirstNote;model->pitchHistogram[pitch]+=float(rms);
            const bool attack=midi!=previousPitch||rms>previousRms*1.35||step%16==0;
            note.token=uint8_t(attack?pitch:melodyHold);if(attack)++model->extractedAttacks;
            previousPitch=midi;model->pitchCodes[pitch]=neural.encode(neural.basis.project(featuresAt(track,centre/rate)));model->pitchAvailable[pitch]=true;
        }
        previousRms=rms;model->steps.push_back(note);
    }
    for(bool pitch:model->pitchAvailable)if(pitch)++model->uniquePitches;
    model->voicedFraction=double(voiced)/std::max<size_t>(1,model->steps.size());
    if(model->steps.size()<16||model->uniquePitches<2||model->extractedAttacks<3)return model;
    std::vector<Example> examples;std::array<uint8_t,32> history{};history.fill(melodyRest);
    // Two training passes prime lookback context; loss is measured on source data only.
    const size_t stride=std::max<size_t>(1,(model->steps.size()+511)/512);
    for(size_t i=0;i<model->steps.size()*3;++i){const size_t source=i%model->steps.size();auto token=model->steps[source].token;
        if(source%stride==0||source+32>=model->steps.size())examples.push_back({context(history,i),token});
        history[i%32]=token;}
    learn(*model,examples);model->ready=std::isfinite(model->trainedCrossEntropy);return model;
}
void MelodyComposer::prime(const MusicalModel& model,uint64_t sourcePosition) noexcept {
    history.fill(melodyRest);random=0x91ad34;lastPitch=-1;
    const uint64_t position=sourcePosition>model.sourceBegin?std::min<uint64_t>(model.steps.size(),(sourcePosition-model.sourceBegin)/model.stepFrames):model.steps.size();
    cursor=position;
    const uint64_t start=position>32?position-32:0;
    for(uint64_t i=start;i<position;++i){auto token=model.steps[i].token;history[i%32]=token;if(token<melodyNotes)lastPitch=int(melodyFirstNote+token);}
    if(position&&model.steps[position-1].midi>=0)lastPitch=model.steps[position-1].midi;
}
MusicalEvent MelodyComposer::next(const MusicalModel& model,const NeuralModel& neural,const Latent& target,bool pca) noexcept {
    MusicalEvent event;event.step=cursor;
    if(!model.ready)return event;
    const auto logits=model.network.infer(context(history,cursor));auto probability=probabilities(logits);
    // PCA contributes a small expression bias, never an overriding nearest-frame attractor.
    const auto wanted=neural.encode(target);
    std::array<double,melodyTokens> score{};
    for(size_t token=0;token<melodyTokens;++token) {
        score[token]=std::log(std::max(1e-12,probability[token]));
        if(token<melodyNotes&&!model.pitchAvailable[token])score[token]-=20;
        if(token<melodyNotes&&pca){double distance=0;for(size_t k=0;k<neural.basis.retained;++k)distance+=std::pow(model.pitchCodes[token][k]-wanted[k],2);score[token]-=.02*std::min(20.,distance);}
    }
    // Sample only plausible neural predictions; occasional alternative notes create variation.
    std::array<size_t,melodyTokens> order{};for(size_t i=0;i<melodyTokens;++i)order[i]=i;
    std::partial_sort(order.begin(),order.begin()+3,order.end(),[&](size_t a,size_t b){return score[a]>score[b];});
    const double chance=double(randomNext(random))/UINT32_MAX;
    size_t chosen=order[0];
    if(cursor%16>=12&&chance>.85&&score[order[1]]>score[order[0]]-2.5)chosen=order[1];
    if(chosen==melodyHold&&lastPitch<0)for(size_t i:order)if(i<melodyNotes&&model.pitchAvailable[i]){chosen=i;break;}
    history[cursor%32]=uint8_t(chosen);++cursor;
    event.neuralProbability=float(probability[chosen]);event.rest=chosen==melodyRest;
    event.attack=chosen<melodyNotes;
    if(event.attack)lastPitch=int(melodyFirstNote+chosen);
    event.midi=lastPitch;
    if(lastPitch>=int(melodyFirstNote)&&lastPitch<int(melodyFirstNote+melodyNotes))event.timbreCode=model.pitchCodes[size_t(lastPitch)-melodyFirstNote];
    if(pca)for(size_t k=0;k<neural.basis.retained;++k)event.timbreCode[k]+=float(.15*std::clamp(double(wanted[k]-event.timbreCode[k]),-1.,1.));
    // A short bar-level dynamic shape articulates the learned line; it does not choose notes.
    event.velocity=cursor%4==1?.85f:.67f;
    const size_t sourceIndex=(cursor-1)%model.steps.size();event.sourceFrame=model.steps[sourceIndex].sourceFrame;
    return event;
}
MusicalParameters musicalParameters(const NeuralModel& neural,const MusicalEvent& event,uint64_t generation,double bpm) noexcept {
    (void)bpm;MusicalParameters p;p.generation=generation;p.step=event.step;p.midi=event.midi;p.attack=event.attack;p.rest=event.rest;p.velocity=event.velocity;
    auto spectrum=neural.amplitudes(event.timbreCode);auto frequencies=neuralFrequencies();
    const double frequency=440*std::pow(2.,(event.midi-69)/12.);
    double total=0;
    for(size_t h=0;h<16;++h) {
        const double hz=frequency*(h+1);double amplitude=0;
        for(size_t bin=0;bin<neuralBands;++bin){double octaveDistance=std::abs(std::log2(std::max(1.,hz)/frequencies[bin]));amplitude+=spectrum[bin]*std::exp(-12*octaveDistance);}
        p.harmonics[h]=float(amplitude/(1+.25*h));total+=p.harmonics[h];
    }
    if(total>1e-8)for(auto& h:p.harmonics)h=float(h/total*.34);
    return p;
}
void MusicalSynth::set(const MusicalParameters& p) noexcept {
    if(p.rest){for(auto& voice:voices)voice.release=true;return;}
    if(!p.attack)return;
    for(auto& voice:voices)voice.release=true;
    Voice* selected=&voices[0];for(auto& voice:voices)if(!voice.active||voice.envelope<selected->envelope)selected=&voice;
    *selected={};selected->active=true;selected->velocity=p.velocity;
    const double f=440*std::pow(2.,(p.midi-69)/12.);
    for(size_t h=0;h<16;++h) {
        selected->cosine[h]=1;selected->gain[h]=f*(h+1)<20000?p.harmonics[h]:0;
        selected->stepSin[h]=std::sin(2*pi*f*(h+1)/rate);selected->stepCos[h]=std::cos(2*pi*f*(h+1)/rate);
    }
}
float MusicalSynth::next() noexcept {
    double output=0;
    for(auto& voice:voices)if(voice.active) {
        const double attack=std::min(1.,double(voice.age)/240);
        const double decay=.45+.55*std::exp(-double(voice.age)/(.16*rate));
        voice.envelope=voice.release?voice.envelope*.9975:attack*decay;
        if(voice.release&&voice.envelope<1e-6){voice.active=false;continue;}
        double sample=0;
        for(size_t h=0;h<16;++h){sample+=voice.gain[h]*voice.sine[h];double next=voice.sine[h]*voice.stepCos[h]+voice.cosine[h]*voice.stepSin[h];voice.cosine[h]=voice.cosine[h]*voice.stepCos[h]-voice.sine[h]*voice.stepSin[h];voice.sine[h]=next;}
        output+=sample*voice.envelope*voice.velocity;++voice.age;
    }
    return float(std::clamp(output,-.9,.9));
}
std::string musicalReport(const MusicalModel& m) {
    std::ostringstream out;out<<"{\"ready\":"<<(m.ready?"true":"false")<<",\"source_bpm\":"<<m.bpm<<",\"source_steps\":"<<m.steps.size()<<",\"extracted_attacks\":"<<m.extractedAttacks<<",\"unique_pitches\":"<<m.uniquePitches<<",\"voiced_fraction\":"<<m.voicedFraction<<",\"source_cross_entropy_initial\":"<<m.initialCrossEntropy<<",\"source_cross_entropy_trained\":"<<m.trainedCrossEntropy<<",\"weights\":[";
    for(size_t i=0;i<m.network.weights.size();++i){if(i)out<<',';out<<m.network.weights[i];}out<<"]}";return out.str();
}
} // namespace lsf
