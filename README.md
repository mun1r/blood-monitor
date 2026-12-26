# m4-monitor

Lightweight CLI/TUI system monitor for Apple Silicon (Mac mini M4), written in **pure C11** (`1.0.0`) with zero external dependencies, zero dynamic allocations per TUI frame, and LTO + dead-code stripping (`-O3 -flto`).

No `sudo` required.

## Features

- **CPU**: total utilization, P-core / E-core cluster averages, load average (`1m 5m 15m`), and per-core usage mapped authoritatively from `IODeviceTree:/cpus` (`logical-cpu-id` + `cluster-type`) + `PROCESSOR_BASIC_INFO`
- **GPU**: `IOAccelerator` device utilization, `Renderer %` / `Tiler %`, and `In use system memory`
- **Memory**: Activity Monitor formula (`App + Wired + Compressed`) plus `Cached` and `Free`
- **Network**: 64-bit `NET_RT_IFLIST2`, simultaneous Ethernet + Wi-Fi interface/IPv4/rate/session tracking
- **Disk & SMART**: physical `IOBlockStorageDriver` live read/write + session totals, root `statvfs` capacity & free space, internal NVMe SMART health/wear/TBW/temperature
- **Thermal & Fan**: AppleSMC P/E/GPU hotspot tiers + IOHID `PMU`/`PMU2`/`NAND` + fan RPM
- **Power**: AppleSMC System (`PSTR`) & Adapter (`PDTR`/`PD0R`) + AppleCLPC SoC breakdown (`CPU`/`GPU`/`ANE`/`DRAM`/`DCS`/`Package`)
- **Zero-allocation ANSI TUI**: Tokyo Night palette, neutral rounded borders, sub-cell eighth-block bars (`▏..█`), right-aligned sparklines with baseline, responsive 2-column / 1-column / compact card (`--compact` / `-c`, or auto-compact below 24 rows, below 56 columns, or one-column below 30 rows; `c` overrides explicitly) / tall layouts, synchronized frame output (`\x1b[?2026h`) for zero flicker, live shortcuts (`c` compact/full, `Space`/`p` pause/resume, `+`/`-` adjust interval 1–10s, `q`/`Q`/`Ctrl-C` clean exit with terminal restore), `NO_COLOR` & `TERM=dumb`/SSH ASCII fallback
- **CLI**: `--snapshot` (plain text) and `--json` (escaped JSON, `null` for unavailable metrics)

## Install (macOS Apple Silicon / Linux)

Requires only a C11 compiler (`clang` via Xcode Command Line Tools on macOS, or `gcc`/`clang` on Linux) and `make`.

```sh
./install.sh
```

`install.sh` runs the full C11 unit test suite (`counter_test` + `monitor_test`) under `-Wall -Wextra -Werror` and **ASan + UBSan**, builds `m4-monitor` with `-O3 -flto` (linking `IOKit`, `CoreFoundation`, and `SystemConfiguration` on macOS with `-Wl,-dead_strip`), smoke-tests `--version`, and atomically installs to `~/.local/bin/m4-monitor`.

## Accuracy notes

- Refresh: CPU/GPU/memory/disk/network follow `--interval` (default 2 s); **thermal, fan, power, and SoC breakdown refresh every 6 s**, SMART every 60 s. The power sparkline only records real 6 s samples (`6m` window).
- Unavailable metrics show `--` with a hollow `┄` bar track, never a fake `0`.
- Session totals count only while the monitor is running and awake: bytes transferred during pause (>15 s) or sleep are excluded, and rates show `--` once after resume/wake while a new baseline forms.
- Storage `used` is `total - available` from `statvfs` (df-style) and therefore **includes APFS purgeable space**; it can differ from Finder's figure.
- Ethernet/Wi-Fi rows prefer the default-route primary interface, then the lowest BSD name; totals refuse partial sums when an interface cannot be identified.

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
make test    # Build & run all unit tests under ASan + UBSan
make         # Build optimized LTO binary at build/m4-monitor
make clean
```
