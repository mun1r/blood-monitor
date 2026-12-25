//! One-panel TUI: CPU, GPU, RAM, disk I/O, network, overall Power.
//! Nothing else. Restrained Tokyo Night colours; NO_COLOR or TERM=dumb
//! switches to plain ASCII.

use std::io::{self, IsTerminal, Write};
use std::time::{Duration, Instant};

use crossterm::cursor::{Hide, MoveTo, Show};
use crossterm::event::{self, Event, KeyCode, KeyEvent, KeyEventKind, KeyModifiers};
use crossterm::style::{Attribute, Color, Print, ResetColor, SetAttribute, SetForegroundColor};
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
}

#[derive(Clone, Debug, Default, PartialEq, Eq)]
pub struct Line {
    pub segments: Vec<Segment>,
}

impl Line {
    fn new(segments: Vec<(String, Role)>) -> Self {
        Line {
            segments: segments
                .into_iter()
                .map(|(text, role)| Segment {
                    text,
                    role,
                    bold: false,
                })
                .collect(),
        }
    }

    #[cfg(test)]
    pub fn plain(&self) -> String {
        self.segments.iter().map(|s| s.text.as_str()).collect()
    }
}

fn seg(text: impl Into<String>, role: Role) -> (String, Role) {
    (text.into(), role)
}

impl Line {
    fn bold_last(mut self) -> Self {
        if let Some(last) = self.segments.last_mut() {
            last.bold = true;
        }
        self
    }
}

fn right_align(text: &str, width: usize) -> String {
    let pad = width.saturating_sub(display_width(text));
    format!("{}{text}", " ".repeat(pad))
}

fn display_width(text: &str) -> usize {
    text.chars().count()
}

fn pad_to(text: &str, width: usize) -> String {
    let mut out = text.to_string();
    while display_width(&out) < width {
        out.push(' ');
    }
    out
}

fn bar_line(
    label: &str,
    fraction: Option<f64>,
    value: String,
    bar_width: usize,
    value_width: usize,
    ascii: bool,
    role: Role,
) -> Line {
    let (filled, track) = bar(fraction, bar_width, ascii);
    Line::new(vec![
        seg(pad_to(label, 6), role),
        seg(filled, role),
        seg(track, Role::Muted),
        seg("  ", Role::Text),
        seg(right_align(&value, value_width), Role::Text),
    ])
    .bold_last()
}

/// One labelled value whose right edge lands in the shared value column.
/// Disk/Net get one row per direction so R/W and down/up sublabels form
/// their own vertical column instead of two values floating on one line.
fn value_line(
    label: &str,
    sublabel: &str,
    value: String,
    inner: usize,
    value_width: usize,
    role: Role,
) -> Line {
    let head = format!("{}{sublabel}", pad_to(label, 6));
    let gap = inner
        .saturating_sub(display_width(&head) + value_width)
        .max(1);
    Line::new(vec![
        seg(pad_to(label, 6), role),
        seg(sublabel.to_string(), Role::Muted),
        seg(" ".repeat(gap), Role::Text),
        seg(right_align(&value, value_width), Role::Text),
    ])
    .bold_last()
}

/// Render the panel as styled lines. Pure: terminal size and mode are
/// inputs, so layout/unavailable states are unit-testable.
///
/// Geometry: a neutral rounded border, panel capped at 60 columns, and
/// every value right-aligned in one shared column so Disk, Net, and
/// Power read down a single edge.
pub fn render_lines(
    snapshot: &Snapshot,
    interval_s: u64,
    paused: bool,
    width: u16,
    height: u16,
    ascii: bool,
) -> Vec<Line> {
    let width = (width as usize).max(20);
    let panel = width.min(60);
    let inner = panel.saturating_sub(4).max(16);
    let wide = inner >= 48;
    let value_width = if wide { 18 } else { 13 };
    let bar_width = inner.saturating_sub(6 + 2 + value_width).max(6);
    let compact = height <= 13;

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
        let used: usize = content
            .segments
            .iter()
            .map(|s| display_width(&s.text))
            .sum();
        let border_seg = |text: String| Segment {
            text,
            role: Role::Border,
            bold: false,
        };
        let mut segments = vec![border_seg(format!("{vert} "))];
        segments.extend(content.segments);
        segments.push(border_seg(format!(
            "{} {vert}",
            " ".repeat(inner.saturating_sub(used))
        )));
        Line { segments }
    };
    let blank = || frame(Line::default());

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
        seg(" M4 Monitor".to_string(), Role::Text),
        seg(" ".repeat(gap), Role::Text),
        seg(right, Role::Muted),
    ]);

    let cpu = bar_line(
        "CPU",
        snapshot.cpu_percent_x10.map(|v| v as f64 / 1000.0),
        format_percent_x10(snapshot.cpu_percent_x10),
        bar_width,
        value_width,
        ascii,
        Role::Cpu,
    );
    let gpu = bar_line(
        "GPU",
        snapshot.gpu_percent_x10.map(|v| v as f64 / 1000.0),
        format_percent_x10(snapshot.gpu_percent_x10),
        bar_width,
        value_width,
        ascii,
        Role::Gpu,
    );
    let ram_value = if wide {
        format_ram(snapshot)
    } else {
        format_ram(snapshot).replace(" GiB / ", "/")
    };
    let ram = bar_line(
        "RAM",
        snapshot.ram_fraction(),
        ram_value,
        bar_width,
        value_width,
        ascii,
        Role::Ram,
    );

    let (down, up) = if ascii { ("v", "^") } else { ("↓", "↑") };
    let io_lines = vec![
        value_line(
            "Disk",
            "R",
            format_rate(snapshot.disk_read_bps),
            inner,
            value_width,
            Role::Io,
        ),
        value_line(
            "",
            "W",
            format_rate(snapshot.disk_write_bps),
            inner,
            value_width,
            Role::Io,
        ),
        value_line(
            "Net",
            down,
            format_rate(snapshot.network_down_bps),
            inner,
            value_width,
            Role::Io,
        ),
        value_line(
            "",
            up,
            format_rate(snapshot.network_up_bps),
            inner,
            value_width,
            Role::Io,
        ),
    ];

    let power = value_line(
        "Power",
        "",
        format_power_mw(snapshot.power_mw),
        inner,
        value_width,
        Role::Power,
    );

    let sep = if ascii { " - " } else { " · " };
    let pause_hint = if paused { "resume" } else { "pause" };
    let footer_text = if inner >= 36 {
        format!("q quit{sep}space {pause_hint}{sep}+/- interval")
    } else {
        format!("q{sep}space{sep}+/-")
    };
    let footer = Line::new(vec![seg(footer_text, Role::Muted)]);

    let mut lines = vec![border_line(tl, tr), frame(header)];
    if !compact {
        lines.push(blank());
    }
    lines.extend([cpu, gpu, ram].into_iter().map(frame));
    if !compact {
        lines.push(blank());
    }
    lines.extend(io_lines.into_iter().map(frame));
    lines.push(frame(power));
    if !compact {
        lines.push(blank());
    }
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
    let panel_width = lines
        .iter()
        .map(|l| {
            l.segments
                .iter()
                .map(|s| display_width(&s.text))
                .sum::<usize>()
        })
        .max()
        .unwrap_or(0);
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
                stdout.queue(SetForegroundColor(role_color(segment.role)))?;
                if segment.bold {
                    stdout.queue(SetAttribute(Attribute::Bold))?;
                }
            }
            stdout.queue(Print(text))?;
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

    #[test]
    fn approved_layout() {
        let lines = plain(&render_lines(&sample_snapshot(), 2, false, 80, 24, false));
        // Neutral rounded border, panel capped at 60 columns.
        assert!(lines[0].starts_with('╭') && lines[0].ends_with('╮'));
        assert_eq!(lines[0].chars().count(), 60);
        assert!(lines.last().unwrap().starts_with('╰'));
        assert!(lines[1].contains("● M4 Monitor"));
        assert!(lines[1].contains("2s"));
        // Every value ends in the same right-hand column.
        let value_rows = [3usize, 4, 5, 7, 8, 9, 10, 11];
        for row in value_rows {
            assert_eq!(
                lines[row].chars().count(),
                60,
                "row {row} not full panel width: {:?}",
                lines[row]
            );
            assert!(lines[row].ends_with(" │"), "row {row}: {:?}", lines[row]);
        }
        assert!(lines[3].contains("CPU") && lines[3].contains("12.3% │"));
        assert!(lines[4].contains("GPU") && lines[4].contains("14.0% │"));
        assert!(lines[5].contains("RAM") && lines[5].contains("9.3 GiB / 16.0 GiB │"));
        // Disk/Net: one direction per row, sublabels in one column.
        assert!(lines[7].contains("Disk  R") && lines[7].contains("2.0 MiB/s │"));
        assert!(lines[8].contains("W") && lines[8].contains("1.0 MiB/s │"));
        assert!(lines[9].contains("Net   ↓") && lines[9].contains("1.0 MiB/s │"));
        assert!(lines[10].contains("↑") && lines[10].contains("128.0 KiB/s │"));
        let sublabel_col = |row: usize, ch: char| lines[row].chars().position(|c| c == ch).unwrap();
        assert_eq!(sublabel_col(7, 'R'), sublabel_col(8, 'W'));
        assert_eq!(sublabel_col(7, 'R'), sublabel_col(9, '↓'));
        assert_eq!(sublabel_col(7, 'R'), sublabel_col(10, '↑'));
        assert!(lines[11].contains("Power") && lines[11].contains("3.70 W │"));
        assert!(lines[13].contains("q quit"));
        let all = lines.join("\n");
        for forbidden in ["NPU", "ANE", "SMART", "fan", "load", "tick"] {
            assert!(!all.contains(forbidden), "unexpected {forbidden}");
        }
        // Bar track is the quiet rule, not the dotted block.
        assert!(all.contains('─') && !all.contains('░'));
    }

    #[test]
    fn unavailable_is_dashes_not_zero() {
        let lines = plain(&render_lines(&Snapshot::default(), 2, false, 80, 24, false));
        let all = lines.join("\n");
        assert!(all.contains("CPU"));
        assert!(all.contains("--"));
        assert!(!all.contains("0.0%"));
        assert!(!all.contains("0 B/s"));
        assert!(!all.contains("0.00 W"));
    }

    #[test]
    fn narrow_and_ascii_layout() {
        let lines = plain(&render_lines(&sample_snapshot(), 2, true, 36, 24, true));
        let all = lines.join("\n");
        assert!(all.starts_with('+'));
        assert!(all.contains("* M4 Monitor"));
        assert!(all.contains("paused - 2s"));
        assert!(all.contains("Disk  R"));
        assert!(all.contains("2.0 MiB/s |"));
        assert!(all.contains("W"));
        assert!(all.contains("1.0 MiB/s |"));
        assert!(all.contains("Net   v"));
        assert!(all.contains("^"));
        assert!(all.contains("128.0 KiB/s |"));
        assert!(all.contains("Power") && all.contains("3.70 W |"));
        assert!(all.is_ascii());
        // Nothing truncates at this width: every row fits the panel.
        for line in &lines {
            assert!(line.chars().count() <= 36, "too wide: {line:?}");
        }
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
