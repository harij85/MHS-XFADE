#include "set_map.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <limits>
#include <stdexcept>

namespace xfade::setmap {

namespace {

using features::Section;

bool beatless_section(features::Section s) {
    return s == Section::Silent || s == Section::PadIntro || s == Section::Ambient || s == Section::Tail;
}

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

std::size_t SetMap::pair_index(std::size_t from, std::size_t to) const {
    const std::size_t n = tracks.size();
    if (from >= n || to >= n || from == to) throw std::out_of_range("SetMap::pair");
    return from * (n - 1) + (to < from ? to : to - 1);
}

const PairScore& SetMap::pair(std::size_t from, std::size_t to) const { return pairs[pair_index(from, to)]; }

const char* style_description(transition::Strategy s) noexcept {
    switch (s) {
    case transition::Strategy::T01: return "rhythmic continuity";
    case transition::Strategy::T02: return "spectral handover";
    case transition::Strategy::T03: return "dub / spatial";
    default: return transition::strategy_name(s);
    }
}

std::string tempo_ratio_name(double set_bpm, double heard_bpm) {
    if (!(set_bpm > 0.0) || !(heard_bpm > 0.0)) return "unrelated";
    static constexpr std::array<std::pair<double, const char*>, 7> kRatios = {
        {{1.0, "1/1"}, {2.0, "2/1"}, {0.5, "1/2"}, {1.5, "3/2"}, {2.0 / 3.0, "2/3"}, {4.0 / 3.0, "4/3"}, {0.75, "3/4"}}};
    // heard / set: "2/3" means the listener hears two thirds of the set's tempo.
    const double r = heard_bpm / set_bpm;
    for (const auto& [ratio, name] : kRatios)
        if (std::abs(r / ratio - 1.0) <= 0.02) return name;
    return "unrelated";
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

std::string model_folder_name(std::size_t index, const std::string& from, const std::string& to) {
    const auto safe = [](std::string s) {
        for (char& c : s)
            if (c == '/' || c == ':' || static_cast<unsigned char>(c) < 0x20) c = '-';
        return s;
    };
    const std::string n = std::to_string(index + 1);
    return std::string(n.size() < 2 ? "0" : "") + n + " " + safe(from) + " -> " + safe(to);
}

std::vector<TransitionModel> fit_transition_models(const std::vector<TrackAnalysis>& tracks,
                                                   const std::vector<std::string>& names, const SetMapConfig& config) {
    std::vector<TransitionModel> models;
    for (std::size_t i = 0; i + 1 < tracks.size(); ++i) {
        TransitionModel m;
        m.from = i;
        m.to = i + 1;
        m.folder = model_folder_name(i, names[i], names[i + 1]);
        try {
            m.model = fit_set_model({tracks[i], tracks[i + 1]}, config, m.frames_per_track);
        } catch (const std::exception& e) {
            m.error = e.what();
        }
        models.push_back(std::move(m));
    }
    return models;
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
        const double bpm_a = ta.effective_bpm(), bpm_b = tb.effective_bpm();
        const bool known = ta.effective_tempo_valid() && tb.effective_tempo_valid() && bpm_a > 0.0 && bpm_b > 0.0;
        p.tempo_gap = known ? tempo_gap(bpm_a, bpm_b) : -1.0;
        p.tempo_term = known ? std::min(p.tempo_gap, kStyleT02Gap) / kStyleT02Gap : 1.0;
        p.latent_term = p.latent_distance / norm;
        p.cost = p.latent_term + config.tempo_weight * p.tempo_term;
        p.style = auto_style(ta.effective_tempo_valid(), bpm_a, tb.effective_tempo_valid(), bpm_b);
        p.style_heard = auto_style(ta.tempo_valid, ta.bpm, tb.tempo_valid, tb.bpm);
        if (config.predict_live) {
            // What the live listeners hear at the edges: a beatless edge gives no reliable beat, even
            // when a tempo estimate exists somewhere in the window.
            const bool a_beat = ta.outro.tempo_valid && !beatless_section(ta.outro.dominant);
            const bool b_beat = tb.intro.tempo_valid && !beatless_section(tb.intro.dominant);
            p.style_live = auto_style(a_beat, ta.outro.bpm, b_beat, tb.intro.bpm);
        }
    }
    return pairs;
}


namespace {

std::string percent(double x) {
    char b[32];
    std::snprintf(b, sizeof b, "%.1f%%", 100.0 * x);
    return b;
}

std::string bpm_text(double bpm) {
    char b[32];
    std::snprintf(b, sizeof b, "%.1f", bpm);
    return b;
}

} // namespace

void apply_set_tempo(TrackSummary& song, std::optional<double> set_bpm, const std::string& source, const SetMapConfig& config) {
    song.set_bpm = set_bpm && *set_bpm > 0.0 ? set_bpm : std::nullopt;
    song.tempo_source = song.set_bpm ? source : "";
    song.tempo_disagrees = false;
    song.tempo_relation.clear();
    if (!song.set_bpm || !song.tempo_valid) return;
    song.tempo_relation = tempo_ratio_name(*song.set_bpm, song.bpm);
    song.tempo_disagrees = std::abs(song.bpm / *song.set_bpm - 1.0) > config.tempo_disagreement;
}

std::vector<StemSummary> summarise_stems(const std::vector<TrackAnalysis>& stems, const std::vector<StemSpec>& specs,
                                         const TrackSummary& song, const SetMapConfig& config) {
    std::vector<StemSummary> out;
    std::vector<double> power;
    for (std::size_t i = 0; i < stems.size(); ++i) {
        const auto& t = stems[i];
        StemSummary s;
        s.name = i < specs.size() ? specs[i].name : t.file.stem().string();
        s.file = i < specs.size() ? specs[i].file : t.file;
        s.offset_s = i < specs.size() ? specs[i].offset_s : 0.0;
        double rms = 0.0, onsets = 0.0, centroid = 0.0, p = 0.0, intro = 0.0, outro = 0.0;
        std::size_t n = 0, n_intro = 0, n_outro = 0;
        std::vector<const FrameRecord*> audible_set;
        for (const auto& f : t.frames) {
            const double db = f.values[features::kRmsDb];
            p += std::pow(10.0, db / 10.0);
            if (f.time_s >= song.intro.start_s && f.time_s <= song.intro.end_s) {
                intro += std::pow(10.0, db / 10.0);
                ++n_intro;
            }
            if (f.time_s >= song.outro.start_s && f.time_s <= song.outro.end_s) {
                outro += std::pow(10.0, db / 10.0);
                ++n_outro;
            }
            if (!audible(f, config)) continue;
            audible_set.push_back(&f);
            rms += db;
            onsets += f.values[features::kOnsetDensity];
            centroid += f.values[features::kCentroidHz];
            ++n;
        }
        s.energy_db = n ? rms / static_cast<double>(n) : features::kSilenceDb;
        s.onset_density = n ? onsets / static_cast<double>(n) : 0.0;
        s.centroid_hz = n ? centroid / static_cast<double>(n) : 0.0;
        // Edge levels are power means (a stem of sparse hits is not as quiet as its average dB says).
        const auto power_db = [](double sum, std::size_t count) {
            return count && sum > 0.0 ? std::max<double>(features::kSilenceDb, 10.0 * std::log10(sum / static_cast<double>(count)))
                                      : static_cast<double>(features::kSilenceDb);
        };
        s.intro_rms_db = power_db(intro, n_intro);
        s.outro_rms_db = power_db(outro, n_outro);
        double share = 0.0;
        tempo_of(audible_set, config, s.tempo_valid, s.bpm, share);
        power.push_back(p);
        out.push_back(std::move(s));
    }
    double total = 0.0;
    for (double p : power) total += p;
    for (std::size_t i = 0; i < out.size(); ++i) out[i].share = total > 0.0 ? power[i] / total : 0.0;
    return out;
}

void rank_set(SetMap& map, std::size_t components, const SetMapConfig& config) {
    const std::size_t n = map.tracks.size();
    map.pairs = score_pairs(map.tracks, components, config, map.median_distance);
    map.transitions.clear();
    map.total_cost = 0.0;
    for (std::size_t a = 0; a + 1 < n; ++a) {
        Transition t;
        t.from = a;
        t.to = a + 1;
        t.pair = map.pair_index(a, a + 1);
        const auto& p = map.pairs[t.pair];
        const auto& A = map.tracks[a];
        const auto& B = map.tracks[a + 1];
        map.total_cost += p.cost;

        // Warnings, in a fixed order: what the artist may want to know before playing this transition.
        if (!A.effective_tempo_valid() || !B.effective_tempo_valid()) {
            t.warnings.push_back("no steady tempo on " + (!A.effective_tempo_valid() ? A.name : B.name) +
                                 ": dub / spatial, no beatmatch");
        } else if (p.tempo_gap >= kStyleT02Gap) {
            t.warnings.push_back("tempo gap " + percent(p.tempo_gap) + " (" + bpm_text(A.effective_bpm()) + " -> " +
                                 bpm_text(B.effective_bpm()) + " BPM): dub / spatial, no beatmatch");
        }
        for (const auto* s : {&A, &B})
            if (s->tempo_disagrees)
                t.warnings.push_back(s->name + ": set tempo " + bpm_text(*s->set_bpm) + " BPM, heard " + bpm_text(s->bpm) +
                                     " (" + s->tempo_relation + ")");
        if (beatless_section(A.outro.dominant))
            t.warnings.push_back(A.name + " ends beatless (" + features::section_name(A.outro.dominant) + ")");
        if (beatless_section(B.intro.dominant))
            t.warnings.push_back(B.name + " starts beatless (" + features::section_name(B.intro.dominant) +
                                 "): live Auto hears no beat there and chooses dub / spatial");
        if (p.latent_term > config.latent_jump_warning)
            t.warnings.push_back("big change in sound (" + bpm_text(p.latent_term) + "x the set's typical jump)");

        // Alternatives: other songs that would follow A more smoothly. Information only.
        std::vector<std::size_t> options;
        for (std::size_t b = 0; b < n; ++b) {
            if (b == a || b == a + 1) continue;
            const std::size_t i = map.pair_index(a, b);
            if (map.pairs[i].cost < p.cost) options.push_back(i);
        }
        std::stable_sort(options.begin(), options.end(),
                         [&](std::size_t x, std::size_t y) { return map.pairs[x].cost < map.pairs[y].cost; });
        options.resize(std::min(options.size(), config.alternatives));
        t.alternatives = std::move(options);
        map.transitions.push_back(std::move(t));
    }
}

SetMap build_set_map(const std::vector<TrackAnalysis>& tracks, std::vector<TrackSummary> summaries, const SetMapConfig& config) {
    if (summaries.size() != tracks.size()) throw std::invalid_argument("build_set_map: one summary per track");
    SetMap map;
    map.tracks = std::move(summaries);
    map.model = fit_set_model(tracks, config, map.frames_per_track);
    for (std::size_t i = 0; i < tracks.size(); ++i) place_track(tracks[i], map.model, config, map.tracks[i]);
    rank_set(map, map.model.k(), config);
    return map;
}

SetMap build_set_map(const std::vector<TrackAnalysis>& tracks, const std::vector<std::string>& names, const SetMapConfig& config) {
    if (names.size() != tracks.size()) throw std::invalid_argument("build_set_map: one name per track");
    std::vector<TrackSummary> summaries;
    for (std::size_t i = 0; i < tracks.size(); ++i) summaries.push_back(summarise_track(tracks[i], names[i], config));
    return build_set_map(tracks, std::move(summaries), config);
}

} // namespace xfade::setmap
