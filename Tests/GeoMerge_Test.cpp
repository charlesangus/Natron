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

// Piece k of a merge whose inputs disagree on attribute types and tuple sizes, leave attributes
// out, carry strings, arrays, groups and edge groups, mix primitive types and have holes.
GeoDetailConstPtr
makeMixedPiece(int k)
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

    return std::make_shared<const GeoDetail>(builder.finish());
}

std::vector<GeoDetailConstPtr>
mixedPieces(int count)
{
    std::vector<GeoDetailConstPtr> pieces;
    for (int k = 0; k < count; ++k) {
        pieces.push_back(makeMixedPiece(k));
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
    const std::vector<GeoDetailConstPtr> inputs = mixedPieces(150);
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
