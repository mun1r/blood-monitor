module m4_monitor;
import std::io;
import std::os::env;
import std::core::dstring;

// ---- C terminal helper bindings (csource/term.c) ----
extern fn long term_is_tty();
extern fn long term_enter_raw();
extern fn void term_leave_raw();
extern fn void term_get_size(long* cols, long* rows);
extern fn long term_resized();
extern fn long term_interrupted();
extern fn long term_poll_key(long timeout_ms);
extern fn void term_write_all(char* data, long len);

// ---- Tokyo Night palette (high-legibility secondary text) ----
const uint INK_BORDER = 0x5c668a;
const uint INK_TRACK  = 0x4c536e;
const uint INK_KEY    = 0xd5dcf5;
const uint INK_TEXT   = 0xd5dcf5;
const uint INK_MUTED  = 0x9aa5ce;
const uint INK_LIVE   = 0x9ece6a;
const uint INK_CPU    = 0x7aa2f7;
const uint INK_ECORE  = 0x7dcfff;
const uint INK_MEM    = 0xbb9af7;
const uint INK_NET    = 0x9ece6a;
const uint INK_NET_UP = 0x73daca;
const uint INK_DISK   = 0x2ac3de;
const uint INK_THERM  = 0xff9e64;
const uint INK_POWER  = 0xd4a017;
const uint INK_GPU    = 0xf48fb1;
const uint INK_AMBER  = 0xe0af68;
const uint INK_RED    = 0xf7768e;

struct TuiState
{
	Snapshot snap;
	History history;
	History gpu_history;
	History net_history;
	History power_history;
	ulong ticks;
	int mode;
	long interval_s;
	bool paused;
	bool compact;
	bool force_full;
	long view_w;
	long view_h;
	long last_therm_seq;
	bool diag;
	bool ascii;
	bool color;
	long net_ms;
	long disk_ms;
	long therm_ms;
	long gpu_ms;
	long smart_ms;
	long classify_count;
	long ip_count;
	long wake_count;
	ulong skipped;
	long last_refresh_ms;
}

fn long utf8_cols(String s)
{
	long n = 0;
	foreach (char c : s)
	{
		if ((c & 0xC0) != 0x80) n++;
	}
	return n;
}

fn String utf8_take_cols(String s, long max_cols)
{
	if (max_cols <= 0) return "";
	long cols = 0;
	usz i = 0;
	while (i < s.len)
	{
		if ((s[i] & 0xC0) != 0x80)
		{
			if (cols >= max_cols) break;
			cols++;
		}
		i++;
	}
	return s[:i];
}

fn long permille_of(long part, long total)
{
	if (part < 0 || total <= 0) return -1;
	long p = part * 1000 / total;
	return p > 1000 ? 1000 : p;
}

fn uint storage_hex(long permille)
{
	if (permille >= 900) return INK_RED;
	if (permille >= 750) return INK_AMBER;
	return INK_DISK;
}

fn uint temp_hex(long x10)
{
	if (x10 >= 850) return INK_RED;
	if (x10 >= 700) return INK_AMBER;
	return INK_THERM;
}

fn String pad_left(String text, long width)
{
	long n = utf8_cols(text);
	if (n >= width) return text;
	DString out = dstring::temp_with_capacity((sz)(text.len + (usz)(width - n)));
	out.append_char_repeat(' ', (sz)(width - n));
	out.append_string(text);
	return out.str_view();
}

fn String pad_right(String text, long width)
{
	long n = utf8_cols(text);
	if (n >= width) return text;
	DString out = dstring::temp_with_capacity((sz)(text.len + (usz)(width - n)));
	out.append_string(text);
	out.append_char_repeat(' ', (sz)(width - n));
	return out.str_view();
}

fn String eighth_block(long rem)
{
	switch (rem)
	{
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

fn String bar_filled(long permille, long width, bool ascii)
{
	long w = width < 1 ? 1 : width;
	if (permille <= 0) return "";
	DString out = dstring::temp_with_capacity((sz)(w * 4));
	if (ascii)
	{
		long filled = permille > 1000 ? w : (permille * w + 500) / 1000;
		out.append_char_repeat('#', (sz)filled);
		return out.str_view();
	}
	long total_units = w * 8;
	long raw = permille >= 1000 ? total_units : (permille * total_units + 500) / 1000;
	long units = raw == 0 ? 1 : raw;
	long full = units / 8;
	long rem = units % 8;
	out.append_string_repeat("█", (sz)full);
	if (rem > 0) out.append_string(eighth_block(rem));
	return out.str_view();
}

fn String bar_empty(long permille, long width, bool ascii)
{
	long w = width < 1 ? 1 : width;
	long used = 0;
	if (permille > 0)
	{
		if (ascii)
		{
			used = permille > 1000 ? w : (permille * w + 500) / 1000;
		}
		else
		{
			long total_units = w * 8;
			long raw = permille >= 1000 ? total_units : (permille * total_units + 500) / 1000;
			long units = raw == 0 ? 1 : raw;
			long full = units / 8;
			used = (units % 8 > 0) ? full + 1 : full;
		}
	}
	long rem = w > used ? w - used : 0;
	DString out = dstring::temp_with_capacity((sz)(rem * 4));
	out.append_string_repeat(ascii ? "-" : "─", (sz)rem);
	return out.str_view();
}

/* Unavailable track: visually distinct from a real 0% (hollow dashes
 * or '?'), so '--' never reads as an empty-but-measured bar. */
fn String bar_track(long permille, long width, bool ascii)
{
	if (permille >= 0) return bar_empty(permille, width, ascii);
	long w = width < 1 ? 1 : width;
	DString out = dstring::temp_with_capacity((sz)(w * 4));
	out.append_string_repeat(ascii ? "?" : "┄", (sz)w);
	return out.str_view();
}

fn void Line.bar(&self, TuiState* s, long permille, uint hex, long bar_w)
{
	if (permille >= 0) self.acc(s, hex, false, bar_filled(permille, bar_w, s.ascii));
	self.trk(s, bar_track(permille, bar_w, s.ascii));
}

fn String spark_block(String history, long width, bool ascii)
{
	long w = width < 1 ? 1 : width;
	long n = (long)history.len;
	long start = n > w ? n - w : 0;
	DString out = dstring::temp_with_capacity((sz)(w * 4));
	for (long i = start; i < n; i++)
	{
		char c = history[i];
		if (ascii) { out.append_char(c); continue; }
		switch (c)
		{
			case '.': out.append_string("▁");
			case ':': out.append_string("▂");
			case '-': out.append_string("▃");
			case '=': out.append_string("▄");
			case '+': out.append_string("▅");
			case '*': out.append_string("▆");
			case '#': out.append_string("▇");
			case '@': out.append_string("█");
			default:  out.append_char(' ');
		}
	}
	return out.str_view();
}

// ---- Styled line builder with exact column width tracking & optional clamping ----
struct Line
{
	DString buf;
	long cols;
	long max_cols;
}

fn Line line_new()
{
	return { .buf = dstring::temp_with_capacity(256), .cols = 0, .max_cols = 0 };
}

fn Line line_bounded(long max_cols)
{
	return { .buf = dstring::temp_with_capacity(256), .cols = 0, .max_cols = max_cols };
}

fn void Line.span(&self, bool color, uint hex, bool bold, bool dim, String text)
{
	if (text.len == 0) return;
	String slice = text;
	if (self.max_cols > 0)
	{
		long rem = self.max_cols - self.cols;
		if (rem <= 0) return;
		if (utf8_cols(slice) > rem)
		{
			/* Never cut a number in half: a span carrying digits is
			 * dropped whole when it does not fit (narrow widths). */
			bool has_digit = false;
			foreach (char c : slice) { if (c >= '0' && c <= '9') has_digit = true; }
			if (has_digit && self.cols > 0) return;
			slice = utf8_take_cols(slice, rem);
		}
		if (slice.len == 0) return;
	}
	if (color)
	{
		uint r = (hex >> 16) & 0xFF;
		uint g = (hex >> 8) & 0xFF;
		uint b = hex & 0xFF;
		if (bold)
		{
			self.buf.appendf("\x1b[1;38;2;%d;%d;%dm%s\x1b[0m", r, g, b, slice);
		}
		else
		{
			self.buf.appendf("\x1b[38;2;%d;%d;%dm%s\x1b[0m", r, g, b, slice);
		}
	}
	else if (bold)
	{
		self.buf.appendf("\x1b[1m%s\x1b[0m", slice);
	}
	else if (dim)
	{
		self.buf.appendf("\x1b[2m%s\x1b[0m", slice);
	}
	else
	{
		self.buf.append_string(slice);
	}
	self.cols += utf8_cols(slice);
}

fn void Line.dim(&self, TuiState* s, String text) => self.span(s.color, INK_MUTED, false, true, text);
fn void Line.val(&self, TuiState* s, String text) => self.span(s.color, INK_TEXT, false, false, text);
fn void Line.pri(&self, TuiState* s, String text) => self.span(s.color, INK_TEXT, true, false, text);
fn void Line.trk(&self, TuiState* s, String text) => self.span(s.color, INK_TRACK, false, true, text);
fn void Line.acc(&self, TuiState* s, uint hex, bool bold, String text) => self.span(s.color, hex, bold, false, text);

struct Panel
{
	String title;
	String note;
	uint title_hex;
	Line[16] rows;
	usz count;
}

fn Panel panel_new(String title, String note, uint hex)
{
	Panel p;
	p.title = title;
	p.note = note;
	p.title_hex = hex;
	return p;
}

fn void Panel.add(&self, Line l)
{
	if (self.count < 16) self.rows[self.count++] = l;
}

fn Line bar_line(TuiState* s, String label, long permille, uint hex, String value, long bar_w)
{
	Line l = line_new();
	if (label.len > 0) l.dim(s, label);
	l.bar(s, permille, hex, bar_w);
	l.pri(s, string::tformat(" %s", value));
	return l;
}

fn Line spark_line(TuiState* s, History* h, uint hex, long inner_w, long sample_s, String tag)
{
	String label = string::tformat("%dm%s ", sample_s, tag);
	long avail = inner_w - utf8_cols(label) - 1;
	long spark_w = avail > 4 ? avail : 4;
	String spark = spark_block(h.view(), spark_w, s.ascii);
	long have = (long)h.len;
	long missing = have < spark_w ? spark_w - have : 0;
	DString base = dstring::temp_with_capacity((sz)(missing * 3));
	base.append_string_repeat(s.ascii ? "." : "·", (sz)missing);

	Line l = line_bounded(inner_w);
	l.dim(s, label);
	if (missing > 0) l.trk(s, base.str_view());
	l.acc(s, hex, false, spark);
	return l;
}

fn String core_pct_short(long x10)
{
	if (x10 < 0) return "  --";
	long pct = (x10 + 5) / 10;
	return pad_left(string::tformat("%d%%", pct), 4);
}

fn uint core_hex(char k) => k == CORE_E ? INK_ECORE : INK_CPU;

fn Panel build_cpu(TuiState* s, bool detailed, bool tall, long inner_w)
{
	Panel p = panel_new("CPU", "", INK_CPU);

	String cpu = pad_left(format_percent_x10(s.snap.cpu_x10), 5);
	String suffix = (s.snap.p_cores > 0 || s.snap.e_cores > 0)
		? string::tformat("%s  P:%s E:%s", cpu,
			pad_left(format_percent_x10(s.snap.cpu_p_x10), 5),
			pad_left(format_percent_x10(s.snap.cpu_e_x10), 5))
		: string::tformat("%s  (%d CPUs)", cpu, s.snap.cpus);
	long bar_w = inner_w > 28 ? inner_w - 28 : 8;
	p.add(bar_line(s, "", s.snap.cpu_x10, INK_CPU, suffix, bar_w));

	usz n = s.snap.core_count;
	if (detailed && n > 0)
	{
		if (tall)
		{
			usz half = (n + 1) / 2;
			long mw = inner_w > 24 ? (inner_w - 20) / 2 : 4;
			long cw = mw < 3 ? 3 : (mw > 12 ? 12 : mw);
			for (usz r = 0; r < half; r++)
			{
				Line l = line_new();
				uint lh = core_hex(s.snap.core_kinds[r]);
				String lt = s.snap.core_slots[r] < 10 ? string::tformat("%s%d  ", core_kind_tag(s.snap.core_kinds[r]), s.snap.core_slots[r])
					: string::tformat("%s%d ", core_kind_tag(s.snap.core_kinds[r]), s.snap.core_slots[r]);
				l.acc(s, lh, true, lt);
				l.bar(s, s.snap.core_pcts[r], lh, cw);
				l.acc(s, lh, false, string::tformat(" %s", core_pct_short(s.snap.core_pcts[r])));
				usz ri = r + half;
				if (ri < n)
				{
					uint rh = core_hex(s.snap.core_kinds[ri]);
					String rt = s.snap.core_slots[ri] < 10 ? string::tformat("  %s%d  ", core_kind_tag(s.snap.core_kinds[ri]), s.snap.core_slots[ri])
						: string::tformat("  %s%d ", core_kind_tag(s.snap.core_kinds[ri]), s.snap.core_slots[ri]);
					l.acc(s, rh, true, rt);
					l.bar(s, s.snap.core_pcts[ri], rh, cw);
					l.acc(s, rh, false, string::tformat(" %s", core_pct_short(s.snap.core_pcts[ri])));
				}
				p.add(l);
			}
		}
		else
		{
			usz split = (n + 1) / 2;
			for (int row = 0; row < 2; row++)
			{
				usz a = row == 0 ? 0 : split;
				usz b = row == 0 ? split : n;
				if (a >= b) continue;
				Line l = line_new();
				for (usz i = a; i < b; i++)
				{
					if (i > a) l.dim(s, " ");
					uint h = core_hex(s.snap.core_kinds[i]);
					l.acc(s, h, true, string::tformat("%s%d", core_kind_tag(s.snap.core_kinds[i]), s.snap.core_slots[i]));
					l.dim(s, ":");
					if (s.snap.core_pcts[i] >= 750) { l.acc(s, h, true, core_pct_short(s.snap.core_pcts[i])); }
					else { l.val(s, core_pct_short(s.snap.core_pcts[i])); }
				}
				p.add(l);
			}
		}
	}
	if (detailed) p.add(spark_line(s, &s.history, INK_CPU, inner_w, s.interval_s, ""));
	return p;
}

fn Panel build_gpu(TuiState* s, bool detailed, long inner_w)
{
	String note = s.snap.gpu_mem_in_use >= 0 ? string::tformat("mem %s", format_bytes(s.snap.gpu_mem_in_use)) : "";
	Panel p = panel_new("GPU", note, INK_GPU);

	String gpu = pad_left(format_percent_x10(s.snap.gpu_x10), 5);
	bool has_rt = s.snap.gpu_renderer_x10 >= 0 || s.snap.gpu_tiler_x10 >= 0;
	String suffix = has_rt
		? string::tformat("%s  R:%s T:%s", gpu,
			pad_left(format_percent_x10(s.snap.gpu_renderer_x10), 5),
			pad_left(format_percent_x10(s.snap.gpu_tiler_x10), 5))
		: gpu;
	long bar_w = has_rt ? (inner_w > 28 ? inner_w - 28 : 8) : (inner_w > 22 ? inner_w - 22 : 8);
	p.add(bar_line(s, "", s.snap.gpu_x10, INK_GPU, suffix, bar_w));
	if (detailed) p.add(spark_line(s, &s.gpu_history, INK_GPU, inner_w, s.interval_s, ""));
	return p;
}

fn Panel build_memory(TuiState* s, bool detailed, long inner_w)
{
	Panel p = panel_new("Memory", "", INK_MEM);
	long pm = permille_of(s.snap.mem_used, s.snap.total_memory);
	String val = string::tformat("%s / %s", format_bytes(s.snap.mem_used), format_bytes(s.snap.total_memory));
	p.add(bar_line(s, "", pm, INK_MEM, val, inner_w > 22 ? inner_w - 22 : 8));

	Line l1 = line_bounded(inner_w);
	l1.dim(s, "app "); l1.val(s, format_bytes(s.snap.mem_app));
	l1.dim(s, "  wired "); l1.val(s, format_bytes(s.snap.mem_wired));
	l1.dim(s, inner_w < 48 ? "  comp " : "  compressed "); l1.val(s, format_bytes(s.snap.mem_compressed));
	p.add(l1);
	if (detailed)
	{
		Line l2 = line_bounded(inner_w);
		l2.dim(s, "cache "); l2.val(s, format_bytes(s.snap.mem_cache));
		l2.dim(s, "  free "); l2.val(s, format_bytes(s.snap.mem_free));
		p.add(l2);
	}
	return p;
}

fn Line iface_line(TuiState* s, String label, String name, String ip, long down, long up, long inner_w)
{
	String dn = s.ascii ? "v" : "↓";
	String up_s = s.ascii ? "^" : "↑";
	Line l = line_bounded(inner_w);
	if (name.len == 0)
	{
		l.dim(s, pad_right(label, 6));
		l.dim(s, "--");
		return l;
	}
	String ipt = ip.len == 0 ? "--" : ip;
	String dr = format_rate(down);
	String ur = format_rate(up);
	if (inner_w >= 56)
	{
		l.dim(s, pad_right(label, 6));
		l.val(s, string::tformat("%s %s", pad_right(name, 4), pad_right(ipt, 15)));
		l.dim(s, string::tformat(" %s ", dn)); l.val(s, pad_left(dr, 10));
		l.dim(s, string::tformat("  %s ", up_s)); l.val(s, pad_left(ur, 10));
	}
	else if (inner_w >= 48)
	{
		l.dim(s, pad_right(label, 6));
		l.val(s, string::tformat("%s %s", pad_right(name, 4), ipt));
		l.dim(s, string::tformat(" %s ", dn)); l.val(s, dr);
		l.dim(s, string::tformat(" %s ", up_s)); l.val(s, ur);
	}
	else
	{
		l.dim(s, string::tformat("%s ", label));
		l.val(s, string::tformat("%s %s", name, ipt));
		l.dim(s, string::tformat(" %s", dn)); l.val(s, dr);
		l.dim(s, string::tformat(" %s", up_s)); l.val(s, ur);
	}
	return l;
}

fn Panel build_network(TuiState* s, bool detailed, long inner_w)
{
	Panel p = panel_new("Network", "", INK_NET);
	String dn = s.ascii ? "v" : "↓";
	String up_s = s.ascii ? "^" : "↑";

	Line l1 = line_bounded(inner_w);
	l1.dim(s, "Total ");
	l1.acc(s, INK_NET, false, string::tformat("%s ", dn));
	l1.pri(s, pad_left(format_rate(s.snap.net_down), 11));
	l1.acc(s, INK_NET_UP, false, string::tformat("  %s ", up_s));
	l1.pri(s, pad_left(format_rate(s.snap.net_up), 11));
	p.add(l1);

	Line l2 = line_bounded(inner_w);
	l2.dim(s, string::tformat("session %s ", dn)); l2.val(s, format_bytes(s.snap.net_sess_down));
	l2.dim(s, string::tformat("  %s ", up_s)); l2.val(s, format_bytes(s.snap.net_sess_up));
	p.add(l2);

	if (detailed) p.add(spark_line(s, &s.net_history, INK_NET, inner_w, s.interval_s, s.ascii ? " v" : " ↓"));
	p.add(iface_line(s, "Eth", s.snap.eth_name(), s.snap.eth_ip(), s.snap.eth_down, s.snap.eth_up, inner_w));
	p.add(iface_line(s, "Wi-Fi", s.snap.wifi_name(), s.snap.wifi_ip(), s.snap.wifi_down, s.snap.wifi_up, inner_w));
	return p;
}

fn Panel build_disk(TuiState* s, bool detailed, long inner_w)
{
	Panel p = panel_new("Disk", "used incl. purgeable", INK_DISK);

	// 1. I/O throughput
	Line l1 = line_bounded(inner_w);
	l1.dim(s, "I/O  read "); l1.pri(s, pad_left(format_rate(s.snap.disk_read), 11));
	l1.dim(s, "  write "); l1.pri(s, pad_left(format_rate(s.snap.disk_write), 11));
	p.add(l1);

	// 2. Storage capacity
	long rpm = permille_of(s.snap.root_used, s.snap.root_total);
	String rval = string::tformat("%s / %s", format_bytes(s.snap.root_used), format_bytes(s.snap.root_total));
	p.add(bar_line(s, "Storage ", rpm, storage_hex(rpm), rval, inner_w > 30 ? inner_w - 30 : 8));

	Line l3 = line_bounded(inner_w);
	l3.dim(s, "avail "); l3.val(s, format_bytes(s.snap.root_avail));
	l3.dim(s, "  session "); l3.val(s, string::tformat("%s / %s", format_bytes(s.snap.disk_sess_read), format_bytes(s.snap.disk_sess_write)));
	p.add(l3);

	// 3. Health (SMART, Life, errors)
	Line l4 = line_bounded(inner_w);
	String st = s.snap.smart_status_ok < 0 ? "--" : (s.snap.smart_status_ok == 1 ? "OK" : "WARNING");
	uint sh = s.snap.smart_status_ok == 0 ? INK_RED : INK_TEXT;
	String life = s.snap.smart_wear_remaining < 0 ? "--" : string::tformat("%d%%", s.snap.smart_wear_remaining);
	String errors = s.snap.smart_media_errors < 0 ? "--" : string::tformat("%d", s.snap.smart_media_errors);
	l4.dim(s, "SMART "); l4.acc(s, sh, s.snap.smart_status_ok == 0, st);
	l4.dim(s, "  Life "); l4.val(s, life);
	l4.dim(s, "  errors "); l4.val(s, errors);
	if (s.snap.smart_model_len > 0) l4.dim(s, string::tformat("  %s", s.snap.smart_model()));
	p.add(l4);

	if (detailed)
	{
		Line l5 = line_bounded(inner_w);
		l5.dim(s, "used "); l5.val(s, s.snap.smart_percentage_used < 0 ? "--" : string::tformat("%d%%", s.snap.smart_percentage_used));
		l5.dim(s, "  spare ");
		String sp = s.snap.smart_spare < 0 ? "--" : string::tformat("%d%%", s.snap.smart_spare);
		String th = s.snap.smart_spare_threshold < 0 ? "--" : string::tformat("%d%%", s.snap.smart_spare_threshold);
		l5.val(s, string::tformat("%s (thr %s)", sp, th));
		p.add(l5);

		// 4. Lifetime statistics (written/read, temperature)
		Line l6 = line_bounded(inner_w);
		l6.dim(s, "written "); l6.val(s, format_tb_x100(s.snap.smart_written_tb_x100));
		l6.dim(s, "  read "); l6.val(s, format_tb_x100(s.snap.smart_read_tb_x100));
		l6.dim(s, "  temp "); l6.val(s, format_temp_x10(s.snap.smart_temp_c_x10, s.ascii));
		p.add(l6);
	}
	return p;
}

fn Panel build_thermal(TuiState* s, bool detailed, long inner_w)
{
	Panel p = panel_new("Thermal", s.ascii ? "scale 0-100 C" : "scale 0–100 °C", INK_THERM);

	long bw = inner_w > 25 ? inner_w - 25 : 8;
	p.add(bar_line(s, "P-Core  ", s.snap.temp_p, temp_hex(s.snap.temp_p), pad_left(format_temp_x10(s.snap.temp_p, s.ascii), 7), bw));
	p.add(bar_line(s, "E-Core  ", s.snap.temp_e, temp_hex(s.snap.temp_e), pad_left(format_temp_x10(s.snap.temp_e, s.ascii), 7), bw));
	p.add(bar_line(s, "GPU     ", s.snap.temp_gpu, temp_hex(s.snap.temp_gpu), pad_left(format_temp_x10(s.snap.temp_gpu, s.ascii), 7), bw));
	p.add(bar_line(s, "SoC Die ", s.snap.temp_soc, temp_hex(s.snap.temp_soc), pad_left(format_temp_x10(s.snap.temp_soc, s.ascii), 7), bw));
	if (detailed)
	{
		Line l = line_bounded(inner_w);
		l.dim(s, "PMU2 "); l.val(s, format_temp_x10(s.snap.temp_pmu2, s.ascii));
		l.dim(s, "  SSD "); l.val(s, format_temp_x10(s.snap.temp_ssd, s.ascii));
		p.add(l);
	}
	String fan = s.snap.fan_rpm < 0 ? "--"
		: (s.snap.fan_max > 0 ? string::tformat("%d / %d RPM", s.snap.fan_rpm, s.snap.fan_max)
			: string::tformat("%d RPM", s.snap.fan_rpm));
	p.add(bar_line(s, "Fan     ", permille_of(s.snap.fan_rpm, s.snap.fan_max), INK_THERM, fan, bw));
	return p;
}

fn Panel build_power(TuiState* s, bool detailed, long inner_w)
{
	Panel p = panel_new("Power", "bars: share of SoC", INK_POWER);

	Line l1 = line_bounded(inner_w);
	l1.dim(s, "System "); l1.pri(s, format_watts_mw(s.snap.power_system));
	l1.dim(s, "  Adapter "); l1.pri(s, format_watts_mw(s.snap.power_adapter));
	l1.dim(s, "  SoC "); l1.pri(s, format_watts_mw(s.snap.soc_package));
	p.add(l1);

	if (detailed) p.add(spark_line(s, &s.power_history, INK_POWER, inner_w, 6, ""));
	long bw = inner_w > 24 ? inner_w - 24 : 8;
	p.add(bar_line(s, "CPU    ", permille_of(s.snap.soc_cpu, s.snap.soc_package), INK_POWER, format_watts_mw(s.snap.soc_cpu), bw));
	p.add(bar_line(s, "GPU    ", permille_of(s.snap.soc_gpu, s.snap.soc_package), INK_POWER, format_watts_mw(s.snap.soc_gpu), bw));
	if (detailed)
	{
		p.add(bar_line(s, "ANE    ", permille_of(s.snap.soc_ane, s.snap.soc_package), INK_POWER, format_watts_mw(s.snap.soc_ane), bw));
		p.add(bar_line(s, "DRAM   ", permille_of(s.snap.soc_dram, s.snap.soc_package), INK_POWER, format_watts_mw(s.snap.soc_dram), bw));
		p.add(bar_line(s, "DCS    ", permille_of(s.snap.soc_dcs, s.snap.soc_package), INK_POWER, format_watts_mw(s.snap.soc_dcs), bw));
	}
	return p;
}

// ---- Box renderer & column stitcher ----
struct ColLines
{
	String[64] rows;
	usz count;
}

fn void ColLines.push(&self, String line)
{
	if (self.count < 64) self.rows[self.count++] = line;
}

fn void render_panel_boxed(ColLines* dst, TuiState* s, Panel* p, long inner_w, bool bordered)
{
	String hch = s.ascii ? "-" : "─";
	String sep = s.ascii ? " | " : " · ";
	if (bordered)
	{
		Line top = line_new();
		if (p.title.len > 0)
		{
			long span_w = inner_w + 2;
			long used = 2 + utf8_cols(p.title) + 1;
			bool show_note = p.note.len > 0 && (used + 3 + utf8_cols(p.note) < span_w);
			if (show_note) used += 3 + utf8_cols(p.note);
			long tail = span_w > used ? span_w - used : 1;
			DString tbar = dstring::temp_with_capacity((sz)(tail * 3));
			tbar.append_string_repeat(hch, (sz)tail);

			top.acc(s, INK_BORDER, false, string::tformat("%s%s ", s.ascii ? "+" : "╭", hch));
			top.acc(s, p.title_hex, true, p.title);
			if (show_note)
			{
				top.dim(s, sep);
				top.dim(s, p.note);
			}
			top.acc(s, INK_BORDER, false, string::tformat(" %s%s", tbar.str_view(), s.ascii ? "+" : "╮"));
		}
		else
		{
			DString hbar = dstring::temp_with_capacity((sz)((inner_w + 2) * 3));
			hbar.append_string_repeat(hch, (sz)(inner_w + 2));
			top.acc(s, INK_BORDER, false, string::tformat("%s%s%s", s.ascii ? "+" : "╭", hbar.str_view(), s.ascii ? "+" : "╮"));
		}
		dst.push(top.buf.str_view());

		String vbar = s.ascii ? "|" : "│";
		for (usz i = 0; i < p.count; i++)
		{
			Line row = line_new();
			row.acc(s, INK_BORDER, false, string::tformat("%s ", vbar));
			row.buf.append_string(p.rows[i].buf.str_view());
			long pad = inner_w - p.rows[i].cols;
			if (pad > 0) row.buf.append_char_repeat(' ', (sz)pad);
			row.acc(s, INK_BORDER, false, string::tformat(" %s", vbar));
			dst.push(row.buf.str_view());
		}

		DString bbar = dstring::temp_with_capacity((sz)((inner_w + 2) * 3));
		bbar.append_string_repeat(hch, (sz)(inner_w + 2));
		Line bot = line_new();
		bot.acc(s, INK_BORDER, false, string::tformat("%s%s%s", s.ascii ? "+" : "╰", bbar.str_view(), s.ascii ? "+" : "╯"));
		dst.push(bot.buf.str_view());
	}
	else
	{
		if (p.title.len > 0)
		{
			Line hdr = line_new();
			hdr.acc(s, p.title_hex, true, p.title);
			if (p.note.len > 0) { hdr.dim(s, "  "); hdr.dim(s, p.note); }
			dst.push(hdr.buf.str_view());
		}
		for (usz i = 0; i < p.count; i++)
		{
			dst.push(p.rows[i].buf.str_view());
		}
	}
}

fn String compact_temp(long x10, bool ascii)
{
	if (x10 < 0) return "--";
	return string::tformat("%d.%d%s", x10 / 10, x10 % 10, ascii ? "C" : "°");
}

fn String render_compact_frame(TuiState* s, long width, long height)
{
	bool bordered = width >= 56;
	long eff_w = width > 84 ? 84 : width;
	long raw_pad = width > 40 ? 1 + (width - eff_w) / 2 : 0;
	long side_pad = raw_pad > 60 ? 60 : raw_pad;
	long content_w = width - side_pad * 2;
	if (content_w < 20) content_w = 20;
	long inner_w = bordered ? (content_w > 24 ? content_w - 4 : content_w) : content_w;
	long bar_w = inner_w >= 68 ? 14 : (inner_w >= 54 ? 10 : (inner_w >= 40 ? 6 : 4));

	String sep = s.ascii ? " | " : " · ";
	String dot = s.ascii ? "*" : "●";
	uint dot_hex = s.paused ? INK_AMBER : INK_LIVE;
	String dn = s.ascii ? "v" : "↓";
	String up_s = s.ascii ? "^" : "↑";
	String load = format_loadavg(s.snap.load_1m_x100, s.snap.load_5m_x100, s.snap.load_15m_x100);
	String up = uptime_str(s.snap.uptime);

	DString frame = dstring::temp_with_capacity(8192);
	frame.append_string("\x1b[?2026h\x1b[H");

	// Optical vertical centering in tall windows; flush top in split panes.
	long card_rows = (long)(bordered ? 10 : 8) + 2 + (long)(s.diag ? 1 : 0);
	long top_pad = (height > card_rows + 4) ? (height - card_rows) / 3 : 0;
	for (long t = 0; t < top_pad; t++) frame.append_string("\x1b[K\r\n");

	// Header (strictly bounded to content_w; refresh interval lives in footer)
	String meta = content_w >= 44
		? string::tformat("load %s%sup %s", load, sep, up)
		: string::tformat("up %s", up);
	Line hdr = line_bounded(content_w);
	hdr.acc(s, dot_hex, true, string::tformat("%s ", dot));
	hdr.acc(s, INK_CPU, true, "M4 Monitor");
	if (s.paused) hdr.acc(s, INK_AMBER, true, " [PAUSED]");
	long hgap = content_w - hdr.cols - utf8_cols(meta);
	if (hgap > 1)
	{
		hdr.buf.append_char_repeat(' ', (sz)hgap);
		hdr.cols += hgap;
		hdr.dim(s, meta);
	}
	else if (content_w - hdr.cols > 4)
	{
		hdr.dim(s, string::tformat("%s%s", sep, meta));
	}
	frame.append_char_repeat(' ', (sz)side_pad);
	frame.append_string(hdr.buf.str_view());
	frame.append_string("\x1b[K\r\n");

	// Single compact card (8 concise rows in same order as full mode, bounded to inner_w)
	Panel card;

	// 1. CPU
	Line r_cpu = line_bounded(inner_w);
	r_cpu.acc(s, INK_CPU, true, "CPU     ");
	r_cpu.bar(s, s.snap.cpu_x10, INK_CPU, bar_w);
	r_cpu.pri(s, string::tformat(" %s", pad_left(format_percent_x10(s.snap.cpu_x10), 5)));
	if (s.snap.p_cores > 0 || s.snap.e_cores > 0)
	{
		r_cpu.dim(s, "  P:"); r_cpu.val(s, pad_left(format_percent_x10(s.snap.cpu_p_x10), 5));
		r_cpu.dim(s, " E:"); r_cpu.val(s, pad_left(format_percent_x10(s.snap.cpu_e_x10), 5));
	}
	else
	{
		r_cpu.dim(s, string::tformat("  (%d CPUs)", s.snap.cpus));
	}
	card.add(r_cpu);

	// 2. GPU
	Line r_gpu = line_bounded(inner_w);
	r_gpu.acc(s, INK_GPU, true, "GPU     ");
	r_gpu.bar(s, s.snap.gpu_x10, INK_GPU, bar_w);
	r_gpu.pri(s, string::tformat(" %s", pad_left(format_percent_x10(s.snap.gpu_x10), 5)));
	if (s.snap.gpu_renderer_x10 >= 0 || s.snap.gpu_tiler_x10 >= 0)
	{
		r_gpu.dim(s, "  R:"); r_gpu.val(s, pad_left(format_percent_x10(s.snap.gpu_renderer_x10), 5));
		r_gpu.dim(s, " T:"); r_gpu.val(s, pad_left(format_percent_x10(s.snap.gpu_tiler_x10), 5));
	}
	if (s.snap.gpu_mem_in_use >= 0 && inner_w >= 58)
	{
		r_gpu.dim(s, string::tformat("%smem ", sep)); r_gpu.val(s, format_bytes(s.snap.gpu_mem_in_use));
	}
	card.add(r_gpu);

	// 3. Memory
	long mem_pm = permille_of(s.snap.mem_used, s.snap.total_memory);
	Line r_mem = line_bounded(inner_w);
	r_mem.acc(s, INK_MEM, true, "Memory  ");
	r_mem.bar(s, mem_pm, INK_MEM, bar_w);
	r_mem.pri(s, string::tformat(" %s / %s", format_bytes(s.snap.mem_used), format_bytes(s.snap.total_memory)));
	if (inner_w >= 66 && (s.snap.mem_app >= 0 || s.snap.mem_wired >= 0))
	{
		r_mem.dim(s, string::tformat("%sapp ", sep)); r_mem.val(s, format_bytes(s.snap.mem_app));
		r_mem.dim(s, " wired "); r_mem.val(s, format_bytes(s.snap.mem_wired));
	}
	card.add(r_mem);

	// 4. Network (matches full-mode order: CPU -> GPU -> Memory -> Network -> Disk)
	Line r_net = line_bounded(inner_w);
	r_net.acc(s, INK_NET, true, "Network ");
	if (inner_w >= 66 && s.snap.eth_name_len > 0 && s.snap.wifi_name_len > 0)
	{
		/* Both interfaces with their own rates: a Total next to one
		 * interface's IP would imply the total belongs to it. */
		r_net.dim(s, "Eth ");
		r_net.acc(s, INK_NET, false, string::tformat("%s ", dn));
		r_net.pri(s, format_rate(s.snap.eth_down));
		r_net.acc(s, INK_NET_UP, false, string::tformat(" %s ", up_s));
		r_net.pri(s, format_rate(s.snap.eth_up));
		r_net.dim(s, string::tformat("%sWi-Fi ", sep));
		r_net.acc(s, INK_NET, false, string::tformat("%s ", dn));
		r_net.pri(s, format_rate(s.snap.wifi_down));
		r_net.acc(s, INK_NET_UP, false, string::tformat(" %s ", up_s));
		r_net.pri(s, format_rate(s.snap.wifi_up));
	}
	else
	{
		r_net.dim(s, "Total ");
		r_net.acc(s, INK_NET, false, string::tformat("%s ", dn));
		r_net.pri(s, format_rate(s.snap.net_down));
		r_net.acc(s, INK_NET_UP, false, string::tformat("  %s ", up_s));
		r_net.pri(s, format_rate(s.snap.net_up));
	}
	card.add(r_net);

	// 5. Disk (Storage capacity + I/O)
	long rpm = permille_of(s.snap.root_used, s.snap.root_total);
	Line r_dsk = line_bounded(inner_w);
	r_dsk.acc(s, INK_DISK, true, "Disk    ");
	r_dsk.bar(s, rpm, storage_hex(rpm), bar_w);
	r_dsk.pri(s, string::tformat(" %s / %s", format_bytes(s.snap.root_used), format_bytes(s.snap.root_total)));
	if (inner_w >= 62)
	{
		r_dsk.dim(s, string::tformat("%sread ", sep)); r_dsk.val(s, format_rate(s.snap.disk_read));
		r_dsk.dim(s, " write "); r_dsk.val(s, format_rate(s.snap.disk_write));
	}
	card.add(r_dsk);

	// 6. Thermal + Fan (consistent separators and explicit GPU label)
	Line r_thm = line_bounded(inner_w);
	r_thm.acc(s, INK_THERM, true, "Thermal ");
	r_thm.dim(s, "P "); r_thm.acc(s, s.snap.temp_p >= 700 ? temp_hex(s.snap.temp_p) : INK_TEXT, s.snap.temp_p >= 700, compact_temp(s.snap.temp_p, s.ascii));
	r_thm.dim(s, string::tformat("%sE ", sep)); r_thm.acc(s, s.snap.temp_e >= 700 ? temp_hex(s.snap.temp_e) : INK_TEXT, s.snap.temp_e >= 700, compact_temp(s.snap.temp_e, s.ascii));
	r_thm.dim(s, string::tformat("%sGPU ", sep)); r_thm.acc(s, s.snap.temp_gpu >= 700 ? temp_hex(s.snap.temp_gpu) : INK_TEXT, s.snap.temp_gpu >= 700, compact_temp(s.snap.temp_gpu, s.ascii));
	r_thm.dim(s, string::tformat("%sSoC ", sep)); r_thm.acc(s, s.snap.temp_soc >= 700 ? temp_hex(s.snap.temp_soc) : INK_TEXT, s.snap.temp_soc >= 700, compact_temp(s.snap.temp_soc, s.ascii));
	if (inner_w >= 58)
	{
		r_thm.dim(s, string::tformat("%sFan ", sep));
		r_thm.val(s, s.snap.fan_rpm < 0 ? "--" : string::tformat("%d RPM", s.snap.fan_rpm));
	}
	card.add(r_thm);

	// 7. Power
	Line r_pwr = line_bounded(inner_w);
	r_pwr.acc(s, INK_POWER, true, "Power   ");
	r_pwr.dim(s, "System "); r_pwr.pri(s, format_watts_mw(s.snap.power_system));
	r_pwr.dim(s, string::tformat("%sSoC ", sep)); r_pwr.pri(s, format_watts_mw(s.snap.soc_package));
	if (inner_w >= 58 && s.snap.soc_package >= 0)
	{
		r_pwr.dim(s, " (CPU "); r_pwr.val(s, format_watts_mw(s.snap.soc_cpu));
		r_pwr.dim(s, " GPU "); r_pwr.val(s, format_watts_mw(s.snap.soc_gpu));
		r_pwr.dim(s, ")");
	}
	card.add(r_pwr);

	// 8. SMART (same compact temperature format as Thermal row)
	Line r_smt = line_bounded(inner_w);
	String st = s.snap.smart_status_ok < 0 ? "--" : (s.snap.smart_status_ok == 1 ? "OK" : "WARNING");
	uint sh = s.snap.smart_status_ok == 0 ? INK_RED : INK_TEXT;
	String life = s.snap.smart_wear_remaining < 0 ? "--" : string::tformat("%d%%", s.snap.smart_wear_remaining);
	r_smt.acc(s, INK_DISK, true, "SMART   ");
	r_smt.acc(s, sh, s.snap.smart_status_ok == 0, st);
	r_smt.dim(s, string::tformat("%sLife ", sep)); r_smt.val(s, life);
	r_smt.dim(s, string::tformat("%swritten ", sep)); r_smt.val(s, format_tb_x100(s.snap.smart_written_tb_x100));
	r_smt.dim(s, sep); r_smt.val(s, compact_temp(s.snap.smart_temp_c_x10, s.ascii));
	card.add(r_smt);

	ColLines box;
	render_panel_boxed(&box, s, &card, inner_w, bordered);
	for (usz r = 0; r < box.count; r++)
	{
		frame.append_char_repeat(' ', (sz)side_pad);
		frame.append_string(box.rows[r]);
		frame.append_string("\x1b[K\r\n");
	}

	// Footer (strictly bounded to content_w)
	String phint = s.paused ? "resume" : "pause";
	String fright = s.paused ? "paused" : string::tformat("refresh %ds%stherm/power 6s", s.interval_s, sep);
	Line ftr = line_bounded(content_w);
	ftr.acc(s, INK_KEY, true, "q"); ftr.dim(s, string::tformat(" quit%s", sep));
	ftr.acc(s, INK_KEY, true, "c"); ftr.dim(s, string::tformat(" full%s", sep));
	ftr.acc(s, INK_KEY, true, "space"); ftr.dim(s, string::tformat(" %s%s", phint, sep));
	ftr.acc(s, INK_KEY, true, "+/-"); ftr.dim(s, " interval");
	long fgap = content_w - ftr.cols - utf8_cols(fright);
	if (fgap <= 1 && !s.paused)
	{
		fright = string::tformat("refresh %ds", s.interval_s);
		fgap = content_w - ftr.cols - utf8_cols(fright);
	}
	if (fgap > 1)
	{
		ftr.buf.append_char_repeat(' ', (sz)fgap);
		ftr.cols += fgap;
		ftr.dim(s, fright);
	}
	frame.append_char_repeat(' ', (sz)side_pad);
	frame.append_string(ftr.buf.str_view());
	frame.append_string("\x1b[K");

	if (s.diag)
	{
		frame.append_string("\r\n");
		frame.append_char_repeat(' ', (sz)side_pad);
		Line dl = line_bounded(content_w);
		dl.dim(s, string::tformat("diag mode %d (compact): net %dms disk %dms therm %dms gpu %dms smart %dms wake %d tick %d",
			s.mode, s.net_ms, s.disk_ms, s.therm_ms, s.gpu_ms, s.smart_ms, s.wake_count, s.ticks));
		frame.append_string(dl.buf.str_view());
		frame.append_string("\x1b[K");
	}

	frame.append_string("\x1b[J\x1b[?2026l");
	return frame.str_view();
}

fn bool auto_compact_needed(long width, long height, bool diag)
{
	/* Full one-column needs ~29 rows (27 panel/title + header/footer);
	 * wide two-column fits from 24. Below that, compact is forced
	 * unless the user explicitly overrides with 'c'. */
	if (height < 24 || width < 56) return true;
	if (width < 100 && height < 30 + (long)(diag ? 1 : 0)) return true;
	return false;
}

fn String render_frame(TuiState* s, long width, long height)
{
	s.view_w = width;
	s.view_h = height;
	if (s.compact || (!s.force_full && auto_compact_needed(width, height, s.diag))) return render_compact_frame(s, width, height);
	bool wide = width >= 100;
	bool detailed = height >= 26 && (wide || height >= 42);
	bool tall = wide && height >= 36;

	long eff_w = width > 140 ? 140 : width;
	long raw_pad = 1 + (width - eff_w) / 2;
	long side_pad = raw_pad > 60 ? 60 : raw_pad;
	long content_w = width - side_pad * 2;
	long col_w = wide ? (content_w - 2) / 2 - 4 : content_w - 2;
	long inner_w = col_w > 30 ? col_w : 30;
	long box_w = inner_w + 4;

	String sep = s.ascii ? " | " : " · ";
	String dot = s.ascii ? "*" : "●";
	uint dot_hex = s.paused ? INK_AMBER : INK_LIVE;
	String load = format_loadavg(s.snap.load_1m_x100, s.snap.load_5m_x100, s.snap.load_15m_x100);
	String up = uptime_str(s.snap.uptime);

	DString frame = dstring::temp_with_capacity(16384);
	frame.append_string("\x1b[?2026h\x1b[H");

	// Header (strictly bounded to content_w; refresh interval lives in footer)
	String meta = wide
		? string::tformat("load %s%suptime %s%s%d CPUs", load, sep, up, sep, s.snap.cpus)
		: string::tformat("load %s%sup %s", load, sep, up);
	Line hdr = line_bounded(content_w);
	hdr.acc(s, dot_hex, true, string::tformat("%s ", dot));
	hdr.acc(s, INK_CPU, true, "M4 Monitor");
	if (s.paused) hdr.acc(s, INK_AMBER, true, " [PAUSED]");
	long hgap = content_w - hdr.cols - utf8_cols(meta);
	if (hgap > 1)
	{
		hdr.buf.append_char_repeat(' ', (sz)hgap);
		hdr.cols += hgap;
		hdr.dim(s, meta);
	}
	else if (content_w - hdr.cols > 4)
	{
		hdr.dim(s, string::tformat("%s%s", sep, meta));
	}
	frame.append_char_repeat(' ', (sz)side_pad);
	frame.append_string(hdr.buf.str_view());
	frame.append_string("\x1b[K\r\n");
	long need_for_gaps = (long)31 + (long)(s.diag ? 1 : 0);
	if (wide && height >= need_for_gaps) frame.append_string("\x1b[K\r\n");

	// Panels
	Panel p_cpu = build_cpu(s, detailed, tall, inner_w);
	Panel p_gpu = build_gpu(s, detailed, inner_w);
	Panel p_mem = build_memory(s, detailed, inner_w);
	Panel p_net = build_network(s, detailed, inner_w);
	Panel p_dsk = build_disk(s, detailed, inner_w);
	Panel p_thm = build_thermal(s, detailed, inner_w);
	Panel p_pwr = build_power(s, detailed, inner_w);

	if (wide)
	{
		ColLines left;
		ColLines right;
		render_panel_boxed(&left, s, &p_cpu, inner_w, true);
		left.push("");
		render_panel_boxed(&left, s, &p_gpu, inner_w, true);
		left.push("");
		render_panel_boxed(&left, s, &p_mem, inner_w, true);
		left.push("");
		render_panel_boxed(&left, s, &p_net, inner_w, true);

		render_panel_boxed(&right, s, &p_dsk, inner_w, true);
		right.push("");
		render_panel_boxed(&right, s, &p_thm, inner_w, true);
		right.push("");
		render_panel_boxed(&right, s, &p_pwr, inner_w, true);

		usz total_rows = left.count > right.count ? left.count : right.count;
		for (usz r = 0; r < total_rows; r++)
		{
			frame.append_char_repeat(' ', (sz)side_pad);
			if (r < left.count && left.rows[r].len > 0)
			{
				frame.append_string(left.rows[r]);
			}
			else
			{
				frame.append_char_repeat(' ', (sz)box_w);
			}
			frame.append_string("  ");
			if (r < right.count && right.rows[r].len > 0)
			{
				frame.append_string(right.rows[r]);
			}
			frame.append_string("\x1b[K\r\n");
		}
		if (height >= need_for_gaps - 1) frame.append_string("\x1b[K\r\n");
	}
	else
	{
		ColLines single;
		Line rule = line_new();
		DString rstr = dstring::temp_with_capacity((sz)(inner_w * 3));
		rstr.append_string_repeat(s.ascii ? "-" : "─", (sz)inner_w);
		rule.dim(s, rstr.str_view());

		render_panel_boxed(&single, s, &p_cpu, inner_w, false);
		if (detailed) single.push(rule.buf.str_view());
		render_panel_boxed(&single, s, &p_gpu, inner_w, false);
		if (detailed) single.push(rule.buf.str_view());
		render_panel_boxed(&single, s, &p_mem, inner_w, false);
		if (detailed) single.push(rule.buf.str_view());
		render_panel_boxed(&single, s, &p_net, inner_w, false);
		if (detailed) single.push(rule.buf.str_view());
		render_panel_boxed(&single, s, &p_dsk, inner_w, false);
		if (detailed) single.push(rule.buf.str_view());
		render_panel_boxed(&single, s, &p_thm, inner_w, false);
		if (detailed) single.push(rule.buf.str_view());
		render_panel_boxed(&single, s, &p_pwr, inner_w, false);

		for (usz r = 0; r < single.count; r++)
		{
			frame.append_char_repeat(' ', (sz)side_pad);
			frame.append_string(single.rows[r]);
			frame.append_string("\x1b[K\r\n");
		}
	}

	// Footer (strictly bounded to content_w, matching compact mode)
	String phint = s.paused ? "resume" : "pause";
	String fright = s.paused ? "paused" : string::tformat("refresh %ds%stherm/power 6s", s.interval_s, sep);
	Line ftr = line_bounded(content_w);
	ftr.acc(s, INK_KEY, true, "q"); ftr.dim(s, string::tformat(" quit%s", sep));
	ftr.acc(s, INK_KEY, true, "c"); ftr.dim(s, string::tformat(" compact%s", sep));
	ftr.acc(s, INK_KEY, true, "space"); ftr.dim(s, string::tformat(" %s%s", phint, sep));
	ftr.acc(s, INK_KEY, true, "+/-"); ftr.dim(s, " interval");
	long fgap = content_w - ftr.cols - utf8_cols(fright);
	if (fgap <= 1 && !s.paused)
	{
		fright = string::tformat("refresh %ds", s.interval_s);
		fgap = content_w - ftr.cols - utf8_cols(fright);
	}
	if (fgap > 1)
	{
		ftr.buf.append_char_repeat(' ', (sz)fgap);
		ftr.cols += fgap;
		ftr.dim(s, fright);
	}
	frame.append_char_repeat(' ', (sz)side_pad);
	frame.append_string(ftr.buf.str_view());
	frame.append_string("\x1b[K");

	if (s.diag)
	{
		frame.append_string("\r\n");
		frame.append_char_repeat(' ', (sz)side_pad);
		Line dl = line_bounded(content_w);
		dl.dim(s, string::tformat("diag mode %d: net %dms disk %dms therm %dms gpu %dms smart %dms classify x%d ip x%d wake %d skipped %d tick %d",
			s.mode, s.net_ms, s.disk_ms, s.therm_ms, s.gpu_ms, s.smart_ms,
			s.classify_count, s.ip_count, s.wake_count, s.skipped, s.ticks));
		frame.append_string(dl.buf.str_view());
		frame.append_string("\x1b[K");
	}

	frame.append_string("\x1b[J\x1b[?2026l");
	return frame.str_view();
}

fn void refresh_tui_state(TuiState* s)
{
	s.snap = sample_live(s.mode, false);
	s.gpu_ms = probe_diag_gpu_ms();
	s.smart_ms = probe_diag_smart_ms();
	s.therm_ms = probe_diag_therm_ms();
	s.net_ms = probe_diag_net_ms();
	s.disk_ms = probe_diag_disk_ms();
	s.classify_count = probe_diag_classify_count();
	s.ip_count = probe_diag_ip_count();
	s.wake_count = probe_diag_wake_count();
	s.history.push(spark_char(s.snap.cpu_x10));
	s.gpu_history.push(spark_char(s.snap.gpu_x10));
	s.net_history.push(spark_rate_char(s.snap.net_down));
	/* Power/thermal refresh every 6 s: push history only when a real
	 * new sample landed, never duplicate the same value per tick. */
	long therm_seq = probe_diag_therm_seq();
	if (therm_seq != s.last_therm_seq)
	{
		s.last_therm_seq = therm_seq;
		s.power_history.push(spark_power_char(s.snap.power_system));
	}
}

// Returns: 0 = noop, 1 = redraw, 2 = quit
fn int handle_key_byte(TuiState* s, long key)
{
	if (key == 'q' || key == 'Q' || key == 3) return 2;
	if (key == 'c' || key == 'C')
	{
		bool auto_now = s.view_w > 0 && auto_compact_needed(s.view_w, s.view_h, s.diag);
		bool showing_compact = s.compact || (!s.force_full && auto_now);
		if (showing_compact)
		{
			/* Explicitly show full (override auto-compact if needed). */
			s.compact = false;
			s.force_full = auto_now;
		}
		else
		{
			/* Return to compact; when auto_now is active, clear force_full
			 * instead of pinning compact so resizing larger restores full. */
			s.force_full = false;
			s.compact = !auto_now;
		}
		return 1;
	}
	if (key == ' ' || key == 'p' || key == 'P')
	{
		s.paused = !s.paused;
		if (!s.paused) s.last_refresh_ms = 0;
		return 1;
	}
	if (key == '+' || key == '=')
	{
		if (s.interval_s < 10) { s.interval_s++; return 1; }
		return 0;
	}
	if (key == '-' || key == '_')
	{
		if (s.interval_s > 1) { s.interval_s--; return 1; }
		return 0;
	}
	return 0;
}

fn bool env_present(String name)
{
	String? v = env::tget_var(name);
	if (catch v) return false;
	return v.len > 0;
}

fn bool env_equals(String name, String expected)
{
	String? v = env::tget_var(name);
	if (catch v) return false;
	return v == expected;
}

fn int run_tui(int mode, bool diag, long interval_s, bool compact)
{
	if (!term_is_tty())
	{
		io::eprintn("m4-monitor: TUI memerlukan terminal interaktif (gunakan --snapshot atau --json)");
		return 1;
	}
	if (!term_enter_raw())
	{
		io::eprintn("m4-monitor: gagal masuk raw terminal mode");
		return 1;
	}
	defer term_leave_raw();

	bool dumb = env_equals("TERM", "dumb");
	bool no_color = env_present("NO_COLOR") || dumb;
	bool remote = env_present("SSH_CONNECTION") || env_present("SSH_TTY");

	TuiState state;
	state.mode = mode;
	state.interval_s = (interval_s >= 1 && interval_s <= 10) ? interval_s : 2;
	state.compact = compact;
	state.diag = diag;
	state.ascii = dumb || remote;
	state.color = !no_color;

	refresh_tui_state(&state);
	state.last_refresh_ms = probe_now_ms();

	bool dirty = true;
	while (!term_interrupted())
	{
		if (term_resized()) dirty = true;

		if (dirty)
		{
			@pool()
			{
				long cols = 80;
				long rows = 24;
				term_get_size(&cols, &rows);
				String frame = render_frame(&state, cols, rows);
				term_write_all(frame.ptr, (long)frame.len);
			};
			dirty = false;
		}

		long now = probe_now_ms();
		long wait_ms = 250;
		if (!state.paused)
		{
			long next_at = state.last_refresh_ms + state.interval_s * 1000;
			long rem = next_at - now;
			if (rem <= 0)
			{
				state.last_refresh_ms = now;
				refresh_tui_state(&state);
				state.ticks++;
				dirty = true;
				continue;
			}
			wait_ms = rem < 250 ? rem : 250;
		}

		long key = term_poll_key(wait_ms);
		if (key == -2) break;
		if (key >= 0)
		{
			int act = handle_key_byte(&state, key);
			if (act == 2) break;
			if (act == 1) dirty = true;
		}
	}
	return 0;
}
