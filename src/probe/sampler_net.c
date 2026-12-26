/* Network counters (NET_RT_IFLIST2 / /proc/net/dev), IPv4, Ethernet & Wi-Fi. */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include "counter.h"
#include "sampler.h"
#include "sampler_internal.h"
#if defined(__APPLE__)
#include <sys/sysctl.h>
#endif

static inline double now_seconds(void) { return probe_now_seconds(); }
static inline int64_t clamp_i64(uint64_t v) { return probe_clamp_i64(v); }
static inline uint64_t hash_name(const char *name) { return probe_hash_name(name); }
static inline int counter_update(ProbeCounterState *st, const ProbeSample *samples,
                                 int n, double now,
                                 int64_t *rate_in, int64_t *rate_out,
                                 uint64_t *sess_in, uint64_t *sess_out) {
    return probe_counter_update(st, samples, n, now, rate_in, rate_out, sess_in, sess_out);
}
static inline ProbeEnt *find_ent(ProbeCounterState *st, uint64_t id) {
    return probe_counter_find(st, id);
}

/* Published network state. kind: 0=eth name 1=eth ip 2=wifi name 3=wifi ip */
static ProbeCounterState net_state;
static int net_available = 0;
static int64_t net_down = -1, net_up = -1, net_sess_down = -1, net_sess_up = -1;
static char eth_name[32] = "", eth_ip[64] = "", wifi_name[32] = "", wifi_ip[64] = "";
static int64_t eth_down = -1, eth_up = -1, eth_sess_down = -1, eth_sess_up = -1;
static int64_t wifi_down = -1, wifi_up = -1, wifi_sess_down = -1, wifi_sess_up = -1;
static double last_net_refresh = -1000.0, last_ip_refresh = -1000.0;
static int64_t diag_net_ms = -1;
static int64_t diag_classify_count = 0, diag_ip_count = 0;

/* IPv4 per interface name via getifaddrs (portable). Cadence-limited
 * by caller. Non-link-local preferred. */
#include <arpa/inet.h>
#include <ifaddrs.h>
#include <net/if.h>
#include <netinet/in.h>
#include <sys/socket.h>
static void refresh_ips(void) {
    struct ifaddrs *list = NULL;
    if (getifaddrs(&list) != 0 || !list) {
        eth_ip[0] = wifi_ip[0] = '\0'; /* never show a stale IP */
        return;
    }
    char eth_best[64] = "", wifi_best[64] = "";
    int eth_ll = 1, wifi_ll = 1;
    for (struct ifaddrs *p = list; p; p = p->ifa_next) {
        if (!p->ifa_name || !p->ifa_addr) continue;
        if (p->ifa_addr->sa_family != AF_INET) continue;
        if ((p->ifa_flags & IFF_UP) == 0) continue;
        char host[64] = "";
        struct sockaddr_in *sin = (struct sockaddr_in *)p->ifa_addr;
        if (!inet_ntop(AF_INET, &sin->sin_addr, host, sizeof(host))) continue;
        int ll = strncmp(host, "169.254.", 8) == 0;
        if (eth_name[0] && strcmp(p->ifa_name, eth_name) == 0 &&
            (eth_best[0] == '\0' || (eth_ll && !ll))) {
            strncpy(eth_best, host, sizeof(eth_best) - 1); eth_ll = ll;
        }
        if (wifi_name[0] && strcmp(p->ifa_name, wifi_name) == 0 &&
            (wifi_best[0] == '\0' || (wifi_ll && !ll))) {
            strncpy(wifi_best, host, sizeof(wifi_best) - 1); wifi_ll = ll;
        }
    }
    freeifaddrs(list);
    strncpy(eth_ip, eth_best, sizeof(eth_ip) - 1); eth_ip[sizeof(eth_ip)-1] = '\0';
    strncpy(wifi_ip, wifi_best, sizeof(wifi_ip) - 1); wifi_ip[sizeof(wifi_ip)-1] = '\0';
}

typedef struct {
    char name[32];
    uint64_t id, in, out;
    int type; /* 1 eth 2 wifi 3 other physical */
} NetIface;

#if defined(__APPLE__)
#include <SystemConfiguration/SystemConfiguration.h>
/* Default-route primary interface via SCDynamicStore, cached 30 s.
 * Returns NULL when unknown (selection falls back to lowest name). */
static char primary_iface[32] = "";
static double primary_iface_expiry = -1000.0;
static const char *primary_interface_name(double now) {
    if (now < primary_iface_expiry)
        return primary_iface[0] ? primary_iface : NULL;
    primary_iface_expiry = now + 30.0;
    primary_iface[0] = '\0';
    SCDynamicStoreRef store =
        SCDynamicStoreCreate(NULL, CFSTR("m4-monitor"), NULL, NULL);
    if (!store) return NULL;
    CFDictionaryRef dict = SCDynamicStoreCopyValue(
        store, CFSTR("State:/Network/Global/IPv4"));
    CFRelease(store);
    if (!dict) return NULL;
    if (CFGetTypeID(dict) == CFDictionaryGetTypeID()) {
        CFStringRef name = (CFStringRef)CFDictionaryGetValue(
            dict, CFSTR("PrimaryInterface"));
        if (name && CFGetTypeID(name) == CFStringGetTypeID())
            CFStringGetCString(name, primary_iface, sizeof(primary_iface),
                               kCFStringEncodingUTF8);
    }
    CFRelease(dict);
    return primary_iface[0] ? primary_iface : NULL;
}
#else
static const char *primary_interface_name(double now) {
    (void)now;
    return NULL;
}
#endif

static void publish_network(NetIface *ifaces, int n, double now) {
    ProbeSample samples[PROBE_MAX_ENTS];
    for (int i = 0; i < n; i++) {
        samples[i].id = ifaces[i].id;
        samples[i].in = ifaces[i].in;
        samples[i].out = ifaces[i].out;
    }
    uint64_t si = 0, so = 0;
    counter_update(&net_state, samples, n, now,
                   &net_down, &net_up, &si, &so);
    net_sess_down = clamp_i64(si);
    net_sess_up = clamp_i64(so);
    net_available = n > 0;
    /* Pick eth/wifi deterministically: the default-route primary
     * interface wins for its kind; otherwise the lowest BSD name
     * (en0 before a dock's en5). Lifetime traffic is NOT used: a busy
     * dock must not steal the Eth row from the primary interface. */
    int eth_idx = -1, wifi_idx = -1;
    const char *primary = primary_interface_name(now);
    for (int i = 0; i < n; i++) {
        if (!primary || strcmp(ifaces[i].name, primary) != 0) continue;
        if (ifaces[i].type == 1) eth_idx = i;
        if (ifaces[i].type == 2) wifi_idx = i;
    }
    for (int i = 0; i < n; i++) {
        if (ifaces[i].type == 1 && eth_idx < 0) eth_idx = i;
        else if (ifaces[i].type == 1 &&
                 strcmp(ifaces[i].name, ifaces[eth_idx].name) < 0 &&
                 (!primary || strcmp(ifaces[eth_idx].name, primary) != 0))
            eth_idx = i;
        if (ifaces[i].type == 2 && wifi_idx < 0) wifi_idx = i;
        else if (ifaces[i].type == 2 &&
                 strcmp(ifaces[i].name, ifaces[wifi_idx].name) < 0 &&
                 (!primary || strcmp(ifaces[wifi_idx].name, primary) != 0))
            wifi_idx = i;
    }
    eth_down = eth_up = eth_sess_down = eth_sess_up = -1;
    wifi_down = wifi_up = wifi_sess_down = wifi_sess_up = -1;
    char old_eth[32], old_wifi[32];
    strncpy(old_eth, eth_name, sizeof(old_eth));
    strncpy(old_wifi, wifi_name, sizeof(old_wifi));
    eth_name[0] = wifi_name[0] = '\0';
    if (eth_idx >= 0) {
        strncpy(eth_name, ifaces[eth_idx].name, sizeof(eth_name) - 1);
        ProbeEnt *e = find_ent(&net_state, ifaces[eth_idx].id);
        if (e) {
            eth_down = e->rate_in; eth_up = e->rate_out;
            if (e->prev_in >= e->base_in)
                eth_sess_down = clamp_i64(e->prev_in - e->base_in);
            if (e->prev_out >= e->base_out)
                eth_sess_up = clamp_i64(e->prev_out - e->base_out);
        }
    }
    if (wifi_idx >= 0) {
        strncpy(wifi_name, ifaces[wifi_idx].name, sizeof(wifi_name) - 1);
        ProbeEnt *e = find_ent(&net_state, ifaces[wifi_idx].id);
        if (e) {
            wifi_down = e->rate_in; wifi_up = e->rate_out;
            if (e->prev_in >= e->base_in)
                wifi_sess_down = clamp_i64(e->prev_in - e->base_in);
            if (e->prev_out >= e->base_out)
                wifi_sess_up = clamp_i64(e->prev_out - e->base_out);
        }
    }
    int ip_due = (now - last_ip_refresh >= 30.0) ||
                 (((eth_name[0] && eth_ip[0] == '\0') ||
                   (wifi_name[0] && wifi_ip[0] == '\0')) &&
                  (now - last_ip_refresh >= 10.0)) ||
                 strcmp(old_eth, eth_name) != 0 ||
                 strcmp(old_wifi, wifi_name) != 0;
    if (ip_due) {
        refresh_ips();
        diag_ip_count++;
        last_ip_refresh = now;
    }
}

#if defined(__APPLE__)
#include <CoreFoundation/CoreFoundation.h>
#include <SystemConfiguration/SystemConfiguration.h>
#include <errno.h>
#include <net/route.h>

/* Classification cache: ONE batch SCNetworkInterfaceCopyAll() fills
 * every entry; authoritative types cached 300 s, other 60 s, and a
 * batch runs at most every 30 s. This is the PR #41 lesson: never
 * enumerate per interface per tick. */
typedef struct { char name[32]; int type; double expiry; } TypeEnt;
static TypeEnt type_cache[64];
static int type_cache_count = 0;
static double last_type_batch = -1000.0;

static int classify_lookup(const char *name, double now) {
    for (int i = 0; i < type_cache_count; i++)
        if (strcmp(type_cache[i].name, name) == 0 &&
            now < type_cache[i].expiry)
            return type_cache[i].type;
    return 0; /* unknown */
}
static void classify_store(const char *name, int type, double now) {
    double ttl = (type == 1 || type == 2) ? 300.0 : 60.0;
    for (int i = 0; i < type_cache_count; i++) {
        if (strcmp(type_cache[i].name, name) == 0) {
            type_cache[i].type = type;
            type_cache[i].expiry = now + ttl;
            return;
        }
    }
    if (type_cache_count >= 64) {
        /* evict soonest-expiring */
        int victim = 0;
        for (int i = 1; i < type_cache_count; i++)
            if (type_cache[i].expiry < type_cache[victim].expiry) victim = i;
        type_cache[victim] = type_cache[--type_cache_count];
    }
    TypeEnt *e = &type_cache[type_cache_count++];
    strncpy(e->name, name, sizeof(e->name) - 1);
    e->name[sizeof(e->name) - 1] = '\0';
    e->type = type;
    e->expiry = now + ttl;
}
static void classify_batch(double now) {
    if (now - last_type_batch < 30.0) return;
    last_type_batch = now;
    diag_classify_count++;
    CFArrayRef ifaces = SCNetworkInterfaceCopyAll();
    if (!ifaces) return;
    CFIndex count = CFArrayGetCount(ifaces);
    for (CFIndex i = 0; i < count; i++) {
        SCNetworkInterfaceRef iface =
            (SCNetworkInterfaceRef)CFArrayGetValueAtIndex(ifaces, i);
        CFStringRef bsd = SCNetworkInterfaceGetBSDName(iface);
        if (!bsd) continue;
        char name[32] = "";
        if (!CFStringGetCString(bsd, name, sizeof(name),
                                kCFStringEncodingUTF8)) continue;
        CFStringRef type = SCNetworkInterfaceGetInterfaceType(iface);
        int t = 3;
        if (type && CFStringCompare(type, kSCNetworkInterfaceTypeEthernet, 0) == kCFCompareEqualTo) t = 1;
        else if (type && CFStringCompare(type, kSCNetworkInterfaceTypeIEEE80211, 0) == kCFCompareEqualTo) t = 2;
        classify_store(name, t, now);
    }
    CFRelease(ifaces);
}

/* Interface name by index, revalidated every 60 s. if_indextoname()
 * internally enumerates addresses (getifaddrs), so calling it per
 * interface per tick was the v3 pattern MiniMonitor's PR #41 removed. */
typedef struct { uint32_t index; char name[IFNAMSIZ]; double expiry; } NameEnt;
static NameEnt name_cache[64];
static int name_cache_count = 0;
static const char *cached_if_name(uint32_t index, double now) {
    for (int i = 0; i < name_cache_count; i++)
        if (name_cache[i].index == index && now < name_cache[i].expiry)
            return name_cache[i].name;
    char name[IFNAMSIZ] = "";
    if (!if_indextoname(index, name)) return NULL;
    NameEnt *e = NULL;
    for (int i = 0; i < name_cache_count; i++)
        if (name_cache[i].index == index) e = &name_cache[i];
    if (!e) {
        if (name_cache_count >= 64) {
            int victim = 0;
            for (int i = 1; i < name_cache_count; i++)
                if (name_cache[i].expiry < name_cache[victim].expiry)
                    victim = i;
            name_cache[victim] = name_cache[--name_cache_count];
        }
        e = &name_cache[name_cache_count++];
        e->index = index;
    }
    strncpy(e->name, name, sizeof(e->name) - 1);
    e->name[sizeof(e->name) - 1] = '\0';
    e->expiry = now + 60.0;
    return e->name;
}
static uint8_t *net_buf = NULL;
static size_t net_buf_cap = 0;

int64_t probe_network_refresh(void) {
    double now = now_seconds();
    if (now < 0) return 0;
    if (now - last_net_refresh < 0.4) return net_available ? 1 : 0;
    last_net_refresh = now;
    int mib[6] = {CTL_NET, PF_ROUTE, 0, 0, NET_RT_IFLIST2, 0};
    /* One sysctl into the cached buffer (sized 2x the last list): the
     * size-probe call made the kernel build the whole list twice per
     * tick. Only when the buffer is missing/too small do we probe the
     * size, grow, and retry once; a truncated list is never parsed. */
    if (!net_buf) {
        size_t need = 0;
        if (sysctl(mib, 6, NULL, &need, NULL, 0) != 0 || need == 0) {
            net_available = 0; net_down = net_up = -1; return 0;
        }
        net_buf = (uint8_t *)realloc(NULL, need * 2);
        if (!net_buf) { net_available = 0; return 0; }
        net_buf_cap = need * 2;
    }
    uint8_t *buf = net_buf;
    size_t len = net_buf_cap;
    if (sysctl(mib, 6, buf, &len, NULL, 0) != 0) {
        size_t need = 0;
        if (sysctl(mib, 6, NULL, &need, NULL, 0) != 0 || need == 0 ||
            need * 2 <= net_buf_cap) {
            net_available = 0; net_down = net_up = -1; return 0;
        }
        uint8_t *grown = (uint8_t *)realloc(net_buf, need * 2);
        if (!grown) { net_available = 0; return 0; }
        net_buf = grown;
        net_buf_cap = need * 2;
        buf = net_buf;
        len = net_buf_cap;
        if (sysctl(mib, 6, buf, &len, NULL, 0) != 0) {
            net_available = 0; net_down = net_up = -1; return 0;
        }
    }
    if (len == 0) {
        net_available = 0; net_down = net_up = -1; return 0;
    }
    NetIface ifaces[PROBE_MAX_ENTS];
    int n = 0, need_classify = 0, parse_ok = 1;
    size_t offset = 0;
    while (offset < len) {
        if (len - offset < 4) { parse_ok = 0; break; }
        uint16_t msglen = 0; uint8_t msgtype = 0;
        memcpy(&msglen, buf + offset, sizeof(msglen));
        memcpy(&msgtype, buf + offset + 3, sizeof(msgtype));
        if (msglen < 4 || offset + msglen > len) { parse_ok = 0; break; }
        if (msgtype == RTM_IFINFO2) {
            if (msglen < sizeof(struct if_msghdr2)) { parse_ok = 0; break; }
            struct if_msghdr2 m;
            memcpy(&m, buf + offset, sizeof(m));
            uint32_t flags = (uint32_t)m.ifm_flags;
            if ((flags & IFF_LOOPBACK) == 0 &&
                (flags & (IFF_UP | IFF_RUNNING)) == (IFF_UP | IFF_RUNNING) &&
                m.ifm_index != 0) {
                const char *name = cached_if_name(m.ifm_index, now);
                if (!name) {
                    /* An up/running interface we cannot identify could
                     * be eligible: refuse a partial total. */
                    parse_ok = 0;
                    break;
                }
                if (strncmp(name, "en", 2) == 0 ||
                    strncmp(name, "pdp_ip", 6) == 0) {
                    if (n >= PROBE_MAX_ENTS) { parse_ok = 0; break; }
                    {
                        NetIface *f = &ifaces[n++];
                        strncpy(f->name, name, sizeof(f->name) - 1);
                        f->name[sizeof(f->name) - 1] = '\0';
                        f->id = hash_name(name) ^ ((uint64_t)m.ifm_index << 48);
                        f->in = m.ifm_data.ifi_ibytes;
                        f->out = m.ifm_data.ifi_obytes;
                        f->type = classify_lookup(name, now);
                        if (f->type == 0) need_classify = 1;
                    }
                }
            }
        }
        offset += msglen;
    }
    if (!parse_ok) {
        net_available = 0; net_down = net_up = -1;
        net_state.has_baseline = 0;
        return 0;
    }
    if (need_classify) {
        classify_batch(now);
        for (int i = 0; i < n; i++) {
            ifaces[i].type = classify_lookup(ifaces[i].name, now);
            if (ifaces[i].type == 0) {
                /* Absent from the SC list: negative-cache as other for
                 * 60 s instead of retriggering a batch every tick. */
                ifaces[i].type = 3;
                classify_store(ifaces[i].name, 3, now);
            }
        }
    }
    publish_network(ifaces, n, now);
    double done = now_seconds();
    if (done >= now) diag_net_ms = (int64_t)((done - now) * 1000.0);
    return net_available ? 1 : 0;
}
#else
int64_t probe_network_refresh(void) {
    double now = now_seconds();
    if (now < 0) return 0;
    if (now - last_net_refresh < 0.4) return net_available ? 1 : 0;
    last_net_refresh = now;
    FILE *f = fopen("/proc/net/dev", "r");
    if (!f) { net_available = 0; net_down = net_up = -1; return 0; }
    NetIface ifaces[PROBE_MAX_ENTS];
    int n = 0;
    char line[512];
    while (fgets(line, sizeof(line), f)) {
        char *colon = strchr(line, ':');
        if (!colon) continue;
        char name[32] = "";
        if (sscanf(line, " %31[^:]", name) != 1) continue;
        if (strcmp(name, "lo") == 0) continue;
        if (strncmp(name, "veth", 4) == 0 || strncmp(name, "docker", 6) == 0 ||
            strncmp(name, "br-", 3) == 0 || strncmp(name, "virbr", 5) == 0 ||
            strncmp(name, "tun", 3) == 0 || strncmp(name, "tap", 3) == 0 ||
            strncmp(name, "wg", 2) == 0) continue;
        unsigned long long v[16] = {0};
        int got = sscanf(colon + 1,
            "%llu %llu %llu %llu %llu %llu %llu %llu %llu %llu %llu %llu %llu %llu %llu %llu",
            &v[0],&v[1],&v[2],&v[3],&v[4],&v[5],&v[6],&v[7],
            &v[8],&v[9],&v[10],&v[11],&v[12],&v[13],&v[14],&v[15]);
        if (got < 9) continue;
        if (n >= PROBE_MAX_ENTS) { /* refuse partial total */
            fclose(f);
            net_available = 0; net_down = net_up = -1;
            net_state.has_baseline = 0;
            return 0;
        }
        NetIface *fc = &ifaces[n++];
        strncpy(fc->name, name, sizeof(fc->name) - 1);
        fc->name[sizeof(fc->name) - 1] = '\0';
        fc->id = hash_name(name);
        fc->in = v[0];
        fc->out = v[8];
        char path[128];
        snprintf(path, sizeof(path), "/sys/class/net/%s/wireless", name);
        fc->type = (access(path, F_OK) == 0 ||
                    strncmp(name, "wl", 2) == 0) ? 2 : 1;
    }
    fclose(f);
    publish_network(ifaces, n, now);
    double done = now_seconds();
    if (done >= now) diag_net_ms = (int64_t)((done - now) * 1000.0);
    return net_available ? 1 : 0;
}
#endif

int64_t probe_net_down_bps(void) { return net_down; }
int64_t probe_net_up_bps(void) { return net_up; }
int64_t probe_net_session_down_bytes(void) { return net_sess_down; }
int64_t probe_net_session_up_bytes(void) { return net_sess_up; }
int64_t probe_eth_down_bps(void) { return eth_down; }
int64_t probe_eth_up_bps(void) { return eth_up; }
int64_t probe_eth_session_down_bytes(void) { return eth_sess_down; }
int64_t probe_eth_session_up_bytes(void) { return eth_sess_up; }
int64_t probe_wifi_down_bps(void) { return wifi_down; }
int64_t probe_wifi_up_bps(void) { return wifi_up; }
int64_t probe_wifi_session_down_bytes(void) { return wifi_sess_down; }
int64_t probe_wifi_session_up_bytes(void) { return wifi_sess_up; }
int64_t probe_diag_net_ms(void) { return diag_net_ms; }
int64_t probe_diag_classify_count(void) { return diag_classify_count; }
int64_t probe_diag_ip_count(void) { return diag_ip_count; }

const char *probe_net_text(int64_t kind) {
    switch (kind) {
        case 0: return eth_name;
        case 1: return eth_ip;
        case 2: return wifi_name;
        case 3: return wifi_ip;
        default: return "";
    }
}

void probe_net_on_wake(void) {
    /* Break rate continuity without erasing session byte totals. */
    net_state.has_baseline = 0;
    net_state.rebase_next = 1;
    net_down = net_up = -1;
    eth_down = eth_up = wifi_down = wifi_up = -1;
    last_net_refresh = -1000.0;
    last_ip_refresh = -1000.0;
#if defined(__APPLE__)
    name_cache_count = 0;
    type_cache_count = 0;
    last_type_batch = -1000.0;
#endif
}
