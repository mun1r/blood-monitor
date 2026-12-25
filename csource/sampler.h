/* Shared FFI declarations for the C sampler core.
 * src/sampler.c3 mirrors these as `extern fn` declarations;
 * scripts/check-ffi.sh fails when the two sides drift. */
#ifndef M4_MONITOR_SAMPLER_H
#define M4_MONITOR_SAMPLER_H

#include <stddef.h>
#include <stdint.h>

int64_t probe_check_wake(void);
int64_t probe_copy_cpu_cores(int64_t *out_x10, size_t x10_len,
                             uint8_t *out_kind, size_t kind_len,
                             int64_t *out_slot, size_t slot_len);
int64_t probe_copy_text(int64_t kind, uint8_t *buf, size_t cap);
int64_t probe_cpu_e_avg_x10(void);
int64_t probe_cpu_e_count(void);
int64_t probe_cpu_p_avg_x10(void);
int64_t probe_cpu_p_count(void);
int64_t probe_cpu_percent_x10(void);
int64_t probe_diag_classify_count(void);
int64_t probe_diag_disk_ms(void);
int64_t probe_diag_gpu_ms(void);
int64_t probe_diag_ip_count(void);
int64_t probe_diag_net_ms(void);
int64_t probe_diag_smart_ms(void);
int64_t probe_diag_therm_ms(void);
int64_t probe_diag_therm_seq(void);
int64_t probe_diag_wake_count(void);
int64_t probe_disk_read_bps(void);
int64_t probe_disk_refresh(void);
int64_t probe_disk_session_read_bytes(void);
int64_t probe_disk_session_write_bytes(void);
int64_t probe_disk_write_bps(void);
int64_t probe_eth_down_bps(void);
int64_t probe_eth_session_down_bytes(void);
int64_t probe_eth_session_up_bytes(void);
int64_t probe_eth_up_bps(void);
int64_t probe_fan_max_rpm(void);
int64_t probe_fan_rpm(void);
int64_t probe_gpu_mem_in_use_bytes(void);
int64_t probe_gpu_percent_x10(void);
int64_t probe_gpu_refresh(void);
int64_t probe_gpu_renderer_x10(void);
int64_t probe_gpu_tiler_x10(void);
int64_t probe_load_15m_x100(void);
int64_t probe_load_1m_x100(void);
int64_t probe_load_5m_x100(void);
int64_t probe_loadavg_refresh(void);
int64_t probe_logical_cpus(void);
int64_t probe_memory_app_bytes(void);
int64_t probe_memory_cache_bytes(void);
int64_t probe_memory_compressed_bytes(void);
int64_t probe_memory_free_bytes(void);
int64_t probe_memory_refresh(void);
int64_t probe_memory_used_bytes(void);
int64_t probe_memory_wired_bytes(void);
int64_t probe_net_down_bps(void);
int64_t probe_net_session_down_bytes(void);
int64_t probe_net_session_up_bytes(void);
int64_t probe_net_up_bps(void);
int64_t probe_network_refresh(void);
int64_t probe_now_ms(void);
int64_t probe_power_adapter_mw(void);
int64_t probe_power_system_mw(void);
int64_t probe_root_available_bytes(void);
int64_t probe_root_total_bytes(void);
int64_t probe_root_used_bytes(void);
int64_t probe_smart_critical_warning(void);
int64_t probe_smart_media_errors(void);
int64_t probe_smart_percentage_used(void);
int64_t probe_smart_power_cycles(void);
int64_t probe_smart_power_on_hours(void);
int64_t probe_smart_read_tb_x100(void);
int64_t probe_smart_refresh(void);
int64_t probe_smart_spare(void);
int64_t probe_smart_spare_threshold(void);
int64_t probe_smart_status_ok(void);
int64_t probe_smart_temp_c_x10(void);
int64_t probe_smart_wear_remaining(void);
int64_t probe_smart_written_tb_x100(void);
int64_t probe_soc_ane_mw(void);
int64_t probe_soc_cpu_mw(void);
int64_t probe_soc_dcs_mw(void);
int64_t probe_soc_dram_mw(void);
int64_t probe_soc_gpu_mw(void);
int64_t probe_soc_package_mw(void);
int64_t probe_temp_e_x10(void);
int64_t probe_temp_gpu_x10(void);
int64_t probe_temp_p_x10(void);
int64_t probe_temp_pmu2_x10(void);
int64_t probe_temp_soc_x10(void);
int64_t probe_temp_ssd_x10(void);
int64_t probe_thermal_refresh(void);
int64_t probe_thermal_refresh_force(void);
int64_t probe_total_memory_bytes(void);
int64_t probe_uptime_seconds(void);
int64_t probe_wait_ms(int64_t ms);
int64_t probe_wifi_down_bps(void);
int64_t probe_wifi_session_down_bytes(void);
int64_t probe_wifi_session_up_bytes(void);
int64_t probe_wifi_up_bps(void);

#endif /* M4_MONITOR_SAMPLER_H */
