// xfade_setmap — pre-train a whole set: one latent space and a playlist (Sprint 7S, offline).
//
//   xfade_setmap --als <set.als> <out_dir> [options]
//   xfade_setmap --manifest <list.txt> <out_dir> [options]
//   xfade_setmap --list-als <set.als>                 (clip listing and missing-file report only)
//
// Options: --edge-seconds 30   intro/outro window
//          --jobs N            files analysed in parallel (default: CPU cores)
//          --tempo-weight 1    weight of the tempo term in the pair cost
//
// A manifest lists one audio file per line, optionally "name<TAB>path"; blank lines and lines starting
// with '#' are ignored; relative paths resolve against the manifest's folder.
//
// Every file goes through XFADE's own listener (the xfade_features code path), one PCA space is fitted
// for the whole set, and the tool writes derived data only:
//   <out_dir>/setmap.json, <out_dir>/set_model.txt, <out_dir>/playlist.txt (+ clips.tsv for a set).
// The same input always gives byte-identical files; timings go to stdout only.
// Local only: the audio never leaves this machine, and nothing here is meant for git.

#include <algorithm>
#include <atomic>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>
#include <thread>
#include <vector>

#include "als_reader.hpp"
#include "set_map.hpp"
#include "set_map_io.hpp"
#include "track_analysis.hpp"

namespace fs = std::filesystem;
using namespace xfade::setmap;

namespace {

struct Entry {
    std::string name;
    fs::path file;
};

std::vector<Entry> read_manifest(const fs::path& manifest) {
    std::ifstream in(manifest);
    if (!in) throw std::runtime_error("cannot open " + manifest.string());
    std::vector<Entry> entries;
    std::string line;
    while (std::getline(in, line)) {
        while (!line.empty() && (line.back() == '\r' || line.back() == ' ')) line.pop_back();
        if (line.empty() || line[0] == '#') continue;
        Entry e;
        const auto tab = line.find('\t');
        std::string path = tab == std::string::npos ? line : line.substr(tab + 1);
        e.file = fs::path(path).is_absolute() ? fs::path(path) : (manifest.parent_path() / path).lexically_normal();
        e.name = tab == std::string::npos ? e.file.stem().string() : line.substr(0, tab);
        entries.push_back(std::move(e));
    }
    return entries;
}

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
    std::cout << "  scenes with tempo on: " << with_tempo << "/" << set.scenes.size();
    if (set.set_tempo) std::cout << "; set tempo " << format_number(*set.set_tempo) << " BPM";
    std::cout << '\n';
}

int usage() {
    std::cerr << "usage: xfade_setmap (--als <set.als> | --manifest <list.txt>) <out_dir> [--edge-seconds 30] "
                 "[--jobs N] [--tempo-weight 1]\n       xfade_setmap --list-als <set.als>\n";
    return 2;
}

} // namespace

int main(int argc, char** argv) {
    if (argc < 3) return usage();
    const std::string mode = argv[1];
    const fs::path input = argv[2];
    try {
        const auto t0 = std::chrono::steady_clock::now();
        if (mode == "--list-als") {
            const auto set = read_als(input);
            print_als_summary(set);
            std::cout << clips_tsv(set);
            return 0;
        }
        if ((mode != "--als" && mode != "--manifest") || argc < 4) return usage();
        const fs::path out_dir = argv[3];
        SetMapConfig config;
        unsigned jobs = std::max(1u, std::thread::hardware_concurrency());
        for (int i = 4; i + 1 < argc; i += 2) {
            const std::string k = argv[i];
            if (k == "--edge-seconds") config.edge_seconds = std::stod(argv[i + 1]);
            else if (k == "--jobs") jobs = static_cast<unsigned>(std::max(1, std::stoi(argv[i + 1])));
            else if (k == "--tempo-weight") config.tempo_weight = std::stod(argv[i + 1]);
            else return usage();
        }
        fs::create_directories(out_dir);

        // 1. What the set refers to.
        SetSource source;
        source.kind = mode == "--als" ? "als" : "manifest";
        source.path = input;
        std::vector<Entry> entries;
        if (mode == "--als") {
            const auto set = read_als(input);
            print_als_summary(set);
            write_text(out_dir / "clips.tsv", clips_tsv(set));
            source.clips = set.clips.size();
            const auto listed = set.unique_files();
            const auto existing = set.unique_existing_files();
            source.files_listed = listed.size();
            for (const auto& f : listed)
                if (std::find(existing.begin(), existing.end(), f) == existing.end()) source.missing.push_back(f);
            for (const auto& f : existing) entries.push_back({f.stem().string(), f});
        } else {
            for (auto& e : read_manifest(input)) {
                ++source.files_listed;
                std::error_code ec;
                if (fs::is_regular_file(e.file, ec)) entries.push_back(std::move(e));
                else source.missing.push_back(e.file);
            }
        }
        for (const auto& m : source.missing) std::cout << "  missing: " << m.string() << '\n';

        // 2. Listen to every file (parallel; each result depends only on its own file).
        std::vector<TrackAnalysis> analyses(entries.size());
        std::vector<std::string> errors(entries.size());
        std::vector<double> took(entries.size(), 0.0);
        std::atomic<std::size_t> next{0};
        const auto t_listen = std::chrono::steady_clock::now();
        std::vector<std::thread> workers;
        for (unsigned w = 0; w < std::min<std::size_t>(jobs, entries.size()); ++w)
            workers.emplace_back([&] {
                for (std::size_t i; (i = next.fetch_add(1)) < entries.size();) {
                    const auto t = std::chrono::steady_clock::now();
                    try {
                        analyses[i] = analyse_track(entries[i].file);
                    } catch (const std::exception& e) {
                        errors[i] = e.what();
                    }
                    took[i] = seconds_since(t);
                }
            });
        for (auto& w : workers) w.join();
        const double listen_s = seconds_since(t_listen);

        std::vector<TrackAnalysis> ok;
        std::vector<std::string> names;
        double audio_s = 0.0;
        for (std::size_t i = 0; i < entries.size(); ++i) {
            if (!errors[i].empty()) {
                std::cout << "  failed: " << entries[i].file.string() << ": " << errors[i] << '\n';
                source.failed.push_back(entries[i].file);
                continue;
            }
            std::cout << "  listened: " << entries[i].name << " (" << format_number(analyses[i].duration_s) << " s @ "
                      << format_number(analyses[i].sample_rate) << " Hz, " << analyses[i].frames.size() << " frames) in "
                      << format_number(took[i]) << " s\n";
            audio_s += analyses[i].duration_s;
            names.push_back(entries[i].name);
            ok.push_back(std::move(analyses[i]));
        }
        if (ok.size() < 2) {
            std::cout << "nothing to map: " << ok.size() << " analysable file(s); clip listing written to "
                      << out_dir.string() << "\n";
            return 0;
        }

        // 3. One latent space, placements, pairs, playlist.
        const auto t_map = std::chrono::steady_clock::now();
        const SetMap map = build_set_map(ok, names, config);
        map.model.save(out_dir / "set_model.txt", "xfade_setmap v" + std::to_string(kSetMapVersion) + ": " +
                                                      std::to_string(ok.size()) + " tracks, " +
                                                      std::to_string(map.frames_per_track) + " frames each");
        write_text(out_dir / "setmap.json", to_json(map, source, config));
        const std::string playlist = to_playlist_text(map);
        write_text(out_dir / "playlist.txt", playlist);
        const double map_s = seconds_since(t_map);

        std::cout << '\n' << playlist << "\nTiming: " << format_number(audio_s) << " s of audio, listening "
                  << format_number(listen_s) << " s (" << std::min<std::size_t>(jobs, entries.size()) << " jobs), map "
                  << format_number(map_s) << " s, total " << format_number(seconds_since(t0)) << " s\n";
        return 0;
    } catch (const std::exception& e) {
        std::cerr << "xfade_setmap: " << e.what() << "\n";
        return 1;
    }
}
