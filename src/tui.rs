//! Responsive one-panel TUI: CPU, GPU, RAM, disk I/O, network, overall
//! Power. Nothing else. Tokyo Night colours, one identity colour per
//! component; NO_COLOR or TERM=dumb switches to plain ASCII.
//!
//! Compact at every size: no blank spacer rows, the panel is exactly as
//! tall as its content and draw() centres it in a taller terminal.
//! Breakpoints (width):
//! - wide (>= 92): two columns in a panel capped at 84 wide, 12 rows tall,
//!   PERFORMANCE left, DISK / NETWORK / POWER right;
//! - medium (56..=91): one column capped at 72 wide, 16 rows tall, with
//!   CPU / GPU / RAM as one-line label + bar + value rows;
//! - narrow (< 56): the same one-column stack at terminal width.
//!
//! Every group has a muted header (PERFORMANCE, DISK, NETWORK, POWER) and the
//! same vertical rhythm. Disk rows are Read/Write and network rows are
//! Download/Upload under their headers, never bare R/W or Net. Values are
//! bold and right-aligned on one edge per column; units are muted.

use std::io::{self, IsTerminal, Write};
use std::time::{Duration, Instant};

use crossterm::cursor::{Hide, MoveTo, Show};
use crossterm::event::{self, Event, KeyCode, KeyEvent, KeyEventKind, KeyModifiers};
use crossterm::style::{
    Attribute, Color, Print, ResetColor, SetAttribute, SetBackgroundColor, SetForegroundColor,
};
use crossterm::terminal::{
    disable_raw_mode, enable_raw_mode, size, Clear, ClearType, EnterAlternateScreen,
    LeaveAlternateScreen,
};
use crossterm::{ExecutableCommand, QueueableCommand};

use crate::model::{bar, format_percent_x10, format_power_mw, format_ram, format_rate, Snapshot};
use crate::sampler;

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Role {
    Text,
    Muted,
    Border,
    Cpu,
    Gpu,
    Ram,
    Io,
    Power,
    Live,
}

#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Segment {
    pub text: String,
    pub role: Role,
    pub bold: bool,
    /// Paint `role` as the background: bar fills use spaces on a coloured
    /// background so the fill renders as one solid band instead of a row
    /// of segmented block glyphs.
    pub background: bool,
}

#[derive(Clone, Debug, Default, PartialEq, Eq)]
pub struct Line {
    pub segments: Vec<Segment>,
}

impl Line {
    fn new(segments: Vec<Segment>) -> Self {
        Line { segments }
    }

    #[cfg(test)]
    pub fn plain(&self) -> String {
        self.segments.iter().map(|s| s.text.as_str()).collect()
    }
}

fn seg(text: impl Into<String>, role: Role) -> Segment {
    Segment {
        text: text.into(),
        role,
        bold: false,
        background: false,
    }
}

fn seg_bold(text: impl Into<String>, role: Role) -> Segment {
    Segment {
        text: text.into(),
        role,
        bold: true,
        background: false,
    }
}

/// Segments for a bar: full cells become spaces on the component
/// background (solid, unsegmented), the sub-cell remainder keeps its
/// partial-block glyph in the foreground so accuracy is unchanged.
fn bar_segments(filled: &str, track: &str, role: Role, ascii: bool) -> Vec<Segment> {
    if ascii {
        return vec![
            seg(filled.to_string(), role),
            seg(track.to_string(), Role::Muted),
        ];
    }
    let full = filled.chars().filter(|c| *c == '█').count();
    let partial: String = filled.chars().filter(|c| *c != '█').collect();
    let mut segments = Vec::new();
    if full > 0 {
        segments.push(Segment {
            text: " ".repeat(full),
            role,
            bold: false,
            background: true,
        });
    }
    if !partial.is_empty() {
        segments.push(seg(partial, role));
    }
    segments.push(seg(track.to_string(), Role::Muted));
    segments
}

fn display_width(text: &str) -> usize {
    text.chars().count()
}

fn line_width(line: &Line) -> usize {
    line.segments.iter().map(|s| display_width(&s.text)).sum()
}

fn pad_to(text: &str, width: usize) -> String {
    let mut out = text.to_string();
    while display_width(&out) < width {
        out.push(' ');
    }
    out
}

fn pad_line(mut line: Line, width: usize) -> Line {
    let used = line_width(&line);
    if used < width {
        line.segments
            .push(seg(" ".repeat(width - used), Role::Text));
    }
    line
}

/// A value right-aligned in `width`: the number bold, the unit muted, so
/// the eye lands on the digits. Unavailable stays a muted `--`.
fn value_segments(value: &str, width: usize) -> Vec<Segment> {
    let pad = width.saturating_sub(display_width(value));
    let mut segments = vec![seg(" ".repeat(pad), Role::Text)];
    if value == "--" {
        segments.push(seg_bold(value.to_string(), Role::Muted));
    } else if let Some(number) = value.strip_suffix('%') {
        segments.push(seg_bold(number.to_string(), Role::Text));
        segments.push(seg("%".to_string(), Role::Muted));
    } else if let Some(space) = value.find(' ') {
        let (number, unit) = value.split_at(space);
        segments.push(seg_bold(number.to_string(), Role::Text));
        segments.push(seg(unit.to_string(), Role::Muted));
    } else {
        segments.push(seg_bold(value.to_string(), Role::Text));
    }
    segments
}

/// Muted group header with a quiet rule filling the column: `DISK ─────`.
fn group_header(name: &str, width: usize, ascii: bool) -> Line {
    let rule = if ascii { "-" } else { "─" };
    let used = display_width(name) + 1;
    Line::new(vec![
        seg_bold(name.to_string(), Role::Muted),
        seg(" ".to_string(), Role::Text),
        seg(rule.repeat(width.saturating_sub(used)), Role::Border),
    ])
}

/// One PERFORMANCE metric. Spacious: label and value on one line, a full-width
/// bar beneath. Compact: label, bar, and value share one line.
fn metric_block(
    label: &str,
    fraction: Option<f64>,
    value: String,
    col: usize,
    ascii: bool,
    role: Role,
    spacious: bool,
) -> Vec<Line> {
    if spacious {
        let (filled, track) = bar(fraction, col, ascii);
        let mut head = vec![seg_bold(label.to_string(), role)];
        head.extend(value_segments(
            &value,
            col.saturating_sub(display_width(label)),
        ));
        vec![
            Line::new(head),
            Line::new(bar_segments(&filled, &track, role, ascii)),
        ]
    } else {
        let value_width = if col >= 48 { 18 } else { 13 };
        let bar_width = col.saturating_sub(6 + 2 + value_width).max(6);
        let (filled, track) = bar(fraction, bar_width, ascii);
        let mut segments = vec![seg_bold(pad_to(label, 6), role)];
        segments.extend(bar_segments(&filled, &track, role, ascii));
        segments.push(seg("  ".to_string(), Role::Text));
        segments.extend(value_segments(&value, value_width));
        vec![Line::new(segments)]
    }
}

/// One I/O or Power row: indented label, value on the column's right edge.
/// `arrow` (download/upload) carries the component colour; the word stays
/// neutral so the row reads as a word first, a symbol second.
fn value_row(
    label: &str,
    arrow: Option<&str>,
    value: String,
    col: usize,
    role: Role,
    activity: Option<Option<bool>>,
    ascii: bool,
) -> Line {
    // Activity dot: accent when the current rate is > 0, muted when it is
    // exactly 0, hollow muted when unavailable. It claims presence only,
    // never magnitude. The label word always starts in the same column;
    // the arrow sits in the gutter before it.
    // `None` means no dot at all (Power: activity is meaningless there);
    // the gutter stays so labels align with Disk/Network.
    let (dot, dot_role, dot_bold) = match activity {
        Some(Some(true)) => (if ascii { "*" } else { "●" }, role, true),
        Some(Some(false)) => (if ascii { "." } else { "●" }, Role::Muted, false),
        Some(None) => (if ascii { "o" } else { "○" }, Role::Muted, false),
        None => (" ", Role::Muted, false),
    };
    let mut segments = vec![seg("  ".to_string(), Role::Text)];
    let mut used = 2;
    if dot_bold {
        segments.push(seg_bold(dot.to_string(), dot_role));
    } else {
        segments.push(seg(dot.to_string(), dot_role));
    }
    segments.push(seg(" ".to_string(), Role::Text));
    used += 2;
    if let Some(arrow) = arrow {
        segments.push(seg_bold(arrow.to_string(), role));
        segments.push(seg(" ".to_string(), Role::Text));
    } else {
        segments.push(seg("  ".to_string(), Role::Text));
    }
    used += 2;
    segments.push(seg(label.to_string(), Role::Text));
    used += display_width(label);
    segments.extend(value_segments(&value, col.saturating_sub(used)));
    Line::new(segments)
}

fn join_sections(sections: Vec<Vec<Line>>) -> Vec<Line> {
    sections.into_iter().flatten().collect()
}

#[derive(Clone, Copy, PartialEq, Eq)]
enum Breakpoint {
    Wide,
    Medium,
    Narrow,
}

/// Render the panel as styled lines. Pure: terminal size and mode are
/// inputs, so every breakpoint is unit-testable. Resize simply re-renders
/// at the new size.
pub fn render_lines(
    snapshot: &Snapshot,
    interval_s: u64,
    paused: bool,
    width: u16,
    height: u16,
    ascii: bool,
) -> Vec<Line> {
    let width = (width as usize).max(20);
    let height = (height as usize).max(8);
    let breakpoint = if width >= 92 {
        Breakpoint::Wide
    } else if width >= 56 {
        Breakpoint::Medium
    } else {
        Breakpoint::Narrow
    };
    // Compact caps: labels and values stay close instead of stretching
    // across a wide terminal.
    let panel = match breakpoint {
        Breakpoint::Wide => (width - 4).min(84),
        Breakpoint::Medium => (width - 4).min(72),
        Breakpoint::Narrow => width - 2,
    }
    .max(20)
    .min(width);
    let inner = panel.saturating_sub(4).max(16);
    let (col_left, col_right) = match breakpoint {
        Breakpoint::Wide => {
            let left = (inner - 3) / 2;
            (left, inner - 3 - left)
        }
        _ => (inner, inner),
    };

    let (tl, tr, bl, br, horiz, vert) = if ascii {
        ("+", "+", "+", "+", "-", "|")
    } else {
        ("╭", "╮", "╰", "╯", "─", "│")
    };
    let border_line = |left: &str, right: &str| {
        Line::new(vec![seg(
            format!("{left}{}{right}", horiz.repeat(panel.saturating_sub(2))),
            Role::Border,
        )])
    };
    let frame = |content: Line| {
        let content = pad_line(content, inner);
        let mut segments = vec![seg(format!("{vert} "), Role::Border)];
        segments.extend(content.segments);
        segments.push(seg(format!(" {vert}"), Role::Border));
        Line { segments }
    };

    let dot = if ascii { "*" } else { "●" };
    let right = if paused {
        format!("paused {} {interval_s}s", if ascii { "-" } else { "·" })
    } else {
        format!("{interval_s}s")
    };
    let title_width = 2 + display_width("M4 Monitor");
    let gap = inner
        .saturating_sub(title_width + display_width(&right))
        .max(1);
    let header = Line::new(vec![
        seg(
            dot.to_string(),
            if paused { Role::Power } else { Role::Live },
        ),
        seg_bold(" M4 Monitor".to_string(), Role::Text),
        seg(" ".repeat(gap), Role::Text),
        seg(right, Role::Muted),
    ]);

    // Wide has room for the full "9.3 GiB / 16.0 GiB" on the RAM label
    // row; the one-line compact rows keep the shortened form so the
    // value never overflows its reserved width.
    let ram_value = if breakpoint == Breakpoint::Wide {
        format_ram(snapshot)
    } else {
        format_ram(snapshot).replace(" GiB / ", "/")
    };
    let (down, up) = if ascii { ("v", "^") } else { ("↓", "↑") };

    // Compact structure, no spacer rows. Wide: PERFORMANCE metrics keep
    // label/value over a full-column bar, with one blank under the
    // header so the RAM bar bottom-aligns with System; both columns are
    // exactly 8 rows. Medium/narrow: metrics collapse to one line each
    // and every group stacks, 12 content rows.
    let spacious = breakpoint == Breakpoint::Wide;
    let metrics = vec![
        metric_block(
            "CPU",
            snapshot.cpu_percent_x10.map(|v| v as f64 / 1000.0),
            format_percent_x10(snapshot.cpu_percent_x10),
            col_left,
            ascii,
            Role::Cpu,
            spacious,
        ),
        metric_block(
            "GPU",
            snapshot.gpu_percent_x10.map(|v| v as f64 / 1000.0),
            format_percent_x10(snapshot.gpu_percent_x10),
            col_left,
            ascii,
            Role::Gpu,
            spacious,
        ),
        metric_block(
            "RAM",
            snapshot.ram_fraction(),
            ram_value,
            col_left,
            ascii,
            Role::Ram,
            spacious,
        ),
    ];
    let mut system = vec![group_header("PERFORMANCE", col_left, ascii)];
    if spacious {
        system.push(Line::default());
    }
    system.extend(join_sections(metrics));

    let disk = vec![
        group_header("DISK", col_right, ascii),
        value_row(
            "Read",
            None,
            format_rate(snapshot.disk_read_bps),
            col_right,
            Role::Io,
            Some(snapshot.disk_read_bps.map(|v| v > 0)),
            ascii,
        ),
        value_row(
            "Write",
            None,
            format_rate(snapshot.disk_write_bps),
            col_right,
            Role::Io,
            Some(snapshot.disk_write_bps.map(|v| v > 0)),
            ascii,
        ),
    ];
    let network = vec![
        group_header("NETWORK", col_right, ascii),
        value_row(
            "Download",
            Some(down),
            format_rate(snapshot.network_down_bps),
            col_right,
            Role::Io,
            Some(snapshot.network_down_bps.map(|v| v > 0)),
            ascii,
        ),
        value_row(
            "Upload",
            Some(up),
            format_rate(snapshot.network_up_bps),
            col_right,
            Role::Io,
            Some(snapshot.network_up_bps.map(|v| v > 0)),
            ascii,
        ),
    ];
    let power = vec![
        group_header("POWER", col_right, ascii),
        value_row(
            "System",
            None,
            format_power_mw(snapshot.power_mw),
            col_right,
            Role::Power,
            None,
            ascii,
        ),
    ];

    let content = if breakpoint == Breakpoint::Wide {
        let left = system;
        let right = join_sections(vec![disk, network, power]);
        let rows = left.len().max(right.len());
        let divider = format!(" {vert} ");
        (0..rows)
            .map(|row| {
                let mut segments =
                    pad_line(left.get(row).cloned().unwrap_or_default(), col_left).segments;
                segments.push(seg(divider.clone(), Role::Border));
                segments.extend(
                    pad_line(right.get(row).cloned().unwrap_or_default(), col_right).segments,
                );
                Line::new(segments)
            })
            .collect()
    } else {
        join_sections(vec![system, disk, network, power])
    };

    let sep = if ascii { " - " } else { " · " };
    let pause_hint = if paused { "resume" } else { "pause" };
    let footer_text = if inner >= 36 {
        format!("q quit{sep}space {pause_hint}{sep}+/- interval")
    } else {
        format!("q{sep}space{sep}+/-")
    };
    let footer = Line::new(vec![seg(footer_text, Role::Muted)]);

    // The panel is exactly as tall as its content (wide 12 rows,
    // medium/narrow 16); draw() centres it in a taller terminal and
    // clips gracefully in a shorter one. Height only bounds that
    // clipping, it never stretches the layout.
    let _ = height;
    let mut lines = vec![border_line(tl, tr), frame(header)];
    lines.extend(content.into_iter().map(frame));
    lines.push(frame(footer));
    lines.push(border_line(bl, br));
    lines
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum KeyAction {
    Quit,
    TogglePause,
    IntervalDelta(i64),
    None,
}

pub fn key_action(key: KeyEvent) -> KeyAction {
    if key.kind == KeyEventKind::Release {
        return KeyAction::None;
    }
    match key.code {
        KeyCode::Char('c') | KeyCode::Char('C')
            if key.modifiers.contains(KeyModifiers::CONTROL) =>
        {
            KeyAction::Quit
        }
        KeyCode::Char('q') | KeyCode::Char('Q') => KeyAction::Quit,
        KeyCode::Char(' ') | KeyCode::Char('p') | KeyCode::Char('P') => KeyAction::TogglePause,
        KeyCode::Char('+') | KeyCode::Char('=') => KeyAction::IntervalDelta(1),
        KeyCode::Char('-') | KeyCode::Char('_') => KeyAction::IntervalDelta(-1),
        _ => KeyAction::None,
    }
}

fn role_color(role: Role) -> Color {
    // Tokyo Night, restrained. No warning bands are invented for Power.
    match role {
        Role::Text => Color::Rgb {
            r: 192,
            g: 202,
            b: 245,
        },
        Role::Muted => Color::Rgb {
            r: 86,
            g: 95,
            b: 137,
        },
        Role::Border => Color::Rgb {
            r: 65,
            g: 72,
            b: 104,
        },
        Role::Cpu => Color::Rgb {
            r: 122,
            g: 162,
            b: 247,
        },
        Role::Gpu => Color::Rgb {
            r: 187,
            g: 154,
            b: 247,
        },
        Role::Ram => Color::Rgb {
            r: 115,
            g: 218,
            b: 202,
        },
        Role::Io => Color::Rgb {
            r: 125,
            g: 207,
            b: 255,
        },
        // Gold, distinct from any amber warning tone.
        Role::Power => Color::Rgb {
            r: 212,
            g: 160,
            b: 23,
        },
        Role::Live => Color::Rgb {
            r: 158,
            g: 206,
            b: 106,
        },
    }
}

struct TerminalGuard {
    active: bool,
}

impl TerminalGuard {
    fn enter() -> io::Result<Self> {
        enable_raw_mode()?;
        let mut stdout = io::stdout();
        if let Err(e) = stdout
            .execute(EnterAlternateScreen)
            .and_then(|out| out.execute(Hide))
        {
            let _ = disable_raw_mode();
            return Err(e);
        }
        Ok(TerminalGuard { active: true })
    }

    fn restore(&mut self) {
        if !self.active {
            return;
        }
        self.active = false;
        let mut stdout = io::stdout();
        let _ = stdout.execute(Show);
        let _ = stdout.execute(LeaveAlternateScreen);
        let _ = disable_raw_mode();
        let _ = stdout.flush();
    }
}

impl Drop for TerminalGuard {
    fn drop(&mut self) {
        self.restore();
    }
}

fn install_panic_restore() {
    let original = std::panic::take_hook();
    std::panic::set_hook(Box::new(move |info| {
        let mut stdout = io::stdout();
        let _ = stdout.execute(Show);
        let _ = stdout.execute(LeaveAlternateScreen);
        let _ = disable_raw_mode();
        let _ = stdout.flush();
        original(info);
    }));
}

fn draw(
    stdout: &mut io::Stdout,
    snapshot: &Snapshot,
    interval_s: u64,
    paused: bool,
    ascii: bool,
    color: bool,
) -> io::Result<()> {
    let (width, height) = size().unwrap_or((80, 24));
    let lines = render_lines(snapshot, interval_s, paused, width, height, ascii);
    let panel_width = lines.iter().map(line_width).max().unwrap_or(0);
    let x_offset = (width as usize).saturating_sub(panel_width) / 2;
    let y_offset = (height as usize).saturating_sub(lines.len()) / 2;
    stdout.queue(Clear(ClearType::All))?;
    for (row, line) in lines.iter().enumerate() {
        let row = row + y_offset;
        if row >= height as usize {
            break;
        }
        stdout.queue(MoveTo(x_offset as u16, row as u16))?;
        let mut remaining = (width as usize).saturating_sub(x_offset);
        for segment in &line.segments {
            if remaining == 0 {
                break;
            }
            let text: String = segment.text.chars().take(remaining).collect();
            remaining -= text.chars().count();
            if color {
                if segment.background {
                    stdout.queue(SetBackgroundColor(role_color(segment.role)))?;
                } else {
                    stdout.queue(SetForegroundColor(role_color(segment.role)))?;
                }
                if segment.bold {
                    stdout.queue(SetAttribute(Attribute::Bold))?;
                }
            }
            stdout.queue(Print(text))?;
            if color && segment.background {
                stdout.queue(ResetColor)?;
            }
            if color && segment.bold {
                stdout.queue(SetAttribute(Attribute::NormalIntensity))?;
            }
        }
        if color {
            stdout.queue(ResetColor)?;
        }
    }
    stdout.flush()
}

pub fn run(mut interval_s: u64) -> io::Result<()> {
    if !io::stdout().is_terminal() {
        return Err(io::Error::new(
            io::ErrorKind::Unsupported,
            "m4-monitor needs an interactive terminal",
        ));
    }
    let term = std::env::var("TERM").unwrap_or_default();
    let ascii = term.is_empty() || term == "dumb" || std::env::var_os("NO_COLOR").is_some();
    let color = !ascii;

    install_panic_restore();
    let mut guard = TerminalGuard::enter()?;
    let mut stdout = io::stdout();

    let mut paused = false;
    let mut snapshot = sampler::sample();
    let mut last_sample = Instant::now();
    draw(&mut stdout, &snapshot, interval_s, paused, ascii, color)?;

    loop {
        let timeout = if paused {
            Duration::from_millis(100)
        } else {
            let deadline = last_sample + Duration::from_secs(interval_s);
            deadline
                .saturating_duration_since(Instant::now())
                .min(Duration::from_millis(100))
        };

        if event::poll(timeout)? {
            match event::read()? {
                Event::Key(key) => match key_action(key) {
                    KeyAction::Quit => break,
                    KeyAction::TogglePause => {
                        paused = !paused;
                        if !paused {
                            sampler::reset_baselines();
                            snapshot = sampler::sample();
                            last_sample = Instant::now();
                        }
                        draw(&mut stdout, &snapshot, interval_s, paused, ascii, color)?;
                    }
                    KeyAction::IntervalDelta(delta) => {
                        let next = (interval_s as i64 + delta).clamp(1, 10) as u64;
                        if next != interval_s {
                            interval_s = next;
                            draw(&mut stdout, &snapshot, interval_s, paused, ascii, color)?;
                        }
                    }
                    KeyAction::None => {}
                },
                Event::Resize(_, _) => {
                    draw(&mut stdout, &snapshot, interval_s, paused, ascii, color)?;
                }
                _ => {}
            }
        }

        if !paused && last_sample.elapsed() >= Duration::from_secs(interval_s) {
            snapshot = sampler::sample();
            last_sample = Instant::now();
            draw(&mut stdout, &snapshot, interval_s, paused, ascii, color)?;
        }
    }

    guard.restore();
    Ok(())
}

#[cfg(test)]
mod tests {
    use super::*;

    fn sample_snapshot() -> Snapshot {
        Snapshot {
            cpu_percent_x10: Some(123),
            gpu_percent_x10: Some(140),
            ram_used_bytes: Some(9_988_769_792), // 9.3 GiB
            ram_total_bytes: Some(17_179_869_184),
            disk_read_bps: Some(2 * 1024 * 1024),
            disk_write_bps: Some(1024 * 1024),
            network_down_bps: Some(1024 * 1024),
            network_up_bps: Some(128 * 1024),
            power_mw: Some(3700),
        }
    }

    fn plain(lines: &[Line]) -> Vec<String> {
        lines.iter().map(|l| l.plain()).collect()
    }

    fn assert_group_labels(all: &str) {
        for label in [
            "PERFORMANCE",
            "DISK",
            "Read",
            "Write",
            "NETWORK",
            "Download",
            "Upload",
            "POWER",
            "System",
        ] {
            assert!(all.contains(label), "missing {label}");
        }
        // The rejected shorthand never comes back.
        assert!(!all.contains("Net "), "bare Net label");
        assert!(!all.contains("Disk  R"), "bare R label");
        for forbidden in ["NPU", "ANE", "SMART", "fan", "load average", "tick"] {
            assert!(!all.contains(forbidden), "unexpected {forbidden}");
        }
    }

    #[test]
    fn wide_compact_119x30() {
        let lines = plain(&render_lines(&sample_snapshot(), 2, false, 119, 30, false));
        // Compact wide panel: capped at 84 wide, exactly 12 rows tall.
        assert_eq!(lines[0].chars().count(), 84);
        assert_eq!(lines.len(), 12);
        for line in &lines {
            assert_eq!(line.chars().count(), 84, "ragged row: {line:?}");
            // No blank spacer rows anywhere in the panel.
            assert!(
                !line.trim_matches(|c| c == '│' || c == ' ').is_empty(),
                "blank row: {line:?}"
            );
        }
        let all = lines.join("\n");
        assert_group_labels(&all);
        // PERFORMANCE and DISK headers share a row: two columns.
        let header_row = lines.iter().find(|l| l.contains("PERFORMANCE")).unwrap();
        assert!(header_row.contains("DISK"), "{header_row:?}");
        assert!(header_row.contains('│'));
        // The one alignment blank sits in the left column under the
        // PERFORMANCE header, beside Disk Read, so the RAM bar row
        // bottom-aligns with System.
        let read_row = lines.iter().find(|l| l.contains("Read")).unwrap();
        let left_of_read = read_row.split('│').nth(1).unwrap();
        assert!(left_of_read.trim().is_empty(), "{read_row:?}");
        assert!(read_row.ends_with("2.0 MiB/s │"), "{read_row:?}");
        let system_row = lines.iter().position(|l| l.contains("System")).unwrap();
        assert_eq!(system_row, lines.len() - 3);
        // CPU value and Disk Write share a row, each on its column's
        // right edge; Download/Upload carry their arrows.
        let cpu_row = lines.iter().find(|l| l.contains("CPU")).unwrap();
        assert!(cpu_row.contains("12.3%"), "{cpu_row:?}");
        assert!(cpu_row.contains("Write"), "{cpu_row:?}");
        assert!(cpu_row.ends_with("1.0 MiB/s │"), "{cpu_row:?}");
        assert!(all.contains("↓ Download"));
        assert!(all.contains("↑ Upload"));
        assert!(all.contains("128.0 KiB/s │"));
        assert!(all.contains("3.70 W │"));
        assert!(all.contains("9.3 GiB / 16.0 GiB"));
        // Sublabels form one vertical column in the right half.
        let col_of = |needle: &str| {
            let line = lines.iter().find(|l| l.contains(needle)).unwrap();
            let byte = line.find(needle).unwrap();
            line[..byte].chars().count()
        };
        assert_eq!(col_of("Read"), col_of("Write"));
        assert_eq!(col_of("Download"), col_of("Read"));
        assert_eq!(col_of("Upload"), col_of("Read"));
    }

    #[test]
    fn medium_compact_one_column_80x30() {
        let lines = plain(&render_lines(&sample_snapshot(), 2, false, 80, 30, false));
        // Compact medium panel: capped at 72 wide, exactly 16 rows tall.
        assert_eq!(lines[0].chars().count(), 72);
        assert_eq!(lines.len(), 16);
        for line in &lines {
            assert_eq!(line.chars().count(), 72, "ragged row: {line:?}");
            assert!(
                !line.trim_matches(|c| c == '│' || c == ' ').is_empty(),
                "blank row: {line:?}"
            );
        }
        let all = lines.join("\n");
        assert_group_labels(&all);
        // One column: no divider, only the two border strokes per row.
        for line in &lines[1..lines.len() - 1] {
            assert_eq!(line.matches('│').count(), 2, "{line:?}");
        }
        // Compact: CPU label, bar, and value share one line.
        let cpu = lines.iter().position(|l| l.contains("CPU")).unwrap();
        assert!(lines[cpu].contains("12.3% │"), "{:?}", lines[cpu]);
        assert!(lines[cpu].contains('─'), "{:?}", lines[cpu]);
        // Fill is background spaces, not segmented block glyphs.
        let cpu_line = &render_lines(&sample_snapshot(), 2, false, 80, 30, false)[cpu];
        assert!(cpu_line
            .segments
            .iter()
            .any(|s| s.background && s.role == Role::Cpu));
        assert!(!lines[cpu].contains('█'));
        // All six metrics present, RAM in shortened form.
        for value in ["14.0% │", "9.3/16.0 GiB │", "3.70 W │"] {
            assert!(all.contains(value), "missing {value}");
        }
        assert!(all.contains("↓ Download") && all.contains("1.0 MiB/s │"));
    }

    #[test]
    fn narrow_stacked_60x20_and_40x16() {
        for (width, height) in [(60u16, 20u16), (40, 16)] {
            let lines = plain(&render_lines(
                &sample_snapshot(),
                2,
                false,
                width,
                height,
                false,
            ));
            assert!(
                lines.len() <= height as usize,
                "{width}x{height}: {} lines",
                lines.len()
            );
            if width == 40 {
                // Narrow compact panel fills 40x16 exactly.
                assert_eq!(lines.len(), 16);
                assert_eq!(lines[0].chars().count(), 38);
            }
            for line in &lines {
                assert!(
                    line.chars().count() <= width as usize,
                    "{width}x{height} too wide: {line:?}"
                );
                assert!(line.ends_with('│') || line.ends_with('╮') || line.ends_with('╯'));
            }
            let all = lines.join("\n");
            assert_group_labels(&all);
            // Nothing truncates: every value reaches the right edge.
            for value in ["12.3% │", "2.0 MiB/s │", "128.0 KiB/s │", "3.70 W │"] {
                assert!(all.contains(value), "{width}x{height} missing {value}");
            }
        }
    }

    #[test]
    fn short_wide_still_fits() {
        let lines = plain(&render_lines(&sample_snapshot(), 2, false, 120, 14, false));
        assert!(lines.len() <= 14, "{} lines", lines.len());
        assert_group_labels(&lines.join("\n"));
    }

    #[test]
    fn ascii_fallback() {
        let lines = plain(&render_lines(&sample_snapshot(), 2, true, 90, 24, true));
        let all = lines.join("\n");
        assert!(all.is_ascii());
        assert!(all.starts_with('+'));
        assert!(all.contains("* M4 Monitor"));
        assert!(all.contains("paused - 2s"));
        assert!(all.contains("DISK -"));
        assert!(all.contains("v Download"));
        assert!(all.contains("^ Upload"));
        assert_group_labels(&all);
    }

    #[test]
    fn unavailable_is_dashes_not_zero() {
        let lines = plain(&render_lines(
            &Snapshot::default(),
            2,
            false,
            120,
            30,
            false,
        ));
        let all = lines.join("\n");
        assert!(all.contains("CPU"));
        assert!(all.contains("--"));
        assert!(!all.contains("0.0%"));
        assert!(!all.contains("0 B/s"));
        assert!(!all.contains("0.00 W"));
    }

    #[test]
    fn activity_dot_states() {
        let mut snap = sample_snapshot();
        snap.disk_write_bps = Some(0);
        snap.network_up_bps = None;
        let lines = render_lines(&snap, 2, false, 120, 30, false);
        let dot_of = |label: &str| {
            let line = lines
                .iter()
                .find(|l| l.plain().contains(label))
                .unwrap_or_else(|| panic!("no {label}"));
            line.segments
                .iter()
                .find(|s| s.text == "●" || s.text == "○")
                .unwrap_or_else(|| panic!("no dot for {label}"))
                .clone()
        };
        // Active: accent + bold. Zero: muted filled. Unavailable: hollow.
        assert_eq!(dot_of("Read").role, Role::Io);
        assert!(dot_of("Read").bold);
        assert_eq!(dot_of("Write").role, Role::Muted);
        assert!(!dot_of("Write").bold);
        assert_eq!(dot_of("Upload").text, "○");
        // Power carries no activity dot; its label still aligns.
        let system = lines.iter().find(|l| l.plain().contains("System")).unwrap();
        assert!(!system
            .segments
            .iter()
            .any(|s| s.text == "●" || s.text == "○"));
        let col = |needle: &str| {
            let line = lines.iter().find(|l| l.plain().contains(needle)).unwrap();
            let plain = line.plain();
            plain[..plain.find(needle).unwrap()].chars().count()
        };
        assert_eq!(col("System"), col("Read"));
        // ASCII equivalents.
        let ascii = plain(&render_lines(&snap, 2, false, 90, 24, true)).join("\n");
        assert!(ascii.contains("*   Read"), "{ascii}");
        assert!(ascii.contains(".   Write"), "{ascii}");
        assert!(ascii.contains("o ^ Upload"), "{ascii}");
    }

    #[test]
    fn tall_terminal_panel_fits_content() {
        // 119x30 (Khan's screenshot) and taller: the compact panel stays
        // 84x12 and is centred by draw(), with no blank rows inside the
        // border however tall the terminal gets.
        for height in [30u16, 40] {
            let lines = plain(&render_lines(
                &sample_snapshot(),
                2,
                false,
                119,
                height,
                false,
            ));
            assert_eq!(lines.len(), 12, "height {height}");
            assert_eq!(lines[0].chars().count(), 84);
            for line in &lines {
                assert!(
                    !line.trim_matches(|c| c == '│' || c == ' ').is_empty(),
                    "blank row at height {height}: {line:?}"
                );
            }
            let footer = lines.iter().position(|l| l.contains("q quit")).unwrap();
            assert_eq!(footer, lines.len() - 2);
        }
        let short = plain(&render_lines(&sample_snapshot(), 2, false, 120, 14, false));
        assert_eq!(short.len(), 12);
    }

    #[test]
    fn key_actions() {
        let press = |code, modifiers| KeyEvent::new(code, modifiers);
        assert_eq!(
            key_action(press(KeyCode::Char('q'), KeyModifiers::NONE)),
            KeyAction::Quit
        );
        assert_eq!(
            key_action(press(KeyCode::Char('c'), KeyModifiers::CONTROL)),
            KeyAction::Quit
        );
        assert_eq!(
            key_action(press(KeyCode::Char(' '), KeyModifiers::NONE)),
            KeyAction::TogglePause
        );
        assert_eq!(
            key_action(press(KeyCode::Char('+'), KeyModifiers::NONE)),
            KeyAction::IntervalDelta(1)
        );
        assert_eq!(
            key_action(press(KeyCode::Char('-'), KeyModifiers::NONE)),
            KeyAction::IntervalDelta(-1)
        );
    }
}
