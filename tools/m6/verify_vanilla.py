#!/usr/bin/env python3
# SPDX-License-Identifier: MPL-2.0
"""Offline 1-by-1 verifier for sampde_vanilla_fallback_P.pak and sampde_vanilla_fallback.dat."""

import argparse
import json
import struct
import subprocess
import tempfile
import time
from pathlib import Path

import numpy as np

SMDT_MAGIC = 0x54444D53
SPOT_CHECK_IDS = [
    683, 702, 744, 752, 804, 858, 869, 870, 874, 910, 917, 930,
    1362, 3533, 3570, 3571, 3572, 3901, 3930, 4247, 16438,
]
SKELETAL_SPOT_CHECK_IDS = [1003, 1015, 1082, 1165, 1184, 1193, 1517, 2873, 3131]


def parse_uasset_vanilla_refs(uasset_path: Path) -> list[str]:
    """Reads UE 4.26 FPackageFileSummary FName + FObjectImport tables and returns all /Game/SampDE/Vanilla/... package refs."""
    b = uasset_path.read_bytes()
    if len(b) < 64:
        raise ValueError(f"Truncated uasset: {uasset_path}")
    tag, _legacy_ver, _legacy_ue3, _fv, _fv_lic = struct.unpack_from("<Iiiii", b, 0)
    if tag != 0x9E2A83C1:
        raise ValueError(f"Bad uasset magic {hex(tag)} in {uasset_path}")
    off = 20
    (cv_cnt,) = struct.unpack_from("<i", b, off)
    off += 4 + cv_cnt * 20
    off += 4  # TotalHeaderSize
    (flen,) = struct.unpack_from("<i", b, off)
    off += 4 + abs(flen) * (2 if flen < 0 else 1)
    _pkg_flags, name_cnt, name_off = struct.unpack_from("<Iii", b, off)
    off += 12 + 8  # GatherableTextDataCount/Offset
    _exp_cnt, _exp_off, imp_cnt, imp_off = struct.unpack_from("<iiii", b, off)

    pos = name_off
    names: list[str] = []
    for _ in range(name_cnt):
        (sl,) = struct.unpack_from("<i", b, pos)
        pos += 4
        if sl < 0:
            s = b[pos : pos + (-sl) * 2].decode("utf-16-le", errors="replace").rstrip("\x00")
            pos += (-sl) * 2
        else:
            s = b[pos : pos + sl].decode("utf-8", errors="replace").rstrip("\x00")
            pos += sl
        pos += 4  # FName hash
        names.append(s)

    refs: list[str] = []
    # FObjectImport: ClassPackage(FName 8B), ClassName(FName 8B), OuterIndex(i32 4B), ObjectName(FName 8B) = 28B
    for i in range(imp_cnt):
        _cp_i, _cp_n, cn_i, _cn_n, outer, on_i, on_n = struct.unpack_from("<iiiiiii", b, imp_off + i * 28)
        if outer == 0 and 0 <= cn_i < len(names) and names[cn_i] == "Package" and 0 <= on_i < len(names):
            pkg = names[on_i] + (f"_{on_n - 1}" if on_n > 0 else "")
            if pkg.startswith("/Game/SampDE/Vanilla/"):
                refs.append(pkg)
    return refs


def inspect_cooked_static_mesh(uexp_path: Path) -> dict:
    """Extracts LOD0 positions, TangentZ normals, and triangles from a cooked UE 4.26 StaticMesh .uexp."""
    ue = uexp_path.read_bytes()
    found = -1
    nv = 0
    pos_i = 0
    while True:
        pos_i = ue.find(b"\x0c\x00\x00\x00", pos_i)
        if pos_i < 0 or pos_i + 16 > len(ue):
            break
        s1, n1, s2, n2 = struct.unpack_from("<IIII", ue, pos_i)
        if s1 == 12 and s2 == 12 and n1 == n2 and 3 <= n1 <= 500000 and pos_i + 16 + n1 * 12 < len(ue):
            # Validate following FStaticMeshVertexBuffer header (2B strip flags + NumTexCoords + NumVerts==n1)
            chk = pos_i + 16 + n1 * 12 + 2
            if chk + 16 <= len(ue):
                ntc, nv2, _fuv, _ht = struct.unpack_from("<IIII", ue, chk)
                if 1 <= ntc <= 8 and nv2 == n1:
                    found = pos_i
                    nv = n1
                    break
        pos_i += 1

    if found < 0:
        return {"parsed": False, "reason": "FPositionVertexBuffer not found"}

    off = found + 16
    pos = np.frombuffer(ue, dtype=np.float32, count=nv * 3, offset=off).reshape(nv, 3)
    off += nv * 12

    finite_bounds = bool(np.all(np.isfinite(pos)))
    pmin = pos.min(axis=0).tolist() if finite_bounds else [float("nan")] * 3
    pmax = pos.max(axis=0).tolist() if finite_bounds else [float("nan")] * 3

    # FStaticMeshVertexBuffer
    off += 2  # FStripDataFlags
    _ntc, _nv2, _full_uv, _high_tang = struct.unpack_from("<IIII", ue, off)
    off += 16
    tes, tec = struct.unpack_from("<II", ue, off)
    off += 8
    tang_raw = np.frombuffer(ue, dtype=np.int8, count=tec * tes, offset=off).reshape(tec, tes)
    if tes == 8:
        tz = tang_raw[:, 4:7].astype(np.float32) / 127.0
    else:
        tz = tang_raw[:, 8:14].view(np.int16).astype(np.float32) / 32767.0
    off += tec * tes

    # TexcoordData
    ues, uec = struct.unpack_from("<II", ue, off)
    off += 8 + ues * uec

    # FColorVertexBuffer
    off += 2
    _c_stride, c_nv = struct.unpack_from("<II", ue, off)
    off += 8
    if c_nv > 0:
        ces, cec = struct.unpack_from("<II", ue, off)
        off += 8 + ces * cec

    # FRawStaticIndexBuffer
    b32, ies, iec = struct.unpack_from("<III", ue, off)
    off += 12
    idx_dtype = np.uint32 if b32 else np.uint16
    nidx = (ies * iec) // (4 if b32 else 2)
    indices = np.frombuffer(ue, dtype=idx_dtype, count=nidx, offset=off)
    tris = indices[: (len(indices) // 3) * 3].reshape(-1, 3)

    if len(tris) == 0:
        return {
            "parsed": True,
            "verts": nv,
            "tris": 0,
            "finite": finite_bounds,
            "outward_pct": 100.0,
            "inverted": False,
            "pmin": pmin,
            "pmax": pmax,
        }

    p0, p1, p2 = pos[tris[:, 0]], pos[tris[:, 1]], pos[tris[:, 2]]
    # UE4 LH-CW outward face normal = (p2 - p0) x_RH (p1 - p0)
    fn = np.cross(p2 - p0, p1 - p0)
    fn_len = np.linalg.norm(fn, axis=1)
    valid = fn_len > 1e-6
    if np.any(valid):
        vn = tz[tris[:, 0]] + tz[tris[:, 1]] + tz[tris[:, 2]]
        dots = np.sum(fn[valid] * vn[valid], axis=1)
        outward_pct = 100.0 * float(np.mean(dots > 0.0))
        inverted = outward_pct < 50.0
    else:
        outward_pct = 100.0
        inverted = False

    return {
        "parsed": True,
        "verts": nv,
        "tris": len(tris),
        "finite": finite_bounds,
        "outward_pct": outward_pct,
        "inverted": inverted,
        "pmin": pmin,
        "pmax": pmax,
    }


import re


def compute_fbx_source_outward_pct(fbx_path: Path) -> float | None:
    """Computes RH outward dot(face_normal, artist_vertex_normal) > 0 percentage from source ASCII FBX."""
    if not fbx_path.exists():
        return None
    txt = fbx_path.read_text(encoding="utf-8", errors="replace")
    mv = re.search(r"Vertices: \*\d+ \{\s*a: ([^\n]+)", txt)
    mn = re.search(r"Normals: \*\d+ \{\s*a: ([^\n]+)", txt)
    mi = re.search(r"PolygonVertexIndex: \*\d+ \{\s*a: ([^\n]+)", txt)
    if not (mv and mn and mi):
        return None
    v = np.fromstring(mv.group(1), sep=",", dtype=np.float32).reshape(-1, 3)
    n = np.fromstring(mn.group(1), sep=",", dtype=np.float32).reshape(-1, 3)
    idx_raw = [int(x) for x in mi.group(1).split(",")]
    tris = np.array([(idx_raw[i], idx_raw[i + 1], ~idx_raw[i + 2]) for i in range(0, len(idx_raw), 3)], dtype=np.int32)
    fn = np.cross(v[tris[:, 1]] - v[tris[:, 0]], v[tris[:, 2]] - v[tris[:, 0]])
    valid = np.linalg.norm(fn, axis=1) > 1e-6
    if not np.any(valid):
        return 100.0
    vn = n[tris[:, 0]] + n[tris[:, 1]] + n[tris[:, 2]]
    dots = np.sum(fn[valid] * vn[valid], axis=1)
    return 100.0 * float(np.mean(dots > 0.0))


def compute_dff_source_outward_pct(dff_bytes: bytes) -> float | None:
    """Computes UE4 LH-CW outward dot(face_normal, vertex_normal) > 0 percentage from classic GTA SA DFF."""
    import sys

    script_dir = str(Path(__file__).resolve().parent)
    if script_dir not in sys.path:
        sys.path.insert(0, script_dir)
    import extract_vanilla as ev

    clump = ev.parse_dff(dff_bytes)
    frames = clump["frames"]
    geoms = clump["geoms"]
    atomics = clump["atomics"] or ([(0, 0, 0)] if geoms else [])
    pos_list: list[np.ndarray] = []
    norm_list: list[np.ndarray] = []
    all_have_norms = True
    idx_list: list[int] = []
    v_base = 0
    for fi, gi, _ in atomics:
        if gi >= len(geoms):
            continue
        g = geoms[gi]
        nv = len(g["positions"])
        if nv == 0:
            continue
        wmat = frames[fi]["world_mat"] if 0 <= fi < len(frames) else np.eye(4, dtype=np.float64)
        rot, trans = wmat[:3, :3], wmat[3, :3]
        pos_list.append((g["positions"].astype(np.float64) @ rot + trans).astype(np.float32))
        if g["has_normals"] and g["normals"] is not None:
            n_gta = g["normals"].astype(np.float64) @ rot
            n_ue = np.empty_like(n_gta, dtype=np.float32)
            n_ue[:, 0] = n_gta[:, 0]
            n_ue[:, 1] = -n_gta[:, 1]
            n_ue[:, 2] = n_gta[:, 2]
            norm_list.append(n_ue)
        else:
            all_have_norms = False
        for _mi, tris in g["splits"]:
            for v0, v1, v2 in tris:
                if 0 <= v0 < nv and 0 <= v1 < nv and 0 <= v2 < nv:
                    idx_list.extend((v0 + v_base, v1 + v_base, v2 + v_base))
        v_base += nv
    if not pos_list or not idx_list:
        return None
    pos_gta = np.concatenate(pos_list, axis=0)
    pos_ue = np.empty_like(pos_gta, dtype=np.float32)
    pos_ue[:, 0] = pos_gta[:, 0] * 100.0
    pos_ue[:, 1] = -pos_gta[:, 1] * 100.0
    pos_ue[:, 2] = pos_gta[:, 2] * 100.0
    idx_all = np.array(idx_list, dtype=np.uint32)
    existing_n = np.concatenate(norm_list, axis=0) if (all_have_norms and norm_list) else None
    n_ue_all = ev.compute_ue4_normals(pos_ue, idx_all, existing_n)
    # write_static_fbx exports (v0, v1, v2) in UE LH-CW; outward face normal = (p2 - p0) x (p1 - p0)
    tris = idx_all.reshape(-1, 3)
    fn = np.cross(pos_ue[tris[:, 2]] - pos_ue[tris[:, 0]], pos_ue[tris[:, 1]] - pos_ue[tris[:, 0]])
    valid = np.linalg.norm(fn, axis=1) > 1e-6
    if not np.any(valid):
        return 100.0
    vn = n_ue_all[tris[:, 0]] + n_ue_all[tris[:, 1]] + n_ue_all[tris[:, 2]]
    dots = np.sum(fn[valid] * vn[valid], axis=1)
    return 100.0 * float(np.mean(dots > 0.0))


def main() -> None:
    t0 = time.time()
    ap = argparse.ArgumentParser(description="Verify sampde_vanilla_fallback_P.pak and .dat 1-by-1.")
    ap.add_argument("--pak", type=Path, required=True)
    ap.add_argument("--dat", type=Path, required=True)
    ap.add_argument(
        "--manifest",
        type=Path,
        default=Path("/home/sway/Documents/sampde/.dev/scratch/vanilla_missing_manifest.json"),
    )
    ap.add_argument(
        "--repak",
        type=Path,
        default=Path("/home/sway/Documents/sampde/.dev/tools/bin/repak"),
    )
    ap.add_argument("--fbx-dir", type=Path, default=None, help="Optional staged FBX dir to cross-check artist-normal foliage cards")
    ap.add_argument(
        "--gta-sa",
        type=Path,
        default=Path("/home/sway/Documents/sampde/gtasanrip/GTA San Andreas RIP"),
        help="Optional classic GTA SA dir to cross-check artist-normal foliage cards when FBX is absent",
    )
    ap.add_argument("--expect-skeletal-count", type=int, default=None, help="Expected count of kind=3 ObjectShadow records (auto-detected from manifest if omitted)")
    ap.add_argument("--report", type=Path, default=None)
    args = ap.parse_args()

    manifest = json.loads(args.manifest.read_text(encoding="utf-8"))
    expected_by_id = {int(m["id"]): m for m in manifest["models"]}
    expected_kind3_ids = {
        int(m["id"])
        for m in manifest["models"]
        if m.get("section") == "object_shadow" or int(m.get("kind", -1)) == 3
    }
    expected_kind3_count = (
        args.expect_skeletal_count if args.expect_skeletal_count is not None else len(expected_kind3_ids)
    )
    active_spot_ids = list(SPOT_CHECK_IDS) + (list(SKELETAL_SPOT_CHECK_IDS) if expected_kind3_count > 0 else [])

    # 1. Verify sidecar .dat (SMDT v1)
    dat_bytes = args.dat.read_bytes()
    magic, version, model_cnt, anim_cnt, col_off, col_sz = struct.unpack_from("<IIIIQQ", dat_bytes, 0)
    assert magic == SMDT_MAGIC, f"Bad SMDT magic: {hex(magic)}"
    assert version == 1, f"Bad SMDT version: {version}"

    sidecar_by_id: dict[int, dict] = {}
    for i in range(model_cnt):
        o = 32 + i * 152
        mid, kind, _pad, ide_flags, draw_dist, dff_b, anim_b, ue_b = struct.unpack_from("<iB3sIf24s16s96s", dat_bytes, o)
        sidecar_by_id[mid] = {
            "id": mid,
            "kind": kind,
            "ide_flags": ide_flags,
            "draw_dist": draw_dist,
            "dff": dff_b.split(b"\x00", 1)[0].decode("utf-8", errors="replace"),
            "anim": anim_b.split(b"\x00", 1)[0].decode("utf-8", errors="replace"),
            "ue_path": ue_b.split(b"\x00", 1)[0].decode("utf-8", errors="replace"),
        }

    # Count COL chunks inside embedded COL blob
    col_blob = dat_bytes[col_off : col_off + col_sz]
    col_chunks = 0
    cp = 0
    while cp + 8 <= len(col_blob):
        if col_blob[cp : cp + 4] not in (b"COLL", b"COL2", b"COL3", b"COL4"):
            break
        (csz,) = struct.unpack_from("<I", col_blob, cp + 4)
        col_chunks += 1
        cp += csz + 8

    missing_sidecar_ids = sorted(set(expected_by_id) - set(sidecar_by_id))
    extra_sidecar_ids = sorted(set(sidecar_by_id) - set(expected_by_id))
    actual_kind3_ids = sorted(mid for mid, sc in sidecar_by_id.items() if sc["kind"] == 3)
    actual_non_kind3_count = sum(1 for sc in sidecar_by_id.values() if sc["kind"] != 3)
    kind3_mismatch = len(actual_kind3_ids) != expected_kind3_count

    # 2. Unpack .pak to temp dir and verify every asset
    with tempfile.TemporaryDirectory(prefix="verify_vanilla_") as td:
        tdir = Path(td)
        subprocess.run([str(args.repak), "unpack", str(args.pak), "-o", str(tdir)], check=True, stdout=subprocess.DEVNULL)

        content_root = tdir / "Gameface" / "Content"
        all_uassets = sorted(content_root.rglob("*.uasset"))
        pkg_set: set[str] = set()
        for ua in all_uassets:
            rel = ua.relative_to(content_root).with_suffix("")
            pkg_set.add("/Game/" + rel.as_posix())

        # Dependency check across ALL cooked .uasset files
        missing_deps: list[tuple[str, str]] = []
        for ua in all_uassets:
            rel_pkg = "/Game/" + ua.relative_to(content_root).with_suffix("").as_posix()
            for ref in parse_uasset_vanilla_refs(ua):
                if ref not in pkg_set:
                    missing_deps.append((rel_pkg, ref))

        # 1-by-1 verification across all 5,282 models
        missing_uassets: list[int] = []
        parse_failures: list[tuple[int, str]] = []
        nan_bounds: list[int] = []
        inverted_models: list[tuple[int, str, float]] = []
        spot_results: list[dict] = []
        outward_pcts: list[float] = []
        total_verts = 0
        total_tris = 0

        img_cache: dict[str, dict] | None = None
        for mid in sorted(expected_by_id):
            sc = sidecar_by_id.get(mid)
            if not sc:
                missing_uassets.append(mid)
                continue
            pkg_path = sc["ue_path"].split(".", 1)[0]
            rel_sub = pkg_path[len("/Game/") :]
            ua = content_root / (rel_sub + ".uasset")
            ue = content_root / (rel_sub + ".uexp")
            if not ua.exists() or not ue.exists():
                missing_uassets.append(mid)
                continue
            info = inspect_cooked_static_mesh(ue)
            if not info["parsed"]:
                parse_failures.append((mid, info.get("reason", "unknown")))
                continue
            if not info["finite"]:
                nan_bounds.append(mid)
            if info["inverted"]:
                src_pct: float | None = None
                if args.fbx_dir is not None:
                    clean_dff = re.sub(r"[^A-Za-z0-9_]", "_", sc["dff"].strip())
                    if not clean_dff or clean_dff[0].isdigit():
                        clean_dff = "M_" + clean_dff
                    src_pct = compute_fbx_source_outward_pct(args.fbx_dir / f"{mid}_{clean_dff}.fbx")
                if src_pct is None and args.gta_sa is not None and (args.gta_sa / "models" / "gta3.img").exists():
                    if img_cache is None:
                        import sys

                        sdir = str(Path(__file__).resolve().parent)
                        if sdir not in sys.path:
                            sys.path.insert(0, sdir)
                        import extract_vanilla as ev

                        img_cache = {
                            "gta3.img": ev.unpack_img_index(args.gta_sa / "models" / "gta3.img"),
                            "gta_int.img": ev.unpack_img_index(args.gta_sa / "models" / "gta_int.img"),
                        }
                    dff_key = sc["dff"].lower() + ".dff"
                    loc = img_cache["gta3.img"].get(dff_key) or img_cache["gta_int.img"].get(dff_key)
                    if loc is not None:
                        with open(loc[0], "rb") as fh:
                            fh.seek(loc[1])
                            src_pct = compute_dff_source_outward_pct(fh.read(loc[2]))
                # Artist-authored foliage/card normals (e.g. +Z grass cards) match source DFF/FBX within 5%
                # (or within 15% when the source mesh itself is a <=50% crossed foliage card subject to int8 tangent quantization).
                tol = 15.0 if (src_pct is not None and src_pct <= 50.0) else 5.0
                if src_pct is not None and abs(info["outward_pct"] - src_pct) <= tol:
                    info["inverted"] = False
            if info["inverted"]:
                inverted_models.append((mid, sc["dff"], info["outward_pct"]))
            outward_pcts.append(info["outward_pct"])
            total_verts += info["verts"]
            total_tris += info["tris"]

            if mid in active_spot_ids:
                spot_results.append(
                    {
                        "id": mid,
                        "kind": sc["kind"],
                        "dff": sc["dff"],
                        "ue_path": sc["ue_path"],
                        "verts": info["verts"],
                        "tris": info["tris"],
                        "finite": info["finite"],
                        "outward_pct": info["outward_pct"],
                        "pass": (info["finite"] and not info["inverted"] and info["verts"] > 0),
                    }
                )

    dt = time.time() - t0
    pak_mb = args.pak.stat().st_size / (1024 * 1024)
    dat_kb = args.dat.stat().st_size / 1024
    passed_models = len(expected_by_id) - len(missing_uassets) - len(parse_failures) - len(nan_bounds) - len(inverted_models)
    spot_pass = sum(1 for r in spot_results if r["pass"])

    print(
        f"Verified in {dt:.1f}s: {passed_models}/{len(expected_by_id)} PASS | "
        f"pak={pak_mb:.2f} MB ({len(all_uassets)} uassets) | dat={dat_kb:.1f} KB ({model_cnt} models: "
        f"{actual_non_kind3_count} vanilla + {len(actual_kind3_ids)}/{expected_kind3_count} kind=3, {col_chunks} COL3={col_sz}B) | "
        f"missing_uassets={len(missing_uassets)} parse_fail={len(parse_failures)} nan_bounds={len(nan_bounds)} "
        f"inverted={len(inverted_models)} missing_deps={len(missing_deps)} spot_check={spot_pass}/{len(active_spot_ids)}"
    )

    if args.report:
        lines = [
            "# Offline 1-by-1 Verification: Vanilla Fallback Pack (`sampde_vanilla_fallback_P.pak` + `sampde_vanilla_fallback.dat`)",
            "",
            f"- **PAK:** `{args.pak.name}` — `{args.pak.stat().st_size:,}` bytes (`{pak_mb:.2f} MB`), `{len(all_uassets):,}` cooked `.uasset` packages",
            f"- **Sidecar DAT:** `{args.dat.name}` — `{args.dat.stat().st_size:,}` bytes (`{dat_kb:.1f} KB`), `SMDT` v{version}, `{model_cnt:,}` models, `{anim_cnt}` IFPs, `{col_chunks}` COL3 blocks (`{col_sz:,}` B)",
            f"- **1-by-1 Pass Rate:** **{passed_models} / {len(expected_by_id)}** (`{100.0 * passed_models / max(1, len(expected_by_id)):.2f}%`)",
            f"- **Sidecar ID diff:** missing=`{len(missing_sidecar_ids)}`, extra=`{len(extra_sidecar_ids)}`",
            f"- **Missing Mesh `.uasset`/`.uexp`:** `{len(missing_uassets)}`",
            f"- **Cooked StaticMesh parse failures:** `{len(parse_failures)}`",
            f"- **NaN/Inf bounds:** `{len(nan_bounds)}`",
            f"- **Inverted models (LH-CW outward check):** `{len(inverted_models)}` (avg outward face-normal agreement: `{np.mean(outward_pcts) if outward_pcts else 0:.2f}%`)",
            f"- **Missing `/Game/SampDE/Vanilla/...` package dependencies (across all `{len(all_uassets):,}` `.uasset`s):** `{len(missing_deps)}`",
            f"- **Cooked LOD0 Geometry Totals:** `{total_verts:,}` vertices, `{total_tris:,}` triangles",
            f"- **Spot-Check IDs (`{len(active_spot_ids)}` requested):** **{spot_pass} / {len(active_spot_ids)} PASS**",
            "",
            f"## {len(active_spot_ids)} Spot-Check Models",
            "",
            "| ID | DFF | Cooked Asset | LOD0 Verts | LOD0 Tris | Finite Bounds | Outward LH-CW | Status |",
            "| ---: | :--- | :--- | ---: | ---: | :---: | ---: | :---: |",
        ]
        for r in sorted(spot_results, key=lambda x: x["id"]):
            lines.append(
                f"| {r['id']} | `{r['dff']}` | `{r['ue_path'].split('/')[-1]}` | {r['verts']} | {r['tris']} | "
                f"{'Yes' if r['finite'] else 'NO'} | {r['outward_pct']:.1f}% | {'PASS' if r['pass'] else 'FAIL'} |"
            )
        if inverted_models:
            lines.extend(["", "## Inverted Models (first 20)"])
            for mid, dff, pct in inverted_models[:20]:
                lines.append(f"- `{mid}` (`{dff}`): outward={pct:.1f}%")
        if missing_deps:
            lines.extend(["", "## Missing Dependencies (first 20)"])
            for pkg, ref in missing_deps[:20]:
                lines.append(f"- `{pkg}` -> `{ref}`")
        args.report.parent.mkdir(parents=True, exist_ok=True)
        args.report.write_text("\n".join(lines) + "\n", encoding="utf-8")

    # Regression guard: key foliage/cutout materials must cook as _b1 (BLEND_MASKED), never _b2.
    foliage_b2_prefixes = (
        "MI_sm_redwood_branch_",
        "MI_tree19mi_",
        "MI_sm_pinetreebit_",
        "MI_kbtree4_test_",
        "MI_kb_ivy2_256_",
        "MI_oak2b_",
    )
    bad_foliage_b2 = [
        p.stem
        for p in all_uassets
        if "/Materials/" in str(p)
        and any(p.stem.startswith(pref) for pref in foliage_b2_prefixes)
        and p.stem.endswith("_b2")
    ]
    if bad_foliage_b2:
        print(f"FAIL: foliage/cutout materials cooked as _b2 instead of _b1: {bad_foliage_b2[:10]}")

    if (
        missing_sidecar_ids
        or extra_sidecar_ids
        or kind3_mismatch
        or missing_uassets
        or parse_failures
        or nan_bounds
        or inverted_models
        or missing_deps
        or bad_foliage_b2
        or spot_pass != len(active_spot_ids)
    ):
        raise SystemExit(1)


if __name__ == "__main__":
    main()
