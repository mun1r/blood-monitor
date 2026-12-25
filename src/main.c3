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

enum CliAction : int
{
	UNKNOWN,
	TUI_FULL,
	TUI_NO_NET,
	TUI_NO_DISK,
	TUI_MIN,
	TUI_NO_THERMAL,
	TUI_NO_GPU,
	DIAG,
	SNAPSHOT,
	JSON,
	HELP,
	VERSION,
	INTERVAL,
	COMPACT,
}

fn CliAction arg_action(String arg)
{
	if (arg == "--tui") return CliAction.TUI_FULL;
	if (arg == "--tui-no-net") return CliAction.TUI_NO_NET;
	if (arg == "--tui-no-disk") return CliAction.TUI_NO_DISK;
	if (arg == "--tui-min") return CliAction.TUI_MIN;
	if (arg == "--tui-no-thermal") return CliAction.TUI_NO_THERMAL;
	if (arg == "--tui-no-gpu") return CliAction.TUI_NO_GPU;
	if (arg == "--diag") return CliAction.DIAG;
	if (arg == "--snapshot") return CliAction.SNAPSHOT;
	if (arg == "--json") return CliAction.JSON;
	if (arg == "--help" || arg == "-h") return CliAction.HELP;
	if (arg == "--version" || arg == "-V") return CliAction.VERSION;
	if (arg == "--interval") return CliAction.INTERVAL;
	if (arg == "--compact" || arg == "-c") return CliAction.COMPACT;
	return CliAction.UNKNOWN;
}

fn int main(String[] args)
{
	SampleMode mode = SampleMode.FULL;
	bool diag = false;
	bool compact = false;
	bool interval_set = false;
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
			interval_set = true;
			continue;
		}
		switch (arg_action(arg))
		{
			case TUI_FULL:       mode = SampleMode.FULL;
			case TUI_NO_NET:     mode = SampleMode.NO_NET;
			case TUI_NO_DISK:    mode = SampleMode.NO_DISK;
			case TUI_MIN:        mode = SampleMode.MINIMAL;
			case TUI_NO_THERMAL: mode = SampleMode.NO_THERMAL;
			case TUI_NO_GPU:     mode = SampleMode.NO_GPU;
			case DIAG:           diag = true;
			case SNAPSHOT:       snapshot = true;
			case JSON:           json = true;
			case HELP:           io::print(help_text()); return 0;
			case VERSION:        io::print(version_text()); return 0;
			case COMPACT:        compact = true;
			case INTERVAL:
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
				interval_set = true;
			case UNKNOWN:
				io::eprintfn("m4-monitor: opsi tidak dikenal: %s", arg);
				io::eprint(help_text());
				return 2;
		}
	}

	if (snapshot && json)
	{
		io::eprintn("m4-monitor: --snapshot dan --json tidak bisa digabung");
		return 2;
	}

	if (!snapshot && !json) return run_tui(mode, diag, interval_s, compact);

	if (compact || diag || interval_set)
	{
		io::eprintn("m4-monitor: --compact, --diag, dan --interval hanya berlaku untuk mode TUI");
		return 2;
	}

	// One-shot rates need a 1 s interval: prime counters, sleep, sample.
	(void)sample_live(mode, true);
	probe_wait_ms(1000);
	Snapshot snap = sample_live(mode, true);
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
