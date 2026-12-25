# m4-monitor

A compact terminal system monitor for a Mac mini M4, written in Rust with a
small trimmed C sampler behind FFI. One version, one panel, six metrics:

```text
╭──────────────────────────────────────────────────────────────────────────╮
│ ● M4 Monitor                                                          2s │
│ PERFORMANCE ──────────────────────────────────────────────────────────── │
│ CPU                                                                12.3% │
│ ████████▉─────────────────────────────────────────────────────────────── │
│                                                                          │
│ GPU                                                                14.0% │
│ ██████████▏───────────────────────────────────────────────────────────── │
│                                                                          │
│ RAM                                                   9.3 GiB / 16.0 GiB │
│ █████████████████████████████████████████▉────────────────────────────── │
│                                                                          │
│ DISK ─────────────────────────────────────────────────────────────────── │
│   ●   Read                                                     2.0 MiB/s │
│   ●   Write                                                    1.0 MiB/s │
│                                                                          │
│ NETWORK ──────────────────────────────────────────────────────────────── │
│   ● ↓ Download                                                 1.0 MiB/s │
│   ● ↑ Upload                                                 128.0 KiB/s │
│                                                                          │
│ POWER ────────────────────────────────────────────────────────────────── │
│   ●   System                                                      3.70 W │
│ q quit · space pause · +/- interval                                      │
│ q quit · space pause · +/- interval                                      │
╰──────────────────────────────────────────────────────────────────────────╯
```

The layout is responsive: wide terminals (>= 110 columns) get two
balanced columns (PERFORMANCE beside DISK / NETWORK / POWER), medium
terminals stretch one capped column with the window, and narrow terminals
stack compact rows without truncating values. Resizing re-layouts live.
A dot beside each Disk/Network row shows current activity only
(accent above zero, muted at zero, hollow when unavailable); it does
not encode magnitude.

No NPU row: there is no verified NPU utilization percentage on this
machine, and an ANE wattage substitute would not be the same metric.
No per-core, temperature, fan, SMART, session totals, IP addresses, load
average, or SoC breakdown either.

> This repository is still named `blood-monitor` from the previous Blood
> implementation; renaming it is a separate step. The binary is
> `m4-monitor`.

## Accuracy

Metric definitions are preserved from the previous sampler, which was
verified against MiniMonitor on the target Mac mini M4 (Mac16,10,
macOS 27.3):

| Metric | Source |
| --- | --- |
| CPU | `host_processor_info(PROCESSOR_CPU_LOAD_INFO)` tick deltas (user + system + nice over total) |
| GPU | IOAccelerator `PerformanceStatistics` → `Device Utilization %`, validated finite 0–100 |
| RAM | `HOST_VM_INFO64`: App (internal − purgeable) + Wired + Compressed, over `hw.memsize` |
| Disk I/O | Physical `IOBlockStorageDriver` byte counters; virtual/disk-image drivers excluded |
| Network | 64-bit `NET_RT_IFLIST2` counters summed over up/running `en*`/`pdp_ip` interfaces (Ethernet + Wi-Fi on the target) |
| Power | AppleSMC `PSTR` (overall system power), validated 0–500 W |

Rules that keep the numbers honest:

- Rates use the actual elapsed monotonic time, not the nominal interval.
- The first sample, the first tick after resuming from pause, and the
  first tick after sleep/wake report CPU/disk/network as `--` while new
  baselines form. Counter resets and interface/disk set changes do the
  same for that interval. Intervals outside 0.4–15 s produce no rate.
- A failed or out-of-range sensor read is `--`, never `0`.
- Nothing is smoothed or estimated. Cadence gates match the previous
  sampler: network/disk at most every 0.4 s, GPU reuses a value younger
  than 0.8 s, and Power refreshes at most every 6 s (so at a 2 s interval
  Power can be up to ~6 s old, exactly as before).
- Small rates stay exact in B/s below 10 KiB/s instead of rounding to a
  misleading fraction.

### Accuracy comparison checklist

Before trusting a build, compare it side by side with MiniMonitor (and
the previous `blood-monitor`, if still installed) at the same interval:

1. Idle for ~30 s: CPU/GPU/RAM/Power in the same order; RAM used within
   display rounding.
2. CPU load (`yes > /dev/null` in another terminal): CPU rises together.
3. GPU load (a graphics-heavy window/animation): GPU rises together.
4. A large download/upload: Download/Upload in the same order. Small momentary
   differences are sampling-moment variation, not definition drift.
5. A large file copy: Disk Read/Write in the same order.
6. Pause with Space for >15 s, resume: first tick shows `--` for
   CPU/Disk/Network, next tick shows real rates (no spike).
7. Sleep/wake: same `--` first tick, then recovery without restarting.

## Install

Requires a stable Rust toolchain and Xcode Command Line Tools (for the C
sampler). No `sudo` required to run.

```sh
cargo install --path . --locked
m4-monitor
```

That installs to `~/.cargo/bin/m4-monitor`. To build without installing:

```sh
cargo build --release --locked
./target/release/m4-monitor
```

## Usage

```sh
m4-monitor                  # TUI, 2 s refresh
m4-monitor --interval 1     # 1 s refresh (1..10)
m4-monitor --help
m4-monitor --version
```

Keys: `q`/`Q`/`Ctrl-C` quit, `Space`/`p` pause/resume, `+`/`-` change
the interval live. `NO_COLOR` or `TERM=dumb` gives plain ASCII without
colour. Narrow terminals stack the disk/network pairs.

## Limits

- Designed and verified for one machine: Mac mini M4 (Mac16,10) on
  macOS 27.3. Other Macs may work, but sensor definitions are unproven
  there; unavailable metrics show `--`.
- Non-macOS builds compile with an unavailable-stub sampler (all `--`)
  so the Rust code and tests run anywhere; they do not measure anything.
- Power uses the private AppleSMC user-client ABI and GPU uses
  IOAccelerator performance statistics; a future macOS could change
  either, in which case those rows become `--` rather than wrong numbers.

## Development

```sh
cargo fmt --all -- --check
cargo clippy --locked --all-targets -- -D warnings
cargo test --locked
cargo build --locked --release
```

Run these on the target Mac before merging; checks on another machine
prove compilation and tests there, not sensor values on a Mac mini M4.

## License

MIT; see [LICENSE](LICENSE) and [NOTICE](NOTICE).
