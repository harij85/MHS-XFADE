#include "Audio.hpp"
#include "Neural.hpp"
#include <algorithm>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <new>
#include <numbers>
#include <thread>

namespace {
thread_local bool audioThread=false;
thread_local size_t allocations=0;
void* allocate(size_t n){if(audioThread)++allocations;if(auto p=std::malloc(n?n:1))return p;throw std::bad_alloc();}
void require(bool pass,const char* message){if(!pass)throw std::runtime_error(message);}
lsf::Track fixture() {
    lsf::Track t;t.name="synthetic-neural-training-arpeggio";t.audio.resize(4*48000*2);
    constexpr double notes[]{93.75,140.625,187.5,234.375,281.25,351.5625,468.75,585.9375};
    for(size_t n=0;n<t.frames();++n) {
        double seconds=n/lsf::rate,beat=std::fmod(seconds,.5),frequency=notes[size_t(seconds*2)%8];
        double envelope=.5+.5*std::exp(-7*beat);
        float sample=float(envelope*(.18*std::sin(2*std::numbers::pi*frequency*seconds)+.06*std::sin(4*std::numbers::pi*frequency*seconds)));
        t.audio[2*n]=t.audio[2*n+1]=sample;
    }
    lsf::analyse(t,.03);return t;
}
void wav(const std::filesystem::path& path,const std::vector<float>& samples) {
    std::ofstream out(path,std::ios::binary);auto u32=[&](uint32_t x){out.write(reinterpret_cast<const char*>(&x),4);};auto u16=[&](uint16_t x){out.write(reinterpret_cast<const char*>(&x),2);};
    uint32_t bytes=uint32_t(samples.size()*4);out.write("RIFF",4);u32(bytes+36);out.write("WAVEfmt ",8);u32(16);u16(3);u16(2);u32(48000);u32(384000);u16(8);u16(32);out.write("data",4);u32(bytes);out.write(reinterpret_cast<const char*>(samples.data()),bytes);require(out.good(),"write neural proof audio");
}
struct Trial {std::vector<float> audio;std::vector<lsf::CompositionEvidence> events;double sequenceDistance{},measuredDistance{},rms{},milliseconds{};};
Trial generate(const lsf::NeuralModel& model,const lsf::Latent& target,bool pca,double seconds=6,const lsf::Latent* trajectoryEnd=nullptr) {
    Trial result;result.audio.resize(size_t(seconds*lsf::rate)*2);
    lsf::NeuralComposer composer;lsf::NeuralSynth synth;
    uint64_t next=0;auto started=std::chrono::steady_clock::now();
    for(size_t n=0;n<result.audio.size()/2;++n) {
        if(n>=next) {
            lsf::Latent currentTarget=target;
            if(trajectoryEnd)for(size_t k=0;k<lsf::components;++k)currentTarget[k]=std::lerp(target[k],(*trajectoryEnd)[k],.5-.5*std::cos(2*std::numbers::pi*n/(4*lsf::rate)));
            auto event=composer.next(model,currentTarget,pca);result.sequenceDistance+=event.targetDistance;
            lsf::NeuralParameters packet;packet.amplitudes=model.amplitudes(event.chosen);synth.set(packet);
            next=n+uint64_t(.25*lsf::rate*event.durationSteps);result.events.push_back(event);
        }
        audioThread=true;float sample=synth.next();audioThread=false;
        result.audio[2*n]=result.audio[2*n+1]=sample;
    }
    result.milliseconds=std::chrono::duration<double,std::milli>(std::chrono::steady_clock::now()-started).count();
    result.sequenceDistance/=result.events.size();
    lsf::Track measured;measured.audio=result.audio;lsf::analyse(measured,0);size_t count=0;
    auto normalizedTarget=model.encode(target);
    for(const auto& obs:measured.observations)if(obs.seconds>.5){
        if(trajectoryEnd){lsf::Latent at{};for(size_t k=0;k<lsf::components;++k)at[k]=std::lerp(target[k],(*trajectoryEnd)[k],.5-.5*std::cos(2*std::numbers::pi*obs.seconds/4));normalizedTarget=model.encode(at);}
        auto z=model.encode(model.basis.project(obs.x));for(size_t k=0;k<model.basis.retained;++k)result.measuredDistance+=std::pow(z[k]-normalizedTarget[k],2);++count;}
    result.measuredDistance/=std::max<size_t>(1,count);
    for(float x:result.audio){require(std::isfinite(x)&&std::abs(x)<=.901,"bounded finite neural audio");result.rms+=x*x;}
    result.rms=std::sqrt(result.rms/result.audio.size());return result;
}
double difference(const Trial& a,const Trial& b){double sum=0;for(size_t i=0;i<a.audio.size();++i)sum+=std::pow(a.audio[i]-b.audio[i],2);return std::sqrt(sum/a.audio.size());}
void events(const std::filesystem::path& path,const Trial& trial,const lsf::NeuralModel& model) {
    std::ofstream out(path);out<<"event,palette_index,duration_steps,target_distance";for(size_t k=0;k<lsf::components;++k)out<<",chosen_normalized_pc"<<k+1;for(size_t k=0;k<lsf::components;++k)out<<",target_normalized_pc"<<k+1;out<<'\n';
    for(const auto& event:trial.events){out<<event.event<<','<<event.paletteIndex<<','<<event.durationSteps<<','<<event.targetDistance;for(float v:event.chosen)out<<','<<v;for(float v:model.encode(event.target))out<<','<<v;out<<'\n';}
}
}
void* operator new(size_t n){return allocate(n);}void* operator new[](size_t n){return allocate(n);}
void operator delete(void* p)noexcept{std::free(p);}void operator delete[](void* p)noexcept{std::free(p);}
void operator delete(void* p,size_t)noexcept{std::free(p);}void operator delete[](void* p,size_t)noexcept{std::free(p);}
int main(int argc,char** argv) {
    try {
        auto trainingTrack=std::make_shared<lsf::Track>(fixture());
        auto prepared=lsf::prepareSession(std::make_shared<lsf::Session>(),trainingTrack,0,.03);
        auto& track=*trainingTrack;auto basis=prepared->model;auto model=prepared->neuralModels[0];
        require(model&&!prepared->ready&&!prepared->paths[0].empty(),"native loading path trains source-only PCA/neural model");
        require(model->ready,"neural model is trained");
        std::cout<<"Training seconds "<<model->secondsToTrain<<"; spectral validation "<<model->spectralEvidence.initial<<" -> "<<model->spectralEvidence.validation<<" (mean baseline "<<model->spectralEvidence.meanBaseline<<")\n";
        require(model->spectralEvidence.validation<model->spectralEvidence.initial*.5,"learned spectral decoder improves held-out error");
        require(model->spectralEvidence.validation<model->spectralEvidence.meanBaseline,"decoder beats constant spectral mean");
        require(model->sequenceEvidence.training<model->sequenceEvidence.initial,"event network learns source transitions");
        const auto extremes=std::minmax_element(model->palette.begin(),model->palette.end(),[](const auto& a,const auto& b){return a.renderedPosition[0]<b.renderedPosition[0];});
        auto lowTarget=extremes.first->renderedPosition,highTarget=extremes.second->renderedPosition;
        // These routines receive ONLY neural weights/codes. No Track or source PCM is available.
        auto offLow=generate(*model,lowTarget,false),onLow=generate(*model,lowTarget,true);
        auto offHigh=generate(*model,highTarget,false),onHigh=generate(*model,highTarget,true);
        require(onLow.rms>.005&&onHigh.rms>.005,"neural weights produce audible PCM");
        require(onLow.sequenceDistance+onHigh.sequenceDistance<offLow.sequenceDistance+offHigh.sequenceDistance,"PCA guidance improves calibrated sequence distance");
        require(difference(onLow,onHigh)>.005,"PCA target changes composition audio with EQ absent");
        require(onLow.measuredDistance+onHigh.measuredDistance<offLow.measuredDistance+offHigh.measuredDistance,"PCA guidance improves freshly reanalysed output distance");
        require(onLow.events[0].paletteIndex!=onHigh.events[0].paletteIndex,"PCA target changes event selection");
        auto composition=generate(*model,lowTarget,true,12,&highTarget);
        auto noPcaComposition=generate(*model,lowTarget,false,12,&highTarget);
        require(difference(composition,noPcaComposition)>.005,"PCA trajectory changes musical sequence before synthesis");
        lsf::NeuralModel untrained=*model;untrained.decoder=model->initialDecoder;
        auto untrainedAudio=generate(untrained,lowTarget,true);
        require(difference(onLow,untrainedAudio)>.005,"training changes synthesis with identical event codes");
        lsf::NeuralModel zero=*model;zero.decoder.weights.fill(0);
        auto zeroed=generate(zero,lowTarget,true);require(zeroed.rms==0,"decoder weight ablation removes generated waveform");
        lsf::NeuralModel noPredictor=*model;noPredictor.predictor.weights.fill(0);
        auto ablatedPredictor=generate(noPredictor,lowTarget,false);
        require(difference(offLow,ablatedPredictor)>.001,"sequence predictor weights change unconditioned composition");
        require(allocations==0,"neural synthesis callback allocates nothing");
        std::cout<<"Guidance distance off/on: "<<offLow.sequenceDistance+offHigh.sequenceDistance<<" / "<<onLow.sequenceDistance+onHigh.sequenceDistance<<"\n";
        std::cout<<"Reanalysed output PCA distance off/on: "<<offLow.measuredDistance+offHigh.measuredDistance<<" / "<<onLow.measuredDistance+onHigh.measuredDistance<<"\n";
        // Full renderer path: no granular reading, including after source PCM is removed.
        lsf::Renderer rt;rt.tracks={&track,nullptr};rt.neuralModels={model.get(),nullptr};rt.bridgeMode=lsf::BridgeMode::neuralPca;rt.enabled=false;
        auto originalAudio=std::move(track.audio);rt.generateBridge(0);std::array<float,2048> block{};
        audioThread=true;rt.render(block.data(),1024);audioThread=false;
        require(rt.bridgeActive==0,"neural bridge starts with source PCM detached");
        lsf::NeuralParameters packet;packet.generation=rt.neural->generation.load();packet.amplitudes=model->amplitudes(onLow.events[0].chosen);rt.neural->queue.push(packet);
        for(int i=0;i<20;++i){audioThread=true;rt.render(block.data(),1024);audioThread=false;}
        require(rt.peak>.001&&allocations==0,"full neural render without source replay / allocations");track.audio=std::move(originalAudio);
        if(argc>=3&&std::string(argv[1])=="--proof") {
            std::filesystem::path dir=argv[2];std::filesystem::create_directories(dir);
            wav(dir/"neural-training-source.wav",track.audio);wav(dir/"neural-no-pca.wav",offLow.audio);
            wav(dir/"neural-pca-low.wav",onLow.audio);wav(dir/"neural-pca-high.wav",onHigh.audio);
            wav(dir/"neural-untrained.wav",untrainedAudio.audio);
            wav(dir/"neural-pca-composition.wav",composition.audio);wav(dir/"neural-composition-no-pca.wav",noPcaComposition.audio);
            wav(dir/"neural-decoder-zeroed.wav",zeroed.audio);wav(dir/"neural-predictor-zeroed.wav",ablatedPredictor.audio);
            std::ofstream(dir/"neural-model.json")<<lsf::neuralReport(*model);
            lsf::Session s;s.model=basis;s.tracks[0]=std::make_shared<lsf::Track>(track);std::ofstream(dir/"pca-model.json")<<lsf::report(s);
            events(dir/"events-no-pca.csv",offLow,*model);events(dir/"events-pca-low.csv",onLow,*model);events(dir/"events-pca-high.csv",onHigh,*model);events(dir/"events-pca-composition.csv",composition,*model);events(dir/"events-composition-no-pca.csv",noPcaComposition,*model);
            std::ofstream out(dir/"neural-proof.json");
            out<<"{\"synthetic_fixture\":true,\"eq_bypassed\":true,\"raw_pcm_detachment_passed\":true,\"decoder_zeroed_rms\":"<<zeroed.rms<<",\"predictor_ablation_audio_rms_difference\":"<<difference(offLow,ablatedPredictor)<<",\"pca_target_audio_rms_difference\":"<<difference(onLow,onHigh)<<",\"sequence_distance_off\":"<<offLow.sequenceDistance+offHigh.sequenceDistance<<",\"sequence_distance_on\":"<<onLow.sequenceDistance+onHigh.sequenceDistance<<",\"measured_pca_distance_off\":"<<offLow.measuredDistance+offHigh.measuredDistance<<",\"measured_pca_distance_on\":"<<onLow.measuredDistance+onHigh.measuredDistance<<",\"generation_time_ms_for_6s\":"<<onLow.milliseconds<<"}\n";
        }
        if(argc==2&&std::string(argv[1])=="--device-smoke") {
            auto s=std::make_shared<lsf::Session>();s->tracks[0]=std::make_shared<lsf::Track>(track);s->model=basis;s->neuralModels[0]=model;
            lsf::Engine engine;engine.install(s,0);engine.renderer.bridgeMode=lsf::BridgeMode::neuralPca;engine.renderer.enabled=false;engine.renderer.masterDb=-24;
            auto error=engine.start();require(error.empty(),error.c_str());engine.renderer.generateBridge(0);
            float peak=0,cpu=0;
            for(int i=0;i<30;++i){std::this_thread::sleep_for(std::chrono::milliseconds(25));peak=std::max(peak,engine.renderer.peak.load());cpu=std::max(cpu,engine.renderer.cpu.load());}
            require(peak>.0001&&engine.renderer.neural->inferences>=2,"live neural inference and PCM on device");
            std::cout<<"Device neural inference count "<<engine.renderer.neural->inferences<<", latest inference us "<<engine.renderer.neural->inferenceMicros<<", max sampled callback CPU "<<cpu<<"%\n";
            engine.renderer.stopBridge();
        }
        std::cout<<"PASS: learned decoder, learned sequence model, waveform/weight ablations, PCA event/audio ablations, PCM independence, allocation guard\n";return 0;
    }catch(const std::exception& e){audioThread=false;std::cerr<<"FAIL: "<<e.what()<<'\n';return 1;}
}
