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
#include <memory>
#include <set>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include "Engine/Geo/GeoOpenVDBTools.h"

#include <openvdb/tools/LevelSetSphere.h>

#include "Engine/Geo/GeoOpUtils.h"
#include "Engine/Geo/GeoPacked.h"
#include "Engine/Geo/GeoVDB.h"
#include "Engine/Nodes/Geometry/GeoSdfData.h"
#include "Engine/Nodes/Geometry/GeoSdfFileFormat.h"
#include "Engine/Nodes/Geometry/GeoUsdConvert.h"
#include "Engine/Nodes/Geometry/GeoViewerLayer.h"
#include "Engine/Nodes/Scene/SceneOps.h"
#include "Engine/Nodes/Scene/SceneStage.h"

PXR_NAMESPACE_USING_DIRECTIVE
NATRON_NAMESPACE_USING

namespace {

void
addQuad(GeoDetailBuilder& b,
        double x)
{
    const GeoOffset first = b.appendPoints(4);
    b.setPointPosition(first, x, 0., 0.);
    b.setPointPosition(first + 1, x + 1., 0., 0.);
    b.setPointPosition(first + 2, x + 1., 1., 0.);
    b.setPointPosition(first + 3, x, 1., 0.);
    const GeoOffset corners[4] = { first, first + 1, first + 2, first + 3 };
    b.appendPrimitive(eGeoPrimitivePolygon, corners);
}

// Two quads, /geo/a and /geo/b, with the first point of /geo/a lifted by @p lift.
GeoDetailConstPtr
makeDetail(double lift)
{
    GeoDetailBuilder b;
    addQuad(b, 0.);
    addQuad(b, 5.);
    b.setPointPosition(0, 0., 0., lift);
    GeoAttributeDesc pathDesc;
    pathDesc.name = "path";
    pathDesc.storage = eGeoStorageString;
    GeoAttribute& path = b.addAttribute(eGeoAttribClassPrimitive, pathDesc);
    path.setString(0, "/geo/a");
    path.setString(1, "/geo/b");

    return std::make_shared<const GeoDetail>(b.finish());
}

// A quad at /geo/q from x = 3, and a packed USD primitive overriding /geo/packed, moved to x = 10.
GeoDetailConstPtr
makePackedUsdDetail()
{
    GeoDetailBuilder b;
    addQuad(b, 3.);
    GeoAttributeDesc pathDesc;
    pathDesc.name = "path";
    pathDesc.storage = eGeoStorageString;
    b.addAttribute(eGeoAttribClassPrimitive, pathDesc).setString(0, "/geo/q");
    GeoMatrix4 moved = geoMatrixIdentity();
    moved[3] = 10.;
    const GeoOffset pivot = b.appendPoints(1);
    geoAppendPackedUSD(b, pivot, "/geo/packed", geoMatrixIdentity(), moved, GeoBounds { { 0., 0., 0. }, { 1., 1., 0. } });

    return std::make_shared<const GeoDetail>(b.finish());
}

// A level-set sphere of radius 2 at the origin, as the volume of /geo/vol.
GeoDetailConstPtr
makeLevelSetDetail()
{
    GeoDetailBuilder b;
    geoAppendVDB(b, openvdb::tools::createLevelSetSphere<openvdb::FloatGrid>(2.f, openvdb::Vec3f(0.f, 0.f, 0.f), 0.1f), "surface");
    GeoAttributeDesc pathDesc;
    pathDesc.name = "path";
    pathDesc.storage = eGeoStorageString;
    b.addAttribute(eGeoAttribClassPrimitive, pathDesc).setString(0, "/geo/vol");

    return std::make_shared<const GeoDetail>(b.finish());
}

void
expectBounds(const GeoBounds& b,
             std::array<double, 3> min,
             std::array<double, 3> max)
{
    for (int i = 0; i < 3; ++i) {
        EXPECT_DOUBLE_EQ(b.min[i], min[i]) << "axis " << i;
        EXPECT_DOUBLE_EQ(b.max[i], max[i]) << "axis " << i;
    }
}

class NoticeLog
    : public TfWeakBase {
public:
    explicit NoticeLog(const UsdStageRefPtr& stage)
    {
        _key = TfNotice::Register(TfCreateWeakPtr(this), &NoticeLog::onObjectsChanged, UsdStagePtr(stage));
    }

    ~NoticeLog()
    {
        TfNotice::Revoke(_key);
    }

    void onObjectsChanged(const UsdNotice::ObjectsChanged& notice)
    {
        for (const SdfPath& path : notice.GetResyncedPaths()) {
            resynced.push_back(path);
        }
        for (const SdfPath& path : notice.GetChangedInfoOnlyPaths()) {
            infoOnly.push_back(path);
        }
    }

    bool changedInfo(const SdfPath& path) const
    {
        return std::find(infoOnly.begin(), infoOnly.end(), path) != infoOnly.end();
    }

    std::vector<SdfPath> resynced;
    std::vector<SdfPath> infoOnly;

private:
    TfNotice::Key _key;
};

VtVec3fArray
meshPoints(const UsdStageRefPtr& stage,
           const char* path)
{
    VtVec3fArray points;
    UsdGeomMesh(stage->GetPrimAtPath(SdfPath(path))).GetPointsAttr().Get(&points);

    return points;
}

VtVec3fArray
layerPoints(const SdfLayerHandle& layer,
            const char* path)
{
    const VtValue points = layer->GetField(SdfPath(path), SdfFieldKeys->Default);

    return points.IsHolding<VtVec3fArray>() ? points.UncheckedGet<VtVec3fArray>() : VtVec3fArray();
}

} // namespace

TEST(GeoViewerLayer, ConsumerLayerIsSeparateFromSceneLayers)
{
    std::string error;
    ASSERT_TRUE(GeoLayers::registerPlugin(&error)) << error;
    const std::string key = "geoViewerLayerTest_consumer";
    const std::string consumer = "viewer-test";
    const std::shared_ptr<GeoDetailConstPtr> scene = std::make_shared<GeoDetailConstPtr>(makeDetail(0.));
    const std::shared_ptr<GeoDetailConstPtr> viewed = std::make_shared<GeoDetailConstPtr>(makeDetail(0.));
    GeoLayers::setProvider(key, [scene]() { return *scene; });
    GeoLayers::setProvider(key, [viewed]() { return *viewed; }, consumer);

    const std::string sceneIdentifier = GeoLayers::identifier(key);
    const std::string viewerIdentifier = GeoLayers::identifier(key, std::string(), std::string(), consumer);
    EXPECT_NE(sceneIdentifier, viewerIdentifier);
    EXPECT_FALSE(GeoLayers::isConsumerLayer(sceneIdentifier));
    std::string servedTo;
    EXPECT_TRUE(GeoLayers::isConsumerLayer(viewerIdentifier, &servedTo));
    EXPECT_EQ(servedTo, consumer);

    const SdfLayerRefPtr sceneLayer = SdfLayer::FindOrOpen(sceneIdentifier);
    const SdfLayerRefPtr viewerLayer = SdfLayer::FindOrOpen(viewerIdentifier);
    ASSERT_TRUE(static_cast<bool>(sceneLayer));
    ASSERT_TRUE(static_cast<bool>(viewerLayer));
    EXPECT_NE(get_pointer(sceneLayer), get_pointer(viewerLayer));
    EXPECT_NE(geoLayerConvert(sceneLayer), geoLayerConvert(viewerLayer));
    ASSERT_EQ(layerPoints(sceneLayer, "/geo/a.points").size(), 4u);
    ASSERT_EQ(layerPoints(viewerLayer, "/geo/a.points").size(), 4u);

    // Only the viewer's provider moves; refreshing its layer leaves the scene layer as it was.
    *viewed = makeDetail(3.);
    bool edited = false;
    ASSERT_TRUE(GeoLayers::refresh(viewerIdentifier, &error, &edited)) << error;
    EXPECT_TRUE(edited);
    EXPECT_EQ(layerPoints(viewerLayer, "/geo/a.points")[0], GfVec3f(0.f, 0.f, 3.f));
    EXPECT_EQ(layerPoints(sceneLayer, "/geo/a.points")[0], GfVec3f(0.f, 0.f, 0.f));
    EXPECT_EQ(GeoLayers::currentDetail(key), *scene);
    EXPECT_EQ(GeoLayers::currentDetail(key, consumer), *viewed);

    GeoLayers::removeProvider(key, consumer);
    EXPECT_TRUE(GeoLayers::hasProvider(key));
    EXPECT_FALSE(GeoLayers::hasProvider(key, consumer));
    GeoLayers::removeProvider(key);
}

TEST(GeoViewerLayer, ServesOneStackWhateverTheDetail)
{
    GeoViewerLayer viewer("viewer-test-stack");
    ScenePayload first, second;
    std::string error;
    viewer.serve(makeDetail(0.));
    ASSERT_TRUE(viewer.openLayer(&first, &error)) << error;
    viewer.serve(makeDetail(1.));
    ASSERT_TRUE(viewer.openLayer(&second, &error)) << error;

    ASSERT_EQ(first.getNumLayers(), 1u);
    EXPECT_TRUE(first.isSameStack(second));
    EXPECT_TRUE(GeoLayers::isConsumerLayer(viewer.getIdentifier()));

    SceneStage stage;
    EXPECT_TRUE(stage.sync(first));
    EXPECT_FALSE(stage.sync(second));
}

TEST(GeoViewerLayer, PayloadCarriesTheGeometryInsteadOfLayers)
{
    const std::shared_ptr<GeoViewerLayer> viewer = std::make_shared<GeoViewerLayer>("viewer-test-payload");
    viewer->serve(makeDetail(0.));
    const ScenePayload payload = ScenePayload().withGeometry(viewer);

    EXPECT_FALSE(payload.isEmpty());
    EXPECT_EQ(payload.getNumLayers(), 0u);
    EXPECT_TRUE(payload.getGeometry() == viewer);
    EXPECT_TRUE(payload.isSameStack(ScenePayload().withGeometry(viewer)));
    EXPECT_FALSE(payload.isSameStack(ScenePayload()));
    EXPECT_TRUE(viewer->layerConvert() == nullptr);

    viewer->closeLayer();
    bool edited = true;
    std::string error;
    ASSERT_TRUE(viewer->refreshLayer(&edited, &error)) << error;
    EXPECT_FALSE(edited);
}

TEST(GeoViewerLayer, InPlaceRefreshChangesOnlyPointsWithoutResync)
{
    GeoViewerLayer viewer("viewer-test-refresh");
    ScenePayload payload;
    std::string error;
    viewer.serve(makeDetail(0.));
    ASSERT_TRUE(viewer.openLayer(&payload, &error)) << error;
    SceneStage stage;
    stage.sync(payload);
    const UsdStageRefPtr& usd = stage.getStage();
    ASSERT_EQ(meshPoints(usd, "/geo/a").size(), 4u);
    ASSERT_EQ(meshPoints(usd, "/geo/b").size(), 4u);

    NoticeLog log(usd);
    viewer.serve(makeDetail(2.));
    ASSERT_TRUE(viewer.openLayer(&payload, &error)) << error;
    EXPECT_FALSE(stage.sync(payload));
    bool edited = false;
    ASSERT_TRUE(viewer.refreshLayer(&edited, &error)) << error;

    EXPECT_TRUE(edited);
    EXPECT_TRUE(log.resynced.empty());
    EXPECT_TRUE(log.changedInfo(SdfPath("/geo/a.points")));
    for (const SdfPath& path : log.infoOnly) {
        EXPECT_FALSE(path.HasPrefix(SdfPath("/geo/b"))) << path.GetString();
        EXPECT_TRUE(path.IsPropertyPath()) << path.GetString();
    }
    EXPECT_EQ(meshPoints(usd, "/geo/a")[0], GfVec3f(0.f, 0.f, 2.f));
    EXPECT_EQ(meshPoints(usd, "/geo/b")[0], GfVec3f(5.f, 0.f, 0.f));

    // Serving the detail the layer already holds edits nothing.
    log.infoOnly.clear();
    ASSERT_TRUE(viewer.refreshLayer(&edited, &error)) << error;
    EXPECT_FALSE(edited);
    EXPECT_TRUE(log.infoOnly.empty());
}

TEST(GeoViewerLayer, TimeVaryingUpstreamUpdatesTheCopyEachFrame)
{
    GeoViewerLayer viewer("viewer-test-frames");
    ScenePayload payload;
    std::string error;
    viewer.serve(makeDetail(0.));
    ASSERT_TRUE(viewer.openLayer(&payload, &error)) << error;
    SceneStage stage;
    stage.sync(payload);
    const UsdStageRefPtr& usd = stage.getStage();
    const std::string identifier = viewer.getIdentifier();
    const SdfLayerHandle layer = SdfLayer::Find(identifier);
    ASSERT_TRUE(static_cast<bool>(layer));
    ASSERT_EQ(meshPoints(usd, "/geo/a").size(), 4u);

    NoticeLog log(usd);
    for (int frame = 1; frame <= 5; ++frame) {
        // The upstream evaluated at this frame.
        viewer.serve(makeDetail(double(frame)));
        ASSERT_TRUE(viewer.openLayer(&payload, &error)) << error;
        EXPECT_FALSE(stage.sync(payload)) << "frame " << frame;
        bool edited = false;
        ASSERT_TRUE(viewer.refreshLayer(&edited, &error)) << error;
        EXPECT_TRUE(edited) << "frame " << frame;
        EXPECT_EQ(meshPoints(usd, "/geo/a")[0], GfVec3f(0.f, 0.f, float(frame))) << "frame " << frame;
        EXPECT_EQ(get_pointer(SdfLayer::Find(identifier)), get_pointer(layer));
    }
    EXPECT_TRUE(log.resynced.empty());
}

namespace {

GeoViewerLayer::Template
makeTemplate(const GeoDetailConstPtr& detail,
             U64 hash)
{
    GeoViewerLayer::Template entry;
    entry.detail = detail;
    entry.hash = hash;

    return entry;
}

} // namespace

TEST(GeoViewerLayer, FramesShowTheirOwnTemplate)
{
    GeoViewerLayer viewer("viewer-test-template");
    const GeoDetailConstPtr first = makeDetail(1.), second = makeDetail(2.), third = makeDetail(3.);
    const GeoDetailConstPtr templateA = makeDetail(10.), templateB = makeDetail(20.);
    EXPECT_FALSE(viewer.getTemplate().has_value());

    viewer.serveFrame(first, 1, false, NodeWPtr(), 0, makeTemplate(templateA, 7));
    // The first frame held is served at once, with its template.
    ASSERT_TRUE(viewer.getTemplate().has_value());
    EXPECT_EQ(viewer.getTemplate()->detail, templateA);
    EXPECT_TRUE(viewer.showFrame(1));

    // Playback holds frames ahead; the template waits with its frame and never lags it.
    viewer.serveFrame(second, 2, true, NodeWPtr(), 0, makeTemplate(templateB, 8));
    viewer.serveFrame(third, 3, true);
    ASSERT_TRUE(viewer.getTemplate().has_value());
    EXPECT_EQ(viewer.getTemplate()->detail, templateA);
    EXPECT_TRUE(viewer.showFrame(2));
    EXPECT_EQ(viewer.getDetail(), second);
    ASSERT_TRUE(viewer.getTemplate().has_value());
    EXPECT_EQ(viewer.getTemplate()->detail, templateB);
    EXPECT_EQ(viewer.getTemplate()->hash, U64(8));
    EXPECT_TRUE(viewer.showFrame(3));
    EXPECT_EQ(viewer.getDetail(), third);
    EXPECT_FALSE(viewer.getTemplate().has_value());
}

TEST(GeoViewerLayer, TemplateChangeAloneIsAChange)
{
    GeoViewerLayer viewer("viewer-test-template-change");
    const GeoDetailConstPtr detail = makeDetail(1.);
    viewer.serveFrame(detail, 1, false, NodeWPtr(), 0, makeTemplate(makeDetail(10.), 1));
    EXPECT_TRUE(viewer.showFrame(1));
    viewer.serveFrame(detail, 1, false, NodeWPtr(), 0, makeTemplate(makeDetail(11.), 2));
    EXPECT_TRUE(viewer.showFrame(1));
    viewer.serveFrame(detail, 1, false);
    EXPECT_TRUE(viewer.showFrame(1));
    EXPECT_FALSE(viewer.getTemplate().has_value());
}

TEST(GeoViewerLayer, NonSequentialServeDropsTheHeldTemplate)
{
    GeoViewerLayer viewer("viewer-test-template-drop");
    const GeoDetailConstPtr first = makeDetail(1.), second = makeDetail(2.), third = makeDetail(3.);
    const GeoDetailConstPtr templateA = makeDetail(10.), templateB = makeDetail(20.);
    viewer.serveFrame(first, 1, false, NodeWPtr(), 0, makeTemplate(templateA, 1));
    EXPECT_TRUE(viewer.showFrame(1));
    viewer.serveFrame(second, 2, true, NodeWPtr(), 0, makeTemplate(templateA, 1));
    // An edit outside playback outdates the frame held ahead, with the template held for it.
    viewer.serveFrame(third, 5, false, NodeWPtr(), 0, makeTemplate(templateB, 2));
    EXPECT_FALSE(viewer.showFrame(2));
    ASSERT_TRUE(viewer.getTemplate().has_value());
    EXPECT_EQ(viewer.getTemplate()->detail, templateA);
    EXPECT_TRUE(viewer.showFrame(5));
    ASSERT_TRUE(viewer.getTemplate().has_value());
    EXPECT_EQ(viewer.getTemplate()->detail, templateB);
}

TEST(GeoViewerLayer, PlayedFramesWaitForTheTimeline)
{
    GeoViewerLayer viewer("viewer-test-held");
    const GeoDetailConstPtr first = makeDetail(1.), second = makeDetail(2.), third = makeDetail(3.);
    ScenePayload payload;
    std::string error;
    viewer.serveFrame(first, 1, false);
    // The first detail held is served at once, before any frame is shown.
    EXPECT_EQ(viewer.getDetail(), first);
    ASSERT_TRUE(viewer.openLayer(&payload, &error)) << error;
    int frame = 0;
    EXPECT_FALSE(viewer.getServedFrame(&frame));
    EXPECT_TRUE(viewer.showFrame(1));
    EXPECT_FALSE(viewer.showFrame(1));

    SceneStage stage;
    stage.sync(payload);
    const UsdStageRefPtr& usd = stage.getStage();
    NoticeLog log(usd);

    // Playback evaluates frames ahead: they change nothing until the timeline reaches them.
    viewer.serveFrame(second, 2, true);
    viewer.serveFrame(third, 3, true);
    EXPECT_EQ(viewer.getDetail(), first);
    EXPECT_FALSE(viewer.showFrame(4));
    EXPECT_TRUE(viewer.showFrame(2));
    EXPECT_EQ(viewer.getDetail(), second);
    bool edited = false;
    ASSERT_TRUE(viewer.refreshLayer(&edited, &error)) << error;
    EXPECT_TRUE(edited);
    EXPECT_EQ(meshPoints(usd, "/geo/a")[0], GfVec3f(0.f, 0.f, 2.f));
    ASSERT_TRUE(viewer.getServedFrame(&frame));
    EXPECT_EQ(frame, 2);
    EXPECT_TRUE(log.resynced.empty());

    // An evaluation outside playback drops the frames held before it.
    viewer.serveFrame(first, 5, false);
    EXPECT_FALSE(viewer.showFrame(3));
    EXPECT_TRUE(viewer.showFrame(5));
    EXPECT_EQ(viewer.getDetail(), first);
}

TEST(GeoViewerLayer, ReadingTheDetailReportsItsFrame)
{
    GeoViewerLayer viewer("viewer-test-read");
    const GeoDetailConstPtr first = makeDetail(1.), second = makeDetail(2.);
    viewer.serveFrame(first, 1, false);
    int frame = 0;
    EXPECT_EQ(viewer.readDetail(), first);
    EXPECT_FALSE(viewer.getServedFrame(&frame));

    viewer.serveFrame(second, 2, true);
    EXPECT_TRUE(viewer.showFrame(2));
    EXPECT_FALSE(viewer.getServedFrame(&frame));
    EXPECT_EQ(viewer.readDetail(), second);
    ASSERT_TRUE(viewer.getServedFrame(&frame));
    EXPECT_EQ(frame, 2);
}

TEST(GeoViewerLayer, LoopedPlaybackKeepsTheFramesPastTheWrap)
{
    GeoViewerLayer viewer("viewer-test-wrap");
    const GeoDetailConstPtr d58 = makeDetail(58.), d59 = makeDetail(59.), d60 = makeDetail(60.), d1 = makeDetail(1.), d2 = makeDetail(2.);
    viewer.serveFrame(d58, 58, false);
    EXPECT_TRUE(viewer.showFrame(58));
    viewer.serveFrame(d59, 59, true);
    viewer.serveFrame(d60, 60, true);
    viewer.serveFrame(d1, 1, true);
    EXPECT_TRUE(viewer.showFrame(59));
    viewer.serveFrame(d2, 2, true);
    EXPECT_TRUE(viewer.showFrame(60));
    EXPECT_EQ(viewer.getDetail(), d60);
    EXPECT_TRUE(viewer.showFrame(1));
    EXPECT_EQ(viewer.getDetail(), d1);
    EXPECT_TRUE(viewer.showFrame(2));
    EXPECT_EQ(viewer.getDetail(), d2);

    // A frame passed before the wrap is let go of all the same.
    viewer.serveFrame(d58, 3, true);
    viewer.serveFrame(d59, 4, true);
    EXPECT_TRUE(viewer.showFrame(4));
    EXPECT_FALSE(viewer.showFrame(3));
}

TEST(GeoViewerLayer, PicksMapPrimsToPrimitiveNumbers)
{
    GeoViewerLayer viewer("viewer-test-pick");
    ScenePayload payload;
    std::string error;
    viewer.serve(makeDetail(0.));
    ASSERT_TRUE(viewer.openLayer(&payload, &error)) << error;
    const std::shared_ptr<const GeoUsdConvert> convert = viewer.layerConvert();
    ASSERT_TRUE(convert != nullptr);

    GeoViewerLayer::Pick pick;
    ASSERT_TRUE(GeoViewerLayer::pickPrimitives(*convert, "/geo/b", &pick));
    EXPECT_EQ(pick.primPath, "/geo/b");
    EXPECT_EQ(pick.primitives, std::vector<GeoIndex>({ 1 }));
    ASSERT_TRUE(GeoViewerLayer::pickPrimitives(*convert, "/geo/a.points", &pick));
    EXPECT_EQ(pick.primPath, "/geo/a");
    EXPECT_EQ(pick.primitives, std::vector<GeoIndex>({ 0 }));
    EXPECT_FALSE(GeoViewerLayer::pickPrimitives(*convert, "/elsewhere", &pick));
}

// Hydra numbers a mesh's edges face by face, edge k of a face running from its k-th corner to the
// next; a picked edge maps to its two point numbers, back to the same Hydra edges for the
// highlight, and to a pattern that selects the same edges.
TEST(GeoViewerLayer, EdgeHitsMapToPointPairsHighlightsAndAPattern)
{
    GeoViewerLayer viewer("viewer-test-pick-edges");
    ScenePayload payload;
    std::string error;
    const GeoDetailConstPtr detail = makeDetail(0.);
    viewer.serve(detail);
    ASSERT_TRUE(viewer.openLayer(&payload, &error)) << error;
    const std::shared_ptr<const GeoUsdConvert> convert = viewer.layerConvert();
    ASSERT_TRUE(convert != nullptr);

    std::vector<GeoViewerLayer::ComponentHit> hits(5);
    hits[0].primPath = "/geo/b";
    hits[0].index = 1;
    hits[1].primPath = "/geo/b";
    hits[1].index = 3;
    hits[2].primPath = "/geo/a";
    hits[2].index = 0;
    hits[3].primPath = "/geo/a";
    hits[3].index = 4;
    hits[4].primPath = "/elsewhere";
    hits[4].index = 0;

    GeoComponentSelection first;
    first.type = eGeoComponentEdges;
    GeoViewerLayer::mapComponentHits(*convert, hits, true, &first);
    EXPECT_EQ(first.edges, std::vector<GeoEdge>({ GeoEdge(5, 6) }));
    EXPECT_TRUE(first.elements.empty());

    GeoComponentSelection all;
    all.type = eGeoComponentEdges;
    GeoViewerLayer::mapComponentHits(*convert, hits, false, &all);
    EXPECT_EQ(all.edges, std::vector<GeoEdge>({ GeoEdge(0, 1), GeoEdge(4, 7), GeoEdge(5, 6) }));

    const std::vector<std::pair<std::string, std::vector<int>>> highlights = GeoViewerLayer::componentHighlights(*convert, all);
    const std::vector<std::pair<std::string, std::vector<int>>> expected = { { "/geo/a", { 0 } }, { "/geo/b", { 1, 3 } } };
    EXPECT_EQ(highlights, expected);

    const std::string pattern = geoEncodeEdgePattern(*detail, all.edges, true);
    std::set<GeoEdge> selected;
    ASSERT_TRUE(geoSelectEdges(*detail, pattern, &selected, &error)) << pattern << ": " << error;
    EXPECT_EQ(std::vector<GeoEdge>(selected.begin(), selected.end()), all.edges) << pattern;
}

TEST(GeoViewerLayer, PrimBoundsCoverThePartitionsAtAndBelowAPrim)
{
    GeoViewerLayer viewer("viewer-test-bounds");
    ScenePayload payload;
    std::string error;
    viewer.serve(makeDetail(2.));
    ASSERT_TRUE(viewer.openLayer(&payload, &error)) << error;
    const std::shared_ptr<const GeoUsdConvert> convert = viewer.layerConvert();
    ASSERT_TRUE(convert != nullptr);

    GeoBounds bounds;
    ASSERT_TRUE(GeoViewerLayer::primBounds(*convert, "/geo/a", &bounds));
    expectBounds(bounds, { 0., 0., 0. }, { 1., 1., 2. });
    ASSERT_TRUE(GeoViewerLayer::primBounds(*convert, "/geo/b", &bounds));
    expectBounds(bounds, { 5., 0., 0. }, { 6., 1., 0. });
    // A property path maps to the partition that holds it, a parent to every partition below it.
    ASSERT_TRUE(GeoViewerLayer::primBounds(*convert, "/geo/a.points", &bounds));
    expectBounds(bounds, { 0., 0., 0. }, { 1., 1., 2. });
    ASSERT_TRUE(GeoViewerLayer::primBounds(*convert, "/geo", &bounds));
    expectBounds(bounds, { 0., 0., 0. }, { 6., 1., 2. });
    EXPECT_FALSE(GeoViewerLayer::primBounds(*convert, "/elsewhere", &bounds));
    EXPECT_FALSE(GeoViewerLayer::primBounds(*convert, "", &bounds));
}

TEST(GeoViewerLayer, PrimBoundsTakeAPackedUsdOverrideOnlyAtItsOwnPath)
{
    GeoViewerLayer viewer("viewer-test-override-bounds");
    ScenePayload payload;
    std::string error;
    viewer.serve(makePackedUsdDetail());
    ASSERT_TRUE(viewer.openLayer(&payload, &error)) << error;
    const std::shared_ptr<const GeoUsdConvert> convert = viewer.layerConvert();
    ASSERT_TRUE(convert != nullptr);

    GeoBounds bounds;
    ASSERT_TRUE(GeoViewerLayer::primBounds(*convert, "/geo", &bounds));
    expectBounds(bounds, { 3., 0., 0. }, { 4., 1., 0. });
    ASSERT_TRUE(GeoViewerLayer::primBounds(*convert, "/geo/packed", &bounds));
    expectBounds(bounds, { 10., 0., 0. }, { 11., 1., 0. });
}

TEST(GeoViewerLayer, PartitionBoundsMatchPrimBoundsForOnePartition)
{
    GeoViewerLayer viewer("viewer-test-partition-bounds");
    ScenePayload payload;
    std::string error;
    viewer.serve(makePackedUsdDetail());
    ASSERT_TRUE(viewer.openLayer(&payload, &error)) << error;
    const std::shared_ptr<const GeoUsdConvert> convert = viewer.layerConvert();
    ASSERT_TRUE(convert != nullptr);

    bool sawOverride = false;
    ASSERT_EQ(convert->partitionCount(), 2u);
    for (std::size_t partition = 0; partition < convert->partitionCount(); ++partition) {
        sawOverride = sawOverride || (convert->partitionKind(partition) == eGeoUsdPrimOverride);
        const std::string path = convert->partitionPath(partition).GetString();
        GeoBounds byPartition, byPrim;
        ASSERT_TRUE(GeoViewerLayer::partitionBounds(*convert, partition, &byPartition)) << path;
        ASSERT_TRUE(GeoViewerLayer::primBounds(*convert, path, &byPrim)) << path;
        expectBounds(byPartition, byPrim.min, byPrim.max);
    }
    EXPECT_TRUE(sawOverride);
    GeoBounds bounds;
    EXPECT_FALSE(GeoViewerLayer::partitionBounds(*convert, convert->partitionCount(), &bounds));
}

TEST(GeoViewerLayer, PrimBoundsOfAVolumeCoverItsGrid)
{
    const GeoDetailConstPtr detail = makeLevelSetDetail();
    const GeoUsdConvert convert(detail, GeoUsdConvertOptions());
    const GeoBounds grid = geoVDBBounds(*detail, GeoOffset(0));
    ASSERT_GT(grid.max[0] - grid.min[0], 3.);

    bool sawVolume = false;
    for (std::size_t partition = 0; partition < convert.partitionCount(); ++partition) {
        if (convert.partitionKind(partition) != eGeoUsdPrimVolume) {
            continue;
        }
        sawVolume = true;
        GeoBounds byPartition, byPrim;
        ASSERT_TRUE(GeoViewerLayer::partitionBounds(convert, partition, &byPartition));
        expectBounds(byPartition, grid.min, grid.max);
        ASSERT_TRUE(GeoViewerLayer::primBounds(convert, convert.partitionPath(partition).GetString(), &byPrim));
        expectBounds(byPrim, grid.min, grid.max);
    }
    EXPECT_TRUE(sawVolume);
}
