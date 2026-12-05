#pragma once

#include <filesystem>
#include <string>

namespace xfade::tools {

// A frozen benchmark transition, read from benchmarks/T0x/spec.ini (key = value lines, '#' comments).
// Output timeline: A plays from (a_out_s - pre_roll_s); at a_out_s the fade starts and B enters at
// b_in_s; the fade lasts fade_s; B then plays for post_roll_s.
struct BenchmarkSpec {
    std::string name;
    std::filesystem::path a_file;
    std::filesystem::path b_file;
    double a_out_s = 0.0;
    double b_in_s = 0.0;
    double pre_roll_s = 8.0;
    double fade_s = 16.0;
    double post_roll_s = 8.0;
    int block_size = 128;
    double input_trim_db = -1.0;   // gain staging on A and B before mixing (protected render)
    double ceiling_dbtp = -1.0;    // output true-peak ceiling for the protected render
    std::string expected_strategy; // T01 / T02 / T03
};

// Relative audio paths resolve against `root`. Throws std::runtime_error on malformed input.
BenchmarkSpec load_benchmark_spec(const std::filesystem::path& spec_path,
                                  const std::filesystem::path& root);

} // namespace xfade::tools
