#pragma once
// Fork module: manual Wake-on-LAN targets.
//
// Entries (name/address/port/MAC) are stored on the client only:
// the web viewer keeps them in browser localStorage and the Windows
// panel keeps them in %LOCALAPPDATA%\TailRemote\wol-targets.json.
// The host never stores entries; it only sends a magic packet for
// the address/port/MAC parameters of an authenticated request.
// See FORK.md for the upstream-merge connection points.
#include "TailHTTP.h"
#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace tv::fork {

enum class WolMode { Direct, Iptime };

struct WolTarget {
    std::string name;
    std::string address; // Direct: host/DDNS/IP. Iptime: router address
    std::vector<uint16_t> ports{9}; // Direct only: one or more UDP ports
    std::string mac; // Canonical XX:XX:XX:XX:XX:XX (input formats: see wol::parseMac)
    // Iptime only. Stored on the client only; the panel file keeps the
    // password DPAPI-protected (see WolTargets.cpp), never plaintext.
    std::string routerUser;
    std::string routerPassword;
    WolMode mode = WolMode::Direct; // last: keeps aggregate init compatible
};

// Returns an error message when the target is invalid, std::nullopt when valid.
// `requireName` is for stored client entries; wake requests do not need a name.
std::optional<std::string> validateWolTarget(const WolTarget& target, bool requireName);

// Resolve `address` (IPv4) and send the magic packet to address:port a few
// times. On success `resolvedIpOut` (when given) receives the IPv4 used.
bool sendWolTarget(std::string_view address, const std::vector<uint16_t>& ports,
                   std::string_view mac, std::string* errOut = nullptr,
                   int* statusOut = nullptr, std::string* resolvedIpOut = nullptr);
bool sendWolTarget(std::string_view address, uint16_t port, std::string_view mac,
                   std::string* errOut = nullptr, int* statusOut = nullptr,
                   std::string* resolvedIpOut = nullptr);

// Wake through an ipTIME router's admin page (verified flow):
// POST /sess-bin/login_handler.cgi, take the session from the body's
// setCookie('<SESSION>') script (not a Set-Cookie header), then POST
// the WOL list form with wakeupchk=<hyphen MAC>&act=wake. The router
// itself sends the magic packet inside its LAN, so no port forwarding
// is needed, but this code must run on a device that can reach the
// router admin page (panel PC directly, or the connected host for the
// web viewer). The password is used for this one login and not stored
// by the host. Errors are Korean and distinguish login failure,
// captcha, missing session, and unregistered MAC.
bool sendWolViaIptime(std::string_view routerAddress, std::string_view user,
                      std::string_view password, std::string_view mac,
                      std::string* errOut = nullptr, int* statusOut = nullptr);

// Pure helpers for the ipTIME flow (unit-tested against a mock router).
std::string iptimeLoginBody(std::string_view user, std::string_view password);
std::string iptimeWakeBody(std::string_view mac); // hyphen MAC form
std::optional<std::string> extractIptimeSession(std::string_view loginBody);
bool iptimeBodyMentionsCaptcha(std::string_view body);
// DPAPI protect/unprotect for the panel-stored router password
// (base64 of the protected blob; empty string on failure).
std::string protectSecretForStorage(std::string_view plain);
std::optional<std::string> unprotectStoredSecret(std::string_view stored);

// Client-side entry storage for the Windows panel (this PC only).
std::wstring clientWolTargetsPath();
std::vector<WolTarget> loadClientWolTargets();
bool saveClientWolTargets(const std::vector<WolTarget>& targets, std::string* errOut = nullptr);

// POST /api/wake-target {address, ports:[..] (or legacy port), mac} for
// direct entries, or {mode:"iptime", address, user, password, mac} to
// wake through an ipTIME router from this host (password used once for
// the router login, never stored).
// Not an open route: remote callers need a valid remote-password session
// (enforced by the existing auth pre-routing); local panel calls pass via
// the existing local-access rule. Direct Network mode is rejected.
void registerWolTargetRoute(http::Server& srv, bool isDirect,
                            const std::function<bool(const http::Request&)>& local);

} // namespace tv::fork
