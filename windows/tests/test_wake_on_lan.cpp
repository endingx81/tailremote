#include "WakeOnLAN.h"
#include "fork/WolSetup.h"
#include "fork/WolTargets.h"
#ifdef _WIN32
#include "Tailnet.h"
#endif
#include <cstdio>
#include <cstdlib>
#include <string>
#include <thread>
#include <vector>
#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
#endif

using namespace tv;
using namespace tv::wol;

static int g_checks = 0;

#define CHECK(cond)                                                              \
    do {                                                                         \
        ++g_checks;                                                              \
        if (!(cond)) {                                                           \
            std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
            std::exit(1);                                                        \
        }                                                                        \
    } while (0)

int main() {
    // 1. Magic packet exact 102-byte format
    {
        std::array<uint8_t, kMagicPacketLength> pkt{};
        CHECK(buildMagicPacket("aa:bb:cc:11:22:33", pkt));
        for (size_t i = 0; i < 6; ++i) CHECK(pkt[i] == 0xFF);
        const std::array<uint8_t, 6> expected{0xAA, 0xBB, 0xCC, 0x11, 0x22, 0x33};
        for (size_t r = 0; r < 16; ++r) {
            for (size_t b = 0; b < 6; ++b) {
                CHECK(pkt[6 + r * 6 + b] == expected[b]);
            }
        }
    }

    // 2. MAC parsing: every accepted input format normalizes to the
    // canonical uppercase colon form; anything else is rejected.
    {
        CHECK(normalizeMac("00:11:22:aa:bb:cc") == "00:11:22:AA:BB:CC");
        std::array<uint8_t, 6> out{};
        CHECK(parseMac("DE:AD:BE:EF:01:23", out));
        CHECK(out[0] == 0xDE && out[5] == 0x23);

        // Colon, hyphen (Windows ipconfig), plain 12-digit, Cisco dot,
        // surrounding whitespace, and mixed case all mean the same MAC.
        const char* kCanonical = "34:5A:60:05:92:C4";
        CHECK(normalizeMac("34:5A:60:05:92:C4") == kCanonical);
        CHECK(normalizeMac("34-5A-60-05-92-C4") == kCanonical);
        CHECK(normalizeMac("345A600592C4") == kCanonical);
        CHECK(normalizeMac("345a.6005.92c4") == kCanonical);
        CHECK(normalizeMac("  34-5a-60-05-92-c4  ") == kCanonical);
        CHECK(normalizeMac("\t345A.6005.92C4\n") == kCanonical);
        CHECK(parseMac("AA-BB-CC-DD-EE-FF", out));
        CHECK(out[0] == 0xAA && out[5] == 0xFF);
        CHECK(parseMac("aabbccddeeff", out));
        CHECK(parseMac("aabb.ccdd.eeff", out));

        // Rejected: mixed separators, wrong groupings/lengths, non-hex,
        // inner whitespace, empty, all-zero and broadcast in any format.
        CHECK(!parseMac("34:5A-60:05:92:C4", out));
        CHECK(!parseMac("34-5A:60-05:92-C4", out));
        CHECK(!parseMac("345a.6005.92.c4", out));
        CHECK(!parseMac("34.5A.60.05.92.C4", out));
        CHECK(!parseMac("345A600592C", out));
        CHECK(!parseMac("345A600592C44", out));
        CHECK(!parseMac("AA:BB:CC:DD:EE", out));
        CHECK(!parseMac("AA:BB:CC:DD:EE:FF:00", out));
        CHECK(!parseMac("A:B:C:D:E:F", out));
        CHECK(!parseMac("GG:11:22:33:44:55", out));
        CHECK(!parseMac("34 5A 60 05 92 C4", out));
        CHECK(!parseMac("", out));
        CHECK(!parseMac("   ", out));
        CHECK(!parseMac("00:00:00:00:00:00", out));
        CHECK(!parseMac("00-00-00-00-00-00", out));
        CHECK(!parseMac("000000000000", out));
        CHECK(!parseMac("0000.0000.0000", out));
        CHECK(!parseMac("FF:FF:FF:FF:FF:FF", out));
        CHECK(!parseMac("ff-ff-ff-ff-ff-ff", out));
        CHECK(!parseMac("FFFFFFFFFFFF", out));
        CHECK(!parseMac("ffff.ffff.ffff", out));
        CHECK(!normalizeMac("34:5A:60:05:92").has_value());

        // Magic packet is identical whatever format was typed.
        std::array<uint8_t, kMagicPacketLength> pktColon{}, pktHyphen{};
        CHECK(buildMagicPacket("34:5A:60:05:92:C4", pktColon));
        CHECK(buildMagicPacket("34-5A-60-05-92-C4", pktHyphen));
        CHECK(pktColon == pktHyphen);
        std::array<uint8_t, kMagicPacketLength> pkt{};
        CHECK(!buildMagicPacket("invalid", pkt));
    }

    // 3. IPv4, broadcast, and subnet math
    {
        uint32_t ip = 0, net = 0, bcast = 0;
        std::string cidr;
        CHECK(parseIPv4("192.168.1.42", ip));
        CHECK(computeSubnet(ip, 24, net, bcast, cidr));
        CHECK(cidr == "192.168.1.0/24");
        CHECK(formatIPv4(bcast) == "192.168.1.255");

        CHECK(parseIPv4("10.0.4.130", ip));
        CHECK(computeSubnet(ip, 25, net, bcast, cidr));
        CHECK(cidr == "10.0.4.128/25");
        CHECK(formatIPv4(bcast) == "10.0.4.255");

        CHECK(!computeSubnet(ip, 0, net, bcast, cidr));
        CHECK(!computeSubnet(ip, 31, net, bcast, cidr));
        CHECK(!computeSubnet(ip, 32, net, bcast, cidr));

        CHECK(ipInSubnet("192.168.1.99", "192.168.1.0/24"));
        CHECK(!ipInSubnet("192.168.2.99", "192.168.1.0/24"));
        CHECK(subnetsMatch("192.168.1.0/24", "192.168.1.50/24"));
        CHECK(!subnetsMatch("192.168.1.0/24", "192.168.1.0/16"));

        CHECK(isValidBroadcastIPv4("192.168.1.255"));
        CHECK(isValidBroadcastIPv4("255.255.255.255"));
        CHECK(!isValidBroadcastIPv4("127.0.0.1"));
        CHECK(!isValidBroadcastIPv4("0.0.0.0"));
        CHECK(!isValidBroadcastIPv4("01.2.3.4"));
        CHECK(!isValidBroadcastIPv4("not-an-ip"));

        std::vector<LanInterface> lans{
            LanInterface{"Ethernet", "AA:11:22:33:44:55", "192.168.1.10", "192.168.1.255", "192.168.1.0/24"}
        };
        CHECK(matchesSubnet(lans, "192.168.1.0/24"));
        CHECK(matchesSubnet(lans, "", "192.168.1.77"));
        CHECK(!matchesSubnet(lans, "10.0.0.0/24", "10.0.0.5"));

        // Local broadcast whitelist
        CHECK(isAllowedLocalBroadcast("192.168.1.255", lans));
        CHECK(isAllowedLocalBroadcast("255.255.255.255", lans));
        CHECK(!isAllowedLocalBroadcast("8.8.8.8", lans));
        CHECK(!isAllowedLocalBroadcast("192.168.1.42", lans));
        CHECK(!isAllowedLocalBroadcast("10.0.0.255", lans));

        // Multi-homed explicit secondary MAC resolution
        CachedPeerWol cached;
        cached.id = "node-multi";
        cached.name = "Workstation";
        cached.mac = "11:22:33:44:55:01";
        cached.lan = {
            LanInterface{"Eth0", "11:22:33:44:55:01", "10.0.0.10", "10.0.0.255", "10.0.0.0/24"},
            LanInterface{"Eth1", "11:22:33:44:55:02", "192.168.2.10", "192.168.2.255", "192.168.2.0/24"}
        };
        auto resolvedSec = resolveInterfaces("11:22:33:44:55:02", &cached);
        CHECK(resolvedSec.size() == 1 && resolvedSec[0].mac == "11:22:33:44:55:02" && resolvedSec[0].broadcast == "192.168.2.255");
        auto resolvedAll = resolveInterfaces("Workstation", &cached);
        CHECK(resolvedAll.size() == 2);
    }

    // 4. Overlapping unequal prefixes: findMatchingLan & matchesSubnet
    {
        const LanInterface local25{"Eth0", "AA:11:22:33:44:01", "192.168.1.10", "192.168.1.127", "192.168.1.0/25"};
        const LanInterface local24{"Eth1", "AA:11:22:33:44:02", "192.168.1.11", "192.168.1.255", "192.168.1.0/24"};
        const std::vector<LanInterface> only25{local25};
        const std::vector<LanInterface> both{local25, local24};

        const auto* m1 = findMatchingLan(only25, "192.168.1.0/24", "192.168.1.50");
        CHECK(m1 != nullptr && m1->broadcast == "192.168.1.127");
        CHECK(findMatchingLan(only25, "192.168.1.0/24", "192.168.1.200") == nullptr);
        CHECK(!matchesSubnet(only25, "192.168.1.0/24", "192.168.1.200"));
        CHECK(findMatchingLan(only25, "192.168.1.0/24", "") == nullptr);
        CHECK(findMatchingLan(only25, "192.168.1.0/25", "") == &only25[0]);
        CHECK(findMatchingLan(only25, "192.168.1.0/25", "not-an-ip") == nullptr);
        CHECK(findMatchingLan(only25, "not-a-cidr", "") == nullptr);
        const auto* m2 = findMatchingLan(both, "192.168.1.0/24", "192.168.1.200");
        CHECK(m2 != nullptr && m2->broadcast == "192.168.1.255");
    }

#ifdef _WIN32
    // 5. wakeInterfaces local vs relay routing on unequal overlapping prefixes
    {
        struct Capture {
            int localCalls = 0;
            int relayCalls = 0;
            std::string mac;
            std::string bcast;
            std::string relayDns;
            size_t localLansCount = 0;
        };
        auto localHook = [](std::string_view mac, std::string_view broadcast,
                            const std::vector<LanInterface>* lans,
                            std::string*, int*, void* ctx) -> bool {
            auto* c = static_cast<Capture*>(ctx);
            ++c->localCalls;
            c->mac = std::string(mac);
            c->bcast = std::string(broadcast);
            c->localLansCount = lans ? lans->size() : 0;
            return true;
        };
        auto relayHook = [](const std::string& dns, std::string_view mac, std::string_view broadcast,
                            std::string& viaOut, std::string&, void* ctx) -> bool {
            auto* c = static_cast<Capture*>(ctx);
            ++c->relayCalls;
            c->relayDns = dns;
            c->mac = std::string(mac);
            c->bcast = std::string(broadcast);
            viaOut = "Relay Host";
            return true;
        };

        const LanInterface local25{"Eth0", "AA:11:22:33:44:01", "192.168.1.10", "192.168.1.127", "192.168.1.0/25"};
        const LanInterface local24{"Eth1", "AA:11:22:33:44:02", "192.168.1.11", "192.168.1.255", "192.168.1.0/24"};
        const std::vector<LanInterface> only25{local25};
        const std::vector<LanInterface> only24{local24};
        const std::vector<LanInterface> both{local25, local24};

        TailnetPeer relay24;
        relay24.id = "node-relay";
        relay24.name = "Relay Host";
        relay24.dns = "relay.tailnet.ts.net";
        relay24.available = true;
        relay24.lan = {local24};
        const std::vector<TailnetPeer> relays{relay24};

        const LanInterface targetIn25{"", "12:34:56:78:9A:01", "192.168.1.50", "192.168.1.255", "192.168.1.0/24"};
        const LanInterface targetOut25{"", "12:34:56:78:9A:02", "192.168.1.200", "192.168.1.255", "192.168.1.0/24"};
        const LanInterface target25On24{"", "12:34:56:78:9A:03", "192.168.1.50", "192.168.1.127", "192.168.1.0/25"};
        const LanInterface targetNoIP24{"", "12:34:56:78:9A:04", "", "192.168.1.255", "192.168.1.0/24"};
        const LanInterface targetNoIP25{"", "12:34:56:78:9A:05", "", "192.168.1.255", "192.168.1.0/25"};

        // Local /25 -> reachable .50 uses matched .127 broadcast and forwards snapshot
        Capture cap{};
        auto r1 = wakeInterfaces({targetIn25}, {}, relays, "PC", &only25, localHook, relayHook, &cap);
        CHECK(r1.ok && !r1.relayed && cap.localCalls == 1 && cap.relayCalls == 0);
        CHECK(cap.bcast == "192.168.1.127" && cap.localLansCount == 1);

        // Local /25 -> unreachable .200 relays with empty broadcast (omits cached .255)
        cap = {};
        auto r2 = wakeInterfaces({targetOut25}, {}, relays, "PC", &only25, localHook, relayHook, &cap);
        CHECK(r2.ok && r2.relayed && cap.localCalls == 0 && cap.relayCalls == 1);
        CHECK(cap.bcast.empty() && cap.relayDns == "relay.tailnet.ts.net");

        // Explicit broadcastOverride forwarded to relay when set
        cap = {};
        auto r3 = wakeInterfaces({targetOut25}, "192.168.1.255", relays, "PC", &only25, localHook, relayHook, &cap);
        CHECK(r3.ok && r3.relayed && cap.relayCalls == 1 && cap.bcast == "192.168.1.255");

        // Reverse overlap: local /24 -> target .50 (cached .127) uses .255
        cap = {};
        auto r4 = wakeInterfaces({target25On24}, {}, {}, "PC", &only24, localHook, relayHook, &cap);
        CHECK(r4.ok && !r4.relayed && cap.localCalls == 1 && cap.bcast == "192.168.1.255");

        // Absent IP: /24 relays with empty broadcast; /25 wakes locally with .127
        cap = {};
        auto r5a = wakeInterfaces({targetNoIP24}, {}, relays, "PC", &only25, localHook, relayHook, &cap);
        CHECK(r5a.ok && r5a.relayed && cap.bcast.empty());
        cap = {};
        auto r5b = wakeInterfaces({targetNoIP25}, {}, {}, "PC", &only25, localHook, relayHook, &cap);
        CHECK(r5b.ok && !r5b.relayed && cap.bcast == "192.168.1.127");

        // Multiple local interfaces: .200 skips /25 and wakes on /24 with .255
        cap = {};
        auto r6 = wakeInterfaces({targetOut25}, {}, {}, "PC", &both, localHook, relayHook, &cap);
        CHECK(r6.ok && !r6.relayed && cap.localCalls == 1 && cap.bcast == "192.168.1.255");

        // Foreign explicit override on local wake fails with HTTP 400 via default sendMagicPacket without relay fallthrough
        cap = {};
        auto r7 = wakeInterfaces({targetIn25}, "192.168.1.255", relays, "PC", &only25, nullptr, relayHook, &cap);
        CHECK(!r7.ok && r7.httpStatus == 400 && cap.relayCalls == 0);
    }
#endif

    // Wake send ports: always both standard WoL ports 7 and 9, plus a
    // manual entry port when it differs; duplicates removed.
    {
        CHECK(wolPorts() == std::vector<uint16_t>({7, 9}));
        CHECK(wolPorts(0) == std::vector<uint16_t>({7, 9}));
        CHECK(wolPorts(7) == std::vector<uint16_t>({7, 9}));
        CHECK(wolPorts(9) == std::vector<uint16_t>({7, 9}));
        CHECK(wolPorts(40009) == std::vector<uint16_t>({7, 9, 40009}));
        CHECK(wolPorts(1) == std::vector<uint16_t>({7, 9, 1}));
        CHECK(wolPorts(65535) == std::vector<uint16_t>({7, 9, 65535}));
        // Entry port list union: 7 + 9 + every entry port, deduped.
        CHECK(wolPorts(std::vector<uint16_t>{40007, 40009}) ==
              std::vector<uint16_t>({7, 9, 40007, 40009}));
        CHECK(wolPorts(std::vector<uint16_t>{9, 40009, 7}) ==
              std::vector<uint16_t>({7, 9, 40009}));
        CHECK(wolPorts(std::vector<uint16_t>{}) == std::vector<uint16_t>({7, 9}));
        // Port list parsing: single, comma list, spaces, duplicates.
        std::vector<uint16_t> parsed;
        std::string parseErr;
        CHECK(parseWolPorts("9", parsed, &parseErr) &&
              parsed == std::vector<uint16_t>({9}));
        CHECK(parseWolPorts("40007, 40009", parsed, &parseErr) &&
              parsed == std::vector<uint16_t>({40007, 40009}));
        CHECK(parseWolPorts(" 40007 ,40009, 40007 ", parsed, &parseErr) &&
              parsed == std::vector<uint16_t>({40007, 40009}));
        CHECK(formatWolPorts(parsed) == "40007, 40009");
        // Invalid values name the offending item.
        CHECK(!parseWolPorts("", parsed, &parseErr) && !parseErr.empty());
        CHECK(!parseWolPorts("40007,,40009", parsed, &parseErr));
        CHECK(!parseWolPorts("abc", parsed, &parseErr) &&
              parseErr.find("abc") != std::string::npos);
        CHECK(!parseWolPorts("40007, 70000", parsed, &parseErr) &&
              parseErr.find("70000") != std::string::npos);
        CHECK(!parseWolPorts("0", parsed, &parseErr) &&
              parseErr.find("0") != std::string::npos);
        CHECK(!parseWolPorts("-9", parsed, &parseErr));
    }

    // Fork manual WoL targets: validation + direct send (client-stored entries)
    {
        fork::WolTarget good{"Home PC", "example.iptime.org", {9}, "AA:BB:CC:11:22:33"};
        CHECK(!fork::validateWolTarget(good, true));
        fork::WolTarget noName{"", "192.168.0.255", {9}, "AA:BB:CC:11:22:33"};
        CHECK(fork::validateWolTarget(noName, true).has_value());
        CHECK(!fork::validateWolTarget(noName, false));
        fork::WolTarget badAddr{"x", "bad host!", {9}, "AA:BB:CC:11:22:33"};
        CHECK(fork::validateWolTarget(badAddr, true).has_value());
        fork::WolTarget emptyAddr{"x", "  ", {9}, "AA:BB:CC:11:22:33"};
        CHECK(fork::validateWolTarget(emptyAddr, true).has_value());
        fork::WolTarget badPort{"x", "192.168.0.255", {0}, "AA:BB:CC:11:22:33"};
        CHECK(fork::validateWolTarget(badPort, true).has_value());
        fork::WolTarget multiPort{"x", "192.168.0.255", {40007, 40009}, "AA:BB:CC:11:22:33"};
        CHECK(!fork::validateWolTarget(multiPort, true));
        fork::WolTarget noPorts{"x", "192.168.0.255", {}, "AA:BB:CC:11:22:33"};
        CHECK(fork::validateWolTarget(noPorts, true).has_value());
        // Every accepted MAC format validates as a stored entry.
        for (const char* mac : {"34:5A:60:05:92:C4", "34-5A-60-05-92-C4",
                                "345A600592C4", "345a.6005.92c4",
                                " 34-5a-60-05-92-c4 "}) {
            fork::WolTarget entry{"x", "192.168.0.255", {9}, mac};
            CHECK(!fork::validateWolTarget(entry, true));
        }
        fork::WolTarget badMac{"x", "192.168.0.255", {9}, "34:5A-60:05:92:C4"};
        auto badMacErr = fork::validateWolTarget(badMac, true);
        CHECK(badMacErr.has_value());
        // The error names the accepted formats (Korean guidance).
        CHECK(badMacErr->find("34-5A-60-05-92-C4") != std::string::npos);
        CHECK(badMacErr->find("345a.6005.92c4") != std::string::npos);

        std::string err, resolved;
        int status = 0;
        CHECK(fork::sendWolTarget("127.0.0.1", 9, "AA:BB:CC:11:22:33", &err, &status, &resolved));
        CHECK(resolved == "127.0.0.1");
        // Direct send accepts the ipconfig hyphen form too.
        CHECK(fork::sendWolTarget("127.0.0.1", 9, "34-5A-60-05-92-C4", &err, &status, &resolved));
        CHECK(!fork::sendWolTarget("127.0.0.1", 9, "not-a-mac", &err, &status));
        CHECK(status == 400 && err.find("34-5A-60-05-92-C4") != std::string::npos);
        CHECK(!fork::sendWolTarget("no-such-host.invalid", 9, "AA:BB:CC:11:22:33", &err, &status));
        CHECK(status == 400 && !err.empty());
        CHECK(!fork::sendWolTarget("127.0.0.1", 0, "AA:BB:CC:11:22:33", &err, &status));
        CHECK(status == 400);
        // Multi-port send (7 + 9 + both entry ports) to loopback.
        CHECK(fork::sendWolTarget("127.0.0.1", std::vector<uint16_t>{40007, 40009},
                                  "AA:BB:CC:11:22:33", &err, &status, &resolved));
        CHECK(!fork::sendWolTarget("127.0.0.1", std::vector<uint16_t>{},
                                   "AA:BB:CC:11:22:33", &err, &status));
    }


    // Fork WoL setup: script generation + wake_armed parsing (no system changes)
    {
        CHECK(fork::psQuote(L"Ethernet") == L"'Ethernet'");
        CHECK(fork::psQuote(L"O'Brien") == L"'O''Brien'");
        std::wstring on = fork::buildWolSetupScript(L"Ethernet", L"Realtek Gaming 2.5GbE",
                                                    true, L"C:\\Temp\\r.txt");
        CHECK(on.find(L"Set-NetAdapterAdvancedProperty -Name 'Ethernet'") != std::wstring::npos);
        CHECK(on.find(L"*WakeOnMagicPacket") != std::wstring::npos);
        CHECK(on.find(L"-RegistryValue '1'") != std::wstring::npos);
        CHECK(on.find(L"powercfg.exe /deviceenablewake 'Realtek Gaming 2.5GbE'") !=
              std::wstring::npos);
        CHECK(on.find(L"HiberbootEnabled -Value 0") != std::wstring::npos);
        CHECK(on.find(L"Out-File -FilePath 'C:\\Temp\\r.txt'") != std::wstring::npos);
        // Registry fallback when the driver does not expose the CIM
        // property (Microsoft inbox driver): match the class instance by
        // GUID, write only Ndi-registered keys as supported, and report
        // WARN (not OK) when no keyword is registered.
        std::wstring fb = fork::buildWolSetupScript(
            L"Ethernet", L"Realtek PCIe GbE Family Controller", true, L"C:\\Temp\\r.txt",
            L"{11111111-2222-3333-4444-555555555555}");
        CHECK(fb.find(L"NetCfgInstanceId -eq '{11111111-2222-3333-4444-555555555555}'") !=
              std::wstring::npos);
        CHECK(fb.find(L"Ndi\\params\\") != std::wstring::npos);
        CHECK(fb.find(L"S5WakeOnLan") != std::wstring::npos);
        CHECK(fb.find(L"WARN|magic|driver-not-exposed") != std::wstring::npos);
        CHECK(fb.find(L"OK|magic|registry fallback") != std::wstring::npos);
        CHECK(fb.find(L"FAIL|magic|") != std::wstring::npos);
        std::wstring off = fork::buildWolSetupScript(L"Ethernet", L"Realtek Gaming 2.5GbE",
                                                     false, L"C:\\Temp\\r.txt");
        CHECK(off.find(L"-RegistryValue '0'") != std::wstring::npos);
        CHECK(off.find(L"/devicedisablewake") != std::wstring::npos);
        CHECK(off.find(L"HiberbootEnabled -Value 1") != std::wstring::npos);

        std::wstring armed = L"Realtek Gaming 2.5GbE Family Controller\r\n"
                             L"HID-compliant mouse\r\n";
        CHECK(fork::wakeArmedLists(armed, L"Realtek Gaming 2.5GbE Family Controller"));
        CHECK(fork::wakeArmedLists(armed, L"realtek gaming 2.5gbe family controller"));
        CHECK(!fork::wakeArmedLists(armed, L"Realtek Gaming 2.5GbE"));
        CHECK(!fork::wakeArmedLists(armed, L""));
        CHECK(!fork::wakeArmedLists(L"", L"Realtek Gaming 2.5GbE Family Controller"));
    }


        // Read-only status query against this machine (changes nothing).
        fork::WolSetupStatus status = fork::queryWolSetupStatus();
        std::printf("wol setup: fastStartup=%d adapters=%zu error=%ls\n", status.fastStartup,
                    status.adapters.size(), status.error.c_str());
        for (const auto &a : status.adapters)
            std::printf("  %ls | %ls | %ls up=%d magic=%d armedKnown=%d armed=%d note=%ls\n",
                        a.friendlyName.c_str(), a.description.c_str(), a.mac.c_str(),
                        a.up ? 1 : 0, a.magicPacket, a.wakeArmedKnown ? 1 : 0,
                        a.wakeArmed ? 1 : 0, a.note.c_str());

    // Fork ipTIME-only wake: form bodies, session extraction, captcha
    // detection, DPAPI storage, and the full login -> list -> wake flow
    // against a mock router (no real router is contacted).
    {
        CHECK(fork::iptimeLoginBody("admin", "p@ss word") ==
              "init_status=1&captcha_on=0&captcha_file=&username=admin&passwd=p%40ss+word");
        CHECK(fork::iptimeWakeBody("34:5a:60:05:92:c4") ==
              "tmenu=iframe&smenu=expertconfwollist&nomore=0&"
              "wakeupchk=34-5A-60-05-92-C4&act=wake");
        auto session = fork::extractIptimeSession(
            "<script>setCookie('ABC123session');location.href='/';</script>");
        CHECK(session && *session == "ABC123session");
        // Real router response: the setCookie definition (unquoted
        // parameter) comes before the quoted call (v2.5.19 regression).
        auto realShape = fork::extractIptimeSession(
            "<script>function setCookie(session_id) {"
            "document.cookie=\"efm_session_id=\"+session_id; }"
            "setCookie('REALSESSION7');</script>");
        CHECK(realShape && *realShape == "REALSESSION7");
        auto doubleQuoted = fork::extractIptimeSession(
            "function setCookie(session_id) {} setCookie(\"DQSESSION8\");");
        CHECK(doubleQuoted && *doubleQuoted == "DQSESSION8");
        CHECK(!fork::extractIptimeSession(
            "function setCookie(session_id) { return session_id; }"));
        CHECK(!fork::extractIptimeSession("<html>login failed</html>"));
        CHECK(!fork::extractIptimeSession("setCookie('')"));
        CHECK(fork::iptimeBodyMentionsCaptcha("captcha_on=1&captcha_file=abc.jpg"));
        CHECK(fork::iptimeBodyMentionsCaptcha("var captcha_file='xyz.png';"));
        CHECK(!fork::iptimeBodyMentionsCaptcha("captcha_on=0&captcha_file="));

        // Entry validation per mode.
        fork::WolTarget ip;
        ip.name = "pc";
        ip.mode = fork::WolMode::Iptime;
        ip.address = "192.168.0.1:88";
        ip.routerUser = "admin";
        ip.routerPassword = "secret";
        ip.mac = "34-5A-60-05-92-C4";
        CHECK(!fork::validateWolTarget(ip, true));
        ip.routerPassword.clear();
        CHECK(fork::validateWolTarget(ip, true).has_value());
        ip.routerPassword = "secret";
        ip.address = "192.168.0.1:99999";
        CHECK(fork::validateWolTarget(ip, true).has_value());
        ip.address = "http://192.168.0.1:88";
        CHECK(!fork::validateWolTarget(ip, true));

        // DPAPI round-trip: stored form is not the plaintext.
        const std::string stored = fork::protectSecretForStorage("secret-pw");
        CHECK(!stored.empty());
        CHECK(stored.find("secret-pw") == std::string::npos);
        auto plain = fork::unprotectStoredSecret(stored);
        CHECK(plain && *plain == "secret-pw");
        CHECK(!fork::unprotectStoredSecret("not-base64!!"));
        CHECK(!fork::unprotectStoredSecret(""));

#ifdef _WIN32
        // Mock ipTIME router on loopback: records each request and
        // answers like the verified real flow.
        WSADATA wsa{};
        CHECK(WSAStartup(MAKEWORD(2, 2), &wsa) == 0);
        SOCKET listener = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
        CHECK(listener != INVALID_SOCKET);
        sockaddr_in addr{};
        addr.sin_family = AF_INET;
        addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        addr.sin_port = 0;
        CHECK(bind(listener, reinterpret_cast<sockaddr*>(&addr), sizeof addr) == 0);
        int addrLen = sizeof addr;
        CHECK(getsockname(listener, reinterpret_cast<sockaddr*>(&addr), &addrLen) == 0);
        const int mockPort = ntohs(addr.sin_port);
        CHECK(listen(listener, 4) == 0);
        std::vector<std::string> requests;
        std::thread server([&] {
            for (int i = 0; i < 3; ++i) {
                SOCKET conn = accept(listener, nullptr, nullptr);
                if (conn == INVALID_SOCKET) return;
                std::string req;
                char buf[4096];
                size_t bodyAt = std::string::npos;
                size_t bodyLen = 0;
                for (;;) {
                    const int n = recv(conn, buf, sizeof buf, 0);
                    if (n <= 0) break;
                    req.append(buf, size_t(n));
                    if (bodyAt == std::string::npos) {
                        bodyAt = req.find("\r\n\r\n");
                        if (bodyAt != std::string::npos) {
                            bodyAt += 4;
                            const size_t cl = req.find("Content-Length:");
                            if (cl != std::string::npos)
                                bodyLen = size_t(std::atoi(req.c_str() + cl + 15));
                        }
                    }
                    if (bodyAt != std::string::npos && req.size() >= bodyAt + bodyLen)
                        break;
                }
                requests.push_back(req);
                std::string body;
                if (req.find("login_handler.cgi") != std::string::npos)
                    body =
                        "<script>function setCookie(session_id) {"
                        "document.cookie=\"efm_session_id=\"+session_id; }"
                        "setCookie('MOCKSESSION42');</script>";
                else if (req.find("GET /sess-bin/timepro.cgi") != std::string::npos)
                    body = "<html>34-5A-60-05-92-C4 registered</html>";
                else
                    body = "<html>wake sent</html>";
                const std::string response =
                    "HTTP/1.1 200 OK\r\nContent-Type: text/html\r\nContent-Length: " +
                    std::to_string(body.size()) + "\r\nConnection: close\r\n\r\n" + body;
                send(conn, response.data(), int(response.size()), 0);
                closesocket(conn);
            }
        });
        std::string err;
        int status = 0;
        const std::string router = "127.0.0.1:" + std::to_string(mockPort);
        CHECK(fork::sendWolViaIptime(router, "admin", "secret", "34:5A:60:05:92:C4",
                                     &err, &status));
        server.join();
        closesocket(listener);
        WSACleanup();
        CHECK(requests.size() == 3);
        // 1) Login POST with the verified form + Referer.
        CHECK(requests[0].find("POST /sess-bin/login_handler.cgi") == 0);
        CHECK(requests[0].find("init_status=1&captcha_on=0&captcha_file=&username=admin&passwd=secret") != std::string::npos);
        CHECK(requests[0].find("Referer: http://127.0.0.1:") != std::string::npos);
        CHECK(requests[0].find("/sess-bin/login_session.cgi") != std::string::npos);
        // 2) WOL list GET with the session cookie from setCookie().
        CHECK(requests[1].find("GET /sess-bin/timepro.cgi?tmenu=iframe&smenu=expertconfwollist") == 0);
        CHECK(requests[1].find("Cookie: efm_session_id=MOCKSESSION42") != std::string::npos);
        // 3) Wake POST with hyphen MAC + act=wake, same cookie/Referer.
        CHECK(requests[2].find("POST /sess-bin/timepro.cgi") == 0);
        CHECK(requests[2].find("wakeupchk=34-5A-60-05-92-C4&act=wake") != std::string::npos);
        CHECK(requests[2].find("Cookie: efm_session_id=MOCKSESSION42") != std::string::npos);
        CHECK(requests[2].find("smenu=expertconfwollist") != std::string::npos);
#endif
    }

    std::printf("test_wake_on_lan: ALL %d CHECKS PASSED\n", g_checks);
    return 0;
}
