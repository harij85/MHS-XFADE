#include "Audio.hpp"
#include "Neural.hpp"
#include "Musical.hpp"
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
            for(size_t d=0;d<2;++d)if(s->tracks[d])s->neuralModels[d]=trainNeural(*s->tracks[d],s->model,neuralBpm);
            bool any=false;for(const auto& model:s->neuralModels)any=any||(model&&model->ready);
            s->status=any?std::string(s->ready?"Shared PCA":"Source-only PCA")+" + locally trained neural decoder / event model ready. Generated output is estimated."
                         :"PCA ready; no usable neural training signal. Conventional and granular modes remain available.";
        } catch(const std::exception& e) {s->status+=std::string(" Neural training unavailable: ")+e.what();}
    }
    return s;
}
Engine::Engine() {
    controller=std::thread([this]{
        NeuralComposer composer;MelodyComposer melody;CompositionEvidence lastEvent;bool haveEvent=false;uint64_t generation=0,nextEvent=0;
        const Session* composerSession=nullptr;
        while(!quit.load()) {
            {
                std::lock_guard guard(mutex);
                const int bridgeDeck=renderer.bridgeActive.load();
                const double a=(bridgeDeck==0?renderer.bridgeReadFrame.load():renderer.positions[0].load())/rate;
                const double b=(bridgeDeck==1?renderer.bridgeReadFrame.load():renderer.positions[1].load())/rate;
                display=control(*session,a,b,renderer.dj.load(),latent.load(),excursion.load(),depth.load(),renderer.enabled.load(),
                    bridgeDeck==0||renderer.deckStates[0].load()==DeckState::playing,
                    bridgeDeck==1||renderer.deckStates[1].load()==DeckState::playing);
                if(!session->ready&&session->model.retained) {
                    if(session->tracks[0])display.a=session->model.project(featuresAt(*session->tracks[0],a));
                    if(session->tracks[1])display.b=session->model.project(featuresAt(*session->tracks[1],b));
                    display.target=session->tracks[0]?display.a:display.b;
                    display.estimated=display.target;
                }
                renderer.queue.push(display.parameters); // a full queue drops this update, never blocks
                const auto mode=renderer.bridgeRunningMode.load();
                if(bridgeDeck>=0&&mode!=BridgeMode::granular&&session->neuralModels[bridgeDeck]) {
                    const auto& model=*session->neuralModels[bridgeDeck];
                    const uint64_t currentGeneration=renderer.neural->generation.load(),elapsed=renderer.bridgeFrames.load();
                    if(currentGeneration!=generation||composerSession!=session.get()) {
                        composer={};if(model.musical)melody.prime(*model.musical,renderer.bridgeReadFrame.load());haveEvent=false;generation=currentGeneration;nextEvent=elapsed;composerSession=session.get();
                        if(mode>=BridgeMode::melodyNeural&&elapsed) {
                            const auto step=uint64_t(rate*60/std::clamp(renderer.bridgeBpm.load(),60.,180.)/4);
                            nextEvent=((elapsed+uint64_t(.05*rate)+step-1)/step)*step;
                        }
                    }
                    Latent target=display.target;
                    if(model.ready&&!session->ready) {
                        const auto order=std::minmax_element(model.palette.begin(),model.palette.end(),[](const auto& x,const auto& y){return x.renderedPosition[0]<y.renderedPosition[0];});
                        for(size_t k=0;k<components;++k)target[k]=std::lerp(order.first->renderedPosition[k],order.second->renderedPosition[k],latent.load());
                    }
                    if(model.ready&&elapsed+(mode>=BridgeMode::melodyNeural?uint64_t(.05*rate):0)>=nextEvent&&!renderer.bridgePaused.load()) {
                        const auto started=std::chrono::steady_clock::now();
                        if(mode>=BridgeMode::melodyNeural&&model.musical&&model.musical->ready) {
                            const auto note=melody.next(*model.musical,model,target,mode==BridgeMode::melodyPca);
                            auto packet=musicalParameters(model,note,generation,renderer.bridgeBpm.load());packet.atFrame=nextEvent;
                            if(renderer.neural->musical->queue.push(packet)) {
                                // Schedule against the ideal musical clock, not the late worker wake-up.
                                nextEvent+=uint64_t(rate*60/std::clamp(renderer.bridgeBpm.load(),60.,180.)/4);
                                renderer.neural->inferences.fetch_add(1);renderer.bridgeReadFrame.store(note.sourceFrame);
                                renderer.neural->inferenceMicros.store(std::chrono::duration<double,std::micro>(std::chrono::steady_clock::now()-started).count());
                            }
                        } else {
                        const auto event=composer.next(model,target,mode==BridgeMode::neuralPca);
                        NeuralParameters packet;packet.generation=generation;packet.event=event.event;
                        packet.amplitudes=model.amplitudes(event.chosen);packet.sourceFrame=model.palette[event.paletteIndex].sourceFrame;
                        if(renderer.neural->queue.push(packet)) {
                            lastEvent=event;haveEvent=true;
                            nextEvent=elapsed+uint64_t(rate*60/std::clamp(renderer.bridgeBpm.load(),60.,180.)/2*event.durationSteps);
                            renderer.neural->inferences.fetch_add(1);renderer.neural->selectedEvent.store(event.paletteIndex);
                            renderer.neural->targetDistance.store(event.targetDistance);
                            renderer.neural->inferenceMicros.store(std::chrono::duration<double,std::micro>(std::chrono::steady_clock::now()-started).count());
                        }
                        }
                    }
                    display.target=target;
                    if(haveEvent) {
                        display.estimated=lastEvent.renderedPosition;display.error=0;
                        auto actual=model.encode(lastEvent.renderedPosition),wanted=model.encode(target);
                        for(size_t k=0;k<model.basis.retained;++k)display.error+=std::pow(actual[k]-wanted[k],2);
                        display.error=std::sqrt(display.error);
                    }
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
        renderer.neuralModels={s->neuralModels[0].get(),s->neuralModels[1].get()};
        renderer.positions[deck].store(0);renderer.seeks[deck].store(UINT64_MAX);
        for(auto& ch:renderer.filters[deck])for(auto& f:ch)f.reset();
        renderer.last[deck]={};renderer.seekRamp[deck]=0;renderer.wet=0;renderer.transport[deck]=0;
        renderer.deckStates[deck].store(DeckState::stopped);
        // Loading the incoming deck must preserve an active outgoing bridge.
        if(renderer.bridge.source&&(renderer.bridge.deck==deck||
           renderer.bridge.source!=renderer.tracks[renderer.bridge.deck])) {
            renderer.bridge.reset();renderer.bridgeGain=0;renderer.bridgeEnding=false;
            renderer.bridgeActive.store(-1);renderer.bridgeFrames.store(0);
        }
        Parameters retired;
        for(size_t i=0;i<7;++i)if(!renderer.queue.pop(retired))break;
        NeuralParameters oldPacket;
        for(size_t i=0;i<7;++i)if(!renderer.neural->queue.pop(oldPacket))break;
        MusicalParameters oldNote;
        for(size_t i=0;i<7;++i)if(!renderer.neural->musical->queue.pop(oldNote))break;
        renderer.neural->generation.fetch_add(1);
        renderer.desired={};
        session=std::move(s);display={};
    }
    if(wasRunning)start();
}
std::shared_ptr<const Session> Engine::snapshot() const {std::lock_guard guard(mutex);return session;}
Control Engine::current() const {std::lock_guard guard(mutex);return display;}
} // namespace lsf
