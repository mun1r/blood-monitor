# blood-monitor

Lightweight CLI/TUI system monitor for Apple Silicon (Mac mini M4), written in [Blood](https://github.com/anomalyco/blood) (`v0.0.22`) with a C sampler core via FFI.

No `sudo` required.

## Features (v0.0.22)

> Versioning tracks the pinned Blood toolchain version (`0.0.22`).

- **CPU**: total utilization, P-core / E-core cluster averages, load average (`1m 5m 15m`), and per-core usage mapped authoritatively from `IODeviceTree:/cpus` (`logical-cpu-id` + `cluster-type`) + `PROCESSOR_BASIC_INFO`
- **GPU**: `IOAccelerator` device utilization, `Renderer %` / `Tiler %`, and `In use system memory`
- **Memory**: Activity Monitor formula (`App + Wired + Compressed`) plus `Cached` and `Free`
- **Network**: 64-bit `NET_RT_IFLIST2`, simultaneous Ethernet + Wi-Fi interface/IPv4/rate/session tracking
- **Disk & SMART**: physical `IOBlockStorageDriver` live read/write + session totals, root `statvfs` capacity & free space, internal NVMe SMART health/wear/TBW/temperature
- **Thermal & Fan**: AppleSMC P/E/GPU hotspot tiers + IOHID `PMU`/`PMU2`/`NAND` + fan RPM
- **Power**: AppleSMC System (`PSTR`) & Adapter (`PDTR`/`PD0R`) + AppleCLPC SoC breakdown (`CPU`/`GPU`/`ANE`/`DRAM`/`DCS`/`Package`)
- **TUI (`pkg/tui`)**: responsive 2-column / 1-column / compact layout, `--interval <1..10>` (default 2s), live shortcuts (`Space`/`p` pause/resume, `+`/`-` adjust interval 1–10s, `q`/`Q`/`Ctrl-C` clean exit with terminal restore), `NO_COLOR` & `TERM=dumb`/SSH ASCII fallback, sleep/wake detection & sensor recovery
- **CLI**: `--snapshot` (plain text) and `--json` (escaped JSON, `null` for unavailable metrics)

## Install (macOS Apple Silicon)

Requires Blood `0.0.22` (pinned in `probe/package.blood`) and Xcode Command Line Tools.

```sh
./install.sh
```

`install.sh` builds from source, runs `blood check` + `blood test`, smoke-tests `--version`, and atomically installs to `~/.local/bin/blood-monitor` without modifying `~/.zshrc`.

Override paths if needed:

```sh
BLOOD_MONITOR_TOOLCHAIN=/path/to/blood ./install.sh
```

Uninstall:

```sh
./uninstall.sh
```

## Usage

```sh
blood-monitor                  # Full TUI (2s refresh, q to quit)
blood-monitor --interval 1     # 1s refresh
blood-monitor --diag           # Show sampler timing & wake diagnostics footer
blood-monitor --snapshot       # One-shot text snapshot
blood-monitor --json           # One-shot JSON snapshot
blood-monitor --help           # All options and diagnostic isolation flags
```

## Development

```sh
cd probe
blood pkg fetch
blood check
blood test
blood lint main.blood tui.blood
blood build -o blood-monitor
```
