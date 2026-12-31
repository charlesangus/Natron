/* ***** BEGIN LICENSE BLOCK *****
 * This file is part of Natron <https://natrongithub.github.io/>,
 * (C) 2018-2023 The Natron developers
 * (C) 2013-2018 INRIA and Alexandre Gauthier-Foichat
 *
 * Natron is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 *
 * Natron is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with Natron.  If not, see <http://www.gnu.org/licenses/gpl-2.0.html>
 * ***** END LICENSE BLOCK ***** */

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Engine/Nodes/Scene/UsdIncludes.h"

#include <cmath>
#include <cstddef>
#include <memory>
#include <vector>

#include <gtest/gtest.h>

#include <pxr/base/gf/math.h>
#include <pxr/base/gf/matrix4d.h>
#include <pxr/base/gf/vec2f.h>
#include <pxr/base/gf/vec3f.h>
#include <pxr/base/gf/vec3i.h>
#include <pxr/base/gf/vec4f.h>
#include <pxr/base/vt/types.h>
#include <pxr/usd/sdf/path.h>

#include "Global/Macros.h"

#include "Engine/Nodes/Scene/Utility/UtilityKernels.h"
#include "Engine/Nodes/Scene/Utility/UtilityMesh.h"
#include "Engine/Nodes/Scene/Utility/UtilityScene.h"
#include "Engine/Nodes/Scene/Utility/Wavefront.h"

PXR_NAMESPACE_USING_DIRECTIVE

NATRON_NAMESPACE_USING

namespace {
const float kPi = 3.14159265358979f;

GfVec3f
xyz(const GfVec4f& v)
{
    return GfVec3f(v[0], v[1], v[2]);
}

// A latitude-longitude sphere of radius 1, u running around it and v from pole to pole, its seam's points
// doubled for the coordinates to wrap and each pole's points coincident, as modellers write them.
UtilityTangentSource
uvSphere(int segments,
         int rings)
{
    UtilityTangentSource sphere;

    for (int j = 0; j <= rings; ++j) {
        for (int i = 0; i <= segments; ++i) {
            const float u = static_cast<float>(i) / segments;
            const float v = static_cast<float>(j) / rings;
            const float phi = 2.f * kPi * u;
            const float theta = kPi * (v - 0.5f);
            // In floats cos(-pi / 2) is about -4e-8, which would spread a pole's points into a tiny ring turned
            // inside out; its slivers then give their off-pole corner a zero angle and so no MikkTSpace frame.
            const float radius = (j == 0 || j == rings) ? 0.f : std::cos(theta);
            const GfVec3f p(radius * std::cos(phi), std::sin(theta), -radius * std::sin(phi));

            sphere.points.push_back(p);
            sphere.normals.push_back(p);
            sphere.st.push_back(GfVec2f(u, v));
        }
    }
    for (int j = 0; j < rings; ++j) {
        for (int i = 0; i < segments; ++i) {
            const int a = j * (segments + 1) + i;
            const int b = a + 1;
            const int c = b + segments + 1;
            const int d = a + segments + 1;

            sphere.triangles.push_back(GfVec3i(a, b, c));
            sphere.triangles.push_back(GfVec3i(a, c, d));
        }
    }
    sphere.normalBinding = UtilityScene::eColorBindingVertex;
    sphere.stBinding = UtilityScene::eColorBindingVertex;

    return sphere;
}

// The unit quad in z = 0 facing +z, its u along +x or, mirrored, along -x.
UtilityTangentSource
quad(bool mirrored)
{
    UtilityTangentSource source;

    source.points = VtVec3fArray { GfVec3f(0.f, 0.f, 0.f), GfVec3f(1.f, 0.f, 0.f), GfVec3f(1.f, 1.f, 0.f), GfVec3f(0.f, 1.f, 0.f) };
    source.triangles = VtVec3iArray { GfVec3i(0, 1, 2), GfVec3i(0, 2, 3) };
    source.normals = VtVec3fArray { GfVec3f(0.f, 0.f, 1.f) };
    source.normalBinding = UtilityScene::eColorBindingConstant;
    for (const GfVec3f& p : source.points) {
        source.st.push_back(GfVec2f(mirrored ? 1.f - p[0] : p[0], p[1]));
    }
    source.stBinding = UtilityScene::eColorBindingVertex;

    return source;
}

// The quad as a scene geometry with one instance; with st, its coordinates.
UtilityScene::GeometryId
addQuad(UtilityScene* scene,
        bool withSt)
{
    const UtilityTangentSource source = quad(false);
    const UtilityScene::GeometryId id = scene->addGeometry(SdfPath(withSt ? "/WithSt" : "/WithoutSt"), withSt ? 1 : 2);

    scene->setTopology(id, source.points, source.triangles);
    scene->setNormals(id, source.normalBinding, source.normals);
    scene->setInstances(id, { GfMatrix4d(1.) });
    if (withSt) {
        scene->setSt(id, true, source.stBinding, source.st);
    }

    return id;
}

// The record of the geometry at path in tables made from snapshot.
const KernelGeometryRecord*
recordOf(const UtilityScene::Snapshot& snapshot,
         const KernelShadeBuffers& buffers,
         const SdfPath& path)
{
    std::size_t index = 0;

    for (const auto& entry : snapshot.geometries) {
        if (entry.second.path == path) {
            return index < buffers.geometryCount ? &buffers.geometries[index] : nullptr;
        }
        ++index;
    }

    return nullptr;
}
} // anon namespace

TEST(NatronUtilityTangents, SphereTangentsAreUnitOrthogonalAndAlongU)
{
    const int segments = 24;
    const int rings = 12;
    const UtilityTangentSource sphere = uvSphere(segments, rings);
    const VtVec4fArray tangents = utilityMikkTangents(sphere);

    ASSERT_EQ(sphere.triangles.size() * 3, tangents.size());

    std::size_t checked = 0;

    for (std::size_t t = 0; t < sphere.triangles.size(); ++t) {
        for (int corner = 0; corner < 3; ++corner) {
            const GfVec3f& p = sphere.points.cdata()[sphere.triangles.cdata()[t][corner]];

            // The poles have no direction of u.
            if (std::fabs(p[1]) > 0.999f) {
                continue;
            }

            const GfVec4f& tangent = tangents.cdata()[t * 3 + corner];
            const GfVec3f n = sphere.normals.cdata()[sphere.triangles.cdata()[t][corner]];
            const GfVec3f along = GfVec3f(p[2], 0.f, -p[0]).GetNormalized();
            const GfVec3f t3 = xyz(tangent);
            const GfVec3f bitangent = tangent[3] * GfCross(n, t3);
            const GfVec3f upV = GfCross(n, along);

            EXPECT_NEAR(1.f, t3.GetLength(), 1e-4f) << "triangle " << t << " corner " << corner;
            EXPECT_NEAR(0.f, GfDot(t3, n), 1e-3f) << "triangle " << t << " corner " << corner;
            EXPECT_GT(GfDot(t3, along), 0.98f) << "triangle " << t << " corner " << corner;
            EXPECT_EQ(1.f, tangent[3]) << "triangle " << t << " corner " << corner;
            EXPECT_GT(GfDot(bitangent, upV), 0.98f) << "triangle " << t << " corner " << corner;
            ++checked;
        }
    }
    EXPECT_GT(checked, sphere.triangles.size());
}

TEST(NatronUtilityTangents, MirroredUvsGiveANegativeSign)
{
    const VtVec4fArray plain = utilityMikkTangents(quad(false));
    const VtVec4fArray mirrored = utilityMikkTangents(quad(true));

    ASSERT_EQ(6u, plain.size());
    ASSERT_EQ(6u, mirrored.size());
    for (std::size_t c = 0; c < 6; ++c) {
        EXPECT_GT(GfDot(xyz(plain[c]), GfVec3f(1.f, 0.f, 0.f)), 0.999f) << "corner " << c;
        EXPECT_EQ(1.f, plain[c][3]) << "corner " << c;
        EXPECT_GT(GfDot(xyz(mirrored[c]), GfVec3f(-1.f, 0.f, 0.f)), 0.999f) << "corner " << c;
        EXPECT_EQ(-1.f, mirrored[c][3]) << "corner " << c;
    }
}

TEST(NatronUtilityTangents, FacetedTrianglesUseTheirFaceNormal)
{
    UtilityTangentSource source;

    // A triangle tilted about x, so its face normal is not an axis.
    source.points = VtVec3fArray { GfVec3f(0.f, 0.f, 0.f), GfVec3f(1.f, 0.f, 0.f), GfVec3f(0.f, 1.f, 1.f) };
    source.triangles = VtVec3iArray { GfVec3i(0, 1, 2) };
    source.st = VtVec2fArray { GfVec2f(0.f, 0.f), GfVec2f(1.f, 0.f), GfVec2f(0.f, 1.f) };
    source.stBinding = UtilityScene::eColorBindingVertex;

    const VtVec4fArray tangents = utilityMikkTangents(source);
    const GfVec3f face = GfVec3f(0.f, -1.f, 1.f).GetNormalized();

    ASSERT_EQ(3u, tangents.size());
    for (std::size_t c = 0; c < 3; ++c) {
        EXPECT_NEAR(0.f, GfDot(xyz(tangents[c]), face), 1e-5f) << "corner " << c;
        EXPECT_GT(GfDot(xyz(tangents[c]), GfVec3f(1.f, 0.f, 0.f)), 0.999f) << "corner " << c;
        EXPECT_EQ(1.f, tangents[c][3]) << "corner " << c;
    }
}

TEST(NatronUtilityTangents, UnreferencedTrailingPointsKeepTheirTangents)
{
    UtilityTangentSource source = quad(false);

    source.points.push_back(GfVec3f(5.f, 5.f, 0.f));
    source.normals = VtVec3fArray(4, GfVec3f(0.f, 0.f, 1.f));
    source.normalBinding = UtilityScene::eColorBindingVertex;

    const VtVec4fArray tangents = utilityMikkTangents(source);

    ASSERT_EQ(6u, tangents.size());
    for (std::size_t c = 0; c < tangents.size(); ++c) {
        EXPECT_GT(tangents[c][0], 0.999f) << "corner " << c;
        EXPECT_EQ(1.f, tangents[c][3]) << "corner " << c;
    }
}

TEST(NatronUtilityTangents, NoCoordinatesNoTangents)
{
    UtilityTangentSource source = quad(false);

    source.st = VtVec2fArray();
    EXPECT_TRUE(utilityMikkTangents(source).empty());

    UtilityScene scene;

    addQuad(&scene, true);
    addQuad(&scene, false);

    const UtilityScene::Snapshot snapshot = scene.snapshot();
    WavefrontShadeTables tables;

    ASSERT_TRUE(tables.update(snapshot));

    const KernelShadeBuffers buffers = tables.buffers();
    const KernelGeometryRecord* withSt = recordOf(snapshot, buffers, SdfPath("/WithSt"));
    const KernelGeometryRecord* withoutSt = recordOf(snapshot, buffers, SdfPath("/WithoutSt"));

    ASSERT_TRUE(withSt);
    ASSERT_TRUE(withoutSt);
    EXPECT_EQ(0u, withoutSt->tangentSteps);
    EXPECT_EQ(1u, withSt->tangentSteps);
    EXPECT_EQ(6u, withSt->tangentStride);
    ASSERT_EQ(6u, buffers.tangentCount);
    ASSERT_TRUE(buffers.tangents);
    for (std::size_t c = 0; c < 6; ++c) {
        const float* tangent = buffers.tangents + 4 * (withSt->tangentOffset + c);

        EXPECT_GT(tangent[0], 0.999f) << "corner " << c;
        EXPECT_EQ(1.f, tangent[3]) << "corner " << c;
    }
}

// A deforming mesh has its tangents at each of the shutter's time steps, the stride apart.
TEST(NatronUtilityTangents, DeformingMeshesHaveTangentsPerStep)
{
    UtilityScene scene;
    const UtilityScene::GeometryId id = addQuad(&scene, true);
    const UtilityTangentSource source = quad(false);
    auto motion = std::make_shared<UtilityScene::PointMotion>();
    VtVec3fArray turned;

    // A quarter turn about z by the shutter's close takes u from +x to +y.
    for (const GfVec3f& p : source.points) {
        turned.push_back(GfVec3f(-p[1], p[0], p[2]));
    }
    motion->times = { 0., 1. };
    motion->points = { source.points, turned };
    scene.setPointMotion(id, motion);

    const UtilityScene::Snapshot snapshot = UtilityScene::atShutter(scene.snapshot(), 0., 1., 1);
    WavefrontShadeTables tables;

    ASSERT_EQ(2, snapshot.timeSteps);
    ASSERT_TRUE(tables.update(snapshot));

    const KernelShadeBuffers buffers = tables.buffers();
    const KernelGeometryRecord* record = recordOf(snapshot, buffers, SdfPath("/WithSt"));

    ASSERT_TRUE(record);
    ASSERT_EQ(2u, record->tangentSteps);
    ASSERT_EQ(6u, record->tangentStride);
    ASSERT_EQ(12u, buffers.tangentCount);
    for (std::size_t c = 0; c < 6; ++c) {
        const float* open = buffers.tangents + 4 * (record->tangentOffset + c);
        const float* close = open + 4 * record->tangentStride;

        EXPECT_GT(open[0], 0.999f) << "corner " << c;
        EXPECT_GT(close[1], 0.999f) << "corner " << c;
    }
}
