#include "Material.hpp"
#include <algorithm>
#include <numbers>
#include <sstream>
#include <stdexcept>

namespace lsf {
namespace {
constexpr double pi=std::numbers::pi;
double db(double value){return 10*std::log10(std::max(value,1e-12));}
uint32_t randomNext(uint32_t& r){r^=r<<13;r^=r>>17;r^=r<<5;return r;}
struct Example {MaterialCode current,older,target;};
double loss(const TransitionNetwork& net,const std::vector<Example>& data){double total=0;for(const auto& e:data){auto y=net.infer(e.current,e.older);for(size_t k=0;k<components;++k)total+=std::pow(y[k]-e.target[k],2);}return total/std::max<size_t>(1,data.size()*components);}
void learn(MaterialModel& model,const std::vector<Example>& all) {
    std::vector<Example> training,validation;
    for(size_t i=0;i<all.size();++i)(i%5?training:validation).push_back(all[i]);
    if(training.size()<4||validation.empty())return;
    auto& net=model.network;constexpr size_t I=TransitionNetwork::inputs,b1=I*materialHidden,w2=b1+materialHidden,b2=w2+components*materialHidden;
    uint32_t rng=0x56daff1;
    for(auto& w:net.weights)w=float((double(randomNext(rng))/UINT32_MAX*2-1)*.1);
    std::fill(net.weights.begin()+b1,net.weights.begin()+w2,0);std::fill(net.weights.begin()+b2,net.weights.end(),0);
    model.initialNetwork=net;model.initialLoss=loss(net,validation);
    MaterialCode mean{};for(const auto& e:training)for(size_t k=0;k<components;++k)mean[k]+=e.target[k]/training.size();
    for(const auto& e:validation)for(size_t k=0;k<components;++k)model.meanBaselineLoss+=std::pow(e.target[k]-mean[k],2)/(validation.size()*components);
    std::vector<float> first(net.count),second(net.count),gradient(net.count);
    size_t update=0;
    for(size_t epoch=0;epoch<140;++epoch) {
        for(size_t j=training.size()-1;j>0;--j)std::swap(training[j],training[randomNext(rng)%(j+1)]);
        for(size_t start=0;start<training.size();start+=16) {
            std::fill(gradient.begin(),gradient.end(),0);size_t count=std::min<size_t>(16,training.size()-start);
            for(size_t n=start;n<start+count;++n) {
                const auto& e=training[n];std::array<float,I> x{};std::copy(e.current.begin(),e.current.end(),x.begin());std::copy(e.older.begin(),e.older.end(),x.begin()+components);
                std::array<float,materialHidden> h{},dh{};
                for(size_t j=0;j<materialHidden;++j){float sum=net.weights[b1+j];for(size_t i=0;i<I;++i)sum+=net.weights[j*I+i]*x[i];h[j]=std::tanh(sum);}
                for(size_t k=0;k<components;++k){float sum=net.weights[b2+k];for(size_t j=0;j<materialHidden;++j)sum+=net.weights[w2+k*materialHidden+j]*h[j];float error=2*(sum-e.target[k])/float(count*components);gradient[b2+k]+=error;for(size_t j=0;j<materialHidden;++j){gradient[w2+k*materialHidden+j]+=error*h[j];dh[j]+=error*net.weights[w2+k*materialHidden+j];}}
                for(size_t j=0;j<materialHidden;++j){float error=dh[j]*(1-h[j]*h[j]);gradient[b1+j]+=error;for(size_t i=0;i<I;++i)gradient[j*I+i]+=error*x[i];}
            }
            ++update;double c1=1-std::pow(.9,double(update)),c2=1-std::pow(.999,double(update));
            for(size_t i=0;i<net.weights.size();++i){float g=std::clamp(gradient[i],-1.f,1.f);first[i]=.9f*first[i]+.1f*g;second[i]=.999f*second[i]+.001f*g*g;net.weights[i]-=float(.004*(first[i]/c1)/(std::sqrt(second[i]/c2)+1e-8));}
        }
    }
    model.trainingLoss=loss(net,training);model.validationLoss=loss(net,validation);model.trainingExamples=training.size();model.validationExamples=validation.size();model.ready=std::isfinite(model.validationLoss);
}
}
void AudioTap::discontinuity() noexcept {epoch.fetch_add(1);fill=0;staging={};nextSequence=0;}
void AudioTap::write(float left,float right,bool played) noexcept {
    if(!fill){staging.epoch=epoch.load(std::memory_order_relaxed);staging.sequence=nextSequence++;staging.frames=tapFrames;staging.played=false;}
    staging.played=staging.played||played;
    staging.samples[2*fill]=left;staging.samples[2*fill+1]=right;
    if(++fill==tapFrames){if(queue.push(staging))published.fetch_add(tapFrames,std::memory_order_relaxed);else dropped.fetch_add(tapFrames,std::memory_order_relaxed);fill=0;}
}
LiveAnalyzer::LiveAnalyzer() {
    fft.prepare(window);
    for(size_t n=0;n<window;++n)hann[n]=float(.5-.5*std::cos(2*pi*n/window));
    auto toMel=[](double hz){return 2595*std::log10(1+hz/700);};auto toHz=[](double m){return 700*(std::pow(10.,m/2595)-1);};std::array<double,28> edges{};
    for(size_t i=0;i<28;++i)edges[i]=toHz(std::lerp(toMel(20),toMel(16000),i/27.));
    for(size_t m=0;m<26;++m)for(size_t k=1;k<spectrum.size();++k){double hz=k*rate/window;mel[m][k]=std::max(0.,std::min((hz-edges[m])/(edges[m+1]-edges[m]),(edges[m+2]-hz)/(edges[m+2]-edges[m+1])));}
}
void LiveAnalyzer::reset(uint64_t epoch) noexcept {latest={};latest.epoch=epoch;write=filled=sinceHop=historyHead=historyCount=activeCount=0;expectedSequence=0;hasPrevious=false;previous={};rolling={};active={};smoothed={};}
Features LiveAnalyzer::compute() {
    Features x{};double l2=0,r2=0,lr=0,mid2=0,side2=0,peak=0;
    for(size_t n=0;n<window;++n){size_t i=(write+n)%window;double l=rolling[2*i],r=rolling[2*i+1],mid=(l+r)/2,side=(l-r)/2;l2+=l*l;r2+=r*r;lr+=l*r;mid2+=mid*mid;side2+=side*side;peak=std::max({peak,std::abs(l),std::abs(r)});mono[n]=float(mid)*hann[n];}
    fft.power_spectrum(mono.data(),spectrum.data());
    std::array<double,3> bands{};double total=0,weighted=0,logs=0,flux=0,onset=0;
    for(size_t k=1;k<spectrum.size();++k){double p=spectrum[k],hz=k*rate/window;total+=p;weighted+=p*hz;logs+=std::log(std::max(p,1e-20));if(hz>=20)bands[hz<180?0:hz<3000?1:2]+=p;if(hasPrevious){flux+=std::pow(std::max(0.,std::sqrt(p)-std::sqrt(double(previous[k]))),2);onset+=std::max(0.,std::log1p(1e4*p)-std::log1p(1e4*previous[k]));}}
    x[0]=db((l2+r2)/(2*window));for(size_t j=0;j<3;++j)x[j+1]=db(bands[j]);x[4]=total>1e-14?weighted/total:0;
    double spread=0;for(size_t k=1;k<spectrum.size();++k)spread+=spectrum[k]*std::pow(k*rate/window-x[4],2);x[5]=total>1e-14?std::sqrt(spread/total):0;
    x[6]=std::sqrt(flux);x[7]=total>1e-14?std::clamp(std::exp(logs/(spectrum.size()-1))/(total/(spectrum.size()-1)),0.,1.):0;x[8]=onset/(spectrum.size()-1);x[9]=(l2+r2)/(2*window)>1e-12?std::max(0.,db(peak*peak)-x[0]):0;
    std::array<double,26> energies{};for(size_t m=0;m<26;++m){double e=0;for(size_t k=1;k<spectrum.size();++k)e+=mel[m][k]*spectrum[k];energies[m]=std::log(e+1e-12);}
    for(size_t n=1;n<=12;++n){double c=0;for(size_t m=0;m<26;++m)c+=energies[m]*std::cos(pi*n*(m+.5)/26);x[9+n]=c*std::sqrt(2./26);}
    x[22]=l2*r2>1e-20?std::clamp(lr/std::sqrt(l2*r2),-1.,1.):0;x[23]=mid2>1e-12?std::clamp(db(side2/mid2),-120.,120.):-120;
    previous=spectrum;hasPrevious=true;for(auto& v:x)if(!std::isfinite(v))v=0;return x;
}
void LiveAnalyzer::accept(const AudioTapBlock& block,const MaterialModel& model,double smoothing) {
    if(block.frames>tapFrames)return;
    if(block.epoch!=latest.epoch||block.sequence!=expectedSequence)reset(block.epoch);
    expectedSequence=block.sequence+1;latest.sequence=block.sequence;
    for(size_t f=0;f<block.frames;++f){rolling[2*write]=block.samples[2*f];rolling[2*write+1]=block.samples[2*f+1];activeCount-=active[write];active[write]=block.played?1:0;activeCount+=active[write];write=(write+1)%window;filled=std::min(window,filled+1);++sinceHop;++latest.frames;
        if(filled==window&&sinceHop>=hop){sinceHop=0;auto values=compute();const double a=smoothing>0?1-std::exp(-double(hop)/rate/smoothing):1;
            for(size_t d=0;d<dimensions;++d)smoothed[d]=latest.observations?smoothed[d]+a*(values[d]-smoothed[d]):values[d];latest.features=smoothed;latest.current=model.encode(smoothed);
            const size_t lookback=std::max<size_t>(1,std::min<size_t>(127,size_t(model.fragmentFrames/hop)));
            latest.older=historyCount>=lookback?history[(historyHead+128-lookback)%128]:latest.current;
            history[historyHead]=latest.current;historyHead=(historyHead+1)%128;historyCount=std::min<size_t>(128,historyCount+1);++latest.observations;latest.valid=activeCount>0;
        }
    }
}
MaterialCode TransitionNetwork::infer(const MaterialCode& current,const MaterialCode& older) const noexcept {
    std::array<float,inputs> x{};std::copy(current.begin(),current.end(),x.begin());std::copy(older.begin(),older.end(),x.begin()+components);
    constexpr size_t b1=inputs*materialHidden,w2=b1+materialHidden,b2=w2+components*materialHidden;
    std::array<float,materialHidden> h{};MaterialCode out{};
    for(size_t j=0;j<materialHidden;++j){float value=weights[b1+j];for(size_t i=0;i<inputs;++i)value+=weights[j*inputs+i]*x[i];h[j]=std::tanh(value);}
    for(size_t k=0;k<components;++k){float value=weights[b2+k];for(size_t j=0;j<materialHidden;++j)value+=weights[w2+k*materialHidden+j]*h[j];out[k]=std::clamp(value,-4.f,4.f);}return out;
}
MaterialCode MaterialModel::encode(const Features& f) const noexcept {return encodeLatent(basis.project(f));}
MaterialCode MaterialModel::encodeLatent(const Latent& z) const noexcept {MaterialCode code{};for(size_t k=0;k<basis.retained;++k)code[k]=float(std::clamp(z[k]/std::sqrt(std::max(.01,basis.eigenvalues[k])),-4.,4.));return code;}
std::shared_ptr<const MaterialModel> trainMaterial(const Track& track,const Model& basis,double bpm) {
    auto model=std::make_shared<MaterialModel>();model->trainedSource=&track;model->basis=basis;model->sourceFrames=track.frames();model->bpm=std::clamp(bpm,60.,180.);model->fragmentFrames=uint64_t(rate*60/model->bpm/2);
    if(!basis.retained||track.observations.size()<16||track.frames()<window)return model;
    const size_t fragments=size_t((track.frames()+model->fragmentFrames-1)/model->fragmentFrames),stride=std::max<size_t>(1,(fragments+2047)/2048);
    for(size_t i=0;i<fragments;i+=stride){uint64_t start=i*model->fragmentFrames,length=std::min<uint64_t>(model->fragmentFrames+256,track.frames()-start);auto features=featuresAt(track,(start+length/2)/rate);if(length<model->fragmentFrames+256||features[0]<-65)continue;model->fragments.push_back({start,length,model->encode(features)});}
    std::vector<Example> data;const size_t exampleStride=std::max<size_t>(1,(track.observations.size()+767)/768);double step=model->fragmentFrames/rate;
    for(size_t i=0;i<track.observations.size();i+=exampleStride){const auto& o=track.observations[i];if(o.seconds<step||o.seconds+step>=track.duration()||o.x[0]<-65)continue;data.push_back({model->encode(o.x),model->encode(featuresAt(track,o.seconds-step)),model->encode(featuresAt(track,o.seconds+step))});}
    if(model->fragments.size()>=2)learn(*model,data);return model;
}
MaterialDecision MaterialInference::decide(const MaterialModel& model,const LiveFeatures& live,const Latent& target,bool pca,uint64_t generation,uint64_t atFrame) noexcept {
    MaterialDecision out;out.generation=generation;out.atFrame=atFrame;out.inputSequence=live.sequence;out.inputEpoch=live.epoch;
    if(!live.valid||!model.ready||model.fragments.empty())return out;
    prediction=model.network.infer(live.current,live.older);const auto wanted=model.encodeLatent(target);
    double best=1e30;size_t index=0;
    for(size_t i=0;i<model.fragments.size();++i){double neural=0,guidance=0;for(size_t k=0;k<model.basis.retained;++k){neural+=std::pow(model.fragments[i].code[k]-prediction[k],2);guidance+=std::pow(model.fragments[i].code[k]-wanted[k],2);}
        size_t forward=previous<model.fragments.size()?(i+model.fragments.size()-previous-1)%model.fragments.size():0;
        const double continuity=.08*std::min<size_t>(8,forward),repeat=i==previous?.7:0;
        double score=neural+(pca?.12*guidance:0)+continuity+repeat;
        if(score<best){best=score;index=i;}
    }
    previous=index;out.fragment=index;out.start=model.fragments[index].start;out.frames=model.fragments[index].frames;return out;
}
bool MaterialPlayer::start(const Track* source,const MaterialModel& model,const MaterialDecision& d) noexcept {
    if(!source||source!=model.trainedSource||d.fragment>=model.fragments.size()||model.sourceFrames!=source->frames())return false;
    const auto& allowed=model.fragments[d.fragment];if(d.start!=allowed.start||d.frames!=allowed.frames||d.start+d.frames>source->frames()||d.frames<2)return false;
    Voice* selected=nullptr;for(auto& voice:voices)if(!voice.active){selected=&voice;break;}if(!selected)return false;
    track=source;*selected={d.start,d.frames,0,true};approved=*selected;approvedSourceFrames=source->frames();return true;
}
std::array<float,2> MaterialPlayer::next(bool allowTrainedHold) noexcept {
    std::array<float,2> out{};if(!track||track->frames()!=approvedSourceFrames)return out;double weights=0;
    constexpr uint64_t fade=256;
    uint64_t remaining=0;for(const auto& voice:voices)if(voice.active)remaining=std::max(remaining,voice.frames-voice.position);
    if(allowTrainedHold&&approved.frames&&remaining<=fade) {
        for(auto& voice:voices)if(!voice.active){voice=approved;voice.position=0;voice.active=true;++holds;break;}
    }
    for(auto& voice:voices)if(voice.active){const auto remaining=voice.frames-voice.position;double envelope=std::min({1.,double(voice.position)/fade,double(remaining)/fade});
        for(size_t ch=0;ch<2;++ch)out[ch]+=float(envelope*track->audio[2*(voice.start+voice.position)+ch]);weights+=envelope;
        if(++voice.position>=voice.frames)voice.active=false;
    }
    if(weights>1)for(auto& sample:out)sample/=float(weights);return out;
}
std::string materialReport(const MaterialModel& m){std::ostringstream out;out<<"{\"method\":\"live PCM-conditioned neural transition inference with trained source-fragment playback\",\"oscillators\":false,\"midi_synthesis\":false,\"ready\":"<<(m.ready?"true":"false")<<",\"source_frames\":"<<m.sourceFrames<<",\"bpm\":"<<m.bpm<<",\"initial_loss\":"<<m.initialLoss<<",\"training_loss\":"<<m.trainingLoss<<",\"validation_loss\":"<<m.validationLoss<<",\"mean_baseline_loss\":"<<m.meanBaselineLoss<<",\"weights\":[";for(size_t i=0;i<m.network.weights.size();++i){if(i)out<<',';out<<m.network.weights[i];}out<<"],\"fragments\":[";for(size_t i=0;i<m.fragments.size();++i){if(i)out<<',';out<<"["<<m.fragments[i].start<<','<<m.fragments[i].frames<<']';}out<<"]}";return out.str();}
} // namespace lsf
