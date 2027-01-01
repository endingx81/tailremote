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

struct WolTarget {
    std::string name;
    std::string address; // Host name, DDNS name, or IPv4 address
    std::vector<uint16_t> ports{9}; // one or more UDP ports
    std::string mac; // Canonical XX:XX:XX:XX:XX:XX (input formats: see wol::parseMac)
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

// Client-side entry storage for the Windows panel (this PC only).
std::wstring clientWolTargetsPath();
std::vector<WolTarget> loadClientWolTargets();
bool saveClientWolTargets(const std::vector<WolTarget>& targets, std::string* errOut = nullptr);

// POST /api/wake-target {address, ports:[..] (or legacy port), mac}
// Not an open route: remote callers need a valid remote-password session
// (enforced by the existing auth pre-routing); local panel calls pass via
// the existing local-access rule. Direct Network mode is rejected.
void registerWolTargetRoute(http::Server& srv, bool isDirect,
                            const std::function<bool(const http::Request&)>& local);

} // namespace tv::fork
