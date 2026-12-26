/* Portable POSIX raw terminal, resize/signal, and key-polling helper. */
#ifndef M4_MONITOR_TERM_H
#define M4_MONITOR_TERM_H

#include <stdint.h>

int64_t term_is_tty(void);
int64_t term_enter_raw(void);
void term_leave_raw(void);
void term_get_size(int64_t *cols, int64_t *rows);
int64_t term_resized(void);
int64_t term_interrupted(void);
int64_t term_poll_key(int64_t timeout_ms);
void term_write_all(const char *data, int64_t len);

#endif /* M4_MONITOR_TERM_H */
