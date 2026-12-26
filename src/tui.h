/* Zero-allocation ANSI TUI renderer and event loop declarations. */
#ifndef M4_MONITOR_TUI_H
#define M4_MONITOR_TUI_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "snapshot.h"
#include "strbuf.h"

typedef enum {
    KEY_NOOP = 0,
    KEY_REDRAW = 1,
    KEY_QUIT = 2
} KeyAction;

typedef struct {
    Snapshot snap;
    History history;
    History gpu_history;
    History net_history;
    History power_history;
    uint64_t ticks;
    SampleMode mode;
    int64_t interval_s;
    bool paused;
    bool compact;
    bool force_full;
    int64_t view_w;
    int64_t view_h;
    int64_t last_therm_seq;
    bool diag;
    bool ascii;
    bool color;
    int64_t net_ms;
    int64_t disk_ms;
    int64_t therm_ms;
    int64_t gpu_ms;
    int64_t smart_ms;
    int64_t classify_count;
    int64_t ip_count;
    int64_t wake_count;
    uint64_t skipped;
    int64_t last_refresh_ms;
} TuiState;

const char *bar_filled(int64_t permille, int64_t width, bool ascii, char *buf, size_t cap);
const char *bar_empty(int64_t permille, int64_t width, bool ascii, char *buf, size_t cap);
const char *bar_track(int64_t permille, int64_t width, bool ascii, char *buf, size_t cap);
const char *spark_block(const char *history, size_t hist_len, int64_t width, bool ascii, char *buf, size_t cap);

bool auto_compact_needed(int64_t width, int64_t height, bool diag);
KeyAction handle_key_byte(TuiState *s, int64_t key);
void render_frame(TuiState *s, int64_t width, int64_t height, StrBuf *out);
/* Row-diff between two rendered frames: writes only changed rows with
 * absolute cursor moves into out. Returns bytes written, or 0 when the
 * caller should send the full frame (first frame, shape change, or the
 * diff would not be smaller). Visual result is identical to full redraw. */
size_t frame_diff(const char *prev, size_t prev_len,
                  const char *cur, size_t cur_len, char *out, size_t cap);
int run_tui(SampleMode mode, bool diag, int64_t interval_s, bool compact);

#endif /* M4_MONITOR_TUI_H */
