#include "Neural.hpp"
#include "Musical.hpp"
#include "xfade/features/fft.hpp"
#include <algorithm>
#include <chrono>
#include <iomanip>
#include <numbers>
#include <sstream>
#include <stdexcept>

namespace lsf {
namespace {
constexpr double pi=std::numbers::pi;
constexpr size_t fftSize=4096;
std::array<size_t,neuralBands> bins() {
    std::array<size_t,neuralBands> out{};
    for(size_t i=0;i<neuralBands;++i)out[i]=i<80?i+2:size_t(std::lround(std::exp(std::lerp(std::log(1000.),std::log(16000.),double(i-80)/47))*fftSize/rate));
    return out;
}
uint32_t randomStep(uint32_t& r){r^=r<<13;r^=r>>17;r^=r<<5;return r;}
template<size_t In,size_t Out> using Example=std::pair<std::array<float,In>,std::array<float,Out>>;
template<size_t In,size_t Out> double loss(const DenseNetwork<In,Out>& net,const std::vector<Example<In,Out>>& examples) {
    double sum=0;for(const auto& [x,y]:examples){auto p=net.infer(x);for(size_t o=0;o<Out;++o)sum+=std::pow(p[o]-y[o],2);}
    return sum/std::max<size_t>(1,examples.size()*Out);
}
template<size_t In,size_t Out> LearningEvidence learn(DenseNetwork<In,Out>& net,const std::vector<Example<In,Out>>& all,size_t epochs,DenseNetwork<In,Out>* initial=nullptr) {
    std::vector<Example<In,Out>> training,validation;
    for(size_t i=0;i<all.size();++i)(i%5==0?validation:training).push_back(all[i]);
    if(training.size()<4||validation.empty())throw std::runtime_error("Not enough audible neural training examples");
    uint32_t rng=0x51fadc3u;
    constexpr size_t b1=In*neuralHidden,w2=b1+neuralHidden,b2=w2+Out*neuralHidden;
    for(size_t i=0;i<net.weights.size();++i)net.weights[i]=float((double(randomStep(rng))/UINT32_MAX*2-1)*.12);
    for(size_t i=b1;i<w2;++i)net.weights[i]=0;
    for(size_t i=b2;i<net.weights.size();++i)net.weights[i]=0;
    if(initial)*initial=net;
    LearningEvidence evidence;evidence.initial=loss(net,validation);
    std::array<double,Out> mean{};
    for(const auto& e:training)for(size_t o=0;o<Out;++o)mean[o]+=e.second[o]/training.size();
    for(const auto& e:validation)for(size_t o=0;o<Out;++o)evidence.meanBaseline+=std::pow(e.second[o]-mean[o],2)/(validation.size()*Out);
    std::vector<float> m(net.parameters),v(net.parameters),gradient(net.parameters);
    size_t update=0;
    constexpr size_t batch=16;
    for(size_t epoch=0;epoch<epochs;++epoch) {
        for(size_t j=training.size()-1;j>0;--j)std::swap(training[j],training[randomStep(rng)%(j+1)]);
        for(size_t start=0;start<training.size();start+=batch) {
            std::fill(gradient.begin(),gradient.end(),0);
            const size_t count=std::min(batch,training.size()-start);
            for(size_t n=start;n<start+count;++n) {
                const auto& [x,y]=training[n];std::array<float,neuralHidden> h{},dh{};
                for(size_t j=0;j<neuralHidden;++j){float sum=net.weights[b1+j];for(size_t i=0;i<In;++i)sum+=net.weights[j*In+i]*x[i];h[j]=std::tanh(sum);}
                for(size_t o=0;o<Out;++o) {
                    float p=net.weights[b2+o];for(size_t j=0;j<neuralHidden;++j)p+=net.weights[w2+o*neuralHidden+j]*h[j];
                    float error=2*(p-y[o])/float(Out*count);gradient[b2+o]+=error;
                    for(size_t j=0;j<neuralHidden;++j){gradient[w2+o*neuralHidden+j]+=error*h[j];dh[j]+=error*net.weights[w2+o*neuralHidden+j];}
                }
                for(size_t j=0;j<neuralHidden;++j){float error=dh[j]*(1-h[j]*h[j]);gradient[b1+j]+=error;for(size_t i=0;i<In;++i)gradient[j*In+i]+=error*x[i];}
            }
            ++update;double c1=1-std::pow(.9,double(update)),c2=1-std::pow(.999,double(update));
            for(size_t i=0;i<net.weights.size();++i) {
                float g=std::clamp(gradient[i],-1.f,1.f);m[i]=.9f*m[i]+.1f*g;v[i]=.999f*v[i]+.001f*g*g;
                net.weights[i]-=float(.004*(m[i]/c1)/(std::sqrt(v[i]/c2)+1e-8));
            }
        }
    }
    evidence.training=loss(net,training);evidence.validation=loss(net,validation);
    evidence.trainingExamples=training.size();evidence.validationExamples=validation.size();evidence.epochs=epochs;
    return evidence;
}
}
NeuralAudio::NeuralAudio():musical(std::make_unique<MusicalAudio>()) {}
NeuralAudio::~NeuralAudio()=default;
std::array<double,neuralBands> neuralFrequencies(){auto b=bins();std::array<double,neuralBands> f{};for(size_t i=0;i<neuralBands;++i)f[i]=b[i]*rate/fftSize;return f;}
NeuralCode NeuralModel::encode(const Latent& z) const noexcept {
    NeuralCode out{};for(size_t k=0;k<basis.retained;++k)out[k]=float(std::clamp(z[k]/std::sqrt(std::max(.01,basis.eigenvalues[k])),-4.,4.));return out;
}
Latent NeuralModel::decodeCode(const NeuralCode& x) const noexcept {
    Latent z{};for(size_t k=0;k<basis.retained;++k)z[k]=x[k]*std::sqrt(std::max(.01,basis.eigenvalues[k]));return z;
}
Spectrum NeuralModel::amplitudes(const NeuralCode& code) const noexcept {
    auto output=decoder.infer(code);
    double energy=0;
    for(auto& a:output){a=float(std::expm1(std::clamp(double(a),0.,1.6)*3)/40);energy+=a*a;}
    const double scale=energy>.18?std::sqrt(.18/energy):1;
    for(auto& a:output)a*=float(scale);
    return output;
}
NeuralSynth::NeuralSynth() noexcept {auto f=neuralFrequencies();for(size_t i=0;i<neuralBands;++i){stepSin[i]=std::sin(2*pi*f[i]/rate);stepCos[i]=std::cos(2*pi*f[i]/rate);}reset();}
void NeuralSynth::reset() noexcept {
    for(size_t i=0;i<neuralBands;++i){sine[i]=std::sin(i*2.399963229728653);cosine[i]=std::cos(i*2.399963229728653);amplitude[i]=0;}
    desired={};noteAge=0;
}
void NeuralSynth::set(const NeuralParameters& p) noexcept {desired=p.amplitudes;noteAge=0;}
float NeuralSynth::next() noexcept {
    double sum=0;
    for(size_t i=0;i<neuralBands;++i) {
        amplitude[i]+=.004*(desired[i]-amplitude[i]);sum+=amplitude[i]*sine[i];
        double s=sine[i]*stepCos[i]+cosine[i]*stepSin[i];cosine[i]=cosine[i]*stepCos[i]-sine[i]*stepSin[i];sine[i]=s;
    }
    // A note envelope makes the selected event timing audible; it is ordinary DSP.
    const double envelope=.35+.65*std::exp(-double(noteAge++)/(.12*rate));
    return float(std::clamp(sum*envelope,-.9,.9));
}
std::shared_ptr<const NeuralModel> trainNeural(const Track& track,const Model& basis,double bpm) {
    auto started=std::chrono::steady_clock::now();auto model=std::make_shared<NeuralModel>();model->basis=basis;model->sourceFrames=track.frames();
    if(!basis.retained||track.observations.size()<12)return model;
    xfade::features::RealFft fft;fft.prepare(fftSize);
    std::array<float,fftSize> samples{};std::array<float,fftSize/2+1> power{};auto bandBins=bins();
    std::vector<Example<components,neuralBands>> spectral;std::vector<uint64_t> sourceFrames;
    const size_t stride=std::max<size_t>(1,(track.observations.size()+511)/512);
    for(size_t row=0;row<track.observations.size();row+=stride) {
        const auto& obs=track.observations[row];if(obs.x[0]<-60)continue;
        int64_t centre=int64_t(obs.seconds*rate);
        for(size_t n=0;n<fftSize;++n){int64_t f=centre+int64_t(n)-fftSize/2;double value=f>=0&&size_t(f)<track.frames()?(track.audio[2*f]+track.audio[2*f+1])*.5:0;samples[n]=float(value*(.5-.5*std::cos(2*pi*n/fftSize)));}
        fft.power_spectrum(samples.data(),power.data());Spectrum target{};
        for(size_t k=0;k<neuralBands;++k)target[k]=float(std::log1p(40*2*std::sqrt(std::max(0.f,power[bandBins[k]])))/3);
        spectral.push_back({model->encode(basis.project(obs.x)),target});sourceFrames.push_back(uint64_t(centre));
    }
    double signal=0;for(const auto& example:spectral)for(float value:example.second)signal+=value*value;
    if(spectral.size()<8||signal<1e-5)return model;
    model->spectralEvidence=learn(model->decoder,spectral,100,&model->initialDecoder);
    std::vector<NeuralCode> sequence;
    for(double t=0;t<track.duration();t+=.25)sequence.push_back(model->encode(basis.project(featuresAt(track,t))));
    std::vector<Example<2*components,components>> temporal;
    for(size_t i=2;i<sequence.size();++i){std::array<float,2*components> input{};std::copy(sequence[i-1].begin(),sequence[i-1].end(),input.begin());std::copy(sequence[i-2].begin(),sequence[i-2].end(),input.begin()+components);temporal.push_back({input,sequence[i]});}
    if(temporal.size()<6) {for(size_t i=2;i<spectral.size();++i){std::array<float,2*components> input{};std::copy(spectral[i-1].first.begin(),spectral[i-1].first.end(),input.begin());std::copy(spectral[i-2].first.begin(),spectral[i-2].first.end(),input.begin()+components);temporal.push_back({input,spectral[i].first});}}
    model->sequenceEvidence=learn(model->predictor,temporal,120);
    const size_t count=std::min<size_t>(48,spectral.size());
    for(size_t i=0;i<count;++i) {
        const size_t index=i*(spectral.size()-1)/std::max<size_t>(1,count-1);
        NeuralEvent event;event.code=spectral[index].first;event.sourceFrame=sourceFrames[index];
        // Calibrate each candidate by analysing synthesized audio, not a source-PCM slice.
        NeuralSynth synth;NeuralParameters p;p.amplitudes=model->amplitudes(event.code);synth.set(p);
        Track preview;preview.audio.resize(size_t(.16*rate)*2);
        for(size_t n=0;n<preview.frames();++n)preview.audio[2*n]=preview.audio[2*n+1]=synth.next();
        analyse(preview,0);
        Features average{};size_t observations=0;
        for(const auto& obs:preview.observations)if(obs.seconds>.03&&obs.seconds<.13){for(size_t d=0;d<dimensions;++d)average[d]+=obs.x[d];++observations;}
        for(auto& v:average)v/=std::max<size_t>(1,observations);
        event.renderedPosition=basis.project(average);
        auto sourceFeatures=basis.reconstruct(model->decodeCode(event.code));
        event.durationSteps=sourceFeatures[8]>.006?1:2;
        model->palette.push_back(event);
    }
    model->ready=!model->palette.empty()&&std::isfinite(model->spectralEvidence.validation);
    model->musical=trainMusical(track,*model,bpm);
    model->secondsToTrain=std::chrono::duration<double>(std::chrono::steady_clock::now()-started).count();return model;
}
CompositionEvidence NeuralComposer::next(const NeuralModel& model,const Latent& target,bool guidance) noexcept {
    CompositionEvidence result;result.event=++events;result.target=target;
    if(!model.ready||model.palette.empty())return result;
    std::array<float,2*components> context{};std::copy(previous.begin(),previous.end(),context.begin());std::copy(older.begin(),older.end(),context.begin()+components);
    result.predicted=model.predictor.infer(context);
    const auto targetCode=model.encode(target);
    double best=1e30;size_t selected=0;
    for(size_t i=0;i<model.palette.size();++i) {
        const auto& event=model.palette[i];auto rendered=model.encode(event.renderedPosition);
        double prior=0,distance=0;
        for(size_t k=0;k<model.basis.retained;++k){prior+=std::pow(event.code[k]-result.predicted[k],2);distance+=std::pow(rendered[k]-targetCode[k],2);}
        const double repetition=i==last?.2:0;
        const double score=.1*prior+(guidance?distance:0)+repetition;
        if(score<best){best=score;selected=i;}
    }
    const auto& chosen=model.palette[selected];
    result.chosen=chosen.code;result.renderedPosition=chosen.renderedPosition;result.durationSteps=chosen.durationSteps;
    result.paletteIndex=selected;
    auto actualCode=model.encode(chosen.renderedPosition);
    for(size_t k=0;k<model.basis.retained;++k)result.targetDistance+=std::pow(actualCode[k]-targetCode[k],2);
    older=previous;previous=chosen.code;last=selected;return result;
}
std::string neuralReport(const NeuralModel& model) {
    std::ostringstream out;out<<std::setprecision(10);
    out<<"{\"ready\":"<<(model.ready?"true":"false")<<",\"decoder_dimensions\":[6,32,128],\"predictor_dimensions\":[12,32,6],\"method\":\"locally trained spectral MLP plus autoregressive event MLP; additive vocoder\",\"pretrained\":false,\"raw_sample_replay\":false,\"source_frames\":"<<model.sourceFrames<<",\"training_seconds\":"<<model.secondsToTrain;
    auto evidence=[&](const char* name,const LearningEvidence& e){out<<",\""<<name<<"\":{\"initial_mse\":"<<e.initial<<",\"train_mse\":"<<e.training<<",\"validation_mse\":"<<e.validation<<",\"mean_baseline_mse\":"<<e.meanBaseline<<",\"training_examples\":"<<e.trainingExamples<<",\"validation_examples\":"<<e.validationExamples<<",\"epochs\":"<<e.epochs<<'}';};
    evidence("spectral_decoder",model.spectralEvidence);evidence("sequence_predictor",model.sequenceEvidence);
    auto weights=[&](const char* name,const auto& w){out<<",\""<<name<<"\":[";for(size_t i=0;i<w.size();++i){if(i)out<<',';out<<w[i];}out<<']';};
    weights("decoder_weights",model.decoder.weights);weights("predictor_weights",model.predictor.weights);
    weights("initial_decoder_weights",model.initialDecoder.weights);
    out<<",\"palette_size\":"<<model.palette.size()<<",\"melody_model\":"<<(model.musical?musicalReport(*model.musical):"null")<<'}';return out.str();
}
} // namespace lsf
