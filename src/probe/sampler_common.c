/* Shared monotonic clocks, sleep/wake detection, wait helper, and text copy. */
#include <errno.h>
#include <stdint.h>
#include <time.h>
#include "sampler.h"
#include "sampler_internal.h"

#if defined(__APPLE__)
#include <mach/mach_time.h>
#endif

/* Monotonic awake clock (pauses during system sleep). */
double probe_now_seconds(void) {
#if defined(__APPLE__)
    return (double)clock_gettime_nsec_np(CLOCK_UPTIME_RAW) / 1e9;
#else
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) return -1.0;
    return (double)ts.tv_sec + (double)ts.tv_nsec / 1e9;
#endif
}

/* Monotonic continuous clock (advances during system sleep, immune to NTP). */
double probe_continuous_seconds(void) {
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
    return probe_now_seconds();
#endif
}

int64_t probe_clamp_i64(uint64_t v) {
    return v > (uint64_t)INT64_MAX ? INT64_MAX : (int64_t)v;
}

int64_t probe_now_ms(void) {
    double now = probe_now_seconds();
    return now < 0 ? -1 : (int64_t)(now * 1000.0);
}

int64_t probe_wait_ms(int64_t ms) {
    if (ms < 0) ms = 0;
    if (ms > 5000) ms = 5000;
    struct timespec ts;
    ts.tv_sec = ms / 1000;
    ts.tv_nsec = (ms % 1000) * 1000000L;
    while (nanosleep(&ts, &ts) != 0) {
        if (errno == EINTR) continue;
        return 0;
    }
    return 1;
}

static int64_t diag_wake_count = 0;
static double last_wake_awake = -1.0;
static double last_wake_cont = -1.0;

/* Pure sleep-gap predicate: >5 s divergence between continuous and awake
 * clocks means the machine slept between ticks (immune to NTP jumps). */
int probe_sleep_gap_detected(double prev_awake, double cur_awake,
                             double prev_cont, double cur_cont) {
    if (prev_awake < 0.0 || cur_awake < 0.0 ||
        prev_cont < 0.0 || cur_cont < 0.0)
        return 0;
    double d_awake = cur_awake - prev_awake;
    double d_cont = cur_cont - prev_cont;
    return (d_cont - d_awake) > 5.0;
}

static void handle_wake(void) {
    probe_cpu_on_wake();
    probe_net_on_wake();
    probe_disk_on_wake();
    probe_gpu_on_wake();
    probe_thermal_on_wake();
}

int64_t probe_check_wake(void) {
    double awake = probe_now_seconds();
    double cont = probe_continuous_seconds();
    int woke = 0;
    if (probe_sleep_gap_detected(last_wake_awake, awake, last_wake_cont, cont)) {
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

/* Text via byte copy: kind 0 eth name, 1 eth ip, 2 wifi name,
 * 3 wifi ip, 4 SMART model. */
static const char *text_for_kind(int64_t kind) {
    if (kind >= 0 && kind <= 3) return probe_net_text(kind);
    if (kind == 4) return probe_smart_model_text();
    return "";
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
