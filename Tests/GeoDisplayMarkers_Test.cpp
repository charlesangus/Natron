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
#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <iostream>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include <gtest/gtest.h>

#include "Engine/Geo/GeoOpenVDBTools.h"
#include "Engine/Geo/GeoPacked.h"

#pragma push_macro("foreach")
#pragma push_macro("emit")
#undef foreach
#undef emit
#include <openvdb/tools/LevelSetSphere.h>
#pragma pop_macro("emit")
#pragma pop_macro("foreach")

#include <QImage>
#include <QPainter>
#include <QTemporaryDir>

#include "Engine/Geo/GeoVDB.h"
#include "Engine/Geo/GeoVDBConvert.h"
#include "Engine/Geo/GeoVDBDisplayMesh.h"
#include "Engine/GeoDetail.h"
#include "Engine/Nodes/Geometry/GeoSceneIndex.h"
#include "Engine/Nodes/Geometry/GeoSdfFileFormat.h"
#include "Engine/Nodes/Geometry/GeoUsdConvert.h"
#include "Engine/Nodes/Geometry/GeoViewerLayer.h"
#include "Engine/Nodes/Geometry/VDBCombine.h"
#include "Engine/Nodes/Scene/SceneStage.h"
#include "Engine/ViewerMarkers.h"
#include "Gui/GeoDisplay.h"
#include "Gui/SceneGuides.h"
#include "Tests/Scene/GeoSceneIndexFixtures.h"

#include <pxr/imaging/hd/instancedBySchema.h>
#include <pxr/imaging/hd/mergingSceneIndex.h>
#include <pxr/imaging/hd/meshSchema.h>
#include <pxr/imaging/hd/meshTopologySchema.h>
#include <pxr/imaging/hd/primOriginSchema.h>
#include <pxr/imaging/hd/primvarSchema.h>
#include <pxr/imaging/hd/primvarsSchema.h>
#include <pxr/imaging/hd/retainedSceneIndex.h>
#include <pxr/imaging/hd/sceneIndexObserver.h>
#include <pxr/imaging/hd/tokens.h>
#include <pxr/imaging/hd/volumeFieldBindingSchema.h>
#include <pxr/imaging/hd/volumeFieldSchema.h>
#include <pxr/imaging/hd/xformSchema.h>
#include <pxr/usd/sdf/assetPath.h>
#include <pxr/usd/sdf/path.h>
#include <pxr/usd/usd/stage.h>
#include <pxr/usd/usdGeom/xform.h>
#include <pxr/usd/usdGeom/xformCache.h>
#include <pxr/usd/usdVol/openVDBAsset.h>
#include <pxr/usd/usdVol/volume.h>

NATRON_NAMESPACE_USING

namespace {

// One quad, its points numbered 0 to 3.
GeoDetailConstPtr
makeQuad()
{
    GeoDetailBuilder b;
    const GeoOffset first = b.appendPoints(4);
    b.setPointPosition(first, 0., 0., 0.);
    b.setPointPosition(first + 1, 1., 0., 0.);
    b.setPointPosition(first + 2, 1., 1., 0.);
    b.setPointPosition(first + 3, 0., 1., 0.);
    const GeoOffset corners[4] = { first, first + 1, first + 2, first + 3 };
    b.appendPrimitive(eGeoPrimitivePolygon, corners);

    return std::make_shared<const GeoDetail>(b.finish());
}

// A level-set sphere of radius @p radius at the origin, as the volume of /geo/vol.
GeoDetailConstPtr
makeLevelSet(float radius = 1.f)
{
    GeoDetailBuilder b;
    geoAppendVDB(b, openvdb::tools::createLevelSetSphere<openvdb::FloatGrid>(radius, openvdb::Vec3f(0.f, 0.f, 0.f), 0.1f), "surface");
    GeoAttributeDesc pathDesc;
    pathDesc.name = "path";
    pathDesc.storage = eGeoStorageString;
    b.addAttribute(eGeoAttribClassPrimitive, pathDesc).setString(0, "/geo/vol");

    return std::make_shared<const GeoDetail>(b.finish());
}

// A fog cube of 4 voxels a side, 0.25 apart, centred near (2.875, -0.125, -0.125), as the volume
// of @p path.
GeoDetailConstPtr
makeFog(const std::string& path = "/geo/fog")
{
    geoInitializeOpenVDB();
    openvdb::FloatGrid::Ptr grid = openvdb::FloatGrid::create(0.f);
    grid->setTransform(openvdb::math::Transform::createLinearTransform(0.25));
    grid->transform().postTranslate(openvdb::Vec3d(3., 0., 0.));
    grid->tree().fill(openvdb::CoordBBox(openvdb::Coord(-2), openvdb::Coord(1)), 1.f, true);
    grid->setGridClass(openvdb::GRID_FOG_VOLUME);
    GeoDetailBuilder b;
    geoAppendVDB(b, grid, "density");
    GeoAttributeDesc pathDesc;
    pathDesc.name = "path";
    pathDesc.storage = eGeoStorageString;
    b.addAttribute(eGeoAttribClassPrimitive, pathDesc).setString(0, path);

    return std::make_shared<const GeoDetail>(b.finish());
}

// Three packed copies of makeFog(), moved 2 apart along x, so centred near x = 2.875, 4.875 and
// 6.875.
GeoDetailConstPtr
makeFogCopies()
{
    const GeoDetailConstPtr fog = makeFog();
    GeoDetailBuilder b;
    for (int i = 0; i < 3; ++i) {
        const double x = 2. * double(i);
        const GeoOffset pivot = b.appendPoints(1);
        b.setPointPosition(pivot, x, 0., 0.);
        GeoMatrix4 move = geoMatrixIdentity();
        move[3] = x;
        geoAppendPackedGeometry(b, pivot, fog, move);
    }

    return std::make_shared<const GeoDetail>(b.finish());
}

// Two packed copies of makeFogCopies(), moved 3 apart along y: six fog cubes centred near
// x = 2.875, 4.875 and 6.875 and y = -0.125 and 2.875.
GeoDetailConstPtr
makeFogCopiesOfCopies()
{
    const GeoDetailConstPtr copies = makeFogCopies();
    GeoDetailBuilder b;
    for (int j = 0; j < 2; ++j) {
        const double y = 3. * double(j);
        const GeoOffset pivot = b.appendPoints(1);
        b.setPointPosition(pivot, 0., y, 0.);
        GeoMatrix4 move = geoMatrixIdentity();
        move[7] = y;
        geoAppendPackedGeometry(b, pivot, copies, move);
    }

    return std::make_shared<const GeoDetail>(b.finish());
}

// Three packed copies of makeLevelSet(), moved 2 apart along x, so centred at x = 0, 2 and 4.
GeoDetailConstPtr
makeLevelSetCopies()
{
    const GeoDetailConstPtr levelSet = makeLevelSet();
    GeoDetailBuilder b;
    for (int i = 0; i < 3; ++i) {
        const double x = 2. * double(i);
        const GeoOffset pivot = b.appendPoints(1);
        b.setPointPosition(pivot, x, 0., 0.);
        GeoMatrix4 move = geoMatrixIdentity();
        move[3] = x;
        geoAppendPackedGeometry(b, pivot, levelSet, move);
    }

    return std::make_shared<const GeoDetail>(b.finish());
}

// @p n by @p n points @p spacing apart on the z = 0 plane, point i * n + j at (j, i) * spacing.
GeoDetailConstPtr
makeGrid(int n,
         double spacing = 1.)
{
    GeoDetailBuilder b;
    const GeoOffset first = b.appendPoints(GeoIndex(n) * n);
    for (int i = 0; i < n; ++i) {
        for (int j = 0; j < n; ++j) {
            b.setPointPosition(first + GeoOffset(i) * n + j, j * spacing, i * spacing, 0.);
        }
    }

    return std::make_shared<const GeoDetail>(b.finish());
}

// A view of @p size by @p size pixels looking down on the square from (0, 0) to (extent, extent).
struct TopView {
    double m[16] = {};
    int size = 0;

    TopView(double extent,
            int size)
        : size(size)
    {
        m[0] = 2. / extent;
        m[5] = 2. / extent;
        m[10] = 1.;
        m[12] = -1.;
        m[13] = -1.;
        m[15] = 1.;
    }

    // How many of the grid's points land within the pointer's reach of (px, py). Labels are painted
    // only in view; marker guides also keep points just past the view's edge.
    int nearCount(int n,
                  double px,
                  double py,
                  bool inViewOnly) const
    {
        int count = 0;
        for (int i = 0; i < n; ++i) {
            for (int j = 0; j < n; ++j) {
                const double x = j * m[0] + m[12];
                const double y = i * m[5] + m[13];
                if (inViewOnly && ((x < -1.) || (x > 1.) || (y < -1.) || (y > 1.))) {
                    continue;
                }
                const double dx = (x + 1.) * 0.5 * size - px;
                const double dy = (1. - y) * 0.5 * size - py;
                count += (dx * dx + dy * dy <= kViewerMarkerNearPointerRadius * kViewerMarkerNearPointerRadius) ? 1 : 0;
            }
        }

        return count;
    }
};

class GeoDisplayMarkersTest
    : public ::testing::Test {
protected:
    virtual void SetUp() OVERRIDE
    {
        std::string error;
        ASSERT_TRUE(GeoLayers::registerPlugin(&error)) << error;
    }

    void serve(const GeoDetailConstPtr& detail)
    {
        _layer->serve(detail);
        _payload = ScenePayload().withGeometry(_layer);
    }

    // Serves @p detail as the viewer does, evaluated from @p node at @p frame.
    void serveFrom(const GeoDetailConstPtr& detail,
                   const NodePtr& node,
                   int frame)
    {
        _layer->serveFrame(detail, frame, false, node);
        _layer->showFrame(frame);
        _payload = ScenePayload().withGeometry(_layer);
    }

    // The overlay path of the one volume shown, empty with none.
    PXR_NS::SdfPath surfacePath(const GeoSceneIndexRefPtr& index) const
    {
        const std::shared_ptr<const GeoUsdConvert> convert = _display.componentConvert();
        if (!convert) {
            return PXR_NS::SdfPath();
        }
        for (std::size_t partition = 0; partition < convert->partitionCount(); ++partition) {
            if (convert->partitionKind(partition) == eGeoUsdPrimVolume) {
                return index->indexPath(convert->partitionPath(partition));
            }
        }

        return PXR_NS::SdfPath();
    }

    // What a view's sync does: stages the display's layer over the geometry, lets it read ahead
    // what its edit needs, edits it and then lets it release what the edit replaced.
    void sync()
    {
        std::string error;
        _stage.sync(_display.stagedPayload(_payload, &error));
        ASSERT_TRUE(error.empty()) << error;
        _display.prepareSharedEdits(_stage);
        _display.editStage(_stage, nullptr);
        _display.finishEdits();
    }

    GeoGuideSummary guide(const std::string& name) const
    {
        const std::map<std::string, GeoGuideSummary> summary = _display.getGuideSummary();
        const std::map<std::string, GeoGuideSummary>::const_iterator it = summary.find(name);

        return (it == summary.end()) ? GeoGuideSummary() : it->second;
    }

    // Syncs until the meshing thread has landed every isosurface the detail asks for.
    bool syncUntilSurfacesLand()
    {
        for (int attempt = 0; attempt < 3000; ++attempt) {
            sync();
            if ((_display.getSdfPendingCount() == 0) && (_display.getSdfSurfaceCount() > 0)) {
                return true;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }

        return false;
    }

    bool hasGuide(const std::string& name) const
    {
        return _display.getGuideSummary().count(name) != 0;
    }

    int paint(const TopView& view,
              GeoLabelPaint* labels = nullptr)
    {
        QImage image(16, 16, QImage::Format_ARGB32_Premultiplied);
        QPainter painter(&image);

        return _display.paintLabels(painter, view.m, view.size, view.size, labels);
    }

    std::shared_ptr<GeoViewerLayer> _layer = std::make_shared<GeoViewerLayer>("geo-display-markers-test");
    ScenePayload _payload;
    SceneStage _stage;
    GeoDisplay _display;
};

// @p source with a point scale added, which no guide is drawn from.
GeoDetailConstPtr
withPscale(const GeoDetailConstPtr& source)
{
    GeoDetailBuilder b { GeoDetail(*source) };
    GeoAttributeDesc desc;
    desc.name = "pscale";
    GeoAttribute& pscale = b.addAttribute(eGeoAttribClassPoint, desc);
    for (GeoIndex i = 0; i < source->pointCount(); ++i) {
        pscale.set<float>(std::size_t(source->pointMap().offsetFromIndex(i)), 0.5f);
    }

    return std::make_shared<const GeoDetail>(b.finish());
}

// @p source with its first point moved.
GeoDetailConstPtr
withFirstPointMoved(const GeoDetailConstPtr& source)
{
    GeoDetailBuilder b { GeoDetail(*source) };
    b.setPointPosition(0, 0.5, -0.5, 0.);

    return std::make_shared<const GeoDetail>(b.finish());
}

// Shows every guide drawn from the geometry alone.
GeoDisplayOptions
allGeometryGuides()
{
    GeoDisplayOptions options;
    ViewerMarkerSettings& displayed = options.markers.categories[eViewerMarkerCategoryDisplayed];
    for (ViewerMarkerEnum marker : { eViewerMarkerPointMarkers, eViewerMarkerVertexMarkers, eViewerMarkerPrimitiveNormals, eViewerMarkerHulls,
                                     eViewerMarkerTintBackfaces }) {
        displayed.shown[marker] = true;
    }

    return options;
}

class NoticeCounter
    : public PXR_NS::HdSceneIndexObserver {
public:
    void PrimsAdded(const PXR_NS::HdSceneIndexBase& /*sender*/,
                    const AddedPrimEntries& entries) override
    {
        notices += int(entries.size());
    }

    void PrimsRemoved(const PXR_NS::HdSceneIndexBase& /*sender*/,
                      const RemovedPrimEntries& entries) override
    {
        notices += int(entries.size());
    }

    void PrimsDirtied(const PXR_NS::HdSceneIndexBase& /*sender*/,
                      const DirtiedPrimEntries& entries) override
    {
        notices += int(entries.size());
    }

    void PrimsRenamed(const PXR_NS::HdSceneIndexBase& /*sender*/,
                      const RenamedPrimEntries& entries) override
    {
        notices += int(entries.size());
    }

    int notices = 0;
};

// Every notice a scene index sends about one path, in order: "removed", or "added <type>".
class PathNotices
    : public PXR_NS::HdSceneIndexObserver {
public:
    explicit PathNotices(const PXR_NS::SdfPath& path)
        : path(path)
    {
    }

    void PrimsAdded(const PXR_NS::HdSceneIndexBase& /*sender*/,
                    const AddedPrimEntries& entries) override
    {
        for (const AddedPrimEntry& entry : entries) {
            if (entry.primPath == path) {
                notices.push_back("added " + entry.primType.GetString());
            }
        }
    }

    void PrimsRemoved(const PXR_NS::HdSceneIndexBase& /*sender*/,
                      const RemovedPrimEntries& entries) override
    {
        for (const RemovedPrimEntry& entry : entries) {
            if (path.HasPrefix(entry.primPath)) {
                notices.push_back("removed");
            }
        }
    }

    void PrimsDirtied(const PXR_NS::HdSceneIndexBase& /*sender*/,
                      const DirtiedPrimEntries& /*entries*/) override
    {
    }

    void PrimsRenamed(const PXR_NS::HdSceneIndexBase& /*sender*/,
                      const RenamedPrimEntries& /*entries*/) override
    {
    }

    const PXR_NS::SdfPath path;
    std::vector<std::string> notices;
};

GeoComponentSelection
pointsSelection(const std::vector<GeoIndex>& points)
{
    GeoComponentSelection selection;
    selection.type = eGeoComponentPoints;
    selection.elements = points;
    selection.normalize();

    return selection;
}

} // namespace

TEST_F(GeoDisplayMarkersTest, SelectedCategoryOwnSizeSplitsTheVertexMarkers)
{
    serve(makeQuad());
    GeoDisplayOptions options;
    ViewerMarkerSettings& displayed = options.markers.categories[eViewerMarkerCategoryDisplayed];
    displayed.shown[eViewerMarkerVertexMarkers] = true;
    displayed.pointSize = 1.;
    options.markers.categories[eViewerMarkerCategorySelected] = displayed;
    options.markers.categories[eViewerMarkerCategorySelected].pointSize = 2.;
    _display.setOptions(options);
    _display.setComponentState(eGeoComponentPoints, pointsSelection({ 0, 1 }));
    sync();

    // Taking the Displayed settings, the selected points' vertices share the one guide.
    EXPECT_EQ(guide("VertexMarkers").count, 4);
    EXPECT_FALSE(hasGuide("VertexMarkersSelected"));

    options.markers.useDisplayed[eViewerMarkerCategorySelected] = false;
    ASSERT_TRUE(_display.setOptions(options));
    sync();
    const GeoGuideSummary rest = guide("VertexMarkers");
    const GeoGuideSummary picked = guide("VertexMarkersSelected");
    EXPECT_EQ(rest.count, 2);
    EXPECT_EQ(picked.count, 2);
    ASSERT_GT(rest.width, 0.f);
    EXPECT_FLOAT_EQ(picked.width, rest.width * 2.f);
    // Picking points marks every point in the one guide, whatever the categories.
    EXPECT_EQ(guide("PointMarkers").count, 4);
    EXPECT_FALSE(hasGuide("PointMarkersSelected"));

    // Clearing the pick puts every vertex back in the Displayed guide.
    _display.setComponentState(eGeoComponentPoints, GeoComponentSelection());
    sync();
    EXPECT_EQ(guide("VertexMarkers").count, 4);
    EXPECT_FALSE(hasGuide("VertexMarkersSelected"));
}

TEST_F(GeoDisplayMarkersTest, SelectedCategoryOwnSizeSplitsThePointMarkers)
{
    serve(makeQuad());
    GeoDisplayOptions options;
    ViewerMarkerSettings& displayed = options.markers.categories[eViewerMarkerCategoryDisplayed];
    displayed.shown[eViewerMarkerPointMarkers] = true;
    ViewerMarkerSettings& selected = options.markers.categories[eViewerMarkerCategorySelected];
    selected = displayed;
    selected.pointSize = 2.;
    options.markers.useDisplayed[eViewerMarkerCategorySelected] = false;
    _display.setOptions(options);
    _display.setComponentState(eGeoComponentObjects, pointsSelection({ 2 }));
    sync();

    const GeoGuideSummary rest = guide("PointMarkers");
    const GeoGuideSummary picked = guide("PointMarkersSelected");
    EXPECT_EQ(rest.count, 3);
    EXPECT_EQ(picked.count, 1);
    ASSERT_GT(rest.width, 0.f);
    EXPECT_FLOAT_EQ(picked.width, rest.width * 2.f);

    // A Selected size alone resizes the selected guide without collecting its points again.
    selected.pointSize = 3.;
    ASSERT_TRUE(_display.setOptions(options));
    sync();
    EXPECT_FLOAT_EQ(guide("PointMarkersSelected").width, rest.width * 3.f);
    EXPECT_EQ(guide("PointMarkersSelected").version, picked.version);
    EXPECT_EQ(guide("PointMarkers").version, rest.version);
}

TEST_F(GeoDisplayMarkersTest, MarkerWidthFollowsViewScaleNotBounds)
{
    GeoDisplayOptions options;
    options.markers.categories[eViewerMarkerCategoryDisplayed].shown[eViewerMarkerPointMarkers] = true;
    _display.setOptions(options);
    ASSERT_TRUE(_display.setViewScale(0.01));
    serve(makeGrid(4));
    sync();
    const float expected = float(kViewerMarkerPointPixels * 0.01);
    EXPECT_FLOAT_EQ(guide("PointMarkers").width, expected);
    double pixels = 0.;
    ASSERT_TRUE(_display.getMarkerPixels(&pixels));
    EXPECT_NEAR(pixels, kViewerMarkerPointPixels, 1e-6);

    // Ten times the extent, as a spreading particle cloud has, keeps the same width.
    serve(makeGrid(4, 10.));
    sync();
    EXPECT_EQ(guide("PointMarkers").count, 16);
    EXPECT_FLOAT_EQ(guide("PointMarkers").width, expected);
    ASSERT_TRUE(_display.getMarkerPixels(&pixels));
    EXPECT_NEAR(pixels, kViewerMarkerPointPixels, 1e-6);

    // Twice the world size of a pixel, as an orthographic view twice as tall gives, doubles it.
    ASSERT_TRUE(_display.setViewScale(0.02));
    sync();
    EXPECT_FLOAT_EQ(guide("PointMarkers").width, expected * 2.f);
    ASSERT_TRUE(_display.getMarkerPixels(&pixels));
    EXPECT_NEAR(pixels, kViewerMarkerPointPixels, 1e-6);
}

TEST_F(GeoDisplayMarkersTest, ViewScaleChangeResizesWithoutReauthoring)
{
    serve(makeQuad());
    GeoDisplayOptions options;
    ViewerMarkerSettings& displayed = options.markers.categories[eViewerMarkerCategoryDisplayed];
    displayed.shown[eViewerMarkerPointMarkers] = true;
    displayed.shown[eViewerMarkerHulls] = true;
    _display.setOptions(options);
    ASSERT_TRUE(_display.setViewScale(0.01));
    sync();
    const GeoGuideSummary points = guide("PointMarkers");
    const GeoGuideSummary hulls = guide("Hulls");
    ASSERT_EQ(points.count, 4);
    ASSERT_GT(hulls.count, 0);
    EXPECT_FLOAT_EQ(hulls.width, float(kViewerMarkerLinePixels * 0.01));

    // A move within the tolerance leaves the widths and owes no edit.
    EXPECT_FALSE(_display.setViewScale(0.0101));
    EXPECT_FALSE(_display.hasPendingEdits());

    // A dolly in halves the world size of a pixel: the widths follow, the points stay authored.
    ASSERT_TRUE(_display.setViewScale(0.005));
    EXPECT_TRUE(_display.hasPendingEdits());
    sync();
    EXPECT_FLOAT_EQ(guide("PointMarkers").width, points.width * 0.5f);
    EXPECT_EQ(guide("PointMarkers").version, points.version);
    EXPECT_EQ(guide("PointMarkers").count, points.count);
    EXPECT_FLOAT_EQ(guide("Hulls").width, hulls.width * 0.5f);
    EXPECT_EQ(guide("Hulls").version, hulls.version);
    EXPECT_FALSE(_display.hasPendingEdits());
    double pixels = 0.;
    ASSERT_TRUE(_display.getMarkerPixels(&pixels));
    EXPECT_NEAR(pixels, kViewerMarkerPointPixels, 1e-6);
}

TEST_F(GeoDisplayMarkersTest, EdgesModeDrawsEveryEdgeOnce)
{
    serve(makeQuad());
    _display.setOptions(GeoDisplayOptions());
    _display.setComponentState(eGeoComponentEdges, GeoComponentSelection());
    sync();
    EXPECT_EQ(guide("EdgeMarkers").count, 4);
    EXPECT_GT(guide("EdgeMarkers").width, 0.f);

    _display.setComponentState(eGeoComponentPoints, GeoComponentSelection());
    sync();
    EXPECT_FALSE(hasGuide("EdgeMarkers"));
    EXPECT_EQ(guide("PointMarkers").count, 4);

    _display.setComponentState(eGeoComponentObjects, GeoComponentSelection());
    sync();
    EXPECT_FALSE(hasGuide("EdgeMarkers"));
}

TEST_F(GeoDisplayMarkersTest, SelectedEdgesAreDrawnWiderThanTheLineSize)
{
    serve(makeQuad());
    GeoDisplayOptions options;
    options.markers.categories[eViewerMarkerCategorySelected].lineSize = 2.;
    options.markers.useDisplayed[eViewerMarkerCategorySelected] = false;
    _display.setOptions(options);
    GeoComponentSelection selection;
    selection.type = eGeoComponentEdges;
    selection.edges.push_back(GeoEdge(0, 1));
    _display.setComponentState(eGeoComponentEdges, selection);
    sync();
    EXPECT_EQ(guide("SelectedEdges").count, 1);
    std::shared_ptr<const SceneOverlayLines> lines = _display.overlayLines();
    ASSERT_TRUE(lines != nullptr);
    EXPECT_EQ(lines->points.size(), std::size_t(2));
    EXPECT_FLOAT_EQ(lines->width, 4.f);

    // A Selected line size alone resizes the lines, which keep their points.
    options.markers.categories[eViewerMarkerCategorySelected].lineSize = 1.;
    ASSERT_TRUE(_display.setOptions(options));
    sync();
    lines = _display.overlayLines();
    ASSERT_TRUE(lines != nullptr);
    EXPECT_EQ(lines->points.size(), std::size_t(2));
    EXPECT_FLOAT_EQ(lines->width, 3.f);

    _display.setComponentState(eGeoComponentEdges, GeoComponentSelection());
    sync();
    lines = _display.overlayLines();
    EXPECT_TRUE(!lines || lines->points.empty());
}

TEST_F(GeoDisplayMarkersTest, NearPointerMarkersFollowThePointer)
{
    const int n = 101;
    serve(makeGrid(n));
    const TopView view(double(n - 1), 4 * (n - 1));
    GeoDisplayOptions options;
    ViewerMarkerSettings& displayed = options.markers.categories[eViewerMarkerCategoryDisplayed];
    displayed.shown[eViewerMarkerPointMarkers] = true;
    displayed.visibility[eViewerMarkerPointMarkers] = eViewerMarkerVisibilityNearPointer;
    _display.setOptions(options);
    paint(view);
    _display.setPointer(true, view.size * 0.5, view.size * 0.5);
    sync();
    const int centre = view.nearCount(n, view.size * 0.5, view.size * 0.5, false);
    ASSERT_GT(centre, 100);
    EXPECT_EQ(guide("PointMarkers").count, centre);

    // Moving the pointer to a corner keeps only the points still within its reach.
    _display.setPointer(true, 20., 30.);
    paint(view);
    EXPECT_TRUE(_display.nearPointerEditOwed());
    sync();
    EXPECT_FALSE(_display.nearPointerEditOwed());
    const int corner = view.nearCount(n, 20., 30., false);
    ASSERT_GT(corner, 0);
    EXPECT_LT(corner, centre);
    EXPECT_EQ(guide("PointMarkers").count, corner);

    // Zooming in on a quarter of the grid changes which points are under the pointer.
    const TopView zoomed(double(n - 1) * 0.5, view.size);
    paint(zoomed);
    sync();
    EXPECT_EQ(guide("PointMarkers").count, zoomed.nearCount(n, 20., 30., false));

    _display.setPointer(false, 0., 0.);
    sync();
    EXPECT_FALSE(hasGuide("PointMarkers"));
}

TEST_F(GeoDisplayMarkersTest, NearPointerLabelsOnDenseGeometryReachEveryNearbyPoint)
{
    // A million points, more than a paint scans, four pixels apart.
    const int n = 1000;
    serve(makeGrid(n));
    const TopView view(double(n - 1), 4 * (n - 1));
    GeoDisplayOptions options;
    ViewerMarkerSettings& displayed = options.markers.categories[eViewerMarkerCategoryDisplayed];
    displayed.shown[eViewerMarkerPointNumbers] = true;
    displayed.visibility[eViewerMarkerPointNumbers] = eViewerMarkerVisibilityNearPointer;
    _display.setOptions(options);
    const double px = view.size * 0.5 + 1.;
    const double py = view.size * 0.5 + 2.;
    _display.setPointer(true, px, py);
    sync();

    GeoLabelPaint labels;
    const int painted = paint(view, &labels);
    const int expected = view.nearCount(n, px, py, true);
    ASSERT_GT(expected, 100);
    ASSERT_LT(expected, 1000);
    EXPECT_EQ(painted, expected);
    EXPECT_EQ(labels.kinds["pointNumbers"], expected);
}

namespace {

// @p side by @p side points one apart on the z = 0 plane, point i * side + j at (x + j, y + i)
// with a point uv of (j, i) / (side - 1), and a quad over each four neighbouring points, quad
// r * (side - 1) + c having point r * side + c as its first corner.
GeoDetailConstPtr
makeUVGrid(int side,
           double x,
           double y)
{
    GeoDetailBuilder b;
    const GeoOffset first = b.appendPoints(GeoIndex(side) * side);
    GeoAttribute& uv = b.addAttribute(eGeoAttribClassPoint, GeoAttributeDesc { "uv", eGeoStorageFloat32, 2, eGeoTypeInfoNone, false });
    for (int i = 0; i < side; ++i) {
        for (int j = 0; j < side; ++j) {
            const GeoOffset p = first + GeoOffset(i) * side + j;
            b.setPointPosition(p, x + j, y + i, 0.);
            uv.set<float>(std::size_t(p), float(j) / float(side - 1), 0);
            uv.set<float>(std::size_t(p), float(i) / float(side - 1), 1);
        }
    }
    std::vector<std::int32_t> counts;
    std::vector<GeoOffset> corners;
    for (int i = 0; i + 1 < side; ++i) {
        for (int j = 0; j + 1 < side; ++j) {
            const GeoOffset p = first + GeoOffset(i) * side + j;
            counts.push_back(4);
            corners.insert(corners.end(), { p, p + 1, p + side + 1, p + side });
        }
    }
    b.appendPrimitives(eGeoPrimitivePolygon, counts, corners);

    return std::make_shared<const GeoDetail>(b.finish());
}

const ViewerMarkerEnum kLabelMarkers[] = { eViewerMarkerPointNumbers, eViewerMarkerPointPositions, eViewerMarkerPointUVs, eViewerMarkerPrimitiveNumbers,
                                           eViewerMarkerVertexNumbers };

// Shows every label in the Displayed category, each with @p visibility.
GeoDisplayOptions
allLabels(ViewerMarkerVisibilityEnum visibility = eViewerMarkerVisibilityAlways)
{
    GeoDisplayOptions options;
    ViewerMarkerSettings& displayed = options.markers.categories[eViewerMarkerCategoryDisplayed];
    for (ViewerMarkerEnum marker : kLabelMarkers) {
        displayed.shown[marker] = true;
        displayed.visibility[marker] = visibility;
    }

    return options;
}

std::string
labelNumbers(double a,
             double b)
{
    return (QString::number(a, 'f', 3) + QString::fromUtf8(", ") + QString::number(b, 'f', 3)).toStdString();
}

std::string
labelNumbers(double a,
             double b,
             double c)
{
    return labelNumbers(a, b) + ", " + QString::number(c, 'f', 3).toStdString();
}

// Expects one label of @p kind reading @p text, painted by @p view where (x, y, 0) lands.
void
expectLabel(const GeoLabelPaint& paint,
            const TopView& view,
            const std::string& kind,
            const std::string& text,
            double x,
            double y)
{
    int found = 0;
    for (const GeoLabelPaint::Label& label : paint.labels) {
        if ((label.kind != kind) || (label.text.toStdString() != text)) {
            continue;
        }
        ++found;
        EXPECT_NEAR(label.x, (x * view.m[0] + view.m[12] + 1.) * 0.5 * view.size, 1e-3) << kind << " " << text;
        EXPECT_NEAR(label.y, (1. - (y * view.m[5] + view.m[13])) * 0.5 * view.size, 1e-3) << kind << " " << text;
    }
    EXPECT_EQ(found, 1) << kind << " " << text;
}

} // namespace

TEST_F(GeoDisplayMarkersTest, ShownLabelsAreUnchangedAcrossAMove)
{
    const int side = 4;
    const int points = side * side, quads = (side - 1) * (side - 1);
    const TopView view(8., 80);
    _display.setOptions(allLabels());
    for (const std::array<double, 2>& at : { std::array<double, 2> { 1., 1. }, std::array<double, 2> { 3., 2.5 } }) {
        SCOPED_TRACE(labelNumbers(at[0], at[1]));
        serve(makeUVGrid(side, at[0], at[1]));
        sync();
        GeoLabelPaint labels;
        labels.keepLabels = true;
        EXPECT_EQ(paint(view, &labels), 3 * points + quads + 4 * quads);
        EXPECT_EQ(labels.kinds["pointNumbers"], points);
        EXPECT_EQ(labels.kinds["pointPositions"], points);
        EXPECT_EQ(labels.kinds["pointUVs"], points);
        EXPECT_EQ(labels.kinds["primitiveNumbers"], quads);
        EXPECT_EQ(labels.kinds["vertexNumbers"], 4 * quads);
        EXPECT_EQ(labels.labels.size(), std::size_t(3 * points + quads + 4 * quads));

        expectLabel(labels, view, "pointNumbers", "0", at[0], at[1]);
        expectLabel(labels, view, "pointNumbers", "15", at[0] + 3., at[1] + 3.);
        expectLabel(labels, view, "pointPositions", labelNumbers(at[0] + 1., at[1] + 2., 0.), at[0] + 1., at[1] + 2.);
        expectLabel(labels, view, "pointUVs", labelNumbers(1. / 3., 1. / 3.), at[0] + 1., at[1] + 1.);
        expectLabel(labels, view, "pointUVs", labelNumbers(1., 0.), at[0] + 3., at[1]);
        expectLabel(labels, view, "primitiveNumbers", "4", at[0] + 1.5, at[1] + 1.5);
        expectLabel(labels, view, "primitiveNumbers", "8", at[0] + 2.5, at[1] + 2.5);
    }
}

TEST_F(GeoDisplayMarkersTest, SelectedOnlyLabelsAreUnchangedAcrossAMove)
{
    const int side = 4;
    const TopView view(8., 80);
    _display.setOptions(allLabels(eViewerMarkerVisibilitySelectedOnly));
    GeoComponentSelection selection;
    selection.type = eGeoComponentPoints;
    selection.elements = { 0, 5 };
    _display.setComponentState(eGeoComponentPoints, selection);
    for (const std::array<double, 2>& at : { std::array<double, 2> { 1., 1. }, std::array<double, 2> { 3., 2.5 } }) {
        SCOPED_TRACE(labelNumbers(at[0], at[1]));
        serve(makeUVGrid(side, at[0], at[1]));
        sync();
        GeoLabelPaint labels;
        labels.keepLabels = true;
        // Point 0 is a corner of one quad and point 5 of four; no quad is selected.
        EXPECT_EQ(paint(view, &labels), 2 * 3 + 5);
        EXPECT_EQ(labels.kinds["pointNumbers"], 2);
        EXPECT_EQ(labels.kinds["pointPositions"], 2);
        EXPECT_EQ(labels.kinds["pointUVs"], 2);
        EXPECT_EQ(labels.kinds["primitiveNumbers"], 0);
        EXPECT_EQ(labels.kinds["vertexNumbers"], 5);

        expectLabel(labels, view, "pointNumbers", "0", at[0], at[1]);
        expectLabel(labels, view, "pointNumbers", "5", at[0] + 1., at[1] + 1.);
        expectLabel(labels, view, "pointPositions", labelNumbers(at[0] + 1., at[1] + 1., 0.), at[0] + 1., at[1] + 1.);
        expectLabel(labels, view, "pointUVs", labelNumbers(0., 0.), at[0], at[1]);
    }
}

TEST_F(GeoDisplayMarkersTest, AMoveWithEveryLabelHiddenCollectsNoLabels)
{
    const GeoSceneIndexRefPtr index = GeoSceneIndex::New();
    _display.setGeometrySceneIndex(get_pointer(index));
    serve(GeoSceneIndexFixtures::makeQuadGrid(448, 0.));
    sync();
    const U64 collected = _display.getLabelCollectCount();
    const U64 refreshes = _display.getRefreshCount();
    serve(GeoSceneIndexFixtures::makeQuadGrid(448, 1.));
    sync();
    EXPECT_GT(_display.getRefreshCount(), refreshes);
    EXPECT_EQ(_display.getLabelCollectCount(), collected);
    EXPECT_EQ(collected, 0u);
    _display.setGeometrySceneIndex(nullptr);
}

TEST_F(GeoDisplayMarkersTest, ALabelTurnedOnIsCollectedFromTheDetailAlreadyViewed)
{
    const int side = 4;
    const TopView view(8., 80);
    serve(makeUVGrid(side, 1., 1.));
    sync();
    const U64 collected = _display.getLabelCollectCount();

    GeoDisplayOptions options;
    options.markers.categories[eViewerMarkerCategoryDisplayed].shown[eViewerMarkerPointNumbers] = true;
    _display.setOptions(options);
    sync();
    EXPECT_EQ(_display.getLabelCollectCount(), collected + 1);
    GeoLabelPaint labels;
    EXPECT_EQ(paint(view, &labels), side * side);
    EXPECT_EQ(labels.kinds["pointNumbers"], side * side);
}

TEST_F(GeoDisplayMarkersTest, ALabelShownAgainAfterAHiddenMoveIsAtTheMovedPositions)
{
    const int side = 4;
    const TopView view(8., 80);
    GeoDisplayOptions shown;
    shown.markers.categories[eViewerMarkerCategoryDisplayed].shown[eViewerMarkerPointNumbers] = true;
    _display.setOptions(shown);
    serve(makeUVGrid(side, 1., 1.));
    sync();
    {
        GeoLabelPaint labels;
        EXPECT_EQ(paint(view, &labels), side * side);
    }

    _display.setOptions(GeoDisplayOptions());
    sync();
    const U64 collected = _display.getLabelCollectCount();
    serve(makeUVGrid(side, 3., 2.5));
    sync();
    EXPECT_EQ(_display.getLabelCollectCount(), collected);

    _display.setOptions(shown);
    sync();
    EXPECT_EQ(_display.getLabelCollectCount(), collected + 1);
    GeoLabelPaint labels;
    labels.keepLabels = true;
    EXPECT_EQ(paint(view, &labels), side * side);
    EXPECT_EQ(labels.kinds["pointNumbers"], side * side);
    ASSERT_EQ(labels.labels.size(), std::size_t(side * side));
    for (int i = 0; i < side; ++i) {
        for (int j = 0; j < side; ++j) {
            expectLabel(labels, view, "pointNumbers", std::to_string(i * side + j), 3. + j, 2.5 + i);
        }
    }
}

// A view's sync collects the shown labels of a move in prepareEdits(), before it takes the stage
// lock, and the edit takes them as they are.
TEST_F(GeoDisplayMarkersTest, ShownLabelsOfAPreparedMoveAreCollectedBeforeTheEdit)
{
    const int side = 4;
    const int points = side * side, quads = (side - 1) * (side - 1);
    const TopView view(8., 80);
    const GeoSceneIndexRefPtr index = GeoSceneIndex::New();
    _display.setGeometrySceneIndex(get_pointer(index));
    _display.setOptions(allLabels());
    serve(makeUVGrid(side, 1., 1.));
    sync();
    const U64 collected = _display.getLabelCollectCount();
    const U64 prepared = _display.getPreparedLabelCollectCount();

    serve(makeUVGrid(side, 3., 2.5));
    std::string error;
    _stage.sync(_display.stagedPayload(_payload, &error));
    EXPECT_TRUE(error.empty()) << error;
    _display.prepareEdits();
    EXPECT_EQ(_display.getPreparedLabelCollectCount(), prepared + 1);
    _display.prepareSharedEdits(_stage);
    _display.editStage(_stage, nullptr);
    _display.finishEdits();
    EXPECT_EQ(_display.getLabelCollectCount(), collected);
    EXPECT_EQ(_display.getPreparedLabelCollectCount(), prepared + 1);

    GeoLabelPaint labels;
    labels.keepLabels = true;
    EXPECT_EQ(paint(view, &labels), 3 * points + quads + 4 * quads);
    EXPECT_EQ(labels.kinds["pointNumbers"], points);
    EXPECT_EQ(labels.kinds["pointPositions"], points);
    EXPECT_EQ(labels.kinds["pointUVs"], points);
    EXPECT_EQ(labels.kinds["primitiveNumbers"], quads);
    EXPECT_EQ(labels.kinds["vertexNumbers"], 4 * quads);
    expectLabel(labels, view, "pointNumbers", "0", 3., 2.5);
    expectLabel(labels, view, "pointNumbers", "15", 6., 5.5);
    expectLabel(labels, view, "pointPositions", labelNumbers(4., 4.5, 0.), 4., 4.5);
    expectLabel(labels, view, "pointUVs", labelNumbers(1. / 3., 1. / 3.), 4., 3.5);
    expectLabel(labels, view, "pointUVs", labelNumbers(1., 0.), 6., 2.5);
    expectLabel(labels, view, "primitiveNumbers", "4", 4.5, 4.);
    expectLabel(labels, view, "primitiveNumbers", "8", 5.5, 5.);
    _display.setGeometrySceneIndex(nullptr);
}

// Labels prepared for one selection are not taken by an edit made after another: it collects them
// itself, on the selection it sees.
TEST_F(GeoDisplayMarkersTest, ASelectionChangedAfterPreparingIsLabelledByTheEdit)
{
    const int side = 4;
    const TopView view(8., 80);
    const GeoSceneIndexRefPtr index = GeoSceneIndex::New();
    _display.setGeometrySceneIndex(get_pointer(index));
    GeoDisplayOptions options;
    ViewerMarkerSettings& displayed = options.markers.categories[eViewerMarkerCategoryDisplayed];
    displayed.shown[eViewerMarkerPointNumbers] = true;
    displayed.visibility[eViewerMarkerPointNumbers] = eViewerMarkerVisibilitySelectedOnly;
    _display.setOptions(options);
    GeoComponentSelection selection;
    selection.type = eGeoComponentPoints;
    selection.elements = { 0 };
    _display.setComponentState(eGeoComponentPoints, selection);
    serve(makeUVGrid(side, 1., 1.));
    sync();
    const U64 collected = _display.getLabelCollectCount();
    const U64 prepared = _display.getPreparedLabelCollectCount();

    serve(makeUVGrid(side, 3., 2.5));
    std::string error;
    _stage.sync(_display.stagedPayload(_payload, &error));
    EXPECT_TRUE(error.empty()) << error;
    _display.prepareEdits();
    EXPECT_EQ(_display.getPreparedLabelCollectCount(), prepared + 1);
    selection.elements = { 0, 5 };
    _display.setComponentState(eGeoComponentPoints, selection);
    _display.prepareSharedEdits(_stage);
    _display.editStage(_stage, nullptr);
    _display.finishEdits();
    EXPECT_EQ(_display.getLabelCollectCount(), collected + 1);

    GeoLabelPaint labels;
    labels.keepLabels = true;
    EXPECT_EQ(paint(view, &labels), 2);
    EXPECT_EQ(labels.kinds["pointNumbers"], 2);
    expectLabel(labels, view, "pointNumbers", "0", 3., 2.5);
    expectLabel(labels, view, "pointNumbers", "5", 4., 3.5);
    _display.setGeometrySceneIndex(nullptr);
}

TEST_F(GeoDisplayMarkersTest, PscaleOnlyChangeRebuildsNoGuide)
{
    const GeoDetailConstPtr quad = makeQuad();
    serve(quad);
    _display.setOptions(allGeometryGuides());
    _display.setComponentState(eGeoComponentPoints, pointsSelection({ 2 }));
    sync();
    const std::map<std::string, GeoGuideSummary> before = _display.getGuideSummary();
    ASSERT_EQ(guide("PointMarkers").count, 4);
    ASSERT_EQ(guide("VertexMarkers").count, 4);
    ASSERT_EQ(guide("PrimitiveNormals").count, 1);
    ASSERT_EQ(guide("Hulls").count, 1);
    ASSERT_TRUE(hasGuide("SelectedPoints"));

    const GeoDetailConstPtr scaled = withPscale(quad);
    serve(scaled);
    sync();
    const std::map<std::string, GeoGuideSummary> after = _display.getGuideSummary();
    ASSERT_EQ(after.size(), before.size());
    for (const auto& entry : before) {
        EXPECT_EQ(after.at(entry.first).version, entry.second.version) << entry.first;
    }

    // A moved point is an input of the guides drawn from positions.
    serve(withFirstPointMoved(scaled));
    sync();
    EXPECT_GT(guide("PointMarkers").version, before.at("PointMarkers").version);
    EXPECT_GT(guide("Hulls").version, before.at("Hulls").version);
}

TEST_F(GeoDisplayMarkersTest, StormGuidesAreOverlayPrimsEditedInPlace)
{
    const PXR_NS::SdfPath markers("/NatronGeometryDisplay/PointMarkers");
    const GeoSceneIndexRefPtr index = GeoSceneIndex::New();
    _display.setGeometrySceneIndex(get_pointer(index));
    NoticeCounter counter;
    index->overlay()->AddObserver(PXR_NS::HdSceneIndexObserverPtr(&counter));

    // An empty detail draws no guide and tells the overlay nothing.
    GeoDetailBuilder empty;
    serve(std::make_shared<const GeoDetail>(empty.finish()));
    _display.setOptions(allGeometryGuides());
    sync();
    EXPECT_EQ(counter.notices, 0);
    EXPECT_FALSE(index->overlay()->GetPrim(markers).dataSource);

    const GeoDetailConstPtr quad = makeQuad();
    serve(quad);
    sync();
    const PXR_NS::HdSceneIndexPrim prim = index->overlay()->GetPrim(markers);
    EXPECT_TRUE(bool(prim.dataSource));
    EXPECT_EQ(prim.primType, PXR_NS::HdPrimTypeTokens->points);
    EXPECT_FALSE(_display.stagesGeometryLayer());
    const U64 version = guide("PointMarkers").version;

    counter.notices = 0;
    serve(withPscale(quad));
    sync();
    EXPECT_EQ(counter.notices, 0);
    EXPECT_EQ(guide("PointMarkers").version, version);

    // Taken off the index, the guides leave its overlay.
    index->overlay()->RemoveObserver(PXR_NS::HdSceneIndexObserverPtr(&counter));
    _display.setGeometrySceneIndex(nullptr);
    EXPECT_FALSE(index->overlay()->GetPrim(markers).dataSource);
}

TEST_F(GeoDisplayMarkersTest, LevelSetIsosurfaceIsAnOverlayMeshPickedAsTheVolume)
{
    const GeoSceneIndexRefPtr index = GeoSceneIndex::New();
    _display.setGeometrySceneIndex(get_pointer(index));
    serve(makeLevelSet());
    ASSERT_TRUE(syncUntilSurfacesLand());
    EXPECT_EQ(_display.getSdfSurfaceCount(), 1);
    EXPECT_FALSE(_display.stagesGeometryLayer());

    const std::shared_ptr<const GeoUsdConvert> convert = _display.componentConvert();
    ASSERT_TRUE(convert != nullptr);
    PXR_NS::SdfPath volume;
    for (std::size_t partition = 0; partition < convert->partitionCount(); ++partition) {
        if (convert->partitionKind(partition) == eGeoUsdPrimVolume) {
            volume = convert->partitionPath(partition);
        }
    }
    ASSERT_FALSE(volume.IsEmpty());
    const PXR_NS::SdfPath path = index->indexPath(volume);

    const PXR_NS::HdSceneIndexPrim prim = index->overlay()->GetPrim(path);
    ASSERT_TRUE(bool(prim.dataSource));
    EXPECT_EQ(prim.primType, PXR_NS::HdPrimTypeTokens->mesh);

    PXR_NS::HdMeshTopologySchema topology = PXR_NS::HdMeshSchema::GetFromParent(prim.dataSource).GetTopology();
    ASSERT_TRUE(bool(topology.GetFaceVertexCounts()));
    ASSERT_TRUE(bool(topology.GetFaceVertexIndices()));
    const PXR_NS::VtIntArray counts = topology.GetFaceVertexCounts()->GetTypedValue(0.f);
    const PXR_NS::VtIntArray indices = topology.GetFaceVertexIndices()->GetTypedValue(0.f);
    EXPECT_FALSE(counts.empty());
    EXPECT_FALSE(indices.empty());

    PXR_NS::HdPrimvarsSchema primvars = PXR_NS::HdPrimvarsSchema::GetFromParent(prim.dataSource);
    ASSERT_TRUE(bool(primvars.GetPrimvar(PXR_NS::HdPrimvarsSchemaTokens->points).GetPrimvarValue()));
    ASSERT_TRUE(bool(primvars.GetPrimvar(PXR_NS::HdTokens->normals).GetPrimvarValue()));
    const PXR_NS::VtValue points = primvars.GetPrimvar(PXR_NS::HdPrimvarsSchemaTokens->points).GetPrimvarValue()->GetValue(0.f);
    const PXR_NS::VtValue normals = primvars.GetPrimvar(PXR_NS::HdTokens->normals).GetPrimvarValue()->GetValue(0.f);
    ASSERT_TRUE(points.IsHolding<PXR_NS::VtVec3fArray>());
    ASSERT_TRUE(normals.IsHolding<PXR_NS::VtVec3fArray>());
    const std::size_t pointCount = points.UncheckedGet<PXR_NS::VtVec3fArray>().size();
    EXPECT_GT(pointCount, 0u);
    EXPECT_EQ(normals.UncheckedGet<PXR_NS::VtVec3fArray>().size(), pointCount);
    for (int vertex : indices) {
        ASSERT_LT(std::size_t(vertex), pointCount);
    }

    PXR_NS::HdPrimOriginSchema origin = PXR_NS::HdPrimOriginSchema::GetFromParent(prim.dataSource);
    EXPECT_EQ(origin.GetOriginPath(PXR_NS::HdPrimOriginSchemaTokens->scenePath), volume);

    PXR_NS::HdXformSchema xform = PXR_NS::HdXformSchema::GetFromParent(prim.dataSource);
    ASSERT_TRUE(bool(xform.GetMatrix()));
    ASSERT_TRUE(bool(xform.GetResetXformStack()));
    EXPECT_EQ(xform.GetMatrix()->GetTypedValue(0.f), PXR_NS::GfMatrix4d(1.0));
    EXPECT_TRUE(xform.GetResetXformStack()->GetTypedValue(0.f));

    // A detail without the volume takes its isosurface away.
    serve(makeQuad());
    sync();
    EXPECT_FALSE(index->overlay()->GetPrim(path).dataSource);
    EXPECT_EQ(_display.getSdfSurfaceCount(), 0);

    // So does taking the display off the index.
    serve(makeLevelSet());
    ASSERT_TRUE(syncUntilSurfacesLand());
    ASSERT_TRUE(bool(index->overlay()->GetPrim(path).dataSource));
    _display.setGeometrySceneIndex(nullptr);
    EXPECT_FALSE(index->overlay()->GetPrim(path).dataSource);
}

TEST_F(GeoDisplayMarkersTest, LevelSetTurnedFogLeavesTheOverlayBeforeTheVolumeIsServed)
{
    const GeoSceneIndexRefPtr index = GeoSceneIndex::New();
    _display.setGeometrySceneIndex(get_pointer(index));
    serve(makeLevelSet());
    ASSERT_TRUE(syncUntilSurfacesLand());
    const std::shared_ptr<const GeoUsdConvert> levelSet = _display.componentConvert();
    ASSERT_TRUE(levelSet != nullptr);
    PXR_NS::SdfPath volume;
    for (std::size_t partition = 0; partition < levelSet->partitionCount(); ++partition) {
        if (levelSet->partitionKind(partition) == eGeoUsdPrimVolume) {
            volume = levelSet->partitionPath(partition);
        }
    }
    ASSERT_FALSE(volume.IsEmpty());
    const PXR_NS::SdfPath path = index->indexPath(volume);
    ASSERT_EQ(index->overlay()->GetPrim(path).primType, PXR_NS::HdPrimTypeTokens->mesh);

    // Storm draws the volume only when the merge sees one clean add; a mesh retyped to a volume in
    // the merge and then removed and re-added leaves the volume undrawn.
    const PXR_NS::HdMergingSceneIndexRefPtr merged = PXR_NS::HdMergingSceneIndex::New();
    merged->AddInputScene(index, PXR_NS::SdfPath::AbsoluteRootPath());
    merged->AddInputScene(index->overlay(), PXR_NS::SdfPath::AbsoluteRootPath());
    PathNotices notices(path);
    merged->AddObserver(PXR_NS::HdSceneIndexObserverPtr(&notices));
    serve(makeFog("/geo/vol"));
    sync();
    merged->RemoveObserver(PXR_NS::HdSceneIndexObserverPtr(&notices));

    const std::vector<std::string> expected { "removed", "added volume" };
    EXPECT_EQ(notices.notices, expected);
    EXPECT_FALSE(bool(index->overlay()->GetPrim(path).dataSource));
    EXPECT_EQ(index->GetPrim(path).primType, PXR_NS::HdPrimTypeTokens->volume);
    EXPECT_EQ(merged->GetPrim(path).primType, PXR_NS::HdPrimTypeTokens->volume);
    EXPECT_FALSE(bool(PXR_NS::HdMeshSchema::GetFromParent(merged->GetPrim(path).dataSource).GetTopology().GetFaceVertexCounts()));
    EXPECT_EQ(_display.getSdfSurfaceCount(), 0);
}

TEST_F(GeoDisplayMarkersTest, PackedLevelSetIsOneMeshDrawnPerInstance)
{
    const GeoSceneIndexRefPtr index = GeoSceneIndex::New();
    _display.setGeometrySceneIndex(get_pointer(index));
    serve(makeLevelSetCopies());
    ASSERT_TRUE(syncUntilSurfacesLand());
    // The prototype's grid is meshed once, whatever the number of instances.
    EXPECT_EQ(_display.getSdfSurfaceCount(), 1);
    EXPECT_FALSE(_display.stagesGeometryLayer());

    const std::shared_ptr<const GeoUsdConvert> convert = _display.componentConvert();
    ASSERT_TRUE(convert != nullptr);
    PXR_NS::SdfPath volume;
    for (std::size_t partition = 0; partition < convert->partitionCount(); ++partition) {
        for (const std::shared_ptr<const GeoUsdConvert>& prototype : convert->partitionPrototypes(partition)) {
            for (std::size_t inner = 0; inner < prototype->partitionCount(); ++inner) {
                if (prototype->partitionKind(inner) == eGeoUsdPrimVolume) {
                    volume = prototype->partitionPath(inner);
                }
            }
        }
    }
    ASSERT_FALSE(volume.IsEmpty());
    const PXR_NS::SdfPath path = index->indexPath(volume);

    // The scene index places the path through the instancer; the overlay draws the mesh there.
    const PXR_NS::HdSceneIndexPrim placement = index->GetPrim(path);
    ASSERT_TRUE(bool(placement.dataSource));
    EXPECT_TRUE(placement.primType.IsEmpty()) << placement.primType;
    const PXR_NS::HdInstancedBySchema instancedBy = PXR_NS::HdInstancedBySchema::GetFromParent(placement.dataSource);
    ASSERT_TRUE(bool(instancedBy.GetPaths()));
    EXPECT_EQ(instancedBy.GetPaths()->GetTypedValue(0.f).size(), 1u);

    const PXR_NS::HdSceneIndexPrim mesh = index->overlay()->GetPrim(path);
    ASSERT_TRUE(bool(mesh.dataSource));
    EXPECT_EQ(mesh.primType, PXR_NS::HdPrimTypeTokens->mesh);
    EXPECT_EQ(PXR_NS::HdPrimOriginSchema::GetFromParent(mesh.dataSource).GetOriginPath(PXR_NS::HdPrimOriginSchemaTokens->scenePath), volume);

    // Merged as the viewer merges them, the mesh is drawn once per instance, picked as the volume.
    const PXR_NS::HdMergingSceneIndexRefPtr merged = PXR_NS::HdMergingSceneIndex::New();
    merged->AddInputScene(index, PXR_NS::SdfPath::AbsoluteRootPath());
    merged->AddInputScene(index->overlay(), PXR_NS::SdfPath::AbsoluteRootPath());
    const PXR_NS::HdSceneIndexPrim drawn = merged->GetPrim(path);
    EXPECT_EQ(drawn.primType, PXR_NS::HdPrimTypeTokens->mesh);
    EXPECT_EQ(PXR_NS::HdPrimOriginSchema::GetFromParent(drawn.dataSource).GetOriginPath(PXR_NS::HdPrimOriginSchemaTokens->scenePath), volume);
    EXPECT_TRUE(bool(PXR_NS::HdMeshSchema::GetFromParent(drawn.dataSource).GetTopology().GetFaceVertexCounts()));

    const std::vector<PXR_NS::GfMatrix4d> placed = SceneGuides::drawnTransforms(*merged, path);
    ASSERT_EQ(placed.size(), 3u);
    std::vector<double> xs;
    for (const PXR_NS::GfMatrix4d& world : placed) {
        const PXR_NS::GfVec3d centre = world.Transform(PXR_NS::GfVec3d(0.));
        EXPECT_NEAR(centre[1], 0., 1e-9) << world;
        EXPECT_NEAR(centre[2], 0., 1e-9) << world;
        xs.push_back(centre[0]);
    }
    std::sort(xs.begin(), xs.end());
    for (int i = 0; i < 3; ++i) {
        EXPECT_NEAR(xs[std::size_t(i)], 2. * double(i), 1e-9) << i;
    }

    // A detail without the volume takes the mesh and its placement away.
    serve(makeQuad());
    sync();
    EXPECT_FALSE(index->overlay()->GetPrim(path).dataSource);
    EXPECT_FALSE(merged->GetPrim(path).dataSource);
    EXPECT_EQ(_display.getSdfSurfaceCount(), 0);
}

namespace {

// The isosurface prim's points and topology as one read of @p source.
struct SurfaceRead {
    bool served = false;
    std::size_t points = 0;
    std::size_t normals = 0;
    PXR_NS::VtIntArray counts;
    PXR_NS::VtIntArray indices;

    // Every index names a point, and the faces use every index.
    bool consistent() const
    {
        long long total = 0;
        for (int count : counts) {
            total += count;
        }
        if ((total != (long long)indices.size()) || (normals != points)) {
            return false;
        }
        for (int vertex : indices) {
            if ((vertex < 0) || (std::size_t(vertex) >= points)) {
                return false;
            }
        }

        return true;
    }
};

// @p between runs between the read of the points and that of the topology.
SurfaceRead
readSurface(const PXR_NS::HdContainerDataSourceHandle& source,
            const std::function<void()>& between = std::function<void()>())
{
    SurfaceRead read;
    if (!source) {
        return read;
    }
    PXR_NS::HdPrimvarsSchema primvars = PXR_NS::HdPrimvarsSchema::GetFromParent(source);
    const PXR_NS::HdSampledDataSourceHandle points = primvars.GetPrimvar(PXR_NS::HdPrimvarsSchemaTokens->points).GetPrimvarValue();
    const PXR_NS::HdSampledDataSourceHandle normals = primvars.GetPrimvar(PXR_NS::HdTokens->normals).GetPrimvarValue();
    if (!points || !normals) {
        return read;
    }
    const PXR_NS::VtValue pointsValue = points->GetValue(0.f);
    const PXR_NS::VtValue normalsValue = normals->GetValue(0.f);
    if (!pointsValue.IsHolding<PXR_NS::VtVec3fArray>() || !normalsValue.IsHolding<PXR_NS::VtVec3fArray>()) {
        return read;
    }
    read.points = pointsValue.UncheckedGet<PXR_NS::VtVec3fArray>().size();
    read.normals = normalsValue.UncheckedGet<PXR_NS::VtVec3fArray>().size();
    if (between) {
        between();
    }
    PXR_NS::HdMeshTopologySchema topology = PXR_NS::HdMeshSchema::GetFromParent(source).GetTopology();
    if (!topology.GetFaceVertexCounts() || !topology.GetFaceVertexIndices()) {
        return read;
    }
    read.counts = topology.GetFaceVertexCounts()->GetTypedValue(0.f);
    read.indices = topology.GetFaceVertexIndices()->GetTypedValue(0.f);
    read.served = true;

    return read;
}

// A node identity of its own and nothing else: the display only tells the nodes details come from
// apart, and never reaches them.
NodePtr
nodeIdentity()
{
    return NodePtr(std::make_shared<int>(0), static_cast<Node*>(nullptr));
}

// Holds the first mesh the mesher starts once installed, until released. The hook keeps the state
// alive, as the mesher may still hold a copy of it after the test.
class MeshGate {
public:
    ~MeshGate()
    {
        release();
    }

    std::function<void()> hook() const
    {
        const std::shared_ptr<State> state = _state;

        return [state]() {
            std::unique_lock<std::mutex> lock(state->mutex);
            if (state->started) {
                return;
            }
            state->started = true;
            state->changed.notify_all();
            state->changed.wait_for(lock, std::chrono::seconds(10), [&]() { return state->released; });
        };
    }

    bool waitStarted()
    {
        std::unique_lock<std::mutex> lock(_state->mutex);

        return _state->changed.wait_for(lock, std::chrono::seconds(10), [&]() { return _state->started; });
    }

    void release()
    {
        {
            std::lock_guard<std::mutex> lock(_state->mutex);
            _state->released = true;
        }
        _state->changed.notify_all();
    }

private:
    struct State {
        std::mutex mutex;
        std::condition_variable changed;
        bool started = false;
        bool released = false;
    };
    std::shared_ptr<State> _state = std::make_shared<State>();
};

} // namespace

TEST_F(GeoDisplayMarkersTest, NewIsosurfaceMeshIsAddedAgainAsAFreshSource)
{
    const GeoSceneIndexRefPtr index = GeoSceneIndex::New();
    _display.setGeometrySceneIndex(get_pointer(index));
    _display.setSdfProbing(true);
    serve(makeLevelSet(1.f));
    ASSERT_TRUE(syncUntilSurfacesLand());
    const PXR_NS::SdfPath path = surfacePath(index);
    ASSERT_FALSE(path.IsEmpty());
    const PXR_NS::HdSceneIndexPrim before = index->overlay()->GetPrim(path);
    const SurfaceRead first = readSurface(before.dataSource);
    ASSERT_TRUE(first.served);
    EXPECT_TRUE(first.consistent());
    std::vector<GeoSdfSurfaceProbe> probe = _display.probeSdfSurfaces(false);
    ASSERT_EQ(probe.size(), 1u);
    const U64 version = probe.front().servedVersion;
    EXPECT_GT(version, U64(0));

    PathNotices notices(path);
    index->overlay()->AddObserver(PXR_NS::HdSceneIndexObserverPtr(&notices));
    serve(makeLevelSet(1.5f));
    const bool landed = syncUntilSurfacesLand();
    index->overlay()->RemoveObserver(PXR_NS::HdSceneIndexObserverPtr(&notices));
    ASSERT_TRUE(landed);

    // Hydra reads a prim added again in full, so no part of the old mesh outlives the new one.
    const std::vector<std::string> expected { "added mesh" };
    EXPECT_EQ(notices.notices, expected);
    const PXR_NS::HdSceneIndexPrim after = index->overlay()->GetPrim(path);
    EXPECT_EQ(after.primType, PXR_NS::HdPrimTypeTokens->mesh);
    EXPECT_TRUE(after.dataSource != before.dataSource);
    const SurfaceRead second = readSurface(after.dataSource);
    ASSERT_TRUE(second.served);
    EXPECT_TRUE(second.consistent());
    EXPECT_NE(second.points, first.points);

    // What a renderer still holds of the old source is the old mesh, whole.
    const SurfaceRead old = readSurface(before.dataSource);
    EXPECT_EQ(old.points, first.points);
    EXPECT_EQ(old.indices.size(), first.indices.size());

    probe = _display.probeSdfSurfaces(false);
    ASSERT_EQ(probe.size(), 1u);
    EXPECT_EQ(probe.front().servedVersion, version + 1);
}

TEST_F(GeoDisplayMarkersTest, IsosurfaceReadsStayPairedWhileItsMeshIsSwapped)
{
    const GeoSceneIndexRefPtr index = GeoSceneIndex::New();
    _display.setGeometrySceneIndex(get_pointer(index));
    _display.setSdfProbing(true);
    const GeoDetailConstPtr large = makeLevelSet(1.f);
    const GeoDetailConstPtr small = makeLevelSet(0.6f);
    // Both meshed first, so that each swap below is served from the cache within one sync.
    serve(small);
    ASSERT_TRUE(syncUntilSurfacesLand());
    serve(large);
    ASSERT_TRUE(syncUntilSurfacesLand());
    const PXR_NS::SdfPath path = surfacePath(index);
    ASSERT_FALSE(path.IsEmpty());
    std::vector<GeoSdfSurfaceProbe> probe = _display.probeSdfSurfaces(false);
    ASSERT_EQ(probe.size(), 1u);
    const U64 version = probe.front().servedVersion;

    // The retained overlay is not safe to read while it is edited, so only the prim's lookup waits
    // for the edits; its arrays are read while the next ones are authored.
    std::mutex overlayMutex;
    std::atomic<bool> done { false };
    std::atomic<int> reads { 0 };
    std::atomic<int> lookups { 0 };
    std::atomic<int> unpaired { 0 };
    std::thread reader([&]() {
        while (!done) {
            PXR_NS::HdContainerDataSourceHandle source;
            {
                std::lock_guard<std::mutex> lock(overlayMutex);
                source = index->overlay()->GetPrim(path).dataSource;
                ++lookups;
            }
            const SurfaceRead read = readSurface(source, []() { std::this_thread::yield(); });
            if (!read.served) {
                continue;
            }
            if (!read.consistent()) {
                ++unpaired;
            }
            ++reads;
        }
    });
    const int swaps = 200;
    for (int i = 0; (i < swaps) || ((reads < 50) && (i < 20 * swaps)); ++i) {
        int seen = 0;
        {
            std::lock_guard<std::mutex> lock(overlayMutex);
            serve(((i % 2) == 0) ? small : large);
            sync();
            seen = lookups;
        }
        // std::mutex is not fair: a yield alone lets this loop take the lock straight back, so the
        // reader can go whole runs without a lookup. Waiting for one hands each swap's prim over.
        const std::chrono::steady_clock::time_point deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(50);
        while ((lookups == seen) && (std::chrono::steady_clock::now() < deadline)) {
            std::this_thread::yield();
        }
    }
    done = true;
    reader.join();

    EXPECT_GE(reads.load(), 50);
    EXPECT_EQ(unpaired.load(), 0);
    probe = _display.probeSdfSurfaces(false);
    ASSERT_EQ(probe.size(), 1u);
    EXPECT_GE(probe.front().servedVersion, version + U64(swaps));
    EXPECT_EQ(_display.getSdfPendingCount(), 0);
}

TEST_F(GeoDisplayMarkersTest, AnotherNodesIsosurfaceIsNotShownWhileItsOwnIsMeshed)
{
    const GeoSceneIndexRefPtr index = GeoSceneIndex::New();
    _display.setGeometrySceneIndex(get_pointer(index));
    const NodePtr nodeA = nodeIdentity();
    const NodePtr nodeB = nodeIdentity();
    serveFrom(makeLevelSet(1.f), nodeA, 1);
    ASSERT_TRUE(syncUntilSurfacesLand());
    const PXR_NS::SdfPath path = surfacePath(index);
    ASSERT_FALSE(path.IsEmpty());
    const SurfaceRead first = readSurface(index->overlay()->GetPrim(path).dataSource);
    ASSERT_TRUE(first.served);
    EXPECT_GT(first.points, 0u);

    MeshGate gate;
    _display.setSdfMesherStartHook(gate.hook());
    serveFrom(makeLevelSet(0.6f), nodeB, 2);
    sync();
    ASSERT_TRUE(gate.waitStarted());
    sync();
    EXPECT_EQ(surfacePath(index), path);
    EXPECT_EQ(_display.getSdfPendingCount(), 1);
    const SurfaceRead pending = readSurface(index->overlay()->GetPrim(path).dataSource);
    EXPECT_EQ(pending.points, 0u);
    EXPECT_TRUE(pending.counts.empty());
    EXPECT_TRUE(pending.indices.empty());

    gate.release();
    ASSERT_TRUE(syncUntilSurfacesLand());
    _display.setSdfMesherStartHook(std::function<void()>());
    const SurfaceRead landed = readSurface(index->overlay()->GetPrim(path).dataSource);
    ASSERT_TRUE(landed.served);
    EXPECT_TRUE(landed.consistent());
    EXPECT_GT(landed.points, 0u);
    EXPECT_NE(landed.points, first.points);
}

TEST_F(GeoDisplayMarkersTest, AnEditOfTheSameNodeKeepsItsIsosurfaceWhileTheNewOneIsMeshed)
{
    const GeoSceneIndexRefPtr index = GeoSceneIndex::New();
    _display.setGeometrySceneIndex(get_pointer(index));
    const NodePtr node = nodeIdentity();
    serveFrom(makeLevelSet(1.f), node, 1);
    ASSERT_TRUE(syncUntilSurfacesLand());
    const PXR_NS::SdfPath path = surfacePath(index);
    ASSERT_FALSE(path.IsEmpty());
    const SurfaceRead first = readSurface(index->overlay()->GetPrim(path).dataSource);
    ASSERT_TRUE(first.served);
    EXPECT_GT(first.points, 0u);

    MeshGate gate;
    _display.setSdfMesherStartHook(gate.hook());
    serveFrom(makeLevelSet(0.6f), node, 2);
    sync();
    ASSERT_TRUE(gate.waitStarted());
    sync();
    EXPECT_EQ(_display.getSdfPendingCount(), 1);
    const SurfaceRead pending = readSurface(index->overlay()->GetPrim(path).dataSource);
    ASSERT_TRUE(pending.served);
    EXPECT_EQ(pending.points, first.points);
    EXPECT_EQ(pending.indices.size(), first.indices.size());

    gate.release();
    ASSERT_TRUE(syncUntilSurfacesLand());
    _display.setSdfMesherStartHook(std::function<void()>());
    const SurfaceRead landed = readSurface(index->overlay()->GetPrim(path).dataSource);
    ASSERT_TRUE(landed.served);
    EXPECT_TRUE(landed.consistent());
    EXPECT_NE(landed.points, first.points);
}

TEST_F(GeoDisplayMarkersTest, ADeletedNodesIsosurfaceIsNotShownWhileTheNextIsMeshed)
{
    const GeoSceneIndexRefPtr index = GeoSceneIndex::New();
    _display.setGeometrySceneIndex(get_pointer(index));
    NodePtr nodeA = nodeIdentity();
    const NodePtr nodeB = nodeIdentity();
    serveFrom(makeLevelSet(1.f), nodeA, 1);
    ASSERT_TRUE(syncUntilSurfacesLand());
    const PXR_NS::SdfPath path = surfacePath(index);
    ASSERT_FALSE(path.IsEmpty());
    const SurfaceRead first = readSurface(index->overlay()->GetPrim(path).dataSource);
    ASSERT_TRUE(first.served);
    EXPECT_GT(first.points, 0u);

    nodeA.reset();
    MeshGate gate;
    _display.setSdfMesherStartHook(gate.hook());
    serveFrom(makeLevelSet(0.6f), nodeB, 2);
    sync();
    ASSERT_TRUE(gate.waitStarted());
    sync();
    EXPECT_EQ(_display.getSdfPendingCount(), 1);
    const SurfaceRead pending = readSurface(index->overlay()->GetPrim(path).dataSource);
    EXPECT_EQ(pending.points, 0u);
    EXPECT_TRUE(pending.indices.empty());

    gate.release();
    ASSERT_TRUE(syncUntilSurfacesLand());
    _display.setSdfMesherStartHook(std::function<void()>());
    const SurfaceRead landed = readSurface(index->overlay()->GetPrim(path).dataSource);
    ASSERT_TRUE(landed.served);
    EXPECT_TRUE(landed.consistent());
    EXPECT_GT(landed.points, 0u);
    EXPECT_NE(landed.points, first.points);
}

TEST_F(GeoDisplayMarkersTest, AnIsosurfaceOfAnUnknownNodeIsNotShownWhileTheNewOneIsMeshed)
{
    _display.setSdfProbing(true);
    const NodePtr nodeA = nodeIdentity();
    const NodePtr nodeB = nodeIdentity();
    serveFrom(makeLevelSet(1.f), nodeA, 1);
    ASSERT_TRUE(syncUntilSurfacesLand());
    EXPECT_TRUE(_display.stagesGeometryLayer());
    std::vector<GeoSdfSurfaceProbe> probe = _display.probeSdfSurfaces(false);
    ASSERT_EQ(probe.size(), 1u);
    EXPECT_GT(probe.front().authored.points, 0LL);

    MeshGate gate;
    _display.setSdfMesherStartHook(gate.hook());
    // The layer converts B's detail, and A's is served before the sync asks whose it shows, so
    // the node of the detail converted is not known.
    bool hooked = false;
    _display.setLayerRefreshedHook([&]() {
        if (!hooked) {
            hooked = true;
            serveFrom(makeLevelSet(0.8f), nodeA, 3);
        }
    });
    serveFrom(makeLevelSet(0.6f), nodeB, 2);
    sync();
    _display.setLayerRefreshedHook(std::function<void()>());
    ASSERT_TRUE(hooked);
    ASSERT_TRUE(gate.waitStarted());
    EXPECT_EQ(_display.getSdfPendingCount(), 1);
    probe = _display.probeSdfSurfaces(false);
    ASSERT_EQ(probe.size(), 1u);
    EXPECT_FALSE(probe.front().ready);
    EXPECT_EQ(probe.front().authored.points, 0LL);
    EXPECT_EQ(probe.front().authored.faces, 0LL);
    if (probe.front().served) {
        EXPECT_EQ(probe.front().servedArrays.points, 0LL);
    }

    gate.release();
    ASSERT_TRUE(syncUntilSurfacesLand());
    _display.setSdfMesherStartHook(std::function<void()>());
    probe = _display.probeSdfSurfaces(false);
    ASSERT_EQ(probe.size(), 1u);
    EXPECT_TRUE(probe.front().ready);
    EXPECT_GT(probe.front().authored.points, 0LL);
}

TEST_F(GeoDisplayMarkersTest, AMovedPointAddsItsGuidesAgainWithoutCountingARebuild)
{
    const PXR_NS::SdfPath markers("/NatronGeometryDisplay/PointMarkers");
    const GeoSceneIndexRefPtr index = GeoSceneIndex::New();
    _display.setGeometrySceneIndex(get_pointer(index));
    const GeoDetailConstPtr quad = makeQuad();
    serve(quad);
    _display.setOptions(allGeometryGuides());
    sync();
    ASSERT_TRUE(bool(index->overlay()->GetPrim(markers).dataSource));
    const U64 rebuilds = _display.getRefreshRebuildCount();
    const U64 readds = _display.getRefreshReaddCount();

    PathNotices notices(markers);
    index->overlay()->AddObserver(PXR_NS::HdSceneIndexObserverPtr(&notices));
    const GeoDetailConstPtr movedQuad = withFirstPointMoved(quad);
    serve(movedQuad);
    sync();
    index->overlay()->RemoveObserver(PXR_NS::HdSceneIndexObserverPtr(&notices));

    // The renderer reads the prim again in full, counted as a re-add and not as a rebuild.
    const std::vector<std::string> expected { "added " + PXR_NS::HdPrimTypeTokens->points.GetString() };
    EXPECT_EQ(notices.notices, expected);
    EXPECT_EQ(_display.getRefreshRebuildCount(), rebuilds);
    EXPECT_GT(_display.getRefreshReaddCount(), readds);

    // A change no guide is drawn from adds none again.
    const U64 moved = _display.getRefreshReaddCount();
    serve(withPscale(movedQuad));
    sync();
    EXPECT_EQ(_display.getRefreshReaddCount(), moved);
    EXPECT_EQ(_display.getRefreshRebuildCount(), rebuilds);
}

TEST_F(GeoDisplayMarkersTest, ServedFogVolumeGetsAVolumeGuideAtItsPath)
{
    const GeoSceneIndexRefPtr index = GeoSceneIndex::New();
    _display.setGeometrySceneIndex(get_pointer(index));
    serve(makeFog());
    sync();
    EXPECT_EQ(_display.getSdfSurfaceCount(), 0);

    const std::shared_ptr<const GeoUsdConvert> convert = _display.componentConvert();
    ASSERT_TRUE(convert != nullptr);
    PXR_NS::SdfPath volume;
    for (std::size_t partition = 0; partition < convert->partitionCount(); ++partition) {
        if (convert->partitionKind(partition) == eGeoUsdPrimVolume) {
            volume = convert->partitionPath(partition);
        }
    }
    ASSERT_FALSE(volume.IsEmpty());
    const PXR_NS::SdfPath path = index->indexPath(volume);
    const PXR_NS::HdSceneIndexPrim prim = index->GetPrim(path);
    ASSERT_EQ(prim.primType, PXR_NS::HdPrimTypeTokens->volume);

    // The sync collects the volume; its box is read after, off the syncing thread.
    _display.waitServedVolumeBoxes();
    const std::shared_ptr<const std::vector<SceneGuides::ServedVolume>> served = _display.servedVolumes();
    ASSERT_TRUE(served != nullptr);
    ASSERT_EQ(served->size(), 1u);
    const SceneGuides::ServedVolume& servedVolume = served->front();
    EXPECT_EQ(servedVolume.path, volume.GetString());
    ASSERT_TRUE(servedVolume.instances != nullptr);
    EXPECT_EQ(servedVolume.instances->size(), 1u);
    std::vector<SceneGuides::Guide> guides;
    SceneGuides::appendServedVolumeGuides(servedVolume, &guides);
    ASSERT_EQ(guides.size(), 1u);
    const SceneGuides::Guide& guide = guides.front();
    EXPECT_EQ(guide.kind, SceneGuides::eGuideKindVolume);
    EXPECT_EQ(guide.path, volume.GetString());
    EXPECT_EQ(guide.segments.size(), 24u);
    const PXR_NS::GfRange3d world = guide.bounds.ComputeAlignedRange();
    ASSERT_FALSE(world.IsEmpty());
    EXPECT_TRUE(world.Contains(PXR_NS::GfVec3d(2.875, -0.125, -0.125))) << world;
    EXPECT_GT(world.GetMin()[0], 2.) << world;
    EXPECT_LT(world.GetMax()[0], 3.75) << world;

    // A click through the volume's centre picks it by its box, unless it is not shown.
    PXR_NS::GfVec3d entering, leaving;
    const PXR_NS::GfRay ray(PXR_NS::GfVec3d(2.875, -0.125, 10.), PXR_NS::GfVec3d(0., 0., -1.));
    EXPECT_EQ(SceneGuides::hitVolume(ray, *served, std::vector<int> { 0 }, &entering, &leaving), 0);
    EXPECT_EQ(SceneGuides::hitVolume(ray, *served, std::vector<int>(), &entering, &leaving), -1);

    // A staged volume naming the same field file keeps its guide from the stage, with the same box.
    const PXR_NS::HdVolumeFieldBindingSchema binding = PXR_NS::HdVolumeFieldBindingSchema::GetFromParent(prim.dataSource);
    const PXR_NS::TfTokenVector names = binding.GetVolumeFieldBindingNames();
    ASSERT_EQ(names.size(), 1u);
    ASSERT_TRUE(bool(binding.GetVolumeFieldBinding(names.front())));
    const PXR_NS::HdSceneIndexPrim field = index->GetPrim(binding.GetVolumeFieldBinding(names.front())->GetTypedValue(0.f));
    const PXR_NS::HdVolumeFieldSchema fieldSchema = PXR_NS::HdVolumeFieldSchema::GetFromParent(field.dataSource);
    ASSERT_TRUE(bool(fieldSchema.GetFilePath()));
    ASSERT_TRUE(bool(fieldSchema.GetFieldName()));
    const std::string file = fieldSchema.GetFilePath()->GetTypedValue(0.f).GetResolvedPath();
    ASSERT_FALSE(file.empty());
    const PXR_NS::UsdStageRefPtr stage = PXR_NS::UsdStage::CreateInMemory();
    const PXR_NS::UsdVolVolume stagedVolume = PXR_NS::UsdVolVolume::Define(stage, PXR_NS::SdfPath("/staged"));
    const PXR_NS::UsdVolOpenVDBAsset asset = PXR_NS::UsdVolOpenVDBAsset::Define(stage, PXR_NS::SdfPath("/staged/density"));
    asset.CreateFilePathAttr().Set(PXR_NS::SdfAssetPath(file));
    asset.CreateFieldNameAttr().Set(fieldSchema.GetFieldName()->GetTypedValue(0.f));
    stagedVolume.CreateFieldRelationship(PXR_NS::TfToken("density"), asset.GetPath());
    const std::vector<SceneGuides::Guide> staged = SceneGuides::buildGuides(stage, SceneGuides::findGuidePrims(stage), PXR_NS::UsdTimeCode::Default(), 1.);
    ASSERT_EQ(staged.size(), 1u);
    EXPECT_EQ(staged.front().kind, SceneGuides::eGuideKindVolume);
    EXPECT_EQ(staged.front().path, "/staged");
    EXPECT_EQ(staged.front().bounds.ComputeAlignedRange(), world);

    // Geometry without the volume takes its guide away, as does taking the display off the index.
    serve(makeQuad());
    sync();
    _display.waitServedVolumeBoxes();
    ASSERT_TRUE(_display.servedVolumes() != nullptr);
    EXPECT_TRUE(_display.servedVolumes()->empty());
    serve(makeFog());
    sync();
    _display.waitServedVolumeBoxes();
    ASSERT_EQ(_display.servedVolumes()->size(), 1u);
    EXPECT_FALSE(_display.servedVolumes()->front().box.IsEmpty());
    _display.setGeometrySceneIndex(nullptr);
    sync();
    _display.waitServedVolumeBoxes();
    EXPECT_TRUE(_display.servedVolumes()->empty());
}

TEST_F(GeoDisplayMarkersTest, PackedFogVolumeGetsAGuidePerInstance)
{
    const GeoSceneIndexRefPtr index = GeoSceneIndex::New();
    _display.setGeometrySceneIndex(get_pointer(index));
    serve(makeFogCopies());
    sync();
    EXPECT_EQ(_display.getSdfSurfaceCount(), 0);

    const PXR_NS::SdfPathVector volumes = index->volumePaths();
    ASSERT_EQ(volumes.size(), 1u);
    const PXR_NS::HdSceneIndexPrim prim = index->GetPrim(volumes.front());
    ASSERT_EQ(prim.primType, PXR_NS::HdPrimTypeTokens->volume);
    const PXR_NS::SdfPath origin = PXR_NS::HdPrimOriginSchema::GetFromParent(prim.dataSource).GetOriginPath(PXR_NS::HdPrimOriginSchemaTokens->scenePath);
    ASSERT_FALSE(origin.IsEmpty());

    _display.waitServedVolumeBoxes();
    const std::shared_ptr<const std::vector<SceneGuides::ServedVolume>> served = _display.servedVolumes();
    ASSERT_TRUE(served != nullptr);
    // One box and a transform per instance, not a guide per instance.
    ASSERT_EQ(served->size(), 1u);
    EXPECT_EQ(served->front().path, origin.GetString());
    ASSERT_TRUE(served->front().instances != nullptr);
    ASSERT_EQ(served->front().instances->size(), 3u);
    std::vector<SceneGuides::Guide> guides;
    SceneGuides::appendServedVolumeGuides(served->front(), &guides);
    ASSERT_EQ(guides.size(), 3u);
    for (int i = 0; i < 3; ++i) {
        const SceneGuides::Guide& guide = guides[std::size_t(i)];
        EXPECT_EQ(guide.kind, SceneGuides::eGuideKindVolume) << i;
        EXPECT_EQ(guide.path, origin.GetString()) << i;
        EXPECT_EQ(guide.segments.size(), 24u) << i;
        const double x = 2.875 + 2. * double(i);
        const PXR_NS::GfRange3d world = guide.bounds.ComputeAlignedRange();
        EXPECT_TRUE(world.Contains(PXR_NS::GfVec3d(x, -0.125, -0.125))) << i << " " << world;
        EXPECT_GT(world.GetMin()[0], x - 0.875) << i << " " << world;
        EXPECT_LT(world.GetMax()[0], x + 0.875) << i << " " << world;

        // A click through any instance's centre picks the volume, entering that instance's box.
        PXR_NS::GfVec3d entering, leaving;
        const PXR_NS::GfRay ray(PXR_NS::GfVec3d(x, -0.125, 10.), PXR_NS::GfVec3d(0., 0., -1.));
        EXPECT_EQ(SceneGuides::hitVolume(ray, *served, std::vector<int> { 0 }, &entering, &leaving), 0) << i;
        EXPECT_GT(entering[0], world.GetMin()[0] - 1e-9) << i;
        EXPECT_LT(entering[0], world.GetMax()[0] + 1e-9) << i;
    }
}

TEST_F(GeoDisplayMarkersTest, AFogVolumePackedTwiceIsDrawnThroughBothInstancers)
{
    const GeoSceneIndexRefPtr index = GeoSceneIndex::New();
    _display.setGeometrySceneIndex(get_pointer(index));
    serve(makeFogCopiesOfCopies());
    sync();

    const PXR_NS::SdfPathVector volumes = index->volumePaths();
    ASSERT_EQ(volumes.size(), 1u);
    const PXR_NS::HdSceneIndexPrim prim = index->GetPrim(volumes.front());
    ASSERT_EQ(prim.primType, PXR_NS::HdPrimTypeTokens->volume);
    const PXR_NS::SdfPath origin = PXR_NS::HdPrimOriginSchema::GetFromParent(prim.dataSource).GetOriginPath(PXR_NS::HdPrimOriginSchemaTokens->scenePath);
    ASSERT_FALSE(origin.IsEmpty());

    std::vector<std::pair<double, double>> expected;
    for (int i = 0; i < 3; ++i) {
        for (int j = 0; j < 2; ++j) {
            expected.emplace_back(2. * double(i), 3. * double(j));
        }
    }
    const std::vector<PXR_NS::GfMatrix4d> drawn = SceneGuides::drawnTransforms(*index, volumes.front());
    std::vector<std::pair<double, double>> moves;
    for (const PXR_NS::GfMatrix4d& m : drawn) {
        const PXR_NS::GfVec3d t = m.ExtractTranslation();
        EXPECT_EQ(t[2], 0.) << m;
        moves.emplace_back(t[0], t[1]);
    }
    std::sort(moves.begin(), moves.end());
    EXPECT_EQ(moves, expected);

    _display.waitServedVolumeBoxes();
    const std::shared_ptr<const std::vector<SceneGuides::ServedVolume>> served = _display.servedVolumes();
    ASSERT_TRUE(served != nullptr);
    ASSERT_EQ(served->size(), 1u);
    EXPECT_EQ(served->front().path, origin.GetString());
    ASSERT_TRUE(served->front().instances != nullptr);
    EXPECT_EQ(*served->front().instances, drawn);
    std::vector<SceneGuides::Guide> guides;
    SceneGuides::appendServedVolumeGuides(served->front(), &guides);
    ASSERT_EQ(guides.size(), 6u);
    for (const std::pair<double, double>& move : expected) {
        const PXR_NS::GfVec3d centre(2.875 + move.first, -0.125 + move.second, -0.125);
        const std::size_t inside = std::size_t(std::count_if(guides.begin(), guides.end(), [&](const SceneGuides::Guide& guide) {
            return guide.bounds.ComputeAlignedRange().Contains(centre);
        }));
        EXPECT_EQ(inside, 1u) << centre;

        PXR_NS::GfVec3d entering, leaving;
        const PXR_NS::GfRay ray(PXR_NS::GfVec3d(centre[0], centre[1], 10.), PXR_NS::GfVec3d(0., 0., -1.));
        EXPECT_EQ(SceneGuides::hitVolume(ray, *served, std::vector<int> { 0 }, &entering, &leaving), 0) << centre;
    }
}

TEST(GeoDisplayOptionsVisualisers, EqualityFollowsAVisualiserEdit)
{
    GeoDisplayOptions a;
    GeoVisualiser v;
    v.attribute = "Cd";
    a.visualisers.push_back(v);
    GeoDisplayOptions b = a;
    EXPECT_TRUE(a == b);

    b.visualisers[0].rangeMax = 2.;
    EXPECT_FALSE(a == b);

    b = a;
    b.visualisers[0].active = false;
    EXPECT_FALSE(a == b);

    b = a;
    b.showVisualisers = false;
    EXPECT_FALSE(a == b);

    b = a;
    b.visualisers.clear();
    EXPECT_FALSE(a == b);
}

namespace {

// The scene index's phases in the order they ended, each with its time, and the bounds of the
// edit between them.
struct PhaseLog {
    struct Entry {
        std::string phase;
        double ms = 0.;
    };

    void note(const std::string& phase,
              double ms = 0.)
    {
        std::lock_guard<std::mutex> lock(mutex);
        phases.push_back(Entry { phase, ms });
    }

    std::vector<Entry> take()
    {
        std::lock_guard<std::mutex> lock(mutex);
        std::vector<Entry> taken;
        taken.swap(phases);

        return taken;
    }

    std::mutex mutex;
    std::vector<Entry> phases;
};

double
millisecondsOf(const std::function<void()>& step)
{
    const std::chrono::steady_clock::time_point start = std::chrono::steady_clock::now();
    step();

    return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
}

struct MoveTiming {
    std::vector<PhaseLog::Entry> phases;
    double prepareMs = 0.;
    double editMs = 0.;
    // The geoCommit phases reported inside the edit: the scene index's share of it.
    double commitMs = 0.;
};

} // namespace

// A view's sync prepares the move before it takes the stage lock, so the edit made under the lock
// only commits: the snapshot and the diff are worked out before it starts.
TEST_F(GeoDisplayMarkersTest, APreparedMoveLeavesOnlyTheCommitToTheEdit)
{
    PhaseLog log;
    const GeoSceneIndexRefPtr index = GeoSceneIndex::New();
    index->setTimingCallback([&log](const char* phase, double ms) {
        log.note(phase, ms);
    });
    _display.setGeometrySceneIndex(get_pointer(index));

    const auto syncMove = [&](int side, bool labelsShown, MoveTiming* timing) {
        GeoDisplayOptions options;
        options.markers.categories[eViewerMarkerCategoryDisplayed].shown[eViewerMarkerPointNumbers] = labelsShown;
        _display.setOptions(options);
        serve(GeoSceneIndexFixtures::makeQuadGrid(side, 0.));
        sync();
        const GeoDetailConstPtr moved = GeoSceneIndexFixtures::makeQuadGrid(side, 1.);
        serve(moved);
        log.take();
        std::string error;
        _stage.sync(_display.stagedPayload(_payload, &error));
        EXPECT_TRUE(error.empty()) << error;
        const U64 prepared = _display.getPreparedLabelCollectCount();
        timing->prepareMs = millisecondsOf([&]() { _display.prepareEdits(); });
        if (labelsShown) {
            EXPECT_EQ(_display.getPreparedLabelCollectCount(), prepared + 1) << "the shown labels were not collected by the preparation";
        }
        const U64 collected = _display.getLabelCollectCount();
        log.note("editStage begin");
        timing->editMs = millisecondsOf([&]() { _display.editStage(_stage, nullptr); });
        log.note("editStage end");
        EXPECT_EQ(_display.getLabelCollectCount(), collected) << "labels were collected inside the edit";
        const std::shared_ptr<const GeoUsdConvert> served = index->convert();
        EXPECT_TRUE(served && (served->detail() == moved));
        timing->phases = log.take();
    };

    // The phase names catch the preparation redone in the edit; the commit's time catches work in
    // it that no phase reports.
    const auto checkSplit = [&](MoveTiming* timing, const char* label) {
        const std::vector<PhaseLog::Entry>& phases = timing->phases;
        const auto at = [&phases](const std::string& phase) {
            return std::find_if(phases.begin(), phases.end(), [&phase](const PhaseLog::Entry& e) { return e.phase == phase; }) - phases.begin();
        };
        const std::ptrdiff_t begin = at("editStage begin"), end = at("editStage end");
        ASSERT_LT(end, std::ptrdiff_t(phases.size())) << label;
        for (const char* phase : { "geoSnapshot", "geoCompare" }) {
            EXPECT_LT(at(phase), begin) << label << ": " << phase << " was not reported before the edit";
        }
        bool committed = false;
        for (std::ptrdiff_t i = begin + 1; i < end; ++i) {
            const PhaseLog::Entry& entry = phases[std::size_t(i)];
            EXPECT_TRUE((entry.phase == "geoSend") || (entry.phase == "geoCommit")) << label << ": " << entry.phase << " ran in the edit";
            if (entry.phase == "geoCommit") {
                committed = true;
                timing->commitMs += entry.ms;
            }
        }
        EXPECT_TRUE(committed) << label << ": the edit did not commit";
        EXPECT_EQ(index->staleCommitCount(), 0u) << label;
        EXPECT_LT(timing->commitMs, timing->prepareMs / 4.) << label << ": the commit took " << timing->commitMs << " ms against a preparation of " << timing->prepareMs << " ms";
    };

    MoveTiming fewer;
    syncMove(448, false, &fewer);
    checkSplit(&fewer, "200k points");

    MoveTiming fewerLabelled;
    syncMove(448, true, &fewerLabelled);
    checkSplit(&fewerLabelled, "200k points, point numbers shown");

#ifndef DEBUG
    MoveTiming more;
    syncMove(1000, false, &more);
    checkSplit(&more, "1M points");
    std::cout << "[ MEASURE  ] 1M points: prepareEdits " << more.prepareMs << " ms, editStage (the exclusive section) " << more.editMs
              << " ms, of which the scene index commit " << more.commitMs << " ms and the rest of the edit (guides, labels, volumes) "
              << (more.editMs - more.commitMs) << " ms" << std::endl;
    std::cout << "[ MEASURE  ] 200k points: editStage " << fewer.editMs << " ms with every marker hidden, " << fewerLabelled.editMs
              << " ms with point numbers shown" << std::endl;
#endif

    _display.setGeometrySceneIndex(nullptr);
    index->setTimingCallback({});
}

// Freeing the detail a move replaces, with its convert and the snapshot served from it, is left to
// finishEdits(), which a view's sync calls once it has released the exclusive lock.
TEST_F(GeoDisplayMarkersTest, WhatAMoveReplacesIsReleasedOnlyOnceTheEditFinishes)
{
    const GeoSceneIndexRefPtr index = GeoSceneIndex::New();
    _display.setGeometrySceneIndex(get_pointer(index));
    std::weak_ptr<const GeoDetail> first;
    {
        const GeoDetailConstPtr detail = GeoSceneIndexFixtures::makeQuadGrid(16, 0.);
        first = detail;
        serve(detail);
    }
    sync();
    EXPECT_FALSE(first.expired());

    const GeoDetailConstPtr moved = GeoSceneIndexFixtures::makeQuadGrid(16, 1.);
    serve(moved);
    std::string error;
    _stage.sync(_display.stagedPayload(_payload, &error));
    EXPECT_TRUE(error.empty()) << error;
    _display.prepareEdits();
    _display.editStage(_stage, nullptr);
    const std::shared_ptr<const GeoUsdConvert> served = index->convert();
    EXPECT_TRUE(served && (served->detail() == moved));
    EXPECT_FALSE(first.expired());

    _display.finishEdits();
    EXPECT_TRUE(first.expired());
    _display.setGeometrySceneIndex(nullptr);
}

namespace {

constexpr float kSphereVoxel = 0.1f;

GeoBounds
emptyBounds()
{
    return GeoBounds { { 1e30, 1e30, 1e30 }, { -1e30, -1e30, -1e30 } };
}

void
growBounds(GeoBounds* bounds,
           const std::array<double, 3>& p)
{
    for (int axis = 0; axis < 3; ++axis) {
        bounds->min[axis] = std::min(bounds->min[axis], p[axis]);
        bounds->max[axis] = std::max(bounds->max[axis], p[axis]);
    }
}

// The bounds of the polygons VDB Convert makes of @p grid.
GeoBounds
convertBounds(const openvdb::GridBase& grid)
{
    GeoDetailBuilder out;
    std::string error;
    EXPECT_TRUE(geoSdfToPolygons(grid, GeoSdfToPolygonsParams(), nullptr, out, &error)) << error;
    const GeoDetail polygons = out.finish();
    EXPECT_GT(polygons.pointCount(), GeoIndex(0));
    GeoBounds bounds = emptyBounds();
    polygons.pointMap().forEachLive([&](GeoIndex /*index*/, GeoOffset point) {
        growBounds(&bounds, polygons.pointPosition(point));
    });

    return bounds;
}

// The world-space bounds of the isosurface @p prim draws: its points under its own transform.
bool
drawnBounds(const PXR_NS::HdSceneIndexPrim& prim,
            GeoBounds* bounds)
{
    if (!prim.dataSource) {
        return false;
    }
    PXR_NS::HdPrimvarsSchema primvars = PXR_NS::HdPrimvarsSchema::GetFromParent(prim.dataSource);
    const PXR_NS::HdSampledDataSourceHandle points = primvars.GetPrimvar(PXR_NS::HdPrimvarsSchemaTokens->points).GetPrimvarValue();
    PXR_NS::HdXformSchema xform = PXR_NS::HdXformSchema::GetFromParent(prim.dataSource);
    if (!points || !xform.GetMatrix()) {
        return false;
    }
    const PXR_NS::VtValue value = points->GetValue(0.f);
    if (!value.IsHolding<PXR_NS::VtVec3fArray>() || value.UncheckedGet<PXR_NS::VtVec3fArray>().empty()) {
        return false;
    }
    const PXR_NS::GfMatrix4d world = xform.GetMatrix()->GetTypedValue(0.f);
    *bounds = emptyBounds();
    for (const PXR_NS::GfVec3f& p : value.UncheckedGet<PXR_NS::VtVec3fArray>()) {
        const PXR_NS::GfVec3d w = world.Transform(PXR_NS::GfVec3d(p[0], p[1], p[2]));
        growBounds(bounds, { w[0], w[1], w[2] });
    }

    return true;
}

void
expectBoundsNear(const GeoBounds& actual,
                 const GeoBounds& expected,
                 double tolerance)
{
    for (int axis = 0; axis < 3; ++axis) {
        EXPECT_NEAR(actual.min[axis], expected.min[axis], tolerance) << "axis " << axis;
        EXPECT_NEAR(actual.max[axis], expected.max[axis], tolerance) << "axis " << axis;
    }
}

// Level-set spheres of radius 1, each named and centred on x as given, as the one volume /geo/vol.
GeoDetail
sphereVolume(const std::vector<std::pair<std::string, float>>& spheres)
{
    geoInitializeOpenVDB();
    GeoDetailBuilder b;
    for (const std::pair<std::string, float>& sphere : spheres) {
        geoAppendVDB(b, openvdb::tools::createLevelSetSphere<openvdb::FloatGrid>(1.f, openvdb::Vec3f(sphere.second, 0.f, 0.f), kSphereVoxel), sphere.first);
    }
    GeoAttributeDesc pathDesc;
    pathDesc.name = "path";
    pathDesc.storage = eGeoStorageString;
    GeoAttribute& path = b.addAttribute(eGeoAttribClassPrimitive, pathDesc);
    for (std::size_t i = 0; i < spheres.size(); ++i) {
        path.setString(i, "/geo/vol");
    }

    return b.finish();
}

// The grids of @p detail's VDB primitives that are level sets.
std::vector<GeoVDBGridBaseConstPtr>
levelSetGrids(const GeoDetail& detail)
{
    std::vector<GeoVDBGridBaseConstPtr> grids;
    detail.primitiveMap().forEachLive([&](GeoIndex /*index*/, GeoOffset prim) {
        if (detail.primitiveType(prim) != eGeoPrimitiveVDB) {
            return;
        }
        const GeoVDBGridBaseConstPtr& grid = geoVDBGrid(detail, prim);
        if (grid && (grid->getGridClass() == openvdb::GRID_LEVEL_SET)) {
            grids.push_back(grid);
        }
    });

    return grids;
}

} // namespace

// The viewer meshes every level set of a volume into one surface, so a B sphere left on the
// output would be drawn over the difference.
TEST_F(GeoDisplayMarkersTest, SdfDifferenceIsOneLevelSetDrawnAsConvertMeshesIt)
{
    for (const bool bOnItsOwnInput : { true, false }) {
        SCOPED_TRACE(bOnItsOwnInput ? "B on its own input" : "B on the A input");
        VDBCombineParams params;
        params.operation = eVDBCombineOperationSdfDifference;
        GeoDetail bDetail;
        GeoDetailBuilder builder(bOnItsOwnInput ? sphereVolume({ { "surface", 0.f } }) : sphereVolume({ { "a", 0.f }, { "b", 0.8f } }));
        if (bOnItsOwnInput) {
            bDetail = sphereVolume({ { "surface", 0.8f } });
        } else {
            params.groupA = "a";
            params.groupB = "b";
            params.combinePairs = false;
        }
        std::string error;
        ASSERT_TRUE(VDBCombine::apply(builder, params, bOnItsOwnInput ? &bDetail : nullptr, nullptr, &error)) << error;
        const GeoDetailConstPtr out = std::make_shared<const GeoDetail>(builder.finish());

        const std::vector<GeoVDBGridBaseConstPtr> grids = levelSetGrids(*out);
        ASSERT_EQ(grids.size(), 1u);
        EXPECT_EQ(out->primitiveCount(), GeoIndex(1));
        const openvdb::GridBase& grid = *grids.front();
        const double voxel = grid.voxelSize()[0];
        const GeoBounds expected = convertBounds(grid);
        // B, centred on x = 0.8, cuts A off at the plane x = 0.4 where the two spheres meet.
        EXPECT_LT(expected.max[0], 0.4 + 2. * voxel);

        GeoVDBDisplayMesh mesh;
        ASSERT_TRUE(geoMeshVDBForDisplay(grid, kGeoVDBDisplayAdaptivity, &mesh));
        expectBoundsNear(mesh.bounds, expected, voxel);

        const GeoSceneIndexRefPtr index = GeoSceneIndex::New();
        _display.setGeometrySceneIndex(get_pointer(index));
        serve(out);
        ASSERT_TRUE(syncUntilSurfacesLand());
        EXPECT_EQ(_display.getSdfSurfaceCount(), 1);
        const PXR_NS::SdfPath path = surfacePath(index);
        ASSERT_FALSE(path.IsEmpty());
        GeoBounds drawn;
        ASSERT_TRUE(drawnBounds(index->overlay()->GetPrim(path), &drawn));
        expectBoundsNear(drawn, expected, voxel);
        _display.setGeometrySceneIndex(nullptr);
    }
}

namespace {

// /scene/vol, a level-set sphere of radius 1 in a volume translated by (0, 5, 0) under a parent
// translated by (10, 0, 0), its grid stored in @p dir.
PXR_NS::UsdStageRefPtr
transformedLevelSetStage(const QTemporaryDir& dir)
{
    geoInitializeOpenVDB();
    const std::string file = dir.path().toStdString() + "/moved-surface.vdb";
    std::string error;
    EXPECT_TRUE(geoWriteVDBFile(*openvdb::tools::createLevelSetSphere<openvdb::FloatGrid>(1.f, openvdb::Vec3f(0.f, 0.f, 0.f), kSphereVoxel), "surface", file, &error)) << error;
    const PXR_NS::UsdStageRefPtr stage = PXR_NS::UsdStage::CreateInMemory("moved-level-set.usda");
    PXR_NS::UsdGeomXform::Define(stage, PXR_NS::SdfPath("/scene")).AddTranslateOp().Set(PXR_NS::GfVec3d(10., 0., 0.));
    const PXR_NS::UsdVolVolume volume = PXR_NS::UsdVolVolume::Define(stage, PXR_NS::SdfPath("/scene/vol"));
    volume.AddTranslateOp().Set(PXR_NS::GfVec3d(0., 5., 0.));
    const PXR_NS::UsdVolOpenVDBAsset asset = PXR_NS::UsdVolOpenVDBAsset::Define(stage, PXR_NS::SdfPath("/scene/vol/surfaceGrid"));
    asset.CreateFilePathAttr().Set(PXR_NS::SdfAssetPath(file));
    asset.CreateFieldNameAttr().Set(PXR_NS::TfToken("surface"));
    volume.CreateFieldRelationship(PXR_NS::TfToken("surface"), asset.GetPath());

    return stage;
}

} // namespace

// Geometry read from a transformed USD prim records where it came from, but the viewer shows the
// detail as it is: the isosurface lies where VDB Convert puts the polygons of the same grid.
TEST_F(GeoDisplayMarkersTest, LevelSetReadFromATransformedUsdPrimIsDrawnWhereConvertPutsIt)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const PXR_NS::UsdStageRefPtr stage = transformedLevelSetStage(dir);
    const PXR_NS::UsdPrim prim = stage->GetPrimAtPath(PXR_NS::SdfPath("/scene/vol"));
    ASSERT_TRUE(bool(prim));
    PXR_NS::UsdGeomXformCache xforms;
    const PXR_NS::GfMatrix4d world = xforms.GetLocalToWorldTransform(prim);

    for (const bool baked : { true, false }) {
        SCOPED_TRACE(baked ? "baked into world space" : "in the prim's space");
        GeoDetailBuilder read;
        std::vector<std::string> warnings;
        std::string error;
        ASSERT_TRUE(geoUsdReadPrim(prim, PXR_NS::UsdTimeCode::Default(), baked ? &world : nullptr, read, &warnings, &error)) << error;
        const GeoDetailConstPtr detail = std::make_shared<const GeoDetail>(read.finish());
        ASSERT_TRUE(detail->findAttribute(eGeoAttribClassPrimitive, kGeoUsdSourcePathAttr) != nullptr);
        ASSERT_TRUE(detail->findAttribute(eGeoAttribClassPrimitive, kGeoUsdXformAttr) != nullptr);
        const std::vector<GeoVDBGridBaseConstPtr> grids = levelSetGrids(*detail);
        ASSERT_EQ(grids.size(), 1u);
        const openvdb::GridBase& grid = *grids.front();
        const double voxel = grid.voxelSize()[0];
        const GeoBounds expected = convertBounds(grid);
        EXPECT_NEAR(expected.min[0] + expected.max[0], baked ? 20. : 0., 2. * voxel);
        EXPECT_NEAR(expected.min[1] + expected.max[1], baked ? 10. : 0., 2. * voxel);

        const GeoSceneIndexRefPtr index = GeoSceneIndex::New();
        _display.setGeometrySceneIndex(get_pointer(index));
        serve(detail);
        ASSERT_TRUE(syncUntilSurfacesLand());
        const PXR_NS::SdfPath path = surfacePath(index);
        ASSERT_FALSE(path.IsEmpty());
        GeoBounds drawn;
        ASSERT_TRUE(drawnBounds(index->overlay()->GetPrim(path), &drawn));
        expectBoundsNear(drawn, expected, voxel);
        _display.setGeometrySceneIndex(nullptr);
    }
}
