use std::fs;
use std::path::{Path, PathBuf};

use crate::detect;
use crate::payload;
use crate::win::{self, UninstallRegInfo};

pub const VERSION: &str = env!("SAMPDE_INSTALLER_VERSION");

const APP_FILES: &[&str] = &["sampde.exe", "sampde.dll", "LICENSE", "sampde.log", "sampde.prev.log"];
const MODEL_FILES: &[&str] = &["sampde_models_P.pak", "sampde_models.dat"];

#[derive(Clone, Debug)]
pub struct InstallPlan {
	pub install_dir: PathBuf,
	pub game_dir: PathBuf,
	pub desktop_shortcut: bool,
	pub register_protocol: bool,
}

#[derive(Clone, Debug)]
pub struct UninstallPlan {
	pub install_dir: PathBuf,
	pub game_dir: Option<PathBuf>,
	pub remove_config: bool,
}

#[derive(Clone, Debug)]
pub struct UninstallOutcome {
	pub self_delete_exe: Option<PathBuf>,
	pub install_dir: PathBuf,
}

pub fn check_not_running() -> Result<(), String> {
	let running = win::running_blocking_processes();
	if running.is_empty() {
		Ok(())
	} else {
		Err(format!("Close {} before continuing", running.join(" and ")))
	}
}

fn same_path(a: &Path, b: &Path) -> bool {
	match (fs::canonicalize(a), fs::canonicalize(b)) {
		(Ok(ca), Ok(cb)) => ca == cb,
		_ => a.to_string_lossy().eq_ignore_ascii_case(&b.to_string_lossy()),
	}
}

pub fn run_install<F>(plan: &InstallPlan, mut on_progress: F) -> Result<(), String>
where
	F: FnMut(&str, f32),
{
	check_not_running()?;
	let game_root = detect::normalize_game_dir(&plan.game_dir)
		.ok_or_else(|| "SanAndreas.exe not found in the selected game folder".to_owned())?;
	if plan.install_dir.as_os_str().is_empty() {
		return Err("Choose an install folder".into());
	}

	on_progress("Preparing folders", 0.02);
	fs::create_dir_all(&plan.install_dir)
		.map_err(|e| format!("Cannot create {}: {e}", plan.install_dir.display()))?;

	let header = payload::embedded_header()?;
	payload::extract_blob(
		payload::EMBEDDED_PAYLOAD,
		&plan.install_dir,
		&game_root,
		|label, done, total| {
			let frac = if total == 0 { 1.0 } else { (done as f64 / total as f64) as f32 };
			on_progress(label, 0.05 + frac * 0.80);
		},
	)?;

	on_progress("Copying uninstaller", 0.88);
	if let Ok(self_exe) = std::env::current_exe() {
		let uninst_dest = plan.install_dir.join("uninstall.exe");
		if !same_path(&self_exe, &uninst_dest) {
			fs::copy(&self_exe, &uninst_dest)
				.map_err(|e| format!("Cannot copy uninstaller to {}: {e}", uninst_dest.display()))?;
		}
	}

	on_progress("Writing configuration", 0.90);
	let cfg_path = plan.install_dir.join("sampde.cfg");
	if !cfg_path.exists() {
		fs::write(&cfg_path, detect::format_initial_cfg(&game_root))
			.map_err(|e| format!("Cannot write {}: {e}", cfg_path.display()))?;
	}

	on_progress("Creating shortcuts", 0.94);
	let launcher_exe = plan.install_dir.join("sampde.exe");
	if let Some(start_lnk) = win::start_menu_shortcut_path() {
		win::create_shortcut(&start_lnk, &launcher_exe, &plan.install_dir, &launcher_exe, "sampDE")?;
	}
	if plan.desktop_shortcut {
		if let Some(desk_lnk) = win::desktop_shortcut_path() {
			win::create_shortcut(&desk_lnk, &launcher_exe, &plan.install_dir, &launcher_exe, "sampDE")?;
		}
	}

	on_progress("Registering sampDE", 0.97);
	let estimated_kb = header.total_bytes.div_ceil(1024).min(u32::MAX as u64) as u32;
	win::write_uninstall_entry(&UninstallRegInfo {
		version: VERSION,
		install_dir: &plan.install_dir,
		game_dir: &game_root,
		estimated_kb,
	})?;

	if plan.register_protocol {
		win::register_samp_protocol(&launcher_exe)?;
	}

	on_progress("Done", 1.0);
	Ok(())
}

pub fn run_uninstall<F>(plan: &UninstallPlan, mut on_progress: F) -> Result<UninstallOutcome, String>
where
	F: FnMut(&str, f32),
{
	check_not_running()?;

	on_progress("Removing files", 0.15);
	for name in APP_FILES {
		let p = plan.install_dir.join(name);
		if p.exists() {
			fs::remove_file(&p).map_err(|e| format!("Cannot remove {}: {e}", p.display()))?;
		}
	}
	if plan.remove_config {
		let cfg = plan.install_dir.join("sampde.cfg");
		if cfg.exists() {
			fs::remove_file(&cfg).map_err(|e| format!("Cannot remove {}: {e}", cfg.display()))?;
		}
	}

	on_progress("Removing custom models", 0.45);
	if let Some(game_dir) = &plan.game_dir {
		let mods_dir = game_dir.join("Gameface").join("Content").join("Paks").join("~mods");
		for name in MODEL_FILES {
			let p = mods_dir.join(name);
			if p.exists() {
				fs::remove_file(&p).map_err(|e| format!("Cannot remove {}: {e}", p.display()))?;
			}
		}
		// Only removes ~mods if it is now completely empty.
		let _ = fs::remove_dir(&mods_dir);
	}

	on_progress("Removing shortcuts", 0.70);
	if let Some(start_lnk) = win::start_menu_shortcut_path() {
		let _ = fs::remove_file(start_lnk);
	}
	if let Some(desk_lnk) = win::desktop_shortcut_path() {
		let _ = fs::remove_file(desk_lnk);
	}

	on_progress("Removing registry entries", 0.90);
	win::delete_uninstall_entry()?;
	win::unregister_samp_protocol()?;

	let uninst_exe = plan.install_dir.join("uninstall.exe");
	let mut self_delete_exe = None;
	if uninst_exe.exists() {
		let is_self = std::env::current_exe()
			.ok()
			.is_some_and(|cur| same_path(&cur, &uninst_exe));
		if is_self {
			self_delete_exe = Some(uninst_exe);
		} else {
			let _ = fs::remove_file(&uninst_exe);
			let _ = fs::remove_dir(&plan.install_dir);
		}
	} else {
		let _ = fs::remove_dir(&plan.install_dir);
	}

	on_progress("Done", 1.0);
	Ok(UninstallOutcome {
		self_delete_exe,
		install_dir: plan.install_dir.clone(),
	})
}

pub fn resolve_uninstall_targets() -> (PathBuf, Option<PathBuf>) {
	let (reg_install, reg_game) = win::read_installed_locations();
	let install_dir = reg_install.unwrap_or_else(|| {
		std::env::current_exe()
			.ok()
			.and_then(|p| p.parent().map(Path::to_path_buf))
			.unwrap_or_else(win::default_install_dir)
	});
	let game_dir = reg_game
		.or_else(|| detect::read_cfg_game_dir(&install_dir.join("sampde.cfg")))
		.and_then(|g| detect::normalize_game_dir(&g).or(Some(g)));
	(install_dir, game_dir)
}

pub fn is_existing_install(dir: &Path) -> bool {
	dir.join("sampde.exe").is_file() || dir.join("sampde.cfg").is_file()
}
