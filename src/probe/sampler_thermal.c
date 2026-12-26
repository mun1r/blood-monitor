/* Thermal sensors (AppleSMC + IOHID), fan RPM, and System/Adapter/SoC power (AppleCLPC). */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "sampler.h"
#include "sampler_internal.h"
#if defined(__APPLE__)
#include <sys/sysctl.h>
#endif

static inline double now_seconds(void) { return probe_now_seconds(); }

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
#if defined(__APPLE__)
/* FNum and per-fan F<i>Mx are hardware constants: cache after the first
 * validated read, drop on wake / SMC reopen. F<i>Ac stays live. */
static int fan_count_cached = -1;
static double fan_max_cached[10];
#endif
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
    static int cached = -1; /* OS version cannot change under a process */
    if (cached >= 0) return cached;
    char version[32] = "";
    size_t size = sizeof(version);
    if (sysctlbyname("kern.osproductversion", version, &size, NULL, 0) != 0)
        return 0;
    cached = atoi(version);
    return cached;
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
    /* Fan: FNum/F<i>Mx cached constants, F<i>Ac live. */
    fan_rpm = fan_max_rpm = -1;
    if (fan_count_cached < 0) {
        double fnum = 0.0;
        if (smc_read_named("FNum", &fnum) && fnum >= 1.0 && fnum <= 10.0 &&
            fnum == floor(fnum)) {
            fan_count_cached = (int)fnum;
            for (int i = 0; i < 10; i++) fan_max_cached[i] = -1.0;
        }
    }
    if (fan_count_cached > 0) {
        double best = -1.0, best_max = -1.0;
        for (int i = 0; i < fan_count_cached; i++) {
            char ac[5] = {'F', (char)('0' + i), 'A', 'c', '\0'};
            double rpm = 0.0;
            if (smc_read_named(ac, &rpm) && rpm >= 0.0 && rpm < 20000.0 &&
                rpm > best) {
                best = rpm;
                if (fan_max_cached[i] <= 0.0) {
                    char mx[5] = {'F', (char)('0' + i), 'M', 'x', '\0'};
                    double max_rpm = 0.0;
                    if (smc_read_named(mx, &max_rpm) && max_rpm > 0.0 &&
                        max_rpm < 20000.0)
                        fan_max_cached[i] = max_rpm;
                }
                best_max = fan_max_cached[i];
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
        fan_count_cached = -1;
    }
    ior_update(now);
    return temp_p_x10 >= 0 || power_system_mw >= 0;
}
#endif /* __APPLE__ */

void probe_thermal_on_wake(void) {
    last_therm_refresh = -1000.0;
#if defined(__APPLE__)
    smc_close();
    smc_setup_done = 0;
    fan_count_cached = -1;
    last_smc_setup = -1000.0;
    memset(&smooth_p, 0, sizeof(smooth_p));
    memset(&smooth_e, 0, sizeof(smooth_e));
    memset(&smooth_gpu, 0, sizeof(smooth_gpu));

    hid_teardown();
    last_hid_setup = -1000.0;

    ior_teardown();
    ior_failures = 0;
    last_ior_setup = -1000.0;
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
    return 0; /* Linux: thermal/power unavailable */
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
