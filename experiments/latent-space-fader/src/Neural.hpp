#pragma once
#include "Core.hpp"

namespace lsf {
struct MusicalModel;
struct MusicalAudio;
constexpr size_t neuralBands=128, neuralHidden=32;
using NeuralCode=std::array<float,components>;
using Spectrum=std::array<float,neuralBands>;
template<size_t In,size_t Out> struct DenseNetwork {
    static constexpr size_t parameters=In*neuralHidden+neuralHidden+neuralHidden*Out+Out;
    std::array<float,parameters> weights{};
    std::array<float,Out> infer(const std::array<float,In>& input) const noexcept {
        std::array<float,neuralHidden> h{};
        std::array<float,Out> output{};
        constexpr size_t b1=In*neuralHidden,w2=b1+neuralHidden,b2=w2+Out*neuralHidden;
        for(size_t j=0;j<neuralHidden;++j){float v=weights[b1+j];for(size_t i=0;i<In;++i)v+=weights[j*In+i]*input[i];h[j]=std::tanh(v);}
        for(size_t o=0;o<Out;++o){float v=weights[b2+o];for(size_t j=0;j<neuralHidden;++j)v+=weights[w2+o*neuralHidden+j]*h[j];output[o]=v;}
        return output;
    }
};
struct LearningEvidence {
    double initial{},training{},validation{},meanBaseline{};
    size_t trainingExamples{},validationExamples{},epochs{};
};
struct NeuralEvent { NeuralCode code{}; Latent renderedPosition{}; unsigned durationSteps{1}; uint64_t sourceFrame{}; };
struct NeuralModel {
    Model basis;
    DenseNetwork<components,neuralBands> decoder;
    DenseNetwork<components,neuralBands> initialDecoder; // reproducible untrained ablation
    DenseNetwork<2*components,components> predictor;
    LearningEvidence spectralEvidence,sequenceEvidence;
    std::shared_ptr<const MusicalModel> musical;
    std::vector<NeuralEvent> palette;
    double secondsToTrain{};
    size_t sourceFrames{};
    bool ready{};
    NeuralCode encode(const Latent&) const noexcept;
    Latent decodeCode(const NeuralCode&) const noexcept;
    Spectrum amplitudes(const NeuralCode&) const noexcept;
};
std::shared_ptr<const NeuralModel> trainNeural(const Track&,const Model&,double bpm = 120);
std::array<double,neuralBands> neuralFrequencies();
struct NeuralParameters {
    uint64_t generation{},event{};
    uint64_t sourceFrame{};
    Spectrum amplitudes{};
};
struct NeuralSynth {
    std::array<double,neuralBands> sine{},cosine{},stepSin{},stepCos{},amplitude{};
    Spectrum desired{};
    uint64_t noteAge{};
    NeuralSynth() noexcept;
    void reset() noexcept;
    void set(const NeuralParameters&) noexcept;
    float next() noexcept; // synthesis only: no model, source PCM, allocations or locks
};
struct CompositionEvidence {
    uint64_t event{};
    size_t paletteIndex{};
    double targetDistance{};
    NeuralCode predicted{},chosen{};
    Latent renderedPosition{};
    Latent target{};
    unsigned durationSteps{};
};
struct NeuralComposer {
    NeuralCode previous{},older{};
    size_t last{size_t(-1)};
    uint64_t events{};
    CompositionEvidence next(const NeuralModel&,const Latent& target,bool pcaGuidance) noexcept;
};
struct NeuralAudio {
    NeuralAudio();
    ~NeuralAudio();
    std::unique_ptr<MusicalAudio> musical;
    Queue<NeuralParameters> queue;
    NeuralSynth synth;
    std::atomic<uint64_t> generation{0}, inferences{0};
    std::atomic<double> inferenceMicros{0}, targetDistance{0};
    std::atomic<size_t> selectedEvent{0};
    bool ready{}; // callback only
};
std::string neuralReport(const NeuralModel&);
} // namespace lsf
