#!/usr/bin/env bash
# SPDX-License-Identifier: MPL-2.0
# End-to-end offline cook: .dev/custom-models -> UE 4.26 -> sampde_models_P.pak (+ sampde_models.dat)
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "$0")" && pwd)"
MAIN_DEV="${SAMPDE_DEV_DIR:-/home/sway/Documents/sampde/.dev}"
CUSTOM_MODELS="${MAIN_DEV}/custom-models"
UE_WORK="${SAMPDE_UE_WORK:-${MAIN_DEV}/ue}"
PROJ_DIR="${UE_WORK}/Gameface"
STAGED_SRC="${UE_WORK}/staged_src"
PAK_STAGE="${UE_WORK}/pak_stage"
OUT_DIR="${SAMPDE_OUT_DIR:-${UE_WORK}/out}"
REPAK="${MAIN_DEV}/tools/bin/repak"

IDS_ARG=""
CLEAN=0
for arg in "$@"; do
  case "$arg" in
    --slice) IDS_ARG="19377,18648,19300" ;;
    --clean) CLEAN=1 ;;
    *) IDS_ARG="$arg" ;;
  esac
done

if [[ -f "${UE_WORK}/env.sh" ]]; then
  source "${UE_WORK}/env.sh"
else
  export UE_CMD="${UE_CMD:-/mnt/Games/UE/UE_4.26/Engine/Binaries/Win64/UE4Editor-Cmd.exe}"
  export WINEPREFIX="${WINEPREFIX:-${MAIN_DEV}/prefix}"
  export PROTONPATH="${PROTONPATH:-${MAIN_DEV}/proton-experimental}"
  export GAMEID="${GAMEID:-0}"
fi

if [[ "$CLEAN" -eq 1 ]]; then
  rm -rf "${PROJ_DIR}" "${STAGED_SRC}" "${PAK_STAGE}"
fi

mkdir -p "${PROJ_DIR}/Config" "${PROJ_DIR}/Content" "${STAGED_SRC}" "${OUT_DIR}"
cp "${SCRIPT_DIR}/Gameface.uproject" "${PROJ_DIR}/Gameface.uproject"
cp "${SCRIPT_DIR}/Config/"*.ini "${PROJ_DIR}/Config/"

t0=$(date +%s)

run_ue() {
  local log_file="$1"; shift
  rm -f "${log_file}"
  umu-run "${UE_CMD}" "$@" >/dev/null 2>&1 &
  local pid=$!
  local waited=0
  while kill -0 "${pid}" 2>/dev/null; do
    if [[ -f "${log_file}" ]] && grep -q "Log file closed" "${log_file}" 2>/dev/null; then
      sleep 2
      if kill -0 "${pid}" 2>/dev/null; then
        WINEPREFIX="${WINEPREFIX}" "${PROTONPATH}/files/bin/wineserver" -k 2>/dev/null || true
        kill "${pid}" 2>/dev/null || true
      fi
      break
    fi
    sleep 1
    waited=$((waited + 1))
    if (( waited >= 1800 )); then
      WINEPREFIX="${WINEPREFIX}" "${PROTONPATH}/files/bin/wineserver" -k 2>/dev/null || true
      kill -9 "${pid}" 2>/dev/null || true
      return 124
    fi
  done
  wait "${pid}" 2>/dev/null || true
}

echo "[1/5] Generating FBX & cook_plan.json (ids=${IDS_ARG:-all})..."
python3 "${SCRIPT_DIR}/smdl_to_fbx.py" --custom-models "${CUSTOM_MODELS}" --out "${STAGED_SRC}" ${IDS_ARG:+--ids "$IDS_ARG"}

PROJ_WIN="Z:${PROJ_DIR//\//\\}\\Gameface.uproject"
IMPORT_WIN="Z:${SCRIPT_DIR//\//\\}\\import_assets.py"
PLAN_WIN="Z:${STAGED_SRC//\//\\}\\cook_plan.json"

echo "[2/5] Running UE 4.26 Python asset import..."
SAMPDE_COOK_PLAN="${PLAN_WIN}" \
  run_ue "${UE_WORK}/import.log" "${PROJ_WIN}" \
  -ExecutePythonScript="${IMPORT_WIN}" \
  -unattended -nopause -nosplash -NullRHI -NoCrashDialog \
  -abslog="Z:${UE_WORK//\//\\}\\import.log"
if ! grep -q "LogPython: Import complete" "${UE_WORK}/import.log" || grep -q "LogPython: Error:" "${UE_WORK}/import.log"; then
  echo "Import failed! Tail of ${UE_WORK}/import.log:"
  grep -i -E "LogPython: Error|Error:|Traceback|FBXImport:" -A 5 "${UE_WORK}/import.log" | tail -n 40 || tail -n 40 "${UE_WORK}/import.log"
  exit 1
fi
grep -E "LogPython: Import complete" "${UE_WORK}/import.log" | tail -n 5

echo "[3/5] Cooking /Game/SampDE for WindowsNoEditor..."
rm -rf "${PROJ_DIR}/Saved/Cooked/WindowsNoEditor"
run_ue "${UE_WORK}/cook.log" "${PROJ_WIN}" \
  -run=Cook -TargetPlatform=WindowsNoEditor -CookDir=/Game/SampDE -SkipCookingEditorContent \
  -unattended -nopause -nosplash -NullRHI -NoCrashDialog \
  -abslog="Z:${UE_WORK//\//\\}\\cook.log"
if ! grep -q "Success - 0 error" "${UE_WORK}/cook.log"; then
  echo "Cook failed! Tail of ${UE_WORK}/cook.log:"
  tail -n 40 "${UE_WORK}/cook.log" || true
  exit 1
fi
grep -E "LogCook: Display: Done|Success -|Error:" "${UE_WORK}/cook.log" | tail -n 10 || true

echo "[4/5] Staging /Game/SampDE (excluding stub parents) & stripping adjacency if present..."
rm -rf "${PAK_STAGE}"
mkdir -p "${PAK_STAGE}/Gameface/Content"
COOKED_SAMPDE="${PROJ_DIR}/Saved/Cooked/WindowsNoEditor/Gameface/Content/SampDE"
if [[ ! -d "${COOKED_SAMPDE}" ]]; then
  echo "Missing cooked directory: ${COOKED_SAMPDE}"
  exit 1
fi
cp -a "${COOKED_SAMPDE}" "${PAK_STAGE}/Gameface/Content/SampDE"

# Build sidecar sampde_models.dat (COL3 + IFPs + ID->asset map)
python3 "${SCRIPT_DIR}/pack_sidecar.py" \
  --custom-models "${CUSTOM_MODELS}" \
  --plan "${STAGED_SRC}/cook_plan.json" \
  --out "${OUT_DIR}/sampde_models.dat"

echo "[5/5] Packing sampde_models_P.pak (V11, Zlib)..."
"${REPAK}" pack --version V11 --compression Zlib --mount-point "../../../" \
  "${PAK_STAGE}" "${OUT_DIR}/sampde_models_P.pak"

t1=$(date +%s)
echo "Done in $((t1 - t0))s:"
ls -lh "${OUT_DIR}/sampde_models_P.pak" "${OUT_DIR}/sampde_models.dat"
