/* CPU utilization (total + per-core E/P topology), loadavg, uptime, and memory. */
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include "sampler.h"
#include "sampler_internal.h"

#if defined(__APPLE__)
#include <mach/mach.h>
#include <sys/sysctl.h>
#else
#include <stdio.h>
#endif

static inline double now_seconds(void) { return probe_now_seconds(); }
static inline double continuous_seconds(void) { return probe_continuous_seconds(); }

/* Online CPU count is fixed for this machine/process: cache once > 0. */
static int64_t cached_logical_cpus = -1;
int64_t probe_logical_cpus(void) {
    if (cached_logical_cpus > 0) return cached_logical_cpus;
    long n = sysconf(_SC_NPROCESSORS_ONLN);
    if (n > 0) cached_logical_cpus = (int64_t)n;
    return cached_logical_cpus;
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

/* Physical RAM is fixed for the process lifetime: cache once measured > 0. */
static int64_t cached_total_memory = -1;
int64_t probe_total_memory_bytes(void) {
    if (cached_total_memory > 0) return cached_total_memory;
#if defined(__APPLE__)
    uint64_t memsize = 0;
    size_t sz = sizeof(memsize);
    if (sysctlbyname("hw.memsize", &memsize, &sz, NULL, 0) == 0 && memsize > 0 &&
        memsize <= (uint64_t)INT64_MAX) {
        cached_total_memory = (int64_t)memsize;
        return cached_total_memory;
    }
    return -1;
#else
    long pages = sysconf(_SC_PHYS_PAGES);
    long page_size = sysconf(_SC_PAGE_SIZE);
    if (pages <= 0 || page_size <= 0) return -1;
    __int128 total = (__int128)pages * (__int128)page_size;
    if (total > INT64_MAX) return -1;
    cached_total_memory = (int64_t)total;
    return cached_total_memory;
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

/* Processor slot numbers are boot-stable: fetch PROCESSOR_BASIC_INFO once,
 * not on every tick. -1 = not loaded yet. */
static int basic_slots[PROBE_MAX_CORES];
static int basic_count = -1;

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

    /* Fetch the slot map only when the CPU count changes; reuse afterwards. */
    int want_basic = (int)num_cpus < PROBE_MAX_CORES ? (int)num_cpus : PROBE_MAX_CORES;
    if (basic_count != want_basic) {
        natural_t num_basic = 0;
        processor_info_array_t basic_raw = NULL;
        mach_msg_type_number_t num_basic_info = 0;
        if (host_processor_info(host_port(), PROCESSOR_BASIC_INFO,
                                &num_basic, &basic_raw, &num_basic_info) ==
                KERN_SUCCESS && basic_raw != NULL) {
            int m = (int)num_basic < PROBE_MAX_CORES ? (int)num_basic : PROBE_MAX_CORES;
            for (int i = 0; i < m; i++) {
                int32_t slot = ((processor_basic_info_t)basic_raw)[i].slot_num;
                basic_slots[i] = (slot >= 0 && slot < PROBE_MAX_CORES) ? slot : i;
            }
            basic_count = m;
            vm_deallocate(mach_task_self_, (vm_address_t)basic_raw,
                          (vm_size_t)num_basic_info * sizeof(integer_t));
        } else {
            basic_count = -1;
        }
    }

    int curr_max = (int)(num_info / CPU_STATE_MAX);
    int safe_curr = (int)num_cpus;
    if (curr_max < safe_curr) safe_curr = curr_max;
    if (safe_curr > PROBE_MAX_CORES) safe_curr = PROBE_MAX_CORES;

    cpu_core_count = safe_curr;
    /* Kind/slot/counts are boot-stable once topology is loaded: rebuild
     * only when the CPU count, slot map, or topology state changes. */
    static int kind_cache_curr = -1;
    static int kind_cache_basic = -2;
    static int kind_cache_topo = -1;
    if (kind_cache_curr != safe_curr || kind_cache_basic != basic_count ||
        kind_cache_topo != cpu_topo_loaded) {
        kind_cache_curr = safe_curr;
        kind_cache_basic = basic_count;
        kind_cache_topo = cpu_topo_loaded;
        cpu_p_count = 0;
        cpu_e_count = 0;
        for (int i = 0; i < safe_curr; i++) {
            uint32_t slot = (uint32_t)i;
            if (basic_count >= 0 && i < basic_count && basic_slots[i] >= 0 &&
                basic_slots[i] < PROBE_MAX_CORES) {
                slot = (uint32_t)basic_slots[i];
            }
            uint8_t kind = slot < PROBE_MAX_CORES ? slot_kind_map[slot] : PROBE_CORE_UNKNOWN;
            cpu_core_kind[i] = kind;
            cpu_core_slot[i] = (int64_t)slot;
            if (kind == PROBE_CORE_P) cpu_p_count++;
            else if (kind == PROBE_CORE_E) cpu_e_count++;
        }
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
    static vm_size_t cached_page_size = 0;
    if (cached_page_size == 0) {
        if (host_page_size(host, &cached_page_size) != KERN_SUCCESS ||
            cached_page_size == 0) {
            return 0;
        }
    }
    vm_size_t page_size = cached_page_size;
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


void probe_cpu_on_wake(void) {
    clear_cpu_core_pcts();
#if defined(__APPLE__)
    if (prev_info) {
        vm_deallocate(mach_task_self_, (vm_address_t)prev_info,
                      (vm_size_t)prev_info_count * sizeof(integer_t));
        prev_info = NULL;
        prev_info_count = 0;
    }
    prev_cpu_time = -1.0;
#else
    have_prev = false;
    prev_cpu_time = -1.0;
#endif
}
