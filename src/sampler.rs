//! Safe wrapper over the trimmed C sampler (`native/sampler.c`).
//!
//! The sampler is single-threaded state (baselines and cached services),
//! so sampling is funnelled through one mutex even though the app itself
//! only samples from the main loop.

use std::ffi::c_int;
use std::sync::Mutex;

use crate::model::{valid_percent_x10, valid_power_mw, valid_ram, valid_rate_bps, Snapshot};

#[repr(C)]
#[derive(Clone, Copy)]
struct RawSnapshot {
    cpu_percent_x10: i64,
    gpu_percent_x10: i64,
    ram_used_bytes: i64,
    ram_total_bytes: i64,
    disk_read_bps: i64,
    disk_write_bps: i64,
    network_down_bps: i64,
    network_up_bps: i64,
    power_mw: i64,
}

extern "C" {
    fn m4_sample(out: *mut RawSnapshot) -> c_int;
    fn m4_reset_baselines();
}

static SAMPLER_LOCK: Mutex<()> = Mutex::new(());

pub fn sample() -> Snapshot {
    let _guard = SAMPLER_LOCK.lock().unwrap_or_else(|e| e.into_inner());
    let mut raw = RawSnapshot {
        cpu_percent_x10: -1,
        gpu_percent_x10: -1,
        ram_used_bytes: -1,
        ram_total_bytes: -1,
        disk_read_bps: -1,
        disk_write_bps: -1,
        network_down_bps: -1,
        network_up_bps: -1,
        power_mw: -1,
    };
    // SAFETY: `raw` is a valid, correctly aligned RawSnapshot matching the
    // C struct in native/sampler.h; the call is serialized by SAMPLER_LOCK.
    unsafe {
        m4_sample(&mut raw);
    }
    let (ram_used_bytes, ram_total_bytes) = valid_ram(raw.ram_used_bytes, raw.ram_total_bytes);
    Snapshot {
        cpu_percent_x10: valid_percent_x10(raw.cpu_percent_x10),
        gpu_percent_x10: valid_percent_x10(raw.gpu_percent_x10),
        ram_used_bytes,
        ram_total_bytes,
        disk_read_bps: valid_rate_bps(raw.disk_read_bps),
        disk_write_bps: valid_rate_bps(raw.disk_write_bps),
        network_down_bps: valid_rate_bps(raw.network_down_bps),
        network_up_bps: valid_rate_bps(raw.network_up_bps),
        power_mw: valid_power_mw(raw.power_mw),
    }
}

/// Drop CPU/disk/network baselines (used when resuming from pause so the
/// first tick after resume reports those rates unavailable, not a spike
/// averaged over the paused interval).
pub fn reset_baselines() {
    let _guard = SAMPLER_LOCK.lock().unwrap_or_else(|e| e.into_inner());
    // SAFETY: no arguments; serialized by SAMPLER_LOCK.
    unsafe {
        m4_reset_baselines();
    }
}
