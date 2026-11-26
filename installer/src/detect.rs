use std::fs;
use std::path::{Path, PathBuf};

use crate::win;

pub const STEAM_APP_ID: &str = "1547000";
const DEFAULT_GAME_FOLDER_NAME: &str = "GTA San Andreas - The Definitive Edition";

pub fn game_exe_path(dir: &Path) -> PathBuf {
	dir.join("Gameface")
		.join("Binaries")
		.join("Win64")
		.join("SanAndreas.exe")
}

/// Validates and normalizes a GTA SA DE directory to the game root (parent of `Gameface`).
pub fn normalize_game_dir(dir: &Path) -> Option<PathBuf> {
	if game_exe_path(dir).is_file() {
		return Some(dir.to_path_buf());
	}
	if dir.join("Binaries").join("Win64").join("SanAndreas.exe").is_file()
		&& dir.file_name().is_some_and(|n| n.eq_ignore_ascii_case("Gameface"))
	{
		return dir.parent().map(Path::to_path_buf);
	}
	if dir.join("Win64").join("SanAndreas.exe").is_file()
		&& dir.file_name().is_some_and(|n| n.eq_ignore_ascii_case("Binaries"))
		&& dir.parent().and_then(Path::file_name).is_some_and(|n| n.eq_ignore_ascii_case("Gameface"))
	{
		return dir.parent().and_then(Path::parent).map(Path::to_path_buf);
	}
	if dir.join("SanAndreas.exe").is_file()
		&& dir.file_name().is_some_and(|n| n.eq_ignore_ascii_case("Win64"))
		&& dir.parent().and_then(Path::file_name).is_some_and(|n| n.eq_ignore_ascii_case("Binaries"))
		&& dir
			.parent()
			.and_then(Path::parent)
			.and_then(Path::file_name)
			.is_some_and(|n| n.eq_ignore_ascii_case("Gameface"))
	{
		return dir
			.parent()
			.and_then(Path::parent)
			.and_then(Path::parent)
			.map(Path::to_path_buf);
	}
	None
}

fn unescape_quoted(raw: &str) -> String {
	let mut out = String::with_capacity(raw.len());
	let mut chars = raw.chars();
	while let Some(ch) = chars.next() {
		if ch == '\\' {
			match chars.next() {
				Some('\\') => out.push('\\'),
				Some('"') => out.push('"'),
				Some('/') => out.push('/'),
				Some('n') => out.push('\n'),
				Some('r') => out.push('\r'),
				Some('t') => out.push('\t'),
				Some(other) => {
					out.push('\\');
					out.push(other);
				}
				None => out.push('\\'),
			}
		} else {
			out.push(ch);
		}
	}
	out
}

fn parse_quoted_pair(line: &str) -> Option<(String, String)> {
	let bytes = line.as_bytes();
	let mut i = 0;
	let mut parts = Vec::with_capacity(2);
	while i < bytes.len() && parts.len() < 2 {
		while i < bytes.len() && bytes[i].is_ascii_whitespace() {
			i += 1;
		}
		if i >= bytes.len() || bytes[i] != b'"' {
			return None;
		}
		i += 1;
		let start = i;
		let mut escaped = false;
		while i < bytes.len() {
			if escaped {
				escaped = false;
				i += 1;
				continue;
			}
			if bytes[i] == b'\\' {
				escaped = true;
				i += 1;
				continue;
			}
			if bytes[i] == b'"' {
				break;
			}
			i += 1;
		}
		if i >= bytes.len() || bytes[i] != b'"' {
			return None;
		}
		parts.push(unescape_quoted(&line[start..i]));
		i += 1;
	}
	if parts.len() == 2 {
		Some((parts.remove(0), parts.remove(0)))
	} else {
		None
	}
}

/// Extracts library paths from Steam's `libraryfolders.vdf`.
pub fn parse_vdf_library_paths(vdf: &str) -> Vec<PathBuf> {
	let mut out: Vec<PathBuf> = Vec::new();
	for line in vdf.lines() {
		let Some((k, v)) = parse_quoted_pair(line) else { continue };
		if k.eq_ignore_ascii_case("path") && !v.is_empty() {
			if !out.iter().any(|p| p.to_string_lossy().eq_ignore_ascii_case(&v)) {
				out.push(PathBuf::from(v));
			}
		}
	}
	out
}

/// Extracts `"installdir"` from a Steam `appmanifest_<appid>.acf`.
pub fn parse_acf_installdir(acf: &str) -> Option<String> {
	for line in acf.lines() {
		let Some((k, v)) = parse_quoted_pair(line) else { continue };
		if k.eq_ignore_ascii_case("installdir") && !v.is_empty() {
			return Some(v);
		}
	}
	None
}

/// Extracts `"InstallLocation"` from an Epic Games Launcher `.item` JSON manifest.
pub fn parse_epic_manifest_install_location(json: &str) -> Option<String> {
	let key = "\"InstallLocation\"";
	let pos = json.find(key)?;
	let rest = &json[pos + key.len()..];
	let colon = rest.find(':')?;
	let after_colon = rest[colon + 1..].trim_start();
	if !after_colon.starts_with('"') {
		return None;
	}
	let bytes = after_colon.as_bytes();
	let mut i = 1;
	let mut escaped = false;
	while i < bytes.len() {
		if escaped {
			escaped = false;
			i += 1;
			continue;
		}
		if bytes[i] == b'\\' {
			escaped = true;
			i += 1;
			continue;
		}
		if bytes[i] == b'"' {
			let val = unescape_quoted(&after_colon[1..i]);
			return (!val.is_empty()).then_some(val);
		}
		i += 1;
	}
	None
}

pub fn find_game_in_steam_root(steam_root: &Path) -> Option<PathBuf> {
	let mut libs = vec![steam_root.to_path_buf()];
	let vdf_path = steam_root.join("steamapps").join("libraryfolders.vdf");
	if let Ok(vdf) = fs::read_to_string(&vdf_path) {
		for lib in parse_vdf_library_paths(&vdf) {
			if !libs.iter().any(|p| p.to_string_lossy().eq_ignore_ascii_case(&lib.to_string_lossy())) {
				libs.push(lib);
			}
		}
	}

	let manifest_name = format!("appmanifest_{STEAM_APP_ID}.acf");
	for lib in &libs {
		let steamapps = lib.join("steamapps");
		let acf_path = steamapps.join(&manifest_name);
		if let Ok(acf) = fs::read_to_string(&acf_path) {
			if let Some(installdir) = parse_acf_installdir(&acf) {
				if let Some(root) = normalize_game_dir(&steamapps.join("common").join(installdir)) {
					return Some(root);
				}
			}
		}
		if let Some(root) = normalize_game_dir(&steamapps.join("common").join(DEFAULT_GAME_FOLDER_NAME)) {
			return Some(root);
		}
	}
	None
}

pub fn find_game_in_epic_manifests_dir(manifests_dir: &Path) -> Option<PathBuf> {
	let entries = fs::read_dir(manifests_dir).ok()?;
	for entry in entries.flatten() {
		let path = entry.path();
		if path.extension().and_then(|e| e.to_str()).is_none_or(|e| !e.eq_ignore_ascii_case("item")) {
			continue;
		}
		let Ok(text) = fs::read_to_string(&path) else { continue };
		let Some(loc) = parse_epic_manifest_install_location(&text) else { continue };
		if let Some(root) = normalize_game_dir(Path::new(&loc)) {
			return Some(root);
		}
	}
	None
}

/// Escapes a config field value identically to `launcher/src/config.rs`.
pub fn escape_cfg_field(s: &str) -> String {
	let mut out = String::with_capacity(s.len());
	for ch in s.chars() {
		match ch {
			'\\' => out.push_str("\\\\"),
			'\t' => out.push_str("\\t"),
			'\n' => out.push_str("\\n"),
			'\r' => out.push_str("\\r"),
			_ => out.push(ch),
		}
	}
	out
}

pub fn unescape_cfg_field(s: &str) -> String {
	let mut out = String::with_capacity(s.len());
	let mut chars = s.chars();
	while let Some(ch) = chars.next() {
		if ch == '\\' {
			match chars.next() {
				Some('t') => out.push('\t'),
				Some('n') => out.push('\n'),
				Some('r') => out.push('\r'),
				Some('\\') => out.push('\\'),
				Some(other) => {
					out.push('\\');
					out.push(other);
				}
				None => out.push('\\'),
			}
		} else {
			out.push(ch);
		}
	}
	out
}

pub fn read_cfg_game_dir(cfg_path: &Path) -> Option<PathBuf> {
	let text = fs::read_to_string(cfg_path).ok()?;
	for line in text.lines() {
		let Some((k, v)) = line.split_once('=') else { continue };
		if k.trim() == "game" {
			let decoded = unescape_cfg_field(v);
			if !decoded.trim().is_empty() {
				return Some(PathBuf::from(decoded));
			}
		}
	}
	None
}

pub fn format_initial_cfg(game_dir: &Path) -> String {
	format!(
		"nick=\ngame={}\ntheme=modern\nsave_server_passwords=0\nsave_rcon_passwords=0\n",
		escape_cfg_field(&game_dir.to_string_lossy()),
	)
}

pub fn detect_game_dir(existing_install_dir: Option<&Path>) -> Option<PathBuf> {
	if let Some(dir) = std::env::var_os("SAMPDE_GAME_DIR").filter(|s| !s.is_empty()) {
		if let Some(root) = normalize_game_dir(Path::new(&dir)) {
			return Some(root);
		}
	}

	if let Some(install_dir) = existing_install_dir {
		if let Some(cfg_game) = read_cfg_game_dir(&install_dir.join("sampde.cfg")) {
			if let Some(root) = normalize_game_dir(&cfg_game) {
				return Some(root);
			}
		}
	}

	// Steam (HKCU SteamPath, HKLM WOW6432Node/native InstallPath, default location)
	let mut steam_roots = Vec::new();
	if let Some(p) = win::read_reg_sz(false, false, r"Software\Valve\Steam", "SteamPath") {
		steam_roots.push(PathBuf::from(p));
	}
	if let Some(p) = win::read_reg_sz(true, true, r"SOFTWARE\Valve\Steam", "InstallPath") {
		steam_roots.push(PathBuf::from(p));
	}
	if let Some(p) = win::read_reg_sz(true, false, r"SOFTWARE\Valve\Steam", "InstallPath") {
		steam_roots.push(PathBuf::from(p));
	}
	steam_roots.push(PathBuf::from(r"C:\Program Files (x86)\Steam"));
	for root in steam_roots {
		if let Some(found) = find_game_in_steam_root(&root) {
			return Some(found);
		}
	}

	// Rockstar Games Launcher registry
	let rgl_keys = [
		r"SOFTWARE\Rockstar Games\Grand Theft Auto - San Andreas Definitive Edition",
		r"SOFTWARE\Rockstar Games\Grand Theft Auto: San Andreas - The Definitive Edition",
		r"SOFTWARE\Rockstar Games\Grand Theft Auto San Andreas - The Definitive Edition",
	];
	for key in rgl_keys {
		for wow32 in [true, false] {
			for val_name in ["InstallFolder", "InstallLocation"] {
				if let Some(p) = win::read_reg_sz(true, wow32, key, val_name) {
					if let Some(root) = normalize_game_dir(Path::new(&p)) {
						return Some(root);
					}
				}
			}
		}
	}

	// Epic Games Launcher manifests
	if let Some(dir) = win::epic_manifests_dir() {
		if let Some(found) = find_game_in_epic_manifests_dir(&dir) {
			return Some(found);
		}
	}

	None
}

#[cfg(test)]
mod tests {
	use super::*;

	fn temp_dir(name: &str) -> PathBuf {
		let dir = std::env::temp_dir().join(format!("sampde-detect-test-{}-{}", name, std::process::id()));
		let _ = fs::remove_dir_all(&dir);
		fs::create_dir_all(&dir).unwrap();
		dir
	}

	fn make_fake_game(root: &Path) {
		let exe = game_exe_path(root);
		fs::create_dir_all(exe.parent().unwrap()).unwrap();
		fs::write(exe, b"MZ").unwrap();
	}

	#[test]
	fn normalizes_root_and_nested_game_subfolders() {
		let root = temp_dir("norm");
		let game = root.join("GTA San Andreas - The Definitive Edition");
		make_fake_game(&game);

		assert_eq!(normalize_game_dir(&game).as_deref(), Some(game.as_path()));
		assert_eq!(normalize_game_dir(&game.join("Gameface")).as_deref(), Some(game.as_path()));
		assert_eq!(normalize_game_dir(&game.join("Gameface/Binaries")).as_deref(), Some(game.as_path()));
		assert_eq!(normalize_game_dir(&game.join("Gameface/Binaries/Win64")).as_deref(), Some(game.as_path()));
		assert_eq!(normalize_game_dir(&root), None);

		let _ = fs::remove_dir_all(&root);
	}

	#[test]
	fn parses_steam_vdf_and_acf() {
		let vdf = r#"
"libraryfolders"
{
	"0"
	{
		"path"		"C:\\Program Files (x86)\\Steam"
	}
	"1"
	{
		"path"		"D:\\Games\\SteamLibrary"
		"apps"
		{
			"1547000"		"19000000000"
		}
	}
}
"#;
		let libs = parse_vdf_library_paths(vdf);
		assert_eq!(
			libs,
			vec![
				PathBuf::from(r"C:\Program Files (x86)\Steam"),
				PathBuf::from(r"D:\Games\SteamLibrary"),
			]
		);

		let acf = r#"
"AppState"
{
	"appid"		"1547000"
	"installdir"		"GTA San Andreas - The Definitive Edition"
}
"#;
		assert_eq!(
			parse_acf_installdir(acf).as_deref(),
			Some("GTA San Andreas - The Definitive Edition")
		);
	}

	#[test]
	fn finds_game_across_steam_secondary_library() {
		let root = temp_dir("steam");
		let steam_root = root.join("Steam");
		let lib2 = root.join("Lib2");
		let game = lib2.join("steamapps/common/CustomGTAFolder");
		make_fake_game(&game);

		fs::create_dir_all(steam_root.join("steamapps")).unwrap();
		let escaped_lib2 = lib2.to_string_lossy().replace('\\', "\\\\");
		fs::write(
			steam_root.join("steamapps/libraryfolders.vdf"),
			format!("\"libraryfolders\"\n{{\n\t\"0\"\n\t{{\n\t\t\"path\"\t\t\"{escaped_lib2}\"\n\t}}\n}}\n"),
		)
		.unwrap();
		fs::write(
			lib2.join("steamapps/appmanifest_1547000.acf"),
			"\"AppState\"\n{\n\t\"appid\"\t\t\"1547000\"\n\t\"installdir\"\t\t\"CustomGTAFolder\"\n}\n",
		)
		.unwrap();

		assert_eq!(find_game_in_steam_root(&steam_root).as_deref(), Some(game.as_path()));
		let _ = fs::remove_dir_all(&root);
	}

	#[test]
	fn parses_and_finds_epic_manifest() {
		let root = temp_dir("epic");
		let manifests = root.join("Manifests");
		fs::create_dir_all(&manifests).unwrap();
		let game = root.join("EpicGTA");
		make_fake_game(&game);

		let escaped = game.to_string_lossy().replace('\\', "\\\\");
		fs::write(
			manifests.join("other.item"),
			r#"{"DisplayName": "Other", "InstallLocation": "/nonexistent"}"#,
		)
		.unwrap();
		fs::write(
			manifests.join("gtasa.item"),
			format!("{{\n  \"DisplayName\": \"Grand Theft Auto: San Andreas\",\n  \"InstallLocation\": \"{escaped}\"\n}}"),
		)
		.unwrap();

		assert_eq!(find_game_in_epic_manifests_dir(&manifests).as_deref(), Some(game.as_path()));
		let _ = fs::remove_dir_all(&root);
	}

	#[test]
	fn round_trips_initial_config_game_path() {
		let root = temp_dir("cfg");
		let cfg_path = root.join("sampde.cfg");
		let sample = Path::new(r"C:\Games\GTA San Andreas - The Definitive Edition");
		fs::write(&cfg_path, format_initial_cfg(sample)).unwrap();
		assert_eq!(read_cfg_game_dir(&cfg_path).as_deref(), Some(sample));
		let _ = fs::remove_dir_all(&root);
	}
}
