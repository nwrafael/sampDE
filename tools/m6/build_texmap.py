#!/usr/bin/env python3
# SPDX-License-Identifier: MPL-2.0
"""Offline generator for sampde_texmap.dat (zero-pak-bloat classic GTA SA texture index).

Indexes UTexture2D and UMaterialInterface assets across:
  1. pakchunk0-WindowsNoEditor.pak (DE native SanAndreas + GTA3/ViceCity/Common)
  2. sampde_vanilla_fallback_P.pak (cooked classic fallback textures T_[M_]<stem>_<8hex>)
  3. sampde_models_P.pak           (SA-MP custom MIs including _2s two-sided variants & textures)

Binary format (`TXMP` v1, little-endian, naturally aligned for zero-UB C++ reads):

    #pragma pack(push, 1)
    struct TexMapHeader {
        uint32_t magic;       // 'TXMP' (0x504D5854)
        uint32_t version;     // 1
        uint32_t dirCount;    // number of unique UE directory prefixes in dirTable
        uint32_t entryCount;  // number of TexMapEntry records sorted ascending by keyHash
        uint32_t dirTableOff; // offset to dirCount null-terminated UTF-8 dir prefixes
        uint32_t entriesOff;  // 8-byte aligned offset to entryCount TexMapEntry structs
        uint32_t namesOff;    // offset to null-terminated UTF-8 asset names
        uint32_t crc32;       // IEEE CRC32 of bytes [32..fileSize)
    };
    static_assert(sizeof(TexMapHeader) == 32);

    struct TexMapEntry {
        uint64_t keyHash;     // 64-bit FNV-1a(lowercase key: "<stem>", "<txd>/<tex>", or "custom/<txd>_<tex>")
        uint32_t nameOff;     // byte offset relative to namesOff -> null-terminated UTF-8 asset name
        uint16_t dirIdx;      // index into dirTable (0..dirCount-1)
        uint8_t  isMaterial;  // 0 = UTexture2D, 1 = UMaterialInterface
        uint8_t  pad;         // 0
    };
    static_assert(sizeof(TexMapEntry) == 16);
    #pragma pack(pop)

Full UE object path reconstructed at runtime:
    std::string(dirs[entry.dirIdx]) + name + "." + name
"""

from __future__ import annotations

import argparse
import re
import struct
import subprocess
import time
import zlib
from pathlib import Path

TEXMAP_MAGIC = 0x504D5854  # "TXMP"
TEXMAP_VERSION = 1

FNV1A_64_OFFSET = 0xCBF29CE484222325
FNV1A_64_PRIME = 0x00000100000001B3
MASK64 = 0xFFFFFFFFFFFFFFFF

DEFAULT_DE_PAK = Path(
    "/mnt/Games/gta-trilogy/GTA - The Trilogy - DE/"
    "GTA San Andreas - The Definitive Edition/Gameface/Content/Paks/pakchunk0-WindowsNoEditor.pak"
)
DEFAULT_MODELS_PAK = Path("/home/sway/Documents/sampde/.dev/stage/models/sampde_models_P.pak")
DEFAULT_FALLBACK_PAK = Path("/home/sway/Documents/sampde/.dev/scratch/iter2-cook-out/sampde_vanilla_fallback_P.pak")
DEFAULT_REPAK = Path("/home/sway/Documents/sampde/.dev/tools/bin/repak")
DEFAULT_GTA_SA = Path("/home/sway/Documents/sampde/gtasanrip/GTA San Andreas RIP")
DEFAULT_OUT = Path("/home/sway/Documents/sampde/.dev/scratch/iter2-cook-out/sampde_texmap.dat")

# Non-diffuse texture suffixes to ignore when indexing raw T_<stem>
NON_DIFFUSE_SUFFIXES = (
    "_n",
    "_nm",
    "_normal",
    "_normals",
    "_orm",
    "_m",
    "_r",
    "_s",
    "_a",
    "_e",
    "_ao",
    "_h",
    "_mask",
    "_roughness",
    "_metallic",
    "_spec",
    "_specular",
    "_emissive",
    "_height",
    "_bump",
    "_disp",
    "_opacity",
    "_alpha",
    "_detail",
    "_lut",
)

# Priority tiers (higher number = higher priority)
PRIO_DE_SA_BC_WORLD = 100
PRIO_DE_SA_BC_OTHER = 90
PRIO_DE_SA_BC_LOW = 80  # UI / Impostor / menu / Frontend
PRIO_DE_SA_DIFFUSE = 70
PRIO_DE_SA_RAW = 65
PRIO_FALLBACK_TEX = 60
PRIO_DE_SA_MI = 50
PRIO_DE_OTHER_BC = 40  # GTA3 / ViceCity / Common
PRIO_CUSTOM_MI_2S = 95
PRIO_CUSTOM_MI = 90
PRIO_CUSTOM_TEX = 80
PRIO_ALIAS = 30

RE_FALLBACK_TEX = re.compile(r"^T_(?:M_)?(.+)_([0-9a-f]{8})(?:_\d+)?$", re.IGNORECASE)
RE_CUSTOM_MI = re.compile(r"^MI_(.+)_b([0-3])(_2s)?(?:_[0-9a-f]{6,8})?$", re.IGNORECASE)
RE_CUSTOM_TEX = re.compile(r"^T_(.+)$", re.IGNORECASE)


def fnv1a64(key: str) -> int:
    h = FNV1A_64_OFFSET
    for b in key.encode("utf-8"):
        h ^= b
        h = (h * FNV1A_64_PRIME) & MASK64
    return h


def sanitize_token(name: str) -> str:
    return re.sub(r"[^a-z0-9_]", "_", name.strip().lower()).strip("_")


def repak_list_uassets(repak: Path, pak: Path) -> list[str]:
    """Returns all Gameface/Content/.../*.uasset paths inside a pak."""
    out = subprocess.check_output([str(repak), "list", str(pak)], text=True)
    res: list[str] = []
    for line in out.splitlines():
        if line.endswith(".uasset") and line.startswith("Gameface/Content/"):
            res.append(line)
    return res


def split_ue_path(pak_rel: str) -> tuple[str, str]:
    """Converts 'Gameface/Content/Foo/Bar/T_x_BC.uasset' -> ('/Game/Foo/Bar/', 'T_x_BC')."""
    rel = pak_rel[len("Gameface/Content/") : -len(".uasset")]
    if "/" in rel:
        d, name = rel.rsplit("/", 1)
        return f"/Game/{d}/", name
    return "/Game/", rel


def classify_sa_bc_dir_prio(ue_dir: str) -> int:
    low = ue_dir.lower()
    if any(tok in low for tok in ("/ui/", "/impostor", "/menu/", "/frontend/", "/hud/", "/loading")):
        return PRIO_DE_SA_BC_LOW
    if "/textures/gta3/" in low or "/textures/gta_int/" in low:
        return PRIO_DE_SA_BC_WORLD
    return PRIO_DE_SA_BC_OTHER


def build_index(
    repak: Path,
    de_pak: Path,
    models_pak: Path | None,
    fallback_pak: Path | None,
) -> tuple[dict[str, tuple[int, str, str, int]], dict[str, int]]:
    """Builds {key_lower: (priority, ue_dir, asset_name, is_material)} across all 3 paks."""
    best: dict[str, tuple[int, str, str, int]] = {}
    stats: dict[str, int] = {
        "de_sa_bc": 0,
        "de_sa_diffuse_raw": 0,
        "de_sa_mi": 0,
        "de_other_bc": 0,
        "fallback_tex": 0,
        "custom_mi": 0,
        "custom_mi_2s": 0,
        "custom_tex": 0,
    }

    def put(key: str, prio: int, ue_dir: str, asset_name: str, is_material: int) -> None:
        if not key:
            return
        cur = best.get(key)
        if cur is None or prio > cur[0] or (prio == cur[0] and (ue_dir, asset_name) < (cur[1], cur[2])):
            best[key] = (prio, ue_dir, asset_name, is_material)

    # 1. pakchunk0-WindowsNoEditor.pak
    de_assets = repak_list_uassets(repak, de_pak)
    for rel in de_assets:
        ue_dir, name = split_ue_path(rel)
        low_name = name.lower()

        if ue_dir.startswith("/Game/SanAndreas/"):
            if low_name.startswith("t_") and low_name.endswith("_bc") and len(low_name) > 5:
                stem = low_name[2:-3]
                prio = classify_sa_bc_dir_prio(ue_dir)
                put(stem, prio, ue_dir, name, 0)
                stats["de_sa_bc"] += 1
            elif low_name.startswith("t_") and low_name.endswith("_diffuse") and len(low_name) > 10:
                stem = low_name[2:-8]
                put(stem, PRIO_DE_SA_DIFFUSE, ue_dir, name, 0)
                stats["de_sa_diffuse_raw"] += 1
            elif low_name.startswith("t_") and len(low_name) > 2:
                if not any(low_name.endswith(sfx) for sfx in NON_DIFFUSE_SUFFIXES):
                    stem = low_name[2:]
                    put(stem, PRIO_DE_SA_RAW, ue_dir, name, 0)
                    stats["de_sa_diffuse_raw"] += 1
            elif low_name.startswith("mi_") and len(low_name) > 3:
                stem = low_name[3:]
                put(stem, PRIO_DE_SA_MI, ue_dir, name, 1)
                stats["de_sa_mi"] += 1
        elif (
            ue_dir.startswith("/Game/GTA3/")
            or ue_dir.startswith("/Game/ViceCity/")
            or ue_dir.startswith("/Game/Common/")
        ):
            if low_name.startswith("t_") and low_name.endswith("_bc") and len(low_name) > 5:
                stem = low_name[2:-3]
                put(stem, PRIO_DE_OTHER_BC, ue_dir, name, 0)
                stats["de_other_bc"] += 1

    # 2. sampde_vanilla_fallback_P.pak (T_[M_]<stem>_<8hex>)
    if fallback_pak is not None and fallback_pak.exists():
        fb_assets = repak_list_uassets(repak, fallback_pak)
        for rel in fb_assets:
            ue_dir, name = split_ue_path(rel)
            if "/Textures/" not in ue_dir or name == "T_White":
                continue
            m = RE_FALLBACK_TEX.match(name)
            if m:
                stem = m.group(1).lower()
                put(stem, PRIO_FALLBACK_TEX, ue_dir, name, 0)
                stats["fallback_tex"] += 1

    # 3. sampde_models_P.pak (SA-MP custom MIs including _2s + textures)
    custom_assets_by_name: dict[str, tuple[str, str, int]] = {}
    if models_pak is not None and models_pak.exists():
        cm_assets = repak_list_uassets(repak, models_pak)
        for rel in cm_assets:
            ue_dir, name = split_ue_path(rel)
            if "/Materials/" in ue_dir:
                if name.startswith("MI_Solid_"):
                    continue
                m = RE_CUSTOM_MI.match(name)
                if not m:
                    continue
                joined = m.group(1).lower()
                blend = int(m.group(2))
                is_2s = bool(m.group(3))
                # Prefer lower blend mode (_b0 > _b1 > _b2 > _b3), and preserve _2s variants
                prio = (PRIO_CUSTOM_MI_2S if is_2s else PRIO_CUSTOM_MI) - blend
                # Unambiguous joined key: "custom/<txd>_<tex>"
                put(f"custom/{joined}", prio, ue_dir, name, 1)
                if joined.startswith("m_"):
                    put(f"custom/{joined[2:]}", prio, ue_dir, name, 1)
                # Also index "<txd>/<tex>" split on first underscore (covers single-token TXDs like xmastree1/goldplated1)
                if "_" in joined:
                    t_head, t_tail = joined.split("_", 1)
                    put(f"{t_head}/{t_tail}", prio, ue_dir, name, 1)
                custom_assets_by_name[name.lower()] = (ue_dir, name, 1)
                stats["custom_mi"] += 1
                if is_2s:
                    stats["custom_mi_2s"] += 1
            elif "/Textures/" in ue_dir:
                if name == "T_White":
                    continue
                m = RE_CUSTOM_TEX.match(name)
                if not m:
                    continue
                joined = m.group(1).lower()
                put(f"custom/{joined}", PRIO_CUSTOM_TEX, ue_dir, name, 0)
                if joined.startswith("m_"):
                    put(f"custom/{joined[2:]}", PRIO_CUSTOM_TEX, ue_dir, name, 0)
                if "_" in joined:
                    t_head, t_tail = joined.split("_", 1)
                    put(f"{t_head}/{t_tail}", PRIO_CUSTOM_TEX, ue_dir, name, 0)
                custom_assets_by_name[name.lower()] = (ue_dir, name, 0)
                stats["custom_tex"] += 1

    # 4. Curated fallback aliases for well-known SA-MP textures missing from DE pakchunk0
    curated_aliases = [
        ("goldplate", "t_xmastree1_goldplated1"),
        ("goldplate", "mi_xmastree1_goldplated1_b0_2s"),
        ("black32", "t_camera1_black32"),
    ]
    for alias_key, target_lower in curated_aliases:
        if target_lower in custom_assets_by_name:
            u_dir, u_name, is_mat = custom_assets_by_name[target_lower]
            put(alias_key, PRIO_ALIAS, u_dir, u_name, is_mat)

    return best, stats


def write_texmap(out_path: Path, best: dict[str, tuple[int, str, str, int]]) -> dict[str, int]:
    """Serializes the sorted TXMP v1 binary file and verifies zero 64-bit FNV-1a collisions."""
    # Check 64-bit FNV-1a hash collisions before serializing
    hash_to_key: dict[int, str] = {}
    collisions: list[tuple[int, str, str]] = []
    hashed_items: list[tuple[int, str, str, str, int]] = []
    for key, (_prio, ue_dir, asset_name, is_mat) in best.items():
        h = fnv1a64(key)
        prev = hash_to_key.get(h)
        if prev is not None and prev != key:
            collisions.append((h, prev, key))
        else:
            hash_to_key[h] = key
            hashed_items.append((h, key, ue_dir, asset_name, is_mat))

    if collisions:
        raise RuntimeError(f"64-bit FNV-1a hash collision detected ({len(collisions)}): {collisions[:5]}")

    hashed_items.sort(key=lambda x: x[0])

    # Build unique dir table
    unique_dirs = sorted({item[2] for item in hashed_items})
    if len(unique_dirs) > 65535:
        raise RuntimeError(f"Too many unique UE directories for uint16 dirIdx: {len(unique_dirs)}")
    dir_to_idx = {d: i for i, d in enumerate(unique_dirs)}
    dir_blob = b"".join(d.encode("utf-8") + b"\x00" for d in unique_dirs)

    # Deduplicate asset names in names table
    name_to_off: dict[str, int] = {}
    name_chunks: list[bytes] = []
    cur_name_off = 0
    entry_bytes = bytearray()

    for h, _key, ue_dir, asset_name, is_mat in hashed_items:
        noff = name_to_off.get(asset_name)
        if noff is None:
            noff = cur_name_off
            name_to_off[asset_name] = noff
            nb = asset_name.encode("utf-8") + b"\x00"
            name_chunks.append(nb)
            cur_name_off += len(nb)
        entry_bytes.extend(struct.pack("<QIHBB", h, noff, dir_to_idx[ue_dir], is_mat, 0))

    names_blob = b"".join(name_chunks)

    hdr_size = 32
    dir_table_off = hdr_size
    # Pad dir_blob to 8-byte alignment so entriesOff is naturally aligned for uint64_t keyHash
    dir_pad = (8 - ((dir_table_off + len(dir_blob)) % 8)) % 8
    entries_off = dir_table_off + len(dir_blob) + dir_pad
    names_off = entries_off + len(entry_bytes)

    payload = dir_blob + (b"\x00" * dir_pad) + bytes(entry_bytes) + names_blob
    crc = zlib.crc32(payload) & 0xFFFFFFFF

    header = struct.pack(
        "<IIIIIIII",
        TEXMAP_MAGIC,
        TEXMAP_VERSION,
        len(unique_dirs),
        len(hashed_items),
        dir_table_off,
        entries_off,
        names_off,
        crc,
    )

    out_path.parent.mkdir(parents=True, exist_ok=True)
    out_path.write_bytes(header + payload)

    return {
        "file_bytes": len(header) + len(payload),
        "dir_count": len(unique_dirs),
        "entry_count": len(hashed_items),
        "unique_names": len(name_to_off),
        "crc32": crc,
        "collisions": 0,
    }


class TexMapReader:
    """Reference reader mirroring the C++ binary search + normalization pipeline for self-testing."""

    RES_SUFFIXES = ("_1024", "_512", "_256", "_128", "_64", "_32")
    REG_SUFFIXES = ("_lae", "_law", "_lan", "_las", "_sfe", "_sfw", "_lve", "_lvw", "_la", "_sf", "_lv")
    SPLIT_SUFFIXES = ("wall1", "1", "door1", "win1", "a", "_a")

    def __init__(self, path: Path) -> None:
        buf = path.read_bytes()
        magic, ver, dir_cnt, entry_cnt, dir_off, entries_off, names_off, crc = struct.unpack_from("<IIIIIIII", buf, 0)
        assert magic == TEXMAP_MAGIC, f"Bad magic: {hex(magic)}"
        assert ver == TEXMAP_VERSION, f"Bad version: {ver}"
        calc_crc = zlib.crc32(buf[32:]) & 0xFFFFFFFF
        assert calc_crc == crc, f"CRC32 mismatch: {hex(calc_crc)} != {hex(crc)}"
        assert entries_off % 8 == 0, f"entriesOff not 8-byte aligned: {entries_off}"

        self.dirs: list[str] = []
        p = dir_off
        for _ in range(dir_cnt):
            z = buf.index(0, p)
            self.dirs.append(buf[p:z].decode("utf-8"))
            p = z + 1

        self.hashes: list[int] = []
        self.entries: list[tuple[int, int, int]] = []
        prev_h = -1
        for i in range(entry_cnt):
            h, noff, didx, is_mat, _pad = struct.unpack_from("<QIHBB", buf, entries_off + i * 16)
            assert h > prev_h, f"Entries not strictly sorted at {i}: {h} <= {prev_h}"
            prev_h = h
            self.hashes.append(h)
            self.entries.append((noff, didx, is_mat))

        self.names_buf = buf[names_off:]

    def lookup_exact(self, key: str) -> tuple[str, int] | None:
        import bisect

        h = fnv1a64(key.lower())
        idx = bisect.bisect_left(self.hashes, h)
        if idx < len(self.hashes) and self.hashes[idx] == h:
            noff, didx, is_mat = self.entries[idx]
            z = self.names_buf.index(0, noff)
            name = self.names_buf[noff:z].decode("utf-8")
            return f"{self.dirs[didx]}{name}.{name}", is_mat
        return None

    def resolve_runtime(self, tex_raw: str, txd_raw: str = "") -> tuple[str, int] | None:
        tex = sanitize_token(tex_raw)
        txd = sanitize_token(txd_raw) if txd_raw else ""
        if txd and txd != "none":
            r = self.lookup_exact(f"custom/{txd}_{tex}") or self.lookup_exact(f"{txd}/{tex}")
            if r:
                return r
        # Exact stem
        r = self.lookup_exact(tex)
        if r:
            return r
        # Tier 3 deterministic normalization
        cands: list[str] = []
        if tex.endswith("_copy") and len(tex) > 5:
            cands.append(tex[:-5])
        for sfx in self.RES_SUFFIXES:
            if tex.endswith(sfx) and len(tex) > len(sfx):
                cands.append(tex[: -len(sfx)])
        for sfx in self.REG_SUFFIXES:
            if tex.endswith(sfx) and len(tex) > len(sfx):
                cands.append(tex[: -len(sfx)])
        for sfx in self.SPLIT_SUFFIXES:
            cands.append(tex + sfx)
        if tex.endswith("_alpha") and len(tex) > 6:
            cands.append(tex[:-6])
        for c in cands:
            r = self.lookup_exact(c)
            if r:
                return r
        return None


def scan_classic_img_textures(gta_sa_dir: Path) -> set[str]:
    """Extracts all unique sanitized texture names from classic gta3.img + gta_int.img .txd archives."""
    import sys

    script_dir = str(Path(__file__).resolve().parent)
    if script_dir not in sys.path:
        sys.path.insert(0, script_dir)
    import extract_vanilla as ev

    all_tex: set[str] = set()
    reader = ev.ImgReader()
    for img_name in ("gta3.img", "gta_int.img"):
        idx = ev.unpack_img_index(gta_sa_dir / "models" / img_name)
        for k, loc in idx.items():
            if k.endswith(".txd"):
                for tn in ev.scan_txd_names(reader.read(loc)):
                    st = sanitize_token(tn)
                    if st:
                        all_tex.add(st)
    reader.close()
    return all_tex


def run_self_check(out_path: Path, gta_sa_dir: Path | None) -> None:
    tm = TexMapReader(out_path)

    # Required spot-check assertions from spec Part 2.2 & Step 1
    checks = [
        ("sl_dtbuild1", ""),
        ("hedge2_256", ""),
        ("goldplate", ""),
        ("goldplated1", "xmastree1"),
        ("black32", ""),
        ("black64", ""),
    ]
    for tex, txd in checks:
        res = tm.resolve_runtime(tex, txd)
        label = f"{txd}/{tex}" if txd else tex
        assert res is not None, f"Self-check failed: '{label}' did not resolve!"
        print(f"  [OK] {label:24s} -> {res[0]} (isMaterial={res[1]})")

    if gta_sa_dir is not None and (gta_sa_dir / "models" / "gta3.img").exists():
        classic_tex = scan_classic_img_textures(gta_sa_dir)
        resolved = sum(1 for t in classic_tex if tm.resolve_runtime(t) is not None)
        pct = 100.0 * resolved / max(1, len(classic_tex))
        print(f"  [OK] Classic IMG coverage: {resolved:,} / {len(classic_tex):,} ({pct:.2f}%)")
        assert resolved >= 11600, f"Classic IMG coverage too low: {resolved} < 11600"
        assert pct >= 90.7, f"Classic IMG coverage pct too low: {pct:.2f}% < 90.7%"


def main() -> None:
    t0 = time.time()
    ap = argparse.ArgumentParser(description="Build sampde_texmap.dat classic texture index across all 3 paks.")
    ap.add_argument("--de-pak", type=Path, default=DEFAULT_DE_PAK)
    ap.add_argument("--models-pak", type=Path, default=DEFAULT_MODELS_PAK)
    ap.add_argument("--fallback-pak", type=Path, default=DEFAULT_FALLBACK_PAK)
    ap.add_argument("--repak", type=Path, default=DEFAULT_REPAK)
    ap.add_argument("--gta-sa", type=Path, default=DEFAULT_GTA_SA)
    ap.add_argument("--out", type=Path, default=DEFAULT_OUT)
    ap.add_argument("--no-self-check", action="store_true")
    args = ap.parse_args()

    best, stats = build_index(args.repak, args.de_pak, args.models_pak, args.fallback_pak)
    info = write_texmap(args.out, best)
    dt = time.time() - t0
    print(
        f"Wrote {args.out} ({info['file_bytes']:,} B, {info['file_bytes'] / 1024:.1f} KB) in {dt:.1f}s: "
        f"{info['entry_count']:,} entries, {info['dir_count']} dirs, {info['unique_names']:,} unique names, "
        f"crc32=0x{info['crc32']:08x}, collisions={info['collisions']}"
    )
    print(
        f"  Sources: DE SA BC={stats['de_sa_bc']:,}, DE SA Diff/Raw={stats['de_sa_diffuse_raw']:,}, "
        f"DE SA MI={stats['de_sa_mi']:,}, DE Other BC={stats['de_other_bc']:,}, "
        f"Fallback Tex={stats['fallback_tex']:,}, Custom MI={stats['custom_mi']:,} (2s={stats['custom_mi_2s']}), "
        f"Custom Tex={stats['custom_tex']:,}"
    )

    if not args.no_self_check:
        run_self_check(args.out, args.gta_sa)


if __name__ == "__main__":
    main()
