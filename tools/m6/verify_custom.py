#!/usr/bin/env python3
# SPDX-License-Identifier: MPL-2.0
"""Verifies SA-MP custom model blend-mode classification, cook plans, and cooked paks."""

import argparse
import json
import subprocess
import sys
from pathlib import Path

import numpy as np

from extract_vanilla import classify_texture_alpha as classify_vanilla_texture_alpha
from smdl_to_fbx import (
    BLEND_ADDITIVE,
    BLEND_MASKED,
    BLEND_OPAQUE,
    BLEND_TRANSLUCENT,
    classify_blend_mode,
    classify_texture_alpha,
)


def check_unit_tests() -> None:
    # 0x80 (NO_FADE / 128) must NOT be treated as additive (0x08 is ADDITIVE).
    assert classify_blend_mode(0x80, 255, BLEND_OPAQUE) == BLEND_OPAQUE
    assert classify_blend_mode(0x84, 255, BLEND_OPAQUE) == BLEND_OPAQUE
    assert classify_blend_mode(0x200080, 255, BLEND_OPAQUE) == BLEND_OPAQUE
    assert classify_blend_mode(0x80, 255, BLEND_MASKED) == BLEND_MASKED
    assert classify_blend_mode(0x84, 255, BLEND_MASKED) == BLEND_MASKED
    assert classify_blend_mode(0x80, 255, BLEND_TRANSLUCENT) == BLEND_TRANSLUCENT
    assert classify_blend_mode(0x200084, 204, BLEND_OPAQUE) == BLEND_TRANSLUCENT
    # 0x08 (ADDITIVE) must still classify as additive.
    assert classify_blend_mode(0x08, 255, BLEND_OPAQUE) == BLEND_ADDITIVE
    assert classify_blend_mode(0x0C, 255, BLEND_OPAQUE) == BLEND_ADDITIVE
    # 0x04 (DRAW_LAST) only promotes non-opaque textures to translucent.
    assert classify_blend_mode(0x04, 255, BLEND_OPAQUE) == BLEND_OPAQUE
    assert classify_blend_mode(0x04, 255, BLEND_MASKED) == BLEND_MASKED
    assert classify_blend_mode(0x04, 255, BLEND_TRANSLUCENT) == BLEND_TRANSLUCENT

    # Alpha-cutout classification: anti-aliased foliage/fences -> BLEND_MASKED, uniform glass -> BLEND_TRANSLUCENT.
    opaque_a = np.full((16, 16), 255, dtype=np.uint8)
    binary_cutout_a = np.array([0] * 128 + [255] * 128, dtype=np.uint8)
    # Typical GTA SA foliage texture (e.g. sm_redwood_branch / tree19mi): 58% A=0, 12% A=255, 30% anti-aliased mid
    foliage_aa_a = np.array([0] * 58 + [128] * 30 + [255] * 12, dtype=np.uint8)
    # Sparse branch cutout (e.g. oak2b): 89% A=0, 11% mid up to 238
    sparse_branch_a = np.array([0] * 89 + [100] * 7 + [220] * 4, dtype=np.uint8)
    # Uniform semi-transparent glass/forcefield: 0% A=0, 100% A=128
    glass_a = np.full((16, 16), 128, dtype=np.uint8)
    # Faint soft glow: 52% A=0, max alpha 99 (< 128)
    faint_glow_a = np.array([0] * 52 + [80] * 40 + [99] * 8, dtype=np.uint8)

    for fn in (classify_texture_alpha, classify_vanilla_texture_alpha):
        assert fn(opaque_a) == BLEND_OPAQUE
        assert fn(binary_cutout_a) == BLEND_MASKED
        assert fn(foliage_aa_a) == BLEND_MASKED
        assert fn(sparse_branch_a) == BLEND_MASKED
        assert fn(glass_a) == BLEND_TRANSLUCENT
        assert fn(faint_glow_a) == BLEND_TRANSLUCENT
    assert classify_vanilla_texture_alpha(binary_cutout_a, is_dxt1_opaque=True) == BLEND_OPAQUE
    print("[PASS] classify_blend_mode + classify_texture_alpha unit tests")


def check_plan(plan_path: Path) -> None:
    plan = json.loads(plan_path.read_text(encoding="utf-8"))
    mats_by_pkg = {f"{m['package_path']}/{m['asset_name']}": m for m in plan["materials"]}

    additive_mats = [
        m["asset_name"]
        for m in plan["materials"]
        if m["parent_path"].endswith("MI_Emissive_Additive_Base")
    ]
    if additive_mats:
        raise AssertionError(
            f"Unexpected MI_Emissive_Additive_Base materials in plan ({len(additive_mats)}): "
            f"{additive_mats[:10]}"
        )

    road_signs = [m for m in plan["meshes"] if m["dff"].lower().startswith("samproadsign")]
    for mesh in road_signs:
        for mat_pkg in mesh["materials"]:
            m = mats_by_pkg[mat_pkg]
            if m["parent_path"].endswith("MI_Emissive_Additive_Base"):
                raise AssertionError(f"Road sign {mesh['id']} ({mesh['dff']}) still additive: {mat_pkg}")
            if "materialtext1" not in m["asset_name"].lower() and "streetsign" not in m["asset_name"].lower():
                if not m["parent_path"].endswith(("MI_Env_Base", "MI_Env_2sided_Base")):
                    raise AssertionError(
                        f"Road sign {mesh['id']} ({mesh['dff']}) opaque slot {mat_pkg} has parent {m['parent_path']}"
                    )

    print(
        f"[PASS] cook_plan verified: {len(plan['meshes'])} meshes, {len(plan['materials'])} materials, "
        f"{len(road_signs)} SAMPRoadSign models, 0 additive regressions"
    )


def check_pak(pak_path: Path, repak: Path) -> None:
    out = subprocess.check_output([str(repak), "list", str(pak_path)], text=True)
    # Exact check: _b3 token right after texture name (e.g. MI_..._b3.uasset or MI_..._b3_xxxxxxxx.uasset)
    b3_mats = [
        line.strip()
        for line in out.splitlines()
        if "/Materials/MI_" in line and line.strip().endswith(".uasset") and "_b3" in Path(line.strip()).stem
        and any(tok == "b3" for tok in Path(line.strip()).stem.split("_"))
    ]
    if b3_mats:
        raise AssertionError(
            f"Found {len(b3_mats)} additive (_b3) material assets in {pak_path.name}: {b3_mats[:10]}"
        )
    # Key foliage/fence/wire alpha-cutout textures must cook as _b1 (MI_Env_Masked_Base), never _b2.
    must_be_masked = (
        "MI_xmastree1_pinelo128",
        "MI_grasshouse_veg_marijuana",
        "MI_a51fencing_upt_fence_mesh",
        "MI_dmcages_barbedwire1",
    )
    mat_stems = {
        Path(line.strip()).stem
        for line in out.splitlines()
        if "/Materials/MI_" in line and line.strip().endswith(".uasset")
    }
    bad_cutouts = [
        prefix
        for prefix in must_be_masked
        if f"{prefix}_b2" in mat_stems or f"{prefix}_b1" not in mat_stems
    ]
    if bad_cutouts:
        raise AssertionError(
            f"Cutout materials not cooked as _b1 (BLEND_MASKED) in {pak_path.name}: {bad_cutouts}"
        )
    print(f"[PASS] pak verified: {pak_path.name} has 0 spurious _b3 and all key cutouts are _b1")


def main() -> int:
    ap = argparse.ArgumentParser(description="Verify SA-MP custom model blend modes and cooked pak.")
    ap.add_argument("--plan", type=Path, help="Path to cook_plan.json to validate")
    ap.add_argument("--pak", type=Path, help="Path to cooked sampde_models_P.pak to validate")
    ap.add_argument(
        "--repak",
        type=Path,
        default=Path("/home/sway/Documents/sampde/.dev/tools/bin/repak"),
        help="Path to repak binary",
    )
    args = ap.parse_args()

    check_unit_tests()
    if args.plan:
        check_plan(args.plan)
    if args.pak:
        check_pak(args.pak, args.repak)
    return 0


if __name__ == "__main__":
    sys.exit(main())
