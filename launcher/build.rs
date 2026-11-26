use std::path::PathBuf;
use std::process::Command;

fn main() {
	slint_build::compile("ui/app.slint").expect("slint build failed");

	if std::env::var("CARGO_CFG_TARGET_OS").as_deref() == Ok("windows") {
		embed_icon();
	}
}

fn embed_icon() {
	let manifest = PathBuf::from(std::env::var("CARGO_MANIFEST_DIR").unwrap());
	let ico = manifest.join("..").join("assets").join("logo").join("sampde.ico");
	println!("cargo:rerun-if-changed={}", ico.display());
	assert!(ico.is_file(), "missing icon at {}", ico.display());

	let out_dir = PathBuf::from(std::env::var("OUT_DIR").unwrap());
	let rc = out_dir.join("sampde.rc");
	let res = out_dir.join("sampde.res.o");
	let ico_str = ico.to_string_lossy().replace('\\', "/");
	std::fs::write(&rc, format!("1 ICON \"{ico_str}\"\n")).expect("write rc failed");

	let windres = if cfg!(windows) { "windres" } else { "x86_64-w64-mingw32-windres" };
	let status = Command::new(windres)
		.args(["-O", "coff", "-i"])
		.arg(&rc)
		.arg("-o")
		.arg(&res)
		.status()
		.unwrap_or_else(|e| panic!("failed to run {windres}: {e}"));
	assert!(status.success(), "{windres} failed with {status}");

	println!("cargo:rustc-link-arg-bin=sampde={}", res.display());
}
