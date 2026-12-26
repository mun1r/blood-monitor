/* Snapshot data model, live sampler wrapper, pure formatters, and text/JSON output. */
#ifndef M4_MONITOR_SNAPSHOT_H
#define M4_MONITOR_SNAPSHOT_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "strbuf.h"

#define MAX_CORES 64
#define CORE_UNKNOWN 0
#define CORE_P 1
#define CORE_E 2

typedef enum {
    SAMPLE_FULL = 0,
    SAMPLE_NO_NET = 1,
    SAMPLE_NO_DISK = 2,
    SAMPLE_MINIMAL = 3,
    SAMPLE_NO_THERMAL = 4,
    SAMPLE_NO_GPU = 5
} SampleMode;

typedef enum {
    TEXT_ETH_NAME = 0,
    TEXT_ETH_IP = 1,
    TEXT_WIFI_NAME = 2,
    TEXT_WIFI_IP = 3,
    TEXT_SMART_MODEL = 4
} TextKind;

typedef struct {
    int64_t cpus;
    int64_t uptime;
    int64_t load_1m_x100;
    int64_t load_5m_x100;
    int64_t load_15m_x100;
    int64_t total_memory;
    int64_t cpu_x10;
    int64_t p_cores;
    int64_t e_cores;
    int64_t cpu_p_x10;
    int64_t cpu_e_x10;
    size_t core_count;
    int64_t core_pcts[MAX_CORES];
    uint8_t core_kinds[MAX_CORES];
    int64_t core_slots[MAX_CORES];
    int64_t mem_used;
    int64_t mem_app;
    int64_t mem_wired;
    int64_t mem_compressed;
    int64_t mem_cache;
    int64_t mem_free;
    int64_t net_down;
    int64_t net_up;
    int64_t net_sess_down;
    int64_t net_sess_up;
    char eth_name[65];
    char eth_ip[65];
    int64_t eth_down;
    int64_t eth_up;
    int64_t eth_sess_down;
    int64_t eth_sess_up;
    char wifi_name[65];
    char wifi_ip[65];
    int64_t wifi_down;
    int64_t wifi_up;
    int64_t wifi_sess_down;
    int64_t wifi_sess_up;
    int64_t disk_read;
    int64_t disk_write;
    int64_t disk_sess_read;
    int64_t disk_sess_write;
    int64_t root_total;
    int64_t root_used;
    int64_t root_avail;
    int64_t temp_p;
    int64_t temp_e;
    int64_t temp_gpu;
    int64_t temp_soc;
    int64_t temp_pmu2;
    int64_t temp_ssd;
    int64_t fan_rpm;
    int64_t fan_max;
    int64_t power_system;
    int64_t power_adapter;
    int64_t soc_cpu;
    int64_t soc_gpu;
    int64_t soc_ane;
    int64_t soc_dram;
    int64_t soc_dcs;
    int64_t soc_package;
    int64_t gpu_x10;
    int64_t gpu_renderer_x10;
    int64_t gpu_tiler_x10;
    int64_t gpu_mem_in_use;
    char smart_model[65];
    int64_t smart_status_ok;
    int64_t smart_critical_warning;
    int64_t smart_percentage_used;
    int64_t smart_wear_remaining;
    int64_t smart_spare;
    int64_t smart_spare_threshold;
    int64_t smart_media_errors;
    int64_t smart_written_tb_x100;
    int64_t smart_read_tb_x100;
    int64_t smart_temp_c_x10;
    int64_t smart_power_cycles;
    int64_t smart_power_on_hours;
} Snapshot;

typedef struct {
    char buf[61];
    size_t len;
} History;

void history_push(History *h, char c);

Snapshot snapshot_empty(void);
Snapshot sample_live(SampleMode mode, bool force_thermal);

const char *core_kind_tag(uint8_t k);

const char *format_bytes(int64_t n, char *buf, size_t cap);
const char *format_rate(int64_t bps, char *buf, size_t cap);
const char *format_percent_x10(int64_t x10, char *buf, size_t cap);
const char *format_x100(int64_t x100, char *buf, size_t cap);
const char *format_loadavg(int64_t l1, int64_t l5, int64_t l15, char *buf, size_t cap);
const char *format_temp_x10(int64_t x10, bool ascii, char *buf, size_t cap);
const char *format_watts_mw(int64_t mw, char *buf, size_t cap);
const char *format_tb_x100(int64_t x100, char *buf, size_t cap);
const char *uptime_str(int64_t seconds, char *buf, size_t cap);

char spark_char(int64_t x10);
char spark_rate_char(int64_t bps);
char spark_power_char(int64_t mw);

void snapshot_text(const Snapshot *s, StrBuf *out);
void snapshot_json(const Snapshot *s, StrBuf *out);

#endif /* M4_MONITOR_SNAPSHOT_H */
