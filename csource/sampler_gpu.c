/* GPU utilization (IOAccelerator PerformanceStatistics on macOS). */
#include <stdint.h>
#include "sampler.h"
#include "sampler_internal.h"

static inline double now_seconds(void) { return probe_now_seconds(); }

static int64_t gpu_percent_x10 = -1;
static int64_t gpu_renderer_x10 = -1;
static int64_t gpu_tiler_x10 = -1;
static int64_t gpu_mem_in_use_bytes = -1;
static double last_gpu_refresh = -1000.0;
static int64_t diag_gpu_ms = -1;

#if defined(__APPLE__)
static inline int cfnumber_i64(CFTypeRef ref, int64_t *out) { return probe_cfnumber_i64(ref, out); }
static inline int cfnumber_double(CFTypeRef ref, double *out) { return probe_cfnumber_double(ref, out); }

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
#endif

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

void probe_gpu_on_wake(void) {
    last_gpu_refresh = -1000.0;
#if defined(__APPLE__)
    if (gpu_service != 0) {
        IOObjectRelease(gpu_service);
        gpu_service = 0;
    }
    last_gpu_search = -1000.0;
    gpu_percent_x10 = -1;
    gpu_renderer_x10 = -1;
    gpu_tiler_x10 = -1;
    gpu_mem_in_use_bytes = -1;
#endif
}
