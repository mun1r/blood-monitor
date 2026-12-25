module m4_monitor;
import std::io;

fn String version_text() => "m4-monitor 0.9.0 (C3 0.8.7)\n";

fn String help_text()
{
	return "m4-monitor - monitor sistem CLI/TUI untuk Mac mini M4 (C3 + sampler.c)\n\n"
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
		"Mode diagnostik TUI (isolasi sampler):\n"
		"  --tui-no-net        tanpa refresh network\n"
		"  --tui-no-disk       tanpa refresh disk/SMART\n"
		"  --tui-min           CPU + memory saja\n"
		"  --tui-no-thermal    tanpa refresh suhu/power\n"
		"  --tui-no-gpu        tanpa refresh GPU/SMART\n\n"
		"Lingkungan: NO_COLOR=1 mematikan warna; TERM=dumb memakai glyph ASCII.\n"
		"Catatan: suhu/power/SoC refresh tiap 6 detik; metrik lain mengikuti interval.\n";
}

fn long parse_interval_s(String raw)
{
	long? n = raw.trim().to_long();
	if (catch n) return -1;
	return (n >= 1 && n <= 10) ? n : -1;
}

fn int arg_action(String arg)
{
	if (arg == "--tui") return 0;
	if (arg == "--tui-no-net") return 1;
	if (arg == "--tui-no-disk") return 2;
	if (arg == "--tui-min") return 3;
	if (arg == "--tui-no-thermal") return 4;
	if (arg == "--tui-no-gpu") return 5;
	if (arg == "--diag") return 10;
	if (arg == "--snapshot") return 11;
	if (arg == "--json") return 12;
	if (arg == "--help" || arg == "-h") return 13;
	if (arg == "--version" || arg == "-V") return 14;
	if (arg == "--interval") return 15;
	if (arg == "--compact" || arg == "-c") return 16;
	return -1;
}

fn int main(String[] args)
{
	int mode = 0;
	bool diag = false;
	bool compact = false;
	bool snapshot = false;
	bool json = false;
	long interval_s = 2;

	for (usz i = 1; i < args.len; i++)
	{
		String arg = args[i];
		if (arg.starts_with("--interval="))
		{
			String raw = arg[11..];
			long parsed = parse_interval_s(raw);
			if (parsed < 0)
			{
				io::eprintfn("m4-monitor: --interval harus integer 1..10 detik (got: %s)", raw);
				return 2;
			}
			interval_s = parsed;
			continue;
		}
		int action = arg_action(arg);
		if (action >= 0 && action <= 5) { mode = action; continue; }
		if (action == 10) { diag = true; continue; }
		if (action == 11) { snapshot = true; continue; }
		if (action == 12) { json = true; continue; }
		if (action == 13) { io::print(help_text()); return 0; }
		if (action == 14) { io::print(version_text()); return 0; }
		if (action == 16) { compact = true; continue; }
		if (action == 15)
		{
			if (i + 1 >= args.len)
			{
				io::eprintn("m4-monitor: --interval memerlukan angka 1..10");
				return 2;
			}
			String raw = args[++i];
			long parsed = parse_interval_s(raw);
			if (parsed < 0)
			{
				io::eprintfn("m4-monitor: --interval harus integer 1..10 detik (got: %s)", raw);
				return 2;
			}
			interval_s = parsed;
			continue;
		}
		io::eprintfn("m4-monitor: opsi tidak dikenal: %s", arg);
		io::eprint(help_text());
		return 2;
	}

	if (snapshot && json)
	{
		io::eprintn("m4-monitor: --snapshot dan --json tidak bisa digabung");
		return 2;
	}

	if (!snapshot && !json) return run_tui(mode, diag, interval_s, compact);

	// One-shot rates need a 1 s interval: prime counters, sleep, sample.
	(void)sample_live(0, true);
	probe_wait_ms(1000);
	Snapshot snap = sample_live(0, true);
	if (json)
	{
		io::print(snapshot_json(&snap));
	}
	else
	{
		io::print(snapshot_text(&snap));
	}
	return 0;
}
