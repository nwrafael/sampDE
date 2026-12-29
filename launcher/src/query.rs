use std::net::{Ipv4Addr, SocketAddr, SocketAddrV4, ToSocketAddrs, UdpSocket};
use std::sync::{Arc, Mutex};
use std::time::{Duration, Instant, SystemTime, UNIX_EPOCH};

const HEADER_LEN: usize = 11;

#[derive(Clone, Debug, PartialEq, Eq)]
pub struct ServerInfo {
	pub passworded: bool,
	pub players: u16,
	pub max_players: u16,
	pub hostname: String,
	pub gamemode: String,
	pub language: String,
}

#[derive(Clone, Debug, PartialEq, Eq)]
pub struct PlayerInfo {
	pub name: String,
	pub score: i32,
}

#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Rule {
	pub name: String,
	pub value: String,
}

#[derive(Clone, Debug, PartialEq, Eq)]
pub enum Reply {
	Info(ServerInfo),
	Rules(Vec<Rule>),
	Clients(Vec<PlayerInfo>),
	Ping([u8; 4]),
}

#[derive(Clone, Debug)]
pub struct QuerySnapshot {
	pub info: ServerInfo,
	pub ping_ms: u32,
	pub players: Option<Vec<PlayerInfo>>,
	pub rules: Vec<Rule>,
}

pub fn build_header(ip: Ipv4Addr, port: u16, opcode: u8) -> [u8; HEADER_LEN] {
	let o = ip.octets();
	let p = port.to_le_bytes();
	[b'S', b'A', b'M', b'P', o[0], o[1], o[2], o[3], p[0], p[1], opcode]
}

pub fn build_ping_packet(ip: Ipv4Addr, port: u16, nonce: [u8; 4]) -> [u8; HEADER_LEN + 4] {
	let h = build_header(ip, port, b'p');
	[h[0], h[1], h[2], h[3], h[4], h[5], h[6], h[7], h[8], h[9], h[10], nonce[0], nonce[1], nonce[2], nonce[3]]
}

pub fn parse_reply(buf: &[u8], ip: Ipv4Addr, port: u16) -> Result<Reply, &'static str> {
	if buf.len() < HEADER_LEN {
		return Err("packet too short");
	}
	let expected = build_header(ip, port, buf[10]);
	if buf[..10] != expected[..10] {
		return Err("header mismatch");
	}
	let body = &buf[HEADER_LEN..];
	match buf[10] {
		b'i' => parse_info(body).map(Reply::Info),
		b'r' => parse_rules(body).map(Reply::Rules),
		b'c' => parse_clients(body).map(Reply::Clients),
		b'p' => parse_ping(body).map(Reply::Ping),
		_ => Err("unknown query opcode"),
	}
}

fn parse_info(body: &[u8]) -> Result<ServerInfo, &'static str> {
	if body.len() < 5 {
		return Err("truncated info header");
	}
	let passworded = body[0] != 0;
	let players = u16::from_le_bytes([body[1], body[2]]);
	let max_players = u16::from_le_bytes([body[3], body[4]]);
	let mut pos = 5;
	let hostname = read_u32_str(body, &mut pos)?;
	let gamemode = read_u32_str(body, &mut pos)?;
	let language = read_u32_str(body, &mut pos)?;
	Ok(ServerInfo { passworded, players, max_players, hostname, gamemode, language })
}

fn parse_rules(body: &[u8]) -> Result<Vec<Rule>, &'static str> {
	let mut pos = 0;
	let count = read_u16(body, &mut pos)? as usize;
	let mut rules = Vec::with_capacity(count.min(64));
	for _ in 0..count {
		let name = read_u8_str(body, &mut pos)?;
		let value = read_u8_str(body, &mut pos)?;
		rules.push(Rule { name, value });
	}
	Ok(rules)
}

fn parse_clients(body: &[u8]) -> Result<Vec<PlayerInfo>, &'static str> {
	let mut pos = 0;
	let count = read_u16(body, &mut pos)? as usize;
	let mut players = Vec::with_capacity(count.min(100));
	for _ in 0..count {
		let name = read_u8_str(body, &mut pos)?;
		let end = pos.checked_add(4).ok_or("overflow")?;
		let raw = body.get(pos..end).ok_or("truncated client score")?;
		let score = i32::from_le_bytes([raw[0], raw[1], raw[2], raw[3]]);
		pos = end;
		players.push(PlayerInfo { name, score });
	}
	Ok(players)
}

fn parse_ping(body: &[u8]) -> Result<[u8; 4], &'static str> {
	if body.len() != 4 {
		return Err("invalid ping payload");
	}
	Ok([body[0], body[1], body[2], body[3]])
}

fn read_u16(buf: &[u8], pos: &mut usize) -> Result<u16, &'static str> {
	let end = pos.checked_add(2).ok_or("overflow")?;
	let raw = buf.get(*pos..end).ok_or("truncated u16")?;
	*pos = end;
	Ok(u16::from_le_bytes([raw[0], raw[1]]))
}

fn read_u8_str(buf: &[u8], pos: &mut usize) -> Result<String, &'static str> {
	let len = *buf.get(*pos).ok_or("truncated u8 length")? as usize;
	let start = *pos + 1;
	let end = start.checked_add(len).ok_or("overflow")?;
	let slice = buf.get(start..end).ok_or("truncated u8 string")?;
	*pos = end;
	Ok(decode_bytes(slice))
}

fn read_u32_str(buf: &[u8], pos: &mut usize) -> Result<String, &'static str> {
	let len_end = pos.checked_add(4).ok_or("overflow")?;
	let raw = buf.get(*pos..len_end).ok_or("truncated u32 length")?;
	let len = u32::from_le_bytes([raw[0], raw[1], raw[2], raw[3]]) as usize;
	let end = len_end.checked_add(len).ok_or("overflow")?;
	let slice = buf.get(len_end..end).ok_or("truncated u32 string")?;
	*pos = end;
	Ok(decode_bytes(slice))
}

const CP1252_80_9F: [char; 32] = [
	'\u{20AC}', '\u{FFFD}', '\u{201A}', '\u{0192}', '\u{201E}', '\u{2026}', '\u{2020}', '\u{2021}',
	'\u{02C6}', '\u{2030}', '\u{0160}', '\u{2039}', '\u{0152}', '\u{FFFD}', '\u{017D}', '\u{FFFD}',
	'\u{FFFD}', '\u{2018}', '\u{2019}', '\u{201C}', '\u{201D}', '\u{2022}', '\u{2013}', '\u{2014}',
	'\u{02DC}', '\u{2122}', '\u{0161}', '\u{203A}', '\u{0153}', '\u{FFFD}', '\u{017E}', '\u{0178}',
];

/// SA-MP servers commonly emit Windows-1252 or UTF-8 strings; decode cleanly without losing characters.
pub fn decode_bytes(bytes: &[u8]) -> String {
	let trimmed = bytes.split(|&b| b == 0).next().unwrap_or(bytes);
	if let Ok(s) = std::str::from_utf8(trimmed) {
		return s.to_owned();
	}
	trimmed
		.iter()
		.map(|&b| match b {
			0x80..=0x9F => CP1252_80_9F[(b - 0x80) as usize],
			_ => b as char,
		})
		.collect()
}

fn make_nonce(port: u16) -> [u8; 4] {
	let nanos = SystemTime::now().duration_since(UNIX_EPOCH).unwrap_or_default().subsec_nanos();
	(nanos ^ ((port as u32) << 16) ^ 0x5A4D_5037).to_le_bytes()
}

pub fn query_server(host: &str, port: u16, include_details: bool, timeout: Duration) -> Result<QuerySnapshot, String> {
	let target = (host, port)
		.to_socket_addrs()
		.map_err(|e| format!("resolve {host}:{port}: {e}"))?
		.find_map(|a| match a {
			SocketAddr::V4(v4) => Some(v4),
			SocketAddr::V6(_) => None,
		})
		.ok_or_else(|| format!("no IPv4 address for {host}"))?;

	let sock = UdpSocket::bind(SocketAddrV4::new(Ipv4Addr::UNSPECIFIED, 0)).map_err(|e| e.to_string())?;
	sock.connect(target).map_err(|e| e.to_string())?;

	let ip = *target.ip();
	let nonce = make_nonce(port);
	let ping_pkt = build_ping_packet(ip, port, nonce);
	let info_pkt = build_header(ip, port, b'i');
	let rules_pkt = build_header(ip, port, b'r');
	let clients_pkt = build_header(ip, port, b'c');

	let send_pkt = |pkt: &[u8]| -> Result<(), String> {
		match sock.send(pkt) {
			Ok(_) => Ok(()),
			Err(e) if matches!(e.kind(), std::io::ErrorKind::ConnectionRefused | std::io::ErrorKind::ConnectionReset) => {
				Err(e.to_string())
			}
			Err(_) => Ok(()),
		}
	};

	let ping_sent = Instant::now();
	let info_sent = ping_sent;
	let mut retry_ping: Option<([u8; 4], Instant)> = None;
	send_pkt(&ping_pkt)?;
	send_pkt(&info_pkt)?;
	if include_details {
		send_pkt(&rules_pkt)?;
		send_pkt(&clients_pkt)?;
	}

	let deadline = info_sent + timeout;
	let retry_at = info_sent + (timeout / 2).max(Duration::from_millis(150));
	let mut retried = false;

	let mut info: Option<ServerInfo> = None;
	let mut info_rtt_ms: Option<u32> = None;
	let mut ping_ms: Option<u32> = None;
	let mut rules: Option<Vec<Rule>> = None;
	let mut players: Option<Vec<PlayerInfo>> = None;
	let mut buf = [0u8; 8192];

	loop {
		let got_details = !include_details
			|| (rules.is_some() && (players.is_some() || info.as_ref().is_some_and(|i| i.players > 100)));
		if info.is_some() && ping_ms.is_some() && got_details {
			break;
		}

		let now = Instant::now();
		if now >= deadline {
			break;
		}
		if !retried && now >= retry_at {
			retried = true;
			if ping_ms.is_none() {
				let nonce2 = [nonce[0] ^ 0xa5, nonce[1], nonce[2], nonce[3] ^ 0x5a];
				retry_ping = Some((nonce2, Instant::now()));
				let _ = sock.send(&build_ping_packet(ip, port, nonce2));
			}
			if info.is_none() {
				let _ = sock.send(&info_pkt);
			}
			if include_details {
				if rules.is_none() {
					let _ = sock.send(&rules_pkt);
				}
				if players.is_none() && !info.as_ref().is_some_and(|i| i.players > 100) {
					let _ = sock.send(&clients_pkt);
				}
			}
		}

		let wait = deadline
			.saturating_duration_since(now)
			.min(Duration::from_millis(200))
			.max(Duration::from_millis(1));
		let _ = sock.set_read_timeout(Some(wait));
		let n = match sock.recv(&mut buf) {
			Ok(n) => n,
			Err(e)
				if matches!(
					e.kind(),
					std::io::ErrorKind::WouldBlock | std::io::ErrorKind::TimedOut | std::io::ErrorKind::Interrupted
				) =>
			{
				continue;
			}
			// Non-timeout error (e.g. WSAECONNRESET / ECONNREFUSED on closed port): stop instead of busy-spinning.
			Err(_) => break,
		};
		let Ok(reply) = parse_reply(&buf[..n], ip, port) else { continue };
		match reply {
			Reply::Info(parsed) => {
				if info_rtt_ms.is_none() {
					info_rtt_ms = Some(info_sent.elapsed().as_millis().min(9999) as u32);
				}
				info = Some(parsed);
			}
			Reply::Ping(echo) if echo == nonce => {
				ping_ms = Some(ping_sent.elapsed().as_millis().min(9999) as u32);
			}
			Reply::Ping(echo) if retry_ping.is_some_and(|(n2, _)| echo == n2) => {
				if let Some((_, sent2)) = retry_ping {
					ping_ms = Some(sent2.elapsed().as_millis().min(9999) as u32);
				}
			}
			Reply::Ping(_) => {}
			Reply::Rules(r) => rules = Some(r),
			Reply::Clients(c) => players = Some(c),
		}
	}

	let info = info.ok_or_else(|| "no response".to_owned())?;
	Ok(QuerySnapshot {
		info,
		ping_ms: ping_ms.or(info_rtt_ms).unwrap_or(0),
		players,
		rules: rules.unwrap_or_default(),
	})
}

#[derive(Clone)]
pub struct QueryJob {
	pub id: u64,
	pub host: String,
	pub port: u16,
	pub include_details: bool,
}

pub fn spawn_queries<F>(jobs: Vec<QueryJob>, timeout: Duration, on_done: F)
where
	F: Fn(u64, Result<QuerySnapshot, String>) + Send + Sync + 'static,
{
	if jobs.is_empty() {
		return;
	}
	let workers = jobs.len().min(8);
	let queue = Arc::new(Mutex::new(jobs.into_iter()));
	let cb = Arc::new(on_done);
	for _ in 0..workers {
		let queue = Arc::clone(&queue);
		let cb = Arc::clone(&cb);
		std::thread::spawn(move || {
			loop {
				let Some(job) = queue.lock().ok().and_then(|mut q| q.next()) else { break };
				let res = query_server(&job.host, job.port, job.include_details, timeout);
				cb(job.id, res);
			}
		});
	}
}

#[cfg(test)]
mod tests {
	use super::*;

	fn unhex(s: &str) -> Vec<u8> {
		(0..s.len()).step_by(2).map(|i| u8::from_str_radix(&s[i..i + 2], 16).unwrap()).collect()
	}

	#[test]
	fn parses_captured_openmp_info_reply() {
		let raw = unhex(
			"53414d507f000001611e6900000032000e0000006f70656e2e6d70207365727665720b00000073616d704445207465737402000000454e",
		);
		let reply = parse_reply(&raw, Ipv4Addr::LOCALHOST, 7777).unwrap();
		assert_eq!(
			reply,
			Reply::Info(ServerInfo {
				passworded: false,
				players: 0,
				max_players: 50,
				hostname: "open.mp server".into(),
				gamemode: "sampDE test".into(),
				language: "EN".into(),
			})
		);
	}

	#[test]
	fn parses_captured_openmp_rules_reply() {
		let raw = unhex(
			"53414d507f000001611e7208000f616c6c6f7765645f636c69656e74730d302e332e372c20302e332e444c07617274776f726b03596573076c6167636f6d70024f6e076d61706e616d650b53616e20416e64726561730776657273696f6e0e6f6d7020312e362e372e3332313807776561746865720231300677656275726c076f70656e2e6d7009776f726c6474696d650531323a3030",
		);
		let Reply::Rules(rules) = parse_reply(&raw, Ipv4Addr::LOCALHOST, 7777).unwrap() else {
			panic!("expected rules");
		};
		assert_eq!(rules.len(), 8);
		assert_eq!(rules[0], Rule { name: "allowed_clients".into(), value: "0.3.7, 0.3.DL".into() });
		assert_eq!(rules[3], Rule { name: "mapname".into(), value: "San Andreas".into() });
		assert_eq!(rules[4], Rule { name: "version".into(), value: "omp 1.6.7.3218".into() });
		assert_eq!(rules[7], Rule { name: "worldtime".into(), value: "12:00".into() });
	}

	#[test]
	fn parses_captured_openmp_empty_clients_and_ping() {
		let clients = unhex("53414d507f000001611e630000");
		assert_eq!(parse_reply(&clients, Ipv4Addr::LOCALHOST, 7777).unwrap(), Reply::Clients(vec![]));

		let ping = unhex("53414d507f000001611e7012345678");
		assert_eq!(parse_reply(&ping, Ipv4Addr::LOCALHOST, 7777).unwrap(), Reply::Ping([0x12, 0x34, 0x56, 0x78]));
	}

	#[test]
	fn parses_clients_with_scores_and_cp1252_names() {
		let ip = Ipv4Addr::new(192, 168, 1, 10);
		let mut pkt = build_header(ip, 7778, b'c').to_vec();
		pkt.extend_from_slice(&2u16.to_le_bytes());
		pkt.push(2);
		pkt.extend_from_slice(b"CJ");
		pkt.extend_from_slice(&1450i32.to_le_bytes());
		pkt.push(6);
		pkt.extend_from_slice(&[b'R', b'a', b'f', b'a', 0x96, b'X']); // 0x96 = en-dash in CP1252
		pkt.extend_from_slice(&(-3i32).to_le_bytes());

		let Reply::Clients(list) = parse_reply(&pkt, ip, 7778).unwrap() else { panic!("expected clients") };
		assert_eq!(
			list,
			vec![
				PlayerInfo { name: "CJ".into(), score: 1450 },
				PlayerInfo { name: "Rafa\u{2013}X".into(), score: -3 },
			]
		);
	}

	#[test]
	fn rejects_malformed_and_mismatched_packets() {
		let ip = Ipv4Addr::LOCALHOST;
		assert!(parse_reply(b"SAMP", ip, 7777).is_err());

		let wrong_port = build_header(ip, 7778, b'i');
		assert_eq!(parse_reply(&wrong_port, ip, 7777), Err("header mismatch"));

		let mut bad_opcode = build_header(ip, 7777, b'z').to_vec();
		bad_opcode.push(0);
		assert_eq!(parse_reply(&bad_opcode, ip, 7777), Err("unknown query opcode"));

		let mut huge_len = build_header(ip, 7777, b'i').to_vec();
		huge_len.extend_from_slice(&[1, 5, 0, 50, 0]);
		huge_len.extend_from_slice(&u32::MAX.to_le_bytes());
		assert!(parse_reply(&huge_len, ip, 7777).is_err());

		let short_ping = build_header(ip, 7777, b'p');
		assert_eq!(parse_reply(&short_ping, ip, 7777), Err("invalid ping payload"));
	}

	#[test]
	fn queries_mock_udp_server_end_to_end() {
		let server = UdpSocket::bind("127.0.0.1:0").unwrap();
		let port = server.local_addr().unwrap().port();
		let handle = std::thread::spawn(move || {
			let mut buf = [0u8; 512];
			for _ in 0..4 {
				let (n, src) = server.recv_from(&mut buf).unwrap();
				assert!(n >= HEADER_LEN);
				let mut out = buf[..10].to_vec();
				match buf[10] {
					b'p' => {
						out.extend_from_slice(&buf[10..n]);
						server.send_to(&out, src).unwrap();
					}
					b'i' => {
						out.push(b'i');
						out.push(1); // passworded
						out.extend_from_slice(&2u16.to_le_bytes());
						out.extend_from_slice(&100u16.to_le_bytes());
						for s in ["Los Santos RP", "Roleplay", "PT-BR"] {
							out.extend_from_slice(&(s.len() as u32).to_le_bytes());
							out.extend_from_slice(s.as_bytes());
						}
						server.send_to(&out, src).unwrap();
					}
					b'r' => {
						out.push(b'r');
						out.extend_from_slice(&1u16.to_le_bytes());
						out.push(7);
						out.extend_from_slice(b"lagcomp");
						out.push(2);
						out.extend_from_slice(b"On");
						server.send_to(&out, src).unwrap();
					}
					b'c' => {
						out.push(b'c');
						out.extend_from_slice(&1u16.to_le_bytes());
						out.push(5);
						out.extend_from_slice(b"Sweet");
						out.extend_from_slice(&42i32.to_le_bytes());
						server.send_to(&out, src).unwrap();
					}
					_ => panic!("unexpected opcode"),
				}
			}
		});

		let snap = query_server("127.0.0.1", port, true, Duration::from_millis(800)).unwrap();
		handle.join().unwrap();
		assert!(snap.info.passworded);
		assert_eq!(snap.info.players, 2);
		assert_eq!(snap.info.max_players, 100);
		assert_eq!(snap.info.hostname, "Los Santos RP");
		assert_eq!(snap.info.gamemode, "Roleplay");
		assert_eq!(snap.info.language, "PT-BR");
		assert_eq!(snap.players, Some(vec![PlayerInfo { name: "Sweet".into(), score: 42 }]));
		assert_eq!(snap.rules, vec![Rule { name: "lagcomp".into(), value: "On".into() }]);
	}

	#[test]
	fn handles_over_100_players_without_waiting_for_client_list() {
		let server = UdpSocket::bind("127.0.0.1:0").unwrap();
		let port = server.local_addr().unwrap().port();
		let handle = std::thread::spawn(move || {
			let mut buf = [0u8; 512];
			for _ in 0..4 {
				let (n, src) = server.recv_from(&mut buf).unwrap();
				let mut out = buf[..10].to_vec();
				match buf[10] {
					b'p' => {
						out.extend_from_slice(&buf[10..n]);
						server.send_to(&out, src).unwrap();
					}
					b'i' => {
						out.push(b'i');
						out.push(0);
						out.extend_from_slice(&145u16.to_le_bytes());
						out.extend_from_slice(&500u16.to_le_bytes());
						for s in ["Big Server", "Freeroam", "English"] {
							out.extend_from_slice(&(s.len() as u32).to_le_bytes());
							out.extend_from_slice(s.as_bytes());
						}
						server.send_to(&out, src).unwrap();
					}
					b'r' => {
						out.push(b'r');
						out.extend_from_slice(&0u16.to_le_bytes());
						server.send_to(&out, src).unwrap();
					}
					b'c' => {} // SA-MP/open.mp intentionally drops 'c' when players > 100
					_ => {}
				}
			}
		});

		let start = Instant::now();
		let snap = query_server("127.0.0.1", port, true, Duration::from_millis(900)).unwrap();
		handle.join().unwrap();
		assert!(start.elapsed() < Duration::from_millis(400));
		assert_eq!(snap.info.players, 145);
		assert_eq!(snap.players, None);
	}

	#[test]
	fn recovers_dropped_ping_and_rules_on_retry() {
		let server = UdpSocket::bind("127.0.0.1:0").unwrap();
		let port = server.local_addr().unwrap().port();
		let handle = std::thread::spawn(move || {
			let mut buf = [0u8; 512];
			let mut saw_ping = false;
			let mut saw_rules = false;
			for _ in 0..6 {
				let (n, src) = server.recv_from(&mut buf).unwrap();
				let mut out = buf[..10].to_vec();
				match buf[10] {
					b'p' if !saw_ping => saw_ping = true, // drop first ping
					b'p' => {
						out.extend_from_slice(&buf[10..n]);
						server.send_to(&out, src).unwrap();
					}
					b'i' => {
						out.push(b'i');
						out.extend_from_slice(&[0, 1, 0, 32, 0]);
						for s in ["Retry Server", "TDM", "EN"] {
							out.extend_from_slice(&(s.len() as u32).to_le_bytes());
							out.extend_from_slice(s.as_bytes());
						}
						server.send_to(&out, src).unwrap();
					}
					b'r' if !saw_rules => saw_rules = true, // drop first rules
					b'r' => {
						out.push(b'r');
						out.extend_from_slice(&1u16.to_le_bytes());
						out.extend_from_slice(&[7, b'w', b'e', b'a', b't', b'h', b'e', b'r', 2, b'1', b'0']);
						server.send_to(&out, src).unwrap();
					}
					b'c' => {
						out.push(b'c');
						out.extend_from_slice(&0u16.to_le_bytes());
						server.send_to(&out, src).unwrap();
					}
					_ => {}
				}
			}
		});

		let snap = query_server("127.0.0.1", port, true, Duration::from_millis(500)).unwrap();
		handle.join().unwrap();
		assert_eq!(snap.info.hostname, "Retry Server");
		assert_eq!(snap.rules, vec![Rule { name: "weather".into(), value: "10".into() }]);
		assert!(snap.ping_ms < 200);
	}

	#[test]
	fn exits_immediately_on_closed_port_without_spinning() {
		let sock = UdpSocket::bind("127.0.0.1:0").unwrap();
		let port = sock.local_addr().unwrap().port();
		drop(sock);
		let start = Instant::now();
		let res = query_server("127.0.0.1", port, true, Duration::from_millis(900));
		assert!(res.is_err());
		assert!(start.elapsed() < Duration::from_millis(400), "query spun for {:?}", start.elapsed());
	}

	#[test]
	fn parse_reply_rejects_truncations_overflow_and_unknown_opcodes() {
		let ip = Ipv4Addr::new(127, 0, 0, 1);
		let port = 7777;

		// Build valid 'i', 'r', 'c', 'p' packets and sweep every truncated prefix 0..N-1.
		let mut info = build_header(ip, port, b'i').to_vec();
		info.extend_from_slice(&[1, 10, 0, 50, 0]);
		for s in ["Host\0Hidden", "RP", "EN"] {
			info.extend_from_slice(&(s.len() as u32).to_le_bytes());
			info.extend_from_slice(s.as_bytes());
		}
		// Embedded NUL in hostname is truncated cleanly at NUL
		let Reply::Info(parsed_info) = parse_reply(&info, ip, port).unwrap() else { panic!("expected info") };
		assert_eq!(parsed_info.hostname, "Host");
		for cut in 0..info.len() {
			assert!(parse_reply(&info[..cut], ip, port).is_err(), "info cut {cut}");
		}

		let mut rules = build_header(ip, port, b'r').to_vec();
		rules.extend_from_slice(&1u16.to_le_bytes());
		rules.extend_from_slice(&[3, b'm', b'a', b'p', 2, b'S', b'A']);
		assert!(parse_reply(&rules, ip, port).is_ok());
		for cut in 0..rules.len() {
			assert!(parse_reply(&rules[..cut], ip, port).is_err(), "rules cut {cut}");
		}

		let mut clients = build_header(ip, port, b'c').to_vec();
		clients.extend_from_slice(&1u16.to_le_bytes());
		clients.extend_from_slice(&[2, b'C', b'J']);
		clients.extend_from_slice(&42i32.to_le_bytes());
		assert!(parse_reply(&clients, ip, port).is_ok());
		for cut in 0..clients.len() {
			assert!(parse_reply(&clients[..cut], ip, port).is_err(), "clients cut {cut}");
		}

		let ping = build_ping_packet(ip, port, [1, 2, 3, 4]);
		assert_eq!(parse_reply(&ping, ip, port).unwrap(), Reply::Ping([1, 2, 3, 4]));
		for cut in 0..ping.len() {
			assert!(parse_reply(&ping[..cut], ip, port).is_err(), "ping cut {cut}");
		}
		let mut long_ping = ping.to_vec();
		long_ping.push(5);
		assert!(parse_reply(&long_ping, ip, port).is_err());

		// u32::MAX string length overflow check
		let mut overflow_info = build_header(ip, port, b'i').to_vec();
		overflow_info.extend_from_slice(&[0, 0, 0, 0, 0]);
		overflow_info.extend_from_slice(&u32::MAX.to_le_bytes());
		assert!(parse_reply(&overflow_info, ip, port).is_err());

		// Unknown opcodes ('d', 'x')
		for op in [b'd', b'x'] {
			let mut pkt = build_header(ip, port, op).to_vec();
			pkt.extend_from_slice(&[0, 0]);
			assert_eq!(parse_reply(&pkt, ip, port).unwrap_err(), "unknown query opcode");
		}
	}
}
