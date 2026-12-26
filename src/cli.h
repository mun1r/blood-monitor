/* CLI argument parsing and help/version helpers. */
#ifndef M4_MONITOR_CLI_H
#define M4_MONITOR_CLI_H

#include <stdint.h>

typedef enum {
    CLI_UNKNOWN = 0,
    CLI_TUI_FULL,
    CLI_TUI_NO_NET,
    CLI_TUI_NO_DISK,
    CLI_TUI_MIN,
    CLI_TUI_NO_THERMAL,
    CLI_TUI_NO_GPU,
    CLI_DIAG,
    CLI_SNAPSHOT,
    CLI_JSON,
    CLI_HELP,
    CLI_VERSION,
    CLI_INTERVAL,
    CLI_COMPACT
} CliAction;

const char *version_text(void);
const char *help_text(void);
int64_t parse_interval_s(const char *raw);
CliAction arg_action(const char *arg);

#endif /* M4_MONITOR_CLI_H */
