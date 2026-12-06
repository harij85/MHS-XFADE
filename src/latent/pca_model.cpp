#include "xfade/latent/pca_model.hpp"

#include <algorithm>
#include <cmath>
#include <fstream>
#include <numeric>
#include <sstream>
#include <stdexcept>

namespace xfade::latent {

void jacobi_diagonalise(double* a, std::size_t n, double* vectors) noexcept {
    for (std::size_t i = 0; i < n * n; ++i) vectors[i] = 0.0;
    for (std::size_t i = 0; i < n; ++i) vectors[i * n + i] = 1.0;
    // Cyclic Jacobi: rotate away each off-diagonal element in turn until they are all ~0.
    for (int sweep = 0; sweep < 100; ++sweep) {
        double off = 0.0;
        for (std::size_t p = 0; p < n; ++p)
            for (std::size_t q = p + 1; q < n; ++q) off += a[p * n + q] * a[p * n + q];
        if (off < 1e-24) break;
        for (std::size_t p = 0; p < n; ++p) {
            for (std::size_t q = p + 1; q < n; ++q) {
                const double apq = a[p * n + q];
                if (std::abs(apq) < 1e-300) continue;
                const double theta = (a[q * n + q] - a[p * n + p]) / (2.0 * apq);
                const double t = (theta >= 0.0 ? 1.0 : -1.0) / (std::abs(theta) + std::sqrt(theta * theta + 1.0));
                const double c = 1.0 / std::sqrt(t * t + 1.0), s = t * c;
                for (std::size_t r = 0; r < n; ++r) { // A <- A J (columns p, q)
                    const double arp = a[r * n + p], arq = a[r * n + q];
                    a[r * n + p] = c * arp - s * arq;
                    a[r * n + q] = s * arp + c * arq;
                }
                for (std::size_t r = 0; r < n; ++r) { // A <- J^T A (rows p, q)
                    const double apr = a[p * n + r], aqr = a[q * n + r];
                    a[p * n + r] = c * apr - s * aqr;
                    a[q * n + r] = s * apr + c * aqr;
                }
                for (std::size_t r = 0; r < n; ++r) { // V <- V J
                    const double vrp = vectors[r * n + p], vrq = vectors[r * n + q];
                    vectors[r * n + p] = c * vrp - s * vrq;
                    vectors[r * n + q] = s * vrp + c * vrq;
                }
            }
        }
    }
}

std::vector<double> symmetric_eigen(std::vector<double> a, std::size_t n, std::vector<double>& vectors) {
    vectors.assign(n * n, 0.0);
    jacobi_diagonalise(a.data(), n, vectors.data());
    // Sort descending, with a sign convention (largest-magnitude entry positive) for reproducibility.
    std::vector<std::size_t> order(n);
    std::iota(order.begin(), order.end(), 0);
    std::sort(order.begin(), order.end(), [&](std::size_t i, std::size_t j) { return a[i * n + i] > a[j * n + j]; });
    std::vector<double> values(n), sorted(n * n);
    for (std::size_t c = 0; c < n; ++c) {
        const std::size_t src = order[c];
        values[c] = a[src * n + src];
        std::size_t big = 0;
        for (std::size_t r = 1; r < n; ++r)
            if (std::abs(vectors[r * n + src]) > std::abs(vectors[big * n + src])) big = r;
        const double sign = vectors[big * n + src] < 0.0 ? -1.0 : 1.0;
        for (std::size_t r = 0; r < n; ++r) sorted[r * n + c] = sign * vectors[r * n + src];
    }
    vectors = sorted;
    return values;
}

PcaModel::Mask PcaModel::core_features_mask() noexcept {
    Mask m{};
    for (std::size_t f = 0; f < kDims; ++f) m[f] = f < features::kCoreFeatureCount;
    return m;
}

PcaModel PcaModel::fit(const std::vector<FeatureVector>& rows, std::size_t components, const Mask& mask) {
    if (rows.size() < 3) throw std::invalid_argument("PCA fit needs at least 3 rows");
    if (components < 1 || components > kMaxComponents) throw std::invalid_argument("PCA components must be 1..8");
    const double n = static_cast<double>(rows.size());

    PcaModel m;
    m.mask_ = mask;
    std::array<double, kDims> mean{}, var{};
    for (const auto& r : rows)
        for (std::size_t f = 0; f < kDims; ++f) mean[f] += r[f];
    for (auto& v : mean) v /= n;
    for (const auto& r : rows)
        for (std::size_t f = 0; f < kDims; ++f) var[f] += (r[f] - mean[f]) * (r[f] - mean[f]);
    for (std::size_t f = 0; f < kDims; ++f) {
        m.mean_[f] = static_cast<float>(mean[f]);
        m.scale_[f] = static_cast<float>(std::max(std::sqrt(var[f] / (n - 1.0)), kMinScale));
    }

    // Covariance of the standardised data (= correlation matrix for non-constant features).
    std::vector<double> cov(kDims * kDims, 0.0);
    std::array<double, kDims> z{};
    for (const auto& r : rows) {
        for (std::size_t f = 0; f < kDims; ++f) z[f] = mask[f] ? (r[f] - mean[f]) / m.scale_[f] : 0.0;
        for (std::size_t i = 0; i < kDims; ++i)
            for (std::size_t j = i; j < kDims; ++j) cov[i * kDims + j] += z[i] * z[j];
    }
    for (std::size_t i = 0; i < kDims; ++i)
        for (std::size_t j = i; j < kDims; ++j) cov[j * kDims + i] = cov[i * kDims + j] /= (n - 1.0);

    std::vector<double> vectors;
    m.eigenvalues_ = symmetric_eigen(cov, kDims, vectors);
    // Masked features contribute zero-variance dimensions: drop their (zero) eigenvalues from the
    // spectrum so explained-variance shares refer to the features actually used.
    const auto used = static_cast<std::size_t>(std::count(mask.begin(), mask.end(), true));
    m.eigenvalues_.resize(used);
    m.k_ = components;
    for (std::size_t c = 0; c < components; ++c)
        for (std::size_t f = 0; f < kDims; ++f) m.w_[c][f] = static_cast<float>(vectors[f * kDims + c]);
    return m;
}

void PcaModel::project(const FeatureVector& x, LatentVector& z) const noexcept {
    z.fill(0.0f);
    for (std::size_t c = 0; c < k_; ++c) {
        double s = 0.0;
        for (std::size_t f = 0; f < kDims; ++f)
            if (mask_[f]) s += static_cast<double>(w_[c][f]) * (x[f] - mean_[f]) / scale_[f];
        z[c] = static_cast<float>(s);
    }
}

void PcaModel::reconstruct(const LatentVector& z, FeatureVector& x) const noexcept {
    for (std::size_t f = 0; f < kDims; ++f) {
        double s = 0.0;
        for (std::size_t c = 0; c < k_; ++c) s += static_cast<double>(w_[c][f]) * z[c];
        x[f] = static_cast<float>(mean_[f] + scale_[f] * s);
    }
}

double PcaModel::explained_variance(std::size_t component) const noexcept {
    const double total = std::accumulate(eigenvalues_.begin(), eigenvalues_.end(), 0.0);
    return component < eigenvalues_.size() && total > 0.0 ? eigenvalues_[component] / total : 0.0;
}

double PcaModel::cumulative_explained(std::size_t components) const noexcept {
    double s = 0.0;
    for (std::size_t c = 0; c < components; ++c) s += explained_variance(c);
    return s;
}

std::size_t PcaModel::components_for(const std::vector<double>& eigenvalues, double share, std::size_t lo, std::size_t hi) {
    const double total = std::accumulate(eigenvalues.begin(), eigenvalues.end(), 0.0);
    double acc = 0.0;
    std::size_t k = 0;
    while (k < eigenvalues.size() && acc < share * total) acc += eigenvalues[k++];
    return std::clamp(k, lo, hi);
}

void PcaModel::save(const std::filesystem::path& path, const std::string& note) const {
    std::ofstream out(path);
    if (!out) throw std::runtime_error("cannot write " + path.string());
    out.precision(9);
    out << "xfade_pca_model 1\nschema " << features::kSchemaVersion << "\ndims " << kDims << "\ncomponents " << k_
        << "\nnote " << note << "\nmean";
    for (float v : mean_) out << ' ' << v;
    out << "\nmask";
    for (bool used : mask_) out << ' ' << (used ? 1 : 0);
    out << "\nscale";
    for (float v : scale_) out << ' ' << v;
    out << "\neigenvalues";
    for (double v : eigenvalues_) out << ' ' << v;
    for (std::size_t c = 0; c < k_; ++c) {
        out << "\ncomponent";
        for (float v : w_[c]) out << ' ' << v;
    }
    out << '\n';
}

PcaModel PcaModel::load(const std::filesystem::path& path) {
    std::ifstream in(path);
    if (!in) throw std::runtime_error("cannot open " + path.string());
    PcaModel m;
    m.mask_.fill(true); // files without a mask line use every feature
    std::string line, key;
    std::size_t components_read = 0;
    unsigned schema = 0, dims = 0;
    while (std::getline(in, line)) {
        std::istringstream s(line);
        s >> key;
        if (key == "schema") s >> schema;
        else if (key == "dims") s >> dims;
        else if (key == "components") s >> m.k_;
        else if (key == "mean") for (auto& v : m.mean_) s >> v;
        else if (key == "scale") for (auto& v : m.scale_) s >> v;
        else if (key == "mask") for (auto& used : m.mask_) { int b = 0; s >> b; used = b != 0; }
        else if (key == "eigenvalues") for (double v; s >> v;) m.eigenvalues_.push_back(v);
        else if (key == "component" && components_read < kMaxComponents) for (auto& v : m.w_[components_read++]) s >> v;
    }
    if (schema != features::kSchemaVersion || dims != kDims)
        throw std::runtime_error(path.string() + ": model is for feature schema " + std::to_string(schema) + " / " +
                                 std::to_string(dims) + " dims, this build uses " + std::to_string(features::kSchemaVersion) +
                                 " / " + std::to_string(kDims));
    if (m.k_ < 1 || m.k_ > kMaxComponents || components_read != m.k_) throw std::runtime_error(path.string() + ": malformed model");
    for (float v : m.scale_)
        if (!(v > 0.0f) || !std::isfinite(v)) throw std::runtime_error(path.string() + ": invalid scale");
    return m;
}

} // namespace xfade::latent
