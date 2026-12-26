/* Zero-allocation fixed-capacity string builder (always NUL-terminated). */
#ifndef M4_MONITOR_STRBUF_H
#define M4_MONITOR_STRBUF_H

#include <stdarg.h>
#include <stdint.h>
#include <stddef.h>
#include <stdio.h>
#include <string.h>

typedef struct {
    char *data;
    size_t len;
    size_t cap;
} StrBuf;

static inline void sb_init(StrBuf *sb, char *buf, size_t cap) {
    sb->data = buf;
    sb->len = 0;
    sb->cap = cap;
    if (cap > 0) sb->data[0] = '\0';
}

static inline void sb_putc(StrBuf *sb, char c) {
    if (sb->len + 1 < sb->cap) {
        sb->data[sb->len++] = c;
        sb->data[sb->len] = '\0';
    }
}

static inline void sb_putn(StrBuf *sb, const char *s, size_t n) {
    if (!s || n == 0 || sb->len + 1 >= sb->cap) return;
    size_t avail = sb->cap - sb->len - 1;
    if (n > avail) n = avail;
    memcpy(sb->data + sb->len, s, n);
    sb->len += n;
    sb->data[sb->len] = '\0';
}

static inline void sb_puts(StrBuf *sb, const char *s) {
    if (!s) return;
    sb_putn(sb, s, strlen(s));
}

static inline void sb_repeat_c(StrBuf *sb, char c, size_t count) {
    if (count == 0 || sb->len + 1 >= sb->cap) return;
    size_t avail = sb->cap - sb->len - 1;
    if (count > avail) count = avail;
    memset(sb->data + sb->len, (unsigned char)c, count);
    sb->len += count;
    sb->data[sb->len] = '\0';
}

static inline void sb_repeat_s(StrBuf *sb, const char *s, size_t count) {
    if (!s || count == 0 || sb->len + 1 >= sb->cap) return;
    size_t slen = strlen(s);
    if (slen == 0) return;
    size_t avail = sb->cap - sb->len - 1;
    size_t allowed = avail / slen;
    if (count > allowed) count = allowed;
    for (size_t i = 0; i < count; i++) {
        memcpy(sb->data + sb->len, s, slen);
        sb->len += slen;
    }
    sb->data[sb->len] = '\0';
}

/* Fast unsigned decimal append (no printf machinery). */
static inline void sb_put_u64(StrBuf *sb, uint64_t v) {
    char tmp[20];
    size_t n = 0;
    do {
        tmp[n++] = (char)('0' + (v % 10U));
        v /= 10U;
    } while (v != 0);
    if (sb->len + 1 >= sb->cap) return;
    size_t avail = sb->cap - sb->len - 1;
    if (n > avail) n = avail;
    for (size_t i = 0; i < n; i++) sb->data[sb->len++] = tmp[n - 1 - i];
    sb->data[sb->len] = '\0';
}

#if defined(__GNUC__) || defined(__clang__)
__attribute__((format(printf, 2, 3)))
#endif
static inline void sb_printf(StrBuf *sb, const char *fmt, ...) {
    if (sb->len + 1 >= sb->cap) return;
    size_t avail = sb->cap - sb->len;
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(sb->data + sb->len, avail, fmt, ap);
    va_end(ap);
    if (n <= 0) return;
    if ((size_t)n >= avail) {
        sb->len = sb->cap - 1;
    } else {
        sb->len += (size_t)n;
    }
}

#endif /* M4_MONITOR_STRBUF_H */
