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

#include <cmath>
#include <map>
#include <memory>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include <QImage>
#include <QPainter>

#include "Engine/GeoDetail.h"
#include "Engine/Nodes/Geometry/GeoSdfFileFormat.h"
#include "Engine/Nodes/Geometry/GeoViewerLayer.h"
#include "Engine/Nodes/Scene/SceneStage.h"
#include "Engine/ViewerMarkers.h"
#include "Gui/GeoDisplay.h"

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
        std::string error;
        ASSERT_TRUE(_layer.serve(detail, &_payload, &error)) << error;
    }

    // What a view's sync does: stages the display's layer over the geometry and lets it edit it.
    void sync()
    {
        _stage.sync(_display.stagedPayload(_payload));
        _display.editStage(_stage, nullptr);
    }

    GeoGuideSummary guide(const std::string& name) const
    {
        const std::map<std::string, GeoGuideSummary> summary = _display.getGuideSummary();
        const std::map<std::string, GeoGuideSummary>::const_iterator it = summary.find(name);

        return (it == summary.end()) ? GeoGuideSummary() : it->second;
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

    GeoViewerLayer _layer { "geo-display-markers-test" };
    ScenePayload _payload;
    SceneStage _stage;
    GeoDisplay _display;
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
