module m4_monitor;
import std::io;
import std::core::dstring;

// ---- C sampler FFI bindings (csource/sampler.c) ----
extern fn long probe_logical_cpus();
extern fn long probe_uptime_seconds();
extern fn long probe_loadavg_refresh();
extern fn long probe_load_1m_x100();
extern fn long probe_load_5m_x100();
extern fn long probe_load_15m_x100();
extern fn long probe_total_memory_bytes();
extern fn long probe_cpu_percent_x10();
extern fn long probe_cpu_p_count();
extern fn long probe_cpu_e_count();
extern fn long probe_cpu_p_avg_x10();
extern fn long probe_cpu_e_avg_x10();
extern fn long probe_copy_cpu_cores(long* out_x10, usz x10_len, char* out_kind, usz kind_len, long* out_slot, usz slot_len);
extern fn long probe_memory_refresh();
extern fn long probe_memory_used_bytes();
extern fn long probe_memory_app_bytes();
extern fn long probe_memory_wired_bytes();
extern fn long probe_memory_compressed_bytes();
extern fn long probe_memory_cache_bytes();
extern fn long probe_memory_free_bytes();
extern fn long probe_wait_ms(long ms);
extern fn long probe_network_refresh();
extern fn long probe_net_down_bps();
extern fn long probe_net_up_bps();
extern fn long probe_net_session_down_bytes();
extern fn long probe_net_session_up_bytes();
extern fn long probe_eth_down_bps();
extern fn long probe_eth_up_bps();
extern fn long probe_eth_session_down_bytes();
extern fn long probe_eth_session_up_bytes();
extern fn long probe_wifi_down_bps();
extern fn long probe_wifi_up_bps();
extern fn long probe_wifi_session_down_bytes();
extern fn long probe_wifi_session_up_bytes();
extern fn long probe_disk_refresh();
extern fn long probe_disk_read_bps();
extern fn long probe_disk_write_bps();
extern fn long probe_disk_session_read_bytes();
extern fn long probe_disk_session_write_bytes();
extern fn long probe_root_total_bytes();
extern fn long probe_root_used_bytes();
extern fn long probe_root_available_bytes();
extern fn long probe_now_ms();
extern fn long probe_diag_net_ms();
extern fn long probe_diag_disk_ms();
extern fn long probe_diag_classify_count();
extern fn long probe_diag_ip_count();
extern fn long probe_thermal_refresh();
extern fn long probe_thermal_refresh_force();
extern fn long probe_temp_p_x10();
extern fn long probe_temp_e_x10();
extern fn long probe_temp_gpu_x10();
extern fn long probe_temp_soc_x10();
extern fn long probe_temp_pmu2_x10();
extern fn long probe_temp_ssd_x10();
extern fn long probe_fan_rpm();
extern fn long probe_fan_max_rpm();
extern fn long probe_power_system_mw();
extern fn long probe_power_adapter_mw();
extern fn long probe_soc_cpu_mw();
extern fn long probe_soc_gpu_mw();
extern fn long probe_soc_ane_mw();
extern fn long probe_soc_dram_mw();
extern fn long probe_soc_dcs_mw();
extern fn long probe_soc_package_mw();
extern fn long probe_diag_therm_ms();
extern fn long probe_diag_therm_seq();
extern fn long probe_gpu_refresh();
extern fn long probe_gpu_percent_x10();
extern fn long probe_gpu_renderer_x10();
extern fn long probe_gpu_tiler_x10();
extern fn long probe_gpu_mem_in_use_bytes();
extern fn long probe_diag_gpu_ms();
extern fn long probe_smart_refresh();
extern fn long probe_smart_status_ok();
extern fn long probe_smart_critical_warning();
extern fn long probe_smart_percentage_used();
extern fn long probe_smart_wear_remaining();
extern fn long probe_smart_spare();
extern fn long probe_smart_spare_threshold();
extern fn long probe_smart_media_errors();
extern fn long probe_smart_written_tb_x100();
extern fn long probe_smart_read_tb_x100();
extern fn long probe_smart_temp_c_x10();
extern fn long probe_smart_power_cycles();
extern fn long probe_smart_power_on_hours();
extern fn long probe_diag_smart_ms();
extern fn long probe_check_wake();
extern fn long probe_diag_wake_count();
extern fn long probe_copy_text(long kind, char* buf, usz len);

const usz MAX_CORES = 64;
const char CORE_UNKNOWN = 0;
const char CORE_E = 1;
const char CORE_P = 2;

struct Snapshot
{
	long cpus;
	long uptime;
	long load_1m_x100;
	long load_5m_x100;
	long load_15m_x100;
	long total_memory;
	long cpu_x10;
	long p_cores;
	long e_cores;
	long cpu_p_x10;
	long cpu_e_x10;
	usz core_count;
	long[MAX_CORES] core_pcts;
	char[MAX_CORES] core_kinds;
	long[MAX_CORES] core_slots;
	long mem_used;
	long mem_app;
	long mem_wired;
	long mem_compressed;
	long mem_cache;
	long mem_free;
	long net_down;
	long net_up;
	long net_sess_down;
	long net_sess_up;
	char[64] eth_name_buf;
	usz eth_name_len;
	char[64] eth_ip_buf;
	usz eth_ip_len;
	long eth_down;
	long eth_up;
	long eth_sess_down;
	long eth_sess_up;
	char[64] wifi_name_buf;
	usz wifi_name_len;
	char[64] wifi_ip_buf;
	usz wifi_ip_len;
	long wifi_down;
	long wifi_up;
	long wifi_sess_down;
	long wifi_sess_up;
	long disk_read;
	long disk_write;
	long disk_sess_read;
	long disk_sess_write;
	long root_total;
	long root_used;
	long root_avail;
	long temp_p;
	long temp_e;
	long temp_gpu;
	long temp_soc;
	long temp_pmu2;
	long temp_ssd;
	long fan_rpm;
	long fan_max;
	long power_system;
	long power_adapter;
	long soc_cpu;
	long soc_gpu;
	long soc_ane;
	long soc_dram;
	long soc_dcs;
	long soc_package;
	long gpu_x10;
	long gpu_renderer_x10;
	long gpu_tiler_x10;
	long gpu_mem_in_use;
	char[64] smart_model_buf;
	usz smart_model_len;
	long smart_status_ok;
	long smart_critical_warning;
	long smart_percentage_used;
	long smart_wear_remaining;
	long smart_spare;
	long smart_spare_threshold;
	long smart_media_errors;
	long smart_written_tb_x100;
	long smart_read_tb_x100;
	long smart_temp_c_x10;
	long smart_power_cycles;
	long smart_power_on_hours;
}

fn Snapshot snapshot_empty()
{
	Snapshot s;
	s.load_1m_x100 = -1; s.load_5m_x100 = -1; s.load_15m_x100 = -1;
	s.cpu_x10 = -1; s.cpu_p_x10 = -1; s.cpu_e_x10 = -1;
	for (usz i = 0; i < MAX_CORES; i++) { s.core_pcts[i] = -1; s.core_kinds[i] = CORE_UNKNOWN; s.core_slots[i] = (long)i; }
	s.mem_used = -1; s.mem_app = -1; s.mem_wired = -1; s.mem_compressed = -1; s.mem_cache = -1; s.mem_free = -1;
	s.net_down = -1; s.net_up = -1; s.net_sess_down = -1; s.net_sess_up = -1;
	s.eth_down = -1; s.eth_up = -1; s.eth_sess_down = -1; s.eth_sess_up = -1;
	s.wifi_down = -1; s.wifi_up = -1; s.wifi_sess_down = -1; s.wifi_sess_up = -1;
	s.disk_read = -1; s.disk_write = -1; s.disk_sess_read = -1; s.disk_sess_write = -1;
	s.root_total = -1; s.root_used = -1; s.root_avail = -1;
	s.temp_p = -1; s.temp_e = -1; s.temp_gpu = -1; s.temp_soc = -1; s.temp_pmu2 = -1; s.temp_ssd = -1;
	s.fan_rpm = -1; s.fan_max = -1;
	s.power_system = -1; s.power_adapter = -1;
	s.soc_cpu = -1; s.soc_gpu = -1; s.soc_ane = -1; s.soc_dram = -1; s.soc_dcs = -1; s.soc_package = -1;
	s.gpu_x10 = -1; s.gpu_renderer_x10 = -1; s.gpu_tiler_x10 = -1; s.gpu_mem_in_use = -1;
	s.smart_status_ok = -1; s.smart_critical_warning = -1; s.smart_percentage_used = -1;
	s.smart_wear_remaining = -1; s.smart_spare = -1; s.smart_spare_threshold = -1;
	s.smart_media_errors = -1; s.smart_written_tb_x100 = -1; s.smart_read_tb_x100 = -1;
	s.smart_temp_c_x10 = -1; s.smart_power_cycles = -1; s.smart_power_on_hours = -1;
	return s;
}

fn String Snapshot.eth_name(&self) => (String)self.eth_name_buf[:self.eth_name_len];
fn String Snapshot.eth_ip(&self) => (String)self.eth_ip_buf[:self.eth_ip_len];
fn String Snapshot.wifi_name(&self) => (String)self.wifi_name_buf[:self.wifi_name_len];
fn String Snapshot.wifi_ip(&self) => (String)self.wifi_ip_buf[:self.wifi_ip_len];
fn String Snapshot.smart_model(&self) => (String)self.smart_model_buf[:self.smart_model_len];

enum SampleMode : int
{
	FULL,
	NO_NET,
	NO_DISK,
	MINIMAL,
	NO_THERMAL,
	NO_GPU,
}

enum TextKind : long
{
	ETH_NAME,
	ETH_IP,
	WIFI_NAME,
	WIFI_IP,
	SMART_MODEL,
}

fn usz copy_sampler_text(TextKind kind, char[64]* dst)
{
	long n = probe_copy_text((long)kind, (char*)dst, 64);
	if (n <= 0) return 0;
	return n > 64 ? 64 : (usz)n;
}

fn long valid_pct_x10(long x10) => (x10 >= 0 && x10 <= 1000) ? x10 : -1;
fn long valid_temp_x10(long x10) => (x10 >= 100 && x10 <= 1250) ? x10 : -1;
fn long valid_watts_mw(long mw) => (mw >= 0 && mw <= 500000) ? mw : -1;
fn long valid_smart_pct(long p) => (p >= 0 && p <= 100) ? p : -1;
fn long valid_nonneg(long v) => v >= 0 ? v : -1;

fn String core_kind_tag(char k)
{
	if (k == CORE_P) return "P";
	if (k == CORE_E) return "E";
	return "C";
}

fn Snapshot sample_live(SampleMode mode, bool force_thermal)
{
	probe_check_wake();
	probe_loadavg_refresh();
	long cpu_x10 = probe_cpu_percent_x10();

	Snapshot s = snapshot_empty();
	long n_cores = probe_copy_cpu_cores(&s.core_pcts[0], MAX_CORES, &s.core_kinds[0], MAX_CORES, &s.core_slots[0], MAX_CORES);
	s.core_count = n_cores > 0 ? (n_cores > (long)MAX_CORES ? MAX_CORES : (usz)n_cores) : 0;

	probe_memory_refresh();
	if (mode != SampleMode.NO_NET && mode != SampleMode.MINIMAL) probe_network_refresh();
	if (mode != SampleMode.NO_DISK && mode != SampleMode.MINIMAL) probe_disk_refresh();
	if (mode != SampleMode.MINIMAL && mode != SampleMode.NO_THERMAL)
	{
		if (force_thermal) { probe_thermal_refresh_force(); } else { probe_thermal_refresh(); }
	}
	if (mode != SampleMode.MINIMAL && mode != SampleMode.NO_GPU) probe_gpu_refresh();
	if (mode != SampleMode.NO_DISK && mode != SampleMode.MINIMAL && mode != SampleMode.NO_GPU) probe_smart_refresh();

	s.cpus = probe_logical_cpus();
	s.uptime = probe_uptime_seconds();
	s.load_1m_x100 = probe_load_1m_x100();
	s.load_5m_x100 = probe_load_5m_x100();
	s.load_15m_x100 = probe_load_15m_x100();
	s.total_memory = probe_total_memory_bytes();
	s.cpu_x10 = valid_pct_x10(cpu_x10);
	s.p_cores = probe_cpu_p_count();
	s.e_cores = probe_cpu_e_count();
	s.cpu_p_x10 = valid_pct_x10(probe_cpu_p_avg_x10());
	s.cpu_e_x10 = valid_pct_x10(probe_cpu_e_avg_x10());
	s.mem_used = probe_memory_used_bytes();
	s.mem_app = probe_memory_app_bytes();
	s.mem_wired = probe_memory_wired_bytes();
	s.mem_compressed = probe_memory_compressed_bytes();
	s.mem_cache = probe_memory_cache_bytes();
	s.mem_free = probe_memory_free_bytes();
	s.net_down = valid_nonneg(probe_net_down_bps());
	s.net_up = valid_nonneg(probe_net_up_bps());
	s.net_sess_down = valid_nonneg(probe_net_session_down_bytes());
	s.net_sess_up = valid_nonneg(probe_net_session_up_bytes());
	s.eth_name_len = copy_sampler_text(TextKind.ETH_NAME, &s.eth_name_buf);
	s.eth_ip_len = copy_sampler_text(TextKind.ETH_IP, &s.eth_ip_buf);
	s.eth_down = valid_nonneg(probe_eth_down_bps());
	s.eth_up = valid_nonneg(probe_eth_up_bps());
	s.eth_sess_down = valid_nonneg(probe_eth_session_down_bytes());
	s.eth_sess_up = valid_nonneg(probe_eth_session_up_bytes());
	s.wifi_name_len = copy_sampler_text(TextKind.WIFI_NAME, &s.wifi_name_buf);
	s.wifi_ip_len = copy_sampler_text(TextKind.WIFI_IP, &s.wifi_ip_buf);
	s.wifi_down = valid_nonneg(probe_wifi_down_bps());
	s.wifi_up = valid_nonneg(probe_wifi_up_bps());
	s.wifi_sess_down = valid_nonneg(probe_wifi_session_down_bytes());
	s.wifi_sess_up = valid_nonneg(probe_wifi_session_up_bytes());
	s.disk_read = valid_nonneg(probe_disk_read_bps());
	s.disk_write = valid_nonneg(probe_disk_write_bps());
	s.disk_sess_read = valid_nonneg(probe_disk_session_read_bytes());
	s.disk_sess_write = valid_nonneg(probe_disk_session_write_bytes());
	s.root_total = probe_root_total_bytes();
	s.root_used = probe_root_used_bytes();
	s.root_avail = probe_root_available_bytes();
	s.temp_p = valid_temp_x10(probe_temp_p_x10());
	s.temp_e = valid_temp_x10(probe_temp_e_x10());
	s.temp_gpu = valid_temp_x10(probe_temp_gpu_x10());
	s.temp_soc = valid_temp_x10(probe_temp_soc_x10());
	s.temp_pmu2 = valid_temp_x10(probe_temp_pmu2_x10());
	s.temp_ssd = valid_temp_x10(probe_temp_ssd_x10());
	s.fan_rpm = probe_fan_rpm();
	s.fan_max = probe_fan_max_rpm();
	s.power_system = valid_watts_mw(probe_power_system_mw());
	s.power_adapter = valid_watts_mw(probe_power_adapter_mw());
	s.soc_cpu = valid_watts_mw(probe_soc_cpu_mw());
	s.soc_gpu = valid_watts_mw(probe_soc_gpu_mw());
	s.soc_ane = valid_watts_mw(probe_soc_ane_mw());
	s.soc_dram = valid_watts_mw(probe_soc_dram_mw());
	s.soc_dcs = valid_watts_mw(probe_soc_dcs_mw());
	s.soc_package = valid_watts_mw(probe_soc_package_mw());
	s.gpu_x10 = valid_pct_x10(probe_gpu_percent_x10());
	s.gpu_renderer_x10 = valid_pct_x10(probe_gpu_renderer_x10());
	s.gpu_tiler_x10 = valid_pct_x10(probe_gpu_tiler_x10());
	s.gpu_mem_in_use = probe_gpu_mem_in_use_bytes();
	s.smart_model_len = copy_sampler_text(TextKind.SMART_MODEL, &s.smart_model_buf);
	s.smart_status_ok = probe_smart_status_ok();
	s.smart_critical_warning = probe_smart_critical_warning();
	s.smart_percentage_used = valid_smart_pct(probe_smart_percentage_used());
	s.smart_wear_remaining = valid_smart_pct(probe_smart_wear_remaining());
	s.smart_spare = valid_smart_pct(probe_smart_spare());
	s.smart_spare_threshold = valid_smart_pct(probe_smart_spare_threshold());
	s.smart_media_errors = probe_smart_media_errors();
	s.smart_written_tb_x100 = probe_smart_written_tb_x100();
	s.smart_read_tb_x100 = probe_smart_read_tb_x100();
	s.smart_temp_c_x10 = probe_smart_temp_c_x10();
	s.smart_power_cycles = probe_smart_power_cycles();
	s.smart_power_on_hours = probe_smart_power_on_hours();
	return s;
}

// ---- Pure formatters (using temporary allocator tmem) ----
fn String format_one_dec(double v, String unit)
{
	ulong scaled = (ulong)(v * 10.0 + 0.5);
	return string::tformat("%d.%d %s", scaled / 10, scaled % 10, unit);
}

fn String format_bytes(long n)
{
	if (n < 0) return "--";
	if (n < 1024) return string::tformat("%d B", n);
	double kib = (double)n / 1024.0;
	if (kib < 1024.0) return format_one_dec(kib, "KiB");
	double mib = kib / 1024.0;
	if (mib < 1024.0) return format_one_dec(mib, "MiB");
	double gib = mib / 1024.0;
	if (gib < 1024.0) return format_one_dec(gib, "GiB");
	return format_one_dec(gib / 1024.0, "TiB");
}

fn String format_rate(long bps)
{
	if (bps < 0) return "--";
	if (bps < 10240) return string::tformat("%d B/s", bps);
	return string::tformat("%s/s", format_bytes(bps));
}

fn String format_percent_x10(long x10)
{
	if (x10 < 0) return "--";
	return string::tformat("%d.%d%%", x10 / 10, x10 % 10);
}

fn String format_x100(long x100)
{
	if (x100 < 0) return "--";
	return string::tformat("%d.%02d", x100 / 100, x100 % 100);
}

fn String format_loadavg(long l1, long l5, long l15)
{
	if (l1 < 0 && l5 < 0 && l15 < 0) return "--";
	return string::tformat("%s %s %s", format_x100(l1), format_x100(l5), format_x100(l15));
}

fn String format_temp_x10(long x10, bool ascii)
{
	if (x10 < 0) return "--";
	return string::tformat("%d.%d %s", x10 / 10, x10 % 10, ascii ? "C" : "°C");
}

fn String format_watts_mw(long mw)
{
	if (mw < 0) return "--";
	long centi = (mw + 5) / 10;
	return string::tformat("%d.%02d W", centi / 100, centi % 100);
}

fn String format_tb_x100(long x100)
{
	if (x100 < 0) return "--";
	return string::tformat("%d.%02d TB", x100 / 100, x100 % 100);
}

fn String uptime_str(long seconds)
{
	if (seconds < 0) return "--";
	long d = seconds / 86400;
	long h = (seconds % 86400) / 3600;
	long m = (seconds % 3600) / 60;
	long sec = seconds % 60;
	if (d > 0) return string::tformat("%dd %dh %dm", d, h, m);
	if (h > 0) return string::tformat("%dh %dm", h, m);
	if (m > 0) return string::tformat("%dm %ds", m, sec);
	return string::tformat("%ds", sec);
}

fn char spark_char(long x10)
{
	if (x10 < 0) return ' ';
	if (x10 < 50) return '.';
	if (x10 < 150) return ':';
	if (x10 < 300) return '-';
	if (x10 < 450) return '=';
	if (x10 < 600) return '+';
	if (x10 < 750) return '*';
	if (x10 < 900) return '#';
	return '@';
}

fn char spark_rate_char(long bps)
{
	if (bps < 0) return ' ';
	if (bps < 1024) return '.';
	if (bps < 16384) return ':';
	if (bps < 262144) return '-';
	if (bps < 4194304) return '=';
	if (bps < 67108864) return '+';
	if (bps < 536870912) return '*';
	if (bps < 4294967296) return '#';
	return '@';
}

fn char spark_power_char(long mw)
{
	if (mw < 0) return ' ';
	if (mw < 2000) return '.';
	if (mw < 4000) return ':';
	if (mw < 6000) return '-';
	if (mw < 9000) return '=';
	if (mw < 13000) return '+';
	if (mw < 18000) return '*';
	if (mw < 25000) return '#';
	return '@';
}

struct History
{
	char[60] buf;
	usz len;
}

fn void History.push(&self, char c)
{
	if (self.len < 60)
	{
		self.buf[self.len++] = c;
	}
	else
	{
		for (usz i = 0; i < 59; i++) self.buf[i] = self.buf[i + 1];
		self.buf[59] = c;
	}
}

fn String History.view(&self) => (String)self.buf[:self.len];

// ---- Text & JSON snapshot serialization ----
fn void append_json_str(DString* out, String s)
{
	if (s.len == 0)
	{
		out.append_string("null");
		return;
	}
	out.append_char('"');
	foreach (char c : s)
	{
		switch (c)
		{
			case '"': out.append_string("\\\"");
			case '\\': out.append_string("\\\\");
			case '\b': out.append_string("\\b");
			case '\f': out.append_string("\\f");
			case '\n': out.append_string("\\n");
			case '\r': out.append_string("\\r");
			case '\t': out.append_string("\\t");
			default:
				if (c < 0x20)
				{
					out.appendf("\\u%04x", (uint)c);
				}
				else
				{
					out.append_char(c);
				}
		}
	}
	out.append_char('"');
}

fn String json_i64(long v) => v < 0 ? "null" : string::tformat("%d", v);
fn String json_x10(long v) => v < 0 ? "null" : string::tformat("%d.%d", v / 10, v % 10);
fn String json_x100(long v) => v < 0 ? "null" : format_x100(v);

fn String snapshot_text(Snapshot* s)
{
	DString out = dstring::temp_with_capacity(2048);
	out.appendf("M4 monitor snapshot\n");
	out.appendf("logical_cpus: %d\n", s.cpus);
	out.appendf("uptime_seconds: %d\n", s.uptime);
	out.appendf("load_average: %s\n", format_loadavg(s.load_1m_x100, s.load_5m_x100, s.load_15m_x100));
	out.appendf("cpu_percent: %s\n", format_percent_x10(s.cpu_x10));
	if (s.core_count > 0)
	{
		if (s.p_cores > 0 || s.e_cores > 0)
		{
			out.appendf("cpu_clusters: P(%d) %s  E(%d) %s\n",
				s.p_cores, format_percent_x10(s.cpu_p_x10),
				s.e_cores, format_percent_x10(s.cpu_e_x10));
		}
		out.append_string("cpu_cores:");
		for (usz i = 0; i < s.core_count; i++)
		{
			out.appendf(" %s%d %s", core_kind_tag(s.core_kinds[i]), s.core_slots[i], format_percent_x10(s.core_pcts[i]));
		}
		out.append_char('\n');
	}
	out.appendf("gpu_percent: %s\n", format_percent_x10(s.gpu_x10));
	out.appendf("gpu_detail: renderer %s tiler %s memory %s\n",
		format_percent_x10(s.gpu_renderer_x10),
		format_percent_x10(s.gpu_tiler_x10),
		format_bytes(s.gpu_mem_in_use));
	out.appendf("memory_used: %s / %s\n", format_bytes(s.mem_used), format_bytes(s.total_memory));
	out.appendf("memory_app: %s\n", format_bytes(s.mem_app));
	out.appendf("memory_wired: %s\n", format_bytes(s.mem_wired));
	out.appendf("memory_compressed: %s\n", format_bytes(s.mem_compressed));
	out.appendf("memory_cache: %s\n", format_bytes(s.mem_cache));
	out.appendf("memory_free: %s\n", format_bytes(s.mem_free));
	out.appendf("network: down %s up %s session down %s up %s\n",
		format_rate(s.net_down), format_rate(s.net_up),
		format_bytes(s.net_sess_down), format_bytes(s.net_sess_up));
	if (s.eth_name_len == 0)
	{
		out.append_string("ethernet: --\n");
	}
	else
	{
		out.appendf("ethernet: %s %s down %s up %s session down %s up %s\n",
			s.eth_name(), s.eth_ip_len == 0 ? "--" : s.eth_ip(),
			format_rate(s.eth_down), format_rate(s.eth_up),
			format_bytes(s.eth_sess_down), format_bytes(s.eth_sess_up));
	}
	if (s.wifi_name_len == 0)
	{
		out.append_string("wifi: --\n");
	}
	else
	{
		out.appendf("wifi: %s %s down %s up %s session down %s up %s\n",
			s.wifi_name(), s.wifi_ip_len == 0 ? "--" : s.wifi_ip(),
			format_rate(s.wifi_down), format_rate(s.wifi_up),
			format_bytes(s.wifi_sess_down), format_bytes(s.wifi_sess_up));
	}
	out.appendf("disk: read %s write %s session read %s write %s\n",
		format_rate(s.disk_read), format_rate(s.disk_write),
		format_bytes(s.disk_sess_read), format_bytes(s.disk_sess_write));
	out.appendf("root_statvfs: used %s / %s available %s\n",
		format_bytes(s.root_used), format_bytes(s.root_total), format_bytes(s.root_avail));
	out.appendf("temperature: cpu_p %s cpu_e %s gpu %s soc_die %s pmu2_die %s ssd %s\n",
		format_temp_x10(s.temp_p, true), format_temp_x10(s.temp_e, true),
		format_temp_x10(s.temp_gpu, true), format_temp_x10(s.temp_soc, true),
		format_temp_x10(s.temp_pmu2, true), format_temp_x10(s.temp_ssd, true));
	if (s.fan_rpm < 0)
	{
		out.append_string("fan: --\n");
	}
	else if (s.fan_max > 0)
	{
		out.appendf("fan: %d / %d RPM\n", s.fan_rpm, s.fan_max);
	}
	else
	{
		out.appendf("fan: %d RPM\n", s.fan_rpm);
	}
	out.appendf("power: system %s adapter %s\n",
		format_watts_mw(s.power_system), format_watts_mw(s.power_adapter));
	out.appendf("soc_power: package %s cpu %s gpu %s ane %s dram %s dcs %s\n",
		format_watts_mw(s.soc_package), format_watts_mw(s.soc_cpu),
		format_watts_mw(s.soc_gpu), format_watts_mw(s.soc_ane),
		format_watts_mw(s.soc_dram), format_watts_mw(s.soc_dcs));
	String smart_st = s.smart_status_ok < 0 ? "--" : (s.smart_status_ok == 1 ? "OK" : "WARNING");
	out.appendf("smart: status %s model %s wear_remaining %s percentage_used %s spare %s spare_threshold %s media_errors %s written %s read %s temperature %s\n",
		smart_st,
		s.smart_model_len == 0 ? "--" : s.smart_model(),
		s.smart_wear_remaining < 0 ? "--" : string::tformat("%d%%", s.smart_wear_remaining),
		s.smart_percentage_used < 0 ? "--" : string::tformat("%d%%", s.smart_percentage_used),
		s.smart_spare < 0 ? "--" : string::tformat("%d%%", s.smart_spare),
		s.smart_spare_threshold < 0 ? "--" : string::tformat("%d%%", s.smart_spare_threshold),
		s.smart_media_errors < 0 ? "--" : string::tformat("%d", s.smart_media_errors),
		format_tb_x100(s.smart_written_tb_x100),
		format_tb_x100(s.smart_read_tb_x100),
		format_temp_x10(s.smart_temp_c_x10, true));
	return out.str_view();
}

fn String snapshot_json(Snapshot* s)
{
	DString out = dstring::temp_with_capacity(2048);
	out.appendf("{\"logical_cpus\":%s,\"uptime_seconds\":%s,\"load_average\":[%s,%s,%s],\"cpu_percent\":%s,\"cpu_p_percent\":%s,\"cpu_e_percent\":%s,\"cpu_cores\":[",
		json_i64(s.cpus), json_i64(s.uptime),
		json_x100(s.load_1m_x100), json_x100(s.load_5m_x100), json_x100(s.load_15m_x100),
		json_x10(s.cpu_x10), json_x10(s.cpu_p_x10), json_x10(s.cpu_e_x10));
	for (usz i = 0; i < s.core_count; i++)
	{
		if (i > 0) out.append_char(',');
		String ks = s.core_kinds[i] == CORE_P ? "\"P\"" : (s.core_kinds[i] == CORE_E ? "\"E\"" : "null");
		out.appendf("{\"id\":%d,\"kind\":%s,\"percent\":%s}", s.core_slots[i], ks, json_x10(s.core_pcts[i]));
	}
	out.appendf("],\"gpu_percent\":%s,\"gpu_renderer_percent\":%s,\"gpu_tiler_percent\":%s,\"gpu_memory_in_use_bytes\":%s,\"memory_total_bytes\":%s,\"memory_used_bytes\":%s,\"memory_app_bytes\":%s,\"memory_wired_bytes\":%s,\"memory_compressed_bytes\":%s,\"memory_cache_bytes\":%s,\"memory_free_bytes\":%s,\"network_down_bps\":%s,\"network_up_bps\":%s,\"network_session_down_bytes\":%s,\"network_session_up_bytes\":%s,\"ethernet\":{\"interface\":",
		json_x10(s.gpu_x10), json_x10(s.gpu_renderer_x10), json_x10(s.gpu_tiler_x10),
		json_i64(s.gpu_mem_in_use), json_i64(s.total_memory),
		json_i64(s.mem_used), json_i64(s.mem_app), json_i64(s.mem_wired),
		json_i64(s.mem_compressed), json_i64(s.mem_cache), json_i64(s.mem_free),
		json_i64(s.net_down), json_i64(s.net_up), json_i64(s.net_sess_down), json_i64(s.net_sess_up));
	append_json_str(&out, s.eth_name());
	out.append_string(",\"ipv4\":");
	append_json_str(&out, s.eth_ip());
	out.appendf(",\"down_bps\":%s,\"up_bps\":%s},\"wifi\":{\"interface\":",
		json_i64(s.eth_down), json_i64(s.eth_up));
	append_json_str(&out, s.wifi_name());
	out.append_string(",\"ipv4\":");
	append_json_str(&out, s.wifi_ip());
	out.appendf(",\"down_bps\":%s,\"up_bps\":%s},\"disk_read_bps\":%s,\"disk_write_bps\":%s,\"disk_session_read_bytes\":%s,\"disk_session_write_bytes\":%s,\"root_statvfs_total_bytes\":%s,\"root_statvfs_used_bytes\":%s,\"root_statvfs_available_bytes\":%s,\"temperature_c\":{\"cpu_p\":%s,\"cpu_e\":%s,\"gpu\":%s,\"soc_die\":%s,\"pmu2_die\":%s,\"ssd\":%s},\"fan_rpm\":%s,\"fan_max_rpm\":%s,\"power_mw\":{\"system\":%s,\"adapter\":%s},\"soc_power_mw\":{\"package\":%s,\"cpu\":%s,\"gpu\":%s,\"ane\":%s,\"dram\":%s,\"dcs\":%s},\"smart\":{\"model\":",
		json_i64(s.wifi_down), json_i64(s.wifi_up),
		json_i64(s.disk_read), json_i64(s.disk_write),
		json_i64(s.disk_sess_read), json_i64(s.disk_sess_write),
		json_i64(s.root_total), json_i64(s.root_used), json_i64(s.root_avail),
		json_x10(s.temp_p), json_x10(s.temp_e), json_x10(s.temp_gpu),
		json_x10(s.temp_soc), json_x10(s.temp_pmu2), json_x10(s.temp_ssd),
		json_i64(s.fan_rpm), json_i64(s.fan_max),
		json_i64(s.power_system), json_i64(s.power_adapter),
		json_i64(s.soc_package), json_i64(s.soc_cpu), json_i64(s.soc_gpu),
		json_i64(s.soc_ane), json_i64(s.soc_dram), json_i64(s.soc_dcs));
	append_json_str(&out, s.smart_model());
	String ok_s = s.smart_status_ok < 0 ? "null" : (s.smart_status_ok == 1 ? "true" : "false");
	out.appendf(",\"status_ok\":%s,\"critical_warning\":%s,\"percentage_used\":%s,\"wear_remaining_percent\":%s,\"available_spare_percent\":%s,\"available_spare_threshold_percent\":%s,\"media_errors\":%s,\"written_tb_x100\":%s,\"read_tb_x100\":%s,\"temperature_c\":%s,\"power_cycles\":%s,\"power_on_hours\":%s}}\n",
		ok_s, json_i64(s.smart_critical_warning), json_i64(s.smart_percentage_used),
		json_i64(s.smart_wear_remaining), json_i64(s.smart_spare), json_i64(s.smart_spare_threshold),
		json_i64(s.smart_media_errors), json_i64(s.smart_written_tb_x100), json_i64(s.smart_read_tb_x100),
		json_x10(s.smart_temp_c_x10), json_i64(s.smart_power_cycles), json_i64(s.smart_power_on_hours));
	return out.str_view();
}
