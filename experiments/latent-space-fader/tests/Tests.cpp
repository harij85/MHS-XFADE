#include "Audio.hpp"
#include <algorithm>
#include <cstdlib>
#include <chrono>
#include <thread>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <new>
#include <numbers>
#include <stdexcept>

namespace {
thread_local bool audioThread=false;
thread_local size_t audioAllocations=0;
void* allocate(size_t n) {if(audioThread)++audioAllocations;if(void* p=std::malloc(n?n:1))return p;throw std::bad_alloc();}
void require(bool condition,const char* what) {if(!condition)throw std::runtime_error(what);}
bool near(double a,double b,double eps=1e-7){return std::abs(a-b)<eps;}
std::shared_ptr<lsf::Track> signal(bool bright,double seconds=3) {
    auto t=std::make_shared<lsf::Track>();t->name=bright?"synthetic-bright":"synthetic-bass";
    t->audio.resize(size_t(seconds*lsf::rate)*2);
    for(size_t n=0;n<t->frames();++n) {
        double sec=n/lsf::rate,envelope=.65+.3*std::sin(2*std::numbers::pi*sec*1.5);
        double x=envelope*(.21*std::sin(2*std::numbers::pi*(bright?4000:80)*sec)+
                           .07*std::sin(2*std::numbers::pi*700*sec));
        t->audio[2*n]=float(x);t->audio[2*n+1]=float(x*.95);
    }
    lsf::analyse(*t,.05);return t;
}
void writeWav(const std::filesystem::path& path,const std::vector<float>& samples) {
    std::ofstream out(path,std::ios::binary);
    auto u32=[&](uint32_t v){out.write(reinterpret_cast<const char*>(&v),4);};
    auto u16=[&](uint16_t v){out.write(reinterpret_cast<const char*>(&v),2);};
    uint32_t bytes=uint32_t(samples.size()*sizeof(float));
    out.write("RIFF",4);u32(36+bytes);out.write("WAVEfmt ",8);u32(16);u16(3);u16(2);
    u32(48000);u32(48000*8);u16(8);u16(32);out.write("data",4);u32(bytes);
    out.write(reinterpret_cast<const char*>(samples.data()),bytes);require(out.good(),"write fixture");
}
std::shared_ptr<lsf::Track> music(bool incoming) {
    auto t=std::make_shared<lsf::Track>();t->name=incoming?"synthetic-incoming-music":"synthetic-outgoing-music";
    t->audio.resize(size_t(4*lsf::rate)*2);
    constexpr double notes[8]={130.81,155.56,196.,233.08,196.,155.56,174.61,116.54};
    uint32_t noise=42;
    for(size_t n=0;n<t->frames();++n) {
        const double seconds=n/lsf::rate,beat=std::fmod(seconds,.5),pulse=std::fmod(seconds,.25);
        const double hz=notes[size_t(seconds*2)%8]*(incoming?1.5:1.);
        noise^=noise<<13;noise^=noise>>17;noise^=noise<<5;
        const double hiss=(double(noise)/UINT32_MAX*2-1)*.06*std::exp(-90*pulse);
        const double tone=.19*std::sin(2*std::numbers::pi*hz*seconds)*std::exp(-5*beat);
        const double kick=.18*std::sin(2*std::numbers::pi*55*seconds)*std::exp(-30*beat);
        t->audio[2*n]=float(tone+kick+hiss);t->audio[2*n+1]=float(tone+kick-.7*hiss);
    }
    lsf::analyse(*t);return t;
}
std::vector<float> bridgeProof(const lsf::Track& outgoing,const lsf::Track& incoming,bool useBridge) {
    lsf::Renderer r;r.tracks={&outgoing,&incoming};r.enabled=false;r.playDeck(0);
    if(useBridge)r.bridgeArmed=0;
    const size_t frames=size_t(14*lsf::rate);std::vector<float> out(frames*2);
    bool started=false,released=false;
    for(size_t n=0;n<frames;n+=256) {
        double seconds=n/lsf::rate;
        if(seconds>=10&&!started){r.playDeck(1);started=true;}
        if(started)r.dj=std::clamp((seconds-10)/2,0.,1.);
        if(seconds>=12&&!released){r.stopBridge();released=true;}
        audioThread=true;r.render(out.data()+2*n,std::min<size_t>(256,frames-n));audioThread=false;
        if(seconds>5&&seconds<9) {
            require(r.positions[0]==outgoing.frames(),"outgoing file ended during bridge");
            require(r.positions[1]==0,"incoming stays stopped until Play");
            if(useBridge)require(r.bridgeActive==0,"bridge persists beyond outgoing EOF");
        }
    }
    return out;
}
double rmsRange(const std::vector<float>& audio,double from,double to) {
    double sum=0;size_t begin=size_t(from*lsf::rate)*2,end=std::min(audio.size(),size_t(to*lsf::rate)*2);
    for(size_t i=begin;i<end;++i)sum+=double(audio[i])*audio[i];
    return std::sqrt(sum/std::max<size_t>(1,end-begin));
}
std::vector<float> render(const lsf::Session& session,bool enabled,bool excursion=false) {
    lsf::Renderer r;r.tracks={session.tracks[0].get(),session.tracks[1].get()};r.playDeck(0);r.playDeck(1);r.enabled=enabled;
    const size_t frames=std::min(r.tracks[0]->frames(),r.tracks[1]->frames());
    std::vector<float> output(frames*2);
    for(size_t n=0;n<frames;n+=256) {
        double u=double(n)/frames;r.dj=.5; // isolate the independent latent fader
        auto c=lsf::control(session,n/lsf::rate,n/lsf::rate,.5,u,excursion,.8,enabled);
        r.queue.push(c.parameters);
        audioThread=true;r.render(output.data()+2*n,std::min<size_t>(256,frames-n));audioThread=false;
    }
    return output;
}
}
void* operator new(std::size_t n){return allocate(n);}
void* operator new[](std::size_t n){return allocate(n);}
void operator delete(void* p)noexcept{std::free(p);}
void operator delete[](void* p)noexcept{std::free(p);}
void operator delete(void* p,std::size_t)noexcept{std::free(p);}
void operator delete[](void* p,std::size_t)noexcept{std::free(p);}

int main(int argc,char** argv) {
    try {
        // Known rank-one data verifies Jacobi orientation, eigenvalues, standardisation,
        // reconstruction, and the absence of false components for constant dimensions.
        lsf::Track x,y;
        for(int i=0;i<20;++i) {
            lsf::Observation o;o.x[0]=i;o.x[3]=2*i;o.x[6]=-3*i;o.x[9]=42;
            x.observations.push_back(o);y.observations.push_back(o);
        }
        auto model=lsf::fit(x,y);
        require(model.retained==1,"rank-one retained components");
        require(near(model.eigenvalues[0],3),"known eigenvalue");
        require(near(model.variance[0],1),"known explained variance");
        require(model.reconstructionError<1e-15,"rank-one reconstruction");
        auto rebuilt=model.reconstruct(model.project(x.observations[7].x));
        require(near(rebuilt[0],7)&&near(rebuilt[6],-21),"projection / inverse projection");
        for(int i=0;i<8;++i)y.observations.insert(y.observations.end(),x.observations.begin(),x.observations.end());
        auto balanced=lsf::fit(x,y);
        require(near(balanced.mean[0],model.mean[0]),"duration-balanced means");
        require(near(balanced.eigenvalues[0],model.eigenvalues[0]),"duration-balanced covariance");
        lsf::Track empty;empty.observations.resize(4);
        auto silent=lsf::fit(empty,empty);require(silent.retained==0,"constant data bypass");
        empty.observations[0].x[2]=std::numeric_limits<double>::quiet_NaN();
        require(lsf::fit(empty,empty).retained==0,"invalid feature sanitisation");
        auto a=signal(false),b=signal(true);
        auto session=lsf::prepareSession(std::make_shared<lsf::Session>(),a,0,.05,false);
        session=lsf::prepareSession(session,b,1,.05,false);require(session->ready,"two-track PCA ready");
        require(a->observations.size()==size_t(std::ceil(a->frames()/double(lsf::hop))),"time indexed hop count");
        for(const auto& obs:a->observations)for(double v:obs.x)require(std::isfinite(v),"finite FFT descriptors");
        auto bass=lsf::featuresAt(*a,1),bright=lsf::featuresAt(*b,1);
        require(bass[1]>bass[3]+20,"bass FFT band discrimination");
        require(bright[3]>bright[1]+20,"bright FFT band discrimination");
        auto left=lsf::control(*session,1,1,.5,0,false,.8,true);
        auto right=lsf::control(*session,1,1,.5,1,false,.8,true);
        auto bend0=lsf::control(*session,1,1,.5,0,true,.8,true);
        auto bend1=lsf::control(*session,1,1,.5,1,true,.8,true);
        for(size_t k=0;k<lsf::components;++k) {
            require(near(left.target[k],left.a[k]),"linear A endpoint");
            require(near(right.target[k],right.b[k]),"linear B endpoint");
            require(near(bend0.target[k],left.target[k])&&near(bend1.target[k],right.target[k]),"excursion endpoints");
        }
        require(std::abs(left.parameters.eqDb[0]-right.parameters.eqDb[0])>1,"latent-dependent EQ");
        for(double v:left.parameters.eqDb)require(std::abs(v)<=6,"EQ bounds");
        require(left.parameters.hpHz>=20&&left.parameters.hpHz<=240,"HP bounds");
        require(left.parameters.lpHz>=3500&&left.parameters.lpHz<=22000,"LP bounds");
        auto dry=render(*session,false),wet=render(*session,true),excursion=render(*session,true,true);
        double difference=0,excursionDifference=0;
        for(size_t n=0;n<dry.size();++n) {
            require(std::isfinite(wet[n])&&std::abs(wet[n])<=.981,"finite bounded render");
            difference+=std::pow(wet[n]-dry[n],2);excursionDifference+=std::pow(excursion[n]-wet[n],2);
        }
        require(difference/dry.size()>1e-6,"latent produces audio difference");
        require(excursionDifference/dry.size()>1e-9,"excursion produces audio difference");
        require(audioAllocations==0,"no allocations in render callback");
        lsf::Renderer transport;transport.tracks={a.get(),b.get()};std::array<float,2048> block{};
        transport.playDeck(0);transport.playDeck(1);audioThread=true;transport.render(block.data(),333);audioThread=false;
        require(transport.positions[0]==333,"sample-accurate transport");
        transport.seeks[0]=12345;transport.render(block.data(),97);
        require(transport.positions[0]==12442&&transport.positions[1]==430,"independent seeking");
        transport.pauseDeck(0);transport.pauseDeck(1);for(int i=0;i<15;++i)transport.render(block.data(),1024);
        auto paused=transport.positions[0].load();transport.render(block.data(),511);
        require(transport.positions[0]==paused,"pause settles without position drift");
        transport.seeks[1]=UINT64_MAX-1;transport.render(block.data(),100);
        require(transport.positions[1]==b->frames(),"seek clamps at end");
        lsf::Queue<int> q;int v=0;for(int i=0;i<7;++i)require(q.push(i),"queue capacity");
        require(!q.push(8),"full queue nonblocking");for(int i=0;i<7;++i){require(q.pop(v)&&v==i,"snapshot order");}
        require(!q.pop(v),"empty queue nonblocking");
        const auto temporary=std::filesystem::temp_directory_path()/"latent-poc-test.wav";
        writeWav(temporary,a->audio);auto decoded=lsf::decode(temporary.string());
        require(decoded->frames()==a->frames(),"native float WAV decode frame count");
        require(near(decoded->audio[200],a->audio[200],1e-6),"native decode sample accuracy");
        std::filesystem::remove(temporary);
        bool rejected=false;try{lsf::decode("/no-such-latent-poc-file.wav");}catch(...){rejected=true;}
        require(rejected,"decode error surfaced");
        lsf::Session failure;require(!lsf::control(failure,0,0,.5,.5,false,0,true).parameters.valid,"analysis failure bypass");
        // Independent transport: Pause holds this deck, Stop rewinds only this deck.
        lsf::Renderer independent;independent.tracks={a.get(),b.get()};independent.playDeck(0);
        independent.render(block.data(),1000);require(independent.positions[1]==0,"A Play leaves B stopped");
        independent.playDeck(1);independent.pauseDeck(0);
        for(int i=0;i<12;++i)independent.render(block.data(),1024);
        auto held=independent.positions[0].load();auto moving=independent.positions[1].load();
        independent.render(block.data(),1024);
        require(independent.positions[0]==held&&independent.positions[1]>moving,"independent Pause");
        independent.stopDeck(1);for(int i=0;i<12;++i)independent.render(block.data(),1024);
        require(independent.positions[1]==0&&independent.positions[0]==held,"independent Stop rewinds");
        independent.playDeck(0);independent.render(block.data(),256);require(independent.positions[0]>held,"Play resumes paused deck");
        auto outgoing=music(false),incoming=music(true);
        auto gap=bridgeProof(*outgoing,*incoming,false),filled=bridgeProof(*outgoing,*incoming,true);
        const double gapRms=rmsRange(gap,5,9),bridgeRms=rmsRange(filled,5,9);
        require(gapRms<1e-7&&bridgeRms>.01,"generated content fills gap beyond outgoing EOF");
        require(rmsRange(filled,12.5,13.5)>.01,"incoming remains audible after bridge handoff");
        // Different generated bars must differ: the algorithm is not a fixed-loop player.
        double evolving=0;
        for(size_t n=size_t(5*lsf::rate)*2;n<size_t(7*lsf::rate)*2;++n)evolving+=std::pow(filled[n]-filled[n+size_t(2*lsf::rate)*2],2);
        require(evolving/(4*lsf::rate)>1e-5,"source-derived arrangement evolves between bars");
        lsf::Renderer heldBridge;heldBridge.tracks={outgoing.get(),nullptr};heldBridge.enabled=false;
        heldBridge.generateBridge(0);heldBridge.render(block.data(),1024);
        require(heldBridge.bridgeActive==0,"manual generation with one deck loaded");
        heldBridge.bridgePaused=true;for(int i=0;i<12;++i)heldBridge.render(block.data(),1024);
        auto bridgeAt=heldBridge.bridgeFrames.load();heldBridge.render(block.data(),1024);
        require(heldBridge.bridgeFrames==bridgeAt,"bridge Pause freezes sequencer");
        heldBridge.bridgePaused=false;heldBridge.render(block.data(),1024);
        require(heldBridge.bridgeFrames>bridgeAt,"bridge Resume");
        heldBridge.stopBridge();for(int i=0;i<12;++i)heldBridge.render(block.data(),1024);
        require(heldBridge.bridgeActive==-1&&heldBridge.peak<1e-6,"bridge Stop fades to silence");
        lsf::Track silence;silence.audio.resize(48000*2);lsf::BridgeGenerator noSignal;
        require(!noSignal.begin(&silence,0,48000,120),"silent input safely rejects bridge");
        lsf::Track periodic;periodic.audio.resize(192000*2);
        for(size_t n=0;n<periodic.frames();++n)periodic.audio[2*n]=periodic.audio[2*n+1]=float(.2*std::sin(2*std::numbers::pi*128*n/lsf::rate));
        require(noSignal.begin(&periodic,0,192000,120),"periodic source is not mistaken for silence");
        require(audioAllocations==0,"bridge and independent transports allocate nothing in render");
        std::cout<<"Bridge gap RMS: without "<<gapRms<<", generated "<<bridgeRms<<"; source ended at 4 s, incoming starts at 10 s\n";
        auto json=lsf::report(*session);require(json.find("estimated")!=std::string::npos&&json.find("loadings")!=std::string::npos,"model report provenance");
        if(argc==2&&std::string(argv[1])=="--device-smoke") {
            lsf::Engine device;device.install(session,0);device.renderer.masterDb=-24;
            auto error=device.start();require(error.empty(),error.c_str());
            device.renderer.playDeck(0);device.renderer.playDeck(1);device.renderer.dj=.5;device.latent=.75;
            float peak=0,cpu=0;
            for(int i=0;i<10;++i) {
                std::this_thread::sleep_for(std::chrono::milliseconds(40));
                peak=std::max(peak,device.renderer.peak.load());cpu=std::max(cpu,device.renderer.cpu.load());
            }
            require(device.renderer.positions[0]>0&&peak>0,"device callback carries audio");
            // Replace while real callbacks are running; old storage must never be released on audio.
            for(int i=0;i<4;++i) {device.install(session,i%2);std::this_thread::sleep_for(std::chrono::milliseconds(40));}
            device.renderer.generateBridge(0);
            for(int i=0;i<8;++i) {
                std::this_thread::sleep_for(std::chrono::milliseconds(25));
                peak=std::max(peak,device.renderer.peak.load());cpu=std::max(cpu,device.renderer.cpu.load());
            }
            auto single=std::make_shared<lsf::Session>();single->tracks[0]=a;
            device.install(single,1);std::this_thread::sleep_for(std::chrono::milliseconds(100));
            require(device.renderer.bridgeActive==0&&device.renderer.peak>0,"loading incoming preserves outgoing bridge");
            device.renderer.stopBridge();device.renderer.pauseDeck(0);device.renderer.pauseDeck(1);
            std::cout<<"Default-output smoke passed; peak "<<peak<<", max sampled callback CPU "<<cpu<<"%\n";
        }
        if(argc==3&&std::string(argv[1])=="--render-demo") {
            std::filesystem::path dir=argv[2];std::filesystem::create_directories(dir);
            writeWav(dir/"synthetic-track-a.wav",a->audio);writeWav(dir/"synthetic-track-b.wav",b->audio);
            writeWav(dir/"conventional.wav",dry);writeWav(dir/"latent-linear.wav",wet);writeWav(dir/"latent-excursion.wav",excursion);
            writeWav(dir/"bridge-source-a.wav",outgoing->audio);writeWav(dir/"bridge-incoming-b.wav",incoming->audio);
            writeWav(dir/"gap-without-bridge.wav",gap);writeWav(dir/"generated-bridge-handoff.wav",filled);
            std::ofstream(dir/"bridge-proof.json")<<"{\"source_end_seconds\":4,\"incoming_start_seconds\":10,\"handoff_end_seconds\":12,\"gap_without_bridge_rms\":"<<gapRms<<",\"generated_gap_rms\":"<<bridgeRms<<",\"method\":\"source-derived granular rhythmic resequencing; no neural generation\"}\n";
            std::ofstream(dir/"pca-report.json")<<json;
        }
        std::cout<<"PASS: features, balanced shared PCA, endpoints, audible DSP, allocation guard, transport, queue, native decode, report\n";
        std::cout<<"Audio difference RMS: "<<std::sqrt(difference/dry.size())<<"; excursion RMS: "<<std::sqrt(excursionDifference/dry.size())<<"\n";
        return 0;
    }catch(const std::exception& e){audioThread=false;std::cerr<<"FAIL: "<<e.what()<<'\n';return 1;}
}
