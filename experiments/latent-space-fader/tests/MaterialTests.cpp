#include "Audio.hpp"
#include "Material.hpp"
#include <algorithm>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <new>
#include <numbers>
#include <thread>

namespace {
thread_local bool inAudio=false;thread_local size_t allocations=0;
void* allocate(size_t n){if(inAudio)++allocations;if(auto p=std::malloc(n?n:1))return p;throw std::bad_alloc();}
void check(bool condition,const char* why){if(!condition)throw std::runtime_error(why);}
std::shared_ptr<lsf::Track> source() {
    auto t=std::make_shared<lsf::Track>();t->name="synthetic-trained-stereo-material";t->audio.resize(4*48000*2);
    constexpr int notes[]{60,63,67,72,70,67,63,62,60,63,65,67,63,62,60,67};uint32_t noise=153;
    for(size_t f=0;f<t->frames();++f){double s=f/lsf::rate,age=std::fmod(s,.25),hz=440*std::pow(2.,(notes[size_t(s*4)%16]-69)/12.);double envelope=std::min(1.,age/.006)*std::min(1.,(.25-age)/.015)*std::exp(-3*age);noise^=noise<<13;noise^=noise>>17;noise^=noise<<5;double grit=(double(noise)/UINT32_MAX*2-1)*.002;
        t->audio[2*f]=float(envelope*(.22*std::sin(2*std::numbers::pi*hz*s)+.06*std::sin(4*std::numbers::pi*hz*s))+grit);
        t->audio[2*f+1]=float(envelope*(.18*std::sin(2*std::numbers::pi*hz*s)+.04*std::sin(4*std::numbers::pi*hz*s))-grit);
    }
    lsf::analyse(*t,.03);return t;
}
void wav(const std::filesystem::path& path,const std::vector<float>& audio){std::ofstream out(path,std::ios::binary);auto u32=[&](uint32_t v){out.write(reinterpret_cast<const char*>(&v),4);};auto u16=[&](uint16_t v){out.write(reinterpret_cast<const char*>(&v),2);};out.write("RIFF",4);u32(uint32_t(audio.size()*4+36));out.write("WAVEfmt ",8);u32(16);u16(3);u16(2);u32(48000);u32(384000);u16(8);u16(32);out.write("data",4);u32(uint32_t(audio.size()*4));out.write(reinterpret_cast<const char*>(audio.data()),std::streamsize(audio.size()*4));check(out.good(),"write proof audio");}
lsf::LiveFeatures input(const lsf::Track& track,const lsf::MaterialModel& model,size_t start) {
    auto analyzer=std::make_unique<lsf::LiveAnalyzer>();lsf::AudioTapBlock b;b.epoch=7;b.frames=lsf::tapFrames;b.played=true;
    for(size_t i=0;i<32;++i){b.sequence=i;for(size_t f=0;f<lsf::tapFrames;++f)for(size_t c=0;c<2;++c)b.samples[2*f+c]=track.audio[2*((start+i*lsf::tapFrames+f)%track.frames())+c];analyzer->accept(b,model,0);}
    return analyzer->latest;
}
}
void* operator new(size_t n){return allocate(n);}void* operator new[](size_t n){return allocate(n);}void operator delete(void* p)noexcept{std::free(p);}void operator delete[](void* p)noexcept{std::free(p);}void operator delete(void* p,size_t)noexcept{std::free(p);}void operator delete[](void* p,size_t)noexcept{std::free(p);}
int main(int argc,char** argv) {
    try {
        auto track=source();auto basis=lsf::fit(*track,*track);auto model=lsf::trainMaterial(*track,basis,120);check(model->ready,"local source-transition model trained");
        std::cout<<"Transition validation loss "<<model->initialLoss<<" -> "<<model->validationLoss<<"; trained fragments "<<model->fragments.size()<<'\n';
        check(model->validationLoss<model->initialLoss,"neural source model learns from training material");
        auto low=input(*track,*model,0),high=input(*track,*model,36000);check(low.valid&&high.valid,"live feature windows valid");
        auto p=model->network.infer(low.current,low.older),q=model->network.infer(high.current,high.older);double response=0;for(size_t k=0;k<lsf::components;++k)response+=std::pow(p[k]-q[k],2);
        check(response>.01,"changing actual PCM changes live neural inference with unchanged playback metadata");
        lsf::MaterialInference selection;auto d=selection.decide(*model,low,{},false,1,0);check(d.frames>0&&d.inputSequence==low.sequence&&d.inputEpoch==low.epoch,"decision is tagged with live input provenance");
        // Exact sample provenance: output is source PCM times the stated crossfade envelope.
        lsf::MaterialPlayer player;check(player.start(track.get(),*model,d),"trained fragment accepted");
        for(size_t f=0;f<d.frames;++f){inAudio=true;auto out=player.next();inAudio=false;double envelope=std::min({1.,double(f)/256,double(d.frames-f)/256});for(size_t c=0;c<2;++c)check(std::abs(out[c]-track->audio[2*(d.start+f)+c]*envelope)<1e-6,"every output sample is traceable to trained stereo material");}
        auto invalid=d;++invalid.start;check(!player.start(track.get(),*model,invalid),"untrained sample range rejected");
        lsf::Track other=*track;check(!player.start(&other,*model,d),"untrained same-length file rejected");
        auto saved=std::move(track->audio);check(!player.start(track.get(),*model,d),"weights cannot sound without trained source PCM");track->audio=std::move(saved);
        // Producer never waits or overwrites unread data when the audio consumer stalls.
        lsf::AudioTap fifo;
        for(size_t n=0;n<lsf::tapFrames*lsf::tapCapacity;++n){inAudio=true;fifo.write(float(n),-float(n));inAudio=false;}
        check(fifo.dropped==lsf::tapFrames,"full lock-free buffer drops a bounded newest block");
        lsf::AudioTapBlock block;uint64_t expected=0;while(fifo.queue.pop(block)){check(block.sequence==expected,"FIFO sequence");check(block.samples[0]==float(expected*lsf::tapFrames),"unread PCM is not overwritten");++expected;}
        check(expected==lsf::tapCapacity-1,"bounded buffer capacity");
        lsf::Queue<lsf::AudioTapBlock,64> concurrent;std::atomic<bool> done{false};
        std::thread producer([&]{lsf::AudioTapBlock b;b.frames=256;for(size_t i=0;i<4096;++i){b.sequence=i;b.samples.fill(float(i));while(!concurrent.push(b))std::this_thread::yield();}done=true;});
        size_t received=0;while(received<4096){if(concurrent.pop(block)){check(block.sequence==received&&block.samples.front()==float(received)&&block.samples.back()==float(received),"concurrent SPSC publication is coherent");++received;}else std::this_thread::yield();}producer.join();check(done,"concurrent producer completed");
        auto gap=std::make_unique<lsf::LiveAnalyzer>();block.epoch=3;block.played=true;block.sequence=0;block.frames=256;block.samples.fill(.1f);for(size_t i=0;i<8;++i){block.sequence=i;gap->accept(block,*model,0);}check(gap->latest.valid,"full real window primes analysis");block.sequence=20;gap->accept(block,*model,0);check(!gap->latest.valid,"dropped input resets context rather than reusing stale features");
        auto idle=std::make_unique<lsf::LiveAnalyzer>();block.epoch=8;block.samples.fill(0);block.played=false;
        for(size_t i=0;i<8;++i){block.sequence=i;idle->accept(block,*model,0);}check(!idle->latest.valid,"idle zero buffers cannot bootstrap inference");
        block.played=true;for(size_t i=8;i<16;++i){block.sequence=i;idle->accept(block,*model,0);}check(idle->latest.valid,"recorded rests are real playing audio, not missing context");
        // Closed-loop end-of-file run using the exact callback tap and inference path.
        lsf::Renderer renderer;renderer.tracks={track.get(),nullptr};renderer.materialModels={model.get(),nullptr};renderer.bridgeMode=lsf::BridgeMode::materialPca;renderer.bridgeArmed=0;renderer.enabled=false;renderer.playDeck(0);
        auto analyzer=std::make_unique<lsf::LiveAnalyzer>();lsf::MaterialInference infer;uint64_t generation=0,next=0,inferences=0,atEof=0;std::vector<lsf::MaterialDecision> trace;
        std::vector<float> audio(12*48000*2);double afterEof=0;size_t samplesAfter=0;
        for(size_t n=0;n<audio.size()/2;n+=256) {
            inAudio=true;renderer.render(audio.data()+2*n,std::min<size_t>(256,audio.size()/2-n));inAudio=false;
            while(renderer.material->taps[0].queue.pop(block)){if(block.epoch==renderer.material->taps[0].epoch.load())analyzer->accept(block,*model,.03);}
            while(renderer.material->taps[1].queue.pop(block)){}
            renderer.material->liveEpoch[0]=analyzer->latest.epoch;renderer.material->liveReady[0]=analyzer->latest.valid;
            if(renderer.bridgeActive==0) {
                auto current=renderer.material->generation.load();if(current!=generation){generation=current;infer={};next=renderer.bridgeFrames.load();}
                if(analyzer->latest.valid&&renderer.bridgeFrames.load()+2400>=next) {
                    auto decision=infer.decide(*model,analyzer->latest,{},true,generation,next);
                    if(renderer.material->decisions.push(decision)){next+=model->fragmentFrames;++inferences;trace.push_back(decision);}
                }
            }
            if(n==4*48000)atEof=inferences;
            if(n>5*48000){check(renderer.positions[0]==track->frames(),"original playhead is at EOF");for(size_t f=0;f<256*2;++f){afterEof+=double(audio[2*n+f])*audio[2*n+f];++samplesAfter;}}
        }
        check(inferences>atEof+8,"inference continues from actually playing generated material after source EOF");
        check(std::sqrt(afterEof/samplesAfter)>.01,"source-only bridge stays audible after original ends");check(renderer.material->invalidDecisions==0,"all live decisions remain in trained material");
        check(allocations==0,"tap, fragment playback and callback allocate nothing");
        std::cout<<"Live PCM response squared "<<response<<"; closed-loop inferences "<<inferences<<"; post-EOF RMS "<<std::sqrt(afterEof/samplesAfter)<<"\n";
        if(argc>=3&&std::string(argv[1])=="--proof") {
            std::filesystem::path dir=argv[2];std::filesystem::create_directories(dir);wav(dir/"trained-source.wav",track->audio);wav(dir/"live-conditioned-material-continuation.wav",audio);
            std::ofstream(dir/"material-model.json")<<lsf::materialReport(*model);std::ofstream csv(dir/"fragment-provenance.csv");csv<<"at_frame,fragment,start_frame,length_frames,input_epoch,input_sequence\n";for(const auto& e:trace)csv<<e.atFrame<<','<<e.fragment<<','<<e.start<<','<<e.frames<<','<<e.inputEpoch<<','<<e.inputSequence<<'\n';
            std::ofstream out(dir/"material-proof.json");out<<"{\"live_pcm_conditioned\":true,\"oscillators\":false,\"midi_synthesis\":false,\"exact_source_sample_provenance_passed\":true,\"missing_pcm_rejected\":true,\"input_audio_response_squared\":"<<response<<",\"closed_loop_inferences\":"<<inferences<<",\"post_eof_rms\":"<<std::sqrt(afterEof/samplesAfter)<<",\"audio_thread_allocations\":"<<allocations<<"}\n";
        }
        if(argc>=3&&std::string(argv[1])=="--device-proof") {
            std::vector<float> captured(8*48000*2);uint64_t count=0,dropped=0,played=0,held=0;double micros=0;float cpu=0;
            {
                auto session=std::make_shared<lsf::Session>();session->tracks[0]=track;session->model=basis;session->materialModels[0]=model;session->smoothingSeconds=.03;
                lsf::Engine engine;engine.install(session,0);engine.renderer.enabled=false;engine.renderer.bridgeMode=lsf::BridgeMode::materialPca;engine.renderer.bridgeArmed=0;engine.renderer.masterDb=-6;
                engine.renderer.captureBuffer=captured.data();engine.renderer.captureCapacity=8*48000;
                auto error=engine.start();check(error.empty(),error.c_str());engine.renderer.playDeck(0);
                bool incomingInstalled=false;
                for(size_t i=0;i<440&&engine.renderer.capturedFrames<8*48000;++i) {
                    std::this_thread::sleep_for(std::chrono::milliseconds(25));cpu=std::max(cpu,engine.renderer.cpu.load());
                    if(i>200&&!incomingInstalled&&engine.renderer.bridgeFrames.load()%model->fragmentFrames>model->fragmentFrames*9/10) {
                        auto incoming=std::make_shared<lsf::Session>(*session);incoming->tracks[1]=std::make_shared<lsf::Track>(*track);
                        engine.install(incoming,1);incomingInstalled=true;
                    }
                }
                check(incomingInstalled,"incoming deck installed during neural continuation");
                check(engine.renderer.capturedFrames==8*48000,"device callback capture completed");count=engine.renderer.material->inferences.load();played=engine.renderer.material->playedFragments.load();held=engine.renderer.material->heldFragments.load();dropped=engine.renderer.material->taps[0].dropped.load();micros=engine.renderer.material->inferenceMicros.load();
                check(count>8&&played>8&&engine.renderer.positions[0]==track->frames(),"actual device closed-loop neural source continuation");engine.renderer.stopBridge();
            }
            std::filesystem::path dir=argv[2];std::filesystem::create_directories(dir);wav(dir/"actual-device-material-continuation.wav",captured);
            std::ofstream out(dir/"device-evidence.json");
            out<<R"({"tap":"post-deck-DSP before DJ gain","inferences":)"<<count
               <<R"(,"played_trained_fragments":)"<<played<<R"(,"trained_hold_fragments":)"<<held<<R"(,"dropped_audio_frames":)"<<dropped
               <<R"(,"latest_inference_us":)"<<micros<<R"(,"max_sampled_callback_cpu":)"<<cpu<<R"(,"oscillators":false})";
            std::cout<<"DEVICE: "<<count<<" inferences, "<<played<<" trained fragments, "<<held<<" trained holds, "<<dropped<<" dropped input frames, "<<micros<<" us, "<<cpu<<"% callback\n";
        }
        std::cout<<"PASS: lock-free playing-audio input, actual PCM neural conditioning, trained-material provenance, no synthetic fallback, EOF feedback, RT allocation guard\n";return 0;
    }catch(const std::exception& e){inAudio=false;std::cerr<<"FAIL: "<<e.what()<<'\n';return 1;}
}
