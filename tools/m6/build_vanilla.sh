#!/usr/bin/env bash
# SPDX-License-Identifier: MPL-2.0
# End-to-end offline cook for missing vanilla GTA SA models -> UE 4.26 -> sampde_vanilla_fallback_P.pak + .dat
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "$0")" && pwd)"
MAIN_REPO="${SAMPDE_REPO_DIR:-/home/sway/Documents/sampde}"
MAIN_DEV="${SAMPDE_DEV_DIR:-${MAIN_REPO}/.dev}"
MANIFEST="${SAMPDE_VANILLA_MANIFEST:-${MAIN_DEV}/scratch/vanilla_missing_manifest.json}"
GTA_SA_DIR="${SAMPDE_GTA_SA_DIR:-${MAIN_REPO}/gtasanrip/GTA San Andreas RIP}"
UE_WORK="${SAMPDE_UE_WORK:-/mnt/Games/sampde-ue-vanilla}"
PROJ_DIR="${UE_WORK}/Gameface"
STAGED_SRC="${UE_WORK}/staged_src"
PAK_STAGE="${UE_WORK}/pak_stage"
OUT_DIR="${SAMPDE_OUT_DIR:-${MAIN_DEV}/ue/out}"
REPAK="${MAIN_DEV}/tools/bin/repak"

IDS_ARG=""
CLEAN=0
INCLUDE_SKELETAL=1
BASE_PAK=""
BASE_DAT=""
while [[ $# -gt 0 ]]; do
  case "$1" in
    --slice)
      if [[ $# -ge 2 && "$2" != --* ]]; then
        IDS_ARG="$2"
        shift 2
      else
        IDS_ARG="4247,16438,683,910,3901"
        shift
      fi
      ;;
    --clean)
      CLEAN=1
      shift
      ;;
    --no-skeletal-objects)
      INCLUDE_SKELETAL=0
      shift
      ;;
    --skeletal-overlay)
      BASE_PAK="$2"
      BASE_DAT="$3"
      INCLUDE_SKELETAL=1
      shift 3
      ;;
    *)
      IDS_ARG="$1"
      shift
      ;;
  esac
done

export UE_CMD="${UE_CMD:-/mnt/Games/UE/UE_4.26/Engine/Binaries/Win64/UE4Editor-Cmd.exe}"
export WINEPREFIX="${WINEPREFIX:-${MAIN_DEV}/prefix}"
export PROTONPATH="${PROTONPATH:-${MAIN_DEV}/proton-experimental}"
export GAMEID="${GAMEID:-0}"

if [[ "$CLEAN" -eq 1 ]]; then
  rm -rf "${PROJ_DIR}" "${STAGED_SRC}" "${PAK_STAGE}"
fi

mkdir -p "${PROJ_DIR}/Config" "${PROJ_DIR}/Content" "${STAGED_SRC}" "${OUT_DIR}" "${UE_WORK}/logs"
cp "${SCRIPT_DIR}/Gameface.uproject" "${PROJ_DIR}/Gameface.uproject"
cp "${SCRIPT_DIR}/Config/"*.ini "${PROJ_DIR}/Config/"

t0=$(date +%s)

run_ue() {
  local log_file="$1"; shift
  rm -f "${log_file}"
  env -u WAYLAND_DISPLAY PROTON_ENABLE_WAYLAND=0 nice -n 19 ionice -c 3 \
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
  WINEPREFIX="${WINEPREFIX}" "${PROTONPATH}/files/bin/wineserver" -w 2>/dev/null || true
}

COMBINED_MANIFEST="${STAGED_SRC}/combined_manifest.json"
EXTRACT_ARGS=(
  --manifest "${MANIFEST}"
  --gta-sa "${GTA_SA_DIR}"
  --out "${STAGED_SRC}"
  --write-combined-manifest "${COMBINED_MANIFEST}"
)
if [[ -n "${BASE_PAK}" ]]; then
  EXTRACT_ARGS+=(--skeletal-only)
elif [[ "${INCLUDE_SKELETAL}" -eq 1 ]]; then
  EXTRACT_ARGS+=(--include-skeletal-objects)
fi
if [[ -n "${IDS_ARG}" ]]; then
  EXTRACT_ARGS+=(--ids "${IDS_ARG}")
fi

echo "[1/5] Extracting vanilla GTA SA models (ids=${IDS_ARG:-all}, skeletal=${INCLUDE_SKELETAL}, overlay=${BASE_PAK:+yes})..."
nice -n 19 ionice -c 3 python3 "${SCRIPT_DIR}/extract_vanilla.py" "${EXTRACT_ARGS[@]}"

PROJ_WIN="Z:${PROJ_DIR//\//\\}\\Gameface.uproject"
IMPORT_WIN="Z:${SCRIPT_DIR//\//\\}\\import_assets.py"

echo "[2/5] Running chunked UE 4.26 Python asset imports..."
shopt -s nullglob
CHUNK_PLANS=("${STAGED_SRC}"/plan_textures_*.json "${STAGED_SRC}"/plan_meshes_*.json)
shopt -u nullglob
TOTAL_CHUNKS=${#CHUNK_PLANS[@]}
CHUNK_IDX=0
for plan_file in "${CHUNK_PLANS[@]}"; do
  CHUNK_IDX=$((CHUNK_IDX + 1))
  plan_base="$(basename "${plan_file}" .json)"
  log_file="${UE_WORK}/logs/import_${plan_base}.log"
  plan_win="Z:${plan_file//\//\\}"
  echo "  -> Chunk ${CHUNK_IDX}/${TOTAL_CHUNKS}: ${plan_base}"
  SAMPDE_COOK_PLAN="${plan_win}" \
    run_ue "${log_file}" "${PROJ_WIN}" \
    -ExecutePythonScript="${IMPORT_WIN}" \
    -unattended -nopause -nosplash -NullRHI -NoCrashDialog \
    -abslog="Z:${log_file//\//\\}"
  if ! grep -q "LogPython: Import complete" "${log_file}" || grep -q "LogPython: Error:" "${log_file}"; then
    echo "Import failed on ${plan_base}! Tail of ${log_file}:"
    grep -i -E "LogPython: Error|Error:|Traceback|FBXImport:" -A 3 "${log_file}" | tail -n 30 || tail -n 30 "${log_file}"
    exit 1
  fi
  grep -E "LogPython: Import complete" "${log_file}" | tail -n 1
done

echo "[3/5] Cooking /Game/SampDE/Vanilla for WindowsNoEditor..."
rm -rf "${PROJ_DIR}/Saved/Cooked/WindowsNoEditor"
COOK_LOG="${UE_WORK}/logs/cook.log"
run_ue "${COOK_LOG}" "${PROJ_WIN}" \
  -run=Cook -TargetPlatform=WindowsNoEditor -CookDir=/Game/SampDE/Vanilla -SkipCookingEditorContent \
  -unattended -nopause -nosplash -NullRHI -NoCrashDialog \
  -abslog="Z:${COOK_LOG//\//\\}"
if ! grep -q "Success - 0 error" "${COOK_LOG}"; then
  echo "Cook failed! Tail of ${COOK_LOG}:"
  tail -n 40 "${COOK_LOG}" || true
  exit 1
fi
grep -E "LogCook: Display: Done|Success -|Error:" "${COOK_LOG}" | tail -n 10 || true

echo "[4/5] Staging /Game/SampDE/Vanilla & packing sampde_vanilla_fallback.dat..."
rm -rf "${PAK_STAGE}"
mkdir -p "${PAK_STAGE}/Gameface/Content/SampDE"
COOKED_VANILLA="${PROJ_DIR}/Saved/Cooked/WindowsNoEditor/Gameface/Content/SampDE/Vanilla"
if [[ ! -d "${COOKED_VANILLA}" ]]; then
  echo "Missing cooked directory: ${COOKED_VANILLA}"
  exit 1
fi
if [[ -n "${BASE_PAK}" ]]; then
  echo "  -> Unpacking base pak ${BASE_PAK} and overlaying newly cooked skeletal shadow assets..."
  nice -n 19 ionice -c 3 "${REPAK}" unpack "${BASE_PAK}" -o "${PAK_STAGE}" >/dev/null
  cp -an "${COOKED_VANILLA}/." "${PAK_STAGE}/Gameface/Content/SampDE/Vanilla/"
else
  cp -a "${COOKED_VANILLA}" "${PAK_STAGE}/Gameface/Content/SampDE/Vanilla"
fi

PACK_ARGS=(
  --manifest "${COMBINED_MANIFEST}"
  --plan "${STAGED_SRC}/plan_full.json"
  --col-bin "${STAGED_SRC}/vanilla_col.bin"
  --out "${OUT_DIR}/sampde_vanilla_fallback.dat"
)
if [[ -n "${BASE_DAT}" ]]; then
  PACK_ARGS+=(--base-dat "${BASE_DAT}")
fi
python3 "${SCRIPT_DIR}/pack_sidecar.py" "${PACK_ARGS[@]}"

echo "[5/5] Packing sampde_vanilla_fallback_P.pak (V11, Zlib)..."
nice -n 19 ionice -c 3 "${REPAK}" pack --version V11 --compression Zlib --mount-point "../../../" \
  "${PAK_STAGE}" "${OUT_DIR}/sampde_vanilla_fallback_P.pak"

t1=$(date +%s)
echo "Done in $((t1 - t0))s:"
ls -lh "${OUT_DIR}/sampde_vanilla_fallback_P.pak" "${OUT_DIR}/sampde_vanilla_fallback.dat"
