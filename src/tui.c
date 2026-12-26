/* Zero-allocation ANSI TUI renderer and interactive loop in C11.
 * Uses fixed-capacity buffers exclusively: 0 malloc/free calls per frame. */
#include "tui.h"
#include "sampler.h"
#include "term.h"
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Tokyo Night palette (high-legibility secondary text) */
enum {
    INK_BORDER = 0x5c668aU,
    INK_TRACK  = 0x4c536eU,
    INK_KEY    = 0xd5dcf5U,
    INK_TEXT   = 0xd5dcf5U,
    INK_MUTED  = 0x9aa5ceU,
    INK_LIVE   = 0x9ece6aU,
    INK_CPU    = 0x7aa2f7U,
    INK_ECORE  = 0x7dcfffU,
    INK_MEM    = 0xbb9af7U,
    INK_NET    = 0x9ece6aU,
    INK_NET_UP = 0x73dacaU,
    INK_DISK   = 0x2ac3deU,
    INK_THERM  = 0xff9e64U,
    INK_POWER  = 0xd4a017U,
    INK_GPU    = 0xf48fb1U,
    INK_AMBER  = 0xe0af68U,
    INK_RED    = 0xf7768eU
};

/* Precomputed truecolor escapes for the fixed palette: line_span runs
 * dozens of times per frame, so no vsnprintf on the hot path. */
static const char *ink_escape(uint32_t hex, bool bold) {
    switch (hex) {
        case INK_BORDER: return bold ? "\x1b[1;38;2;92;102;138m" : "\x1b[38;2;92;102;138m";
        case INK_TRACK: return bold ? "\x1b[1;38;2;76;83;110m" : "\x1b[38;2;76;83;110m";
        case INK_KEY: return bold ? "\x1b[1;38;2;213;220;245m" : "\x1b[38;2;213;220;245m";
        case INK_MUTED: return bold ? "\x1b[1;38;2;154;165;206m" : "\x1b[38;2;154;165;206m";
        case INK_LIVE: return bold ? "\x1b[1;38;2;158;206;106m" : "\x1b[38;2;158;206;106m";
        case INK_CPU: return bold ? "\x1b[1;38;2;122;162;247m" : "\x1b[38;2;122;162;247m";
        case INK_ECORE: return bold ? "\x1b[1;38;2;125;207;255m" : "\x1b[38;2;125;207;255m";
        case INK_MEM: return bold ? "\x1b[1;38;2;187;154;247m" : "\x1b[38;2;187;154;247m";
        case INK_NET_UP: return bold ? "\x1b[1;38;2;115;218;202m" : "\x1b[38;2;115;218;202m";
        case INK_DISK: return bold ? "\x1b[1;38;2;42;195;222m" : "\x1b[38;2;42;195;222m";
        case INK_THERM: return bold ? "\x1b[1;38;2;255;158;100m" : "\x1b[38;2;255;158;100m";
        case INK_POWER: return bold ? "\x1b[1;38;2;212;160;23m" : "\x1b[38;2;212;160;23m";
        case INK_GPU: return bold ? "\x1b[1;38;2;244;143;177m" : "\x1b[38;2;244;143;177m";
        case INK_AMBER: return bold ? "\x1b[1;38;2;224;175;104m" : "\x1b[38;2;224;175;104m";
        case INK_RED: return bold ? "\x1b[1;38;2;247;118;142m" : "\x1b[38;2;247;118;142m";
        default: return NULL;
    }
}

static int64_t utf8_cols_n(const char *s, size_t len) {
    int64_t n = 0;
    for (size_t i = 0; i < len; i++) {
        if (((unsigned char)s[i] & 0xC0U) != 0x80U) n++;
    }
    return n;
}

static int64_t utf8_cols(const char *s) {
    int64_t n = 0;
    for (const unsigned char *p = (const unsigned char *)s; *p; p++) {
        if ((*p & 0xC0U) != 0x80U) n++;
    }
    return n;
}

static size_t utf8_take_cols_len(const char *s, size_t len, int64_t max_cols) {
    if (max_cols <= 0) return 0;
    int64_t cols = 0;
    size_t i = 0;
    while (i < len) {
        if (((unsigned char)s[i] & 0xC0U) != 0x80U) {
            if (cols >= max_cols) break;
            cols++;
        }
        i++;
    }
    return i;
}

static int64_t permille_of(int64_t part, int64_t total) {
    if (part < 0 || total <= 0) return -1;
    /* int64 fast path; __int128 only for huge byte counts (software
     * division on arm64). Identical result either way. */
    int64_t p = part <= INT64_MAX / 1000
                    ? part * 1000 / total
                    : (int64_t)((__int128)part * 1000 / total);
    return p > 1000 ? 1000 : p;
}

static uint32_t storage_hex(int64_t permille) {
    if (permille >= 900) return INK_RED;
    if (permille >= 750) return INK_AMBER;
    return INK_DISK;
}

static uint32_t temp_hex(int64_t x10) {
    if (x10 >= 850) return INK_RED;
    if (x10 >= 700) return INK_AMBER;
    return INK_THERM;
}

static const char *pad_left(const char *text, int64_t width, char *buf, size_t cap) {
    int64_t n = utf8_cols(text);
    StrBuf sb;
    sb_init(&sb, buf, cap);
    if (n < width) sb_repeat_c(&sb, ' ', (size_t)(width - n));
    sb_puts(&sb, text);
    return buf;
}

static const char *pad_right(const char *text, int64_t width, char *buf, size_t cap) {
    int64_t n = utf8_cols(text);
    StrBuf sb;
    sb_init(&sb, buf, cap);
    sb_puts(&sb, text);
    if (n < width) sb_repeat_c(&sb, ' ', (size_t)(width - n));
    return buf;
}

static const char *eighth_block(int64_t rem) {
    switch (rem) {
        case 1: return "▏";
        case 2: return "▎";
        case 3: return "▍";
        case 4: return "▌";
        case 5: return "▋";
        case 6: return "▊";
        case 7: return "▉";
        default: return "";
    }
}

const char *bar_filled(int64_t permille, int64_t width, bool ascii, char *buf, size_t cap) {
    int64_t w = width < 1 ? 1 : width;
    StrBuf sb;
    sb_init(&sb, buf, cap);
    if (permille <= 0) return buf;
    if (ascii) {
        int64_t filled = permille > 1000 ? w : (permille * w + 500) / 1000;
        sb_repeat_c(&sb, '#', (size_t)filled);
        return buf;
    }
    int64_t total_units = w * 8;
    int64_t raw = permille >= 1000 ? total_units : (permille * total_units + 500) / 1000;
    int64_t units = raw == 0 ? 1 : raw;
    int64_t full = units / 8;
    int64_t rem = units % 8;
    sb_repeat_s(&sb, "█", (size_t)full);
    if (rem > 0) sb_puts(&sb, eighth_block(rem));
    return buf;
}

const char *bar_empty(int64_t permille, int64_t width, bool ascii, char *buf, size_t cap) {
    int64_t w = width < 1 ? 1 : width;
    int64_t used = 0;
    if (permille > 0) {
        if (ascii) {
            used = permille > 1000 ? w : (permille * w + 500) / 1000;
        } else {
            int64_t total_units = w * 8;
            int64_t raw = permille >= 1000 ? total_units : (permille * total_units + 500) / 1000;
            int64_t units = raw == 0 ? 1 : raw;
            int64_t full = units / 8;
            used = (units % 8 > 0) ? full + 1 : full;
        }
    }
    int64_t rem = w > used ? w - used : 0;
    StrBuf sb;
    sb_init(&sb, buf, cap);
    sb_repeat_s(&sb, ascii ? "-" : "─", (size_t)rem);
    return buf;
}

const char *bar_track(int64_t permille, int64_t width, bool ascii, char *buf, size_t cap) {
    if (permille >= 0) return bar_empty(permille, width, ascii, buf, cap);
    int64_t w = width < 1 ? 1 : width;
    StrBuf sb;
    sb_init(&sb, buf, cap);
    sb_repeat_s(&sb, ascii ? "?" : "┄", (size_t)w);
    return buf;
}

const char *spark_block(const char *history, size_t hist_len, int64_t width, bool ascii, char *buf, size_t cap) {
    int64_t w = width < 1 ? 1 : width;
    int64_t n = (int64_t)hist_len;
    int64_t start = n > w ? n - w : 0;
    StrBuf sb;
    sb_init(&sb, buf, cap);
    for (int64_t i = start; i < n; i++) {
        char c = history[i];
        if (ascii) { sb_putc(&sb, c); continue; }
        switch (c) {
            case '.': sb_putn(&sb, "▁", 3); break;
            case ':': sb_putn(&sb, "▂", 3); break;
            case '-': sb_putn(&sb, "▃", 3); break;
            case '=': sb_putn(&sb, "▄", 3); break;
            case '+': sb_putn(&sb, "▅", 3); break;
            case '*': sb_putn(&sb, "▆", 3); break;
            case '#': sb_putn(&sb, "▇", 3); break;
            case '@': sb_putn(&sb, "█", 3); break;
            default:  sb_putc(&sb, ' '); break;
        }
    }
    return buf;
}

/* ---- Styled line builder with exact column width tracking & optional clamping ---- */
#define LINE_BUF_CAP 1024
#define PANEL_MAX_ROWS 16
#define COL_MAX_ROWS 64

typedef struct {
    char raw[LINE_BUF_CAP];
    size_t len;
    int64_t cols;
    int64_t max_cols;
    /* Active SGR style for coalescing: 0 plain, 1 color, 2 bold, 3 dim.
     * Frame assembly resets at every row end, so a line may end styled. */
    int style_kind;
    uint32_t style_hex;
    bool style_bold;
} Line;

static void line_init(Line *l, int64_t max_cols) {
    l->raw[0] = '\0';
    l->len = 0;
    l->cols = 0;
    l->max_cols = max_cols;
    l->style_kind = 0;
    l->style_hex = 0;
    l->style_bold = false;
}

static void line_append_spaces(Line *l, int64_t count) {
    if (count <= 0) return;
    StrBuf sb = { l->raw, l->len, LINE_BUF_CAP };
    sb_repeat_c(&sb, ' ', (size_t)count);
    l->len = sb.len;
    l->cols += count;
}

static void line_span(Line *l, bool color, uint32_t hex, bool bold, bool dim, const char *text) {
    if (!text || text[0] == '\0') return;
    size_t slen = strlen(text);
    int64_t span_cols = utf8_cols_n(text, slen);
    if (l->max_cols > 0) {
        int64_t rem = l->max_cols - l->cols;
        if (rem <= 0) return;
        if (span_cols > rem) {
            /* Never cut a number in half: drop a digit-bearing span whole when narrow. */
            bool has_digit = false;
            for (size_t i = 0; i < slen; i++) {
                if (text[i] >= '0' && text[i] <= '9') { has_digit = true; break; }
            }
            if (has_digit && l->cols > 0) return;
            slen = utf8_take_cols_len(text, slen, rem);
            span_cols = utf8_cols_n(text, slen);
        }
        if (slen == 0) return;
    }
    StrBuf sb = { l->raw, l->len, LINE_BUF_CAP };
    /* Style coalescing: emit SGR only on change. A reset is needed only
     * when bold/dim/color must turn off, since setting a new fg color
     * overrides the old one but does not clear bold or dim. */
    if (color) {
        if (l->style_kind != 1 || l->style_hex != hex ||
            l->style_bold != bold) {
            if (l->style_kind == 3 || (l->style_bold && !bold))
                sb_puts(&sb, "\x1b[0m");
            const char *esc = ink_escape(hex, bold);
            if (esc) sb_puts(&sb, esc);
            else {
                unsigned r = (hex >> 16) & 0xFFU;
                unsigned g = (hex >> 8) & 0xFFU;
                unsigned b = hex & 0xFFU;
                if (bold) sb_printf(&sb, "\x1b[1;38;2;%u;%u;%um", r, g, b);
                else      sb_printf(&sb, "\x1b[38;2;%u;%u;%um", r, g, b);
            }
            l->style_kind = 1;
            l->style_hex = hex;
            l->style_bold = bold;
        }
    } else if (bold) {
        if (l->style_kind != 2) {
            if (l->style_kind != 0) sb_puts(&sb, "\x1b[0m");
            sb_puts(&sb, "\x1b[1m");
            l->style_kind = 2;
            l->style_bold = true;
        }
    } else if (dim) {
        if (l->style_kind != 3) {
            if (l->style_kind != 0) sb_puts(&sb, "\x1b[0m");
            sb_puts(&sb, "\x1b[2m");
            l->style_kind = 3;
            l->style_bold = false;
        }
    } else if (l->style_kind != 0) {
        sb_puts(&sb, "\x1b[0m");
        l->style_kind = 0;
        l->style_bold = false;
    }
    sb_putn(&sb, text, slen);
    l->len = sb.len;
    l->cols += span_cols;
}

static inline void line_dim(Line *l, const TuiState *s, const char *t) { line_span(l, s->color, INK_MUTED, false, true, t); }
static inline void line_val(Line *l, const TuiState *s, const char *t) { line_span(l, s->color, INK_TEXT, false, false, t); }
static inline void line_pri(Line *l, const TuiState *s, const char *t) { line_span(l, s->color, INK_TEXT, true, false, t); }
static inline void line_trk(Line *l, const TuiState *s, const char *t) { line_span(l, s->color, INK_TRACK, false, true, t); }
static inline void line_acc(Line *l, const TuiState *s, uint32_t hex, bool bold, const char *t) { line_span(l, s->color, hex, bold, false, t); }

static void line_bar(Line *l, const TuiState *s, int64_t permille, uint32_t hex, int64_t bar_w) {
    char buf[256];
    if (permille >= 0) line_acc(l, s, hex, false, bar_filled(permille, bar_w, s->ascii, buf, sizeof(buf)));
    line_trk(l, s, bar_track(permille, bar_w, s->ascii, buf, sizeof(buf)));
}

typedef struct {
    const char *title;
    char note[64];
    uint32_t title_hex;
    Line rows[PANEL_MAX_ROWS];
    size_t count;
} Panel;

static void panel_init(Panel *p, const char *title, const char *note, uint32_t hex) {
    p->title = title ? title : "";
    if (note && note[0]) snprintf(p->note, sizeof(p->note), "%s", note);
    else p->note[0] = '\0';
    p->title_hex = hex;
    p->count = 0;
}

static Line *panel_add_line(Panel *p, int64_t max_cols) {
    if (p->count >= PANEL_MAX_ROWS) return NULL;
    Line *l = &p->rows[p->count++];
    line_init(l, max_cols);
    return l;
}

static void panel_add_bar_line(Panel *p, const TuiState *s, const char *label,
                               int64_t permille, uint32_t hex, const char *value, int64_t bar_w) {
    Line *l = panel_add_line(p, 0);
    if (!l) return;
    if (label && label[0]) line_dim(l, s, label);
    line_bar(l, s, permille, hex, bar_w);
    char vbuf[128];
    snprintf(vbuf, sizeof(vbuf), " %s", value);
    line_pri(l, s, vbuf);
}

static void panel_add_spark_line(Panel *p, const TuiState *s, const History *h,
                                 uint32_t hex, int64_t inner_w, int64_t sample_s, const char *tag) {
    char label[32];
    snprintf(label, sizeof(label), "%" PRId64 "m%s ", sample_s, tag);
    int64_t avail = inner_w - utf8_cols(label) - 1;
    int64_t spark_w = avail > 4 ? avail : 4;
    char spark[256];
    spark_block(h->buf, h->len, spark_w, s->ascii, spark, sizeof(spark));
    int64_t have = (int64_t)h->len;
    int64_t missing = have < spark_w ? spark_w - have : 0;
    char base_buf[256];
    StrBuf bsb;
    sb_init(&bsb, base_buf, sizeof(base_buf));
    sb_repeat_s(&bsb, s->ascii ? "." : "·", (size_t)missing);

    Line *l = panel_add_line(p, inner_w);
    if (!l) return;
    line_dim(l, s, label);
    if (missing > 0) line_trk(l, s, base_buf);
    line_acc(l, s, hex, false, spark);
}

static const char *core_pct_short(int64_t x10, char *buf, size_t cap) {
    if (x10 < 0) { snprintf(buf, cap, "  --"); return buf; }
    int64_t pct = (x10 + 5) / 10;
    char tmp[32];
    snprintf(tmp, sizeof(tmp), "%" PRId64 "%%", pct);
    return pad_left(tmp, 4, buf, cap);
}

static uint32_t core_hex(uint8_t k) { return k == CORE_E ? INK_ECORE : INK_CPU; }

/* ---- Full-mode panel builders ---- */
static void build_cpu(Panel *p, const TuiState *s, bool detailed, bool tall, int64_t inner_w) {
    panel_init(p, "CPU", "", INK_CPU);
    char b1[32], b2[32], b3[32], b4[32], b5[32], b6[32], suffix[128];
    pad_left(format_percent_x10(s->snap.cpu_x10, b1, sizeof(b1)), 5, b2, sizeof(b2));
    if (s->snap.p_cores > 0 || s->snap.e_cores > 0) {
        pad_left(format_percent_x10(s->snap.cpu_p_x10, b3, sizeof(b3)), 5, b4, sizeof(b4));
        pad_left(format_percent_x10(s->snap.cpu_e_x10, b5, sizeof(b5)), 5, b6, sizeof(b6));
        snprintf(suffix, sizeof(suffix), "%s  P:%s E:%s", b2, b4, b6);
    } else {
        snprintf(suffix, sizeof(suffix), "%s  (%" PRId64 " CPUs)", b2, s->snap.cpus);
    }
    int64_t bar_w = inner_w > 28 ? inner_w - 28 : 8;
    panel_add_bar_line(p, s, "", s->snap.cpu_x10, INK_CPU, suffix, bar_w);

    size_t n = s->snap.core_count;
    if (detailed && n > 0) {
        if (tall) {
            size_t half = (n + 1) / 2;
            int64_t mw = inner_w > 24 ? (inner_w - 20) / 2 : 4;
            int64_t cw = mw < 3 ? 3 : (mw > 12 ? 12 : mw);
            for (size_t r = 0; r < half; r++) {
                Line *l = panel_add_line(p, 0);
                if (!l) break;
                uint32_t lh = core_hex(s->snap.core_kinds[r]);
                char lt[32], sp[32], ps[32];
                if (s->snap.core_slots[r] < 10)
                    snprintf(lt, sizeof(lt), "%s%" PRId64 "  ", core_kind_tag(s->snap.core_kinds[r]), s->snap.core_slots[r]);
                else
                    snprintf(lt, sizeof(lt), "%s%" PRId64 " ", core_kind_tag(s->snap.core_kinds[r]), s->snap.core_slots[r]);
                line_acc(l, s, lh, true, lt);
                line_bar(l, s, s->snap.core_pcts[r], lh, cw);
                snprintf(sp, sizeof(sp), " %s", core_pct_short(s->snap.core_pcts[r], ps, sizeof(ps)));
                line_acc(l, s, lh, false, sp);
                size_t ri = r + half;
                if (ri < n) {
                    uint32_t rh = core_hex(s->snap.core_kinds[ri]);
                    char rt[32];
                    if (s->snap.core_slots[ri] < 10)
                        snprintf(rt, sizeof(rt), "  %s%" PRId64 "  ", core_kind_tag(s->snap.core_kinds[ri]), s->snap.core_slots[ri]);
                    else
                        snprintf(rt, sizeof(rt), "  %s%" PRId64 " ", core_kind_tag(s->snap.core_kinds[ri]), s->snap.core_slots[ri]);
                    line_acc(l, s, rh, true, rt);
                    line_bar(l, s, s->snap.core_pcts[ri], rh, cw);
                    snprintf(sp, sizeof(sp), " %s", core_pct_short(s->snap.core_pcts[ri], ps, sizeof(ps)));
                    line_acc(l, s, rh, false, sp);
                }
            }
        } else {
            size_t split = (n + 1) / 2;
            for (int row = 0; row < 2; row++) {
                size_t a = row == 0 ? 0 : split;
                size_t b = row == 0 ? split : n;
                if (a >= b) continue;
                Line *l = panel_add_line(p, 0);
                if (!l) break;
                for (size_t i = a; i < b; i++) {
                    if (i > a) line_dim(l, s, " ");
                    uint32_t h = core_hex(s->snap.core_kinds[i]);
                    char tag[32], ps[32];
                    snprintf(tag, sizeof(tag), "%s%" PRId64, core_kind_tag(s->snap.core_kinds[i]), s->snap.core_slots[i]);
                    line_acc(l, s, h, true, tag);
                    line_dim(l, s, ":");
                    core_pct_short(s->snap.core_pcts[i], ps, sizeof(ps));
                    if (s->snap.core_pcts[i] >= 750) line_acc(l, s, h, true, ps);
                    else line_val(l, s, ps);
                }
            }
        }
    }
    if (detailed) panel_add_spark_line(p, s, &s->history, INK_CPU, inner_w, s->interval_s, "");
}

static void build_gpu(Panel *p, const TuiState *s, bool detailed, int64_t inner_w) {
    char note[48] = "";
    if (s->snap.gpu_mem_in_use >= 0) {
        char mb[32];
        snprintf(note, sizeof(note), "mem %s", format_bytes(s->snap.gpu_mem_in_use, mb, sizeof(mb)));
    }
    panel_init(p, "GPU", note, INK_GPU);
    char b1[32], b2[32], b3[32], b4[32], b5[32], b6[32], suffix[128];
    pad_left(format_percent_x10(s->snap.gpu_x10, b1, sizeof(b1)), 5, b2, sizeof(b2));
    bool has_rt = s->snap.gpu_renderer_x10 >= 0 || s->snap.gpu_tiler_x10 >= 0;
    if (has_rt) {
        pad_left(format_percent_x10(s->snap.gpu_renderer_x10, b3, sizeof(b3)), 5, b4, sizeof(b4));
        pad_left(format_percent_x10(s->snap.gpu_tiler_x10, b5, sizeof(b5)), 5, b6, sizeof(b6));
        snprintf(suffix, sizeof(suffix), "%s  R:%s T:%s", b2, b4, b6);
    } else {
        snprintf(suffix, sizeof(suffix), "%s", b2);
    }
    int64_t bar_w = has_rt ? (inner_w > 28 ? inner_w - 28 : 8) : (inner_w > 22 ? inner_w - 22 : 8);
    panel_add_bar_line(p, s, "", s->snap.gpu_x10, INK_GPU, suffix, bar_w);
    if (detailed) panel_add_spark_line(p, s, &s->gpu_history, INK_GPU, inner_w, s->interval_s, "");
}

static void build_memory(Panel *p, const TuiState *s, bool detailed, int64_t inner_w) {
    panel_init(p, "Memory", "", INK_MEM);
    int64_t pm = permille_of(s->snap.mem_used, s->snap.total_memory);
    char b1[32], b2[32], val[80];
    snprintf(val, sizeof(val), "%s / %s",
        format_bytes(s->snap.mem_used, b1, sizeof(b1)),
        format_bytes(s->snap.total_memory, b2, sizeof(b2)));
    panel_add_bar_line(p, s, "", pm, INK_MEM, val, inner_w > 22 ? inner_w - 22 : 8);

    Line *l1 = panel_add_line(p, inner_w);
    if (l1) {
        line_dim(l1, s, "app "); line_val(l1, s, format_bytes(s->snap.mem_app, b1, sizeof(b1)));
        line_dim(l1, s, "  wired "); line_val(l1, s, format_bytes(s->snap.mem_wired, b1, sizeof(b1)));
        line_dim(l1, s, inner_w < 48 ? "  comp " : "  compressed ");
        line_val(l1, s, format_bytes(s->snap.mem_compressed, b1, sizeof(b1)));
    }
    if (detailed) {
        Line *l2 = panel_add_line(p, inner_w);
        if (l2) {
            line_dim(l2, s, "cache "); line_val(l2, s, format_bytes(s->snap.mem_cache, b1, sizeof(b1)));
            line_dim(l2, s, "  free "); line_val(l2, s, format_bytes(s->snap.mem_free, b1, sizeof(b1)));
        }
    }
}

static void add_iface_line(Panel *p, const TuiState *s, const char *label,
                           const char *name, const char *ip, int64_t down, int64_t up, int64_t inner_w) {
    const char *dn = s->ascii ? "v" : "↓";
    const char *up_s = s->ascii ? "^" : "↑";
    Line *l = panel_add_line(p, inner_w);
    if (!l) return;
    char p1[32], p2[32], p3[32], dr[32], ur[32], tmp[128];
    if (!name || name[0] == '\0') {
        line_dim(l, s, pad_right(label, 6, p1, sizeof(p1)));
        line_dim(l, s, "--");
        return;
    }
    const char *ipt = (ip && ip[0]) ? ip : "--";
    format_rate(down, dr, sizeof(dr));
    format_rate(up, ur, sizeof(ur));
    if (inner_w >= 56) {
        line_dim(l, s, pad_right(label, 6, p1, sizeof(p1)));
        snprintf(tmp, sizeof(tmp), "%s %s", pad_right(name, 4, p2, sizeof(p2)), pad_right(ipt, 15, p3, sizeof(p3)));
        line_val(l, s, tmp);
        snprintf(tmp, sizeof(tmp), " %s ", dn); line_dim(l, s, tmp);
        line_val(l, s, pad_left(dr, 10, p1, sizeof(p1)));
        snprintf(tmp, sizeof(tmp), "  %s ", up_s); line_dim(l, s, tmp);
        line_val(l, s, pad_left(ur, 10, p1, sizeof(p1)));
    } else if (inner_w >= 48) {
        line_dim(l, s, pad_right(label, 6, p1, sizeof(p1)));
        snprintf(tmp, sizeof(tmp), "%s %s", pad_right(name, 4, p2, sizeof(p2)), ipt);
        line_val(l, s, tmp);
        snprintf(tmp, sizeof(tmp), " %s ", dn); line_dim(l, s, tmp);
        line_val(l, s, dr);
        snprintf(tmp, sizeof(tmp), " %s ", up_s); line_dim(l, s, tmp);
        line_val(l, s, ur);
    } else {
        snprintf(tmp, sizeof(tmp), "%s ", label); line_dim(l, s, tmp);
        snprintf(tmp, sizeof(tmp), "%s %s", name, ipt); line_val(l, s, tmp);
        snprintf(tmp, sizeof(tmp), " %s", dn); line_dim(l, s, tmp); line_val(l, s, dr);
        snprintf(tmp, sizeof(tmp), " %s", up_s); line_dim(l, s, tmp); line_val(l, s, ur);
    }
}

static void build_network(Panel *p, const TuiState *s, bool detailed, int64_t inner_w) {
    panel_init(p, "Network", "", INK_NET);
    const char *dn = s->ascii ? "v" : "↓";
    const char *up_s = s->ascii ? "^" : "↑";
    char b1[32], b2[32], tmp[32];

    Line *l1 = panel_add_line(p, inner_w);
    if (l1) {
        line_dim(l1, s, "Total ");
        snprintf(tmp, sizeof(tmp), "%s ", dn); line_acc(l1, s, INK_NET, false, tmp);
        line_pri(l1, s, pad_left(format_rate(s->snap.net_down, b1, sizeof(b1)), 11, b2, sizeof(b2)));
        snprintf(tmp, sizeof(tmp), "  %s ", up_s); line_acc(l1, s, INK_NET_UP, false, tmp);
        line_pri(l1, s, pad_left(format_rate(s->snap.net_up, b1, sizeof(b1)), 11, b2, sizeof(b2)));
    }
    Line *l2 = panel_add_line(p, inner_w);
    if (l2) {
        snprintf(tmp, sizeof(tmp), "session %s ", dn); line_dim(l2, s, tmp);
        line_val(l2, s, format_bytes(s->snap.net_sess_down, b1, sizeof(b1)));
        snprintf(tmp, sizeof(tmp), "  %s ", up_s); line_dim(l2, s, tmp);
        line_val(l2, s, format_bytes(s->snap.net_sess_up, b1, sizeof(b1)));
    }
    if (detailed) panel_add_spark_line(p, s, &s->net_history, INK_NET, inner_w, s->interval_s, s->ascii ? " v" : " ↓");
    add_iface_line(p, s, "Eth", s->snap.eth_name, s->snap.eth_ip, s->snap.eth_down, s->snap.eth_up, inner_w);
    add_iface_line(p, s, "Wi-Fi", s->snap.wifi_name, s->snap.wifi_ip, s->snap.wifi_down, s->snap.wifi_up, inner_w);
}

static void build_disk(Panel *p, const TuiState *s, bool detailed, int64_t inner_w) {
    panel_init(p, "Disk", "used incl. purgeable", INK_DISK);
    char b1[32], b2[32], tmp[128];

    /* 1. I/O throughput */
    Line *l1 = panel_add_line(p, inner_w);
    if (l1) {
        line_dim(l1, s, "I/O  read ");
        line_pri(l1, s, pad_left(format_rate(s->snap.disk_read, b1, sizeof(b1)), 11, b2, sizeof(b2)));
        line_dim(l1, s, "  write ");
        line_pri(l1, s, pad_left(format_rate(s->snap.disk_write, b1, sizeof(b1)), 11, b2, sizeof(b2)));
    }
    /* 2. Storage capacity */
    int64_t rpm = permille_of(s->snap.root_used, s->snap.root_total);
    snprintf(tmp, sizeof(tmp), "%s / %s",
        format_bytes(s->snap.root_used, b1, sizeof(b1)),
        format_bytes(s->snap.root_total, b2, sizeof(b2)));
    panel_add_bar_line(p, s, "Storage ", rpm, storage_hex(rpm), tmp, inner_w > 30 ? inner_w - 30 : 8);

    Line *l3 = panel_add_line(p, inner_w);
    if (l3) {
        line_dim(l3, s, "avail "); line_val(l3, s, format_bytes(s->snap.root_avail, b1, sizeof(b1)));
        snprintf(tmp, sizeof(tmp), "%s / %s",
            format_bytes(s->snap.disk_sess_read, b1, sizeof(b1)),
            format_bytes(s->snap.disk_sess_write, b2, sizeof(b2)));
        line_dim(l3, s, "  session "); line_val(l3, s, tmp);
    }
    /* 3. Health (SMART, Life, errors) */
    Line *l4 = panel_add_line(p, inner_w);
    if (l4) {
        const char *st = s->snap.smart_status_ok < 0 ? "--" : (s->snap.smart_status_ok == 1 ? "OK" : "WARNING");
        uint32_t sh = s->snap.smart_status_ok == 0 ? INK_RED : INK_TEXT;
        if (s->snap.smart_wear_remaining < 0) snprintf(b1, sizeof(b1), "--");
        else snprintf(b1, sizeof(b1), "%" PRId64 "%%", s->snap.smart_wear_remaining);
        if (s->snap.smart_media_errors < 0) snprintf(b2, sizeof(b2), "--");
        else snprintf(b2, sizeof(b2), "%" PRId64, s->snap.smart_media_errors);
        line_dim(l4, s, "SMART "); line_acc(l4, s, sh, s->snap.smart_status_ok == 0, st);
        line_dim(l4, s, "  Life "); line_val(l4, s, b1);
        line_dim(l4, s, "  errors "); line_val(l4, s, b2);
        if (s->snap.smart_model[0]) {
            snprintf(tmp, sizeof(tmp), "  %s", s->snap.smart_model);
            line_dim(l4, s, tmp);
        }
    }
    if (detailed) {
        Line *l5 = panel_add_line(p, inner_w);
        if (l5) {
            if (s->snap.smart_percentage_used < 0) snprintf(b1, sizeof(b1), "--");
            else snprintf(b1, sizeof(b1), "%" PRId64 "%%", s->snap.smart_percentage_used);
            line_dim(l5, s, "used "); line_val(l5, s, b1);
            if (s->snap.smart_spare < 0) snprintf(b1, sizeof(b1), "--");
            else snprintf(b1, sizeof(b1), "%" PRId64 "%%", s->snap.smart_spare);
            if (s->snap.smart_spare_threshold < 0) snprintf(b2, sizeof(b2), "--");
            else snprintf(b2, sizeof(b2), "%" PRId64 "%%", s->snap.smart_spare_threshold);
            snprintf(tmp, sizeof(tmp), "%s (thr %s)", b1, b2);
            line_dim(l5, s, "  spare "); line_val(l5, s, tmp);
        }
        /* 4. Lifetime statistics */
        Line *l6 = panel_add_line(p, inner_w);
        if (l6) {
            line_dim(l6, s, "written "); line_val(l6, s, format_tb_x100(s->snap.smart_written_tb_x100, b1, sizeof(b1)));
            line_dim(l6, s, "  read "); line_val(l6, s, format_tb_x100(s->snap.smart_read_tb_x100, b1, sizeof(b1)));
            line_dim(l6, s, "  temp "); line_val(l6, s, format_temp_x10(s->snap.smart_temp_c_x10, s->ascii, b1, sizeof(b1)));
        }
    }
}

static void build_thermal(Panel *p, const TuiState *s, bool detailed, int64_t inner_w) {
    panel_init(p, "Thermal", s->ascii ? "scale 0-100 C" : "scale 0–100 °C", INK_THERM);
    int64_t bw = inner_w > 25 ? inner_w - 25 : 8;
    char b1[32], b2[32], fan[48];
    panel_add_bar_line(p, s, "P-Core  ", s->snap.temp_p, temp_hex(s->snap.temp_p),
        pad_left(format_temp_x10(s->snap.temp_p, s->ascii, b1, sizeof(b1)), 7, b2, sizeof(b2)), bw);
    panel_add_bar_line(p, s, "E-Core  ", s->snap.temp_e, temp_hex(s->snap.temp_e),
        pad_left(format_temp_x10(s->snap.temp_e, s->ascii, b1, sizeof(b1)), 7, b2, sizeof(b2)), bw);
    panel_add_bar_line(p, s, "GPU     ", s->snap.temp_gpu, temp_hex(s->snap.temp_gpu),
        pad_left(format_temp_x10(s->snap.temp_gpu, s->ascii, b1, sizeof(b1)), 7, b2, sizeof(b2)), bw);
    panel_add_bar_line(p, s, "SoC Die ", s->snap.temp_soc, temp_hex(s->snap.temp_soc),
        pad_left(format_temp_x10(s->snap.temp_soc, s->ascii, b1, sizeof(b1)), 7, b2, sizeof(b2)), bw);
    if (detailed) {
        Line *l = panel_add_line(p, inner_w);
        if (l) {
            line_dim(l, s, "PMU2 "); line_val(l, s, format_temp_x10(s->snap.temp_pmu2, s->ascii, b1, sizeof(b1)));
            line_dim(l, s, "  SSD "); line_val(l, s, format_temp_x10(s->snap.temp_ssd, s->ascii, b1, sizeof(b1)));
        }
    }
    if (s->snap.fan_rpm < 0) snprintf(fan, sizeof(fan), "--");
    else if (s->snap.fan_max > 0) snprintf(fan, sizeof(fan), "%" PRId64 " / %" PRId64 " RPM", s->snap.fan_rpm, s->snap.fan_max);
    else snprintf(fan, sizeof(fan), "%" PRId64 " RPM", s->snap.fan_rpm);
    panel_add_bar_line(p, s, "Fan     ", permille_of(s->snap.fan_rpm, s->snap.fan_max), INK_THERM, fan, bw);
}

static void build_power(Panel *p, const TuiState *s, bool detailed, int64_t inner_w) {
    panel_init(p, "Power", "bars: share of SoC", INK_POWER);
    char b1[32];
    Line *l1 = panel_add_line(p, inner_w);
    if (l1) {
        line_dim(l1, s, "System "); line_pri(l1, s, format_watts_mw(s->snap.power_system, b1, sizeof(b1)));
        line_dim(l1, s, "  Adapter "); line_pri(l1, s, format_watts_mw(s->snap.power_adapter, b1, sizeof(b1)));
        line_dim(l1, s, "  SoC "); line_pri(l1, s, format_watts_mw(s->snap.soc_package, b1, sizeof(b1)));
    }
    if (detailed) panel_add_spark_line(p, s, &s->power_history, INK_POWER, inner_w, 6, "");
    int64_t bw = inner_w > 24 ? inner_w - 24 : 8;
    panel_add_bar_line(p, s, "CPU    ", permille_of(s->snap.soc_cpu, s->snap.soc_package), INK_POWER, format_watts_mw(s->snap.soc_cpu, b1, sizeof(b1)), bw);
    panel_add_bar_line(p, s, "GPU    ", permille_of(s->snap.soc_gpu, s->snap.soc_package), INK_POWER, format_watts_mw(s->snap.soc_gpu, b1, sizeof(b1)), bw);
    if (detailed) {
        panel_add_bar_line(p, s, "ANE    ", permille_of(s->snap.soc_ane, s->snap.soc_package), INK_POWER, format_watts_mw(s->snap.soc_ane, b1, sizeof(b1)), bw);
        panel_add_bar_line(p, s, "DRAM   ", permille_of(s->snap.soc_dram, s->snap.soc_package), INK_POWER, format_watts_mw(s->snap.soc_dram, b1, sizeof(b1)), bw);
        panel_add_bar_line(p, s, "DCS    ", permille_of(s->snap.soc_dcs, s->snap.soc_package), INK_POWER, format_watts_mw(s->snap.soc_dcs, b1, sizeof(b1)), bw);
    }
}

/* ---- Box renderer & column stitcher (static scratch: 0 malloc, small stack) ---- */
typedef struct {
    char rows[COL_MAX_ROWS][LINE_BUF_CAP];
    size_t lens[COL_MAX_ROWS];
    size_t count;
} ColLines;

static ColLines g_left_col;
static ColLines g_right_col;
static Panel g_panels[7];

static void col_push_n(ColLines *dst, const char *line, size_t n) {
    if (dst->count >= COL_MAX_ROWS) return;
    if (n >= LINE_BUF_CAP) n = LINE_BUF_CAP - 1;
    memcpy(dst->rows[dst->count], line, n);
    dst->rows[dst->count][n] = '\0';
    dst->lens[dst->count] = n;
    dst->count++;
}

static void col_push(ColLines *dst, const char *line) {
    col_push_n(dst, line, strlen(line));
}

static void render_panel_boxed(ColLines *dst, const TuiState *s, const Panel *p, int64_t inner_w, bool bordered) {
    const char *hch = s->ascii ? "-" : "─";
    const char *sep = s->ascii ? " | " : " · ";
    if (bordered) {
        Line top;
        line_init(&top, 0);
        if (p->title[0]) {
            int64_t span_w = inner_w + 2;
            int64_t used = 2 + utf8_cols(p->title) + 1;
            bool show_note = p->note[0] && (used + 3 + utf8_cols(p->note) < span_w);
            if (show_note) used += 3 + utf8_cols(p->note);
            int64_t tail = span_w > used ? span_w - used : 1;
            char tbar[512], pre[16], post[528];
            StrBuf tsb;
            sb_init(&tsb, tbar, sizeof(tbar));
            sb_repeat_s(&tsb, hch, (size_t)tail);
            snprintf(pre, sizeof(pre), "%s%s ", s->ascii ? "+" : "╭", hch);
            line_acc(&top, s, INK_BORDER, false, pre);
            line_acc(&top, s, p->title_hex, true, p->title);
            if (show_note) {
                line_dim(&top, s, sep);
                line_dim(&top, s, p->note);
            }
            snprintf(post, sizeof(post), " %s%s", tbar, s->ascii ? "+" : "╮");
            line_acc(&top, s, INK_BORDER, false, post);
        } else {
            char hbar[512], full[528];
            StrBuf hsb;
            sb_init(&hsb, hbar, sizeof(hbar));
            sb_repeat_s(&hsb, hch, (size_t)(inner_w + 2));
            snprintf(full, sizeof(full), "%s%s%s", s->ascii ? "+" : "╭", hbar, s->ascii ? "+" : "╮");
            line_acc(&top, s, INK_BORDER, false, full);
        }
        col_push_n(dst, top.raw, top.len);

        const char *vbar = s->ascii ? "|" : "│";
        char vleft[16], vright[16];
        snprintf(vleft, sizeof(vleft), "%s ", vbar);
        snprintf(vright, sizeof(vright), " %s", vbar);
        for (size_t i = 0; i < p->count; i++) {
            Line row;
            line_init(&row, 0);
            line_acc(&row, s, INK_BORDER, false, vleft);
            StrBuf rsb = { row.raw, row.len, LINE_BUF_CAP };
            sb_putn(&rsb, p->rows[i].raw, p->rows[i].len);
            int64_t pad = inner_w - p->rows[i].cols;
            if (pad > 0) sb_repeat_c(&rsb, ' ', (size_t)pad);
            /* Panel row may end styled (coalescing); reset so the right
             * border does not inherit bold/dim. */
            sb_puts(&rsb, "\x1b[0m");
            row.len = rsb.len;
            row.style_kind = 0;
            row.style_bold = false;
            line_acc(&row, s, INK_BORDER, false, vright);
            col_push_n(dst, row.raw, row.len);
        }

        char bbar[512], bfull[528];
        StrBuf bsb;
        sb_init(&bsb, bbar, sizeof(bbar));
        sb_repeat_s(&bsb, hch, (size_t)(inner_w + 2));
        snprintf(bfull, sizeof(bfull), "%s%s%s", s->ascii ? "+" : "╰", bbar, s->ascii ? "+" : "╯");
        Line bot;
        line_init(&bot, 0);
        line_acc(&bot, s, INK_BORDER, false, bfull);
        col_push_n(dst, bot.raw, bot.len);
    } else {
        if (p->title[0]) {
            Line hdr;
            line_init(&hdr, 0);
            line_acc(&hdr, s, p->title_hex, true, p->title);
            if (p->note[0]) { line_dim(&hdr, s, "  "); line_dim(&hdr, s, p->note); }
            col_push_n(dst, hdr.raw, hdr.len);
        }
        for (size_t i = 0; i < p->count; i++) {
            col_push_n(dst, p->rows[i].raw, p->rows[i].len);
        }
    }
}

/* ---- Shared header, footer, and compact temp helpers ---- */
static const char *compact_temp(int64_t x10, bool ascii, char *buf, size_t cap) {
    if (x10 < 0) { snprintf(buf, cap, "--"); return buf; }
    snprintf(buf, cap, "%" PRId64 ".%" PRId64 "%s", x10 / 10, x10 % 10, ascii ? "C" : "°");
    return buf;
}

static void append_compact_temp(Line *l, const TuiState *s, const char *prefix, int64_t x10) {
    char tb[24];
    line_dim(l, s, prefix);
    bool hot = x10 >= 700;
    line_acc(l, s, hot ? temp_hex(x10) : INK_TEXT, hot, compact_temp(x10, s->ascii, tb, sizeof(tb)));
}

static void build_header_line(Line *hdr, const TuiState *s, int64_t content_w, const char *meta) {
    const char *sep = s->ascii ? " | " : " · ";
    const char *dot = s->ascii ? "*" : "●";
    uint32_t dot_hex = s->paused ? INK_AMBER : INK_LIVE;
    char dstr[16];
    snprintf(dstr, sizeof(dstr), "%s ", dot);
    line_init(hdr, content_w);
    line_acc(hdr, s, dot_hex, true, dstr);
    line_acc(hdr, s, INK_CPU, true, "M4 Monitor");
    if (s->paused) line_acc(hdr, s, INK_AMBER, true, " [PAUSED]");
    int64_t hgap = content_w - hdr->cols - utf8_cols(meta);
    if (hgap > 1) {
        line_append_spaces(hdr, hgap);
        line_dim(hdr, s, meta);
    } else if (content_w - hdr->cols > 4) {
        char sm[192];
        snprintf(sm, sizeof(sm), "%s%s", sep, meta);
        line_dim(hdr, s, sm);
    }
}

static void build_footer_line(Line *ftr, const TuiState *s, int64_t content_w, const char *mode_hint) {
    const char *sep = s->ascii ? " | " : " · ";
    const char *phint = s->paused ? "resume" : "pause";
    char fright[64], tmp[32];
    if (s->paused) snprintf(fright, sizeof(fright), "paused");
    else snprintf(fright, sizeof(fright), "refresh %" PRId64 "s%stherm/power 6s", s->interval_s, sep);

    line_init(ftr, content_w);
    snprintf(tmp, sizeof(tmp), " quit%s", sep); line_acc(ftr, s, INK_KEY, true, "q"); line_dim(ftr, s, tmp);
    snprintf(tmp, sizeof(tmp), " %s%s", mode_hint, sep); line_acc(ftr, s, INK_KEY, true, "c"); line_dim(ftr, s, tmp);
    snprintf(tmp, sizeof(tmp), " %s%s", phint, sep); line_acc(ftr, s, INK_KEY, true, "space"); line_dim(ftr, s, tmp);
    line_acc(ftr, s, INK_KEY, true, "+/-"); line_dim(ftr, s, " interval");

    int64_t fgap = content_w - ftr->cols - utf8_cols(fright);
    if (fgap <= 1 && !s->paused) {
        snprintf(fright, sizeof(fright), "refresh %" PRId64 "s", s->interval_s);
        fgap = content_w - ftr->cols - utf8_cols(fright);
    }
    if (fgap > 1) {
        line_append_spaces(ftr, fgap);
        line_dim(ftr, s, fright);
    }
}

static void render_compact_frame(const TuiState *s, int64_t width, int64_t height, StrBuf *frame) {
    bool bordered = width >= 56;
    int64_t eff_w = width > 84 ? 84 : width;
    int64_t raw_pad = width > 40 ? 1 + (width - eff_w) / 2 : 0;
    int64_t side_pad = raw_pad > 60 ? 60 : raw_pad;
    int64_t content_w = width - side_pad * 2;
    if (content_w < 20) content_w = 20;
    int64_t inner_w = bordered ? (content_w > 24 ? content_w - 4 : content_w) : content_w;
    int64_t bar_w = inner_w >= 68 ? 14 : (inner_w >= 54 ? 10 : (inner_w >= 40 ? 6 : 4));

    const char *sep = s->ascii ? " | " : " · ";
    const char *dn = s->ascii ? "v" : "↓";
    const char *up_s = s->ascii ? "^" : "↑";
    char load[48], up[32], meta[128], b1[32], b2[32], tmp[128];
    format_loadavg(s->snap.load_1m_x100, s->snap.load_5m_x100, s->snap.load_15m_x100, load, sizeof(load));
    uptime_str(s->snap.uptime, up, sizeof(up));

    sb_puts(frame, "\x1b[?2026h\x1b[H");
    int64_t card_rows = (bordered ? 10 : 8) + 2 + (s->diag ? 1 : 0);
    int64_t top_pad = (height > card_rows + 4) ? (height - card_rows) / 3 : 0;
    for (int64_t t = 0; t < top_pad; t++) sb_puts(frame, "\x1b[0m\x1b[K\r\n");

    if (content_w >= 44) snprintf(meta, sizeof(meta), "load %s%sup %s", load, sep, up);
    else snprintf(meta, sizeof(meta), "up %s", up);
    Line hdr;
    build_header_line(&hdr, s, content_w, meta);
    sb_repeat_c(frame, ' ', (size_t)side_pad);
    sb_putn(frame, hdr.raw, hdr.len);
    sb_puts(frame, "\x1b[0m\x1b[K\r\n");

    Panel *card = &g_panels[0];
    panel_init(card, "", "", 0);

    /* 1. CPU */
    Line *r_cpu = panel_add_line(card, inner_w);
    if (r_cpu) {
        line_acc(r_cpu, s, INK_CPU, true, "CPU     ");
        line_bar(r_cpu, s, s->snap.cpu_x10, INK_CPU, bar_w);
        snprintf(tmp, sizeof(tmp), " %s", pad_left(format_percent_x10(s->snap.cpu_x10, b1, sizeof(b1)), 5, b2, sizeof(b2)));
        line_pri(r_cpu, s, tmp);
        if (s->snap.p_cores > 0 || s->snap.e_cores > 0) {
            line_dim(r_cpu, s, "  P:"); line_val(r_cpu, s, pad_left(format_percent_x10(s->snap.cpu_p_x10, b1, sizeof(b1)), 5, b2, sizeof(b2)));
            line_dim(r_cpu, s, " E:"); line_val(r_cpu, s, pad_left(format_percent_x10(s->snap.cpu_e_x10, b1, sizeof(b1)), 5, b2, sizeof(b2)));
        } else {
            snprintf(tmp, sizeof(tmp), "  (%" PRId64 " CPUs)", s->snap.cpus);
            line_dim(r_cpu, s, tmp);
        }
    }
    /* 2. GPU */
    Line *r_gpu = panel_add_line(card, inner_w);
    if (r_gpu) {
        line_acc(r_gpu, s, INK_GPU, true, "GPU     ");
        line_bar(r_gpu, s, s->snap.gpu_x10, INK_GPU, bar_w);
        snprintf(tmp, sizeof(tmp), " %s", pad_left(format_percent_x10(s->snap.gpu_x10, b1, sizeof(b1)), 5, b2, sizeof(b2)));
        line_pri(r_gpu, s, tmp);
        if (s->snap.gpu_renderer_x10 >= 0 || s->snap.gpu_tiler_x10 >= 0) {
            line_dim(r_gpu, s, "  R:"); line_val(r_gpu, s, pad_left(format_percent_x10(s->snap.gpu_renderer_x10, b1, sizeof(b1)), 5, b2, sizeof(b2)));
            line_dim(r_gpu, s, " T:"); line_val(r_gpu, s, pad_left(format_percent_x10(s->snap.gpu_tiler_x10, b1, sizeof(b1)), 5, b2, sizeof(b2)));
        }
        if (s->snap.gpu_mem_in_use >= 0 && inner_w >= 58) {
            snprintf(tmp, sizeof(tmp), "%smem ", sep); line_dim(r_gpu, s, tmp);
            line_val(r_gpu, s, format_bytes(s->snap.gpu_mem_in_use, b1, sizeof(b1)));
        }
    }
    /* 3. Memory */
    Line *r_mem = panel_add_line(card, inner_w);
    if (r_mem) {
        int64_t mem_pm = permille_of(s->snap.mem_used, s->snap.total_memory);
        line_acc(r_mem, s, INK_MEM, true, "Memory  ");
        line_bar(r_mem, s, mem_pm, INK_MEM, bar_w);
        snprintf(tmp, sizeof(tmp), " %s / %s",
            format_bytes(s->snap.mem_used, b1, sizeof(b1)),
            format_bytes(s->snap.total_memory, b2, sizeof(b2)));
        line_pri(r_mem, s, tmp);
        if (inner_w >= 66 && (s->snap.mem_app >= 0 || s->snap.mem_wired >= 0)) {
            snprintf(tmp, sizeof(tmp), "%sapp ", sep); line_dim(r_mem, s, tmp);
            line_val(r_mem, s, format_bytes(s->snap.mem_app, b1, sizeof(b1)));
            line_dim(r_mem, s, " wired ");
            line_val(r_mem, s, format_bytes(s->snap.mem_wired, b1, sizeof(b1)));
        }
    }
    /* 4. Network */
    Line *r_net = panel_add_line(card, inner_w);
    if (r_net) {
        line_acc(r_net, s, INK_NET, true, "Network ");
        if (inner_w >= 66 && s->snap.eth_name[0] && s->snap.wifi_name[0]) {
            line_dim(r_net, s, "Eth ");
            snprintf(tmp, sizeof(tmp), "%s ", dn); line_acc(r_net, s, INK_NET, false, tmp);
            line_pri(r_net, s, format_rate(s->snap.eth_down, b1, sizeof(b1)));
            snprintf(tmp, sizeof(tmp), " %s ", up_s); line_acc(r_net, s, INK_NET_UP, false, tmp);
            line_pri(r_net, s, format_rate(s->snap.eth_up, b1, sizeof(b1)));
            snprintf(tmp, sizeof(tmp), "%sWi-Fi ", sep); line_dim(r_net, s, tmp);
            snprintf(tmp, sizeof(tmp), "%s ", dn); line_acc(r_net, s, INK_NET, false, tmp);
            line_pri(r_net, s, format_rate(s->snap.wifi_down, b1, sizeof(b1)));
            snprintf(tmp, sizeof(tmp), " %s ", up_s); line_acc(r_net, s, INK_NET_UP, false, tmp);
            line_pri(r_net, s, format_rate(s->snap.wifi_up, b1, sizeof(b1)));
        } else {
            line_dim(r_net, s, "Total ");
            snprintf(tmp, sizeof(tmp), "%s ", dn); line_acc(r_net, s, INK_NET, false, tmp);
            line_pri(r_net, s, format_rate(s->snap.net_down, b1, sizeof(b1)));
            snprintf(tmp, sizeof(tmp), "  %s ", up_s); line_acc(r_net, s, INK_NET_UP, false, tmp);
            line_pri(r_net, s, format_rate(s->snap.net_up, b1, sizeof(b1)));
        }
    }
    /* 5. Disk */
    Line *r_dsk = panel_add_line(card, inner_w);
    if (r_dsk) {
        int64_t rpm = permille_of(s->snap.root_used, s->snap.root_total);
        line_acc(r_dsk, s, INK_DISK, true, "Disk    ");
        line_bar(r_dsk, s, rpm, storage_hex(rpm), bar_w);
        snprintf(tmp, sizeof(tmp), " %s / %s",
            format_bytes(s->snap.root_used, b1, sizeof(b1)),
            format_bytes(s->snap.root_total, b2, sizeof(b2)));
        line_pri(r_dsk, s, tmp);
        if (inner_w >= 62) {
            snprintf(tmp, sizeof(tmp), "%sread ", sep); line_dim(r_dsk, s, tmp);
            line_val(r_dsk, s, format_rate(s->snap.disk_read, b1, sizeof(b1)));
            line_dim(r_dsk, s, " write ");
            line_val(r_dsk, s, format_rate(s->snap.disk_write, b1, sizeof(b1)));
        }
    }
    /* 6. Thermal + Fan */
    Line *r_thm = panel_add_line(card, inner_w);
    if (r_thm) {
        line_acc(r_thm, s, INK_THERM, true, "Thermal ");
        append_compact_temp(r_thm, s, "P ", s->snap.temp_p);
        snprintf(tmp, sizeof(tmp), "%sE ", sep); append_compact_temp(r_thm, s, tmp, s->snap.temp_e);
        snprintf(tmp, sizeof(tmp), "%sGPU ", sep); append_compact_temp(r_thm, s, tmp, s->snap.temp_gpu);
        snprintf(tmp, sizeof(tmp), "%sSoC ", sep); append_compact_temp(r_thm, s, tmp, s->snap.temp_soc);
        if (inner_w >= 58) {
            snprintf(tmp, sizeof(tmp), "%sFan ", sep); line_dim(r_thm, s, tmp);
            if (s->snap.fan_rpm < 0) snprintf(b1, sizeof(b1), "--");
            else snprintf(b1, sizeof(b1), "%" PRId64 " RPM", s->snap.fan_rpm);
            line_val(r_thm, s, b1);
        }
    }
    /* 7. Power */
    Line *r_pwr = panel_add_line(card, inner_w);
    if (r_pwr) {
        line_acc(r_pwr, s, INK_POWER, true, "Power   ");
        line_dim(r_pwr, s, "System "); line_pri(r_pwr, s, format_watts_mw(s->snap.power_system, b1, sizeof(b1)));
        snprintf(tmp, sizeof(tmp), "%sSoC ", sep); line_dim(r_pwr, s, tmp);
        line_pri(r_pwr, s, format_watts_mw(s->snap.soc_package, b1, sizeof(b1)));
        if (inner_w >= 58 && s->snap.soc_package >= 0) {
            line_dim(r_pwr, s, " (CPU "); line_val(r_pwr, s, format_watts_mw(s->snap.soc_cpu, b1, sizeof(b1)));
            line_dim(r_pwr, s, " GPU "); line_val(r_pwr, s, format_watts_mw(s->snap.soc_gpu, b1, sizeof(b1)));
            line_dim(r_pwr, s, ")");
        }
    }
    /* 8. SMART */
    Line *r_smt = panel_add_line(card, inner_w);
    if (r_smt) {
        const char *st = s->snap.smart_status_ok < 0 ? "--" : (s->snap.smart_status_ok == 1 ? "OK" : "WARNING");
        uint32_t sh = s->snap.smart_status_ok == 0 ? INK_RED : INK_TEXT;
        if (s->snap.smart_wear_remaining < 0) snprintf(b1, sizeof(b1), "--");
        else snprintf(b1, sizeof(b1), "%" PRId64 "%%", s->snap.smart_wear_remaining);
        line_acc(r_smt, s, INK_DISK, true, "SMART   ");
        line_acc(r_smt, s, sh, s->snap.smart_status_ok == 0, st);
        snprintf(tmp, sizeof(tmp), "%sLife ", sep); line_dim(r_smt, s, tmp); line_val(r_smt, s, b1);
        snprintf(tmp, sizeof(tmp), "%swritten ", sep); line_dim(r_smt, s, tmp);
        line_val(r_smt, s, format_tb_x100(s->snap.smart_written_tb_x100, b1, sizeof(b1)));
        line_dim(r_smt, s, sep);
        line_val(r_smt, s, compact_temp(s->snap.smart_temp_c_x10, s->ascii, b1, sizeof(b1)));
    }

    g_left_col.count = 0;
    render_panel_boxed(&g_left_col, s, card, inner_w, bordered);
    for (size_t r = 0; r < g_left_col.count; r++) {
        sb_repeat_c(frame, ' ', (size_t)side_pad);
        sb_putn(frame, g_left_col.rows[r], g_left_col.lens[r]);
        sb_puts(frame, "\x1b[0m\x1b[K\r\n");
    }

    Line ftr;
    build_footer_line(&ftr, s, content_w, "full");
    sb_repeat_c(frame, ' ', (size_t)side_pad);
    sb_putn(frame, ftr.raw, ftr.len);
    sb_puts(frame, "\x1b[0m\x1b[K");

    if (s->diag) {
        sb_puts(frame, "\r\n");
        sb_repeat_c(frame, ' ', (size_t)side_pad);
        Line dl;
        line_init(&dl, content_w);
        char dbuf[256];
        snprintf(dbuf, sizeof(dbuf),
            "diag mode %d (compact): net %" PRId64 "ms disk %" PRId64 "ms therm %" PRId64 "ms gpu %" PRId64 "ms smart %" PRId64 "ms wake %" PRId64 " tick %" PRIu64,
            (int)s->mode, s->net_ms, s->disk_ms, s->therm_ms, s->gpu_ms, s->smart_ms, s->wake_count, s->ticks);
        line_dim(&dl, s, dbuf);
        sb_putn(frame, dl.raw, dl.len);
        sb_puts(frame, "\x1b[0m\x1b[K");
    }
    sb_puts(frame, "\x1b[J\x1b[?2026l");
}

bool auto_compact_needed(int64_t width, int64_t height, bool diag) {
    if (height < 24 || width < 56) return true;
    if (width < 100 && height < 30 + (diag ? 1 : 0)) return true;
    return false;
}

void render_frame(TuiState *s, int64_t width, int64_t height, StrBuf *frame) {
    s->view_w = width;
    s->view_h = height;
    if (s->compact || (!s->force_full && auto_compact_needed(width, height, s->diag))) {
        render_compact_frame(s, width, height, frame);
        return;
    }
    bool wide = width >= 100;
    /* Detailed frame needs 29 rows wide / 48 one-column (+1 diag);
     * below that it would scroll, so stay in the shorter layout. */
    bool detailed = wide ? height >= 29 + (s->diag ? 1 : 0)
                         : height >= 48 + (s->diag ? 1 : 0);
    bool tall = wide && height >= 36;

    int64_t eff_w = width > 140 ? 140 : width;
    int64_t raw_pad = 1 + (width - eff_w) / 2;
    int64_t side_pad = raw_pad > 60 ? 60 : raw_pad;
    int64_t content_w = width - side_pad * 2;
    int64_t col_w = wide ? (content_w - 2) / 2 - 4 : content_w - 2;
    int64_t inner_w = col_w > 30 ? col_w : 30;
    int64_t box_w = inner_w + 4;

    const char *sep = s->ascii ? " | " : " · ";
    char load[48], up[32], meta[160];
    format_loadavg(s->snap.load_1m_x100, s->snap.load_5m_x100, s->snap.load_15m_x100, load, sizeof(load));
    uptime_str(s->snap.uptime, up, sizeof(up));

    sb_puts(frame, "\x1b[?2026h\x1b[H");
    if (wide) snprintf(meta, sizeof(meta), "load %s%suptime %s%s%" PRId64 " CPUs", load, sep, up, sep, s->snap.cpus);
    else snprintf(meta, sizeof(meta), "load %s%sup %s", load, sep, up);

    Line hdr;
    build_header_line(&hdr, s, content_w, meta);
    sb_repeat_c(frame, ' ', (size_t)side_pad);
    sb_putn(frame, hdr.raw, hdr.len);
    sb_puts(frame, "\x1b[0m\x1b[K\r\n");

    int64_t need_for_gaps = 31 + (s->diag ? 1 : 0);
    if (wide && height >= need_for_gaps) sb_puts(frame, "\x1b[0m\x1b[K\r\n");

    build_cpu(&g_panels[0], s, detailed, tall, inner_w);
    build_gpu(&g_panels[1], s, detailed, inner_w);
    build_memory(&g_panels[2], s, detailed, inner_w);
    build_network(&g_panels[3], s, detailed, inner_w);
    build_disk(&g_panels[4], s, detailed, inner_w);
    build_thermal(&g_panels[5], s, detailed, inner_w);
    build_power(&g_panels[6], s, detailed, inner_w);

    if (wide) {
        g_left_col.count = 0;
        g_right_col.count = 0;
        render_panel_boxed(&g_left_col, s, &g_panels[0], inner_w, true);
        col_push(&g_left_col, "");
        render_panel_boxed(&g_left_col, s, &g_panels[1], inner_w, true);
        col_push(&g_left_col, "");
        render_panel_boxed(&g_left_col, s, &g_panels[2], inner_w, true);
        col_push(&g_left_col, "");
        render_panel_boxed(&g_left_col, s, &g_panels[3], inner_w, true);

        render_panel_boxed(&g_right_col, s, &g_panels[4], inner_w, true);
        col_push(&g_right_col, "");
        render_panel_boxed(&g_right_col, s, &g_panels[5], inner_w, true);
        col_push(&g_right_col, "");
        render_panel_boxed(&g_right_col, s, &g_panels[6], inner_w, true);

        size_t total_rows = g_left_col.count > g_right_col.count ? g_left_col.count : g_right_col.count;
        for (size_t r = 0; r < total_rows; r++) {
            sb_repeat_c(frame, ' ', (size_t)side_pad);
            if (r < g_left_col.count && g_left_col.rows[r][0] != '\0')
                sb_putn(frame, g_left_col.rows[r], g_left_col.lens[r]);
            else
                sb_repeat_c(frame, ' ', (size_t)box_w);
            sb_puts(frame, "  ");
            if (r < g_right_col.count && g_right_col.rows[r][0] != '\0')
                sb_putn(frame, g_right_col.rows[r], g_right_col.lens[r]);
            sb_puts(frame, "\x1b[0m\x1b[K\r\n");
        }
        if (height >= need_for_gaps - 1) sb_puts(frame, "\x1b[0m\x1b[K\r\n");
    } else {
        g_left_col.count = 0;
        char rstr[512];
        StrBuf rsb;
        sb_init(&rsb, rstr, sizeof(rstr));
        sb_repeat_s(&rsb, s->ascii ? "-" : "─", (size_t)inner_w);
        Line rule;
        line_init(&rule, 0);
        line_dim(&rule, s, rstr);

        for (int idx = 0; idx < 7; idx++) {
            render_panel_boxed(&g_left_col, s, &g_panels[idx], inner_w, false);
            if (detailed && idx < 6) col_push_n(&g_left_col, rule.raw, rule.len);
        }
        for (size_t r = 0; r < g_left_col.count; r++) {
            sb_repeat_c(frame, ' ', (size_t)side_pad);
            sb_putn(frame, g_left_col.rows[r], g_left_col.lens[r]);
            sb_puts(frame, "\x1b[0m\x1b[K\r\n");
        }
    }

    Line ftr;
    build_footer_line(&ftr, s, content_w, "compact");
    sb_repeat_c(frame, ' ', (size_t)side_pad);
    sb_putn(frame, ftr.raw, ftr.len);
    sb_puts(frame, "\x1b[0m\x1b[K");

    if (s->diag) {
        sb_puts(frame, "\r\n");
        sb_repeat_c(frame, ' ', (size_t)side_pad);
        Line dl;
        line_init(&dl, content_w);
        char dbuf[256];
        snprintf(dbuf, sizeof(dbuf),
            "diag mode %d: net %" PRId64 "ms disk %" PRId64 "ms therm %" PRId64 "ms gpu %" PRId64 "ms smart %" PRId64 "ms classify x%" PRId64 " ip x%" PRId64 " wake %" PRId64 " skipped %" PRIu64 " tick %" PRIu64,
            (int)s->mode, s->net_ms, s->disk_ms, s->therm_ms, s->gpu_ms, s->smart_ms,
            s->classify_count, s->ip_count, s->wake_count, s->skipped, s->ticks);
        line_dim(&dl, s, dbuf);
        sb_putn(frame, dl.raw, dl.len);
        sb_puts(frame, "\x1b[0m\x1b[K");
    }
    sb_puts(frame, "\x1b[J\x1b[?2026l");
}

static void refresh_tui_state(TuiState *s) {
    s->snap = sample_live(s->mode, false);
    if (s->diag) {
        s->gpu_ms = probe_diag_gpu_ms();
        s->smart_ms = probe_diag_smart_ms();
        s->therm_ms = probe_diag_therm_ms();
        s->net_ms = probe_diag_net_ms();
        s->disk_ms = probe_diag_disk_ms();
        s->classify_count = probe_diag_classify_count();
        s->ip_count = probe_diag_ip_count();
        s->wake_count = probe_diag_wake_count();
    }
    history_push(&s->history, spark_char(s->snap.cpu_x10));
    history_push(&s->gpu_history, spark_char(s->snap.gpu_x10));
    history_push(&s->net_history, spark_rate_char(s->snap.net_down));
    int64_t therm_seq = probe_diag_therm_seq();
    if (therm_seq != s->last_therm_seq) {
        s->last_therm_seq = therm_seq;
        history_push(&s->power_history, spark_power_char(s->snap.power_system));
    }
}

KeyAction handle_key_byte(TuiState *s, int64_t key) {
    if (key == 'q' || key == 'Q' || key == 3) return KEY_QUIT;
    if (key == 'c' || key == 'C') {
        bool auto_now = s->view_w > 0 && auto_compact_needed(s->view_w, s->view_h, s->diag);
        bool showing_compact = s->compact || (!s->force_full && auto_now);
        if (showing_compact) {
            s->compact = false;
            s->force_full = auto_now;
        } else {
            s->force_full = false;
            s->compact = !auto_now;
        }
        return KEY_REDRAW;
    }
    if (key == ' ' || key == 'p' || key == 'P') {
        s->paused = !s->paused;
        if (!s->paused) s->last_refresh_ms = 0;
        return KEY_REDRAW;
    }
    if (key == '+' || key == '=') {
        if (s->interval_s < 10) { s->interval_s++; return KEY_REDRAW; }
        return KEY_NOOP;
    }
    if (key == '-' || key == '_') {
        if (s->interval_s > 1) { s->interval_s--; return KEY_REDRAW; }
        return KEY_NOOP;
    }
    return KEY_NOOP;
}


/* ---- Frame row-diff (steady-state output reduction) ---- */
#define DIFF_MAX_ROWS 160
typedef struct { const char *ptr; size_t len; } FrameRow;

static size_t split_frame_rows(const char *data, size_t len, FrameRow *rows) {
    /* Strip the sync/home prefix and clear/sync suffix render_frame adds. */
    static const char prefix[] = "\x1b[?2026h\x1b[H";
    static const char suffix[] = "\x1b[J\x1b[?2026l";
    if (len >= sizeof(prefix) - 1 && memcmp(data, prefix, sizeof(prefix) - 1) == 0) {
        data += sizeof(prefix) - 1;
        len -= sizeof(prefix) - 1;
    }
    if (len >= sizeof(suffix) - 1 &&
        memcmp(data + len - (sizeof(suffix) - 1), suffix, sizeof(suffix) - 1) == 0) {
        len -= sizeof(suffix) - 1;
    }
    size_t count = 0;
    size_t start = 0;
    for (size_t i = 0; i + 1 < len; i++) {
        if (data[i] == '\r' && data[i + 1] == '\n') {
            if (count >= DIFF_MAX_ROWS) return 0;
            rows[count].ptr = data + start;
            rows[count].len = i - start;
            count++;
            start = i + 2;
            i++;
        }
    }
    if (count >= DIFF_MAX_ROWS) return 0;
    rows[count].ptr = data + start;
    rows[count].len = len - start;
    return count + 1;
}

size_t frame_diff(const char *prev, size_t prev_len,
                  const char *cur, size_t cur_len, char *out, size_t cap) {
    if (!prev || prev_len == 0 || !cur || cur_len == 0) return 0;
    FrameRow prow[DIFF_MAX_ROWS], crow[DIFF_MAX_ROWS];
    size_t pn = split_frame_rows(prev, prev_len, prow);
    size_t cn = split_frame_rows(cur, cur_len, crow);
    if (pn == 0 || cn == 0) return 0;
    StrBuf sb;
    sb_init(&sb, out, cap);
    sb_puts(&sb, "\x1b[?2026h");
    for (size_t r = 0; r < cn; r++) {
        if (r < pn && prow[r].len == crow[r].len &&
            memcmp(prow[r].ptr, crow[r].ptr, crow[r].len) == 0) continue;
        sb_puts(&sb, "\x1b[");
        sb_put_u64(&sb, (uint64_t)(r + 1));
        sb_puts(&sb, ";1H");
        sb_putn(&sb, crow[r].ptr, crow[r].len);
        /* Ensure stale cells right of a shorter row are erased. */
        if (crow[r].len < 3 || memcmp(crow[r].ptr + crow[r].len - 3, "\x1b[K", 3) != 0)
            sb_puts(&sb, "\x1b[K");
    }
    if (cn < pn) {
        sb_puts(&sb, "\x1b[");
        sb_put_u64(&sb, (uint64_t)(cn + 1));
        sb_puts(&sb, ";1H\x1b[J");
    }
    sb_puts(&sb, "\x1b[?2026l");
    if (sb.len >= cur_len || sb.len + 1 >= cap) return 0;
    return sb.len;
}

static bool env_present(const char *name) {
    const char *v = getenv(name);
    return v && v[0] != '\0';
}

static bool env_equals(const char *name, const char *expected) {
    const char *v = getenv(name);
    return v && strcmp(v, expected) == 0;
}

int run_tui(SampleMode mode, bool diag, int64_t interval_s, bool compact) {
    if (!term_is_tty()) {
        fprintf(stderr, "m4-monitor: TUI memerlukan terminal interaktif (gunakan --snapshot atau --json)\n");
        return 1;
    }
    if (!term_enter_raw()) {
        fprintf(stderr, "m4-monitor: gagal masuk raw terminal mode\n");
        return 1;
    }

    bool dumb = env_equals("TERM", "dumb");
    bool no_color = env_present("NO_COLOR") || dumb;
    bool remote = env_present("SSH_CONNECTION") || env_present("SSH_TTY");

    TuiState state;
    memset(&state, 0, sizeof(state));
    state.mode = mode;
    state.interval_s = (interval_s >= 1 && interval_s <= 10) ? interval_s : 2;
    state.compact = compact;
    state.diag = diag;
    state.ascii = dumb || remote;
    state.color = !no_color;

    refresh_tui_state(&state);
    state.last_refresh_ms = probe_now_ms();

    static char frame_raw[32768];
    static char prev_raw[32768];
    static char diff_raw[32768];
    size_t prev_len = 0;
    bool dirty = true;
    while (!term_interrupted()) {
        if (term_resized()) {
            dirty = true;
            prev_len = 0; /* shape change: full redraw once */
        }

        if (dirty) {
            int64_t cols = 80, rows = 24;
            term_get_size(&cols, &rows);
            StrBuf frame;
            sb_init(&frame, frame_raw, sizeof(frame_raw));
            render_frame(&state, cols, rows, &frame);
            size_t diff_len = frame_diff(prev_raw, prev_len, frame.data, frame.len,
                                         diff_raw, sizeof(diff_raw));
            if (diff_len > 0) term_write_all(diff_raw, (int64_t)diff_len);
            else term_write_all(frame.data, (int64_t)frame.len);
            memcpy(prev_raw, frame.data, frame.len);
            prev_len = frame.len;
            dirty = false;
        }

        int64_t now = probe_now_ms();
        /* Sleep until the refresh deadline (forever when paused): keys and
         * SIGWINCH/SIGTERM interrupt poll (handlers have no SA_RESTART),
         * so no periodic wakeups are needed. */
        int64_t wait_ms = -1;
        if (!state.paused) {
            int64_t next_at = state.last_refresh_ms + state.interval_s * 1000;
            int64_t rem = next_at - now;
            if (rem <= 0) {
                state.last_refresh_ms = now;
                refresh_tui_state(&state);
                state.ticks++;
                dirty = true;
                continue;
            }
            wait_ms = rem;
        }

        int64_t key = term_poll_key(wait_ms);
        if (key == -2) break;
        if (key >= 0) {
            KeyAction act = handle_key_byte(&state, key);
            if (act == KEY_QUIT) break;
            if (act == KEY_REDRAW) dirty = true;
        }
    }

    term_leave_raw();
    return 0;
}
