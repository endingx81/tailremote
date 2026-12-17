#include "DirectNetwork.h"
#include <winsock2.h>
#include <iphlpapi.h>
#include <cstdio>

using namespace tv;

#define CHECK(cond)                                                          \
    do {                                                                     \
        if (!(cond)) {                                                       \
            std::fprintf(stderr, "FAIL: %s (%s:%d)\n", #cond, __FILE__, __LINE__); \
            return 1;                                                        \
        }                                                                    \
    } while (0)

int main() {
    // 1. Excluded IPv4 ranges (loopback, link-local, RFC 2544 benchmark/proxy TUN 198.18.0.0/15)
    CHECK(isExcludedDirectIPv4("127.0.0.1"));
    CHECK(isExcludedDirectIPv4("169.254.1.2"));
    CHECK(isExcludedDirectIPv4("198.18.0.1"));
    CHECK(isExcludedDirectIPv4("198.19.255.254"));

    CHECK(!isExcludedDirectIPv4("198.17.255.254"));
    CHECK(!isExcludedDirectIPv4("198.20.0.1"));
    CHECK(!isExcludedDirectIPv4("198.180.1.1"));
    CHECK(!isExcludedDirectIPv4("192.168.1.10"));
    CHECK(!isExcludedDirectIPv4("100.64.0.1"));

    // 2. Physical LAN ranks ahead of virtual Ethernet (VMnet1/VMnet8) and VPN
    DirectInterface vmnet1{"VMware Network Adapter VMnet1", "192.168.152.1", "LAN \xC2\xB7 192.168.152.1"};
    DirectInterface vmnet8{"VMware Network Adapter VMnet8", "192.168.248.1", "LAN \xC2\xB7 192.168.248.1"};
    DirectInterface vEthernet{"vEthernet (External)", "192.168.1.50", "LAN \xC2\xB7 192.168.1.50"};
    DirectInterface wlan{"WLAN", "192.168.1.20", "LAN \xC2\xB7 192.168.1.20"};
    DirectInterface isolatedEth{"Ethernet", "192.168.10.2", "LAN \xC2\xB7 192.168.10.2"};
    DirectInterface tailscale{"Tailscale", "100.64.0.1", "VPN \xC2\xB7 100.64.0.1"};
    DirectInterface priv{"Custom", "10.0.0.5", "Private \xC2\xB7 10.0.0.5"};
    DirectInterface other{"Other", "203.0.113.5", "Other \xC2\xB7 203.0.113.5"};

    int rWlanGw = directInterfaceRank(wlan, IF_TYPE_IEEE80211, true, true);
    int rEthNoGw = directInterfaceRank(isolatedEth, IF_TYPE_ETHERNET_CSMACD, true, false);
    int rVethGw = directInterfaceRank(vEthernet, IF_TYPE_ETHERNET_CSMACD, false, true);
    int rVmnet1 = directInterfaceRank(vmnet1, IF_TYPE_ETHERNET_CSMACD, false, false);
    int rVmnet8 = directInterfaceRank(vmnet8, IF_TYPE_ETHERNET_CSMACD, false, false);
    int rVpn = directInterfaceRank(tailscale, IF_TYPE_TUNNEL, false, false);
    int rPriv = directInterfaceRank(priv, IF_TYPE_OTHER, false, false);
    int rOther = directInterfaceRank(other, IF_TYPE_OTHER, false, false);

    CHECK(rWlanGw == 0);
    CHECK(rEthNoGw == 1);
    CHECK(rVethGw == 2);
    CHECK(rVmnet1 == 3);
    CHECK(rVmnet8 == 3);
    CHECK(rVpn == 4);
    CHECK(rPriv == 5);
    CHECK(rOther == 6);

    // Physical LAN with gateway < physical LAN without gateway < virtual LAN with gateway < VMnet < VPN < Private < Other
    CHECK(rWlanGw < rEthNoGw);
    CHECK(rEthNoGw < rVethGw);
    CHECK(rVethGw < rVmnet1);
    CHECK(rVmnet1 < rVpn);
    CHECK(rVpn < rPriv);
    CHECK(rPriv < rOther);

    // 3. Link-local IPv4 host resolution (RFC 3927 169.254.0.0/16)
    CHECK(isLinkLocalDirectIPv4("169.254.1.2"));
    CHECK(!isLinkLocalDirectIPv4("192.168.1.2"));

    DirectInterface llEth{"Ethernet", "169.254.10.20", "Ethernet \xC2\xB7 169.254.10.20"};
    DirectInterface llAlt{"Ethernet 2", "169.254.88.5", "Ethernet 2 \xC2\xB7 169.254.88.5"};
    const std::vector<DirectInterface> active{wlan};
    const std::vector<DirectInterface> emptyActive{};
    const std::vector<DirectInterface> linkLocal{llEth, llAlt};
    const std::vector<DirectInterface> emptyLinkLocal{};

    // Explicit local 169.254.x.x Host header matches active local link-local interface
    CHECK(resolveDirectHostIP("169.254.10.20:7444", "169.254.42.9", active, linkLocal) == "169.254.10.20");
    CHECK(resolveDirectHostIP("[::ffff:169.254.10.20]:7444", "::ffff:169.254.42.9", active, linkLocal) == "169.254.10.20");
    CHECK(resolveDirectHostIP("169.254.88.5:7444", "169.254.42.9", active, linkLocal) == "169.254.88.5");
    CHECK(resolveDirectHostIP("169.254.10.20:7444", "169.254.42.9", emptyActive, linkLocal) == "169.254.10.20");

    // Link-local peer with non-IP Host header resolves to local link-local interface (/24 preferred, then /16)
    CHECK(resolveDirectHostIP("host.local:7444", "169.254.88.99", active, linkLocal) == "169.254.88.5");
    CHECK(resolveDirectHostIP("host.local:7444", "::ffff:169.254.88.99", active, linkLocal) == "169.254.88.5");
    CHECK(resolveDirectHostIP("host.local:7444", "169.254.42.9", active, linkLocal) == "169.254.10.20");
    CHECK(resolveDirectHostIP("host.local:7444", "169.254.42.9", emptyActive, linkLocal) == "169.254.10.20");

    // Spoofed/non-local 169.254.x.x Host header is rejected
    CHECK(resolveDirectHostIP("169.254.99.99:7444", "192.168.1.55", active, linkLocal) == "192.168.1.20");
    CHECK(resolveDirectHostIP("169.254.99.99:7444", "192.168.1.55", emptyActive, linkLocal).empty());
    CHECK(resolveDirectHostIP("169.254.10.20:7444", "192.168.1.55", active, emptyLinkLocal) == "192.168.1.20");

    // Normal non-link-local requests never fall back to link-local interfaces
    CHECK(resolveDirectHostIP("192.168.1.20:7444", "192.168.1.55", active, linkLocal) == "192.168.1.20");
    CHECK(resolveDirectHostIP("host.local:7444", "192.168.1.55", emptyActive, linkLocal).empty());

    std::puts("test_direct_network: ALL PASSED");
    return 0;
}
