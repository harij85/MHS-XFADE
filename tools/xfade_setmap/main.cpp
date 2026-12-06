// xfade_setmap — pre-train a whole set: one latent space, and what each transition will be (Sprint 7S).
//
//   xfade_setmap --als <set.als> <out_dir> [options]
//   xfade_setmap --manifest <list.txt> <out_dir> [options]
//   xfade_setmap --list-als <set.als>                 (clip listing and missing-file report only)
//   xfade_setmap --cues-template <set.als>            (a lighting roles file to fill in, on stdout)
//
// Options: --stems KICK,BASS 1   stems that feed XFADE (track names or 0-based indexes; default all)
//          --cues <roles.txt>    the artist's lighting roles (default: <set>.cues.txt next to the set)
//          --predict-live        also predict live Auto's style from the edges (off by default)
//          --alternatives 2      smoother next songs listed per transition (never applied)
//          --edge-seconds 30     intro/outro window
//          --jobs N              songs analysed in parallel (default: CPU cores)
//          --tempo-weight 1      weight of the tempo term in the pair cost
//          --no-models           skip the per-transition morph models
//
// The set's order is kept: songs are reported one after another exactly as the set (or manifest)
// lists them. A song is a scene or a locator section made of stems; the manifest format is in
// tools/setmap/set_songs.hpp. The chosen stems are summed in memory (never written) and go through
// XFADE's own listener (the xfade_features code path); each stem is also heard on its own for the
// per-stem summary. One PCA space is fitted for the whole set, and the tool writes derived data only:
//   <out_dir>/setmap.json, <out_dir>/set_model.txt, <out_dir>/playlist.txt (+ clips.tsv for a set),
//   and one morph model per transition, in the set's order, ready for the device's "Load model...":
//   <out_dir>/models/NN <song> -> <next song>/model.txt (no calibration; see docs/USER_MANUAL.md §8).
// With --als, the set's lighting score (DMX clip envelopes) and visual notes are also turned into
// per-song cue tracks: <out_dir>/cues.json and <out_dir>/cues/NN_<song>.csv (derived data, local).
// The same input always gives byte-identical files; timings go to stdout only.
// Local only: the audio never leaves this machine, and nothing here is meant for git.

#include <algorithm>
#include <atomic>
#include <chrono>
#include <filesystem>
#include <iostream>
#include <string>
#include <thread>
#include <vector>

#include "als_reader.hpp"
#include "cue_roles.hpp"
#include "cue_track.hpp"
#include "lighting_score.hpp"
#include "set_map.hpp"
#include "set_map_io.hpp"
#include "set_songs.hpp"
#include "track_analysis.hpp"

namespace fs = std::filesystem;
using namespace xfade::setmap;

namespace {

double seconds_since(std::chrono::steady_clock::time_point t0) {
    return std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
}

void print_als_summary(const AlsSet& set) {
    std::cout << set.set_path.filename().string() << " (" << set.creator << "): " << set.scenes.size() << " scenes, "
              << set.clips.size() << " audio clips (session " << set.count(ClipLocation::Session) << ", arrangement "
              << set.count(ClipLocation::Arrangement) << ", take lanes " << set.count(ClipLocation::TakeLane) << ", other "
              << set.count(ClipLocation::Other) << "), " << set.unique_files().size() << " distinct files, "
              << set.unique_existing_files().size() << " on disk, " << set.missing_clips() << " clips missing\n";
    std::size_t with_tempo = 0;
    for (const auto& s : set.scenes) with_tempo += s.tempo.has_value();
    std::cout << "  scenes with a tempo: " << with_tempo << "/" << set.scenes.size() << "; locators: " << set.locators.size()
              << "; tempo automation breakpoints: " << set.tempo_automation.size()
              << (set.has_tempo_automation() ? " (automated)" : " (static)");
    if (set.set_tempo) std::cout << "; set tempo " << format_number(*set.set_tempo) << " BPM";
    std::cout << '\n';
}

int usage() {
    std::cerr << "usage: xfade_setmap (--als <set.als> | --manifest <list.txt>) <out_dir> [--stems A,B] [--predict-live]\n"
                 "                    [--alternatives 2] [--edge-seconds 30] [--jobs N] [--tempo-weight 1]\n"
                 "                    [--no-models]\n"
                 "       xfade_setmap --list-als <set.als>\n"
                 "       xfade_setmap --cues-template <set.als>\n";
    return 2;
}

// The set's lighting and visual cues -> cues.json + one CSV per song. Never fatal for the map.
void write_cues(const fs::path& als, const AlsSet& set, fs::path roles_file, const fs::path& out_dir) {
    const auto score = read_lighting_score(als, set);
    if (!score.found) {
        std::cout << "  cues: no lighting track in this set (no cues)\n";
        write_text(out_dir / "cues.json", cues_json({}, score, CueConfig{}, ""));
        return;
    }
    if (roles_file.empty()) {
        const fs::path next_to_set = als.parent_path() / (als.stem().string() + ".cues.txt");
        std::error_code ec;
        if (fs::is_regular_file(next_to_set, ec)) roles_file = next_to_set;
    }
    const CueRoles roles = roles_file.empty() ? CueRoles{} : read_cue_roles(roles_file);
    const CueConfig config;
    const auto tracks = build_cue_tracks(score, set, roles, config);
    fs::create_directories(out_dir / "cues");
    for (std::size_t i = 0; i < tracks.size(); ++i) write_text(out_dir / "cues" / cue_file_name(i, tracks[i]), cue_csv(tracks[i]));
    write_text(out_dir / "cues.json", cues_json(tracks, score, config, roles_file.string()));
    std::cout << "  cues: " << score.track_name << " (" << score.device_name << "), " << score.params.size() << " parameters, "
              << (roles.empty() ? "no roles file (activity only)" : "roles from " + roles_file.string());
    if (!score.visual_track.empty()) std::cout << "; visuals: " << score.visual_track << " -> " << score.visual_output;
    std::cout << '\n';
    for (const auto& t : tracks) {
        std::cout << "    " << t.song << ": " << format_number(t.duration_s) << " s at " << format_number(t.bpm) << " BPM ("
                  << t.tempo_source << "), " << t.channels_moving << "/" << t.channels_automated << " channels moving, activity "
                  << format_number(t.mean_activity) << "/s, " << t.cue_changes.size() << " cue changes";
        if (t.visual) std::cout << ", visual note " << note_name(t.visual->key) << " (" << t.visual->key << ")";
        std::cout << '\n';
    }
}

struct SongWork {
    SongSpec spec;
    std::vector<StemSpec> stems;      // chosen and on disk
    TrackAnalysis mix;
    TrackSummary summary;
    std::string error;
    double seconds = 0.0;
};

} // namespace

int main(int argc, char** argv) {
    if (argc < 3) return usage();
    const std::string mode = argv[1];
    const fs::path input = argv[2];
    try {
        const auto t0 = std::chrono::steady_clock::now();
        if (mode == "--cues-template") {
            const auto set = read_als(input);
            std::cout << cue_template(read_lighting_score(input, set), set, input.filename().string());
            return 0;
        }
        if (mode == "--list-als") {
            const auto set = read_als(input);
            print_als_summary(set);
            std::cout << clips_tsv(set);
            return 0;
        }
        if ((mode != "--als" && mode != "--manifest") || argc < 4) return usage();
        const fs::path out_dir = argv[3];
        SetMapConfig config;
        std::string stem_selection;
        fs::path cues_file;
        unsigned jobs = std::max(1u, std::thread::hardware_concurrency());
        bool models = true;
        for (int i = 4; i < argc; ++i) {
            const std::string k = argv[i];
            if (k == "--predict-live") {
                config.predict_live = true;
                continue;
            }
            if (k == "--no-models") {
                models = false;
                continue;
            }
            if (i + 1 >= argc) return usage();
            const std::string v = argv[++i];
            if (k == "--stems") stem_selection = v;
            else if (k == "--cues") cues_file = v;
            else if (k == "--alternatives") config.alternatives = static_cast<std::size_t>(std::stoul(v));
            else if (k == "--edge-seconds") config.edge_seconds = std::stod(v);
            else if (k == "--jobs") jobs = static_cast<unsigned>(std::max(1, std::stoi(v)));
            else if (k == "--tempo-weight") config.tempo_weight = std::stod(v);
            else return usage();
        }
        fs::create_directories(out_dir);

        // 1. The songs, in the set's order, and the stems the artist chose.
        SetSource source;
        source.kind = mode == "--als" ? "als" : "manifest";
        source.path = input;
        source.stem_selection = stem_selection;
        std::vector<SongSpec> songs;
        if (mode == "--als") {
            const auto set = read_als(input);
            print_als_summary(set);
            write_text(out_dir / "clips.tsv", clips_tsv(set));
            write_cues(input, set, cues_file, out_dir);
            source.clips = set.clips.size();
            songs = songs_from_als(set);
        } else {
            songs = read_manifest(input);
        }
        source.songs_listed = songs.size();

        std::vector<SongWork> work;
        for (auto& song : songs) {
            std::vector<std::string> unmatched;
            const auto chosen = select_stems(song, stem_selection, unmatched);
            SongWork w;
            w.spec = song;
            for (const auto& s : chosen) {
                if (s.exists) w.stems.push_back(s);
                else source.missing.push_back(s.file);
            }
            if (chosen.empty()) source.skipped.push_back(song.name + ": no stem matches the selection");
            else if (w.stems.empty()) source.skipped.push_back(song.name + ": all chosen stems are missing");
            else work.push_back(std::move(w));
            if (!unmatched.empty() && !chosen.empty())
                std::cout << "  " << song.name << ": selection items not found: " << unmatched.size() << '\n';
        }
        for (const auto& m : source.missing) std::cout << "  missing: " << m.string() << '\n';
        for (const auto& s : source.skipped) std::cout << "  skipped: " << s << '\n';

        // 2. Listen to every song: the chosen stems summed, and each stem on its own when there are
        // several. Parallel over songs; each result depends only on its own files.
        std::atomic<std::size_t> next{0};
        const auto t_listen = std::chrono::steady_clock::now();
        std::vector<std::thread> workers;
        for (unsigned j = 0; j < std::min<std::size_t>(jobs, work.size()); ++j)
            workers.emplace_back([&] {
                for (std::size_t i; (i = next.fetch_add(1)) < work.size();) {
                    auto& w = work[i];
                    const auto t = std::chrono::steady_clock::now();
                    try {
                        std::vector<std::string> notes;
                        const fs::path label = w.stems.size() == 1 ? w.stems[0].file : fs::path(w.spec.name);
                        w.mix = analyse_audio(mix_stems(w.stems, notes), label);
                        w.summary = summarise_track(w.mix, w.spec.name, config);
                        w.summary.notes = notes;
                        apply_set_tempo(w.summary, w.spec.set_tempo, w.spec.tempo_source, config);
                        std::vector<TrackAnalysis> stems;
                        if (w.stems.size() == 1) {
                            stems.push_back(w.mix);
                        } else {
                            for (const auto& s : w.stems) {
                                std::vector<std::string> ignored;
                                stems.push_back(analyse_audio(mix_stems({s}, ignored), s.file));
                            }
                        }
                        w.summary.stems = summarise_stems(stems, w.stems, w.summary, config);
                    } catch (const std::exception& e) {
                        w.error = e.what();
                    }
                    w.seconds = seconds_since(t);
                }
            });
        for (auto& w : workers) w.join();
        const double listen_s = seconds_since(t_listen);

        std::vector<TrackAnalysis> analyses;
        std::vector<TrackSummary> summaries;
        std::vector<std::string> names;
        double audio_s = 0.0;
        for (auto& w : work) {
            if (!w.error.empty()) {
                source.skipped.push_back(w.spec.name + ": " + w.error);
                std::cout << "  failed: " << w.spec.name << ": " << w.error << '\n';
                continue;
            }
            std::cout << "  listened: " << w.spec.name << " (" << w.stems.size() << " stem" << (w.stems.size() == 1 ? "" : "s")
                      << ", " << format_number(w.mix.duration_s) << " s @ " << format_number(w.mix.sample_rate) << " Hz) in "
                      << format_number(w.seconds) << " s\n";
            audio_s += w.mix.duration_s;
            names.push_back(w.spec.name);
            analyses.push_back(std::move(w.mix));
            summaries.push_back(std::move(w.summary));
        }
        if (analyses.size() < 2) {
            std::cout << "nothing to map: " << analyses.size() << " analysable song(s); listing written to " << out_dir.string() << "\n";
            return 0;
        }

        // 3. One latent space, placements, transitions in the set's order.
        const auto t_map = std::chrono::steady_clock::now();
        const SetMap map = build_set_map(analyses, std::move(summaries), config);
        map.model.save(out_dir / "set_model.txt", "xfade_setmap v" + std::to_string(kSetMapVersion) + ": " +
                                                      std::to_string(analyses.size()) + " songs, " +
                                                      std::to_string(map.frames_per_track) + " frames each");
        write_text(out_dir / "setmap.json", to_json(map, source, config));
        const std::string playlist = to_playlist_text(map);
        write_text(out_dir / "playlist.txt", playlist);
        const double map_s = seconds_since(t_map);

        // 4. A morph model for every transition, in the set's order (what "Load model..." takes).
        if (models) {
            const auto t_models = std::chrono::steady_clock::now();
            std::size_t made = 0;
            for (const auto& m : fit_transition_models(analyses, names, config)) {
                if (!m.error.empty()) {
                    std::cout << "  no model for " << m.folder << ": " << m.error << '\n';
                    continue;
                }
                const fs::path dir = out_dir / "models" / m.folder;
                fs::create_directories(dir);
                m.model.save(dir / "model.txt", "xfade_setmap v" + std::to_string(kSetMapVersion) + ": " + names[m.from] +
                                                    " -> " + names[m.to] + ", " + std::to_string(m.frames_per_track) +
                                                    " frames each");
                ++made;
            }
            std::cout << "  morph models: " << made << " in " << (out_dir / "models").string() << " ("
                      << format_number(seconds_since(t_models)) << " s)\n";
        }

        std::cout << '\n' << playlist << "\nTiming: " << format_number(audio_s) << " s of audio, listening "
                  << format_number(listen_s) << " s (" << std::min<std::size_t>(jobs, work.size()) << " jobs), map "
                  << format_number(map_s) << " s, total " << format_number(seconds_since(t0)) << " s\n";
        return 0;
    } catch (const std::exception& e) {
        std::cerr << "xfade_setmap: " << e.what() << "\n";
        return 1;
    }
}
