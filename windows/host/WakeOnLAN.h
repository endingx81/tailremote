#pragma once
#include <array>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace tv {

struct TailnetPeer;

struct LanInterface {
    std::string name;
    std::string mac;       // Uppercase XX:XX:XX:XX:XX:XX
    std::string ip;        // IPv4
    std::string broadcast; // Directed broadcast IPv4
    std::string subnet;    // CIDR e.g. 192.168.1.0/24

    bool operator==(const LanInterface&) const = default;
};

struct CachedPeerWol {
    std::string id;
    std::string name;
    std::string hostName;
    std::string dns;
    std::string deviceType;
    std::string mac;
    std::string ip;
    std::string broadcast;
    std::string subnet;
    std::vector<LanInterface> lan;
    int64_t updatedAt = 0;
    std::string deviceId;
};

struct WakeResult {
    bool ok = false;
    bool relayed = false;
    std::string mac;
    std::string via;
    std::string error;
    int httpStatus = 200;
};

namespace wol {

constexpr size_t kMagicPacketLength = 102;
constexpr uint16_t kWolPort = 9;

// UDP ports every wake sends the magic packet to: the two standard WoL
// ports 7 (echo) and 9 (discard), plus `extraPort` when a manual entry
// names a different port (e.g. the router's external forwarding port).
// Duplicates are removed, so the result has 2 or 3 entries; extraPort 0
// means none. Pure helper; unit-testable on any platform.
inline std::vector<uint16_t> wolPorts(uint16_t extraPort = 0) {
    std::vector<uint16_t> ports{7, kWolPort};
    if (extraPort != 0 && extraPort != 7 && extraPort != kWolPort)
        ports.push_back(extraPort);
    return ports;
}

// Same union for a manual entry with several ports (e.g. two router
// external forwarding ports, one to internal 7 and one to internal 9):
// always 7 and 9, plus every entry port, duplicates removed, order kept.
inline std::vector<uint16_t> wolPorts(const std::vector<uint16_t>& entryPorts) {
    std::vector<uint16_t> ports{7, kWolPort};
    for (uint16_t port : entryPorts) {
        if (port == 0) continue;
        bool seen = false;
        for (uint16_t p : ports) seen = seen || p == port;
        if (!seen) ports.push_back(port);
    }
    return ports;
}

// Parse a manual-entry port list: one port ("9") or several separated
// by commas ("40007, 40009"). Whitespace around items is ignored and
// duplicates are removed. On failure returns false and `errOut` (when
// given) names the offending value in Korean.
inline bool parseWolPorts(std::string_view text, std::vector<uint16_t>& out,
                          std::string* errOut = nullptr) {
    out.clear();
    auto fail = [&](const std::string& msg) {
        if (errOut) *errOut = msg;
        out.clear();
        return false;
    };
    size_t pos = 0;
    while (pos <= text.size()) {
        const size_t comma = text.find(',', pos);
        std::string_view item = text.substr(
            pos, comma == std::string_view::npos ? std::string_view::npos : comma - pos);
        while (!item.empty() && (item.front() == ' ' || item.front() == '\t')) item.remove_prefix(1);
        while (!item.empty() && (item.back() == ' ' || item.back() == '\t' ||
                                 item.back() == '\r' || item.back() == '\n'))
            item.remove_suffix(1);
        if (item.empty())
            return fail("포트를 입력하세요. 여러 개는 쉼표로 구분합니다 (예: 40007, 40009).");
        long value = 0;
        for (char c : item) {
            if (c < '0' || c > '9')
                return fail("포트 '" + std::string(item) +
                            "'이(가) 올바르지 않습니다. 1~65535 사이 숫자를 쉼표로 "
                            "구분해 입력하세요 (예: 40007, 40009).");
            value = value * 10 + (c - '0');
            if (value > 65535)
                return fail("포트 '" + std::string(item) +
                            "'이(가) 범위를 벗어났습니다. 포트는 1~65535 사이여야 합니다.");
        }
        if (value < 1)
            return fail("포트 '" + std::string(item) +
                        "'이(가) 범위를 벗어났습니다. 포트는 1~65535 사이여야 합니다.");
        const auto port = static_cast<uint16_t>(value);
        bool seen = false;
        for (uint16_t q : out) seen = seen || q == port;
        if (!seen) out.push_back(port);
        if (comma == std::string_view::npos) break;
        pos = comma + 1;
    }
    if (out.empty())
        return fail("포트를 입력하세요. 여러 개는 쉼표로 구분합니다 (예: 40007, 40009).");
    return true;
}

// Canonical display/storage text for a port list: "40007, 40009".
inline std::string formatWolPorts(const std::vector<uint16_t>& ports) {
    std::string text;
    for (uint16_t port : ports) {
        if (!text.empty()) text += ", ";
        text += std::to_string(port);
    }
    return text;
}

// Pure helpers (no Win32 dependency; unit-testable on any platform)
// Accepted MAC input formats (case-insensitive, surrounding whitespace
// ignored): colon 34:5A:60:05:92:C4, hyphen 34-5A-60-05-92-C4 (Windows
// ipconfig), plain 345A600592C4, Cisco dot 345a.6005.92c4. Mixed
// separators are rejected. normalizeMac returns the canonical stored
// form: uppercase colon-separated XX:XX:XX:XX:XX:XX.
inline constexpr const char* kInvalidMacMessage =
    "MAC 주소 형식이 올바르지 않습니다. 34:5A:60:05:92:C4, "
    "34-5A-60-05-92-C4, 345A600592C4, 345a.6005.92c4 중 한 가지 "
    "형식으로 입력하세요.";
bool parseMac(std::string_view raw, std::array<uint8_t, 6>& out);
std::string formatMac(const std::array<uint8_t, 6>& bytes);
std::optional<std::string> normalizeMac(std::string_view raw);
bool buildMagicPacket(std::string_view mac, std::array<uint8_t, kMagicPacketLength>& out);

bool parseIPv4(std::string_view ip, uint32_t& outHostOrder);
std::string formatIPv4(uint32_t hostOrder);
bool isValidBroadcastIPv4(std::string_view ip);
bool isAllowedLocalBroadcast(std::string_view ip, const std::vector<LanInterface>& localLans);
bool computeSubnet(uint32_t ipHostOrder, uint8_t prefixLength, uint32_t& networkOut, uint32_t& broadcastOut, std::string& cidrOut);
bool parseCIDR(std::string_view cidr, uint32_t& networkOut, uint32_t& maskOut, uint8_t& prefixOut);
bool ipInSubnet(std::string_view ip, std::string_view cidr);
bool subnetsMatch(std::string_view a, std::string_view b);
const LanInterface* findMatchingLan(const std::vector<LanInterface>& interfaces, std::string_view subnet, std::string_view ip = {});
bool matchesSubnet(const std::vector<LanInterface>& interfaces, std::string_view subnet, std::string_view ip = {});
std::vector<LanInterface> resolveInterfaces(std::string_view query, const CachedPeerWol* cached);

#ifdef _WIN32
using LocalWakeHook = bool (*)(std::string_view mac, std::string_view broadcast,
                               const std::vector<LanInterface>* localLans,
                               std::string* errOut, int* statusOut, void* ctx);
using RelayWakeHook = bool (*)(const std::string& dns, std::string_view mac, std::string_view broadcast,
                               std::string& viaOut, std::string& errOut, void* ctx);

std::vector<LanInterface> activeLanInterfaces();
bool sendMagicPacket(std::string_view mac, std::string_view broadcast, std::string* errOut = nullptr,
                     int* statusOut = nullptr, const std::vector<LanInterface>* localLans = nullptr);

std::vector<CachedPeerWol> loadCachedPeers();
void cacheOnlinePeers(const std::vector<TailnetPeer>& peers);
std::optional<CachedPeerWol> findCachedPeer(std::string_view query);

WakeResult wakeInterfaces(
    const std::vector<LanInterface>& interfaces,
    std::string_view broadcastOverride,
    const std::vector<TailnetPeer>& onlinePeers,
    std::string_view localDeviceName,
    const std::vector<LanInterface>* localLans = nullptr,
    LocalWakeHook localHook = nullptr,
    RelayWakeHook relayHook = nullptr,
    void* hookCtx = nullptr);
#endif

} // namespace wol
} // namespace tv
