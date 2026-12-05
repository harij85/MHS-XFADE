#include "xfade/latent/sensitivity_io.hpp"

#include <fstream>
#include <sstream>
#include <stdexcept>

namespace xfade::latent {

void save_sensitivity(const std::filesystem::path& path, const SensitivityFile& file, const std::string& note) {
    std::ofstream out(path);
    if (!out) throw std::runtime_error("cannot write " + path.string());
    out.precision(9);
    out << "xfade_sensitivity 1\ncomponents " << file.components << "\nactuators " << kActuators << "\nbase_db "
        << file.base_db << "\ndelta_db " << file.delta_db << "\nnote " << note << '\n';
    for (std::size_t c = 0; c < file.components; ++c) {
        out << "row";
        for (double v : file.j[c]) out << ' ' << v;
        out << '\n';
    }
}

SensitivityFile load_sensitivity(const std::filesystem::path& path) {
    std::ifstream in(path);
    if (!in) throw std::runtime_error("cannot open " + path.string());
    SensitivityFile f;
    std::size_t actuators = 0, rows = 0;
    std::string line, key;
    while (std::getline(in, line)) {
        std::istringstream s(line);
        s >> key;
        if (key == "components") s >> f.components;
        else if (key == "actuators") s >> actuators;
        else if (key == "base_db") s >> f.base_db;
        else if (key == "delta_db") s >> f.delta_db;
        else if (key == "row" && rows < kMaxComponents) {
            for (auto& v : f.j[rows]) s >> v;
            ++rows;
        }
    }
    if (actuators != kActuators || f.components < 1 || f.components > kMaxComponents || rows != f.components)
        throw std::runtime_error(path.string() + ": malformed sensitivity file");
    return f;
}

} // namespace xfade::latent
