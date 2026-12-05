#include "Audio.hpp"
#include "Material.hpp"
#import <Foundation/Foundation.h>
#include <algorithm>
#include <chrono>
#include <cstring>
#include <filesystem>
#include <stdexcept>

namespace lsf {
namespace {
void check(OSStatus status,const char* operation) {
    if(status!=noErr) throw std::runtime_error(std::string(operation)+" (CoreAudio "+std::to_string(status)+")");
}
struct File {
    ExtAudioFileRef ref{};
    ~File(){if(ref)ExtAudioFileDispose(ref);}
};
}
std::shared_ptr<Track> decode(const std::string& path) {
    @autoreleasepool {
        File file;
        NSURL* url=[NSURL fileURLWithPath:[NSString stringWithUTF8String:path.c_str()]];
        check(ExtAudioFileOpenURL((__bridge CFURLRef)url,&file.ref),"Open audio file");
        AudioStreamBasicDescription source{};UInt32 size=sizeof(source);
        check(ExtAudioFileGetProperty(file.ref,kExtAudioFileProperty_FileDataFormat,&size,&source),"Read audio format");
        if(source.mChannelsPerFrame<1||source.mChannelsPerFrame>2)
            throw std::runtime_error("Please choose a mono or stereo audio file.");
        if(!std::isfinite(source.mSampleRate)||source.mSampleRate<1) throw std::runtime_error("Invalid file sample rate");
        SInt64 length=0;size=sizeof(length);
        check(ExtAudioFileGetProperty(file.ref,kExtAudioFileProperty_FileLengthFrames,&size,&length),"Read file length");
        constexpr size_t maxFrames=512ull*1024*1024/(2*sizeof(float));
        double estimate=double(length)*rate/source.mSampleRate;
        if(estimate<1||estimate>maxFrames) throw std::runtime_error("File is empty or exceeds the 512 MiB decoded limit per deck (about 23 minutes).");
        const UInt32 channels=source.mChannelsPerFrame;
        AudioStreamBasicDescription client{};
        client.mSampleRate=rate;client.mFormatID=kAudioFormatLinearPCM;
        client.mFormatFlags=kAudioFormatFlagIsFloat|kAudioFormatFlagIsPacked|kAudioFormatFlagsNativeEndian;
        client.mBytesPerPacket=client.mBytesPerFrame=channels*sizeof(float);
        client.mFramesPerPacket=1;client.mChannelsPerFrame=channels;client.mBitsPerChannel=32;
        check(ExtAudioFileSetProperty(file.ref,kExtAudioFileProperty_ClientDataFormat,sizeof(client),&client),"Set local 48 kHz decoder");
        auto track=std::make_shared<Track>();track->name=std::filesystem::path(path).filename().string();
        track->audio.reserve((size_t(estimate)+4096)*2);
        std::array<float,8192> chunk{};
        for(;;) {
            UInt32 frames=4096;
            AudioBufferList buffers{1,{{channels,UInt32(chunk.size()*sizeof(float)),chunk.data()}}};
            check(ExtAudioFileRead(file.ref,&frames,&buffers),"Decode audio");
            if(!frames)break;
            if(track->frames()+frames>maxFrames) throw std::runtime_error("Decoded audio exceeds memory limit");
            for(UInt32 n=0;n<frames;++n) for(UInt32 c=0;c<2;++c) {
                float v=chunk[n*channels+(channels==1 ? 0 : c)];
                track->audio.push_back(std::isfinite(v)?std::clamp(v,-16.f,16.f):0.f);
            }
        }
        if(!track->frames())throw std::runtime_error("The decoder returned no audio");
        return track;
    }
}
std::shared_ptr<Session> prepareSession(std::shared_ptr<const Session> previous,
                                      std::shared_ptr<Track> track,int deck,double smoothing,bool neuralTraining,double neuralBpm) {
    auto s=std::make_shared<Session>();s->tracks=previous->tracks;
    s->tracks[deck]=track;s->smoothingSeconds=smoothing;
    try {
        analyse(*track,smoothing);
        const bool paired=s->tracks[0]&&s->tracks[1];
        s->model=paired?fit(*s->tracks[0],*s->tracks[1]):fit(*track,*track);s->ready=paired&&s->model.retained>0;
        s->status=s->ready ? "Shared PCA frozen. Output position is estimated; band-energy controller active."
            : s->model.retained?"Source-only PCA ready. Load the other deck for a shared two-track model."
                              :"No varying features: latent modulation bypassed. Conventional playback available.";
        for(size_t d=0;d<2;++d) {
            if(!s->tracks[d])continue;
            s->paths[d].reserve(s->tracks[d]->observations.size());
            for(const auto& obs:s->tracks[d]->observations)s->paths[d].push_back(s->model.project(obs.x));
        }
    } catch(const std::exception& e) {
        s->ready=false;s->status=std::string("Analysis unavailable; conventional playback ready. ")+e.what();
    }
    if(neuralTraining&&s->model.retained) {
        try {
            for(size_t d=0;d<2;++d)if(s->tracks[d])s->materialModels[d]=trainMaterial(*s->tracks[d],s->model,neuralBpm);
            bool any=false;for(const auto& model:s->materialModels)any=any||(model&&model->ready);
            s->status=any?std::string(s->ready?"Shared PCA":"Source-only PCA")+" + trained source-fragment network ready. Play the source to prime live inference."
                         :"PCA ready; no usable source-fragment training signal. Conventional and granular modes remain available.";
        } catch(const std::exception& e) {s->status+=std::string(" Neural training unavailable: ")+e.what();}
    }
    return s;
}
Engine::Engine() {
    controller=std::thread([this]{
        std::array<std::unique_ptr<LiveAnalyzer>,2> analyzer{std::make_unique<LiveAnalyzer>(),std::make_unique<LiveAnalyzer>()};
        MaterialInference inference;uint64_t generation=0,nextEvent=0;const Session* observedSession=nullptr;
        while(!quit.load()) {
            {
                std::lock_guard guard(mutex);
                if(observedSession!=session.get()) {
                    for(size_t d=0;d<2;++d){analyzer[d]->reset(renderer.material->taps[d].epoch.load());renderer.material->liveReady[d].store(false);}
                    observedSession=session.get();
                }
                for(size_t d=0;d<2;++d) {
                    auto& tap=renderer.material->taps[d];AudioTapBlock block;
                    for(size_t n=0;n<16;++n) {
                        if(!tap.queue.pop(block))break;
                        tap.consumed.fetch_add(block.frames);
                        if(block.epoch!=tap.epoch.load()||!session->materialModels[d])continue;
                        analyzer[d]->accept(block,*session->materialModels[d],session->smoothingSeconds);
                    }
                    const auto& live=analyzer[d]->latest;
                    const bool valid=live.valid&&live.epoch==tap.epoch.load();
                    renderer.material->liveEpoch[d].store(live.epoch);
                    renderer.material->liveReady[d].store(valid);
                    renderer.material->liveRmsDb[d].store(valid?float(live.features[0]):-120.f);
                }
                const int source=renderer.bridgeActive.load();
                const double a=(source==0?renderer.bridgeReadFrame.load():renderer.positions[0].load())/rate;
                const double b=(source==1?renderer.bridgeReadFrame.load():renderer.positions[1].load())/rate;
                display=control(*session,a,b,renderer.dj.load(),latent.load(),excursion.load(),depth.load(),renderer.enabled.load(),
                    source==0||renderer.deckStates[0].load()==DeckState::playing,
                    source==1||renderer.deckStates[1].load()==DeckState::playing);
                if(analyzer[0]->latest.valid)display.a=session->model.project(analyzer[0]->latest.features);
                if(analyzer[1]->latest.valid)display.b=session->model.project(analyzer[1]->latest.features);
                renderer.queue.push(display.parameters);
                if(source>=0&&renderer.bridgeRunningMode.load()!=BridgeMode::granular&&session->materialModels[source]) {
                    const auto& model=*session->materialModels[source];const auto& live=analyzer[source]->latest;
                    const uint64_t currentGeneration=renderer.material->generation.load(),elapsed=renderer.bridgeFrames.load();
                    if(currentGeneration!=generation) {
                        inference={};generation=currentGeneration;
                        nextEvent=elapsed?((elapsed+uint64_t(.05*rate)+model.fragmentFrames-1)/model.fragmentFrames)*model.fragmentFrames:0;
                    }
                    Latent target=display.target;
                    if(!session->ready)for(size_t k=0;k<components;++k)target[k]=std::lerp(display.a[k],display.b[k],latent.load());
                    if(model.ready&&live.valid&&live.epoch==renderer.material->taps[source].epoch.load()&&
                       elapsed+uint64_t(.05*rate)>=nextEvent&&!renderer.bridgePaused.load()) {
                        const auto started=std::chrono::steady_clock::now();
                        auto decision=inference.decide(model,live,target,renderer.bridgeRunningMode.load()==BridgeMode::materialPca,generation,nextEvent);
                        if(decision.frames&&renderer.material->decisions.push(decision)) {
                            nextEvent+=model.fragmentFrames;renderer.material->inferences.fetch_add(1);
                            renderer.material->inputSequence.store(live.sequence);renderer.material->inputEpoch.store(live.epoch);
                            renderer.material->inferenceMicros.store(std::chrono::duration<double,std::micro>(std::chrono::steady_clock::now()-started).count());
                        }
                    }
                    display.target=target;
                    if(live.valid)display.estimated=model.basis.project(live.features);
                }
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
    });
}

OSStatus Engine::callback(void* context,AudioUnitRenderActionFlags*,const AudioTimeStamp*,UInt32,UInt32 frames,AudioBufferList* data) {
    auto& e=*static_cast<Engine*>(context);
    e.callbacks.fetch_add(1,std::memory_order_acq_rel);
    if(e.rendering.load(std::memory_order_acquire)&&data->mNumberBuffers==1&&data->mBuffers[0].mData&&
       data->mBuffers[0].mDataByteSize>=frames*2*sizeof(float)) {
        e.renderer.render(static_cast<float*>(data->mBuffers[0].mData),frames);
    } else {
        for(UInt32 i=0;i<data->mNumberBuffers;++i)if(data->mBuffers[i].mData)
            std::memset(data->mBuffers[i].mData,0,data->mBuffers[i].mDataByteSize);
    }
    e.callbacks.fetch_sub(1,std::memory_order_release);
    return noErr;
}
std::string Engine::start() {
    try {
        if(!unit) {
            AudioComponentDescription desc{kAudioUnitType_Output,kAudioUnitSubType_DefaultOutput,kAudioUnitManufacturer_Apple,0,0};
            AudioComponent component=AudioComponentFindNext(nullptr,&desc);
            if(!component)throw std::runtime_error("Default audio output component unavailable");
            check(AudioComponentInstanceNew(component,&unit),"Create output");
            AudioStreamBasicDescription format{};
            format.mSampleRate=rate;format.mFormatID=kAudioFormatLinearPCM;
            format.mFormatFlags=kAudioFormatFlagIsFloat|kAudioFormatFlagIsPacked|kAudioFormatFlagsNativeEndian;
            format.mBytesPerPacket=format.mBytesPerFrame=2*sizeof(float);format.mFramesPerPacket=1;
            format.mChannelsPerFrame=2;format.mBitsPerChannel=32;
            check(AudioUnitSetProperty(unit,kAudioUnitProperty_StreamFormat,kAudioUnitScope_Input,0,&format,sizeof(format)),"Set output format");
            AURenderCallbackStruct cb{callback,this};
            check(AudioUnitSetProperty(unit,kAudioUnitProperty_SetRenderCallback,kAudioUnitScope_Input,0,&cb,sizeof(cb)),"Set output callback");
            check(AudioUnitInitialize(unit),"Initialize output");
        }
        rendering.store(true,std::memory_order_release);
        check(AudioOutputUnitStart(unit),"Start output");return {};
    } catch(const std::exception& e) {
        stop();
        if(unit){AudioComponentInstanceDispose(unit);unit=nullptr;}
        return e.what();
    }
}
void Engine::stop() {
    rendering.store(false,std::memory_order_release);
    if(unit)AudioOutputUnitStop(unit);
    while(callbacks.load(std::memory_order_acquire))std::this_thread::yield();
}
Engine::~Engine() {
    quit.store(true);if(controller.joinable())controller.join();stop();
    if(unit){AudioUnitUninitialize(unit);AudioComponentInstanceDispose(unit);}
}
void Engine::install(std::shared_ptr<const Session> s,int deck) {
    const bool wasRunning=rendering.load();stop();
    // Publish ownership and raw audio pointers while the callback is drained. Retired
    // buffers are destroyed here on the GUI thread, never from the audio callback.
    {
        std::lock_guard guard(mutex);
        renderer.tracks={s->tracks[0].get(),s->tracks[1].get()};
        renderer.materialModels={s->materialModels[0].get(),s->materialModels[1].get()};
        renderer.positions[deck].store(0);renderer.seeks[deck].store(UINT64_MAX);
        for(auto& ch:renderer.filters[deck])for(auto& f:ch)f.reset();
        renderer.last[deck]={};renderer.seekRamp[deck]=0;renderer.wet=0;renderer.transport[deck]=0;
        renderer.deckStates[deck].store(DeckState::stopped);
        // Loading the incoming deck must preserve an active outgoing bridge.
        if(renderer.bridge.source&&(renderer.bridge.deck==deck||
           renderer.bridge.source!=renderer.tracks[renderer.bridge.deck])) {
            renderer.bridge.reset();renderer.material->player.reset();renderer.material->ready=false;renderer.bridgeGain=0;renderer.bridgeEnding=false;
            renderer.bridgeActive.store(-1);renderer.bridgeFrames.store(0);
        }
        Parameters retired;
        for(size_t i=0;i<7;++i)if(!renderer.queue.pop(retired))break;
        MaterialDecision oldPacket;
        for(size_t i=0;i<7;++i)if(!renderer.material->decisions.pop(oldPacket))break;
        renderer.material->hasPending=false;renderer.material->generation.fetch_add(1);
        renderer.material->taps[deck].discontinuity();renderer.material->liveReady[deck].store(false);
        renderer.desired={};
        session=std::move(s);display={};
    }
    if(wasRunning)start();
}
std::shared_ptr<const Session> Engine::snapshot() const {std::lock_guard guard(mutex);return session;}
Control Engine::current() const {std::lock_guard guard(mutex);return display;}
} // namespace lsf
