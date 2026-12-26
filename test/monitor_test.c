/* Comprehensive pure C11 unit tests for formatters, CLI, JSON, and TUI layout.
 * Compiled and executed under -Wall -Wextra -Werror -fsanitize=address,undefined. */
#include "cli.h"
#include "snapshot.h"
#include "tui.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

static bool contains(const char *hay, const char *needle) {
    return hay && needle && strstr(hay, needle) != NULL;
}

static void test_formatters(void) {
    char b[64];
    assert(strcmp(format_bytes(-1, b, sizeof(b)), "--") == 0);
    assert(strcmp(format_bytes(542, b, sizeof(b)), "542 B") == 0);
    assert(strcmp(format_bytes(1536, b, sizeof(b)), "1.5 KiB") == 0);
    assert(strcmp(format_bytes(1099511627776LL, b, sizeof(b)), "1.0 TiB") == 0);
    assert(strcmp(format_rate(542, b, sizeof(b)), "542 B/s") == 0);
    assert(strcmp(format_rate(1536, b, sizeof(b)), "1.5 KiB/s") == 0);
    assert(strcmp(format_rate(10240, b, sizeof(b)), "10.0 KiB/s") == 0);
    assert(strcmp(format_percent_x10(-1, b, sizeof(b)), "--") == 0);
    assert(strcmp(format_percent_x10(123, b, sizeof(b)), "12.3%") == 0);
    assert(strcmp(format_temp_x10(487, false, b, sizeof(b)), "48.7 °C") == 0);
    assert(strcmp(format_temp_x10(487, true, b, sizeof(b)), "48.7 C") == 0);
    assert(strcmp(format_watts_mw(4250, b, sizeof(b)), "4.25 W") == 0);
    assert(strcmp(format_tb_x100(512, b, sizeof(b)), "5.12 TB") == 0);
    assert(strcmp(uptime_str(90061, b, sizeof(b)), "1d 1h 1m") == 0);
    assert(strcmp(format_loadavg(186, 168, 166, b, sizeof(b)), "1.86 1.68 1.66") == 0);
}

static void test_bars_and_sparklines(void) {
    char b[128];
    assert(strcmp(bar_filled(125, 4, false, b, sizeof(b)), "▌") == 0);
    assert(strcmp(bar_empty(125, 4, false, b, sizeof(b)), "───") == 0);
    assert(strcmp(bar_filled(10, 10, false, b, sizeof(b)), "▏") == 0);
    assert(strcmp(bar_empty(10, 10, false, b, sizeof(b)), "─────────") == 0);
    assert(strcmp(bar_track(-1, 4, false, b, sizeof(b)), "┄┄┄┄") == 0);
    assert(strcmp(bar_track(0, 4, false, b, sizeof(b)), "────") == 0);
    assert(strcmp(bar_track(-1, 4, true, b, sizeof(b)), "????") == 0);
    const char *hist = " .:-=+*#@";
    assert(strcmp(spark_block(hist, strlen(hist), 60, false, b, sizeof(b)), " ▁▂▃▄▅▆▇█") == 0);
    assert(strcmp(spark_block(hist, strlen(hist), 4, false, b, sizeof(b)), "▅▆▇█") == 0);
}

static void test_cli_and_keys(void) {
    assert(parse_interval_s("1") == 1);
    assert(parse_interval_s("10") == 10);
    assert(parse_interval_s("0") == -1);
    assert(parse_interval_s("11") == -1);
    assert(parse_interval_s("abc") == -1);

    TuiState s;
    memset(&s, 0, sizeof(s));
    s.interval_s = 2;
    assert(handle_key_byte(&s, 'q') == KEY_QUIT);
    assert(handle_key_byte(&s, 3) == KEY_QUIT);
    assert(handle_key_byte(&s, ' ') == KEY_REDRAW);
    assert(s.paused == true);
    assert(handle_key_byte(&s, 'p') == KEY_REDRAW);
    assert(s.paused == false);
    assert(arg_action("--compact") == CLI_COMPACT);
    assert(arg_action("-c") == CLI_COMPACT);
    assert(arg_action("--tui-no-net") == CLI_TUI_NO_NET);
    assert(arg_action("--unknown-flag") == CLI_UNKNOWN);
    assert(handle_key_byte(&s, 'c') == KEY_REDRAW);
    assert(s.compact == true);
    assert(handle_key_byte(&s, 'C') == KEY_REDRAW);
    assert(s.compact == false);
    assert(handle_key_byte(&s, '-') == KEY_REDRAW);
    assert(s.interval_s == 1);
    assert(handle_key_byte(&s, '-') == KEY_NOOP);
    assert(handle_key_byte(&s, '+') == KEY_REDRAW);
    assert(s.interval_s == 2);
}

static void test_snapshot_json_escapes_and_nulls(void) {
    Snapshot s = snapshot_empty();
    s.cpus = 10;
    s.uptime = 60;
    s.total_memory = 17179869184LL;
    s.load_1m_x100 = 176;
    s.load_5m_x100 = 160;
    s.load_15m_x100 = 146;
    snprintf(s.smart_model, sizeof(s.smart_model), "APPLE \"SSD\"\\M4");

    char buf[8192];
    StrBuf sb;
    sb_init(&sb, buf, sizeof(buf));
    snapshot_json(&s, &sb);
    assert(contains(sb.data, "\"logical_cpus\":10"));
    assert(contains(sb.data, "\"load_average\":[1.76,1.60,1.46]"));
    assert(contains(sb.data, "\"cpu_percent\":null"));
    assert(contains(sb.data, "\"model\":\"APPLE \\\"SSD\\\"\\\\M4\""));
}

static int64_t max_line_cols(const char *frame) {
    int64_t best = 0, cols = 0;
    bool esc = false;
    for (const unsigned char *p = (const unsigned char *)frame; *p; p++) {
        unsigned char c = *p;
        if (esc) {
            if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z')) esc = false;
            continue;
        }
        if (c == '\x1b') { esc = true; continue; }
        if (c == '\n') { if (cols > best) best = cols; cols = 0; continue; }
        if (c == '\r') continue;
        if ((c & 0xC0U) != 0x80U) cols++;
    }
    if (cols > best) best = cols;
    return best;
}

static int64_t count_lines(const char *frame) {
    int64_t nl = 0;
    for (const char *p = frame; *p; p++) if (*p == '\n') nl++;
    return nl + 1;
}

static void test_render_frame_smoke(void) {
    TuiState s;
    memset(&s, 0, sizeof(s));
    s.snap = snapshot_empty();
    s.snap.cpus = 10;
    s.snap.uptime = 90061;
    s.snap.load_1m_x100 = 186;
    s.snap.load_5m_x100 = 168;
    s.snap.load_15m_x100 = 166;
    s.snap.cpu_x10 = 115;
    s.snap.p_cores = 4;
    s.snap.e_cores = 6;
    s.snap.cpu_p_x10 = 4;
    s.snap.cpu_e_x10 = 190;
    s.snap.gpu_x10 = 140;
    s.snap.gpu_renderer_x10 = 130;
    s.snap.gpu_tiler_x10 = 140;
    s.snap.gpu_mem_in_use = 277243494;
    s.interval_s = 2;
    s.color = true;
    s.ascii = false;

    static char fbuf[32768];
    StrBuf sb;
    sb_init(&sb, fbuf, sizeof(fbuf));
    render_frame(&s, 120, 30, &sb);
    assert(contains(sb.data, "M4 Monitor"));
    assert(contains(sb.data, "load 1.86 1.68 1.66"));
    assert(contains(sb.data, "Total "));
    assert(contains(sb.data, "I/O  read "));
    assert(contains(sb.data, "Storage "));
    assert(contains(sb.data, "Life "));
    assert(!contains(sb.data, "wear "));
    assert(contains(sb.data, "P-Core  "));
    assert(contains(sb.data, "SoC Die "));
    assert(contains(sb.data, "scale 0–100 °C"));
    assert(contains(sb.data, "bars: share of SoC"));
    assert(contains(sb.data, "6m "));
    assert(contains(sb.data, "compact"));
    assert(contains(sb.data, "refresh 2s · therm/power 6s"));
    assert(count_lines(sb.data) <= 30);

    s.diag = true;
    sb_init(&sb, fbuf, sizeof(fbuf));
    render_frame(&s, 120, 31, &sb);
    assert(count_lines(sb.data) <= 31);
    s.diag = false;

    s.compact = true;
    sb_init(&sb, fbuf, sizeof(fbuf));
    render_frame(&s, 80, 14, &sb);
    assert(contains(sb.data, "M4 Monitor"));
    assert(contains(sb.data, "CPU   "));
    assert(contains(sb.data, "GPU   "));
    assert(contains(sb.data, "· mem "));
    assert(contains(sb.data, "Memory"));
    assert(contains(sb.data, "Network"));
    assert(contains(sb.data, "Disk"));
    assert(contains(sb.data, "Thermal"));
    assert(contains(sb.data, "· GPU "));
    assert(contains(sb.data, "Power "));
    assert(contains(sb.data, "SMART "));
    assert(contains(sb.data, "· Life "));
    assert(contains(sb.data, "written"));
    assert(!contains(sb.data, "wear "));
    assert(!contains(sb.data, "°C"));
    assert(contains(sb.data, "full"));
}

static void test_layout_fit_and_toggle(void) {
    TuiState s;
    memset(&s, 0, sizeof(s));
    s.snap = snapshot_empty();
    s.snap.cpus = 10;
    s.snap.cpu_x10 = 500;
    s.snap.mem_used = 8589934592LL;
    s.snap.total_memory = 17179869184LL;
    s.snap.root_used = 107374182400LL;
    s.snap.root_total = 245107195904LL;
    s.interval_s = 2;
    s.color = false;
    s.ascii = true;

    assert(auto_compact_needed(80, 24, false) == true);
    assert(auto_compact_needed(80, 30, false) == false);
    assert(auto_compact_needed(120, 24, false) == false);

    static char fbuf[32768];
    StrBuf sb;
    sb_init(&sb, fbuf, sizeof(fbuf));
    render_frame(&s, 80, 24, &sb);
    assert(count_lines(sb.data) <= 24);
    assert(contains(sb.data, "Thermal"));
    assert(!contains(sb.data, "█"));
    assert(contains(sb.data, "?"));

    assert(handle_key_byte(&s, 'c') == KEY_REDRAW);
    assert(s.force_full == true && s.compact == false);
    sb_init(&sb, fbuf, sizeof(fbuf));
    render_frame(&s, 80, 24, &sb);
    assert(contains(sb.data, "Memory"));
    assert(handle_key_byte(&s, 'c') == KEY_REDRAW);
    assert(s.force_full == false && s.compact == false);
    assert(handle_key_byte(&s, 'c') == KEY_REDRAW);
    assert(s.force_full == true);
    assert(handle_key_byte(&s, 'c') == KEY_REDRAW);
    assert(s.force_full == false && s.compact == false);
    sb_init(&sb, fbuf, sizeof(fbuf));
    render_frame(&s, 120, 31, &sb);
    assert(contains(sb.data, "compact"));

    s.paused = true;
    s.snap.uptime = 12 * 86400 + 10 * 3600 + 30 * 60;
    s.snap.load_1m_x100 = 154;
    s.snap.load_5m_x100 = 159;
    s.snap.load_15m_x100 = 164;
    sb_init(&sb, fbuf, sizeof(fbuf));
    render_frame(&s, 100, 30, &sb);
    assert(max_line_cols(sb.data) <= 100);
    s.paused = false;

    sb_init(&sb, fbuf, sizeof(fbuf));
    render_frame(&s, 64, 14, &sb);
    assert(max_line_cols(sb.data) <= 64);
    assert(contains(sb.data, "refresh 2s"));

    s.compact = false;
    sb_init(&sb, fbuf, sizeof(fbuf));
    render_frame(&s, 36, 12, &sb);
    assert(max_line_cols(sb.data) <= 36);
    sb_init(&sb, fbuf, sizeof(fbuf));
    render_frame(&s, 48, 14, &sb);
    assert(max_line_cols(sb.data) <= 48);
    sb_init(&sb, fbuf, sizeof(fbuf));
    render_frame(&s, 50, 20, &sb);
    assert(max_line_cols(sb.data) <= 50);
}

static void test_json_nulls_and_version(void) {
    Snapshot s = snapshot_empty();
    char buf[8192];
    StrBuf sb;
    sb_init(&sb, buf, sizeof(buf));
    snapshot_json(&s, &sb);
    assert(contains(sb.data, "\"logical_cpus\":null"));
    assert(contains(sb.data, "\"uptime_seconds\":null"));
    assert(contains(sb.data, "\"memory_total_bytes\":null"));
    assert(strcmp(version_text(), "m4-monitor 1.0.0 (C11)\n") == 0);
}

static void test_frame_diff_and_height_fit(void) {
    TuiState s;
    memset(&s, 0, sizeof(s));
    s.snap = snapshot_empty();
    s.snap.cpus = 10;
    s.snap.uptime = 90061;
    s.snap.cpu_x10 = 423;
    s.interval_s = 2;
    s.color = true;

    static char f1[32768], f2[32768], dbuf[32768];
    StrBuf sb;
    /* Full layout must never exceed the terminal height (detailed
     * thresholds included), wide and one-column, diag on and off. */
    for (int diag = 0; diag <= 1; diag++) {
        s.diag = diag != 0;
        for (int64_t h = 24; h <= 40; h++) {
            sb_init(&sb, f1, sizeof(f1));
            render_frame(&s, 120, h, &sb);
            assert(count_lines(sb.data) <= h);
        }
        for (int64_t h = 30; h <= 55; h++) {
            sb_init(&sb, f1, sizeof(f1));
            render_frame(&s, 80, h, &sb);
            assert(count_lines(sb.data) <= h);
        }
    }
    s.diag = false;

    sb_init(&sb, f1, sizeof(f1));
    render_frame(&s, 120, 31, &sb);
    size_t len1 = sb.len;
    /* Right panel borders must reset SGR and re-emit INK_BORDER (no style bleed). */
    assert(contains(f1, "\x1b[0m\x1b[38;2;92;102;138m │"));
    /* Identical frame diffs to just the sync wrapper. */
    size_t dlen = frame_diff(f1, len1, f1, len1, dbuf, sizeof(dbuf));
    assert(dlen > 0 && dlen < 32);
    /* One changed value: diff smaller than full frame, carries new row. */
    s.snap.cpu_x10 = 987;
    sb_init(&sb, f2, sizeof(f2));
    render_frame(&s, 120, 31, &sb);
    dlen = frame_diff(f1, len1, f2, sb.len, dbuf, sizeof(dbuf));
    assert(dlen > 0 && dlen < sb.len);
    dbuf[dlen] = '\0';
    assert(contains(dbuf, "98.7%"));
    /* No previous frame: caller must send full. */
    assert(frame_diff(NULL, 0, f2, sb.len, dbuf, sizeof(dbuf)) == 0);
}

int main(void) {
    test_formatters();
    test_bars_and_sparklines();
    test_cli_and_keys();
    test_snapshot_json_escapes_and_nulls();
    test_render_frame_smoke();
    test_layout_fit_and_toggle();
    test_json_nulls_and_version();
    test_frame_diff_and_height_fit();
    printf("monitor_test: 8 passed, 0 failed\n");
    return 0;
}
