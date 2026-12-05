#include "Core.hpp"
#include "Material.hpp"
#include "xfade/features/fft.hpp"
#include <algorithm>
#include <chrono>
#include <iomanip>
#include <numbers>
#include <numeric>
#include <sstream>
#include <stdexcept>

namespace lsf {
namespace {
constexpr double pi = std::numbers::pi;
double db(double p) { return 10 * std::log10(std::max(p, 1e-12)); }
double power(double d) { return std::pow(10., std::clamp(d, -120., 40.) / 10); }
double finite(double v) { return std::isfinite(v) ? v : 0; }
Coeff biquad(int type, double hz, double gain = 0) {
    const double w = 2 * pi * hz / rate, cs = std::cos(w), sn = std::sin(w);
    const double A = std::pow(10., gain / 40), alpha = sn / (2 * .70710678118);
    double b0, b1, b2, a0, a1, a2;
    if (type == 0) { // low shelf, slope 1
        const double beta = 2 * std::sqrt(A) * alpha;
        b0 = A*((A+1)-(A-1)*cs+beta); b1 = 2*A*((A-1)-(A+1)*cs);
        b2 = A*((A+1)-(A-1)*cs-beta); a0 = (A+1)+(A-1)*cs+beta;
        a1 = -2*((A-1)+(A+1)*cs); a2 = (A+1)+(A-1)*cs-beta;
    } else if (type == 1) { // broad mid peaking EQ
        const double al = sn / (2 * .65);
        b0 = 1+al*A; b1 = -2*cs; b2 = 1-al*A;
        a0 = 1+al/A; a1 = -2*cs; a2 = 1-al/A;
    } else if (type == 2) {
        const double beta = 2 * std::sqrt(A) * alpha;
        b0 = A*((A+1)+(A-1)*cs+beta); b1 = -2*A*((A-1)+(A+1)*cs);
        b2 = A*((A+1)+(A-1)*cs-beta); a0 = (A+1)-(A-1)*cs+beta;
        a1 = 2*((A-1)-(A+1)*cs); a2 = (A+1)-(A-1)*cs-beta;
    } else {
        const bool hp = type == 3;
        b0 = (1 + (hp ? cs : -cs)) / 2; b1 = hp ? -(1+cs) : 1-cs; b2 = b0;
        a0 = 1+alpha; a1 = -2*cs; a2 = 1-alpha;
    }
    return {b0/a0, b1/a0, b2/a0, a1/a0, a2/a0};
}
double response(const Coeff& c, double hz) {
    const double w = 2*pi*hz/rate, cs = std::cos(w), sn = std::sin(w);
    const double cs2 = std::cos(2*w), sn2 = std::sin(2*w);
    const double nr = c.b0+c.b1*cs+c.b2*cs2, ni = -c.b1*sn-c.b2*sn2;
    const double dr = 1+c.a1*cs+c.a2*cs2, di = -c.a1*sn-c.a2*sn2;
    return db((nr*nr+ni*ni)/std::max(1e-20, dr*dr+di*di));
}
}

void analyse(Track& track, double smoothingSeconds) {
    track.smoothingSeconds=smoothingSeconds;
    track.lastAudibleFrame=0;
    if (!track.frames()) throw std::runtime_error("Empty audio file");
    xfade::features::RealFft fft; fft.prepare(window);
    std::array<float, window> mono{}, hann{};
    std::array<float, window/2+1> spectrum{}, previous{};
    std::array<std::array<double, window/2+1>, 26> mel{};
    for (size_t n=0; n<window; ++n) hann[n] = .5-.5*std::cos(2*pi*n/window);
    auto toMel=[](double hz) { return 2595*std::log10(1+hz/700); };
    auto toHz=[](double m) { return 700*(std::pow(10., m/2595)-1); };
    std::array<double, 28> edges{};
    for (size_t i=0; i<28; ++i) edges[i]=toHz(toMel(20)+(toMel(16000)-toMel(20))*i/27);
    for (size_t m=0; m<26; ++m) for(size_t k=1; k<spectrum.size(); ++k) {
        double hz=k*rate/window;
        mel[m][k]=std::max(0., std::min((hz-edges[m])/(edges[m+1]-edges[m]),
                                            (edges[m+2]-hz)/(edges[m+2]-edges[m+1])));
    }
    track.observations.clear();
    track.observations.reserve((track.frames()+hop-1)/hop);
    const double smooth = smoothingSeconds>0 ? 1-std::exp(-double(hop)/rate/smoothingSeconds) : 1;
    Features smoothed{};
    bool first=true;
    for(size_t centre=0; centre<track.frames(); centre+=hop) {
        double energy=0, l2=0, r2=0, lr=0, mid2=0, side2=0, peak=0;
        for(size_t n=0; n<window; ++n) {
            const int64_t index=int64_t(centre)+int64_t(n)-int64_t(window/2);
            const double l=index>=0 && size_t(index)<track.frames() ? track.audio[2*index] : 0;
            const double r=index>=0 && size_t(index)<track.frames() ? track.audio[2*index+1] : 0;
            const double mid=(l+r)/2, side=(l-r)/2;
            l2+=l*l; r2+=r*r; lr+=l*r; mid2+=mid*mid; side2+=side*side;
            energy+=(l*l+r*r)/2; peak=std::max({peak,std::abs(l),std::abs(r)});
            mono[n]=float(mid)*hann[n];
        }
        fft.power_spectrum(mono.data(), spectrum.data());
        Features x{}; std::array<double,3> bands{};
        double sum=0, hzSum=0, spread=0, flux=0, onset=0, logs=0;
        for(size_t k=1; k<spectrum.size(); ++k) {
            const double p=spectrum[k], hz=k*rate/window;
            sum+=p; hzSum+=p*hz; logs+=std::log(std::max(p,1e-20));
            if(hz>=20) bands[hz<180 ? 0 : hz<3000 ? 1 : 2]+=p;
            if(!first) {
                flux+=std::pow(std::max(0.,std::sqrt(p)-std::sqrt(double(previous[k]))),2);
                onset+=std::max(0.,std::log1p(1e4*p)-std::log1p(1e4*previous[k]));
            }
        }
        x[0]=db(energy/window);
        if(x[0]>-50)track.lastAudibleFrame=std::min<uint64_t>(track.frames(),centre+window/2);
        for(size_t j=0;j<3;++j) x[1+j]=db(bands[j]);
        x[4]=sum>1e-14 ? hzSum/sum : 0;
        for(size_t k=1;k<spectrum.size();++k) spread+=spectrum[k]*std::pow(k*rate/window-x[4],2);
        x[5]=sum>1e-14 ? std::sqrt(spread/sum) : 0;
        x[6]=std::sqrt(flux);
        x[7]=sum>1e-14 ? std::clamp(std::exp(logs/(spectrum.size()-1))/(sum/(spectrum.size()-1)),0.,1.) : 0;
        x[8]=onset/(spectrum.size()-1);
        x[9]=energy/window>1e-12 ? std::max(0.,db(peak*peak)-x[0]) : 0;
        std::array<double,26> melEnergy{};
        for(size_t m=0;m<26;++m) {
            double e=0; for(size_t k=1;k<spectrum.size();++k) e+=mel[m][k]*spectrum[k];
            melEnergy[m]=std::log(e+1e-12);
        }
        for(size_t n=1;n<=12;++n) {
            double c=0; for(size_t m=0;m<26;++m) c+=melEnergy[m]*std::cos(pi*n*(m+.5)/26);
            x[9+n]=c*std::sqrt(2./26);
        }
        x[22]=l2*r2>1e-20 ? std::clamp(lr/std::sqrt(l2*r2),-1.,1.) : 0;
        x[23]=mid2>1e-12 ? std::clamp(db(side2/mid2),-120.,120.) : -120;
        for(size_t d=0;d<dimensions;++d) {
            x[d]=finite(x[d]); smoothed[d]=first ? x[d] : smoothed[d]+smooth*(x[d]-smoothed[d]);
        }
        track.observations.push_back({centre/rate, smoothed, {}});
        previous=spectrum; first=false;
    }
    constexpr size_t bins=1600;
    track.waveform.assign(std::min(bins,track.frames()),0);
    for(size_t f=0;f<track.frames();++f) {
        size_t i=std::min(track.waveform.size()-1, f*track.waveform.size()/track.frames());
        track.waveform[i]=std::max({track.waveform[i],std::abs(track.audio[2*f]),std::abs(track.audio[2*f+1])});
    }
}
Features featuresAt(const Track& t, double seconds) {
    if(t.observations.empty()) return {};
    const double at=std::clamp(seconds*rate/hop,0.,double(t.observations.size()-1));
    const size_t lo=size_t(at), hi=std::min(lo+1,t.observations.size()-1);
    Features x{};
    for(size_t d=0;d<dimensions;++d) x[d]=std::lerp(t.observations[lo].x[d],t.observations[hi].x[d],at-lo);
    return x;
}
Latent Model::project(const Features& x) const {
    Latent z{};
    for(size_t k=0;k<retained;++k) for(size_t d=0;d<dimensions;++d)
        z[k]+=loadings[k][d]*(finite(x[d])-mean[d])/scale[d];
    return z;
}
Features Model::reconstruct(const Latent& z) const {
    Features x=mean;
    for(size_t d=0;d<dimensions;++d) for(size_t k=0;k<retained;++k) x[d]+=scale[d]*loadings[k][d]*z[k];
    return x;
}
Model fit(const Track& a, const Track& b) {
    if(a.observations.empty()||b.observations.empty()) throw std::runtime_error("No analysis observations");
    Model m;
    const std::array<const Track*,2> tracks{&a,&b};
    for(auto* t:tracks) {
        double w=.5/t->observations.size();
        for(const auto& o:t->observations) for(size_t d=0;d<dimensions;++d) m.mean[d]+=w*finite(o.x[d]);
    }
    Features variances{};
    for(auto* t:tracks) {
        double w=.5/t->observations.size();
        for(const auto& o:t->observations) for(size_t d=0;d<dimensions;++d)
            variances[d]+=w*std::pow(finite(o.x[d])-m.mean[d],2);
    }
    for(size_t d=0;d<dimensions;++d) m.scale[d]=variances[d]>1e-12 ? std::sqrt(variances[d]) : 1;
    std::array<Features,dimensions> covariance{}, vectors{};
    for(size_t d=0;d<dimensions;++d) vectors[d][d]=1;
    for(auto* t:tracks) {
        double w=.5/t->observations.size();
        for(const auto& o:t->observations) {
            Features n{}; for(size_t d=0;d<dimensions;++d) n[d]=(finite(o.x[d])-m.mean[d])/m.scale[d];
            for(size_t i=0;i<dimensions;++i) for(size_t j=i;j<dimensions;++j) covariance[i][j]+=w*n[i]*n[j];
        }
    }
    for(size_t i=0;i<dimensions;++i) for(size_t j=0;j<i;++j) covariance[i][j]=covariance[j][i];
    // Symmetric Jacobi eigensolver. Offline, bounded work, no external numerical dependency.
    bool converged=false;
    for(size_t step=0;step<100*dimensions*dimensions;++step) {
        size_t p=0,q=1; double largest=0;
        for(size_t i=0;i<dimensions;++i) for(size_t j=i+1;j<dimensions;++j)
            if(std::abs(covariance[i][j])>largest) { largest=std::abs(covariance[i][j]); p=i;q=j; }
        if(largest<1e-10) { converged=true; break; }
        double theta=.5*std::atan2(2*covariance[p][q],covariance[q][q]-covariance[p][p]);
        double c=std::cos(theta),s=std::sin(theta),app=covariance[p][p],aqq=covariance[q][q],apq=covariance[p][q];
        for(size_t i=0;i<dimensions;++i) if(i!=p&&i!=q) {
            double ip=covariance[i][p],iq=covariance[i][q];
            covariance[i][p]=covariance[p][i]=c*ip-s*iq;
            covariance[i][q]=covariance[q][i]=s*ip+c*iq;
        }
        covariance[p][p]=c*c*app-2*s*c*apq+s*s*aqq;
        covariance[q][q]=s*s*app+2*s*c*apq+c*c*aqq;
        covariance[p][q]=covariance[q][p]=0;
        for(size_t i=0;i<dimensions;++i) {
            double vp=vectors[i][p],vq=vectors[i][q];
            vectors[i][p]=c*vp-s*vq; vectors[i][q]=s*vp+c*vq;
        }
    }
    if(!converged) throw std::runtime_error("PCA eigensolver did not converge");
    std::array<size_t,dimensions> order{}; std::iota(order.begin(),order.end(),0);
    std::sort(order.begin(),order.end(),[&](size_t i,size_t j){return covariance[i][i]>covariance[j][j];});
    double total=0; for(size_t i=0;i<dimensions;++i) total+=std::max(0.,covariance[i][i]);
    for(size_t k=0;k<components;++k) {
        double ev=std::max(0.,covariance[order[k]][order[k]]);
        if(ev<std::max(1e-8,total*1e-8)) break;
        m.eigenvalues[k]=ev; m.variance[k]=ev/total; ++m.retained;
        for(size_t d=0;d<dimensions;++d) m.loadings[k][d]=vectors[d][order[k]];
        // Deterministic sign: largest absolute loading is positive.
        auto it=std::max_element(m.loadings[k].begin(),m.loadings[k].end(),[](double x,double y){return std::abs(x)<std::abs(y);});
        if(*it<0) for(auto& v:m.loadings[k]) v=-v;
        // Explicit feature-domain excursion: bass -8 dB, high band -5 dB.
        m.excursion[k]=-8*m.loadings[k][1]/m.scale[1]-5*m.loadings[k][3]/m.scale[3];
    }
    for(auto* t:tracks) {
        double w=.5/t->observations.size()/dimensions;
        for(const auto& o:t->observations) {
            auto rebuilt=m.reconstruct(m.project(o.x));
            for(size_t d=0;d<dimensions;++d) m.reconstructionError+=w*std::pow((finite(o.x[d])-rebuilt[d])/m.scale[d],2);
        }
    }
    return m;
}

Control control(const Session& s, double posA, double posB, double dj, double latent,
                bool excursion, double depth, bool enabled, bool audibleA, bool audibleB) {
    Control out;
    if(!s.ready||!s.tracks[0]||!s.tracks[1]) return out;
    auto a=featuresAt(*s.tracks[0],posA), b=featuresAt(*s.tracks[1],posB);
    // Ended decks have no current signal. Never continue applying their final frame as audio.
    if(posA>=s.tracks[0]->duration()) for(size_t d=0;d<4;++d) a[d]=-120;
    if(posB>=s.tracks[1]->duration()) for(size_t d=0;d<4;++d) b[d]=-120;
    out.a=s.model.project(a); out.b=s.model.project(b);
    const double u=std::clamp(latent,0.,1.), f=std::clamp(dj,0.,1.);
    for(size_t k=0;k<s.model.retained;++k)
        out.target[k]=std::lerp(out.a[k],out.b[k],u)+(excursion ? depth*std::sin(pi*u)*s.model.excursion[k] : 0);
    out.targetFeatures=s.model.reconstruct(out.target);
    const double wa=audibleA?std::pow(std::cos(f*pi/2),2):0,wb=audibleB?std::pow(std::sin(f*pi/2),2):0;
    Features observed{};
    for(size_t d=0;d<dimensions;++d) observed[d]=wa*a[d]+wb*b[d];
    for(size_t d=0;d<4;++d) observed[d]=db(wa*power(a[d])+wb*power(b[d]));
    // Feature-domain controller permitted by the brief. The mixed band powers are an
    // uncorrelated-source estimate, NOT a measured listener and NOT calibrated sensitivity.
    std::array<double,3> error{};
    bool audible=observed[0]>-70;
    for(size_t j=0;j<3;++j) {
        error[j]=std::clamp(out.targetFeatures[1+j]-observed[1+j],-12.,12.);
        out.parameters.eqDb[j]=enabled&&audible ? std::clamp(.8*error[j],-6.,6.) : 0;
    }
    if(enabled&&audible) {
        out.parameters.hpHz=20+220*std::clamp((-error[0]-4)/8,0.,1.);
        out.parameters.lpHz=22000-18500*std::clamp((-error[2]-4)/8,0.,1.);
    }
    out.parameters.filters={biquad(0,180,out.parameters.eqDb[0]),biquad(1,900,out.parameters.eqDb[1]),
        biquad(2,3000,out.parameters.eqDb[2]),biquad(3,out.parameters.hpHz),biquad(4,out.parameters.lpHz)};
    out.parameters.valid=true;
    if(enabled&&audible) {
        // Analytic steady-state response sampled across each band. Deliberately labelled
        // estimated: phase interaction, instantaneous transients and MFCC change are unknown.
        constexpr double probes[3][3]={{45,90,150},{300,900,2000},{4000,8000,14000}};
        for(size_t j=0;j<3;++j) {
            double g=0;
            for(double hz:probes[j]) { double d=0;for(const auto& c:out.parameters.filters)d+=response(c,hz);g+=power(d)/3; }
            observed[1+j]+=db(g);
        }
    }
    out.estimated=s.model.project(observed);
    for(size_t k=0;k<s.model.retained;++k) out.error+=std::pow(out.target[k]-out.estimated[k],2);
    out.error=std::sqrt(out.error);
    return out;
}

float Filter::process(float x) noexcept {
    double y=c.b0*x+s1;
    s1=c.b1*x-c.a1*y+s2; s2=c.b2*x-c.a2*y;
    if(std::abs(s1)<1e-25) s1=0;
    if(std::abs(s2)<1e-25) s2=0;
    return float(y);
}
bool BridgeGenerator::begin(const Track* track,int sourceDeck,uint64_t position,double bpm) noexcept {
    reset();
    if(!track||track->frames()<512)return false;
    bpm=std::isfinite(bpm)?std::clamp(bpm,60.,180.):120.;
    const uint64_t beat=uint64_t(rate*60/bpm);
    // Prefer the recent audible phrase, avoiding a silent file tail. Before first
    // playback, use an opening phrase. No source waveform is copied on audio.
    endFrame=std::min<uint64_t>(track->frames(),position?position:8*beat);
    if(track->lastAudibleFrame&&endFrame>track->lastAudibleFrame)
        endFrame=track->lastAudibleFrame;
    beginFrame=endFrame>8*beat?endFrame-8*beat:0;
    if(endFrame-beginFrame<512)return false;
    float peak=0;
    for(uint64_t i=0;i<512;++i) {
        // Consecutive + jittered samples avoid mistaking a periodic source for silence
        // when evenly spaced probes all happen to land on its zero crossings.
        const uint64_t offset=i<256?i:(i-256)*(endFrame-beginFrame)/256+i%31;
        const uint64_t frame=beginFrame+std::min(endFrame-beginFrame-1,offset);
        peak=std::max({peak,std::abs(track->audio[2*frame]),std::abs(track->audio[2*frame+1])});
    }
    if(peak<1e-5f)return false;
    source=track;deck=sourceDeck;step=std::max<uint64_t>(1,beat/2);grainLength=2*step;
    // Prime the overlapping window so a newly triggered bridge has no empty first half-grain.
    grains[0]={double(beginFrame+(endFrame-beginFrame)/4),1,uint32_t(step),uint32_t(grainLength),true};
    return true;
}
std::array<float,2> BridgeGenerator::next() noexcept {
    std::array<float,2> out{};
    if(!source)return out;
    if(untilNext==0) {
        constexpr std::array<unsigned,16> pattern{0,2,4,6,1,5,3,7,0,4,2,6,5,1,7,3};
        const uint64_t event=elapsed/step,bar=event/8;
        const unsigned slice=(pattern[event%pattern.size()]+3*bar)%8;
        for(auto& grain:grains)if(!grain.active) {
            grain.position=beginFrame+(endFrame-beginFrame)*slice/8.;
            grain.speed=event%16==15?-1.:event%8==7?.5:1.;
            grain.age=0;grain.length=uint32_t(grainLength);grain.active=true;break;
        }
        untilNext=step;
    }
    double weight=0;
    for(auto& grain:grains)if(grain.active) {
        const double envelope=.5-.5*std::cos(2*pi*grain.age/(grain.length-1));
        const auto a=uint64_t(grain.position),b=a+1<endFrame?a+1:beginFrame;
        const double fraction=grain.position-a;
        for(size_t ch=0;ch<2;++ch)
            out[ch]+=float(envelope*std::lerp(source->audio[2*a+ch],source->audio[2*b+ch],fraction));
        weight+=envelope;
        grain.position+=grain.speed;
        if(grain.position>=endFrame)grain.position-=endFrame-beginFrame;
        if(grain.position<beginFrame)grain.position+=endFrame-beginFrame;
        if(++grain.age>=grain.length)grain.active=false;
    }
    for(auto& sample:out)sample/=float(std::max(1.,weight));
    --untilNext;++elapsed;return out;
}
uint64_t BridgeGenerator::readPosition() const noexcept {
    for(const auto& grain:grains)if(grain.active)return uint64_t(grain.position);
    return beginFrame;
}
Renderer::Renderer():material(std::make_unique<MaterialAudio>()) {}
Renderer::~Renderer()=default;
void Renderer::playDeck(size_t deck) noexcept {
    // Only atomics here: UI never reads the callback's mutable/raw track state.
    const auto state=deckStates[deck].load();
    if(state==DeckState::ended||state==DeckState::stopped)seeks[deck].store(0);
    deckStates[deck].store(DeckState::playing);
}
void Renderer::render(float* output,size_t count) noexcept {
    const auto start=std::chrono::steady_clock::now();
    Parameters next;
    for(size_t i=0;i<7;++i) { if(!queue.pop(next)) break; desired=next; }
    const double f=std::clamp(dj.load(std::memory_order_relaxed),0.,1.);
    const double ga=std::cos(f*pi/2),gb=std::sin(f*pi/2);
    const double targetMaster=std::pow(10.,std::clamp(masterDb.load(std::memory_order_relaxed),-24.,0.)/20);
    std::array<DeckState,2> states{deckStates[0].load(),deckStates[1].load()};
    const double targetWet=enabled.load(std::memory_order_relaxed)&&desired.valid ? 1 : 0;
    std::array<uint64_t,2> pos{positions[0].load(),positions[1].load()};
    auto beginBridge=[&](int deck) noexcept {
        const auto mode=bridgeMode.load();
        bool ready=false;
        if(mode==BridgeMode::granular) {
            BridgeGenerator candidate;
            ready=candidate.begin(tracks[deck],deck,pos[deck],bridgeBpm.load());
            if(ready)bridge=candidate;
        } else if(tracks[deck]&&materialModels[deck]&&materialModels[deck]->ready&&materialModels[deck]->trainedSource==tracks[deck]&&
                  materialModels[deck]->sourceFrames==tracks[deck]->frames()&&material->liveReady[deck].load()&&
                  material->liveEpoch[deck].load()==material->taps[deck].epoch.load()) {
            bridge.reset();bridge.source=tracks[deck];bridge.deck=deck;bridge.beginFrame=pos[deck];ready=true;
        }
        if(ready) {
            bridgeReadFrame.store(pos[deck]);bridgeGain=0;bridgeEnding=false;bridgeRunningMode.store(mode);
            material->player.reset();material->ready=false;material->hasPending=false;material->playedFragments.store(0);
            material->lateDecisions.store(0);material->generation.fetch_add(1);
        }
        bridgeNoSignal.store(!ready);return ready;
    };
    const int requested=bridgeRequested.exchange(-1);
    if(requested>=0&&requested<2)beginBridge(requested);
    if(bridgeStopRequested.exchange(false))bridgeEnding=true;
    const int armed=bridgeArmed.load();const bool holdBridge=bridgePaused.load();
    bool armAttempted=false;
    for(size_t deck=0;deck<2;++deck) {
        auto seek=seeks[deck].exchange(UINT64_MAX);
        if(seek!=UINT64_MAX) {
            if(!bridge.source||bridge.deck!=int(deck)) {
                material->taps[deck].discontinuity();material->liveReady[deck].store(false);
            }
            pos[deck]=tracks[deck] ? std::min<uint64_t>(seek,tracks[deck]->frames()) : 0;
            seekFrom[deck]=last[deck];seekRamp[deck]=256;
            for(auto& channel:filters[deck]) for(auto& filter:channel) filter.reset();
        }
    }
    float blockPeak=0; uint64_t clipped=0;
    const double smooth=1-std::exp(-1./(.015*rate)), coeffSmooth=1-std::exp(-1./(.03*rate));
    for(size_t n=0;n<count;++n) {
        gainA+=smooth*(ga-gainA);gainB+=smooth*(gb-gainB);wet+=smooth*(targetWet-wet);
        master+=smooth*(targetMaster-master);
        for(size_t deck=0;deck<2;++deck) {
            const Track* t=tracks[deck];
            const uint64_t ending=t&&bridgeMode.load()!=BridgeMode::granular&&t->lastAudibleFrame
                ?std::min<uint64_t>(t->frames(),t->lastAudibleFrame):t?t->frames():0;
            if(!armAttempted&&!bridge.source&&int(deck)==armed&&states[deck]==DeckState::playing&&t&&
               pos[deck]+uint64_t(.1*rate)>=ending) {
                armAttempted=true;
                if(!beginBridge(int(deck))) {
                    int expected=armed;bridgeArmed.compare_exchange_strong(expected,-1);
                    bridgeNoSignal.store(true);
                } else bridgeNoSignal.store(false);
                bridgeEnding=false;
            }
        }
        const bool neuralMode=bridgeRunningMode.load()!=BridgeMode::granular;
        if(bridge.source&&neuralMode) {
            if(material->hasPending&&material->pending.generation!=material->generation.load())material->hasPending=false;
            if(!material->hasPending)for(size_t i=0;i<7;++i) {
                if(!material->decisions.pop(material->pending))break;
                if(material->pending.generation==material->generation.load()){material->hasPending=true;break;}
            }
            if(material->hasPending&&material->pending.atFrame<=bridge.elapsed) {
                const auto& decision=material->pending;
                if(decision.inputEpoch==material->taps[bridge.deck].epoch.load()&&materialModels[bridge.deck]&&material->player.start(bridge.source,*materialModels[bridge.deck],decision)) {
                    material->ready=true;material->playedFragments.fetch_add(1);material->selectedFragment.store(decision.fragment);
                    bridgeReadFrame.store(decision.start);if(decision.atFrame<bridge.elapsed)material->lateDecisions.fetch_add(1);
                } else material->invalidDecisions.fetch_add(1);
                material->hasPending=false;
            }
        }
        const double bridgeTarget=bridge.source&&!bridgeEnding&&!holdBridge&&(!neuralMode||material->ready)?1:0;
        bridgeGain+=smooth*(bridgeTarget-bridgeGain);
        std::array<float,2> generated{};
        if(bridge.source&&(!holdBridge||bridgeGain>1e-5)) {
            if(neuralMode){generated=material->player.next(!material->hasPending&&!bridgeEnding&&!holdBridge);material->heldFragments.store(material->player.holds,std::memory_order_relaxed);if(material->ready)++bridge.elapsed;}
            else generated=bridge.next();
        }
        std::array<double,2> mix{};
        for(size_t deck=0;deck<2;++deck) {
            const Track* t=tracks[deck];
            const bool run=states[deck]==DeckState::playing;
            transport[deck]+=smooth*((run?1.:0.)-transport[deck]);
            const bool advance=run||transport[deck]>1e-5;
            if(states[deck]==DeckState::stopped&&!advance)pos[deck]=0;
            std::array<float,2> tapped{};
            for(size_t ch=0;ch<2;++ch) {
                float dry=advance&&t&&pos[deck]<t->frames() ? t->audio[2*pos[deck]+ch] : 0;
                if(seekRamp[deck])dry=std::lerp(seekFrom[deck][ch],dry,1-float(seekRamp[deck])/256);
                last[deck][ch]=dry;
                dry*=transport[deck];
                if(bridge.source&&bridge.deck==int(deck))dry=float(std::lerp(double(dry),double(generated[ch]),bridgeGain));
                float processed=dry;
                for(size_t i=0;i<5;++i) {
                    auto& filter=filters[deck][ch][i]; const auto& c=desired.filters[i];
                    filter.c.b0+=coeffSmooth*(c.b0-filter.c.b0);filter.c.b1+=coeffSmooth*(c.b1-filter.c.b1);
                    filter.c.b2+=coeffSmooth*(c.b2-filter.c.b2);filter.c.a1+=coeffSmooth*(c.a1-filter.c.a1);
                    filter.c.a2+=coeffSmooth*(c.a2-filter.c.a2);
                    processed=filter.process(processed);
                }
                tapped[ch]=float(std::lerp(double(dry),double(processed),wet));
                mix[ch]+=tapped[ch]*(deck==0?gainA:gainB);
            }
            // The tap is actual post-deck-DSP audio, including generated material, before DJ/master gain.
            const bool played=(advance&&t&&pos[deck]<t->frames())||
                (bridge.source&&bridge.deck==int(deck)&&(neuralMode?material->ready:true));
            material->taps[deck].write(tapped[0],tapped[1],played);
            if(seekRamp[deck])--seekRamp[deck];
            if(advance&&t&&pos[deck]<t->frames())++pos[deck];
            if(run&&t&&pos[deck]>=t->frames()) {
                DeckState expected=DeckState::playing;
                deckStates[deck].compare_exchange_strong(expected,DeckState::ended);
                states[deck]=DeckState::ended;
            }
        }
        if(bridgeEnding&&bridgeGain<1e-5){bridge.reset();bridgeEnding=false;bridgeGain=0;}
        for(size_t ch=0;ch<2;++ch) {
            double sample=mix[ch]*master;
            if(!std::isfinite(sample))sample=0;
            if(std::abs(sample)>.98)++clipped;
            float safe=float(std::clamp(sample,-.98,.98));
            output[2*n+ch]=safe;blockPeak=std::max(blockPeak,std::abs(safe));
        }
    }
    bridgeActive.store(bridge.source?bridge.deck:-1);
    bridgeFrames.store(bridge.elapsed);if(bridgeRunningMode.load()==BridgeMode::granular)bridgeReadFrame.store(bridge.readPosition());
    positions[0].store(pos[0]);positions[1].store(pos[1]);
    peak.store(blockPeak,std::memory_order_relaxed);clips.fetch_add(clipped,std::memory_order_relaxed);
    if(captureBuffer) {
        const size_t written=capturedFrames.load(std::memory_order_relaxed);
        const size_t amount=std::min(count,captureCapacity-written);
        std::copy_n(output,amount*2,captureBuffer+written*2);
        capturedFrames.store(written+amount,std::memory_order_release);
    }
    const auto elapsed=std::chrono::duration<double>(std::chrono::steady_clock::now()-start).count();
    cpu.store(count ? float(100*elapsed/(count/rate)) : 0,std::memory_order_relaxed);
}

std::string report(const Session& s) {
    std::ostringstream o; o<<std::setprecision(12);
    auto array=[&](const auto& a){o<<'[';bool comma=false;for(auto v:a){if(comma)o<<',';o<<finite(v);comma=true;}o<<']';};
    o<<"{\n\"schema\":1,\"sample_rate\":48000,\"fft\":2048,\"hop\":1024,\"smoothing_seconds\":"<<s.smoothingSeconds
     <<",\n\"controller\":\"reconstructed band energy mapping; no sensitivity calibration\","
     <<"\n\"output_state\":\"estimated, uncorrelated band powers and analytic filter response; not measured\","
     <<"\n\"weighting\":\"each track contributes half\",\n\"feature_names\":[";
    for(size_t d=0;d<dimensions;++d){if(d)o<<',';o<<'"'<<names[d]<<'"';}
    o<<"],\n\"mean\":";array(s.model.mean);o<<",\n\"standard_deviation\":";array(s.model.scale);
    o<<",\n\"retained\":"<<s.model.retained<<",\n\"eigenvalues\":";array(s.model.eigenvalues);
    o<<",\n\"explained_variance\":";array(s.model.variance);
    o<<",\n\"normalized_reconstruction_mse\":"<<s.model.reconstructionError<<",\n\"loadings\":[";
    for(size_t k=0;k<components;++k){if(k)o<<',';array(s.model.loadings[k]);}
    o<<"],\n\"excursion_direction\":";array(s.model.excursion);o<<",\n\"tracks\":[";
    for(size_t d=0;d<2;++d) {
        if(d)o<<',';o<<"{\"deck\":\""<<(d?'B':'A')<<"\",\"smoothing_seconds\":"<<(s.tracks[d]?s.tracks[d]->smoothingSeconds:0)<<",\"observations\":[";
        if(s.tracks[d]) {bool comma=false;for(const auto& obs:s.tracks[d]->observations){
            if(comma)o<<',';comma=true;o<<"{\"seconds\":"<<obs.seconds<<",\"features\":";array(obs.x);
            o<<",\"projected\":";array(s.model.project(obs.x));o<<'}';}}
        o<<"]}";
    }
    o<<"]\n}\n";return o.str();
}
} // namespace lsf
