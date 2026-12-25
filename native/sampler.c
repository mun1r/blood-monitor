#include "sampler.h"

#include <string.h>

/*
 * Trimmed from the proven blood-monitor sampler at 362b74c, keeping only
 * the six metrics shown by m4-monitor and their original definitions:
 *
 *   CPU     host_processor_info(PROCESSOR_CPU_LOAD_INFO) tick deltas
 *   GPU     IOAccelerator PerformanceStatistics "Device Utilization %"
 *   RAM     App + Wired + Compressed from HOST_VM_INFO64, over hw.memsize
 *   Disk    physical IOBlockStorageDriver byte counters (virtual excluded)
 *   Network NET_RT_IFLIST2 64-bit counters, up/running en/pdp_ip names
 *   Power   AppleSMC PSTR (overall system power)
 *
 * Rate rules are unchanged: actual elapsed monotonic time, no rate on the
 * first sample, after a counter-set change/reset, outside 0.4..15 s, or
 * after sleep/wake. Unavailable is -1, never a fabricated zero.
 * Cadence gates are unchanged too: network/disk 0.4 s, GPU 0.8 s,
 * power 6 s. Non-Apple builds compile as honest unavailable stubs.
 */

#if !defined(__APPLE__)

int m4_sample(M4Snapshot *out) {
    if (!out) return 0;
    memset(out, 0xff, sizeof(*out)); /* every int64 field = -1 */
    return 0;
}

void m4_reset_baselines(void) {}

#else

#include <CoreFoundation/CoreFoundation.h>
#include <IOKit/IOKitLib.h>
#include <IOKit/storage/IOBlockStorageDriver.h>
#include <IOKit/storage/IOStorageProtocolCharacteristics.h>
#include <errno.h>
#include <mach/mach.h>
#include <mach/mach_time.h>
#include <math.h>
#include <net/if.h>
#include <net/route.h>
#include <stdint.h>
#include <stdlib.h>
#include <sys/sysctl.h>
#include <time.h>
#include <unistd.h>

#ifdef kIOMainPortDefault
#define M4_IO_MAIN_PORT kIOMainPortDefault
#else
#define M4_IO_MAIN_PORT MACH_PORT_NULL
#endif

/* ---- clocks and sleep/wake detection ---- */

/* Monotonic awake clock (pauses during system sleep). */
static double now_seconds(void) {
    return (double)clock_gettime_nsec_np(CLOCK_UPTIME_RAW) / 1e9;
}

/* Monotonic continuous clock (advances during system sleep, immune to NTP). */
static double continuous_seconds(void) {
    static mach_timebase_info_data_t tb = {0, 0};
    if (tb.denom == 0) mach_timebase_info(&tb);
    if (tb.denom == 0) return -1.0;
    uint64_t ticks = mach_continuous_time();
    return (double)ticks * (double)tb.numer / (double)tb.denom / 1e9;
}

static double last_wake_awake = -1.0;
static double last_wake_cont = -1.0;
static void handle_wake(void);

/* >5 s divergence between continuous and awake clocks means the machine
 * slept between ticks. */
static int sleep_gap_detected(double prev_awake, double cur_awake,
                              double prev_cont, double cur_cont) {
    if (prev_awake < 0.0 || cur_awake < 0.0 ||
        prev_cont < 0.0 || cur_cont < 0.0)
        return 0;
    return ((cur_cont - prev_cont) - (cur_awake - prev_awake)) > 5.0;
}

static void check_wake(void) {
    double awake = now_seconds();
    double cont = continuous_seconds();
    if (sleep_gap_detected(last_wake_awake, awake, last_wake_cont, cont))
        handle_wake();
    if (awake >= 0.0 && cont >= 0.0) {
        last_wake_awake = awake;
        last_wake_cont = cont;
    }
}

static mach_port_t host_port(void) {
    static mach_port_t port = MACH_PORT_NULL;
    if (port == MACH_PORT_NULL) port = mach_host_self();
    return port;
}

/* ---- CPU total percent x10 ---- */

static processor_info_array_t prev_cpu_info = NULL;
static mach_msg_type_number_t prev_cpu_info_count = 0;
static double prev_cpu_time = -1.0;

static void clear_cpu_baseline(void) {
    if (prev_cpu_info) {
        vm_deallocate(mach_task_self_, (vm_address_t)prev_cpu_info,
                      (vm_size_t)prev_cpu_info_count * sizeof(integer_t));
        prev_cpu_info = NULL;
        prev_cpu_info_count = 0;
    }
    prev_cpu_time = -1.0;
}

static int64_t sample_cpu_percent_x10(double now) {
    if (prev_cpu_info && prev_cpu_time >= 0.0) {
        double elapsed = now - prev_cpu_time;
        if (elapsed < 0.4) return -1; /* baseline not advanced */
        if (elapsed > 15.0) clear_cpu_baseline();
    }

    natural_t num_cpus = 0;
    processor_info_array_t info = NULL;
    mach_msg_type_number_t num_info = 0;
    if (host_processor_info(host_port(), PROCESSOR_CPU_LOAD_INFO,
                            &num_cpus, &info, &num_info) != KERN_SUCCESS ||
        !info) {
        return -1;
    }

    int curr_max = (int)(num_info / CPU_STATE_MAX);
    int safe_curr = (int)num_cpus;
    if (curr_max < safe_curr) safe_curr = curr_max;

    int64_t result = -1;
    if (prev_cpu_info) {
        int prev_max = (int)(prev_cpu_info_count / CPU_STATE_MAX);
        int safe = safe_curr < prev_max ? safe_curr : prev_max;
        double busy = 0.0, total = 0.0;
        for (int i = 0; i < safe; i++) {
            int off = CPU_STATE_MAX * i;
            double user = (double)((uint32_t)info[off + CPU_STATE_USER] -
                                   (uint32_t)prev_cpu_info[off + CPU_STATE_USER]);
            double sys = (double)((uint32_t)info[off + CPU_STATE_SYSTEM] -
                                  (uint32_t)prev_cpu_info[off + CPU_STATE_SYSTEM]);
            double nice = (double)((uint32_t)info[off + CPU_STATE_NICE] -
                                   (uint32_t)prev_cpu_info[off + CPU_STATE_NICE]);
            double idle = (double)((uint32_t)info[off + CPU_STATE_IDLE] -
                                   (uint32_t)prev_cpu_info[off + CPU_STATE_IDLE]);
            busy += user + sys + nice;
            total += user + sys + nice + idle;
        }
        if (total > 0.0) {
            double pct = busy / total * 1000.0; /* x10 */
            if (pct < 0.0) pct = 0.0;
            if (pct > 1000.0) pct = 1000.0;
            result = (int64_t)(pct + 0.5);
        }
    }

    clear_cpu_baseline();
    prev_cpu_info = info;
    prev_cpu_info_count = num_info;
    prev_cpu_time = now;
    return result;
}

/* ---- RAM: App + Wired + Compressed over hw.memsize ---- */

static int64_t total_memory_bytes(void) {
    uint64_t memsize = 0;
    size_t size = sizeof(memsize);
    if (sysctlbyname("hw.memsize", &memsize, &size, NULL, 0) == 0 &&
        memsize > 0 && memsize <= (uint64_t)INT64_MAX) {
        return (int64_t)memsize;
    }
    return -1;
}

static int64_t sample_ram_used_bytes(int64_t total) {
    mach_port_t host = host_port();
    vm_size_t page_size = 0;
    if (host_page_size(host, &page_size) != KERN_SUCCESS || page_size == 0)
        return -1;
    vm_statistics64_data_t stats;
    mach_msg_type_number_t count = HOST_VM_INFO64_COUNT;
    if (host_statistics64(host, HOST_VM_INFO64, (host_info64_t)&stats,
                          &count) != KERN_SUCCESS) {
        return -1;
    }
    uint64_t app_pages = stats.internal_page_count >= stats.purgeable_count
                             ? (uint64_t)(stats.internal_page_count -
                                          stats.purgeable_count)
                             : 0;
    uint64_t used_pages = app_pages + stats.wire_count +
                          stats.compressor_page_count;
    double used_bytes = (double)used_pages * (double)page_size;
    if (total <= 0 || used_bytes > (double)total * 1.05) return -1;
    if (used_bytes > (double)total) used_bytes = (double)total;
    return (int64_t)used_bytes;
}

/* ---- shared counter state for disk and network rates ---- */

#define M4_MAX_ENTS 64

typedef struct {
    uint64_t id;
    uint64_t prev_in, prev_out;
    int seen;
} CounterEnt;

typedef struct {
    CounterEnt ents[M4_MAX_ENTS];
    int count;
    double prev_time;
    int has_baseline;
} CounterState;

typedef struct { uint64_t id, in, out; } CounterSample;

static uint64_t sat_add(uint64_t a, uint64_t b) {
    return UINT64_MAX - a < b ? UINT64_MAX : a + b;
}

static uint64_t hash_name(const char *name) {
    uint64_t h = 1469598103934665603ULL;
    for (const unsigned char *p = (const unsigned char *)name; *p; p++) {
        h ^= *p;
        h *= 1099511628211ULL;
    }
    return h != 0 ? h : 1;
}

/* Rate only with a previous baseline, an unchanged identity set, no
 * counter reset, and an actual elapsed interval of 0.4..15 s. The
 * baseline always advances to the current counters. */
static void counter_update(CounterState *st, const CounterSample *samples,
                           int n, double now,
                           int64_t *rate_in, int64_t *rate_out) {
    *rate_in = *rate_out = -1;
    double elapsed = st->has_baseline ? now - st->prev_time : 0.0;
    int set_changed = (n != st->count);
    int reset = 0;
    uint64_t delta_in = 0, delta_out = 0;

    for (int i = 0; i < st->count; i++) st->ents[i].seen = 0;

    int i = 0;
    while (i < st->count) {
        int present = 0;
        for (int s = 0; s < n; s++)
            if (samples[s].id == st->ents[i].id) present = 1;
        if (present) {
            i++;
            continue;
        }
        set_changed = 1;
        st->ents[i] = st->ents[--st->count];
    }

    for (int s = 0; s < n; s++) {
        CounterEnt *e = NULL;
        for (int k = 0; k < st->count; k++)
            if (st->ents[k].id == samples[s].id) e = &st->ents[k];
        if (!e) {
            if (st->count >= M4_MAX_ENTS) {
                set_changed = 1;
                continue;
            }
            set_changed = 1;
            e = &st->ents[st->count++];
            e->id = samples[s].id;
            e->prev_in = samples[s].in;
            e->prev_out = samples[s].out;
            e->seen = 1;
            continue;
        }
        e->seen = 1;
        if (samples[s].in < e->prev_in) reset = 1;
        else delta_in = sat_add(delta_in, samples[s].in - e->prev_in);
        if (samples[s].out < e->prev_out) reset = 1;
        else delta_out = sat_add(delta_out, samples[s].out - e->prev_out);
        e->prev_in = samples[s].in;
        e->prev_out = samples[s].out;
    }

    if (st->has_baseline && !set_changed && !reset &&
        elapsed >= 0.4 && elapsed <= 15.0 && n > 0) {
        *rate_in = (int64_t)((double)delta_in / elapsed);
        *rate_out = (int64_t)((double)delta_out / elapsed);
    }
    st->prev_time = now;
    st->has_baseline = 1;
}

/* ---- network aggregate: NET_RT_IFLIST2, en* / pdp_ip, up + running ---- */

static CounterState net_state;
static int net_available = 0;
static int64_t net_down = -1, net_up = -1;
static double last_net_refresh = -1000.0;

/* Interface name by index, revalidated every 60 s. if_indextoname()
 * internally enumerates addresses, so it must not run per tick. */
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

static void refresh_network(double now) {
    if (now - last_net_refresh < 0.4) return;
    last_net_refresh = now;

    int mib[6] = {CTL_NET, PF_ROUTE, 0, 0, NET_RT_IFLIST2, 0};
    size_t len = 0;
    if (sysctl(mib, 6, NULL, &len, NULL, 0) != 0 || len == 0 ||
        len > SIZE_MAX / 2) {
        net_available = 0;
        net_down = net_up = -1;
        net_state.has_baseline = 0;
        return;
    }
    if (len * 2 > net_buf_cap) {
        uint8_t *grown = (uint8_t *)realloc(net_buf, len * 2);
        if (!grown) {
            net_available = 0;
            net_down = net_up = -1;
            net_state.has_baseline = 0;
            return;
        }
        net_buf = grown;
        net_buf_cap = len * 2;
    }
    uint8_t *buf = net_buf;
    len = net_buf_cap;
    if (sysctl(mib, 6, buf, &len, NULL, 0) != 0 || len == 0) {
        net_available = 0;
        net_down = net_up = -1;
        net_state.has_baseline = 0;
        return;
    }

    CounterSample samples[M4_MAX_ENTS];
    int n = 0;
    int parse_ok = 1;
    size_t offset = 0;
    while (offset < len) {
        if (len - offset < 4) { parse_ok = 0; break; }
        uint16_t msglen = 0;
        uint8_t msgtype = 0;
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
                    /* An unidentifiable eligible interface would make
                     * the aggregate a partial sum: report unavailable. */
                    parse_ok = 0;
                    break;
                }
                if (strncmp(name, "en", 2) == 0 ||
                    strncmp(name, "pdp_ip", 6) == 0) {
                    if (n >= M4_MAX_ENTS) { parse_ok = 0; break; }
                    samples[n].id = hash_name(name) ^
                                    ((uint64_t)m.ifm_index << 48);
                    samples[n].in = m.ifm_data.ifi_ibytes;
                    samples[n].out = m.ifm_data.ifi_obytes;
                    n++;
                }
            }
        }
        offset += msglen;
    }

    if (!parse_ok || n == 0) {
        net_available = 0;
        net_down = net_up = -1;
        net_state.has_baseline = 0;
        return;
    }
    counter_update(&net_state, samples, n, now, &net_down, &net_up);
    net_available = 1;
}

/* ---- disk aggregate: physical IOBlockStorageDriver counters ---- */

static CounterState disk_state;
static int disk_available = 0;
static int64_t disk_read = -1, disk_write = -1;
static double last_disk_refresh = -1000.0;

static int cfnumber_i64(CFTypeRef ref, int64_t *out) {
    if (!ref || CFGetTypeID(ref) != CFNumberGetTypeID()) return 0;
    return CFNumberGetValue((CFNumberRef)ref, kCFNumberSInt64Type, out);
}

static int cfnumber_double(CFTypeRef ref, double *out) {
    if (!ref || CFGetTypeID(ref) != CFNumberGetTypeID()) return 0;
    return CFNumberGetValue((CFNumberRef)ref, kCFNumberDoubleType, out);
}

static int cfstring_equals(CFTypeRef ref, CFStringRef expected) {
    return ref && CFGetTypeID(ref) == CFStringGetTypeID() &&
           CFStringCompare((CFStringRef)ref, expected, 0) == kCFCompareEqualTo;
}

static int is_virtual_driver(io_registry_entry_t entry) {
    io_registry_entry_t parent = 0;
    if (IORegistryEntryGetParentEntry(entry, kIOServicePlane, &parent) ==
            KERN_SUCCESS &&
        parent != 0) {
        int is_img = IOObjectConformsTo(parent, "AppleDiskImageDevice") ||
                     IOObjectConformsTo(parent, "IOHDIXHDDrive");
        IOObjectRelease(parent);
        if (is_img) return 1;
    }
    CFTypeRef proto = IORegistryEntrySearchCFProperty(
        entry, kIOServicePlane, CFSTR(kIOPropertyProtocolCharacteristicsKey),
        kCFAllocatorDefault,
        kIORegistryIterateRecursively | kIORegistryIterateParents);
    if (proto) {
        int is_virtual = 0;
        if (CFGetTypeID(proto) == CFDictionaryGetTypeID()) {
            CFTypeRef interconnect = CFDictionaryGetValue(
                (CFDictionaryRef)proto,
                CFSTR(kIOPropertyPhysicalInterconnectTypeKey));
            is_virtual = cfstring_equals(
                interconnect, CFSTR(kIOPropertyPhysicalInterconnectTypeVirtual));
        }
        CFRelease(proto);
        if (is_virtual) return 1;
    }
    return 0;
}

/* Virtual verdict per registry entry ID: the recursive parent property
 * search runs once per driver, not per tick. */
typedef struct { uint64_t id; int virtual; } VirtEnt;
static VirtEnt virt_cache[64];
static int virt_cache_count = 0;

static int cached_is_virtual(io_registry_entry_t entry, uint64_t id) {
    for (int i = 0; i < virt_cache_count; i++)
        if (virt_cache[i].id == id) return virt_cache[i].virtual;
    int v = is_virtual_driver(entry);
    if (virt_cache_count >= 64) {
        memmove(&virt_cache[0], &virt_cache[1], sizeof(VirtEnt) * 63);
        virt_cache_count = 63;
    }
    virt_cache[virt_cache_count].id = id;
    virt_cache[virt_cache_count].virtual = v;
    virt_cache_count++;
    return v;
}

static void refresh_disk(double now) {
    if (now - last_disk_refresh < 0.4) return;
    last_disk_refresh = now;

    io_iterator_t iter = 0;
    if (IOServiceGetMatchingServices(
            M4_IO_MAIN_PORT, IOServiceMatching("IOBlockStorageDriver"),
            &iter) != KERN_SUCCESS) {
        disk_available = 0;
        disk_read = disk_write = -1;
        disk_state.has_baseline = 0;
        return;
    }

    CounterSample samples[M4_MAX_ENTS];
    int n = 0;
    int ok = 1;
    io_registry_entry_t entry = 0;
    while ((entry = IOIteratorNext(iter)) != 0) {
        uint64_t registry_id = 0;
        int have_id = IORegistryEntryGetRegistryEntryID(entry, &registry_id) ==
                          KERN_SUCCESS &&
                      registry_id != 0;
        if (ok && !have_id) ok = 0; /* unidentifiable: no partial sum */
        if (ok && have_id && !cached_is_virtual(entry, registry_id)) {
            int64_t read_bytes = 0, write_bytes = 0;
            int readable = 0;
            CFTypeRef stats = IORegistryEntryCreateCFProperty(
                entry, CFSTR(kIOBlockStorageDriverStatisticsKey),
                kCFAllocatorDefault, 0);
            if (stats && CFGetTypeID(stats) == CFDictionaryGetTypeID()) {
                CFDictionaryRef dict = (CFDictionaryRef)stats;
                readable =
                    cfnumber_i64(CFDictionaryGetValue(
                                     dict,
                                     CFSTR(kIOBlockStorageDriverStatisticsBytesReadKey)),
                                 &read_bytes) &&
                    read_bytes >= 0 &&
                    cfnumber_i64(CFDictionaryGetValue(
                                     dict,
                                     CFSTR(kIOBlockStorageDriverStatisticsBytesWrittenKey)),
                                 &write_bytes) &&
                    write_bytes >= 0;
            }
            if (stats) CFRelease(stats);
            if (!readable || n >= M4_MAX_ENTS) {
                ok = 0; /* a partial sum would be a fabrication */
            } else {
                samples[n].id = registry_id;
                samples[n].in = (uint64_t)read_bytes;
                samples[n].out = (uint64_t)write_bytes;
                n++;
            }
        }
        IOObjectRelease(entry);
    }
    IOObjectRelease(iter);

    if (!ok || n == 0) {
        disk_available = 0;
        disk_read = disk_write = -1;
        disk_state.has_baseline = 0;
        return;
    }
    counter_update(&disk_state, samples, n, now, &disk_read, &disk_write);
    disk_available = 1;
}

/* ---- GPU: IOAccelerator "Device Utilization %", finite 0..100 ---- */

static int64_t gpu_percent_x10 = -1;
static double last_gpu_refresh = -1000.0;
static io_service_t gpu_service = 0;
static double last_gpu_search = -1000.0;

static int read_gpu_usage(io_service_t service, double *out) {
    if (service == 0 || !out) return 0;
    CFTypeRef prop = IORegistryEntryCreateCFProperty(
        service, CFSTR("PerformanceStatistics"), kCFAllocatorDefault, 0);
    if (!prop) return 0;
    int found = 0;
    if (CFGetTypeID(prop) == CFDictionaryGetTypeID()) {
        double value = 0.0;
        if (cfnumber_double(CFDictionaryGetValue(
                                (CFDictionaryRef)prop,
                                CFSTR("Device Utilization %")),
                            &value) &&
            isfinite(value) && value >= 0.0 && value <= 100.0) {
            *out = value;
            found = 1;
        }
    }
    CFRelease(prop);
    return found;
}

static io_service_t find_gpu_service(void) {
    io_iterator_t iter = 0;
    if (IOServiceGetMatchingServices(M4_IO_MAIN_PORT,
                                     IOServiceMatching("IOAccelerator"),
                                     &iter) != KERN_SUCCESS)
        return 0;
    io_service_t selected = 0, candidate = 0;
    while ((candidate = IOIteratorNext(iter)) != 0) {
        double usage = 0.0;
        if (read_gpu_usage(candidate, &usage)) {
            selected = candidate;
            break;
        }
        IOObjectRelease(candidate);
    }
    IOObjectRelease(iter);
    return selected;
}

static void refresh_gpu(double now) {
    if (now - last_gpu_refresh < 0.8) return; /* reuse last value */
    last_gpu_refresh = now;

    double usage = 0.0;
    int found = 0;
    if (gpu_service != 0) {
        found = read_gpu_usage(gpu_service, &usage);
        if (!found) {
            IOObjectRelease(gpu_service);
            gpu_service = 0;
        }
    }
    if (!found && gpu_service == 0 && now - last_gpu_search >= 10.0) {
        last_gpu_search = now;
        gpu_service = find_gpu_service();
        if (gpu_service != 0) {
            found = read_gpu_usage(gpu_service, &usage);
            if (!found) {
                IOObjectRelease(gpu_service);
                gpu_service = 0;
            }
        }
    }
    gpu_percent_x10 = found ? (int64_t)(usage * 10.0 + 0.5) : -1;
}

/* ---- overall Power: AppleSMC PSTR, refreshed at most every 6 s ---- */

/* AppleSMC user-client ABI (80 bytes, selector 2). Read-only commands:
 * 9 = GetKeyInfo, 5 = ReadKey. Success contract proved on the target
 * Mac: KERN_SUCCESS + result byte 0; do not require full-size output
 * or an echoed key. */
typedef struct {
    char major, minor, build, reserved[1];
    uint16_t release;
} SMcVers;
typedef struct {
    uint16_t version, length;
    uint32_t cpuPLimit, gpuPLimit, memPLimit;
} SMcPLimit;
typedef struct {
    uint32_t dataSize, dataType;
    uint8_t dataAttributes;
} SMcKeyInfo;
typedef struct {
    uint32_t key;
    SMcVers vers;
    SMcPLimit pLimitData;
    SMcKeyInfo keyInfo;
    uint8_t result, status, data8;
    uint32_t data32;
    uint8_t bytes[32];
} SMcKeyData;
_Static_assert(sizeof(SMcKeyData) == 80, "SMC key data must be 80 bytes");

static io_connect_t smc_conn = 0;
static int smc_failures = 0;
static uint32_t pstr_type = 0, pstr_size = 0;
static int pstr_present = 0;
static double last_pstr_key_attempt = -1000.0;
static int64_t power_mw = -1;
static double last_power_refresh = -1000.0;

static void smc_close(void) {
    if (smc_conn != 0) {
        IOServiceClose(smc_conn);
        smc_conn = 0;
    }
    smc_failures = 0;
    pstr_present = 0;
    last_pstr_key_attempt = -1000.0;
}

static uint32_t smc_fourcc(const char s[4]) {
    return ((uint32_t)(uint8_t)s[0] << 24) | ((uint32_t)(uint8_t)s[1] << 16) |
           ((uint32_t)(uint8_t)s[2] << 8) | (uint32_t)(uint8_t)s[3];
}

static int smc_call(SMcKeyData *in, SMcKeyData *out) {
    if (smc_conn == 0) return 0;
    size_t out_size = sizeof(*out);
    memset(out, 0, sizeof(*out));
    kern_return_t kr = IOConnectCallStructMethod(smc_conn, 2, in, sizeof(*in),
                                                 out, &out_size);
    (void)out_size;
    return kr == KERN_SUCCESS && out->result == 0;
}

static int smc_open(void) {
    if (smc_conn != 0) return 1;
    io_service_t svc = IOServiceGetMatchingService(
        M4_IO_MAIN_PORT, IOServiceMatching("AppleSMC"));
    if (svc == 0) return 0;
    io_connect_t conn = 0;
    kern_return_t kr = IOServiceOpen(svc, mach_task_self_, 0, &conn);
    IOObjectRelease(svc);
    if (kr != KERN_SUCCESS || conn == 0) return 0;
    smc_conn = conn;
    return 1;
}

static int smc_hex_digit(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

static int smc_decode(uint32_t data_type, const uint8_t *bytes,
                      uint32_t size, double *out) {
    if (!bytes || size == 0) return 0;
    char type[4] = {(char)(data_type >> 24), (char)(data_type >> 16),
                    (char)(data_type >> 8), (char)data_type};
    double value = 0.0;
    if (memcmp(type, "flt ", 4) == 0 && size == 4) {
        uint32_t bits = (uint32_t)bytes[0] | ((uint32_t)bytes[1] << 8) |
                        ((uint32_t)bytes[2] << 16) | ((uint32_t)bytes[3] << 24);
        float f = 0.0f;
        memcpy(&f, &bits, sizeof(f));
        value = (double)f;
    } else if (size == 2 &&
               (memcmp(type, "fp", 2) == 0 || memcmp(type, "sp", 2) == 0)) {
        int frac = smc_hex_digit(type[3]);
        if (frac < 0 || smc_hex_digit(type[2]) < 0) return 0;
        uint16_t raw = (uint16_t)(((uint16_t)bytes[0] << 8) | bytes[1]);
        double divisor = (double)(1u << frac);
        value = (type[0] == 's') ? (double)(int16_t)raw / divisor
                                 : (double)raw / divisor;
    } else if (memcmp(type, "ui8 ", 4) == 0 && size == 1) {
        value = (double)bytes[0];
    } else {
        return 0; /* unknown type: do not guess */
    }
    if (!isfinite(value)) return 0;
    *out = value;
    return 1;
}

static int smc_read_pstr(double now, double *out) {
    if (!smc_open()) return 0;
    if (!pstr_present) {
        if (now - last_pstr_key_attempt < 30.0) return 0;
        last_pstr_key_attempt = now;
        SMcKeyData in, key_out;
        memset(&in, 0, sizeof(in));
        in.key = smc_fourcc("PSTR");
        in.data8 = 9; /* GetKeyInfo */
        if (!smc_call(&in, &key_out)) return 0;
        if (key_out.keyInfo.dataSize == 0 || key_out.keyInfo.dataSize > 32)
            return 0;
        pstr_type = key_out.keyInfo.dataType;
        pstr_size = key_out.keyInfo.dataSize;
        pstr_present = 1;
    }
    SMcKeyData in, out_data;
    memset(&in, 0, sizeof(in));
    in.key = smc_fourcc("PSTR");
    in.keyInfo.dataSize = pstr_size;
    in.data8 = 5; /* ReadKey */
    if (!smc_call(&in, &out_data)) return 0;
    return smc_decode(pstr_type, out_data.bytes, pstr_size, out);
}

static void refresh_power(double now) {
    if (now - last_power_refresh < 6.0) return; /* reuse last value */
    last_power_refresh = now;

    double watts = 0.0;
    int ok = smc_read_pstr(now, &watts) && watts > 0.0 && watts < 500.0;
    power_mw = ok ? (int64_t)(watts * 1000.0 + 0.5) : -1;

    if (ok) {
        smc_failures = 0;
    } else if (smc_conn != 0 && ++smc_failures >= 3) {
        /* Reopen AppleSMC after 3 consecutive failures so a stale
         * user-client connection cannot wedge Power forever. */
        smc_close();
    }
}

/* ---- wake / pause baseline resets ---- */

static void reset_rate_baselines(void) {
    clear_cpu_baseline();
    net_state.has_baseline = 0;
    net_down = net_up = -1;
    last_net_refresh = -1000.0;
    disk_state.has_baseline = 0;
    disk_read = disk_write = -1;
    last_disk_refresh = -1000.0;
}

static void handle_wake(void) {
    reset_rate_baselines();
    name_cache_count = 0;
    virt_cache_count = 0;

    if (gpu_service != 0) {
        IOObjectRelease(gpu_service);
        gpu_service = 0;
    }
    gpu_percent_x10 = -1;
    last_gpu_refresh = -1000.0;
    last_gpu_search = -1000.0;

    smc_close();
    power_mw = -1;
    last_power_refresh = -1000.0;
}

void m4_reset_baselines(void) { reset_rate_baselines(); }

/* ---- one snapshot, in the original sampler's refresh order ---- */

int m4_sample(M4Snapshot *out) {
    if (!out) return 0;
    memset(out, 0xff, sizeof(*out)); /* every int64 field = -1 */

    check_wake();
    double now = now_seconds();
    if (now < 0.0) return 0;

    out->cpu_percent_x10 = sample_cpu_percent_x10(now);
    out->ram_total_bytes = total_memory_bytes();
    out->ram_used_bytes = sample_ram_used_bytes(out->ram_total_bytes);

    refresh_network(now);
    if (net_available) {
        out->network_down_bps = net_down;
        out->network_up_bps = net_up;
    }

    refresh_disk(now);
    if (disk_available) {
        out->disk_read_bps = disk_read;
        out->disk_write_bps = disk_write;
    }

    refresh_power(now);
    out->power_mw = power_mw;

    refresh_gpu(now);
    out->gpu_percent_x10 = gpu_percent_x10;

    return out->cpu_percent_x10 >= 0 || out->gpu_percent_x10 >= 0 ||
           out->ram_used_bytes >= 0 || out->disk_read_bps >= 0 ||
           out->network_down_bps >= 0 || out->power_mw >= 0;
}

#endif /* __APPLE__ */
