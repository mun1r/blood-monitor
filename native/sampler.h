#ifndef M4_MONITOR_SAMPLER_H
#define M4_MONITOR_SAMPLER_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Every field is -1 when unavailable. Percentages are x10
 * (123 = 12.3%), rates are bytes/second, power is milliwatts. */
typedef struct {
    int64_t cpu_percent_x10;
    int64_t gpu_percent_x10;
    int64_t ram_used_bytes;
    int64_t ram_total_bytes;
    int64_t disk_read_bps;
    int64_t disk_write_bps;
    int64_t network_down_bps;
    int64_t network_up_bps;
    int64_t power_mw;
} M4Snapshot;

/* Fill one snapshot. Returns 1 when at least one field is available. */
int m4_sample(M4Snapshot *out);

/* Drop CPU/disk/network baselines. The next sample establishes new
 * baselines and reports those rate fields unavailable. */
void m4_reset_baselines(void);

#ifdef __cplusplus
}
#endif

#endif
