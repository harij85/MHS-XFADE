#include "xfade/latent/view_map.hpp"

#include <algorithm>
#include <cmath>

namespace xfade::latent {

void ViewMap::add(int deck, const FeatureVector& x) noexcept {
    const int d = deck & 1;
    Row& r = rows_[static_cast<std::size_t>(d)][head_[d]];
    for (std::size_t f = 0; f < kUsed; ++f) r[f] = std::isfinite(x[f]) ? x[f] : 0.0f;
    head_[d] = (head_[d] + 1) % kRowsPerDeck;
    count_[d] = std::min(count_[d] + 1, kRowsPerDeck);
}

void ViewMap::clear() noexcept {
    head_ = {};
    count_ = {};
    valid_ = false;
}

float ViewMap::loading(std::size_t component, std::size_t feature) const noexcept {
    return component < kComponents && feature < kUsed ? w_[component][feature] : 0.0f;
}

void ViewMap::project(const FeatureVector& x, LatentVector& z) const noexcept {
    z.fill(0.0f);
    if (!valid_) return;
    for (std::size_t c = 0; c < kComponents; ++c) {
        double s = 0.0;
        for (std::size_t f = 0; f < kUsed; ++f) s += static_cast<double>(w_[c][f]) * (x[f] - mean_[f]) / scale_[f];
        z[c] = static_cast<float>(s);
    }
}

bool ViewMap::fit() noexcept {
    // Balanced: the same number of the most recent rows from each deck that has enough of them.
    const bool use_a = count_[0] >= kMinRows, use_b = count_[1] >= kMinRows;
    if (!use_a && !use_b) return valid_;
    const std::size_t per_deck = use_a && use_b ? std::min(count_[0], count_[1]) : std::max(count_[0], count_[1]);
    const auto for_each_row = [&](auto&& fn) {
        for (int d = 0; d < 2; ++d) {
            if (!(d == 0 ? use_a : use_b)) continue;
            for (std::size_t i = 0; i < per_deck; ++i) {
                const std::size_t idx = (head_[d] + kRowsPerDeck - per_deck + i) % kRowsPerDeck;
                fn(rows_[static_cast<std::size_t>(d)][idx]);
            }
        }
    };
    const double n = static_cast<double>(per_deck * ((use_a ? 1u : 0u) + (use_b ? 1u : 0u)));

    std::array<double, kUsed> mean{}, var{};
    for_each_row([&](const Row& r) { for (std::size_t f = 0; f < kUsed; ++f) mean[f] += r[f]; });
    for (auto& v : mean) v /= n;
    for_each_row([&](const Row& r) {
        for (std::size_t f = 0; f < kUsed; ++f) var[f] += (r[f] - mean[f]) * (r[f] - mean[f]);
    });
    std::array<float, kUsed> mean_f{}, scale_f{};
    for (std::size_t f = 0; f < kUsed; ++f) {
        mean_f[f] = static_cast<float>(mean[f]);
        scale_f[f] = static_cast<float>(std::max(std::sqrt(var[f] / (n - 1.0)), PcaModel::kMinScale));
    }
    cov_.fill(0.0);
    std::array<double, kUsed> z{};
    for_each_row([&](const Row& r) {
        for (std::size_t f = 0; f < kUsed; ++f) z[f] = (r[f] - mean[f]) / scale_f[f];
        for (std::size_t i = 0; i < kUsed; ++i)
            for (std::size_t j = i; j < kUsed; ++j) cov_[i * kUsed + j] += z[i] * z[j];
    });
    for (std::size_t i = 0; i < kUsed; ++i)
        for (std::size_t j = i; j < kUsed; ++j) cov_[j * kUsed + i] = cov_[i * kUsed + j] /= (n - 1.0);

    jacobi_diagonalise(cov_.data(), kUsed, vectors_.data());

    // The two largest eigenvalues, and the total (for the explained shares).
    std::array<std::size_t, kComponents> top{0, 1};
    double total = 0.0;
    for (std::size_t i = 0; i < kUsed; ++i) total += std::max(0.0, cov_[i * kUsed + i]);
    {
        std::size_t best = 0, second = 1;
        if (cov_[second * kUsed + second] > cov_[best * kUsed + best]) std::swap(best, second);
        for (std::size_t i = 2; i < kUsed; ++i) {
            const double v = cov_[i * kUsed + i];
            if (v > cov_[best * kUsed + best]) { second = best; best = i; }
            else if (v > cov_[second * kUsed + second]) second = i;
        }
        top = {best, second};
    }
    if (!(total > 0.0) || !std::isfinite(total)) return valid_; // constant input: keep what we had

    std::array<std::array<float, kUsed>, kComponents> w{};
    std::array<double, kComponents> explained{};
    for (std::size_t c = 0; c < kComponents; ++c) {
        explained[c] = std::max(0.0, cov_[top[c] * kUsed + top[c]]) / total;
        for (std::size_t f = 0; f < kUsed; ++f) w[c][f] = static_cast<float>(vectors_[f * kUsed + top[c]]);
    }

    // Match the previous basis (order, then sign), so a refit does not make the picture jump. Without a
    // previous basis: the PcaModel convention (largest-magnitude loading positive).
    const auto dot = [&](const std::array<float, kUsed>& a, const std::array<float, kUsed>& b) {
        double s = 0.0;
        for (std::size_t f = 0; f < kUsed; ++f) s += static_cast<double>(a[f]) * b[f];
        return s;
    };
    if (valid_) {
        const double same = std::abs(dot(w[0], w_[0])) + std::abs(dot(w[1], w_[1]));
        const double swapped = std::abs(dot(w[0], w_[1])) + std::abs(dot(w[1], w_[0]));
        if (swapped > same) {
            std::swap(w[0], w[1]);
            std::swap(explained[0], explained[1]);
        }
        for (std::size_t c = 0; c < kComponents; ++c)
            if (dot(w[c], w_[c]) < 0.0) for (auto& v : w[c]) v = -v;
    } else {
        for (auto& wc : w) {
            std::size_t big = 0;
            for (std::size_t f = 1; f < kUsed; ++f) if (std::abs(wc[f]) > std::abs(wc[big])) big = f;
            if (wc[big] < 0.0f) for (auto& v : wc) v = -v;
        }
    }
    for (const auto& wc : w)
        for (float v : wc) if (!std::isfinite(v)) return valid_;

    mean_ = mean_f;
    scale_ = scale_f;
    w_ = w;
    explained_ = explained;
    valid_ = true;
    ++fits_;
    return true;
}

} // namespace xfade::latent
