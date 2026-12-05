#include "Audio.hpp"
#include "Musical.hpp"
#include <algorithm>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <new>
#include <numbers>
#include <set>
#include <thread>

namespace {
thread_local bool inAudio=false;thread_local size_t allocations=0;
void* allocation(size_t n){if(inAudio)++allocations;if(void* p=std::malloc(n?n:1))return p;throw std::bad_alloc();}
void check(bool condition,const char* message){if(!condition)throw std::runtime_error(message);}
constexpr std::array<int,32> melody{60,63,67,72,70,67,63,62,60,63,65,67,63,62,60,-1,67,70,72,75,74,72,70,67,68,67,65,63,62,63,60,-1};
lsf::Track source(int transpose=0) {
    lsf::Track track;track.name="synthetic-C-minor-source-melody-120bpm";track.audio.resize(size_t(8*lsf::rate)*2);
    for(size_t n=0;n<track.frames();++n) {
        double seconds=n/lsf::rate;size_t step=size_t(seconds/.25);int note=melody[step%melody.size()];if(note>=0)note+=transpose;
        double age=std::fmod(seconds,.25),envelope=std::min(1.,age/.008)*std::min(1.,(.25-age)/.02)*std::exp(-3*age);
        double f=440*std::pow(2.,(note-69)/12.);
        float value=note<0?0:float(envelope*(.21*std::sin(2*std::numbers::pi*f*seconds)+.07*std::sin(4*std::numbers::pi*f*seconds)+.025*std::sin(6*std::numbers::pi*f*seconds)));
        track.audio[2*n]=track.audio[2*n+1]=value;
    }
    lsf::analyse(track,.03);return track;
}
void wav(const std::filesystem::path& path,const std::vector<float>& samples){std::ofstream out(path,std::ios::binary);auto u32=[&](uint32_t n){out.write(reinterpret_cast<const char*>(&n),4);};auto u16=[&](uint16_t n){out.write(reinterpret_cast<const char*>(&n),2);};out.write("RIFF",4);u32(uint32_t(samples.size()*4+36));out.write("WAVEfmt ",8);u32(16);u16(3);u16(2);u32(48000);u32(384000);u16(8);u16(32);out.write("data",4);u32(uint32_t(samples.size()*4));out.write(reinterpret_cast<const char*>(samples.data()),std::streamsize(samples.size()*4));check(out.good(),"write musical audio");}
struct Render {
    std::vector<float> audio;
    std::vector<lsf::MusicalEvent> events;
    size_t attacks{},changes{},rests{},unique{};
    double rms{},elapsedMs{};
};
Render render(const lsf::NeuralModel& neural,const lsf::MusicalModel& model,double seconds,bool pca=true) {
    Render result;result.audio.resize(size_t(seconds*lsf::rate)*2);lsf::MelodyComposer composer;composer.prime(model,model.sourceEnd);lsf::MusicalSynth synth;
    uint64_t next=0;int previous=-1;std::set<int> notes;
    auto start=std::chrono::steady_clock::now();
    for(size_t n=0;n<result.audio.size()/2;++n) {
        if(n>=next) {
            lsf::Latent target{};for(size_t k=0;k<lsf::components;++k)target[k]=std::sin(2*std::numbers::pi*n/(8*lsf::rate))*std::sqrt(neural.basis.eigenvalues[k]);
            auto event=composer.next(model,neural,target,pca);auto packet=lsf::musicalParameters(neural,event,1,120);synth.set(packet);result.events.push_back(event);
            if(event.attack){++result.attacks;notes.insert(event.midi);if(previous>=0&&event.midi!=previous)++result.changes;previous=event.midi;}
            if(event.rest)++result.rests;
            next+=uint64_t(lsf::rate*60/120/4);
        }
        inAudio=true;float value=synth.next();inAudio=false;
        check(std::isfinite(value)&&std::abs(value)<=.901,"finite bounded musical synthesis");
        result.audio[2*n]=result.audio[2*n+1]=value;result.rms+=value*value;
    }
    result.rms=std::sqrt(result.rms/(result.audio.size()/2));result.unique=notes.size();result.elapsedMs=std::chrono::duration<double,std::milli>(std::chrono::steady_clock::now()-start).count();return result;
}
void midi(const std::filesystem::path& path,const Render& render) {
    // Standard MIDI type 0: 120 BPM, 480 PPQ, note grid at 120 ticks per sixteenth.
    std::vector<uint8_t> data;
    auto variable=[&](uint32_t n){uint8_t bytes[4];size_t count=0;bytes[count++]=uint8_t(n&127);while((n>>=7))bytes[count++]=uint8_t((n&127)|128);while(count)data.push_back(bytes[--count]);};
    auto event=[&](uint32_t delta,uint8_t a,uint8_t b,uint8_t c){variable(delta);data.push_back(a);data.push_back(b);data.push_back(c);};
    data={0,0xff,0x51,3,7,0xa1,0x20};int sounding=-1;uint32_t lastTime=0;
    for(size_t i=0;i<render.events.size();++i){const auto& e=render.events[i];uint32_t time=uint32_t(i*120);if(e.attack||e.rest){if(sounding>=0){event(time-lastTime,0x80,uint8_t(sounding),0);lastTime=time;sounding=-1;}if(e.attack){event(time-lastTime,0x90,uint8_t(e.midi),uint8_t(e.velocity*110));lastTime=time;sounding=e.midi;}}}
    uint32_t end=uint32_t(render.events.size()*120);if(sounding>=0){event(end-lastTime,0x80,uint8_t(sounding),0);lastTime=end;}variable(end-lastTime);data.insert(data.end(),{0xff,0x2f,0});
    std::ofstream out(path,std::ios::binary);out.write("MThd",4);const uint8_t header[]{0,0,0,6,0,0,0,1,1,0xe0};out.write(reinterpret_cast<const char*>(header),10);out.write("MTrk",4);uint32_t size=uint32_t(data.size());for(int shift=24;shift>=0;shift-=8)out.put(char(size>>shift));out.write(reinterpret_cast<const char*>(data.data()),std::streamsize(data.size()));
}
}
void* operator new(size_t n){return allocation(n);}void* operator new[](size_t n){return allocation(n);}void operator delete(void* p)noexcept{std::free(p);}void operator delete[](void* p)noexcept{std::free(p);}void operator delete(void* p,size_t)noexcept{std::free(p);}void operator delete[](void* p,size_t)noexcept{std::free(p);}
int main(int argc,char** argv) {
    try {
        auto track=source();auto basis=lsf::fit(track,track);auto neural=lsf::trainNeural(track,basis,120);check(neural->musical&&neural->musical->ready,"melody network ready");const auto& model=*neural->musical;
        std::cout<<"Extracted notes "<<model.extractedAttacks<<", pitches "<<model.uniquePitches<<", voiced "<<model.voicedFraction<<", cross entropy "<<model.initialCrossEntropy<<" -> "<<model.trainedCrossEntropy<<'\n';
        check(model.trainedCrossEntropy<model.initialCrossEntropy*.3,"neural note predictor learns source phrase");
        auto music=render(*neural,model,24);
        std::cout<<"Generated attacks "<<music.attacks<<", pitch changes "<<music.changes<<", unique pitches "<<music.unique<<", rests "<<music.rests<<", RMS "<<music.rms<<'\n';
        check(music.attacks>=32&&music.changes>=24&&music.unique>=5,"audible movement: note attacks and changing melody");check(music.rms>.01,"audible musical continuation");check(allocations==0,"musical callback allocation guard");
        lsf::MusicalModel ablated=model;ablated.network.weights.fill(0);auto noNetwork=render(*neural,ablated,24);
        size_t different=0;for(size_t i=0;i<music.events.size();++i)if(music.events[i].midi!=noNetwork.events[i].midi||music.events[i].attack!=noNetwork.events[i].attack)++different;
        check(different>music.events.size()/4,"neural weights determine melody and onset sequence");
        // Compare to the source pitch sequence at the same step grid; learnable repeats are intentional.
        size_t sourceAgreement=0;for(size_t i=0;i<64;++i){const auto& event=music.events[i];int expected=melody[(i/2)%melody.size()];if(event.midi==expected||(expected<0&&event.rest))++sourceAgreement;}
        std::cout<<"First phrase source-pitch agreement "<<sourceAgreement<<"/64; weight-ablation changes "<<different<<'\n';
        check(sourceAgreement>=54,"recognizable continuation agrees with source notes and rests");
        auto transposedSource=source(5);auto transposedBasis=lsf::fit(transposedSource,transposedSource);
        auto transposedNeural=lsf::trainNeural(transposedSource,transposedBasis,120);
        check(transposedNeural->musical&&transposedNeural->musical->ready,"second-source model ready");
        auto transposedMusic=render(*transposedNeural,*transposedNeural->musical,8);
        size_t transposedAgreement=0;for(size_t i=0;i<64;++i){int expected=melody[(i/2)%melody.size()];if(expected>=0)expected+=5;const auto& e=transposedMusic.events[i];if(e.midi==expected||(expected<0&&e.rest))++transposedAgreement;}
        check(transposedAgreement>=54,"source change changes learned generated melody (not a preset score)");
        std::cout<<"Second-source transposed-pitch agreement "<<transposedAgreement<<"/64\n";
        if(argc>=3&&std::string(argv[1])=="--proof") {
            std::filesystem::path dir=argv[2];std::filesystem::create_directories(dir);
            wav(dir/"transposed-source-melody.wav",transposedSource.audio);wav(dir/"transposed-neural-continuation.wav",transposedMusic.audio);
            wav(dir/"source-melody.wav",track.audio);wav(dir/"neural-melody-continuation.wav",music.audio);wav(dir/"note-network-ablated.wav",noNetwork.audio);
            std::vector<float> joined=track.audio;joined.insert(joined.end(),music.audio.begin(),music.audio.end());wav(dir/"source-then-neural-continuation.wav",joined);
            midi(dir/"neural-melody-continuation.mid",music);
            std::ofstream events(dir/"notes.csv");events<<"sixteenth_step,midi,attack,rest,velocity,neural_probability\n";for(const auto& e:music.events)events<<e.step<<','<<e.midi<<','<<e.attack<<','<<e.rest<<','<<e.velocity<<','<<e.neuralProbability<<'\n';
            std::ofstream(dir/"melody-model.json")<<lsf::musicalReport(model);
            std::ofstream report(dir/"musicality-evidence.json");report<<"{\"synthetic_source\":true,\"bpm\":120,\"source_seconds\":8,\"generated_seconds\":24,\"note_attacks\":"<<music.attacks<<",\"pitch_changes\":"<<music.changes<<",\"unique_pitches\":"<<music.unique<<",\"rests\":"<<music.rests<<",\"source_pitch_agreement_first_64_steps\":"<<sourceAgreement<<",\"ablation_changed_steps\":"<<different<<",\"subjective_musicality_proven\":false,\"render_ms\":"<<music.elapsedMs<<"}\n";
        }
        if((argc==2&&std::string(argv[1])=="--device-smoke")||(argc>=3&&std::string(argv[1])=="--device-proof")) {
            const bool capture=std::string(argv[1])=="--device-proof";
            const size_t frames=size_t((capture?8:4)*lsf::rate);
            std::vector<float> recorded(frames*2);
            uint64_t attacks=0,late=0,maxLate=0,inferences=0;float peak=0,cpu=0;double micros=0;
            {
                auto session=std::make_shared<lsf::Session>();auto detached=std::make_shared<lsf::Track>(track);detached->audio.clear();
                session->tracks[0]=detached;session->model=basis;session->neuralModels[0]=neural;
                lsf::Engine engine;engine.install(session,0);engine.renderer.bridgeMode=lsf::BridgeMode::melodyPca;engine.renderer.enabled=false;engine.renderer.masterDb=capture?-6:-24;
                if(capture){engine.renderer.captureBuffer=recorded.data();engine.renderer.captureCapacity=frames;}
                auto error=engine.start();check(error.empty(),error.c_str());engine.renderer.generateBridge(0);
                bool installed=false;
                for(size_t i=0;i<(capture?400:160);++i) {
                    std::this_thread::sleep_for(std::chrono::milliseconds(25));peak=std::max(peak,engine.renderer.peak.load());cpu=std::max(cpu,engine.renderer.cpu.load());
                    if(capture&&i==140&&!installed) {
                        auto incoming=std::make_shared<lsf::Session>(*session);incoming->tracks[1]=std::make_shared<lsf::Track>(transposedSource);
                        engine.install(incoming,1);installed=true;
                    }
                    if(capture&&engine.renderer.capturedFrames>=frames)break;
                }
                attacks=engine.renderer.neural->musical->attacks.load();late=engine.renderer.neural->musical->lateNotes.load();maxLate=engine.renderer.neural->musical->maximumLateness.load();
                micros=engine.renderer.neural->inferenceMicros.load();inferences=engine.renderer.neural->inferences.load();
                if(capture)check(engine.renderer.capturedFrames==frames,"live callback capture filled");
                engine.renderer.stopBridge();
            } // AudioUnit drained before reading capture storage.
            std::cout<<"LIVE: note attacks "<<attacks<<", late notes "<<late<<", max lateness samples "<<maxLate<<", inference us "<<micros<<", max sampled CPU "<<cpu<<"%\n";
            check(peak>.001&&attacks>=6,"live neural melody without source PCM on audio device");check(late==0,"sample-clock scheduled notes are not late in device smoke");
            if(capture) {
                std::filesystem::path dir=argv[2];std::filesystem::create_directories(dir);wav(dir/"live-neural-callback-capture.wav",recorded);
                std::vector<float> joined=track.audio;for(auto& sample:joined)sample*=.501187f;
                joined.insert(joined.end(),recorded.begin(),recorded.end());wav(dir/"source-then-live-neural.wav",joined);
                std::ofstream report(dir/"real-time-evidence.json");report<<"{\"source_pcm_detached\":true,\"capture\":\"live AudioUnit render callback; not speaker loopback\",\"capture_seconds\":8,\"device_inferences\":"<<inferences<<",\"device_note_attacks\":"<<attacks<<",\"late_notes\":"<<late<<",\"max_lateness_samples\":"<<maxLate<<",\"latest_inference_microseconds\":"<<micros<<",\"max_sampled_callback_cpu_percent\":"<<cpu<<"}\n";
            }
        }
        std::cout<<"PASS: learned source-note continuation, neural weight ablation, melodic/rhythmic movement, MIDI evidence, allocation guard\n";return 0;
    }catch(const std::exception& e){inAudio=false;std::cerr<<"FAIL: "<<e.what()<<'\n';return 1;}
}
