#include "xfade/generate/transition_mlp.hpp"

#include <algorithm>
#include <cmath>

namespace xfade::generate {

namespace {
std::uint32_t xorshift(std::uint32_t& r) noexcept {
    r ^= r << 13;
    r ^= r >> 17;
    r ^= r << 5;
    return r;
}
} // namespace

void TransitionMlp::prepare(std::uint32_t seed) noexcept {
    rng_ = seed ? seed : 0x56daff1;
    for (auto& w : w_) w = static_cast<float>((static_cast<double>(xorshift(rng_)) / 4294967295.0 * 2.0 - 1.0) * 0.1);
    std::fill(w_.begin() + kB1, w_.begin() + kW2, 0.0f); // hidden biases
    std::fill(w_.begin() + kB2, w_.end(), 0.0f);         // output biases
    m_.fill(0.0f);
    v_.fill(0.0f);
    updates_ = 0;
    trained_ = false;
    validation_ = 0.0f;
}

SliceVector TransitionMlp::infer(const SliceVector& current, const SliceVector& older) const noexcept {
    std::array<float, kInputs> x{};
    std::copy(current.begin(), current.end(), x.begin());
    std::copy(older.begin(), older.end(), x.begin() + kSliceDims);
    std::array<float, kHidden> h{};
    for (std::size_t j = 0; j < kHidden; ++j) {
        float sum = w_[kB1 + j];
        for (std::size_t i = 0; i < kInputs; ++i) sum += w_[j * kInputs + i] * x[i];
        h[j] = std::tanh(sum);
    }
    SliceVector out{};
    for (std::size_t k = 0; k < kSliceDims; ++k) {
        float sum = w_[kB2 + k];
        for (std::size_t j = 0; j < kHidden; ++j) sum += w_[kW2 + k * kHidden + j] * h[j];
        out[k] = std::clamp(sum, -4.0f, 4.0f);
    }
    return out;
}

float TransitionMlp::train(const std::array<Example, kMaxExamples>& examples, std::size_t count) noexcept {
    count = std::min(count, kMaxExamples);
    // Every 5th example held out (as in the POC); the rest trained in a shuffled order.
    std::array<std::uint16_t, kMaxExamples> order{};
    std::size_t n_train = 0;
    for (std::size_t i = 0; i < count; ++i)
        if (i % 5) order[n_train++] = static_cast<std::uint16_t>(i);
    if (n_train < 4) return validation_;

    for (std::size_t epoch = 0; epoch < kEpochs; ++epoch) {
        for (std::size_t j = n_train - 1; j > 0; --j) std::swap(order[j], order[xorshift(rng_) % (j + 1)]);
        for (std::size_t start = 0; start < n_train; start += kBatch) {
            g_.fill(0.0f);
            const std::size_t batch = std::min(kBatch, n_train - start);
            for (std::size_t n = start; n < start + batch; ++n) {
                const Example& e = examples[order[n]];
                std::array<float, kInputs> x{};
                std::copy(e.current.begin(), e.current.end(), x.begin());
                std::copy(e.older.begin(), e.older.end(), x.begin() + kSliceDims);
                std::array<float, kHidden> h{}, dh{};
                for (std::size_t j = 0; j < kHidden; ++j) {
                    float sum = w_[kB1 + j];
                    for (std::size_t i = 0; i < kInputs; ++i) sum += w_[j * kInputs + i] * x[i];
                    h[j] = std::tanh(sum);
                }
                for (std::size_t k = 0; k < kSliceDims; ++k) {
                    float sum = w_[kB2 + k];
                    for (std::size_t j = 0; j < kHidden; ++j) sum += w_[kW2 + k * kHidden + j] * h[j];
                    const float err = 2.0f * (sum - e.target[k]) / static_cast<float>(batch * kSliceDims);
                    g_[kB2 + k] += err;
                    for (std::size_t j = 0; j < kHidden; ++j) {
                        g_[kW2 + k * kHidden + j] += err * h[j];
                        dh[j] += err * w_[kW2 + k * kHidden + j];
                    }
                }
                for (std::size_t j = 0; j < kHidden; ++j) {
                    const float err = dh[j] * (1.0f - h[j] * h[j]);
                    g_[kB1 + j] += err;
                    for (std::size_t i = 0; i < kInputs; ++i) g_[j * kInputs + i] += err * x[i];
                }
            }
            ++updates_;
            const double c1 = 1.0 - std::pow(0.9, static_cast<double>(updates_));
            const double c2 = 1.0 - std::pow(0.999, static_cast<double>(updates_));
            for (std::size_t i = 0; i < kWeights; ++i) {
                const float g = std::clamp(g_[i], -1.0f, 1.0f);
                m_[i] = 0.9f * m_[i] + 0.1f * g;
                v_[i] = 0.999f * v_[i] + 0.001f * g * g;
                w_[i] -= static_cast<float>(kRate * (m_[i] / c1) / (std::sqrt(v_[i] / c2) + 1e-8));
            }
        }
    }
    double loss = 0.0;
    std::size_t held = 0;
    for (std::size_t i = 0; i < count; i += 5) {
        loss += squared_error(infer(examples[i].current, examples[i].older), examples[i].target);
        ++held;
    }
    validation_ = held ? static_cast<float>(loss / static_cast<double>(held)) : 0.0f;
    trained_ = std::isfinite(validation_);
    if (!trained_) prepare(rng_); // never keep a broken network
    return validation_;
}

} // namespace xfade::generate
