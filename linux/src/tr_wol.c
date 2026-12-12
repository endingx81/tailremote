#include "tr_wol.h"
#include "tr_json.h"
#include "tr_settings.h"

#include <arpa/inet.h>
#include <ctype.h>
#include <dlfcn.h>
#include <errno.h>
#include <ifaddrs.h>
#include <limits.h>
#include <net/if.h>
#include <netinet/in.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

static int hex_nibble(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

bool tr_wol_parse_mac(const char *raw, uint8_t out[6]) {
    if (!raw || !out) return false;
    if (strlen(raw) != 17) return false;

    uint8_t mac[6];
    bool all_zero = true;
    bool all_ff = true;

    for (int i = 0; i < 6; ++i) {
        if (i > 0 && raw[i * 3 - 1] != ':') return false;
        int hi = hex_nibble(raw[i * 3]);
        int lo = hex_nibble(raw[i * 3 + 1]);
        if (hi < 0 || lo < 0) return false;
        mac[i] = (uint8_t)((hi << 4) | lo);
        if (mac[i] != 0x00) all_zero = false;
        if (mac[i] != 0xFF) all_ff = false;
    }

    if (all_zero || all_ff) return false;
    memcpy(out, mac, 6);
    return true;
}

bool tr_wol_normalize_mac(const char *raw, char out[18]) {
    uint8_t mac[6];
    if (!out || !tr_wol_parse_mac(raw, mac)) return false;
    snprintf(out, 18, "%02X:%02X:%02X:%02X:%02X:%02X",
             mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
    return true;
}

bool tr_wol_build_magic_packet(const char *mac_str, uint8_t out[TR_WOL_MAGIC_PACKET_LEN]) {
    uint8_t mac[6];
    if (!out || !tr_wol_parse_mac(mac_str, mac)) return false;
    memset(out, 0xFF, 6);
    for (int i = 0; i < 16; ++i) {
        memcpy(out + 6 + (size_t)i * 6, mac, 6);
    }
    return true;
}

void tr_wol_format_ipv4(uint32_t ip_host_order, char out[16]) {
    if (!out) return;
    snprintf(out, 16, "%u.%u.%u.%u",
             (ip_host_order >> 24) & 0xFFu,
             (ip_host_order >> 16) & 0xFFu,
             (ip_host_order >> 8) & 0xFFu,
             ip_host_order & 0xFFu);
}

bool tr_wol_parse_ipv4(const char *ip, uint32_t *out_host_order) {
    if (!ip || !ip[0]) return false;
    struct in_addr addr;
    if (inet_pton(AF_INET, ip, &addr) != 1) return false;
    uint32_t val = ntohl(addr.s_addr);
    char canonical[16];
    tr_wol_format_ipv4(val, canonical);
    if (strcmp(canonical, ip) != 0) return false;
    if (out_host_order) *out_host_order = val;
    return true;
}

bool tr_wol_compute_subnet(uint32_t ip, uint32_t mask,
                           uint32_t *out_network, uint32_t *out_broadcast,
                           int *out_prefix, char cidr_out[20]) {
    int prefix = 0;
    for (uint32_t m = mask; m != 0; m &= (m - 1)) {
        prefix++;
    }
    if (prefix < 1 || prefix > 30) return false;
    uint32_t expected_mask = (~0u) << (32 - prefix);
    if (mask != expected_mask) return false;

    uint32_t network = ip & mask;
    uint32_t broadcast = network | ~mask;

    if (out_network) *out_network = network;
    if (out_broadcast) *out_broadcast = broadcast;
    if (out_prefix) *out_prefix = prefix;
    if (cidr_out) {
        char net_str[16];
        tr_wol_format_ipv4(network, net_str);
        snprintf(cidr_out, 20, "%s/%d", net_str, prefix);
    }
    return true;
}

bool tr_wol_parse_cidr(const char *cidr, uint32_t *out_network,
                       uint32_t *out_mask, int *out_prefix) {
    if (!cidr || !cidr[0]) return false;
    const char *slash = strchr(cidr, '/');
    if (!slash || slash == cidr || !slash[1] || strchr(slash + 1, '/') != NULL) return false;

    size_t ip_len = (size_t)(slash - cidr);
    if (ip_len >= 16) return false;
    char ip_buf[16];
    memcpy(ip_buf, cidr, ip_len);
    ip_buf[ip_len] = '\0';

    uint32_t ip = 0;
    if (!tr_wol_parse_ipv4(ip_buf, &ip)) return false;

    int prefix = 0;
    for (const char *p = slash + 1; *p; ++p) {
        if (*p < '0' || *p > '9' || prefix > 30) return false;
        prefix = prefix * 10 + (*p - '0');
    }
    if (prefix < 1 || prefix > 30) return false;

    uint32_t mask = (~0u) << (32 - prefix);
    if (out_network) *out_network = ip & mask;
    if (out_mask) *out_mask = mask;
    if (out_prefix) *out_prefix = prefix;
    return true;
}

bool tr_wol_ip_in_subnet(const char *ip, const char *cidr) {
    uint32_t addr = 0, net = 0, mask = 0;
    if (!tr_wol_parse_ipv4(ip, &addr)) return false;
    if (!tr_wol_parse_cidr(cidr, &net, &mask, NULL)) return false;
    return (addr & mask) == net;
}

bool tr_wol_subnets_match(const char *a, const char *b) {
    uint32_t net_a = 0, net_b = 0;
    int pref_a = 0, pref_b = 0;
    if (!tr_wol_parse_cidr(a, &net_a, NULL, &pref_a)) return false;
    if (!tr_wol_parse_cidr(b, &net_b, NULL, &pref_b)) return false;
    return net_a == net_b && pref_a == pref_b;
}

static int64_t wol_now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000LL + (int64_t)(ts.tv_nsec / 1000000L);
}

static const tr_lan_iface_t *find_matching_lan(const tr_lan_iface_t *ifaces, size_t count,
                                               const char *subnet, const char *ip) {
    if (!ifaces || count == 0) return NULL;
    bool has_sub = (subnet && subnet[0] != '\0');
    bool has_ip = (ip && ip[0] != '\0');
    if (!has_sub && !has_ip) return NULL;

    for (size_t i = 0; i < count; ++i) {
        const tr_lan_iface_t *l = &ifaces[i];
        if (!l->subnet[0]) continue;
        if (has_ip) {
            if (tr_wol_ip_in_subnet(ip, l->subnet)) return l;
        } else if (has_sub) {
            if (tr_wol_subnets_match(l->subnet, subnet)) return l;
        }
    }
    return NULL;
}

bool tr_wol_matches_subnet(const tr_lan_iface_t *ifaces, size_t count,
                           const char *subnet, const char *ip) {
    return find_matching_lan(ifaces, count, subnet, ip) != NULL;
}

bool tr_wol_is_valid_broadcast_ipv4(const char *ip) {
    uint32_t addr = 0;
    if (!tr_wol_parse_ipv4(ip, &addr)) return false;
    return addr != 0 && ((addr >> 24) & 0xFFu) != 127u;
}

bool tr_wol_is_allowed_local_broadcast(const char *ip,
                                       const tr_lan_iface_t *lans, size_t lan_count) {
    if (!tr_wol_is_valid_broadcast_ipv4(ip)) return false;
    if (strcmp(ip, "255.255.255.255") == 0) return true;
    if (!lans) return false;
    for (size_t i = 0; i < lan_count; ++i) {
        if (strcmp(lans[i].broadcast, ip) == 0) return true;
    }
    return false;
}

static bool is_excluded_iface_name(const char *name) {
    static const char *const k_prefixes[] = {
        "lo", "tailscale", "utun", "wg", "zt", "tun", "tap",
        "docker", "br-", "veth", "virbr", "podman", "cni",
        "flannel", "cali", "cilium", "kube", "bridge",
        "dummy", "sit", "ip6tnl", "gre", "ppp", NULL
    };
    if (!name || !name[0]) return true;
    for (size_t i = 0; k_prefixes[i]; ++i) {
        size_t n = strlen(k_prefixes[i]);
        if (strncmp(name, k_prefixes[i], n) == 0) return true;
    }
    return false;
}

static bool read_sysfs_mac(const char *ifname, char mac_out[18]) {
    if (!ifname || !ifname[0] || strchr(ifname, '/') != NULL) return false;
    char path[128];
    int n = snprintf(path, sizeof(path), "/sys/class/net/%s/address", ifname);
    if (n <= 0 || (size_t)n >= sizeof(path)) return false;

    FILE *f = fopen(path, "r");
    if (!f) return false;
    char buf[64];
    bool ok = (fgets(buf, sizeof(buf), f) != NULL);
    fclose(f);
    if (!ok) return false;

    size_t len = strlen(buf);
    while (len > 0 && isspace((unsigned char)buf[len - 1])) {
        buf[--len] = '\0';
    }

    uint8_t raw[6];
    if (!tr_wol_parse_mac(buf, raw)) return false;
    if ((raw[0] & 0x01u) != 0) return false;
    return tr_wol_normalize_mac(buf, mac_out);
}

typedef struct {
    tr_lan_iface_t iface;
    int rank;
} ranked_iface_t;

static int cmp_ranked_iface(const void *a, const void *b) {
    const ranked_iface_t *lhs = (const ranked_iface_t *)a;
    const ranked_iface_t *rhs = (const ranked_iface_t *)b;
    if (lhs->rank != rhs->rank) return lhs->rank < rhs->rank ? -1 : 1;
    int c = strcmp(lhs->iface.name, rhs->iface.name);
    if (c != 0) return c;
    return strcmp(lhs->iface.ip, rhs->iface.ip);
}

size_t tr_wol_active_lan_interfaces(tr_lan_iface_t *out, size_t cap) {
    if (!out || cap == 0) return 0;

    struct ifaddrs *ifap = NULL;
    if (getifaddrs(&ifap) != 0 || !ifap) return 0;

    ranked_iface_t items[32];
    size_t count = 0;

    for (struct ifaddrs *cur = ifap; cur != NULL && count < 32; cur = cur->ifa_next) {
        if (!cur->ifa_name || !cur->ifa_addr || !cur->ifa_netmask) continue;
        if (cur->ifa_addr->sa_family != AF_INET || cur->ifa_netmask->sa_family != AF_INET) continue;

        unsigned int flags = cur->ifa_flags;
        if ((flags & (IFF_UP | IFF_RUNNING)) != (IFF_UP | IFF_RUNNING)) continue;
        if ((flags & (IFF_LOOPBACK | IFF_POINTOPOINT)) != 0) continue;
        if (is_excluded_iface_name(cur->ifa_name)) continue;

        char mac[18];
        if (!read_sysfs_mac(cur->ifa_name, mac)) continue;

        uint32_t ip_val = ntohl(((const struct sockaddr_in *)cur->ifa_addr)->sin_addr.s_addr);
        uint32_t mask_val = ntohl(((const struct sockaddr_in *)cur->ifa_netmask)->sin_addr.s_addr);
        uint32_t a = (ip_val >> 24) & 0xFFu;
        uint32_t b = (ip_val >> 16) & 0xFFu;
        bool excluded_ip = (a == 0) || (a == 127) ||
                           (a == 169 && b == 254) ||
                           (a == 100 && b >= 64 && b <= 127) ||
                           (a == 198 && (b == 18 || b == 19));
        if (excluded_ip) continue;

        uint32_t bcast_val = 0;
        char cidr[20];
        if (!tr_wol_compute_subnet(ip_val, mask_val, NULL, &bcast_val, NULL, cidr)) continue;

        char ip_str[16];
        char bcast_str[16];
        tr_wol_format_ipv4(ip_val, ip_str);
        tr_wol_format_ipv4(bcast_val, bcast_str);

        bool dup = false;
        for (size_t i = 0; i < count; ++i) {
            if (strcmp(items[i].iface.mac, mac) == 0 &&
                strcmp(items[i].iface.ip, ip_str) == 0) {
                dup = true;
                break;
            }
        }
        if (dup) continue;

        bool is_primary_kind = (strncmp(cur->ifa_name, "en", 2) == 0 ||
                                strncmp(cur->ifa_name, "eth", 3) == 0 ||
                                strncmp(cur->ifa_name, "wl", 2) == 0);
        bool is_priv = (a == 10) || (a == 172 && b >= 16 && b <= 31) || (a == 192 && b == 168);

        ranked_iface_t *dst = &items[count++];
        memset(dst, 0, sizeof(*dst));
        snprintf(dst->iface.name, sizeof(dst->iface.name), "%s", cur->ifa_name);
        snprintf(dst->iface.mac, sizeof(dst->iface.mac), "%s", mac);
        snprintf(dst->iface.ip, sizeof(dst->iface.ip), "%s", ip_str);
        snprintf(dst->iface.broadcast, sizeof(dst->iface.broadcast), "%s", bcast_str);
        snprintf(dst->iface.subnet, sizeof(dst->iface.subnet), "%s", cidr);
        dst->rank = (is_primary_kind ? 0 : 2) + (is_priv ? 0 : 1);
    }

    freeifaddrs(ifap);

    if (count > 1) {
        qsort(items, count, sizeof(items[0]), cmp_ranked_iface);
    }

    size_t out_n = count < cap ? count : cap;
    for (size_t i = 0; i < out_n; ++i) {
        out[i] = items[i].iface;
    }
    return out_n;
}

/* ============================================================================
 * Persistent WoL Peer Cache
 * ============================================================================ */

static bool wol_cache_file_path(char *out, size_t cap) {
    const char *override = getenv("TAILREMOTE_WOL_CACHE_PATH");
    if (override && override[0]) {
        int n = snprintf(out, cap, "%s", override);
        return n > 0 && (size_t)n < cap;
    }
    char dir[PATH_MAX];
    if (!tr_settings_config_dir(dir, sizeof(dir))) return false;
    int n = snprintf(out, cap, "%s/peer-wol-cache.json", dir);
    return n > 0 && (size_t)n < cap;
}

static void parse_lan_array(const tr_jv_t *lan_arr, tr_lan_iface_t *out, size_t *count_out, size_t cap) {
    *count_out = 0;
    if (!tr_jv_is_arr(lan_arr)) return;
    size_t ln = tr_jv_len(lan_arr);
    for (size_t j = 0; j < ln && *count_out < cap; ++j) {
        const tr_jv_t *li = tr_jv_at(lan_arr, j);
        if (!tr_jv_is_obj(li)) continue;
        const char *raw_mac = tr_jv_str(tr_jv_get(li, "mac"), "");
        char norm_mac[18];
        if (!tr_wol_normalize_mac(raw_mac, norm_mac)) continue;

        tr_lan_iface_t *dst = &out[(*count_out)++];
        memset(dst, 0, sizeof(*dst));
        snprintf(dst->mac, sizeof(dst->mac), "%s", norm_mac);
        const char *ip = tr_jv_str(tr_jv_get(li, "ip"), "");
        if (ip[0] && tr_wol_parse_ipv4(ip, NULL)) {
            snprintf(dst->ip, sizeof(dst->ip), "%s", ip);
        }
        const char *bcast = tr_jv_str(tr_jv_get(li, "broadcast"), "");
        if (bcast[0] && tr_wol_is_valid_broadcast_ipv4(bcast)) {
            snprintf(dst->broadcast, sizeof(dst->broadcast), "%s", bcast);
        }
        const char *sub = tr_jv_str(tr_jv_get(li, "subnet"), "");
        if (sub[0] && tr_wol_parse_cidr(sub, NULL, NULL, NULL)) {
            snprintf(dst->subnet, sizeof(dst->subnet), "%s", sub);
        }
    }
}

size_t tr_wol_cache_load(tr_wol_cached_peer_t *out, size_t cap) {
    if (!out || cap == 0) return 0;
    char path[PATH_MAX];
    if (!wol_cache_file_path(path, sizeof(path))) return 0;

    FILE *fp = fopen(path, "rb");
    if (!fp) return 0;
    enum { kMaxBytes = 131072 };
    char *buf = (char *)malloc(kMaxBytes);
    if (!buf) {
        fclose(fp);
        return 0;
    }
    size_t n = fread(buf, 1, kMaxBytes - 1, fp);
    fclose(fp);
    if (n == 0) {
        free(buf);
        return 0;
    }
    buf[n] = '\0';

    tr_jv_t *root = tr_json_parse(buf, n);
    free(buf);
    if (!tr_jv_is_arr(root)) {
        tr_json_free(root);
        return 0;
    }

    size_t count = 0;
    size_t total = tr_jv_len(root);
    for (size_t i = 0; i < total && count < cap; ++i) {
        const tr_jv_t *it = tr_jv_at(root, i);
        if (!tr_jv_is_obj(it)) continue;

        tr_wol_cached_peer_t entry;
        memset(&entry, 0, sizeof(entry));
        snprintf(entry.id, sizeof(entry.id), "%s", tr_jv_str(tr_jv_get(it, "id"), ""));
        snprintf(entry.dns, sizeof(entry.dns), "%s", tr_jv_str(tr_jv_get(it, "dns"), ""));
        snprintf(entry.name, sizeof(entry.name), "%s", tr_jv_str(tr_jv_get(it, "name"), ""));
        snprintf(entry.device_type, sizeof(entry.device_type), "%s",
                 tr_jv_str(tr_jv_get(it, "deviceType"), "desktop"));
        entry.updated_at = tr_jv_i64(tr_jv_get(it, "updatedAt"), 0);

        parse_lan_array(tr_jv_get(it, "lan"), entry.lans, &entry.lan_count, TR_WOL_MAX_PEER_LANS);
        if (entry.lan_count == 0) {
            const char *raw_mac = tr_jv_str(tr_jv_get(it, "mac"), "");
            char norm_mac[18];
            if (tr_wol_normalize_mac(raw_mac, norm_mac)) {
                snprintf(entry.lans[0].mac, sizeof(entry.lans[0].mac), "%s", norm_mac);
                const char *ip = tr_jv_str(tr_jv_get(it, "ip"), "");
                if (ip[0] && tr_wol_parse_ipv4(ip, NULL)) {
                    snprintf(entry.lans[0].ip, sizeof(entry.lans[0].ip), "%s", ip);
                }
                const char *bcast = tr_jv_str(tr_jv_get(it, "broadcast"), "");
                if (bcast[0] && tr_wol_is_valid_broadcast_ipv4(bcast)) {
                    snprintf(entry.lans[0].broadcast, sizeof(entry.lans[0].broadcast), "%s", bcast);
                }
                const char *sub = tr_jv_str(tr_jv_get(it, "subnet"), "");
                if (sub[0] && tr_wol_parse_cidr(sub, NULL, NULL, NULL)) {
                    snprintf(entry.lans[0].subnet, sizeof(entry.lans[0].subnet), "%s", sub);
                }
                entry.lan_count = 1;
            }
        }
        if (entry.lan_count == 0) continue;
        out[count++] = entry;
    }

    tr_json_free(root);
    return count;
}

static bool wol_cache_save_unlocked(const char *path,
                                    const tr_wol_cached_peer_t *entries, size_t count) {
    tr_jb_t jb;
    tr_jb_init(&jb, 1024);
    tr_jb_arr_begin(&jb);
    for (size_t i = 0; i < count; ++i) {
        if (entries[i].lan_count == 0) continue;
        tr_jb_obj_begin(&jb);
        tr_jb_kv_str(&jb, "id", entries[i].id);
        tr_jb_kv_str(&jb, "dns", entries[i].dns);
        tr_jb_kv_str(&jb, "name", entries[i].name);
        tr_jb_kv_str(&jb, "deviceType",
                     entries[i].device_type[0] ? entries[i].device_type : "desktop");
        if (entries[i].updated_at > 0) {
            tr_jb_kv_int(&jb, "updatedAt", entries[i].updated_at);
        }
        tr_jb_kv_arr_begin(&jb, "lan");
        for (size_t j = 0; j < entries[i].lan_count && j < TR_WOL_MAX_PEER_LANS; ++j) {
            const tr_lan_iface_t *l = &entries[i].lans[j];
            if (!l->mac[0]) continue;
            tr_jb_obj_begin(&jb);
            tr_jb_kv_str(&jb, "mac", l->mac);
            if (l->ip[0]) tr_jb_kv_str(&jb, "ip", l->ip);
            if (l->broadcast[0]) tr_jb_kv_str(&jb, "broadcast", l->broadcast);
            if (l->subnet[0]) tr_jb_kv_str(&jb, "subnet", l->subnet);
            tr_jb_obj_end(&jb);
        }
        tr_jb_arr_end(&jb);
        tr_jb_obj_end(&jb);
    }
    tr_jb_arr_end(&jb);

    size_t jlen = 0;
    char *json = tr_jb_take(&jb, &jlen);
    if (!json) return false;
    bool ok = tr_settings_write_atomic_0600(path, json, jlen);
    free(json);
    return ok;
}

bool tr_wol_cache_save(const tr_wol_cached_peer_t *entries, size_t count) {
    char path[PATH_MAX];
    if (!wol_cache_file_path(path, sizeof(path))) return false;
    int lock_fd = tr_settings_lock_acquire(path);
    if (lock_fd < 0) return false;
    bool ok = wol_cache_save_unlocked(path, entries, count);
    tr_settings_lock_release(lock_fd);
    return ok;
}

bool tr_wol_cache_merge_and_save(const tr_wol_cached_peer_t *updates, size_t update_count) {
    if (!updates || update_count == 0) return true;
    char path[PATH_MAX];
    if (!wol_cache_file_path(path, sizeof(path))) return false;
    int lock_fd = tr_settings_lock_acquire(path);
    if (lock_fd < 0) return false;

    tr_wol_cached_peer_t cache[TR_WOL_MAX_CACHED_PEERS];
    size_t cache_n = tr_wol_cache_load(cache, TR_WOL_MAX_CACHED_PEERS);
    for (size_t i = 0; i < update_count; ++i) {
        tr_wol_cache_upsert(cache, &cache_n, TR_WOL_MAX_CACHED_PEERS, &updates[i]);
    }
    bool ok = wol_cache_save_unlocked(path, cache, cache_n);
    tr_settings_lock_release(lock_fd);
    return ok;
}

const tr_wol_cached_peer_t *tr_wol_cache_find_by_id_or_dns(const tr_wol_cached_peer_t *entries,
                                                           size_t count,
                                                           const char *id, const char *dns) {
    if (!entries) return NULL;
    for (size_t i = 0; i < count; ++i) {
        if (id && id[0] && entries[i].id[0] && strcmp(entries[i].id, id) == 0) return &entries[i];
        if (dns && dns[0] && entries[i].dns[0] && strcmp(entries[i].dns, dns) == 0) return &entries[i];
    }
    return NULL;
}

void tr_wol_cache_upsert(tr_wol_cached_peer_t *entries, size_t *count, size_t cap,
                         const tr_wol_cached_peer_t *item) {
    if (!entries || !count || !item || item->lan_count == 0) return;
    for (size_t i = 0; i < *count; ++i) {
        bool match = (item->id[0] && entries[i].id[0] && strcmp(entries[i].id, item->id) == 0) ||
                     (item->dns[0] && entries[i].dns[0] && strcmp(entries[i].dns, item->dns) == 0);
        if (match) {
            entries[i] = *item;
            return;
        }
    }
    if (*count < cap) {
        entries[(*count)++] = *item;
    }
}

static bool str_contains_ci(const char *haystack, const char *needle) {
    if (!haystack || !needle || !needle[0]) return false;
    size_t nlen = strlen(needle);
    for (const char *p = haystack; *p; ++p) {
        if (strncasecmp(p, needle, nlen) == 0) return true;
    }
    return false;
}

static void trim_copy(const char *src, char *dst, size_t cap) {
    if (!dst || cap == 0) return;
    dst[0] = '\0';
    if (!src) return;
    while (*src && isspace((unsigned char)*src)) src++;
    size_t len = strlen(src);
    while (len > 0 && isspace((unsigned char)src[len - 1])) len--;
    if (len >= cap) len = cap - 1;
    memcpy(dst, src, len);
    dst[len] = '\0';
}

bool tr_wol_cache_find_query(const tr_wol_cached_peer_t *entries, size_t count,
                             const char *query, tr_wol_cached_peer_t *out) {
    if (!entries || count == 0 || !query) return false;
    char trimmed[256];
    trim_copy(query, trimmed, sizeof(trimmed));
    if (!trimmed[0]) return false;

    char norm_mac[18] = {0};
    bool is_mac = tr_wol_normalize_mac(trimmed, norm_mac);

    int best_rank = 7;
    const tr_wol_cached_peer_t *best = NULL;

    for (size_t i = 0; i < count; ++i) {
        const tr_wol_cached_peer_t *p = &entries[i];
        int rank = 7;
        if (is_mac) {
            for (size_t li = 0; li < p->lan_count; ++li) {
                if (strcmp(p->lans[li].mac, norm_mac) == 0) {
                    rank = 0;
                    break;
                }
            }
        } else if (p->id[0] && strcasecmp(p->id, trimmed) == 0) {
            rank = 1;
        } else if (p->name[0] && strcasecmp(p->name, trimmed) == 0) {
            rank = 2;
        } else if (p->dns[0] && strcasecmp(p->dns, trimmed) == 0) {
            rank = 3;
        } else if (p->dns[0]) {
            const char *dot = strchr(p->dns, '.');
            size_t slen = dot ? (size_t)(dot - p->dns) : strlen(p->dns);
            if (slen > 0 && slen == strlen(trimmed) && strncasecmp(p->dns, trimmed, slen) == 0) {
                rank = 4;
            }
        }
        if (rank == 7 && !is_mac) {
            if (str_contains_ci(p->name, trimmed) || str_contains_ci(p->dns, trimmed)) {
                rank = 5;
            }
        }
        if (rank < best_rank) {
            best_rank = rank;
            best = p;
        }
    }

    if (!best) return false;
    if (out) *out = *best;
    return true;
}

size_t tr_wol_resolve_interfaces(const char *query, const tr_wol_cached_peer_t *cached,
                                 tr_lan_iface_t *out, size_t cap) {
    if (!out || cap == 0 || !cached) return 0;
    char trimmed[256];
    trim_copy(query ? query : "", trimmed, sizeof(trimmed));

    char norm_mac[18];
    if (tr_wol_normalize_mac(trimmed, norm_mac)) {
        for (size_t i = 0; i < cached->lan_count; ++i) {
            if (strcmp(cached->lans[i].mac, norm_mac) == 0) {
                out[0] = cached->lans[i];
                return 1;
            }
        }
        return 0;
    }

    size_t n = cached->lan_count < cap ? cached->lan_count : cap;
    for (size_t i = 0; i < n; ++i) {
        out[i] = cached->lans[i];
    }
    return n;
}

/* ============================================================================
 * Validation & Local Magic Packet Transmission
 * ============================================================================ */

static void set_err(char *err_buf, size_t err_cap, int *http_status_out,
                    int status, const char *msg) {
    if (http_status_out) *http_status_out = status;
    if (err_buf && err_cap > 0) {
        snprintf(err_buf, err_cap, "%s", msg ? msg : "");
    }
}

int tr_wol_validate_request(bool is_direct, bool is_local,
                            const char *body_json, size_t body_len,
                            const tr_lan_iface_t *local_lans, size_t local_lan_count,
                            char out_mac[18], char out_broadcast[16],
                            char *err_buf, size_t err_cap, int *http_status_out) {
    if (out_mac) out_mac[0] = '\0';
    if (out_broadcast) out_broadcast[0] = '\0';

    if (is_direct) {
        set_err(err_buf, err_cap, http_status_out, 403, "Tailnet access required.");
        return -1;
    }

    tr_jv_t *body = tr_json_parse(body_json ? body_json : "", body_len);
    if (!body || body->type != TR_JV_OBJECT) {
        tr_json_free(body);
        set_err(err_buf, err_cap, http_status_out, 400, "Invalid JSON body.");
        return -1;
    }

    const char *raw_mac = tr_jv_str(tr_jv_get(body, "mac"), NULL);
    const char *raw_peer = is_local ? tr_jv_str(tr_jv_get(body, "peer"), NULL) : NULL;
    const char *raw_bcast = tr_jv_str(tr_jv_get(body, "broadcast"), NULL);

    char norm_mac[18] = {0};
    if (raw_mac && raw_mac[0]) {
        if (!tr_wol_normalize_mac(raw_mac, norm_mac)) {
            tr_json_free(body);
            set_err(err_buf, err_cap, http_status_out, 400,
                    "Invalid MAC address. Expected XX:XX:XX:XX:XX:XX.");
            return -1;
        }
    } else if (raw_peer && raw_peer[0]) {
        if (!tr_wol_normalize_mac(raw_peer, norm_mac)) {
            tr_json_free(body);
            set_err(err_buf, err_cap, http_status_out, 404,
                    "No cached MAC address found for peer.");
            return -1;
        }
    } else {
        tr_json_free(body);
        set_err(err_buf, err_cap, http_status_out, 400,
                "Invalid MAC address. Expected XX:XX:XX:XX:XX:XX.");
        return -1;
    }

    char bcast_copy[16] = {0};
    if (raw_bcast && raw_bcast[0]) {
        tr_lan_iface_t discovered[16];
        const tr_lan_iface_t *lans = local_lans;
        size_t lan_n = local_lan_count;
        if (!lans) {
            lan_n = tr_wol_active_lan_interfaces(discovered, 16);
            lans = discovered;
        }
        if (!tr_wol_is_allowed_local_broadcast(raw_bcast, lans, lan_n)) {
            tr_json_free(body);
            set_err(err_buf, err_cap, http_status_out, 400,
                    "Broadcast address must match a local LAN broadcast address or 255.255.255.255.");
            return -1;
        }
        snprintf(bcast_copy, sizeof(bcast_copy), "%s", raw_bcast);
    }

    tr_json_free(body);
    if (out_mac) snprintf(out_mac, 18, "%s", norm_mac);
    if (out_broadcast) snprintf(out_broadcast, 16, "%s", bcast_copy);
    return 0;
}

static void push_target(char targets[][16], size_t *count, size_t cap, const char *ip) {
    if (!ip || !ip[0] || *count >= cap) return;
    for (size_t i = 0; i < *count; ++i) {
        if (strcmp(targets[i], ip) == 0) return;
    }
    snprintf(targets[*count], 16, "%s", ip);
    (*count)++;
}

int tr_wol_send_magic_packet(const char *mac, const char *broadcast,
                             const tr_lan_iface_t *local_lans, size_t local_lan_count,
                             char *err_buf, size_t err_cap, int *http_status_out) {
    uint8_t packet[TR_WOL_MAGIC_PACKET_LEN];
    if (!tr_wol_build_magic_packet(mac, packet)) {
        set_err(err_buf, err_cap, http_status_out, 400,
                "Invalid MAC address. Expected XX:XX:XX:XX:XX:XX.");
        return -1;
    }

    tr_lan_iface_t discovered[16];
    const tr_lan_iface_t *lans = local_lans;
    size_t lan_n = local_lan_count;
    if (!lans) {
        lan_n = tr_wol_active_lan_interfaces(discovered, 16);
        lans = discovered;
    }

    char targets[18][16];
    size_t target_n = 0;

    if (broadcast && broadcast[0]) {
        if (!tr_wol_is_allowed_local_broadcast(broadcast, lans, lan_n)) {
            set_err(err_buf, err_cap, http_status_out, 400,
                    "Broadcast address must match a local LAN broadcast address or 255.255.255.255.");
            return -1;
        }
        push_target(targets, &target_n, 18, broadcast);
    } else {
        for (size_t i = 0; i < lan_n; ++i) {
            push_target(targets, &target_n, 18, lans[i].broadcast);
        }
    }
    push_target(targets, &target_n, 18, "255.255.255.255");

    int fd = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (fd < 0) {
        char msg[128];
        snprintf(msg, sizeof(msg), "Could not create UDP socket: %s", strerror(errno));
        set_err(err_buf, err_cap, http_status_out, 500, msg);
        return -1;
    }

    int enable = 1;
    if (setsockopt(fd, SOL_SOCKET, SO_BROADCAST, &enable, sizeof(enable)) != 0) {
        char msg[128];
        snprintf(msg, sizeof(msg), "Could not enable UDP broadcast: %s", strerror(errno));
        close(fd);
        set_err(err_buf, err_cap, http_status_out, 500, msg);
        return -1;
    }

    int sent_count = 0;
    int last_err = 0;
    for (size_t i = 0; i < target_n; ++i) {
        struct sockaddr_in dst;
        memset(&dst, 0, sizeof(dst));
        dst.sin_family = AF_INET;
        dst.sin_port = htons(TR_WOL_PORT);
        if (inet_pton(AF_INET, targets[i], &dst.sin_addr) != 1) continue;

        ssize_t n = sendto(fd, packet, sizeof(packet), 0,
                           (const struct sockaddr *)&dst, sizeof(dst));
        if (n == (ssize_t)sizeof(packet)) {
            sent_count++;
        } else {
            last_err = errno;
        }
    }

    close(fd);

    if (sent_count == 0) {
        char msg[128];
        snprintf(msg, sizeof(msg), "Could not send Wake-on-LAN packet: %s",
                 last_err != 0 ? strerror(last_err) : "UDP send failed");
        set_err(err_buf, err_cap, http_status_out, 500, msg);
        return -1;
    }
    return 0;
}

/* ============================================================================
 * Runtime libcurl HTTPS Relay & Online Peer LAN Probing
 * ============================================================================ */

enum {
    WOL_CURL_GLOBAL_DEFAULT       = 3,
    WOL_CURLOPT_POST              = 47,
    WOL_CURLOPT_FOLLOWLOCATION    = 52,
    WOL_CURLOPT_POSTFIELDSIZE     = 60,
    WOL_CURLOPT_NOSIGNAL          = 99,
    WOL_CURLOPT_TIMEOUT_MS        = 155,
    WOL_CURLOPT_CONNECTTIMEOUT_MS = 156,
    WOL_CURLOPT_WRITEDATA         = 10001,
    WOL_CURLOPT_URL               = 10002,
    WOL_CURLOPT_PROXY             = 10004,
    WOL_CURLOPT_POSTFIELDS        = 10015,
    WOL_CURLOPT_HTTPHEADER        = 10023,
    WOL_CURLOPT_PRIVATE           = 10103,
    WOL_CURLOPT_WRITEFUNCTION     = 20011,
    WOL_CURLINFO_PRIVATE          = 1048597,
    WOL_CURLINFO_RESPONSE_CODE    = 2097154,
    WOL_CURLMOPT_MAX_TOTAL_CONNS  = 13,
    WOL_CURLMSG_DONE              = 1,
};

typedef struct {
    int msg;
    void *easy_handle;
    union {
        void *whatever;
        int result;
    } data;
} wol_curl_msg_t;

typedef struct {
    void *handle;
    int (*global_init)(long);
    void *(*easy_init)(void);
    int (*easy_setopt)(void *, int, ...);
    int (*easy_perform)(void *);
    int (*easy_getinfo)(void *, int, ...);
    void (*easy_cleanup)(void *);
    void *(*slist_append)(void *, const char *);
    void (*slist_free_all)(void *);
    void *(*multi_init)(void);
    int (*multi_add_handle)(void *, void *);
    int (*multi_remove_handle)(void *, void *);
    int (*multi_perform)(void *, int *);
    int (*multi_poll)(void *, void *, unsigned int, int, int *);
    wol_curl_msg_t *(*multi_info_read)(void *, int *);
    int (*multi_cleanup)(void *);
    int (*multi_setopt)(void *, int, ...);
} wol_curl_t;

static bool wol_curl_sym(void *h, void *dst, const char *name) {
    void *sym = dlsym(h, name);
    if (!sym) return false;
    memcpy(dst, &sym, sizeof(sym));
    return true;
}

static bool wol_curl_load(wol_curl_t *c) {
    memset(c, 0, sizeof(*c));
    c->handle = dlopen("libcurl.so.4", RTLD_LAZY | RTLD_LOCAL);
    if (!c->handle) c->handle = dlopen("libcurl.so", RTLD_LAZY | RTLD_LOCAL);
    if (!c->handle) return false;
    bool ok = wol_curl_sym(c->handle, &c->global_init, "curl_global_init") &&
              wol_curl_sym(c->handle, &c->easy_init, "curl_easy_init") &&
              wol_curl_sym(c->handle, &c->easy_setopt, "curl_easy_setopt") &&
              wol_curl_sym(c->handle, &c->easy_perform, "curl_easy_perform") &&
              wol_curl_sym(c->handle, &c->easy_getinfo, "curl_easy_getinfo") &&
              wol_curl_sym(c->handle, &c->easy_cleanup, "curl_easy_cleanup") &&
              wol_curl_sym(c->handle, &c->slist_append, "curl_slist_append") &&
              wol_curl_sym(c->handle, &c->slist_free_all, "curl_slist_free_all") &&
              wol_curl_sym(c->handle, &c->multi_init, "curl_multi_init") &&
              wol_curl_sym(c->handle, &c->multi_add_handle, "curl_multi_add_handle") &&
              wol_curl_sym(c->handle, &c->multi_remove_handle, "curl_multi_remove_handle") &&
              wol_curl_sym(c->handle, &c->multi_perform, "curl_multi_perform") &&
              wol_curl_sym(c->handle, &c->multi_poll, "curl_multi_poll") &&
              wol_curl_sym(c->handle, &c->multi_info_read, "curl_multi_info_read") &&
              wol_curl_sym(c->handle, &c->multi_cleanup, "curl_multi_cleanup") &&
              wol_curl_sym(c->handle, &c->multi_setopt, "curl_multi_setopt");
    if (!ok) {
        dlclose(c->handle);
        memset(c, 0, sizeof(*c));
        return false;
    }
    (void)c->global_init(WOL_CURL_GLOBAL_DEFAULT);
    return true;
}

static void wol_curl_unload(wol_curl_t *c) {
    if (c && c->handle) {
        dlclose(c->handle);
        memset(c, 0, sizeof(*c));
    }
}

typedef struct {
    char buf[8192];
    size_t len;
} wol_http_buf_t;

static size_t wol_write_cb(char *ptr, size_t size, size_t nmemb, void *userdata) {
    wol_http_buf_t *b = (wol_http_buf_t *)userdata;
    size_t total = size * nmemb;
    if (!b || total == 0) return total;
    size_t avail = sizeof(b->buf) - 1 - b->len;
    size_t copy = total < avail ? total : avail;
    if (copy > 0) {
        memcpy(b->buf + b->len, ptr, copy);
        b->len += copy;
        b->buf[b->len] = '\0';
    }
    return total;
}

static bool is_valid_relay_host(const char *dns) {
    if (!dns || !dns[0]) return false;
    for (const char *p = dns; *p; ++p) {
        unsigned char c = (unsigned char)*p;
        if (!(isalnum(c) || c == '.' || c == '-')) return false;
    }
    return true;
}

int tr_wol_relay_https_timeout(const char *peer_dns, const char *mac, const char *broadcast,
                               int timeout_ms,
                               char *via_out, size_t via_cap,
                               char *err_buf, size_t err_cap) {
    if (via_out && via_cap > 0) via_out[0] = '\0';
    if (!is_valid_relay_host(peer_dns)) {
        set_err(err_buf, err_cap, NULL, 502, "Invalid relay host name.");
        return -1;
    }
    if (timeout_ms <= 0) {
        set_err(err_buf, err_cap, NULL, 502, "Wake-on-LAN relay timed out.");
        return -1;
    }
    long total_ms = timeout_ms > 5000 ? 5000L : (long)timeout_ms;
    long conn_ms = total_ms < 2000L ? total_ms : 2000L;

    wol_curl_t curl;
    if (!wol_curl_load(&curl)) {
        set_err(err_buf, err_cap, NULL, 502, "libcurl is not available for WoL relay.");
        return -1;
    }

    void *easy = curl.easy_init();
    if (!easy) {
        wol_curl_unload(&curl);
        set_err(err_buf, err_cap, NULL, 502, "Could not initialize HTTP client for WoL relay.");
        return -1;
    }

    tr_jb_t jb;
    tr_jb_init(&jb, 128);
    tr_jb_obj_begin(&jb);
    tr_jb_kv_str(&jb, "mac", mac);
    if (broadcast && broadcast[0]) {
        tr_jb_kv_str(&jb, "broadcast", broadcast);
    }
    tr_jb_obj_end(&jb);
    size_t blen = 0;
    char *body = tr_jb_take(&jb, &blen);

    char url[340];
    char origin_hdr[340];
    snprintf(url, sizeof(url), "https://%s:7443/api/wake", peer_dns);
    snprintf(origin_hdr, sizeof(origin_hdr), "Origin: https://%s:7443", peer_dns);

    void *hdrs = NULL;
    hdrs = curl.slist_append(hdrs, origin_hdr);
    hdrs = curl.slist_append(hdrs, "Content-Type: application/json");

    wol_http_buf_t resp;
    memset(&resp, 0, sizeof(resp));

    (void)curl.easy_setopt(easy, WOL_CURLOPT_URL, url);
    (void)curl.easy_setopt(easy, WOL_CURLOPT_POST, 1L);
    (void)curl.easy_setopt(easy, WOL_CURLOPT_POSTFIELDS, body ? body : "{}");
    (void)curl.easy_setopt(easy, WOL_CURLOPT_POSTFIELDSIZE, (long)blen);
    (void)curl.easy_setopt(easy, WOL_CURLOPT_HTTPHEADER, hdrs);
    (void)curl.easy_setopt(easy, WOL_CURLOPT_FOLLOWLOCATION, 0L);
    (void)curl.easy_setopt(easy, WOL_CURLOPT_NOSIGNAL, 1L);
    (void)curl.easy_setopt(easy, WOL_CURLOPT_PROXY, "");
    (void)curl.easy_setopt(easy, WOL_CURLOPT_CONNECTTIMEOUT_MS, conn_ms);
    (void)curl.easy_setopt(easy, WOL_CURLOPT_TIMEOUT_MS, total_ms);
    (void)curl.easy_setopt(easy, WOL_CURLOPT_WRITEFUNCTION, wol_write_cb);
    (void)curl.easy_setopt(easy, WOL_CURLOPT_WRITEDATA, &resp);

    int rc = curl.easy_perform(easy);
    long code = 0;
    (void)curl.easy_getinfo(easy, WOL_CURLINFO_RESPONSE_CODE, &code);

    curl.slist_free_all(hdrs);
    curl.easy_cleanup(easy);
    wol_curl_unload(&curl);
    free(body);

    if (rc != 0) {
        set_err(err_buf, err_cap, NULL, 502, "Relay peer did not respond.");
        return -1;
    }

    tr_jv_t *parsed = tr_json_parse(resp.buf, resp.len);
    if (code != 200) {
        const char *e = tr_jv_is_obj(parsed) ? tr_jv_str(tr_jv_get(parsed, "error"), NULL) : NULL;
        if (e && e[0]) {
            set_err(err_buf, err_cap, NULL, 502, e);
        } else {
            char msg[96];
            snprintf(msg, sizeof(msg), "Relay peer returned HTTP %ld.", code);
            set_err(err_buf, err_cap, NULL, 502, msg);
        }
        tr_json_free(parsed);
        return -1;
    }

    const char *via = tr_jv_is_obj(parsed) ? tr_jv_str(tr_jv_get(parsed, "via"), NULL) : NULL;
    if (via_out && via_cap > 0) {
        snprintf(via_out, via_cap, "%s", (via && via[0]) ? via : peer_dns);
    }
    tr_json_free(parsed);
    return 0;
}

int tr_wol_relay_https(const char *peer_dns, const char *mac, const char *broadcast,
                       char *via_out, size_t via_cap,
                       char *err_buf, size_t err_cap) {
    return tr_wol_relay_https_timeout(peer_dns, mac, broadcast, 5000,
                                      via_out, via_cap, err_buf, err_cap);
}

typedef struct {
    char id[128];
    char name[128];
    char dns[256];
    char url[340];
    wol_http_buf_t resp;
    long code;
    bool ok;
    void *easy;
} wol_probe_job_t;

size_t tr_wol_probe_online_peers_deadline(const char *const *peer_ids,
                                          const char *const *peer_names,
                                          const char *const *peer_dns,
                                          size_t peer_count,
                                          int64_t deadline_ms,
                                          tr_wol_online_peer_t *out, size_t cap) {
    if (!out || cap == 0 || !peer_dns || peer_count == 0) return 0;
    if (deadline_ms > 0 && wol_now_ms() >= deadline_ms) return 0;

    wol_curl_t curl;
    if (!wol_curl_load(&curl)) return 0;
    void *multi = curl.multi_init();
    if (!multi) {
        wol_curl_unload(&curl);
        return 0;
    }

    wol_probe_job_t jobs[TR_WOL_MAX_CACHED_PEERS];
    size_t job_count = 0;
    for (size_t i = 0; i < peer_count && job_count < TR_WOL_MAX_CACHED_PEERS; ++i) {
        if (!is_valid_relay_host(peer_dns[i])) continue;
        wol_probe_job_t *j = &jobs[job_count++];
        memset(j, 0, sizeof(*j));
        snprintf(j->id, sizeof(j->id), "%s", (peer_ids && peer_ids[i]) ? peer_ids[i] : "");
        snprintf(j->name, sizeof(j->name), "%s", (peer_names && peer_names[i]) ? peer_names[i] : "");
        snprintf(j->dns, sizeof(j->dns), "%s", peer_dns[i]);
        snprintf(j->url, sizeof(j->url), "https://%s:7443/api/device", peer_dns[i]);
    }

    enum { kMaxConc = 16 };
    (void)curl.multi_setopt(multi, WOL_CURLMOPT_MAX_TOTAL_CONNS, (long)kMaxConc);
    size_t next = 0, in_flight = 0;
    while (next < job_count || in_flight > 0) {
        int64_t rem = (deadline_ms > 0) ? (deadline_ms - wol_now_ms()) : 2200;
        if (deadline_ms > 0 && rem <= 0) break;

        while (next < job_count && in_flight < kMaxConc) {
            int64_t hrem = (deadline_ms > 0) ? (deadline_ms - wol_now_ms()) : 2200;
            if (deadline_ms > 0 && hrem <= 0) break;
            long to_ms = (hrem < 2200) ? (long)hrem : 2200L;
            long cto_ms = (to_ms < 1500L) ? to_ms : 1500L;
            wol_probe_job_t *j = &jobs[next++];
            void *easy = curl.easy_init();
            if (!easy) continue;
            j->easy = easy;
            (void)curl.easy_setopt(easy, WOL_CURLOPT_URL, j->url);
            (void)curl.easy_setopt(easy, WOL_CURLOPT_WRITEFUNCTION, wol_write_cb);
            (void)curl.easy_setopt(easy, WOL_CURLOPT_WRITEDATA, &j->resp);
            (void)curl.easy_setopt(easy, WOL_CURLOPT_PRIVATE, j);
            (void)curl.easy_setopt(easy, WOL_CURLOPT_FOLLOWLOCATION, 0L);
            (void)curl.easy_setopt(easy, WOL_CURLOPT_NOSIGNAL, 1L);
            (void)curl.easy_setopt(easy, WOL_CURLOPT_PROXY, "");
            (void)curl.easy_setopt(easy, WOL_CURLOPT_CONNECTTIMEOUT_MS, cto_ms);
            (void)curl.easy_setopt(easy, WOL_CURLOPT_TIMEOUT_MS, to_ms);
            if (curl.multi_add_handle(multi, easy) == 0) {
                in_flight++;
            } else {
                curl.easy_cleanup(easy);
                j->easy = NULL;
            }
        }
        if (in_flight == 0) break;

        int running = 0;
        (void)curl.multi_perform(multi, &running);
        int msgs = 0;
        wol_curl_msg_t *m = NULL;
        while ((m = curl.multi_info_read(multi, &msgs)) != NULL) {
            if (m->msg != WOL_CURLMSG_DONE) continue;
            wol_probe_job_t *j = NULL;
            (void)curl.easy_getinfo(m->easy_handle, WOL_CURLINFO_PRIVATE, &j);
            if (j) {
                j->ok = (m->data.result == 0);
                (void)curl.easy_getinfo(m->easy_handle, WOL_CURLINFO_RESPONSE_CODE, &j->code);
                (void)curl.multi_remove_handle(multi, j->easy);
                curl.easy_cleanup(j->easy);
                j->easy = NULL;
                if (in_flight > 0) in_flight--;
            }
        }
        if (in_flight > 0) {
            int poll_ms = 50;
            if (deadline_ms > 0) {
                int64_t prem = deadline_ms - wol_now_ms();
                if (prem <= 0) break;
                if (prem < poll_ms) poll_ms = (int)prem;
            }
            (void)curl.multi_poll(multi, NULL, 0, poll_ms, NULL);
        }
    }

    for (size_t i = 0; i < job_count; ++i) {
        if (jobs[i].easy) {
            (void)curl.multi_remove_handle(multi, jobs[i].easy);
            curl.easy_cleanup(jobs[i].easy);
            jobs[i].easy = NULL;
        }
    }

    (void)curl.multi_cleanup(multi);
    wol_curl_unload(&curl);

    tr_wol_cached_peer_t pending_updates[TR_WOL_MAX_CACHED_PEERS];
    size_t pending_n = 0;
    int64_t now_sec = (int64_t)time(NULL);

    size_t out_n = 0;
    for (size_t i = 0; i < job_count && out_n < cap; ++i) {
        wol_probe_job_t *j = &jobs[i];
        if (!j->ok || j->code != 200 || j->resp.len == 0) continue;
        tr_jv_t *root = tr_json_parse(j->resp.buf, j->resp.len);
        if (!tr_jv_is_obj(root)) {
            tr_json_free(root);
            continue;
        }
        const char *svc = tr_jv_str(tr_jv_get(root, "service"), "");
        if (strcmp(svc, "tailremote") != 0) {
            tr_json_free(root);
            continue;
        }
        const char *name = tr_jv_str(tr_jv_get(root, "name"), "");
        char dev_type_buf[32];
        snprintf(dev_type_buf, sizeof(dev_type_buf), "%s",
                 tr_jv_str(tr_jv_get(root, "deviceType"), "desktop"));

        tr_wol_online_peer_t *op = &out[out_n];
        memset(op, 0, sizeof(*op));
        snprintf(op->id, sizeof(op->id), "%s", j->id);
        snprintf(op->name, sizeof(op->name), "%s",
                 name[0] ? name : (j->name[0] ? j->name : j->dns));
        snprintf(op->dns, sizeof(op->dns), "%s", j->dns);
        op->available = true;
        parse_lan_array(tr_jv_get(root, "lan"), op->lans, &op->lan_count, TR_WOL_MAX_PEER_LANS);
        tr_json_free(root);

        if (op->lan_count > 0 && pending_n < TR_WOL_MAX_CACHED_PEERS) {
            tr_wol_cached_peer_t *ce = &pending_updates[pending_n++];
            memset(ce, 0, sizeof(*ce));
            snprintf(ce->id, sizeof(ce->id), "%s", op->id);
            snprintf(ce->dns, sizeof(ce->dns), "%s", op->dns);
            snprintf(ce->name, sizeof(ce->name), "%s", op->name);
            snprintf(ce->device_type, sizeof(ce->device_type), "%s", dev_type_buf);
            ce->lan_count = op->lan_count;
            memcpy(ce->lans, op->lans, op->lan_count * sizeof(op->lans[0]));
            ce->updated_at = now_sec;
        }
        out_n++;
    }

    if (pending_n > 0) {
        (void)tr_wol_cache_merge_and_save(pending_updates, pending_n);
    }
    return out_n;
}

size_t tr_wol_probe_online_peers(const char *const *peer_ids,
                                 const char *const *peer_names,
                                 const char *const *peer_dns,
                                 size_t peer_count,
                                 tr_wol_online_peer_t *out, size_t cap) {
    return tr_wol_probe_online_peers_deadline(peer_ids, peer_names, peer_dns, peer_count,
                                              wol_now_ms() + (TR_WOL_WAKE_DEADLINE_MS / 2),
                                              out, cap);
}

/* ============================================================================
 * Local vs Relay Routing
 * ============================================================================ */

static int default_local_send(const char *mac, const char *broadcast,
                              const tr_lan_iface_t *local_lans, size_t local_lan_count,
                              char *err_buf, size_t err_cap, int *http_status_out,
                              void *ctx) {
    (void)ctx;
    return tr_wol_send_magic_packet(mac, broadcast, local_lans, local_lan_count,
                                    err_buf, err_cap, http_status_out);
}

void tr_wol_wake_interfaces_deadline(const tr_lan_iface_t *interfaces, size_t iface_count,
                                     const char *broadcast_override,
                                     const tr_wol_online_peer_t *online_peers, size_t online_peer_count,
                                     const char *local_device_name,
                                     const tr_lan_iface_t *local_lans, size_t local_lan_count,
                                     tr_wol_local_send_fn local_fn,
                                     tr_wol_relay_send_fn relay_fn,
                                     void *fn_ctx,
                                     int64_t deadline_ms,
                                     tr_wol_wake_result_t *out) {
    if (!out) return;
    memset(out, 0, sizeof(*out));

    if (!interfaces || iface_count == 0) {
        out->http_status = 404;
        snprintf(out->error, sizeof(out->error),
                 "No cached LAN interfaces available for Wake-on-LAN.");
        return;
    }

    if (broadcast_override && broadcast_override[0] &&
        !tr_wol_is_valid_broadcast_ipv4(broadcast_override)) {
        out->http_status = 400;
        snprintf(out->error, sizeof(out->error), "Invalid broadcast IPv4 address.");
        return;
    }

    tr_lan_iface_t discovered[16];
    const tr_lan_iface_t *lans = local_lans;
    size_t lan_n = local_lan_count;
    if (!lans) {
        lan_n = tr_wol_active_lan_interfaces(discovered, 16);
        lans = discovered;
    }

    tr_wol_local_send_fn send_local = local_fn ? local_fn : default_local_send;

    bool sent_any = false;
    bool timed_out = false;
    int last_local_status = 0;
    char last_local_err[192] = {0};
    char last_relay_err[192] = {0};

    for (size_t i = 0; i < iface_count; ++i) {
        const tr_lan_iface_t *iface = &interfaces[i];
        bool no_subnet_info = (!iface->subnet[0] && !iface->ip[0]);
        const tr_lan_iface_t *matched =
            no_subnet_info ? NULL : find_matching_lan(lans, lan_n, iface->subnet, iface->ip);
        if (no_subnet_info || matched != NULL) {
            const char *bcast = NULL;
            if (broadcast_override && broadcast_override[0]) {
                bcast = broadcast_override;
            } else if (matched && matched->broadcast[0]) {
                bcast = matched->broadcast;
            }
            int status = 500;
            char err[192] = {0};
            if (send_local(iface->mac, bcast, lans, lan_n, err, sizeof(err), &status, fn_ctx) == 0) {
                if (!sent_any) {
                    sent_any = true;
                    out->ok = true;
                    out->relayed = false;
                    out->http_status = 200;
                    snprintf(out->mac, sizeof(out->mac), "%s", iface->mac);
                    snprintf(out->via, sizeof(out->via), "%s",
                             (local_device_name && local_device_name[0]) ? local_device_name : "This PC");
                }
            } else if (!last_local_err[0]) {
                last_local_status = status;
                snprintf(last_local_err, sizeof(last_local_err), "%s",
                         err[0] ? err : "Could not send Wake-on-LAN packet.");
            }
            continue;
        }

        if (timed_out) continue;
        const char *bcast = (broadcast_override && broadcast_override[0])
                                ? broadcast_override
                                : NULL;
        for (size_t p = 0; p < online_peer_count; ++p) {
            const tr_wol_online_peer_t *peer = &online_peers[p];
            if (!peer->available || !peer->dns[0]) continue;
            if (!tr_wol_matches_subnet(peer->lans, peer->lan_count, iface->subnet, iface->ip)) {
                continue;
            }
            int64_t rem = (deadline_ms > 0) ? (deadline_ms - wol_now_ms()) : 5000;
            if (deadline_ms > 0 && rem <= 0) {
                if (!last_relay_err[0]) {
                    snprintf(last_relay_err, sizeof(last_relay_err), "Wake-on-LAN relay timed out.");
                }
                timed_out = true;
                break;
            }
            char via[128] = {0};
            char err[192] = {0};
            int rc = 0;
            if (relay_fn) {
                rc = relay_fn(peer->dns, iface->mac, bcast, via, sizeof(via),
                              err, sizeof(err), fn_ctx);
            } else {
                int tms = (rem < 5000) ? (int)rem : 5000;
                rc = tr_wol_relay_https_timeout(peer->dns, iface->mac, bcast, tms,
                                                via, sizeof(via), err, sizeof(err));
            }
            if (rc == 0) {
                if (!sent_any) {
                    sent_any = true;
                    out->ok = true;
                    out->relayed = true;
                    out->http_status = 200;
                    snprintf(out->mac, sizeof(out->mac), "%s", iface->mac);
                    snprintf(out->via, sizeof(out->via), "%s",
                             via[0] ? via : (peer->name[0] ? peer->name : peer->dns));
                }
                break;
            }
            if (err[0]) snprintf(last_relay_err, sizeof(last_relay_err), "%s", err);
        }
    }

    if (sent_any) return;

    if (last_local_err[0]) {
        out->http_status = last_local_status ? last_local_status : 500;
        snprintf(out->error, sizeof(out->error), "%s", last_local_err);
        return;
    }

    if (last_relay_err[0]) {
        out->http_status = 502;
        snprintf(out->error, sizeof(out->error), "%s", last_relay_err);
        return;
    }

    char subnets[128] = {0};
    size_t slen = 0;
    for (size_t i = 0; i < iface_count && slen + 2 < sizeof(subnets); ++i) {
        const char *label = interfaces[i].subnet[0] ? interfaces[i].subnet : interfaces[i].ip;
        if (!label[0]) continue;
        int n = snprintf(subnets + slen, sizeof(subnets) - slen, "%s%s",
                         slen > 0 ? ", " : "", label);
        if (n > 0) slen += (size_t)n;
    }
    out->http_status = 409;
    snprintf(out->error, sizeof(out->error),
             "Not on %s and no online TailRemote peer on that LAN is available to relay Wake-on-LAN.",
             subnets[0] ? subnets : "target LAN");
}

void tr_wol_wake_interfaces(const tr_lan_iface_t *interfaces, size_t iface_count,
                            const char *broadcast_override,
                            const tr_wol_online_peer_t *online_peers, size_t online_peer_count,
                            const char *local_device_name,
                            const tr_lan_iface_t *local_lans, size_t local_lan_count,
                            tr_wol_local_send_fn local_fn,
                            tr_wol_relay_send_fn relay_fn,
                            void *fn_ctx,
                            tr_wol_wake_result_t *out) {
    tr_wol_wake_interfaces_deadline(interfaces, iface_count, broadcast_override,
                                    online_peers, online_peer_count, local_device_name,
                                    local_lans, local_lan_count, local_fn, relay_fn, fn_ctx,
                                    wol_now_ms() + TR_WOL_WAKE_DEADLINE_MS, out);
}
