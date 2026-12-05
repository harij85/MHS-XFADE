#include "xfade/generate/echo_state.hpp"

#include <algorithm>
#include <cmath>

namespace xfade::generate {

namespace {

// splitmix64: a small, well-mixed seeded generator (no <random> state to allocate).
struct Rng {
    std::uint64_t s;
    std::uint64_t next() noexcept {
        std::uint64_t z = (s += 0x9e3779b97f4a7c15ull);
        z = (z ^ (z >> 30)) * 0xbf58476d1ce4e5b9ull;
        z = (z ^ (z >> 27)) * 0x94d049bb133111ebull;
        return z ^ (z >> 31);
    }
    float uniform() noexcept { return static_cast<float>(static_cast<double>(next() >> 11) / 9007199254740992.0) * 2.0f - 1.0f; }
};

bool finite(const SliceVector& x) noexcept {
    for (float v : x)
        if (!std::isfinite(v)) return false;
    return true;
}

} // namespace

void EchoStateNetwork::prepare(std::uint64_t seed) noexcept {
    Rng rng{seed};
    for (auto& row : w_in_)
        for (auto& w : row) w = kInputScale * rng.uniform();
    for (auto& b : bias_) b = 0.1f * rng.uniform();
    for (std::size_t n = 0; n < kNeurons; ++n)
        for (std::size_t k = 0; k < kConnections; ++k) {
            link_[n][k] = static_cast<std::uint8_t>(rng.next() % kNeurons);
            w_rec_[n][k] = rng.uniform();
        }
    // Scale the sparse recurrent matrix to the target spectral radius, estimated by power iteration.
    std::array<float, kNeurons> v{}, u{};
    v.fill(1.0f);
    float radius = 0.0f;
    for (int it = 0; it < 100; ++it) {
        u.fill(0.0f);
        for (std::size_t n = 0; n < kNeurons; ++n)
            for (std::size_t k = 0; k < kConnections; ++k) u[n] += w_rec_[n][k] * v[link_[n][k]];
        float norm = 0.0f;
        for (float x : u) norm += x * x;
        norm = std::sqrt(norm);
        if (norm < 1e-12f) break;
        float vnorm = 0.0f;
        for (float x : v) vnorm += x * x;
        radius = norm / std::sqrt(vnorm);
        for (std::size_t n = 0; n < kNeurons; ++n) v[n] = u[n] / norm;
    }
    if (radius > 1e-6f)
        for (auto& row : w_rec_)
            for (auto& w : row) w *= kSpectralRadius / radius;
    reset();
}

void EchoStateNetwork::reset_state() noexcept {
    h_.fill(0.0f);
    x_.fill(0.0f);
    has_x_ = false;
}

namespace {
SliceVector centred(const SliceVector& x, const SliceVector& mean) noexcept {
    SliceVector c{};
    for (std::size_t d = 0; d < kSliceDims; ++d) c[d] = x[d] - mean[d];
    return c;
}
} // namespace

void EchoStateNetwork::reset() noexcept {
    for (auto& row : w_out_) row.fill(0.0f);
    observations_ = 0;
    mean_.fill(0.0f);
    has_mean_ = false;
    reset_state();
}

SliceVector EchoStateNetwork::predict() const noexcept {
    if (!has_x_) return mean_;
    SliceVector y{};
    for (std::size_t d = 0; d < kSliceDims; ++d) {
        const auto& w = w_out_[d];
        float acc = w[kReadout - 1];
        for (std::size_t n = 0; n < kNeurons; ++n) acc += w[n] * h_[n];
        for (std::size_t j = 0; j < kSliceDims; ++j) acc += w[kNeurons + j] * x_[j];
        y[d] = acc + mean_[d];
    }
    return y;
}

void EchoStateNetwork::step_state(const SliceVector& x) noexcept {
    std::array<float, kNeurons> next{};
    for (std::size_t n = 0; n < kNeurons; ++n) {
        float a = bias_[n];
        for (std::size_t j = 0; j < kSliceDims; ++j) a += w_in_[n][j] * x[j];
        for (std::size_t k = 0; k < kConnections; ++k) a += w_rec_[n][k] * h_[link_[n][k]];
        next[n] = (1.0f - kLeak) * h_[n] + kLeak * std::tanh(a);
    }
    h_ = next;
    x_ = x;
    has_x_ = true;
}

void EchoStateNetwork::learn(const SliceVector& raw) noexcept {
    if (!finite(raw)) return;
    if (!has_mean_) {
        mean_ = raw;
        has_mean_ = true;
    }
    const SliceVector x = centred(raw, mean_);
    if (has_x_) {
        // z = [h; x_prev; 1], the same regressors predict() used.
        std::array<float, kReadout> z{};
        for (std::size_t n = 0; n < kNeurons; ++n) z[n] = h_[n];
        for (std::size_t j = 0; j < kSliceDims; ++j) z[kNeurons + j] = x_[j];
        z[kReadout - 1] = 1.0f;
        float zz = 1e-3f;
        for (float v : z) zz += v * v;
        const SliceVector y = predict();
        for (std::size_t d = 0; d < kSliceDims; ++d) {
            const float e = raw[d] - y[d];
            if (!std::isfinite(e)) continue;
            const float g = kStep * e / zz;
            for (std::size_t i = 0; i < kReadout; ++i)
                w_out_[d][i] = std::clamp(w_out_[d][i] + g * z[i], -kMaxWeight, kMaxWeight);
        }
    }
    step_state(x);
    for (std::size_t d = 0; d < kSliceDims; ++d) mean_[d] += kMeanRate * (raw[d] - mean_[d]);
    ++observations_;
}

void EchoStateNetwork::advance(const SliceVector& raw) noexcept {
    if (finite(raw)) step_state(has_mean_ ? centred(raw, mean_) : raw);
}

void LinearPredictor::reset() noexcept {
    for (auto& row : w_) row.fill(0.0f);
    x0_.fill(0.0f);
    x1_.fill(0.0f);
    seen_ = 0;
}

std::array<float, LinearPredictor::kInputs> LinearPredictor::regressors() const noexcept {
    std::array<float, kInputs> z{};
    for (std::size_t j = 0; j < kSliceDims; ++j) {
        z[j] = x0_[j];
        z[kSliceDims + j] = x1_[j];
    }
    z[kInputs - 1] = 1.0f;
    return z;
}

SliceVector LinearPredictor::predict() const noexcept {
    if (seen_ < 2) return x0_;
    const auto z = regressors();
    SliceVector y{};
    for (std::size_t d = 0; d < kSliceDims; ++d) {
        float acc = 0.0f;
        for (std::size_t i = 0; i < kInputs; ++i) acc += w_[d][i] * z[i];
        y[d] = acc;
    }
    return y;
}

void LinearPredictor::learn(const SliceVector& x) noexcept {
    if (!finite(x)) return;
    if (seen_ >= 2) {
        const auto z = regressors();
        float zz = 1e-3f;
        for (float v : z) zz += v * v;
        const SliceVector y = predict();
        for (std::size_t d = 0; d < kSliceDims; ++d) {
            const float g = kStep * (x[d] - y[d]) / zz;
            for (std::size_t i = 0; i < kInputs; ++i) w_[d][i] = std::clamp(w_[d][i] + g * z[i], -8.0f, 8.0f);
        }
    }
    x1_ = x0_;
    x0_ = x;
    ++seen_;
}

float squared_error(const SliceVector& p, const SliceVector& a) noexcept {
    float e = 0.0f;
    for (std::size_t d = 0; d < kSliceDims; ++d) e += (p[d] - a[d]) * (p[d] - a[d]);
    return e / static_cast<float>(kSliceDims);
}

} // namespace xfade::generate
