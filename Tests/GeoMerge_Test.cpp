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

#include "Global/Macros.h"

#include <array>
#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include "Engine/GeoDetail.h"
#include "Engine/Nodes/Geometry/GeoMerge.h"
#include "Engine/Nodes/Geometry/GeoPrimitive.h"
#include "Engine/TLSHolder.h"

#include "GeoDetailSame.h"

NATRON_NAMESPACE_USING

namespace {
GeoAttributeDesc
desc(const char* name,
     GeoStorageEnum storage)
{
    GeoAttributeDesc d;
    d.name = name;
    d.storage = storage;

    return d;
}

GeoDetailConstPtr
makeInput(GeoShapeEnum which,
          bool first)
{
    GeoDetailBuilder builder;
    if (first) {
        const std::int32_t four = 4;
        builder.addAttribute(eGeoAttribClassPoint, desc("aOnly", eGeoStorageInt32)).setDefault<std::int32_t>(std::span<const std::int32_t>(&four, 1));
        builder.addAttribute(eGeoAttribClassPoint, desc("id", eGeoStorageInt32));
    } else {
        const float seven = 7.f;
        builder.addAttribute(eGeoAttribClassPoint, desc("bOnly", eGeoStorageFloat32)).setDefault<float>(std::span<const float>(&seven, 1));
        builder.addAttribute(eGeoAttribClassPoint, desc("id", eGeoStorageFloat32));
    }
    GeoShapeParams p;
    p.shape = which;
    p.cubeSubdivisions = { 1, 1, 1 };
    p.gridRows = 2;
    p.gridColumns = 3;
    buildGeoShape(p, builder);
    GeoAttribute* id = builder.attributeForWriting(eGeoAttribClassPoint, "id");
    const GeoIndexMap& points = builder.detail().pointMap();
    for (GeoIndex i = 0; i < points.size(); ++i) {
        if (first) {
            id->set<std::int32_t>(std::size_t(points.offsetFromIndex(i)), std::int32_t(i));
        } else {
            id->set<float>(std::size_t(points.offsetFromIndex(i)), float(i) + 0.5f);
        }
    }
    builder.addGroup(eGeoAttribClassPrimitive, "g").add(builder.detail().primitiveMap().offsetFromIndex(first ? 0 : 1));
    if (!first) {
        builder.addGroup(eGeoAttribClassPoint, "bPoints").add(builder.detail().pointMap().offsetFromIndex(2));
    }

    return std::make_shared<const GeoDetail>(builder.finish());
}
} // namespace

TEST(GeoMergeTest, AppendsInOrderWithConsistentTopology)
{
    const std::vector<GeoDetailConstPtr> inputs = { makeInput(eGeoShapeCube, true), nullptr, makeInput(eGeoShapeGrid, false) };
    std::vector<std::string> warnings;
    const GeoDetail out = GeoMerge::merge(inputs, &warnings);
    EXPECT_TRUE(warnings.empty());

    const GeoDetail& a = *inputs[0];
    const GeoDetail& b = *inputs[2];
    ASSERT_EQ(a.pointCount() + b.pointCount(), out.pointCount());
    ASSERT_EQ(a.primitiveCount() + b.primitiveCount(), out.primitiveCount());
    ASSERT_EQ(a.vertexCount() + b.vertexCount(), out.vertexCount());

    const std::array<std::pair<const GeoDetail*, GeoIndex>, 2> sources = { { { &a, 0 }, { &b, a.primitiveCount() } } };
    for (const auto& [input, primBase] : sources) {
        for (GeoIndex k = 0; k < input->primitiveCount(); ++k) {
            const GeoVertexRange src = input->primitiveVertices(input->primitiveMap().offsetFromIndex(k));
            const GeoOffset outPrim = out.primitiveMap().offsetFromIndex(primBase + k);
            const GeoVertexRange dst = out.primitiveVertices(outPrim);
            EXPECT_EQ(input->primitiveType(input->primitiveMap().offsetFromIndex(k)), out.primitiveType(outPrim));
            ASSERT_EQ(src.count, dst.count);
            for (GeoOffset j = 0; j < src.count; ++j) {
                EXPECT_EQ(input->pointPosition(input->vertexPoint(src.start + j)), out.pointPosition(out.vertexPoint(dst.start + j)));
            }
        }
    }

    const GeoAttribute* uv = out.findAttribute(eGeoAttribClassVertex, "uv");
    ASSERT_NE(nullptr, uv);
    const GeoAttribute* uvB = b.findAttribute(eGeoAttribClassVertex, "uv");
    ASSERT_NE(nullptr, uvB);
    EXPECT_EQ(uvB->get<float>(std::size_t(b.vertexMap().offsetFromIndex(3)), 0),
              uv->get<float>(std::size_t(out.vertexMap().offsetFromIndex(a.vertexCount() + 3)), 0));
}

TEST(GeoMergeTest, MissingAttributesTakeTheirDefaultAndTypesPromote)
{
    const std::vector<GeoDetailConstPtr> inputs = { makeInput(eGeoShapeCube, true), makeInput(eGeoShapeGrid, false) };
    const GeoDetail out = GeoMerge::merge(inputs, nullptr);
    const GeoIndex aPoints = inputs[0]->pointCount();

    const GeoAttribute* aOnly = out.findAttribute(eGeoAttribClassPoint, "aOnly");
    const GeoAttribute* bOnly = out.findAttribute(eGeoAttribClassPoint, "bOnly");
    const GeoAttribute* id = out.findAttribute(eGeoAttribClassPoint, "id");
    ASSERT_NE(nullptr, aOnly);
    ASSERT_NE(nullptr, bOnly);
    ASSERT_NE(nullptr, id);
    EXPECT_EQ(eGeoStorageFloat32, id->storage());

    out.pointMap().forEachLive([&](GeoIndex index, GeoOffset p) {
        const bool fromA = index < aPoints;
        EXPECT_EQ(4, aOnly->get<std::int32_t>(std::size_t(p))) << "point " << index;
        EXPECT_EQ(7.f, bOnly->get<float>(std::size_t(p))) << "point " << index;
        EXPECT_EQ(fromA ? float(index) : float(index - aPoints) + 0.5f, id->get<float>(std::size_t(p))) << "point " << index;
    });
}

TEST(GeoMergeTest, SameNamedGroupsUnion)
{
    const std::vector<GeoDetailConstPtr> inputs = { makeInput(eGeoShapeCube, true), makeInput(eGeoShapeGrid, false) };
    const GeoDetail out = GeoMerge::merge(inputs, nullptr);
    const GeoIndex aPrims = inputs[0]->primitiveCount();
    const GeoIndex aPoints = inputs[0]->pointCount();

    const GeoElementGroup* g = out.findGroup(eGeoAttribClassPrimitive, "g");
    ASSERT_NE(nullptr, g);
    std::vector<GeoIndex> members;
    g->forEachLiveMember(out.primitiveMap(), [&](GeoIndex index, GeoOffset /*offset*/) {
        members.push_back(index);
    });
    EXPECT_EQ((std::vector<GeoIndex> { 0, aPrims + 1 }), members);

    const GeoElementGroup* bPoints = out.findGroup(eGeoAttribClassPoint, "bPoints");
    ASSERT_NE(nullptr, bPoints);
    EXPECT_EQ(1u, bPoints->countLive(out.pointMap()));
    EXPECT_TRUE(bPoints->contains(out.pointMap().offsetFromIndex(aPoints + 2)));
}

namespace {
GeoAttributeDesc
desc(const char* name,
     GeoStorageEnum storage,
     int tupleSize,
     bool isArray)
{
    GeoAttributeDesc d = desc(name, storage);
    d.tupleSize = tupleSize;
    d.isArray = isArray;

    return d;
}

double
component(const GeoAttribute& attribute,
          std::size_t offset,
          int c)
{
    switch (attribute.storage()) {
    case eGeoStorageInt32:
        return double(attribute.get<std::int32_t>(offset, c));
    case eGeoStorageInt64:
        return double(attribute.get<std::int64_t>(offset, c));
    case eGeoStorageFloat32:
        return double(attribute.get<float>(offset, c));
    case eGeoStorageFloat64:
        return attribute.get<double>(offset, c);
    case eGeoStorageString:
    case eGeoStorageDict:
        break;
    }

    return 0.;
}

float
shadingValue(float base,
             std::size_t offset,
             int c)
{
    return base + float(offset) * float(c + 1) + 0.25f * float(c);
}

// Replaces the vertex attribute @p name with one on @p cls whose element o holds shadingValue(base, o, c).
void
putShading(GeoDetailBuilder& builder,
           GeoAttribClassEnum cls,
           const char* name,
           float base,
           GeoTypeInfoEnum type = eGeoTypeInfoNormal,
           GeoStorageEnum storage = eGeoStorageFloat32)
{
    builder.removeAttribute(eGeoAttribClassVertex, name);
    GeoAttributeDesc d = desc(name, storage);
    d.tupleSize = 3;
    d.typeInfo = type;
    GeoAttribute& attribute = builder.addAttribute(cls, d);
    for (std::size_t o = 0; o < attribute.size(); ++o) {
        for (int c = 0; c < 3; ++c) {
            if (storage == eGeoStorageFloat64) {
                attribute.set<double>(o, double(shadingValue(base, o, c)), c);
            } else {
                attribute.set<float>(o, shadingValue(base, o, c), c);
            }
        }
    }
}

// What vertex @p vertex of @p in holds once @p name is spread onto vertices: the value of its
// finest class.
double
spreadValue(const GeoDetail& in,
            const char* name,
            GeoOffset vertex,
            int c)
{
    for (GeoAttribClassEnum cls : { eGeoAttribClassVertex, eGeoAttribClassPoint, eGeoAttribClassPrimitive, eGeoAttribClassDetail }) {
        const GeoAttribute* attribute = in.findAttribute(cls, name);
        if (!attribute) {
            continue;
        }
        switch (cls) {
        case eGeoAttribClassVertex:
            return component(*attribute, std::size_t(vertex), c);
        case eGeoAttribClassPoint:
            return component(*attribute, std::size_t(in.vertexPoint(vertex)), c);
        case eGeoAttribClassPrimitive:
            return component(*attribute, std::size_t(in.vertexPrimitive(vertex)), c);
        case eGeoAttribClassDetail:
            return component(*attribute, 0, c);
        }
    }
    ADD_FAILURE() << "no " << name << " in the input";

    return 0.;
}

// Every vertex of @p in, whose primitives start at @p primitiveBase in @p out, holds in @p merged
// the value spreadValue() gives.
void
expectVerticesCarry(const GeoDetail& out,
                    const GeoAttribute& merged,
                    const GeoDetail& in,
                    GeoIndex primitiveBase,
                    const char* name)
{
    in.primitiveMap().forEachLive([&](GeoIndex i, GeoOffset prim) {
        const GeoVertexRange src = in.primitiveVertices(prim);
        const GeoVertexRange dst = out.primitiveVertices(out.primitiveMap().offsetFromIndex(primitiveBase + i));
        ASSERT_EQ(src.count, dst.count) << "primitive " << i;
        for (GeoOffset j = 0; j < src.count; ++j) {
            for (int c = 0; c < 3; ++c) {
                EXPECT_EQ(spreadValue(in, name, src.start + j, c), component(merged, std::size_t(dst.start + j), c)) << name << " primitive " << i << " vertex " << j << " component " << c;
            }
        }
    });
}

// Piece k of a merge whose inputs disagree on attribute types and tuple sizes, leave attributes
// out, carry strings, arrays, groups and edge groups, mix primitive types and have holes; with
// mixedNormals, N sits on a different class from one piece to the next.
GeoDetailConstPtr
makeMixedPiece(int k,
               bool mixedNormals)
{
    GeoDetailBuilder builder;
    if (k % 3 == 0) {
        const float w[3] = { float(k), 1.f, 2.f };
        builder.addAttribute(eGeoAttribClassPoint, desc("w", eGeoStorageFloat32, 3, false)).setDefault<float>(std::span<const float>(w, 3));
    } else if (k % 3 == 1) {
        builder.addAttribute(eGeoAttribClassPoint, desc("w", eGeoStorageInt32));
    }
    builder.addAttribute(eGeoAttribClassPoint, desc("id", (k % 2 == 0) ? eGeoStorageInt64 : eGeoStorageInt32));
    if (k % 2 == 0) {
        builder.addAttribute(eGeoAttribClassPrimitive, desc("label", eGeoStorageString));
    }
    if (k % 4 == 1) {
        builder.addAttribute(eGeoAttribClassPoint, desc("arr", eGeoStorageFloat32, 2, true));
    }
    if (k % 5 == 0) {
        const double pw = 0.25 * k;
        builder.addAttribute(eGeoAttribClassPrimitive, desc("pw", eGeoStorageFloat64)).setDefault<double>(std::span<const double>(&pw, 1));
    }

    GeoShapeParams p;
    p.shape = (k % 4 == 3) ? eGeoShapeCube : eGeoShapeGrid;
    p.cubeSubdivisions = { 2, 2, 2 };
    p.gridRows = 6 + k % 5;
    p.gridColumns = 9;
    buildGeoShape(p, builder);

    const GeoIndexMap& points = builder.detail().pointMap();
    if (k % 4 == 2) {
        const std::int32_t three = 3;
        const GeoOffset corners[3] = { points.offsetFromIndex(0), points.offsetFromIndex(1), points.offsetFromIndex(2) };
        builder.appendPrimitives(eGeoPrimitivePolyline, std::span<const std::int32_t>(&three, 1), std::span<const GeoOffset>(corners, 3));
    }
    if (k % 6 == 5) {
        const GeoOffset first = builder.detail().primitiveMap().offsetFromIndex(0);
        builder.deletePrimitives(std::span<const GeoOffset>(&first, 1), true);
    }

    GeoAttribute* w = builder.attributeForWriting(eGeoAttribClassPoint, "w");
    GeoAttribute* id = builder.attributeForWriting(eGeoAttribClassPoint, "id");
    GeoAttribute* arr = builder.attributeForWriting(eGeoAttribClassPoint, "arr");
    std::vector<GeoOffset> grouped;
    builder.detail().pointMap().forEachLive([&](GeoIndex i, GeoOffset o) {
        if (w && (k % 3 == 1)) {
            w->set<std::int32_t>(std::size_t(o), std::int32_t(i * k));
        } else if (w && (i % 4 == 0)) {
            w->set<float>(std::size_t(o), 0.5f * float(i), 1);
        }
        if (k % 2 == 0) {
            id->set<std::int64_t>(std::size_t(o), std::int64_t(k) * 1000 + i);
        } else {
            id->set<std::int32_t>(std::size_t(o), std::int32_t(k * 1000 + i));
        }
        if (arr && (i % 3 != 0)) {
            const float values[4] = { float(k), float(i), float(k + 1), float(i + 1) };
            arr->setArray<float>(std::size_t(o), std::span<const float>(values, std::size_t(2 * (i % 3))));
        }
        if (i % 7 == 0) {
            grouped.push_back(o);
        }
    });
    builder.addGroup(eGeoAttribClassPoint, "pts").add(grouped);

    GeoAttribute* label = builder.attributeForWriting(eGeoAttribClassPrimitive, "label");
    builder.detail().primitiveMap().forEachLive([&](GeoIndex i, GeoOffset o) {
        if (label) {
            label->setString(std::size_t(o), "L" + std::to_string((k + i) % 5));
        }
        if ((k % 2 == 0) && (i == 0)) {
            builder.addGroup(eGeoAttribClassPrimitive, "g").add(o);
        }
    });
    if (k % 3 == 0) {
        const GeoIndexMap& livePoints = builder.detail().pointMap();
        const GeoEdge edge(livePoints.offsetFromIndex(0), livePoints.offsetFromIndex(1));
        builder.addEdgeGroup("e").add(std::span<const GeoEdge>(&edge, 1));
    }
    if (mixedNormals) {
        const GeoAttribClassEnum classes[] = { eGeoAttribClassVertex, eGeoAttribClassPoint, eGeoAttribClassPrimitive, eGeoAttribClassDetail };
        if (k % 4 != 0) {
            putShading(builder, classes[k % 4], "N", float(k));
        }
    }

    return std::make_shared<const GeoDetail>(builder.finish());
}

std::vector<GeoDetailConstPtr>
mixedPieces(int count,
            bool mixedNormals = false)
{
    std::vector<GeoDetailConstPtr> pieces;
    for (int k = 0; k < count; ++k) {
        pieces.push_back(makeMixedPiece(k, mixedNormals));
        if (k % 17 == 8) {
            pieces.push_back(nullptr);
            pieces.push_back(std::make_shared<const GeoDetail>());
        }
    }

    return pieces;
}
} // namespace

TEST(GeoMergeTest, ParallelMergeEqualsSerialMerge)
{
    const std::vector<GeoDetailConstPtr> inputs = mixedPieces(150, true);
    std::vector<std::string> serialWarnings;
    std::vector<std::string> parallelWarnings;
    std::optional<GeoDetail> serial;
    std::optional<GeoDetail> parallel;
    {
        AppTLS::ThreadBudgetScope budget(1);
        serial = GeoMerge::merge(inputs, &serialWarnings);
    }
    {
        AppTLS::ThreadBudgetScope budget(8);
        parallel = GeoMerge::merge(inputs, &parallelWarnings);
    }
    EXPECT_EQ(serialWarnings, parallelWarnings);
    EXPECT_GT(serial->pointCount(), GeoIndex(3 * kGeoPageSize));
    GeoDetailSame::expectSame(*serial, *parallel);

    const GeoAttribute* w = parallel->findAttribute(eGeoAttribClassPoint, "w");
    const GeoAttribute* id = parallel->findAttribute(eGeoAttribClassPoint, "id");
    const GeoAttribute* arr = parallel->findAttribute(eGeoAttribClassPoint, "arr");
    const GeoAttribute* label = parallel->findAttribute(eGeoAttribClassPrimitive, "label");
    const GeoAttribute* pw = parallel->findAttribute(eGeoAttribClassPrimitive, "pw");
    const GeoElementGroup* pts = parallel->findGroup(eGeoAttribClassPoint, "pts");
    const GeoElementGroup* g = parallel->findGroup(eGeoAttribClassPrimitive, "g");
    const GeoEdgeGroup* e = parallel->findEdgeGroup("e");
    const GeoAttribute* n = parallel->findAttribute(eGeoAttribClassVertex, "N");
    ASSERT_TRUE(n != NULL);
    EXPECT_TRUE(parallel->findAttribute(eGeoAttribClassPoint, "N") == NULL);
    EXPECT_TRUE(parallel->findAttribute(eGeoAttribClassPrimitive, "N") == NULL);
    EXPECT_TRUE(parallel->findAttribute(eGeoAttribClassDetail, "N") == NULL);
    ASSERT_TRUE(w != NULL);
    ASSERT_TRUE(id != NULL);
    ASSERT_TRUE(arr != NULL);
    ASSERT_TRUE(label != NULL);
    ASSERT_TRUE(pw != NULL);
    ASSERT_TRUE(pts != NULL);
    ASSERT_TRUE(g != NULL);
    ASSERT_TRUE(e != NULL);
    EXPECT_EQ(3, w->tupleSize());
    EXPECT_TRUE(arr->isArray());
    ASSERT_EQ(eGeoStorageFloat32, w->storage());
    ASSERT_EQ(eGeoStorageInt64, id->storage());
    ASSERT_EQ(eGeoStorageFloat64, pw->storage());

    // Every input's elements land after those of the inputs before it, in order. An input without
    // an attribute takes the default of the first input that has it: input 0's for "w" and "pw".
    GeoIndex pointBase = 0;
    GeoIndex primitiveBase = 0;
    std::size_t edgeCount = 0;
    int k = 0;
    for (const GeoDetailConstPtr& input : inputs) {
        if (!input || (input->pointCount() == 0)) {
            continue;
        }
        SCOPED_TRACE("input " + std::to_string(k));
        const GeoAttribute* inW = input->findAttribute(eGeoAttribClassPoint, "w");
        const GeoAttribute* inArr = input->findAttribute(eGeoAttribClassPoint, "arr");
        const GeoAttribute* inLabel = input->findAttribute(eGeoAttribClassPrimitive, "label");
        const GeoAttribute* inPw = input->findAttribute(eGeoAttribClassPrimitive, "pw");
        const GeoElementGroup* inPts = input->findGroup(eGeoAttribClassPoint, "pts");
        const GeoElementGroup* inG = input->findGroup(eGeoAttribClassPrimitive, "g");
        const GeoEdgeGroup* inE = input->findEdgeGroup("e");
        ASSERT_TRUE(inPts != NULL);
        std::vector<GeoOffset> outPoint(std::size_t(input->pointMap().offsetSize()), -1);

        input->pointMap().forEachLive([&](GeoIndex i, GeoOffset o) {
            const GeoOffset outOffset = parallel->pointMap().offsetFromIndex(pointBase + i);
            const std::size_t out = std::size_t(outOffset);
            outPoint[std::size_t(o)] = outOffset;
            EXPECT_EQ(input->pointPosition(o), parallel->pointPosition(outOffset)) << "point " << i;
            EXPECT_EQ(std::int64_t(k) * 1000 + i, id->get<std::int64_t>(out)) << "point " << i;

            float expected[3] = { 0.f, 1.f, 2.f };
            if (inW && (inW->storage() == eGeoStorageInt32)) {
                expected[0] = float(inW->get<std::int32_t>(std::size_t(o)));
                expected[1] = 0.f;
                expected[2] = 0.f;
            } else if (inW) {
                for (int c = 0; c < 3; ++c) {
                    expected[c] = inW->get<float>(std::size_t(o), c);
                }
            }
            for (int c = 0; c < 3; ++c) {
                EXPECT_EQ(expected[c], w->get<float>(out, c)) << "point " << i << " component " << c;
            }

            std::vector<float> expectedArray;
            std::vector<float> array;
            if (inArr) {
                inArr->getArray<float>(std::size_t(o), expectedArray);
            }
            arr->getArray<float>(out, array);
            EXPECT_EQ(expectedArray, array) << "point " << i;

            EXPECT_EQ(inPts->contains(o), pts->contains(outOffset)) << "point " << i;
        });

        input->primitiveMap().forEachLive([&](GeoIndex i, GeoOffset o) {
            const GeoOffset outOffset = parallel->primitiveMap().offsetFromIndex(primitiveBase + i);
            const std::size_t out = std::size_t(outOffset);
            EXPECT_EQ(inLabel ? std::string(inLabel->getString(std::size_t(o))) : std::string(), std::string(label->getString(out))) << "primitive " << i;
            EXPECT_EQ(inPw ? inPw->get<double>(std::size_t(o)) : 0., pw->get<double>(out)) << "primitive " << i;
            EXPECT_EQ(inG && inG->contains(o), g->contains(outOffset)) << "primitive " << i;

            EXPECT_EQ(input->primitiveType(o), parallel->primitiveType(outOffset)) << "primitive " << i;
            const GeoVertexRange inVertices = input->primitiveVertices(o);
            const GeoVertexRange outVertices = parallel->primitiveVertices(outOffset);
            ASSERT_EQ(inVertices.count, outVertices.count) << "primitive " << i;
            for (GeoIndex v = 0; v < GeoIndex(inVertices.count); ++v) {
                EXPECT_EQ(outPoint[std::size_t(input->vertexPoint(inVertices.start + v))], parallel->vertexPoint(outVertices.start + v)) << "primitive " << i << " vertex " << v;
            }
        });

        expectVerticesCarry(*parallel, *n, *input, primitiveBase, "N");

        if (inE) {
            for (const GeoEdge& edge : inE->edges()) {
                EXPECT_TRUE(e->contains(outPoint[std::size_t(edge.p0)], outPoint[std::size_t(edge.p1)]));
                ++edgeCount;
            }
        }
        pointBase += input->pointCount();
        primitiveBase += input->primitiveCount();
        ++k;
    }
    EXPECT_EQ(150, k);
    EXPECT_EQ(pointBase, parallel->pointCount());
    EXPECT_EQ(primitiveBase, parallel->primitiveCount());
    EXPECT_GT(edgeCount, std::size_t(0));
    EXPECT_EQ(edgeCount, e->size());
}

TEST(GeoMergeTest, MergeCancelledPartWayReturnsNothingAndLeavesLaterMergesWhole)
{
    const std::vector<GeoDetailConstPtr> inputs = mixedPieces(60);
    const GeoDetail full = GeoMerge::merge(inputs, nullptr);
    std::size_t nonNull = 0;
    for (const GeoDetailConstPtr& input : inputs) {
        nonNull += input ? 1 : 0;
    }

    for (int threads : { 1, 8 }) {
        AppTLS::ThreadBudgetScope budget(threads);
        bool cancelledAtLeastOnceAfterTheUnion = false;
        for (std::size_t after = 1; after < nonNull + 80; ++after) {
            std::atomic<std::size_t> asked(0);
            const std::function<bool()> cancelled = [&]() { return ++asked >= after; };
            const std::optional<GeoDetail> out = GeoMerge::merge(inputs, nullptr, cancelled);
            if (after <= nonNull + 1) {
                EXPECT_FALSE(out.has_value()) << threads << " threads, cancelled at ask " << after;
            }
            if (!out) {
                cancelledAtLeastOnceAfterTheUnion = cancelledAtLeastOnceAfterTheUnion || (after > nonNull);
                continue;
            }
            EXPECT_EQ(full.contentHash(), out->contentHash()) << threads << " threads, cancelled at ask " << after;
        }
        EXPECT_TRUE(cancelledAtLeastOnceAfterTheUnion) << threads << " threads";
        const std::optional<GeoDetail> again = GeoMerge::merge(inputs, nullptr, std::function<bool()>());
        ASSERT_TRUE(again.has_value());
        EXPECT_EQ(full.contentHash(), again->contentHash());
    }
}

namespace {
GeoDetail
shapeDetail(GeoShapeEnum which)
{
    GeoDetailBuilder builder;
    GeoShapeParams p;
    p.shape = which;
    p.cubeSubdivisions = { 1, 1, 1 };
    p.gridRows = 40;
    p.gridColumns = 40;
    buildGeoShape(p, builder);

    return builder.finish();
}

// A cube whose N sits on @p cls only.
GeoDetailConstPtr
cubeWithNormals(GeoAttribClassEnum cls,
                float base,
                GeoStorageEnum storage = eGeoStorageFloat32)
{
    GeoDetailBuilder builder(shapeDetail(eGeoShapeCube));
    putShading(builder, cls, "N", base, eGeoTypeInfoNormal, storage);

    return std::make_shared<const GeoDetail>(builder.finish());
}

// Points and no primitives, N on the points.
GeoDetailConstPtr
pointCloudWithNormals(float base)
{
    GeoDetailBuilder builder;
    builder.appendPoints(GeoIndex(5));
    putShading(builder, eGeoAttribClassPoint, "N", base);

    return std::make_shared<const GeoDetail>(builder.finish());
}

std::vector<GeoAttribClassEnum>
classesHolding(const GeoDetail& detail,
               const char* name)
{
    std::vector<GeoAttribClassEnum> out;
    for (GeoAttribClassEnum cls : { eGeoAttribClassPoint, eGeoAttribClassVertex, eGeoAttribClassPrimitive, eGeoAttribClassDetail }) {
        if (detail.findAttribute(cls, name)) {
            out.push_back(cls);
        }
    }

    return out;
}

void
expectPointsCarry(const GeoDetail& out,
                  const GeoAttribute& merged,
                  const GeoDetail& in,
                  GeoIndex pointBase,
                  const char* name)
{
    const GeoAttribute* point = in.findAttribute(eGeoAttribClassPoint, name);
    const GeoAttribute* detail = in.findAttribute(eGeoAttribClassDetail, name);
    ASSERT_TRUE(point || detail);
    in.pointMap().forEachLive([&](GeoIndex i, GeoOffset o) {
        const std::size_t dst = std::size_t(out.pointMap().offsetFromIndex(pointBase + i));
        for (int c = 0; c < 3; ++c) {
            const double expected = point ? component(*point, std::size_t(o), c) : component(*detail, 0, c);
            EXPECT_EQ(expected, component(merged, dst, c)) << name << " point " << i << " component " << c;
        }
    });
}
} // namespace

TEST(GeoMergeTest, ShadingClassesThatAgreeStayAndShareTheFirstInputsPages)
{
    // The grid's own normals are uniform, and the merge compacts uniform pages into constant ones,
    // so page sharing shows only with values that differ from element to element.
    GeoDetailBuilder a(shapeDetail(eGeoShapeGrid));
    putShading(a, eGeoAttribClassVertex, "N", 0.5f);
    putShading(a, eGeoAttribClassPoint, "Cd", 1.f, eGeoTypeInfoColour);
    GeoDetailBuilder b(shapeDetail(eGeoShapeCube));
    putShading(b, eGeoAttribClassVertex, "N", 1.5f);
    putShading(b, eGeoAttribClassPoint, "Cd", 2.f, eGeoTypeInfoColour);
    const std::vector<GeoDetailConstPtr> inputs = { std::make_shared<const GeoDetail>(a.finish()), std::make_shared<const GeoDetail>(b.finish()) };
    ASSERT_GT(inputs[0]->vertexCount(), GeoIndex(2 * kGeoPageSize));

    const GeoDetail out = GeoMerge::merge(inputs, nullptr);
    EXPECT_EQ(std::vector<GeoAttribClassEnum> { eGeoAttribClassVertex }, classesHolding(out, "N"));
    EXPECT_EQ(std::vector<GeoAttribClassEnum> { eGeoAttribClassPoint }, classesHolding(out, "Cd"));
    const GeoAttribute* n = out.findAttribute(eGeoAttribClassVertex, "N");
    const GeoAttribute* cd = out.findAttribute(eGeoAttribClassPoint, "Cd");
    ASSERT_TRUE(n != NULL);
    ASSERT_TRUE(cd != NULL);
    EXPECT_EQ(inputs[0]->findAttribute(eGeoAttribClassVertex, "N")->pageView<float>(0).values, n->pageView<float>(0).values);
    expectVerticesCarry(out, *n, *inputs[0], 0, "N");
    expectVerticesCarry(out, *n, *inputs[1], inputs[0]->primitiveCount(), "N");
    expectPointsCarry(out, *cd, *inputs[0], 0, "Cd");
    expectPointsCarry(out, *cd, *inputs[1], inputs[0]->pointCount(), "Cd");
}

TEST(GeoMergeTest, VertexAndPrimitiveNormalsGoToVerticesAndTheAgreeingInputKeepsItsPages)
{
    GeoDetailBuilder a(shapeDetail(eGeoShapeGrid));
    putShading(a, eGeoAttribClassVertex, "N", 0.5f);
    const std::vector<GeoDetailConstPtr> inputs = { std::make_shared<const GeoDetail>(a.finish()), cubeWithNormals(eGeoAttribClassPrimitive, 3.f) };
    ASSERT_GT(inputs[0]->vertexCount(), GeoIndex(2 * kGeoPageSize));
    std::vector<std::string> warnings;
    const GeoDetail out = GeoMerge::merge(inputs, &warnings);
    EXPECT_TRUE(warnings.empty());

    EXPECT_EQ(std::vector<GeoAttribClassEnum> { eGeoAttribClassVertex }, classesHolding(out, "N"));
    const GeoAttribute* n = out.findAttribute(eGeoAttribClassVertex, "N");
    ASSERT_TRUE(n != NULL);
    EXPECT_EQ(inputs[0]->findAttribute(eGeoAttribClassVertex, "N")->pageView<float>(0).values, n->pageView<float>(0).values);
    expectVerticesCarry(out, *n, *inputs[0], 0, "N");
    expectVerticesCarry(out, *n, *inputs[1], inputs[0]->primitiveCount(), "N");
}

TEST(GeoMergeTest, PointAndPrimitiveNormalsGoToVertices)
{
    const std::vector<GeoDetailConstPtr> inputs = { cubeWithNormals(eGeoAttribClassPoint, 1.f), cubeWithNormals(eGeoAttribClassPrimitive, 2.f) };
    const GeoDetail out = GeoMerge::merge(inputs, nullptr);

    EXPECT_EQ(std::vector<GeoAttribClassEnum> { eGeoAttribClassVertex }, classesHolding(out, "N"));
    const GeoAttribute* n = out.findAttribute(eGeoAttribClassVertex, "N");
    ASSERT_TRUE(n != NULL);
    expectVerticesCarry(out, *n, *inputs[0], 0, "N");
    expectVerticesCarry(out, *n, *inputs[1], inputs[0]->primitiveCount(), "N");
}

TEST(GeoMergeTest, DetailNormalsSpreadOverTheInputsElements)
{
    for (GeoAttribClassEnum other : { eGeoAttribClassPoint, eGeoAttribClassPrimitive, eGeoAttribClassVertex }) {
        SCOPED_TRACE("other class " + std::to_string(int(other)));
        const std::vector<GeoDetailConstPtr> inputs = { cubeWithNormals(eGeoAttribClassDetail, 5.f), cubeWithNormals(other, 1.f) };
        const GeoDetail out = GeoMerge::merge(inputs, nullptr);

        EXPECT_EQ(std::vector<GeoAttribClassEnum> { other }, classesHolding(out, "N"));
        const GeoAttribute* n = out.findAttribute(other, "N");
        ASSERT_TRUE(n != NULL);
        if (other == eGeoAttribClassPoint) {
            expectPointsCarry(out, *n, *inputs[0], 0, "N");
            expectPointsCarry(out, *n, *inputs[1], inputs[0]->pointCount(), "N");
        } else if (other == eGeoAttribClassVertex) {
            expectVerticesCarry(out, *n, *inputs[0], 0, "N");
            expectVerticesCarry(out, *n, *inputs[1], inputs[0]->primitiveCount(), "N");
        } else {
            for (int which = 0; which < 2; ++which) {
                const GeoDetail& in = *inputs[std::size_t(which)];
                const GeoIndex base = which == 0 ? 0 : inputs[0]->primitiveCount();
                const GeoAttribute* own = in.findAttribute(which == 0 ? eGeoAttribClassDetail : eGeoAttribClassPrimitive, "N");
                ASSERT_TRUE(own != NULL);
                in.primitiveMap().forEachLive([&](GeoIndex i, GeoOffset o) {
                    const std::size_t dst = std::size_t(out.primitiveMap().offsetFromIndex(base + i));
                    for (int c = 0; c < 3; ++c) {
                        EXPECT_EQ(component(*own, which == 0 ? 0 : std::size_t(o), c), component(*n, dst, c)) << "input " << which << " primitive " << i;
                    }
                });
            }
        }
    }
}

TEST(GeoMergeTest, AnInputWithSeveralClassesGivesItsFinestAndDropsTheRest)
{
    GeoDetailBuilder a(shapeDetail(eGeoShapeCube));
    putShading(a, eGeoAttribClassPrimitive, "N", 9.f);
    putShading(a, eGeoAttribClassPoint, "N", 4.f);
    GeoDetailConstPtr first = std::make_shared<const GeoDetail>(a.finish());
    const std::vector<GeoDetailConstPtr> inputs = { first, cubeWithNormals(eGeoAttribClassVertex, 2.f) };
    const GeoDetail out = GeoMerge::merge(inputs, nullptr);

    EXPECT_EQ(std::vector<GeoAttribClassEnum> { eGeoAttribClassVertex }, classesHolding(out, "N"));
    const GeoAttribute* n = out.findAttribute(eGeoAttribClassVertex, "N");
    ASSERT_TRUE(n != NULL);
    const GeoAttribute* points = first->findAttribute(eGeoAttribClassPoint, "N");
    ASSERT_TRUE(points != NULL);
    first->primitiveMap().forEachLive([&](GeoIndex i, GeoOffset prim) {
        const GeoVertexRange src = first->primitiveVertices(prim);
        const GeoVertexRange dst = out.primitiveVertices(out.primitiveMap().offsetFromIndex(i));
        for (GeoOffset j = 0; j < src.count; ++j) {
            for (int c = 0; c < 3; ++c) {
                EXPECT_EQ(component(*points, std::size_t(first->vertexPoint(src.start + j)), c), component(*n, std::size_t(dst.start + j), c));
            }
        }
    });
    expectVerticesCarry(out, *n, *inputs[1], first->primitiveCount(), "N");
}

TEST(GeoMergeTest, APointCloudKeepsItsNormalsOnItsPoints)
{
    const std::vector<GeoDetailConstPtr> inputs = { pointCloudWithNormals(6.f), cubeWithNormals(eGeoAttribClassVertex, 1.f), cubeWithNormals(eGeoAttribClassPrimitive, 2.f) };
    const GeoDetail out = GeoMerge::merge(inputs, nullptr);

    EXPECT_EQ((std::vector<GeoAttribClassEnum> { eGeoAttribClassPoint, eGeoAttribClassVertex }), classesHolding(out, "N"));
    const GeoAttribute* points = out.findAttribute(eGeoAttribClassPoint, "N");
    const GeoAttribute* vertices = out.findAttribute(eGeoAttribClassVertex, "N");
    ASSERT_TRUE(points != NULL);
    ASSERT_TRUE(vertices != NULL);
    expectPointsCarry(out, *points, *inputs[0], 0, "N");
    expectVerticesCarry(out, *vertices, *inputs[1], 0, "N");
    expectVerticesCarry(out, *vertices, *inputs[2], inputs[1]->primitiveCount(), "N");
}

TEST(GeoMergeTest, APointCloudDetailMovesPrimitiveNormalsToVertices)
{
    GeoDetailBuilder cloud;
    cloud.appendPoints(GeoIndex(4));
    putShading(cloud, eGeoAttribClassDetail, "N", 7.f);
    const std::vector<GeoDetailConstPtr> inputs = { std::make_shared<const GeoDetail>(cloud.finish()), cubeWithNormals(eGeoAttribClassPrimitive, 2.f) };
    const GeoDetail out = GeoMerge::merge(inputs, nullptr);

    EXPECT_EQ((std::vector<GeoAttribClassEnum> { eGeoAttribClassPoint, eGeoAttribClassVertex }), classesHolding(out, "N"));
    const GeoAttribute* points = out.findAttribute(eGeoAttribClassPoint, "N");
    const GeoAttribute* vertices = out.findAttribute(eGeoAttribClassVertex, "N");
    ASSERT_TRUE(points != NULL);
    ASSERT_TRUE(vertices != NULL);
    expectPointsCarry(out, *points, *inputs[0], 0, "N");
    expectVerticesCarry(out, *vertices, *inputs[1], 0, "N");
}

TEST(GeoMergeTest, AChainedMergeKeepsAPointCloudsNormalsOnItsPoints)
{
    const std::vector<GeoDetailConstPtr> firstInputs = { cubeWithNormals(eGeoAttribClassVertex, 1.f), pointCloudWithNormals(6.f) };
    const GeoDetailConstPtr first = std::make_shared<const GeoDetail>(GeoMerge::merge(firstInputs, nullptr));
    ASSERT_EQ((std::vector<GeoAttribClassEnum> { eGeoAttribClassPoint, eGeoAttribClassVertex }), classesHolding(*first, "N"));

    for (GeoAttribClassEnum other : { eGeoAttribClassVertex, eGeoAttribClassPoint, eGeoAttribClassPrimitive }) {
        SCOPED_TRACE("other class " + std::to_string(int(other)));
        const std::vector<GeoDetailConstPtr> inputs = { first, cubeWithNormals(other, 2.f) };
        const GeoDetail out = GeoMerge::merge(inputs, nullptr);

        EXPECT_EQ((std::vector<GeoAttribClassEnum> { eGeoAttribClassPoint, eGeoAttribClassVertex }), classesHolding(out, "N"));
        const GeoAttribute* points = out.findAttribute(eGeoAttribClassPoint, "N");
        const GeoAttribute* vertices = out.findAttribute(eGeoAttribClassVertex, "N");
        ASSERT_TRUE(points != NULL);
        ASSERT_TRUE(vertices != NULL);
        expectPointsCarry(out, *points, *firstInputs[1], firstInputs[0]->pointCount(), "N");
        expectVerticesCarry(out, *vertices, *first, 0, "N");
        expectVerticesCarry(out, *vertices, *inputs[1], first->primitiveCount(), "N");
    }
}

TEST(GeoMergeTest, TypesThatDifferAreWidenedAfterTheMove)
{
    const std::vector<GeoDetailConstPtr> inputs = { cubeWithNormals(eGeoAttribClassVertex, 1.f), cubeWithNormals(eGeoAttribClassPrimitive, 2.f, eGeoStorageFloat64) };
    std::vector<std::string> warnings;
    const GeoDetail out = GeoMerge::merge(inputs, &warnings);
    EXPECT_TRUE(warnings.empty());

    EXPECT_EQ(std::vector<GeoAttribClassEnum> { eGeoAttribClassVertex }, classesHolding(out, "N"));
    const GeoAttribute* n = out.findAttribute(eGeoAttribClassVertex, "N");
    ASSERT_TRUE(n != NULL);
    EXPECT_EQ(eGeoStorageFloat64, n->storage());
    expectVerticesCarry(out, *n, *inputs[0], 0, "N");
    expectVerticesCarry(out, *n, *inputs[1], inputs[0]->primitiveCount(), "N");
}

TEST(GeoMergeTest, OnlyShadingAttributesMoveAndMissingOnesTakeTheirDefault)
{
    // Cd's default is set while the detail is empty, so the third input, which lacks Cd, shows
    // whether the move kept it.
    GeoDetailBuilder a;
    GeoAttributeDesc cdDesc = desc("Cd", eGeoStorageFloat32);
    cdDesc.tupleSize = 3;
    const float half[3] = { 0.5f, 0.25f, 0.125f };
    a.addAttribute(eGeoAttribClassPrimitive, cdDesc).setDefault<float>(std::span<const float>(half, 3));
    GeoShapeParams cube;
    cube.shape = eGeoShapeCube;
    cube.cubeSubdivisions = { 1, 1, 1 };
    buildGeoShape(cube, a);
    putShading(a, eGeoAttribClassPoint, "uv", 1.f, eGeoTypeInfoNone);
    putShading(a, eGeoAttribClassPrimitive, "tint", 2.f, eGeoTypeInfoColour);
    putShading(a, eGeoAttribClassPoint, "v", 3.f, eGeoTypeInfoVector);
    a.addAttribute(eGeoAttribClassPrimitive, desc("name", eGeoStorageString));
    a.removeAttribute(eGeoAttribClassVertex, "N");

    GeoDetailBuilder b(shapeDetail(eGeoShapeCube));
    putShading(b, eGeoAttribClassVertex, "tint", 4.f, eGeoTypeInfoColour);
    putShading(b, eGeoAttribClassPrimitive, "v", 5.f, eGeoTypeInfoVector);
    putShading(b, eGeoAttribClassPoint, "Cd", 6.f, eGeoTypeInfoNone);
    b.addAttribute(eGeoAttribClassPoint, desc("name", eGeoStorageString));

    GeoDetailBuilder c(shapeDetail(eGeoShapeCube));
    c.removeAttribute(eGeoAttribClassVertex, "N");

    const std::vector<GeoDetailConstPtr> inputs = { std::make_shared<const GeoDetail>(a.finish()), std::make_shared<const GeoDetail>(b.finish()), std::make_shared<const GeoDetail>(c.finish()) };
    const GeoDetail out = GeoMerge::merge(inputs, nullptr);
    const GeoIndex bBase = inputs[0]->primitiveCount();
    const GeoIndex cBase = bBase + inputs[1]->primitiveCount();

    EXPECT_EQ(std::vector<GeoAttribClassEnum> { eGeoAttribClassVertex }, classesHolding(out, "uv"));
    EXPECT_EQ(std::vector<GeoAttribClassEnum> { eGeoAttribClassVertex }, classesHolding(out, "tint"));
    EXPECT_EQ(std::vector<GeoAttribClassEnum> { eGeoAttribClassVertex }, classesHolding(out, "Cd"));
    EXPECT_EQ(std::vector<GeoAttribClassEnum> { eGeoAttribClassVertex }, classesHolding(out, "N"));
    EXPECT_EQ((std::vector<GeoAttribClassEnum> { eGeoAttribClassPoint, eGeoAttribClassPrimitive }), classesHolding(out, "v"));
    EXPECT_EQ((std::vector<GeoAttribClassEnum> { eGeoAttribClassPoint, eGeoAttribClassPrimitive }), classesHolding(out, "name"));

    for (const char* name : { "uv", "tint" }) {
        const GeoAttribute* merged = out.findAttribute(eGeoAttribClassVertex, name);
        ASSERT_TRUE(merged != NULL);
        expectVerticesCarry(out, *merged, *inputs[0], 0, name);
        expectVerticesCarry(out, *merged, *inputs[1], bBase, name);
    }
    const GeoAttribute* cd = out.findAttribute(eGeoAttribClassVertex, "Cd");
    ASSERT_TRUE(cd != NULL);
    expectVerticesCarry(out, *cd, *inputs[0], 0, "Cd");
    expectVerticesCarry(out, *cd, *inputs[1], bBase, "Cd");
    const GeoVertexRange first = out.primitiveVertices(out.primitiveMap().offsetFromIndex(cBase));
    const GeoVertexRange last = out.primitiveVertices(out.primitiveMap().offsetFromIndex(out.primitiveCount() - 1));
    for (GeoOffset v = first.start; v < last.start + last.count; ++v) {
        for (int k = 0; k < 3; ++k) {
            EXPECT_EQ(double(half[k]), component(*cd, std::size_t(v), k)) << "vertex " << v;
        }
    }
    const GeoAttribute* n = out.findAttribute(eGeoAttribClassVertex, "N");
    ASSERT_TRUE(n != NULL);
    expectVerticesCarry(out, *n, *inputs[1], bBase, "N");
}

TEST(GeoMergeTest, AMixedMergeOfOneInputPassesItThrough)
{
    GeoDetailBuilder a(shapeDetail(eGeoShapeCube));
    putShading(a, eGeoAttribClassPoint, "Cd", 1.f, eGeoTypeInfoColour);
    putShading(a, eGeoAttribClassDetail, "N", 2.f);
    const GeoDetailConstPtr only = std::make_shared<const GeoDetail>(a.finish());
    const std::vector<GeoDetailConstPtr> inputs = { nullptr, only };
    const GeoDetail out = GeoMerge::merge(inputs, nullptr);

    EXPECT_EQ(only->contentHash(), out.contentHash());
    EXPECT_EQ(std::vector<GeoAttribClassEnum> { eGeoAttribClassDetail }, classesHolding(out, "N"));
    EXPECT_EQ(std::vector<GeoAttribClassEnum> { eGeoAttribClassPoint }, classesHolding(out, "Cd"));
}

TEST(GeoMergeTest, AMixedMergeCancelledReturnsNothing)
{
    const std::vector<GeoDetailConstPtr> inputs = { cubeWithNormals(eGeoAttribClassVertex, 1.f), cubeWithNormals(eGeoAttribClassPoint, 2.f), cubeWithNormals(eGeoAttribClassPrimitive, 3.f), cubeWithNormals(eGeoAttribClassDetail, 4.f) };
    const GeoDetail full = GeoMerge::merge(inputs, nullptr);
    EXPECT_FALSE(GeoMerge::merge(inputs, nullptr, []() { return true; }).has_value());

    for (int threads : { 1, 8 }) {
        AppTLS::ThreadBudgetScope budget(threads);
        for (std::size_t after = 1; after < 40; ++after) {
            std::atomic<std::size_t> asked(0);
            const std::function<bool()> cancelled = [&]() { return ++asked >= after; };
            const std::optional<GeoDetail> out = GeoMerge::merge(inputs, nullptr, cancelled);
            if (after <= 2 * inputs.size()) {
                EXPECT_FALSE(out.has_value()) << threads << " threads, cancelled at ask " << after;
            }
            if (out) {
                EXPECT_EQ(full.contentHash(), out->contentHash()) << threads << " threads, cancelled at ask " << after;
            }
        }
    }
}

namespace {
// A cube whose Cd sits on @p cls only.
GeoDetailConstPtr
cubeWithColours(GeoAttribClassEnum cls,
                float base,
                GeoStorageEnum storage = eGeoStorageFloat32)
{
    GeoDetailBuilder builder(shapeDetail(eGeoShapeCube));
    putShading(builder, cls, "Cd", base, eGeoTypeInfoColour, storage);

    return std::make_shared<const GeoDetail>(builder.finish());
}

// Every primitive of every input holds in @p merged the input's own primitive value of @p name,
// or its detail value when the input holds it on the detail.
void
expectPrimitivesCarryEachInputs(const GeoDetail& out,
                                const GeoAttribute& merged,
                                const std::vector<GeoDetailConstPtr>& inputs,
                                const char* name)
{
    GeoIndex base = 0;
    for (std::size_t k = 0; k < inputs.size(); ++k) {
        const GeoDetail& in = *inputs[k];
        const GeoAttribute* primitive = in.findAttribute(eGeoAttribClassPrimitive, name);
        const GeoAttribute* detail = in.findAttribute(eGeoAttribClassDetail, name);
        ASSERT_TRUE(primitive || detail) << "input " << k;
        in.primitiveMap().forEachLive([&](GeoIndex i, GeoOffset o) {
            const std::size_t dst = std::size_t(out.primitiveMap().offsetFromIndex(base + i));
            for (int c = 0; c < 3; ++c) {
                const double expected = primitive ? component(*primitive, std::size_t(o), c) : component(*detail, 0, c);
                EXPECT_EQ(expected, component(merged, dst, c)) << name << " input " << k << " primitive " << i << " component " << c;
            }
        });
        base += in.primitiveCount();
    }
}
} // namespace

TEST(GeoMergeTest, DifferingDetailColoursGoOntoEachInputsPrimitives)
{
    const std::vector<GeoDetailConstPtr> inputs = { cubeWithColours(eGeoAttribClassDetail, 1.f), cubeWithColours(eGeoAttribClassDetail, 5.f) };
    const GeoDetail out = GeoMerge::merge(inputs, nullptr);

    EXPECT_EQ(std::vector<GeoAttribClassEnum> { eGeoAttribClassPrimitive }, classesHolding(out, "Cd"));
    const GeoAttribute* cd = out.findAttribute(eGeoAttribClassPrimitive, "Cd");
    ASSERT_TRUE(cd != NULL);
    EXPECT_EQ(eGeoTypeInfoColour, cd->typeInfo());
    expectPrimitivesCarryEachInputs(out, *cd, inputs, "Cd");
}

TEST(GeoMergeTest, EqualDetailColoursStayOnTheDetailAndShareTheFirstInputsPages)
{
    for (GeoStorageEnum storage : { eGeoStorageFloat32, eGeoStorageFloat64 }) {
        SCOPED_TRACE("second input storage " + std::to_string(int(storage)));
        GeoDetailBuilder a(shapeDetail(eGeoShapeGrid));
        putShading(a, eGeoAttribClassVertex, "N", 0.5f);
        putShading(a, eGeoAttribClassDetail, "Cd", 2.f, eGeoTypeInfoColour);
        GeoDetailBuilder b(shapeDetail(eGeoShapeCube));
        putShading(b, eGeoAttribClassVertex, "N", 1.5f);
        putShading(b, eGeoAttribClassDetail, "Cd", 2.f, eGeoTypeInfoColour, storage);
        const std::vector<GeoDetailConstPtr> inputs = { std::make_shared<const GeoDetail>(a.finish()), std::make_shared<const GeoDetail>(b.finish()) };
        ASSERT_GT(inputs[0]->vertexCount(), GeoIndex(2 * kGeoPageSize));

        const GeoDetail out = GeoMerge::merge(inputs, nullptr);
        EXPECT_EQ(std::vector<GeoAttribClassEnum> { eGeoAttribClassDetail }, classesHolding(out, "Cd"));
        const GeoAttribute* cd = out.findAttribute(eGeoAttribClassDetail, "Cd");
        ASSERT_TRUE(cd != NULL);
        const GeoAttribute* own = inputs[0]->findAttribute(eGeoAttribClassDetail, "Cd");
        ASSERT_TRUE(own != NULL);
        for (int c = 0; c < 3; ++c) {
            EXPECT_EQ(component(*own, 0, c), component(*cd, 0, c)) << "component " << c;
        }
        const GeoAttribute* n = out.findAttribute(eGeoAttribClassVertex, "N");
        ASSERT_TRUE(n != NULL);
        EXPECT_EQ(inputs[0]->findAttribute(eGeoAttribClassVertex, "N")->pageView<float>(0).values, n->pageView<float>(0).values);
        expectVerticesCarry(out, *n, *inputs[0], 0, "N");
        expectVerticesCarry(out, *n, *inputs[1], inputs[0]->primitiveCount(), "N");
    }
}

TEST(GeoMergeTest, DetailColoursMeetingPrimitiveColoursFollowTheFinestClass)
{
    const std::vector<GeoDetailConstPtr> inputs = { cubeWithColours(eGeoAttribClassDetail, 5.f), cubeWithColours(eGeoAttribClassPrimitive, 1.f), cubeWithColours(eGeoAttribClassDetail, 5.f), cubeWithColours(eGeoAttribClassDetail, 9.f) };
    const GeoDetail out = GeoMerge::merge(inputs, nullptr);

    EXPECT_EQ(std::vector<GeoAttribClassEnum> { eGeoAttribClassPrimitive }, classesHolding(out, "Cd"));
    const GeoAttribute* cd = out.findAttribute(eGeoAttribClassPrimitive, "Cd");
    ASSERT_TRUE(cd != NULL);
    expectPrimitivesCarryEachInputs(out, *cd, inputs, "Cd");

    const std::vector<GeoDetailConstPtr> withVertices = { cubeWithColours(eGeoAttribClassDetail, 5.f), cubeWithColours(eGeoAttribClassVertex, 1.f), cubeWithColours(eGeoAttribClassDetail, 9.f) };
    const GeoDetail vertexOut = GeoMerge::merge(withVertices, nullptr);
    EXPECT_EQ(std::vector<GeoAttribClassEnum> { eGeoAttribClassVertex }, classesHolding(vertexOut, "Cd"));
    const GeoAttribute* vertexCd = vertexOut.findAttribute(eGeoAttribClassVertex, "Cd");
    ASSERT_TRUE(vertexCd != NULL);
    GeoIndex base = 0;
    for (const GeoDetailConstPtr& in : withVertices) {
        expectVerticesCarry(vertexOut, *vertexCd, *in, base, "Cd");
        base += in->primitiveCount();
    }
}

namespace {
// A cube whose detail Cd is the array @p values of float triples.
GeoDetailConstPtr
cubeWithDetailColourArray(const std::vector<float>& values)
{
    GeoDetailBuilder builder(shapeDetail(eGeoShapeCube));
    GeoAttributeDesc d = desc("Cd", eGeoStorageFloat32, 3, true);
    d.typeInfo = eGeoTypeInfoColour;
    GeoAttribute& attribute = builder.addAttribute(eGeoAttribClassDetail, d);
    attribute.setArray<float>(0, std::span<const float>(values));

    return std::make_shared<const GeoDetail>(builder.finish());
}

// A cube whose detail Cd is the int64 triple (@p red, 0, 0).
GeoDetailConstPtr
cubeWithDetailInt64Colour(std::int64_t red)
{
    GeoDetailBuilder builder(shapeDetail(eGeoShapeCube));
    GeoAttributeDesc d = desc("Cd", eGeoStorageInt64, 3, false);
    d.typeInfo = eGeoTypeInfoColour;
    GeoAttribute& attribute = builder.addAttribute(eGeoAttribClassDetail, d);
    attribute.set<std::int64_t>(0, red, 0);

    return std::make_shared<const GeoDetail>(builder.finish());
}
} // namespace

TEST(GeoMergeTest, DifferingDetailColourArraysGoOntoEachInputsPrimitives)
{
    const std::vector<std::vector<float>> values = { { 1.f, 2.f, 3.f }, { 1.f, 2.f, 3.f, 4.f, 5.f, 6.f }, { 1.f, 2.f, 7.f } };
    std::vector<GeoDetailConstPtr> inputs;
    for (const std::vector<float>& v : values) {
        inputs.push_back(cubeWithDetailColourArray(v));
    }
    const GeoDetail out = GeoMerge::merge(inputs, nullptr);

    EXPECT_EQ(std::vector<GeoAttribClassEnum> { eGeoAttribClassPrimitive }, classesHolding(out, "Cd"));
    const GeoAttribute* cd = out.findAttribute(eGeoAttribClassPrimitive, "Cd");
    ASSERT_TRUE(cd != NULL);
    ASSERT_TRUE(cd->isArray());
    GeoIndex base = 0;
    std::vector<float> held;
    for (std::size_t k = 0; k < inputs.size(); ++k) {
        for (GeoIndex i = 0; i < inputs[k]->primitiveCount(); ++i) {
            cd->getArray<float>(std::size_t(out.primitiveMap().offsetFromIndex(base + i)), held);
            EXPECT_EQ(values[k], held) << "input " << k << " primitive " << i;
        }
        base += inputs[k]->primitiveCount();
    }
}

TEST(GeoMergeTest, EqualDetailColourArraysStayOnTheDetail)
{
    const std::vector<float> values = { 1.f, 2.f, 3.f, 4.f, 5.f, 6.f };
    const std::vector<GeoDetailConstPtr> inputs = { cubeWithDetailColourArray(values), cubeWithDetailColourArray(values) };
    const GeoDetail out = GeoMerge::merge(inputs, nullptr);

    EXPECT_EQ(std::vector<GeoAttribClassEnum> { eGeoAttribClassDetail }, classesHolding(out, "Cd"));
    const GeoAttribute* cd = out.findAttribute(eGeoAttribClassDetail, "Cd");
    ASSERT_TRUE(cd != NULL);
    std::vector<float> held;
    cd->getArray<float>(0, held);
    EXPECT_EQ(values, held);
}

TEST(GeoMergeTest, Int64DetailColoursApartPastDoublePrecisionGoOntoEachInputsPrimitives)
{
    const std::int64_t big = std::int64_t(1) << 53;
    const std::vector<std::int64_t> reds = { big, big + 1 };
    const std::vector<GeoDetailConstPtr> inputs = { cubeWithDetailInt64Colour(reds[0]), cubeWithDetailInt64Colour(reds[1]) };
    const GeoDetail out = GeoMerge::merge(inputs, nullptr);

    EXPECT_EQ(std::vector<GeoAttribClassEnum> { eGeoAttribClassPrimitive }, classesHolding(out, "Cd"));
    const GeoAttribute* cd = out.findAttribute(eGeoAttribClassPrimitive, "Cd");
    ASSERT_TRUE(cd != NULL);
    ASSERT_EQ(eGeoStorageInt64, cd->storage());
    GeoIndex base = 0;
    for (std::size_t k = 0; k < inputs.size(); ++k) {
        for (GeoIndex i = 0; i < inputs[k]->primitiveCount(); ++i) {
            EXPECT_EQ(reds[k], cd->get<std::int64_t>(std::size_t(out.primitiveMap().offsetFromIndex(base + i)), 0)) << "input " << k << " primitive " << i;
        }
        base += inputs[k]->primitiveCount();
    }
}
