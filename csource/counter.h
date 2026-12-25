/* Pure rate & session counter engine shared by network and disk samplers. */
#ifndef M4_MONITOR_COUNTER_H
#define M4_MONITOR_COUNTER_H

#include <stdint.h>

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

typedef struct {
    uint64_t id, in, out;
} ProbeSample;

uint64_t probe_sat_add(uint64_t a, uint64_t b);
uint64_t probe_hash_name(const char *name);
int probe_counter_update(ProbeCounterState *st, const ProbeSample *samples,
                         int n, double now,
                         int64_t *rate_in, int64_t *rate_out,
                         uint64_t *sess_in, uint64_t *sess_out);
ProbeEnt *probe_counter_find(ProbeCounterState *st, uint64_t id);

#endif /* M4_MONITOR_COUNTER_H */
