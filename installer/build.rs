use std::env;
use std::fs::{self, File};
use std::io::{self, BufWriter, Write};
use std::path::{Path, PathBuf};
use std::process::Command;

use flate2::Compression;
use flate2::write::DeflateEncoder;

const PAYLOAD_MAGIC: &[u8; 8] = b"SAMPDEPK";
const PAYLOAD_VERSION: u32 = 1;

const PAYLOAD_FILES: &[&str] = &[
	"sampde.exe",
	"sampde.dll",
	"models/sampde_models_P.pak",
	"models/sampde_models.dat",
	"LICENSE",
];

fn pack_payload(payload_dir: &Path, out_path: &Path) -> io::Result<()> {
	let mut entries = Vec::with_capacity(PAYLOAD_FILES.len());
	let mut total_bytes = 0u64;

	for &rel in PAYLOAD_FILES {
		let full = payload_dir.join(rel);
		if !full.is_file() {
			panic!(
				"missing required payload file '{}' in SAMPDE_PAYLOAD_DIR ({})",
				rel,
				payload_dir.display()
			);
		}
		println!("cargo:rerun-if-changed={}", full.display());
		let len = fs::metadata(&full)?.len();
		total_bytes = total_bytes
			.checked_add(len)
			.expect("payload total size overflow");
		entries.push((rel, full, len));
	}

	let out_file = File::create(out_path)?;
	let mut writer = BufWriter::new(out_file);
	writer.write_all(PAYLOAD_MAGIC)?;
	writer.write_all(&PAYLOAD_VERSION.to_le_bytes())?;
	writer.write_all(&total_bytes.to_le_bytes())?;
	writer.write_all(&(entries.len() as u32).to_le_bytes())?;

	let mut encoder = DeflateEncoder::new(writer, Compression::new(6));
	for (rel, full, len) in entries {
		let rel_bytes = rel.as_bytes();
		encoder.write_all(&(rel_bytes.len() as u16).to_le_bytes())?;
		encoder.write_all(rel_bytes)?;
		encoder.write_all(&len.to_le_bytes())?;
		let mut src = File::open(full)?;
		let copied = io::copy(&mut src, &mut encoder)?;
		assert_eq!(copied, len, "payload file changed during build: {rel}");
	}
	let mut writer = encoder.finish()?;
	writer.flush()?;
	Ok(())
}

fn compile_windows_resources(manifest_dir: &Path, out_dir: &Path) {
	let icon_path = manifest_dir.join("../assets/logo/sampde.ico");
	if !icon_path.is_file() {
		panic!("missing executable icon at {}", icon_path.display());
	}
	println!("cargo:rerun-if-changed={}", icon_path.display());

	let app_manifest = out_dir.join("sampde-setup.manifest");
	fs::write(
		&app_manifest,
		r#"<?xml version="1.0" encoding="UTF-8" standalone="yes"?>
<assembly xmlns="urn:schemas-microsoft-com:asm.v1" manifestVersion="1.0">
  <assemblyIdentity version="1.0.0.0" processorArchitecture="amd64" name="sampDE.Setup" type="win32"/>
  <description>sampDE Setup</description>
  <trustInfo xmlns="urn:schemas-microsoft-com:asm.v3">
    <security>
      <requestedPrivileges>
        <requestedExecutionLevel level="asInvoker" uiAccess="false"/>
      </requestedPrivileges>
    </security>
  </trustInfo>
  <compatibility xmlns="urn:schemas-microsoft-com:compatibility.v1">
    <application>
      <supportedOS Id="{8e0f7a12-bfb3-4fe8-b9a5-48fd50a15a9a}"/>
    </application>
  </compatibility>
</assembly>
"#,
	)
	.expect("failed to write application manifest");

	let rc_path = out_dir.join("resources.rc");
	let icon_rc = icon_path.to_string_lossy().replace('\\', "/");
	let manifest_rc = app_manifest.to_string_lossy().replace('\\', "/");
	fs::write(
		&rc_path,
		format!("1 ICON \"{icon_rc}\"\n1 24 \"{manifest_rc}\"\n"),
	)
	.expect("failed to write resources.rc");

	let obj_path = out_dir.join("resources.o");
	let windres = env::var("WINDRES").unwrap_or_else(|_| "x86_64-w64-mingw32-windres".into());
	let status = Command::new(&windres)
		.args(["-i", rc_path.to_str().unwrap(), "-o", obj_path.to_str().unwrap(), "-O", "coff"])
		.status()
		.unwrap_or_else(|e| panic!("failed to run {windres}: {e}"));
	if !status.success() {
		panic!("{windres} failed with status {status}");
	}
	println!("cargo:rustc-link-arg={}", obj_path.display());
}

fn main() {
	println!("cargo:rerun-if-env-changed=SAMPDE_PAYLOAD_DIR");
	println!("cargo:rerun-if-env-changed=SAMPDE_VERSION");

	let manifest_dir = PathBuf::from(env::var("CARGO_MANIFEST_DIR").unwrap());
	let out_dir = PathBuf::from(env::var("OUT_DIR").unwrap());

	let version = env::var("SAMPDE_VERSION")
		.ok()
		.filter(|s| !s.trim().is_empty())
		.unwrap_or_else(|| env::var("CARGO_PKG_VERSION").unwrap());
	println!("cargo:rustc-env=SAMPDE_INSTALLER_VERSION={version}");

	let payload_dir = match env::var_os("SAMPDE_PAYLOAD_DIR") {
		Some(dir) if !dir.is_empty() => PathBuf::from(dir),
		_ => panic!(
			"SAMPDE_PAYLOAD_DIR is not set; point it to a directory containing: {}",
			PAYLOAD_FILES.join(", ")
		),
	};
	if !payload_dir.is_dir() {
		panic!(
			"SAMPDE_PAYLOAD_DIR does not exist or is not a directory: {}",
			payload_dir.display()
		);
	}

	let payload_out = out_dir.join("payload.bin");
	pack_payload(&payload_dir, &payload_out).expect("failed to pack installer payload");

	if env::var("CARGO_CFG_TARGET_OS").as_deref() == Ok("windows") {
		compile_windows_resources(&manifest_dir, &out_dir);
	}

	slint_build::compile("ui/app.slint").expect("slint build failed");
}
