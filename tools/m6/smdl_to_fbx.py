#!/usr/bin/env python3
# SPDX-License-Identifier: MPL-2.0
"""Converts .dev/custom-models .smdl meshes to ASCII FBX 7.4 and generates cook_plan.json."""

import argparse
import json
import re
import struct
from pathlib import Path

import numpy as np
from PIL import Image

PACK_TEXTURE_ENTRY_SIZE = 104
MESH_FLAG_NO_CULL = 1 << 4
BLEND_OPAQUE = 0
BLEND_MASKED = 1
BLEND_TRANSLUCENT = 2
BLEND_ADDITIVE = 3


def classify_texture_alpha(alpha_np: np.ndarray) -> int:
    """Classifies an 8-bit alpha channel into BLEND_OPAQUE / BLEND_MASKED / BLEND_TRANSLUCENT.

    Anti-aliased alpha-cutout textures (foliage, trees, fences, barbed wire, grates, decals)
    with >= 2% transparent cutout background (A <= 16) and solid foreground (max A >= 128)
    must use BLEND_MASKED (MI_Env_Masked_Base) rather than BLEND_TRANSLUCENT (MI_Env_Trans_Base).
    """
    if int(alpha_np.min()) >= 250:
        return BLEND_OPAQUE
    binary_ratio = float(np.mean((alpha_np <= 16) | (alpha_np >= 240)))
    if binary_ratio >= 0.96:
        return BLEND_MASKED
    if float(np.mean(alpha_np <= 16)) >= 0.02 and int(alpha_np.max()) >= 128:
        return BLEND_MASKED
    return BLEND_TRANSLUCENT


def classify_blend_mode(ide_flags: int, alpha_byte: int, tex_alpha: int) -> int:
    """Classifies section blend mode from GTA SA IDE flags, material alpha, and texture alpha.

    GTA SA IDE flags: 0x04=DRAW_LAST, 0x08=ADDITIVE, 0x80=NO_FADE (not additive), 0x200000=NO_CULL.
    Recomputes from raw SMDL header/texture metadata so legacy .smdl files emitted with the
    0x80/0x08 bitmask typo (114 SA-MP models including SAMPRoadSign1..47) cook with proper opaque,
    masked, or translucent materials instead of MI_Emissive_Additive_Base.
    """
    if ide_flags & 0x08:
        return BLEND_ADDITIVE
    if alpha_byte < 250 or tex_alpha == BLEND_TRANSLUCENT:
        return BLEND_TRANSLUCENT
    if tex_alpha == BLEND_MASKED:
        return BLEND_MASKED
    if (ide_flags & 0x04) and tex_alpha != BLEND_OPAQUE:
        return BLEND_TRANSLUCENT
    return BLEND_OPAQUE


def sanitize_name(name: str) -> str:
    s = re.sub(r"[^A-Za-z0-9_]", "_", name.strip())
    if not s or s[0].isdigit():
        s = "M_" + s
    return s


def read_pack_textures(pack_path: Path, custom_dir: Path) -> list[dict]:
    raw = pack_path.read_bytes()
    _, _, _, tcnt, _, _, _, toff, _, _, _ = struct.unpack_from("<IIIIIIQQQQQ", raw, 0)
    textures = []
    for i in range(tcnt):
        o = toff + i * PACK_TEXTURE_ENTRY_SIZE
        txd = raw[o : o + 32].split(b"\x00", 1)[0].decode("utf-8", errors="replace").lower()
        tex = raw[o + 32 : o + 64].split(b"\x00", 1)[0].decode("utf-8", errors="replace").lower()
        alpha_mode = raw[o + 70]
        is_fb = raw[o + 71]
        sub = "sa_fallback" if is_fb else "samp"
        png = custom_dir / "textures" / sub / txd / f"{tex}.png"
        if not png.exists():
            # Case-insensitive fallback inside txd folder
            tdir = custom_dir / "textures" / sub / txd
            if tdir.is_dir():
                for cand in tdir.glob("*.png"):
                    if cand.stem.lower() == tex:
                        png = cand
                        break
        textures.append({"txd": txd, "tex": tex, "alpha_mode": alpha_mode, "is_fb": bool(is_fb), "png": png})
    return textures


def parse_smdl(path: Path) -> dict:
    b = path.read_bytes()
    magic, ver, kind, flags, mid, nsec, nbone, nvert, nidx, ide_flags, draw_dist = struct.unpack_from(
        "<IHBBiHHIIIf", b, 0
    )
    assert magic == 0x4C444D53, f"Bad SMDL magic in {path}"
    mname = b[64:96].split(b"\x00", 1)[0].decode("utf-8", errors="replace")
    off = 160
    sections = []
    for _ in range(nsec):
        fidx, icnt = struct.unpack_from("<II", b, off)
        rgba = struct.unpack_from("<BBBB", b, off + 8)
        bm, uvsafe, ptex = struct.unpack_from("<BBH", b, off + 12)
        tex = b[off + 32 : off + 64].split(b"\x00", 1)[0].decode("utf-8", errors="replace")
        demi = b[off + 96 : off + 224].split(b"\x00", 1)[0].decode("utf-8", errors="replace")
        sections.append(
            {
                "first_index": fidx,
                "index_count": icnt,
                "rgba": rgba,
                "blend_mode": bm,
                "uv_safe": uvsafe,
                "pack_tex": ptex,
                "tex_name": tex,
                "de_mi": demi,
            }
        )
        off += 352

    vbytes = nvert * 56
    vdata = np.frombuffer(b[off : off + vbytes], dtype=np.uint8).reshape(nvert, 56)
    off += vbytes
    # pos(3f), normal(3f), tangent(4f), uv0(2f), colorDay(4B), colorNight(4B)
    floats = np.frombuffer(vdata[:, :48].tobytes(), dtype=np.float32).reshape(nvert, 12)
    pos_ue = floats[:, 0:3]
    norm_ue = floats[:, 3:6]
    uv0 = floats[:, 10:12]
    color_day = vdata[:, 48:52].astype(np.float32) / 255.0

    ibytes = nidx * 4
    indices = np.frombuffer(b[off : off + ibytes], dtype=np.uint32).copy()
    off += ibytes

    bones = []
    skin_verts = None
    if flags & 0x2 and nbone > 0:
        for _ in range(nbone):
            bid, pid = struct.unpack_from("<ii", b, off)
            bname = b[off + 8 : off + 40].split(b"\x00", 1)[0].decode("utf-8", errors="replace").replace(" ", "_")
            inv_m = np.array(struct.unpack_from("<16f", b, off + 40), dtype=np.float64).reshape(4, 4)
            bones.append({"id": bid, "parent": pid, "name": bname, "inv_bind": inv_m})
            off += 104
        # MeshSkinVertex: uint8 joints[4], float weights[4] (20 bytes)
        sv_raw = b[off : off + nvert * 20]
        joints = np.zeros((nvert, 4), dtype=np.uint8)
        weights = np.zeros((nvert, 4), dtype=np.float32)
        for vi in range(nvert):
            vo = vi * 20
            joints[vi] = struct.unpack_from("<4B", sv_raw, vo)
            weights[vi] = struct.unpack_from("<4f", sv_raw, vo + 4)
        skin_verts = (joints, weights)

    return {
        "id": mid,
        "flags": flags,
        "ide_flags": ide_flags,
        "name": mname,
        "sections": sections,
        "pos_ue": pos_ue,
        "norm_ue": norm_ue,
        "uv0": uv0,
        "color_day": color_day,
        "indices": indices,
        "bones": bones,
        "skin_verts": skin_verts,
    }


def decompose_trs_xyz_deg(mat4: np.ndarray) -> tuple[list[float], list[float], list[float]]:
    """Decomposes a row-major 4x4 affine matrix into (translation, XYZ Euler deg, scale)."""
    t = mat4[3, :3].tolist()
    r = mat4[:3, :3].copy()
    sx = float(np.linalg.norm(r[0])) or 1.0
    sy = float(np.linalg.norm(r[1])) or 1.0
    sz = float(np.linalg.norm(r[2])) or 1.0
    r[0] /= sx
    r[1] /= sy
    r[2] /= sz
    # Row-vector R = Rx(rx) * Ry(ry) * Rz(rz) => R.T column-vector = Rz * Ry * Rx
    # In row-major: R[0,2] = sin(ry) or -sin(ry)? Standard XYZ row-major:
    # Rx*Ry*Rz has R[0,2] = -sin(ry)? Wait:
    # Let's use column-vector M = R.T: M[2,0] = -sin(ry) -> ry = asin(-M[2,0]) = asin(-R[0,2])
    m = r.T
    sy_val = max(-1.0, min(1.0, float(-m[2, 0])))
    ry = np.arcsin(sy_val)
    if abs(abs(sy_val) - 1.0) > 1e-6:
        rx = np.arctan2(float(m[2, 1]), float(m[2, 2]))
        rz = np.arctan2(float(m[1, 0]), float(m[0, 0]))
    else:
        rx = np.arctan2(float(-m[1, 2]), float(m[1, 1]))
        rz = 0.0
    return t, [float(np.degrees(rx)), float(np.degrees(ry)), float(np.degrees(rz))], [sx, sy, sz]


def write_fbx(fbx_path: Path, mesh: dict, mat_names: list[str], sec_to_slot: list[int]) -> None:
    """Writes ASCII FBX 7.4 in MayaZUp cm coordinates matching UE4 import expectations."""
    pos_ue = mesh["pos_ue"]
    norm_ue = mesh["norm_ue"]
    uv0 = mesh["uv0"]
    col = mesh["color_day"]
    indices = mesh["indices"]
    sections = mesh["sections"]
    bones = mesh["bones"]
    is_skinned = len(bones) > 0

    nvert = len(pos_ue)
    # Convert UE4 LH (x, y, z) -> MayaZUp RH (x, -y, z)
    fbx_pos = np.column_stack([pos_ue[:, 0], -pos_ue[:, 1], pos_ue[:, 2]])
    fbx_norm = np.column_stack([norm_ue[:, 0], -norm_ue[:, 1], norm_ue[:, 2]])
    fbx_uv = np.column_stack([uv0[:, 0], 1.0 - uv0[:, 1]])
    if is_skinned:
        # GTA DFF ped vertices and SkinPLG matrices live in Pelvis/X-up space; align by Root inv_bind[0] so Root is Z-up matching DE SK_lapd1_skel.
        inv0 = bones[0]["inv_bind"]
        fbx_pos = (fbx_pos / 100.0 @ inv0[:3, :3] + inv0[3, :3]) * 100.0
        fbx_norm = fbx_norm @ inv0[:3, :3]

    poly_verts = []
    poly_mats = []
    for si, sec in enumerate(sections):
        slot = sec_to_slot[si]
        f0 = sec["first_index"]
        cnt = sec["index_count"]
        tris = indices[f0 : f0 + cnt].reshape(-1, 3)
        for i0, i1, i2 in tris:
            # Keep RH-CCW winding (i0, i1, i2); UE4 MayaZUp->LH Y-negation produces LH-CW (i0, i1, i2)
            poly_verts.append(f"{int(i0)},{int(i1)},{~int(i2)}")
            poly_mats.append(str(slot))

    if not poly_verts:
        poly_verts = ["0,1,~2"]
        poly_mats = ["0"]

    next_id = 1000

    def alloc_id() -> int:
        nonlocal next_id
        next_id += 1
        return next_id

    mesh_model_id = alloc_id()
    geom_id = alloc_id()
    mat_ids = [alloc_id() for _ in mat_names]

    n_models = 1 + (len(bones) if is_skinned else 0)
    n_deformers = (1 + len(bones)) if is_skinned else 0
    n_attrs = len(bones) if is_skinned else 0
    n_poses = 1 if is_skinned else 0
    total_defs = 1 + 1 + n_models + len(mat_names) + n_deformers + n_attrs + n_poses

    lines = [
        "; FBX 7.4.0 project file",
        "FBXHeaderExtension:  {",
        "\tFBXHeaderVersion: 1003",
        "\tFBXVersion: 7400",
        '\tCreator: "sampDE smdl_to_fbx"',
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
        f"\t\tCount: {n_models}",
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
    ]
    if is_skinned:
        lines.append(f'\tObjectType: "Deformer" {{\n\t\tCount: {n_deformers}\n\t}}')
        lines.append(f'\tObjectType: "NodeAttribute" {{\n\t\tCount: {n_attrs}\n\t}}')
        lines.append(f'\tObjectType: "Pose" {{\n\t\tCount: {n_poses}\n\t}}')
    lines.append("}")
    lines.append("Objects:  {")

    # Geometry
    lines.append(f'\tGeometry: {geom_id}, "Geometry::{mesh["name"]}", "Mesh" {{')
    lines.append(f"\t\tVertices: *{nvert * 3} {{")
    lines.append("\t\t\ta: " + ",".join(f"{v:.5f}" for v in fbx_pos.reshape(-1)))
    lines.append("\t\t}")
    lines.append(f"\t\tPolygonVertexIndex: *{len(poly_verts) * 3} {{")
    lines.append("\t\t\ta: " + ",".join(poly_verts))
    lines.append("\t\t}")
    lines.append("\t\tGeometryVersion: 124")

    # Normals (ByVertice, Direct)
    lines.append("\t\tLayerElementNormal: 0 {")
    lines.append("\t\t\tVersion: 101")
    lines.append('\t\t\tName: ""')
    lines.append('\t\t\tMappingInformationType: "ByVertice"')
    lines.append('\t\t\tReferenceInformationType: "Direct"')
    lines.append(f"\t\t\tNormals: *{nvert * 3} {{")
    lines.append("\t\t\t\ta: " + ",".join(f"{v:.5f}" for v in fbx_norm.reshape(-1)))
    lines.append("\t\t\t}")
    lines.append("\t\t}")

    # Vertex colors (ByVertice, Direct)
    lines.append("\t\tLayerElementColor: 0 {")
    lines.append("\t\t\tVersion: 101")
    lines.append('\t\t\tName: "Col"')
    lines.append('\t\t\tMappingInformationType: "ByVertice"')
    lines.append('\t\t\tReferenceInformationType: "Direct"')
    lines.append(f"\t\t\tColors: *{nvert * 4} {{")
    lines.append("\t\t\t\ta: " + ",".join(f"{v:.4f}" for v in col.reshape(-1)))
    lines.append("\t\t\t}")
    lines.append("\t\t}")

    # UV0 (ByVertice, Direct)
    lines.append("\t\tLayerElementUV: 0 {")
    lines.append("\t\t\tVersion: 101")
    lines.append('\t\t\tName: "UVMap"')
    lines.append('\t\t\tMappingInformationType: "ByVertice"')
    lines.append('\t\t\tReferenceInformationType: "Direct"')
    lines.append(f"\t\t\tUV: *{nvert * 2} {{")
    lines.append("\t\t\t\ta: " + ",".join(f"{v:.5f}" for v in fbx_uv.reshape(-1)))
    lines.append("\t\t\t}")
    lines.append("\t\t}")

    # Materials (ByPolygon, IndexToDirect)
    lines.append("\t\tLayerElementMaterial: 0 {")
    lines.append("\t\t\tVersion: 101")
    lines.append('\t\t\tName: ""')
    lines.append('\t\t\tMappingInformationType: "ByPolygon"')
    lines.append('\t\t\tReferenceInformationType: "IndexToDirect"')
    lines.append(f"\t\t\tMaterials: *{len(poly_mats)} {{")
    lines.append("\t\t\t\ta: " + ",".join(poly_mats))
    lines.append("\t\t\t}")
    lines.append("\t\t}")

    lines.extend(
        [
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
        ]
    )

    # Mesh Model
    lines.extend(
        [
            f'\tModel: {mesh_model_id}, "Model::{mesh["name"]}", "Mesh" {{',
            "\t\tVersion: 232",
            "\t\tProperties70:  {",
            '\t\t\tP: "ScalingMax", "Vector3D", "Vector", "",0,0,0',
            '\t\t\tP: "DefaultAttributeIndex", "int", "Integer", "",0',
            "\t\t}",
            "\t\tShading: T",
            '\t\tCulling: "CullingOff"',
            "\t}",
        ]
    )

    # Materials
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

    # Skeleton & Skinning
    if is_skinned:
        skin_id = alloc_id()
        pose_id = alloc_id()
        lines.append(f'\tDeformer: {skin_id}, "Deformer::Skin", "Skin" {{')
        lines.append("\t\tVersion: 101")
        lines.append("\t\tLink_DeformAcuracy: 50")
        lines.append("\t}")
        conns.append(f'\tC: "OO",{skin_id},{geom_id}')

        # Compute global bind matrices in FBX MayaZUp cm (aligned to Root Z-up via inv0)
        inv0 = bones[0]["inv_bind"]
        global_mats = []
        for b in bones:
            gm = np.linalg.inv(b["inv_bind"]) @ inv0
            gm[3, :3] *= 100.0
            global_mats.append(gm)

        bone_model_ids = [alloc_id() for _ in bones]
        bone_attr_ids = [alloc_id() for _ in bones]
        cluster_ids = [alloc_id() for _ in bones]

        joints, weights = mesh["skin_verts"]
        bone_vtx = [[] for _ in bones]
        bone_wgt = [[] for _ in bones]
        for vi in range(nvert):
            for k in range(4):
                w = float(weights[vi, k])
                if w > 1e-6:
                    bi = int(joints[vi, k])
                    if 0 <= bi < len(bones):
                        bone_vtx[bi].append(vi)
                        bone_wgt[bi].append(w)

        pose_nodes = [
            f"\t\tPoseNode:  {{\n\t\t\tNode: {mesh_model_id}\n\t\t\tMatrix: *16 {{\n\t\t\t\ta: 1,0,0,0,0,1,0,0,0,0,1,0,0,0,0,1\n\t\t\t}}\n\t\t}}"
        ]

        for bi, b in enumerate(bones):
            gm = global_mats[bi]
            par = b["parent"]
            if par >= 0:
                local_m = gm @ np.linalg.inv(global_mats[par])
                conns.append(f'\tC: "OO",{bone_model_ids[bi]},{bone_model_ids[par]}')
            else:
                local_m = gm
                conns.append(f'\tC: "OO",{bone_model_ids[bi]},0')
            tr, rot, scl = decompose_trs_xyz_deg(local_m)

            attr_type = "Root" if par < 0 else "LimbNode"
            type_flags = '"Null", "Skeleton", "Root"' if par < 0 else '"Skeleton"'
            lines.extend(
                [
                    f'\tNodeAttribute: {bone_attr_ids[bi]}, "NodeAttribute::{b["name"]}", "{attr_type}" {{',
                    f"\t\tTypeFlags: {type_flags}",
                    "\t}",
                    f'\tModel: {bone_model_ids[bi]}, "Model::{b["name"]}", "{attr_type}" {{',
                    "\t\tVersion: 232",
                    "\t\tProperties70:  {",
                    '\t\t\tP: "TranslationActive", "bool", "", "",1',
                    '\t\t\tP: "RotationActive", "bool", "", "",1',
                    '\t\t\tP: "DefaultAttributeIndex", "int", "Integer", "",0',
                    f'\t\t\tP: "Lcl Translation", "Lcl Translation", "", "A",{tr[0]:.6f},{tr[1]:.6f},{tr[2]:.6f}',
                    f'\t\t\tP: "Lcl Rotation", "Lcl Rotation", "", "A",{rot[0]:.6f},{rot[1]:.6f},{rot[2]:.6f}',
                    f'\t\t\tP: "Lcl Scaling", "Lcl Scaling", "", "A",{scl[0]:.6f},{scl[1]:.6f},{scl[2]:.6f}',
                    "\t\t}",
                    "\t\tShading: Y",
                    '\t\tCulling: "CullingOff"',
                    "\t}",
                ]
            )
            conns.append(f'\tC: "OO",{bone_attr_ids[bi]},{bone_model_ids[bi]}')

            gm_flat = ",".join(f"{v:.7f}" for v in gm.reshape(-1))
            pose_nodes.append(
                f"\t\tPoseNode:  {{\n\t\t\tNode: {bone_model_ids[bi]}\n\t\t\tMatrix: *16 {{\n\t\t\t\ta: {gm_flat}\n\t\t\t}}\n\t\t}}"
            )

            v_list = bone_vtx[bi]
            w_list = bone_wgt[bi]
            inv_gm_flat = ",".join(f"{v:.7f}" for v in np.linalg.inv(gm).reshape(-1))
            lines.append(f'\tDeformer: {cluster_ids[bi]}, "SubDeformer::Cluster_{b["name"]}", "Cluster" {{')
            lines.append("\t\tVersion: 100")
            lines.append('\t\tMode: "Total1"')
            lines.append('\t\tUserData: "", ""')
            if v_list:
                lines.append(f"\t\tIndexes: *{len(v_list)} {{")
                lines.append("\t\t\ta: " + ",".join(str(x) for x in v_list))
                lines.append("\t\t}")
                lines.append(f"\t\tWeights: *{len(w_list)} {{")
                lines.append("\t\t\ta: " + ",".join(f"{w:.6f}" for w in w_list))
                lines.append("\t\t}")
            lines.append("\t\tTransform: *16 {")
            lines.append("\t\t\ta: " + inv_gm_flat)
            lines.append("\t\t}")
            lines.append("\t\tTransformLink: *16 {")
            lines.append("\t\t\ta: " + gm_flat)
            lines.append("\t\t}")
            lines.append("\t}")
            conns.append(f'\tC: "OO",{cluster_ids[bi]},{skin_id}')
            conns.append(f'\tC: "OO",{bone_model_ids[bi]},{cluster_ids[bi]}')

        lines.append(f'\tPose: {pose_id}, "Pose::BindPose", "BindPose" {{')
        lines.append('\t\tType: "BindPose"')
        lines.append("\t\tVersion: 100")
        lines.append(f"\t\tNbPoseNodes: {len(pose_nodes)}")
        lines.extend(pose_nodes)
        lines.append("\t}")

    conns.append(f'\tC: "OO",{mesh_model_id},0')
    lines.append("}")
    lines.append("Connections:  {")
    lines.extend(conns)
    lines.append("}")
    lines.append("Takes:  {")
    lines.append('\tCurrent: ""')
    lines.append("}")
    fbx_path.write_text("\n".join(lines), encoding="utf-8")


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--custom-models", required=True, type=Path)
    ap.add_argument("--out", required=True, type=Path)
    ap.add_argument("--ids", default="", help="Comma-separated model IDs (empty = all IDE models)")
    ap.add_argument(
        "--include-palette",
        action="store_true",
        help="Also include unreferenced SA-MP TXD palette textures even when --ids is specified",
    )
    args = ap.parse_args()

    base = args.custom_models
    out = args.out
    fbx_dir = out / "fbx"
    tex_dir = out / "tex"
    fbx_dir.mkdir(parents=True, exist_ok=True)
    tex_dir.mkdir(parents=True, exist_ok=True)

    # White 4x4 PNG for untextured colored sections
    white_png = tex_dir / "T_White.png"
    if not white_png.exists():
        Image.new("RGBA", (4, 4), (255, 255, 255, 255)).save(white_png)

    pack_textures = read_pack_textures(base / "samp_custom.pack", base)
    manifest = json.loads((base / "manifest.json").read_text())
    wanted = {int(x) for x in args.ids.split(",") if x.strip()} if args.ids.strip() else None

    models = [m for m in manifest["models"] if m["id"] >= 0 and (wanted is None or m["id"] in wanted)]
    textures_plan = {
        "/Game/SampDE/Textures/T_White": {
            "asset_name": "T_White",
            "package_path": "/Game/SampDE/Textures",
            "png_path": str(white_png),
        }
    }
    materials_plan = {}
    meshes_plan = []

    parent_map = {
        (0, False): "/Game/Common/Materials/MI_Env_Base",
        (0, True): "/Game/Common/Materials/MI_Env_2sided_Base",
        (1, False): "/Game/Common/Materials/MI_Env_Masked_Base",
        (1, True): "/Game/Common/Materials/MI_Env_Masked_Base",
        (2, False): "/Game/Common/Materials/MI_Env_Trans_Base",
        (2, True): "/Game/Common/Materials/MI_Env_Trans_Base",
        (3, False): "/Game/Common/Materials/MI_Emissive_Additive_Base",
        (3, True): "/Game/Common/Materials/MI_Emissive_Additive_Base",
    }

    # Re-classify legacy alpha_mode==2 entries from their actual PNG alpha histograms
    # so anti-aliased foliage/fence/wire cutouts use BLEND_MASKED instead of BLEND_TRANSLUCENT.
    resolved_tex_alpha: dict[int, int] = {}

    for entry in models:
        smdl_path = base / entry["smdl"]
        mesh = parse_smdl(smdl_path)
        two_sided = bool(mesh["flags"] & MESH_FLAG_NO_CULL)
        clean_dff = sanitize_name(entry["dff"])
        prefix = "SK_" if entry["is_skinned"] else "SM_"
        asset_name = f"{prefix}{clean_dff}"
        pkg_dir = "/Game/SampDE/Peds" if entry["is_skinned"] else "/Game/SampDE/StaticMeshes"

        slot_mats = []
        slot_names = []
        slot_map = {}
        sec_to_slot = []

        for sec in mesh["sections"]:
            ptex = sec["pack_tex"]
            r, g, b, a = sec["rgba"]
            if ptex != 0xFFFF and ptex < len(pack_textures):
                if ptex not in resolved_tex_alpha:
                    pt_info = pack_textures[ptex]
                    am = pt_info["alpha_mode"]
                    if am == BLEND_TRANSLUCENT and pt_info["png"].exists():
                        with Image.open(pt_info["png"]) as im:
                            a_np = np.array(im.convert("RGBA").getchannel("A"), dtype=np.uint8)
                        am = classify_texture_alpha(a_np)
                    resolved_tex_alpha[ptex] = am
                tex_alpha = resolved_tex_alpha[ptex]
            else:
                tex_alpha = BLEND_OPAQUE
            bm = classify_blend_mode(mesh["ide_flags"], a, tex_alpha)

            if ptex != 0xFFFF and ptex < len(pack_textures) and pack_textures[ptex]["png"].exists():
                pt = pack_textures[ptex]
                t_name = "T_" + sanitize_name(f"{pt['txd']}_{pt['tex']}")
                t_pkg = f"/Game/SampDE/Textures/{t_name}"
                if t_pkg not in textures_plan:
                    textures_plan[t_pkg] = {
                        "asset_name": t_name,
                        "package_path": "/Game/SampDE/Textures",
                        "png_path": str(pt["png"]),
                    }
                # Untint standard RW (127,127,127) default grey on textured surfaces
                if r == g == b and r >= 120 and a >= 250:
                    cm = [1.0, 1.0, 1.0, 1.0]
                else:
                    cm = [round(r / 255.0, 4), round(g / 255.0, 4), round(b / 255.0, 4), round(a / 255.0, 4)]
                key = (t_name, bm, two_sided, tuple(cm))
                if cm == [1.0, 1.0, 1.0, 1.0]:
                    m_name = f"MI_{t_name[2:]}_b{bm}{'_2s' if two_sided and bm == 0 else ''}"
                else:
                    m_name = f"MI_{t_name[2:]}_b{bm}_{r:02x}{g:02x}{b:02x}{a:02x}"
            else:
                t_pkg = "/Game/SampDE/Textures/T_White"
                cm = [round(r / 255.0, 4), round(g / 255.0, 4), round(b / 255.0, 4), round(a / 255.0, 4)]
                key = ("T_White", bm, two_sided, tuple(cm))
                m_name = f"MI_Solid_b{bm}_{r:02x}{g:02x}{b:02x}{a:02x}"

            m_pkg = f"/Game/SampDE/Materials/{m_name}"
            if m_pkg not in materials_plan:
                materials_plan[m_pkg] = {
                    "asset_name": m_name,
                    "package_path": "/Game/SampDE/Materials",
                    "parent_path": parent_map[(bm, two_sided)],
                    "texture_path": t_pkg,
                    "color_mult": cm,
                }
            if key not in slot_map:
                slot_map[key] = len(slot_mats)
                slot_mats.append(m_pkg)
                slot_names.append(m_name)
            sec_to_slot.append(slot_map[key])

        fbx_path = fbx_dir / f"{entry['id']}_{clean_dff}.fbx"
        write_fbx(fbx_path, mesh, slot_names, sec_to_slot)
        meshes_plan.append(
            {
                "id": entry["id"],
                "dff": entry["dff"],
                "asset_name": asset_name,
                "package_dir": pkg_dir,
                "package_path": f"{pkg_dir}/{asset_name}",
                "is_skinned": entry["is_skinned"],
                "tri_count": int(len(mesh["indices"]) // 3),
                "fbx_path": str(fbx_path),
                "materials": slot_mats,
            }
        )

    # Include all unreferenced SA-MP TXD palette textures (e.g. MatColours, MatTextures, MapMarkers,
    # MatArrows) for SetObjectMaterial on full builds or when explicitly requested.
    palette_added = 0
    if wanted is None or args.include_palette:
        for pt in pack_textures:
            if pt["is_fb"] or not pt["png"].exists():
                continue
            t_name = "T_" + sanitize_name(f"{pt['txd']}_{pt['tex']}")
            t_pkg = f"/Game/SampDE/Textures/{t_name}"
            if t_pkg not in textures_plan:
                textures_plan[t_pkg] = {
                    "asset_name": t_name,
                    "package_path": "/Game/SampDE/Textures",
                    "png_path": str(pt["png"]),
                }
                palette_added += 1

    plan = {
        "textures": list(textures_plan.values()),
        "materials": list(materials_plan.values()),
        "meshes": meshes_plan,
    }
    (out / "cook_plan.json").write_text(json.dumps(plan, indent=2), encoding="utf-8")
    print(
        f"Prepared FBX plan: {len(meshes_plan)} meshes, {len(textures_plan)} textures "
        f"(+{palette_added} palette), {len(materials_plan)} materials"
    )


if __name__ == "__main__":
    main()
