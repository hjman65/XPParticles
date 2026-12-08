#include "settings.h"

#include "log.h"

#include <cstdlib>
#include <fstream>
#include <sstream>

namespace {

std::string trim(const std::string& s)
{
    const char* ws = " \t\r\n";
    const size_t a = s.find_first_not_of(ws);
    if (a == std::string::npos) return std::string();
    const size_t b = s.find_last_not_of(ws);
    return s.substr(a, b - a + 1);
}

bool parseFloat(const std::string& s, float& out)
{
    char* end = nullptr;
    const float v = std::strtof(s.c_str(), &end);
    if (end == s.c_str()) return false;
    out = v;
    return true;
}

} // namespace

const std::vector<ParamInfo>& Settings::table()
{
    static const std::vector<ParamInfo> t = {
#define XPP_INFO(name, def, help) {#name, &Params::name, def, help},
        XPP_PARAMS(XPP_INFO)
#undef XPP_INFO
    };
    return t;
}

void Settings::resetToDefaults()
{
    p = Params();
    overrides.clear();
}

bool Settings::load(const std::string& path)
{
    std::ifstream in(path);
    if (!in) {
        xppLog("No settings file at %s, using defaults", path.c_str());
        return false;
    }

    resetToDefaults();
    std::string line;
    int lineNo = 0;
    while (std::getline(in, line)) {
        ++lineNo;
        const size_t hash = line.find('#');
        if (hash != std::string::npos) line.erase(hash);
        line = trim(line);
        if (line.empty()) continue;

        const size_t eq = line.find('=');
        if (eq == std::string::npos) {
            xppLog("%s:%d: expected 'key = value'", path.c_str(), lineNo);
            continue;
        }
        std::string key = trim(line.substr(0, eq));
        const std::string value = trim(line.substr(eq + 1));

        float v = 0.0f;
        if (!parseFloat(value, v)) {
            xppLog("%s:%d: '%s' is not a number", path.c_str(), lineNo, value.c_str());
            continue;
        }

        if (key.compare(0, 9, "override ") == 0) {
            DatarefOverride o;
            o.name = trim(key.substr(9));
            o.value = v;
            if (!o.name.empty()) overrides.push_back(o);
            continue;
        }

        bool found = false;
        for (const ParamInfo& info : table()) {
            if (key == info.key) {
                p.*info.member = v;
                found = true;
                break;
            }
        }
        if (!found) xppLog("%s:%d: unknown setting '%s'", path.c_str(), lineNo, key.c_str());
    }
    xppLog("Loaded settings from %s", path.c_str());
    return true;
}

bool Settings::save(const std::string& path) const
{
    std::ofstream out(path, std::ios::trunc);
    if (!out) {
        xppLog("Could not write settings to %s", path.c_str());
        return false;
    }
    out << "# XPParticles settings. Lines are 'key = value'; '#' starts a comment.\n"
           "# Every key is also a live dataref 'xpparticles/<key>' you can tweak in-sim\n"
           "# with DataRefTool, then save with Plugins > XPParticles > Save settings.\n\n";
    for (const ParamInfo& info : table()) {
        out << "# " << info.help << " (default " << info.def << ")\n";
        out << info.key << " = " << p.*info.member << "\n\n";
    }
    out << "# Sim datarefs to set while XPParticles is enabled (restored when disabled):\n"
           "# override sim/some/dataref = value\n";
    for (const DatarefOverride& o : overrides) out << "override " << o.name << " = " << o.value << "\n";

    xppLog("Saved settings to %s", path.c_str());
    return static_cast<bool>(out);
}
