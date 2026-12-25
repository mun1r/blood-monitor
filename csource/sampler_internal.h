/* Internal helpers and cross-domain hooks shared by csource/sampler_*.c.
 * Not part of the public C3 FFI (see csource/sampler.h). */
#ifndef M4_MONITOR_SAMPLER_INTERNAL_H
#define M4_MONITOR_SAMPLER_INTERNAL_H

#include <stddef.h>
#include <stdint.h>

double probe_now_seconds(void);
double probe_continuous_seconds(void);
int64_t probe_clamp_i64(uint64_t v);
int probe_sleep_gap_detected(double prev_awake, double cur_awake,
                             double prev_cont, double cur_cont);

/* Per-domain wake hooks invoked by probe_check_wake(). */
void probe_cpu_on_wake(void);
void probe_net_on_wake(void);
void probe_disk_on_wake(void);
void probe_gpu_on_wake(void);
void probe_thermal_on_wake(void);

/* Domain text accessors for probe_copy_text(). */
const char *probe_net_text(int64_t kind);
const char *probe_smart_model_text(void);

#if defined(__APPLE__)
#include <CoreFoundation/CoreFoundation.h>
#include <IOKit/IOKitLib.h>

#ifdef kIOMainPortDefault
#define PROBE_IO_MAIN_PORT kIOMainPortDefault
#else
#define PROBE_IO_MAIN_PORT MACH_PORT_NULL
#endif

static inline int probe_cfnumber_i64(CFTypeRef ref, int64_t *out) {
    if (!ref || CFGetTypeID(ref) != CFNumberGetTypeID()) return 0;
    return CFNumberGetValue((CFNumberRef)ref, kCFNumberSInt64Type, out);
}

static inline int probe_cfnumber_double(CFTypeRef ref, double *out) {
    if (!ref || CFGetTypeID(ref) != CFNumberGetTypeID()) return 0;
    double v = 0.0;
    if (!CFNumberGetValue((CFNumberRef)ref, kCFNumberDoubleType, &v)) return 0;
    *out = v;
    return 1;
}
#endif

#endif /* M4_MONITOR_SAMPLER_INTERNAL_H */
