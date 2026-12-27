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

#include "Global/Macros.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <functional>
#include <limits>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include <gtest/gtest.h>

#include <QString>

#include "BaseTest.h"

#include "Engine/AbortableRenderInfo.h"
#include "Engine/AppInstance.h"
#include "Engine/EffectInstance.h"
#include "Engine/GeoDetail.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Geometry/GeoCopyToPoints.h"
#include "Engine/Nodes/Geometry/GeoPrimitive.h"
#include "Engine/Nodes/Geometry/GeoToUSD.h"
#include "Engine/Nodes/Geometry/GeoUsdConvert.h"
#include "Engine/Nodes/Scene/ScenePayloadImpl.h"
#include "Engine/Nodes/Scene/SceneQueryPool.h"
#include "Engine/ParallelRenderArgs.h"
#include "Engine/Project.h"
#include "Engine/ScenePayload.h"
#include "Engine/TimeLine.h"
#include "Engine/ViewIdx.h"
#include "Tests/Scene/GeoToUSDTestUtils.h"

#include <pxr/usd/usdGeom/basisCurves.h>
#include <pxr/usd/usdGeom/points.h>

NATRON_NAMESPACE_USING

namespace {

// The layer the node's own layer sublayers, or null.
PXR_NS::SdfLayerRefPtr
geometryLayer(const ScenePayload& payload)
{
    const std::shared_ptr<const ScenePayloadImpl>& imp = payload.getImpl();
    if (!imp || !imp->top.dependencies || imp->top.dependencies->layers.empty()) {
        return PXR_NS::SdfLayerRefPtr();
    }

    return imp->top.dependencies->layers.front();
}

GeoOffset
addQuad(GeoDetailBuilder& b,
        double x)
{
    const GeoOffset first = b.appendPoints(4);
    b.setPointPosition(first, x, 0., 0.);
    b.setPointPosition(first + 1, x + 1., 0., 0.);
    b.setPointPosition(first + 2, x + 1., 1., 0.);
    b.setPointPosition(first + 3, x, 1., 0.);
    const GeoOffset corners[] = { first, first + 1, first + 2, first + 3 };
    b.appendPrimitive(eGeoPrimitivePolygon, corners);

    return first;
}

// Quads at /geo/a, /geo/b and /geo/c; the second is in the primitive group "sel".
GeoDetailConstPtr
makeThreePathedQuads()
{
    GeoDetailBuilder b;
    addQuad(b, 0.);
    addQuad(b, 5.);
    addQuad(b, 10.);
    GeoAttributeDesc pathDesc;
    pathDesc.name = "path";
    pathDesc.storage = eGeoStorageString;
    GeoAttribute& path = b.addAttribute(eGeoAttribClassPrimitive, pathDesc);
    path.setString(0, "/geo/a");
    path.setString(1, "/geo/b");
    path.setString(2, "/geo/c");
    b.addGroup(eGeoAttribClassPrimitive, "sel").add(GeoOffset(1));

    return std::make_shared<const GeoDetail>(b.finish());
}

// Unpathed: a quad on points 0-3, a polyline on points 4-6, and loose points 7 and 8.
GeoDetailConstPtr
makeMixedUnpathed()
{
    GeoDetailBuilder b;
    addQuad(b, 0.);
    const GeoOffset line = b.appendPoints(3);
    for (int i = 0; i < 3; ++i) {
        b.setPointPosition(line + i, double(i), 2., 0.);
    }
    const GeoOffset linePoints[] = { line, line + 1, line + 2 };
    b.appendPrimitive(eGeoPrimitivePolyline, linePoints);
    const GeoOffset loose = b.appendPoints(2);
    b.setPointPosition(loose, 0., 0., 4.);
    b.setPointPosition(loose + 1, 1., 0., 4.);

    return std::make_shared<const GeoDetail>(b.finish());
}

PXR_NS::UsdStageRefPtr
convertedStage(const GeoDetailConstPtr& detail)
{
    const GeoUsdConvert convert(detail, GeoUsdConvertOptions());
    PXR_NS::SdfLayerRefPtr layer = PXR_NS::SdfLayer::CreateAnonymous("geo.usda");
    std::string error;
    EXPECT_TRUE(convert.author(layer, PXR_NS::UsdTimeCode::Default(), &error)) << error;

    return PXR_NS::UsdStage::Open(layer);
}

GeoDetailConstPtr
selected(const GeoDetailConstPtr& detail,
         const std::string& group,
         std::optional<GeoSelectionClassEnum> type)
{
    GeoDetailConstPtr out;
    std::string error;
    EXPECT_TRUE(GeoToUSD::selectGeometry(detail, group, type, &out, &error)) << error;

    return out;
}

} // anonymous namespace

class GeoToSceneTest
    : public BaseTest {
protected:
    virtual void TearDown() OVERRIDE
    {
        for (NodePtr& node : _nodes) {
            if (node) {
                node->destroyNode(false, false);
            }
        }
        _nodes.clear();
        GeoToUSD::setFrameGatheredHookForTests(std::function<void(double)>());
        SceneQueryPool::instance().releaseIdle();

        BaseTest::TearDown();
    }

    NodePtr make(const char* pluginID)
    {
        NodePtr node = createNode(QString::fromUtf8(pluginID));

        EXPECT_TRUE(bool(node));
        if (node) {
            _nodes.push_back(node);
        }
        pinGeoToUSDPathPrefix(node, pluginID);

        return node;
    }

    template <typename K>
    static K* knob(const NodePtr& node,
                   const char* name)
    {
        K* k = dynamic_cast<K*>(node->getKnobByName(name).get());

        EXPECT_TRUE(k != NULL) << name;

        return k;
    }

    // A card copied, packed, onto the 100 points of a 9x9-segment grid, into a GeoToUSD.
    void buildScatter()
    {
        _card = make(PLUGINID_NATRON_GEOPRIMITIVE);
        _grid = make(PLUGINID_NATRON_GEOPRIMITIVE);
        _copy = make(PLUGINID_NATRON_GEOCOPYTOPOINTS);
        _toUSD = make(PLUGINID_NATRON_GEOTOUSD);
        ASSERT_TRUE(_card && _grid && _copy && _toUSD);

        KnobChoice* type = knob<KnobChoice>(_grid, kGeoPrimitiveParamType);
        ASSERT_TRUE(type != NULL);
        type->setValueFromID("grid", 0);
        KnobInt* rows = knob<KnobInt>(_grid, kGeoPrimitiveParamGridRows);
        KnobInt* columns = knob<KnobInt>(_grid, kGeoPrimitiveParamGridColumns);
        ASSERT_TRUE(rows && columns);
        rows->setValue(9);
        columns->setValue(9);
        KnobBool* pack = knob<KnobBool>(_copy, kGeoCopyToPointsParamPackAndInstance);
        ASSERT_TRUE(pack != NULL);
        pack->setValue(true);

        connectNodes(_card, _copy, 0, true);
        connectNodes(_grid, _copy, 1, true);
        connectNodes(_copy, _toUSD, kGeoToUSDInputGeometry, true);
    }

    void setPackedMode(const char* id)
    {
        KnobChoice* mode = knob<KnobChoice>(_toUSD, kGeoToUSDParamPackedPrimitives);
        ASSERT_TRUE(mode != NULL);
        mode->setValueFromID(id, 0);
    }

    static ScenePayload evaluate(const NodePtr& node,
                                 double time = 1.,
                                 ViewIdx view = ViewIdx(0))
    {
        ScenePayload payload;
        std::string error;

        EXPECT_EQ(EffectInstance::eRenderRoIRetCodeOk,
                  node->getEffectInstance()->evaluateScene(EffectInstance::EvaluateSceneArgs(time, view), &payload, &error))
            << error;

        return payload;
    }

    // The identifier of the geometry layer the node serves at time and view, or empty.
    static std::string layerIdentifier(const NodePtr& node,
                                       double time,
                                       ViewIdx view = ViewIdx(0))
    {
        const PXR_NS::SdfLayerRefPtr layer = geometryLayer(evaluate(node, time, view));
        EXPECT_TRUE(layer);

        return layer ? layer->GetIdentifier() : std::string();
    }

    static PXR_NS::UsdStageRefPtr stageOf(const ScenePayload& payload,
                                          SceneQueryPool::Lease* lease)
    {
        std::string error;
        *lease = SceneQueryPool::instance().borrow(payload, SceneLoadSet::everything(), &error);
        EXPECT_TRUE(lease->isValid()) << error;

        return lease->getStage();
    }

    // A 9x9-segment grid, its size keyed from 1 at frame first to last at frame last, into a
    // GeoToUSD that copies every frame of the project range into its layer.
    void buildTimeSampledGrid(double first,
                              double last)
    {
        _grid = make(PLUGINID_NATRON_GEOPRIMITIVE);
        _toUSD = make(PLUGINID_NATRON_GEOTOUSD);
        ASSERT_TRUE(_grid && _toUSD);
        KnobChoice* type = knob<KnobChoice>(_grid, kGeoPrimitiveParamType);
        ASSERT_TRUE(type != NULL);
        type->setValueFromID("grid", 0);
        KnobDouble* size = knob<KnobDouble>(_grid, kGeoPrimitiveParamGridSize);
        ASSERT_TRUE(size != NULL);
        size->setValueAtTime(first, 1., ViewSpec::all(), 0);
        size->setValueAtTime(last, last, ViewSpec::all(), 0);
        KnobChoice* copy = knob<KnobChoice>(_toUSD, kGeoToUSDParamLayerStyle);
        KnobChoice* samples = knob<KnobChoice>(_toUSD, kGeoToUSDParamAuthorTimeSamples);
        ASSERT_TRUE(copy && samples);
        copy->setValueFromID("copy", 0);
        samples->setValueFromID("ifNotExcluded", 0);
        KnobInt* range = dynamic_cast<KnobInt*>(getApp()->getProject()->getKnobByName("frameRange").get());
        ASSERT_TRUE(range != NULL);
        range->setValue((int)first, ViewSpec::all(), 0);
        range->setValue((int)last, ViewSpec::all(), 1);
        connectNodes(_grid, _toUSD, kGeoToUSDInputGeometry, true);
    }

    // Evaluates node at frame 1 inside a render that abortInfo aborts.
    EffectInstance::RenderRoIRetCode evaluateInRender(const NodePtr& node,
                                                      const AbortableRenderInfoPtr& abortInfo,
                                                      ScenePayload* payload,
                                                      std::string* error)
    {
        const double time = 1.;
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

        return node->getEffectInstance()->evaluateScene(EffectInstance::EvaluateSceneArgs(time, ViewIdx(0)), payload, error);
    }

    NodePtr _card;
    NodePtr _grid;
    NodePtr _copy;
    NodePtr _toUSD;

private:
    std::vector<NodePtr> _nodes;
};

TEST_F(GeoToSceneTest, GeometryGoesUnderThePathPrefix)
{
    buildScatter();
    KnobString* root = knob<KnobString>(_toUSD, kGeoToUSDParamPathPrefix);
    ASSERT_TRUE(root != NULL);
    root->setValue(std::string("/scatter"));

    const ScenePayload payload = evaluate(_toUSD);
    SceneQueryPool::Lease lease;
    const PXR_NS::UsdStageRefPtr stage = stageOf(payload, &lease);
    ASSERT_TRUE(stage);
    EXPECT_TRUE(stage->GetPrimAtPath(PXR_NS::SdfPath("/scatter")).IsValid());
    EXPECT_TRUE(static_cast<bool>(PXR_NS::UsdGeomPointInstancer(stage->GetPrimAtPath(PXR_NS::SdfPath("/scatter/instancer_0")))));
    EXPECT_FALSE(stage->GetPrimAtPath(PXR_NS::SdfPath("/geo")).IsValid());
}

TEST_F(GeoToSceneTest, TheStackServesAGeometryLayerWithoutACopy)
{
    buildScatter();
    const ScenePayload payload = evaluate(_toUSD);
    const std::shared_ptr<const ScenePayloadImpl>& imp = payload.getImpl();
    ASSERT_TRUE(imp != nullptr);

    const PXR_NS::SdfLayerRefPtr geo = geometryLayer(payload);
    ASSERT_TRUE(geo);
    EXPECT_FALSE(geo->IsAnonymous());
    EXPECT_EQ(0u, geo->GetIdentifier().rfind("natrongeo:", 0)) << geo->GetIdentifier();
    EXPECT_EQ(1u, imp->top.layer->GetSubLayerPaths().size());
    EXPECT_FALSE(imp->top.layer->GetPrimAtPath(PXR_NS::SdfPath("/geo")));
    EXPECT_FALSE(imp->top.layer->GetPrimAtPath(PXR_NS::SdfPath("/geo/instancer_0")));
}

TEST_F(GeoToSceneTest, AnUnchangedDetailServesTheSameLayer)
{
    buildScatter();
    const ScenePayload first = evaluate(_toUSD);
    const ScenePayload second = evaluate(_toUSD);
    const PXR_NS::SdfLayerRefPtr a = geometryLayer(first);
    const PXR_NS::SdfLayerRefPtr b = geometryLayer(second);
    ASSERT_TRUE(a && b);
    EXPECT_EQ(get_pointer(a), get_pointer(b));
    EXPECT_TRUE(first.isSameStack(second));
}

TEST_F(GeoToSceneTest, AChangedPointKeepsTheLayerAndUpdatesIt)
{
    buildScatter();
    const ScenePayload before = evaluate(_toUSD);
    const PXR_NS::SdfLayerRefPtr layer = geometryLayer(before);
    ASSERT_TRUE(layer);
    const std::string identifier = layer->GetIdentifier();
    const PXR_NS::SdfPath positions("/geo/instancer_0.positions");
    PXR_NS::SdfAttributeSpecHandle spec = layer->GetAttributeAtPath(positions);
    ASSERT_TRUE(spec);
    const PXR_NS::VtValue oldValue = spec->GetDefaultValue();
    ASSERT_TRUE(oldValue.IsHolding<PXR_NS::VtVec3fArray>());

    KnobDouble* size = knob<KnobDouble>(_grid, kGeoPrimitiveParamGridSize);
    ASSERT_TRUE(size != NULL);
    size->setValue(4., ViewSpec::all(), 0);
    size->setValue(4., ViewSpec::all(), 1);

    const ScenePayload after = evaluate(_toUSD);
    const PXR_NS::SdfLayerRefPtr changed = geometryLayer(after);
    ASSERT_TRUE(changed);
    EXPECT_EQ(identifier, changed->GetIdentifier());
    EXPECT_EQ(get_pointer(layer), get_pointer(changed));
    spec = changed->GetAttributeAtPath(positions);
    ASSERT_TRUE(spec);
    const PXR_NS::VtValue newValue = spec->GetDefaultValue();
    ASSERT_TRUE(newValue.IsHolding<PXR_NS::VtVec3fArray>());
    EXPECT_EQ(oldValue.UncheckedGet<PXR_NS::VtVec3fArray>().size(), newValue.UncheckedGet<PXR_NS::VtVec3fArray>().size());
    EXPECT_NE(oldValue.UncheckedGet<PXR_NS::VtVec3fArray>(), newValue.UncheckedGet<PXR_NS::VtVec3fArray>());
}

TEST_F(GeoToSceneTest, HundredPackedCopiesGiveOnePointInstancer)
{
    buildScatter();
    const ScenePayload payload = evaluate(_toUSD);
    SceneQueryPool::Lease lease;
    const PXR_NS::UsdStageRefPtr stage = stageOf(payload, &lease);
    ASSERT_TRUE(stage);

    std::size_t instancers = 0;
    for (const PXR_NS::UsdPrim& prim : stage->Traverse()) {
        if (prim.IsA<PXR_NS::UsdGeomPointInstancer>()) {
            ++instancers;
        }
    }
    EXPECT_EQ(1u, instancers);
    const PXR_NS::UsdGeomPointInstancer instancer(stage->GetPrimAtPath(PXR_NS::SdfPath("/geo/instancer_0")));
    ASSERT_TRUE(static_cast<bool>(instancer));
    PXR_NS::VtIntArray indices;
    ASSERT_TRUE(instancer.GetProtoIndicesAttr().Get(&indices, PXR_NS::UsdTimeCode::Default()));
    EXPECT_EQ(100u, indices.size());
    PXR_NS::SdfPathVector targets;
    instancer.GetPrototypesRel().GetTargets(&targets);
    EXPECT_EQ(1u, targets.size());
}

TEST_F(GeoToSceneTest, NativeInstancesGiveOneInstanceablePrimPerCopy)
{
    buildScatter();
    setPackedMode("native");
    const ScenePayload payload = evaluate(_toUSD);
    SceneQueryPool::Lease lease;
    const PXR_NS::UsdStageRefPtr stage = stageOf(payload, &lease);
    ASSERT_TRUE(stage);

    const PXR_NS::UsdPrim container = stage->GetPrimAtPath(PXR_NS::SdfPath("/geo/instances_0"));
    ASSERT_TRUE(container.IsValid());
    std::size_t instances = 0;
    for (const PXR_NS::UsdPrim& child : container.GetChildren()) {
        if (child.IsInstance()) {
            ++instances;
        }
    }
    EXPECT_EQ(100u, instances);
    for (const PXR_NS::UsdPrim& prim : stage->Traverse()) {
        EXPECT_FALSE(prim.IsA<PXR_NS::UsdGeomPointInstancer>()) << prim.GetPath().GetString();
    }
}

TEST_F(GeoToSceneTest, UnpackGivesMeshes)
{
    buildScatter();
    setPackedMode("unpack");
    GeoDetailConstPtr card;
    std::string error;
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk,
              _card->getEffectInstance()->evaluateGeometry(EffectInstance::EvaluateGeometryArgs(1., ViewIdx(0)), &card, &error))
        << error;
    ASSERT_TRUE(card != nullptr);

    const ScenePayload payload = evaluate(_toUSD);
    SceneQueryPool::Lease lease;
    const PXR_NS::UsdStageRefPtr stage = stageOf(payload, &lease);
    ASSERT_TRUE(stage);

    std::size_t faces = 0;
    for (const PXR_NS::UsdPrim& prim : stage->Traverse()) {
        EXPECT_FALSE(prim.IsA<PXR_NS::UsdGeomPointInstancer>()) << prim.GetPath().GetString();
        EXPECT_FALSE(prim.IsInstance()) << prim.GetPath().GetString();
        const PXR_NS::UsdGeomMesh mesh(prim);
        if (mesh) {
            PXR_NS::VtIntArray counts;
            mesh.GetFaceVertexCountsAttr().Get(&counts, PXR_NS::UsdTimeCode::Default());
            faces += counts.size();
        }
    }
    EXPECT_EQ(std::size_t(100 * card->primitiveCount()), faces);
}

TEST_F(GeoToSceneTest, CopyIntoLayerAuthorsAnAnonymousLayer)
{
    buildScatter();
    KnobChoice* copy = knob<KnobChoice>(_toUSD, kGeoToUSDParamLayerStyle);
    ASSERT_TRUE(copy != NULL);
    copy->setValueFromID("copy", 0);

    const ScenePayload payload = evaluate(_toUSD);
    const std::shared_ptr<const ScenePayloadImpl>& imp = payload.getImpl();
    ASSERT_TRUE(imp != nullptr);
    ASSERT_TRUE(imp->top.layer);
    EXPECT_TRUE(imp->top.layer->IsAnonymous());
    EXPECT_TRUE(imp->top.layer->GetSubLayerPaths().empty());
    EXPECT_FALSE(geometryLayer(payload));
    EXPECT_TRUE(imp->top.layer->GetPrimAtPath(PXR_NS::SdfPath("/geo/instancer_0")));

    SceneQueryPool::Lease lease;
    const PXR_NS::UsdStageRefPtr stage = stageOf(payload, &lease);
    ASSERT_TRUE(stage);
    EXPECT_TRUE(static_cast<bool>(PXR_NS::UsdGeomPointInstancer(stage->GetPrimAtPath(PXR_NS::SdfPath("/geo/instancer_0")))));
}

TEST_F(GeoToSceneTest, EachProjectViewGetsItsOwnLayer)
{
    buildScatter();
    EXPECT_EQ(layerIdentifier(_toUSD, 1.), layerIdentifier(_toUSD, 1.));

    getApp()->getProject()->createProjectViews(std::vector<std::string> { "Right" });
    ASSERT_EQ(2, getApp()->getProject()->getProjectViewsCount());
    const std::string left = layerIdentifier(_toUSD, 1., ViewIdx(0));
    const std::string right = layerIdentifier(_toUSD, 1., ViewIdx(1));
    ASSERT_FALSE(left.empty());
    ASSERT_FALSE(right.empty());
    EXPECT_NE(left, right);
    EXPECT_EQ(left, layerIdentifier(_toUSD, 1., ViewIdx(0)));
}

TEST_F(GeoToSceneTest, CloseSubframesOfAnimatedGeometryGetLayersOfTheirOwn)
{
    buildScatter();
    KnobDouble* size = knob<KnobDouble>(_grid, kGeoPrimitiveParamGridSize);
    ASSERT_TRUE(size != NULL);
    size->setValueAtTime(1., 1., ViewSpec::all(), 0);
    size->setValueAtTime(2., 4., ViewSpec::all(), 0);

    // Both print as 1 with nine significant digits.
    const double a = 1.0000000001;
    const double b = 1.0000000002;
    const std::string first = layerIdentifier(_toUSD, a);
    const std::string second = layerIdentifier(_toUSD, b);
    ASSERT_FALSE(first.empty());
    ASSERT_FALSE(second.empty());
    EXPECT_NE(first, second);
    EXPECT_EQ(first, layerIdentifier(_toUSD, a));
}

TEST_F(GeoToSceneTest, ATimeSampledCopyHasEverySampleInOrder)
{
    const double first = 1.;
    const double last = 24.;
    buildTimeSampledGrid(first, last);
    std::atomic<int> gathered(0);
    GeoToUSD::setFrameGatheredHookForTests([&gathered](double) { ++gathered; });

    const ScenePayload payload = evaluate(_toUSD);
    EXPECT_EQ((int)(last - first) + 1, gathered.load());
    SceneQueryPool::Lease lease;
    const PXR_NS::UsdStageRefPtr stage = stageOf(payload, &lease);
    ASSERT_TRUE(stage);
    PXR_NS::UsdGeomMesh mesh;
    for (const PXR_NS::UsdPrim& prim : stage->Traverse()) {
        if (prim.IsA<PXR_NS::UsdGeomMesh>()) {
            mesh = PXR_NS::UsdGeomMesh(prim);
            break;
        }
    }
    ASSERT_TRUE(static_cast<bool>(mesh));
    std::vector<double> times;
    ASSERT_TRUE(mesh.GetPointsAttr().GetTimeSamples(&times));
    ASSERT_EQ((std::size_t)(last - first) + 1, times.size());

    // Each sample is its own frame's grid: the keyed size grows frame after frame.
    double previousTime = -std::numeric_limits<double>::infinity();
    double previousWidth = 0.;
    for (double time : times) {
        EXPECT_LT(previousTime, time);
        PXR_NS::VtVec3fArray points;
        ASSERT_TRUE(mesh.GetPointsAttr().Get(&points, time));
        ASSERT_FALSE(points.empty());
        float low = points[0][0];
        float high = points[0][0];
        for (const PXR_NS::GfVec3f& point : points) {
            low = std::min(low, point[0]);
            high = std::max(high, point[0]);
        }
        const double width = high - low;
        EXPECT_LT(previousWidth, width) << "at time " << time;
        previousTime = time;
        previousWidth = width;
    }
}

TEST_F(GeoToSceneTest, IfTimeDependentGathersEachFrameOnce)
{
    const double first = 1.;
    const double last = 12.;
    buildTimeSampledGrid(first, last);
    KnobChoice* samples = knob<KnobChoice>(_toUSD, kGeoToUSDParamAuthorTimeSamples);
    ASSERT_TRUE(samples != NULL);
    samples->setValueFromID("ifTimeDependent", 0);
    std::mutex mutex;
    std::vector<double> frames;
    GeoToUSD::setFrameGatheredHookForTests([&mutex, &frames](double frame) {
        std::lock_guard<std::mutex> lock(mutex);
        frames.push_back(frame);
    });

    const ScenePayload payload = evaluate(_toUSD);
    std::sort(frames.begin(), frames.end());
    std::vector<double> expected;
    for (double frame = first; frame <= last; frame += 1.) {
        expected.push_back(frame);
    }
    EXPECT_EQ(expected, frames);

    SceneQueryPool::Lease lease;
    const PXR_NS::UsdStageRefPtr stage = stageOf(payload, &lease);
    ASSERT_TRUE(stage);
    PXR_NS::UsdGeomMesh mesh;
    for (const PXR_NS::UsdPrim& prim : stage->Traverse()) {
        if (prim.IsA<PXR_NS::UsdGeomMesh>()) {
            mesh = PXR_NS::UsdGeomMesh(prim);
            break;
        }
    }
    ASSERT_TRUE(static_cast<bool>(mesh));
    std::vector<double> times;
    ASSERT_TRUE(mesh.GetPointsAttr().GetTimeSamples(&times));
    ASSERT_EQ(expected.size(), times.size());
    double previousWidth = 0.;
    for (double time : times) {
        PXR_NS::VtVec3fArray points;
        ASSERT_TRUE(mesh.GetPointsAttr().Get(&points, time));
        ASSERT_FALSE(points.empty());
        float low = points[0][0];
        float high = points[0][0];
        for (const PXR_NS::GfVec3f& point : points) {
            low = std::min(low, point[0]);
            high = std::max(high, point[0]);
        }
        EXPECT_LT(previousWidth, double(high - low)) << "at time " << time;
        previousWidth = high - low;
    }
}

TEST_F(GeoToSceneTest, AnAbortStopsTheTimeSampleGatherEarly)
{
    const double frames = 1000.;
    buildTimeSampledGrid(1., frames);
    AbortableRenderInfoPtr abortInfo = AbortableRenderInfo::create(true, 0);
    std::atomic<int> gathered(0);
    GeoToUSD::setFrameGatheredHookForTests([&gathered, abortInfo](double) {
        if (++gathered == 1) {
            abortInfo->setAborted();
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    });

    ScenePayload payload;
    std::string error;
    EXPECT_NE(EffectInstance::eRenderRoIRetCodeOk, evaluateInRender(_toUSD, abortInfo, &payload, &error));
    EXPECT_LT(gathered.load(), (int)frames / 2);
    GeoToUSD::setFrameGatheredHookForTests(std::function<void(double)>());

    ScenePayload complete;
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, evaluateInRender(_toUSD, AbortableRenderInfo::create(true, 0), &complete, &error)) << error;
    EXPECT_FALSE(complete.isEmpty());
}

TEST(GeoToUSDGroup, ABlankGroupConvertsEverything)
{
    const GeoDetailConstPtr detail = makeThreePathedQuads();
    EXPECT_EQ(detail.get(), selected(detail, std::string(), std::nullopt).get());
    EXPECT_EQ(detail.get(), selected(detail, std::string("  "), eGeoSelectionClassPoints).get());
    EXPECT_EQ(detail.get(), selected(detail, std::string("*"), eGeoSelectionClassPrimitives).get());
}

TEST(GeoToUSDGroup, APrimitiveGroupConvertsOnlyItsPrimitivesAtTheirOwnPaths)
{
    const GeoDetailConstPtr detail = makeThreePathedQuads();
    const GeoDetailConstPtr kept = selected(detail, std::string("sel"), std::nullopt);
    ASSERT_TRUE(kept != nullptr);
    EXPECT_EQ(1, kept->primitiveCount());
    EXPECT_EQ(4, kept->pointCount());
    const PXR_NS::UsdStageRefPtr stage = convertedStage(kept);
    ASSERT_TRUE(stage);
    EXPECT_FALSE(stage->GetPrimAtPath(PXR_NS::SdfPath("/geo/a")).IsValid());
    EXPECT_FALSE(stage->GetPrimAtPath(PXR_NS::SdfPath("/geo/c")).IsValid());
    const PXR_NS::UsdGeomMesh mesh(stage->GetPrimAtPath(PXR_NS::SdfPath("/geo/b")));
    ASSERT_TRUE(static_cast<bool>(mesh));
    PXR_NS::VtVec3fArray points;
    ASSERT_TRUE(mesh.GetPointsAttr().Get(&points));
    ASSERT_EQ(4u, points.size());
    EXPECT_EQ(PXR_NS::GfVec3f(5.f, 0.f, 0.f), points[0]);

    const PXR_NS::UsdStageRefPtr both = convertedStage(selected(detail, std::string("0 2"), eGeoSelectionClassPrimitives));
    ASSERT_TRUE(both);
    EXPECT_TRUE(static_cast<bool>(PXR_NS::UsdGeomMesh(both->GetPrimAtPath(PXR_NS::SdfPath("/geo/a")))));
    EXPECT_TRUE(static_cast<bool>(PXR_NS::UsdGeomMesh(both->GetPrimAtPath(PXR_NS::SdfPath("/geo/c")))));
    EXPECT_FALSE(both->GetPrimAtPath(PXR_NS::SdfPath("/geo/b")).IsValid());
}

TEST(GeoToUSDGroup, APrimitiveGroupLeavesOutTheLoosePointsAndUnpathedPrimsKeepTheirNames)
{
    const PXR_NS::UsdStageRefPtr stage = convertedStage(selected(makeMixedUnpathed(), std::string("1"), eGeoSelectionClassPrimitives));
    ASSERT_TRUE(stage);
    const PXR_NS::UsdGeomBasisCurves curves(stage->GetPrimAtPath(PXR_NS::SdfPath("/geo/curves_0")));
    ASSERT_TRUE(static_cast<bool>(curves));
    PXR_NS::VtIntArray counts;
    curves.GetCurveVertexCountsAttr().Get(&counts);
    EXPECT_EQ(PXR_NS::VtIntArray({ 3 }), counts);
    EXPECT_FALSE(stage->GetPrimAtPath(PXR_NS::SdfPath("/geo/mesh_0")).IsValid());
    EXPECT_FALSE(stage->GetPrimAtPath(PXR_NS::SdfPath("/geo/points_0")).IsValid());
}

TEST(GeoToUSDGroup, APointGroupConvertsThePrimitivesItHoldsWholeAndItsLoosePoints)
{
    // The polyline has two of its three points selected: it is left out, and so are those two.
    const PXR_NS::UsdStageRefPtr stage = convertedStage(selected(makeMixedUnpathed(), std::string("0-5 7"), eGeoSelectionClassPoints));
    ASSERT_TRUE(stage);
    const PXR_NS::UsdGeomMesh mesh(stage->GetPrimAtPath(PXR_NS::SdfPath("/geo/mesh_0")));
    ASSERT_TRUE(static_cast<bool>(mesh));
    PXR_NS::VtVec3fArray meshPoints;
    ASSERT_TRUE(mesh.GetPointsAttr().Get(&meshPoints));
    EXPECT_EQ(4u, meshPoints.size());
    EXPECT_FALSE(stage->GetPrimAtPath(PXR_NS::SdfPath("/geo/curves_0")).IsValid());
    const PXR_NS::UsdGeomPoints points(stage->GetPrimAtPath(PXR_NS::SdfPath("/geo/points_0")));
    ASSERT_TRUE(static_cast<bool>(points));
    PXR_NS::VtVec3fArray positions;
    ASSERT_TRUE(points.GetPointsAttr().Get(&positions));
    ASSERT_EQ(1u, positions.size());
    EXPECT_EQ(PXR_NS::GfVec3f(0.f, 0.f, 4.f), positions[0]);
}

TEST(GeoToUSDGroup, AMalformedPatternIsAnError)
{
    const GeoDetailConstPtr detail = makeMixedUnpathed();
    GeoDetailConstPtr out;
    std::string error;
    EXPECT_FALSE(GeoToUSD::selectGeometry(detail, "3-x", std::nullopt, &out, &error));
    EXPECT_FALSE(error.empty());
}

TEST(GeoToUSDGroup, AnEdgePathConvertsThePrimitivesWhoseEdgesItHolds)
{
    const GeoDetailConstPtr kept = selected(makeMixedUnpathed(), std::string("p4-5-6"), std::nullopt);
    ASSERT_TRUE(kept != nullptr);
    EXPECT_EQ(1, kept->primitiveCount());
    EXPECT_EQ(3, kept->pointCount());
}

TEST_F(GeoToSceneTest, TheGroupConvertsOnlyTheSelectedPackedCopies)
{
    buildScatter();
    KnobString* group = knob<KnobString>(_toUSD, kGeoToUSDParamGroup);
    ASSERT_TRUE(group != NULL);
    group->setValue(std::string("0-49"));

    const ScenePayload payload = evaluate(_toUSD);
    SceneQueryPool::Lease lease;
    const PXR_NS::UsdStageRefPtr stage = stageOf(payload, &lease);
    ASSERT_TRUE(stage);
    const PXR_NS::UsdGeomPointInstancer instancer(stage->GetPrimAtPath(PXR_NS::SdfPath("/geo/instancer_0")));
    ASSERT_TRUE(static_cast<bool>(instancer));
    PXR_NS::VtIntArray indices;
    ASSERT_TRUE(instancer.GetProtoIndicesAttr().Get(&indices, PXR_NS::UsdTimeCode::Default()));
    EXPECT_EQ(50u, indices.size());
}

TEST_F(GeoToSceneTest, AMalformedGroupFailsWithAnError)
{
    buildScatter();
    KnobString* group = knob<KnobString>(_toUSD, kGeoToUSDParamGroup);
    ASSERT_TRUE(group != NULL);
    group->setValue(std::string("3-x"));

    ScenePayload payload;
    std::string error;
    EXPECT_NE(EffectInstance::eRenderRoIRetCodeOk,
              _toUSD->getEffectInstance()->evaluateScene(EffectInstance::EvaluateSceneArgs(1., ViewIdx(0)), &payload, &error));
    ASSERT_TRUE(_toUSD->hasPersistentMessage());
    QString message;
    int type = -1;
    _toUSD->getPersistentMessage(&message, &type, false);
    EXPECT_EQ((int)eMessageTypeError, type);
    EXPECT_TRUE(message.contains(QString::fromUtf8("malformed"))) << message.toStdString();
}
