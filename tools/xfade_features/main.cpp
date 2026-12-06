// xfade_features — run XFADE's own listener over a whole track and write what it hears.
//
//   xfade_features <audio file> <out_dir> [--block 128] [--tempo v1|v2] [--prior-bpm X]
//
// The audio goes through the real IngestPort and Listener in host-sized blocks (exactly the live code
// path), and the tool writes:
//   <out_dir>/features.csv   time_s + every FeatureSchema v1 value, one row per hop (header row)
//   <out_dir>/onsets.csv     time_s of each detected onset
//   <out_dir>/tempo.csv      time_s, bpm, confidence, valid — whenever the tempo or its validity
//                            changes (with --tempo v2 also acoustic_bpm, alt_bpm, alt_support,
//                            alt_ratio, prior_applied; --prior-bpm sets v2's prior, e.g. a scene tempo)
//   <out_dir>/edges.csv      time_s, section, trend, below_body, steadiness, onset density (every ~0.25 s)
// These feed tools/feature-validation/compare.py (agreement with the Vamp references) and the
// offline PCA fit (Sprint 3L). Local only: the audio never leaves this machine.

#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <memory>
#include <string>

#include "audio_file.hpp"
#include "xfade/features/edge_tracker.hpp"
#include "xfade/features/listener.hpp"
#include "xfade/ingest/ingest_port.hpp"

namespace fs = std::filesystem;
using namespace xfade;

int main(int argc, char** argv) {
    if (argc < 3) {
        std::cerr << "usage: xfade_features <audio file> <out_dir> [--block 128] [--tempo v1|v2] [--prior-bpm X]\n";
        return 2;
    }
    std::size_t block = 128;
    auto tempo_version = features::TempoVersion::V1;
    double prior_bpm = 0.0;
    for (int i = 3; i + 1 < argc; i += 2) {
        const std::string arg = argv[i];
        if (arg == "--block") block = std::stoul(argv[i + 1]);
        else if (arg == "--tempo") tempo_version = std::string(argv[i + 1]) == "v2" ? features::TempoVersion::V2 : features::TempoVersion::V1;
        else if (arg == "--prior-bpm") prior_bpm = std::stod(argv[i + 1]);
    }
    const bool v2 = tempo_version == features::TempoVersion::V2;

    try {
        const fs::path audio_path = argv[1], out_dir = argv[2];
        const auto audio = tools::read_stereo_clip(audio_path, 0.0, tools::audio_duration_s(audio_path));
        const double rate = audio.sample_rate;

        auto port = std::make_unique<ingest::IngestPort>();
        auto listener = std::make_unique<features::Listener>();
        listener->prepare(rate, 0, tempo_version);
        listener->set_tempo_prior_bpm(prior_bpm);
        features::EdgeTracker edges;
        edges.prepare(rate);

        fs::create_directories(out_dir);
        std::ofstream features_csv(out_dir / "features.csv"), onsets_csv(out_dir / "onsets.csv"),
            tempo_csv(out_dir / "tempo.csv");
        features_csv << "schema_v" << features::kSchemaVersion << "_time_s";
        for (auto name : features::kFeatureNames) features_csv << ',' << name;
        features_csv << '\n';
        tempo_csv << "time_s,bpm,confidence,valid" << (v2 ? ",acoustic_bpm,alt_bpm,alt_support,alt_ratio,prior_applied" : "") << '\n';
        std::ofstream edges_csv(out_dir / "edges.csv");
        edges_csv << "time_s,section,trend_db_per_s,below_body_db,steadiness_db,onset_density\n";

        // Written whenever the tempo or its validity changes. (Logging only bpm changes lost validity
        // flips: a period that stays exact, e.g. 45 hops = 125.000 BPM, hid long valid stretches.)
        double last_tempo_bpm = -1.0, last_alt_bpm = -1.0;
        int last_valid = -1;
        std::size_t hops = 0, onsets = 0;
        const auto on_output = [&](const features::ListenerOutput& o) {
            ++hops;
            // Rows are stamped at the window centre, where the features are weighted.
            const double t = (static_cast<double>(o.features.position) - features::kWindowSize / 2.0) / rate;
            features_csv << t;
            for (float v : o.features.values) features_csv << ',' << v;
            features_csv << '\n';
            const auto& e = edges.update(o.features);
            if (hops % 24 == 0)
                edges_csv << t << ',' << features::section_name(e.section) << ',' << e.trend_db_per_s << ','
                          << e.below_body_db << ',' << e.steadiness_db << ',' << e.onset_density << '\n';
            if (o.onset) {
                onsets_csv << static_cast<double>(o.onset_position) / rate << '\n';
                ++onsets;
            }
            const auto& r = listener->tempo_reading();
            const int valid = o.tempo.valid ? 1 : 0;
            if (o.tempo.bpm != last_tempo_bpm || valid != last_valid || (v2 && r.alt_bpm != last_alt_bpm)) {
                tempo_csv << t << ',' << o.tempo.bpm << ',' << o.tempo.confidence << ',' << valid;
                if (v2)
                    tempo_csv << ',' << r.acoustic_bpm << ',' << r.alt_bpm << ',' << r.alt_support << ',' << r.alt_num << '/'
                              << r.alt_den << ',' << (r.prior_applied ? 1 : 0);
                tempo_csv << '\n';
                last_tempo_bpm = o.tempo.bpm;
                last_valid = valid;
                last_alt_bpm = r.alt_bpm;
            }
        };

        // Host-sized blocks through the real ingest path. The listener's own time is measured (all
        // features + the selected tempo tracker; comparing v1 and v2 runs gives the tracker cost).
        double listen_s = 0.0;
        std::vector<float> left(block), right(block);
        ingest::AudioBlock received;
        for (std::size_t start = 0; start < audio.frames(); start += block) {
            const std::size_t n = std::min(block, audio.frames() - start);
            for (std::size_t k = 0; k < n; ++k) {
                left[k] = audio.left(start + k);
                right[k] = audio.right(start + k);
            }
            port->push(ingest::Source::A, left.data(), right.data(), n, static_cast<double>(start) / rate, false);
            while (port->pop(ingest::Source::A, received)) {
                const auto t0 = std::chrono::steady_clock::now();
                listener->feed(received, on_output);
                listen_s += std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
            }
        }
        std::cout << audio_path.filename().string() << ": " << audio.frames() / rate << " s @ " << rate << " Hz, "
                  << hops << " frames, " << onsets << " onsets, final tempo " << listener->tempo().bpm << " BPM (conf "
                  << listener->tempo().confidence << "), tempo " << (v2 ? "v2" : "v1") << ", listener+writer time "
                  << listen_s << " s\n";
        return 0;
    } catch (const std::exception& e) {
        std::cerr << "xfade_features: " << e.what() << "\n";
        return 1;
    }
}
