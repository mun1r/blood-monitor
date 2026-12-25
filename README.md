# m4-monitor

Lightweight CLI/TUI system monitor for Apple Silicon (Mac mini M4), written in [C3](https://c3-lang.org/) (`0.8.7`) with a C sampler core (`csource/sampler.c`) and zero external TUI dependencies.

No `sudo` required.

## Features

- **CPU**: total utilization, P-core / E-core cluster averages, load average (`1m 5m 15m`), and per-core usage mapped authoritatively from `IODeviceTree:/cpus` (`logical-cpu-id` + `cluster-type`) + `PROCESSOR_BASIC_INFO`
- **GPU**: `IOAccelerator` device utilization, `Renderer %` / `Tiler %`, and `In use system memory`
- **Memory**: Activity Monitor formula (`App + Wired + Compressed`) plus `Cached` and `Free`
- **Network**: 64-bit `NET_RT_IFLIST2`, simultaneous Ethernet + Wi-Fi interface/IPv4/rate/session tracking
- **Disk & SMART**: physical `IOBlockStorageDriver` live read/write + session totals, root `statvfs` capacity & free space, internal NVMe SMART health/wear/TBW/temperature
- **Thermal & Fan**: AppleSMC P/E/GPU hotspot tiers + IOHID `PMU`/`PMU2`/`NAND` + fan RPM
- **Power**: AppleSMC System (`PSTR`) & Adapter (`PDTR`/`PD0R`) + AppleCLPC SoC breakdown (`CPU`/`GPU`/`ANE`/`DRAM`/`DCS`/`Package`)
- **ANSI TUI (zero external deps)**: Tokyo Night palette, neutral rounded borders, sub-cell eighth-block bars (`▏..█`), right-aligned sparklines with baseline, responsive 2-column / 1-column / compact card (`--compact` / `-c`, or auto-compact below 24 rows) / tall layouts, synchronized frame output (`\x1b[?2026h`) for zero flicker, live shortcuts (`c` compact/full, `Space`/`p` pause/resume, `+`/`-` adjust interval 1–10s, `q`/`Q`/`Ctrl-C` clean exit with terminal restore), `NO_COLOR` & `TERM=dumb`/SSH ASCII fallback
- **CLI**: `--snapshot` (plain text) and `--json` (escaped JSON, `null` for unavailable metrics)

## Install (macOS Apple Silicon / Linux)

Requires [C3](https://github.com/c3lang/c3c) (`0.8.7`) and Xcode Command Line Tools (macOS) or `clang` (Linux).

```sh
./install.sh
```

`install.sh` runs `c3c test`, builds `m4-monitor` (`-O2`, automatically linking `IOKit`, `CoreFoundation`, and `SystemConfiguration` on macOS), smoke-tests `--version`, and atomically installs to `~/.local/bin/m4-monitor`.

Uninstall:

```sh
./uninstall.sh
```

## Usage

```sh
m4-monitor                  # Full TUI (2s refresh, q to quit, c to toggle compact)
m4-monitor --compact        # Compact 1-card mode (great for split panes, ~12 rows)
m4-monitor --interval 1     # 1s refresh
m4-monitor --diag           # Show sampler timing & wake diagnostics footer
m4-monitor --snapshot       # One-shot text snapshot
m4-monitor --json           # One-shot JSON snapshot
m4-monitor --help           # All options and diagnostic isolation flags
```

## Development

```sh
# Linux
c3c test
c3c build

# macOS Apple Silicon
c3c test -z -framework -z IOKit -z -framework -z CoreFoundation -z -framework -z SystemConfiguration
c3c build -z -framework -z IOKit -z -framework -z CoreFoundation -z -framework -z SystemConfiguration
```
