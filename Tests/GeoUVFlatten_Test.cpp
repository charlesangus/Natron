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

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <span>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include <QString>
#include <QTemporaryDir>

#include "BaseTest.h"

#include "Engine/AbortableRenderInfo.h"
#include "Engine/AppInstance.h"
#include "Engine/AppManager.h"
#include "Engine/EffectInstance.h"
#include "Engine/GeoDetail.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Geometry/GeoInterpolate.h"
#include "Engine/Nodes/Geometry/GeoPrimitive.h"
#include "Engine/Nodes/Geometry/GeoUVFlatten.h"
#include "Engine/ParallelRenderArgs.h"
#include "Engine/Project.h"
#include "Engine/TimeLine.h"
#include "Engine/ViewIdx.h"

NATRON_NAMESPACE_USING

namespace {
const char* const kEveryCubeEdge = "p0-1-3-2-0 p4-5-7-6-4 p0-4 p1-5 p2-6 p3-7";

// The unit cube: point x + 2y + 4z at (x, y, z), six outward quads.
void
buildCube(GeoDetailBuilder& b)
{
    const GeoOffset first = b.appendPoints(8);
    for (int i = 0; i < 8; ++i) {
        b.setPointPosition(first + i, i & 1, (i >> 1) & 1, (i >> 2) & 1);
    }
    const std::vector<std::int32_t> counts(6, 4);
    const std::vector<GeoOffset> corners = { 0, 2, 3, 1, 4, 5, 7, 6, 0, 4, 6, 2, 1, 3, 7, 5, 0, 1, 5, 4, 2, 6, 7, 3 };
    b.appendPrimitives(eGeoPrimitivePolygon, counts, corners);
}

GeoDetail
cube()
{
    GeoDetailBuilder b;
    buildCube(b);

    return b.finish();
}

GeoDetail
flatten(const GeoDetail& input,
        const GeoUVFlattenParams& params,
        GeoUVFlattenReport* report = nullptr)
{
    GeoDetailBuilder b { GeoDetail(input) };
    std::string error;
    EXPECT_TRUE(flattenGeoUVs(b, params, report, &error)) << error;

    return b.finish();
}

GeoUV
uvOf(const GeoDetail& d,
     GeoOffset vertex)
{
    const GeoAttribute* uv = d.findAttribute(eGeoAttribClassVertex, "uv");
    EXPECT_NE(uv, nullptr);
    if (!uv) {
        return { 0., 0. };
    }
    std::vector<double> value((std::size_t)uv->desc().tupleSize);
    geoReadNumeric(*uv, (std::size_t)vertex, std::span<double>(value));

    return { value[0], value[1] };
}

std::vector<GeoUV>
ringOf(const GeoDetail& d,
       GeoOffset primitive)
{
    std::vector<GeoUV> ring;
    const GeoVertexRange range = d.primitiveVertices(primitive);
    for (GeoOffset k = 0; k < range.count; ++k) {
        ring.push_back(uvOf(d, range.start + k));
    }

    return ring;
}

double
signedArea(const std::vector<GeoUV>& ring)
{
    double area = 0.;
    for (std::size_t k = 0; k < ring.size(); ++k) {
        area += 0.5 * (ring[k][0] * ring[(k + 1) % ring.size()][1] - ring[k][1] * ring[(k + 1) % ring.size()][0]);
    }

    return area;
}

// Separating axes of two convex rings: true when their insides meet.
bool
overlap(const std::vector<GeoUV>& a,
        const std::vector<GeoUV>& b)
{
    for (const std::vector<GeoUV>* ring : { &a, &b }) {
        for (std::size_t k = 0; k < ring->size(); ++k) {
            const GeoUV& p = (*ring)[k];
            const GeoUV& q = (*ring)[(k + 1) % ring->size()];
            const double nx = q[1] - p[1], ny = p[0] - q[0];
            double minA = 1e30, maxA = -1e30, minB = 1e30, maxB = -1e30;
            for (const GeoUV& v : a) {
                minA = std::min(minA, nx * v[0] + ny * v[1]);
                maxA = std::max(maxA, nx * v[0] + ny * v[1]);
            }
            for (const GeoUV& v : b) {
                minB = std::min(minB, nx * v[0] + ny * v[1]);
                maxB = std::max(maxB, nx * v[0] + ny * v[1]);
            }
            if ((maxA <= minB + 1e-9) || (maxB <= minA + 1e-9)) {
                return false;
            }
        }
    }

    return true;
}

void
expectPackedInside(const GeoDetail& d,
                   const GeoUV& lo,
                   const GeoUV& hi)
{
    std::vector<std::vector<GeoUV>> rings;
    for (GeoOffset primitive = 0; primitive < 6; ++primitive) {
        rings.push_back(ringOf(d, primitive));
        EXPECT_GT(std::fabs(signedArea(rings.back())), 1e-3);
        for (const GeoUV& uv : rings.back()) {
            EXPECT_GE(uv[0], lo[0] - 1e-6);
            EXPECT_GE(uv[1], lo[1] - 1e-6);
            EXPECT_LE(uv[0], hi[0] + 1e-6);
            EXPECT_LE(uv[1], hi[1] + 1e-6);
        }
    }
    for (std::size_t i = 0; i < rings.size(); ++i) {
        for (std::size_t j = i + 1; j < rings.size(); ++j) {
            EXPECT_FALSE(overlap(rings[i], rings[j])) << i << " and " << j;
        }
    }
}

TEST(GeoUVFlatten, CubeWithSeamsPacksSeparateIslandsInsideTheArea)
{
    GeoUVFlattenParams params;
    params.seams = kEveryCubeEdge;
    GeoUVFlattenReport report;
    const GeoDetail d = flatten(cube(), params, &report);
    EXPECT_EQ(report.nonpacked, 0);
    EXPECT_EQ(report.degenerateFaces, 0);
    expectPackedInside(d, { 0., 0. }, { 1., 1. });
    for (GeoOffset primitive = 0; primitive < 6; ++primitive) {
        const std::vector<GeoUV> ring = ringOf(d, primitive);
        EXPECT_GT(signedArea(ring), 0.);
    }
}

TEST(GeoUVFlatten, AngleBasedPacksInsideAMovedArea)
{
    GeoUVFlattenParams params;
    params.seams = kEveryCubeEdge;
    params.method = eGeoUVFlattenMethodABF;
    params.center = { 2., 3. };
    params.size = { 0.5, 0.25 };
    GeoUVFlattenReport report;
    const GeoDetail d = flatten(cube(), params, &report);
    EXPECT_EQ(report.fellBack, 0);
    expectPackedInside(d, { 1.75, 2.875 }, { 2.25, 3.125 });
}

TEST(GeoUVFlatten, UnseamedCubeIsCutNowhereElse)
{
    GeoUVFlattenParams params;
    params.seams = "p0-1-3-2-0 p0-4 p1-5 p2-6 p3-7";
    const GeoDetail d = flatten(cube(), params);
    const GeoVertexRange top = d.primitiveVertices(1);
    const GeoVertexRange side = d.primitiveVertices(4);
    EXPECT_EQ(uvOf(d, side.start + 3)[0], uvOf(d, top.start + 0)[0]);
    EXPECT_EQ(uvOf(d, side.start + 3)[1], uvOf(d, top.start + 0)[1]);
}

TEST(GeoUVFlatten, PreserveLayoutKeepsExistingIslands)
{
    GeoDetailBuilder b;
    buildCube(b);
    GeoAttribute& uv = b.addAttribute(eGeoAttribClassVertex, GeoAttributeDesc { "uv", eGeoStorageFloat32, 3, eGeoTypeInfoNone, false });
    const std::array<std::array<double, 3>, 4> square = { { { 0., 0., 0. }, { 0.25, 0., 0. }, { 0.25, 0.25, 0. }, { 0., 0.25, 0. } } };
    for (GeoOffset primitive = 0; primitive < 2; ++primitive) {
        const GeoVertexRange range = b.detail().primitiveVertices(primitive);
        for (GeoOffset k = 0; k < 4; ++k) {
            std::array<double, 3> value = square[(std::size_t)k];
            value[0] += 0.5 * (double)primitive;
            geoWriteNumeric(uv, (std::size_t)(range.start + k), std::span<const double>(value));
        }
    }
    const GeoDetail input = b.finish();
    GeoUVFlattenParams params;
    params.seams = kEveryCubeEdge;
    params.preserveLayout = true;
    const GeoDetail d = flatten(input, params);
    for (GeoOffset primitive = 0; primitive < 2; ++primitive) {
        const std::vector<GeoUV> before = ringOf(input, primitive);
        const std::vector<GeoUV> after = ringOf(d, primitive);
        for (std::size_t k = 0; k < 4; ++k) {
            EXPECT_EQ(after[k][0], before[k][0]);
            EXPECT_EQ(after[k][1], before[k][1]);
        }
    }
    expectPackedInside(d, { 0., 0. }, { 1., 1. });

    params.preserveLayout = false;
    const GeoDetail moved = flatten(input, params);
    bool same = true;
    for (GeoOffset primitive = 0; primitive < 2; ++primitive) {
        const std::vector<GeoUV> before = ringOf(input, primitive);
        const std::vector<GeoUV> after = ringOf(moved, primitive);
        for (std::size_t k = 0; k < 4; ++k) {
            same = same && (after[k][0] == before[k][0]) && (after[k][1] == before[k][1]);
        }
    }
    EXPECT_FALSE(same);
}

TEST(GeoUVFlatten, PinsOnKeptIslandsAreCounted)
{
    GeoDetailBuilder b;
    buildCube(b);
    GeoAttribute& uv = b.addAttribute(eGeoAttribClassVertex, GeoAttributeDesc { "uv", eGeoStorageFloat32, 3, eGeoTypeInfoNone, false });
    const std::array<std::array<double, 3>, 4> square = { { { 0., 0., 0. }, { 0.25, 0., 0. }, { 0.25, 0.25, 0. }, { 0., 0.25, 0. } } };
    const GeoVertexRange range = b.detail().primitiveVertices(0);
    for (GeoOffset k = 0; k < 4; ++k) {
        geoWriteNumeric(uv, (std::size_t)(range.start + k), std::span<const double>(square[(std::size_t)k]));
    }
    const GeoDetail input = b.finish();
    GeoUVFlattenParams params;
    params.seams = kEveryCubeEdge;
    params.preserveLayout = true;
    GeoUVFlattenPinSpec kept;
    kept.primitive = 0;
    kept.uv = { 0.7, 0.7 };
    kept.referenceUV = kept.uv;
    GeoUVFlattenPinSpec solved = kept;
    solved.primitive = 3;
    params.pins = { kept, solved };
    GeoUVFlattenReport report;
    const GeoDetail d = flatten(input, params, &report);
    EXPECT_EQ(report.ignoredPins, 1);
    const std::vector<GeoUV> after = ringOf(d, 0);
    for (std::size_t k = 0; k < 4; ++k) {
        EXPECT_EQ(after[k][0], square[k][0]);
        EXPECT_EQ(after[k][1], square[k][1]);
    }
}

TEST(GeoUVFlatten, PreserveSeamsCutsAlongExistingUVBreaks)
{
    GeoUVFlattenParams first;
    first.seams = kEveryCubeEdge;
    const GeoDetail cut = flatten(cube(), first);
    GeoUVFlattenParams again;
    again.seams = "p0-1-3-2-0 p0-4 p1-5 p2-6 p3-7";
    const GeoDetail joined = flatten(cut, again);
    const GeoVertexRange top = joined.primitiveVertices(1);
    const GeoVertexRange side = joined.primitiveVertices(4);
    EXPECT_EQ(uvOf(joined, side.start + 3)[0], uvOf(joined, top.start + 0)[0]);
    EXPECT_EQ(uvOf(joined, side.start + 3)[1], uvOf(joined, top.start + 0)[1]);
    again.preserveSeams = true;
    expectPackedInside(flatten(cut, again), { 0., 0. }, { 1., 1. });
}

TEST(GeoUVFlatten, OutputGroupsArePresent)
{
    GeoUVFlattenParams params;
    params.seams = kEveryCubeEdge;
    params.outputSeams = true;
    params.outputConstrainedIslands = true;
    GeoUVFlattenPinSpec pin;
    pin.primitive = 2;
    pin.vertex = 1;
    pin.uv = { 0.3, 0.4 };
    pin.referenceUV = { 0.3, 0.6 };
    params.pins.push_back(pin);
    const GeoDetail d = flatten(cube(), params);
    const GeoEdgeGroup* seams = d.findEdgeGroup("seams");
    ASSERT_NE(seams, nullptr);
    EXPECT_EQ(seams->size(), 12u);
    EXPECT_TRUE(seams->contains(0, 4));
    const GeoElementGroup* constrained = d.findGroup(eGeoAttribClassPrimitive, "constrainedprims");
    ASSERT_NE(constrained, nullptr);
    for (GeoOffset primitive = 0; primitive < 6; ++primitive) {
        EXPECT_EQ(constrained->contains(primitive), primitive == 2);
    }
    const GeoVertexRange range = d.primitiveVertices(2);
    EXPECT_NEAR(uvOf(d, range.start + 1)[0], 0.3, 1e-6);
    EXPECT_NEAR(uvOf(d, range.start + 1)[1], 0.4, 1e-6);
    EXPECT_NEAR(uvOf(d, range.start + 2)[0], 0.3, 1e-6);
    EXPECT_NEAR(uvOf(d, range.start + 2)[1], 0.6, 1e-6);

    params.outputSeams = false;
    params.outputConstrainedIslands = false;
    const GeoDetail without = flatten(cube(), params);
    EXPECT_EQ(without.findEdgeGroup("seams"), nullptr);
    EXPECT_EQ(without.findGroup(eGeoAttribClassPrimitive, "constrainedprims"), nullptr);
}

TEST(GeoUVFlatten, AlignmentFromAVertexGroupSharesV)
{
    GeoUVFlattenParams params;
    params.seams = "p0-1-3-2-0 p0-4 p1-5 p2-6 p3-7";
    GeoUVFlattenAlignmentSpec alignment;
    alignment.group = "16 17";
    alignment.axis = eGeoUVFlattenAxisU;
    params.alignments.push_back(alignment);
    const GeoDetail d = flatten(cube(), params);
    EXPECT_EQ(uvOf(d, 16)[1], uvOf(d, 17)[1]);
    EXPECT_GT(std::fabs(uvOf(d, 16)[0] - uvOf(d, 17)[0]), 1e-3);
}

TEST(GeoUVFlatten, ManualLayoutOffKeepsTheAlignment)
{
    GeoUVFlattenParams params;
    params.enableManualLayout = false;
    params.layoutSeams = kEveryCubeEdge;
    params.seams = "p0-1-3-2-0 p0-4 p1-5 p2-6 p3-7";
    GeoUVFlattenAlignmentSpec alignment;
    alignment.group = "16 17";
    alignment.axis = eGeoUVFlattenAxisU;
    params.alignments.push_back(alignment);
    const GeoDetail d = flatten(cube(), params);
    EXPECT_NEAR(uvOf(d, 16)[1], uvOf(d, 17)[1], 1e-9);
    EXPECT_GT(std::fabs(uvOf(d, 16)[0] - uvOf(d, 17)[0]), 1e-3);
}

TEST(GeoUVFlatten, MalformedAlignmentsAreIgnoredAndCounted)
{
    GeoUVFlattenParams params;
    params.seams = kEveryCubeEdge;
    GeoUVFlattenAlignmentSpec alignment;
    alignment.group = "16 17";
    alignment.malformed = true;
    params.alignments.push_back(alignment);
    GeoUVFlattenReport report;
    flatten(cube(), params, &report);
    EXPECT_EQ(report.ignoredAlignments, 1);
}

TEST(GeoUVFlatten, ManualLayoutOffFitsTheFinalIslandsOntoTheLayout)
{
    GeoUVFlattenParams params;
    params.enableManualLayout = false;
    params.layoutSeams = kEveryCubeEdge;
    params.seams = "p0-2-3-1 p4-5-7-6-4 p0-4 p1-5 p2-6 p3-7";
    const GeoDetail d = flatten(cube(), params);
    const GeoVertexRange bottom = d.primitiveVertices(0);
    const GeoVertexRange front = d.primitiveVertices(4);
    for (int k : { 0, 3 }) {
        const GeoOffset point = d.vertexPoint(bottom.start + k);
        for (GeoOffset j = 0; j < 4; ++j) {
            if (d.vertexPoint(front.start + j) == point) {
                EXPECT_NEAR(uvOf(d, front.start + j)[0], uvOf(d, bottom.start + k)[0], 1e-6);
                EXPECT_NEAR(uvOf(d, front.start + j)[1], uvOf(d, bottom.start + k)[1], 1e-6);
            }
        }
    }
    for (GeoOffset primitive = 0; primitive < 6; ++primitive) {
        for (const GeoUV& uv : ringOf(d, primitive)) {
            EXPECT_GT(uv[0], -0.5);
            EXPECT_LT(uv[0], 1.5);
        }
    }
}

TEST(GeoUVFlatten, OtherAttributesAndGroupsSurvive)
{
    GeoDetailBuilder b;
    buildCube(b);
    GeoAttribute& colour = b.addAttribute(eGeoAttribClassPoint, GeoAttributeDesc { "Cd", eGeoStorageFloat32, 3, eGeoTypeInfoColour, false });
    for (GeoOffset point = 0; point < 8; ++point) {
        const std::array<double, 3> value = { 0.1 * (double)point, 0.5, 1. };
        geoWriteNumeric(colour, (std::size_t)point, std::span<const double>(value));
    }
    b.addGroup(eGeoAttribClassPrimitive, "top").add(1);
    b.addEdgeGroup("keep").add(0, 1);
    GeoAttribute& w = b.addAttribute(eGeoAttribClassPoint, GeoAttributeDesc { "uv", eGeoStorageFloat32, 3, eGeoTypeInfoNone, false });
    for (GeoOffset point = 0; point < 8; ++point) {
        const std::array<double, 3> value = { 0., 0., 7. };
        geoWriteNumeric(w, (std::size_t)point, std::span<const double>(value));
    }
    GeoUVFlattenParams params;
    params.seams = kEveryCubeEdge;
    params.group = "0-4";
    const GeoDetail d = flatten(b.finish(), params);
    const GeoAttribute* cd = d.findAttribute(eGeoAttribClassPoint, "Cd");
    ASSERT_NE(cd, nullptr);
    std::vector<double> value(3);
    geoReadNumeric(*cd, 5, std::span<double>(value));
    EXPECT_NEAR(value[0], 0.5, 1e-6);
    const GeoElementGroup* top = d.findGroup(eGeoAttribClassPrimitive, "top");
    ASSERT_NE(top, nullptr);
    EXPECT_TRUE(top->contains(1));
    const GeoEdgeGroup* keep = d.findEdgeGroup("keep");
    ASSERT_NE(keep, nullptr);
    EXPECT_TRUE(keep->contains(0, 1));
    EXPECT_EQ(d.findAttribute(eGeoAttribClassPoint, "uv"), nullptr);
    const GeoAttribute* uv = d.findAttribute(eGeoAttribClassVertex, "uv");
    ASSERT_NE(uv, nullptr);
    geoReadNumeric(*uv, (std::size_t)d.primitiveVertices(5).start, std::span<double>(value));
    EXPECT_EQ(value[0], 0.);
    EXPECT_EQ(value[1], 0.);
    EXPECT_EQ(value[2], 7.);
    geoReadNumeric(*uv, (std::size_t)d.primitiveVertices(0).start, std::span<double>(value));
    EXPECT_EQ(value[2], 7.);
    EXPECT_GT(std::fabs(signedArea(ringOf(d, 0))), 1e-3);
}

TEST(GeoUVFlatten, MalformedSeamsFail)
{
    GeoUVFlattenParams params;
    params.seams = "p0-";
    GeoDetailBuilder b { cube() };
    std::string error;
    EXPECT_FALSE(flattenGeoUVs(b, params, nullptr, &error));
    EXPECT_FALSE(error.empty());
}

TEST(GeoUVFlatten, ParsesUVCells)
{
    GeoUV uv;
    ASSERT_TRUE(geoUVFlattenParseUV("0.25 0.5", &uv));
    EXPECT_EQ(uv[0], 0.25);
    EXPECT_EQ(uv[1], 0.5);
    ASSERT_TRUE(geoUVFlattenParseUV(" 1, -2 ", &uv));
    EXPECT_EQ(uv[1], -2.);
    EXPECT_FALSE(geoUVFlattenParseUV("1", &uv));
    EXPECT_FALSE(geoUVFlattenParseUV("1 2 3", &uv));
}
} // anonymous namespace

class GeoUVFlattenNodeTest
    : public BaseTest {
protected:
    virtual void SetUp() OVERRIDE
    {
        BaseTest::SetUp();
        getApp()->getProject()->reset(false, true);
        _card = createNode(QString::fromUtf8(PLUGINID_NATRON_GEOPRIMITIVE));
        ASSERT_TRUE(_card != NULL);
        _flatten = createNode(QString::fromUtf8(PLUGINID_NATRON_GEOUVFLATTEN));
        ASSERT_TRUE(_flatten != NULL);
        connectNodes(_card, _flatten, 0, true);
    }

    virtual void TearDown() OVERRIDE
    {
        _flatten.reset();
        _card.reset();
        getApp()->getProject()->reset(false, true);
        BaseTest::TearDown();
    }

    static GeoUVFlatten* effectOf(const NodePtr& node)
    {
        return node ? dynamic_cast<GeoUVFlatten*>(node->getEffectInstance().get()) : nullptr;
    }

    // Stores @p text in the Pins table as the viewer does; whether it changed the table.
    static bool store(GeoUVFlatten* effect,
                      const std::string& text)
    {
        KnobRowTablePtr knob = effect->getPinsKnob();
        if (!knob || (knob->getValue() == text)) {
            return false;
        }
        knob->setValue(text);

        return true;
    }

    static int addPin(GeoUVFlatten* effect,
                      GeoIndex primitive,
                      int vertex,
                      const GeoUV& uv)
    {
        int row = -2;
        store(effect, effect->pinsTextWithPin(effect->getPinsKnob()->getValue(), primitive, vertex, uv, &row));

        return row;
    }

    static bool movePin(GeoUVFlatten* effect,
                        int row,
                        const GeoUV& uv)
    {
        return store(effect, effect->pinsTextWithMove(effect->getPinsKnob()->getValue(), row, uv));
    }

    static bool removePin(GeoUVFlatten* effect,
                          int row)
    {
        return store(effect, effect->pinsTextWithout(effect->getPinsKnob()->getValue(), row));
    }

    GeoDetailConstPtr pull(const NodePtr& node)
    {
        AbortableRenderInfoPtr abortInfo = AbortableRenderInfo::create(true, 0);
        ParallelRenderArgsSetter frameRenderArgs(1.,
                                                 ViewIdx(0),
                                                 true /*isRenderUserInteraction*/,
                                                 false /*isSequential*/,
                                                 abortInfo,
                                                 node,
                                                 0 /*textureIndex*/,
                                                 getApp()->getTimeLine().get(),
                                                 NodePtr(),
                                                 false /*isAnalysis*/,
                                                 false /*draftMode*/,
                                                 RenderStatsPtr());
        GeoDetailConstPtr detail;
        std::string error;
        EXPECT_EQ(EffectInstance::eRenderRoIRetCodeOk,
                  node->getEffectInstance()->evaluateGeometry(EffectInstance::EvaluateGeometryArgs(1., ViewIdx(0)), &detail, &error))
            << error;
        EXPECT_TRUE(detail != NULL);

        return detail;
    }

    static GeoUV cornerUV(const GeoDetail& d,
                          GeoIndex primitive,
                          int vertex)
    {
        const GeoVertexRange range = d.primitiveVertices(d.primitiveMap().offsetFromIndex(primitive));

        return uvOf(d, range.start + vertex);
    }

    std::string persistentMessage(const NodePtr& node)
    {
        if (!node->hasPersistentMessage()) {
            return std::string();
        }
        QString message;
        int type = 0;
        node->getPersistentMessage(&message, &type, false);

        return message.toStdString();
    }

    NodePtr _card;
    NodePtr _flatten;
};

TEST_F(GeoUVFlattenNodeTest, PinsKnobsAreNamed)
{
    KnobIPtr clear = _flatten->getKnobByName(kGeoUVFlattenParamClearPins);
    ASSERT_TRUE(clear != NULL);
    EXPECT_EQ("Clear Pins", clear->getLabel());
    KnobIPtr enable = _flatten->getKnobByName(kGeoUVFlattenParamEnablePins);
    ASSERT_TRUE(enable != NULL);
    EXPECT_EQ("Enable Pins", enable->getLabel());
}

TEST_F(GeoUVFlattenNodeTest, PinEditsAddMoveRemoveAndClear)
{
    GeoUVFlatten* effect = effectOf(_flatten);
    ASSERT_TRUE(effect != NULL);
    ASSERT_TRUE(effect->getPinsKnob() != NULL);
    EXPECT_EQ(-1, effect->findPin(0, 0));
    EXPECT_EQ(0, addPin(effect, 0, 0, { 0.25, 0.5 }));
    EXPECT_EQ(1, addPin(effect, 0, 2, { 0.75, 0.125 }));
    EXPECT_EQ(0, addPin(effect, 0, 0, { 0.3, 0.6 }));
    const std::string twoPins = effect->getPinsKnob()->getValue();
    int row = 7;
    EXPECT_EQ(twoPins, effect->pinsTextWithPin(twoPins, -1, 0, { 0., 0. }, &row));
    EXPECT_EQ(-1, row);
    EXPECT_EQ(twoPins, effect->pinsTextWithPin(twoPins, 0, -1, { 0., 0. }, &row));
    EXPECT_EQ(-1, row);
    std::vector<GeoUVFlattenPinSpec> pins = effect->getPins();
    ASSERT_EQ(2u, pins.size());
    EXPECT_EQ(0, pins[0].primitive);
    EXPECT_EQ(0, pins[0].vertex);
    EXPECT_EQ(0.3, pins[0].uv[0]);
    EXPECT_EQ(0.6, pins[0].uv[1]);
    EXPECT_EQ(2, pins[1].vertex);
    EXPECT_EQ(0.125, pins[1].uv[1]);
    EXPECT_EQ(1, effect->findPin(0, 2));
    EXPECT_EQ(-1, effect->findPin(0, 1));

    const GeoDetailConstPtr out = pull(_flatten);
    ASSERT_TRUE(out != NULL);
    const GeoVertexRange range = out->primitiveVertices(out->primitiveMap().offsetFromIndex(0));
    const GeoIndex third = out->vertexMap().indexFromOffset(range.start + 2);
    EXPECT_EQ(1, effect->findPinAtVertex(*out, third));
    EXPECT_EQ(-1, effect->findPinAtVertex(*out, out->vertexMap().indexFromOffset(range.start + 1)));
    EXPECT_EQ(-1, effect->findPinAtVertex(*out, out->vertexMap().size()));

    KnobRowTablePtr knob = effect->getPinsKnob();
    ASSERT_TRUE(knob != NULL);
    std::list<std::vector<std::string>> rows;
    knob->getTable(&rows);
    ASSERT_EQ(2u, rows.size());
    rows.front()[3] = "0.4 0.6";
    knob->setTable(rows);
    EXPECT_TRUE(movePin(effect, 0, { 0.5, 0.7 }));
    pins = effect->getPins();
    EXPECT_EQ(0.5, pins[0].uv[0]);
    EXPECT_EQ(0.7, pins[0].uv[1]);
    EXPECT_NEAR(0.6, pins[0].referenceUV[0], 1e-12);
    EXPECT_NEAR(0.7, pins[0].referenceUV[1], 1e-12);
    EXPECT_FALSE(movePin(effect, 2, { 0., 0. }));
    EXPECT_FALSE(movePin(effect, -1, { 0., 0. }));

    EXPECT_TRUE(removePin(effect, 0));
    EXPECT_FALSE(removePin(effect, 1));
    EXPECT_FALSE(removePin(effect, -1));
    pins = effect->getPins();
    ASSERT_EQ(1u, pins.size());
    EXPECT_EQ(2, pins[0].vertex);
    EXPECT_EQ(0, effect->findPin(0, 2));

    KnobButtonPtr clear = std::dynamic_pointer_cast<KnobButton>(_flatten->getKnobByName(kGeoUVFlattenParamClearPins));
    ASSERT_TRUE(clear != NULL);
    clear->trigger();
    EXPECT_TRUE(effect->getPins().empty());
}

TEST_F(GeoUVFlattenNodeTest, PinsChangeTheCookedUVAndSurviveSaveAndLoad)
{
    GeoUVFlatten* effect = effectOf(_flatten);
    ASSERT_TRUE(effect != NULL);
    const GeoDetailConstPtr unpinned = pull(_flatten);
    ASSERT_TRUE(unpinned != NULL);
    const GeoUV first = { 0.2, 0.3 }, second = { 0.45, 0.6 };
    const GeoUV freeFirst = cornerUV(*unpinned, 0, 0);
    EXPECT_GT(std::fabs(freeFirst[0] - first[0]) + std::fabs(freeFirst[1] - first[1]), 1e-3);

    ASSERT_TRUE(effect->getPinsKnob() != NULL);
    ASSERT_EQ(0, addPin(effect, 0, 0, first));
    ASSERT_EQ(1, addPin(effect, 0, 2, second));
    const GeoDetailConstPtr pinned = pull(_flatten);
    ASSERT_TRUE(pinned != NULL);
    for (int k = 0; k < 2; ++k) {
        EXPECT_NEAR(first[k], cornerUV(*pinned, 0, 0)[k], 1e-6);
        EXPECT_NEAR(second[k], cornerUV(*pinned, 0, 2)[k], 1e-6);
    }
    EXPECT_TRUE(persistentMessage(_flatten).empty()) << persistentMessage(_flatten);

    const std::string name = _flatten->getScriptName_mt_safe();
    ProjectPtr project = getApp()->getProject();
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString dirPath = tmp.path() + QLatin1Char('/');
    const QString fileName = QString::fromUtf8("geo-uv-flatten-pins.ntp");
    ASSERT_TRUE(project->saveProject(dirPath, fileName, nullptr));
    project->reset(false, true);
    _flatten.reset();
    _card.reset();

    ASSERT_TRUE(project->loadProject(dirPath, fileName));
    NodePtr loaded = project->getNodeByName(name);
    ASSERT_TRUE(loaded != NULL);
    GeoUVFlatten* loadedEffect = effectOf(loaded);
    ASSERT_TRUE(loadedEffect != NULL);
    const std::vector<GeoUVFlattenPinSpec> pins = loadedEffect->getPins();
    ASSERT_EQ(2u, pins.size());
    EXPECT_EQ(first[0], pins[0].uv[0]);
    EXPECT_EQ(first[1], pins[0].uv[1]);
    EXPECT_EQ(second[0], pins[1].uv[0]);
    EXPECT_EQ(second[1], pins[1].uv[1]);
    const GeoDetailConstPtr reloaded = pull(loaded);
    ASSERT_TRUE(reloaded != NULL);
    for (int k = 0; k < 2; ++k) {
        EXPECT_NEAR(first[k], cornerUV(*reloaded, 0, 0)[k], 1e-6);
        EXPECT_NEAR(second[k], cornerUV(*reloaded, 0, 2)[k], 1e-6);
    }
}

TEST_F(GeoUVFlattenNodeTest, AStalePinIsDroppedWithAWarning)
{
    GeoUVFlatten* effect = effectOf(_flatten);
    ASSERT_TRUE(effect != NULL);
    const GeoDetailConstPtr unpinned = pull(_flatten);
    ASSERT_TRUE(unpinned != NULL);
    EXPECT_TRUE(persistentMessage(_flatten).empty()) << persistentMessage(_flatten);

    const GeoIndex missing = unpinned->primitiveMap().size();
    ASSERT_TRUE(effect->getPinsKnob() != NULL);
    ASSERT_EQ(0, addPin(effect, missing, 0, { 0.9, 0.9 }));
    ASSERT_EQ(1, addPin(effect, 0, 99, { 0.1, 0.1 }));
    const GeoDetailConstPtr out = pull(_flatten);
    ASSERT_TRUE(out != NULL);
    const std::string message = persistentMessage(_flatten);
    EXPECT_NE(std::string::npos, message.find("2 pin(s)")) << message;
    const GeoUV free = cornerUV(*unpinned, 0, 0);
    for (int k = 0; k < 2; ++k) {
        EXPECT_NEAR(free[k], cornerUV(*out, 0, 0)[k], 1e-6);
    }

    effect->clearPins();
    EXPECT_TRUE(persistentMessage(_flatten).empty()) << persistentMessage(_flatten);
    pull(_flatten);
    EXPECT_TRUE(persistentMessage(_flatten).empty()) << persistentMessage(_flatten);
}

TEST_F(GeoUVFlattenNodeTest, EnablePinsIsReadForTheViewer)
{
    GeoUVFlatten* effect = effectOf(_flatten);
    ASSERT_TRUE(effect != NULL);
    EXPECT_TRUE(effect->arePinsEnabled());
    KnobBoolPtr enable = std::dynamic_pointer_cast<KnobBool>(_flatten->getKnobByName(kGeoUVFlattenParamEnablePins));
    ASSERT_TRUE(enable != NULL);
    enable->setValue(false);
    EXPECT_FALSE(effect->arePinsEnabled());
    enable->setValue(true);
    EXPECT_TRUE(effect->arePinsEnabled());
}

TEST_F(GeoUVFlattenNodeTest, AResultServedAgainIsAmongTheCookedOutputs)
{
    GeoUVFlatten* effect = effectOf(_flatten);
    ASSERT_TRUE(effect != NULL);
    ASSERT_TRUE(effect->getPinsKnob() != NULL);
    ASSERT_EQ(0, addPin(effect, 0, 0, { 0.2, 0.3 }));
    ASSERT_EQ(1, addPin(effect, 0, 2, { 0.45, 0.6 }));
    const std::string pinned = effect->getPinsKnob()->getValue();
    const GeoDetailConstPtr first = pull(_flatten);
    ASSERT_TRUE(first != NULL);
    std::vector<GeoDetailConstPtr> cooks = effect->getCookedOutputs();
    ASSERT_FALSE(cooks.empty());
    EXPECT_EQ(first, cooks.front());

    ASSERT_TRUE(movePin(effect, 1, { 0.7, 0.8 }));
    const GeoDetailConstPtr moved = pull(_flatten);
    ASSERT_TRUE(moved != NULL);
    EXPECT_TRUE(first != moved);
    cooks = effect->getCookedOutputs();
    ASSERT_FALSE(cooks.empty());
    EXPECT_EQ(moved, cooks.front());

    ASSERT_TRUE(store(effect, pinned));
    const GeoDetailConstPtr again = pull(_flatten);
    ASSERT_TRUE(again != NULL);
    cooks = effect->getCookedOutputs();
    EXPECT_TRUE(std::find(cooks.begin(), cooks.end(), again) != cooks.end());
    EXPECT_NEAR(0.2, cornerUV(*again, 0, 0)[0], 1e-6);
    EXPECT_NEAR(0.3, cornerUV(*again, 0, 0)[1], 1e-6);
}
