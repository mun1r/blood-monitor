/* Pure rate & session counter engine for network and disk samplers.
 * Handles counter resets, interface/device add/remove, sleep/pause rebase,
 * and saturating 64-bit session totals without platform dependencies. */
#include "counter.h"
#include <stddef.h>

uint64_t probe_sat_add(uint64_t a, uint64_t b) {
    return UINT64_MAX - a < b ? UINT64_MAX : a + b;
}

uint64_t probe_hash_name(const char *name) {
    uint64_t h = 1469598103934665603ULL;
    for (const unsigned char *p = (const unsigned char *)name; *p; p++) {
        h ^= *p;
        h *= 1099511628211ULL;
    }
    return h != 0 ? h : 1;
}

/* Returns 1 when a rate is available. Session totals always written. */
int probe_counter_update(ProbeCounterState *st, const ProbeSample *samples,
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
            st->fin_in = probe_sat_add(st->fin_in, e->prev_in - e->base_in);
        if (e->prev_out >= e->base_out)
            st->fin_out = probe_sat_add(st->fin_out, e->prev_out - e->base_out);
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
                st->fin_in = probe_sat_add(st->fin_in, e->prev_in - e->base_in);
            if (e->prev_out >= e->base_out)
                st->fin_out = probe_sat_add(st->fin_out, e->prev_out - e->base_out);
            e->base_in = e->prev_in = samples[s].in;
            e->base_out = e->prev_out = samples[s].out;
            continue;
        }
        if (samples[s].in < e->prev_in) {
            reset = 1;
            if (e->prev_in >= e->base_in)
                st->fin_in = probe_sat_add(st->fin_in, e->prev_in - e->base_in);
            e->base_in = samples[s].in;
        } else {
            delta_in = probe_sat_add(delta_in, samples[s].in - e->prev_in);
            e->rate_in = (int64_t)((double)(samples[s].in - e->prev_in) /
                                   (elapsed > 0 ? elapsed : 1.0));
        }
        if (samples[s].out < e->prev_out) {
            reset = 1;
            if (e->prev_out >= e->base_out)
                st->fin_out = probe_sat_add(st->fin_out, e->prev_out - e->base_out);
            e->base_out = samples[s].out;
        } else {
            delta_out = probe_sat_add(delta_out, samples[s].out - e->prev_out);
            e->rate_out = (int64_t)((double)(samples[s].out - e->prev_out) /
                                    (elapsed > 0 ? elapsed : 1.0));
        }
        e->prev_in = samples[s].in;
        e->prev_out = samples[s].out;
    }
    uint64_t si = st->fin_in, so = st->fin_out;
    for (int k = 0; k < st->count; k++) {
        if (st->ents[k].prev_in >= st->ents[k].base_in)
            si = probe_sat_add(si, st->ents[k].prev_in - st->ents[k].base_in);
        if (st->ents[k].prev_out >= st->ents[k].base_out)
            so = probe_sat_add(so, st->ents[k].prev_out - st->ents[k].base_out);
    }
    *sess_in = si;
    *sess_out = so;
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

ProbeEnt *probe_counter_find(ProbeCounterState *st, uint64_t id) {
    for (int k = 0; k < st->count; k++)
        if (st->ents[k].id == id) return &st->ents[k];
    return NULL;
}
