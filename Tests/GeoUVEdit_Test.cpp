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
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include "Engine/GeoDetail.h"
#include "Engine/Nodes/Geometry/GeoPrimitive.h"
#include "Engine/Nodes/Geometry/GeoUVEdit.h"

NATRON_NAMESPACE_USING

static_assert(GeoUVEdit::kNodeSpec.outputKind == eDataKindGeometry, "GeoUVEdit produces geometry");

namespace {
// A 2x2 card: 9 points, 4 quads, 16 vertices, with vertex uv; point 4 is shared by all 4 quads.
GeoDetail
card(int rows = 2,
     int columns = 2)
{
    GeoShapeParams p;
    p.shape = eGeoShapeCard;
    p.cardRows = rows;
    p.cardColumns = columns;
    GeoDetailBuilder builder;
    buildGeoShape(p, builder);

    return builder.finish();
}

// The card with its vertex uv replaced by a point uv of two components, u = x and v = y.
GeoDetail
cardWithPointUV()
{
    GeoDetailBuilder builder(card());
    EXPECT_TRUE(builder.removeAttribute(eGeoAttribClassVertex, "uv"));
    GeoAttributeDesc desc;
    desc.name = "uv";
    desc.storage = eGeoStorageFloat32;
    desc.tupleSize = 2;
    GeoAttribute& uv = builder.addAttribute(eGeoAttribClassPoint, desc);
    const GeoDetail& d = builder.detail();
    d.pointMap().forEachLive([&](GeoIndex, GeoOffset point) {
        const std::array<double, 3> p = d.pointPosition(point);
        uv.set<float>(std::size_t(point), float(p[0]), 0);
        uv.set<float>(std::size_t(point), float(p[1]), 1);
    });

    return builder.finish();
}

std::array<float, 2>
uvAt(const GeoDetail& d,
     GeoAttribClassEnum cls,
     GeoIndex element)
{
    const GeoAttribute* uv = d.findAttribute(cls, "uv");
    if (uv == nullptr) {
        ADD_FAILURE() << "no uv";

        return { 0.f, 0.f };
    }
    const std::size_t o = std::size_t(d.indexMap(cls).offsetFromIndex(element));

    return { uv->get<float>(o, 0), uv->get<float>(o, 1) };
}

GeoDetail
applied(const GeoDetail& input,
        const GeoUVEditData& data,
        bool* ok,
        std::string* warning)
{
    GeoDetailBuilder builder(input);
    *ok = GeoUVEdit::apply(builder, "uv", data, warning);

    return builder.finish();
}
} // namespace

TEST(GeoUVEditTest, VertexDeltaMovesOnlyThatCorner)
{
    const GeoDetail input = card();
    ASSERT_EQ(16, input.vertexCount());
    const GeoUVEditTarget target = GeoUVEdit::resolveTarget(input, "uv");
    ASSERT_TRUE(target.found);
    EXPECT_EQ(eGeoAttribClassVertex, target.attributeClass);

    GeoUVEditData data;
    const std::vector<GeoIndex> elements = { 5 };
    const std::vector<std::array<double, 2>> deltas = { { 0.25, -0.5 } };
    ASSERT_TRUE(GeoUVEdit::addOffsets(&data, input, eGeoAttribClassVertex, elements, deltas));

    bool ok = false;
    std::string warning;
    const GeoDetail out = applied(input, data, &ok, &warning);
    EXPECT_TRUE(ok);
    EXPECT_TRUE(warning.empty()) << warning;
    for (GeoIndex v = 0; v < input.vertexCount(); ++v) {
        const std::array<float, 2> before = uvAt(input, eGeoAttribClassVertex, v);
        const std::array<float, 2> after = uvAt(out, eGeoAttribClassVertex, v);
        if (v == 5) {
            EXPECT_FLOAT_EQ(before[0] + 0.25f, after[0]);
            EXPECT_FLOAT_EQ(before[1] - 0.5f, after[1]);
        } else {
            EXPECT_EQ(before, after) << "vertex " << v;
        }
    }
    EXPECT_EQ(GeoUVEdit::topologyFingerprint(input), GeoUVEdit::topologyFingerprint(out));
}

TEST(GeoUVEditTest, DeltasAddAndSetReplaces)
{
    const GeoDetail input = card();
    GeoUVEditData data;
    const std::vector<GeoIndex> elements = { 2, 7 };
    const std::vector<std::array<double, 2>> deltas = { { 0.125, 0. }, { 0., 0.5 } };
    ASSERT_TRUE(GeoUVEdit::addOffsets(&data, input, eGeoAttribClassVertex, elements, deltas));
    ASSERT_TRUE(GeoUVEdit::addOffsets(&data, input, eGeoAttribClassVertex, elements, deltas));
    ASSERT_EQ(2u, data.offsets.size());
    EXPECT_DOUBLE_EQ(0.25, data.offsets[2][0]);
    EXPECT_DOUBLE_EQ(1., data.offsets[7][1]);

    const std::vector<GeoIndex> one = { 7 };
    const std::vector<std::array<double, 2>> zero = { { 0., 0. } };
    ASSERT_TRUE(GeoUVEdit::setOffsets(&data, input, eGeoAttribClassVertex, one, zero));
    EXPECT_EQ(1u, data.offsets.size());
    EXPECT_EQ(0u, data.offsets.count(7));

    const std::vector<GeoIndex> outOfRange = { 16 };
    const GeoUVEditData before = data;
    EXPECT_FALSE(GeoUVEdit::addOffsets(&data, input, eGeoAttribClassVertex, outOfRange, zero));
    EXPECT_FALSE(GeoUVEdit::addOffsets(&data, input, eGeoAttribClassVertex, elements, zero));
    EXPECT_EQ(before, data);
}

TEST(GeoUVEditTest, PointDeltaMovesEveryCornerOfThePoint)
{
    const GeoDetail input = cardWithPointUV();
    const GeoUVEditTarget target = GeoUVEdit::resolveTarget(input, "uv");
    ASSERT_TRUE(target.found);
    EXPECT_EQ(eGeoAttribClassPoint, target.attributeClass);

    const GeoIndex shared = 4;
    const GeoOffset sharedOffset = input.pointMap().offsetFromIndex(shared);
    int corners = 0;
    input.vertexMap().forEachLive([&](GeoIndex, GeoOffset vertex) {
        corners += (input.vertexPoint(vertex) == sharedOffset) ? 1 : 0;
    });
    ASSERT_EQ(4, corners);

    GeoUVEditData data;
    const std::vector<GeoIndex> elements = { shared };
    const std::vector<std::array<double, 2>> deltas = { { 0.1, 0.2 } };
    ASSERT_TRUE(GeoUVEdit::addOffsets(&data, input, eGeoAttribClassPoint, elements, deltas));
    EXPECT_EQ(eGeoAttribClassPoint, data.attributeClass);

    bool ok = false;
    std::string warning;
    const GeoDetail out = applied(input, data, &ok, &warning);
    EXPECT_TRUE(ok);
    EXPECT_TRUE(warning.empty()) << warning;
    const std::array<float, 2> before = uvAt(input, eGeoAttribClassPoint, shared);
    const GeoAttribute* uv = out.findAttribute(eGeoAttribClassPoint, "uv");
    ASSERT_NE(nullptr, uv);
    int moved = 0;
    out.vertexMap().forEachLive([&](GeoIndex, GeoOffset vertex) {
        const GeoOffset point = out.vertexPoint(vertex);
        const float u = uv->get<float>(std::size_t(point), 0);
        const float v = uv->get<float>(std::size_t(point), 1);
        if (point == out.pointMap().offsetFromIndex(shared)) {
            EXPECT_FLOAT_EQ(before[0] + 0.1f, u);
            EXPECT_FLOAT_EQ(before[1] + 0.2f, v);
            ++moved;
        } else {
            const std::array<float, 2> other = uvAt(input, eGeoAttribClassPoint, out.pointMap().indexFromOffset(point));
            EXPECT_FLOAT_EQ(other[0], u);
            EXPECT_FLOAT_EQ(other[1], v);
        }
    });
    EXPECT_EQ(4, moved);
}

TEST(GeoUVEditTest, TopologyChangeSkipsTheEditsAndWarns)
{
    const GeoDetail input = card();
    GeoUVEditData data;
    const std::vector<GeoIndex> elements = { 15 };
    const std::vector<std::array<double, 2>> deltas = { { 1., 1. } };
    ASSERT_TRUE(GeoUVEdit::addOffsets(&data, input, eGeoAttribClassVertex, elements, deltas));

    const GeoDetail bigger = card(3, 3);
    bool ok = true;
    std::string warning;
    GeoDetail out = applied(bigger, data, &ok, &warning);
    EXPECT_FALSE(ok);
    EXPECT_FALSE(warning.empty());
    for (GeoIndex v = 0; v < bigger.vertexCount(); ++v) {
        EXPECT_EQ(uvAt(bigger, eGeoAttribClassVertex, v), uvAt(out, eGeoAttribClassVertex, v));
    }

    // Same counts, one corner moved to another point: the numbers no longer name the same corners.
    GeoDetailBuilder rewired(input);
    rewired.setVertexPoint(input.vertexMap().offsetFromIndex(0), input.pointMap().offsetFromIndex(8));
    const GeoDetail sameCounts = rewired.finish();
    ASSERT_EQ(input.vertexCount(), sameCounts.vertexCount());
    EXPECT_NE(GeoUVEdit::topologyFingerprint(input), GeoUVEdit::topologyFingerprint(sameCounts));
    ok = true;
    warning.clear();
    out = applied(sameCounts, data, &ok, &warning);
    EXPECT_FALSE(ok);
    EXPECT_FALSE(warning.empty());
    EXPECT_EQ(uvAt(sameCounts, eGeoAttribClassVertex, 15), uvAt(out, eGeoAttribClassVertex, 15));

    // A new edit on the changed input starts over rather than adding to edits it cannot apply.
    const std::vector<GeoIndex> first = { 0 };
    ASSERT_TRUE(GeoUVEdit::addOffsets(&data, sameCounts, eGeoAttribClassVertex, first, deltas));
    EXPECT_EQ(1u, data.offsets.size());
    EXPECT_EQ(1u, data.offsets.count(0));
    EXPECT_TRUE(data.matches(sameCounts, eGeoAttribClassVertex));
}

TEST(GeoUVEditTest, ClassMismatchOrMissingAttributeWarns)
{
    const GeoDetail vertexUV = card();
    GeoUVEditData data;
    const std::vector<GeoIndex> elements = { 4 };
    const std::vector<std::array<double, 2>> deltas = { { 0.5, 0.5 } };
    ASSERT_TRUE(GeoUVEdit::addOffsets(&data, vertexUV, eGeoAttribClassVertex, elements, deltas));

    bool ok = true;
    std::string warning;
    applied(cardWithPointUV(), data, &ok, &warning);
    EXPECT_FALSE(ok);
    EXPECT_FALSE(warning.empty());

    GeoDetailBuilder builder(vertexUV);
    warning.clear();
    EXPECT_FALSE(GeoUVEdit::apply(builder, "st", data, &warning));
    EXPECT_FALSE(warning.empty());
    EXPECT_FALSE(GeoUVEdit::resolveTarget(vertexUV, "st").found);
    EXPECT_FALSE(GeoUVEdit::resolveTarget(vertexUV, "N").found);
}

TEST(GeoUVEditTest, EncodingRoundTripsExactly)
{
    GeoUVEditData data;
    data.attributeClass = eGeoAttribClassPoint;
    data.topology = 0x00ff00ff12345678ull;
    data.offsets[0] = { 0.1, -1e-300 };
    data.offsets[1000000000000LL] = { 1. / 3., -0. };
    data.offsets[42] = { 12345.6789, 0.30000000000000004 };

    GeoUVEditData decoded;
    std::string error;
    ASSERT_TRUE(GeoUVEditData::decode(data.encode(), &decoded, &error)) << error;
    EXPECT_EQ(data, decoded);
    EXPECT_EQ(data.encode(), decoded.encode());

    data.attributeClass = eGeoAttribClassVertex;
    data.topology = 1;
    ASSERT_TRUE(GeoUVEditData::decode(data.encode(), &decoded, &error)) << error;
    EXPECT_EQ(data, decoded);

    EXPECT_EQ(std::string(), GeoUVEditData().encode());
    EXPECT_TRUE(GeoUVEditData::decode("", &decoded, &error));
    EXPECT_TRUE(decoded.empty());
}

TEST(GeoUVEditTest, MalformedEncodingIsRefused)
{
    const std::vector<std::string> bad = {
        "2;v 0000000000000001;0 1 1",
        "1;x 0000000000000001;0 1 1",
        "1;v 1;0 1 1",
        "1;v 000000000000000g;0 1 1",
        "1;v 0000000000000001",
        "1;v 0000000000000001;0 1",
        "1;v 0000000000000001;-1 1 1",
        "1;v 0000000000000001;0 1 nope",
        "1;v 0000000000000001;3 1 1;3 2 2",
    };
    for (const std::string& text : bad) {
        GeoUVEditData data;
        data.offsets[1] = { 1., 1. };
        std::string error;
        EXPECT_FALSE(GeoUVEditData::decode(text, &data, &error)) << text;
        EXPECT_FALSE(error.empty()) << text;
        EXPECT_TRUE(data.empty()) << text;
    }
}
