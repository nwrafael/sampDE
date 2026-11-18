use std::path::{Path, PathBuf};

#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub enum Theme {
	#[default]
	Modern,
	Classic,
}

impl Theme {
	pub fn as_str(self) -> &'static str {
		match self {
			Self::Modern => "modern",
			Self::Classic => "classic",
		}
	}

	pub fn from_str(s: &str) -> Self {
		if s.trim().eq_ignore_ascii_case("classic") { Self::Classic } else { Self::Modern }
	}
}

#[derive(Clone, Debug, PartialEq, Eq)]
pub struct SavedServer {
	pub host: String,
	pub port: u16,
	pub name: String,
	pub password: String,
}

impl SavedServer {
	pub fn address(&self) -> String {
		format!("{}:{}", self.host, self.port)
	}
}

#[derive(Clone, Debug, Default, PartialEq, Eq)]
pub struct Config {
	pub nick: String,
	pub game: String,
	pub theme: Theme,
	pub servers: Vec<SavedServer>,
}

pub fn config_path() -> Option<PathBuf> {
	if let Some(p) = std::env::var_os("SAMPDE_CONFIG") {
		return Some(PathBuf::from(p));
	}
	Some(std::env::current_exe().ok()?.with_file_name("sampde.cfg"))
}

pub fn parse_address(raw: &str) -> Result<(String, u16), String> {
	let mut s = raw.trim();
	if s.len() >= 7 && s[..7].eq_ignore_ascii_case("samp://") {
		s = &s[7..];
	}
	s = s.trim_end_matches('/').trim();
	if s.is_empty() {
		return Err("Enter a server address (host[:port]).".into());
	}
	let (host, port) = match s.rsplit_once(':') {
		Some((h, p)) => {
			let port: u16 = p.trim().parse().map_err(|_| "Invalid port (expected 1-65535).".to_owned())?;
			if port == 0 {
				return Err("Invalid port (expected 1-65535).".into());
			}
			(h.trim(), port)
		}
		None => (s, 7777),
	};
	if host.is_empty() || host.chars().any(|c| c.is_whitespace() || c.is_control()) {
		return Err("Invalid server host.".into());
	}
	Ok((host.to_owned(), port))
}

pub fn validate_nick(raw: &str) -> Result<String, &'static str> {
	let nick = raw.trim();
	if nick.is_empty() {
		return Err("Enter a nickname before connecting.");
	}
	if nick.len() > 24 {
		return Err("Nickname must be at most 24 characters.");
	}
	if nick.bytes().any(|b| b <= 0x20 || b == 0x7f) {
		return Err("Nickname cannot contain spaces or control characters.");
	}
	Ok(nick.to_owned())
}

pub fn game_exe_path(dir: &Path) -> PathBuf {
	let canonical = dir.join("Gameface").join("Binaries").join("Win64").join("SanAndreas.exe");
	if canonical.is_file() {
		return canonical;
	}
	if dir.file_name().is_some_and(|n| n.eq_ignore_ascii_case("SanAndreas.exe")) && dir.is_file() {
		return dir.to_path_buf();
	}
	for rel in [&["Binaries", "Win64", "SanAndreas.exe"][..], &["Win64", "SanAndreas.exe"][..], &["SanAndreas.exe"][..]] {
		let cand = rel.iter().fold(dir.to_path_buf(), |acc, p| acc.join(p));
		if cand.is_file() {
			return cand;
		}
	}
	canonical
}

fn detect_game_dir() -> Option<PathBuf> {
	if let Some(dir) = std::env::var_os("SAMPDE_GAME_DIR").filter(|s| !s.is_empty()) {
		return Some(PathBuf::from(dir));
	}
	let exe = std::env::current_exe().ok()?;
	let mut cur = exe.parent();
	for _ in 0..4 {
		let dir = cur?;
		if game_exe_path(dir).is_file() {
			return Some(dir.to_path_buf());
		}
		cur = dir.parent();
	}
	None
}

fn escape_field(s: &str) -> String {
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

fn unescape_field(s: &str) -> String {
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

impl Config {
	pub fn parse(text: &str) -> Self {
		let mut cfg = Self::default();
		let mut legacy_address = None;
		for line in text.lines() {
			let Some((key, val)) = line.split_once('=') else { continue };
			match key.trim() {
				"nick" => cfg.nick = unescape_field(val),
				"game" => cfg.game = unescape_field(val),
				"theme" => cfg.theme = Theme::from_str(val),
				"address" => legacy_address = Some(val.trim().to_owned()),
				"server" => {
					let mut parts = val.splitn(3, '\t');
					let addr = parts.next().map(unescape_field).unwrap_or_default();
					let name = parts.next().map(unescape_field).unwrap_or_default();
					let password = parts.next().map(unescape_field).unwrap_or_default();
					if let Ok((host, port)) = parse_address(&addr) {
						if !cfg.servers.iter().any(|s| s.host.eq_ignore_ascii_case(&host) && s.port == port) {
							cfg.servers.push(SavedServer { host, port, name, password });
						}
					}
				}
				_ => {}
			}
		}
		if cfg.servers.is_empty() {
			if let Some(addr) = legacy_address.filter(|a| !a.is_empty()) {
				if let Ok((host, port)) = parse_address(&addr) {
					cfg.servers.push(SavedServer { host, port, name: String::new(), password: String::new() });
				}
			}
		}
		cfg
	}

	pub fn serialize(&self) -> String {
		let mut out = String::new();
		out.push_str(&format!("nick={}\n", escape_field(&self.nick)));
		out.push_str(&format!("game={}\n", escape_field(&self.game)));
		out.push_str(&format!("theme={}\n", self.theme.as_str()));
		for srv in &self.servers {
			out.push_str(&format!(
				"server={}\t{}\t{}\n",
				escape_field(&srv.address()),
				escape_field(&srv.name),
				escape_field(&srv.password),
			));
		}
		out
	}

	pub fn load() -> Self {
		let mut cfg = config_path()
			.and_then(|p| std::fs::read_to_string(p).ok())
			.map(|t| Self::parse(&t))
			.unwrap_or_default();
		if cfg.game.is_empty() {
			if let Some(dir) = detect_game_dir() {
				cfg.game = dir.to_string_lossy().into_owned();
			}
		}
		cfg
	}

	pub fn save(&self) {
		let Some(path) = config_path() else { return };
		let data = self.serialize();
		let tmp = path.with_extension("cfg.tmp");
		if std::fs::write(&tmp, &data).is_ok() && std::fs::rename(&tmp, &path).is_ok() {
			return;
		}
		let _ = std::fs::remove_file(&tmp);
		let _ = std::fs::write(&path, data);
	}
}

#[cfg(test)]
mod tests {
	use super::*;

	#[test]
	fn parses_addresses_and_samp_urls() {
		assert_eq!(parse_address("127.0.0.1").unwrap(), ("127.0.0.1".into(), 7777));
		assert_eq!(parse_address("  play.example.org:7788 ").unwrap(), ("play.example.org".into(), 7788));
		assert_eq!(parse_address("samp://192.168.0.5:7779/").unwrap(), ("192.168.0.5".into(), 7779));
		assert!(parse_address("").is_err());
		assert!(parse_address("127.0.0.1:0").is_err());
		assert!(parse_address("127.0.0.1:99999").is_err());
		assert!(parse_address("bad host:7777").is_err());
	}

	#[test]
	fn migrates_legacy_m1_config() {
		let legacy = "nick=CJ\naddress=127.0.0.1:7777\ngame=C:\\Games\\SA\n";
		let cfg = Config::parse(legacy);
		assert_eq!(cfg.nick, "CJ");
		assert_eq!(cfg.game, "C:\\Games\\SA");
		assert_eq!(cfg.theme, Theme::Modern);
		assert_eq!(
			cfg.servers,
			vec![SavedServer { host: "127.0.0.1".into(), port: 7777, name: String::new(), password: String::new() }]
		);
	}

	#[test]
	fn round_trips_special_chars_and_deduplicates_servers() {
		let original = Config {
			nick: "Rafa_DE".into(),
			game: "D:\\Rockstar Games\\GTA SA DE".into(),
			theme: Theme::Classic,
			servers: vec![
				SavedServer {
					host: "127.0.0.1".into(),
					port: 7777,
					name: "open.mp\tserver=1".into(),
					password: "sec\\ret=pass".into(),
				},
				SavedServer {
					host: "play.samp.test".into(),
					port: 7778,
					name: String::new(),
					password: String::new(),
				},
			],
		};
		let text = original.serialize();
		let loaded = Config::parse(&text);
		assert_eq!(loaded, original);
	}

	#[test]
	fn validates_nicknames() {
		assert_eq!(validate_nick("  Carl_Johnson ").unwrap(), "Carl_Johnson");
		assert!(validate_nick("").is_err());
		assert!(validate_nick("has space").is_err());
		assert!(validate_nick(&"a".repeat(25)).is_err());
	}

	#[test]
	fn resolves_game_exe_from_root_or_subfolders() {
		let root = std::env::temp_dir().join(format!("sampde_cfg_test_{}", std::process::id()));
		let win64 = root.join("Gameface").join("Binaries").join("Win64");
		std::fs::create_dir_all(&win64).unwrap();
		let exe = win64.join("SanAndreas.exe");
		std::fs::write(&exe, b"MZ").unwrap();

		assert_eq!(game_exe_path(&root), exe);
		assert_eq!(game_exe_path(&root.join("Gameface")), exe);
		assert_eq!(game_exe_path(&win64), exe);
		assert_eq!(game_exe_path(&exe), exe);

		let _ = std::fs::remove_dir_all(&root);
	}
}
