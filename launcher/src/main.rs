#![windows_subsystem = "windows"]

mod config;
mod gui;
mod inject;
mod launch_state;
mod master;
mod query;
mod ui;

use std::io::Read;
use std::path::{Path, PathBuf};
use std::process::ExitCode;

const MODEL_FILES: &[&str] = &["sampde_models_P.pak", "sampde_models.dat"];
const OPTIONAL_MODEL_PAIRS: &[(&str, &str)] =
	&[("sampde_vanilla_fallback_P.pak", "sampde_vanilla_fallback.dat")];
const OPTIONAL_MODEL_FILES: &[&str] = &["sampde_slotmap.dat", "sampde_texmap.dat"];

const USAGE: &str = "usage: sampde -n <nick> -h <host> [-p <port>] [-z <password>] [-t classic|modern] [--game <game dir>] [-- <game args>]";

pub struct Args {
	pub nick: String,
	pub host: String,
	pub port: u16,
	pub password: Option<String>,
	pub game: PathBuf,
	pub classic: bool,
	pub dx_mode: config::DxMode,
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
	let env_game = std::env::var_os("SAMPDE_GAME_DIR").map(PathBuf::from);
	parse_from(std::env::args().skip(1), env_game)
}

fn parse_from(it: impl IntoIterator<Item = String>, default_game: Option<PathBuf>) -> Result<Args, String> {
	let mut nick = None;
	let mut host = None;
	let mut port = 7777;
	let mut password = None;
	let mut classic = false;
	let mut game = default_game;
	let mut it = it.into_iter();
	while let Some(flag) = it.next() {
		let mut value = || it.next().ok_or_else(|| format!("missing value for {flag}"));
		match flag.as_str() {
			"-n" => nick = Some(value()?),
			"-h" => host = Some(value()?),
			"-p" => {
				let p: u16 = value()?.parse().map_err(|_| "invalid port")?;
				if p == 0 {
					return Err("invalid port".into());
				}
				port = p;
			}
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
		dx_mode: config::DxMode::Dx11,
		game_args: it.collect(),
	})
}

pub(crate) fn build_launch_args(args: &Args) -> String {
	let mut cmd = format!("-c -n {} -h {} -p {}", quote_arg(&args.nick), quote_arg(&args.host), args.port);
	if let Some(password) = &args.password {
		cmd += &format!(" -z {}", quote_arg(password));
	}
	if args.classic {
		cmd += " -t classic";
	}
	let has_dx_flag = args.game_args.iter().any(|a| {
		a.eq_ignore_ascii_case("-dx11")
			|| a.eq_ignore_ascii_case("-dx12")
			|| a.eq_ignore_ascii_case("-d3d11")
			|| a.eq_ignore_ascii_case("-d3d12")
	});
	if !has_dx_flag {
		cmd.push(' ');
		cmd.push_str(args.dx_mode.flag());
	}
	for arg in &args.game_args {
		cmd += &format!(" {}", quote_arg(arg));
	}
	cmd
}

pub fn start(args: &Args) -> Result<u32, String> {
	let exe = config::game_exe_path(&args.game);
	if !exe.is_file() {
		return Err(format!("SanAndreas.exe not found at {}", exe.display()));
	}
	let launcher_exe = std::env::current_exe().map_err(|e| e.to_string())?;
	let dll = launcher_exe.with_file_name("sampde.dll");
	if !dll.is_file() {
		return Err(format!("{} not found", dll.display()));
	}
	if let Some(launcher_dir) = launcher_exe.parent() {
		deploy_models_from(&launcher_dir.join("models"), &mods_dir_from_exe(&exe))?;
	}
	let cmd = build_launch_args(args);
	inject::launch(&exe, &cmd, &dll)
}

fn is_samp_url(arg: &str) -> bool {
	let s = arg.trim();
	s.get(..7).is_some_and(|p| p.eq_ignore_ascii_case("samp://"))
}

fn select_samp_url(cfg: &mut config::Config, raw: &str) -> Result<(), String> {
	let (host, port) = config::parse_address(raw)?;
	let entry = if let Some(idx) = cfg
		.servers
		.iter()
		.position(|s| s.host.eq_ignore_ascii_case(&host) && s.port == port)
	{
		cfg.servers.remove(idx)
	} else {
		config::SavedServer { host, port, ..config::SavedServer::default() }
	};
	cfg.servers.insert(0, entry);
	Ok(())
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
	if raw_args.len() == 1 && is_samp_url(&raw_args[0]) {
		let mut cfg = config::Config::load();
		if let Err(e) = select_samp_url(&mut cfg, &raw_args[0]) {
			inject::message_box(&e);
			return ExitCode::FAILURE;
		}
		cfg.save();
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
	match parse().and_then(|args| start(&args).map(|_| ())) {
		Ok(()) => ExitCode::SUCCESS,
		Err(e) => {
			inject::message_box(&format!("{e}\n\n{USAGE}"));
			ExitCode::FAILURE
		}
	}
}

fn mods_dir_from_exe(exe: &Path) -> PathBuf {
	if let Some(gameface) = exe.parent().and_then(Path::parent).and_then(Path::parent)
		&& !gameface.as_os_str().is_empty()
	{
		return gameface.join("Content").join("Paks").join("~mods");
	}
	exe.parent()
		.unwrap_or_else(|| Path::new("."))
		.join("..")
		.join("..")
		.join("Content")
		.join("Paks")
		.join("~mods")
}

fn read_chunk(r: &mut impl Read, buf: &mut [u8]) -> std::io::Result<usize> {
	let mut total = 0;
	while total < buf.len() {
		match r.read(&mut buf[total..]) {
			Ok(0) => break,
			Ok(n) => total += n,
			Err(e) if e.kind() == std::io::ErrorKind::Interrupted => continue,
			Err(e) => return Err(e),
		}
	}
	Ok(total)
}

fn same_contents(a: &Path, b: &Path) -> std::io::Result<bool> {
	let mut fa = std::fs::File::open(a)?;
	let mut fb = std::fs::File::open(b)?;
	let mut ba = vec![0u8; 64 * 1024];
	let mut bb = vec![0u8; 64 * 1024];
	loop {
		let na = read_chunk(&mut fa, &mut ba)?;
		let nb = read_chunk(&mut fb, &mut bb)?;
		if na != nb || ba[..na] != bb[..nb] {
			return Ok(false);
		}
		if na == 0 {
			return Ok(true);
		}
	}
}

fn needs_copy(src: &Path, dst: &Path) -> std::io::Result<bool> {
	let src_meta = std::fs::metadata(src)?;
	let dst_meta = match std::fs::metadata(dst) {
		Ok(m) if m.is_file() => m,
		Ok(_) => return Ok(true),
		Err(e) if e.kind() == std::io::ErrorKind::NotFound => return Ok(true),
		Err(e) => return Err(e),
	};
	if src_meta.len() != dst_meta.len() {
		return Ok(true);
	}
	// Fast-path when size and mtime match and the source wasn't written within the last second
	// (avoids racy same-tick false negatives while skipping full-file reads on normal launches).
	if let (Ok(sm), Ok(dm)) = (src_meta.modified(), dst_meta.modified())
		&& sm == dm
		&& std::time::SystemTime::now()
			.duration_since(sm)
			.is_ok_and(|age| age >= std::time::Duration::from_secs(1))
	{
		return Ok(false);
	}
	Ok(!same_contents(src, dst)?)
}

fn deploy_models_from(src_dir: &Path, mods_dir: &Path) -> Result<usize, String> {
	if !src_dir.is_dir() {
		return Ok(0);
	}
	for name in MODEL_FILES {
		let src = src_dir.join(name);
		if !src.is_file() {
			return Err(format!("Missing model file: {}", src.display()));
		}
	}
	let mut files_to_deploy: Vec<&str> = MODEL_FILES.to_vec();
	for &(pak, dat) in OPTIONAL_MODEL_PAIRS {
		let pak_src = src_dir.join(pak);
		let dat_src = src_dir.join(dat);
		match (pak_src.is_file(), dat_src.is_file()) {
			(true, true) => {
				files_to_deploy.push(pak);
				files_to_deploy.push(dat);
			}
			(true, false) => {
				return Err(format!("Missing model file: {}", dat_src.display()));
			}
			(false, true) => {
				return Err(format!("Missing model file: {}", pak_src.display()));
			}
			(false, false) => {}
		}
	}
	for &name in OPTIONAL_MODEL_FILES {
		if src_dir.join(name).is_file() {
			files_to_deploy.push(name);
		}
	}
	std::fs::create_dir_all(mods_dir)
		.map_err(|e| format!("Failed to create {}: {e}", mods_dir.display()))?;
	let mut copied = 0;
	for name in files_to_deploy {
		let src = src_dir.join(name);
		let dst = mods_dir.join(name);
		let should_copy = needs_copy(&src, &dst)
			.map_err(|e| format!("Failed to check {}: {e}", dst.display()))?;
		if should_copy {
			let tmp = mods_dir.join(format!("{name}.tmp"));
			let src_mtime = std::fs::metadata(&src).and_then(|m| m.modified()).ok();
			if let Err(e) = std::fs::copy(&src, &tmp).and_then(|_| {
				if let Some(mtime) = src_mtime
					&& let Ok(file) = std::fs::OpenOptions::new().write(true).open(&tmp)
				{
					let _ = file.set_modified(mtime);
				}
				std::fs::rename(&tmp, &dst)
			}) {
				let _ = std::fs::remove_file(&tmp);
				return Err(format!("Failed to copy {name} to {}: {e}", mods_dir.display()));
			}
			copied += 1;
		}
	}
	Ok(copied)
}

#[cfg(test)]
mod tests {
	use super::{
		MODEL_FILES, OPTIONAL_MODEL_FILES, OPTIONAL_MODEL_PAIRS, config, deploy_models_from,
		is_samp_url, mods_dir_from_exe, needs_copy, quote_arg, select_samp_url,
	};
	use std::path::{Path, PathBuf};
	use std::sync::atomic::{AtomicU64, Ordering};

	fn temp_dir(label: &str) -> PathBuf {
		static SEQ: AtomicU64 = AtomicU64::new(0);
		let id = SEQ.fetch_add(1, Ordering::Relaxed);
		let dir = std::env::temp_dir().join(format!("sampde_test_{label}_{}_{id}", std::process::id()));
		let _ = std::fs::remove_dir_all(&dir);
		std::fs::create_dir_all(&dir).unwrap();
		dir
	}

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

	#[test]
	fn resolves_mods_dir_from_game_exe() {
		let exe = Path::new("/games/gtasa/Gameface/Binaries/Win64/SanAndreas.exe");
		assert_eq!(
			mods_dir_from_exe(exe),
			Path::new("/games/gtasa/Gameface/Content/Paks/~mods")
		);
	}

	#[test]
	fn deploy_copies_missing_skips_identical_updates_changed_and_preserves_other_mods() {
		let root = temp_dir("deploy");
		let src = root.join("models");
		let mods = root.join("Gameface/Content/Paks/~mods");
		std::fs::create_dir_all(&src).unwrap();
		std::fs::write(src.join(MODEL_FILES[0]), b"pak-v1-data").unwrap();
		std::fs::write(src.join(MODEL_FILES[1]), b"dat-v1").unwrap();

		// Missing ~mods dir: creates it and copies both files.
		assert_eq!(deploy_models_from(&src, &mods).unwrap(), 2);
		assert_eq!(std::fs::read(mods.join(MODEL_FILES[0])).unwrap(), b"pak-v1-data");
		assert_eq!(std::fs::read(mods.join(MODEL_FILES[1])).unwrap(), b"dat-v1");

		// Unrelated user mod stays untouched.
		let other = mods.join("user_mod_P.pak");
		std::fs::write(&other, b"keep-me").unwrap();

		// Second run: identical files are skipped.
		assert!(!needs_copy(&src.join(MODEL_FILES[0]), &mods.join(MODEL_FILES[0])).unwrap());
		assert_eq!(deploy_models_from(&src, &mods).unwrap(), 0);
		assert_eq!(std::fs::read(&other).unwrap(), b"keep-me");

		// Same size, different bytes: detected and overwritten.
		std::fs::write(src.join(MODEL_FILES[1]), b"dat-v2").unwrap();
		assert!(needs_copy(&src.join(MODEL_FILES[1]), &mods.join(MODEL_FILES[1])).unwrap());
		assert_eq!(deploy_models_from(&src, &mods).unwrap(), 1);
		assert_eq!(std::fs::read(mods.join(MODEL_FILES[1])).unwrap(), b"dat-v2");

		// Different size: detected and overwritten.
		std::fs::write(src.join(MODEL_FILES[0]), b"pak-v2-longer-data").unwrap();
		assert_eq!(deploy_models_from(&src, &mods).unwrap(), 1);
		assert_eq!(std::fs::read(mods.join(MODEL_FILES[0])).unwrap(), b"pak-v2-longer-data");
		assert_eq!(std::fs::read(&other).unwrap(), b"keep-me");

		let _ = std::fs::remove_dir_all(&root);
	}

	#[test]
	fn deploy_handles_absent_or_incomplete_source_and_copy_failure() {
		let root = temp_dir("deploy_err");
		let mods = root.join("~mods");

		// Absent models/ dir (dev staging): no-op, does not create ~mods.
		assert_eq!(deploy_models_from(&root.join("missing"), &mods).unwrap(), 0);
		assert!(!mods.exists());

		// Incomplete models/ dir: clear error.
		let src = root.join("models");
		std::fs::create_dir_all(&src).unwrap();
		std::fs::write(src.join(MODEL_FILES[0]), b"pak").unwrap();
		let err = deploy_models_from(&src, &mods).unwrap_err();
		assert!(err.contains(MODEL_FILES[1]), "unexpected error: {err}");

		// Copy failure (destination path blocked by directory): clear error and no .tmp leftover.
		std::fs::write(src.join(MODEL_FILES[1]), b"dat").unwrap();
		std::fs::create_dir_all(mods.join(MODEL_FILES[0])).unwrap();
		let err = deploy_models_from(&src, &mods).unwrap_err();
		assert!(err.contains(MODEL_FILES[0]), "unexpected error: {err}");
		assert!(!mods.join(format!("{}.tmp", MODEL_FILES[0])).exists());

		let _ = std::fs::remove_dir_all(&root);
	}

	#[test]
	fn handles_samp_url_selection() {
		assert!(is_samp_url("samp://127.0.0.1:7777"));
		assert!(is_samp_url("SAMP://play.example.com/"));
		assert!(!is_samp_url("-n"));

		let mut cfg = config::Config::default();
		cfg.servers.push(config::SavedServer {
			host: "first.example".into(),
			port: 7777,
			..Default::default()
		});
		cfg.servers.push(config::SavedServer {
			host: "second.example".into(),
			port: 7778,
			password: "secret".into(),
			..Default::default()
		});

		select_samp_url(&mut cfg, "samp://SECOND.example:7778/").unwrap();
		assert_eq!(cfg.servers[0].address(), "second.example:7778");
		assert_eq!(cfg.servers[0].password, "secret");

		select_samp_url(&mut cfg, "samp://127.0.0.1:7777").unwrap();
		assert_eq!(cfg.servers[0].address(), "127.0.0.1:7777");
		assert_eq!(cfg.servers.len(), 3);
		assert!(select_samp_url(&mut cfg, "samp://").is_err());
	}

	#[test]
	fn builds_launch_args_with_dx_mode_and_avoids_duplicates() {
		let mut args = super::Args {
			nick: "CJ".into(),
			host: "127.0.0.1".into(),
			port: 7777,
			password: Some("pw".into()),
			game: PathBuf::from("C:\\Games\\SA"),
			classic: true,
			dx_mode: config::DxMode::Dx11,
			game_args: Vec::new(),
		};
		assert_eq!(
			super::build_launch_args(&args),
			"-c -n CJ -h 127.0.0.1 -p 7777 -z pw -t classic -dx11"
		);

		args.dx_mode = config::DxMode::Dx12;
		args.classic = false;
		args.password = None;
		assert_eq!(
			super::build_launch_args(&args),
			"-c -n CJ -h 127.0.0.1 -p 7777 -dx12"
		);

		args.game_args = vec!["-dx11".into(), "-windowed".into()];
		assert_eq!(
			super::build_launch_args(&args),
			"-c -n CJ -h 127.0.0.1 -p 7777 -dx11 -windowed"
		);

		args.game_args = vec!["-d3d12".into()];
		assert_eq!(
			super::build_launch_args(&args),
			"-c -n CJ -h 127.0.0.1 -p 7777 -d3d12"
		);
	}

	#[test]
	fn parses_cli_flags_and_rejects_invalid_invocations() {
		let ok = super::parse_from(
			["-n", "CJ", "-h", "1.2.3.4", "-p", "7778", "-z", "pw", "-t", "classic", "--game", "/sa", "--", "-windowed"]
				.into_iter()
				.map(String::from),
			None,
		)
		.unwrap();
		assert_eq!(ok.nick, "CJ");
		assert_eq!(ok.host, "1.2.3.4");
		assert_eq!(ok.port, 7778);
		assert_eq!(ok.password.as_deref(), Some("pw"));
		assert!(ok.classic);
		assert_eq!(ok.game, PathBuf::from("/sa"));
		assert_eq!(ok.game_args, vec!["-windowed"]);

		assert!(super::parse_from(["-n"].into_iter().map(String::from), None).is_err());
		assert!(super::parse_from(["-n", "CJ", "-h", "1.2.3.4", "-p", "0", "--game", "/sa"].into_iter().map(String::from), None).is_err());
		assert!(super::parse_from(["--bogus"].into_iter().map(String::from), None).is_err());
	}

	#[test]
	fn deploy_preserves_mtime_for_fast_path_skip() {
		let root = temp_dir("mtime_fast_path");
		let src = root.join("models");
		let mods = root.join("~mods");
		std::fs::create_dir_all(&src).unwrap();
		let old_time = std::time::SystemTime::now() - std::time::Duration::from_secs(60);
		for name in MODEL_FILES {
			let p = src.join(name);
			std::fs::write(&p, b"stable-model-bytes").unwrap();
			std::fs::OpenOptions::new().write(true).open(&p).unwrap().set_modified(old_time).unwrap();
		}
		assert_eq!(deploy_models_from(&src, &mods).unwrap(), MODEL_FILES.len());
		let src_m = std::fs::metadata(src.join(MODEL_FILES[0])).unwrap().modified().unwrap();
		let dst_m = std::fs::metadata(mods.join(MODEL_FILES[0])).unwrap().modified().unwrap();
		assert_eq!(src_m, dst_m);
		assert!(!needs_copy(&src.join(MODEL_FILES[0]), &mods.join(MODEL_FILES[0])).unwrap());
		let _ = std::fs::remove_dir_all(&root);
	}

	#[test]
	fn deploy_optional_fallback_pair_and_sidecar_indices() {
		let root = temp_dir("deploy_optional");
		let src = root.join("models");
		let mods = root.join("~mods");
		std::fs::create_dir_all(&src).unwrap();

		let (fb_pak, fb_dat) = OPTIONAL_MODEL_PAIRS[0];
		let slotmap = OPTIONAL_MODEL_FILES[0];
		let texmap = OPTIONAL_MODEL_FILES[1];

		std::fs::write(src.join(MODEL_FILES[0]), b"models-pak-v1").unwrap();
		std::fs::write(src.join(MODEL_FILES[1]), b"models-dat-v1").unwrap();
		std::fs::write(src.join(fb_pak), b"fallback-pak-v1").unwrap();
		std::fs::write(src.join(fb_dat), b"fallback-dat-v1").unwrap();
		std::fs::write(src.join(slotmap), b"slotmap-v1").unwrap();
		std::fs::write(src.join(texmap), b"texmap-v1").unwrap();

		std::fs::create_dir_all(&mods).unwrap();
		let other = mods.join("unrelated_user_mod_P.pak");
		std::fs::write(&other, b"keep-user-mod").unwrap();

		// Initial deploy copies required pair + fallback pair + both sidecar indices.
		assert_eq!(deploy_models_from(&src, &mods).unwrap(), 6);
		assert_eq!(std::fs::read(mods.join(MODEL_FILES[0])).unwrap(), b"models-pak-v1");
		assert_eq!(std::fs::read(mods.join(MODEL_FILES[1])).unwrap(), b"models-dat-v1");
		assert_eq!(std::fs::read(mods.join(fb_pak)).unwrap(), b"fallback-pak-v1");
		assert_eq!(std::fs::read(mods.join(fb_dat)).unwrap(), b"fallback-dat-v1");
		assert_eq!(std::fs::read(mods.join(slotmap)).unwrap(), b"slotmap-v1");
		assert_eq!(std::fs::read(mods.join(texmap)).unwrap(), b"texmap-v1");
		assert_eq!(std::fs::read(&other).unwrap(), b"keep-user-mod");

		// Idempotent second run skips all unchanged files.
		assert_eq!(deploy_models_from(&src, &mods).unwrap(), 0);
		assert_eq!(std::fs::read(&other).unwrap(), b"keep-user-mod");

		// Incremental update: same-size change on fallback .dat + size change on slotmap.
		std::fs::write(src.join(fb_dat), b"fallback-dat-v2").unwrap();
		std::fs::write(src.join(slotmap), b"slotmap-v2-longer").unwrap();
		assert_eq!(deploy_models_from(&src, &mods).unwrap(), 2);
		assert_eq!(std::fs::read(mods.join(fb_dat)).unwrap(), b"fallback-dat-v2");
		assert_eq!(std::fs::read(mods.join(slotmap)).unwrap(), b"slotmap-v2-longer");
		assert_eq!(std::fs::read(mods.join(fb_pak)).unwrap(), b"fallback-pak-v1");
		assert_eq!(std::fs::read(mods.join(texmap)).unwrap(), b"texmap-v1");
		assert_eq!(std::fs::read(&other).unwrap(), b"keep-user-mod");

		// Standalone sidecar present without fallback pair or the other sidecar.
		let root2 = temp_dir("deploy_partial_sidecar");
		let src2 = root2.join("models");
		let mods2 = root2.join("~mods");
		std::fs::create_dir_all(&src2).unwrap();
		std::fs::write(src2.join(MODEL_FILES[0]), b"models-pak").unwrap();
		std::fs::write(src2.join(MODEL_FILES[1]), b"models-dat").unwrap();
		std::fs::write(src2.join(texmap), b"texmap-only").unwrap();
		assert_eq!(deploy_models_from(&src2, &mods2).unwrap(), 3);
		assert_eq!(std::fs::read(mods2.join(texmap)).unwrap(), b"texmap-only");
		assert!(!mods2.join(slotmap).exists());
		assert!(!mods2.join(fb_pak).exists());
		assert!(!mods2.join(fb_dat).exists());

		let _ = std::fs::remove_dir_all(&root);
		let _ = std::fs::remove_dir_all(&root2);
	}

	#[test]
	fn deploy_rejects_incomplete_optional_fallback_pair() {
		let root = temp_dir("deploy_incomplete_fallback");
		let src = root.join("models");
		let mods = root.join("~mods");
		std::fs::create_dir_all(&src).unwrap();

		let (fb_pak, fb_dat) = OPTIONAL_MODEL_PAIRS[0];
		std::fs::write(src.join(MODEL_FILES[0]), b"models-pak").unwrap();
		std::fs::write(src.join(MODEL_FILES[1]), b"models-dat").unwrap();

		// Only fallback .pak present -> clear error naming missing .dat sibling.
		std::fs::write(src.join(fb_pak), b"fallback-pak").unwrap();
		let err = deploy_models_from(&src, &mods).unwrap_err();
		assert!(err.contains(fb_dat), "unexpected error: {err}");
		assert!(!mods.exists());

		// Only fallback .dat present -> clear error naming missing .pak sibling.
		std::fs::remove_file(src.join(fb_pak)).unwrap();
		std::fs::write(src.join(fb_dat), b"fallback-dat").unwrap();
		let err = deploy_models_from(&src, &mods).unwrap_err();
		assert!(err.contains(fb_pak), "unexpected error: {err}");
		assert!(!mods.exists());

		let _ = std::fs::remove_dir_all(&root);
	}
}
