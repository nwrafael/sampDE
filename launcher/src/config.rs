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

#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub enum DxMode {
	#[default]
	Dx11,
	Dx12,
}

impl DxMode {
	pub fn as_str(self) -> &'static str {
		match self {
			Self::Dx11 => "dx11",
			Self::Dx12 => "dx12",
		}
	}

	pub fn from_str(s: &str) -> Self {
		if s.trim().eq_ignore_ascii_case("dx12") { Self::Dx12 } else { Self::Dx11 }
	}

	pub fn flag(self) -> &'static str {
		match self {
			Self::Dx11 => "-dx11",
			Self::Dx12 => "-dx12",
		}
	}
}

#[derive(Clone, Debug, Default, PartialEq, Eq)]
pub struct SavedServer {
	pub host: String,
	pub port: u16,
	pub name: String,
	pub password: String,
	pub rcon_password: String,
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
	pub dx_mode: DxMode,
	pub save_server_passwords: bool,
	pub save_rcon_passwords: bool,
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
	if s.get(..7).is_some_and(|p| p.eq_ignore_ascii_case("samp://")) {
		s = &s[7..];
	}
	s = s.trim_end_matches('/').trim();
	if s.is_empty() {
		return Err("Enter a server address".into());
	}
	let (host, port) = match s.rsplit_once(':') {
		Some((h, p)) => {
			let port: u16 = p.trim().parse().map_err(|_| "Invalid port (1–65535)".to_owned())?;
			if port == 0 {
				return Err("Invalid port (1–65535)".into());
			}
			(h.trim(), port)
		}
		None => (s, 7777),
	};
	if host.is_empty() || host.chars().any(|c| c.is_whitespace() || c.is_control()) {
		return Err("Invalid server host".into());
	}
	Ok((host.to_owned(), port))
}

pub fn validate_nick(raw: &str) -> Result<String, &'static str> {
	let nick = raw.trim();
	if nick.is_empty() {
		return Err("Enter a nickname");
	}
	if nick.len() > 24 {
		return Err("Nickname cannot exceed 24 characters");
	}
	if nick.bytes().any(|b| b <= 0x20 || b == 0x7f) {
		return Err("Nickname cannot contain spaces");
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
				"dx_mode" => cfg.dx_mode = DxMode::from_str(val),
				"save_server_passwords" => cfg.save_server_passwords = matches!(val.trim(), "1" | "true"),
				"save_rcon_passwords" => cfg.save_rcon_passwords = matches!(val.trim(), "1" | "true"),
				"address" => legacy_address = Some(val.trim().to_owned()),
				"server" => {
					let mut parts = val.splitn(4, '\t');
					let addr = parts.next().map(unescape_field).unwrap_or_default();
					let name = parts.next().map(unescape_field).unwrap_or_default();
					let password = parts.next().map(unescape_field).unwrap_or_default();
					let rcon_password = parts.next().map(unescape_field).unwrap_or_default();
					if let Ok((host, port)) = parse_address(&addr) {
						if !cfg.servers.iter().any(|s| s.host.eq_ignore_ascii_case(&host) && s.port == port) {
							cfg.servers.push(SavedServer { host, port, name, password, rcon_password });
						}
					}
				}
				_ => {}
			}
		}
		if cfg.servers.is_empty() {
			if let Some(addr) = legacy_address.filter(|a| !a.is_empty()) {
				if let Ok((host, port)) = parse_address(&addr) {
					cfg.servers.push(SavedServer { host, port, ..SavedServer::default() });
				}
			}
		}
		cfg
	}

	pub fn set_theme(&mut self, theme: Theme) {
		if self.theme == Theme::Modern
			&& theme == Theme::Classic
			&& self.servers.iter().any(|s| !s.password.is_empty())
		{
			self.save_server_passwords = true;
		}
		self.theme = theme;
	}

	pub fn serialize(&self) -> String {
		let mut out = String::new();
		out.push_str(&format!("nick={}\n", escape_field(&self.nick)));
		out.push_str(&format!("game={}\n", escape_field(&self.game)));
		out.push_str(&format!("theme={}\n", self.theme.as_str()));
		out.push_str(&format!("dx_mode={}\n", self.dx_mode.as_str()));
		out.push_str(&format!("save_server_passwords={}\n", u8::from(self.save_server_passwords)));
		out.push_str(&format!("save_rcon_passwords={}\n", u8::from(self.save_rcon_passwords)));
		let keep_srv_pw = self.theme == Theme::Modern || self.save_server_passwords;
		let keep_rcon_pw = self.save_rcon_passwords;
		for srv in &self.servers {
			let pw = if keep_srv_pw { srv.password.as_str() } else { "" };
			let rcon = if keep_rcon_pw { srv.rcon_password.as_str() } else { "" };
			if rcon.is_empty() {
				out.push_str(&format!(
					"server={}\t{}\t{}\n",
					escape_field(&srv.address()),
					escape_field(&srv.name),
					escape_field(pw),
				));
			} else {
				out.push_str(&format!(
					"server={}\t{}\t{}\t{}\n",
					escape_field(&srv.address()),
					escape_field(&srv.name),
					escape_field(pw),
					escape_field(rcon),
				));
			}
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

/// Parses a binary SA-MP 0.3.7 `.fav` / `USERDATA.DAT` favorites file.
pub fn parse_fav(bytes: &[u8]) -> Result<Vec<SavedServer>, &'static str> {
	if bytes.len() < 8 || &bytes[..4] != b"SAMP" {
		return Err("Invalid SA-MP file.");
	}
	let version = u32::from_le_bytes(bytes[4..8].try_into().unwrap());
	if version != 1 {
		return Err("Bad SA-MP favorites file version.\n\nYour client may need updating.");
	}
	if bytes.len() < 12 {
		return Err("Invalid SA-MP file.");
	}
	let count = u32::from_le_bytes(bytes[8..12].try_into().unwrap()) as usize;
	if count > 65_536 {
		return Err("Invalid SA-MP file.");
	}
	let mut pos = 12usize;
	let read_u32 = |pos: &mut usize| -> Result<u32, &'static str> {
		let end = pos.checked_add(4).ok_or("Invalid SA-MP file.")?;
		let slice = bytes.get(*pos..end).ok_or("Invalid SA-MP file.")?;
		*pos = end;
		Ok(u32::from_le_bytes(slice.try_into().unwrap()))
	};
	let read_str = |pos: &mut usize| -> Result<String, &'static str> {
		let len = read_u32(pos)? as usize;
		if len > 4096 {
			return Err("Invalid SA-MP file.");
		}
		let end = pos.checked_add(len).ok_or("Invalid SA-MP file.")?;
		let raw = bytes.get(*pos..end).ok_or("Invalid SA-MP file.")?;
		*pos = end;
		Ok(crate::query::decode_bytes(raw))
	};

	let mut out = Vec::with_capacity(count.min(256));
	for _ in 0..count {
		let host = read_str(&mut pos)?;
		let port_raw = read_u32(&mut pos)?;
		let name = read_str(&mut pos)?;
		let password = read_str(&mut pos)?;
		let rcon_password = read_str(&mut pos)?;
		let host_trimmed = host.trim();
		if host_trimmed.is_empty() || host_trimmed.chars().any(|c| c.is_whitespace() || c.is_control()) {
			continue;
		}
		let Ok(port) = u16::try_from(port_raw) else { continue };
		if port == 0 {
			continue;
		}
		out.push(SavedServer {
			host: host_trimmed.to_owned(),
			port,
			name,
			password,
			rcon_password,
		});
	}
	Ok(out)
}

/// Serializes favorites to the binary SA-MP 0.3.7 `.fav` / `USERDATA.DAT` format.
pub fn serialize_fav(servers: &[SavedServer], include_passwords: bool) -> Vec<u8> {
	let mut out = Vec::with_capacity(12 + servers.len() * 32);
	out.extend_from_slice(b"SAMP");
	out.extend_from_slice(&1u32.to_le_bytes());
	out.extend_from_slice(&(servers.len() as u32).to_le_bytes());
	let write_str = |buf: &mut Vec<u8>, s: &str| {
		let bytes = s.as_bytes();
		buf.extend_from_slice(&(bytes.len() as u32).to_le_bytes());
		buf.extend_from_slice(bytes);
	};
	for srv in servers {
		write_str(&mut out, &srv.host);
		out.extend_from_slice(&(srv.port as u32).to_le_bytes());
		write_str(&mut out, &srv.name);
		if include_passwords {
			write_str(&mut out, &srv.password);
			write_str(&mut out, &srv.rcon_password);
		} else {
			out.extend_from_slice(&0u32.to_le_bytes());
			out.extend_from_slice(&0u32.to_le_bytes());
		}
	}
	out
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
		assert_eq!(cfg.dx_mode, DxMode::Dx11);
		assert_eq!(
			cfg.servers,
			vec![SavedServer { host: "127.0.0.1".into(), port: 7777, ..SavedServer::default() }]
		);
	}

	#[test]
	fn round_trips_dx_mode_and_falls_back_on_unknown() {
		assert_eq!(Config::parse("").dx_mode, DxMode::Dx11);
		assert_eq!(Config::parse("dx_mode=vulkan\n").dx_mode, DxMode::Dx11);
		assert_eq!(Config::parse("dx_mode=DX12\n").dx_mode, DxMode::Dx12);

		for mode in [DxMode::Dx11, DxMode::Dx12] {
			let cfg = Config { dx_mode: mode, ..Config::default() };
			let serialized = cfg.serialize();
			assert!(serialized.contains(&format!("dx_mode={}\n", mode.as_str())));
			assert_eq!(Config::parse(&serialized).dx_mode, mode);
		}
	}

	#[test]
	fn round_trips_special_chars_and_deduplicates_servers() {
		let original = Config {
			nick: "Rafa_DE".into(),
			game: "D:\\Rockstar Games\\GTA SA DE".into(),
			theme: Theme::Classic,
			dx_mode: DxMode::Dx12,
			save_server_passwords: true,
			save_rcon_passwords: true,
			servers: vec![
				SavedServer {
					host: "127.0.0.1".into(),
					port: 7777,
					name: "open.mp\tserver=1".into(),
					password: "sec\\ret=pass".into(),
					rcon_password: "rcon\tpass".into(),
				},
				SavedServer {
					host: "play.samp.test".into(),
					port: 7778,
					..SavedServer::default()
				},
			],
		};
		let text = original.serialize();
		let loaded = Config::parse(&text);
		assert_eq!(loaded, original);
	}

	#[test]
	fn round_trips_samp_fav_binary_and_strips_passwords_when_requested() {
		let list = vec![
			SavedServer {
				host: "127.0.0.1".into(),
				port: 7777,
				name: "Grove Street".into(),
				password: "pw1".into(),
				rcon_password: "rc1".into(),
			},
			SavedServer {
				host: "83.168.69.6".into(),
				port: 5000,
				name: "open.mp server".into(),
				password: String::new(),
				rcon_password: String::new(),
			},
		];
		let with_pw = serialize_fav(&list, true);
		assert_eq!(parse_fav(&with_pw).unwrap(), list);

		let without_pw = serialize_fav(&list, false);
		let parsed_no_pw = parse_fav(&without_pw).unwrap();
		assert_eq!(parsed_no_pw[0].password, "");
		assert_eq!(parsed_no_pw[0].rcon_password, "");
		assert_eq!(parsed_no_pw[0].name, "Grove Street");

		assert_eq!(parse_fav(b"NOPE12345678").unwrap_err(), "Invalid SA-MP file.");
		let mut bad_ver = with_pw.clone();
		bad_ver[4..8].copy_from_slice(&2u32.to_le_bytes());
		assert!(parse_fav(&bad_ver).unwrap_err().starts_with("Bad SA-MP favorites file version."));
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

	#[test]
	fn parse_address_handles_non_ascii_and_edge_cases_without_panicking() {
		assert_eq!(parse_address("🔥🔥🔥").unwrap(), ("🔥🔥🔥".into(), 7777));
		assert_eq!(parse_address("éééé").unwrap(), ("éééé".into(), 7777));
		assert_eq!(parse_address("SAMP://éééé:7778/").unwrap(), ("éééé".into(), 7778));
		assert!(parse_address("samp://").is_err());
		assert!(parse_address(":7777").is_err());
		assert!(parse_address("host:0").is_err());
		assert!(parse_address("host:65536").is_err());
		assert!(parse_address("host\tname:7777").is_err());
	}

	#[test]
	fn switching_modern_to_classic_preserves_saved_server_passwords() {
		let mut cfg = Config {
			theme: Theme::Modern,
			save_server_passwords: false,
			servers: vec![SavedServer {
				host: "127.0.0.1".into(),
				port: 7777,
				name: "Private RP".into(),
				password: "secret".into(),
				rcon_password: String::new(),
			}],
			..Config::default()
		};
		cfg.set_theme(Theme::Classic);
		assert!(cfg.save_server_passwords);
		let reloaded = Config::parse(&cfg.serialize());
		assert_eq!(reloaded.theme, Theme::Classic);
		assert_eq!(reloaded.servers[0].password, "secret");

		// Explicitly opting out in Classic still strips passwords on save.
		cfg.save_server_passwords = false;
		let stripped = Config::parse(&cfg.serialize());
		assert_eq!(stripped.servers[0].password, "");
	}

	#[test]
	fn parse_fav_decodes_cp1252_and_rejects_malformed_inputs() {
		let mut raw = Vec::new();
		raw.extend_from_slice(b"SAMP");
		raw.extend_from_slice(&1u32.to_le_bytes());
		raw.extend_from_slice(&3u32.to_le_bytes());
		let push_bytes = |buf: &mut Vec<u8>, s: &[u8]| {
			buf.extend_from_slice(&(s.len() as u32).to_le_bytes());
			buf.extend_from_slice(s);
		};
		// Record 1: valid with CP1252 0x80..0x9F characters in name
		push_bytes(&mut raw, b"1.2.3.4");
		raw.extend_from_slice(&7777u32.to_le_bytes());
		push_bytes(&mut raw, b"RP \x96 Best \x80 \x99");
		push_bytes(&mut raw, b"");
		push_bytes(&mut raw, b"");
		// Record 2: port 0 -> skipped
		push_bytes(&mut raw, b"2.3.4.5");
		raw.extend_from_slice(&0u32.to_le_bytes());
		push_bytes(&mut raw, b"ZeroPort");
		push_bytes(&mut raw, b"");
		push_bytes(&mut raw, b"");
		// Record 3: port > 65535 -> skipped
		push_bytes(&mut raw, b"3.4.5.6");
		raw.extend_from_slice(&70000u32.to_le_bytes());
		push_bytes(&mut raw, b"HugePort");
		push_bytes(&mut raw, b"");
		push_bytes(&mut raw, b"");

		let parsed = parse_fav(&raw).unwrap();
		assert_eq!(parsed.len(), 1);
		assert_eq!(parsed[0].name, "RP \u{2013} Best \u{20AC} \u{2122}");

		// Truncation sweep across every prefix
		for cut in 0..raw.len() {
			assert!(parse_fav(&raw[..cut]).is_err(), "expected error for truncated len {cut}");
		}

		// Bad version 0
		let mut ver0 = raw.clone();
		ver0[4..8].copy_from_slice(&0u32.to_le_bytes());
		assert!(parse_fav(&ver0).unwrap_err().starts_with("Bad SA-MP favorites file version."));

		// Count > 65536
		let mut huge_count = Vec::from(&b"SAMP"[..]);
		huge_count.extend_from_slice(&1u32.to_le_bytes());
		huge_count.extend_from_slice(&65_537u32.to_le_bytes());
		assert_eq!(parse_fav(&huge_count).unwrap_err(), "Invalid SA-MP file.");

		// String length > 4096
		let mut huge_str = Vec::from(&b"SAMP"[..]);
		huge_str.extend_from_slice(&1u32.to_le_bytes());
		huge_str.extend_from_slice(&1u32.to_le_bytes());
		huge_str.extend_from_slice(&4097u32.to_le_bytes());
		assert_eq!(parse_fav(&huge_str).unwrap_err(), "Invalid SA-MP file.");
	}

	#[test]
	fn unescape_field_and_validate_nick_edge_cases() {
		assert_eq!(unescape_field("abc\\"), "abc\\");
		assert_eq!(unescape_field("a\\xb"), "a\\xb");
		assert_eq!(unescape_field("a\\tb\\nc\\rd\\\\e"), "a\tb\nc\rd\\e");
		assert!(validate_nick(&"a".repeat(24)).is_ok());
		assert!(validate_nick("bad\x01nick").is_err());
		assert!(validate_nick("bad\x7fnick").is_err());
	}
}
