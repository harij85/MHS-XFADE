// EdgeTracker: section labels on synthetic level / onset trajectories with known answers.

#include <gtest/gtest.h>

#include <functional>

#include "xfade/features/edge_tracker.hpp"

using namespace xfade::features;

namespace {

// Feeds `seconds` of frames whose level and onset density follow the given functions of time.
EdgeState drive(EdgeTracker& t, double seconds, const std::function<double(double)>& level_db,
                const std::function<double(double)>& onsets_per_s, double start_s = 0.0) {
    const double hop_s = static_cast<double>(kHopSize) / 48000.0;
    FeatureFrame f;
    EdgeState s;
    for (double time = start_s; time < start_s + seconds; time += hop_s) {
        f.values[kRmsDb] = static_cast<float>(level_db(time));
        f.values[kOnsetDensity] = static_cast<float>(onsets_per_s(time));
        s = t.update(f);
    }
    return s;
}

EdgeTracker make() {
    EdgeTracker t;
    t.prepare(48000.0);
    return t;
}

} // namespace

TEST(EdgeTracker, SilenceIsSilent) {
    auto t = make();
    EXPECT_EQ(drive(t, 5.0, [](double) { return -120.0; }, [](double) { return 0.0; }).section, Section::Silent);
}

TEST(EdgeTracker, RisingBeatlessIsPadIntroAndFallingIsTail) {
    auto t = make();
    EXPECT_EQ(drive(t, 12.0, [](double s) { return -40.0 + 2.0 * s; }, [](double) { return 0.5; }).section, Section::PadIntro);
    auto u = make();
    drive(u, 20.0, [](double) { return -10.0; }, [](double) { return 6.0; }); // a full body first
    EXPECT_EQ(drive(u, 12.0, [](double s) { return -10.0 - 2.0 * (s - 20.0); }, [](double) { return 0.5; }, 20.0).section,
              Section::Tail);
}

TEST(EdgeTracker, SteadyBeatsAtBodyAreFull) {
    auto t = make();
    const auto s = drive(t, 30.0, [](double) { return -10.0; }, [](double) { return 6.0; });
    EXPECT_EQ(s.section, Section::Full);
    EXPECT_NEAR(s.trend_db_per_s, 0.0, 1e-9);
    EXPECT_NEAR(s.steadiness_db, 0.0, 1e-9); // perfectly loopable
}

TEST(EdgeTracker, QuietRisingBeatsAreRhythmicIntroAndFallingAreRhythmicFade) {
    auto t = make();
    EXPECT_EQ(drive(t, 10.0, [](double s) { return -30.0 + 1.0 * s; }, [](double) { return 6.0; }).section,
              Section::RhythmicIntro);
    auto u = make();
    drive(u, 20.0, [](double) { return -10.0; }, [](double) { return 6.0; });
    EXPECT_EQ(drive(u, 12.0, [](double s) { return -10.0 - 0.6 * (s - 20.0); }, [](double) { return 6.0; }, 20.0).section,
              Section::RhythmicFade);
}

TEST(EdgeTracker, TrendMatchesTheSlope) {
    auto t = make();
    const auto s = drive(t, 12.0, [](double s) { return -30.0 + 0.5 * s; }, [](double) { return 6.0; });
    EXPECT_NEAR(s.trend_db_per_s, 0.5, 0.02);
}
