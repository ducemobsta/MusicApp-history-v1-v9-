"""Write a skinned GLB: mesh primitives + Mixamo armature + (optional) retargeted animations."""
from __future__ import annotations

import json

import numpy as np

from .gltf_io import GLB, Builder, copy_materials
from .retarget import Rig

F32, U16, U32 = 5126, 5123, 5125
ARRAY_BUFFER, ELEMENT_ARRAY_BUFFER = 34962, 34963


def write_rigged_glb(path, src: GLB, prims, skin_data, rig: Rig, clips, extras=None):
    """prims: list[Primitive]; skin_data: list of (joint_idx (V,4) int, weights (V,4) float)."""
    b = Builder()
    gltf = {"asset": {"version": "2.0", "generator": "armature_gen"}}
    gltf.update(copy_materials(src, b))

    N = len(rig.names)
    # ---- nodes: joints (0..N-1), Armature (N), mesh nodes (N+1..)
    nodes = []
    children = {i: [] for i in range(N)}
    root_joints = []
    for i in range(N):
        if rig.parent[i] >= 0:
            children[rig.parent[i]].append(i)
        else:
            root_joints.append(i)
    for i in range(N):
        node = {"name": rig.names[i],
                "translation": [float(x) for x in rig.local_t[i]],
                "rotation": [float(x) for x in rig.local_q[i]]}
        if children[i]:
            node["children"] = children[i]
        nodes.append(node)
    arm = {"name": "Armature", "children": root_joints}
    if extras:
        arm["extras"] = extras
    nodes.append(arm)
    arm_idx = N

    # ---- skin
    ibm = np.linalg.inv(rig.world_matrices())                       # (N,4,4)
    ibm_acc = b.add_accessor(ibm.transpose(0, 2, 1).reshape(N, 16).astype(np.float32), "MAT4", F32)
    gltf["skins"] = [{"name": "Armature", "joints": list(range(N)), "skeleton": arm_idx,
                      "inverseBindMatrices": ibm_acc}]

    # ---- meshes
    meshes, scene_nodes = [], [arm_idx]
    for pi, (prim, (ji, wi)) in enumerate(zip(prims, skin_data)):
        attrs = {"POSITION": b.add_accessor(prim.positions, "VEC3", F32, ARRAY_BUFFER, minmax=True)}
        if prim.normals is not None:
            attrs["NORMAL"] = b.add_accessor(prim.normals, "VEC3", F32, ARRAY_BUFFER)
        if prim.uv0 is not None:
            attrs["TEXCOORD_0"] = b.add_accessor(prim.uv0, "VEC2", F32, ARRAY_BUFFER)
        for k, arr in prim.extra_attrs.items():
            if k == "TANGENT":
                continue
            t = {2: "VEC2", 3: "VEC3", 4: "VEC4"}[arr.shape[1]]
            attrs[k] = b.add_accessor(arr.astype(np.float32), t, F32, ARRAY_BUFFER)
        attrs["JOINTS_0"] = b.add_accessor(ji.astype(np.uint16), "VEC4", U16, ARRAY_BUFFER)
        attrs["WEIGHTS_0"] = b.add_accessor(wi.astype(np.float32), "VEC4", F32, ARRAY_BUFFER)
        mp = {"attributes": attrs,
              "indices": b.add_accessor(prim.indices.reshape(-1).astype(np.uint32), "SCALAR", U32, ELEMENT_ARRAY_BUFFER),
              "mode": 4}
        if prim.material is not None:
            mp["material"] = prim.material
        meshes.append({"name": prim.name, "primitives": [mp]})
        nodes.append({"name": prim.name, "mesh": pi, "skin": 0})
        scene_nodes.append(len(nodes) - 1)
    gltf["meshes"] = meshes

    # ---- animations (rotation per bone + Hips translation), shared time accessor per clip
    if clips:
        anims = []
        tpl = clips[0]["_tpl"]
        for clip in clips:
            t_acc = b.add_accessor(clip["times"].astype(np.float32), "SCALAR", F32, minmax=True)
            samplers, channels = [], []
            for k, name in enumerate(tpl.animated):
                node = tpl.index[name]
                o = b.add_accessor(clip["rot"][:, k, :].astype(np.float32), "VEC4", F32)
                samplers.append({"input": t_acc, "output": o, "interpolation": "LINEAR"})
                channels.append({"sampler": len(samplers) - 1, "target": {"node": node, "path": "rotation"}})
            o = b.add_accessor(clip["hips_t"].astype(np.float32), "VEC3", F32)
            samplers.append({"input": t_acc, "output": o, "interpolation": "LINEAR"})
            channels.append({"sampler": len(samplers) - 1,
                             "target": {"node": tpl.index["mixamorig:Hips"], "path": "translation"}})
            anims.append({"name": clip["name"], "samplers": samplers, "channels": channels})
        gltf["animations"] = anims

    gltf["nodes"] = nodes
    gltf["scenes"] = [{"name": "Scene", "nodes": scene_nodes}]
    gltf["scene"] = 0
    b.write(path, gltf)
    return path


def rig_json(rig: Rig, report: dict) -> dict:
    """Engine-friendly description of the generated armature (no GLB parsing needed)."""
    return {
        "format": "armature_gen/1",
        "skeleton": "mixamo",
        "joints": [{"name": rig.names[i], "parent": int(rig.parent[i]),
                    "rest_world_position": [round(float(x), 5) for x in rig.pos[i]],
                    "rest_local_translation": [round(float(x), 5) for x in rig.local_t[i]],
                    "rest_local_rotation_xyzw": [round(float(x), 6) for x in rig.local_q[i]]}
                   for i in range(len(rig.names))],
        "report": report,
    }


def write_static_glb(path, src: GLB, prims):
    """Write meshes only (no skin / animation) - used for tests and for 'strip the rig' workflows."""
    b = Builder()
    gltf = {"asset": {"version": "2.0", "generator": "armature_gen"}}
    gltf.update(copy_materials(src, b))
    meshes, nodes = [], []
    for pi, prim in enumerate(prims):
        attrs = {"POSITION": b.add_accessor(prim.positions, "VEC3", F32, ARRAY_BUFFER, minmax=True)}
        if prim.normals is not None:
            attrs["NORMAL"] = b.add_accessor(prim.normals, "VEC3", F32, ARRAY_BUFFER)
        if prim.uv0 is not None:
            attrs["TEXCOORD_0"] = b.add_accessor(prim.uv0, "VEC2", F32, ARRAY_BUFFER)
        mp = {"attributes": attrs, "mode": 4,
              "indices": b.add_accessor(prim.indices.reshape(-1).astype(np.uint32), "SCALAR", U32, ELEMENT_ARRAY_BUFFER)}
        if prim.material is not None:
            mp["material"] = prim.material
        meshes.append({"name": prim.name, "primitives": [mp]})
        nodes.append({"name": prim.name, "mesh": pi})
    gltf.update({"meshes": meshes, "nodes": nodes, "scenes": [{"nodes": list(range(len(nodes)))}], "scene": 0})
    b.write(path, gltf)
