/* Entry point for m4-monitor (pure C11). */
#include "cli.h"
#include "sampler.h"
#include "snapshot.h"
#include "tui.h"
#include <stdbool.h>
#include <stdio.h>
#include <string.h>

int main(int argc, char **argv) {
    SampleMode mode = SAMPLE_FULL;
    bool diag = false;
    bool compact = false;
    bool interval_set = false;
    bool snapshot = false;
    bool json = false;
    int64_t interval_s = 2;

    for (int i = 1; i < argc; i++) {
        const char *arg = argv[i];
        if (strncmp(arg, "--interval=", 11) == 0) {
            const char *raw = arg + 11;
            int64_t parsed = parse_interval_s(raw);
            if (parsed < 0) {
                fprintf(stderr, "m4-monitor: --interval harus integer 1..10 detik (got: %s)\n", raw);
                return 2;
            }
            interval_s = parsed;
            interval_set = true;
            continue;
        }
        switch (arg_action(arg)) {
            case CLI_TUI_FULL:       mode = SAMPLE_FULL; break;
            case CLI_TUI_NO_NET:     mode = SAMPLE_NO_NET; break;
            case CLI_TUI_NO_DISK:    mode = SAMPLE_NO_DISK; break;
            case CLI_TUI_MIN:        mode = SAMPLE_MINIMAL; break;
            case CLI_TUI_NO_THERMAL: mode = SAMPLE_NO_THERMAL; break;
            case CLI_TUI_NO_GPU:     mode = SAMPLE_NO_GPU; break;
            case CLI_DIAG:           diag = true; break;
            case CLI_SNAPSHOT:       snapshot = true; break;
            case CLI_JSON:           json = true; break;
            case CLI_HELP:           fputs(help_text(), stdout); return 0;
            case CLI_VERSION:        fputs(version_text(), stdout); return 0;
            case CLI_COMPACT:        compact = true; break;
            case CLI_INTERVAL:
                if (i + 1 >= argc) {
                    fprintf(stderr, "m4-monitor: --interval memerlukan angka 1..10\n");
                    return 2;
                }
                {
                    const char *raw = argv[++i];
                    int64_t parsed = parse_interval_s(raw);
                    if (parsed < 0) {
                        fprintf(stderr, "m4-monitor: --interval harus integer 1..10 detik (got: %s)\n", raw);
                        return 2;
                    }
                    interval_s = parsed;
                    interval_set = true;
                }
                break;
            case CLI_UNKNOWN:
                fprintf(stderr, "m4-monitor: opsi tidak dikenal: %s\n", arg);
                fputs(help_text(), stderr);
                return 2;
        }
    }

    if (snapshot && json) {
        fprintf(stderr, "m4-monitor: --snapshot dan --json tidak bisa digabung\n");
        return 2;
    }

    if (!snapshot && !json) return run_tui(mode, diag, interval_s, compact);

    if (compact || diag || interval_set) {
        fprintf(stderr, "m4-monitor: --compact, --diag, dan --interval hanya berlaku untuk mode TUI\n");
        return 2;
    }

    /* One-shot rates need a 1 s interval: prime counters, sleep, sample. */
    (void)sample_live(mode, true);
    probe_wait_ms(1000);
    Snapshot snap = sample_live(mode, true);

    static char out_raw[16384];
    StrBuf out;
    sb_init(&out, out_raw, sizeof(out_raw));
    if (json) snapshot_json(&snap, &out);
    else snapshot_text(&snap, &out);
    fwrite(out.data, 1, out.len, stdout);
    return 0;
}
