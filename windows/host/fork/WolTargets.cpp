#include "WolTargets.h"
#include "Json.h"
#include "WakeOnLAN.h"
#include "WinFs.h"
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <shlobj.h>
#include <algorithm>
#include <cctype>

namespace tv::fork {
namespace {

std::string trim(std::string_view s) {
    size_t b = 0, e = s.size();
    while (b < e && std::isspace(static_cast<unsigned char>(s[b]))) ++b;
    while (e > b && std::isspace(static_cast<unsigned char>(s[e - 1]))) --e;
    return std::string(s.substr(b, e - b));
}

bool validAddressChars(const std::string& address) {
    if (address.empty() || address.size() > 253) return false;
    if (address.front() == '.' || address.front() == '-' ||
        address.back() == '-' || address.find("..") != std::string::npos) return false;
    for (char c : address) {
        const bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                        (c >= '0' && c <= '9') || c == '.' || c == '-' || c == '_';
        if (!ok) return false;
    }
    return true;
}

struct WsaGuard {
    bool active = false;
    WsaGuard() { WSADATA d{}; active = (WSAStartup(MAKEWORD(2, 2), &d) == 0); }
    ~WsaGuard() { if (active) WSACleanup(); }
};

void replyJson(http::Response& res, const MutJsonDoc& doc, int status = 200) {
    res.status = status;
    res.set_content(doc.dump(), "application/json");
}

void replyError(http::Response& res, std::string_view msg, int status) {
    auto doc = MutJsonDoc::object();
    doc.root().set("error", msg);
    replyJson(res, doc, status);
}

} // namespace

std::optional<std::string> validateWolTarget(const WolTarget& target, bool requireName) {
    if (requireName && trim(target.name).empty())
        return "Name is required.";
    if (trim(target.name).size() > 64)
        return "Name is too long (max 64 characters).";
    const std::string address = trim(target.address);
    if (address.empty())
        return "Address is required (host name, DDNS name, or IP address).";
    if (!validAddressChars(address))
        return "Address must be a host name, DDNS name, or IPv4 address.";
    if (target.ports.empty())
        return "포트를 입력하세요. 여러 개는 쉼표로 구분합니다 (예: 40007, 40009).";
    for (uint16_t port : target.ports) {
        if (port == 0)
            return "포트는 1~65535 사이여야 합니다.";
    }
    if (!wol::normalizeMac(trim(target.mac)))
        return wol::kInvalidMacMessage;
    return std::nullopt;
}

bool sendWolTarget(std::string_view address, uint16_t port, std::string_view mac,
                   std::string* errOut, int* statusOut, std::string* resolvedIpOut) {
    return sendWolTarget(address, std::vector<uint16_t>{port}, mac, errOut, statusOut,
                         resolvedIpOut);
}

bool sendWolTarget(std::string_view address, const std::vector<uint16_t>& entryPorts,
                   std::string_view mac,
                   std::string* errOut, int* statusOut, std::string* resolvedIpOut) {
    auto fail = [&](const std::string& msg, int status) {
        if (errOut) *errOut = msg;
        if (statusOut) *statusOut = status;
        return false;
    };
    WolTarget probe;
    probe.address = trim(address);
    probe.ports = entryPorts;
    probe.mac = trim(mac);
    if (auto err = validateWolTarget(probe, false))
        return fail(*err, 400);

    std::array<uint8_t, wol::kMagicPacketLength> packet{};
    if (!wol::buildMagicPacket(probe.mac, packet))
        return fail(wol::kInvalidMacMessage, 400);

    WsaGuard wsa;
    if (!wsa.active) return fail("Winsock initialization failed.", 500);

    addrinfo hints{};
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_DGRAM;
    hints.ai_protocol = IPPROTO_UDP;
    addrinfo* results = nullptr;
    const int gai = ::getaddrinfo(probe.address.c_str(), nullptr, &hints, &results);
    if (gai != 0 || !results) {
        if (results) ::freeaddrinfo(results);
        return fail("Could not resolve address '" + probe.address + "'. Check the host name or DDNS name.", 400);
    }
    sockaddr_in dst{};
    bool haveDst = false;
    for (addrinfo* ai = results; ai; ai = ai->ai_next) {
        if (ai->ai_family == AF_INET && ai->ai_addrlen >= sizeof(sockaddr_in)) {
            dst = *reinterpret_cast<const sockaddr_in*>(ai->ai_addr);
            haveDst = true;
            break;
        }
    }
    ::freeaddrinfo(results);
    if (!haveDst)
        return fail("Address '" + probe.address + "' has no IPv4 address.", 400);
    // Send to both standard WoL ports (7 and 9) plus every entry port
    // (e.g. router external forwarding ports), duplicates removed.
    const std::vector<uint16_t> ports = wol::wolPorts(entryPorts);

    if (resolvedIpOut) {
        char ipText[INET_ADDRSTRLEN] = {};
        if (::inet_ntop(AF_INET, &dst.sin_addr, ipText, sizeof(ipText)))
            *resolvedIpOut = ipText;
    }

    SOCKET sock = ::socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (sock == INVALID_SOCKET) return fail("Could not create UDP socket.", 500);
    BOOL enable = TRUE;
    ::setsockopt(sock, SOL_SOCKET, SO_BROADCAST, reinterpret_cast<const char*>(&enable), sizeof(enable));

    int sent = 0;
    for (int attempt = 0; attempt < 3; ++attempt) {
        for (const uint16_t sendPort : ports) {
            dst.sin_port = htons(sendPort);
            if (::sendto(sock, reinterpret_cast<const char*>(packet.data()),
                         static_cast<int>(packet.size()), 0,
                         reinterpret_cast<const sockaddr*>(&dst), sizeof(dst)) ==
                static_cast<int>(packet.size())) {
                ++sent;
            }
        }
        if (attempt < 2) ::Sleep(100);
    }
    ::closesocket(sock);
    if (sent == 0) return fail("Could not send Wake-on-LAN packet.", 500);
    return true;
}

std::wstring clientWolTargetsPath() {
    PWSTR raw = nullptr;
    std::wstring dir;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_LocalAppData, 0, nullptr, &raw)) && raw) {
        dir = raw;
        CoTaskMemFree(raw);
    }
    if (dir.empty()) return {};
    return fs::join(fs::join(dir, L"TailRemote"), L"wol-targets.json");
}

std::vector<WolTarget> loadClientWolTargets() {
    std::vector<WolTarget> out;
    const std::wstring path = clientWolTargetsPath();
    if (path.empty()) return out;
    HANDLE f = CreateFileW(path.c_str(), GENERIC_READ,
                           FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                           nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (f == INVALID_HANDLE_VALUE) return out;
    std::string text;
    LARGE_INTEGER sz{};
    if (GetFileSizeEx(f, &sz) && sz.QuadPart > 0 && sz.QuadPart <= 256 * 1024) {
        text.resize(static_cast<size_t>(sz.QuadPart));
        DWORD got = 0;
        if (!ReadFile(f, text.data(), static_cast<DWORD>(text.size()), &got, nullptr) ||
            got != text.size()) {
            text.clear();
        }
    }
    CloseHandle(f);
    if (text.empty()) return out;
    auto doc = JsonDoc::parse(text);
    doc.root()["targets"].forEachArray([&](JsonVal item) {
        if (!item.isObject()) return;
        WolTarget t;
        t.name = trim(item.str("name"));
        t.address = trim(item.str("address"));
        // New entries store "ports":[40007,40009]; entries saved by
        // older versions have a single numeric "port" and keep working.
        t.ports.clear();
        item["ports"].forEachArray([&](JsonVal v) {
            const int64_t port = v.i64(int64_t{0});
            if (port >= 1 && port <= 65535) {
                const auto p16 = static_cast<uint16_t>(port);
                if (std::find(t.ports.begin(), t.ports.end(), p16) == t.ports.end())
                    t.ports.push_back(p16);
            }
        });
        if (t.ports.empty() && item["port"].isString()) {
            std::vector<uint16_t> parsed;
            if (wol::parseWolPorts(item.str("port"), parsed)) t.ports = parsed;
        }
        if (t.ports.empty()) {
            const int64_t port = item.i64("port", 9);
            if (port >= 1 && port <= 65535) t.ports.push_back(static_cast<uint16_t>(port));
        }
        auto mac = wol::normalizeMac(trim(item.str("mac")));
        t.mac = mac ? *mac : trim(item.str("mac"));
        if (!validateWolTarget(t, true)) out.push_back(std::move(t));
    });
    return out;
}

bool saveClientWolTargets(const std::vector<WolTarget>& targets, std::string* errOut) {
    auto fail = [&](const char* msg) {
        if (errOut) *errOut = msg;
        return false;
    };
    const std::wstring path = clientWolTargetsPath();
    if (path.empty()) return fail("Could not resolve the local settings folder.");
    for (const auto& t : targets) {
        if (auto err = validateWolTarget(t, true)) {
            if (errOut) *errOut = *err;
            return false;
        }
    }
    auto doc = MutJsonDoc::object();
    auto arr = doc.root().addArr("targets");
    for (const auto& t : targets) {
        auto row = arr.pushObj();
        row.set("name", trim(t.name))
           .set("address", trim(t.address))
           // "port" (first entry port) stays for older versions reading
           // this file; "ports" is the full list.
           .set("port", t.ports.front())
           .set("mac", *wol::normalizeMac(trim(t.mac)));
        auto ports = row.addArr("ports");
        for (uint16_t port : t.ports) ports.push(int(port));
    }
    const std::string text = doc.dump(true);

    const std::wstring dir = fs::parentPath(path);
    CreateDirectoryW(dir.c_str(), nullptr);
    const std::wstring tmp = path + L".tmp";
    HANDLE f = CreateFileW(tmp.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                           FILE_ATTRIBUTE_NORMAL, nullptr);
    if (f == INVALID_HANDLE_VALUE) return fail("Could not write the WoL targets file.");
    DWORD written = 0;
    const bool ok = WriteFile(f, text.data(), static_cast<DWORD>(text.size()), &written, nullptr) &&
                    written == text.size();
    CloseHandle(f);
    if (!ok || !MoveFileExW(tmp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING)) {
        DeleteFileW(tmp.c_str());
        return fail("Could not write the WoL targets file.");
    }
    return true;
}

void registerWolTargetRoute(http::Server& srv, bool isDirect,
                            const std::function<bool(const http::Request&)>& local) {
    srv.Post("/api/wake-target", [isDirect, local](const http::Request& r, http::Response& res) {
        if (isDirect) return replyError(res, "Tailnet access required.", 403);
        // Remote callers reach here only with a valid password session
        // (auth pre-routing rejects the rest; this route is not open).
        // Local panel calls pass through the local-access rule instead.
        if (!local(r) && r.authId == 0)
            return replyError(res, "Authentication required.", 401);
        auto bodyDoc = JsonDoc::parse(r.body);
        if (!bodyDoc || !bodyDoc.root().isObject())
            return replyError(res, "Invalid JSON body.", 400);
        const auto body = bodyDoc.root();
        // Accept "ports":[40007,40009], a comma string in "port", or the
        // legacy single numeric "port".
        std::vector<uint16_t> ports;
        body["ports"].forEachArray([&](JsonVal v) {
            const int64_t port = v.i64(int64_t{0});
            if (port >= 1 && port <= 65535) {
                const auto p16 = static_cast<uint16_t>(port);
                if (std::find(ports.begin(), ports.end(), p16) == ports.end())
                    ports.push_back(p16);
            }
        });
        if (ports.empty() && body["port"].isString()) {
            std::string parseErr;
            if (!wol::parseWolPorts(body.str("port"), ports, &parseErr))
                return replyError(res, parseErr, 400);
        }
        if (ports.empty()) {
            const int64_t port = body.i64("port", 9);
            if (port < 1 || port > 65535)
                return replyError(res, "포트는 1~65535 사이여야 합니다.", 400);
            ports.push_back(static_cast<uint16_t>(port));
        }
        std::string err, resolvedIp;
        int status = 500;
        if (!sendWolTarget(body.str("address"), ports, body.str("mac"),
                           &err, &status, &resolvedIp)) {
            return replyError(res, err.empty() ? "Could not send Wake-on-LAN packet." : err, status);
        }
        auto out = MutJsonDoc::object();
        out.root().set("ok", true)
                  .set("mac", *wol::normalizeMac(trim(body.str("mac"))))
                  .set("address", trim(body.str("address")))
                  .set("port", ports.front())
                  .set("resolvedIp", resolvedIp);
        auto outPorts = out.root().addArr("ports");
        for (uint16_t port : ports) outPorts.push(int(port));
        replyJson(res, out);
    });
}

} // namespace tv::fork
