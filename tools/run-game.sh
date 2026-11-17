#!/bin/sh
# Runs a Windows program (default: the game) in the project's Proton Experimental prefix.
set -e
root=$(cd "$(dirname "$0")/.." && pwd)
: "${SAMPDE_GAME_DIR:=/mnt/Games/gta-trilogy/GTA - The Trilogy - DE/GTA San Andreas - The Definitive Edition}"
[ -z "$PROTONPATH" ] && [ -f "$root/.dev/proton-experimental/proton" ] && PROTONPATH="$root/.dev/proton-experimental"
if [ -z "$PROTONPATH" ]; then
	for lib in $(sed -n 's/.*"path"[[:space:]]*"\(.*\)".*/\1/p' "$HOME/.local/share/Steam/steamapps/libraryfolders.vdf"); do
		[ -f "$lib/steamapps/common/Proton - Experimental/proton" ] && PROTONPATH="$lib/steamapps/common/Proton - Experimental" && break
	done
fi
[ -n "$PROTONPATH" ] || { echo "Proton Experimental not found; set PROTONPATH" >&2; exit 1; }
export PROTONPATH WINEPREFIX="$root/.dev/prefix" GAMEID=umu-1547000 STORE=none
[ $# -gt 0 ] || set -- "$SAMPDE_GAME_DIR/Gameface/Binaries/Win64/SanAndreas.exe"
exec umu-run "$@"
