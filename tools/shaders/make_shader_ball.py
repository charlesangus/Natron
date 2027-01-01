#!/usr/bin/env python3
"""Build Engine/Nodes/Scene/Shaders/data/standard_shader_ball.usdc from the ASWF Standard Shader Ball.

usage: make_shader_ball.py <StandardShaderBall checkout> [--output <standard_shader_ball.usdc>]

The checkout is the StandardShaderBall package of https://github.com/usd-wg/assets
(full_assets/StandardShaderBall, version 1.2, CC BY 4.0). Only the ball's own meshes are kept,
under /shaderBall: material_surface (the triangulated variant, with its normals, no subdivision),
and base, core and sss_bars (the subdiv variant's cages with the internal emitter off, refined
twice by Catmull-Clark and given smooth normals, no subdivision), each keeping its displayColor.
The room, cards, camera, lights, materials, textures and the emitters are dropped. Points are
scaled so the sphere's radius is RADIUS, base on y = 0, Y up. material_surface gains a
vertex-interpolated "tangents" primvar, dP/du of its st made orthogonal to its normals, and its
faceVarying st are indexed.
"""
import argparse
import math
import os
import sys

from pxr import Gf, Sdf, Usd, UsdGeom, Vt

SOURCE_URL = "https://github.com/usd-wg/assets/tree/main/full_assets/StandardShaderBall"
RADIUS = 0.1
SOURCE_ROOT = "/standard_shader_ball_scene"
SURFACE = SOURCE_ROOT + "/shader_ball/material_surface"
NEUTRAL = {
    "base": SOURCE_ROOT + "/shader_ball/neutral_objects/base",
    "core": SOURCE_ROOT + "/shader_ball/neutral_objects/core",
    "sss_bars": SOURCE_ROOT + "/shader_ball/neutral_objects/sss_bars",
}
# The sphere's centre and radius in the source's centimetres: the core's centre, and the farthest
# point of the surface above it.
SOURCE_CENTER_Y = 4.4475


def open_variant(path, surface_geometry):
    stage = Usd.Stage.Open(path, Usd.Stage.LoadAll)
    stage.GetPrimAtPath(SOURCE_ROOT).GetVariantSet("surface_geometry").SetVariantSelection(surface_geometry)
    for prim in stage.Traverse():
        sets = prim.GetVariantSets()
        if sets.HasVariantSet("internal_emitter"):
            sets.GetVariantSet("internal_emitter").SetVariantSelection("off")
    return stage


def catmull_clark(points, counts, indices):
    faces = []
    start = 0
    for count in counts:
        faces.append(list(indices[start:start + count]))
        start += count
    face_points = []
    for face in faces:
        p = Gf.Vec3d(0.0)
        for v in face:
            p += points[v]
        face_points.append(p / len(face))
    edge_faces = {}
    for f, face in enumerate(faces):
        for i in range(len(face)):
            key = tuple(sorted((face[i], face[(i + 1) % len(face)])))
            edge_faces.setdefault(key, []).append(f)
    new_points = []
    edge_index = {}
    vertex_faces = [[] for _ in points]
    vertex_edges = [[] for _ in points]
    for f, face in enumerate(faces):
        for v in face:
            vertex_faces[v].append(f)
    for key, adjacent in edge_faces.items():
        a, b = key
        vertex_edges[a].append(key)
        vertex_edges[b].append(key)
    for v, p in enumerate(points):
        boundary = [k for k in vertex_edges[v] if len(edge_faces[k]) == 1]
        if boundary:
            if len(boundary) == 2:
                neighbours = [k[0] if k[1] == v else k[1] for k in boundary]
                new_points.append(p * 0.75 + (points[neighbours[0]] + points[neighbours[1]]) * 0.125)
            else:
                new_points.append(Gf.Vec3d(p))
            continue
        n = len(vertex_faces[v])
        q = Gf.Vec3d(0.0)
        for f in vertex_faces[v]:
            q += face_points[f]
        q /= n
        r = Gf.Vec3d(0.0)
        for a, b in vertex_edges[v]:
            r += (points[a] + points[b]) * 0.5
        r /= len(vertex_edges[v])
        new_points.append((q + r * 2.0 + p * (n - 3)) / n)
    for key, adjacent in edge_faces.items():
        a, b = key
        if len(adjacent) == 2:
            e = (points[a] + points[b] + face_points[adjacent[0]] + face_points[adjacent[1]]) * 0.25
        else:
            e = (points[a] + points[b]) * 0.5
        edge_index[key] = len(new_points)
        new_points.append(e)
    new_counts = []
    new_indices = []
    for f, face in enumerate(faces):
        centre = len(new_points)
        new_points.append(face_points[f])
        size = len(face)
        for i in range(size):
            v = face[i]
            nxt = edge_index[tuple(sorted((v, face[(i + 1) % size])))]
            prv = edge_index[tuple(sorted((face[i - 1], v)))]
            new_counts.append(4)
            new_indices.extend([v, nxt, centre, prv])
    return new_points, new_counts, new_indices


def smooth_normals(points, counts, indices):
    sums = [Gf.Vec3d(0.0) for _ in points]
    start = 0
    for count in counts:
        face = indices[start:start + count]
        start += count
        area = Gf.Vec3d(0.0)
        for i in range(count):
            area += Gf.Cross(points[face[i]], points[face[(i + 1) % count]])
        for v in face:
            sums[v] += area
    return [s.GetNormalized() if s.GetLength() > 0.0 else Gf.Vec3d(0.0, 1.0, 0.0) for s in sums]


def vertex_tangents(points, normals, counts, indices, st):
    sums = [Gf.Vec3d(0.0) for _ in points]
    start = 0
    for count in counts:
        for k in range(1, count - 1):
            corners = (start, start + k, start + k + 1)
            i0, i1, i2 = (indices[c] for c in corners)
            e1 = points[i1] - points[i0]
            e2 = points[i2] - points[i0]
            d1 = st[corners[1]] - st[corners[0]]
            d2 = st[corners[2]] - st[corners[0]]
            det = d1[0] * d2[1] - d2[0] * d1[1]
            if abs(det) < 1e-14:
                continue
            dpdu = (e1 * d2[1] - e2 * d1[1]) / det
            if dpdu.GetLength() <= 0.0:
                continue
            dpdu = dpdu.GetNormalized()
            for i in (i0, i1, i2):
                sums[i] += dpdu
        start += count
    tangents = []
    for n, s in zip(normals, sums):
        t = s - n * Gf.Dot(n, s)
        if t.GetLength() <= 1e-12:
            t = Gf.Cross(Gf.Vec3d(0.0, 1.0, 0.0), n)
            if t.GetLength() <= 1e-12:
                t = Gf.Vec3d(1.0, 0.0, 0.0)
        tangents.append(t.GetNormalized())
    return tangents


def index_values(values):
    unique = {}
    indexed = []
    for v in values:
        key = (float(v[0]), float(v[1]))
        if key not in unique:
            unique[key] = len(unique)
        indexed.append(unique[key])
    return [Gf.Vec2f(*k) for k in unique], indexed


def define_mesh(stage, path, points, counts, indices, normals, color, double_sided):
    mesh = UsdGeom.Mesh.Define(stage, path)
    pts = Vt.Vec3fArray([Gf.Vec3f(p) for p in points])
    mesh.CreatePointsAttr(pts)
    mesh.CreateExtentAttr(UsdGeom.PointBased.ComputeExtent(pts))
    mesh.CreateFaceVertexCountsAttr(Vt.IntArray(list(counts)))
    mesh.CreateFaceVertexIndicesAttr(Vt.IntArray(list(indices)))
    mesh.CreateNormalsAttr(Vt.Vec3fArray([Gf.Vec3f(n) for n in normals]))
    mesh.SetNormalsInterpolation(UsdGeom.Tokens.vertex)
    mesh.CreateOrientationAttr(UsdGeom.Tokens.rightHanded)
    mesh.CreateSubdivisionSchemeAttr(UsdGeom.Tokens.none)
    mesh.CreateDoubleSidedAttr(double_sided)
    mesh.CreateDisplayColorPrimvar(UsdGeom.Tokens.constant).Set(Vt.Vec3fArray([color]))
    return mesh


def display_color(mesh):
    values = mesh.GetDisplayColorPrimvar().Get()
    return Gf.Vec3f(values[0]) if values else Gf.Vec3f(0.18)


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("checkout")
    parser.add_argument("--output", default=os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..", "Engine", "Nodes", "Scene", "Shaders", "data", "standard_shader_ball.usdc"))
    args = parser.parse_args()
    scene = os.path.join(args.checkout, "standard_shader_ball_scene.usda")

    triangulated = open_variant(scene, "triangulated")
    surface = UsdGeom.Mesh(triangulated.GetPrimAtPath(SURFACE))
    surface_points = [Gf.Vec3d(p) for p in surface.GetPointsAttr().Get()]
    above = [p for p in surface_points if p[1] > SOURCE_CENTER_Y]
    source_radius = max((p - Gf.Vec3d(0.0, SOURCE_CENTER_Y, 0.0)).GetLength() for p in above)
    scale = RADIUS / source_radius

    out = Usd.Stage.CreateInMemory()
    UsdGeom.SetStageUpAxis(out, UsdGeom.Tokens.y)
    UsdGeom.SetStageMetersPerUnit(out, 1.0)
    root = UsdGeom.Xform.Define(out, "/shaderBall")
    out.SetDefaultPrim(root.GetPrim())
    out.GetRootLayer().customLayerData = {
        "License": "CC BY 4.0, https://creativecommons.org/licenses/by/4.0/",
        "Source": SOURCE_URL,
        "Attribution": "ASWF Standard Shader Ball by Chris Rydalch, André Mazzone and Thomas Anagnostou",
        "Changes": "Trimmed to the ball's meshes, cages refined, rescaled, materials and textures removed",
        "SphereCenterY": SOURCE_CENTER_Y * scale,
    }

    counts = list(surface.GetFaceVertexCountsAttr().Get())
    indices = list(surface.GetFaceVertexIndicesAttr().Get())
    points = [p * scale for p in surface_points]
    normals = [Gf.Vec3d(n).GetNormalized() for n in surface.GetNormalsAttr().Get()]
    st_primvar = UsdGeom.PrimvarsAPI(surface).GetPrimvar("st")
    st = [Gf.Vec2d(v) for v in st_primvar.ComputeFlattened()]
    mesh = define_mesh(out, "/shaderBall/material_surface", points, counts, indices, normals, display_color(surface), True)
    st_values, st_indices = index_values(st)
    primvars = UsdGeom.PrimvarsAPI(mesh)
    st_out = primvars.CreatePrimvar("st", Sdf.ValueTypeNames.TexCoord2fArray, UsdGeom.Tokens.faceVarying)
    st_out.Set(Vt.Vec2fArray(st_values))
    st_out.SetIndices(Vt.IntArray(st_indices))
    tangents = vertex_tangents(points, normals, counts, indices, st)
    primvars.CreatePrimvar("tangents", Sdf.ValueTypeNames.Vector3fArray, UsdGeom.Tokens.vertex).Set(Vt.Vec3fArray([Gf.Vec3f(t) for t in tangents]))

    subdiv = open_variant(scene, "subdiv")
    for name, path in NEUTRAL.items():
        source = UsdGeom.Mesh(subdiv.GetPrimAtPath(path))
        if not source:
            sys.exit("no mesh at " + path)
        cage = [Gf.Vec3d(p) * scale for p in source.GetPointsAttr().Get()]
        cage_counts = list(source.GetFaceVertexCountsAttr().Get())
        cage_indices = list(source.GetFaceVertexIndicesAttr().Get())
        for _ in range(2):
            cage, cage_counts, cage_indices = catmull_clark(cage, cage_counts, cage_indices)
        define_mesh(out, "/shaderBall/" + name, cage, cage_counts, cage_indices, smooth_normals(cage, cage_counts, cage_indices), display_color(source), True)

    out.GetRootLayer().Export(args.output)
    print("wrote %s: scale %.6f, sphere centre y %.6f" % (args.output, scale, SOURCE_CENTER_Y * scale))


if __name__ == "__main__":
    main()
