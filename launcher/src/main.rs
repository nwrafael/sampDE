#![windows_subsystem = "windows"]

mod config;
mod gui;
mod inject;
mod master;
mod query;
mod ui;

use std::path::PathBuf;
use std::process::ExitCode;

const USAGE: &str = "usage: sampde -n <nick> -h <host> [-p <port>] [-z <password>] [-t classic|modern] [--game <game dir>] [-- <game args>]";

pub struct Args {
	pub nick: String,
	pub host: String,
	pub port: u16,
	pub password: Option<String>,
	pub game: PathBuf,
	pub classic: bool,
	pub game_args: Vec<String>,
}

fn quote_arg(s: &str) -> String {
	if !s.is_empty() && !s.chars().any(|c| c.is_whitespace() || c == '"') {
		return s.to_owned();
	}
	let mut out = String::from("\"");
	let mut backslashes = 0usize;
	for ch in s.chars() {
		match ch {
			'\\' => backslashes += 1,
			'"' => {
				out.extend(std::iter::repeat_n('\\', backslashes * 2 + 1));
				out.push('"');
				backslashes = 0;
			}
			_ => {
				out.extend(std::iter::repeat_n('\\', backslashes));
				out.push(ch);
				backslashes = 0;
			}
		}
	}
	out.extend(std::iter::repeat_n('\\', backslashes * 2));
	out.push('"');
	out
}

fn parse() -> Result<Args, String> {
	let mut nick = None;
	let mut host = None;
	let mut port = 7777;
	let mut password = None;
	let mut classic = false;
	let mut game = std::env::var_os("SAMPDE_GAME_DIR").map(PathBuf::from);
	let mut it = std::env::args().skip(1);
	while let Some(flag) = it.next() {
		let mut value = || it.next().ok_or_else(|| format!("missing value for {flag}"));
		match flag.as_str() {
			"-n" => nick = Some(value()?),
			"-h" => host = Some(value()?),
			"-p" => port = value()?.parse().map_err(|_| "invalid port")?,
			"-z" => password = Some(value()?),
			"-t" => classic = value()? == "classic",
			"--game" => game = Some(value()?.into()),
			"--" => break,
			_ => return Err(format!("unknown argument {flag}")),
		}
	}
	Ok(Args {
		nick: nick.ok_or("missing -n")?,
		host: host.ok_or("missing -h")?,
		port,
		password,
		game: game.ok_or("missing --game (or SAMPDE_GAME_DIR)")?,
		classic,
		game_args: it.collect(),
	})
}

pub fn start(args: &Args) -> Result<(), String> {
	let exe = config::game_exe_path(&args.game);
	if !exe.is_file() {
		return Err(format!("SanAndreas.exe not found at {}", exe.display()));
	}
	let dll = std::env::current_exe().map_err(|e| e.to_string())?.with_file_name("sampde.dll");
	if !dll.is_file() {
		return Err(format!("{} not found", dll.display()));
	}
	let mut cmd = format!("-c -n {} -h {} -p {}", quote_arg(&args.nick), quote_arg(&args.host), args.port);
	if let Some(password) = &args.password {
		cmd += &format!(" -z {}", quote_arg(password));
	}
	if args.classic {
		cmd += " -t classic";
	}
	for arg in &args.game_args {
		cmd += &format!(" {}", quote_arg(arg));
	}
	inject::launch(&exe, &cmd, &dll)
}

fn main() -> ExitCode {
	let raw_args: Vec<String> = std::env::args().skip(1).collect();
	if raw_args.is_empty() {
		return match gui::run(None) {
			Ok(()) => ExitCode::SUCCESS,
			Err(e) => {
				inject::message_box(&e);
				ExitCode::FAILURE
			}
		};
	}
	if raw_args.len() == 2 && raw_args[0] == "-t" {
		let theme = Some(config::Theme::from_str(&raw_args[1]));
		return match gui::run(theme) {
			Ok(()) => ExitCode::SUCCESS,
			Err(e) => {
				inject::message_box(&e);
				ExitCode::FAILURE
			}
		};
	}
	match parse().and_then(|args| start(&args)) {
		Ok(()) => ExitCode::SUCCESS,
		Err(e) => {
			inject::message_box(&format!("{e}\n\n{USAGE}"));
			ExitCode::FAILURE
		}
	}
}

#[cfg(test)]
mod tests {
	use super::quote_arg;

	#[test]
	fn quotes_windows_cli_args() {
		assert_eq!(quote_arg("Carl_Johnson"), "Carl_Johnson");
		assert_eq!(quote_arg(""), "\"\"");
		assert_eq!(quote_arg("my pass"), "\"my pass\"");
		assert_eq!(quote_arg("a\"b"), "\"a\\\"b\"");
		assert_eq!(quote_arg("path\\"), "path\\");
		assert_eq!(quote_arg("my path\\"), "\"my path\\\\\"");
		assert_eq!(quote_arg("x\\\"y"), "\"x\\\\\\\"y\"");
	}
}
