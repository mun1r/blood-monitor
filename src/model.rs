//! Snapshot model and pure formatting/validation seams.
//!
//! The C sampler reports `-1` for unavailable. Validation here is a second
//! line of defence: out-of-range FFI values become unavailable instead of
//! being displayed. Nothing is smoothed or estimated.

#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub struct Snapshot {
    pub cpu_percent_x10: Option<i64>,
    pub gpu_percent_x10: Option<i64>,
    pub ram_used_bytes: Option<i64>,
    pub ram_total_bytes: Option<i64>,
    pub disk_read_bps: Option<i64>,
    pub disk_write_bps: Option<i64>,
    pub network_down_bps: Option<i64>,
    pub network_up_bps: Option<i64>,
    pub power_mw: Option<i64>,
}

impl Snapshot {
    pub fn ram_fraction(&self) -> Option<f64> {
        match (self.ram_used_bytes, self.ram_total_bytes) {
            (Some(used), Some(total)) if total > 0 && used >= 0 && used <= total => {
                Some(used as f64 / total as f64)
            }
            _ => None,
        }
    }
}

pub fn valid_percent_x10(value: i64) -> Option<i64> {
    (0..=1000).contains(&value).then_some(value)
}

pub fn valid_rate_bps(value: i64) -> Option<i64> {
    (value >= 0).then_some(value)
}

pub fn valid_power_mw(value: i64) -> Option<i64> {
    (1..500_000).contains(&value).then_some(value)
}

pub fn valid_ram(used: i64, total: i64) -> (Option<i64>, Option<i64>) {
    if total > 0 && used >= 0 && used <= total {
        (Some(used), Some(total))
    } else if total > 0 {
        (None, Some(total))
    } else {
        (None, None)
    }
}

#[cfg(test)]
/// Pure rate seam mirroring the C counter state: delta bytes over the
/// actual elapsed interval, unavailable outside 0.4..15 s.
pub fn rate_from_delta(delta_bytes: i64, elapsed_ms: i64) -> Option<i64> {
    if delta_bytes < 0 || !(400..=15_000).contains(&elapsed_ms) {
        return None;
    }
    Some(delta_bytes.saturating_mul(1000) / elapsed_ms)
}

#[cfg(test)]
/// Pure CPU seam mirroring the C sampler: busy/total tick deltas.
pub fn cpu_percent_x10_from_deltas(busy_delta: i64, total_delta: i64) -> Option<i64> {
    if total_delta <= 0 || busy_delta < 0 || busy_delta > total_delta {
        return None;
    }
    let pct = busy_delta as f64 / total_delta as f64 * 1000.0;
    Some((pct + 0.5) as i64)
}

pub fn format_percent_x10(value: Option<i64>) -> String {
    match value {
        Some(x10) => format!("{}.{}%", x10 / 10, x10 % 10),
        None => "--".to_string(),
    }
}

fn one_decimal(value: f64, unit: &str) -> String {
    let scaled = (value * 10.0 + 0.5) as u64;
    format!("{}.{} {}", scaled / 10, scaled % 10, unit)
}

pub fn format_bytes(bytes: i64) -> String {
    if bytes < 0 {
        return "--".to_string();
    }
    if bytes < 1024 {
        return format!("{bytes} B");
    }
    let kib = bytes as f64 / 1024.0;
    if kib < 1024.0 {
        return one_decimal(kib, "KiB");
    }
    let mib = kib / 1024.0;
    if mib < 1024.0 {
        return one_decimal(mib, "MiB");
    }
    one_decimal(mib / 1024.0, "GiB")
}

pub fn format_rate(bytes_per_second: Option<i64>) -> String {
    match bytes_per_second {
        None => "--".to_string(),
        // Small rates stay exact in B/s instead of rounding to a
        // misleading fraction of a KiB/s (original formatter rule).
        Some(bps) if bps < 10_240 => format!("{bps} B/s"),
        Some(bps) => format!("{}/s", format_bytes(bps)),
    }
}

pub fn format_ram(snapshot: &Snapshot) -> String {
    match (snapshot.ram_used_bytes, snapshot.ram_total_bytes) {
        (Some(used), Some(total)) => {
            format!("{} / {}", format_bytes(used), format_bytes(total))
        }
        _ => "--".to_string(),
    }
}

/// Milliwatts to watts with two decimals, rounding half up like the
/// original formatter: 3705 mW -> "3.71 W".
pub fn format_power_mw(value: Option<i64>) -> String {
    match value {
        Some(mw) => {
            let centi = (mw + 5) / 10;
            format!("{}.{:02} W", centi / 100, centi % 100)
        }
        None => "--".to_string(),
    }
}

const EIGHTHS: [char; 8] = [' ', '▏', '▎', '▍', '▌', '▋', '▊', '▉'];

/// A proportional bar. `fraction` is clamped to 0..=1; unavailable is an
/// empty track. Returns (filled, track) so the TUI can colour them apart.
pub fn bar(fraction: Option<f64>, width: usize, ascii: bool) -> (String, String) {
    if width == 0 {
        return (String::new(), String::new());
    }
    let fraction = fraction
        .filter(|f| f.is_finite())
        .map(|f| f.clamp(0.0, 1.0))
        .unwrap_or(0.0);
    if ascii {
        let filled = (fraction * width as f64 + 0.5) as usize;
        let filled = filled.min(width);
        return ("#".repeat(filled), "-".repeat(width - filled));
    }
    let eighths = (fraction * (width * 8) as f64 + 0.5) as usize;
    let eighths = eighths.min(width * 8);
    let full = eighths / 8;
    let rem = eighths % 8;
    let mut filled = "█".repeat(full);
    let mut used = full;
    if rem > 0 && used < width {
        filled.push(EIGHTHS[rem]);
        used += 1;
    }
    (filled, "░".repeat(width - used))
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn percent_boundaries() {
        assert_eq!(valid_percent_x10(-1), None);
        assert_eq!(valid_percent_x10(0), Some(0));
        assert_eq!(valid_percent_x10(1000), Some(1000));
        assert_eq!(valid_percent_x10(1001), None);
        assert_eq!(format_percent_x10(Some(0)), "0.0%");
        assert_eq!(format_percent_x10(Some(123)), "12.3%");
        assert_eq!(format_percent_x10(Some(1000)), "100.0%");
        assert_eq!(format_percent_x10(None), "--");
    }

    #[test]
    fn byte_and_rate_boundaries() {
        assert_eq!(format_bytes(0), "0 B");
        assert_eq!(format_bytes(1023), "1023 B");
        assert_eq!(format_bytes(1024), "1.0 KiB");
        // Just below the MiB promotion threshold stays KiB (rounded).
        assert_eq!(format_bytes(1024 * 1024 - 1), "1024.0 KiB");
        assert_eq!(format_bytes(1024 * 1024), "1.0 MiB");
        assert_eq!(format_bytes(16 * 1024 * 1024 * 1024), "16.0 GiB");

        assert_eq!(format_rate(None), "--");
        assert_eq!(format_rate(Some(0)), "0 B/s");
        assert_eq!(format_rate(Some(10_239)), "10239 B/s");
        assert_eq!(format_rate(Some(10_240)), "10.0 KiB/s");
        assert_eq!(format_rate(Some(2 * 1024 * 1024)), "2.0 MiB/s");
    }

    #[test]
    fn power_rounding_boundaries() {
        assert_eq!(format_power_mw(None), "--");
        assert_eq!(format_power_mw(Some(3700)), "3.70 W");
        assert_eq!(format_power_mw(Some(3704)), "3.70 W");
        assert_eq!(format_power_mw(Some(3705)), "3.71 W");
        assert_eq!(valid_power_mw(0), None);
        assert_eq!(valid_power_mw(499_999), Some(499_999));
        assert_eq!(valid_power_mw(500_000), None);
    }

    #[test]
    fn ram_validation() {
        assert_eq!(valid_ram(9, 16), (Some(9), Some(16)));
        assert_eq!(valid_ram(17, 16), (None, Some(16)));
        assert_eq!(valid_ram(-1, 16), (None, Some(16)));
        assert_eq!(valid_ram(9, 0), (None, None));
        let snap = Snapshot {
            ram_used_bytes: Some(8),
            ram_total_bytes: Some(16),
            ..Snapshot::default()
        };
        assert_eq!(snap.ram_fraction(), Some(0.5));
    }

    #[test]
    fn rate_elapsed_window() {
        assert_eq!(rate_from_delta(1000, 399), None);
        assert_eq!(rate_from_delta(1000, 400), Some(2500));
        assert_eq!(rate_from_delta(2000, 2000), Some(1000));
        assert_eq!(rate_from_delta(1000, 15_000), Some(66));
        assert_eq!(rate_from_delta(1000, 15_001), None);
        assert_eq!(rate_from_delta(-1, 2000), None);
    }

    #[test]
    fn cpu_delta_seam() {
        assert_eq!(cpu_percent_x10_from_deltas(0, 100), Some(0));
        assert_eq!(cpu_percent_x10_from_deltas(123, 1000), Some(123));
        assert_eq!(cpu_percent_x10_from_deltas(100, 100), Some(1000));
        assert_eq!(cpu_percent_x10_from_deltas(101, 100), None);
        assert_eq!(cpu_percent_x10_from_deltas(1, 0), None);
    }

    #[test]
    fn bars() {
        assert_eq!(bar(Some(0.0), 10, false), (String::new(), "░".repeat(10)));
        assert_eq!(bar(Some(1.0), 10, false), ("█".repeat(10), String::new()));
        assert_eq!(bar(None, 10, false), (String::new(), "░".repeat(10)));
        let (filled, track) = bar(Some(0.5), 10, false);
        assert_eq!(filled.chars().count() + track.chars().count(), 10);
        assert_eq!(bar(Some(0.5), 10, true), ("#####".into(), "-----".into()));
        assert_eq!(bar(Some(2.0), 4, true), ("####".into(), String::new()));
        assert_eq!(bar(Some(f64::NAN), 4, true), (String::new(), "----".into()));
    }
}
