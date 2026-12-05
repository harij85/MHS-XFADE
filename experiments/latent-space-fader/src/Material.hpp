#pragma once
#include "Core.hpp"
#include "xfade/features/fft.hpp"

namespace lsf {
constexpr size_t tapFrames=256, tapCapacity=64, materialHidden=32;
using MaterialCode=std::array<float,components>;
struct AudioTapBlock {
    std::array<float,tapFrames*2> samples{};
    uint64_t epoch{},sequence{};
    uint32_t frames{};
    bool played{}; // real deck/bridge playback, including recorded rests
};
struct AudioTap {
    Queue<AudioTapBlock,tapCapacity> queue;
    AudioTapBlock staging;
    size_t fill{};
    uint64_t nextSequence{}; // callback only
    std::atomic<uint64_t> epoch{1}, published{0}, dropped{0}, consumed{0};
    void write(float left,float right,bool played = true) noexcept;
    void discontinuity() noexcept; // only while callback stopped or on callback
};
struct LiveFeatures {
    Features features{};
    MaterialCode current{},older{};
    uint64_t epoch{},sequence{},frames{},observations{};
    bool valid{};
};
class LiveAnalyzer {
    xfade::features::RealFft fft;
    std::array<float,window*2> rolling{};
    std::array<uint8_t,window> active{};
    std::array<float,window> hann{},mono{};
    std::array<float,window/2+1> spectrum{},previous{};
    std::array<std::array<double,window/2+1>,26> mel{};
    std::array<MaterialCode,128> history{};
    size_t write{},filled{},sinceHop{},historyHead{},historyCount{};
    size_t activeCount{};
    uint64_t expectedSequence{};
    bool hasPrevious{};
    Features smoothed{};
    Features compute();
public:
    LiveFeatures latest;
    LiveAnalyzer();
    void reset(uint64_t epoch) noexcept;
    void accept(const AudioTapBlock&,const struct MaterialModel&,double smoothing);
};
struct TransitionNetwork {
    static constexpr size_t inputs=2*components;
    static constexpr size_t count=inputs*materialHidden+materialHidden+components*materialHidden+components;
    std::array<float,count> weights{};
    MaterialCode infer(const MaterialCode&,const MaterialCode&) const noexcept;
};
struct MaterialFragment {uint64_t start{},frames{};MaterialCode code{};};
struct MaterialModel {
    const Track* trainedSource{}; // identity only; owning Session keeps immutable PCM alive
    Model basis;
    TransitionNetwork network,initialNetwork;
    std::vector<MaterialFragment> fragments;
    uint64_t sourceFrames{},fragmentFrames{};
    double bpm{120},initialLoss{},trainingLoss{},validationLoss{},meanBaselineLoss{};
    size_t trainingExamples{},validationExamples{};
    bool ready{};
    MaterialCode encode(const Features&) const noexcept;
    MaterialCode encodeLatent(const Latent&) const noexcept;
};
std::shared_ptr<const MaterialModel> trainMaterial(const Track&,const Model&,double bpm);
struct MaterialDecision {
    uint64_t generation{},atFrame{},start{},frames{},inputSequence{},inputEpoch{};
    size_t fragment{};
    float gain{1};
};
struct MaterialInference {
    size_t previous{size_t(-1)};
    MaterialCode prediction{};
    MaterialDecision decide(const MaterialModel&,const LiveFeatures&,const Latent&,bool pca,uint64_t generation,uint64_t atFrame) noexcept;
};
struct MaterialPlayer {
    struct Voice {uint64_t start{},frames{},position{};bool active{};};
    const Track* track{};
    std::array<Voice,4> voices{};
    Voice approved;
    uint64_t approvedSourceFrames{},holds{};
    bool start(const Track*,const MaterialModel&,const MaterialDecision&) noexcept;
    std::array<float,2> next(bool allowTrainedHold = false) noexcept;
    void reset() noexcept {*this={};}
};
struct MaterialAudio {
    std::array<AudioTap,2> taps;
    Queue<MaterialDecision> decisions;
    MaterialPlayer player;
    MaterialDecision pending;
    bool hasPending{},ready{};
    std::atomic<uint64_t> generation{0},inferences{0},playedFragments{0},invalidDecisions{0},lateDecisions{0};
    std::atomic<uint64_t> heldFragments{0};
    std::array<std::atomic<bool>,2> liveReady{};
    std::array<std::atomic<uint64_t>,2> liveEpoch{};
    std::array<std::atomic<float>,2> liveRmsDb{-120,-120};
    std::atomic<double> inferenceMicros{0};
    std::atomic<uint64_t> inputSequence{0},inputEpoch{0};
    std::atomic<size_t> selectedFragment{0};
};
std::string materialReport(const MaterialModel&);
} // namespace lsf
