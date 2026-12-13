#include "survey.h"

#include "log.h"

#include "XPLMDataAccess.h"
#include "XPLMUtilities.h"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>
#include <system_error>
#include <vector>

namespace fs = std::filesystem;

namespace {

const int kMaxPssListed = 60;      // paths listed
const int kMaxPssDumped = 3;       // files whose contents are copied
const int kMaxDumpLines = 400;     // lines per copied file
const uintmax_t kMaxDumpBytes = 64 * 1024;

std::string valueOf(XPLMDataRef r, XPLMDataTypeID type)
{
    char buf[256];
    if (type & xplmType_Int) {
        std::snprintf(buf, sizeof(buf), "%d", XPLMGetDatai(r));
    } else if (type & xplmType_Float) {
        std::snprintf(buf, sizeof(buf), "%g", XPLMGetDataf(r));
    } else if (type & xplmType_Double) {
        std::snprintf(buf, sizeof(buf), "%g", XPLMGetDatad(r));
    } else if (type & xplmType_FloatArray) {
        float v[8];
        const int total = XPLMGetDatavf(r, nullptr, 0, 0);
        const int n = XPLMGetDatavf(r, v, 0, 8);
        std::string s = "[";
        for (int i = 0; i < n; ++i) {
            std::snprintf(buf, sizeof(buf), "%s%g", i ? ", " : "", v[i]);
            s += buf;
        }
        if (total > n) s += ", ...";
        return s + "] (" + std::to_string(total) + " values)";
    } else if (type & xplmType_IntArray) {
        int v[8];
        const int total = XPLMGetDatavi(r, nullptr, 0, 0);
        const int n = XPLMGetDatavi(r, v, 0, 8);
        std::string s = "[";
        for (int i = 0; i < n; ++i) {
            std::snprintf(buf, sizeof(buf), "%s%d", i ? ", " : "", v[i]);
            s += buf;
        }
        if (total > n) s += ", ...";
        return s + "] (" + std::to_string(total) + " values)";
    } else {
        return "(data)";
    }
    return buf;
}

// Every registered dataref whose name contains one of the patterns.
void listDatarefs(std::ofstream& out)
{
    // Rain, particles, snow on the ground and runways (wxr/twxr: xa-snow wrote
    // snow_now, ice_now and twxr/snow_area_width), runway conditions, spray.
    const char* patterns[] = {"sim/private/controls/rain/", "sim/private/controls/particle",
                              "sim/private/controls/wxr/", "sim/private/controls/twxr/", "runway_friction",
                              "snow", "spray", "splash", "puddle",
                              "sim/private/controls/precip", "sim/private/controls/snow"};
    const int count = XPLMCountDataRefs();
    out << "== X-Plane rain, particle, snow and runway settings (" << count << " datarefs searched)\n";
    std::vector<XPLMDataRef> refs(static_cast<size_t>(std::max(count, 0)));
    if (count > 0) XPLMGetDataRefsByIndex(0, count, refs.data());

    std::vector<std::string> lines;
    for (XPLMDataRef r : refs) {
        if (!r) continue;
        XPLMDataRefInfo_t info = {};
        info.structSize = sizeof(info);
        XPLMGetDataRefInfo(r, &info);
        if (!info.name) continue;
        const std::string name = info.name;
        bool match = false;
        for (const char* p : patterns) match = match || name.find(p) != std::string::npos;
        if (!match) continue;
        lines.push_back(name + " = " + valueOf(r, info.type) + (info.writable ? "" : "  (read-only)"));
    }
    std::sort(lines.begin(), lines.end());
    for (const std::string& l : lines) out << l << "\n";
    if (lines.empty()) out << "(none found)\n";
    out << "\n";
}

struct PssFile {
    fs::path path;
    uintmax_t size;
};

void listParticleFiles(std::ofstream& out, const fs::path& root)
{
    std::vector<PssFile> found;
    const fs::path dirs[] = {root / "Resources", root / "Aircraft" / "Laminar Research"};
    for (const fs::path& dir : dirs) {
        std::error_code ec;
        fs::recursive_directory_iterator it(dir, fs::directory_options::skip_permission_denied, ec), end;
        for (; !ec && it != end; it.increment(ec)) {
            std::error_code e2;
            if (!it->is_regular_file(e2)) continue;
            std::string ext = it->path().extension().u8string();
            for (char& c : ext) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
            if (ext != ".pss") continue;
            found.push_back({it->path(), it->file_size(e2)});
        }
    }

    out << "== Particle system files (.pss) in Resources and Aircraft/Laminar Research: " << found.size() << "\n";
    std::sort(found.begin(), found.end(), [](const PssFile& a, const PssFile& b) { return a.path < b.path; });
    int listed = 0;
    for (const PssFile& f : found) {
        if (listed++ >= kMaxPssListed) {
            out << "... and " << (found.size() - kMaxPssListed) << " more\n";
            break;
        }
        std::error_code ec;
        out << fs::relative(f.path, root, ec).u8string() << "  (" << f.size << " bytes)\n";
    }
    out << "\n";

    // Copy a few of the smallest, so the file format can be read.
    std::vector<PssFile> bySize = found;
    std::sort(bySize.begin(), bySize.end(), [](const PssFile& a, const PssFile& b) { return a.size < b.size; });
    int dumped = 0;
    for (const PssFile& f : bySize) {
        if (dumped >= kMaxPssDumped) break;
        if (f.size == 0 || f.size > kMaxDumpBytes) continue;
        std::ifstream in(f.path, std::ios::binary);
        std::string data((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
        std::error_code ec;
        out << "== Contents of " << fs::relative(f.path, root, ec).u8string() << "\n";
        if (data.find('\0') != std::string::npos) {
            out << "(binary file, not copied)\n\n";
            ++dumped;
            continue;
        }
        int lines = 0;
        size_t pos = 0;
        while (pos < data.size() && lines < kMaxDumpLines) {
            size_t nl = data.find('\n', pos);
            if (nl == std::string::npos) nl = data.size();
            std::string line = data.substr(pos, nl - pos);
            if (!line.empty() && line.back() == '\r') line.pop_back();
            out << line << "\n";
            pos = nl + 1;
            ++lines;
        }
        if (pos < data.size()) out << "... (cut)\n";
        out << "\n";
        ++dumped;
    }
}

} // namespace

bool runSurvey(const std::string& reportPath)
{
    std::ofstream out(fs::u8path(reportPath), std::ios::trunc);
    if (!out) {
        xppLog("Survey: could not write %s", reportPath.c_str());
        return false;
    }
    char sys[2048] = {0};
    XPLMGetSystemPath(sys);
    int xpVersion = 0, sdkVersion = 0;
    XPLMHostApplicationID app;
    XPLMGetVersions(&xpVersion, &sdkVersion, &app);
    out << "XPParticles survey. X-Plane version " << xpVersion << ", SDK " << sdkVersion << "\n\n";

    listDatarefs(out);
    listParticleFiles(out, fs::u8path(sys));
    out.close();
    xppLog("Survey written to %s", reportPath.c_str());
    return static_cast<bool>(out);
}
