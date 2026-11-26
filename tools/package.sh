#!/bin/sh
set -eu

root=$(cd "$(dirname "$0")/.." && pwd)
cd "$root"

version=$(sed -n 's/^version[[:space:]]*=[[:space:]]*"\([^"]*\)".*/\1/p' launcher/Cargo.toml | head -n 1)
[ -n "$version" ] || { echo "error: failed to read version from launcher/Cargo.toml" >&2; exit 1; }

models_dir="$root/.dev/ue/out"
for f in sampde_models_P.pak sampde_models.dat; do
	[ -f "$models_dir/$f" ] || {
		echo "error: missing $models_dir/$f (cook M6 models before packaging)" >&2
		exit 1
	}
done

[ -f "$root/LICENSE" ] || { echo "error: missing LICENSE" >&2; exit 1; }
command -v zip >/dev/null 2>&1 || { echo "error: zip not found in PATH" >&2; exit 1; }

cargo_bin=$(command -v cargo 2>/dev/null || true)
[ -n "$cargo_bin" ] || cargo_bin="$HOME/.cargo/bin/cargo"
[ -x "$cargo_bin" ] || { echo "error: cargo not found" >&2; exit 1; }

(cd "$root/launcher" && "$cargo_bin" build --release)

if [ ! -f "$root/build/win64/build.ninja" ]; then
	cmake -S "$root" -B "$root/build/win64" -G Ninja \
		-DCMAKE_BUILD_TYPE=Release \
		-DCMAKE_TOOLCHAIN_FILE="$root/cmake/win64-clang-cl.cmake"
fi
cmake --build "$root/build/win64" --target sampde

exe="$root/launcher/target/x86_64-pc-windows-gnu/release/sampde.exe"
dll="$root/build/win64/client/sampde.dll"
[ -f "$exe" ] || { echo "error: built launcher not found at $exe" >&2; exit 1; }
[ -f "$dll" ] || { echo "error: built client DLL not found at $dll" >&2; exit 1; }

stage=$(mktemp -d)
trap 'rm -rf "$stage"' EXIT

mkdir -p "$stage/models"
cp "$exe" "$stage/sampde.exe"
cp "$dll" "$stage/sampde.dll"
cp "$models_dir/sampde_models_P.pak" "$stage/models/"
cp "$models_dir/sampde_models.dat" "$stage/models/"
cp "$root/LICENSE" "$stage/LICENSE"

mkdir -p "$root/build/dist"
out="$root/build/dist/sampde-$version.zip"
rm -f "$out"
(cd "$stage" && zip -q -r "$out" sampde.exe sampde.dll models LICENSE)

echo "packaged $out ($(du -h "$out" | cut -f1))"
