#pragma once

// TransitionMlp — a small feed-forward network that predicts the next slice from the last two,
// retrained in the background on what the deck has played (Sprint 6N).
//
// Ported from the latent-space-fader research POC (branch codex/latent-space-fader-poc,
// experiments/latent-space-fader/src/Material.cpp @ 546cfb6): the same 12 -> 32 tanh -> 6 shape,
// deterministic uniform(+-0.1) initialisation with zero biases, Adam (lr 0.004, beta 0.9 / 0.999),
// minibatches of 16, gradients clipped to +-1, outputs clamped to +-4.
// Deviations: inputs are XFADE's 6 slice features (not PCA codes); training runs on a bounded window
// of the deck's own recent slices, warm-started from the previous weights for kEpochs epochs, instead
// of 140 epochs on a whole decoded file (a Live device never has the file); every 5th example is held
// out for validation, as in the POC.
//
// Fixed-size storage, no allocation; train() is bounded (kMaxExamples x kEpochs). Worker thread only.

#include <array>
#include <cstddef>
#include <cstdint>

#include "xfade/generate/echo_state.hpp"

namespace xfade::generate {

class TransitionMlp {
public:
    static constexpr std::size_t kInputs = 2 * kSliceDims;
    static constexpr std::size_t kHidden = 32;
    static constexpr std::size_t kWeights = kInputs * kHidden + kHidden + kSliceDims * kHidden + kSliceDims;
    static constexpr std::size_t kMaxExamples = 192;
    static constexpr std::size_t kEpochs = 40;
    static constexpr std::size_t kBatch = 16;
    static constexpr float kRate = 0.004f;

    struct Example {
        SliceVector current{}, older{}, target{};
    };

    void prepare(std::uint32_t seed) noexcept;
    bool trained() const noexcept { return trained_; }
    SliceVector infer(const SliceVector& current, const SliceVector& older) const noexcept;
    // Trains on examples[0..count) (oldest first). Returns the held-out validation loss.
    float train(const std::array<Example, kMaxExamples>& examples, std::size_t count) noexcept;
    float validation_loss() const noexcept { return validation_; }

private:
    static constexpr std::size_t kB1 = kInputs * kHidden, kW2 = kB1 + kHidden, kB2 = kW2 + kSliceDims * kHidden;
    std::array<float, kWeights> w_{}, m_{}, v_{}, g_{};
    std::uint64_t updates_ = 0;
    std::uint32_t rng_ = 0x56daff1;
    bool trained_ = false;
    float validation_ = 0.0f;
};

} // namespace xfade::generate
