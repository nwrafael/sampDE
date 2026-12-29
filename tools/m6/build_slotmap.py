#!/usr/bin/env python3
# SPDX-License-Identifier: MPL-2.0
"""Offline generator for sampde_slotmap.dat (Classic GTA SA DFF -> UE4 DE StaticMaterials slot map)."""

from __future__ import annotations

import argparse
import os
import re
import struct
import subprocess
import tempfile
import time
import zlib
from pathlib import Path

SLOTMAP_MAGIC = b"SMSM"
SLOTMAP_VERSION = 1
SLOTMAP_FLAGS = 0
MAX_SLOTS = 16
MAX_VANILLA_MODEL_ID = 18630

DEFAULT_GTA_SA = Path("/home/sway/Documents/sampde/gtasanrip/GTA San Andreas RIP")
DEFAULT_PAK = Path(
    "/mnt/Games/gta-trilogy/GTA - The Trilogy - DE/"
    "GTA San Andreas - The Definitive Edition/Gameface/Content/Paks/pakchunk0-WindowsNoEditor.pak"
)
DEFAULT_REPAK = Path("/home/sway/Documents/sampde/.dev/tools/bin/repak")
DEFAULT_OUT = Path("/home/sway/Documents/sampde/.dev/stage/models/sampde_slotmap.dat")

UE_PREFIXES = ("mi_mp_", "mi_", "mp_", "mat_", "m_", "t_")
UE_SUFFIXES = (
    "_unlit",
    "_lit",
    "_bc",
    "_d",
    "_n",
    "_orm",
    "_emissive",
    "_masked",
    "_2sided",
    "_twosided",
    "_trans",
    "_translucent",
    "_alpha",
    "_opaque",
    "_inst",
    "_mat",
    "_lod0",
    "_lod1",
)
GENERIC_UE_NAMES = {"worldgridmaterial", "none", "defaultmaterial", ""}


def unpack_img_index(path: Path) -> dict[str, tuple[Path, int, int]]:
    """Reads a RenderWare VER2 IMG directory into {lower_filename: (img_path, offset, size)}."""
    if not path.exists():
        return {}
    with open(path, "rb") as f:
        hdr = f.read(8)
        if len(hdr) < 8 or hdr[:4] != b"VER2":
            return {}
        (cnt,) = struct.unpack_from("<I", hdr, 4)
        tbl = f.read(cnt * 32)
    out: dict[str, tuple[Path, int, int]] = {}
    for i in range(cnt):
        off, sz1, sz2, nb = struct.unpack_from("<IHH24s", tbl, i * 32)
        name = nb.split(b"\x00", 1)[0].decode("ascii", errors="replace").strip().lower()
        if name:
            out[name] = (path, off * 2048, (sz1 if sz1 else sz2) * 2048)
    return out


class ImgReader:
    """Keeps IMG file handles open for fast random reads."""

    def __init__(self) -> None:
        self._handles: dict[Path, object] = {}

    def read(self, entry: tuple[Path, int, int]) -> bytes:
        path, off, sz = entry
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


def parse_ide_models(gta_sa_dir: Path) -> dict[int, tuple[str, str]]:
    """Parses all classic GTA SA .ide files for static model IDs 0..18630 -> (dff_name, txd_name)."""
    models: dict[int, tuple[str, str]] = {}
    data_dir = gta_sa_dir / "data"
    for ide in sorted(data_dir.rglob("*.ide")):
        sec: str | None = None
        for raw in ide.read_text(encoding="latin-1", errors="replace").splitlines():
            line = raw.split("#", 1)[0].strip()
            if not line:
                continue
            low = line.lower()
            if low in ("objs", "tobj", "anim", "weap", "cars", "peds", "hier", "txdp", "2dfx", "path", "end"):
                sec = None if low == "end" else low
                continue
            if sec in ("objs", "tobj", "anim", "weap"):
                parts = [p.strip() for p in line.split(",")]
                if len(parts) >= 3:
                    try:
                        mid = int(parts[0])
                    except ValueError:
                        continue
                    if 0 <= mid <= MAX_VANILLA_MODEL_ID:
                        models[mid] = (parts[1], parts[2])
    return models


def _parse_rw_material_tex(mbody: bytes) -> str:
    """Extracts the diffuse texture name from a RenderWare RpMaterial (0x07) chunk body."""
    if len(mbody) < 12:
        return ""
    _, stsz, _ = struct.unpack_from("<III", mbody, 0)
    if 12 + stsz > len(mbody) or stsz < 28:
        return ""
    textured = struct.unpack_from("<I", mbody, 12 + 12)[0]
    if not textured:
        return ""
    q = 12 + stsz
    while q + 12 <= len(mbody):
        cid, csz, _ = struct.unpack_from("<III", mbody, q)
        if q + 12 + csz > len(mbody):
            break
        if cid == 0x06:  # RpTexture
            sub = mbody[q + 12 : q + 12 + csz]
            sq = 0
            while sq + 12 <= len(sub):
                scid, scsz, _ = struct.unpack_from("<III", sub, sq)
                if sq + 12 + scsz > len(sub):
                    break
                if scid == 0x02:  # RwString (first string is diffuse texture name)
                    return (
                        sub[sq + 12 : sq + 12 + scsz]
                        .split(b"\x00", 1)[0]
                        .decode("ascii", errors="replace")
                        .strip()
                    )
                sq += 12 + scsz
        q += 12 + csz
    return ""


def parse_dff_materials(buf: bytes) -> list[str]:
    """Extracts the ordered RpMaterialList texture names from the primary geometry of a DFF."""
    top_q = 0
    clump_off = -1
    clump_sz = 0
    while top_q + 12 <= len(buf):
        tcid, tcsz, _ = struct.unpack_from("<III", buf, top_q)
        if tcid == 0x10:  # RpClump
            clump_off = top_q + 12
            clump_sz = tcsz
            break
        if tcsz == 0 and tcid == 0:
            break
        top_q += 12 + tcsz
    if clump_off < 0:
        return []

    q = clump_off
    end = min(len(buf), clump_off + clump_sz)
    while q + 12 <= end:
        scid, scsz, _ = struct.unpack_from("<III", buf, q)
        if q + 12 + scsz > end:
            break
        if scid == 0x1A:  # RpGeometryList
            sub = buf[q + 12 : q + 12 + scsz]
            if len(sub) < 12:
                break
            _, gstsz, _ = struct.unpack_from("<III", sub, 0)
            gq = 12 + gstsz
            while gq + 12 <= len(sub):
                gcid, gcsz, _ = struct.unpack_from("<III", sub, gq)
                if gq + 12 + gcsz > len(sub):
                    break
                if gcid == 0x0F:  # RpGeometry
                    gbody = sub[gq + 12 : gq + 12 + gcsz]
                    if len(gbody) >= 12:
                        _, stsz, _ = struct.unpack_from("<III", gbody, 0)
                        mq = 12 + stsz
                        mats: list[str] = []
                        while mq + 12 <= len(gbody):
                            mcid, mcsz, _ = struct.unpack_from("<III", gbody, mq)
                            if mq + 12 + mcsz > len(gbody):
                                break
                            if mcid == 0x08:  # RpMaterialList
                                ml = gbody[mq + 12 : mq + 12 + mcsz]
                                if len(ml) >= 16:
                                    _, mlstsz, _ = struct.unpack_from("<III", ml, 0)
                                    mcnt = struct.unpack_from("<i", ml, 12)[0]
                                    mindices: tuple[int, ...] = ()
                                    if 0 < mcnt <= 256 and 16 + mcnt * 4 <= 12 + mlstsz:
                                        mindices = struct.unpack_from(f"<{mcnt}i", ml, 16)
                                    raw_mats: list[str] = []
                                    iq = 12 + mlstsz
                                    while iq + 12 <= len(ml):
                                        icid, icsz, _ = struct.unpack_from("<III", ml, iq)
                                        if iq + 12 + icsz > len(ml):
                                            break
                                        if icid == 0x07:  # RpMaterial
                                            raw_mats.append(_parse_rw_material_tex(ml[iq + 12 : iq + 12 + icsz]))
                                        iq += 12 + icsz
                                    if mindices:
                                        raw_iter = iter(raw_mats)
                                        for ref in mindices:
                                            if ref < 0:
                                                mats.append(next(raw_iter, ""))
                                            elif ref < len(mats):
                                                mats.append(mats[ref])
                                            else:
                                                mats.append("")
                                    else:
                                        mats = raw_mats
                                break
                            mq += 12 + mcsz
                        if mats:
                            return mats
                gq += 12 + gcsz
        q += 12 + scsz
    return []


def parse_uasset_static_materials(uasset_bytes: bytes, uexp_bytes: bytes) -> list[dict[str, str]]:
    """Parses UE 4.26 StaticMesh StaticMaterials array from cooked .uasset + .uexp."""
    if len(uasset_bytes) < 64:
        return []
    tag, _lv, _lue3, _fv, _fvlic = struct.unpack_from("<Iiiii", uasset_bytes, 0)
    if tag != 0x9E2A83C1:
        return []
    off = 20
    (cv_cnt,) = struct.unpack_from("<i", uasset_bytes, off)
    off += 4 + cv_cnt * 20
    off += 4  # TotalHeaderSize
    (flen,) = struct.unpack_from("<i", uasset_bytes, off)
    off += 4 + abs(flen) * (2 if flen < 0 else 1)
    _pf, name_cnt, name_off = struct.unpack_from("<Iii", uasset_bytes, off)
    off += 12 + 8  # GatherableTextDataCount/Offset
    _exp_cnt, _exp_off, imp_cnt, imp_off = struct.unpack_from("<iiii", uasset_bytes, off)

    pos = name_off
    names: list[str] = []
    for _ in range(name_cnt):
        if pos + 4 > len(uasset_bytes):
            return []
        (sl,) = struct.unpack_from("<i", uasset_bytes, pos)
        pos += 4
        if sl < 0:
            nbytes = (-sl) * 2
            s = uasset_bytes[pos : pos + nbytes].decode("utf-16-le", errors="replace").rstrip("\x00")
            pos += nbytes
        else:
            s = uasset_bytes[pos : pos + sl].decode("utf-8", errors="replace").rstrip("\x00")
            pos += sl
        pos += 4  # FName hash
        names.append(s)

    imports: list[str] = []
    for i in range(imp_cnt):
        if imp_off + (i + 1) * 28 > len(uasset_bytes):
            break
        _cp_i, _cp_n, _cn_i, _cn_n, _outer, on_i, on_n = struct.unpack_from(
            "<iiiiiii", uasset_bytes, imp_off + i * 28
        )
        if 0 <= on_i < len(names):
            on = names[on_i] + (f"_{on_n - 1}" if on_n > 0 else "")
        else:
            on = ""
        imports.append(on)

    try:
        sm_idx = names.index("StaticMaterials")
        arr_idx = names.index("ArrayProperty")
    except ValueError:
        return []

    needle = struct.pack("<iiii", sm_idx, 0, arr_idx, 0)
    p = uexp_bytes.find(needle)
    if p < 0 or p + 33 > len(uexp_bytes):
        return []

    # FPropertyTag for ArrayProperty: Name(8), Type(8), Size(4), ArrayIndex(4), InnerType(8), HasGuid(1)
    has_guid = uexp_bytes[p + 32]
    p += 33 + (16 if has_guid else 0)
    if p + 4 > len(uexp_bytes):
        return []
    (cnt,) = struct.unpack_from("<i", uexp_bytes, p)
    p += 4
    if cnt <= 0 or cnt > 256:
        return []

    # Inner StructProperty tag header: Name(8), Type(8), Size(4), ArrayIndex(4), StructName(8), StructGuid(16), HasGuid(1)
    if p + 49 > len(uexp_bytes):
        return []
    p += 24  # Name, Type, Size, ArrayIndex
    p += 8   # StructName
    p += 16  # StructGuid
    shas_guid = uexp_bytes[p]
    p += 1 + (16 if shas_guid else 0)

    slots: list[dict[str, str]] = []
    for _ in range(cnt):
        slot: dict[str, str] = {}
        while p + 8 <= len(uexp_bytes):
            pn_i, _pn_n = struct.unpack_from("<ii", uexp_bytes, p)
            p += 8
            if not (0 <= pn_i < len(names)):
                return slots
            pname = names[pn_i]
            if pname == "None":
                break
            if p + 16 > len(uexp_bytes):
                return slots
            pt_i, _pt_n = struct.unpack_from("<ii", uexp_bytes, p)
            p += 8
            if not (0 <= pt_i < len(names)):
                return slots
            ptype = names[pt_i]
            psz, _paidx = struct.unpack_from("<ii", uexp_bytes, p)
            p += 8

            # Type-specific FPropertyTag extra header fields
            if ptype == "StructProperty":
                p += 8 + 16  # StructName + StructGuid
            elif ptype == "BoolProperty":
                p += 1  # BoolVal
            elif ptype in ("ByteProperty", "EnumProperty"):
                p += 8  # EnumName
            elif ptype == "ArrayProperty":
                p += 8  # InnerType
            elif ptype == "SetProperty":
                p += 8
            elif ptype == "MapProperty":
                p += 16

            if p >= len(uexp_bytes):
                return slots
            pg = uexp_bytes[p]
            p += 1 + (16 if pg else 0)

            if p + psz > len(uexp_bytes):
                return slots
            if ptype == "ObjectProperty" and psz >= 4:
                (obj_idx,) = struct.unpack_from("<i", uexp_bytes, p)
                if obj_idx < 0 and (-obj_idx - 1) < len(imports):
                    slot[pname] = imports[-obj_idx - 1]
            elif ptype == "NameProperty" and psz >= 8:
                ni, nn = struct.unpack_from("<ii", uexp_bytes, p)
                if 0 <= ni < len(names):
                    slot[pname] = names[ni] + (f"_{nn - 1}" if nn > 0 else "")
            p += psz
        slots.append(slot)
    return slots


def is_impostor_or_corona(slot: dict[str, str]) -> bool:
    """Returns True if a UE4 StaticMaterial slot is a DE-only impostor or corona slot."""
    for key in ("MaterialInterface", "MaterialSlotName", "ImportedMaterialSlotName"):
        val = slot.get(key, "").lower()
        if not val:
            continue
        if (
            val.endswith("_imp")
            or val.endswith("_impostor")
            or "_imp_" in val
            or "impostor" in val
            or "corona" in val
        ):
            return True
    return False


def strip_ue_affixes(name: str, txd_lower: str = "") -> str:
    """Strips UE4 MI_/T_ prefixes, shader suffixes, and optional GSG donor TXD suffixes."""
    s = name.strip().lower()
    if not s:
        return ""
    changed = True
    while changed:
        changed = False
        for pref in UE_PREFIXES:
            if s.startswith(pref) and len(s) > len(pref):
                s = s[len(pref) :]
                changed = True
                break
    changed = True
    while changed:
        changed = False
        for suf in UE_SUFFIXES:
            if s.endswith(suf) and len(s) > len(suf):
                s = s[: -len(suf)]
                changed = True
                break
        if txd_lower and s.endswith("_" + txd_lower) and len(s) > len(txd_lower) + 1:
            s = s[: -(len(txd_lower) + 1)]
            changed = True
    return s


def norm_key(name: str) -> str:
    return re.sub(r"[^a-z0-9]", "", name.lower())


def ue_slot_keys(slot: dict[str, str], txd_lower: str) -> list[str]:
    """Returns normalized candidate texture keys for a UE4 StaticMaterial slot."""
    out: list[str] = []
    seen: set[str] = set()
    for field in ("MaterialSlotName", "MaterialInterface", "ImportedMaterialSlotName"):
        raw = slot.get(field, "")
        if not raw or raw.lower() in GENERIC_UE_NAMES:
            continue
        for cand in (raw, strip_ue_affixes(raw, txd_lower)):
            k = norm_key(cand)
            if k and k not in GENERIC_UE_NAMES and k not in seen:
                seen.add(k)
                out.append(k)
    return out


def match_slots(
    dff_mats: list[str], ue_slots: list[dict[str, str]], txd_lower: str
) -> tuple[list[int], int, str]:
    """
    Matches classic DFF material slots (capped at 16) to UE4 StaticMaterials bitmasks.
    Returns (masks_per_dff_slot, ue_non_imp_count, match_kind).
    """
    dff_capped = dff_mats[:MAX_SLOTS]
    ue_capped = ue_slots[:MAX_SLOTS]

    # Exclude trailing impostor/corona slots from heuristic alignment
    ue_non_imp = len(ue_capped)
    while ue_non_imp > 0 and is_impostor_or_corona(ue_capped[ue_non_imp - 1]):
        ue_non_imp -= 1
    real_ue_indices = [j for j in range(ue_non_imp) if not is_impostor_or_corona(ue_capped[j])]

    dff_keys = [norm_key(t) for t in dff_capped]
    ue_keys = [ue_slot_keys(s, txd_lower) for s in ue_capped]

    masks = [0] * len(dff_capped)
    matched_dff: set[int] = set()
    matched_ue: set[int] = set()

    # Pass 1: Exact normalized name match
    # Group DFF indices by key and real UE indices by key to handle duplicates & 1-to-many splits cleanly
    dff_by_key: dict[str, list[int]] = {}
    for i, dk in enumerate(dff_keys):
        if dk:
            dff_by_key.setdefault(dk, []).append(i)

    ue_by_key: dict[str, list[int]] = {}
    for j in real_ue_indices:
        for uk in ue_keys[j]:
            ue_by_key.setdefault(uk, []).append(j)

    for dk, d_idxs in dff_by_key.items():
        u_idxs = ue_by_key.get(dk)
        if not u_idxs:
            continue
        if len(d_idxs) == len(u_idxs):
            # Equal multiplicity: pair in reverse order (matches GSG's 97.9% reverse export convention)
            for k, di in enumerate(d_idxs):
                uj = u_idxs[len(u_idxs) - 1 - k]
                masks[di] |= 1 << uj
                matched_dff.add(di)
                matched_ue.add(uj)
        else:
            # 1-to-many split (len(d)==1, len(u)>1) or deduplicated DFF slots (len(d)>1, len(u)==1)
            combined = 0
            for uj in u_idxs:
                combined |= 1 << uj
                matched_ue.add(uj)
            for di in d_idxs:
                masks[di] |= combined
                matched_dff.add(di)

    # Pass 2: Fuzzy / prefix / substring match among remaining unmatched slots
    rem_dff = [i for i in range(len(dff_capped)) if i not in matched_dff]
    rem_ue = [j for j in real_ue_indices if j not in matched_ue]
    if rem_dff and rem_ue:
        # Score candidate (di, uj) pairs
        candidates: list[tuple[float, int, int]] = []
        for di in rem_dff:
            dk = dff_keys[di]
            if len(dk) < 4:
                continue
            for uj in rem_ue:
                best_score = 0.0
                for uk in ue_keys[uj]:
                    if len(uk) < 4:
                        continue
                    if uk.startswith(dk) or dk.startswith(uk):
                        score = 2.0 + min(len(dk), len(uk)) / max(len(dk), len(uk))
                    elif dk in uk or uk in dk:
                        score = 1.0 + min(len(dk), len(uk)) / max(len(dk), len(uk))
                    else:
                        continue
                    if score > best_score:
                        best_score = score
                if best_score > 0.0:
                    candidates.append((best_score, di, uj))
        candidates.sort(key=lambda x: (-x[0], x[1], x[2]))
        # Allow 1-to-1 greedy first, then check if a deduplicated DFF slot matches an already-matched UE slot
        for _score, di, uj in candidates:
            if di not in matched_dff and uj not in matched_ue:
                masks[di] |= 1 << uj
                matched_dff.add(di)
                matched_ue.add(uj)

        # Secondary check: deduplicated DFF slot whose texture fuzzy-matches an already-matched real UE slot
        for di in [i for i in range(len(dff_capped)) if i not in matched_dff]:
            dk = dff_keys[di]
            if len(dk) < 4:
                continue
            for uj in real_ue_indices:
                if any(
                    len(uk) >= 4 and (uk.startswith(dk) or dk.startswith(uk))
                    for uk in ue_keys[uj]
                ):
                    masks[di] |= 1 << uj
                    matched_dff.add(di)
                    break

    # Pass 3: Reverse-order tie-breaker when remaining unmatched counts match
    rem_dff = [i for i in range(len(dff_capped)) if i not in matched_dff]
    rem_ue = [j for j in real_ue_indices if j not in matched_ue]
    if rem_dff and len(rem_dff) == len(rem_ue):
        for k, di in enumerate(rem_dff):
            uj = rem_ue[len(rem_ue) - 1 - k]
            masks[di] |= 1 << uj
            matched_dff.add(di)
            matched_ue.add(uj)

    # Classify result for summary statistics
    n = len(dff_capped)
    is_identity = (n == ue_non_imp) and all(masks[i] == (1 << i) for i in range(n))
    is_reversed = (n == ue_non_imp) and (n > 1) and all(masks[i] == (1 << (n - 1 - i)) for i in range(n))
    if is_identity:
        kind = "identity"
    elif is_reversed:
        kind = "reversed"
    elif n != ue_non_imp:
        kind = "count_diff"
    else:
        kind = "permuted"

    return masks, ue_non_imp, kind


def rank_pak_path(rel_no_ext: str) -> tuple[int, str]:
    """Prefers SanAndreas/Environment meshes over Collision/Originals/GTA3/ViceCity duplicates."""
    low = rel_no_ext.lower()
    if low.startswith("gameface/content/sanandreas/environment/"):
        if "/collision/" not in low and "/originals/" not in low:
            return (0, low)
        return (2, low)
    if low.startswith("gameface/content/sanandreas/"):
        if "/collision/" not in low and "/originals/" not in low and "/cutscene/" not in low:
            return (1, low)
        return (2, low)
    if low.startswith("gameface/content/common/"):
        return (3, low)
    return (4, low)


def index_pak_static_meshes(repak_bin: Path, pak_path: Path) -> dict[str, str]:
    """Lists pakchunk0 once and maps lowercase SM_<stem> -> best pak path (without extension)."""
    out = subprocess.check_output([str(repak_bin), "list", str(pak_path)], text=True)
    uassets: set[str] = set()
    uexps: set[str] = set()
    for line in out.splitlines():
        if line.endswith(".uasset"):
            uassets.add(line[:-7])
        elif line.endswith(".uexp"):
            uexps.add(line[:-5])

    candidates: dict[str, list[str]] = {}
    for base in uassets & uexps:
        fname = base.rsplit("/", 1)[-1]
        fl = fname.lower()
        if fl.startswith("sm_") and not fl.endswith("_collision"):
            stem = fl[3:]
            candidates.setdefault(stem, []).append(base)

    best: dict[str, str] = {}
    for stem, paths in candidates.items():
        paths.sort(key=rank_pak_path)
        best[stem] = paths[0]
    return best


def serialize_slotmap(entries: list[tuple[int, int, int, list[int]]]) -> bytes:
    """
    Serializes sorted entries [(modelId, dffCount, ueNonImpCount, masks), ...] into SMSM v1 binary format.
    Header (16 bytes): magic(4), version(u16), flags(u16), entryCount(u32), crc32(u32).
    Directory (entryCount * 8 bytes): modelId(u16), dffCount(u8), ueNonImpCount(u8), maskOffset(u32).
    Masks (sum(dffCount) * 2 bytes): uint16_t ueSlotMask[].
    CRC32 is IEEE 802.3 over header[0..12] + payload[16..end].
    """
    entries_sorted = sorted(entries, key=lambda e: e[0])
    dir_buf = bytearray()
    mask_buf = bytearray()
    mask_offset = 0
    for model_id, dff_count, ue_non_imp, masks in entries_sorted:
        assert 0 <= model_id <= 0xFFFF
        assert 0 <= dff_count <= MAX_SLOTS
        assert len(masks) == dff_count
        dir_buf += struct.pack("<HBBI", model_id, dff_count, min(ue_non_imp, 255), mask_offset)
        for m in masks:
            mask_buf += struct.pack("<H", m & 0xFFFF)
        mask_offset += dff_count

    header_prefix = struct.pack("<4sHHI", SLOTMAP_MAGIC, SLOTMAP_VERSION, SLOTMAP_FLAGS, len(entries_sorted))
    payload = bytes(dir_buf) + bytes(mask_buf)
    crc = zlib.crc32(payload, zlib.crc32(header_prefix)) & 0xFFFFFFFF
    return header_prefix + struct.pack("<I", crc) + payload


def main() -> None:
    t0 = time.time()
    ap = argparse.ArgumentParser(description="Build sampde_slotmap.dat from classic GTA SA DFFs and DE pakchunk0.")
    ap.add_argument("--gta-sa", type=Path, default=DEFAULT_GTA_SA)
    ap.add_argument("--pak", type=Path, default=DEFAULT_PAK)
    ap.add_argument("--repak", type=Path, default=DEFAULT_REPAK)
    ap.add_argument("--out", type=Path, default=DEFAULT_OUT)
    ap.add_argument("--batch-size", type=int, default=1500)
    ap.add_argument("--verify-ids", default="9314,9191,7313,3757,1294,995,2183")
    args = ap.parse_args()

    verify_ids = [int(x) for x in args.verify_ids.split(",") if x.strip()]

    print(f"[slotmap] Scanning classic IDE models in {args.gta_sa} ...")
    ide_models = parse_ide_models(args.gta_sa)
    print(f"[slotmap] Parsed {len(ide_models)} classic IDE models (0..{MAX_VANILLA_MODEL_ID}).")

    sa_models_dir = args.gta_sa / "models"
    img_idx: dict[str, tuple[Path, int, int]] = {}
    for img_name in ("gta3.img", "gta_int.img"):
        for k, v in unpack_img_index(sa_models_dir / img_name).items():
            if k.endswith(".dff"):
                img_idx.setdefault(k[:-4], v)

    print(f"[slotmap] Indexing SM_* assets in {args.pak} ...")
    pak_sm = index_pak_static_meshes(args.repak, args.pak)
    print(f"[slotmap] Found {len(pak_sm)} unique SM_* static meshes in pakchunk0.")

    # Read classic DFF material lists for all models present in both IMG and pakchunk0
    reader = ImgReader()
    work_items: list[tuple[int, str, str, list[str], str]] = []
    try:
        for mid in sorted(ide_models):
            dff_name, txd_name = ide_models[mid]
            key = dff_name.lower()
            img_entry = img_idx.get(key)
            pak_base = pak_sm.get(key)
            if img_entry is None or pak_base is None:
                continue
            dff_mats = parse_dff_materials(reader.read(img_entry))
            if not dff_mats:
                continue
            work_items.append((mid, dff_name, txd_name.lower(), dff_mats, pak_base))
    finally:
        reader.close()

    print(f"[slotmap] Paired {len(work_items)} classic DFF <-> DE SM_* models. Extracting UE4 StaticMaterials ...")

    # Group unique pak_base paths by parent directory so repak only evaluates a handful of globs per batch
    by_dir: dict[str, list[str]] = {}
    for base in sorted({w[4] for w in work_items}):
        parent = base.rsplit("/", 1)[0]
        by_dir.setdefault(parent, []).append(base)

    dirs_sorted = sorted(by_dir)
    dir_batch_size = 8
    ue_mats_by_base: dict[str, list[dict[str, str]]] = {}

    for d_start in range(0, len(dirs_sorted), dir_batch_size):
        dir_batch = dirs_sorted[d_start : d_start + dir_batch_size]
        with tempfile.TemporaryDirectory(prefix="sampde_slotmap_") as td:
            cmd = [str(args.repak), "unpack", "-q", "-o", td]
            for d in dir_batch:
                cmd.extend(["-i", d + "/SM_*.uasset", "-i", d + "/SM_*.uexp"])
            cmd.append(str(args.pak))
            subprocess.run(cmd, check=True)
            td_path = Path(td)
            for d in dir_batch:
                for base in by_dir[d]:
                    ua_p = td_path / (base + ".uasset")
                    ue_p = td_path / (base + ".uexp")
                    if ua_p.is_file() and ue_p.is_file():
                        ue_mats_by_base[base] = parse_uasset_static_materials(ua_p.read_bytes(), ue_p.read_bytes())

    stats = {
        "scanned": 0,
        "single_mat_identity": 0,
        "multi_mat_total": 0,
        "multi_mat_identity": 0,
        "multi_mat_reversed": 0,
        "multi_mat_permuted": 0,
        "count_diff": 0,
        "emitted": 0,
    }
    emitted_entries: list[tuple[int, int, int, list[int]]] = []
    verify_details: dict[int, str] = {}

    for mid, dff_name, txd_lower, dff_mats, pak_base in work_items:
        ue_slots = ue_mats_by_base.get(pak_base)
        if not ue_slots:
            continue
        stats["scanned"] += 1
        masks, ue_non_imp, kind = match_slots(dff_mats, ue_slots, txd_lower)
        dff_count = min(len(dff_mats), MAX_SLOTS)

        if dff_count == 1 and ue_non_imp == 1 and kind == "identity":
            stats["single_mat_identity"] += 1
        else:
            if dff_count > 1 or ue_non_imp > 1:
                stats["multi_mat_total"] += 1
            if kind == "identity":
                stats["multi_mat_identity"] += 1
            elif kind == "reversed":
                stats["multi_mat_reversed"] += 1
            elif kind == "count_diff":
                stats["count_diff"] += 1
            else:
                stats["multi_mat_permuted"] += 1
            # Emit ALL multi-material models (including identity) and ALL count_diff/non-identity models
            # so runtime lookup is 100% unambiguous when loaded.
            emitted_entries.append((mid, dff_count, ue_non_imp, masks))

        if mid in verify_ids:
            ue_summary = [s.get("MaterialInterface", s.get("MaterialSlotName", "?")) for s in ue_slots]
            mask_hex = [f"0x{m:04X}" for m in masks]
            verify_details[mid] = (
                f"  model {mid:5d} ({dff_name}): kind={kind}, dffCount={dff_count}, ueTotal={len(ue_slots)}, "
                f"ueNonImp={ue_non_imp}\n"
                f"    DFF: {dff_mats[:MAX_SLOTS]}\n"
                f"    UE4: {ue_summary[:MAX_SLOTS]}\n"
                f"    MAP: {mask_hex}"
            )

    stats["emitted"] = len(emitted_entries)
    blob = serialize_slotmap(emitted_entries)

    args.out.parent.mkdir(parents=True, exist_ok=True)
    tmp_out = args.out.with_suffix(args.out.suffix + ".new")
    tmp_out.write_bytes(blob)
    os.replace(tmp_out, args.out)

    elapsed = time.time() - t0
    print(f"\n[slotmap] Summary ({elapsed:.2f}s):")
    print(f"  Total vanilla models scanned: {stats['scanned']}")
    print(f"  Single-material identity:     {stats['single_mat_identity']} (omitted)")
    print(f"  Multi-material models found:  {stats['multi_mat_total']}")
    print(f"    - reversed (exact):         {stats['multi_mat_reversed']}")
    print(f"    - identity (same order):    {stats['multi_mat_identity']}")
    print(f"    - permuted (same count):    {stats['multi_mat_permuted']}")
    print(f"    - count_diff:               {stats['count_diff']}")
    print(f"  Entries emitted to table:     {stats['emitted']}")
    print(f"  Output file:                  {args.out} ({len(blob) / 1024.0:.2f} KB, {len(blob)} bytes)")

    print("\n[slotmap] Key SBC model verification:")
    for mid in verify_ids:
        print(verify_details.get(mid, f"  model {mid:5d}: NOT FOUND"))


if __name__ == "__main__":
    main()
