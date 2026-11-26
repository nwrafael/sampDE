#![windows_subsystem = "windows"]

mod detect;
mod ops;
mod payload;
mod win;

use std::path::{Path, PathBuf};
use std::process::ExitCode;
use std::sync::{Arc, Mutex};
use std::time::Instant;

use slint::{ComponentHandle, SharedString};

slint::include_modules!();

fn update_game_validation(ui: &InstallerWindow, raw_path: &str, auto_detected: bool) {
	let trimmed = raw_path.trim();
	let setup = ui.global::<Setup>();
	if trimmed.is_empty() {
		setup.set_game_valid(false);
		setup.set_game_hint("Folder containing SanAndreas.exe".into());
		return;
	}
	if detect::normalize_game_dir(Path::new(trimmed)).is_some() {
		setup.set_game_valid(true);
		setup.set_game_hint(
			if auto_detected { "SanAndreas.exe found (detected)" } else { "SanAndreas.exe found" }.into(),
		);
	} else {
		setup.set_game_valid(false);
		setup.set_game_hint("SanAndreas.exe not found in this folder".into());
	}
}

fn format_size_mb(bytes: u64) -> String {
	let mb = (bytes as f64 / (1024.0 * 1024.0)).ceil() as u64;
	format!("{mb} MB required")
}

fn run_gui(uninstall_mode: bool) -> Result<(), String> {
	let ui = InstallerWindow::new().map_err(|e| e.to_string())?;
	let setup = ui.global::<Setup>();

	setup.set_uninstall_mode(uninstall_mode);
	setup.set_version(ops::VERSION.into());
	setup.set_can_browse(cfg!(windows));

	let self_delete: Arc<Mutex<Option<(PathBuf, PathBuf)>>> = Arc::new(Mutex::new(None));

	if uninstall_mode {
		let (install_dir, game_dir) = ops::resolve_uninstall_targets();
		setup.set_screen(3);
		setup.set_install_dir(install_dir.to_string_lossy().into_owned().into());
		setup.set_game_dir(
			game_dir
				.as_ref()
				.map(|p| p.to_string_lossy().into_owned())
				.unwrap_or_default()
				.into(),
		);
		setup.set_has_config(install_dir.join("sampde.cfg").is_file());
		setup.set_remove_config(false);
	} else {
		let (existing_install, existing_game) = win::read_installed_locations();
		let install_dir = existing_install
			.clone()
			.unwrap_or_else(win::default_install_dir);
		let is_upgrade = ops::is_existing_install(&install_dir);
		let detected_game = existing_game
			.and_then(|g| detect::normalize_game_dir(&g))
			.or_else(|| detect::detect_game_dir(Some(&install_dir)));

		if let Ok(hdr) = payload::embedded_header() {
			setup.set_size_label(format_size_mb(hdr.total_bytes).into());
		}
		setup.set_screen(0);
		setup.set_is_upgrade(is_upgrade);
		setup.set_install_dir(install_dir.to_string_lossy().into_owned().into());
		if let Some(game) = detected_game {
			let s = game.to_string_lossy().into_owned();
			setup.set_game_dir(s.clone().into());
			update_game_validation(&ui, &s, true);
		} else {
			update_game_validation(&ui, "", false);
		}
	}

	{
		let weak = ui.as_weak();
		ui.global::<Setup>().on_install_dir_edited(move |val| {
			let Some(ui) = weak.upgrade() else { return };
			let setup = ui.global::<Setup>();
			setup.set_error_text(SharedString::default());
			setup.set_is_upgrade(ops::is_existing_install(Path::new(val.trim())));
		});
	}

	{
		let weak = ui.as_weak();
		ui.global::<Setup>().on_game_dir_edited(move |val| {
			let Some(ui) = weak.upgrade() else { return };
			ui.global::<Setup>().set_error_text(SharedString::default());
			update_game_validation(&ui, &val, false);
		});
	}

	{
		let weak = ui.as_weak();
		ui.global::<Setup>().on_browse_install_dir(move || {
			let Some(ui) = weak.upgrade() else { return };
			if let Some(dir) = win::pick_folder("Select install folder for sampDE", "SAMPDE_PICK_INSTALL_DIR") {
				let s = dir.to_string_lossy().into_owned();
				let setup = ui.global::<Setup>();
				setup.set_install_dir(s.into());
				setup.set_error_text(SharedString::default());
				setup.set_is_upgrade(ops::is_existing_install(&dir));
			}
		});
	}

	{
		let weak = ui.as_weak();
		ui.global::<Setup>().on_browse_game_dir(move || {
			let Some(ui) = weak.upgrade() else { return };
			if let Some(dir) = win::pick_folder(
				"Select GTA: San Andreas - The Definitive Edition folder",
				"SAMPDE_PICK_GAME_DIR",
			) {
				let normalized = detect::normalize_game_dir(&dir).unwrap_or(dir);
				let s = normalized.to_string_lossy().into_owned();
				let setup = ui.global::<Setup>();
				setup.set_game_dir(s.clone().into());
				setup.set_error_text(SharedString::default());
				update_game_validation(&ui, &s, false);
			}
		});
	}

	{
		let weak = ui.as_weak();
		ui.global::<Setup>().on_start_install(move || {
			let Some(ui) = weak.upgrade() else { return };
			let setup = ui.global::<Setup>();
			let install_str = setup.get_install_dir().to_string();
			let game_str = setup.get_game_dir().to_string();
			let Some(game_dir) = detect::normalize_game_dir(Path::new(game_str.trim())) else {
				update_game_validation(&ui, &game_str, false);
				return;
			};
			if install_str.trim().is_empty() {
				setup.set_error_text("Choose an install folder".into());
				return;
			}
			if let Err(msg) = ops::check_not_running() {
				setup.set_error_text(msg.into());
				return;
			}

			let plan = ops::InstallPlan {
				install_dir: PathBuf::from(install_str.trim()),
				game_dir: game_dir.clone(),
				desktop_shortcut: setup.get_desktop_shortcut(),
				register_protocol: setup.get_register_protocol(),
			};
			setup.set_game_dir(game_dir.to_string_lossy().into_owned().into());
			setup.set_error_text(SharedString::default());
			setup.set_progress(0.0);
			setup.set_progress_percent("0%".into());
			setup.set_progress_label("Preparing folders".into());
			setup.set_screen(1);

			let weak_bg = ui.as_weak();
			std::thread::spawn(move || {
				let mut last_tick = Instant::now();
				let mut last_label = String::new();
				let res = ops::run_install(&plan, |label, frac| {
					let now = Instant::now();
					if label != last_label || frac >= 1.0 || now.duration_since(last_tick).as_millis() >= 32 {
						last_tick = now;
						last_label = label.to_owned();
						let label_owned = label.to_owned();
						let pct = format!("{}%", (frac.clamp(0.0, 1.0) * 100.0).round() as u32);
						let _ = weak_bg.upgrade_in_event_loop(move |ui| {
							let s = ui.global::<Setup>();
							s.set_progress(frac);
							s.set_progress_percent(pct.into());
							s.set_progress_label(label_owned.into());
						});
					}
				});

				let _ = weak_bg.upgrade_in_event_loop(move |ui| {
					let s = ui.global::<Setup>();
					match res {
						Ok(()) => {
							s.set_progress(1.0);
							s.set_progress_percent("100%".into());
							s.set_screen(2);
						}
						Err(err) => {
							s.set_error_text(err.into());
							s.set_screen(0);
						}
					}
				});
			});
		});
	}

	{
		let weak = ui.as_weak();
		let self_delete = Arc::clone(&self_delete);
		ui.global::<Setup>().on_start_uninstall(move || {
			let Some(ui) = weak.upgrade() else { return };
			let setup = ui.global::<Setup>();
			if let Err(msg) = ops::check_not_running() {
				setup.set_error_text(msg.into());
				return;
			}
			let install_dir = PathBuf::from(setup.get_install_dir().trim());
			let game_str = setup.get_game_dir().to_string();
			let game_dir = (!game_str.trim().is_empty()).then(|| PathBuf::from(game_str.trim()));
			let plan = ops::UninstallPlan {
				install_dir,
				game_dir,
				remove_config: setup.get_remove_config(),
			};

			setup.set_error_text(SharedString::default());
			setup.set_progress(0.0);
			setup.set_progress_percent("0%".into());
			setup.set_progress_label("Removing files".into());
			setup.set_screen(1);

			let weak_bg = ui.as_weak();
			let self_delete_bg = Arc::clone(&self_delete);

			std::thread::spawn(move || {
				let res = ops::run_uninstall(&plan, |label, frac| {
					let label_owned = label.to_owned();
					let pct = format!("{}%", (frac.clamp(0.0, 1.0) * 100.0).round() as u32);
					let _ = weak_bg.upgrade_in_event_loop(move |ui| {
						let s = ui.global::<Setup>();
						s.set_progress(frac);
						s.set_progress_percent(pct.into());
						s.set_progress_label(label_owned.into());
					});
				});

				match res {
					Ok(outcome) => {
						if let Ok(mut slot) = self_delete_bg.lock() {
							*slot = outcome.self_delete_exe.map(|exe| (exe, outcome.install_dir));
						}
						let _ = weak_bg.upgrade_in_event_loop(move |ui| {
							let s = ui.global::<Setup>();
							s.set_progress(1.0);
							s.set_progress_percent("100%".into());
							s.set_screen(2);
						});
					}
					Err(err) => {
						let _ = weak_bg.upgrade_in_event_loop(move |ui| {
							let s = ui.global::<Setup>();
							s.set_error_text(err.into());
							s.set_screen(3);
						});
					}
				}
			});
		});
	}

	{
		let weak = ui.as_weak();
		ui.global::<Setup>().on_launch_app(move || {
			let Some(ui) = weak.upgrade() else { return };
			let install_dir = PathBuf::from(ui.global::<Setup>().get_install_dir().trim());
			let exe = install_dir.join("sampde.exe");
			if let Err(err) = win::launch_exe(&exe) {
				win::message_box(&err);
			}
			let _ = slint::quit_event_loop();
		});
	}

	ui.global::<Setup>().on_close_app(|| {
		let _ = slint::quit_event_loop();
	});

	let run_res = ui.run().map_err(|e| e.to_string());

	if let Ok(mut slot) = self_delete.lock() {
		if let Some((exe, dir)) = slot.take() {
			win::schedule_self_delete(&exe, &dir);
		}
	}

	run_res
}

fn main() -> ExitCode {
	let uninstall = std::env::args().skip(1).any(|a| a.eq_ignore_ascii_case("--uninstall"));
	match run_gui(uninstall) {
		Ok(()) => ExitCode::SUCCESS,
		Err(e) => {
			win::message_box(&e);
			ExitCode::FAILURE
		}
	}
}
