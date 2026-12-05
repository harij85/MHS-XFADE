#pragma once
#include "Neural.hpp"

namespace lsf {
constexpr size_t melodyFirstNote=36, melodyNotes=49;
constexpr size_t melodyHold=melodyNotes, melodyRest=melodyNotes+1, melodyTokens=melodyNotes+2;
constexpr size_t melodyInputs=3*melodyTokens+4;
struct MelodyStep {
    uint8_t token{uint8_t(melodyRest)};
    float velocity{.7f}, confidence{};
    uint64_t sourceFrame{};
    int midi{-1};
};
struct MusicalModel {
    DenseNetwork<melodyInputs,melodyTokens> network,initialNetwork;
    std::vector<MelodyStep> steps;
    std::array<float,melodyNotes> pitchHistogram{};
    std::array<NeuralCode,melodyNotes> pitchCodes{};
    std::array<bool,melodyNotes> pitchAvailable{};
    uint64_t sourceBegin{},sourceEnd{},stepFrames{};
    double bpm{120},initialCrossEntropy{},trainedCrossEntropy{},voicedFraction{};
    size_t extractedAttacks{},uniquePitches{};
    bool ready{};
};
std::shared_ptr<const MusicalModel> trainMusical(const Track&,const NeuralModel&,double bpm);
struct MusicalEvent {
    uint64_t step{};
    int midi{-1};
    bool attack{},rest{};
    float velocity{.7f};
    NeuralCode timbreCode{};
    uint64_t sourceFrame{};
    float neuralProbability{};
};
struct MelodyComposer {
    std::array<uint8_t,32> history{};
    uint64_t cursor{};
    uint32_t random{0x91ad34};
    int lastPitch{-1};
    void prime(const MusicalModel&,uint64_t sourcePosition) noexcept;
    MusicalEvent next(const MusicalModel&,const NeuralModel&,const Latent&,bool pca) noexcept;
};
struct MusicalParameters {
    uint64_t generation{},step{},atFrame{};
    int midi{-1};
    bool attack{},rest{};
    float velocity{.7f};
    std::array<float,16> harmonics{};
};
MusicalParameters musicalParameters(const NeuralModel&,const MusicalEvent&,uint64_t generation,double bpm) noexcept;
struct MusicalSynth {
    struct Voice {
        std::array<double,16> sine{},cosine{},stepSin{},stepCos{},gain{};
        double envelope{},velocity{};
        uint64_t age{};
        bool active{},release{};
    };
    std::array<Voice,4> voices{};
    double previous{},dc{};
    MusicalSynth() noexcept=default;
    void reset() noexcept {*this={};}
    void set(const MusicalParameters&) noexcept;
    float next() noexcept;
};
struct MusicalAudio {
    Queue<MusicalParameters> queue;
    MusicalSynth synth;
    std::atomic<int> midi{-1};
    std::atomic<uint64_t> attacks{0};
    std::atomic<uint64_t> lateNotes{0}, maximumLateness{0};
    MusicalParameters pending;
    bool hasPending{}; // audio thread only
};
std::string musicalReport(const MusicalModel&);
} // namespace lsf
