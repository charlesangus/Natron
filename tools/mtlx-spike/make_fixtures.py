#!/usr/bin/env python3
"""Writes mtlx_spike.usda and mtlx_ref.usda next to this script.

mtlx_spike.usda: two UV spheres, a camera and two lights. /World/Looks/OpenPbr is an open_pbr surface on
outputs:mtlx:surface whose base_color is an ND_image_color3 of moonray-texture.png and whose
specular_color comes out of a NodeGraph holding an ND_noise3d_color3 driven by object position.
/World/Looks/Standard is an ND_standard_surface_surfaceshader with an ND_checkerboard_color3 base colour.

mtlx_ref.usda: the same camera, lights and left sphere, bound to the open_pbr material that usdMtlx
translates out of mtlx_spike.mtlx.

Run it again after changing the geometry or the camera; the outputs are checked in.
"""
import math
import os

HERE = os.path.dirname(os.path.abspath(__file__))
SEGMENTS = 32
RINGS = 16


def sphere(name, x, material):
    points, normals, st, counts, indices = [], [], [], [], []
    # A UV sphere rather than UsdGeomSphere: the image and checkerboard nodes read the st primvar, which
    # an implicit sphere does not carry in every delegate.
    for r in range(RINGS + 1):
        v = r / float(RINGS)
        theta = math.pi * v
        for s in range(SEGMENTS + 1):
            u = s / float(SEGMENTS)
            phi = 2.0 * math.pi * u
            n = (math.sin(theta) * math.cos(phi), -math.cos(theta), math.sin(theta) * math.sin(phi))
            points.append(n)
            normals.append(n)
            st.append((u, v))
    for r in range(RINGS):
        for s in range(SEGMENTS):
            a = r * (SEGMENTS + 1) + s
            b = a + SEGMENTS + 1
            counts.append(4)
            indices.extend((a, b, b + 1, a + 1))

    def tuples(values):
        return "[" + ", ".join("(" + ", ".join("%.6g" % c for c in t) + ")" for t in values) + "]"

    return """
    def Mesh "%(name)s" (
        prepend apiSchemas = ["MaterialBindingAPI"]
    )
    {
        uniform token subdivisionScheme = "none"
        int[] faceVertexCounts = [%(counts)s]
        int[] faceVertexIndices = [%(indices)s]
        point3f[] points = %(points)s
        normal3f[] normals = %(normals)s (
            interpolation = "vertex"
        )
        texCoord2f[] primvars:st = %(st)s (
            interpolation = "vertex"
        )
        rel material:binding = <%(material)s>
        double3 xformOp:translate = (%(x)g, 0, 0)
        uniform token[] xformOpOrder = ["xformOp:translate"]
    }
""" % {
        "name": name,
        "counts": ", ".join(str(c) for c in counts),
        "indices": ", ".join(str(i) for i in indices),
        "points": tuples(points),
        "normals": tuples(normals),
        "st": tuples(st),
        "material": material,
        "x": x,
    }


HEAD = """#usda 1.0
(
    defaultPrim = "World"
    metersPerUnit = 1
    upAxis = "Y"
)
"""

STAGE = """
def Xform "World"
{
    def Camera "Cam"
    {
        float focalLength = 35
        float horizontalAperture = 36
        float verticalAperture = 20.25
        float2 clippingRange = (0.1, 100)
        double3 xformOp:translate = (0, 0.4, 7)
        float3 xformOp:rotateXYZ = (-3, 0, 0)
        uniform token[] xformOpOrder = ["xformOp:translate", "xformOp:rotateXYZ"]
    }

    def DistantLight "Key"
    {
        float inputs:angle = 2
        float inputs:intensity = 3
        float3 xformOp:rotateXYZ = (-35, 30, 0)
        uniform token[] xformOpOrder = ["xformOp:rotateXYZ"]
    }

    def DomeLight "Fill"
    {
        float inputs:intensity = 0.25
    }
%(geometry)s%(looks)s}
"""

LOOKS = """
    def Scope "Looks"
    {
        def Material "OpenPbr"
        {
            token outputs:mtlx:surface.connect = </World/Looks/OpenPbr/Surface.outputs:out>

            def Shader "Surface"
            {
                uniform token info:id = "ND_open_pbr_surface_surfaceshader"
                color3f inputs:base_color.connect = </World/Looks/OpenPbr/Image.outputs:out>
                float inputs:base_weight = 1
                color3f inputs:specular_color.connect = </World/Looks/OpenPbr/Graph.outputs:out>
                float inputs:specular_roughness = 0.35
                token outputs:out
            }

            def Shader "Image"
            {
                uniform token info:id = "ND_image_color3"
                asset inputs:file = @./moonray-texture.png@ (
                    colorSpace = "srgb_texture"
                )
                string inputs:uaddressmode = "periodic"
                string inputs:vaddressmode = "periodic"
                color3f outputs:out
            }

            def NodeGraph "Graph"
            {
                float inputs:scale = 4
                color3f outputs:out.connect = </World/Looks/OpenPbr/Graph/Noise.outputs:out>

                def Shader "Position"
                {
                    uniform token info:id = "ND_position_vector3"
                    string inputs:space = "object"
                    float3 outputs:out
                }

                def Shader "Scaled"
                {
                    uniform token info:id = "ND_multiply_vector3FA"
                    float3 inputs:in1.connect = </World/Looks/OpenPbr/Graph/Position.outputs:out>
                    float inputs:in2.connect = </World/Looks/OpenPbr/Graph.inputs:scale>
                    float3 outputs:out
                }

                def Shader "Noise"
                {
                    uniform token info:id = "ND_noise3d_color3"
                    float3 inputs:amplitude = (0.5, 0.5, 0.5)
                    float inputs:pivot = 0.5
                    float3 inputs:position.connect = </World/Looks/OpenPbr/Graph/Scaled.outputs:out>
                    color3f outputs:out
                }
            }
        }

        def Material "Standard"
        {
            token outputs:mtlx:surface.connect = </World/Looks/Standard/Surface.outputs:out>

            def Shader "Surface"
            {
                uniform token info:id = "ND_standard_surface_surfaceshader"
                float inputs:base = 1
                color3f inputs:base_color.connect = </World/Looks/Standard/Checker.outputs:out>
                float inputs:metalness = 0
                float inputs:specular_roughness = 0.3
                token outputs:out
            }

            def Shader "Checker"
            {
                uniform token info:id = "ND_checkerboard_color3"
                color3f inputs:color1 = (0.9, 0.15, 0.1)
                color3f inputs:color2 = (0.1, 0.2, 0.9)
                float2 inputs:uvtiling = (8, 8)
                color3f outputs:out
            }
        }
    }
"""

REF = """
def Scope "MaterialX" (
    references = @./mtlx_spike.mtlx@</MaterialX>
)
{
}
"""


def main():
    spike = HEAD + STAGE % {
        "geometry": sphere("OpenPbrBall", -1.1, "/World/Looks/OpenPbr") + sphere("StandardBall", 1.1, "/World/Looks/Standard"),
        "looks": LOOKS,
    }
    ref = HEAD + STAGE % {"geometry": sphere("OpenPbrBall", 0.0, "/MaterialX/Materials/OpenPbr"), "looks": ""} + REF
    for name, text in (("mtlx_spike.usda", spike), ("mtlx_ref.usda", ref)):
        with open(os.path.join(HERE, name), "w") as f:
            f.write(text)


if __name__ == "__main__":
    main()
