module m4_monitor_test;
import m4_monitor;

fn void test_formatters() @test
{
	assert(m4_monitor::format_bytes(-1) == "--");
	assert(m4_monitor::format_bytes(542) == "542 B");
	assert(m4_monitor::format_bytes(1536) == "1.5 KiB");
	assert(m4_monitor::format_bytes(1099511627776) == "1.0 TiB");
	assert(m4_monitor::format_rate(542) == "542 B/s");
	assert(m4_monitor::format_rate(1536) == "1.5 KiB/s");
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
	// Unavailable bar track must differ from a real 0%.
	assert(m4_monitor::bar_track(-1, 4, false) == "┄┄┄┄");
	assert(m4_monitor::bar_track(0, 4, false) == "────");
	assert(m4_monitor::bar_track(-1, 4, true) == "????");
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
	assert(m4_monitor::handle_key_byte(&s, 'q') == KeyAction.QUIT);
	assert(m4_monitor::handle_key_byte(&s, 3) == KeyAction.QUIT);
	assert(m4_monitor::handle_key_byte(&s, ' ') == KeyAction.REDRAW);
	assert(s.paused == true);
	assert(m4_monitor::handle_key_byte(&s, 'p') == KeyAction.REDRAW);
	assert(s.paused == false);
	assert(m4_monitor::arg_action("--compact") == CliAction.COMPACT);
	assert(m4_monitor::arg_action("-c") == CliAction.COMPACT);
	assert(m4_monitor::arg_action("--tui-no-net") == CliAction.TUI_NO_NET);
	assert(m4_monitor::arg_action("--unknown-flag") == CliAction.UNKNOWN);
	assert(m4_monitor::handle_key_byte(&s, 'c') == KeyAction.REDRAW);
	assert(s.compact == true);
	assert(m4_monitor::handle_key_byte(&s, 'C') == KeyAction.REDRAW);
	assert(s.compact == false);
	assert(m4_monitor::handle_key_byte(&s, '-') == KeyAction.REDRAW);
	assert(s.interval_s == 1);
	assert(m4_monitor::handle_key_byte(&s, '-') == KeyAction.NOOP);
	assert(m4_monitor::handle_key_byte(&s, '+') == KeyAction.REDRAW);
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
	assert(f.contains("6m "));
	assert(f.contains("compact"));
	assert(f.contains("refresh 2s · therm/power 6s"));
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
	assert(cf.contains("· mem "));
	assert(cf.contains("Memory"));
	assert(cf.contains("Network"));
	assert(cf.contains("Disk"));
	assert(cf.contains("Thermal"));
	assert(cf.contains("· GPU "));
	assert(cf.contains("Power "));
	assert(cf.contains("SMART "));
	assert(cf.contains("· Life "));
	assert(cf.contains("written"));
	assert(cf.contains("wear ") == false);
	assert(cf.contains("°C") == false);
	assert(cf.contains("full"));

	// Auto-compact when terminal height < 24 or width < 56 (36x12 & 48x14 split panes)
	s.compact = false;
	String af = m4_monitor::render_frame(&s, 120, 16);
	assert(af.contains("Thermal"));
	assert(af.contains("full"));
	String narrow36 = m4_monitor::render_frame(&s, 36, 12);
	assert(narrow36.contains("M4 Monitor"));
	assert(narrow36.contains("Disk"));
	String narrow48 = m4_monitor::render_frame(&s, 48, 14);
	assert(narrow48.contains("M4 Monitor"));
	assert(narrow48.contains("SMART "));
}

fn long max_line_cols(String frame)
{
	long best = 0;
	long cols = 0;
	bool esc = false;
	foreach (char c : frame)
	{
		if (esc)
		{
			if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z')) esc = false;
			continue;
		}
		if (c == '\x1b') { esc = true; continue; }
		if (c == '\n') { if (cols > best) best = cols; cols = 0; continue; }
		if (c == '\r') continue;
		if ((c & 0xC0) != 0x80) cols++;
	}
	if (cols > best) best = cols;
	return best;
}

fn void test_layout_fit_and_toggle() @test
{
	TuiState s;
	s.snap = m4_monitor::snapshot_empty();
	s.snap.cpus = 10;
	s.snap.cpu_x10 = 500;
	s.snap.mem_used = 8589934592;
	s.snap.total_memory = 17179869184;
	s.snap.root_used = 107374182400;
	s.snap.root_total = 245107195904;
	s.interval_s = 2;
	s.color = false;
	s.ascii = true;

	// One-column full at 80x24 must auto-compact instead of scrolling.
	assert(m4_monitor::auto_compact_needed(80, 24, false) == true);
	assert(m4_monitor::auto_compact_needed(80, 30, false) == false);
	assert(m4_monitor::auto_compact_needed(120, 24, false) == false);
	String f = m4_monitor::render_frame(&s, 80, 24);
	long nl = 0;
	foreach (char c : f) { if (c == '\n') nl++; }
	assert(nl + 1 <= 24);
	assert(f.contains("Thermal"));
	// ASCII / NO_COLOR render: no unicode bar glyphs, unavailable = '?'.
	assert(f.contains("█") == false);
	assert(f.contains("?"));

	// 'c' under auto-compact toggles cleanly every press without sticking.
	assert(m4_monitor::handle_key_byte(&s, 'c') == KeyAction.REDRAW);
	assert(s.force_full == true);
	assert(s.compact == false);
	String full = m4_monitor::render_frame(&s, 80, 24);
	assert(full.contains("Memory"));
	assert(m4_monitor::handle_key_byte(&s, 'c') == KeyAction.REDRAW);
	assert(s.force_full == false);
	assert(s.compact == false);
	// 3rd press goes straight back to full (no dead press).
	assert(m4_monitor::handle_key_byte(&s, 'c') == KeyAction.REDRAW);
	assert(s.force_full == true);
	// Return to auto-compact, then resize larger -> restores full.
	assert(m4_monitor::handle_key_byte(&s, 'c') == KeyAction.REDRAW);
	assert(s.force_full == false && s.compact == false);
	String wide_full = m4_monitor::render_frame(&s, 120, 31);
	assert(wide_full.contains("compact"));

	// 100-col paused full header must never overflow 100 columns.
	s.paused = true;
	s.snap.uptime = 12 * 86400 + 10 * 3600 + 30 * 60;
	s.snap.load_1m_x100 = 154;
	s.snap.load_5m_x100 = 159;
	s.snap.load_15m_x100 = 164;
	String w100 = m4_monitor::render_frame(&s, 100, 30);
	assert(max_line_cols(w100) <= 100);
	s.paused = false;

	// Compact footer falls back to short refresh label in 64-col pane.
	String n64 = m4_monitor::render_frame(&s, 64, 14);
	assert(max_line_cols(n64) <= 64);
	assert(n64.contains("refresh 2s"));

	// Narrow widths: no line exceeds the terminal, numbers not cut.
	s.compact = false;
	String n36 = m4_monitor::render_frame(&s, 36, 12);
	assert(max_line_cols(n36) <= 36);
	String n48 = m4_monitor::render_frame(&s, 48, 14);
	assert(max_line_cols(n48) <= 48);
	String n50 = m4_monitor::render_frame(&s, 50, 20);
	assert(max_line_cols(n50) <= 50);
}

fn void test_json_nulls_and_version() @test
{
	Snapshot s = m4_monitor::snapshot_empty();
	s.cpus = -1;
	s.uptime = -1;
	s.total_memory = -1;
	String js = m4_monitor::snapshot_json(&s);
	assert(js.contains("\"logical_cpus\":null"));
	assert(js.contains("\"uptime_seconds\":null"));
	assert(js.contains("\"memory_total_bytes\":null"));
	assert(m4_monitor::version_text() == "m4-monitor 0.9.0 (C3 0.8.7)\n");
}
