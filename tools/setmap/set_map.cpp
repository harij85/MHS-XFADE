#include "set_map.hpp"

#include <algorithm>
#include <cmath>
#include <limits>
#include <stdexcept>

namespace xfade::setmap {

namespace {

using features::Section;

bool audible(const FrameRecord& f, const SetMapConfig& c) { return f.values[features::kRmsDb] > c.audible_db; }

double median(std::vector<double> v) {
    if (v.empty()) return 0.0;
    std::sort(v.begin(), v.end());
    const std::size_t m = v.size() / 2;
    return v.size() % 2 ? v[m] : 0.5 * (v[m - 1] + v[m]);
}

double percentile(std::vector<double> v, double q) {
    if (v.empty()) return 0.0;
    std::sort(v.begin(), v.end());
    const auto i = static_cast<std::size_t>(std::floor(q * static_cast<double>(v.size() - 1)));
    return v[i];
}

// Tempo over a set of frames: the median of the valid estimates, valid when enough frames had one.
void tempo_of(const std::vector<const FrameRecord*>& frames, const SetMapConfig& c, bool& valid, double& bpm,
              double& share) {
    std::vector<double> bpms;
    for (const auto* f : frames)
        if (f->tempo_valid && f->bpm > 0.0) bpms.push_back(f->bpm);
    share = frames.empty() ? 0.0 : static_cast<double>(bpms.size()) / static_cast<double>(frames.size());
    valid = !bpms.empty() && share >= c.min_valid_tempo_share;
    bpm = median(std::move(bpms));
}

EdgeProfile edge_profile(const std::vector<const FrameRecord*>& frames, double start_s, double end_s,
                         const SetMapConfig& c) {
    EdgeProfile e;
    e.start_s = start_s;
    e.end_s = end_s;
    std::vector<const FrameRecord*> in;
    for (const auto* f : frames)
        if (f->time_s >= start_s && f->time_s <= end_s) in.push_back(f);
    std::array<std::size_t, 7> votes{};
    double rms = 0.0;
    for (const auto* f : in) {
        ++votes[static_cast<std::size_t>(f->section)];
        rms += f->values[features::kRmsDb];
    }
    e.mean_rms_db = in.empty() ? 0.0 : rms / static_cast<double>(in.size());
    // Most frequent section; ties go to the lower enum value (deterministic).
    std::size_t best = 0;
    for (std::size_t s = 1; s < votes.size(); ++s)
        if (votes[s] > votes[best]) best = s;
    e.dominant = static_cast<Section>(best);
    double share = 0.0;
    tempo_of(in, c, e.tempo_valid, e.bpm, share);
    return e;
}

std::vector<const FrameRecord*> audible_frames(const TrackAnalysis& t, const SetMapConfig& c) {
    std::vector<const FrameRecord*> out;
    for (const auto& f : t.frames)
        if (audible(f, c)) out.push_back(&f);
    return out;
}

double distance(const latent::LatentVector& a, const latent::LatentVector& b, std::size_t k) {
    double s = 0.0;
    for (std::size_t c = 0; c < k; ++c) s += (static_cast<double>(a[c]) - b[c]) * (static_cast<double>(a[c]) - b[c]);
    return std::sqrt(s);
}

} // namespace

const PairScore& SetMap::pair(std::size_t from, std::size_t to) const {
    const std::size_t n = tracks.size();
    if (from >= n || to >= n || from == to) throw std::out_of_range("SetMap::pair");
    return pairs[from * (n - 1) + (to < from ? to : to - 1)];
}

double tempo_gap(double bpm_a, double bpm_b) noexcept {
    // Exactly the controller's fold (transition_controller.cpp, choose()).
    double gap = 1e9;
    for (double ratio : {1.0, 2.0, 0.5}) gap = std::min(gap, std::abs(bpm_a / (bpm_b * ratio) - 1.0));
    return gap;
}

transition::Strategy auto_style(bool valid_a, double bpm_a, bool valid_b, double bpm_b) {
    // Drive a real controller: rest at A, then start a transition; Auto chooses on leaving Idle.
    transition::TransitionController controller;
    controller.prepare(48000.0);
    controller.set_strategy(transition::Strategy::Auto);
    transition::MusicalContext music;
    music.tempo_valid[0] = valid_a;
    music.tempo_valid[1] = valid_b;
    music.bpm[0] = bpm_a;
    music.bpm[1] = bpm_b;
    for (int d = 0; d < 2; ++d) music.period[d] = music.bpm[d] > 0.0 ? 48000.0 * 60.0 / music.bpm[d] : 0.0;
    controller.update(0.0f, 0, music);
    controller.update(0.2f, 48000, music);
    return controller.active_strategy();
}

std::string estimate_key(const std::array<double, 12>& chroma, double& strength) {
    // Krumhansl–Kessler key profiles (C major / C minor), rotated to every tonic.
    static constexpr std::array<double, 12> kMajor = {6.35, 2.23, 3.48, 2.33, 4.38, 4.09, 2.52, 5.19, 2.39, 3.66, 2.29, 2.88};
    static constexpr std::array<double, 12> kMinor = {6.33, 2.68, 3.52, 5.38, 2.60, 3.53, 2.54, 4.75, 3.98, 2.69, 3.34, 3.17};
    static constexpr std::array<const char*, 12> kNames = {"C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B"};
    const auto correlate = [&](const std::array<double, 12>& profile, std::size_t tonic) {
        double mx = 0.0, my = 0.0;
        for (std::size_t i = 0; i < 12; ++i) {
            mx += chroma[i];
            my += profile[i];
        }
        mx /= 12.0;
        my /= 12.0;
        double sxy = 0.0, sxx = 0.0, syy = 0.0;
        for (std::size_t i = 0; i < 12; ++i) {
            const double x = chroma[(i + tonic) % 12] - mx, y = profile[i] - my;
            sxy += x * y;
            sxx += x * x;
            syy += y * y;
        }
        return sxx > 0.0 && syy > 0.0 ? sxy / std::sqrt(sxx * syy) : 0.0;
    };
    strength = -2.0;
    std::string key = "unknown";
    for (std::size_t tonic = 0; tonic < 12; ++tonic) {
        for (int minor = 0; minor < 2; ++minor) {
            const double r = correlate(minor ? kMinor : kMajor, tonic);
            if (r > strength) {
                strength = r;
                key = std::string(kNames[tonic]) + (minor ? " minor" : " major");
            }
        }
    }
    return key;
}

TrackSummary summarise_track(const TrackAnalysis& track, const std::string& name, const SetMapConfig& config) {
    TrackSummary s;
    s.name = name;
    s.file = track.file;
    s.sample_rate = track.sample_rate;
    s.duration_s = track.duration_s;
    const auto frames = audible_frames(track, config);
    s.audible_frames = frames.size();
    if (frames.empty()) return s;
    s.audible_start_s = frames.front()->time_s;
    s.audible_end_s = frames.back()->time_s;

    tempo_of(frames, config, s.tempo_valid, s.bpm, s.tempo_confidence);

    std::vector<double> rms;
    std::array<double, 12> chroma{};
    for (const auto* f : frames) {
        rms.push_back(f->values[features::kRmsDb]);
        for (std::size_t i = 0; i < 12; ++i) chroma[i] += f->values[features::kChroma0 + i];
    }
    double sum = 0.0;
    for (double r : rms) sum += r;
    s.energy_db = sum / static_cast<double>(rms.size());
    s.body_db = percentile(rms, 0.9);
    s.key = estimate_key(chroma, s.key_strength);

    const double edge = config.edge_seconds;
    s.intro = edge_profile(frames, s.audible_start_s, std::min(s.audible_end_s, s.audible_start_s + edge), config);
    s.outro = edge_profile(frames, std::max(s.audible_start_s, s.audible_end_s - edge), s.audible_end_s, config);
    return s;
}

void place_track(const TrackAnalysis& track, const latent::PcaModel& model, const SetMapConfig& config, TrackSummary& s) {
    const std::size_t k = model.k();
    std::array<double, latent::kMaxComponents> sum{}, sum_sq{}, intro{}, outro{};
    std::size_t n = 0, n_intro = 0, n_outro = 0;
    latent::LatentVector z{};
    for (const auto& f : track.frames) {
        if (!audible(f, config)) continue;
        model.project(f.values, z);
        ++n;
        const bool in_intro = f.time_s >= s.intro.start_s && f.time_s <= s.intro.end_s;
        const bool in_outro = f.time_s >= s.outro.start_s && f.time_s <= s.outro.end_s;
        n_intro += in_intro;
        n_outro += in_outro;
        for (std::size_t c = 0; c < k; ++c) {
            sum[c] += z[c];
            sum_sq[c] += static_cast<double>(z[c]) * z[c];
            if (in_intro) intro[c] += z[c];
            if (in_outro) outro[c] += z[c];
        }
    }
    s.centroid = s.spread = s.intro.centroid = s.outro.centroid = {};
    s.spread_rms = 0.0;
    if (n == 0) return;
    for (std::size_t c = 0; c < k; ++c) {
        const double mean = sum[c] / static_cast<double>(n);
        const double var = std::max(0.0, sum_sq[c] / static_cast<double>(n) - mean * mean);
        s.centroid[c] = static_cast<float>(mean);
        s.spread[c] = static_cast<float>(std::sqrt(var));
        s.spread_rms += var;
        if (n_intro) s.intro.centroid[c] = static_cast<float>(intro[c] / static_cast<double>(n_intro));
        if (n_outro) s.outro.centroid[c] = static_cast<float>(outro[c] / static_cast<double>(n_outro));
    }
    s.spread_rms = std::sqrt(s.spread_rms);
}

latent::PcaModel fit_set_model(const std::vector<TrackAnalysis>& tracks, const SetMapConfig& config,
                               std::size_t& frames_per_track) {
    std::vector<std::vector<latent::FeatureVector>> per_track;
    for (const auto& t : tracks) {
        std::vector<latent::FeatureVector> rows;
        for (const auto& f : t.frames)
            if (audible(f, config)) rows.push_back(f.values);
        if (!rows.empty()) per_track.push_back(std::move(rows));
    }
    if (per_track.size() < 2) throw std::runtime_error("set map needs at least two tracks with audible audio");
    std::size_t n = std::numeric_limits<std::size_t>::max();
    for (const auto& r : per_track) n = std::min(n, r.size());
    frames_per_track = n;
    // Balanced: every track contributes n evenly spaced frames, so a long track doesn't own the space.
    std::vector<latent::FeatureVector> rows;
    rows.reserve(n * per_track.size());
    for (const auto& r : per_track)
        for (std::size_t i = 0; i < n; ++i) rows.push_back(r[i * r.size() / n]);
    const auto mask = latent::PcaModel::core_features_mask();
    const auto probe = latent::PcaModel::fit(rows, latent::kMaxComponents, mask);
    const std::size_t k = latent::PcaModel::components_for(probe.eigenvalues(), config.variance_share,
                                                           config.min_components, config.max_components);
    return latent::PcaModel::fit(rows, k, mask);
}

std::vector<PairScore> score_pairs(const std::vector<TrackSummary>& tracks, std::size_t components,
                                   const SetMapConfig& config, double& median_distance) {
    const std::size_t n = tracks.size();
    std::vector<PairScore> pairs;
    std::vector<double> distances;
    for (std::size_t a = 0; a < n; ++a)
        for (std::size_t b = 0; b < n; ++b) {
            if (a == b) continue;
            PairScore p;
            p.from = a;
            p.to = b;
            p.latent_distance = distance(tracks[a].outro.centroid, tracks[b].intro.centroid, components);
            distances.push_back(p.latent_distance);
            pairs.push_back(p);
        }
    median_distance = median(distances);
    const double norm = median_distance > 1e-12 ? median_distance : 1.0;
    for (auto& p : pairs) {
        const auto& ta = tracks[p.from];
        const auto& tb = tracks[p.to];
        const bool known = ta.tempo_valid && tb.tempo_valid && ta.bpm > 0.0 && tb.bpm > 0.0;
        p.tempo_gap = known ? tempo_gap(ta.bpm, tb.bpm) : -1.0;
        p.tempo_term = known ? std::min(p.tempo_gap, kStyleT02Gap) / kStyleT02Gap : 1.0;
        p.latent_term = p.latent_distance / norm;
        p.cost = p.latent_term + config.tempo_weight * p.tempo_term;
        p.style = auto_style(ta.tempo_valid, ta.bpm, tb.tempo_valid, tb.bpm);
    }
    return pairs;
}

double path_cost(const std::vector<double>& costs, std::size_t n, const std::vector<std::size_t>& path) {
    double c = 0.0;
    for (std::size_t i = 1; i < path.size(); ++i) c += costs[path[i - 1] * n + path[i]];
    return c;
}

namespace {

std::vector<std::size_t> held_karp(const std::vector<double>& costs, std::size_t n) {
    const std::size_t full = (std::size_t{1} << n) - 1;
    const double inf = std::numeric_limits<double>::infinity();
    std::vector<double> dp((full + 1) * n, inf);
    std::vector<int> prev((full + 1) * n, -1);
    for (std::size_t j = 0; j < n; ++j) dp[(std::size_t{1} << j) * n + j] = 0.0;
    for (std::size_t mask = 1; mask <= full; ++mask)
        for (std::size_t j = 0; j < n; ++j) {
            const double here = dp[mask * n + j];
            if (!(mask >> j & 1) || here == inf) continue;
            for (std::size_t k = 0; k < n; ++k) {
                if (mask >> k & 1) continue;
                const std::size_t next = mask | (std::size_t{1} << k);
                const double c = here + costs[j * n + k];
                if (c < dp[next * n + k]) { // strict: the first (lowest-index) route wins ties
                    dp[next * n + k] = c;
                    prev[next * n + k] = static_cast<int>(j);
                }
            }
        }
    std::size_t end = 0;
    for (std::size_t j = 1; j < n; ++j)
        if (dp[full * n + j] < dp[full * n + end]) end = j;
    std::vector<std::size_t> path;
    std::size_t mask = full, j = end;
    for (;;) {
        path.push_back(j);
        const int p = prev[mask * n + j];
        if (p < 0) break;
        mask &= ~(std::size_t{1} << j);
        j = static_cast<std::size_t>(p);
    }
    std::reverse(path.begin(), path.end());
    return path;
}

std::vector<std::size_t> greedy_improved(const std::vector<double>& costs, std::size_t n) {
    std::vector<std::size_t> best;
    double best_cost = std::numeric_limits<double>::infinity();
    for (std::size_t start = 0; start < n; ++start) {
        std::vector<std::size_t> path{start};
        std::vector<bool> used(n, false);
        used[start] = true;
        while (path.size() < n) {
            std::size_t pick = n;
            for (std::size_t k = 0; k < n; ++k)
                if (!used[k] && (pick == n || costs[path.back() * n + k] < costs[path.back() * n + pick])) pick = k;
            used[pick] = true;
            path.push_back(pick);
        }
        // Local improvement: move any one track to any other position, or swap two, while it helps.
        double cost = path_cost(costs, n, path);
        for (bool improved = true; improved;) {
            improved = false;
            for (std::size_t i = 0; i < n && !improved; ++i)
                for (std::size_t j = 0; j < n && !improved; ++j) {
                    if (i == j) continue;
                    for (int op = 0; op < 2 && !improved; ++op) {
                        auto trial = path;
                        if (op == 0) {
                            const std::size_t v = trial[i];
                            trial.erase(trial.begin() + static_cast<std::ptrdiff_t>(i));
                            trial.insert(trial.begin() + static_cast<std::ptrdiff_t>(j), v);
                        } else {
                            std::swap(trial[i], trial[j]);
                        }
                        const double c = path_cost(costs, n, trial);
                        if (c < cost - 1e-12) {
                            path = std::move(trial);
                            cost = c;
                            improved = true;
                        }
                    }
                }
        }
        if (cost < best_cost) {
            best_cost = cost;
            best = path;
        }
    }
    return best;
}

} // namespace

std::vector<std::size_t> best_path(const std::vector<double>& costs, std::size_t n, std::size_t exact_limit, bool& exact) {
    exact = n <= exact_limit && n <= 20;
    if (n == 0) return {};
    if (n == 1) return {0};
    return exact ? held_karp(costs, n) : greedy_improved(costs, n);
}

void rank_set(SetMap& map, std::size_t components, const SetMapConfig& config) {
    const std::size_t n = map.tracks.size();
    map.pairs = score_pairs(map.tracks, components, config, map.median_distance);
    std::vector<double> costs(n * n, 0.0);
    for (const auto& p : map.pairs) costs[p.from * n + p.to] = p.cost;
    map.playlist = best_path(costs, n, config.exact_limit, map.playlist_exact);
    map.playlist_cost = path_cost(costs, n, map.playlist);
    std::vector<std::size_t> given(n);
    for (std::size_t i = 0; i < n; ++i) given[i] = i;
    map.given_order_cost = path_cost(costs, n, given);

    map.suggestions.assign(n, {});
    for (std::size_t a = 0; a < n; ++a) {
        std::vector<std::size_t> options;
        for (std::size_t i = 0; i < map.pairs.size(); ++i)
            if (map.pairs[i].from == a) options.push_back(i);
        std::stable_sort(options.begin(), options.end(),
                         [&](std::size_t x, std::size_t y) { return map.pairs[x].cost < map.pairs[y].cost; });
        options.resize(std::min(options.size(), config.suggestions));
        map.suggestions[a] = std::move(options);
    }
}

SetMap build_set_map(const std::vector<TrackAnalysis>& tracks, const std::vector<std::string>& names,
                     const SetMapConfig& config) {
    if (names.size() != tracks.size()) throw std::invalid_argument("build_set_map: one name per track");
    SetMap map;
    for (std::size_t i = 0; i < tracks.size(); ++i) map.tracks.push_back(summarise_track(tracks[i], names[i], config));
    map.model = fit_set_model(tracks, config, map.frames_per_track);
    for (std::size_t i = 0; i < tracks.size(); ++i) place_track(tracks[i], map.model, config, map.tracks[i]);
    rank_set(map, map.model.k(), config);
    return map;
}

} // namespace xfade::setmap
