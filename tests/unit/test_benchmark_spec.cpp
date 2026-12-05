#include <gtest/gtest.h>

#include <filesystem>
#include <fstream>
#include <stdexcept>

#include "benchmark_spec.hpp"

namespace fs = std::filesystem;
using xfade::tools::load_benchmark_spec;

namespace {

fs::path write_spec(const std::string& name, const std::string& body) {
    const fs::path p = fs::temp_directory_path() / ("xfade_spec_" + name + ".ini");
    std::ofstream(p) << body;
    return p;
}

} // namespace

TEST(BenchmarkSpec, ParsesAllFieldsAndResolvesRelativePaths) {
    const auto p = write_spec("ok", R"(# comment
name = T01
a_file = audio/a.wav
b_file = /abs/b.wav
a_out_s = 178.852
b_in_s = 15.921
pre_roll_s = 16
fade_s = 15.32
post_roll_s = 16
block_size = 128
expected_strategy = T01
a_sha256 = deadbeef
)");
    const auto s = load_benchmark_spec(p, "/repo");
    EXPECT_EQ(s.name, "T01");
    EXPECT_EQ(s.a_file, fs::path("/repo/audio/a.wav"));
    EXPECT_EQ(s.b_file, fs::path("/abs/b.wav"));
    EXPECT_DOUBLE_EQ(s.a_out_s, 178.852);
    EXPECT_DOUBLE_EQ(s.fade_s, 15.32);
    EXPECT_EQ(s.block_size, 128);
    EXPECT_EQ(s.expected_strategy, "T01");
}

TEST(BenchmarkSpec, RejectsMalformedInput) {
    EXPECT_THROW(load_benchmark_spec(write_spec("nofile", "name = x\n"), "/r"), std::runtime_error);
    EXPECT_THROW(load_benchmark_spec(write_spec("badnum", "a_file=a\nb_file=b\nfade_s = soon\n"), "/r"),
                 std::runtime_error);
    EXPECT_THROW(load_benchmark_spec(write_spec("unknown", "a_file=a\nb_file=b\ncolour = red\n"), "/r"),
                 std::runtime_error);
    EXPECT_THROW(load_benchmark_spec(write_spec("preroll", "a_file=a\nb_file=b\na_out_s=2\npre_roll_s=8\n"), "/r"),
                 std::runtime_error);
}
