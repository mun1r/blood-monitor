module m4_monitor_test;
import m4_monitor;

fn void test_formatters() @test
{
	assert(m4_monitor::format_bytes(-1) == "--");
	assert(m4_monitor::format_bytes(542) == "542 B");
	assert(m4_monitor::format_bytes(1536) == "1.5 KiB");
	assert(m4_monitor::format_rate(542) == "542 B/s");
	assert(m4_monitor::format_rate(10240) == "10.0 KiB/s");
	assert(m4_monitor::format_percent_x10(-1) == "--");
	assert(m4_monitor::format_percent_x10(123) == "12.3%");
	assert(m4_monitor::format_x100(5) == "0.05");
	assert(m4_monitor::format_loadavg(176, 160, 146) == "1.76 1.60 1.46");
	assert(m4_monitor::format_watts_mw(3800) == "3.80 W");
	assert(m4_monitor::format_tb_x100(123) == "1.23 TB");
	assert(m4_monitor::uptime_str(90061) == "1d 1h 1m");
}

fn void test_bars_and_sparklines() @test
{
	assert(m4_monitor::bar_filled(500, 4, false) == "██");
	assert(m4_monitor::bar_empty(500, 4, false) == "──");
	assert(m4_monitor::bar_filled(125, 4, false) == "▌");
	assert(m4_monitor::bar_empty(125, 4, false) == "───");
	assert(m4_monitor::bar_filled(10, 10, false) == "▏");
	assert(m4_monitor::bar_empty(10, 10, false) == "─────────");
	assert(m4_monitor::spark_block(" .:-=+*#@", 60, false) == " ▁▂▃▄▅▆▇█");
	assert(m4_monitor::spark_block(" .:-=+*#@", 4, false) == "▅▆▇█");
}

fn void test_cli_and_keys() @test
{
	assert(m4_monitor::parse_interval_s("1") == 1);
	assert(m4_monitor::parse_interval_s("10") == 10);
	assert(m4_monitor::parse_interval_s("0") == -1);
	assert(m4_monitor::parse_interval_s("11") == -1);
	assert(m4_monitor::parse_interval_s("abc") == -1);

	TuiState s;
	s.interval_s = 2;
	assert(m4_monitor::handle_key_byte(&s, 'q') == 2);
	assert(m4_monitor::handle_key_byte(&s, 3) == 2);
	assert(m4_monitor::handle_key_byte(&s, ' ') == 1);
	assert(s.paused == true);
	assert(m4_monitor::handle_key_byte(&s, 'p') == 1);
	assert(s.paused == false);
	assert(m4_monitor::arg_action("--compact") == 16);
	assert(m4_monitor::arg_action("-c") == 16);
	assert(m4_monitor::handle_key_byte(&s, 'c') == 1);
	assert(s.compact == true);
	assert(m4_monitor::handle_key_byte(&s, 'C') == 1);
	assert(s.compact == false);
	assert(m4_monitor::handle_key_byte(&s, '-') == 1);
	assert(s.interval_s == 1);
	assert(m4_monitor::handle_key_byte(&s, '-') == 0);
	assert(m4_monitor::handle_key_byte(&s, '+') == 1);
	assert(s.interval_s == 2);
}

fn void test_snapshot_json_escapes_and_nulls() @test
{
	Snapshot s = m4_monitor::snapshot_empty();
	s.cpus = 10;
	s.uptime = 60;
	s.total_memory = 17179869184;
	s.load_1m_x100 = 176;
	s.load_5m_x100 = 160;
	s.load_15m_x100 = 146;
	String mdl = "APPLE \"SSD\"\\M4";
	for (usz i = 0; i < mdl.len; i++) s.smart_model_buf[i] = mdl[i];
	s.smart_model_len = mdl.len;

	String js = m4_monitor::snapshot_json(&s);
	assert(js.contains("\"logical_cpus\":10"));
	assert(js.contains("\"load_average\":[1.76,1.60,1.46]"));
	assert(js.contains("\"cpu_percent\":null"));
	assert(js.contains("\"model\":\"APPLE \\\"SSD\\\"\\\\M4\""));
}

fn void test_render_frame_smoke() @test
{
	TuiState s;
	s.snap = m4_monitor::snapshot_empty();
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

	String f = m4_monitor::render_frame(&s, 120, 30);
	assert(f.contains("M4 Monitor"));
	assert(f.contains("load 1.86 1.68 1.66"));
	assert(f.contains("Total "));
	assert(f.contains("I/O  read "));
	assert(f.contains("Storage "));
	assert(f.contains("Life "));
	assert(f.contains("wear ") == false);
	assert(f.contains("P-Core  "));
	assert(f.contains("SoC Die "));
	assert(f.contains("scale 0–100 °C"));
	assert(f.contains("bars: share of SoC"));
	assert(f.contains("compact"));
	assert(f.contains("refresh 2s"));
	// Count rendered rows (newlines + 1): must fit inside 30 rows with zero scroll!
	long nl30 = 0;
	foreach (char c : f) { if (c == '\n') nl30++; }
	assert(nl30 + 1 <= 30);

	// Also verify 120x31 with --diag fits without scrolling
	s.diag = true;
	String f31 = m4_monitor::render_frame(&s, 120, 31);
	long nl31 = 0;
	foreach (char c : f31) { if (c == '\n') nl31++; }
	assert(nl31 + 1 <= 31);
	s.diag = false;

	// Explicit compact mode
	s.compact = true;
	String cf = m4_monitor::render_frame(&s, 80, 14);
	assert(cf.contains("M4 Monitor"));
	assert(cf.contains("CPU   "));
	assert(cf.contains("GPU   "));
	assert(cf.contains("Mem   "));
	assert(cf.contains("Store "));
	assert(cf.contains("Net   "));
	assert(cf.contains("Total "));
	assert(cf.contains("Therm "));
	assert(cf.contains("· GPU "));
	assert(cf.contains("Power "));
	assert(cf.contains("SMART "));
	assert(cf.contains("· Life "));
	assert(cf.contains("· W "));
	assert(cf.contains("wear ") == false);
	assert(cf.contains("full"));

	// Auto-compact when terminal height < 24 or width < 56 (36x12 & 48x14 split panes)
	s.compact = false;
	String af = m4_monitor::render_frame(&s, 120, 16);
	assert(af.contains("Therm "));
	assert(af.contains("full"));
	String narrow36 = m4_monitor::render_frame(&s, 36, 12);
	assert(narrow36.contains("M4 Monitor"));
	assert(narrow36.contains("Store "));
	String narrow48 = m4_monitor::render_frame(&s, 48, 14);
	assert(narrow48.contains("M4 Monitor"));
	assert(narrow48.contains("SMART "));
}
