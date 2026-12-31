#!/usr/bin/env python3
# SPDX-License-Identifier: MPL-2.0
"""Extracts missing vanilla GTA SA models directly from classic IMG archives into UE 4.26 FBX/PNG cook plans."""

import argparse
import hashlib
import json
import re
import struct
import subprocess
import time
from pathlib import Path

import numpy as np
from PIL import Image

DEFAULT_DE_PAK = Path(
    "/mnt/Games/gta-trilogy/GTA - The Trilogy - DE/"
    "GTA San Andreas - The Definitive Edition/Gameface/Content/Paks/pakchunk0-WindowsNoEditor.pak"
)
DEFAULT_REPAK = Path("/home/sway/Documents/sampde/.dev/tools/bin/repak")

BLEND_OPAQUE = 0
BLEND_MASKED = 1
BLEND_TRANSLUCENT = 2
BLEND_ADDITIVE = 3

PF_DXT1 = 1
PF_DXT3 = 2
PF_BGRA8 = 3

CONTENT_ROOT = "/Game/SampDE/Vanilla"

PARENT_MAP = {
    (0, False): "/Game/Common/Materials/MI_Env_Base",
    (0, True): "/Game/Common/Materials/MI_Env_2sided_Base",
    (1, False): "/Game/Common/Materials/MI_Env_Masked_Base",
    (1, True): "/Game/Common/Materials/MI_Env_Masked_Base",
    (2, False): "/Game/Common/Materials/MI_Env_Trans_Base",
    (2, True): "/Game/Common/Materials/MI_Env_Trans_Base",
    (3, False): "/Game/Common/Materials/MI_Emissive_Additive_Base",
    (3, True): "/Game/Common/Materials/MI_Emissive_Additive_Base",
}


def sanitize_name(name: str) -> str:
    s = re.sub(r"[^A-Za-z0-9_]", "_", name.strip())
    if not s or s[0].isdigit():
        s = "M_" + s
    return s


def unpack_img_index(path: Path) -> dict[str, tuple[Path, int, int, str]]:
    if not path.exists():
        return {}
    with open(path, "rb") as f:
        hdr = f.read(8)
        if len(hdr) < 8 or hdr[:4] != b"VER2":
            return {}
        (cnt,) = struct.unpack_from("<I", hdr, 4)
        tbl = f.read(cnt * 32)
    out: dict[str, tuple[Path, int, int, str]] = {}
    for i in range(cnt):
        off, sz1, sz2, nb = struct.unpack_from("<IHH24s", tbl, i * 32)
        orig = nb.split(b"\x00", 1)[0].decode("ascii", errors="replace")
        out[orig.lower()] = (path, off * 2048, (sz1 if sz1 else sz2) * 2048, orig)
    return out


class ImgReader:
    """Keeps open file handles for fast random reads from IMG archives and standalone files."""

    def __init__(self) -> None:
        self._handles: dict[Path, object] = {}

    def read(self, entry: tuple[Path, int, int, str]) -> bytes:
        path, off, sz, _ = entry
        fh = self._handles.get(path)
        if fh is None:
            fh = open(path, "rb")
            self._handles[path] = fh
        fh.seek(off)
        return fh.read(sz)

    def close(self) -> None:
        for fh in self._handles.values():
            fh.close()
        self._handles.clear()


def build_dds(width: int, height: int, pf: int, mips: list[bytes]) -> bytes:
    flags = 0x1 | 0x2 | 0x4 | 0x1000
    caps = 0x1000
    if len(mips) > 1:
        flags |= 0x20000
        caps |= 0x8 | 0x400000
    if pf in (PF_DXT1, PF_DXT3):
        flags |= 0x80000
        pitch_or_linear = len(mips[0])
        ddspf = struct.pack("<II4sIIIII", 32, 0x4, b"DXT1" if pf == PF_DXT1 else b"DXT3", 0, 0, 0, 0, 0)
    else:
        flags |= 0x8
        pitch_or_linear = width * 4
        ddspf = struct.pack(
            "<II4sIIIII", 32, 0x41, b"\x00\x00\x00\x00", 32, 0x00FF0000, 0x0000FF00, 0x000000FF, 0xFF000000
        )
    header = struct.pack(
        "<4sIIIIIII44s32sIIIII",
        b"DDS ",
        124,
        flags,
        height,
        width,
        pitch_or_linear,
        0,
        max(1, len(mips)),
        b"\x00" * 44,
        ddspf,
        caps,
        0,
        0,
        0,
        0,
    )
    return header + b"".join(mips)


def scan_txd_names(buf: bytes) -> list[str]:
    """Fast header-only scan of texture names inside a RenderWare TXD without decoding pixels."""
    names: list[str] = []
    if len(buf) < 12:
        return names
    cid, csz, _ = struct.unpack_from("<III", buf, 0)
    if cid != 0x16:
        return names
    q = 12
    end = min(len(buf), 12 + csz)
    while q + 12 <= end:
        scid, scsz, _ = struct.unpack_from("<III", buf, q)
        if q + 12 + scsz > len(buf):
            break
        if scid == 0x15 and scsz >= 52:
            tname = buf[q + 24 + 8 : q + 24 + 40].split(b"\x00", 1)[0].decode("ascii", errors="replace").strip()
            if tname:
                names.append(tname.lower())
        q += 12 + scsz
    return names


def classify_texture_alpha(alpha_np: np.ndarray, is_dxt1_opaque: bool = False) -> int:
    """Classifies a decoded 8-bit alpha channel into BLEND_OPAQUE / BLEND_MASKED / BLEND_TRANSLUCENT.

    Classic GTA SA DXT3/BGRA8 foliage, tree, bush, ivy, fence, grate, and decal cutout textures
    have anti-aliased edges (5-35% mid-alpha pixels) alongside a transparent cutout background
    (A <= 16) and solid foreground (A >= 128). Those must cook as BLEND_MASKED (MI_Env_Masked_Base:
    alpha-test cutout, TwoSided, LightBothSides, depth write) rather than BLEND_TRANSLUCENT
    (MI_Env_Trans_Base, which renders A==0 cutout cards as opaque black slabs in GTA SA DE).
    Genuine uniform semi-transparent textures (glass, water, laser/light beams) have negligible
    A <= 16 cutout background (< 2%) or remain faint (< 128 max alpha) and stay BLEND_TRANSLUCENT.
    """
    amin = int(alpha_np.min())
    if amin >= 250 or is_dxt1_opaque:
        return BLEND_OPAQUE
    binary_ratio = float(np.mean((alpha_np <= 16) | (alpha_np >= 240)))
    if binary_ratio >= 0.96:
        return BLEND_MASKED
    pct_zero = float(np.mean(alpha_np <= 16))
    amax = int(alpha_np.max())
    if pct_zero >= 0.02 and amax >= 128:
        return BLEND_MASKED
    return BLEND_TRANSLUCENT


def parse_txd(buf: bytes) -> dict[str, dict]:
    """Parses a RenderWare D3D9 TXD into decoded RGBA PIL Image + DDS bytes + alpha classification."""
    out: dict[str, dict] = {}
    if len(buf) < 12:
        return out
    cid, csz, _ = struct.unpack_from("<III", buf, 0)
    if cid != 0x16:
        return out
    q = 12
    end = min(len(buf), 12 + csz)
    while q + 12 <= end:
        scid, scsz, _ = struct.unpack_from("<III", buf, q)
        if q + 12 + scsz > len(buf):
            break
        if scid == 0x15:
            sb = buf[q + 12 : q + 12 + scsz]
            (_, stsz, _) = struct.unpack_from("<III", sb, 0)
            st = sb[12 : 12 + stsz]
            tname = st[8:40].split(b"\x00", 1)[0].decode("ascii", errors="replace").strip()
            mname = st[40:72].split(b"\x00", 1)[0].decode("ascii", errors="replace").strip()
            rfmt, d3dfmt, w, h, _depth, mip_cnt, _, comp = struct.unpack_from("<IIHHBBBB", st, 72)
            p = 88
            if rfmt & 0x2000:
                p += 1024
            elif rfmt & 0x4000:
                p += 64

            fourcc = struct.pack("<I", d3dfmt)
            if fourcc == b"DXT1" or (d3dfmt not in (21, 22) and comp == 8):
                pf = PF_DXT1
            elif fourcc == b"DXT3" or (d3dfmt not in (21, 22) and comp == 9):
                pf = PF_DXT3
            else:
                pf = PF_BGRA8

            mips: list[bytes] = []
            for _ in range(max(1, mip_cnt)):
                if p + 4 > len(st):
                    break
                (msz,) = struct.unpack_from("<I", st, p)
                p += 4
                if p + msz > len(st) or msz == 0:
                    break
                mraw = st[p : p + msz]
                p += msz
                if pf == PF_BGRA8 and d3dfmt == 22:
                    arr = bytearray(mraw)
                    arr[3::4] = b"\xff" * (len(arr) // 4)
                    mraw = bytes(arr)
                mips.append(mraw)

            if not mips or w == 0 or h == 0:
                q += 12 + scsz
                continue

            if pf == PF_DXT1:
                img = Image.frombytes("RGBA", (w, h), mips[0], "bcn", 1)
            elif pf == PF_DXT3:
                img = Image.frombytes("RGBA", (w, h), mips[0], "bcn", 2)
            else:
                arr = np.frombuffer(mips[0], dtype=np.uint8).reshape((h, w, 4))
                rgba = arr[:, :, [2, 1, 0, 3]].copy()
                img = Image.fromarray(rgba, "RGBA")

            alpha_np = np.array(img.getchannel("A"), dtype=np.uint8)
            is_dxt1_opaque = pf == PF_DXT1 and (rfmt & 0xF00) == 0x200 and not mname
            alpha_mode = classify_texture_alpha(alpha_np, is_dxt1_opaque=is_dxt1_opaque)

            dds_bytes = build_dds(w, h, pf, mips)
            sha1 = hashlib.sha1(dds_bytes).hexdigest()
            out[tname.lower()] = {
                "name": tname,
                "mask": mname,
                "width": w,
                "height": h,
                "alpha_mode": alpha_mode,
                "sha1": sha1,
                "img": img,
            }
        q += 12 + scsz
    return out


def rw_unpack_version(libid: int) -> int:
    if libid & 0xFFFF0000:
        return (((libid >> 14) & 0x3FF00) + 0x30000) | ((libid >> 16) & 0x3F)
    return libid


def parse_material(mbody: bytes) -> dict:
    (_, stsz, _) = struct.unpack_from("<III", mbody, 0)
    st = mbody[12 : 12 + stsz]
    _, r, g, b, a, _, textured, ambient, specular, diffuse = struct.unpack_from("<I4BII3f", st, 0)
    tex_name = ""
    mask_name = ""
    q = 12 + stsz
    while q + 12 <= len(mbody):
        cid, csz, _ = struct.unpack_from("<III", mbody, q)
        sub = mbody[q + 12 : q + 12 + csz]
        if cid == 0x06 and textured:
            sq = 0
            strs = []
            while sq + 12 <= len(sub):
                scid, scsz, _ = struct.unpack_from("<III", sub, sq)
                if scid == 0x02:
                    strs.append(sub[sq + 12 : sq + 12 + scsz].split(b"\x00", 1)[0].decode("ascii", errors="replace").strip())
                sq += 12 + scsz
            if strs:
                tex_name = strs[0]
            if len(strs) > 1:
                mask_name = strs[1]
        q += 12 + csz
    return {
        "color": (r, g, b, a),
        "ambient": float(ambient),
        "specular": float(specular),
        "diffuse": float(diffuse),
        "texture": tex_name,
        "mask": mask_name,
    }


def parse_geometry(gbody: bytes, gcver: int) -> dict:
    ver = rw_unpack_version(gcver)
    (_, stsz, _) = struct.unpack_from("<III", gbody, 0)
    st = gbody[12 : 12 + stsz]
    fmt, ntri, nvert, _ = struct.unpack_from("<IIII", st, 0)
    p = 16
    if ver < 0x34000:
        p += 12

    color_day = np.full((nvert, 4), 255, dtype=np.uint8)
    uv0 = np.zeros((nvert, 2), dtype=np.float32)
    raw_tris: list[tuple[int, int, int, int]] = []

    if not (fmt & 0x01000000):
        if fmt & 0x08:
            color_day = np.frombuffer(st, dtype=np.uint8, count=nvert * 4, offset=p).reshape((nvert, 4)).copy()
            p += nvert * 4
        ntc = (fmt >> 16) & 0xFF
        if ntc == 0:
            ntc = (1 if (fmt & 0x04) else 0) + (1 if (fmt & 0x80) else 0)
        if ntc >= 1:
            uv0 = np.frombuffer(st, dtype=np.float32, count=nvert * 2, offset=p).reshape((nvert, 2)).copy()
        p += nvert * 8 * ntc
        for t in range(ntri):
            v2, v1, mat_id, v3 = struct.unpack_from("<4H", st, p + t * 8)
            raw_tris.append((v1, v2, v3, mat_id))
        p += ntri * 8

    _, _, _, _, has_pos, has_norm = struct.unpack_from("<4fII", st, p)
    p += 24
    if has_pos and nvert > 0:
        positions = np.frombuffer(st, dtype=np.float32, count=nvert * 3, offset=p).reshape((nvert, 3)).copy()
        p += nvert * 12
    else:
        positions = np.zeros((nvert, 3), dtype=np.float32)

    if (has_norm or (fmt & 0x10)) and nvert > 0 and p + nvert * 12 <= len(st):
        normals = np.frombuffer(st, dtype=np.float32, count=nvert * 3, offset=p).reshape((nvert, 3)).copy()
        has_normals = True
    else:
        normals = None
        has_normals = False

    materials: list[dict] = []
    binmesh_splits: list[tuple[int, list[tuple[int, int, int]]]] | None = None

    q = 12 + stsz
    while q + 12 <= len(gbody):
        cid, csz, _ = struct.unpack_from("<III", gbody, q)
        sub = gbody[q + 12 : q + 12 + csz]
        if cid == 0x08:
            (_, mstsz, _) = struct.unpack_from("<III", sub, 0)
            mq = 12 + mstsz
            while mq + 12 <= len(sub):
                mcid, mcsz, _ = struct.unpack_from("<III", sub, mq)
                if mcid == 0x07:
                    materials.append(parse_material(sub[mq + 12 : mq + 12 + mcsz]))
                mq += 12 + mcsz
        elif cid == 0x03:
            eq = 0
            while eq + 12 <= len(sub):
                xcid, xcsz, _ = struct.unpack_from("<III", sub, eq)
                xb = sub[eq + 12 : eq + 12 + xcsz]
                if xcid == 0x050E and len(xb) >= 12:
                    bflags, nmesh, _ = struct.unpack_from("<III", xb, 0)
                    bp = 12
                    splits = []
                    for _ in range(nmesh):
                        icnt, mat_idx = struct.unpack_from("<II", xb, bp)
                        bp += 8
                        idxs = struct.unpack_from(f"<{icnt}I", xb, bp)
                        bp += icnt * 4
                        tris = []
                        if bflags & 1:
                            for k in range(icnt - 2):
                                a, b, c = idxs[k], idxs[k + 1], idxs[k + 2]
                                if a == b or b == c or a == c:
                                    continue
                                tris.append((a, b, c) if (k % 2 == 0) else (a, c, b))
                        else:
                            for k in range(0, icnt - 2, 3):
                                a, b, c = idxs[k], idxs[k + 1], idxs[k + 2]
                                if a == b or b == c or a == c:
                                    continue
                                tris.append((a, b, c))
                        if tris:
                            splits.append((mat_idx, tris))
                    if splits:
                        binmesh_splits = splits
                eq += 12 + xcsz
        q += 12 + csz

    if binmesh_splits is None:
        by_mat: dict[int, list[tuple[int, int, int]]] = {}
        for v1, v2, v3, mid in raw_tris:
            if v1 != v2 and v2 != v3 and v1 != v3:
                by_mat.setdefault(mid, []).append((v1, v2, v3))
        binmesh_splits = sorted(by_mat.items(), key=lambda x: x[0])

    return {
        "positions": positions,
        "normals": normals,
        "has_normals": has_normals,
        "uv0": uv0,
        "color_day": color_day,
        "materials": materials,
        "splits": binmesh_splits,
    }


def parse_dff(buf: bytes) -> dict:
    top_q = 0
    clump_off = -1
    clump_sz = 0
    while top_q + 12 <= len(buf):
        tcid, tcsz, _ = struct.unpack_from("<III", buf, top_q)
        if tcid == 0x10:
            clump_off = top_q + 12
            clump_sz = tcsz
            break
        if tcsz == 0 and tcid == 0:
            break
        top_q += 12 + tcsz
    if clump_off < 0:
        raise ValueError("No RpClump (0x10) found in DFF")

    frames: list[dict] = []
    geoms: list[dict] = []
    atomics: list[tuple[int, int, int]] = []

    q = clump_off
    end = min(len(buf), clump_off + clump_sz)
    while q + 12 <= end:
        scid, scsz, _scver = struct.unpack_from("<III", buf, q)
        sub = buf[q + 12 : q + 12 + scsz]
        if scid == 0x0E:
            (_, stsz, _) = struct.unpack_from("<III", sub, 0)
            st = sub[12 : 12 + stsz]
            (nf,) = struct.unpack_from("<I", st, 0)
            for i in range(nf):
                vals = struct.unpack_from("<12fiI", st, 4 + i * 56)
                mat = np.eye(4, dtype=np.float64)
                mat[0, :3] = vals[0:3]
                mat[1, :3] = vals[3:6]
                mat[2, :3] = vals[6:9]
                mat[3, :3] = vals[9:12]
                frames.append({"local_mat": mat, "parent": vals[12], "name": ""})
            fq = 12 + stsz
            fidx = 0
            while fq + 12 <= len(sub) and fidx < nf:
                ecid, ecsz, _ = struct.unpack_from("<III", sub, fq)
                if ecid == 0x03:
                    ext = sub[fq + 12 : fq + 12 + ecsz]
                    eq = 0
                    while eq + 12 <= len(ext):
                        xcid, xcsz, _ = struct.unpack_from("<III", ext, eq)
                        if xcid == 0x0253F2FE:
                            frames[fidx]["name"] = (
                                ext[eq + 12 : eq + 12 + xcsz].split(b"\x00", 1)[0].decode("ascii", errors="replace")
                            )
                        eq += 12 + xcsz
                    fidx += 1
                fq += 12 + ecsz
        elif scid == 0x1A:
            (_, gstsz, _) = struct.unpack_from("<III", sub, 0)
            gq = 12 + gstsz
            while gq + 12 <= len(sub):
                gcid, gcsz, gcver = struct.unpack_from("<III", sub, gq)
                if gcid == 0x0F:
                    geoms.append(parse_geometry(sub[gq + 12 : gq + 12 + gcsz], gcver))
                gq += 12 + gcsz
        elif scid == 0x14:
            (_, _astsz, _) = struct.unpack_from("<III", sub, 0)
            fi, gi, aflg, _ = struct.unpack_from("<IIII", sub, 12)
            atomics.append((fi, gi, aflg))
        q += 12 + scsz

    for i, fr in enumerate(frames):
        par = fr["parent"]
        if 0 <= par < i:
            fr["world_mat"] = fr["local_mat"] @ frames[par]["world_mat"]
        else:
            fr["world_mat"] = fr["local_mat"].copy()

    return {"frames": frames, "geoms": geoms, "atomics": atomics}


def compute_ue4_normals(
    pos_ue: np.ndarray, indices: np.ndarray, existing_normals_ue: np.ndarray | None
) -> np.ndarray:
    nvert = len(pos_ue)
    if nvert == 0:
        return np.zeros((0, 3), dtype=np.float32)

    if existing_normals_ue is not None:
        norms = existing_normals_ue.astype(np.float64, copy=True)
    else:
        tris = indices.reshape((-1, 3))
        p0 = pos_ue[tris[:, 0]]
        p1 = pos_ue[tris[:, 1]]
        p2 = pos_ue[tris[:, 2]]
        # Outward UE4 normal is (p2 - p0) x_RH (p1 - p0)
        fn = np.cross(p2 - p0, p1 - p0)
        norms = np.zeros((nvert, 3), dtype=np.float64)
        np.add.at(norms, tris[:, 0], fn)
        np.add.at(norms, tris[:, 1], fn)
        np.add.at(norms, tris[:, 2], fn)

    nlen = np.linalg.norm(norms, axis=1, keepdims=True)
    bad_n = (nlen[:, 0] < 1e-12) | ~np.isfinite(nlen[:, 0])
    norms[~bad_n] /= nlen[~bad_n]
    norms[bad_n] = (0.0, 0.0, 1.0)
    return norms.astype(np.float32)


def write_static_fbx(
    fbx_path: Path,
    mesh_name: str,
    pos_ue: np.ndarray,
    norm_ue: np.ndarray,
    uv0: np.ndarray,
    color_day_f: np.ndarray,
    indices: np.ndarray,
    sections: list[tuple[int, int]],
    mat_names: list[str],
    sec_to_slot: list[int],
) -> None:
    """Writes ASCII FBX 7.4 in MayaZUp cm with verified outward LH-CW winding (i0, i1, ~i2)."""
    nvert = len(pos_ue)
    # Convert UE4 LH (x, y, z) -> MayaZUp RH (x, -y, z)
    fbx_pos = np.column_stack([pos_ue[:, 0], -pos_ue[:, 1], pos_ue[:, 2]])
    fbx_norm = np.column_stack([norm_ue[:, 0], -norm_ue[:, 1], norm_ue[:, 2]])
    fbx_uv = np.column_stack([uv0[:, 0], 1.0 - uv0[:, 1]])

    poly_verts: list[str] = []
    poly_mats: list[str] = []
    for si, (f0, cnt) in enumerate(sections):
        slot = sec_to_slot[si]
        tris = indices[f0 : f0 + cnt].reshape(-1, 3)
        for i0, i1, i2 in tris:
            # EXACT verified outward LH-CW winding from smdl_to_fbx.py line 183
            poly_verts.append(f"{int(i0)},{int(i1)},{~int(i2)}")
            poly_mats.append(str(slot))

    if not poly_verts:
        poly_verts = ["0,1,~2"]
        poly_mats = ["0"]

    mesh_model_id = 1001
    geom_id = 1002
    mat_ids = [1003 + i for i in range(len(mat_names))]
    total_defs = 1 + 1 + 1 + len(mat_names)

    lines = [
        "; FBX 7.4.0 project file",
        "FBXHeaderExtension:  {",
        "\tFBXHeaderVersion: 1003",
        "\tFBXVersion: 7400",
        '\tCreator: "sampDE extract_vanilla"',
        "}",
        "GlobalSettings:  {",
        "\tVersion: 1000",
        "\tProperties70:  {",
        '\t\tP: "UpAxis", "int", "Integer", "",2',
        '\t\tP: "UpAxisSign", "int", "Integer", "",1',
        '\t\tP: "FrontAxis", "int", "Integer", "",1',
        '\t\tP: "FrontAxisSign", "int", "Integer", "",-1',
        '\t\tP: "CoordAxis", "int", "Integer", "",0',
        '\t\tP: "CoordAxisSign", "int", "Integer", "",1',
        '\t\tP: "OriginalUpAxis", "int", "Integer", "",2',
        '\t\tP: "OriginalUpAxisSign", "int", "Integer", "",1',
        '\t\tP: "UnitScaleFactor", "double", "Number", "",1',
        '\t\tP: "OriginalUnitScaleFactor", "double", "Number", "",1',
        '\t\tP: "AmbientColor", "ColorRGB", "Color", "",0,0,0',
        '\t\tP: "DefaultCamera", "KString", "", "", "Producer Perspective"',
        "\t}",
        "}",
        "Documents:  {",
        "\tCount: 1",
        '\tDocument: 100, "Root", "Scene" {',
        "\t\tProperties70:  {",
        '\t\t\tP: "SourceObject", "object", "", ""',
        '\t\t\tP: "ActiveAnimStackName", "KString", "", "", ""',
        "\t\t}",
        "\t\tRootNode: 0",
        "\t}",
        "}",
        "References:  {",
        "}",
        "Definitions:  {",
        "\tVersion: 100",
        f"\tCount: {total_defs}",
        '\tObjectType: "GlobalSettings" {',
        "\t\tCount: 1",
        "\t}",
        '\tObjectType: "Geometry" {',
        "\t\tCount: 1",
        '\t\tPropertyTemplate: "FbxMesh" {',
        "\t\t\tProperties70:  {",
        '\t\t\t\tP: "Color", "ColorRGB", "Color", "",0.8,0.8,0.8',
        '\t\t\t\tP: "Primary Visibility", "bool", "", "",1',
        '\t\t\t\tP: "Casts Shadows", "bool", "", "",1',
        '\t\t\t\tP: "Receive Shadows", "bool", "", "",1',
        "\t\t\t}",
        "\t\t}",
        "\t}",
        '\tObjectType: "Model" {',
        "\t\tCount: 1",
        '\t\tPropertyTemplate: "FbxNode" {',
        "\t\t\tProperties70:  {",
        '\t\t\t\tP: "DefaultAttributeIndex", "int", "Integer", "",-1',
        '\t\t\t\tP: "Lcl Translation", "Lcl Translation", "", "A",0,0,0',
        '\t\t\t\tP: "Lcl Rotation", "Lcl Rotation", "", "A",0,0,0',
        '\t\t\t\tP: "Lcl Scaling", "Lcl Scaling", "", "A",1,1,1',
        '\t\t\t\tP: "Visibility", "Visibility", "", "A",1',
        "\t\t\t}",
        "\t\t}",
        "\t}",
        '\tObjectType: "Material" {',
        f"\t\tCount: {len(mat_names)}",
        '\t\tPropertyTemplate: "FbxSurfacePhong" {',
        "\t\t\tProperties70:  {",
        '\t\t\t\tP: "ShadingModel", "KString", "", "", "Phong"',
        '\t\t\t\tP: "DiffuseColor", "Color", "", "A",0.8,0.8,0.8',
        "\t\t\t}",
        "\t\t}",
        "\t}",
        "}",
        "Objects:  {",
        f'\tGeometry: {geom_id}, "Geometry::{mesh_name}", "Mesh" {{',
        f"\t\tVertices: *{nvert * 3} {{",
        "\t\t\ta: " + ",".join(f"{v:.5f}" for v in fbx_pos.reshape(-1)),
        "\t\t}",
        f"\t\tPolygonVertexIndex: *{len(poly_verts) * 3} {{",
        "\t\t\ta: " + ",".join(poly_verts),
        "\t\t}",
        "\t\tGeometryVersion: 124",
        "\t\tLayerElementNormal: 0 {",
        "\t\t\tVersion: 101",
        '\t\t\tName: ""',
        '\t\t\tMappingInformationType: "ByVertice"',
        '\t\t\tReferenceInformationType: "Direct"',
        f"\t\t\tNormals: *{nvert * 3} {{",
        "\t\t\t\ta: " + ",".join(f"{v:.5f}" for v in fbx_norm.reshape(-1)),
        "\t\t\t}",
        "\t\t}",
        "\t\tLayerElementColor: 0 {",
        "\t\t\tVersion: 101",
        '\t\t\tName: "Col"',
        '\t\t\tMappingInformationType: "ByVertice"',
        '\t\t\tReferenceInformationType: "Direct"',
        f"\t\t\tColors: *{nvert * 4} {{",
        "\t\t\t\ta: " + ",".join(f"{v:.4f}" for v in color_day_f.reshape(-1)),
        "\t\t\t}",
        "\t\t}",
        "\t\tLayerElementUV: 0 {",
        "\t\t\tVersion: 101",
        '\t\t\tName: "UVMap"',
        '\t\t\tMappingInformationType: "ByVertice"',
        '\t\t\tReferenceInformationType: "Direct"',
        f"\t\t\tUV: *{nvert * 2} {{",
        "\t\t\t\ta: " + ",".join(f"{v:.5f}" for v in fbx_uv.reshape(-1)),
        "\t\t\t}",
        "\t\t}",
        "\t\tLayerElementMaterial: 0 {",
        "\t\t\tVersion: 101",
        '\t\t\tName: ""',
        '\t\t\tMappingInformationType: "ByPolygon"',
        '\t\t\tReferenceInformationType: "IndexToDirect"',
        f"\t\t\tMaterials: *{len(poly_mats)} {{",
        "\t\t\t\ta: " + ",".join(poly_mats),
        "\t\t\t}",
        "\t\t}",
        "\t\tLayer: 0 {",
        "\t\t\tVersion: 100",
        "\t\t\tLayerElement:  {",
        '\t\t\t\tType: "LayerElementNormal"',
        "\t\t\t\tTypedIndex: 0",
        "\t\t\t}",
        "\t\t\tLayerElement:  {",
        '\t\t\t\tType: "LayerElementColor"',
        "\t\t\t\tTypedIndex: 0",
        "\t\t\t}",
        "\t\t\tLayerElement:  {",
        '\t\t\t\tType: "LayerElementUV"',
        "\t\t\t\tTypedIndex: 0",
        "\t\t\t}",
        "\t\t\tLayerElement:  {",
        '\t\t\t\tType: "LayerElementMaterial"',
        "\t\t\t\tTypedIndex: 0",
        "\t\t\t}",
        "\t\t}",
        "\t}",
        f'\tModel: {mesh_model_id}, "Model::{mesh_name}", "Mesh" {{',
        "\t\tVersion: 232",
        "\t\tProperties70:  {",
        '\t\t\tP: "ScalingMax", "Vector3D", "Vector", "",0,0,0',
        '\t\t\tP: "DefaultAttributeIndex", "int", "Integer", "",0',
        "\t\t}",
        "\t\tShading: T",
        '\t\tCulling: "CullingOff"',
        "\t}",
    ]

    for mid, mname in zip(mat_ids, mat_names):
        lines.extend(
            [
                f'\tMaterial: {mid}, "Material::{mname}", "" {{',
                "\t\tVersion: 102",
                '\t\tShadingModel: "phong"',
                "\t\tMultiLayer: 0",
                "\t}",
            ]
        )

    conns = [f'\tC: "OO",{geom_id},{mesh_model_id}']
    for mid in mat_ids:
        conns.append(f'\tC: "OO",{mid},{mesh_model_id}')
    conns.append(f'\tC: "OO",{mesh_model_id},0')

    lines.append("}")
    lines.append("Connections:  {")
    lines.extend(conns)
    lines.append("}")
    lines.append("Takes:  {")
    lines.append('\tCurrent: ""')
    lines.append("}")
    fbx_path.write_text("\n".join(lines), encoding="utf-8")


def parse_col_archive(buf: bytes) -> dict[str, bytearray]:
    """Parses a classic COL archive into {lower_model_name: raw_col_chunk}."""
    out: dict[str, bytearray] = {}
    p = 0
    while p + 8 <= len(buf):
        fourcc = buf[p : p + 4]
        if fourcc not in (b"COLL", b"COL2", b"COL3", b"COL4"):
            break
        (csz,) = struct.unpack_from("<I", buf, p + 4)
        if p + csz + 8 > len(buf):
            break
        chunk = bytearray(buf[p : p + csz + 8])
        cname = bytes(chunk[8:28]).split(b"\x00", 1)[0].decode("ascii", errors="replace").strip()
        if cname:
            out[cname.lower()] = chunk
        p += csz + 8
    return out


def parse_gtasa_model_data(de_pak: Path, repak: Path) -> dict[int, dict]:
    """Parses Gameface/Content/SanAndreas/GameData/GTASA_ModelData.{uasset,uexp} into {id: {name, asset, bp, frames}}."""
    uasset = subprocess.check_output(
        [str(repak), "get", str(de_pak), "Gameface/Content/SanAndreas/GameData/GTASA_ModelData.uasset"]
    )
    uexp = subprocess.check_output(
        [str(repak), "get", str(de_pak), "Gameface/Content/SanAndreas/GameData/GTASA_ModelData.uexp"]
    )
    off = 20
    (cv_cnt,) = struct.unpack_from("<i", uasset, off)
    off += 4 + cv_cnt * 20 + 4
    (flen,) = struct.unpack_from("<i", uasset, off)
    off += 4 + abs(flen) * (2 if flen < 0 else 1)
    _pf, name_cnt, name_off = struct.unpack_from("<Iii", uasset, off)

    pos = name_off
    names: list[str] = []
    for _ in range(name_cnt):
        (sl,) = struct.unpack_from("<i", uasset, pos)
        pos += 4
        if sl < 0:
            s = uasset[pos : pos + (-sl) * 2].decode("utf-16-le", errors="replace").rstrip("\x00")
            pos += (-sl) * 2
        else:
            s = uasset[pos : pos + sl].decode("utf-8", errors="replace").rstrip("\x00")
            pos += sl
        pos += 4
        names.append(s)

    def fn(idx: int, num: int) -> str:
        if 0 <= idx < len(names):
            return names[idx] + (f"_{num - 1}" if num > 0 else "")
        return ""

    def read_fstr(buf: bytes, p: int) -> tuple[str, int]:
        (sl,) = struct.unpack_from("<i", buf, p)
        p += 4
        if sl == 0:
            return "", p
        if sl < 0:
            return buf[p : p + (-sl) * 2].decode("utf-16-le", errors="replace").rstrip("\x00"), p + (-sl) * 2
        return buf[p : p + sl].decode("utf-8", errors="replace").rstrip("\x00"), p + sl

    # ArrayProperty ModelData header: Name(8) Type(8) Size(8) InnerType(8) HasGuid(1) Count(4)
    # Inner StructProperty tag: Name(8) Type(8) Size(8) StructName(8) Guid(16) HasGuid(1) -> 86 bytes total
    arr_cnt = struct.unpack_from("<I", uexp, 33)[0]
    p = 86
    entries: dict[int, dict] = {}
    for _ in range(arr_cnt):
        ver = uexp[p]
        p += 1
        if ver != 5:
            raise ValueError(f"Unsupported FGTAModelData version {ver} at offset {p - 1}")
        mname, p = read_fstr(uexp, p)
        (mid,) = struct.unpack_from("<i", uexp, p)
        p += 4
        ai, an = struct.unpack_from("<ii", uexp, p)
        p += 8
        asset = fn(ai, an)
        _asub, p = read_fstr(uexp, p)
        (extra_cnt,) = struct.unpack_from("<I", uexp, p)
        p += 4
        for _ in range(extra_cnt):
            _s, p = read_fstr(uexp, p)
            (blen,) = struct.unpack_from("<I", uexp, p)
            p += 4 + blen
        (col_len,) = struct.unpack_from("<I", uexp, p)
        p += 4 + col_len
        (fcnt,) = struct.unpack_from("<I", uexp, p)
        p += 4 + fcnt * 28
        bi, bn = struct.unpack_from("<ii", uexp, p)
        p += 8
        bp = fn(bi, bn)
        _bsub, p = read_fstr(uexp, p)
        entries[mid] = {"name": mname, "asset": asset, "bp": bp, "frames": fcnt}
    return entries


def discover_skeletal_object_models(
    gta_sa_dir: Path,
    de_pak: Path,
    repak: Path,
    img_indices: dict[str, dict[str, tuple[Path, int, int, str]]],
) -> list[dict]:
    """Discovers all 163 skeletal classic object models (144 SKR_* upgrades + 1082 wheel_gn1 + 18 skeletal objects)."""
    de_models = parse_gtasa_model_data(de_pak, repak)

    # Parse classic GTA SA IDE files (skipping non-world / unreferenced IDEs)
    classic_ide: dict[int, dict] = {}
    for ide in sorted((gta_sa_dir / "data").rglob("*.ide")):
        if ide.name.lower() in ("leveldes.ide", "txd.ide", "peds.ide", "vehicles.ide"):
            continue
        sec: str | None = None
        for raw in ide.read_text(encoding="latin-1", errors="replace").splitlines():
            line = raw.split("#", 1)[0].strip()
            if not line:
                continue
            low = line.lower()
            if low in ("objs", "tobj", "anim", "weap", "cars", "peds", "hier", "txdp", "2dfx", "path", "end"):
                sec = None if low == "end" else low
                continue
            if sec in ("objs", "tobj", "anim"):
                parts = [x.strip() for x in line.split(",")]
                if len(parts) < 3:
                    continue
                try:
                    mid = int(parts[0])
                except ValueError:
                    continue
                anim = ""
                draw_dist = 100.0
                ide_flags = 0
                if sec == "anim" and len(parts) >= 6:
                    anim = parts[3]
                    draw_dist = float(parts[4])
                    ide_flags = int(parts[5])
                elif len(parts) >= 5:
                    draw_dist = float(parts[3])
                    ide_flags = int(parts[4])
                classic_ide[mid] = {
                    "ide_section": sec,
                    "dff": parts[1],
                    "txd": parts[2],
                    "anim": anim,
                    "draw_dist": draw_dist,
                    "ide_flags": ide_flags,
                    "ide": str(ide.relative_to(gta_sa_dir)),
                }

    target_ids: list[int] = []
    # A. Vehicle upgrade parts 1000..1193: SKR_*/SK_* (144) + BP_GTASA_UpgradePart (1082 wheel_gn1)
    for mid in range(1000, 1194):
        de = de_models.get(mid)
        if not de:
            continue
        asset = de["asset"] or ""
        bp = de["bp"] or ""
        base = asset.rsplit(".", 1)[-1] if "." in asset else asset.rsplit("/", 1)[-1]
        if base.startswith("SKR_") or base.startswith("SK_") or "BP_GTASA_UpgradePart" in bp:
            target_ids.append(mid)

    # B. Other skeletal classic objects 1194..18630 (18)
    for mid in range(1194, 18631):
        if mid not in classic_ide or mid not in de_models:
            continue
        asset = de_models[mid]["asset"] or ""
        base = asset.rsplit(".", 1)[-1] if "." in asset else asset.rsplit("/", 1)[-1]
        if base.startswith("SKR_") or base.startswith("SK_"):
            target_ids.append(mid)

    out_models: list[dict] = []
    for mid in sorted(target_ids):
        ci = classic_ide.get(mid)
        if ci is None:
            raise KeyError(f"Skeletal object model {mid} missing from classic IDE files")
        dff = ci["dff"]
        dff_key = f"{dff.lower()}.dff"
        img_name = "gta3.img" if dff_key in img_indices.get("gta3.img", {}) else "gta_int.img"
        clean_dff = sanitize_name(dff)
        asset_name = f"SM_obj_{clean_dff}_{mid}"
        out_models.append(
            {
                "id": mid,
                "dff": dff,
                "txd": ci["txd"],
                "section": "object_shadow",
                "kind": 3,
                "anim": ci["anim"],
                "draw_dist": ci["draw_dist"],
                "ide_flags": ci["ide_flags"],
                "ide": ci["ide"],
                "img": img_name,
                "reason": "skeletal_object_shadow",
                "is_lod": False,
                "has_de_ide": True,
                "has_de_col": True,
                "has_classic_col": False,
                "ue_asset_path": f"{CONTENT_ROOT}/Meshes/{asset_name}.{asset_name}",
            }
        )
    return out_models


def main() -> None:
    t0 = time.time()
    ap = argparse.ArgumentParser(description="Extract missing vanilla GTA SA models into UE 4.26 cook plans.")
    ap.add_argument(
        "--manifest",
        type=Path,
        default=Path("/home/sway/Documents/sampde/.dev/scratch/vanilla_missing_manifest.json"),
    )
    ap.add_argument(
        "--gta-sa",
        type=Path,
        default=Path("/home/sway/Documents/sampde/gtasanrip/GTA San Andreas RIP"),
    )
    ap.add_argument("--out", required=True, type=Path)
    ap.add_argument("--ids", default="", help="Optional comma-separated model IDs for slice testing")
    ap.add_argument("--tex-chunk-size", type=int, default=1000)
    ap.add_argument("--mesh-chunk-size", type=int, default=800)
    ap.add_argument(
        "--include-skeletal-objects",
        action="store_true",
        help="Include the 163 skeletal classic object shadow models (kind=3, SM_obj_<name>_<id>)",
    )
    ap.add_argument(
        "--skeletal-only",
        action="store_true",
        help="Extract ONLY the 163 skeletal classic object shadow models (for fast overlay cook)",
    )
    ap.add_argument("--de-pak", type=Path, default=DEFAULT_DE_PAK)
    ap.add_argument("--repak", type=Path, default=DEFAULT_REPAK)
    ap.add_argument(
        "--write-combined-manifest",
        type=Path,
        default=None,
        help="Optional output path to write the combined manifest JSON (base + skeletal shadows)",
    )
    args = ap.parse_args()

    manifest = json.loads(args.manifest.read_text(encoding="utf-8"))
    txdp: dict[str, str] = {k.lower(): v.lower() for k, v in manifest.get("txdp", {}).items()}
    wanted = {int(x) for x in args.ids.split(",") if x.strip()} if args.ids.strip() else None

    out = args.out
    fbx_dir = out / "fbx"
    tex_dir = out / "tex"
    fbx_dir.mkdir(parents=True, exist_ok=True)
    tex_dir.mkdir(parents=True, exist_ok=True)

    # White 4x4 PNG for untextured or unresolved-texture sections
    white_png = tex_dir / "T_White.png"
    if not white_png.exists():
        Image.new("RGBA", (4, 4), (255, 255, 255, 255)).save(white_png)

    sa_models_dir = args.gta_sa / "models"
    img_indices = {
        "gta3.img": unpack_img_index(sa_models_dir / "gta3.img"),
        "gta_int.img": unpack_img_index(sa_models_dir / "gta_int.img"),
    }

    base_models = list(manifest["models"])
    skeletal_models: list[dict] = []
    if args.include_skeletal_objects or args.skeletal_only:
        skeletal_models = discover_skeletal_object_models(args.gta_sa, args.de_pak, args.repak, img_indices)
        base_ids = {int(m["id"]) for m in base_models}
        overlap = [m["id"] for m in skeletal_models if int(m["id"]) in base_ids]
        if overlap:
            raise RuntimeError(f"Skeletal shadow model IDs overlap base manifest: {overlap[:10]}")

    if args.write_combined_manifest is not None:
        combined = dict(manifest)
        combined["models"] = base_models + skeletal_models
        args.write_combined_manifest.parent.mkdir(parents=True, exist_ok=True)
        args.write_combined_manifest.write_text(json.dumps(combined, indent=2), encoding="utf-8")

    selected_source = skeletal_models if args.skeletal_only else (base_models + skeletal_models)
    models = [m for m in selected_source if wanted is None or int(m["id"]) in wanted]

    # Index all TXD locations (gta3.img, gta_int.img, standalone TXDs)
    txd_locs: dict[str, tuple[Path, int, int, str]] = {}
    for img_name in ("gta3.img", "gta_int.img"):
        for k, v in img_indices[img_name].items():
            if k.endswith(".txd"):
                txd_locs.setdefault(k[:-4], v)
    for sub_glob in (
        list(sa_models_dir.glob("*.txd")),
        list((sa_models_dir / "txd").glob("*.txd")) if (sa_models_dir / "txd").is_dir() else [],
        list((sa_models_dir / "generic").glob("*.txd")) if (sa_models_dir / "generic").is_dir() else [],
    ):
        for tf in sub_glob:
            txd_locs.setdefault(tf.stem.lower(), (tf, 0, tf.stat().st_size, tf.name))

    # Index COL archives in gta3.img and gta_int.img
    col_locs: dict[str, tuple[Path, int, int, str]] = {}
    for img_name in ("gta3.img", "gta_int.img"):
        for k, v in img_indices[img_name].items():
            if k.endswith(".col"):
                col_locs.setdefault(k, v)

    reader = ImgReader()
    txd_cache: dict[str, dict[str, dict]] = {}
    global_tex_to_txd: dict[str, str] | None = None

    def get_txd(txd_lower: str) -> dict[str, dict]:
        if txd_lower not in txd_cache:
            loc = txd_locs.get(txd_lower)
            txd_cache[txd_lower] = parse_txd(reader.read(loc)) if loc else {}
        return txd_cache[txd_lower]

    def build_global_tex_index() -> dict[str, str]:
        idx: dict[str, str] = {}
        for txd_l, loc in sorted(txd_locs.items()):
            for tn in scan_txd_names(reader.read(loc)):
                idx.setdefault(tn, txd_l)
        return idx

    def resolve_texture(txd_lower: str, tex_lower: str) -> dict | None:
        nonlocal global_tex_to_txd
        # (a) model's .txd -> (b) txdp parent chain
        cur = txd_lower
        seen: set[str] = set()
        while cur and cur not in seen and len(seen) < 12:
            seen.add(cur)
            td = get_txd(cur)
            if tex_lower in td:
                return td[tex_lower]
            cur = txdp.get(cur, "")
        # (c) models/generic/vehicle.txd
        veh_td = get_txd("vehicle")
        if tex_lower in veh_td:
            return veh_td[tex_lower]
        # (d) global exact-name lookup across all TXDs
        if global_tex_to_txd is None:
            global_tex_to_txd = build_global_tex_index()
        fb_txd = global_tex_to_txd.get(tex_lower)
        if fb_txd:
            td = get_txd(fb_txd)
            if tex_lower in td:
                return td[tex_lower]
        return None

    # Texture SHA-1 dedup registry
    white_pkg = f"{CONTENT_ROOT}/Textures/T_White"
    textures_plan: dict[str, dict] = {
        white_pkg: {
            "asset_name": "T_White",
            "package_path": f"{CONTENT_ROOT}/Textures",
            "png_path": str(white_png),
        }
    }
    sha1_to_tex: dict[str, tuple[str, str, int]] = {}  # sha1 -> (t_name, t_pkg, alpha_mode)
    used_tex_names_lower: set[str] = {"t_white"}
    materials_plan: dict[str, dict] = {}
    used_mat_names_lower: set[str] = set()
    meshes_plan: list[dict] = []

    unresolved_tex_refs = 0
    total_tex_refs = 0
    dedup_hits = 0

    for entry in models:
        mid = int(entry["id"])
        dff_name = entry["dff"]
        dff_key = f"{dff_name.lower()}.dff"
        img_name = entry.get("img", "gta3.img")
        dff_loc = img_indices.get(img_name, {}).get(dff_key)
        if dff_loc is None:
            for alt_img in ("gta3.img", "gta_int.img"):
                if dff_key in img_indices[alt_img]:
                    dff_loc = img_indices[alt_img][dff_key]
                    break
        if dff_loc is None:
            raise FileNotFoundError(f"Missing DFF {dff_key} for model {mid}")

        clump = parse_dff(reader.read(dff_loc))
        frames = clump["frames"]
        geoms = clump["geoms"]
        atomics = clump["atomics"]
        if not atomics and geoms:
            atomics = [(0, 0, 0)]

        is_object_shadow = entry.get("section") == "object_shadow" or int(entry.get("kind", -1)) == 3
        if is_object_shadow and len(atomics) > 1:
            non_dam = [
                a
                for a in atomics
                if not (0 <= a[0] < len(frames) and frames[a[0]].get("name", "").lower().endswith("_dam"))
            ]
            if non_dam:
                atomics = non_dam

        ide_flags = int(entry.get("ide_flags", 0))
        no_cull = bool(ide_flags & 0x200000)
        txd_lower = entry["txd"].lower()

        merged_pos_gta: list[np.ndarray] = []
        merged_norm_ue: list[np.ndarray] = []
        all_have_norms = True
        merged_uv0: list[np.ndarray] = []
        merged_cday: list[np.ndarray] = []
        merged_indices: list[int] = []
        sec_ranges: list[tuple[int, int]] = []
        slot_mats: list[str] = []
        slot_names: list[str] = []
        slot_map: dict[tuple, int] = {}
        sec_to_slot: list[int] = []

        v_base = 0
        for fi, gi, _ in atomics:
            if gi >= len(geoms):
                continue
            g = geoms[gi]
            nvert = len(g["positions"])
            if nvert == 0:
                continue

            wmat = frames[fi]["world_mat"] if (0 <= fi < len(frames)) else np.eye(4, dtype=np.float64)
            rot = wmat[:3, :3]
            trans = wmat[3, :3]
            pos_gta = (g["positions"].astype(np.float64) @ rot + trans).astype(np.float32)

            if g["has_normals"] and g["normals"] is not None:
                n_gta = g["normals"].astype(np.float64) @ rot
                n_ue = np.empty_like(n_gta, dtype=np.float32)
                n_ue[:, 0] = n_gta[:, 0]
                n_ue[:, 1] = -n_gta[:, 1]
                n_ue[:, 2] = n_gta[:, 2]
                merged_norm_ue.append(n_ue)
            else:
                all_have_norms = False

            merged_pos_gta.append(pos_gta)
            merged_uv0.append(g["uv0"])
            merged_cday.append(g["color_day"])

            for mat_idx, tris in g["splits"]:
                mat = (
                    g["materials"][mat_idx]
                    if 0 <= mat_idx < len(g["materials"])
                    else {"color": (255, 255, 255, 255), "texture": "", "mask": ""}
                )
                r, g_c, b_c, a_c = mat["color"]
                tex_orig = mat["texture"]
                tex_l = tex_orig.lower()

                t_pkg = white_pkg
                t_name = "T_White"
                tex_alpha = BLEND_OPAQUE

                if tex_l:
                    total_tex_refs += 1
                    tinfo = resolve_texture(txd_lower, tex_l)
                    if tinfo is not None:
                        sha1 = tinfo["sha1"]
                        if sha1 in sha1_to_tex:
                            t_name, t_pkg, tex_alpha = sha1_to_tex[sha1]
                            dedup_hits += 1
                        else:
                            base_t = f"T_{sanitize_name(tex_l)}_{sha1[:8]}"
                            t_name = base_t
                            sfx = 1
                            while t_name.lower() in used_tex_names_lower:
                                t_name = f"{base_t}_{sfx}"
                                sfx += 1
                            used_tex_names_lower.add(t_name.lower())
                            t_pkg = f"{CONTENT_ROOT}/Textures/{t_name}"
                            png_path = tex_dir / f"{t_name}.png"
                            if not png_path.exists():
                                tinfo["img"].save(png_path)
                            textures_plan[t_pkg] = {
                                "asset_name": t_name,
                                "package_path": f"{CONTENT_ROOT}/Textures",
                                "png_path": str(png_path),
                            }
                            tex_alpha = tinfo["alpha_mode"]
                            sha1_to_tex[sha1] = (t_name, t_pkg, tex_alpha)
                    else:
                        unresolved_tex_refs += 1

                # Blend mode classification (GTA SA IDE flags: 0x04=DRAW_LAST, 0x08=ADDITIVE, 0x80=NO_FADE/128, 0x200000=NO_CULL)
                if ide_flags & 0x08:
                    bm = BLEND_ADDITIVE
                elif a_c < 250 or tex_alpha == BLEND_TRANSLUCENT:
                    bm = BLEND_TRANSLUCENT
                elif tex_alpha == BLEND_MASKED:
                    bm = BLEND_MASKED
                elif (ide_flags & 0x04) and tex_alpha != BLEND_OPAQUE:
                    bm = BLEND_TRANSLUCENT
                else:
                    bm = BLEND_OPAQUE

                if t_pkg != white_pkg:
                    if r == g_c == b_c and r >= 120 and a_c >= 250:
                        cm = [1.0, 1.0, 1.0, 1.0]
                    else:
                        cm = [round(r / 255.0, 4), round(g_c / 255.0, 4), round(b_c / 255.0, 4), round(a_c / 255.0, 4)]
                    if cm == [1.0, 1.0, 1.0, 1.0]:
                        m_name = f"MI_{t_name[2:]}_b{bm}{'_2s' if no_cull and bm == 0 else ''}"
                    else:
                        m_name = f"MI_{t_name[2:]}_b{bm}{'_2s' if no_cull and bm == 0 else ''}_{r:02x}{g_c:02x}{b_c:02x}{a_c:02x}"
                else:
                    cm = [round(r / 255.0, 4), round(g_c / 255.0, 4), round(b_c / 255.0, 4), round(a_c / 255.0, 4)]
                    m_name = f"MI_Solid_b{bm}{'_2s' if no_cull and bm == 0 else ''}_{r:02x}{g_c:02x}{b_c:02x}{a_c:02x}"

                key = (t_name, bm, no_cull, tuple(cm))
                m_pkg = f"{CONTENT_ROOT}/Materials/{m_name}"
                if m_pkg not in materials_plan:
                    if m_name.lower() in used_mat_names_lower:
                        h = hashlib.sha1(repr(key).encode()).hexdigest()[:6]
                        m_name = f"{m_name}_{h}"
                        m_pkg = f"{CONTENT_ROOT}/Materials/{m_name}"
                    used_mat_names_lower.add(m_name.lower())
                    materials_plan[m_pkg] = {
                        "asset_name": m_name,
                        "package_path": f"{CONTENT_ROOT}/Materials",
                        "parent_path": PARENT_MAP[(bm, no_cull)],
                        "texture_path": t_pkg,
                        "color_mult": cm,
                    }

                if key not in slot_map:
                    slot_map[key] = len(slot_mats)
                    slot_mats.append(m_pkg)
                    slot_names.append(m_name)

                # Filter any out-of-range triangle vertex indices defensively
                valid_tris = [
                    (v0 + v_base, v1 + v_base, v2 + v_base)
                    for v0, v1, v2 in tris
                    if 0 <= v0 < nvert and 0 <= v1 < nvert and 0 <= v2 < nvert
                ]
                if valid_tris:
                    first_idx = len(merged_indices)
                    for v0, v1, v2 in valid_tris:
                        merged_indices.extend((v0, v1, v2))
                    sec_ranges.append((first_idx, len(valid_tris) * 3))
                    sec_to_slot.append(slot_map[key])

            v_base += nvert

        pos_gta_all = np.concatenate(merged_pos_gta, axis=0) if merged_pos_gta else np.zeros((3, 3), dtype=np.float32)
        uv0_all = np.concatenate(merged_uv0, axis=0) if merged_uv0 else np.zeros((len(pos_gta_all), 2), dtype=np.float32)
        cday_all = (
            np.concatenate(merged_cday, axis=0)
            if merged_cday
            else np.full((len(pos_gta_all), 4), 255, dtype=np.uint8)
        )
        idx_all = np.array(merged_indices, dtype=np.uint32)

        # Sanitize any non-finite coordinates or UVs
        pos_gta_all = np.where(np.isfinite(pos_gta_all), pos_gta_all, 0.0).astype(np.float32)
        uv0_all = np.where(np.isfinite(uv0_all), uv0_all, 0.0).astype(np.float32)

        # GTA meters (RH Z-up) -> UE4 cm (LH Z-up: +X*100, -Y*100, +Z*100)
        pos_ue = np.empty_like(pos_gta_all, dtype=np.float32)
        pos_ue[:, 0] = pos_gta_all[:, 0] * 100.0
        pos_ue[:, 1] = -pos_gta_all[:, 1] * 100.0
        pos_ue[:, 2] = pos_gta_all[:, 2] * 100.0

        existing_n_ue = np.concatenate(merged_norm_ue, axis=0) if (all_have_norms and merged_norm_ue) else None
        norm_ue = compute_ue4_normals(pos_ue, idx_all, existing_n_ue)
        color_day_f = cday_all.astype(np.float32) / 255.0

        if not slot_names:
            m_name = "MI_Solid_b0_ffffffff"
            m_pkg = f"{CONTENT_ROOT}/Materials/{m_name}"
            if m_pkg not in materials_plan:
                materials_plan[m_pkg] = {
                    "asset_name": m_name,
                    "package_path": f"{CONTENT_ROOT}/Materials",
                    "parent_path": PARENT_MAP[(0, False)],
                    "texture_path": white_pkg,
                    "color_mult": [1.0, 1.0, 1.0, 1.0],
                }
            slot_names = [m_name]
            slot_mats = [m_pkg]

        clean_dff = sanitize_name(dff_name)
        asset_name = f"SM_obj_{clean_dff}_{mid}" if is_object_shadow else f"SM_{clean_dff}"
        pkg_dir = f"{CONTENT_ROOT}/Meshes"
        fbx_path = fbx_dir / f"{mid}_{clean_dff}.fbx"
        write_static_fbx(
            fbx_path,
            dff_name,
            pos_ue,
            norm_ue,
            uv0_all,
            color_day_f,
            idx_all,
            sec_ranges,
            slot_names,
            sec_to_slot,
        )

        meshes_plan.append(
            {
                "id": mid,
                "dff": dff_name,
                "section": entry.get("section", "objs"),
                "kind": 3 if is_object_shadow else int(entry.get("kind", -1)),
                "asset_name": asset_name,
                "package_dir": pkg_dir,
                "package_path": f"{pkg_dir}/{asset_name}",
                "is_skinned": False,
                "is_lod": bool(entry.get("is_lod", False)),
                "skip_lods": bool(entry.get("is_lod", False)),
                "tri_count": int(len(idx_all) // 3),
                "vert_count": int(len(pos_ue)),
                "fbx_path": str(fbx_path),
                "materials": slot_mats,
            }
        )

    # Pack classic-only COL3 blocks (has_classic_col and not has_de_col)
    col_archive_cache: dict[str, dict[str, bytearray]] = {}
    col_blobs: list[bytes] = []
    col_missing = 0
    for entry in sorted(models, key=lambda x: x["id"]):
        if entry.get("has_classic_col") and not entry.get("has_de_col"):
            arc_name = (entry.get("classic_col_archive") or "").lower()
            if arc_name not in col_archive_cache:
                loc = col_locs.get(arc_name)
                col_archive_cache[arc_name] = parse_col_archive(reader.read(loc)) if loc else {}
            chunk = col_archive_cache[arc_name].get(entry["dff"].lower())
            if chunk is not None:
                ch = bytearray(chunk)
                struct.pack_into("<H", ch, 30, int(entry["id"]))
                col_blobs.append(bytes(ch))
            else:
                col_missing += 1

    col_bin = out / "vanilla_col.bin"
    col_bytes = b"".join(col_blobs)
    col_bin.write_bytes(col_bytes)
    reader.close()

    # Remove stale chunk plans if re-running
    for old in list(out.glob("plan_textures_*.json")) + list(out.glob("plan_meshes_*.json")):
        old.unlink()

    # Group materials by their referenced texture so each texture chunk imports its textures + dependent MIs together
    mats_by_tex: dict[str, list[dict]] = {}
    for m in materials_plan.values():
        mats_by_tex.setdefault(m["texture_path"], []).append(m)

    all_tex_list = list(textures_plan.values())
    tex_chunks: list[str] = []
    for ci in range(0, len(all_tex_list), args.tex_chunk_size):
        chunk_tex = all_tex_list[ci : ci + args.tex_chunk_size]
        chunk_mats: list[dict] = []
        for t in chunk_tex:
            tp = f"{t['package_path']}/{t['asset_name']}"
            chunk_mats.extend(mats_by_tex.get(tp, []))
        cname = f"plan_textures_{len(tex_chunks):02d}.json"
        (out / cname).write_text(
            json.dumps(
                {
                    "content_root": CONTENT_ROOT,
                    "textures": chunk_tex,
                    "materials": chunk_mats,
                    "meshes": [],
                },
                indent=2,
            ),
            encoding="utf-8",
        )
        tex_chunks.append(cname)

    # Also write plan_textures.json (summary/combined texture+material plan with chunk list)
    (out / "plan_textures.json").write_text(
        json.dumps(
            {
                "content_root": CONTENT_ROOT,
                "chunks": tex_chunks,
                "textures": all_tex_list,
                "materials": list(materials_plan.values()),
                "meshes": [],
            },
            indent=2,
        ),
        encoding="utf-8",
    )

    mesh_chunks: list[str] = []
    for ci in range(0, len(meshes_plan), args.mesh_chunk_size):
        chunk_meshes = meshes_plan[ci : ci + args.mesh_chunk_size]
        cname = f"plan_meshes_{len(mesh_chunks):02d}.json"
        (out / cname).write_text(
            json.dumps(
                {
                    "content_root": CONTENT_ROOT,
                    "textures": [],
                    "materials": [],
                    "meshes": chunk_meshes,
                },
                indent=2,
            ),
            encoding="utf-8",
        )
        mesh_chunks.append(cname)

    (out / "plan_full.json").write_text(
        json.dumps(
            {
                "content_root": CONTENT_ROOT,
                "tex_chunks": tex_chunks,
                "mesh_chunks": mesh_chunks,
                "textures": all_tex_list,
                "materials": list(materials_plan.values()),
                "meshes": meshes_plan,
                "stats": {
                    "models": len(meshes_plan),
                    "lod_models": sum(1 for m in meshes_plan if m["is_lod"]),
                    "non_lod_models": sum(1 for m in meshes_plan if not m["is_lod"]),
                    "textures": len(all_tex_list),
                    "materials": len(materials_plan),
                    "total_tex_refs": total_tex_refs,
                    "dedup_hits": dedup_hits,
                    "unresolved_tex_refs": unresolved_tex_refs,
                    "col_models": len(col_blobs),
                    "col_bytes": len(col_bytes),
                    "col_missing": col_missing,
                },
            },
            indent=2,
        ),
        encoding="utf-8",
    )

    dt = time.time() - t0
    print(
        f"Extracted {len(meshes_plan)} models ({sum(1 for m in meshes_plan if not m['is_lod'])} Non-LOD, "
        f"{sum(1 for m in meshes_plan if m['is_lod'])} LOD*) in {dt:.1f}s: "
        f"{len(all_tex_list)} deduped textures ({dedup_hits} dedup hits, {unresolved_tex_refs} unresolved -> T_White), "
        f"{len(materials_plan)} MIs, {len(col_blobs)} COL3 ({len(col_bytes)} B, missing={col_missing}); "
        f"chunks: {len(tex_chunks)} tex + {len(mesh_chunks)} mesh"
    )


if __name__ == "__main__":
    main()
