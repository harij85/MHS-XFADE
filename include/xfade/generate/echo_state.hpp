#pragma once

// EchoStateNetwork — a small recurrent network that learns, as the music plays, what comes next.
//
// Reservoir computing (Lukoševičius & Jaeger 2009): a fixed, sparse, random recurrent layer keeps a
// fading memory of recent inputs; only the linear readout learns. Training is one normalised-LMS step
// per observation (no backpropagation), so the cost is fixed and tiny: for 32 neurons and 6 inputs,
// a few thousand multiply-adds per beat.
//
// Inputs are centred on a slow running mean (kMeanRate) before they reach the reservoir: slice levels
// sit around -2 (log energy), which would otherwise saturate tanh and leave the state uninformative.
// The readout predicts the centred next observation; predict() adds the mean back.
//
//   h_t = (1 - a) h_{t-1} + a tanh(W_in x_t + W h_{t-1} + b)
//   y^_{t+1} = W_out [h_t; x_t; 1]
//   W_out += mu e z^T / (eps + |z|^2),   e = x_{t+1} - y^_{t+1},   z = [h_t; x_t; 1]
//
// Self-supervised: the target is simply the next observation. Seeded, so runs are reproducible.
// The recurrent weights are scaled to spectral radius < 1 (echo state property: state stays bounded
// and forgets its start). Readout updates are clamped, and a non-finite input or error is ignored.
//
// Two baselines with the same interface, for gate N2 (the network must beat them to be used):
//   PersistencePredictor  y^_{t+1} = x_t
//   LinearPredictor       NLMS on [x_t; x_{t-1}; 1]
//
// prepare() allocates nothing (fixed-size arrays); everything is noexcept. Not thread-safe: one owner
// (the analysis worker). Never called from the audio callback.

#include <array>
#include <cstddef>
#include <cstdint>

namespace xfade::generate {

constexpr std::size_t kSliceDims = 6;
using SliceVector = std::array<float, kSliceDims>;

class EchoStateNetwork {
public:
    static constexpr std::size_t kNeurons = 32;
    static constexpr std::size_t kConnections = 4;   // recurrent inputs per neuron (sparse)
    static constexpr std::size_t kReadout = kNeurons + kSliceDims + 1;
    static constexpr float kLeak = 0.5f;
    static constexpr float kSpectralRadius = 0.9f;
    static constexpr float kInputScale = 0.5f;
    static constexpr float kStep = 0.1f;             // NLMS mu
    static constexpr float kMaxWeight = 8.0f;
    static constexpr float kMeanRate = 0.05f;

    void prepare(std::uint64_t seed) noexcept;
    void reset_state() noexcept;   // forget the recent past, keep what was learned
    void reset() noexcept;         // forget everything (new track)

    // Prediction of the next observation from the current state.
    SliceVector predict() const noexcept;
    // Observe x: learn from the error of the previous prediction, then advance the state.
    void learn(const SliceVector& x) noexcept;
    // Advance the state with x without learning (e.g. replaying chosen material).
    void advance(const SliceVector& x) noexcept;

    std::uint64_t observations() const noexcept { return observations_; }

private:
    void step_state(const SliceVector& x) noexcept;

    std::array<std::array<float, kSliceDims>, kNeurons> w_in_{};
    std::array<float, kNeurons> bias_{};
    std::array<std::array<std::uint8_t, kConnections>, kNeurons> link_{};
    std::array<std::array<float, kConnections>, kNeurons> w_rec_{};
    std::array<std::array<float, kReadout>, kSliceDims> w_out_{};
    std::array<float, kNeurons> h_{};
    SliceVector x_{};          // last observation (centred)
    SliceVector mean_{};       // running mean of the observations
    bool has_mean_ = false;
    bool has_x_ = false;
    std::uint64_t observations_ = 0;
};

class PersistencePredictor {
public:
    void reset() noexcept { has_ = false; }
    SliceVector predict() const noexcept { return x_; }
    void learn(const SliceVector& x) noexcept { x_ = x; has_ = true; }
private:
    SliceVector x_{};
    bool has_ = false;
};

class LinearPredictor {
public:
    static constexpr std::size_t kInputs = 2 * kSliceDims + 1;
    static constexpr float kStep = 0.1f;
    void reset() noexcept;
    SliceVector predict() const noexcept;
    void learn(const SliceVector& x) noexcept;
private:
    std::array<float, kInputs> regressors() const noexcept;
    std::array<std::array<float, kInputs>, kSliceDims> w_{};
    SliceVector x0_{}, x1_{};
    std::uint64_t seen_ = 0;
};

// Mean squared error of a prediction (diagnostics and gate N2).
float squared_error(const SliceVector& predicted, const SliceVector& actual) noexcept;

} // namespace xfade::generate
