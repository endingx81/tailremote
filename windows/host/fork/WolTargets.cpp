#include "WolTargets.h"
#include "Json.h"
#include "WakeOnLAN.h"
#include "WinFs.h"
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <shlobj.h>
#include <winhttp.h>
#include <wincrypt.h>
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
    if (target.mode == WolMode::Iptime) {
        if (address.empty())
            return "공유기 주소를 입력하세요 (예: 192.168.0.1).";
        // Router address may carry a scheme and/or port: 192.168.0.1,
        // 192.168.0.1:88, http://192.168.0.1:88
        std::string hostPort = address;
        for (const char* scheme : {"http://", "https://"}) {
            const size_t n = std::char_traits<char>::length(scheme);
            if (hostPort.size() > n && _strnicmp(hostPort.c_str(), scheme, n) == 0) {
                hostPort = hostPort.substr(n);
                break;
            }
        }
        const size_t slash = hostPort.find('/');
        if (slash != std::string::npos) hostPort = hostPort.substr(0, slash);
        std::string host = hostPort;
        const size_t colon = hostPort.rfind(':');
        if (colon != std::string::npos) {
            host = hostPort.substr(0, colon);
            const std::string portText = hostPort.substr(colon + 1);
            if (portText.empty() || portText.size() > 5 ||
                portText.find_first_not_of("0123456789") != std::string::npos ||
                std::stoi(portText) < 1 || std::stoi(portText) > 65535)
                return "공유기 주소의 포트가 올바르지 않습니다 (예: 192.168.0.1:88).";
        }
        if (!validAddressChars(host))
            return "공유기 주소가 올바르지 않습니다 (예: 192.168.0.1 또는 192.168.0.1:88).";
        if (trim(target.routerUser).empty())
            return "공유기 로그인 ID를 입력하세요.";
        if (target.routerPassword.empty())
            return "공유기 로그인 비밀번호를 입력하세요.";
        if (trim(target.routerUser).size() > 64 || target.routerPassword.size() > 128)
            return "공유기 로그인 ID/비밀번호가 너무 깁니다.";
        if (!wol::normalizeMac(trim(target.mac)))
            return wol::kInvalidMacMessage;
        return std::nullopt;
    }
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


namespace {

// application/x-www-form-urlencoded encoding (UTF-8 bytes pass through
// percent-encoded, which ipTIME accepts for non-ASCII credentials).
std::string formEncode(std::string_view v) {
    static const char* hex = "0123456789ABCDEF";
    std::string out;
    for (unsigned char c : v) {
        if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
            (c >= '0' && c <= '9') || c == '-' || c == '_' || c == '.' || c == '~') {
            out += char(c);
        } else if (c == ' ') {
            out += '+';
        } else {
            out += '%';
            out += hex[c >> 4];
            out += hex[c & 15];
        }
    }
    return out;
}

std::string toLowerAscii(std::string_view v) {
    std::string out(v);
    for (char& c : out)
        if (c >= 'A' && c <= 'Z') c = char(c - 'A' + 'a');
    return out;
}

struct RouterEndpoint {
    bool https = false;
    std::wstring host;
    INTERNET_PORT port = 80;
    std::string origin; // scheme://host[:port] for Referer
};

std::optional<RouterEndpoint> parseRouterAddress(std::string_view raw) {
    std::string text = trim(raw);
    RouterEndpoint ep;
    for (const char* scheme : {"http://", "https://"}) {
        const size_t n = std::char_traits<char>::length(scheme);
        if (text.size() > n && _strnicmp(text.c_str(), scheme, n) == 0) {
            ep.https = scheme[4] == 's';
            text = text.substr(n);
            break;
        }
    }
    const size_t slash = text.find('/');
    if (slash != std::string::npos) text = text.substr(0, slash);
    std::string host = text;
    ep.port = ep.https ? 443 : 80;
    bool explicitPort = false;
    const size_t colon = text.rfind(':');
    if (colon != std::string::npos) {
        host = text.substr(0, colon);
        const std::string portText = text.substr(colon + 1);
        if (portText.empty() || portText.find_first_not_of("0123456789") != std::string::npos)
            return std::nullopt;
        const int port = std::stoi(portText);
        if (port < 1 || port > 65535) return std::nullopt;
        ep.port = INTERNET_PORT(port);
        explicitPort = true;
    }
    if (!validAddressChars(host)) return std::nullopt;
    ep.host.assign(host.begin(), host.end());
    ep.origin = std::string(ep.https ? "https://" : "http://") + host;
    if (explicitPort) ep.origin += ":" + std::to_string(ep.port);
    return ep;
}

struct HttpResult {
    bool ok = false;       // transport succeeded
    DWORD status = 0;
    std::string body;
    DWORD error = 0;       // WinHTTP error when !ok
};

// One HTTP request to the router. Redirects are not followed: the
// ipTIME login answers with a script body we must read as-is.
HttpResult routerRequest(const RouterEndpoint& ep, const wchar_t* method,
                         const wchar_t* path, const std::string& body,
                         const std::wstring& extraHeaders) {
    HttpResult result;
    HINTERNET session = WinHttpOpen(L"TailRemote", WINHTTP_ACCESS_TYPE_NO_PROXY,
                                    WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    if (!session) { result.error = GetLastError(); return result; }
    WinHttpSetTimeouts(session, 5000, 5000, 10000, 10000);
    HINTERNET connect = WinHttpConnect(session, ep.host.c_str(), ep.port, 0);
    if (!connect) {
        result.error = GetLastError();
        WinHttpCloseHandle(session);
        return result;
    }
    const DWORD flags = ep.https ? WINHTTP_FLAG_SECURE : 0;
    HINTERNET request = WinHttpOpenRequest(connect, method, path, nullptr,
                                           WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES,
                                           flags);
    if (!request) {
        result.error = GetLastError();
        WinHttpCloseHandle(connect);
        WinHttpCloseHandle(session);
        return result;
    }
    DWORD redirect = WINHTTP_OPTION_REDIRECT_POLICY_NEVER;
    WinHttpSetOption(request, WINHTTP_OPTION_REDIRECT_POLICY, &redirect, sizeof redirect);
    std::wstring headers = L"Content-Type: application/x-www-form-urlencoded\r\n";
    headers += extraHeaders;
    const bool sent = WinHttpSendRequest(
        request, headers.c_str(), DWORD(headers.size()),
        body.empty() ? WINHTTP_NO_REQUEST_DATA : LPVOID(body.data()),
        DWORD(body.size()), DWORD(body.size()), 0);
    if (!sent || !WinHttpReceiveResponse(request, nullptr)) {
        result.error = GetLastError();
        WinHttpCloseHandle(request);
        WinHttpCloseHandle(connect);
        WinHttpCloseHandle(session);
        return result;
    }
    DWORD status = 0, statusSize = sizeof status;
    WinHttpQueryHeaders(request, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                        WINHTTP_HEADER_NAME_BY_INDEX, &status, &statusSize,
                        WINHTTP_NO_HEADER_INDEX);
    result.status = status;
    for (;;) {
        DWORD available = 0;
        if (!WinHttpQueryDataAvailable(request, &available)) break;
        if (available == 0) break;
        if (result.body.size() + available > 1024 * 1024) break; // admin pages are small
        const size_t at = result.body.size();
        result.body.resize(at + available);
        DWORD read = 0;
        if (!WinHttpReadData(request, result.body.data() + at, available, &read)) {
            result.body.resize(at);
            break;
        }
        result.body.resize(at + read);
        if (read == 0) break;
    }
    result.ok = true;
    WinHttpCloseHandle(request);
    WinHttpCloseHandle(connect);
    WinHttpCloseHandle(session);
    return result;
}

std::wstring wideAscii(std::string_view v) {
    return std::wstring(v.begin(), v.end());
}

} // namespace

std::string iptimeLoginBody(std::string_view user, std::string_view password) {
    return "init_status=1&captcha_on=0&captcha_file=&username=" + formEncode(user) +
           "&passwd=" + formEncode(password);
}

std::string iptimeWakeBody(std::string_view mac) {
    std::string hyphen = *wol::normalizeMac(trim(mac));
    std::replace(hyphen.begin(), hyphen.end(), ':', '-');
    return "tmenu=iframe&smenu=expertconfwollist&nomore=0&wakeupchk=" +
           formEncode(hyphen) + "&act=wake";
}

std::optional<std::string> extractIptimeSession(std::string_view loginBody) {
    // The login response defines the helper first and then calls it:
    //   function setCookie(session_id) {
    //       document.cookie = "efm_session_id=" + session_id; }
    //   setCookie('<SESSION>');
    // The session is not in a Set-Cookie header (verified). Search for
    // the quoted call so the unquoted definition is skipped.
    size_t at = std::string_view::npos;
    char quote = 0;
    for (const char q : {'\'', '"'}) {
        const std::string needle = std::string("setCookie(") + q;
        const size_t pos = loginBody.find(needle);
        if (pos != std::string_view::npos &&
            (at == std::string_view::npos || pos < at)) {
            at = pos;
            quote = q;
        }
    }
    if (at == std::string_view::npos) return std::nullopt;
    const size_t i = at + 11;
    const size_t end = loginBody.find(quote, i);
    if (end == std::string_view::npos || end == i) return std::nullopt;
    return std::string(loginBody.substr(i, end - i));
}

bool iptimeBodyMentionsCaptcha(std::string_view body) {
    const std::string lower = toLowerAscii(body);
    if (lower.find("captcha_on") != std::string::npos &&
        (lower.find("captcha_on=1") != std::string::npos ||
         lower.find("captcha_on = 1") != std::string::npos ||
         lower.find("captcha_on='1'") != std::string::npos ||
         lower.find("captcha_on=\"1\"") != std::string::npos ||
         lower.find("captcha_on=on") != std::string::npos))
        return true;
    // A non-empty captcha_file value means a captcha challenge was issued.
    const size_t at = lower.find("captcha_file");
    if (at != std::string::npos) {
        const size_t eq = lower.find('=', at);
        if (eq != std::string::npos) {
            size_t i = eq + 1;
            while (i < lower.size() && (lower[i] == ' ' || lower[i] == '\'' || lower[i] == '"')) ++i;
            if (i < lower.size() && lower[i] != '&' && lower[i] != '\'' && lower[i] != '"' &&
                lower[i] != '<' && lower[i] != ';')
                return true;
        }
    }
    return false;
}

std::string protectSecretForStorage(std::string_view plain) {
    DATA_BLOB in{static_cast<DWORD>(plain.size()),
                 reinterpret_cast<BYTE*>(const_cast<char*>(plain.data()))};
    DATA_BLOB out{};
    if (!CryptProtectData(&in, L"TailRemote WoL router password", nullptr, nullptr,
                          nullptr, CRYPTPROTECT_UI_FORBIDDEN, &out))
        return {};
    DWORD chars = 0;
    CryptBinaryToStringA(out.pbData, out.cbData,
                         CRYPT_STRING_BASE64 | CRYPT_STRING_NOCRLF, nullptr, &chars);
    std::string encoded(chars, '\0');
    const bool ok = chars > 0 &&
        CryptBinaryToStringA(out.pbData, out.cbData,
                             CRYPT_STRING_BASE64 | CRYPT_STRING_NOCRLF,
                             encoded.data(), &chars);
    LocalFree(out.pbData);
    if (!ok) return {};
    encoded.resize(chars ? chars - 1 : 0);
    return encoded;
}

std::optional<std::string> unprotectStoredSecret(std::string_view stored) {
    if (stored.empty()) return std::nullopt;
    DWORD bytes = 0;
    if (!CryptStringToBinaryA(stored.data(), DWORD(stored.size()), CRYPT_STRING_BASE64,
                              nullptr, &bytes, nullptr, nullptr) || bytes == 0)
        return std::nullopt;
    std::vector<BYTE> blob(bytes);
    if (!CryptStringToBinaryA(stored.data(), DWORD(stored.size()), CRYPT_STRING_BASE64,
                              blob.data(), &bytes, nullptr, nullptr))
        return std::nullopt;
    DATA_BLOB in{bytes, blob.data()};
    DATA_BLOB out{};
    if (!CryptUnprotectData(&in, nullptr, nullptr, nullptr, nullptr,
                            CRYPTPROTECT_UI_FORBIDDEN, &out))
        return std::nullopt;
    std::string plain(reinterpret_cast<const char*>(out.pbData), out.cbData);
    SecureZeroMemory(out.pbData, out.cbData);
    LocalFree(out.pbData);
    return plain;
}

bool sendWolViaIptime(std::string_view routerAddress, std::string_view user,
                      std::string_view password, std::string_view mac,
                      std::string* errOut, int* statusOut) {
    auto fail = [&](const std::string& msg, int status) {
        if (errOut) *errOut = msg;
        if (statusOut) *statusOut = status;
        return false;
    };
    WolTarget probe;
    probe.mode = WolMode::Iptime;
    probe.address = trim(routerAddress);
    probe.routerUser = trim(user);
    probe.routerPassword = std::string(password);
    probe.mac = trim(mac);
    if (auto err = validateWolTarget(probe, false))
        return fail(*err, 400);
    const auto ep = parseRouterAddress(probe.address);
    if (!ep)
        return fail("공유기 주소가 올바르지 않습니다 (예: 192.168.0.1 또는 192.168.0.1:88).", 400);

    const std::wstring loginReferer =
        L"Referer: " + wideAscii(ep->origin) + L"/sess-bin/login_session.cgi\r\n";
    const HttpResult login = routerRequest(
        *ep, L"POST", L"/sess-bin/login_handler.cgi",
        iptimeLoginBody(probe.routerUser, probe.routerPassword), loginReferer);
    if (!login.ok)
        return fail("공유기에 연결하지 못했습니다 (" + probe.address +
                    "). 공유기와 같은 네트워크에 있는 기기에서 실행해야 하고, "
                    "공유기 주소와 관리 포트(예: 192.168.0.1:88)를 확인하세요. (오류 " +
                    std::to_string(login.error) + ")", 502);
    const auto session = extractIptimeSession(login.body);
    if (!session) {
        if (iptimeBodyMentionsCaptcha(login.body))
            return fail("공유기 로그인에 캡차가 켜져 있어 자동으로 로그인할 수 없습니다. "
                        "공유기 관리 페이지에서 로그인 캡차를 끄고 다시 시도하세요.", 400);
        return fail("공유기 로그인에 실패했습니다. 로그인 ID와 비밀번호를 확인하세요.", 401);
    }

    const std::wstring cookieHeaders =
        L"Cookie: efm_session_id=" + wideAscii(*session) + L"\r\n" +
        L"Referer: " + wideAscii(ep->origin) +
        L"/sess-bin/timepro.cgi?tmenu=iframe&smenu=expertconfwollist\r\n";
    // The wake form only acts on MACs registered in the router's WOL
    // list; check first so an unregistered MAC is a clear error
    // instead of a silent no-op.
    const HttpResult list = routerRequest(
        *ep, L"GET", L"/sess-bin/timepro.cgi?tmenu=iframe&smenu=expertconfwollist",
        "", cookieHeaders);
    if (!list.ok)
        return fail("공유기 WOL 목록을 읽지 못했습니다. 다시 시도하세요.", 502);
    std::string hyphen = *wol::normalizeMac(probe.mac);
    std::replace(hyphen.begin(), hyphen.end(), ':', '-');
    if (toLowerAscii(list.body).find(toLowerAscii(hyphen)) == std::string::npos)
        return fail("이 MAC 주소(" + hyphen + ")가 공유기 WOL 목록에 등록되어 있지 않습니다. "
                    "공유기 관리 페이지의 WOL 기능에서 먼저 등록하세요.", 400);

    const HttpResult wake = routerRequest(
        *ep, L"POST", L"/sess-bin/timepro.cgi", iptimeWakeBody(probe.mac), cookieHeaders);
    if (!wake.ok || wake.status >= 400)
        return fail("공유기에 깨우기 요청을 보내지 못했습니다 (HTTP " +
                    std::to_string(wake.status) + ").", 502);
    if (wake.body.find("login_handler") != std::string::npos ||
        wake.body.find("login_session") != std::string::npos)
        return fail("공유기 로그인 세션이 만료되어 깨우지 못했습니다. 다시 시도하세요.", 401);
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
        t.mode = item.str("mode") == "iptime" ? WolMode::Iptime : WolMode::Direct;
        t.address = trim(item.str("address"));
        t.routerUser = trim(item.str("routerUser"));
        if (auto plain = unprotectStoredSecret(item.str("routerPasswordDpapi")))
            t.routerPassword = *plain;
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
        if (!validateWolTarget(t, true)) {
            out.push_back(std::move(t));
        } else if (t.mode == WolMode::Iptime && !t.name.empty() && !t.address.empty() &&
                   !t.routerUser.empty() && wol::normalizeMac(t.mac)) {
            // Keep the entry when only the stored password could not be
            // decrypted (e.g. file copied from another PC/user): waking
            // asks for the password again instead of losing the entry.
            t.routerPassword.clear();
            out.push_back(std::move(t));
        }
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
            // An ipTIME entry whose stored password could not be
            // decrypted on this PC stays in the file (without a
            // password) so deleting/editing other entries still works.
            const bool keepWithoutPassword =
                t.mode == WolMode::Iptime && t.routerPassword.empty() &&
                !trim(t.name).empty() && !trim(t.address).empty() &&
                !trim(t.routerUser).empty() && wol::normalizeMac(trim(t.mac));
            if (!keepWithoutPassword) {
                if (errOut) *errOut = *err;
                return false;
            }
        }
    }
    auto doc = MutJsonDoc::object();
    auto arr = doc.root().addArr("targets");
    for (const auto& t : targets) {
        auto row = arr.pushObj();
        row.set("name", trim(t.name))
           .set("mode", t.mode == WolMode::Iptime ? "iptime" : "direct")
           .set("address", trim(t.address))
           // "port" (first entry port) stays for older versions reading
           // this file; "ports" is the full list. ipTIME entries have no
           // ports; 9 keeps the legacy field present.
           .set("port", t.ports.empty() ? 9 : t.ports.front())
           .set("mac", *wol::normalizeMac(trim(t.mac)));
        auto ports = row.addArr("ports");
        for (uint16_t port : t.ports) ports.push(int(port));
        if (t.mode == WolMode::Iptime) {
            row.set("routerUser", trim(t.routerUser));
            // Password only as a DPAPI-protected blob (this Windows
            // user on this PC); never plaintext in the file.
            row.set("routerPasswordDpapi",
                    t.routerPassword.empty() ? std::string()
                                             : protectSecretForStorage(t.routerPassword));
        }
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
        if (body.str("mode") == "iptime") {
            // Wake through the ipTIME router from this host (the host is
            // on the router's LAN; a browser cannot do this itself due
            // to CORS/mixed content). The router password arrives over
            // the authenticated session, is used for this one login,
            // and is never stored or logged here.
            std::string err;
            int status = 500;
            if (!sendWolViaIptime(body.str("address"), body.str("user"),
                                  body.str("password"), body.str("mac"),
                                  &err, &status)) {
                return replyError(res, err.empty() ? "공유기 경유 깨우기에 실패했습니다." : err, status);
            }
            auto out = MutJsonDoc::object();
            out.root().set("ok", true)
                      .set("mode", "iptime")
                      .set("mac", *wol::normalizeMac(trim(body.str("mac"))))
                      .set("address", trim(body.str("address")));
            return replyJson(res, out);
        }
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
