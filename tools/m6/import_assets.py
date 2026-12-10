# SPDX-License-Identifier: MPL-2.0
"""UE 4.26 Editor Python script: creates stub DE parent materials, imports textures/MIs/FBX meshes."""

import json
import os
from pathlib import Path
import unreal


def ensure_stub_parents():
    asset_tools = unreal.AssetToolsHelpers.get_asset_tools()
    eal = unreal.EditorAssetLibrary
    mel = unreal.MaterialEditingLibrary

    def make_base_mat(pkg_dir, name, blend_mode, has_emissive_mult=False):
        full = f"{pkg_dir}/{name}"
        if eal.does_asset_exist(full):
            return eal.load_asset(full)
        mat = asset_tools.create_asset(name, pkg_dir, unreal.Material, unreal.MaterialFactoryNew())
        mat.set_editor_property("blend_mode", blend_mode)
        mat.set_editor_property("used_with_skeletal_mesh", True)
        mat.set_editor_property("used_with_static_lighting", False)

        tex = mel.create_material_expression(mat, unreal.MaterialExpressionTextureSampleParameter2D, -400, -100)
        tex.set_editor_property("parameter_name", "BaseColor")
        col = mel.create_material_expression(mat, unreal.MaterialExpressionVectorParameter, -400, 140)
        col.set_editor_property("parameter_name", "ColorMult")
        col.set_editor_property("default_value", unreal.LinearColor(1.0, 1.0, 1.0, 1.0))

        mul = mel.create_material_expression(mat, unreal.MaterialExpressionMultiply, -180, 0)
        mel.connect_material_expressions(tex, "RGB", mul, "A")
        mel.connect_material_expressions(col, "RGB", mul, "B")
        mel.connect_material_property(mul, "", unreal.MaterialProperty.MP_BASE_COLOR)
        if blend_mode in (unreal.BlendMode.BLEND_MASKED, unreal.BlendMode.BLEND_TRANSLUCENT):
            mel.connect_material_property(tex, "A", unreal.MaterialProperty.MP_OPACITY_MASK if blend_mode == unreal.BlendMode.BLEND_MASKED else unreal.MaterialProperty.MP_OPACITY)
        elif blend_mode == unreal.BlendMode.BLEND_ADDITIVE:
            mel.connect_material_property(mul, "", unreal.MaterialProperty.MP_EMISSIVE_COLOR)

        for sp_name, default_val, prop in [
            ("Roughness", 0.85, unreal.MaterialProperty.MP_ROUGHNESS),
            ("Metallic", 0.0, unreal.MaterialProperty.MP_METALLIC),
            ("Specular", 0.25, unreal.MaterialProperty.MP_SPECULAR),
        ]:
            sp = mel.create_material_expression(mat, unreal.MaterialExpressionScalarParameter, -260, 280)
            sp.set_editor_property("parameter_name", sp_name)
            sp.set_editor_property("default_value", default_val)
            mel.connect_material_property(sp, "", prop)

        mel.recompile_material(mat)
        eal.save_loaded_asset(mat)
        return mat

    core = "/Game/Common/Materials/CoreMaterials"
    m_env = make_base_mat(core, "M_Environment", unreal.BlendMode.BLEND_OPAQUE)
    m_trans = make_base_mat(core, "M_Env_Trans", unreal.BlendMode.BLEND_TRANSLUCENT)
    m_emis = make_base_mat(core, "M_Emissive", unreal.BlendMode.BLEND_ADDITIVE, True)

    def make_mi_stub(name, parent, two_sided=False, blend=None):
        full = f"/Game/Common/Materials/{name}"
        if eal.does_asset_exist(full):
            return eal.load_asset(full)
        mi = asset_tools.create_asset(name, "/Game/Common/Materials", unreal.MaterialInstanceConstant, unreal.MaterialInstanceConstantFactoryNew())
        mel.set_material_instance_parent(mi, parent)
        if two_sided or blend is not None:
            ovr = mi.get_editor_property("base_property_overrides")
            if two_sided:
                ovr.set_editor_property("override_two_sided", True)
                ovr.set_editor_property("two_sided", True)
            if blend is not None:
                ovr.set_editor_property("override_blend_mode", True)
                ovr.set_editor_property("blend_mode", blend)
            mi.set_editor_property("base_property_overrides", ovr)
        eal.save_loaded_asset(mi)
        return mi

    mi_base = make_mi_stub("MI_Env_Base", m_env)
    make_mi_stub("MI_Env_Masked_Base", m_env, two_sided=True, blend=unreal.BlendMode.BLEND_MASKED)
    make_mi_stub("MI_Env_Trans_Base", m_trans, blend=unreal.BlendMode.BLEND_TRANSLUCENT)
    make_mi_stub("MI_Env_2sided_Base", mi_base, two_sided=True)
    make_mi_stub("MI_Emissive_Additive_Base", m_emis, blend=unreal.BlendMode.BLEND_ADDITIVE)


def to_win(p):
    s = str(p)
    return ("Z:" + s.replace("/", "\\")) if s.startswith("/") else s


def generate_static_mesh_lods(mesh_obj, tri_count):
    """Generates automatic LODs (2-3 levels) for StaticMeshes above 100 triangles."""
    esml = unreal.EditorStaticMeshLibrary
    if tri_count < 100:
        return 1

    if tri_count >= 300:
        specs = [(1.0, 1.0), (0.5, 0.35), (0.25, 0.15)]
    else:
        specs = [(1.0, 1.0), (0.5, 0.30)]

    settings = []
    for pct, screen_sz in specs:
        s = unreal.EditorScriptingMeshReductionSettings()
        s.set_editor_property("percent_triangles", pct)
        s.set_editor_property("screen_size", screen_sz)
        settings.append(s)

    opts = unreal.EditorScriptingMeshReductionOptions()
    opts.set_editor_property("auto_compute_lod_screen_size", False)
    opts.set_editor_property("reduction_settings", settings)
    esml.set_lods(mesh_obj, opts)
    return esml.get_lod_count(mesh_obj)


def main():
    plan_path = Path(to_win(os.environ.get("SAMPDE_COOK_PLAN", "/home/sway/Documents/sampde/.dev/ue/staged_src/cook_plan.json")))
    plan = json.loads(plan_path.read_text(encoding="utf-8"))
    content_root = plan.get("content_root", "/Game/SampDE")

    ensure_stub_parents()

    asset_tools = unreal.AssetToolsHelpers.get_asset_tools()
    eal = unreal.EditorAssetLibrary
    mel = unreal.MaterialEditingLibrary

    textures_list = plan.get("textures", [])
    materials_list = plan.get("materials", [])
    meshes_list = plan.get("meshes", [])

    # 1. Import textures in batches
    tex_tasks = []
    tex_map = {}
    for t in textures_list:
        full = f"{t['package_path']}/{t['asset_name']}"
        if eal.does_asset_exist(full):
            tex_map[full] = eal.load_asset(full)
            continue
        task = unreal.AssetImportTask()
        task.filename = to_win(t["png_path"])
        task.destination_path = t["package_path"]
        task.destination_name = t["asset_name"]
        task.automated = True
        task.replace_existing = True
        task.save = False
        tex_tasks.append((full, task))

    if tex_tasks:
        batch_sz = 250
        for b0 in range(0, len(tex_tasks), batch_sz):
            batch = tex_tasks[b0 : b0 + batch_sz]
            asset_tools.import_asset_tasks([t for _, t in batch])
            for full, task in batch:
                objs = task.get_editor_property("imported_object_paths")
                if objs:
                    tex_map[full] = eal.load_asset(objs[0])
                elif eal.does_asset_exist(full):
                    tex_map[full] = eal.load_asset(full)
        eal.save_directory(f"{content_root}/Textures", only_if_is_dirty=True, recursive=True)

    # 2. Create MaterialInstanceConstants
    mat_map = {}
    for m in materials_list:
        full = f"{m['package_path']}/{m['asset_name']}"
        if eal.does_asset_exist(full):
            mat_map[full] = eal.load_asset(full)
            continue
        mi = asset_tools.create_asset(
            m["asset_name"], m["package_path"], unreal.MaterialInstanceConstant, unreal.MaterialInstanceConstantFactoryNew()
        )
        parent = eal.load_asset(m["parent_path"])
        mel.set_material_instance_parent(mi, parent)
        tex_pkg = m["texture_path"]
        tex = tex_map.get(tex_pkg)
        if tex is None and eal.does_asset_exist(tex_pkg):
            tex = eal.load_asset(tex_pkg)
            tex_map[tex_pkg] = tex
        if tex:
            mel.set_material_instance_texture_parameter_value(mi, "BaseColor", tex)
        cm = m["color_mult"]
        if cm != [1.0, 1.0, 1.0, 1.0]:
            mel.set_material_instance_vector_parameter_value(
                mi, "ColorMult", unreal.LinearColor(cm[0], cm[1], cm[2], cm[3])
            )
        mat_map[full] = mi

    if materials_list:
        eal.save_directory(f"{content_root}/Materials", only_if_is_dirty=True, recursive=True)

    # 3. Import Static & Skeletal meshes
    shared_ped_skel = None
    skel_pkg = f"{content_root}/Peds/SK_SampPed_skel"
    if eal.does_asset_exist(skel_pkg):
        shared_ped_skel = eal.load_asset(skel_pkg)

    lods_multi_count = 0
    for idx, mesh_info in enumerate(meshes_list):
        full = mesh_info["package_path"]
        is_skinned = mesh_info.get("is_skinned", False)

        ui = unreal.FbxImportUI()
        ui.import_materials = False
        ui.import_textures = False
        ui.import_as_skeletal = is_skinned
        ui.automated_import_should_detect_type = False
        ui.mesh_type_to_import = (
            unreal.FBXImportType.FBXIT_SKELETAL_MESH if is_skinned else unreal.FBXImportType.FBXIT_STATIC_MESH
        )
        if not is_skinned:
            sm_opt = ui.static_mesh_import_data
            sm_opt.set_editor_property("build_adjacency_buffer", False)
            sm_opt.set_editor_property("auto_generate_collision", False)
            sm_opt.set_editor_property("combine_meshes", True)
            sm_opt.set_editor_property("generate_lightmap_u_vs", False)
            sm_opt.set_editor_property("vertex_color_import_option", unreal.VertexColorImportOption.REPLACE)
            sm_opt.set_editor_property("normal_import_method", unreal.FBXNormalImportMethod.FBXNIM_IMPORT_NORMALS)
        else:
            ui.create_physics_asset = False
            if shared_ped_skel is not None:
                ui.skeleton = shared_ped_skel
            sk_opt = ui.skeletal_mesh_import_data
            sk_opt.set_editor_property("vertex_color_import_option", unreal.VertexColorImportOption.REPLACE)
            sk_opt.set_editor_property("normal_import_method", unreal.FBXNormalImportMethod.FBXNIM_IMPORT_NORMALS)
            sk_opt.set_editor_property("import_morph_targets", False)

        task = unreal.AssetImportTask()
        task.filename = to_win(mesh_info["fbx_path"])
        task.destination_path = mesh_info["package_dir"]
        task.destination_name = mesh_info["asset_name"]
        task.automated = True
        task.replace_existing = True
        task.save = False
        task.options = ui

        asset_tools.import_asset_tasks([task])
        mesh_obj = eal.load_asset(full)
        if not mesh_obj:
            unreal.log_error(f"Failed to import {full}")
            continue

        if is_skinned and shared_ped_skel is None:
            skel = mesh_obj.get_editor_property("skeleton")
            if skel and skel.get_path_name() != f"{skel_pkg}.SK_SampPed_skel":
                eal.rename_asset(skel.get_path_name().split(".")[0], skel_pkg)
                shared_ped_skel = eal.load_asset(skel_pkg)
            else:
                shared_ped_skel = skel

        # Assign materials in exact section order (loading already-saved MIs on demand for chunked plans)
        if not is_skinned:
            for si, mat_pkg in enumerate(mesh_info["materials"]):
                mat = mat_map.get(mat_pkg)
                if mat is None and eal.does_asset_exist(mat_pkg):
                    mat = eal.load_asset(mat_pkg)
                    mat_map[mat_pkg] = mat
                if mat:
                    mesh_obj.set_material(si, mat)
                else:
                    unreal.log_error(f"Missing material {mat_pkg} for {full}")
            if not mesh_info.get("skip_lods", False):
                lod_cnt = generate_static_mesh_lods(mesh_obj, mesh_info.get("tri_count", 0))
            else:
                lod_cnt = 1
            if lod_cnt > 1:
                lods_multi_count += 1
            if len(meshes_list) <= 10:
                esml = unreal.EditorStaticMeshLibrary
                lod_verts = [esml.get_number_verts(mesh_obj, i) for i in range(lod_cnt)]
                unreal.log(f"LODs for {mesh_info['asset_name']}: count={lod_cnt}, verts={lod_verts}")
        else:
            lods = list(mesh_obj.get_editor_property("lod_info"))
            if lods:
                bs = lods[0].get_editor_property("build_settings")
                bs.set_editor_property("build_adjacency_buffer", False)
                lods[0].set_editor_property("build_settings", bs)
                mesh_obj.set_editor_property("lod_info", lods)
            s_mats = list(mesh_obj.get_editor_property("materials"))
            for si, mat_pkg in enumerate(mesh_info["materials"]):
                mat = mat_map.get(mat_pkg)
                if mat is None and eal.does_asset_exist(mat_pkg):
                    mat = eal.load_asset(mat_pkg)
                    mat_map[mat_pkg] = mat
                if si < len(s_mats) and mat is not None:
                    s_mats[si].set_editor_property("material_interface", mat)
            mesh_obj.set_editor_property("materials", s_mats)

        if (idx + 1) % 100 == 0:
            unreal.log(f"Imported {idx + 1}/{len(meshes_list)} meshes ({lods_multi_count} with multi-LOD)...")

    eal.save_directory(content_root, only_if_is_dirty=True, recursive=True)
    unreal.SystemLibrary.collect_garbage()
    unreal.log(
        f"Import complete: {len(meshes_list)} meshes saved under {content_root} "
        f"({lods_multi_count} StaticMeshes with multi-LOD, {len(tex_map)} textures, {len(mat_map)} materials)"
    )


if __name__ == "__main__":
    main()
