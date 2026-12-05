#include "benchmark_spec.hpp"

#include <fstream>
#include <stdexcept>

namespace xfade::tools {

namespace {

std::string trim(const std::string& s) {
    const auto first = s.find_first_not_of(" \t\r");
    if (first == std::string::npos) return {};
    const auto last = s.find_last_not_of(" \t\r");
    return s.substr(first, last - first + 1);
}

double to_double(const std::string& key, const std::string& value) {
    try {
        return std::stod(value);
    } catch (const std::exception&) {
        throw std::runtime_error("spec: '" + key + "' is not a number: " + value);
    }
}

} // namespace

BenchmarkSpec load_benchmark_spec(const std::filesystem::path& spec_path,
                                  const std::filesystem::path& root) {
    std::ifstream in(spec_path);
    if (!in) throw std::runtime_error("spec: cannot open " + spec_path.string());

    BenchmarkSpec spec;
    std::string line;
    int lineno = 0;
    while (std::getline(in, line)) {
        ++lineno;
        line = trim(line);
        if (line.empty() || line[0] == '#') continue;
        const auto eq = line.find('=');
        if (eq == std::string::npos)
            throw std::runtime_error("spec: line " + std::to_string(lineno) + " has no '='");
        const std::string key = trim(line.substr(0, eq));
        const std::string value = trim(line.substr(eq + 1));

        if (key == "name") spec.name = value;
        else if (key == "a_file") spec.a_file = value;
        else if (key == "b_file") spec.b_file = value;
        else if (key == "a_out_s") spec.a_out_s = to_double(key, value);
        else if (key == "b_in_s") spec.b_in_s = to_double(key, value);
        else if (key == "pre_roll_s") spec.pre_roll_s = to_double(key, value);
        else if (key == "fade_s") spec.fade_s = to_double(key, value);
        else if (key == "post_roll_s") spec.post_roll_s = to_double(key, value);
        else if (key == "block_size") spec.block_size = static_cast<int>(to_double(key, value));
        else if (key == "input_trim_db") spec.input_trim_db = to_double(key, value);
        else if (key == "ceiling_dbtp") spec.ceiling_dbtp = to_double(key, value);
        else if (key == "expected_strategy") spec.expected_strategy = value;
        else if (key == "a_sha256" || key == "b_sha256") continue; // checked by freeze script
        else throw std::runtime_error("spec: unknown key '" + key + "'");
    }

    if (spec.a_file.empty() || spec.b_file.empty())
        throw std::runtime_error("spec: a_file and b_file are required");
    if (spec.a_file.is_relative()) spec.a_file = root / spec.a_file;
    if (spec.b_file.is_relative()) spec.b_file = root / spec.b_file;
    if (spec.a_out_s < spec.pre_roll_s)
        throw std::runtime_error("spec: a_out_s must be >= pre_roll_s");
    if (spec.fade_s <= 0.0 || spec.block_size <= 0)
        throw std::runtime_error("spec: fade_s and block_size must be positive");
    return spec;
}

} // namespace xfade::tools
