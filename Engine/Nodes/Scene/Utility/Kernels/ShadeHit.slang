module ShadeHit;

import UtilityTypes;
import Texture;
import PreviewSurface;
import Project3D;
import Surface;

// The colour a hit on a material the renderer cannot shade shows, loud enough to be noticed.
public static const float4 kUnsupportedColor = float4(1.0, 0.0, 1.0, 1.0);

// The tables a hit's surface is read from, at the addresses of a table address buffer.
public struct ShadingTables
{
    public GeometryTable geometries;
    public Float4Table colors;
    public IntTable triangles;
    public Float4Table points;
    public Float4Table instanceTransforms;
    public Float2Table sts;
    public Float4Table normals;
    public Float4Table tangents;
    public TexelTable texels;
    public UintTable instanceMotion;
    public Float4Table motionRows;
};

public ShadingTables shadingTables(StructuredBuffer<uint2> addresses)
{
    ShadingTables tables;
    tables.geometries = GeometryTable(addresses[kTableGeometries]);
    tables.colors = Float4Table(addresses[kTableColors]);
    tables.triangles = IntTable(addresses[kTableTriangles]);
    tables.points = Float4Table(addresses[kTablePoints]);
    tables.instanceTransforms = Float4Table(addresses[kTableInstanceTransforms]);
    tables.sts = Float2Table(addresses[kTableSts]);
    tables.normals = Float4Table(addresses[kTableNormals]);
    tables.tangents = Float4Table(addresses[kTableTangents]);
    tables.texels = TexelTable(addresses[kTableTexels]);
    tables.instanceMotion = UintTable(addresses[kTableInstanceMotion]);
    tables.motionRows = Float4Table(addresses[kTableMotionRows]);
    return tables;
}

// Window depth, the convention the host reads every delegate's depth AOV in: 0 at the near plane, 1 at
// the far plane, through the camera's projection. View z is linear along a ray, projected depth is not.
// projection holds the row-vector terms that decide clip z and w from view z: clip z = A * z + B, clip w = C * z + D.
public float windowDepth(float4 projection, float viewZAtNear, float viewZAtFar, float alongRay)
{
    const float viewZ = viewZAtNear + alongRay * (viewZAtFar - viewZAtNear);
    const float clipZ = projection.x * viewZ + projection.y;
    const float clipW = projection.z * viewZ + projection.w;

    return 0.5 * clipZ / clipW + 0.5;
}

float3 colorInput(StructuredBuffer<TextureBinding> bindings, StructuredBuffer<uint4> images, TexelTable texels,
                  MaterialRecord material, uint slot, float3 constant, bool hasSt, float2 st, float footprint)
{
    const int binding = textureOf(material, slot);
    return binding == kNoTexture ? constant : readTexture(bindings, images, texels, binding, hasSt, st, footprint).xyz;
}

float floatInput(StructuredBuffer<TextureBinding> bindings, StructuredBuffer<uint4> images, TexelTable texels,
                 MaterialRecord material, uint slot, float constant, bool hasSt, float2 st, float footprint)
{
    const int binding = textureOf(material, slot);
    return binding == kNoTexture ? constant : readTexture(bindings, images, texels, binding, hasSt, st, footprint).x;
}

// A hit's surface as its material shows it, before any light. shows is false where nothing is there: under a
// PreviewSurface's opacityThreshold, or where a Project3D plate discards. surface is set for a PreviewSurface
// only, and shading with hasShading.
public struct ShadedHit
{
    public bool shows;
    public float4 color;
    public float3 albedo;
    public bool hasShading;
    public float3 shading;
    public float3 position;
    public float3 outward;
    public float3 geometric;
    public float alongRay;
    public InstanceFrame frame;
    public PreviewSurfaceSample surface;
};

// footprint holds the pixel's world width on the near and on the far plane, zero for a ray with no pixel, which
// then reads textures at their finest. constantPlate reads a Project3D plate as a constant colour. Without lit, a
// PreviewSurface reads only the inputs its colour before any light needs, and its shading normal is the geometric one.
public ShadedHit shadeHit<let lit : bool>(ShadingTables tables,
                          StructuredBuffer<TextureBinding> textureBindings,
                          StructuredBuffer<uint4> images,
                          StructuredBuffer<ProjectionRecord> projections,
                          GeometryRecord geometry,
                          MaterialRecord material,
                          uint instance,
                          uint primitive,
                          float t,
                          float u,
                          float v,
                          float3 origin,
                          float3 direction,
                          float tMax,
                          float time,
                          float2 footprint,
                          bool constantPlate)
{
    ShadedHit hit;
    const TexelTable texels = tables.texels;

    hit.shows = true;
    hit.position = origin + t * direction;
    hit.frame = instanceFrame(tables.instanceTransforms, tables.instanceMotion, tables.motionRows, instance, time);

    float3 p0;
    float3 p1;
    float3 p2;
    float3 edge1;
    float3 edge2;

    triangleCorners(tables.points, tables.triangles, geometry, primitive, u, v, time, hit.frame.o0, hit.frame.o1, hit.frame.o2, hit.frame.o3, p0, p1, p2, edge1, edge2);

    hit.outward = normalize(cross(edge1, edge2));
    hit.alongRay = t / tMax;

    const float width = lerp(footprint.x, footprint.y, hit.alongRay);
    const float cosine = abs(dot(hit.outward, direction));

    hit.geometric = dot(hit.outward, direction) > 0.0 ? -hit.outward : hit.outward;
    hit.color = kUnsupportedColor;
    hit.albedo = kUnsupportedColor.xyz;
    hit.hasShading = false;
    hit.shading = hit.geometric;
    hit.surface.diffuseColor = float3(0.0);
    hit.surface.specularColor = float3(0.0);
    hit.surface.emissiveColor = float3(0.0);
    hit.surface.normal = hit.geometric;
    hit.surface.metallic = 0.0;
    hit.surface.roughness = 0.0;
    hit.surface.clearcoat = 0.0;
    hit.surface.clearcoatRoughness = 0.0;
    hit.surface.opacity = 0.0;
    hit.surface.ior = 0.0;
    hit.surface.useSpecularWorkflow = false;
    hit.surface.opacityPresence = false;

    if (material.kind.x == kMaterialProject3D) {
        const InstanceFrame f = hit.frame;
        float4 plate;

        hit.shows = evaluateProject3DPlate(projections[material.kind.y], textureBindings, images, texels, hit.position, hit.outward, direction, width,
                                           f.o0, f.o1, f.o2, f.o3, f.w0, f.w1, f.w2, f.w3, constantPlate, plate);
        hit.color = plate;
        hit.albedo = plate.xyz;
    } else if (material.kind.x == kMaterialPreviewSurface) {
        const bool hasSt = geometry.stBinding != kStBindingNone;
        float2 st = float2(0.0, 0.0);
        float2 st0 = st;
        float2 st1 = st;
        float2 st2 = st;

        if (hasSt) {
            cornerSts(tables.sts, tables.triangles, geometry, primitive, st0, st1, st2);
            st = (1.0 - u - v) * st0 + u * st1 + v * st2;
        }

        const float stWidth = stFootprint(width, edge1, edge2, st1 - st0, st2 - st0, cosine);
        const float4 display = surfaceColor(tables.colors, tables.triangles, geometry, primitive, u, v);
        const uint flags = material.kind.z;
        // An input reading displayColor keeps its reader's fallback in its constant, for geometry without the primvar.
        const bool displayColor = hasDisplayColor(geometry);
        const float3 diffuseConstant = (flags & kMaterialDiffuseFromDisplayColor) != 0 && displayColor ? display.xyz : material.diffuseColor.xyz;
        float opacity = surfaceOpacity(textureBindings, images, texels, material, geometry, display, hasSt, st, stWidth);
        const float threshold = material.coverage.y;

        // A return from inside these branches, which every caller inlines, makes Mesa 25.2's lavapipe read a storage
        // buffer through a null descriptor; the function keeps its single exit.
        if (threshold > 0.0) {
            hit.shows = opacity >= threshold;
            opacity = 1.0;
        }

        if (hit.shows) {
            const float3 emissiveConstant = (flags & kMaterialEmissiveFromDisplayColor) != 0 && displayColor ? display.xyz : material.emissiveColor.xyz;

            hit.surface.emissiveColor = colorInput(textureBindings, images, texels, material, kSlotEmissiveColor, emissiveConstant, hasSt, st, stWidth);
            hit.surface.opacity = opacity;
            hit.color = float4(hit.surface.emissiveColor * opacity, opacity);
        }
        if (lit && hit.shows) {
            const InstanceFrame f = hit.frame;
            const float3 objectNormal = surfaceNormal(tables.normals, tables.triangles, geometry, primitive, u, v, time);
            const float3 smooth = shadingNormal(objectNormal, f.w0, f.w1, f.w2, hit.geometric);
            const float3 normalConstant = float3(material.diffuseColor.w, material.emissiveColor.w, material.coverage.w);
            const float3 tangentNormal = colorInput(textureBindings, images, texels, material, kSlotNormal, normalConstant, hasSt, st, stWidth);
            const float3 frameNormal = geometry.normalBinding != kNormalBindingNone ? objectNormal : objectFaceNormal(hit.outward, f.o0, f.o1, f.o2);
            float3 tangent;
            float3 bitangent;
            const bool framed = hasSt && tangentFrame(tables.tangents, geometry, primitive, u, v, time, frameNormal, tangent, bitangent);
            const float3 normal = framed ? applyNormalMapFrame(tangentNormal, tangent, bitangent, frameNormal, f.w0, f.w1, f.w2, smooth)
                                         : applyNormalMap(smooth, tangentNormal, edge1, edge2, st1 - st0, st2 - st0);

            hit.surface.diffuseColor = colorInput(textureBindings, images, texels, material, kSlotDiffuseColor, diffuseConstant, hasSt, st, stWidth);
            hit.surface.specularColor = colorInput(textureBindings, images, texels, material, kSlotSpecularColor, material.specularColor.xyz, hasSt, st, stWidth);
            hit.surface.normal = normal;
            hit.surface.metallic = floatInput(textureBindings, images, texels, material, kSlotMetallic, material.surface.x, hasSt, st, stWidth);
            hit.surface.roughness = floatInput(textureBindings, images, texels, material, kSlotRoughness, material.surface.y, hasSt, st, stWidth);
            hit.surface.clearcoat = floatInput(textureBindings, images, texels, material, kSlotClearcoat, material.surface.z, hasSt, st, stWidth);
            hit.surface.clearcoatRoughness = floatInput(textureBindings, images, texels, material, kSlotClearcoatRoughness, material.surface.w, hasSt, st, stWidth);
            hit.surface.ior = floatInput(textureBindings, images, texels, material, kSlotIor, material.coverage.z, hasSt, st, stWidth);
            hit.surface.useSpecularWorkflow = material.specularColor.w != 0.0;
            hit.surface.opacityPresence = (flags & kMaterialOpacityPresence) != 0;

            hit.albedo = hit.surface.diffuseColor;
            hit.hasShading = true;
            hit.shading = normal;
        }
    }
    return hit;
}
