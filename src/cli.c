/* CLI argument parsing helpers (shared by main.c and monitor_test.c). */
#include "cli.h"
#include <ctype.h>
#include <stdlib.h>
#include <string.h>

const char *version_text(void) {
    return "m4-monitor 1.0.0 (C11)\n";
}

const char *help_text(void) {
    return "m4-monitor - monitor sistem CLI/TUI untuk Mac mini M4 (pure C11)\n\n"
           "Penggunaan: m4-monitor [opsi]\n\n"
           "Tanpa opsi: buka TUI (q/Q/Ctrl-C keluar, c compact/full, Space/p pause, +/- interval).\n\n"
           "Opsi:\n"
           "  --compact, -c       mode TUI kompak (1 kartu padat, cocok split pane)\n"
           "  --snapshot          snapshot teks satu kali, lalu keluar\n"
           "  --json              snapshot JSON satu kali, lalu keluar\n"
           "  --interval <1..10>  interval refresh TUI dalam detik (default 2)\n"
           "  --tui               TUI penuh (sama seperti tanpa opsi)\n"
           "  --diag              tampilkan footer diagnostik di TUI\n"
           "  --help, -h          tampilkan bantuan ini\n"
           "  --version, -V       tampilkan versi\n\n"
           "Mode diagnostik (isolasi sampler):\n"
           "  --tui-no-net        tanpa refresh network\n"
           "  --tui-no-disk       tanpa refresh disk/SMART\n"
           "  --tui-min           CPU + memory saja\n"
           "  --tui-no-thermal    tanpa refresh suhu/power\n"
           "  --tui-no-gpu        tanpa refresh GPU/SMART\n\n"
           "Lingkungan: NO_COLOR=1 mematikan warna; TERM=dumb memakai glyph ASCII.\n"
           "Catatan: suhu/power/SoC refresh tiap 6 detik; metrik lain mengikuti interval.\n";
}

int64_t parse_interval_s(const char *raw) {
    if (!raw) return -1;
    while (*raw && isspace((unsigned char)*raw)) raw++;
    if (*raw == '\0') return -1;
    char *end = NULL;
    long v = strtol(raw, &end, 10);
    if (end == raw) return -1;
    while (*end && isspace((unsigned char)*end)) end++;
    if (*end != '\0') return -1;
    return (v >= 1 && v <= 10) ? (int64_t)v : -1;
}

CliAction arg_action(const char *arg) {
    if (!arg) return CLI_UNKNOWN;
    if (strcmp(arg, "--tui") == 0) return CLI_TUI_FULL;
    if (strcmp(arg, "--tui-no-net") == 0) return CLI_TUI_NO_NET;
    if (strcmp(arg, "--tui-no-disk") == 0) return CLI_TUI_NO_DISK;
    if (strcmp(arg, "--tui-min") == 0) return CLI_TUI_MIN;
    if (strcmp(arg, "--tui-no-thermal") == 0) return CLI_TUI_NO_THERMAL;
    if (strcmp(arg, "--tui-no-gpu") == 0) return CLI_TUI_NO_GPU;
    if (strcmp(arg, "--diag") == 0) return CLI_DIAG;
    if (strcmp(arg, "--snapshot") == 0) return CLI_SNAPSHOT;
    if (strcmp(arg, "--json") == 0) return CLI_JSON;
    if (strcmp(arg, "--help") == 0 || strcmp(arg, "-h") == 0) return CLI_HELP;
    if (strcmp(arg, "--version") == 0 || strcmp(arg, "-V") == 0) return CLI_VERSION;
    if (strcmp(arg, "--interval") == 0) return CLI_INTERVAL;
    if (strcmp(arg, "--compact") == 0 || strcmp(arg, "-c") == 0) return CLI_COMPACT;
    return CLI_UNKNOWN;
}
