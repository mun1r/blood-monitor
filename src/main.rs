mod model;
mod sampler;
mod tui;

use std::process::ExitCode;

const HELP: &str = "\
m4-monitor - compact system monitor for a Mac mini M4

Usage: m4-monitor [--interval <1..10>]

Shows one panel only: CPU, GPU, RAM, disk I/O, network, and overall Power.

Options:
  --interval <1..10>  refresh interval in seconds (default 2)
  -h, --help          show this help
  -V, --version       show version

Keys: q/Q/Ctrl-C quit, Space/p pause, +/- change interval.
Environment: NO_COLOR or TERM=dumb uses plain ASCII without colour.
";

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
enum Action {
    Run { interval_s: u64 },
    Help,
    Version,
}

fn parse_interval(raw: &str) -> Result<u64, String> {
    match raw.parse::<u64>() {
        Ok(value @ 1..=10) => Ok(value),
        _ => Err(format!(
            "m4-monitor: --interval must be an integer 1..10 seconds (got: {raw})"
        )),
    }
}

fn parse_args<I, S>(args: I) -> Result<Action, String>
where
    I: IntoIterator<Item = S>,
    S: AsRef<str>,
{
    let mut interval_s = 2_u64;
    let mut action = None;
    let mut iter = args.into_iter();
    while let Some(arg) = iter.next() {
        let arg = arg.as_ref();
        match arg {
            "-h" | "--help" => action = Some(Action::Help),
            "-V" | "--version" => action = Some(Action::Version),
            "--interval" => {
                let raw = iter
                    .next()
                    .ok_or_else(|| "m4-monitor: --interval needs a value 1..10".to_string())?;
                interval_s = parse_interval(raw.as_ref())?;
            }
            _ => {
                if let Some(raw) = arg.strip_prefix("--interval=") {
                    interval_s = parse_interval(raw)?;
                } else {
                    return Err(format!("m4-monitor: unknown option: {arg}"));
                }
            }
        }
    }
    Ok(action.unwrap_or(Action::Run { interval_s }))
}

fn main() -> ExitCode {
    match parse_args(std::env::args().skip(1)) {
        Ok(Action::Help) => {
            print!("{HELP}");
            ExitCode::SUCCESS
        }
        Ok(Action::Version) => {
            println!("m4-monitor {}", env!("CARGO_PKG_VERSION"));
            ExitCode::SUCCESS
        }
        Ok(Action::Run { interval_s }) => match tui::run(interval_s) {
            Ok(()) => ExitCode::SUCCESS,
            Err(error) => {
                eprintln!("m4-monitor: {error}");
                ExitCode::FAILURE
            }
        },
        Err(error) => {
            eprintln!("{error}");
            eprintln!("Try 'm4-monitor --help'.");
            ExitCode::from(2)
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn args() {
        assert_eq!(
            parse_args(Vec::<&str>::new()),
            Ok(Action::Run { interval_s: 2 })
        );
        assert_eq!(
            parse_args(["--interval", "1"]),
            Ok(Action::Run { interval_s: 1 })
        );
        assert_eq!(
            parse_args(["--interval=10"]),
            Ok(Action::Run { interval_s: 10 })
        );
        assert_eq!(parse_args(["--help"]), Ok(Action::Help));
        assert_eq!(parse_args(["-V"]), Ok(Action::Version));
        assert!(parse_args(["--interval", "0"]).is_err());
        assert!(parse_args(["--interval", "11"]).is_err());
        assert!(parse_args(["--interval", "abc"]).is_err());
        assert!(parse_args(["--interval"]).is_err());
        assert!(parse_args(["--snapshot"]).is_err());
        assert!(parse_args(["--json"]).is_err());
        assert!(parse_args(["--simple"]).is_err());
        assert!(parse_args(["--full"]).is_err());
    }
}
