#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include "sampler.h"

#if defined(__APPLE__)
#include <mach/mach.h>
#include <mach/mach_time.h>
#include <sys/sysctl.h>
#else
#include <stdio.h>
#endif

/* Sampler slice 2: CPU% total + memory breakdown.
 * macOS definitions follow MiniMonitor (verified in its SystemMonitor.c):
 *   CPU% from host_processor_info tick deltas, uint32 wrap arithmetic,
 *   first sample unavailable, <0.4 s interval unavailable without
 *   advancing the baseline, >15 s gap rebases.
 *   Memory from host_statistics64 HOST_VM_INFO64:
 *   App = internal - purgeable, Used = App + Wired + Compressed,
 *   Cache = external + purgeable, Free = free_count.
 * Linux: CPU% from /proc/stat, memory used/total/cache/free from
 * /proc/meminfo (App/Wired/Compressed have no honest equivalent -> -1). */

/* Monotonic awake clock (pauses during system sleep). */
static double now_seconds(void) {
#if defined(__APPLE__)
    return (double)clock_gettime_nsec_np(CLOCK_UPTIME_RAW) / 1e9;
#else
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) return -1.0;
    return (double)ts.tv_sec + (double)ts.tv_nsec / 1e9;
#endif
}

/* Monotonic continuous clock (advances during system sleep, immune to NTP). */
static double continuous_seconds(void) {
#if defined(__APPLE__)
    static mach_timebase_info_data_t tb = {0, 0};
    if (tb.denom == 0) mach_timebase_info(&tb);
    if (tb.denom == 0) return -1.0;
    uint64_t ticks = mach_continuous_time();
    return (double)ticks * (double)tb.numer / (double)tb.denom / 1e9;
#elif defined(CLOCK_BOOTTIME)
    struct timespec ts;
    if (clock_gettime(CLOCK_BOOTTIME, &ts) != 0) return -1.0;
    return (double)ts.tv_sec + (double)ts.tv_nsec / 1e9;
#else
    return now_seconds();
#endif
}

static void handle_wake(void);
static int64_t diag_wake_count = 0;
static double last_wake_awake = -1.0;
static double last_wake_cont = -1.0;

/* Pure sleep-gap predicate: >5 s divergence between continuous and awake
 * clocks means the machine slept between ticks (immune to NTP jumps). */
static int sleep_gap_detected(double prev_awake, double cur_awake,
                              double prev_cont, double cur_cont) {
    if (prev_awake < 0.0 || cur_awake < 0.0 ||
        prev_cont < 0.0 || cur_cont < 0.0)
        return 0;
    double d_awake = cur_awake - prev_awake;
    double d_cont = cur_cont - prev_cont;
    return (d_cont - d_awake) > 5.0;
}

int64_t probe_check_wake(void) {
    double awake = now_seconds();
    double cont = continuous_seconds();
    int woke = 0;
    if (sleep_gap_detected(last_wake_awake, awake, last_wake_cont, cont)) {
        diag_wake_count++;
        handle_wake();
        woke = 1;
    }
    if (awake >= 0.0 && cont >= 0.0) {
        last_wake_awake = awake;
        last_wake_cont = cont;
    }
    return woke;
}

int64_t probe_diag_wake_count(void) { return diag_wake_count; }

int64_t probe_logical_cpus(void) {
    long n = sysconf(_SC_NPROCESSORS_ONLN);
    return n > 0 ? (int64_t)n : -1;
}

int64_t probe_uptime_seconds(void) {
    double c = continuous_seconds();
    return c >= 0.0 ? (int64_t)c : -1;
}

static int64_t load_1m_x100 = -1;
static int64_t load_5m_x100 = -1;
static int64_t load_15m_x100 = -1;

static int64_t load_x100_of(double v) {
    if (v != v || v < 0.0 || v > 100000.0) return -1;
    return (int64_t)(v * 100.0 + 0.5);
}

int64_t probe_loadavg_refresh(void) {
    double avg[3] = {0.0, 0.0, 0.0};
    if (getloadavg(avg, 3) != 3) {
        load_1m_x100 = load_5m_x100 = load_15m_x100 = -1;
        return 0;
    }
    load_1m_x100 = load_x100_of(avg[0]);
    load_5m_x100 = load_x100_of(avg[1]);
    load_15m_x100 = load_x100_of(avg[2]);
    return (load_1m_x100 >= 0 && load_5m_x100 >= 0 && load_15m_x100 >= 0) ? 1 : 0;
}

int64_t probe_load_1m_x100(void) { return load_1m_x100; }
int64_t probe_load_5m_x100(void) { return load_5m_x100; }
int64_t probe_load_15m_x100(void) { return load_15m_x100; }

int64_t probe_total_memory_bytes(void) {
#if defined(__APPLE__)
    uint64_t memsize = 0;
    size_t sz = sizeof(memsize);
    if (sysctlbyname("hw.memsize", &memsize, &sz, NULL, 0) == 0 && memsize > 0 &&
        memsize <= (uint64_t)INT64_MAX) {
        return (int64_t)memsize;
    }
    return -1;
#else
    long pages = sysconf(_SC_PHYS_PAGES);
    long page_size = sysconf(_SC_PAGE_SIZE);
    if (pages <= 0 || page_size <= 0) return -1;
    __int128 total = (__int128)pages * (__int128)page_size;
    if (total > INT64_MAX) return -1;
    return (int64_t)total;
#endif
}

/* ---- CPU% total + per-core (E/P) x10, -1 = unavailable ---- */

#define PROBE_MAX_CORES 64
#define PROBE_CORE_UNKNOWN 0
#define PROBE_CORE_E       1
#define PROBE_CORE_P       2

static int64_t cpu_core_count = 0;
static int64_t cpu_core_x10[PROBE_MAX_CORES];
static uint8_t cpu_core_kind[PROBE_MAX_CORES];
static int64_t cpu_core_slot[PROBE_MAX_CORES];
static int64_t cpu_p_count = 0, cpu_e_count = 0;
static int64_t cpu_p_avg_x10 = -1, cpu_e_avg_x10 = -1;

static void clear_cpu_core_pcts(void) {
    for (int i = 0; i < PROBE_MAX_CORES; i++) cpu_core_x10[i] = -1;
    cpu_p_avg_x10 = -1;
    cpu_e_avg_x10 = -1;
}

#if defined(__APPLE__)
#include <CoreFoundation/CoreFoundation.h>
#include <IOKit/IOKitLib.h>

#ifdef kIOMainPortDefault
#define PROBE_CPU_IO_PORT kIOMainPortDefault
#else
#define PROBE_CPU_IO_PORT MACH_PORT_NULL
#endif

static mach_port_t host_port(void) {
    static mach_port_t port = MACH_PORT_NULL;
    if (port == MACH_PORT_NULL) port = mach_host_self();
    return port;
}
static processor_info_array_t prev_info = NULL;
static mach_msg_type_number_t prev_info_count = 0;
static double prev_cpu_time = -1.0;

static int cpu_topo_loaded = 0;
static uint8_t slot_kind_map[PROBE_MAX_CORES];

static int read_cf_slot_u32(CFTypeRef ref, uint32_t *out) {
    if (!ref || !out) return 0;
    CFTypeID tid = CFGetTypeID(ref);
    if (tid == CFNumberGetTypeID()) {
        int64_t v = 0;
        if (CFNumberGetValue((CFNumberRef)ref, kCFNumberSInt64Type, &v) &&
            v >= 0 && v < PROBE_MAX_CORES) {
            *out = (uint32_t)v;
            return 1;
        }
        return 0;
    }
    if (tid == CFDataGetTypeID()) {
        CFDataRef data = (CFDataRef)ref;
        if (CFDataGetLength(data) == 4) {
            const UInt8 *p = CFDataGetBytePtr(data);
            if (p) {
                uint32_t v = (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
                             ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
                if (v < PROBE_MAX_CORES) { *out = v; return 1; }
            }
        }
    }
    return 0;
}

static uint8_t read_cf_cluster_kind(CFTypeRef ref) {
    if (!ref) return PROBE_CORE_UNKNOWN;
    CFTypeID tid = CFGetTypeID(ref);
    if (tid == CFDataGetTypeID()) {
        CFDataRef data = (CFDataRef)ref;
        if (CFDataGetLength(data) >= 1) {
            const UInt8 *p = CFDataGetBytePtr(data);
            if (p && p[0] == 'E') return PROBE_CORE_E;
            if (p && p[0] == 'P') return PROBE_CORE_P;
        }
    } else if (tid == CFStringGetTypeID()) {
        char buf[8] = "";
        if (CFStringGetCString((CFStringRef)ref, buf, sizeof(buf),
                               kCFStringEncodingUTF8)) {
            if (buf[0] == 'E') return PROBE_CORE_E;
            if (buf[0] == 'P') return PROBE_CORE_P;
        }
    }
    return PROBE_CORE_UNKNOWN;
}

/* Read authoritative per-logical-CPU E/P cluster mapping once from
 * IODeviceTree:/cpus. Array order is never assumed; conflicting claims
 * degrade to PROBE_CORE_UNKNOWN. */
static double cpu_topo_last_try = -1000.0;
static void load_apple_cpu_topology(void) {
    if (cpu_topo_loaded) return;
    double topo_now = now_seconds();
    if (topo_now >= 0 && topo_now - cpu_topo_last_try < 60.0) return;
    cpu_topo_last_try = topo_now;
    memset(slot_kind_map, PROBE_CORE_UNKNOWN, sizeof(slot_kind_map));
    uint8_t claimed[PROBE_MAX_CORES] = {0};
    uint8_t ambiguous[PROBE_MAX_CORES] = {0};

    io_registry_entry_t cpus =
        IORegistryEntryFromPath(PROBE_CPU_IO_PORT, "IODeviceTree:/cpus");
    if (cpus == IO_OBJECT_NULL) return; /* retry in 60 s, not never */
    io_iterator_t iter = IO_OBJECT_NULL;
    if (IORegistryEntryGetChildIterator(cpus, "IODeviceTree", &iter) ==
            KERN_SUCCESS &&
        iter != IO_OBJECT_NULL) {
        io_registry_entry_t child = IO_OBJECT_NULL;
        while ((child = IOIteratorNext(iter)) != IO_OBJECT_NULL) {
            CFTypeRef id_ref = IORegistryEntryCreateCFProperty(
                child, CFSTR("logical-cpu-id"), kCFAllocatorDefault, 0);
            CFTypeRef cl_ref = IORegistryEntryCreateCFProperty(
                child, CFSTR("cluster-type"), kCFAllocatorDefault, 0);
            uint32_t slot = 0;
            uint8_t kind = read_cf_cluster_kind(cl_ref);
            if (read_cf_slot_u32(id_ref, &slot) &&
                kind != PROBE_CORE_UNKNOWN) {
                if (claimed[slot] && slot_kind_map[slot] != kind) {
                    ambiguous[slot] = 1;
                    slot_kind_map[slot] = PROBE_CORE_UNKNOWN;
                } else if (!ambiguous[slot]) {
                    claimed[slot] = 1;
                    slot_kind_map[slot] = kind;
                }
            }
            if (id_ref) CFRelease(id_ref);
            if (cl_ref) CFRelease(cl_ref);
            IOObjectRelease(child);
        }
        IOObjectRelease(iter);
    }
    IOObjectRelease(cpus);
    for (int i = 0; i < PROBE_MAX_CORES; i++)
        if (claimed[i]) { cpu_topo_loaded = 1; break; }
}

int64_t probe_cpu_percent_x10(void) {
    load_apple_cpu_topology();
    double now = now_seconds();
    if (now < 0) return -1;
    if (prev_info && prev_cpu_time >= 0) {
        double elapsed = now - prev_cpu_time;
        if (elapsed < 0.4) return -1; /* baseline not advanced */
        if (elapsed > 15.0) {
            vm_deallocate(mach_task_self_, (vm_address_t)prev_info,
                          (vm_size_t)prev_info_count * sizeof(integer_t));
            prev_info = NULL;
            prev_info_count = 0;
        }
    }
    natural_t num_cpus = 0;
    processor_info_array_t info = NULL;
    mach_msg_type_number_t num_info = 0;
    if (host_processor_info(host_port(), PROCESSOR_CPU_LOAD_INFO,
                            &num_cpus, &info, &num_info) != KERN_SUCCESS ||
        !info) {
        clear_cpu_core_pcts();
        return -1;
    }

    natural_t num_basic = 0;
    processor_info_array_t basic_raw = NULL;
    mach_msg_type_number_t num_basic_info = 0;
    int has_basic =
        host_processor_info(host_port(), PROCESSOR_BASIC_INFO,
                            &num_basic, &basic_raw, &num_basic_info) ==
            KERN_SUCCESS &&
        basic_raw != NULL;
    processor_basic_info_t basic = (processor_basic_info_t)basic_raw;

    int curr_max = (int)(num_info / CPU_STATE_MAX);
    int safe_curr = (int)num_cpus;
    if (curr_max < safe_curr) safe_curr = curr_max;
    if (safe_curr > PROBE_MAX_CORES) safe_curr = PROBE_MAX_CORES;

    cpu_core_count = safe_curr;
    cpu_p_count = 0;
    cpu_e_count = 0;
    for (int i = 0; i < safe_curr; i++) {
        uint32_t slot = (uint32_t)i;
        if (has_basic && (natural_t)i < num_basic &&
            basic[i].slot_num >= 0 && basic[i].slot_num < PROBE_MAX_CORES) {
            slot = (uint32_t)basic[i].slot_num;
        }
        uint8_t kind = slot < PROBE_MAX_CORES ? slot_kind_map[slot] : PROBE_CORE_UNKNOWN;
        cpu_core_kind[i] = kind;
        cpu_core_slot[i] = (int64_t)slot;
        if (kind == PROBE_CORE_P) cpu_p_count++;
        else if (kind == PROBE_CORE_E) cpu_e_count++;
    }
    if (basic_raw) {
        vm_deallocate(mach_task_self_, (vm_address_t)basic_raw,
                      (vm_size_t)num_basic_info * sizeof(integer_t));
    }

    clear_cpu_core_pcts();
    int64_t result = -1;
    if (prev_info) {
        int prev_max = (int)(prev_info_count / CPU_STATE_MAX);
        int safe = safe_curr < prev_max ? safe_curr : prev_max;
        double busy = 0.0, total = 0.0;
        double p_busy = 0.0, p_total = 0.0, e_busy = 0.0, e_total = 0.0;
        for (int i = 0; i < safe; i++) {
            int off = CPU_STATE_MAX * i;
            double user = (double)((uint32_t)info[off + CPU_STATE_USER] -
                                   (uint32_t)prev_info[off + CPU_STATE_USER]);
            double sys = (double)((uint32_t)info[off + CPU_STATE_SYSTEM] -
                                  (uint32_t)prev_info[off + CPU_STATE_SYSTEM]);
            double nice = (double)((uint32_t)info[off + CPU_STATE_NICE] -
                                   (uint32_t)prev_info[off + CPU_STATE_NICE]);
            double idle = (double)((uint32_t)info[off + CPU_STATE_IDLE] -
                                   (uint32_t)prev_info[off + CPU_STATE_IDLE]);
            double cb = user + sys + nice;
            double ct = cb + idle;
            busy += cb;
            total += ct;
            if (ct > 0.0) {
                double cp = cb / ct * 1000.0;
                if (cp < 0.0) cp = 0.0;
                if (cp > 1000.0) cp = 1000.0;
                cpu_core_x10[i] = (int64_t)(cp + 0.5);
                if (cpu_core_kind[i] == PROBE_CORE_P) { p_busy += cb; p_total += ct; }
                else if (cpu_core_kind[i] == PROBE_CORE_E) { e_busy += cb; e_total += ct; }
            }
        }
        vm_deallocate(mach_task_self_, (vm_address_t)prev_info,
                      (vm_size_t)prev_info_count * sizeof(integer_t));
        if (total > 0.0) {
            double pct = busy / total * 1000.0; /* x10 */
            if (pct < 0.0) pct = 0.0;
            if (pct > 1000.0) pct = 1000.0;
            result = (int64_t)(pct + 0.5);
        }
        /* Cluster averages are tick-weighted, same definition as total. */
        if (p_total > 0.0) cpu_p_avg_x10 = (int64_t)(p_busy / p_total * 1000.0 + 0.5);
        if (e_total > 0.0) cpu_e_avg_x10 = (int64_t)(e_busy / e_total * 1000.0 + 0.5);
    }
    prev_info = info;
    prev_info_count = num_info;
    prev_cpu_time = now;
    return result;
}
#else
static uint64_t prev_busy = 0, prev_total = 0;
static uint64_t prev_core_busy[PROBE_MAX_CORES];
static uint64_t prev_core_total[PROBE_MAX_CORES];
static int prev_core_count = 0;
static double prev_cpu_time = -1.0;
static bool have_prev = false;

static bool parse_proc_cpu_line(const char *nums, uint64_t *busy, uint64_t *total) {
    unsigned long long v[10] = {0};
    int n = sscanf(nums, "%llu %llu %llu %llu %llu %llu %llu %llu %llu %llu",
                   &v[0], &v[1], &v[2], &v[3], &v[4], &v[5], &v[6], &v[7],
                   &v[8], &v[9]);
    if (n < 4) return false;
    uint64_t idle = v[3] + (n > 4 ? v[4] : 0);
    uint64_t sum = 0;
    for (int i = 0; i < n; i++) sum += v[i];
    /* guest/guest_nice already counted in user/nice */
    if (n > 8) sum -= v[8];
    if (n > 9) sum -= v[9];
    *total = sum;
    *busy = sum >= idle ? sum - idle : 0;
    return true;
}

static bool read_proc_stat(uint64_t *busy, uint64_t *total,
                           uint64_t *cbusy, uint64_t *ctotal, int *ncores) {
    FILE *f = fopen("/proc/stat", "r");
    if (!f) return false;
    char line[512];
    bool ok = false;
    int c = 0;
    while (fgets(line, sizeof(line), f)) {
        if (strncmp(line, "cpu ", 4) == 0) {
            ok = parse_proc_cpu_line(line + 4, busy, total);
        } else if (strncmp(line, "cpu", 3) == 0 &&
                   line[3] >= '0' && line[3] <= '9') {
            if (c < PROBE_MAX_CORES) {
                const char *sp = strchr(line, ' ');
                if (sp && parse_proc_cpu_line(sp + 1, &cbusy[c], &ctotal[c]))
                    c++;
            }
        } else if (ok) {
            break;
        }
    }
    fclose(f);
    *ncores = c;
    return ok;
}

int64_t probe_cpu_percent_x10(void) {
    double now = now_seconds();
    if (now < 0) return -1;
    if (have_prev && prev_cpu_time >= 0) {
        double elapsed = now - prev_cpu_time;
        if (elapsed < 0.4) return -1;
        if (elapsed > 15.0) have_prev = false;
    }
    uint64_t busy = 0, total = 0;
    uint64_t cbusy[PROBE_MAX_CORES] = {0}, ctotal[PROBE_MAX_CORES] = {0};
    int ncores = 0;
    if (!read_proc_stat(&busy, &total, cbusy, ctotal, &ncores)) {
        clear_cpu_core_pcts();
        return -1;
    }
    cpu_core_count = ncores;
    cpu_p_count = 0;
    cpu_e_count = 0;
    for (int i = 0; i < ncores; i++) { cpu_core_kind[i] = PROBE_CORE_UNKNOWN; cpu_core_slot[i] = i; }
    clear_cpu_core_pcts();
    int64_t result = -1;
    if (have_prev && total > prev_total && busy >= prev_busy) {
        double pct = (double)(busy - prev_busy) /
                     (double)(total - prev_total) * 1000.0;
        if (pct > 1000.0) pct = 1000.0;
        result = (int64_t)(pct + 0.5);
        int safe = ncores < prev_core_count ? ncores : prev_core_count;
        for (int i = 0; i < safe; i++) {
            if (ctotal[i] > prev_core_total[i] && cbusy[i] >= prev_core_busy[i]) {
                double cp = (double)(cbusy[i] - prev_core_busy[i]) /
                            (double)(ctotal[i] - prev_core_total[i]) * 1000.0;
                if (cp > 1000.0) cp = 1000.0;
                cpu_core_x10[i] = (int64_t)(cp + 0.5);
            }
        }
    }
    prev_busy = busy;
    prev_total = total;
    prev_core_count = ncores;
    for (int i = 0; i < ncores; i++) {
        prev_core_busy[i] = cbusy[i];
        prev_core_total[i] = ctotal[i];
    }
    prev_cpu_time = now;
    have_prev = true;
    return result;
}
#endif

int64_t probe_cpu_p_count(void) { return cpu_p_count; }
int64_t probe_cpu_e_count(void) { return cpu_e_count; }
int64_t probe_cpu_p_avg_x10(void) { return cpu_p_avg_x10; }
int64_t probe_cpu_e_avg_x10(void) { return cpu_e_avg_x10; }

int64_t probe_copy_cpu_cores(int64_t *out_x10, size_t x10_len,
                             uint8_t *out_kind, size_t kind_len,
                             int64_t *out_slot, size_t slot_len) {
    int64_t n = cpu_core_count;
    if (n < 0) n = 0;
    if ((size_t)n > x10_len) n = (int64_t)x10_len;
    if ((size_t)n > kind_len) n = (int64_t)kind_len;
    if ((size_t)n > slot_len) n = (int64_t)slot_len;
    for (int64_t i = 0; i < n; i++) {
        out_x10[i] = cpu_core_x10[i];
        out_kind[i] = cpu_core_kind[i];
        out_slot[i] = cpu_core_slot[i];
    }
    return n;
}

/* ---- Memory breakdown, bytes, -1 = unavailable ---- */

static int64_t mem_used = -1, mem_app = -1, mem_wired = -1;
static int64_t mem_compressed = -1, mem_cache = -1, mem_free = -1;

int64_t probe_memory_refresh(void) {
    mem_used = mem_app = mem_wired = mem_compressed = mem_cache = mem_free = -1;
#if defined(__APPLE__)
    mach_port_t host = host_port();
    vm_size_t page_size = 0;
    if (host_page_size(host, &page_size) != KERN_SUCCESS || page_size == 0) {
        return 0;
    }
    vm_statistics64_data_t stats;
    mach_msg_type_number_t count = HOST_VM_INFO64_COUNT;
    if (host_statistics64(host, HOST_VM_INFO64, (host_info64_t)&stats,
                          &count) != KERN_SUCCESS) {
        return 0;
    }
    uint64_t app_pages = stats.internal_page_count >= stats.purgeable_count
                             ? (uint64_t)(stats.internal_page_count -
                                          stats.purgeable_count)
                             : 0;
    uint64_t used_pages = app_pages + stats.wire_count +
                          stats.compressor_page_count;
    int64_t total = probe_total_memory_bytes();
    double used_bytes = (double)used_pages * (double)page_size;
    if (total <= 0 || used_bytes > (double)total * 1.05) return 0;
    if (used_bytes > (double)total) used_bytes = (double)total;
    mem_used = (int64_t)used_bytes;
    mem_app = (int64_t)((double)app_pages * (double)page_size);
    mem_wired = (int64_t)((double)stats.wire_count * (double)page_size);
    mem_compressed =
        (int64_t)((double)stats.compressor_page_count * (double)page_size);
    mem_cache = (int64_t)((double)(stats.external_page_count +
                                   stats.purgeable_count) *
                          (double)page_size);
    mem_free = (int64_t)((double)stats.free_count * (double)page_size);
    return 1;
#else
    FILE *f = fopen("/proc/meminfo", "r");
    if (!f) return 0;
    long long total_kb = -1, avail_kb = -1, free_kb = -1;
    long long buffers_kb = 0, cached_kb = 0;
    char line[256];
    while (fgets(line, sizeof(line), f)) {
        long long v;
        if (sscanf(line, "MemTotal: %lld kB", &v) == 1) total_kb = v;
        else if (sscanf(line, "MemAvailable: %lld kB", &v) == 1) avail_kb = v;
        else if (sscanf(line, "MemFree: %lld kB", &v) == 1) free_kb = v;
        else if (sscanf(line, "Buffers: %lld kB", &v) == 1) buffers_kb = v;
        else if (sscanf(line, "Cached: %lld kB", &v) == 1) cached_kb = v;
    }
    fclose(f);
    if (total_kb <= 0 || avail_kb < 0 || avail_kb > total_kb) return 0;
    mem_used = (int64_t)(total_kb - avail_kb) * 1024;
    mem_cache = (int64_t)(buffers_kb + cached_kb) * 1024;
    if (free_kb >= 0) mem_free = (int64_t)free_kb * 1024;
    return 1;
#endif
}

int64_t probe_memory_used_bytes(void) { return mem_used; }
int64_t probe_memory_app_bytes(void) { return mem_app; }
int64_t probe_memory_wired_bytes(void) { return mem_wired; }
int64_t probe_memory_compressed_bytes(void) { return mem_compressed; }
int64_t probe_memory_cache_bytes(void) { return mem_cache; }
int64_t probe_memory_free_bytes(void) { return mem_free; }

/* ---- v3: network + disk counters, session totals, root capacity ----
 * Counter state machine mirrors MiniMonitor CoreHelpers semantics:
 * per-identity baseline, removed identities finalize their session
 * segment, new identities contribute no rate for the interval they
 * appear in, counter reset finalizes and rebases that direction,
 * rate only with an unchanged set, no reset, interval 0.4-15 s.
 * First sample rate is unavailable, never a fabricated 0. */

#include <stdlib.h>
#include <sys/statvfs.h>

#define PROBE_MAX_ENTS 64
typedef struct {
    uint64_t id;
    uint64_t base_in, base_out, prev_in, prev_out;
    int64_t rate_in, rate_out; /* bytes/s, -1 unavailable */
    int seen;
} ProbeEnt;
typedef struct {
    ProbeEnt ents[PROBE_MAX_ENTS];
    int count;
    uint64_t fin_in, fin_out;
    double prev_time;
    int has_baseline;
    int rebase_next; /* wake: exclude sleep gap from session totals */
} ProbeCounterState;
typedef struct { uint64_t id, in, out; } ProbeSample;

static uint64_t sat_add(uint64_t a, uint64_t b) {
    return UINT64_MAX - a < b ? UINT64_MAX : a + b;
}
static uint64_t hash_name(const char *name) {
    uint64_t h = 1469598103934665603ULL;
    for (const unsigned char *p = (const unsigned char *)name; *p; p++) {
        h ^= *p; h *= 1099511628211ULL;
    }
    return h != 0 ? h : 1;
}

/* Returns 1 when a rate is available. Session totals always written. */
static int counter_update(ProbeCounterState *st, const ProbeSample *samples,
                          int n, double now,
                          int64_t *rate_in, int64_t *rate_out,
                          uint64_t *sess_in, uint64_t *sess_out) {
    *rate_in = *rate_out = -1;
    double elapsed = st->has_baseline ? now - st->prev_time : 0.0;
    /* Pause/sleep gap >15 s: finalize the segment at the last seen
     * counters and rebase at the current sample, so bytes transferred
     * while paused/asleep never enter session totals. */
    int gap_rebase = st->rebase_next || (st->has_baseline && elapsed > 15.0);
    st->rebase_next = 0;
    int set_changed = (n != st->count);
    int reset = 0;
    uint64_t delta_in = 0, delta_out = 0;
    for (int i = 0; i < st->count; i++) st->ents[i].seen = 0;
    /* finalize removed */
    int i = 0;
    while (i < st->count) {
        ProbeEnt *e = &st->ents[i];
        int present = 0;
        for (int s = 0; s < n; s++) if (samples[s].id == e->id) present = 1;
        if (present) { i++; continue; }
        set_changed = 1;
        if (e->prev_in >= e->base_in)
            st->fin_in = sat_add(st->fin_in, e->prev_in - e->base_in);
        if (e->prev_out >= e->base_out)
            st->fin_out = sat_add(st->fin_out, e->prev_out - e->base_out);
        st->ents[i] = st->ents[--st->count];
    }
    for (int s = 0; s < n; s++) {
        ProbeEnt *e = NULL;
        for (int k = 0; k < st->count; k++)
            if (st->ents[k].id == samples[s].id) e = &st->ents[k];
        if (!e) {
            if (st->count >= PROBE_MAX_ENTS) continue;
            set_changed = 1;
            e = &st->ents[st->count++];
            e->id = samples[s].id;
            e->base_in = e->prev_in = samples[s].in;
            e->base_out = e->prev_out = samples[s].out;
            e->rate_in = e->rate_out = -1;
            e->seen = 1;
            continue;
        }
        e->seen = 1;
        e->rate_in = e->rate_out = -1;
        if (gap_rebase) {
            if (e->prev_in >= e->base_in)
                st->fin_in = sat_add(st->fin_in, e->prev_in - e->base_in);
            if (e->prev_out >= e->base_out)
                st->fin_out = sat_add(st->fin_out, e->prev_out - e->base_out);
            e->base_in = e->prev_in = samples[s].in;
            e->base_out = e->prev_out = samples[s].out;
            continue;
        }
        if (samples[s].in < e->prev_in) {
            reset = 1;
            if (e->prev_in >= e->base_in)
                st->fin_in = sat_add(st->fin_in, e->prev_in - e->base_in);
            e->base_in = samples[s].in;
        } else {
            delta_in = sat_add(delta_in, samples[s].in - e->prev_in);
            e->rate_in = (int64_t)((double)(samples[s].in - e->prev_in) /
                                   (elapsed > 0 ? elapsed : 1.0));
        }
        if (samples[s].out < e->prev_out) {
            reset = 1;
            if (e->prev_out >= e->base_out)
                st->fin_out = sat_add(st->fin_out, e->prev_out - e->base_out);
            e->base_out = samples[s].out;
        } else {
            delta_out = sat_add(delta_out, samples[s].out - e->prev_out);
            e->rate_out = (int64_t)((double)(samples[s].out - e->prev_out) /
                                    (elapsed > 0 ? elapsed : 1.0));
        }
        e->prev_in = samples[s].in;
        e->prev_out = samples[s].out;
    }
    uint64_t si = st->fin_in, so = st->fin_out;
    for (int k = 0; k < st->count; k++) {
        if (st->ents[k].prev_in >= st->ents[k].base_in)
            si = sat_add(si, st->ents[k].prev_in - st->ents[k].base_in);
        if (st->ents[k].prev_out >= st->ents[k].base_out)
            so = sat_add(so, st->ents[k].prev_out - st->ents[k].base_out);
    }
    *sess_in = si; *sess_out = so;
    int rate_ok = st->has_baseline && !set_changed && !reset &&
                  elapsed >= 0.4 && elapsed <= 15.0 && n > 0;
    if (!rate_ok) {
        for (int k = 0; k < st->count; k++)
            st->ents[k].rate_in = st->ents[k].rate_out = -1;
    } else {
        *rate_in = (int64_t)((double)delta_in / elapsed);
        *rate_out = (int64_t)((double)delta_out / elapsed);
    }
    st->prev_time = now;
    st->has_baseline = 1;
    return rate_ok;
}

static ProbeEnt *find_ent(ProbeCounterState *st, uint64_t id) {
    for (int k = 0; k < st->count; k++)
        if (st->ents[k].id == id) return &st->ents[k];
    return NULL;
}
static int64_t clamp_i64(uint64_t v) {
    return v > (uint64_t)INT64_MAX ? INT64_MAX : (int64_t)v;
}

/* Published network state. kind: 0=eth name 1=eth ip 2=wifi name 3=wifi ip */
static ProbeCounterState net_state;
static int net_available = 0;
static int64_t net_down = -1, net_up = -1, net_sess_down = -1, net_sess_up = -1;
static char eth_name[32] = "", eth_ip[64] = "", wifi_name[32] = "", wifi_ip[64] = "";
static int64_t eth_down = -1, eth_up = -1, eth_sess_down = -1, eth_sess_up = -1;
static int64_t wifi_down = -1, wifi_up = -1, wifi_sess_down = -1, wifi_sess_up = -1;
static double last_net_refresh = -1000.0, last_ip_refresh = -1000.0;

static ProbeCounterState disk_state;
static int disk_available = 0;
static int64_t disk_read = -1, disk_write = -1;
static int64_t disk_sess_read = -1, disk_sess_write = -1;
static double last_disk_refresh = -1000.0;
static int64_t root_total = -1, root_used = -1, root_avail = -1;
static double last_root_refresh = -1000.0;
/* v3.1 diagnostics: last phase durations + expensive-call counts,
 * shown in the TUI footer so a lag report carries evidence. */
static int64_t diag_net_ms = -1, diag_disk_ms = -1;
static int64_t diag_classify_count = 0, diag_ip_count = 0;

/* v6 GPU utilization + internal NVMe SMART state. -1 = unavailable,
 * never a fabricated 0. smart_model is text kind 4. */
static int64_t gpu_percent_x10 = -1;
static int64_t gpu_renderer_x10 = -1;
static int64_t gpu_tiler_x10 = -1;
static int64_t gpu_mem_in_use_bytes = -1;
static double last_gpu_refresh = -1000.0;
static int64_t diag_gpu_ms = -1;
static int smart_available = 0;
static int64_t smart_status_ok = -1, smart_critical_warning = -1;
static int64_t smart_percentage_used = -1, smart_wear_remaining = -1;
static int64_t smart_spare = -1, smart_spare_threshold = -1;
static int64_t smart_media_errors = -1;
static int64_t smart_written_tb_x100 = -1, smart_read_tb_x100 = -1;
static int64_t smart_temp_c_x10 = -1;
static int64_t smart_power_cycles = -1, smart_power_on_hours = -1;
static char smart_model[64] = "";
static double last_smart_refresh = -1000.0;
static int64_t diag_smart_ms = -1;
int64_t probe_now_ms(void) {
    double now = now_seconds();
    return now < 0 ? -1 : (int64_t)(now * 1000.0);
}

int64_t probe_wait_ms(int64_t ms) {
    if (ms < 0) ms = 0;
    if (ms > 5000) ms = 5000;
    struct timespec ts;
    ts.tv_sec = ms / 1000;
    ts.tv_nsec = (ms % 1000) * 1000000L;
    while (nanosleep(&ts, &ts) != 0) {}
    return 1;
}

static void refresh_root_capacity(double now) {
    if (now - last_root_refresh < 30.0) return; /* capacity is slow-moving */
    last_root_refresh = now;
    struct statvfs v;
    root_total = root_used = root_avail = -1;
    if (statvfs("/", &v) != 0 || v.f_frsize == 0) return;
    __int128 total = (__int128)v.f_blocks * v.f_frsize;
    __int128 avail = (__int128)v.f_bavail * v.f_frsize;
    if (total <= 0 || avail < 0 || avail > total) return;
    root_total = clamp_i64((uint64_t)total);
    root_avail = clamp_i64((uint64_t)avail);
    root_used = root_total - root_avail; /* df-style; includes APFS purgeable */
}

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
    size_t len = 0;
    if (sysctl(mib, 6, NULL, &len, NULL, 0) != 0 || len == 0) {
        net_available = 0; net_down = net_up = -1; return 0;
    }
    if (len * 2 > net_buf_cap) {
        uint8_t *grown = (uint8_t *)realloc(net_buf, len * 2);
        if (!grown) { net_available = 0; return 0; }
        net_buf = grown;
        net_buf_cap = len * 2;
    }
    uint8_t *buf = net_buf;
    len = net_buf_cap;
    if (sysctl(mib, 6, buf, &len, NULL, 0) != 0 || len == 0) {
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

#if defined(__APPLE__)
#include <CoreFoundation/CFPlugInCOM.h>
#include <IOKit/IOCFPlugIn.h>
#include <IOKit/IOKitLib.h>
#include <IOKit/storage/IOBlockStorageDriver.h>
#include <IOKit/storage/IOStorageDeviceCharacteristics.h>
#include <IOKit/storage/IOStorageProtocolCharacteristics.h>
#ifdef kIOMainPortDefault
#define PROBE_IO_MAIN_PORT kIOMainPortDefault
#else
#define PROBE_IO_MAIN_PORT MACH_PORT_NULL
#endif
static int cfnumber_i64(CFTypeRef ref, int64_t *out) {
    if (!ref || CFGetTypeID(ref) != CFNumberGetTypeID()) return 0;
    return CFNumberGetValue((CFNumberRef)ref, kCFNumberSInt64Type, out);
}
static int cfstring_equals(CFTypeRef ref, CFStringRef expected) {
    return ref && CFGetTypeID(ref) == CFStringGetTypeID() &&
           CFStringCompare((CFStringRef)ref, expected, 0) == kCFCompareEqualTo;
}
static int cfnumber_double(CFTypeRef ref, double *out) {
    if (!ref || CFGetTypeID(ref) != CFNumberGetTypeID()) return 0;
    return CFNumberGetValue((CFNumberRef)ref, kCFNumberDoubleType, out);
}
/* Copy a CFString into a fixed buffer, trimming the space padding
 * registry model strings carry. 0 (buffer emptied) for non-strings
 * and blank values. Mirrors MiniMonitor. */
static int copy_cfstring(CFTypeRef ref, char *out, size_t cap) {
    if (!out || cap == 0) return 0;
    out[0] = '\0';
    if (!ref || CFGetTypeID(ref) != CFStringGetTypeID()) return 0;
    CFStringRef str = (CFStringRef)ref;
    CFIndex used = 0;
    CFIndex converted = CFStringGetBytes(
        str, CFRangeMake(0, CFStringGetLength(str)), kCFStringEncodingUTF8,
        0, false, (UInt8 *)out, (CFIndex)cap - 1, &used);
    if (converted <= 0 || used <= 0) { out[0] = '\0'; return 0; }
    out[used] = '\0';
    char *start = out;
    while (*start == ' ') start++;
    char *end = start + strlen(start);
    while (end > start && end[-1] == ' ') end--;
    *end = '\0';
    if (start != out) memmove(out, start, strlen(start) + 1);
    return out[0] != '\0';
}
static int is_virtual_driver(io_registry_entry_t entry) {
    io_registry_entry_t parent = 0;
    if (IORegistryEntryGetParentEntry(entry, kIOServicePlane, &parent) == KERN_SUCCESS && parent != 0) {
        int is_img = IOObjectConformsTo(parent, "AppleDiskImageDevice") ||
                     IOObjectConformsTo(parent, "IOHDIXHDDrive");
        IOObjectRelease(parent);
        if (is_img) return 1;
    }
    CFTypeRef proto = IORegistryEntrySearchCFProperty(
        entry, kIOServicePlane, CFSTR(kIOPropertyProtocolCharacteristicsKey),
        kCFAllocatorDefault, kIORegistryIterateRecursively | kIORegistryIterateParents);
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
/* Virtual verdict per registry entry ID: the recursive parent
 * property search is the expensive part and a driver's identity does
 * not change while it exists, so it runs once per driver, not per
 * tick. Counter enumeration itself stays per tick for honest rates,
 * matching MiniMonitor Detailed mode. */
typedef struct { uint64_t id; int virtual; } VirtEnt;
static VirtEnt virt_cache[64];
static int virt_cache_count = 0;
static int cached_is_virtual(io_registry_entry_t entry, uint64_t id) {
    for (int i = 0; i < virt_cache_count; i++)
        if (virt_cache[i].id == id) return virt_cache[i].virtual;
    int v = is_virtual_driver(entry);
    if (virt_cache_count >= 64) {
        memmove(&virt_cache[0], &virt_cache[1],
                sizeof(VirtEnt) * 63);
        virt_cache_count = 63;
    }
    virt_cache[virt_cache_count].id = id;
    virt_cache[virt_cache_count].virtual = v;
    virt_cache_count++;
    return v;
}
int64_t probe_disk_refresh(void) {
    double now = now_seconds();
    if (now < 0) return 0;
    if (now - last_disk_refresh < 0.4) return disk_available ? 1 : 0;
    last_disk_refresh = now;
    refresh_root_capacity(now);
    io_iterator_t iter = 0;
    if (IOServiceGetMatchingServices(PROBE_IO_MAIN_PORT,
            IOServiceMatching("IOBlockStorageDriver"), &iter) != KERN_SUCCESS) {
        disk_available = 0; disk_read = disk_write = -1;
        disk_state.has_baseline = 0;
        return 0;
    }
    ProbeSample samples[PROBE_MAX_ENTS];
    int n = 0, ok = 1;
    io_registry_entry_t entry = 0;
    while ((entry = IOIteratorNext(iter)) != 0) {
        uint64_t registry_id = 0;
        int have_id =
            IORegistryEntryGetRegistryEntryID(entry, &registry_id) == KERN_SUCCESS &&
            registry_id != 0;
        if (ok && !have_id) ok = 0; /* unidentifiable driver: no partial sum */
        if (ok && have_id && !cached_is_virtual(entry, registry_id)) {
            int64_t read_bytes = 0, write_bytes = 0;
            int readable = 0;
            CFTypeRef stats = IORegistryEntryCreateCFProperty(
                entry, CFSTR(kIOBlockStorageDriverStatisticsKey),
                kCFAllocatorDefault, 0);
            if (stats && CFGetTypeID(stats) == CFDictionaryGetTypeID()) {
                CFDictionaryRef dict = (CFDictionaryRef)stats;
                readable =
                    cfnumber_i64(CFDictionaryGetValue(dict,
                        CFSTR(kIOBlockStorageDriverStatisticsBytesReadKey)),
                        &read_bytes) && read_bytes >= 0 &&
                    cfnumber_i64(CFDictionaryGetValue(dict,
                        CFSTR(kIOBlockStorageDriverStatisticsBytesWrittenKey)),
                        &write_bytes) && write_bytes >= 0;
            } else {
                readable = 0;
            }
            if (stats) CFRelease(stats);
            if (!readable || n >= PROBE_MAX_ENTS) {
                ok = 0; /* partial sum would be a fabrication */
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
        disk_available = 0; disk_read = disk_write = -1;
        disk_state.has_baseline = 0;
        return 0;
    }
    uint64_t si = 0, so = 0;
    counter_update(&disk_state, samples, n, now,
                   &disk_read, &disk_write, &si, &so);
    disk_sess_read = clamp_i64(si);
    disk_sess_write = clamp_i64(so);
    disk_available = 1;
    double done = now_seconds();
    if (done >= now) diag_disk_ms = (int64_t)((done - now) * 1000.0);
    return 1;
}

/* ---- v6: GPU utilization ----
 * Same source as MiniMonitor: IOAccelerator PerformanceStatistics
 * "Device Utilization %", validated finite 0..100. The service is
 * cached; a failed read drops it and re-search is throttled to
 * 10 s so enumeration never storms. Refresh cadence: caller ticks
 * every 2 s, reads closer than 1 s reuse the last value. */
static io_service_t gpu_service = 0;
static double last_gpu_search = -1000.0;

static int read_gpu_usage(io_service_t service, double *out,
                          double *renderer_out, double *tiler_out,
                          int64_t *mem_out) {
    if (service == 0 || !out) return 0;
    CFTypeRef prop = IORegistryEntryCreateCFProperty(
        service, CFSTR("PerformanceStatistics"), kCFAllocatorDefault, 0);
    if (!prop) return 0;
    int found = 0;
    if (renderer_out) *renderer_out = -1.0;
    if (tiler_out) *tiler_out = -1.0;
    if (mem_out) *mem_out = -1;
    if (CFGetTypeID(prop) == CFDictionaryGetTypeID()) {
        CFDictionaryRef dict = (CFDictionaryRef)prop;
        double value = 0.0;
        if (cfnumber_double(CFDictionaryGetValue(
                dict, CFSTR("Device Utilization %")),
                &value) &&
            value == value && value >= 0.0 && value <= 100.0) {
            *out = value;
            found = 1;
            double rv = 0.0;
            if (renderer_out &&
                cfnumber_double(CFDictionaryGetValue(
                    dict, CFSTR("Renderer Utilization %")), &rv) &&
                rv == rv && rv >= 0.0 && rv <= 100.0) {
                *renderer_out = rv;
            }
            double tv = 0.0;
            if (tiler_out &&
                cfnumber_double(CFDictionaryGetValue(
                    dict, CFSTR("Tiler Utilization %")), &tv) &&
                tv == tv && tv >= 0.0 && tv <= 100.0) {
                *tiler_out = tv;
            }
            int64_t mv = 0;
            if (mem_out &&
                cfnumber_i64(CFDictionaryGetValue(
                    dict, CFSTR("In use system memory")), &mv) &&
                mv >= 0) {
                *mem_out = mv;
            }
        }
    }
    CFRelease(prop);
    return found;
}

static io_service_t find_gpu_service(void) {
    io_iterator_t iter = 0;
    if (IOServiceGetMatchingServices(PROBE_IO_MAIN_PORT,
            IOServiceMatching("IOAccelerator"), &iter) != KERN_SUCCESS)
        return 0;
    io_service_t selected = 0, candidate = 0;
    while ((candidate = IOIteratorNext(iter)) != 0) {
        double usage = 0.0;
        if (read_gpu_usage(candidate, &usage, NULL, NULL, NULL)) {
            selected = candidate;
            break;
        }
        IOObjectRelease(candidate);
    }
    IOObjectRelease(iter);
    return selected;
}

static int gpu_refresh_inner(double now) {
    double usage = 0.0, renderer = -1.0, tiler = -1.0;
    int64_t mem_in_use = -1;
    int found = 0;
    if (gpu_service != 0) {
        found = read_gpu_usage(gpu_service, &usage, &renderer, &tiler, &mem_in_use);
        if (!found) {
            IOObjectRelease(gpu_service);
            gpu_service = 0;
        }
    }
    if (!found && gpu_service == 0 && now - last_gpu_search >= 10.0) {
        last_gpu_search = now;
        gpu_service = find_gpu_service();
        if (gpu_service != 0) {
            found = read_gpu_usage(gpu_service, &usage, &renderer, &tiler, &mem_in_use);
            if (!found) {
                IOObjectRelease(gpu_service);
                gpu_service = 0;
            }
        }
    }
    gpu_percent_x10 = found ? (int64_t)(usage * 10.0 + 0.5) : -1;
    gpu_renderer_x10 = (found && renderer >= 0.0) ? (int64_t)(renderer * 10.0 + 0.5) : -1;
    gpu_tiler_x10 = (found && tiler >= 0.0) ? (int64_t)(tiler * 10.0 + 0.5) : -1;
    gpu_mem_in_use_bytes = found ? mem_in_use : -1;
    return found;
}

/* ---- v6: internal NVMe SMART ----
 * Bound to the internal SSD only, following MiniMonitor: candidates
 * from the "NVMe SMART Capable" property match, IONVMeBlockStorage-
 * Device, and AppleANS3NVMeController are filtered by Protocol
 * Characteristics location Internal (searched through parents, with
 * the controller's top-level location/interconnect as fallback),
 * deduplicated by registry ID, grouped by ancestor/descendant so
 * controller + block device count as one drive. An external NVMe
 * can never win; several distinct internal drives are accepted
 * only when exactly one group is Apple Fabric, else unavailable.
 * The serial number property is deliberately never read. */
#define PROBE_NVME_SMART_USER_CLIENT_TYPE_ID \
    CFUUIDGetConstantUUIDWithBytes(NULL, 0xAA, 0x0F, 0xA6, 0xF9, 0xC2, \
        0xD6, 0x45, 0x7F, 0xB1, 0x0B, 0x59, 0xA1, 0x32, 0x53, 0x29, 0x2F)
#define PROBE_NVME_SMART_INTERFACE_ID \
    CFUUIDGetConstantUUIDWithBytes(NULL, 0xCC, 0xD1, 0xDB, 0x19, 0xFD, \
        0x9A, 0x4D, 0xAF, 0xBF, 0x95, 0x12, 0x45, 0x4B, 0x23, 0x0A, 0xB6)

#pragma pack(push, 1)
typedef struct {
    uint8_t  CRITICAL_WARNING;
    uint16_t TEMPERATURE;
    uint8_t  AVAILABLE_SPARE;
    uint8_t  AVAILABLE_SPARE_THRESHOLD;
    uint8_t  PERCENTAGE_USED;
    uint8_t  RESERVED1[26];
    uint64_t DATA_UNITS_READ[2];
    uint64_t DATA_UNITS_WRITTEN[2];
    uint64_t HOST_READ_COMMANDS[2];
    uint64_t HOST_WRITE_COMMANDS[2];
    uint64_t CONTROLLER_BUSY_TIME[2];
    uint64_t POWER_CYCLES[2];
    uint64_t POWER_ON_HOURS[2];
    uint64_t UNSAFE_SHUTDOWNS[2];
    uint64_t MEDIA_ERRORS[2];
    uint64_t NUM_ERROR_INFO_LOG_ENTRIES[2];
    uint8_t  RESERVED2[320];
} ProbeNVMeSMARTData;
#pragma pack(pop)
_Static_assert(sizeof(ProbeNVMeSMARTData) == 512,
               "NVMe SMART data struct must be 512 bytes");

typedef struct {
    IUNKNOWN_C_GUTS;
    UInt16 version;
    UInt16 revision;
    IOReturn (*SMARTReadData)(void *interface, ProbeNVMeSMARTData *data);
} ProbeIONVMeSMARTInterface;

#define PROBE_MAX_SMART_CANDIDATES 16
typedef struct {
    io_service_t service;
    uint64_t registry_id;
    int priority; /* 0 SMART-capable, 1 block device, 2 controller */
    int is_apple_fabric;
    char model[64];
} SmartCandidate;

static CFTypeRef search_registry_property(io_registry_entry_t entry,
                                          CFStringRef key) {
    return IORegistryEntrySearchCFProperty(
        entry, kIOServicePlane, key, kCFAllocatorDefault,
        kIORegistryIterateRecursively | kIORegistryIterateParents);
}

static void smart_candidate_metadata(io_service_t svc, int *out_internal,
                                     int *out_apple_fabric,
                                     char model[64]) {
    *out_internal = 0;
    *out_apple_fabric = 0;
    model[0] = '\0';
    int location_found = 0, interconnect_found = 0;
    CFTypeRef proto = search_registry_property(
        svc, CFSTR(kIOPropertyProtocolCharacteristicsKey));
    if (proto) {
        if (CFGetTypeID(proto) == CFDictionaryGetTypeID()) {
            CFDictionaryRef dict = (CFDictionaryRef)proto;
            CFTypeRef location = CFDictionaryGetValue(
                dict, CFSTR(kIOPropertyPhysicalInterconnectLocationKey));
            if (location && CFGetTypeID(location) == CFStringGetTypeID()) {
                location_found = 1;
                *out_internal = cfstring_equals(
                    location, CFSTR(kIOPropertyInternalKey));
            }
            CFTypeRef interconnect = CFDictionaryGetValue(
                dict, CFSTR(kIOPropertyPhysicalInterconnectTypeKey));
            if (interconnect &&
                CFGetTypeID(interconnect) == CFStringGetTypeID()) {
                interconnect_found = 1;
                *out_apple_fabric =
                    cfstring_equals(interconnect, CFSTR("Apple Fabric"));
            }
        }
        CFRelease(proto);
    }
    if (!location_found) {
        CFTypeRef location = search_registry_property(
            svc, CFSTR(kIOPropertyPhysicalInterconnectLocationKey));
        if (location) {
            *out_internal =
                cfstring_equals(location, CFSTR(kIOPropertyInternalKey));
            CFRelease(location);
        }
    }
    if (!interconnect_found) {
        CFTypeRef interconnect = search_registry_property(
            svc, CFSTR(kIOPropertyPhysicalInterconnectTypeKey));
        if (interconnect) {
            *out_apple_fabric =
                cfstring_equals(interconnect, CFSTR("Apple Fabric"));
            CFRelease(interconnect);
        }
    }
    CFTypeRef device = search_registry_property(
        svc, CFSTR(kIOPropertyDeviceCharacteristicsKey));
    if (device) {
        if (CFGetTypeID(device) == CFDictionaryGetTypeID()) {
            copy_cfstring(CFDictionaryGetValue(
                (CFDictionaryRef)device, CFSTR(kIOPropertyProductNameKey)),
                model, 64);
        }
        CFRelease(device);
    }
    if (model[0] == '\0') {
        CFTypeRef model_ref =
            search_registry_property(svc, CFSTR("Model Number"));
        if (model_ref) {
            copy_cfstring(model_ref, model, 64);
            CFRelease(model_ref);
        }
    }
}

static int registry_entry_has_ancestor(io_registry_entry_t entry,
                                       uint64_t ancestor_id) {
    io_registry_entry_t current = entry;
    int release_current = 0, found = 0;
    for (int depth = 0; depth < 64; depth++) {
        io_registry_entry_t parent = 0;
        if (IORegistryEntryGetParentEntry(current, kIOServicePlane,
                                          &parent) != KERN_SUCCESS ||
            parent == 0)
            break;
        if (release_current) IOObjectRelease(current);
        current = parent;
        release_current = 1;
        uint64_t id = 0;
        if (IORegistryEntryGetRegistryEntryID(current, &id) ==
                KERN_SUCCESS &&
            id == ancestor_id) {
            found = 1;
            break;
        }
    }
    if (release_current) IOObjectRelease(current);
    return found;
}

/* Collect internal candidates from one matching source (dictionary
 * consumed). 0 = identity/overflow trouble: caller reports
 * unavailable instead of using a partial candidate set. */
static int collect_smart_candidates(CFMutableDictionaryRef matching,
                                    int priority,
                                    SmartCandidate *candidates,
                                    int *count) {
    if (!matching) return 0;
    io_iterator_t iter = 0;
    if (IOServiceGetMatchingServices(PROBE_IO_MAIN_PORT, matching,
                                     &iter) != KERN_SUCCESS)
        return 0;
    int ok = 1;
    io_service_t svc = 0;
    while ((svc = IOIteratorNext(iter)) != 0) {
        if (!ok) { IOObjectRelease(svc); continue; }
        int is_internal = 0, is_apple_fabric = 0;
        char model[64];
        smart_candidate_metadata(svc, &is_internal, &is_apple_fabric,
                                 model);
        if (!is_internal) { IOObjectRelease(svc); continue; }
        uint64_t registry_id = 0;
        if (IORegistryEntryGetRegistryEntryID(svc, &registry_id) !=
                KERN_SUCCESS ||
            registry_id == 0) {
            ok = 0;
            IOObjectRelease(svc);
            continue;
        }
        SmartCandidate *existing = NULL;
        for (int i = 0; i < *count; i++)
            if (candidates[i].registry_id == registry_id)
                existing = &candidates[i];
        if (existing) {
            existing->is_apple_fabric =
                existing->is_apple_fabric || is_apple_fabric;
            if (existing->model[0] == '\0' && model[0] != '\0')
                strncpy(existing->model, model,
                        sizeof(existing->model) - 1);
            IOObjectRelease(svc);
            continue;
        }
        if (*count >= PROBE_MAX_SMART_CANDIDATES) {
            ok = 0;
            IOObjectRelease(svc);
            continue;
        }
        SmartCandidate *candidate = &candidates[(*count)++];
        candidate->service = svc; /* ownership transferred */
        candidate->registry_id = registry_id;
        candidate->priority = priority;
        candidate->is_apple_fabric = is_apple_fabric;
        strncpy(candidate->model, model, sizeof(candidate->model) - 1);
        candidate->model[sizeof(candidate->model) - 1] = '\0';
    }
    IOObjectRelease(iter);
    return ok;
}

static int read_nvme_smart_service(io_service_t svc,
                                   ProbeNVMeSMARTData *raw) {
    IOCFPlugInInterface **plug = NULL;
    SInt32 score = 0;
    if (IOCreatePlugInInterfaceForService(
            svc, PROBE_NVME_SMART_USER_CLIENT_TYPE_ID,
            kIOCFPlugInInterfaceID, &plug, &score) != KERN_SUCCESS ||
        !plug)
        return 0;
    int ok = 0;
    ProbeIONVMeSMARTInterface **smart_iface = NULL;
    HRESULT hr = (*plug)->QueryInterface(
        plug, CFUUIDGetUUIDBytes(PROBE_NVME_SMART_INTERFACE_ID),
        (LPVOID *)&smart_iface);
    if (hr == S_OK && smart_iface) {
        memset(raw, 0, sizeof(*raw));
        ok = (*smart_iface)->SMARTReadData(smart_iface, raw) ==
             kIOReturnSuccess;
        (*smart_iface)->Release(smart_iface);
    }
    IODestroyPlugInInterface(plug);
    return ok;
}

static void clear_smart_state(void) {
    smart_available = 0;
    smart_status_ok = smart_critical_warning = -1;
    smart_percentage_used = smart_wear_remaining = -1;
    smart_spare = smart_spare_threshold = -1;
    smart_media_errors = -1;
    smart_written_tb_x100 = smart_read_tb_x100 = -1;
    smart_temp_c_x10 = -1;
    smart_power_cycles = smart_power_on_hours = -1;
    smart_model[0] = '\0';
}

/* Pure-logic mirrors live in main.blood seams; same rules here:
 * spare/threshold/used within 0..100, an all-zero log is a failed
 * read, temperature valid only 200..450 K, data units are 512000
 * bytes, wear remaining clamps at 0. */
static int fill_smart_state(const ProbeNVMeSMARTData *raw,
                            const char *model) {
    int any_counter = raw->DATA_UNITS_READ[0] || raw->DATA_UNITS_READ[1] ||
        raw->DATA_UNITS_WRITTEN[0] || raw->DATA_UNITS_WRITTEN[1] ||
        raw->POWER_CYCLES[0] || raw->POWER_CYCLES[1] ||
        raw->POWER_ON_HOURS[0] || raw->POWER_ON_HOURS[1] ||
        raw->MEDIA_ERRORS[0] || raw->MEDIA_ERRORS[1];
    int spare = raw->AVAILABLE_SPARE;
    int threshold = raw->AVAILABLE_SPARE_THRESHOLD;
    int used = raw->PERCENTAGE_USED;
    int temp_k = raw->TEMPERATURE;
    if (spare > 100 || threshold > 100 || used > 100) return 0;
    if (!any_counter && !(temp_k > 200 && temp_k < 450) && spare == 0 &&
        threshold == 0 && used == 0)
        return 0;
    clear_smart_state();
    smart_available = 1;
    smart_critical_warning = raw->CRITICAL_WARNING;
    smart_percentage_used = used;
    smart_wear_remaining = used > 100 ? 0 : 100 - used;
    smart_spare = spare;
    smart_spare_threshold = threshold;
    smart_media_errors = raw->MEDIA_ERRORS[1] != 0
        ? INT64_MAX : clamp_i64(raw->MEDIA_ERRORS[0]);
    smart_status_ok = smart_critical_warning == 0 &&
                      smart_media_errors == 0 && spare >= threshold &&
                      used < 100 ? 1 : 0;
    if (model && model[0] != '\0') {
        strncpy(smart_model, model, sizeof(smart_model) - 1);
        smart_model[sizeof(smart_model) - 1] = '\0';
    }
    double read_units = (double)raw->DATA_UNITS_READ[0] +
        (double)raw->DATA_UNITS_READ[1] * 18446744073709551616.0;
    double written_units = (double)raw->DATA_UNITS_WRITTEN[0] +
        (double)raw->DATA_UNITS_WRITTEN[1] * 18446744073709551616.0;
    smart_read_tb_x100 =
        (int64_t)(read_units * 512000.0 / 1e12 * 100.0 + 0.5);
    smart_written_tb_x100 =
        (int64_t)(written_units * 512000.0 / 1e12 * 100.0 + 0.5);
    if (temp_k >= 273 && temp_k < 450) {
        double c = (double)temp_k - 273.15;
        if (c < 0.0) c = 0.0;
        smart_temp_c_x10 = (int64_t)(c * 10.0 + 0.5);
    }
    smart_power_cycles = raw->POWER_CYCLES[1] != 0
        ? INT64_MAX : clamp_i64(raw->POWER_CYCLES[0]);
    smart_power_on_hours = raw->POWER_ON_HOURS[1] != 0
        ? INT64_MAX : clamp_i64(raw->POWER_ON_HOURS[0]);
    return 1;
}

static int smart_refresh_inner(void) {
    clear_smart_state();
    SmartCandidate candidates[PROBE_MAX_SMART_CANDIDATES];
    memset(candidates, 0, sizeof(candidates));
    int candidate_count = 0;
    int ok = 1;
    CFMutableDictionaryRef prop_match = CFDictionaryCreateMutable(
        kCFAllocatorDefault, 1, &kCFTypeDictionaryKeyCallBacks,
        &kCFTypeDictionaryValueCallBacks);
    CFMutableDictionaryRef matching = CFDictionaryCreateMutable(
        kCFAllocatorDefault, 1, &kCFTypeDictionaryKeyCallBacks,
        &kCFTypeDictionaryValueCallBacks);
    if (prop_match && matching) {
        CFDictionarySetValue(prop_match, CFSTR("NVMe SMART Capable"),
                             kCFBooleanTrue);
        CFDictionarySetValue(matching, CFSTR(kIOPropertyMatchKey),
                             prop_match);
        CFRelease(prop_match);
        ok = collect_smart_candidates(matching, 0, candidates,
                                      &candidate_count);
    } else {
        if (prop_match) CFRelease(prop_match);
        if (matching) CFRelease(matching);
        ok = 0;
    }
    if (ok)
        ok = collect_smart_candidates(
            IOServiceMatching("IONVMeBlockStorageDevice"), 1,
            candidates, &candidate_count);
    if (ok)
        ok = collect_smart_candidates(
            IOServiceMatching("AppleANS3NVMeController"), 2,
            candidates, &candidate_count);

    int got_smart = 0;
    if (ok && candidate_count > 0) {
        int group[PROBE_MAX_SMART_CANDIDATES];
        for (int i = 0; i < candidate_count; i++) group[i] = i;
        for (int i = 0; i < candidate_count; i++) {
            for (int j = i + 1; j < candidate_count; j++) {
                if (group[i] == group[j]) continue;
                int related = registry_entry_has_ancestor(
                        candidates[i].service,
                        candidates[j].registry_id) ||
                    registry_entry_has_ancestor(
                        candidates[j].service,
                        candidates[i].registry_id);
                if (!related) continue;
                int from = group[j], to = group[i];
                for (int k = 0; k < candidate_count; k++)
                    if (group[k] == from) group[k] = to;
            }
        }
        int group_count = 0, apple_fabric_groups = 0;
        int apple_fabric_group = -1;
        for (int i = 0; i < candidate_count; i++) {
            int first_of_group = 1, group_is_apple_fabric = 0;
            for (int j = 0; j < candidate_count; j++) {
                if (group[j] != group[i]) continue;
                if (j < i) first_of_group = 0;
                if (candidates[j].is_apple_fabric)
                    group_is_apple_fabric = 1;
            }
            if (!first_of_group) continue;
            group_count++;
            if (group_is_apple_fabric) {
                apple_fabric_groups++;
                apple_fabric_group = group[i];
            }
        }
        int selected_group = -1;
        if (group_count == 1) selected_group = group[0];
        else if (apple_fabric_groups == 1)
            selected_group = apple_fabric_group;
        if (selected_group >= 0) {
            const char *group_model = "";
            for (int i = 0; i < candidate_count; i++) {
                if (group[i] == selected_group &&
                    candidates[i].model[0] != '\0') {
                    group_model = candidates[i].model;
                    break;
                }
            }
            for (int i = 0; i < candidate_count && !got_smart; i++) {
                if (group[i] != selected_group) continue;
                ProbeNVMeSMARTData raw;
                if (read_nvme_smart_service(candidates[i].service,
                                            &raw)) {
                    const char *model = candidates[i].model[0] != '\0'
                        ? candidates[i].model : group_model;
                    got_smart = fill_smart_state(&raw, model);
                }
            }
        }
    }
    for (int i = 0; i < candidate_count; i++)
        IOObjectRelease(candidates[i].service);
    if (!got_smart) clear_smart_state();
    return got_smart;
}

#else
static int is_whole_disk(const char *name) {
    size_t len = strlen(name);
    if (strncmp(name, "nvme", 4) == 0) {
        /* nvme0n1 yes, nvme0n1p1 no */
        return strchr(name, 'p') == NULL && len > 6;
    }
    if (strncmp(name, "mmcblk", 6) == 0) return strchr(name, 'p') == NULL;
    if ((strncmp(name, "sd", 2) == 0 || strncmp(name, "vd", 2) == 0 ||
         strncmp(name, "hd", 2) == 0) && len == 3)
        return name[2] >= 'a' && name[2] <= 'z';
    return 0;
}
int64_t probe_disk_refresh(void) {
    double now = now_seconds();
    if (now < 0) return 0;
    if (now - last_disk_refresh < 0.4) return disk_available ? 1 : 0;
    last_disk_refresh = now;
    refresh_root_capacity(now);
    FILE *f = fopen("/proc/diskstats", "r");
    if (!f) { disk_available = 0; disk_read = disk_write = -1; return 0; }
    ProbeSample samples[PROBE_MAX_ENTS];
    int n = 0;
    char line[512];
    while (fgets(line, sizeof(line), f)) {
        unsigned major = 0, minor = 0;
        char name[64] = "";
        unsigned long long v[11] = {0};
        int got = sscanf(line, "%u %u %63s %llu %llu %llu %llu %llu %llu %llu %llu %llu %llu %llu",
            &major, &minor, name,
            &v[0],&v[1],&v[2],&v[3],&v[4],&v[5],&v[6],&v[7],&v[8],&v[9],&v[10]);
        if (got < 10 || !is_whole_disk(name) || n >= PROBE_MAX_ENTS) continue;
        samples[n].id = hash_name(name);
        samples[n].in = v[2] * 512ULL;  /* sectors read */
        samples[n].out = v[6] * 512ULL; /* sectors written */
        n++;
    }
    fclose(f);
    if (n == 0) { disk_available = 0; disk_read = disk_write = -1; return 0; }
    uint64_t si = 0, so = 0;
    counter_update(&disk_state, samples, n, now,
                   &disk_read, &disk_write, &si, &so);
    disk_sess_read = clamp_i64(si);
    disk_sess_write = clamp_i64(so);
    disk_available = 1;
    double done = now_seconds();
    if (done >= now) diag_disk_ms = (int64_t)((done - now) * 1000.0);
    return 1;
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
int64_t probe_disk_read_bps(void) { return disk_read; }
int64_t probe_disk_write_bps(void) { return disk_write; }
int64_t probe_disk_session_read_bytes(void) { return disk_sess_read; }
int64_t probe_disk_session_write_bytes(void) { return disk_sess_write; }
int64_t probe_root_total_bytes(void) { return root_total; }
int64_t probe_root_used_bytes(void) { return root_used; }
int64_t probe_root_available_bytes(void) { return root_avail; }
int64_t probe_diag_net_ms(void) { return diag_net_ms; }
int64_t probe_diag_disk_ms(void) { return diag_disk_ms; }
int64_t probe_diag_classify_count(void) { return diag_classify_count; }
int64_t probe_diag_ip_count(void) { return diag_ip_count; }

/* GPU: caller ticks every 1-2 s; reads closer than 0.8 s reuse the
 * last value so one-shot prime+sample does not double-read. */
int64_t probe_gpu_refresh(void) {
    double now = now_seconds();
    if (now < 0) return 0;
    if (now - last_gpu_refresh < 0.8)
        return gpu_percent_x10 >= 0 ? 1 : 0;
    last_gpu_refresh = now;
#if defined(__APPLE__)
    int ok = gpu_refresh_inner(now);
    double done = now_seconds();
    if (done >= now) diag_gpu_ms = (int64_t)((done - now) * 1000.0);
    return ok ? 1 : 0;
#else
    diag_gpu_ms = 0;
    return 0; /* Linux: GPU% unavailable jujur */
#endif
}
int64_t probe_gpu_percent_x10(void) { return gpu_percent_x10; }
int64_t probe_gpu_renderer_x10(void) { return gpu_renderer_x10; }
int64_t probe_gpu_tiler_x10(void) { return gpu_tiler_x10; }
int64_t probe_gpu_mem_in_use_bytes(void) { return gpu_mem_in_use_bytes; }
int64_t probe_diag_gpu_ms(void) { return diag_gpu_ms; }

/* SMART changes slowly and enumeration is the expensive part:
 * at most one read per 60 s, cached in between. */
int64_t probe_smart_refresh(void) {
    double now = now_seconds();
    if (now < 0) return 0;
    if (now - last_smart_refresh < 60.0)
        return smart_available ? 1 : 0;
    last_smart_refresh = now;
#if defined(__APPLE__)
    int ok = smart_refresh_inner();
    double done = now_seconds();
    if (done >= now) diag_smart_ms = (int64_t)((done - now) * 1000.0);
    return ok ? 1 : 0;
#else
    diag_smart_ms = 0;
    return 0; /* Linux: SMART unavailable jujur */
#endif
}
int64_t probe_smart_status_ok(void) { return smart_status_ok; }
int64_t probe_smart_critical_warning(void) {
    return smart_critical_warning;
}
int64_t probe_smart_percentage_used(void) {
    return smart_percentage_used;
}
int64_t probe_smart_wear_remaining(void) { return smart_wear_remaining; }
int64_t probe_smart_spare(void) { return smart_spare; }
int64_t probe_smart_spare_threshold(void) {
    return smart_spare_threshold;
}
int64_t probe_smart_media_errors(void) { return smart_media_errors; }
int64_t probe_smart_written_tb_x100(void) {
    return smart_written_tb_x100;
}
int64_t probe_smart_read_tb_x100(void) { return smart_read_tb_x100; }
int64_t probe_smart_temp_c_x10(void) { return smart_temp_c_x10; }
int64_t probe_smart_power_cycles(void) { return smart_power_cycles; }
int64_t probe_smart_power_on_hours(void) {
    return smart_power_on_hours;
}
int64_t probe_diag_smart_ms(void) { return diag_smart_ms; }

/* Text via byte getters: kind 0 eth name, 1 eth ip, 2 wifi name,
 * 3 wifi ip, 4 SMART model */
static const char *text_for_kind(int64_t kind) {
    switch (kind) {
        case 0: return eth_name;
        case 1: return eth_ip;
        case 2: return wifi_name;
        case 3: return wifi_ip;
        case 4: return smart_model;
        default: return "";
    }
}
/* Copy sanitized printable ASCII text into a caller-supplied slice in one FFI call. */
int64_t probe_copy_text(int64_t kind, uint8_t *buf, size_t cap) {
    const char *s = text_for_kind(kind);
    if (!s || !buf || cap == 0) return 0;
    size_t out = 0;
    for (size_t i = 0; s[i] != '\0' && out < cap; i++) {
        unsigned char c = (unsigned char)s[i];
        if (c >= 32 && c <= 126) buf[out++] = c;
    }
    return (int64_t)out;
}

/* ---- v4: temperature + power ----
 * Definitions follow MiniMonitor's measured Mac mini M4 mapping
 * (probe of 1369 SMC keys + 40 IOHID services, 2026-12-21):
 * hotspot tiers are max, representative/die/SSD are median, values
 * outside 10..125 C are dropped (GPU -4.5/0.8 C power-gating
 * sentinels), minimum-valid counts per group, trailing-mean
 * smoothing P 10 s / E+GPU 5 s, PMU tdie and PMU2 tdie are separate
 * families never mixed, SSD is median of NAND + TH* (NAND spikes).
 * Power: SMC PSTR = System, PDTR = Adapter with PD0R fallback
 * (probed byte-identical to PDTR on Mac16,10, 2026-12-22).
 * SoC breakdown: AppleCLPC aggregate energy reports, macOS 27 +
 * com.apple.driver.AppleT8132CLPC only; report IDs are protocol
 * facts from macmon's CLPC discovery (macmon, Copyright (c) 2024
 * vladkens, MIT License, https://github.com/vladkens/macmon).
 * Cadence ~6 s like MiniMonitor; SMC connection, key info, IOHID
 * services and the IOReport subscription are cached, fallback
 * groups are read only when the primary tier fails, so a refresh
 * is ~33 SMC reads + ~25 IOHID events, never an enumeration.
 * Linux: honestly unavailable (-1). */

#include <math.h>

static int64_t temp_p_x10 = -1, temp_e_x10 = -1, temp_gpu_x10 = -1;
static int64_t temp_soc_x10 = -1, temp_pmu2_x10 = -1, temp_ssd_x10 = -1;
static int64_t fan_rpm = -1, fan_max_rpm = -1;
static int64_t power_system_mw = -1, power_adapter_mw = -1;
static int64_t soc_cpu_mw = -1, soc_gpu_mw = -1, soc_ane_mw = -1;
static int64_t soc_dram_mw = -1, soc_dcs_mw = -1, soc_package_mw = -1;
static int64_t diag_therm_ms = -1;
static double last_therm_refresh = -1000.0;
static int64_t therm_seq = 0; /* increments per real thermal/power sample */

#if defined(__APPLE__)
#include <dlfcn.h>

static int64_t x10_of(double v) { return (int64_t)(v * 10.0 + 0.5); }
static int64_t mw_of(double w) { return (int64_t)(w * 1000.0 + 0.5); }

/* Aggregate with 10..125 C filter; mode 0=max 1=median. */
static int temp_aggregate(const double *values, int count, int mode,
                          int min_valid, double *out) {
    double valid[64];
    int n = 0;
    for (int i = 0; i < count && n < 64; i++) {
        double v = values[i];
        if (isfinite(v) && v >= 10.0 && v <= 125.0) valid[n++] = v;
    }
    if (n < min_valid) return 0;
    if (mode == 0) {
        double best = valid[0];
        for (int i = 1; i < n; i++) if (valid[i] > best) best = valid[i];
        *out = best;
        return 1;
    }
    for (int i = 1; i < n; i++) { /* insertion sort, n <= 64 */
        double key = valid[i];
        int j = i - 1;
        while (j >= 0 && valid[j] > key) { valid[j + 1] = valid[j]; j--; }
        valid[j + 1] = key;
    }
    *out = (n % 2 == 1) ? valid[n / 2]
                        : (valid[n / 2 - 1] + valid[n / 2]) / 2.0;
    return 1;
}

typedef struct {
    double times[16];
    double values[16];
    int count;
    int source;
} TempSmoother;
static TempSmoother smooth_p, smooth_e, smooth_gpu;

static double temp_smooth(TempSmoother *s, double raw, int source,
                          double now, double window) {
    if (s->source != source) { memset(s, 0, sizeof(*s)); s->source = source; }
    if (s->count > 0 && now - s->times[s->count - 1] < 1.0) {
        s->times[s->count - 1] = now;
        s->values[s->count - 1] = raw;
    } else {
        if (s->count == 16) {
            memmove(s->times, s->times + 1, 15 * sizeof(double));
            memmove(s->values, s->values + 1, 15 * sizeof(double));
            s->count--;
        }
        s->times[s->count] = now;
        s->values[s->count] = raw;
        s->count++;
    }
    double sum = 0.0;
    int n = 0;
    for (int i = 0; i < s->count; i++) {
        if (s->times[i] > now - window && s->times[i] <= now) {
            sum += s->values[i];
            n++;
        }
    }
    return n > 0 ? sum / (double)n : raw;
}

/* AppleSMC user-client ABI (80 bytes, selector 2). Read-only
 * commands: 9 = GetKeyInfo, 5 = ReadKey. Success contract proved
 * on the target Mac: KERN_SUCCESS + result byte 0; do not require
 * full-size output or an echoed key. */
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
static void smc_close(void) {
    if (smc_conn != 0) {
        IOServiceClose(smc_conn);
        smc_conn = 0;
    }
    smc_failures = 0;
}
static uint32_t smc_fourcc(const char s[4]) {
    return ((uint32_t)(uint8_t)s[0] << 24) | ((uint32_t)(uint8_t)s[1] << 16) |
           ((uint32_t)(uint8_t)s[2] << 8) | (uint32_t)(uint8_t)s[3];
}
static int smc_call(SMcKeyData *in, SMcKeyData *out) {
    if (smc_conn == 0) return 0;
    size_t out_sz = sizeof(*out);
    memset(out, 0, sizeof(*out));
    kern_return_t kr = IOConnectCallStructMethod(smc_conn, 2, in, sizeof(*in),
                                                 out, &out_sz);
    (void)out_sz;
    return kr == KERN_SUCCESS && out->result == 0;
}
static int smc_open(void) {
    if (smc_conn != 0) return 1;
    io_service_t svc = IOServiceGetMatchingService(
        PROBE_IO_MAIN_PORT, IOServiceMatching("AppleSMC"));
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

/* Mapped key groups, exact tier lists from the measured mapping. */
enum {
    G_P_HOT, G_P_MID, G_P_TCMZ, G_E_HOT, G_E_MID, G_E_REP,
    G_GPU_HOT, G_GPU_REP, G_SOC_SMC, G_PMU2_SMC, G_SSD_SMC, G_COUNT
};
typedef struct { const char *keys; int min_valid; } TempGroupDef;
static const TempGroupDef temp_groups[G_COUNT] = {
    {"Tp02 Tp06 Tp0A Tp0E Tp0W Tp0Z Tp0c Tp0f Tp1C Tp1G Tp1S Tp3P Tp3T Tp3X", 7},
    {"Tp01 Tp05 Tp09 Tp0D Tp0V Tp0Y Tp0b Tp0e Tp1B Tp1F Tp1R Tp3O Tp3S Tp3W", 7},
    {"TCMz", 1},
    {"Te06 Te0A Te0I Te0T Te0V Te0X", 3},
    {"Te05 Te09 Te0H Te0S Te0U Te0W", 3},
    {"Te04 Te08 Te0G Te0R", 2},
    {"Tg0D Tg0H Tg0L Tg0P Tg0V Tg0Y Tg0e Tg0k Tg0n", 5},
    {"Tg0C Tg0G Tg0K Tg0O Tg0U Tg0X Tg0d Tg0j Tg0m", 5},
    {"TPD0 TPD1 TPD2 TPD3 TPD4 TPD5 TPD6 TPD7 TPD8 TPD9 TPDA TPDB TPDC TPDD TPDE TPDF TPDX", 9},
    {"TRD0 TRD1 TRD2 TRD3 TRD4 TRD5 TRD6 TRD7 TRDX", 5},
    {"TH0a TH0b TH0p TH0x", 3},
};
typedef struct {
    char key[5];
    uint32_t data_type, data_size;
    int group;
    int present;
} SMcKeyEnt;
#define PROBE_MAX_SMC_KEYS 128
static SMcKeyEnt smc_keys[PROBE_MAX_SMC_KEYS];
static int smc_key_count = 0;
static double last_smc_setup = -1000.0;
static int smc_setup_done = 0;

static int smc_get_key_info(const char key[4], uint32_t *type, uint32_t *size) {
    SMcKeyData in, out;
    memset(&in, 0, sizeof(in));
    in.key = smc_fourcc(key);
    in.data8 = 9; /* GetKeyInfo */
    if (!smc_call(&in, &out)) return 0;
    if (out.keyInfo.dataSize == 0 || out.keyInfo.dataSize > 32) return 0;
    *type = out.keyInfo.dataType;
    *size = out.keyInfo.dataSize;
    return 1;
}
static int smc_read_ent(const SMcKeyEnt *e, double *out) {
    if (!e->present) return 0;
    SMcKeyData in, outd;
    memset(&in, 0, sizeof(in));
    in.key = smc_fourcc(e->key);
    in.keyInfo.dataSize = e->data_size;
    in.data8 = 5; /* ReadKey */
    if (!smc_call(&in, &outd)) return 0;
    return smc_decode(e->data_type, outd.bytes, e->data_size, out);
}
/* Non-group keys (fan/power), key info cached in the same table
 * with group -1. */
static SMcKeyEnt *smc_ent_for(const char key[4], int group) {
    for (int i = 0; i < smc_key_count; i++)
        if (memcmp(smc_keys[i].key, key, 4) == 0) return &smc_keys[i];
    if (smc_key_count >= PROBE_MAX_SMC_KEYS) return NULL;
    SMcKeyEnt *e = &smc_keys[smc_key_count++];
    memcpy(e->key, key, 4);
    e->key[4] = '\0';
    e->group = group;
    e->present = smc_get_key_info(key, &e->data_type, &e->data_size);
    return e;
}
static int smc_read_named(const char key[4], double *out) {
    SMcKeyEnt *e = smc_ent_for(key, -1);
    return e && smc_read_ent(e, out);
}
static void smc_setup(double now) {
    if (smc_setup_done) return;
    if (now - last_smc_setup < 30.0) return; /* bounded retry */
    last_smc_setup = now;
    if (!smc_open()) return;
    for (int i = 0; i < smc_key_count; i++)
        if (!smc_keys[i].present)
            smc_keys[i].present = smc_get_key_info(
                smc_keys[i].key, &smc_keys[i].data_type,
                &smc_keys[i].data_size);
    for (int g = 0; g < G_COUNT; g++) {
        const char *p = temp_groups[g].keys;
        while (*p) {
            smc_ent_for(p, g);
            p += 4;
            if (*p == ' ') p++;
        }
    }
    /* Setup counts as done when every hotspot tier can meet its
     * minimum from present keys; otherwise retry in 30 s. */
    int done = 1;
    const int required[3] = {G_P_HOT, G_E_HOT, G_GPU_HOT};
    for (int r = 0; r < 3; r++) {
        int present = 0;
        for (int i = 0; i < smc_key_count; i++)
            if (smc_keys[i].group == required[r] && smc_keys[i].present)
                present++;
        if (present < temp_groups[required[r]].min_valid) done = 0;
    }
    smc_setup_done = done;
}
static int smc_group_reading(int group, int mode, double *out) {
    double values[32];
    int n = 0;
    for (int i = 0; i < smc_key_count && n < 32; i++) {
        if (smc_keys[i].group != group) continue;
        double v = NAN;
        smc_read_ent(&smc_keys[i], &v);
        values[n++] = v;
    }
    return temp_aggregate(values, n, mode, temp_groups[group].min_valid, out);
}

/* IOHID temperature services via dlopen, exact product names only:
 * "PMU tdie1..14", "PMU2 tdie1..10", "NAND CH0 temp". tcal/tdev
 * stay unmapped on purpose. */
typedef CFTypeRef (*HIDCreateFn)(CFAllocatorRef);
typedef void (*HIDSetMatchingFn)(CFTypeRef, CFDictionaryRef);
typedef CFArrayRef (*HIDCopyServicesFn)(CFTypeRef);
typedef CFTypeRef (*HIDCopyPropertyFn)(CFTypeRef, CFStringRef);
typedef CFTypeRef (*HIDCopyEventFn)(CFTypeRef, int64_t, int32_t, int64_t);
typedef double (*HIDGetFloatFn)(CFTypeRef, uint32_t);
static void *hid_lib = NULL;
static CFTypeRef hid_client = NULL;
static HIDCopyServicesFn hid_copy_services = NULL;
static HIDCopyPropertyFn hid_copy_property = NULL;
static HIDCopyEventFn hid_copy_event = NULL;
static HIDGetFloatFn hid_get_float = NULL;
static CFTypeRef pmu_services[14];
static int pmu_count = 0;
static CFTypeRef pmu2_services[10];
static int pmu2_count = 0;
static CFTypeRef nand_service = NULL;
static double last_hid_setup = -1000.0;

static int hid_kind(const char *product) {
    if (strcmp(product, "NAND CH0 temp") == 0) return 3;
    const char *num = NULL;
    int kind = 0, max_n = 0;
    if (strncmp(product, "PMU2 tdie", 9) == 0) {
        num = product + 9; kind = 2; max_n = 10;
    } else if (strncmp(product, "PMU tdie", 8) == 0) {
        num = product + 8; kind = 1; max_n = 14;
    } else {
        return 0;
    }
    if (num[0] < '0' || num[0] > '9') return 0;
    char *end = NULL;
    long n = strtol(num, &end, 10);
    if (!end || *end != '\0' || n < 1 || n > max_n) return 0;
    return kind;
}
static void hid_setup(double now) {
    if (pmu_count >= 7) return;
    if (now - last_hid_setup < 30.0) return;
    last_hid_setup = now;
    if (!hid_client) {
        if (!hid_lib)
            hid_lib = dlopen("/System/Library/Frameworks/IOKit.framework/IOKit",
                             RTLD_LAZY);
        if (!hid_lib) return;
        HIDCreateFn create_fn =
            (HIDCreateFn)dlsym(hid_lib, "IOHIDEventSystemClientCreate");
        HIDSetMatchingFn set_matching =
            (HIDSetMatchingFn)dlsym(hid_lib, "IOHIDEventSystemClientSetMatching");
        hid_copy_services =
            (HIDCopyServicesFn)dlsym(hid_lib, "IOHIDEventSystemClientCopyServices");
        hid_copy_property =
            (HIDCopyPropertyFn)dlsym(hid_lib, "IOHIDServiceClientCopyProperty");
        hid_copy_event =
            (HIDCopyEventFn)dlsym(hid_lib, "IOHIDServiceClientCopyEvent");
        hid_get_float =
            (HIDGetFloatFn)dlsym(hid_lib, "IOHIDEventGetFloatValue");
        if (!create_fn || !set_matching || !hid_copy_services ||
            !hid_copy_property || !hid_copy_event || !hid_get_float)
            return;
        CFTypeRef client = create_fn(kCFAllocatorDefault);
        if (!client) return;
        int page_val = 0xff00, usage_val = 5;
        CFNumberRef page_num =
            CFNumberCreate(kCFAllocatorDefault, kCFNumberIntType, &page_val);
        CFNumberRef usage_num =
            CFNumberCreate(kCFAllocatorDefault, kCFNumberIntType, &usage_val);
        CFDictionaryRef matching = NULL;
        if (page_num && usage_num) {
            const void *keys[2] = {CFSTR("PrimaryUsagePage"),
                                   CFSTR("PrimaryUsage")};
            const void *vals[2] = {page_num, usage_num};
            matching = CFDictionaryCreate(
                kCFAllocatorDefault, keys, vals, 2,
                &kCFTypeDictionaryKeyCallBacks,
                &kCFTypeDictionaryValueCallBacks);
        }
        if (matching) set_matching(client, matching);
        if (matching) CFRelease(matching);
        if (page_num) CFRelease(page_num);
        if (usage_num) CFRelease(usage_num);
        if (!matching) { CFRelease(client); return; }
        hid_client = client;
    }
    CFArrayRef services = hid_copy_services(hid_client);
    if (!services) return;
    CFTypeRef new_pmu[14] = {0}, new_pmu2[10] = {0}, new_nand = NULL;
    int new_pmu_count = 0, new_pmu2_count = 0;
    char seen[25][32];
    int seen_count = 0;
    CFIndex total = CFArrayGetCount(services);
    for (CFIndex i = 0; i < total; i++) {
        CFTypeRef svc = CFArrayGetValueAtIndex(services, i);
        if (!svc) continue;
        char product[128] = {0};
        CFTypeRef prop = hid_copy_property(svc, CFSTR("Product"));
        if (prop) {
            if (CFGetTypeID(prop) == CFStringGetTypeID())
                CFStringGetCString((CFStringRef)prop, product,
                                   (CFIndex)sizeof(product),
                                   kCFStringEncodingUTF8);
            CFRelease(prop);
        }
        int kind = hid_kind(product);
        if (kind == 0) continue;
        int duplicate = 0;
        for (int j = 0; j < seen_count; j++)
            if (strcmp(seen[j], product) == 0) duplicate = 1;
        if (duplicate) continue;
        if (seen_count < 25) {
            strncpy(seen[seen_count], product, 31);
            seen[seen_count][31] = '\0';
            seen_count++;
        }
        if (kind == 1 && new_pmu_count < 14)
            new_pmu[new_pmu_count++] = CFRetain(svc);
        else if (kind == 2 && new_pmu2_count < 10)
            new_pmu2[new_pmu2_count++] = CFRetain(svc);
        else if (kind == 3 && !new_nand)
            new_nand = CFRetain(svc);
    }
    CFRelease(services);
    if (new_pmu_count > pmu_count) {
        for (int i = 0; i < pmu_count; i++) CFRelease(pmu_services[i]);
        memcpy(pmu_services, new_pmu, sizeof(new_pmu));
        pmu_count = new_pmu_count;
    } else {
        for (int i = 0; i < new_pmu_count; i++) CFRelease(new_pmu[i]);
    }
    if (new_pmu2_count > pmu2_count) {
        for (int i = 0; i < pmu2_count; i++) CFRelease(pmu2_services[i]);
        memcpy(pmu2_services, new_pmu2, sizeof(new_pmu2));
        pmu2_count = new_pmu2_count;
    } else {
        for (int i = 0; i < new_pmu2_count; i++) CFRelease(new_pmu2[i]);
    }
    if (new_nand) {
        if (!nand_service) nand_service = new_nand;
        else CFRelease(new_nand);
    }
}
static void hid_teardown(void) {
    for (int i = 0; i < pmu_count; i++) CFRelease(pmu_services[i]);
    pmu_count = 0;
    for (int i = 0; i < pmu2_count; i++) CFRelease(pmu2_services[i]);
    pmu2_count = 0;
    if (nand_service) {
        CFRelease(nand_service);
        nand_service = NULL;
    }
    if (hid_client) {
        CFRelease(hid_client);
        hid_client = NULL;
    }
}
static double hid_read_temp(CFTypeRef service) {
    if (!service || !hid_copy_event || !hid_get_float) return NAN;
    CFTypeRef event = hid_copy_event(service, 15, 0, 0);
    if (!event) return NAN;
    double temp = hid_get_float(event, (15u << 16));
    CFRelease(event);
    return temp;
}
static int hid_group_reading(CFTypeRef *services, int count, int min_valid,
                             double *out) {
    double values[14];
    int n = 0;
    for (int i = 0; i < count && n < 14; i++)
        values[n++] = hid_read_temp(services[i]);
    return temp_aggregate(values, n, 1, min_valid, out);
}

/* AppleCLPC SoC breakdown via private IOReport, dlopen'd like
 * MiniMonitor. Subscription shape mirrors MiniMonitor's proven
 * one: Energy Model channel dict with the six synthetic CLPC
 * channels appended; only CLPC-group channels are parsed, Energy
 * Model rails are frozen on macOS 27 for unentitled readers and
 * are never displayed. */
typedef CFDictionaryRef (*IORCopyChannelsFn)(CFStringRef, CFStringRef,
                                             uint64_t, uint64_t, uint64_t);
typedef void *(*IORCreateSubFn)(void *, CFMutableDictionaryRef,
                                CFMutableDictionaryRef *, uint64_t, CFTypeRef);
typedef CFDictionaryRef (*IORCreateSamplesFn)(void *, CFMutableDictionaryRef,
                                              CFTypeRef);
typedef CFDictionaryRef (*IORCreateDeltaFn)(CFDictionaryRef, CFDictionaryRef,
                                            CFTypeRef);
typedef CFStringRef (*IORChannelStringFn)(CFDictionaryRef);
typedef int64_t (*IORSimpleValueFn)(CFDictionaryRef, int32_t);
static void *ior_lib = NULL;
static void *ior_subscription = NULL;
static CFMutableDictionaryRef ior_subbed = NULL;
static CFDictionaryRef ior_prev_sample = NULL;
static double ior_prev_time = 0.0;
static IORCreateSamplesFn ior_create_samples = NULL;
static IORCreateDeltaFn ior_create_delta = NULL;
static IORChannelStringFn ior_channel_name = NULL;
static IORChannelStringFn ior_channel_unit = NULL;
static IORChannelStringFn ior_channel_group = NULL;
static IORSimpleValueFn ior_simple_value = NULL;
static double last_ior_setup = -1000.0;
static int ior_failures = 0;

static int os_major_version(void) {
    char version[32] = "";
    size_t size = sizeof(version);
    if (sysctlbyname("kern.osproductversion", version, &size, NULL, 0) != 0)
        return 0;
    return atoi(version);
}
static CFNumberRef cf_number_i64(int64_t value) {
    return CFNumberCreate(kCFAllocatorDefault, kCFNumberSInt64Type, &value);
}
static CFMutableDictionaryRef make_clpc_channel(uint64_t driver_id,
                                                uint64_t report_id,
                                                const char *name) {
    CFStringRef name_ref = CFStringCreateWithCString(
        kCFAllocatorDefault, name, kCFStringEncodingUTF8);
    CFNumberRef id_ref = cf_number_i64((int64_t)report_id);
    CFNumberRef type_ref = cf_number_i64(1 | (2 << 16) | (1LL << 32));
    CFNumberRef unit_ref = cf_number_i64((3LL << 56) | (118LL << 32));
    CFNumberRef driver_ref = cf_number_i64((int64_t)driver_id);
    CFMutableDictionaryRef channel = NULL;
    if (name_ref && id_ref && type_ref && unit_ref && driver_ref) {
        const void *legend_values[3] = {id_ref, type_ref, name_ref};
        CFArrayRef legend = CFArrayCreate(kCFAllocatorDefault, legend_values,
                                          3, &kCFTypeArrayCallBacks);
        CFMutableDictionaryRef info = CFDictionaryCreateMutable(
            kCFAllocatorDefault, 1, &kCFTypeDictionaryKeyCallBacks,
            &kCFTypeDictionaryValueCallBacks);
        if (info)
            CFDictionarySetValue(info, CFSTR("IOReportChannelUnit"), unit_ref);
        channel = CFDictionaryCreateMutable(
            kCFAllocatorDefault, 6, &kCFTypeDictionaryKeyCallBacks,
            &kCFTypeDictionaryValueCallBacks);
        if (channel && legend && info) {
            CFDictionarySetValue(channel, CFSTR("DriverID"), driver_ref);
            CFDictionarySetValue(channel, CFSTR("DriverName"),
                                 CFSTR("AppleCLPC"));
            CFDictionarySetValue(channel, CFSTR("IOReportGroupName"),
                                 CFSTR("CLPC"));
            CFDictionarySetValue(channel, CFSTR("IOReportSubGroupName"),
                                 CFSTR("Energy Counters"));
            CFDictionarySetValue(channel, CFSTR("IOReportChannelInfo"), info);
            CFDictionarySetValue(channel, CFSTR("LegendChannel"), legend);
        } else if (channel) {
            CFRelease(channel);
            channel = NULL;
        }
        if (legend) CFRelease(legend);
        if (info) CFRelease(info);
    }
    if (name_ref) CFRelease(name_ref);
    if (id_ref) CFRelease(id_ref);
    if (type_ref) CFRelease(type_ref);
    if (unit_ref) CFRelease(unit_ref);
    if (driver_ref) CFRelease(driver_ref);
    return channel;
}
/* Report IDs (table index << 32 | key), all nJ, macmon MIT facts. */
static const struct { uint32_t index, key; const char *name; } clpc_reports[6] = {
    {16, 0x4a854d94u, "CPU Energy"},
    {25, 0x3b3e3b79u, "GPU Energy"},
    {24, 0x1ff4a9ecu, "ANE"},
    {26, 0x9a44d225u, "DRAM"},
    {27, 0x0d8002b6u, "DCS"},
    {9,  0x6ab990d0u, "Package Energy"},
};
static int append_clpc_channels(CFMutableDictionaryRef desired) {
    if (os_major_version() != 27) return 0;
    CFMutableDictionaryRef matching = IOServiceMatching("AppleCLPC");
    if (!matching) return 0;
    io_iterator_t iterator = 0;
    if (IOServiceGetMatchingServices(PROBE_IO_MAIN_PORT, matching,
                                     &iterator) != KERN_SUCCESS ||
        iterator == 0)
        return 0;
    int appended = 0;
    io_service_t service;
    while (appended == 0 && (service = IOIteratorNext(iterator)) != 0) {
        uint64_t driver_id = 0;
        CFMutableDictionaryRef props = NULL;
        int have_props =
            IORegistryEntryGetRegistryEntryID(service, &driver_id) ==
                KERN_SUCCESS &&
            IORegistryEntryCreateCFProperties(service, &props,
                                              kCFAllocatorDefault, 0) ==
                KERN_SUCCESS &&
            props != NULL;
        int mapped = 0;
        if (have_props) {
            CFTypeRef bundle = CFDictionaryGetValue(
                props, CFSTR("CFBundleIdentifier"));
            char bundle_text[128] = "";
            if (bundle && CFGetTypeID(bundle) == CFStringGetTypeID() &&
                CFStringGetCString((CFStringRef)bundle, bundle_text,
                                   sizeof(bundle_text),
                                   kCFStringEncodingUTF8) &&
                strcmp(bundle_text, "com.apple.driver.AppleT8132CLPC") == 0)
                mapped = 1;
        }
        if (props) CFRelease(props);
        IOObjectRelease(service);
        if (!mapped) continue;
        CFTypeRef existing =
            CFDictionaryGetValue(desired, CFSTR("IOReportChannels"));
        CFMutableArrayRef channels = NULL;
        if (existing && CFGetTypeID(existing) == CFArrayGetTypeID())
            channels = CFArrayCreateMutableCopy(kCFAllocatorDefault, 0,
                                                (CFArrayRef)existing);
        else
            channels = CFArrayCreateMutable(kCFAllocatorDefault, 0,
                                            &kCFTypeArrayCallBacks);
        if (!channels) break;
        for (int i = 0; i < 6; i++) {
            uint64_t report_id =
                ((uint64_t)clpc_reports[i].index << 32) | clpc_reports[i].key;
            CFMutableDictionaryRef channel =
                make_clpc_channel(driver_id, report_id, clpc_reports[i].name);
            if (!channel) continue;
            CFArrayAppendValue(channels, channel);
            CFRelease(channel);
            appended++;
        }
        if (appended > 0)
            CFDictionarySetValue(desired, CFSTR("IOReportChannels"), channels);
        CFRelease(channels);
    }
    IOObjectRelease(iterator);
    return appended;
}
static void ior_teardown(void) {
    if (ior_prev_sample) CFRelease(ior_prev_sample);
    ior_prev_sample = NULL;
    if (ior_subbed) CFRelease(ior_subbed);
    ior_subbed = NULL;
    if (ior_subscription) CFRelease((CFTypeRef)ior_subscription);
    ior_subscription = NULL;
}
static int ior_setup(double now) {
    if (ior_subscription && ior_subbed) return 1;
    if (now - last_ior_setup < 30.0) return 0;
    last_ior_setup = now;
    if (!ior_lib)
        ior_lib = dlopen("/usr/lib/libIOReport.dylib", RTLD_LAZY | RTLD_LOCAL);
    if (!ior_lib) return 0;
    IORCopyChannelsFn copy_channels =
        (IORCopyChannelsFn)dlsym(ior_lib, "IOReportCopyChannelsInGroup");
    IORCreateSubFn create_sub =
        (IORCreateSubFn)dlsym(ior_lib, "IOReportCreateSubscription");
    ior_create_samples =
        (IORCreateSamplesFn)dlsym(ior_lib, "IOReportCreateSamples");
    ior_create_delta =
        (IORCreateDeltaFn)dlsym(ior_lib, "IOReportCreateSamplesDelta");
    ior_channel_name =
        (IORChannelStringFn)dlsym(ior_lib, "IOReportChannelGetChannelName");
    ior_channel_unit =
        (IORChannelStringFn)dlsym(ior_lib, "IOReportChannelGetUnitLabel");
    ior_channel_group =
        (IORChannelStringFn)dlsym(ior_lib, "IOReportChannelGetGroup");
    ior_simple_value =
        (IORSimpleValueFn)dlsym(ior_lib, "IOReportSimpleGetIntegerValue");
    if (!copy_channels || !create_sub || !ior_create_samples ||
        !ior_create_delta || !ior_channel_name || !ior_channel_unit ||
        !ior_simple_value)
        return 0;
    CFDictionaryRef channels =
        copy_channels(CFSTR("Energy Model"), NULL, 0, 0, 0);
    if (!channels) return 0;
    CFMutableDictionaryRef desired =
        CFDictionaryCreateMutableCopy(kCFAllocatorDefault, 0, channels);
    CFRelease(channels);
    if (!desired) return 0;
    int appended = append_clpc_channels(desired);
    if (appended < 6) { /* not this machine/OS: stay unavailable */
        CFRelease(desired);
        return 0;
    }
    CFMutableDictionaryRef subbed = NULL;
    void *subscription = create_sub(NULL, desired, &subbed, 0, NULL);
    CFRelease(desired);
    if (!subscription || !subbed) {
        if (subbed) CFRelease(subbed);
        if (subscription) CFRelease((CFTypeRef)subscription);
        return 0;
    }
    ior_subscription = subscription;
    ior_subbed = subbed;
    ior_prev_sample = ior_create_samples(subscription, subbed, NULL);
    ior_prev_time = now;
    return 1;
}
static double energy_unit_scale(const char *unit) {
    if (strcmp(unit, "J") == 0) return 1.0;
    if (strcmp(unit, "mJ") == 0) return 1e-3;
    if (strcmp(unit, "nJ") == 0) return 1e-9;
    if (strcmp(unit, "uJ") == 0 || strcmp(unit, "\xC2\xB5J") == 0 ||
        strcmp(unit, "\xCE\xBCJ") == 0)
        return 1e-6;
    return -1.0;
}
static int clpc_kind(const char *name) {
    if (strcmp(name, "CPU Energy") == 0) return 0;
    if (strcmp(name, "GPU Energy") == 0) return 1;
    if (strcmp(name, "ANE") == 0) return 2;
    if (strcmp(name, "DRAM") == 0) return 3;
    if (strcmp(name, "DCS") == 0) return 4;
    if (strcmp(name, "Package Energy") == 0) return 5;
    return -1;
}
static void ior_update(double now) {
    soc_cpu_mw = soc_gpu_mw = soc_ane_mw = -1;
    soc_dram_mw = soc_dcs_mw = soc_package_mw = -1;
    if (!ior_setup(now)) return;
    if (ior_prev_sample && now - ior_prev_time < 0.5) return;
    CFDictionaryRef sample =
        ior_create_samples(ior_subscription, ior_subbed, NULL);
    if (!sample) {
        if (++ior_failures >= 3) { ior_teardown(); ior_failures = 0; }
        return;
    }
    if (!ior_prev_sample) {
        ior_prev_sample = sample;
        ior_prev_time = now;
        return;
    }
    double elapsed = now - ior_prev_time;
    CFDictionaryRef delta = NULL;
    if (elapsed >= 0.5 && elapsed <= 15.0) /* never average across a pause */
        delta = ior_create_delta(ior_prev_sample, sample, NULL);
    CFRelease(ior_prev_sample);
    ior_prev_sample = sample;
    ior_prev_time = now;
    if (!delta) {
        if (++ior_failures >= 3) { ior_teardown(); ior_failures = 0; }
        return;
    }
    double joules[6] = {0};
    int saw[6] = {0};
    int invalid = 0;
    CFTypeRef items_ref = CFDictionaryGetValue(delta, CFSTR("IOReportChannels"));
    if (!items_ref || CFGetTypeID(items_ref) != CFArrayGetTypeID()) {
        invalid = 1;
    } else {
        CFArrayRef items = (CFArrayRef)items_ref;
        CFIndex count = CFArrayGetCount(items);
        for (CFIndex i = 0; i < count; i++) {
            CFTypeRef ch_ref = CFArrayGetValueAtIndex(items, i);
            if (!ch_ref || CFGetTypeID(ch_ref) != CFDictionaryGetTypeID())
                continue;
            CFDictionaryRef channel = (CFDictionaryRef)ch_ref;
            CFStringRef group_ref = ior_channel_group
                ? ior_channel_group(channel)
                : (CFStringRef)CFDictionaryGetValue(
                      channel, CFSTR("IOReportGroupName"));
            if (!group_ref || CFGetTypeID(group_ref) != CFStringGetTypeID() ||
                CFStringCompare(group_ref, CFSTR("CLPC"), 0) !=
                    kCFCompareEqualTo)
                continue; /* Energy Model: never displayed */
            CFStringRef name_ref = ior_channel_name(channel);
            if (!name_ref || CFGetTypeID(name_ref) != CFStringGetTypeID()) {
                invalid = 1;
                continue;
            }
            char name[128] = "";
            if (!CFStringGetCString(name_ref, name, sizeof(name),
                                    kCFStringEncodingUTF8)) {
                invalid = 1;
                continue;
            }
            int kind = clpc_kind(name);
            if (kind < 0) continue;
            if (saw[kind]) { invalid = 1; continue; } /* duplicate rail */
            CFStringRef unit_ref = ior_channel_unit(channel);
            char unit[32] = "";
            if (!unit_ref || CFGetTypeID(unit_ref) != CFStringGetTypeID() ||
                !CFStringGetCString(unit_ref, unit, sizeof(unit),
                                    kCFStringEncodingUTF8)) {
                invalid = 1;
                continue;
            }
            size_t ulen = strlen(unit);
            while (ulen > 0 && unit[ulen - 1] == ' ') unit[--ulen] = '\0';
            double scale = energy_unit_scale(unit);
            int64_t raw = ior_simple_value(channel, 0);
            if (scale < 0.0 || raw < 0) { invalid = 1; continue; }
            joules[kind] = (double)raw * scale;
            saw[kind] = 1;
        }
    }
    CFRelease(delta);
    /* Complete breakdown or honest unavailable; plausibility gate
     * mirrors MiniMonitor (frozen-counter catch-up rejection). */
    int complete = saw[0] && saw[1] && saw[2] && saw[3] && saw[5];
    if (invalid || !complete) {
        if (++ior_failures >= 3) { ior_teardown(); ior_failures = 0; }
        return;
    }
    double cpu_w = joules[0] / elapsed, gpu_w = joules[1] / elapsed;
    double ane_w = joules[2] / elapsed, dram_w = joules[3] / elapsed;
    double dcs_w = saw[4] ? joules[4] / elapsed : -1.0;
    double package_w = joules[5] / elapsed;
    double sum = cpu_w + gpu_w + ane_w + dram_w;
    double tol = sum * 0.05 > 0.05 ? sum * 0.05 : 0.05;
    int plausible = cpu_w > 0.01 && cpu_w <= 65.0 && dram_w > 0.01 &&
                    dram_w <= 65.0 && gpu_w >= 0.0 && gpu_w <= 65.0 &&
                    ane_w >= 0.0 && ane_w <= 65.0 && package_w > 0.01 &&
                    package_w <= 80.0 && package_w + tol >= sum &&
                    package_w <= sum * 2.0 + 10.0;
    if (!plausible) {
        if (++ior_failures >= 3) { ior_teardown(); ior_failures = 0; }
        return;
    }
    ior_failures = 0;
    soc_cpu_mw = mw_of(cpu_w);
    soc_gpu_mw = mw_of(gpu_w);
    soc_ane_mw = mw_of(ane_w);
    soc_dram_mw = mw_of(dram_w);
    soc_dcs_mw = dcs_w >= 0.0 && dcs_w <= 65.0 ? mw_of(dcs_w) : -1;
    soc_package_mw = mw_of(package_w);
}

static int thermal_refresh_inner(double now) {
    smc_setup(now);
    hid_setup(now);
    double v = 0.0;
    int src = 0;
    /* CPU P hotspot: max tier -> TCMz -> middle median. */
    temp_p_x10 = -1;
    if (smc_group_reading(G_P_HOT, 0, &v)) src = 1;
    else if (smc_group_reading(G_P_TCMZ, 0, &v)) src = 2;
    else if (smc_group_reading(G_P_MID, 1, &v)) src = 3;
    else src = 0;
    if (src) temp_p_x10 = x10_of(temp_smooth(&smooth_p, v, src, now, 10.0));
    else memset(&smooth_p, 0, sizeof(smooth_p));
    /* CPU E hotspot: max tier -> middle median -> representative. */
    temp_e_x10 = -1;
    if (smc_group_reading(G_E_HOT, 0, &v)) src = 1;
    else if (smc_group_reading(G_E_MID, 1, &v)) src = 2;
    else if (smc_group_reading(G_E_REP, 1, &v)) src = 3;
    else src = 0;
    if (src) temp_e_x10 = x10_of(temp_smooth(&smooth_e, v, src, now, 5.0));
    else memset(&smooth_e, 0, sizeof(smooth_e));
    /* GPU hotspot: max tier (sentinels filtered) -> representative. */
    temp_gpu_x10 = -1;
    if (smc_group_reading(G_GPU_HOT, 0, &v)) src = 1;
    else if (smc_group_reading(G_GPU_REP, 1, &v)) src = 2;
    else src = 0;
    if (src) temp_gpu_x10 = x10_of(temp_smooth(&smooth_gpu, v, src, now, 5.0));
    else memset(&smooth_gpu, 0, sizeof(smooth_gpu));
    /* SoC die: IOHID PMU median -> SMC TPD median. PMU2 separate. */
    temp_soc_x10 = hid_group_reading(pmu_services, pmu_count, 7, &v) ||
                           smc_group_reading(G_SOC_SMC, 1, &v)
                       ? x10_of(v) : -1;
    temp_pmu2_x10 = hid_group_reading(pmu2_services, pmu2_count, 5, &v) ||
                            smc_group_reading(G_PMU2_SMC, 1, &v)
                        ? x10_of(v) : -1;
    /* SSD: median NAND + TH*, fallback TH0p, then NAND alone. */
    temp_ssd_x10 = -1;
    {
        double values[8];
        int n = 0;
        double th0p = NAN;
        for (int i = 0; i < smc_key_count && n < 7; i++) {
            if (smc_keys[i].group != G_SSD_SMC) continue;
            double value = NAN;
            smc_read_ent(&smc_keys[i], &value);
            if (strcmp(smc_keys[i].key, "TH0p") == 0) th0p = value;
            values[n++] = value;
        }
        double nand = hid_read_temp(nand_service);
        values[n++] = nand;
        if (temp_aggregate(values, n, 1, 3, &v) ||
            temp_aggregate(&th0p, 1, 0, 1, &v) ||
            temp_aggregate(&nand, 1, 0, 1, &v))
            temp_ssd_x10 = x10_of(v);
    }
    /* Fan: FNum/F0Mx discovery cached in key table, F0Ac live. */
    fan_rpm = fan_max_rpm = -1;
    double fnum = 0.0;
    if (smc_read_named("FNum", &fnum) && fnum >= 1.0 && fnum <= 10.0 &&
        fnum == floor(fnum)) {
        double best = -1.0, best_max = -1.0;
        for (int i = 0; i < (int)fnum; i++) {
            char ac[5] = {'F', (char)('0' + i), 'A', 'c', '\0'};
            char mx[5] = {'F', (char)('0' + i), 'M', 'x', '\0'};
            double rpm = 0.0, max_rpm = 0.0;
            if (smc_read_named(ac, &rpm) && rpm >= 0.0 && rpm < 20000.0 &&
                rpm > best) {
                best = rpm;
                best_max = smc_read_named(mx, &max_rpm) && max_rpm > 0.0 &&
                                   max_rpm < 20000.0
                               ? max_rpm : -1.0;
            }
        }
        if (best >= 0.0) {
            fan_rpm = (int64_t)(best + 0.5);
            fan_max_rpm = best_max > 0.0 ? (int64_t)(best_max + 0.5) : -1;
        }
    }
    /* Power: PSTR System; PDTR Adapter, PD0R identical fallback. */
    double watts = 0.0;
    power_system_mw = smc_read_named("PSTR", &watts) && watts > 0.0 &&
                              watts < 500.0
                          ? mw_of(watts) : -1;
    power_adapter_mw =
        (smc_read_named("PDTR", &watts) && watts > 0.0 && watts < 500.0) ||
                (smc_read_named("PD0R", &watts) && watts > 0.0 &&
                 watts < 500.0)
            ? mw_of(watts) : -1;
    /* Reopen AppleSMC after 3 consecutive total SMC read failures so a stale
     * user-client connection after sleep/wake does not wedge sensors forever. */
    int any_smc_ok = temp_p_x10 >= 0 || temp_e_x10 >= 0 || temp_gpu_x10 >= 0 ||
                     fan_rpm >= 0 || power_system_mw >= 0;
    if (any_smc_ok) {
        smc_failures = 0;
    } else if (smc_conn != 0 && ++smc_failures >= 3) {
        smc_close();
        smc_setup_done = 0;
    }
    ior_update(now);
    return temp_p_x10 >= 0 || power_system_mw >= 0;
}
#endif /* __APPLE__ */

static void handle_wake(void) {
    clear_cpu_core_pcts();
    /* Break rate continuity without erasing session byte totals. */
    net_state.has_baseline = 0;
    net_state.rebase_next = 1;
    net_down = net_up = -1;
    eth_down = eth_up = wifi_down = wifi_up = -1;
    last_net_refresh = -1000.0;
    last_ip_refresh = -1000.0;

    disk_state.has_baseline = 0;
    disk_state.rebase_next = 1;
    disk_read = disk_write = -1;
    last_disk_refresh = -1000.0;
    last_root_refresh = -1000.0;
    last_smart_refresh = -1000.0;
    last_gpu_refresh = -1000.0;
    last_therm_refresh = -1000.0;

#if defined(__APPLE__)
    if (prev_info) {
        vm_deallocate(mach_task_self_, (vm_address_t)prev_info,
                      (vm_size_t)prev_info_count * sizeof(integer_t));
        prev_info = NULL;
        prev_info_count = 0;
    }
    prev_cpu_time = -1.0;

    name_cache_count = 0;
    type_cache_count = 0;
    last_type_batch = -1000.0;
    virt_cache_count = 0;

    if (gpu_service != 0) {
        IOObjectRelease(gpu_service);
        gpu_service = 0;
    }
    last_gpu_search = -1000.0;
    gpu_percent_x10 = -1;
    gpu_renderer_x10 = -1;
    gpu_tiler_x10 = -1;
    gpu_mem_in_use_bytes = -1;

    smc_close();
    smc_setup_done = 0;
    last_smc_setup = -1000.0;
    memset(&smooth_p, 0, sizeof(smooth_p));
    memset(&smooth_e, 0, sizeof(smooth_e));
    memset(&smooth_gpu, 0, sizeof(smooth_gpu));

    hid_teardown();
    last_hid_setup = -1000.0;

    ior_teardown();
    ior_failures = 0;
    last_ior_setup = -1000.0;
#else
    have_prev = false;
    prev_cpu_time = -1.0;
#endif
}

int64_t probe_thermal_refresh(void) {
    double now = now_seconds();
    if (now < 0) return 0;
    if (now - last_therm_refresh < 6.0)
        return temp_p_x10 >= 0 || power_system_mw >= 0 ? 1 : 0;
    last_therm_refresh = now;
#if defined(__APPLE__)
    int ok = thermal_refresh_inner(now);
    therm_seq++;
    double done = now_seconds();
    if (done >= now) diag_therm_ms = (int64_t)((done - now) * 1000.0);
    return ok ? 1 : 0;
#else
    diag_therm_ms = 0;
    return 0; /* Linux: suhu/power unavailable jujur */
#endif
}
/* One-shot CLI: prime CLPC baseline, wait, then force a sample
 * inside the 6 s cadence (CLPC delta still needs >= 0.5 s). */
int64_t probe_thermal_refresh_force(void) {
    double now = now_seconds();
    if (now < 0) return 0;
    last_therm_refresh = now;
#if defined(__APPLE__)
    int ok = thermal_refresh_inner(now);
    therm_seq++;
    double done = now_seconds();
    if (done >= now) diag_therm_ms = (int64_t)((done - now) * 1000.0);
    return ok ? 1 : 0;
#else
    diag_therm_ms = 0;
    return 0;
#endif
}
int64_t probe_temp_p_x10(void) { return temp_p_x10; }
int64_t probe_temp_e_x10(void) { return temp_e_x10; }
int64_t probe_temp_gpu_x10(void) { return temp_gpu_x10; }
int64_t probe_temp_soc_x10(void) { return temp_soc_x10; }
int64_t probe_temp_pmu2_x10(void) { return temp_pmu2_x10; }
int64_t probe_temp_ssd_x10(void) { return temp_ssd_x10; }
int64_t probe_fan_rpm(void) { return fan_rpm; }
int64_t probe_fan_max_rpm(void) { return fan_max_rpm; }
int64_t probe_power_system_mw(void) { return power_system_mw; }
int64_t probe_power_adapter_mw(void) { return power_adapter_mw; }
int64_t probe_soc_cpu_mw(void) { return soc_cpu_mw; }
int64_t probe_soc_gpu_mw(void) { return soc_gpu_mw; }
int64_t probe_soc_ane_mw(void) { return soc_ane_mw; }
int64_t probe_soc_dram_mw(void) { return soc_dram_mw; }
int64_t probe_soc_dcs_mw(void) { return soc_dcs_mw; }
int64_t probe_soc_package_mw(void) { return soc_package_mw; }
int64_t probe_diag_therm_ms(void) { return diag_therm_ms; }
int64_t probe_diag_therm_seq(void) { return therm_seq; }
