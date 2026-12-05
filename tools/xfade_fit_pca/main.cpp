// xfade_fit_pca — fit the shared latent space of a track pair (latent brief §6, offline).
//
//   xfade_fit_pca <features_A.csv> <features_B.csv> <model_out.txt> [--share 0.9] [--min 4] [--max 8]
//
// Inputs are features.csv files written by xfade_features (XFADE's own listener, so fitted and live
// features are identical). Only audible frames are used, and both tracks contribute the same number of
// frames (the longer one is evenly subsampled) so neither dominates the space. Prints explained variance
// and each component's strongest loadings — the evidence for tying a component to a musical behaviour.

#include <algorithm>
#include <cmath>
#include <fstream>
#include <iostream>
#include <sstream>
#include <string>
#include <vector>

#include "xfade/latent/pca_model.hpp"

using namespace xfade;

namespace {

std::vector<latent::FeatureVector> read_audible(const std::string& path) {
    std::ifstream in(path);
    if (!in) throw std::runtime_error("cannot open " + path);
    std::string line;
    std::getline(in, line);
    if (line.rfind("schema_v" + std::to_string(features::kSchemaVersion) + "_", 0) != 0)
        throw std::runtime_error(path + ": not a FeatureSchema v" + std::to_string(features::kSchemaVersion) + " file");
    std::vector<latent::FeatureVector> rows;
    while (std::getline(in, line)) {
        std::istringstream s(line);
        std::string cell;
        std::getline(s, cell, ','); // time
        latent::FeatureVector v{};
        std::size_t f = 0;
        for (; f < latent::kDims && std::getline(s, cell, ','); ++f) v[f] = std::stof(cell);
        if (f == latent::kDims && v[features::kRmsDb] > -60.0f) rows.push_back(v);
    }
    return rows;
}

std::vector<latent::FeatureVector> subsample(const std::vector<latent::FeatureVector>& rows, std::size_t n) {
    std::vector<latent::FeatureVector> out;
    out.reserve(n);
    for (std::size_t i = 0; i < n; ++i) out.push_back(rows[i * rows.size() / n]);
    return out;
}

} // namespace

int main(int argc, char** argv) {
    if (argc < 4) {
        std::cerr << "usage: xfade_fit_pca <features_A.csv> <features_B.csv> <model_out.txt> [--share 0.9] [--min 4] [--max 8]\n";
        return 2;
    }
    double share = 0.9;
    std::size_t lo = 4, hi = 8;
    for (int i = 4; i + 1 < argc; i += 2) {
        const std::string k = argv[i];
        if (k == "--share") share = std::stod(argv[i + 1]);
        else if (k == "--min") lo = std::stoul(argv[i + 1]);
        else if (k == "--max") hi = std::stoul(argv[i + 1]);
    }
    try {
        const auto a = read_audible(argv[1]), b = read_audible(argv[2]);
        const std::size_t n = std::min(a.size(), b.size());
        auto rows = subsample(a, n);
        const auto bs = subsample(b, n);
        rows.insert(rows.end(), bs.begin(), bs.end());

        // Fit once with everything to see the spectrum, then keep k components.
        const auto mask = latent::PcaModel::core_features_mask(); // chroma excluded (see pca_model.hpp)
        const auto probe = latent::PcaModel::fit(rows, latent::kMaxComponents, mask);
        const std::size_t k = latent::PcaModel::components_for(probe.eigenvalues(), share, lo, hi);
        const auto model = latent::PcaModel::fit(rows, k, mask);
        model.save(argv[3], std::string(argv[1]) + " + " + argv[2] + ", " + std::to_string(n) + " frames each");

        std::cout << "frames: " << n << " per track, " << rows.size() << " total; components kept: " << k
                  << " (explained " << 100.0 * model.cumulative_explained(k) << "%, target " << 100.0 * share << "%)\n";
        for (std::size_t c = 0; c < k; ++c) {
            std::vector<std::size_t> order(latent::kDims);
            for (std::size_t f = 0; f < order.size(); ++f) order[f] = f;
            std::sort(order.begin(), order.end(), [&](std::size_t x, std::size_t y) {
                return std::abs(model.loading(c, x)) > std::abs(model.loading(c, y));
            });
            std::cout << "  PC" << c + 1 << " " << 100.0 * model.explained_variance(c) << "%:";
            for (std::size_t i = 0; i < 4; ++i)
                std::cout << ' ' << features::kFeatureNames[order[i]] << '(' << (model.loading(c, order[i]) > 0 ? '+' : '-')
                          << std::abs(model.loading(c, order[i])) << ')';
            std::cout << '\n';
        }
        return 0;
    } catch (const std::exception& e) {
        std::cerr << "xfade_fit_pca: " << e.what() << "\n";
        return 1;
    }
}
