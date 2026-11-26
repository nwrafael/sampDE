use std::fs::{self, File};
use std::io::{self, BufWriter, Read, Write};
use std::path::{Component, Path, PathBuf};

use flate2::read::DeflateDecoder;

pub const PAYLOAD_MAGIC: &[u8; 8] = b"SAMPDEPK";
pub const PAYLOAD_VERSION: u32 = 1;
pub const EMBEDDED_PAYLOAD: &[u8] = include_bytes!(concat!(env!("OUT_DIR"), "/payload.bin"));

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct PayloadHeader {
	pub total_bytes: u64,
	pub file_count: u32,
}

pub fn parse_header(blob: &[u8]) -> Result<(PayloadHeader, &[u8]), String> {
	if blob.len() < 24 {
		return Err("Installer payload is truncated".into());
	}
	if &blob[..8] != PAYLOAD_MAGIC {
		return Err("Invalid installer payload header".into());
	}
	let version = u32::from_le_bytes(blob[8..12].try_into().unwrap());
	if version != PAYLOAD_VERSION {
		return Err(format!("Unsupported payload version {version}"));
	}
	let total_bytes = u64::from_le_bytes(blob[12..20].try_into().unwrap());
	let file_count = u32::from_le_bytes(blob[20..24].try_into().unwrap());
	Ok((PayloadHeader { total_bytes, file_count }, &blob[24..]))
}

pub fn embedded_header() -> Result<PayloadHeader, String> {
	parse_header(EMBEDDED_PAYLOAD).map(|(h, _)| h)
}

pub fn validate_rel_path(rel: &str) -> Result<&Path, String> {
	if rel.is_empty() || rel.contains('\\') || rel.starts_with('/') {
		return Err(format!("Invalid payload path: {rel}"));
	}
	let p = Path::new(rel);
	for comp in p.components() {
		match comp {
			Component::Normal(_) => {}
			_ => return Err(format!("Unsafe payload path: {rel}")),
		}
	}
	Ok(p)
}

pub fn destination_for(rel: &str, install_dir: &Path, game_dir: &Path) -> Result<PathBuf, String> {
	let p = validate_rel_path(rel)?;
	if let Some(model_file) = rel.strip_prefix("models/") {
		if model_file.contains('/') || model_file.is_empty() {
			return Err(format!("Invalid model payload path: {rel}"));
		}
		Ok(game_dir
			.join("Gameface")
			.join("Content")
			.join("Paks")
			.join("~mods")
			.join(model_file))
	} else {
		Ok(install_dir.join(p))
	}
}

fn step_label(rel: &str) -> String {
	match rel {
		"sampde.exe" => "Installing launcher".into(),
		"sampde.dll" => "Installing client".into(),
		"models/sampde_models_P.pak" | "models/sampde_models.dat" => "Installing custom models".into(),
		"LICENSE" => "Writing license".into(),
		other => format!("Extracting {other}"),
	}
}

fn read_u16_le<R: Read>(r: &mut R) -> io::Result<u16> {
	let mut buf = [0u8; 2];
	r.read_exact(&mut buf)?;
	Ok(u16::from_le_bytes(buf))
}

fn read_u64_le<R: Read>(r: &mut R) -> io::Result<u64> {
	let mut buf = [0u8; 8];
	r.read_exact(&mut buf)?;
	Ok(u64::from_le_bytes(buf))
}

pub fn extract_blob<F>(
	blob: &[u8],
	install_dir: &Path,
	game_dir: &Path,
	mut on_progress: F,
) -> Result<(), String>
where
	F: FnMut(&str, u64, u64),
{
	let (header, compressed) = parse_header(blob)?;
	let mut decoder = DeflateDecoder::new(compressed);
	let mut done = 0u64;
	let mut buf = vec![0u8; 64 * 1024];

	for _ in 0..header.file_count {
		let path_len = read_u16_le(&mut decoder)
			.map_err(|e| format!("Failed to read payload entry path length: {e}"))? as usize;
		let mut path_bytes = vec![0u8; path_len];
		decoder
			.read_exact(&mut path_bytes)
			.map_err(|e| format!("Failed to read payload entry path: {e}"))?;
		let rel = String::from_utf8(path_bytes).map_err(|_| "Invalid UTF-8 path in payload".to_owned())?;
		let file_len = read_u64_le(&mut decoder)
			.map_err(|e| format!("Failed to read payload size for {rel}: {e}"))?;

		let dest = destination_for(&rel, install_dir, game_dir)?;
		if let Some(parent) = dest.parent() {
			fs::create_dir_all(parent)
				.map_err(|e| format!("Cannot create folder {}: {e}", parent.display()))?;
		}

		let label = step_label(&rel);
		on_progress(&label, done, header.total_bytes);

		let tmp = dest.with_file_name(format!(
			".{}.tmp",
			dest.file_name().and_then(|n| n.to_str()).unwrap_or("payload")
		));
		let write_res = (|| -> io::Result<()> {
			let mut out = BufWriter::new(File::create(&tmp)?);
			let mut remaining = file_len;
			while remaining > 0 {
				let want = (remaining as usize).min(buf.len());
				decoder.read_exact(&mut buf[..want])?;
				out.write_all(&buf[..want])?;
				remaining -= want as u64;
				done = done.saturating_add(want as u64);
				on_progress(&label, done, header.total_bytes);
			}
			out.flush()?;
			Ok(())
		})();

		if let Err(e) = write_res {
			let _ = fs::remove_file(&tmp);
			return Err(format!("Failed writing {}: {e}", dest.display()));
		}

		if let Err(e) = fs::rename(&tmp, &dest) {
			let _ = fs::remove_file(&tmp);
			return Err(format!("Cannot replace {}: {e}", dest.display()));
		}
	}

	on_progress("Files extracted", header.total_bytes, header.total_bytes);
	Ok(())
}

#[cfg(test)]
mod tests {
	use super::*;
	use flate2::Compression;
	use flate2::write::DeflateEncoder;

	fn pack_test_blob(entries: &[(&str, &[u8])]) -> Vec<u8> {
		let total: u64 = entries.iter().map(|(_, d)| d.len() as u64).sum();
		let mut out = Vec::new();
		out.extend_from_slice(PAYLOAD_MAGIC);
		out.extend_from_slice(&PAYLOAD_VERSION.to_le_bytes());
		out.extend_from_slice(&total.to_le_bytes());
		out.extend_from_slice(&(entries.len() as u32).to_le_bytes());
		let mut enc = DeflateEncoder::new(out, Compression::fast());
		for (rel, data) in entries {
			enc.write_all(&(rel.len() as u16).to_le_bytes()).unwrap();
			enc.write_all(rel.as_bytes()).unwrap();
			enc.write_all(&(data.len() as u64).to_le_bytes()).unwrap();
			enc.write_all(data).unwrap();
		}
		enc.finish().unwrap()
	}

	fn temp_dir(name: &str) -> PathBuf {
		let dir = std::env::temp_dir().join(format!("sampde-installer-test-{}-{}", name, std::process::id()));
		let _ = fs::remove_dir_all(&dir);
		fs::create_dir_all(&dir).unwrap();
		dir
	}

	#[test]
	fn packs_extracts_and_preserves_other_mods() {
		let root = temp_dir("extract");
		let install_dir = root.join("install");
		let game_dir = root.join("game");
		let mods_dir = game_dir.join("Gameface/Content/Paks/~mods");
		fs::create_dir_all(&mods_dir).unwrap();
		fs::write(mods_dir.join("other_mod.pak"), b"keep-me").unwrap();

		let big_pak = vec![0x5Au8; 150_000];
		let blob = pack_test_blob(&[
			("sampde.exe", b"MZ-launcher"),
			("sampde.dll", b"MZ-client"),
			("models/sampde_models_P.pak", &big_pak),
			("models/sampde_models.dat", b"models-index"),
			("LICENSE", b"MPL-2.0"),
		]);

		let mut seen = Vec::new();
		extract_blob(&blob, &install_dir, &game_dir, |label, done, total| {
			seen.push((label.to_owned(), done, total));
		})
		.unwrap();

		assert_eq!(fs::read(install_dir.join("sampde.exe")).unwrap(), b"MZ-launcher");
		assert_eq!(fs::read(install_dir.join("sampde.dll")).unwrap(), b"MZ-client");
		assert_eq!(fs::read(install_dir.join("LICENSE")).unwrap(), b"MPL-2.0");
		assert_eq!(fs::read(mods_dir.join("sampde_models_P.pak")).unwrap(), big_pak);
		assert_eq!(fs::read(mods_dir.join("sampde_models.dat")).unwrap(), b"models-index");
		assert_eq!(fs::read(mods_dir.join("other_mod.pak")).unwrap(), b"keep-me");

		let total = seen.last().unwrap().2;
		assert!(total > 150_000);
		assert_eq!(seen.last().unwrap().1, total);
		assert!(seen.windows(2).all(|w| w[0].1 <= w[1].1));

		let _ = fs::remove_dir_all(&root);
	}

	#[test]
	fn rejects_bad_header_and_path_traversal() {
		assert!(parse_header(b"short").is_err());
		assert!(parse_header(&[0u8; 32]).is_err());
		assert!(validate_rel_path("../evil.exe").is_err());
		assert!(validate_rel_path("/abs/file").is_err());
		assert!(validate_rel_path("a\\b").is_err());

		let root = temp_dir("traversal");
		let bad = pack_test_blob(&[("../escape.txt", b"nope")]);
		assert!(extract_blob(&bad, &root.join("i"), &root.join("g"), |_, _, _| {}).is_err());
		let _ = fs::remove_dir_all(&root);
	}

	#[test]
	fn embedded_payload_header_is_valid() {
		let h = embedded_header().unwrap();
		assert_eq!(h.file_count, 5);
		assert!(h.total_bytes > 0);
	}
}
