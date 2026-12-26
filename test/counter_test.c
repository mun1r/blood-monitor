/* Standalone unit tests for the pure C counter engine (src/probe/counter.c). */
#include "counter.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

static void test_sat_add_and_hash(void) {
    assert(probe_sat_add(10, 20) == 30);
    assert(probe_sat_add(UINT64_MAX - 5, 10) == UINT64_MAX);
    assert(probe_sat_add(UINT64_MAX, 1) == UINT64_MAX);
    assert(probe_hash_name("en0") != 0);
    assert(probe_hash_name("en0") != probe_hash_name("en1"));
}

static void test_baseline_and_normal_rate(void) {
    ProbeCounterState st;
    memset(&st, 0, sizeof(st));
    int64_t rin = 0, rout = 0;
    uint64_t sin = 0, sout = 0;

    ProbeSample s1[] = { { 1, 1000, 500 } };
    assert(probe_counter_update(&st, s1, 1, 10.0, &rin, &rout, &sin, &sout) == 0);
    assert(rin == -1 && rout == -1);
    assert(sin == 0 && sout == 0);

    ProbeSample s2[] = { { 1, 3000, 1500 } };
    assert(probe_counter_update(&st, s2, 1, 12.0, &rin, &rout, &sin, &sout) == 1);
    assert(rin == 1000 && rout == 500);
    assert(sin == 2000 && sout == 1000);
    ProbeEnt *e = probe_counter_find(&st, 1);
    assert(e && e->rate_in == 1000 && e->rate_out == 500);
}

static void test_counter_reset_preserves_session(void) {
    ProbeCounterState st;
    memset(&st, 0, sizeof(st));
    int64_t rin = 0, rout = 0;
    uint64_t sin = 0, sout = 0;

    ProbeSample s1[] = { { 1, 1000, 200 } };
    ProbeSample s2[] = { { 1, 5000, 600 } };
    ProbeSample s3[] = { { 1, 100, 700 } }; /* in counter reset */
    ProbeSample s4[] = { { 1, 500, 900 } };

    probe_counter_update(&st, s1, 1, 10.0, &rin, &rout, &sin, &sout);
    probe_counter_update(&st, s2, 1, 12.0, &rin, &rout, &sin, &sout);
    assert(sin == 4000 && sout == 400);

    /* Reset suppresses rate spike and finalizes prior 4000 bytes. */
    assert(probe_counter_update(&st, s3, 1, 14.0, &rin, &rout, &sin, &sout) == 0);
    assert(rin == -1 && rout == -1);
    assert(sin == 4000 && sout == 500);

    /* Next tick resumes cleanly from new base. */
    assert(probe_counter_update(&st, s4, 1, 16.0, &rin, &rout, &sin, &sout) == 1);
    assert(rin == 200 && rout == 100);
    assert(sin == 4400 && sout == 700);
}

static void test_pause_gap_and_wake_rebase(void) {
    ProbeCounterState st;
    memset(&st, 0, sizeof(st));
    int64_t rin = 0, rout = 0;
    uint64_t sin = 0, sout = 0;

    ProbeSample s1[] = { { 1, 1000, 1000 } };
    ProbeSample s2[] = { { 1, 2000, 1500 } };
    ProbeSample s3[] = { { 1, 9000, 8500 } }; /* transferred while paused */
    ProbeSample s4[] = { { 1, 9400, 8700 } };

    probe_counter_update(&st, s1, 1, 10.0, &rin, &rout, &sin, &sout);
    probe_counter_update(&st, s2, 1, 12.0, &rin, &rout, &sin, &sout);
    assert(sin == 1000 && sout == 500);

    /* Gap > 15s: exclude pause bytes from session totals and suppress rate. */
    assert(probe_counter_update(&st, s3, 1, 40.0, &rin, &rout, &sin, &sout) == 0);
    assert(rin == -1 && rout == -1);
    assert(sin == 1000 && sout == 500);

    /* Post-pause tick counts only bytes transferred after resume. */
    assert(probe_counter_update(&st, s4, 1, 42.0, &rin, &rout, &sin, &sout) == 1);
    assert(rin == 200 && rout == 100);
    assert(sin == 1400 && sout == 700);

    /* Explicit wake rebase (like handle_wake) excludes sleep bytes even if elapsed <= 15s. */
    st.has_baseline = 0;
    st.rebase_next = 1;
    ProbeSample s5[] = { { 1, 20000, 15000 } };
    assert(probe_counter_update(&st, s5, 1, 45.0, &rin, &rout, &sin, &sout) == 0);
    assert(rin == -1 && rout == -1);
    assert(sin == 1400 && sout == 700);
    assert(st.rebase_next == 0);

    ProbeSample s6[] = { { 1, 20600, 15300 } };
    assert(probe_counter_update(&st, s6, 1, 47.0, &rin, &rout, &sin, &sout) == 1);
    assert(rin == 300 && rout == 150);
    assert(sin == 2000 && sout == 1000);
}

static void test_iface_add_and_remove(void) {
    ProbeCounterState st;
    memset(&st, 0, sizeof(st));
    int64_t rin = 0, rout = 0;
    uint64_t sin = 0, sout = 0;

    ProbeSample s1[] = { { 1, 100, 100 }, { 2, 500, 500 } };
    ProbeSample s2[] = { { 1, 300, 200 }, { 2, 900, 600 } };
    ProbeSample s3[] = { { 1, 500, 300 } }; /* iface 2 removed */
    ProbeSample s4[] = { { 1, 700, 400 }, { 3, 99999, 88888 } }; /* iface 3 added */

    probe_counter_update(&st, s1, 2, 10.0, &rin, &rout, &sin, &sout);
    assert(probe_counter_update(&st, s2, 2, 12.0, &rin, &rout, &sin, &sout) == 1);
    assert(sin == 600 && sout == 200);

    /* Removing iface 2 finalizes its 400/100 session bytes and suppresses rate. */
    assert(probe_counter_update(&st, s3, 1, 14.0, &rin, &rout, &sin, &sout) == 0);
    assert(sin == 800 && sout == 300);

    /* Adding iface 3 does not inject its historical 99999/88888 bytes. */
    assert(probe_counter_update(&st, s4, 2, 16.0, &rin, &rout, &sin, &sout) == 0);
    assert(sin == 1000 && sout == 400);
}

int main(void) {
    test_sat_add_and_hash();
    test_baseline_and_normal_rate();
    test_counter_reset_preserves_session();
    test_pause_gap_and_wake_rebase();
    test_iface_add_and_remove();
    printf("counter_test: 5 passed, 0 failed\n");
    return 0;
}
