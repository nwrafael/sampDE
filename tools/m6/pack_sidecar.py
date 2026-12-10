#!/usr/bin/env python3
# SPDX-License-Identifier: MPL-2.0
"""Packs samp_ide.col, *.ifp, and cooked model metadata into sampde_models.dat."""

import argparse
import json
import struct
from pathlib import Path

MAGIC = 0x54444D53  # "SMDT"
VERSION = 1
KIND_MAP = {"objs": 0, "anim": 1, "peds": 2}


def fixed_str(s: str, n: int) -> bytes:
    raw = (s or "").encode("utf-8", errors="ignore")[: n - 1]
    return raw + b"\x00" * (n - len(raw))


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--custom-models", type=Path, default=None)
    ap.add_argument("--manifest", type=Path, default=None, help="Standalone manifest JSON (e.g. vanilla_missing_manifest.json)")
    ap.add_argument("--col-bin", type=Path, default=None, help="Optional raw COL3 binary blob to embed")
    ap.add_argument("--plan", required=True, type=Path)
    ap.add_argument("--out", required=True, type=Path)
    args = ap.parse_args()

    if args.manifest is not None:
        manifest = json.loads(args.manifest.read_text(encoding="utf-8"))
        col_bytes = args.col_bin.read_bytes() if (args.col_bin and args.col_bin.exists()) else b""
        ifp_files = []
    elif args.custom_models is not None:
        manifest = json.loads((args.custom_models / "manifest.json").read_text(encoding="utf-8"))
        col_bytes = (args.custom_models / "collisions" / "samp_ide.col").read_bytes()
        ifp_files = sorted((args.custom_models / "anims").glob("*.ifp"))
    else:
        raise SystemExit("Either --custom-models or --manifest must be provided")

    plan = json.loads(args.plan.read_text(encoding="utf-8"))
    cooked_by_id = {m["id"]: m for m in plan["meshes"]}

    # Emit records for all IDE models present in the cook plan
    ide_by_id = {m["id"]: m for m in manifest["models"] if m["id"] >= 0}
    records = []
    for mid in sorted(cooked_by_id):
        info = ide_by_id[mid]
        cm = cooked_by_id[mid]
        obj_path = f"{cm['package_path']}.{cm['asset_name']}"
        records.append(
            struct.pack(
                "<iB3sIf24s16s96s",
                mid,
                KIND_MAP.get(info["section"], 0),
                b"\x00\x00\x00",
                int(info.get("ide_flags", 0)),
                float(info.get("draw_dist", 100.0)),
                fixed_str(info["dff"], 24),
                fixed_str(info.get("anim") or "", 16),
                fixed_str(obj_path, 96),
            )
        )

    hdr_size = 32
    rec_table_size = len(records) * 152
    anim_table_size = len(ifp_files) * 48
    blob_start = hdr_size + rec_table_size + anim_table_size

    col_offset = blob_start
    col_size = len(col_bytes)
    cur = col_offset + col_size

    anim_entries = []
    anim_blobs = []
    for p in ifp_files:
        data = p.read_bytes()
        anim_entries.append(struct.pack("<32sQQ", fixed_str(p.stem, 32), cur, len(data)))
        anim_blobs.append(data)
        cur += len(data)

    header = struct.pack("<IIIIQQ", MAGIC, VERSION, len(records), len(ifp_files), col_offset, col_size)
    args.out.parent.mkdir(parents=True, exist_ok=True)
    with open(args.out, "wb") as f:
        f.write(header)
        for r in records:
            f.write(r)
        for a in anim_entries:
            f.write(a)
        f.write(col_bytes)
        for b in anim_blobs:
            f.write(b)

    print(f"Wrote {args.out} ({cur} bytes): {len(records)} models, {len(ifp_files)} ifps, col={col_size}B")


if __name__ == "__main__":
    main()
