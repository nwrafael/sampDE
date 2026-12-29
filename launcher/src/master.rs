//! Internet server list from the open.mp list API (what sa-mp.mp/servers shows).

#[derive(Clone, Debug, PartialEq)]
pub struct MasterServer {
	pub host: String,
	pub port: u16,
	pub hostname: String,
	pub players: u16,
	pub max_players: u16,
	pub gamemode: String,
	pub language: String,
	pub passworded: bool,
	pub partner: bool,
}

pub const HOST: &str = "api.open.mp";
pub const PATH: &str = "/servers";

pub fn fetch() -> Result<Vec<MasterServer>, String> {
	parse(&http_get(HOST, PATH)?)
}

/// Parses the list API reply: an array of `{ip: "host:port", hn, pc, pm, gm, la, pa, pr, ...}`.
pub fn parse(text: &str) -> Result<Vec<MasterServer>, String> {
	let Json::Array(items) = Parser { s: text.as_bytes(), i: 0 }.document()? else {
		return Err("server list is not an array".into());
	};
	let mut out = Vec::with_capacity(items.len());
	for item in items {
		let Json::Object(fields) = item else { continue };
		let get = |k: &str| fields.iter().find(|(name, _)| name == k).map(|(_, v)| v);
		let text = |k: &str| match get(k) {
			Some(Json::Str(s)) => s.clone(),
			_ => String::new(),
		};
		let num = |k: &str| match get(k) {
			Some(Json::Num(n)) => n.clamp(0.0, u16::MAX as f64) as u16,
			_ => 0,
		};
		let flag = |k: &str| matches!(get(k), Some(Json::Bool(true)));
		let ip = text("ip");
		let Some((host, port)) = ip.rsplit_once(':').and_then(|(h, p)| Some((h, p.parse::<u16>().ok()?))) else {
			continue;
		};
		if host.is_empty() || port == 0 {
			continue;
		}
		out.push(MasterServer {
			host: host.to_owned(),
			port,
			hostname: text("hn"),
			players: num("pc"),
			max_players: num("pm"),
			gamemode: text("gm"),
			language: text("la"),
			passworded: flag("pa"),
			partner: flag("pr"),
		});
	}
	Ok(out)
}

enum Json {
	Null,
	Bool(bool),
	Num(f64),
	Str(String),
	Array(Vec<Json>),
	Object(Vec<(String, Json)>),
}

struct Parser<'a> {
	s: &'a [u8],
	i: usize,
}

impl Parser<'_> {
	fn document(mut self) -> Result<Json, String> {
		let v = self.value(0)?;
		self.ws();
		if self.i != self.s.len() {
			return Err("trailing data in server list".into());
		}
		Ok(v)
	}

	fn ws(&mut self) {
		while self.i < self.s.len() && self.s[self.i].is_ascii_whitespace() {
			self.i += 1;
		}
	}

	fn eat(&mut self, c: u8) -> Result<(), String> {
		self.ws();
		if self.s.get(self.i) == Some(&c) {
			self.i += 1;
			Ok(())
		} else {
			Err(format!("expected '{}' at {}", c as char, self.i))
		}
	}

	fn value(&mut self, depth: usize) -> Result<Json, String> {
		if depth > 32 {
			return Err("server list nested too deep".into());
		}
		self.ws();
		match self.s.get(self.i) {
			Some(b'{') => {
				self.i += 1;
				let mut fields = Vec::new();
				self.ws();
				if self.s.get(self.i) == Some(&b'}') {
					self.i += 1;
					return Ok(Json::Object(fields));
				}
				loop {
					self.ws();
					let key = self.string()?;
					self.eat(b':')?;
					fields.push((key, self.value(depth + 1)?));
					self.ws();
					match self.s.get(self.i) {
						Some(b',') => self.i += 1,
						Some(b'}') => {
							self.i += 1;
							return Ok(Json::Object(fields));
						}
						_ => return Err(format!("bad object at {}", self.i)),
					}
				}
			}
			Some(b'[') => {
				self.i += 1;
				let mut items = Vec::new();
				self.ws();
				if self.s.get(self.i) == Some(&b']') {
					self.i += 1;
					return Ok(Json::Array(items));
				}
				loop {
					items.push(self.value(depth + 1)?);
					self.ws();
					match self.s.get(self.i) {
						Some(b',') => self.i += 1,
						Some(b']') => {
							self.i += 1;
							return Ok(Json::Array(items));
						}
						_ => return Err(format!("bad array at {}", self.i)),
					}
				}
			}
			Some(b'"') => Ok(Json::Str(self.string()?)),
			Some(b't') if self.s[self.i..].starts_with(b"true") => {
				self.i += 4;
				Ok(Json::Bool(true))
			}
			Some(b'f') if self.s[self.i..].starts_with(b"false") => {
				self.i += 5;
				Ok(Json::Bool(false))
			}
			Some(b'n') if self.s[self.i..].starts_with(b"null") => {
				self.i += 4;
				Ok(Json::Null)
			}
			Some(c) if *c == b'-' || c.is_ascii_digit() => {
				let start = self.i;
				while self.i < self.s.len() && matches!(self.s[self.i], b'-' | b'+' | b'.' | b'e' | b'E' | b'0'..=b'9') {
					self.i += 1;
				}
				let raw = std::str::from_utf8(&self.s[start..self.i]).map_err(|e| e.to_string())?;
				raw.parse().map(Json::Num).map_err(|_| format!("bad number at {start}"))
			}
			_ => Err(format!("unexpected data at {}", self.i)),
		}
	}

	fn hex4(&mut self) -> Result<u32, String> {
		let raw = self.s.get(self.i..self.i + 4).ok_or("short \\u escape")?;
		self.i += 4;
		u32::from_str_radix(std::str::from_utf8(raw).map_err(|e| e.to_string())?, 16).map_err(|e| e.to_string())
	}

	fn string(&mut self) -> Result<String, String> {
		self.eat(b'"')?;
		let mut out = Vec::new();
		loop {
			let c = *self.s.get(self.i).ok_or("unterminated string")?;
			self.i += 1;
			match c {
				b'"' => return String::from_utf8(out).map_err(|e| e.to_string()),
				b'\\' => {
					let e = *self.s.get(self.i).ok_or("unterminated escape")?;
					self.i += 1;
					let ch = match e {
						b'"' => '"',
						b'\\' => '\\',
						b'/' => '/',
						b'b' => '\u{8}',
						b'f' => '\u{c}',
						b'n' => '\n',
						b'r' => '\r',
						b't' => '\t',
						b'u' => {
							let hi = self.hex4()?;
							let code = if (0xD800..0xDC00).contains(&hi) && self.s[self.i..].starts_with(b"\\u") {
								let saved = self.i;
								self.i += 2;
								let lo = self.hex4()?;
								if (0xDC00..0xE000).contains(&lo) {
									0x10000 + ((hi - 0xD800) << 10) + (lo - 0xDC00)
								} else {
									self.i = saved;
									0xFFFD
								}
							} else {
								hi
							};
							char::from_u32(code).unwrap_or('\u{FFFD}')
						}
						_ => return Err(format!("bad escape at {}", self.i)),
					};
					let mut buf = [0u8; 4];
					out.extend_from_slice(ch.encode_utf8(&mut buf).as_bytes());
				}
				_ => out.push(c),
			}
		}
	}
}

#[cfg(windows)]
fn http_get(host: &str, path: &str) -> Result<String, String> {
	use windows_sys::Win32::Networking::WinHttp::*;
	let wide = |s: &str| s.encode_utf16().chain(std::iter::once(0)).collect::<Vec<u16>>();
	struct Handle(*mut core::ffi::c_void);
	impl Drop for Handle {
		fn drop(&mut self) {
			if !self.0.is_null() {
				unsafe { WinHttpCloseHandle(self.0) };
			}
		}
	}
	let (agent, host_w, verb, path_w) = (wide("sampDE"), wide(host), wide("GET"), wide(path));
	unsafe {
		let session = Handle(WinHttpOpen(agent.as_ptr(), WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY, std::ptr::null(), std::ptr::null(), 0));
		if session.0.is_null() {
			return Err("could not start WinHTTP".into());
		}
		WinHttpSetTimeouts(session.0, 5000, 5000, 5000, 15000);
		let connect = Handle(WinHttpConnect(session.0, host_w.as_ptr(), 443, 0));
		if connect.0.is_null() {
			return Err(format!("could not reach {host}"));
		}
		let request = Handle(WinHttpOpenRequest(
			connect.0,
			verb.as_ptr(),
			path_w.as_ptr(),
			std::ptr::null(),
			std::ptr::null(),
			std::ptr::null(),
			WINHTTP_FLAG_SECURE,
		));
		if request.0.is_null()
			|| WinHttpSendRequest(request.0, std::ptr::null(), 0, std::ptr::null(), 0, 0, 0) == 0
			|| WinHttpReceiveResponse(request.0, std::ptr::null_mut()) == 0
		{
			return Err(format!("could not download the server list from {host}"));
		}
		let mut body = Vec::new();
		loop {
			let mut avail = 0u32;
			if WinHttpQueryDataAvailable(request.0, &mut avail) == 0 {
				return Err("server list download was cut off".into());
			}
			if avail == 0 {
				break;
			}
			let start = body.len();
			if start.saturating_add(avail as usize) > 32 << 20 {
				return Err("server list is too large".into());
			}
			body.resize(start + avail as usize, 0);
			let mut read = 0u32;
			if WinHttpReadData(request.0, body[start..].as_mut_ptr().cast(), avail, &mut read) == 0 {
				return Err("server list download was cut off".into());
			}
			body.truncate(start + read as usize);
		}
		String::from_utf8(body).map_err(|_| "server list is not UTF-8".into())
	}
}

#[cfg(not(windows))]
fn http_get(_host: &str, _path: &str) -> Result<String, String> {
	Err("the internet list needs Windows".into())
}

#[cfg(test)]
mod tests {
	use super::*;

	#[test]
	fn parses_list_api_entries() {
		let list = parse(
			r#"[{"ip":"89.58.48.146:7777","hn":"[DE] Westphalia <RP>","pc":12,"pm":100,"gm":"German Roleplay","la":"Deutsch","pa":false,"vn":"omp 1.5.8.3079","omp":true,"pr":true},
			{"ip":"bad"},{"ip":"play.example.com:7778","hn":"Café 🚗","pc":0,"pm":50,"gm":"","la":"EN","pa":true,"pr":false}]"#,
		)
		.unwrap();
		assert_eq!(list.len(), 2);
		assert_eq!(
			list[0],
			MasterServer {
				host: "89.58.48.146".into(),
				port: 7777,
				hostname: "[DE] Westphalia <RP>".into(),
				players: 12,
				max_players: 100,
				gamemode: "German Roleplay".into(),
				language: "Deutsch".into(),
				passworded: false,
				partner: true,
			}
		);
		assert_eq!(list[1].hostname, "Café 🚗");
		assert!(list[1].passworded);
	}

	#[test]
	fn rejects_malformed_lists() {
		assert!(parse("{}").is_err());
		assert!(parse("[{\"ip\":\"1.2.3.4:7777\"").is_err());
		assert!(parse("[1] x").is_err());
		assert!(parse("[{\"ip\":\"1.2.3.4:7777\",\"hn\":\"\\x\"}]").is_err());
		assert!(parse("[{\"ip\":\"1.2.3.4:7777\",\"hn\":\"\\u12\"}]").is_err());
		assert!(parse("[{\"ip\":\"1.2.3.4:7777\",\"hn\":\"\\uZZZZ\"}]").is_err());
	}

	#[test]
	fn handles_unicode_surrogates_and_lone_surrogates() {
		let json = r#"[
			{"ip":"1.2.3.4:7777","hn":"\uD83D\uDD25 Fire"},
			{"ip":"1.2.3.5:7777","hn":"\uD800\u0041"},
			{"ip":"1.2.3.6:7777","hn":"\uDC00X"},
			{"ip":"1.2.3.7:7777","hn":"\uD800\uD83D\uDD25"}
		]"#;
		let list = parse(json).unwrap();
		assert_eq!(list.len(), 4);
		assert_eq!(list[0].hostname, "🔥 Fire");
		assert_eq!(list[1].hostname, "\u{FFFD}A");
		assert_eq!(list[2].hostname, "\u{FFFD}X");
		assert_eq!(list[3].hostname, "\u{FFFD}🔥");
	}

	#[test]
	fn enforces_nesting_depth_and_clamps_numbers_and_skips_invalid_ips() {
		// Depth 33 rejected (depth > 32)
		let deep = format!("{}{}", "[".repeat(34), "]".repeat(34));
		assert!(parse(&deep).is_err());

		// Negative/huge numbers clamped to 0..=u16::MAX, invalid IPs skipped
		let json = r#"[
			{"ip":":7777","hn":"empty host"},
			{"ip":"host:0","hn":"zero port"},
			{"ip":"no-port","hn":"missing port"},
			{"ip":"1.2.3.4:7777","hn":"ok","pc":-5,"pm":999999}
		]"#;
		let list = parse(json).unwrap();
		assert_eq!(list.len(), 1);
		assert_eq!(list[0].players, 0);
		assert_eq!(list[0].max_players, u16::MAX);
	}
}
