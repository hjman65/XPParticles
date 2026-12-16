#include "updater.h"

#include "log.h"

#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <sstream>
#include <thread>
#include <vector>

#if IBM
#include <windows.h>
#include <winhttp.h>
#endif

#ifndef XPP_VERSION
#define XPP_VERSION "0.0.0"
#endif

namespace fs = std::filesystem;

namespace updater {
namespace {

const char* kReleasesApi = "https://api.github.com/repos/hjman65/XPParticles/releases?per_page=1";
const char* kDownloadBase = "https://github.com/hjman65/XPParticles/releases/download/";
#if IBM
const char* kCoreFile = "XPParticles_core.dll";
#else
const char* kCoreFile = "XPParticles_core.so";
#endif
const char* kIniFile = "XPParticles.ini";

enum State { kIdle, kChecking, kUpToDate, kAvailable, kDownloading, kInstalled, kFailed };

std::string gPluginDir, gPlatformDir;
std::thread gThread;
std::atomic<int> gState{kIdle};
std::mutex gMutex; // guards the strings below
std::string gLatest; // newest release's tag, e.g. v0.8.6
std::string gError;
std::vector<std::string> gNews; // log lines for poll()

void news(const std::string& s)
{
    std::lock_guard<std::mutex> lock(gMutex);
    gNews.push_back(s);
}

void fail(const std::string& why)
{
    {
        std::lock_guard<std::mutex> lock(gMutex);
        gError = why;
        gNews.push_back("Update failed: " + why);
    }
    gState = kFailed;
}

// --------------------------------------------------------------- HTTP GET

#if IBM
std::wstring wide(const std::string& s)
{
    const int n = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, nullptr, 0);
    std::wstring w(n > 0 ? n : 1, L'\0');
    if (n > 0) MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, &w[0], n);
    w.resize(n > 0 ? n - 1 : 0);
    return w;
}

// Keeps winhttp.dll loaded until X-Plane ends. Its worker threads can outlive
// our last request; if reloading the core unloads the DLL (the core may be its
// only user) while one still runs, X-Plane could crash. A precaution: it did
// not stop the crash after updates (v0.8.16; see wantReload in main.cpp).
void pinWinHttp()
{
    HMODULE m = nullptr;
    if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_PIN, L"winhttp.dll", &m))
        news("Update: could not keep winhttp.dll loaded (Windows error " + std::to_string(GetLastError()) + ")");
}

// Follows redirects (release files are served from another host).
bool httpGet(const std::string& url, const wchar_t* accept, std::string& body, std::string& err)
{
    pinWinHttp();
    const std::wstring wurl = wide(url);
    URL_COMPONENTS uc = {};
    uc.dwStructSize = sizeof(uc);
    wchar_t host[256] = {0}, path[2048] = {0}, extra[1024] = {0};
    uc.lpszHostName = host;
    uc.dwHostNameLength = 256;
    uc.lpszUrlPath = path;
    uc.dwUrlPathLength = 2048;
    uc.lpszExtraInfo = extra;
    uc.dwExtraInfoLength = 1024;
    if (!WinHttpCrackUrl(wurl.c_str(), 0, 0, &uc)) {
        err = "bad URL " + url;
        return false;
    }
    const std::wstring target = std::wstring(path) + extra;
    HINTERNET s = WinHttpOpen(L"XPParticles-updater", WINHTTP_ACCESS_TYPE_DEFAULT_PROXY, WINHTTP_NO_PROXY_NAME,
                              WINHTTP_NO_PROXY_BYPASS, 0);
    HINTERNET c = s ? WinHttpConnect(s, host, uc.nPort, 0) : nullptr;
    HINTERNET r = c ? WinHttpOpenRequest(c, L"GET", target.c_str(), nullptr, WINHTTP_NO_REFERER,
                                         WINHTTP_DEFAULT_ACCEPT_TYPES, WINHTTP_FLAG_SECURE)
                    : nullptr;
    bool ok = false;
    if (r) {
        WinHttpSetTimeouts(s, 15000, 15000, 30000, 60000);
        const std::wstring headers = std::wstring(L"Accept: ") + accept + L"\r\n";
        DWORD status = 0, size = sizeof(status);
        if (WinHttpSendRequest(r, headers.c_str(), static_cast<DWORD>(-1), WINHTTP_NO_REQUEST_DATA, 0, 0, 0) &&
            WinHttpReceiveResponse(r, nullptr) &&
            WinHttpQueryHeaders(r, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, WINHTTP_HEADER_NAME_BY_INDEX,
                                &status, &size, WINHTTP_NO_HEADER_INDEX)) {
            if (status == 200) {
                body.clear();
                DWORD avail = 0;
                ok = true;
                while (WinHttpQueryDataAvailable(r, &avail) && avail > 0) {
                    std::string chunk(avail, '\0');
                    DWORD got = 0;
                    if (!WinHttpReadData(r, &chunk[0], avail, &got)) {
                        ok = false;
                        break;
                    }
                    body.append(chunk.data(), got);
                }
                if (!ok) err = "connection dropped while downloading " + url;
            } else {
                err = "HTTP " + std::to_string(status) + " from " + url;
            }
        } else {
            err = "no connection to " + url + " (Windows error " + std::to_string(GetLastError()) + ")";
        }
    } else {
        err = "could not open " + url + " (Windows error " + std::to_string(GetLastError()) + ")";
    }
    if (r) WinHttpCloseHandle(r);
    if (c) WinHttpCloseHandle(c);
    if (s) WinHttpCloseHandle(s);
    return ok;
}
#else
// Linux: curl, which every desktop distribution has.
bool httpGet(const std::string& url, const char* accept, std::string& body, std::string& err)
{
    const std::string cmd = std::string("curl -fsSL --max-time 120 -A XPParticles-updater -H 'Accept: ") + accept +
                            "' '" + url + "'";
    FILE* p = popen(cmd.c_str(), "r");
    if (!p) {
        err = "could not run curl";
        return false;
    }
    body.clear();
    char buf[65536];
    size_t n;
    while ((n = std::fread(buf, 1, sizeof(buf), p)) > 0) body.append(buf, n);
    const int rc = pclose(p);
    if (rc != 0) {
        err = "curl could not download " + url + " (is curl installed? exit " + std::to_string(rc) + ")";
        return false;
    }
    return true;
}
#endif

#if IBM
#define ACCEPT(s) L##s
#else
#define ACCEPT(s) s
#endif

// --------------------------------------------------------------- versions

// "v0.8.6" or "0.8.6" -> {0, 8, 6}.
std::vector<int> parseVersion(std::string v)
{
    if (!v.empty() && (v[0] == 'v' || v[0] == 'V')) v.erase(0, 1);
    std::vector<int> out;
    std::stringstream ss(v);
    std::string part;
    while (std::getline(ss, part, '.')) out.push_back(std::atoi(part.c_str()));
    while (out.size() < 3) out.push_back(0);
    return out;
}

bool newer(const std::string& tag, const std::string& than) { return parseVersion(tag) > parseVersion(than); }

// The value of the first "key": "..." in a JSON text.
std::string jsonString(const std::string& json, const std::string& key)
{
    const std::string k = "\"" + key + "\"";
    size_t i = json.find(k);
    if (i == std::string::npos) return std::string();
    i = json.find(':', i + k.size());
    if (i == std::string::npos) return std::string();
    i = json.find('"', i);
    if (i == std::string::npos) return std::string();
    const size_t j = json.find('"', i + 1);
    return j == std::string::npos ? std::string() : json.substr(i + 1, j - i - 1);
}

// --------------------------------------------------------------- work

bool writeFile(const fs::path& p, const std::string& data)
{
    std::ofstream o(p, std::ios::binary | std::ios::trunc);
    o.write(data.data(), static_cast<std::streamsize>(data.size()));
    o.close();
    return static_cast<bool>(o);
}

void doCheck(bool autoInstall);
void doInstall();

void doCheck(bool autoInstall)
{
    std::string body, err;
    if (!httpGet(kReleasesApi, ACCEPT("application/vnd.github+json"), body, err)) return fail(err);
    const std::string tag = jsonString(body, "tag_name");
    if (tag.empty()) return fail("no release found on GitHub");
    {
        std::lock_guard<std::mutex> lock(gMutex);
        gLatest = tag;
    }
    if (!newer(tag, XPP_VERSION)) {
        news("Update: v" + std::string(XPP_VERSION) + " is the newest (GitHub: " + tag + ")");
        gState = kUpToDate;
        return;
    }
    // Releases before the updater have no separate core file to download.
    if (body.find(std::string("\"name\": \"") + kCoreFile + "\"") == std::string::npos &&
        body.find(std::string("\"name\":\"") + kCoreFile + "\"") == std::string::npos) {
        news("Update: " + tag + " is out, but it has no " + kCoreFile + " to install from the sim");
        gState = kUpToDate;
        return;
    }
    news("Update: " + tag + " is available (installed: v" + XPP_VERSION + ")");
    gState = kAvailable;
    if (autoInstall) doInstall();
}

void doInstall()
{
    std::string tag;
    {
        std::lock_guard<std::mutex> lock(gMutex);
        tag = gLatest;
    }
    gState = kDownloading;
    news("Update: downloading " + tag);
    std::string core, ini, err;
    if (!httpGet(kDownloadBase + tag + "/" + kCoreFile, ACCEPT("application/octet-stream"), core, err)) return fail(err);
    if (!httpGet(kDownloadBase + tag + "/" + kIniFile, ACCEPT("application/octet-stream"), ini, err)) return fail(err);
#if IBM
    const bool coreOk = core.size() > 100000 && core.compare(0, 2, "MZ") == 0;
#else
    const bool coreOk = core.size() > 100000 && core.compare(0, 4, "\x7f" "ELF") == 0;
#endif
    if (!coreOk) return fail(std::string("the downloaded ") + kCoreFile + " is not a plugin (" +
                             std::to_string(core.size()) + " bytes)");
    if (ini.size() < 100 || ini.find("beam_") == std::string::npos)
        return fail(std::string("the downloaded ") + kIniFile + " is not XPParticles settings");

    // The loader runs a copy of the core (XPParticles_core.live.*), so the
    // core file itself can be replaced while X-Plane runs.
    const fs::path coreP = fs::u8path(gPlatformDir) / kCoreFile;
    const fs::path iniP = fs::u8path(gPluginDir) / kIniFile;
    const fs::path coreNew = coreP.string() + ".download", iniNew = iniP.string() + ".download";
    if (!writeFile(coreNew, core) || !writeFile(iniNew, ini)) return fail("could not write the new files in " + gPluginDir);
    std::error_code ec;
    // Keep the old settings: the new ini replaces yours.
    if (fs::exists(iniP, ec)) fs::copy_file(iniP, iniP.string() + ".bak", fs::copy_options::overwrite_existing, ec);
    fs::rename(coreNew, coreP, ec);
    if (ec) return fail("could not replace " + coreP.u8string() + ": " + ec.message());
    fs::rename(iniNew, iniP, ec);
    if (ec) return fail("could not replace " + iniP.u8string() + ": " + ec.message());
    news("Update: " + tag + " installed (your old settings are in XPParticles.ini.bak). Load it with Plugins > XPParticles > Update, "
         "or it loads at X-Plane's next start");
    gState = kInstalled;
}

void run(void (*fn)(bool), bool arg)
{
    if (gThread.joinable()) gThread.join(); // the last job (it has finished: callers check the state)
    gThread = std::thread(fn, arg);
}

} // namespace

void init(const std::string& pluginDir, const std::string& platformDir)
{
    gPluginDir = pluginDir;
    gPlatformDir = platformDir;
}

void check(bool autoInstall)
{
    if (gState == kChecking || gState == kDownloading) return;
    gState = kChecking;
    run(doCheck, autoInstall);
}

void install()
{
    if (gState != kAvailable) return;
    gState = kDownloading;
    run([](bool) { doInstall(); }, false);
}

void poll()
{
    std::vector<std::string> lines;
    {
        std::lock_guard<std::mutex> lock(gMutex);
        lines.swap(gNews);
    }
    for (const std::string& l : lines) xppLog("%s", l.c_str());
}

std::string menuText()
{
    std::string latest, error;
    {
        std::lock_guard<std::mutex> lock(gMutex);
        latest = gLatest;
        error = gError;
    }
    switch (gState.load()) {
    case kChecking: return "Update: checking GitHub...";
    case kUpToDate: return "Update: v" + std::string(XPP_VERSION) + " is up to date (check again)";
    case kAvailable: return "Update: install " + latest + " now (installed: v" + XPP_VERSION + ")";
    case kDownloading: return "Update: downloading " + latest + "...";
    case kInstalled: return "Update: " + latest + " is ready: click to load it now";
    case kFailed: return "Update failed, see Log.txt (try again)";
    default: return "Update: check GitHub for a new version (v" + std::string(XPP_VERSION) + ")";
    }
}

bool installed() { return gState == kInstalled; }

void click()
{
    if (installed()) return; // waits to be loaded
    if (gState == kAvailable) install();
    else check(false);
}

void shutdown()
{
    if (gThread.joinable()) gThread.join();
}

} // namespace updater
