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
#include <cstdio>
#include <memory>
#include <span>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include <QCoreApplication>
#include <QElapsedTimer>
#include <QString>
#include <QThread>
#include <QThreadPool>

#include "BaseTest.h"
#include "CacheMemoryPressureGuard.h"
#include "Native/NativePluginIdentity.h"

#include "Engine/AbortableRenderInfo.h"
#include "Engine/AppInstance.h"
#include "Engine/AppManager.h"
#include "Engine/EffectInstance.h"
#include "Engine/Geo/GeoBVH.h"
#include "Engine/Geo/GeoKernelBinding.h"
#include "Engine/GeoDetail.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Geometry/GeoPrimitive.h"
#include "Engine/Nodes/Geometry/GeoWrangle.h"
#include "Engine/ParallelRenderArgs.h"
#include "Engine/TimeLine.h"
#include "Engine/ViewIdx.h"

NATRON_NAMESPACE_USING

namespace {

std::vector<float>
positions(const GeoDetail& detail)
{
    const GeoAttribute& p = detail.position();
    std::vector<float> out(p.size() * 3);
    p.copyDense<float>(0, p.size(), std::span<float>(out));

    return out;
}

std::vector<float>
primitiveFloats(const GeoDetail& detail,
                const char* name)
{
    const GeoAttribute* a = detail.findAttribute(eGeoAttribClassPrimitive, name);
    if (!a) {
        return {};
    }
    std::vector<float> out(a->size());
    a->copyDense<float>(0, a->size(), std::span<float>(out));

    return out;
}

std::array<float, 3>
detailVector(const GeoDetail& detail,
             const char* name)
{
    const GeoAttribute* a = detail.findAttribute(eGeoAttribClassDetail, name);
    if (!a || a->tupleSize() < 3) {
        return { NAN, NAN, NAN };
    }

    return { a->get<float>(0, 0), a->get<float>(0, 1), a->get<float>(0, 2) };
}

float
detailFloat(const GeoDetail& detail,
            const char* name)
{
    const GeoAttribute* a = detail.findAttribute(eGeoAttribClassDetail, name);

    return a ? a->get<float>(0, 0) : NAN;
}

// Runs the event loop until done() holds or ten seconds pass, for the checks a hash move queues
// on the main thread and the compiles it hands to a worker.
template <typename Done>
bool
waitFor(Done done)
{
    QElapsedTimer timer;
    timer.start();
    while (!done()) {
        if (timer.elapsed() > 10000) {
            return false;
        }
        QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
        QThread::msleep(2);
    }

    return true;
}

QString
nodeMessage(const NodePtr& node)
{
    QString message;
    int type = 0;
    node->getPersistentMessage(&message, &type, false);

    return message;
}

// Four points and three triangles; point 3 is the only one above y = 0. Primitive group "top" holds primitive 1 and
// point group "pin" holds point 2.
GeoDetail
groupedTriangles()
{
    GeoDetailBuilder b;
    const GeoOffset first = b.appendPoints(4);
    b.setPointPosition(first, 0., -1., 0.);
    b.setPointPosition(first + 1, 1., -1., 0.);
    b.setPointPosition(first + 2, 0., -2., 0.);
    b.setPointPosition(first + 3, 1., 1., 0.);
    const GeoOffset tri0[] = { first, first + 1, first + 2 };
    const GeoOffset tri1[] = { first + 1, first + 3, first + 2 };
    const GeoOffset tri2[] = { first, first + 3, first + 1 };
    b.appendPrimitive(eGeoPrimitivePolygon, tri0);
    b.appendPrimitive(eGeoPrimitivePolygon, tri1);
    b.appendPrimitive(eGeoPrimitivePolygon, tri2);
    b.addGroup(eGeoAttribClassPrimitive, "top").add(1);
    b.addGroup(eGeoAttribClassPoint, "pin").add(first + 2);

    return b.finish();
}

GeoDetail
runKernel(const GeoDetail& input,
          const char* source,
          GeoAttribClassEnum runOver)
{
    const GeoDetail* inputs[] = { &input };
    const GeoKernelRunResult r = geoKernelRun(source, runOver, std::span<const GeoDetail* const>(inputs));
    EXPECT_EQ(KernelRunStatus::eDone, r.status) << source << ": " << r.error;

    return r.detail;
}

std::vector<int>
intValues(const GeoDetail& detail,
          GeoAttribClassEnum cls,
          const char* name)
{
    std::vector<int> out;
    const GeoAttribute* a = detail.findAttribute(cls, name);
    if (!a) {
        return out;
    }
    detail.indexMap(cls).forEachLive([&](GeoIndex, GeoOffset offset) {
        out.push_back(int(a->get<std::int32_t>(std::size_t(offset))));
    });

    return out;
}

std::vector<int>
members(const GeoDetail& detail,
        GeoAttribClassEnum cls,
        const char* group)
{
    std::vector<int> out;
    const GeoElementGroup* g = detail.findGroup(cls, group);
    if (!g) {
        return out;
    }
    detail.indexMap(cls).forEachLive([&](GeoIndex, GeoOffset offset) {
        out.push_back(g->contains(offset) ? 1 : 0);
    });

    return out;
}

} // namespace

class GeoWrangleTest
    : public BaseTest {
protected:
    DisableUnreachableRAMPurging _noPurging;

    virtual void SetUp() OVERRIDE
    {
        BaseTest::SetUp();
        _cube = createNode(QString::fromUtf8(PLUGINID_NATRON_GEOPRIMITIVE));
        ASSERT_TRUE(_cube != NULL);
        KnobChoicePtr type = std::dynamic_pointer_cast<KnobChoice>(_cube->getKnobByName(kGeoPrimitiveParamType));
        ASSERT_TRUE(type != NULL);
        type->setValue((int)eGeoShapeCube);
        _nodes.push_back(_cube);
    }

    virtual void TearDown() OVERRIDE
    {
        for (auto it = _nodes.rbegin(); it != _nodes.rend(); ++it) {
            appPTR->removeAllCacheEntriesForHolder(it->get(), true);
            (*it)->destroyNode(false, false);
        }
        _nodes.clear();
        _cube.reset();
        BaseTest::TearDown();
    }

    NodePtr wrangle(const NodePtr& input,
                    const std::string& snippet,
                    int runOver = 0,
                    const std::string& group = std::string())
    {
        NodePtr node = createNode(QString::fromUtf8(PLUGINID_NATRON_GEOWRANGLE));
        EXPECT_TRUE(node != NULL);
        if (!node) {
            return node;
        }
        _nodes.push_back(node);
        if (input) {
            connectNodes(input, node, 0, true);
        }
        setString(node, kGeoWrangleParamSnippet, snippet);
        setString(node, kGeoWrangleParamGroup, group);
        KnobChoicePtr runOverKnob = std::dynamic_pointer_cast<KnobChoice>(node->getKnobByName(kGeoWrangleParamRunOver));
        EXPECT_TRUE(runOverKnob != NULL);
        if (runOverKnob) {
            runOverKnob->setValue(runOver);
        }

        return node;
    }

    static void setString(const NodePtr& node,
                          const char* name,
                          const std::string& value)
    {
        KnobStringPtr knob = std::dynamic_pointer_cast<KnobString>(node->getKnobByName(name));
        ASSERT_TRUE(knob != NULL) << name;
        knob->setValue(value);
    }

    EffectInstance::RenderRoIRetCode pull(const NodePtr& node,
                                          double time,
                                          GeoDetailConstPtr* detail,
                                          std::string* error)
    {
        AbortableRenderInfoPtr abortInfo = AbortableRenderInfo::create(true, 0);
        ParallelRenderArgsSetter frameRenderArgs(time,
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

        return node->getEffectInstance()->evaluateGeometry(EffectInstance::EvaluateGeometryArgs(time, ViewIdx(0)), detail, error);
    }

    NodePtr unitSphere()
    {
        NodePtr node = createNode(QString::fromUtf8(PLUGINID_NATRON_GEOPRIMITIVE));
        EXPECT_TRUE(node != NULL);
        if (!node) {
            return node;
        }
        _nodes.push_back(node);
        KnobChoicePtr type = std::dynamic_pointer_cast<KnobChoice>(node->getKnobByName(kGeoPrimitiveParamType));
        EXPECT_TRUE(type != NULL);
        if (type) {
            type->setValue((int)eGeoShapeSphere);
        }

        return node;
    }

    NodePtr _cube;
    std::vector<NodePtr> _nodes;
};

TEST_F(GeoWrangleTest, Identity)
{
    expectNativeIdentity(PLUGINID_NATRON_GEOWRANGLE, 1, "GeoWrangle");
}

TEST_F(GeoWrangleTest, TheHelpPageCarriesTheBundledReference)
{
    NodePtr node = wrangle(_cube, "");
    ASSERT_TRUE(node != NULL);

    const QString page = node->makeDocumentation(false);
    EXPECT_TRUE(page.contains(QString::fromUtf8("## The language"))) << page.toStdString();
    EXPECT_TRUE(page.contains(QString::fromUtf8("valuenoise(p)")));
    EXPECT_FALSE(page.contains(QString::fromUtf8("Tolerance:")));
}

TEST_F(GeoWrangleTest, DoublingPZDoublesZ)
{
    NodePtr node = wrangle(_cube, "@P.z *= 2;");
    ASSERT_TRUE(node != NULL);

    GeoDetailConstPtr source;
    GeoDetailConstPtr result;
    std::string error;
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, pull(_cube, 1., &source, &error)) << error;
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, pull(node, 1., &result, &error)) << error;
    ASSERT_TRUE(source != NULL);
    ASSERT_TRUE(result != NULL);

    const std::vector<float> before = positions(*source);
    const std::vector<float> after = positions(*result);
    ASSERT_EQ(before.size(), after.size());
    ASSERT_FALSE(before.empty());
    bool sawNonZeroZ = false;
    for (std::size_t i = 0; i < before.size(); i += 3) {
        EXPECT_FLOAT_EQ(before[i], after[i]) << "point " << i / 3;
        EXPECT_FLOAT_EQ(before[i + 1], after[i + 1]) << "point " << i / 3;
        EXPECT_FLOAT_EQ(2.f * before[i + 2], after[i + 2]) << "point " << i / 3;
        sawNonZeroZ = sawNonZeroZ || before[i + 2] != 0.f;
    }
    EXPECT_TRUE(sawNonZeroZ);
    EXPECT_EQ(source->primitiveCount(), result->primitiveCount());
    EXPECT_FALSE(node->hasPersistentMessage());
}

TEST_F(GeoWrangleTest, AnEmptySnippetPassesTheInputThrough)
{
    NodePtr node = wrangle(_cube, "  \n");
    ASSERT_TRUE(node != NULL);

    GeoDetailConstPtr source;
    GeoDetailConstPtr result;
    std::string error;
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, pull(_cube, 1., &source, &error)) << error;
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, pull(node, 1., &result, &error)) << error;
    ASSERT_TRUE(result != NULL);
    EXPECT_EQ(positions(*source), positions(*result));
}

TEST_F(GeoWrangleTest, WithNoInputTheSnippetRunsOverEmptyGeometry)
{
    NodePtr node = wrangle(NodePtr(), "int p = addpoint(0, {1, 2, 3});", 3);
    ASSERT_TRUE(node != NULL);

    GeoDetailConstPtr result;
    std::string error;
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, pull(node, 1., &result, &error)) << error;
    ASSERT_TRUE(result != NULL);
    ASSERT_EQ(1, result->pointCount());
    EXPECT_EQ((std::vector<float> { 1.f, 2.f, 3.f }), positions(*result));
}

TEST_F(GeoWrangleTest, APrimitiveRunWithAGroupTouchesOnlyThatGroup)
{
    NodePtr grouping = wrangle(_cube, "int r = setprimgroup(0, \"picked\", @primnum, @primnum == 1 || @primnum == 4);", 1);
    ASSERT_TRUE(grouping != NULL);
    NodePtr marking = wrangle(grouping, "f@mark = 1; @Cd = {1, 0, 0};", 1, "picked");
    ASSERT_TRUE(marking != NULL);

    GeoDetailConstPtr result;
    std::string error;
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, pull(marking, 1., &result, &error)) << error;
    ASSERT_TRUE(result != NULL);
    ASSERT_GT(result->primitiveCount(), 4);

    const std::vector<float> mark = primitiveFloats(*result, "mark");
    ASSERT_EQ(std::size_t(result->primitiveCount()), mark.size());
    for (std::size_t i = 0; i < mark.size(); ++i) {
        EXPECT_FLOAT_EQ((i == 1 || i == 4) ? 1.f : 0.f, mark[i]) << "primitive " << i;
    }
}

TEST_F(GeoWrangleTest, AMaskedWriteLeavesTheOtherElementsUnchanged)
{
    NodePtr seeding = wrangle(_cube, "f@mark = @primnum + 10;", 1);
    ASSERT_TRUE(seeding != NULL);
    NodePtr masking = wrangle(seeding, "if (@primnum == 1) f@mark = 99;", 1);
    ASSERT_TRUE(masking != NULL);

    GeoDetailConstPtr result;
    std::string error;
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, pull(masking, 1., &result, &error)) << error;
    ASSERT_TRUE(result != NULL);

    const std::vector<float> mark = primitiveFloats(*result, "mark");
    ASSERT_EQ(std::size_t(result->primitiveCount()), mark.size());
    ASSERT_GT(mark.size(), std::size_t(1));
    for (std::size_t i = 0; i < mark.size(); ++i) {
        EXPECT_FLOAT_EQ(i == 1 ? 99.f : float(i + 10), mark[i]) << "primitive " << i;
    }
}

TEST_F(GeoWrangleTest, AMissingGroupIsANodeError)
{
    NodePtr node = wrangle(_cube, "f@mark = 1;", 1, "nowhere");
    ASSERT_TRUE(node != NULL);

    GeoDetailConstPtr result;
    std::string error;
    EXPECT_EQ(EffectInstance::eRenderRoIRetCodeFailed, pull(node, 1., &result, &error));
    EXPECT_NE(std::string::npos, error.find("nowhere")) << error;
    EXPECT_TRUE(node->hasPersistentMessage());
}

TEST_F(GeoWrangleTest, ACompileErrorReportsLineAndColumnOnTheNode)
{
    NodePtr node = wrangle(_cube, "@P.z *= 2;\n@P.y = missing;");
    ASSERT_TRUE(node != NULL);

    GeoDetailConstPtr result;
    std::string error;
    EXPECT_EQ(EffectInstance::eRenderRoIRetCodeFailed, pull(node, 1., &result, &error));
    EXPECT_TRUE(result == NULL);
    EXPECT_NE(std::string::npos, error.find("line 2, column 8")) << error;
    EXPECT_NE(std::string::npos, error.find("missing")) << error;

    ASSERT_TRUE(node->hasPersistentMessage());
    QString message;
    int type = 0;
    node->getPersistentMessage(&message, &type, false);
    EXPECT_EQ(int(eMessageTypeError), type);
    EXPECT_NE(-1, message.indexOf(QString::fromUtf8("line 2, column 8"))) << message.toStdString();

    // The render thread survives the error: fixing the snippet renders and clears the message.
    setString(node, kGeoWrangleParamSnippet, "@P.z *= 2;\n@P.y = 0;");
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, pull(node, 1., &result, &error)) << error;
    ASSERT_TRUE(result != NULL);
    EXPECT_FALSE(node->hasPersistentMessage());
}

TEST_F(GeoWrangleTest, AnUndoBackToACachedGoodSnippetClearsTheCompileError)
{
    NodePtr node = wrangle(_cube, "@P.z *= 2;");
    ASSERT_TRUE(node != NULL);

    GeoDetailConstPtr result;
    std::string error;
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, pull(node, 1., &result, &error)) << error;
    setString(node, kGeoWrangleParamSnippet, "@P.z *= 2;\n@P.y = missing;");
    EXPECT_EQ(EffectInstance::eRenderRoIRetCodeFailed, pull(node, 1., &result, &error));
    ASSERT_TRUE(node->hasPersistentMessage());

    // The cache would serve the good snippet without a cook, so only the re-check clears it.
    setString(node, kGeoWrangleParamSnippet, "@P.z *= 2;");
    (void)node->getHashValue();
    EXPECT_TRUE(waitFor([&node]() { return !node->hasPersistentMessage(); })) << nodeMessage(node).toStdString();
}

TEST_F(GeoWrangleTest, ARecheckShowsTheErrorOfTheLatestSnippet)
{
    NodePtr node = wrangle(_cube, "@P.y = missing;");
    ASSERT_TRUE(node != NULL);

    GeoDetailConstPtr result;
    std::string error;
    EXPECT_EQ(EffectInstance::eRenderRoIRetCodeFailed, pull(node, 1., &result, &error));
    ASSERT_NE(-1, nodeMessage(node).indexOf(QString::fromUtf8("missing")));

    setString(node, kGeoWrangleParamSnippet, "@P.y = missingFirst;");
    (void)node->getHashValue();
    QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
    setString(node, kGeoWrangleParamSnippet, "@P.y = missingSecond;");
    (void)node->getHashValue();
    QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
    setString(node, kGeoWrangleParamSnippet, "@P.y = missingLatest;");
    (void)node->getHashValue();
    EXPECT_TRUE(waitFor([&node]() { return nodeMessage(node).indexOf(QString::fromUtf8("missingLatest")) != -1; })) << nodeMessage(node).toStdString();

    // A verdict for an earlier snippet that lands late must not replace it.
    QThreadPool::globalInstance()->waitForDone(10000);
    QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
    EXPECT_NE(-1, nodeMessage(node).indexOf(QString::fromUtf8("missingLatest"))) << nodeMessage(node).toStdString();
}

TEST_F(GeoWrangleTest, TheSecondInputIsReadable)
{
    NodePtr moved = wrangle(_cube, "@P += {10, 0, 0};");
    ASSERT_TRUE(moved != NULL);
    NodePtr node = wrangle(_cube, "@P = @opinput1_P;");
    ASSERT_TRUE(node != NULL);
    connectNodes(moved, node, 1, true);

    GeoDetailConstPtr expected;
    GeoDetailConstPtr result;
    std::string error;
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, pull(moved, 1., &expected, &error)) << error;
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, pull(node, 1., &result, &error)) << error;
    ASSERT_TRUE(result != NULL);
    EXPECT_EQ(positions(*expected), positions(*result));
}

TEST_F(GeoWrangleTest, XyzdistAndMinposFindTheUnitSphere)
{
    NodePtr sphere = unitSphere();
    ASSERT_TRUE(sphere != NULL);
    NodePtr node = wrangle(_cube,
                           "f@d = xyzdist(1, {2, 0, 0});\n"
                           "vector m = minpos(1, {2, 0, 0});\n"
                           "v@m = m;\n"
                           "f@on = xyzdist(1, m);\n"
                           "v@near = minpos(1, {2, 0, 0}, 0.5);\n"
                           "f@none = xyzdist(1, \"nowhere\", {2, 0, 0});\n"
                           "v@stay = minpos(1, \"nowhere\", {2, 0, 0});\n"
                           "f@all = xyzdist(1, \"\", {2, 0, 0});",
                           3);
    ASSERT_TRUE(node != NULL);
    connectNodes(sphere, node, 1, true);

    GeoDetailConstPtr result;
    std::string error;
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, pull(node, 1., &result, &error)) << error;
    ASSERT_TRUE(result != NULL);

    EXPECT_NEAR(1.f, detailFloat(*result, "d"), 0.01f);
    const std::array<float, 3> m = detailVector(*result, "m");
    EXPECT_NEAR(1.f, m[0], 0.01f);
    EXPECT_NEAR(0.f, m[1], 0.01f);
    EXPECT_NEAR(0.f, m[2], 0.01f);
    EXPECT_NEAR(1.f, std::sqrt(m[0] * m[0] + m[1] * m[1] + m[2] * m[2]), 0.01f);
    EXPECT_NEAR(0.f, detailFloat(*result, "on"), 1e-5f);
    // Nothing lies within 0.5 of (2, 0, 0), so the position comes back.
    const std::array<float, 3> near = detailVector(*result, "near");
    EXPECT_FLOAT_EQ(2.f, near[0]);
    EXPECT_FLOAT_EQ(0.f, near[1]);
    EXPECT_FLOAT_EQ(0.f, near[2]);
    EXPECT_FLOAT_EQ(-1.f, detailFloat(*result, "none"));
    EXPECT_FLOAT_EQ(2.f, detailVector(*result, "stay")[0]);
    EXPECT_FLOAT_EQ(detailFloat(*result, "d"), detailFloat(*result, "all"));
}

TEST_F(GeoWrangleTest, XyzdistPerPointIsTheGapToTheUnitSphere)
{
    NodePtr sphere = unitSphere();
    ASSERT_TRUE(sphere != NULL);
    NodePtr node = wrangle(_cube, "f@d = xyzdist(1, @P);");
    ASSERT_TRUE(node != NULL);
    connectNodes(sphere, node, 1, true);

    GeoDetailConstPtr result;
    std::string error;
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, pull(node, 1., &result, &error)) << error;
    ASSERT_TRUE(result != NULL);
    const GeoAttribute* d = result->findAttribute(eGeoAttribClassPoint, "d");
    ASSERT_TRUE(d != NULL);
    ASSERT_GT(result->pointCount(), 0);
    result->pointMap().forEachLive([&](GeoIndex index, GeoOffset offset) {
        const std::array<double, 3> p = result->pointPosition(offset);
        const double radius = std::sqrt(p[0] * p[0] + p[1] * p[1] + p[2] * p[2]);
        EXPECT_NEAR(1. - radius, double(d->get<float>(std::size_t(offset))), 0.02) << "point " << index;
    });
}

TEST_F(GeoWrangleTest, PrimuvReturnsPAtTheClosestPrimitivesUV)
{
    NodePtr sphere = unitSphere();
    ASSERT_TRUE(sphere != NULL);
    GeoDetailConstPtr sphereDetail;
    std::string error;
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, pull(sphere, 1., &sphereDetail, &error)) << error;
    ASSERT_TRUE(sphereDetail != NULL);
    const std::shared_ptr<const GeoBVH> bvh = GeoBVH::forDetail(*sphereDetail);
    ASSERT_NE(nullptr, bvh.get());
    const GeoBVH::Hit hit = bvh->closest({ 2., 0.3, 0.2 });
    ASSERT_GE(hit.primitive, 0);

    char snippet[256];
    std::snprintf(snippet, sizeof(snippet),
                  "v@q = primuv(1, \"P\", %d, {%.9f, %.9f, 0});\n"
                  "v@m = minpos(1, {2, 0.3, 0.2});\n"
                  "v@z = primuv(1, \"P\", -1, {0.5, 0.5, 0});\n"
                  "v@missing = primuv(1, \"nothing\", %d, {0.5, 0.5, 0});",
                  int(hit.primitive), hit.uv[0], hit.uv[1], int(hit.primitive));
    NodePtr node = wrangle(_cube, snippet, 3);
    ASSERT_TRUE(node != NULL);
    connectNodes(sphere, node, 1, true);

    GeoDetailConstPtr result;
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, pull(node, 1., &result, &error)) << error;
    ASSERT_TRUE(result != NULL);

    const std::array<float, 3> q = detailVector(*result, "q");
    const std::array<float, 3> m = detailVector(*result, "m");
    for (int c = 0; c < 3; ++c) {
        EXPECT_NEAR(hit.position[std::size_t(c)], double(q[std::size_t(c)]), 1e-5) << "component " << c;
        EXPECT_NEAR(m[std::size_t(c)], q[std::size_t(c)], 1e-5f) << "component " << c;
        EXPECT_FLOAT_EQ(0.f, detailVector(*result, "z")[std::size_t(c)]);
        EXPECT_FLOAT_EQ(0.f, detailVector(*result, "missing")[std::size_t(c)]);
    }
    EXPECT_NEAR(1., std::sqrt(double(q[0]) * q[0] + double(q[1]) * q[1] + double(q[2]) * q[2]), 0.01);
}

TEST_F(GeoWrangleTest, IntersectAlongMinusXHitsTheUnitSphere)
{
    NodePtr sphere = unitSphere();
    ASSERT_TRUE(sphere != NULL);
    NodePtr node = wrangle(_cube,
                           "vector pos;\n"
                           "vector uvw;\n"
                           "f@hit = intersect(1, {2, 0, 0}, {-10, 0, 0}, pos, uvw);\n"
                           "v@pos = pos;\n"
                           "v@q = primuv(1, \"P\", int(f@hit), uvw);\n"
                           "f@w = uvw.z;\n"
                           "vector away;\n"
                           "vector awayuvw = {1, 1, 1};\n"
                           "f@miss = intersect(1, {2, 0, 0}, {10, 0, 0}, away, awayuvw);\n"
                           "v@away = away;\n"
                           "v@awayuvw = awayuvw;\n"
                           "vector shy;\n"
                           "vector shyuvw;\n"
                           "f@shy = intersect(1, {2, 0, 0}, {-0.5, 0, 0}, shy, shyuvw);\n"
                           "f@grouped = intersect(1, \"nowhere\", {2, 0, 0}, {-10, 0, 0}, shy, shyuvw);",
                           3);
    ASSERT_TRUE(node != NULL);
    connectNodes(sphere, node, 1, true);

    GeoDetailConstPtr result;
    std::string error;
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, pull(node, 1., &result, &error)) << error;
    ASSERT_TRUE(result != NULL);

    EXPECT_GE(detailFloat(*result, "hit"), 0.f);
    const std::array<float, 3> pos = detailVector(*result, "pos");
    EXPECT_NEAR(1.f, pos[0], 0.01f);
    EXPECT_NEAR(0.f, pos[1], 0.01f);
    EXPECT_NEAR(0.f, pos[2], 0.01f);
    const std::array<float, 3> q = detailVector(*result, "q");
    for (int c = 0; c < 3; ++c) {
        EXPECT_NEAR(pos[std::size_t(c)], q[std::size_t(c)], 1e-5f) << "component " << c;
    }
    EXPECT_FLOAT_EQ(0.f, detailFloat(*result, "w"));

    EXPECT_FLOAT_EQ(-1.f, detailFloat(*result, "miss"));
    const std::array<float, 3> away = detailVector(*result, "away");
    const std::array<float, 3> awayUVW = detailVector(*result, "awayuvw");
    EXPECT_FLOAT_EQ(12.f, away[0]);
    EXPECT_FLOAT_EQ(0.f, away[1]);
    EXPECT_FLOAT_EQ(0.f, away[2]);
    for (int c = 0; c < 3; ++c) {
        EXPECT_FLOAT_EQ(0.f, awayUVW[std::size_t(c)]) << "component " << c;
    }
    // The direction's length bounds the ray, which stops at x = 1.5, short of the sphere.
    EXPECT_FLOAT_EQ(-1.f, detailFloat(*result, "shy"));
    EXPECT_FLOAT_EQ(-1.f, detailFloat(*result, "grouped"));
}

TEST_F(GeoWrangleTest, XyzdistPrimAndUVFeedPrimuv)
{
    NodePtr sphere = unitSphere();
    ASSERT_TRUE(sphere != NULL);
    NodePtr node = wrangle(_cube,
                           "int prim;\n"
                           "vector uv;\n"
                           "f@d = xyzdist(1, {2, 0.3, 0.2}, prim, uv);\n"
                           "f@prim = prim;\n"
                           "f@w = uv.z;\n"
                           "v@q = primuv(1, \"P\", prim, uv);\n"
                           "v@m = minpos(1, {2, 0.3, 0.2});\n"
                           "int farprim = 7;\n"
                           "vector faruv = {1, 1, 1};\n"
                           "f@far = xyzdist(1, {2, 0.3, 0.2}, farprim, faruv, 0.5);\n"
                           "f@farprim = farprim;\n"
                           "v@faruv = faruv;\n"
                           "i@groupprim = 5;\n"
                           "vector groupuv;\n"
                           "f@grouped = xyzdist(1, \"nowhere\", {2, 0, 0}, i@groupprim, groupuv);\n"
                           "f@groupprimread = i@groupprim;\n"
                           "int allprim;\n"
                           "f@all = xyzdist(1, \"\", {2, 0.3, 0.2}, allprim, groupuv, 10);\n"
                           "f@allprim = allprim;",
                           3);
    ASSERT_TRUE(node != NULL);
    connectNodes(sphere, node, 1, true);

    GeoDetailConstPtr result;
    std::string error;
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, pull(node, 1., &result, &error)) << error;
    ASSERT_TRUE(result != NULL);

    EXPECT_GE(detailFloat(*result, "prim"), 0.f);
    EXPECT_FLOAT_EQ(0.f, detailFloat(*result, "w"));
    const std::array<float, 3> q = detailVector(*result, "q");
    const std::array<float, 3> m = detailVector(*result, "m");
    const std::array<float, 3> p { 2.f, 0.3f, 0.2f };
    double gap = 0.;
    for (int c = 0; c < 3; ++c) {
        EXPECT_NEAR(m[std::size_t(c)], q[std::size_t(c)], 1e-5f) << "component " << c;
        const double e = double(q[std::size_t(c)]) - double(p[std::size_t(c)]);
        gap += e * e;
    }
    EXPECT_NEAR(std::sqrt(gap), double(detailFloat(*result, "d")), 1e-5);

    EXPECT_FLOAT_EQ(-1.f, detailFloat(*result, "far"));
    EXPECT_FLOAT_EQ(-1.f, detailFloat(*result, "farprim"));
    const std::array<float, 3> farUV = detailVector(*result, "faruv");
    for (int c = 0; c < 3; ++c) {
        EXPECT_FLOAT_EQ(0.f, farUV[std::size_t(c)]) << "component " << c;
    }
    EXPECT_FLOAT_EQ(-1.f, detailFloat(*result, "grouped"));
    EXPECT_FLOAT_EQ(-1.f, detailFloat(*result, "groupprimread"));
    EXPECT_FLOAT_EQ(detailFloat(*result, "d"), detailFloat(*result, "all"));
    EXPECT_FLOAT_EQ(detailFloat(*result, "prim"), detailFloat(*result, "allprim"));
}

namespace {

const KernelInputAttribute*
findInputAttribute(const std::vector<KernelInputAttribute>& table,
                   const char* name)
{
    for (const KernelInputAttribute& entry : table) {
        if (entry.name == name) {
            return &entry;
        }
    }

    return nullptr;
}

} // namespace

TEST_F(GeoWrangleTest, TheInputAttributeQueryIsEmptyBeforeACookAndListsTheLastCooksInput)
{
    NodePtr colours = wrangle(_cube, "v@Cd = {1, 0, 0};", 0);
    NodePtr named = wrangle(colours, "s@name = \"a\";", 1);
    NodePtr counted = wrangle(named, "i@count = 3;", 3);
    NodePtr node = wrangle(counted, "f@seen = 1;", 0);
    ASSERT_TRUE(node != NULL);
    const KernelSourceDiagnoser* diagnoser = dynamic_cast<const KernelSourceDiagnoser*>(node->getEffectInstance().get());
    ASSERT_TRUE(diagnoser != NULL);

    EXPECT_TRUE(diagnoser->kernelInputAttributes(0).empty());
    EXPECT_TRUE(diagnoser->kernelInputAttributes(1).empty());

    GeoDetailConstPtr result;
    std::string error;
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, pull(node, 1., &result, &error)) << error;

    const std::vector<KernelInputAttribute> table = diagnoser->kernelInputAttributes(0);
    const KernelInputAttribute* colour = findInputAttribute(table, "Cd");
    ASSERT_TRUE(colour != NULL);
    EXPECT_TRUE(colour->type.is(KernelBaseType::eVector));
    EXPECT_EQ(KernelAttributeClass::ePoint, colour->attributeClass);
    const KernelInputAttribute* name = findInputAttribute(table, "name");
    ASSERT_TRUE(name != NULL);
    EXPECT_TRUE(name->type.is(KernelBaseType::eString));
    EXPECT_EQ(KernelAttributeClass::ePrimitive, name->attributeClass);
    const KernelInputAttribute* count = findInputAttribute(table, "count");
    ASSERT_TRUE(count != NULL);
    EXPECT_TRUE(count->type.is(KernelBaseType::eInt));
    EXPECT_EQ(KernelAttributeClass::eDetail, count->attributeClass);

    EXPECT_TRUE(findInputAttribute(table, "seen") == NULL);
    EXPECT_TRUE(diagnoser->kernelInputAttributes(1).empty());
    EXPECT_TRUE(diagnoser->kernelInputAttributes(2).empty());
}

TEST_F(GeoWrangleTest, CreateParametersMakesTheParameterNameListed)
{
    NodePtr node = wrangle(_cube, "@P.y += ch(\"amp\");");
    ASSERT_TRUE(node != NULL);
    const KernelSourceDiagnoser* diagnoser = dynamic_cast<const KernelSourceDiagnoser*>(node->getEffectInstance().get());
    ASSERT_TRUE(diagnoser != NULL);
    {
        const std::vector<std::string> before = diagnoser->kernelParameterNames();
        EXPECT_TRUE(std::find(before.begin(), before.end(), "amp") == before.end());
    }

    KnobButtonPtr button = std::dynamic_pointer_cast<KnobButton>(node->getKnobByName(kGeoWrangleParamCreateParameters));
    ASSERT_TRUE(button != NULL);
    EXPECT_TRUE(button->trigger());

    const std::vector<std::string> after = diagnoser->kernelParameterNames();
    EXPECT_TRUE(std::find(after.begin(), after.end(), "amp") != after.end());
}

TEST(GeoWrangleGroupTest, APrimitiveRunReadsGroupMembership)
{
    const GeoDetail result = runKernel(groupedTriangles(), "i@out = @group_top; i@fout = int(f@group_top * 2);", eGeoAttribClassPrimitive);
    EXPECT_EQ((std::vector<int> { 0, 1, 0 }), intValues(result, eGeoAttribClassPrimitive, "out"));
    EXPECT_EQ((std::vector<int> { 0, 2, 0 }), intValues(result, eGeoAttribClassPrimitive, "fout"));
    EXPECT_TRUE(result.findAttribute(eGeoAttribClassPrimitive, "group_top") == nullptr);
}

TEST(GeoWrangleGroupTest, APointWriteCreatesTheGroup)
{
    const GeoDetail result = runKernel(groupedTriangles(), "@group_new = @P.y > 0;", eGeoAttribClassPoint);
    EXPECT_EQ((std::vector<int> { 0, 0, 0, 1 }), members(result, eGeoAttribClassPoint, "new"));
    EXPECT_TRUE(result.findAttribute(eGeoAttribClassPoint, "group_new") == nullptr);
    EXPECT_EQ((std::vector<int> { 0, 0, 1, 0 }), members(result, eGeoAttribClassPoint, "pin"));
}

TEST(GeoWrangleGroupTest, AWriteNoElementJoinsStillCreatesTheGroup)
{
    const GeoDetail result = runKernel(groupedTriangles(), "i@group_none = 0;", eGeoAttribClassPrimitive);
    EXPECT_EQ((std::vector<int> { 0, 0, 0 }), members(result, eGeoAttribClassPrimitive, "none"));
}

TEST(GeoWrangleGroupTest, AMaskedWriteKeepsTheOtherMembers)
{
    const GeoDetail result = runKernel(groupedTriangles(), "if (@ptnum == 0) i@group_pin = 1; if (@ptnum == 1) i@group_pin = 0;", eGeoAttribClassPoint);
    EXPECT_EQ((std::vector<int> { 1, 0, 1, 0 }), members(result, eGeoAttribClassPoint, "pin"));
}

TEST(GeoWrangleGroupTest, ARealAttributeWinsOverTheGroup)
{
    GeoDetailBuilder b(groupedTriangles());
    GeoAttributeDesc desc;
    desc.name = "group_top";
    desc.storage = eGeoStorageInt32;
    GeoAttribute& a = b.addAttribute(eGeoAttribClassPrimitive, desc);
    for (std::size_t k = 0; k < 3; ++k) {
        a.set<std::int32_t>(k, std::int32_t(5 + k));
    }
    const GeoDetail input = b.finish();

    const GeoDetail read = runKernel(input, "i@out = @group_top;", eGeoAttribClassPrimitive);
    EXPECT_EQ((std::vector<int> { 5, 6, 7 }), intValues(read, eGeoAttribClassPrimitive, "out"));

    const GeoDetail written = runKernel(input, "i@group_top = 9;", eGeoAttribClassPrimitive);
    EXPECT_EQ((std::vector<int> { 9, 9, 9 }), intValues(written, eGeoAttribClassPrimitive, "group_top"));
    EXPECT_EQ((std::vector<int> { 0, 1, 0 }), members(written, eGeoAttribClassPrimitive, "top"));
}

TEST(GeoWrangleGroupTest, AVertexRunFallsBackToPointThenPrimitiveGroups)
{
    const GeoDetail input = groupedTriangles();
    const GeoDetail result = runKernel(input, "i@pin = @group_pin; i@top = @group_top;", eGeoAttribClassVertex);
    std::vector<int> pin;
    std::vector<int> top;
    input.vertexMap().forEachLive([&](GeoIndex, GeoOffset vertex) {
        pin.push_back(input.vertexPoint(vertex) == 2 ? 1 : 0);
        top.push_back(input.vertexPrimitive(vertex) == 1 ? 1 : 0);
    });
    EXPECT_EQ(pin, intValues(result, eGeoAttribClassVertex, "pin"));
    EXPECT_EQ(top, intValues(result, eGeoAttribClassVertex, "top"));

    GeoDetailBuilder b(input);
    b.addGroup(eGeoAttribClassVertex, "pin").add(0);
    const GeoDetail withVertexGroup = b.finish();
    const GeoDetail own = runKernel(withVertexGroup, "i@pin = @group_pin;", eGeoAttribClassVertex);
    std::vector<int> first(std::size_t(input.vertexCount()), 0);
    first[0] = 1;
    EXPECT_EQ(first, intValues(own, eGeoAttribClassVertex, "pin"));
}

TEST(GeoWrangleGroupTest, AVertexWriteGoesToAVertexGroup)
{
    const GeoDetail input = groupedTriangles();
    const GeoDetail result = runKernel(input, "i@group_corner = @vtxnum % 3 == 0;", eGeoAttribClassVertex);
    std::vector<int> expected;
    for (GeoIndex v = 0; v < input.vertexCount(); ++v) {
        expected.push_back(v % 3 == 0 ? 1 : 0);
    }
    EXPECT_EQ(expected, members(result, eGeoAttribClassVertex, "corner"));
    EXPECT_TRUE(result.findGroup(eGeoAttribClassPoint, "corner") == nullptr);
}

TEST_F(GeoWrangleTest, AWrangleReadsAGroupAnotherWrangleSet)
{
    NodePtr grouping = wrangle(_cube, "i@group_picked = @primnum == 1 || @primnum == 4;", 1);
    ASSERT_TRUE(grouping != NULL);
    NodePtr reading = wrangle(grouping, "f@mark = @group_picked;", 1);
    ASSERT_TRUE(reading != NULL);

    GeoDetailConstPtr result;
    std::string error;
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, pull(reading, 1., &result, &error)) << error;
    ASSERT_TRUE(result != NULL);
    ASSERT_TRUE(result->findGroup(eGeoAttribClassPrimitive, "picked") != nullptr);
    const std::vector<float> mark = primitiveFloats(*result, "mark");
    ASSERT_EQ(std::size_t(result->primitiveCount()), mark.size());
    ASSERT_GT(mark.size(), std::size_t(4));
    for (std::size_t i = 0; i < mark.size(); ++i) {
        EXPECT_FLOAT_EQ((i == 1 || i == 4) ? 1.f : 0.f, mark[i]) << "primitive " << i;
    }
}

TEST(GeoWrangleGroupTest, AnUnwrittenLaneLeavesASetGroupCallStanding)
{
    const GeoDetail result = runKernel(groupedTriangles(), "setpointgroup(0, \"pin\", @ptnum, 0); if (@ptnum == 0) i@group_pin = 1;", eGeoAttribClassPoint);
    EXPECT_EQ((std::vector<int> { 1, 0, 0, 0 }), members(result, eGeoAttribClassPoint, "pin"));
}
