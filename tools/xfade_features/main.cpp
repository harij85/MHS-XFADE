// xfade_features — run XFADE's own listener over a whole track and write what it hears.
//
//   xfade_features <audio file> <out_dir> [--block 128]
//
// The audio goes through the real IngestPort and Listener in host-sized blocks (exactly the live code
// path), and the tool writes:
//   <out_dir>/features.csv   time_s + every FeatureSchema v1 value, one row per hop (header row)
//   <out_dir>/onsets.csv     time_s of each detected onset
//   <out_dir>/tempo.csv      time_s, bpm, confidence, valid — whenever the estimate updates
//   <out_dir>/edges.csv      time_s, section, trend, below_body, steadiness, onset density (every ~0.25 s)
// These feed tools/feature-validation/compare.py (agreement with the Vamp references) and the
// offline PCA fit (Sprint 3L). Local only: the audio never leaves this machine.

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
        std::cerr << "usage: xfade_features <audio file> <out_dir> [--block 128]\n";
        return 2;
    }
    std::size_t block = 128;
    for (int i = 3; i + 1 < argc; i += 2)
        if (std::string(argv[i]) == "--block") block = std::stoul(argv[i + 1]);

    try {
        const fs::path audio_path = argv[1], out_dir = argv[2];
        const auto audio = tools::read_stereo_clip(audio_path, 0.0, tools::audio_duration_s(audio_path));
        const double rate = audio.sample_rate;

        auto port = std::make_unique<ingest::IngestPort>();
        auto listener = std::make_unique<features::Listener>();
        listener->prepare(rate, 0);
        features::EdgeTracker edges;
        edges.prepare(rate);

        fs::create_directories(out_dir);
        std::ofstream features_csv(out_dir / "features.csv"), onsets_csv(out_dir / "onsets.csv"),
            tempo_csv(out_dir / "tempo.csv");
        features_csv << "schema_v" << features::kSchemaVersion << "_time_s";
        for (auto name : features::kFeatureNames) features_csv << ',' << name;
        features_csv << '\n';
        tempo_csv << "time_s,bpm,confidence,valid\n";
        std::ofstream edges_csv(out_dir / "edges.csv");
        edges_csv << "time_s,section,trend_db_per_s,below_body_db,steadiness_db,onset_density\n";

        double last_tempo_bpm = -1.0;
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
            if (o.tempo.bpm != last_tempo_bpm) {
                tempo_csv << t << ',' << o.tempo.bpm << ',' << o.tempo.confidence << ',' << (o.tempo.valid ? 1 : 0) << '\n';
                last_tempo_bpm = o.tempo.bpm;
            }
        };

        // Host-sized blocks through the real ingest path.
        std::vector<float> left(block), right(block);
        ingest::AudioBlock received;
        for (std::size_t start = 0; start < audio.frames(); start += block) {
            const std::size_t n = std::min(block, audio.frames() - start);
            for (std::size_t k = 0; k < n; ++k) {
                left[k] = audio.left(start + k);
                right[k] = audio.right(start + k);
            }
            port->push(ingest::Source::A, left.data(), right.data(), n, static_cast<double>(start) / rate, false);
            while (port->pop(ingest::Source::A, received)) listener->feed(received, on_output);
        }
        std::cout << audio_path.filename().string() << ": " << audio.frames() / rate << " s @ " << rate << " Hz, "
                  << hops << " frames, " << onsets << " onsets, final tempo " << listener->tempo().bpm << " BPM (conf "
                  << listener->tempo().confidence << ")\n";
        return 0;
    } catch (const std::exception& e) {
        std::cerr << "xfade_features: " << e.what() << "\n";
        return 1;
    }
}
