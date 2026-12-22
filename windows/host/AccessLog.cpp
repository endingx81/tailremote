#include "AccessLog.h"
#include "WinFs.h"
#include <shlobj.h>
#include <algorithm>
#include <chrono>
#include <cstdio>
#include <map>
#include <mutex>

namespace tv::accesslog {
namespace {

constexpr uint64_t kMaxBytes = 1'048'576;
constexpr auto kRepeatInterval = std::chrono::seconds(60);
constexpr size_t kMaxRepeatKeys = 64;

std::mutex& mutex() {
    static std::mutex m;
    return m;
}

std::string sanitize(std::string v) {
    for (auto& c : v)
        if (c == '\n' || c == '\r' || c == '\t' || c == ' ') c = '_';
    if (v.size() > 128) v.resize(128);
    return v;
}

std::string timestamp() {
    SYSTEMTIME st{};
    GetLocalTime(&st);
    TIME_ZONE_INFORMATION tz{};
    DWORD r = GetTimeZoneInformation(&tz);
    LONG bias = tz.Bias + (r == TIME_ZONE_ID_DAYLIGHT ? tz.DaylightBias : tz.StandardBias);
    int offMin = -static_cast<int>(bias);
    char buf[40];
    std::snprintf(buf, sizeof(buf), "%04u-%02u-%02uT%02u:%02u:%02u%c%02d:%02d",
                  st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond,
                  offMin < 0 ? '-' : '+', std::abs(offMin) / 60, std::abs(offMin) % 60);
    return buf;
}

std::string archiveStamp() {
    SYSTEMTIME st{};
    GetLocalTime(&st);
    char buf[32];
    std::snprintf(buf, sizeof(buf), "%04u%02u%02u-%02u%02u%02u-%03u",
                  st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond, st.wMilliseconds);
    return buf;
}

std::string line(const std::string& event, const Fields& fields) {
    std::string out = timestamp() + " " + event;
    for (const auto& [k, v] : fields)
        if (!v.empty()) out += " " + k + "=" + sanitize(v);
    out += "\n";
    return out;
}

void appendLocked(const std::string& text) {
    std::wstring p = path();
    if (p.empty()) return;
    fs::createDirectories(fs::parentPath(p));
    uint64_t size = 0;
    if (fs::fileSize(p, size) && size >= kMaxBytes) {
        std::wstring base = p + L"." + std::wstring(archiveStamp().begin(), archiveStamp().end());
        std::wstring candidate = base;
        for (int i = 1; fs::exists(candidate); ++i)
            candidate = base + L"-" + std::to_wstring(i);
        MoveFileW(p.c_str(), candidate.c_str());
    }
    HANDLE h = CreateFileW(p.c_str(), FILE_APPEND_DATA, FILE_SHARE_READ, nullptr,
                           OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return;
    DWORD written = 0;
    WriteFile(h, text.data(), static_cast<DWORD>(text.size()), &written, nullptr);
    CloseHandle(h);
}

struct Repeat {
    std::string event;
    Fields fields;
    uint64_t suppressed = 0;
    std::chrono::steady_clock::time_point windowStart;
};
std::map<std::string, Repeat>& repeats() {
    static std::map<std::string, Repeat> r;
    return r;
}

// Flush summaries whose minute has passed. Called with the lock held, on
// each new event, so no background thread is needed.
void flushRepeatsLocked(std::chrono::steady_clock::time_point now) {
    for (auto it = repeats().begin(); it != repeats().end();) {
        if (now - it->second.windowStart < kRepeatInterval) { ++it; continue; }
        if (it->second.suppressed > 0) {
            Fields f = it->second.fields;
            f.emplace_back("repeated", std::to_string(it->second.suppressed));
            f.emplace_back("within", "60s");
            appendLocked(line(it->second.event, f));
        }
        it = repeats().erase(it);
    }
}

} // namespace

std::wstring path() {
    wchar_t overridePath[MAX_PATH]{};
    DWORD n = GetEnvironmentVariableW(L"TAILREMOTE_ACCESS_LOG_PATH", overridePath, MAX_PATH);
    if (n > 0 && n < MAX_PATH) return overridePath;
    PWSTR local = nullptr;
    if (FAILED(SHGetKnownFolderPath(FOLDERID_LocalAppData, 0, nullptr, &local)) || !local)
        return {};
    std::wstring p = fs::join(fs::join(std::wstring(local), L"TailRemote"), L"access.log");
    CoTaskMemFree(local);
    return p;
}

void record(const std::string& event, Fields fields) {
    std::lock_guard lock(mutex());
    flushRepeatsLocked(std::chrono::steady_clock::now());
    appendLocked(line(event, fields));
}

void recordRepeating(const std::string& event, Fields fields) {
    std::lock_guard lock(mutex());
    auto now = std::chrono::steady_clock::now();
    flushRepeatsLocked(now);
    std::string key = event;
    for (const auto& [k, v] : fields) key += "\x1f" + k + "=" + v;
    auto& map = repeats();
    if (!map.contains(key) && map.size() >= kMaxRepeatKeys) {
        key = event;
        fields = {{"detail", "from-many-sources"}};
    }
    auto it = map.find(key);
    if (it != map.end()) {
        it->second.suppressed++;
        return;
    }
    map.emplace(key, Repeat{event, fields, 0, now});
    appendLocked(line(event, fields));
}

std::vector<std::string> tail(size_t count) {
    std::wstring p = path();
    if (p.empty()) return {};
    std::wstring dir = fs::parentPath(p);
    std::wstring prefix = fs::filename(p) + L".";
    std::vector<std::wstring> archives;
    WIN32_FIND_DATAW fd{};
    HANDLE find = FindFirstFileW(fs::join(dir, prefix + L"*").c_str(), &fd);
    if (find != INVALID_HANDLE_VALUE) {
        do {
            if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY))
                archives.push_back(fs::join(dir, fd.cFileName));
        } while (FindNextFileW(find, &fd));
        FindClose(find);
    }
    std::sort(archives.begin(), archives.end());
    archives.push_back(p);

    std::vector<std::string> lines;
    for (const auto& file : archives) {
        std::string data;
        {
            HANDLE h = CreateFileW(file.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
                                   nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
            if (h == INVALID_HANDLE_VALUE) continue;
            char buf[65536];
            DWORD got = 0;
            while (ReadFile(h, buf, sizeof(buf), &got, nullptr) && got > 0)
                data.append(buf, got);
            CloseHandle(h);
        }
        size_t start = 0;
        while (start < data.size()) {
            size_t nl = data.find('\n', start);
            if (nl == std::string::npos) nl = data.size();
            if (nl > start) lines.push_back(data.substr(start, nl - start));
            start = nl + 1;
        }
        if (lines.size() > count * 4 + 1024)
            lines.erase(lines.begin(), lines.end() - static_cast<ptrdiff_t>(count));
    }
    if (lines.size() > count)
        lines.erase(lines.begin(), lines.end() - static_cast<ptrdiff_t>(count));
    return lines;
}

} // namespace tv::accesslog
