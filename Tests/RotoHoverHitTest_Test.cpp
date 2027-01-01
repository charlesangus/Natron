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
#include <chrono>
#include <cmath>
#include <iostream>
#include <list>
#include <string>
#include <utility>
#include <vector>

#include <gtest/gtest.h>

#include <QPointF>
#include <QString>

#include "BaseTest.h"

#include "Engine/AppInstance.h"
#include "Engine/Bezier.h"
#include "Engine/BezierCP.h"
#include "Engine/EffectInstance.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/OverlayDrawList.h"
#include "Engine/OverlaySupport.h"
#include "Engine/Project.h"
#include "Engine/RectD.h"
#include "Engine/RotoContext.h"
#include "Engine/RotoCurveContext.h"
#include "Engine/RotoItem.h"
#include "Engine/RotoPaint.h"
#include "Engine/RotoPaintInteract.h"
#include "Engine/Transform.h"
#include "Engine/ViewIdx.h"

NATRON_NAMESPACE_USING

namespace {

// One screen pixel is one canonical unit. Draws are recorded, not rendered.
class RecordingViewport
    : public OverlaySupport {
public:
    std::vector<const OverlayDrawList*> drawn;

    virtual void swapOpenGLBuffers() OVERRIDE FINAL { }

    virtual void redraw() OVERRIDE FINAL { }

    virtual void getViewportSize(double& width, double& height) const OVERRIDE FINAL
    {
        width = 1000.;
        height = 1000.;
    }

    virtual void getPixelScale(double& xScale, double& yScale) const OVERRIDE FINAL
    {
        xScale = 1.;
        yScale = 1.;
    }

#ifdef OFX_EXTENSIONS_NATRON
    virtual double getScreenPixelRatio() const OVERRIDE FINAL { return 1.; }
#endif

    virtual void getBackgroundColour(double& r, double& g, double& b) const OVERRIDE FINAL
    {
        r = g = b = 0.;
    }

    virtual void saveOpenGLContext() OVERRIDE FINAL { }

    virtual void restoreOpenGLContext() OVERRIDE FINAL { }

    virtual RectD getViewportRect() const OVERRIDE FINAL { return RectD(0., 0., 1000., 1000.); }

    virtual void getCursorPosition(double& x, double& y) const OVERRIDE FINAL
    {
        x = y = 0.;
    }

    virtual void toWidgetCoordinates(double* /*x*/, double* /*y*/) const OVERRIDE FINAL { }

    virtual void toCanonicalCoordinates(double* /*x*/, double* /*y*/) const OVERRIDE FINAL { }

    virtual void drawOverlayDrawList(const OverlayDrawList& list, const OverlayDrawState& /*state*/) OVERRIDE FINAL { drawn.push_back(&list); }

    virtual int getWidgetFontHeight() const OVERRIDE FINAL { return 10; }

    virtual int getStringWidthForCurrentFont(const std::string& string) const OVERRIDE FINAL { return (int)string.size() * 6; }
};

KnobDoublePtr
translateKnobOf(const std::list<KnobIPtr>& knobs)
{
    for (std::list<KnobIPtr>::const_iterator it = knobs.begin(); it != knobs.end(); ++it) {
        if ((*it)->getName() == "translate") {
            return std::dynamic_pointer_cast<KnobDouble>(*it);
        }
    }

    return KnobDoublePtr();
}

// Everything a hover's hit tests decide, each test asked on its own as well as through the hover,
// which stops at the first that hits.
struct HoverResult {
    bool didSomething = false;
    int hoverState = 0;
    int cursor = 0;
    BezierCPPtr hoveredBarCp, hoveredBarFp;

    BezierPtr nearbyBezier;
    int nearbyBezierIndex = -1;
    double nearbyBezierT = -1.;
    bool nearbyBezierFeather = false;

    std::vector<int> pointIndices;
    std::vector<std::pair<BezierCPPtr, BezierCPPtr>> points;

    BezierCPPtr barCp, barFp;
};

bool
operator==(const HoverResult& a,
           const HoverResult& b)
{
    return (a.didSomething == b.didSomething) && (a.hoverState == b.hoverState) && (a.cursor == b.cursor) && (a.hoveredBarCp == b.hoveredBarCp) && (a.hoveredBarFp == b.hoveredBarFp) && (a.nearbyBezier == b.nearbyBezier) && (a.nearbyBezierIndex == b.nearbyBezierIndex) && (a.nearbyBezierT == b.nearbyBezierT) && (a.nearbyBezierFeather == b.nearbyBezierFeather) && (a.pointIndices == b.pointIndices) && (a.points == b.points) && (a.barCp == b.barCp) && (a.barFp == b.barFp);
}

// Hit tests take their exact path while one of these lives.
class ExactHitTests {
public:
    ExactHitTests() { Bezier::setOverlayHitBoxesEnabled(false); }

    ~ExactHitTests() { Bezier::setOverlayHitBoxesEnabled(true); }
};

} // namespace

// Feathered 4-point squares on a grid, every shape and every point selected. Tens of shapes are
// enough for the boxes to reject most of them, and the equality suites run each hover on both the
// boxed and the exact path, whose cost grows with the shape count, so they keep the grid small; the
// RotoHoverSpeed suites build the 500 shapes their bounds are budgets for.
class RotoHoverHitTest
    : public BaseTest {
protected:
    virtual int pointsPerShape() const
    {
        return 4;
    }

    virtual int columns() const
    {
        return 10;
    }

    virtual int rows() const
    {
        return 5;
    }

    // Not a multiple of the 40-unit pitch, so that the grid lands on different spots of each shape.
    virtual double gridStep() const
    {
        return 31.;
    }

    int shapeCount() const
    {
        return columns() * rows();
    }

    void SetUp() OVERRIDE
    {
        const std::chrono::steady_clock::time_point setupStart = std::chrono::steady_clock::now();
        BaseTest::SetUp();
        Bezier::setOverlayHitBoxesEnabled(true);
        getApp()->getProject()->reset(false, true);

        _node = createNode(QString::fromUtf8(PLUGINID_NATRON_ROTO));
        ASSERT_NE(_node, nullptr);
        _effect = _node->getEffectInstance();
        RotoPaint* roto = dynamic_cast<RotoPaint*>(_effect.get());
        ASSERT_NE(roto, nullptr);
        _ui = roto->getInteract();
        ASSERT_NE(_ui, nullptr);
        _context = _node->getRotoContext();
        ASSERT_NE(_context, nullptr);
        _time = _context->getTimelineCurrentTime();
        const int points = pointsPerShape();
        const int shapes = shapeCount();
        buildShapes(points, shapes);
        if (HasFatalFailure()) {
            return;
        }

        // As the interact's select-all does: every shape, then every point of the selected shapes.
        _context->clearSelection(RotoItem::eSelectionReasonOther);
        _ui->selectedItems.clear();
        for (std::size_t i = 0; i < _shapes.size(); ++i) {
            _context->select(_shapes[i], RotoItem::eSelectionReasonOverlayInteract);
            _ui->selectedItems.push_back(_shapes[i]);
        }
        _ui->selectedCps.clear();
        for (std::size_t i = 0; i < _shapes.size(); ++i) {
            const std::list<BezierCPPtr>& cps = _shapes[i]->getControlPoints();
            const std::list<BezierCPPtr>& fps = _shapes[i]->getFeatherPoints();
            ASSERT_EQ(cps.size(), fps.size());
            std::list<BezierCPPtr>::const_iterator cp = cps.begin();
            for (std::list<BezierCPPtr>::const_iterator fp = fps.begin(); fp != fps.end(); ++fp, ++cp) {
                _ui->selectedCps.push_back(std::make_pair(*cp, *fp));
            }
        }
        _ui->computeSelectedCpsBBOX();
        ASSERT_EQ((std::size_t)shapes, _ui->selectedItems.size());
        ASSERT_EQ((std::size_t)shapes * points, _ui->selectedCps.size());
        _effect->setCurrentViewportForOverlays_public(&_viewport);

        // The draw keeps each shape's polygons, which the hit tests then reject shapes with.
        _viewport.drawn.clear();
        _ui->drawCurvesOverlay(_time);
        std::cout << ::testing::UnitTest::GetInstance()->current_test_info()->test_case_name() << " setup: "
                  << shapes << " shapes of " << points << " points in "
                  << std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - setupStart).count()
                  << " ms" << std::endl;
    }

    // One render tree refresh for the whole grid instead of one per shape.
    void buildShapes(int points,
                     int shapes)
    {
        RotoTreeRefreshScope batch(_context);
        if (points == 4) {
            const double size = 30.;
            const double feather = 3.;
            for (int i = 0; i < shapes; ++i) {
                const double x = 5. + 40. * (i % columns());
                const double y = 995. - 40. * (i / columns());
                BezierPtr shape = _context->makeSquare(x, y, size, _time);
                ASSERT_NE(shape, nullptr);
                // Corners in makeSquare's order: top left, top right, bottom right, bottom left.
                shape->moveFeatherByIndex(0, _time, -feather, feather);
                shape->moveFeatherByIndex(1, _time, feather, feather);
                shape->moveFeatherByIndex(2, _time, feather, -feather);
                shape->moveFeatherByIndex(3, _time, -feather, -feather);
                _shapes.push_back(shape);
            }
            // Handles on a few shapes, so that tangents can be hovered and their curves bulge.
            for (int i : tangentShapes()) {
                _shapes[i]->moveRightBezierPoint(0, _time, 6., 4.);
                _shapes[i]->moveLeftBezierPoint(2, _time, -5., -7.);
            }
        } else {
            for (int i = 0; i < shapes; ++i) {
                BezierPtr shape = makeCircle(centreOf(i), points);
                ASSERT_NE(shape, nullptr);
                ASSERT_EQ(points, shape->getControlPointsCount());
                _shapes.push_back(shape);
            }
            // Handles pulled out past the feather, farther than the point tolerance from every
            // point along x or y, so that hovering them reaches the tangent test: diagonal ones
            // into the corner where four shapes meet, and on the grid's corner shapes ones
            // reaching out of the grid.
            for (int i : tangentShapes()) {
                for (int k : tangentPointsOf(i)) {
                    const double a = angleOf(k, points);
                    const double length = isGridCorner(i) && (k % (points / 4) == 0) ? 20. : (20. * std::sqrt(2.) - kRadius);
                    _shapes[i]->moveRightBezierPoint(k, _time, length * std::cos(a), length * std::sin(a));
                }
            }
        }
    }

    void TearDown() OVERRIDE
    {
        Bezier::setOverlayHitBoxesEnabled(true);
        if (_effect) {
            _effect->setCurrentViewportForOverlays_public(NULL);
        }
        _ui.reset();
        _shapes.clear();
        _context.reset();
        _effect.reset();
        _node.reset();
        getApp()->getProject()->reset(false, true);
        BaseTest::TearDown();
    }

    // Small enough that where four shapes meet is farther than the point tolerance from every
    // point along x or y.
    static constexpr double kRadius = 10.;
    static constexpr double kFeather = 2.;

    QPointF centreOf(int shape) const
    {
        return QPointF(20. + 40. * (shape % columns()), 980. - 40. * (shape / columns()));
    }

    static double angleOf(int point,
                          int points)
    {
        return 2. * M_PI * point / points;
    }

    bool isGridCorner(int shape) const
    {
        return (shape == 0) || (shape == shapeCount() - 1);
    }

    // Away from every edge of the grid.
    int interiorShape() const
    {
        return (rows() / 2) * columns() + columns() / 2 + 1;
    }

    std::vector<int> tangentShapes() const
    {
        return std::vector<int> { 0, interiorShape(), shapeCount() - 1 };
    }

    // The points of a 24-point shape whose handles are pulled out: the diagonals, and on the grid's
    // corner shapes the ones facing out of the grid.
    std::vector<int> tangentPointsOf(int shape) const
    {
        std::vector<int> points { 3, 9, 15, 21 };
        if (shape == 0) {
            points.push_back(12);
        } else if (shape == shapeCount() - 1) {
            points.push_back(0);
            points.push_back(18);
        }

        return points;
    }

    // A finished circle of points points with its feather kFeather outside it.
    BezierPtr makeCircle(const QPointF& centre,
                         int points)
    {
        BezierPtr shape = _context->makeBezier(centre.x() + kRadius, centre.y(), "Bezier", _time, false);
        if (!shape) {
            return shape;
        }
        for (int k = 1; k < points; ++k) {
            const double a = angleOf(k, points);
            shape->addControlPoint(centre.x() + kRadius * std::cos(a), centre.y() + kRadius * std::sin(a), _time);
        }
        shape->setCurveFinished(true);
        for (int k = 0; k < points; ++k) {
            const double a = angleOf(k, points);
            shape->moveFeatherByIndex(k, _time, kFeather * std::cos(a), kFeather * std::sin(a));
        }

        return shape;
    }

    std::size_t shapesWithCachedBox() const
    {
        std::size_t count = 0;
        for (std::size_t i = 0; i < _shapes.size(); ++i) {
            Transform::Matrix3x3 transform;
            RectD box;
            if (_shapes[i]->getCachedOverlayBBox(_time, &transform, &box)) {
                ++count;
            }
        }

        return count;
    }

    // Starts every hover from no hover, so that each position's result is its own.
    void resetHover()
    {
        _ui->hoverState = eHoverStateNothing;
        _ui->featherBarBeingHovered = std::make_pair(BezierCPPtr(), BezierCPPtr());
    }

    // The wall time of one hover at pos, in ms.
    double timedHover(const QPointF& pos,
                      bool* didSomething = nullptr)
    {
        resetHover();
        const std::chrono::steady_clock::time_point start = std::chrono::steady_clock::now();
        const bool did = _ui->onOverlayPenMotion(_time, pos, 1., ++_timestamp);
        const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
        if (didSomething) {
            *didSomething = did;
        }

        return ms;
    }

    HoverResult hoverAt(const QPointF& pos)
    {
        HoverResult r;
        timedHover(pos, &r.didSomething);
        r.hoverState = (int)_ui->hoverState;
        r.cursor = (int)_ui->hoverCursor();
        r.hoveredBarCp = _ui->featherBarBeingHovered.first;
        r.hoveredBarFp = _ui->featherBarBeingHovered.second;

        const std::pair<double, double> pixelScale = _ui->getPixelScale();
        const double bezierTolerance = kBezierSelectionTolerance * pixelScale.first;
        const double cpTolerance = kControlPointSelectionTolerance * pixelScale.first;
        r.nearbyBezier = _context->isNearbyBezier(pos.x(), pos.y(), bezierTolerance, &r.nearbyBezierIndex, &r.nearbyBezierT, &r.nearbyBezierFeather);
        for (std::size_t i = 0; i < _shapes.size(); ++i) {
            int index = -1;
            r.points.push_back(_shapes[i]->isNearbyControlPoint(pos.x(), pos.y(), cpTolerance, Bezier::eControlPointSelectionPrefWhateverFirst, &index));
            r.pointIndices.push_back(index);
        }
        const std::pair<BezierCPPtr, BezierCPPtr> bar = _ui->isNearbyFeatherBar(_time, pixelScale, pos);
        r.barCp = bar.first;
        r.barFp = bar.second;

        return r;
    }

    QPointF positionOf(const BezierCPPtr& point) const
    {
        double x = 0., y = 0.;
        point->getPositionAtTime(true, _time, ViewIdx(0), &x, &y);

        return QPointF(x, y);
    }

    // Spots on and around one shape: its points, its feather points, along and beside its curve
    // and feather edges, along and past its feather bars, and on its tangent handles.
    void addShapePositions(const BezierPtr& shape,
                           std::vector<QPointF>* positions) const
    {
        const int count = shape->getControlPointsCount();
        for (int i = 0; i < count; ++i) {
            const BezierCPPtr cp = shape->getControlPointAtIndex(i);
            const BezierCPPtr fp = shape->getFeatherPointAtIndex(i);
            const BezierCPPtr nextCp = shape->getControlPointAtIndex((i + 1) % count);
            const BezierCPPtr nextFp = shape->getFeatherPointAtIndex((i + 1) % count);
            const QPointF c = positionOf(cp);
            const QPointF f = positionOf(fp);
            const QPointF midCurve = 0.5 * (c + positionOf(nextCp));
            const QPointF midFeather = 0.5 * (f + positionOf(nextFp));
            positions->push_back(c);
            positions->push_back(f);
            const double offsets[] = { 0., 1.5, 4.5, 14. };
            for (double d : offsets) {
                positions->push_back(midCurve + QPointF(d, d));
                positions->push_back(midCurve - QPointF(d, d));
                positions->push_back(midFeather + QPointF(d, -d));
            }
            QPointF out = f - c;
            const double length = std::sqrt(out.x() * out.x() + out.y() * out.y());
            if (length > 0.) {
                out /= length;
                const double along[] = { 8., 22., 34. };
                for (double d : along) {
                    positions->push_back(f + d * out);
                }
                positions->push_back(f + 10. * out + QPointF(-out.y(), out.x()) * 6.);
            }
            double lx = 0., ly = 0., rx = 0., ry = 0.;
            cp->getLeftBezierPointAtTime(true, _time, ViewIdx(0), &lx, &ly);
            cp->getRightBezierPointAtTime(true, _time, ViewIdx(0), &rx, &ry);
            positions->push_back(QPointF(lx, ly));
            positions->push_back(QPointF(rx + 2., ry - 2.));
        }
    }

    // A grid over the shapes, the gaps between them and a margin around them wider than every
    // tolerance, so that some of it hits nothing.
    std::vector<QPointF> gridPositions() const
    {
        std::vector<QPointF> positions;
        const double margin = 40.;
        const double bottom = 1000. - 40. * rows() - margin;
        const double right = 40. * columns() + margin;
        for (double y = bottom; y <= 1000. + margin; y += gridStep()) {
            for (double x = -margin; x <= right; x += gridStep()) {
                positions.push_back(QPointF(x, y));
            }
        }

        return positions;
    }

    // The grid, and the spots around two shapes, which carry tangent handles.
    std::vector<QPointF> hoverPositions() const
    {
        std::vector<QPointF> positions = gridPositions();
        const int sampled[] = { 0, interiorShape() };
        for (int i : sampled) {
            addShapePositions(_shapes[i], &positions);
        }

        return positions;
    }

    // Compares every hover result of the boxed path with the exact path, and counts what the
    // positions hit so a test can check they reach each kind of hit.
    void expectSameAsExact(const std::vector<QPointF>& positions,
                           int* curveHits,
                           int* pointHits,
                           int* barHits,
                           int* tangentHits = nullptr,
                           int* emptyHits = nullptr)
    {
        *curveHits = *pointHits = *barHits = 0;
        if (emptyHits) {
            *emptyHits = 0;
        }
        if (tangentHits) {
            *tangentHits = 0;
        }
        for (std::size_t i = 0; i < positions.size(); ++i) {
            const HoverResult boxed = hoverAt(positions[i]);
            HoverResult exact;
            {
                ExactHitTests exactPath;
                exact = hoverAt(positions[i]);
            }
            EXPECT_TRUE(boxed == exact) << "at " << positions[i].x() << ", " << positions[i].y();
            if (exact.nearbyBezier) {
                ++*curveHits;
            }
            const bool onPoint = std::find_if(exact.pointIndices.begin(), exact.pointIndices.end(), [](int index) { return index != -1; }) != exact.pointIndices.end();
            if (onPoint) {
                ++*pointHits;
            }
            // Only a point or a tangent handle gives the cross.
            if (tangentHits && !onPoint && (exact.cursor == (int)eCursorCross)) {
                ++*tangentHits;
            }
            if (exact.barCp) {
                ++*barHits;
            }
            if (emptyHits && !exact.nearbyBezier && !onPoint && !exact.barCp) {
                ++*emptyHits;
            }
        }
    }

    NodePtr _node;
    EffectInstancePtr _effect;
    RotoContextPtr _context;
    RotoPaintInteractPtr _ui;
    std::vector<BezierPtr> _shapes;
    RecordingViewport _viewport;
    double _time = 0.;
    double _timestamp = 0.;
};

TEST_F(RotoHoverHitTest, BoxedHitTestsMatchTheExactOnes)
{
    ASSERT_EQ((std::size_t)shapeCount(), shapesWithCachedBox());
    {
        ExactHitTests exactPath;
        EXPECT_EQ(0u, shapesWithCachedBox());
    }

    const std::vector<QPointF> positions = hoverPositions();
    int curveHits = 0, pointHits = 0, barHits = 0, emptyHits = 0;
    expectSameAsExact(positions, &curveHits, &pointHits, &barHits, nullptr, &emptyHits);
    std::cout << "RotoHoverHitTest: " << positions.size() << " positions over " << shapeCount() << " shapes, " << curveHits
              << " on a curve, " << pointHits << " on a point, " << barHits << " on a feather bar, " << emptyHits << " on nothing" << std::endl;
    EXPECT_LT(0, curveHits);
    EXPECT_LT(0, pointHits);
    EXPECT_LT(0, barHits);
    EXPECT_LT(0, emptyHits);
    EXPECT_LT(curveHits, (int)positions.size());

    // Hovering draws nothing and edits nothing, so every box still holds.
    EXPECT_EQ((std::size_t)shapeCount(), shapesWithCachedBox());
}

// Edits after the draw leave the kept polygons stale: the hit tests must find the shapes where
// they are now, not where they were drawn.
TEST_F(RotoHoverHitTest, EditsAfterTheDrawAreHitWhereTheyAreNow)
{
    const int movedIndex = columns() + 3;
    const BezierPtr moved = _shapes[movedIndex];
    const BezierPtr translated = _shapes[3 * columns()];
    moved->movePointByIndex(0, _time, 9., 7.);
    KnobDoublePtr translate = translateKnobOf(translated->getKnobs());
    ASSERT_TRUE(translate != nullptr);
    translate->setValue(13., ViewSpec::all(), 0);

    Transform::Matrix3x3 transform;
    RectD box;
    EXPECT_FALSE(moved->getCachedOverlayBBox(_time, &transform, &box));
    EXPECT_FALSE(translated->getCachedOverlayBBox(_time, &transform, &box));
    EXPECT_TRUE(_shapes[movedIndex + 1]->getCachedOverlayBBox(_time, &transform, &box));

    std::vector<QPointF> positions;
    addShapePositions(moved, &positions);
    // The translate is not in the points' positions.
    std::vector<QPointF> translatedPositions;
    addShapePositions(translated, &translatedPositions);
    for (std::size_t i = 0; i < translatedPositions.size(); ++i) {
        positions.push_back(translatedPositions[i] + QPointF(13., 0.));
    }
    int curveHits = 0, pointHits = 0, barHits = 0;
    expectSameAsExact(positions, &curveHits, &pointHits, &barHits);
    EXPECT_LT(0, curveHits);
    EXPECT_LT(0, pointHits);
    EXPECT_LT(0, barHits);

    const std::pair<double, double> pixelScale = _ui->getPixelScale();
    int index = -1;
    const QPointF movedPoint = positionOf(moved->getControlPointAtIndex(0));
    EXPECT_TRUE(moved->isNearbyControlPoint(movedPoint.x(), movedPoint.y(), kControlPointSelectionTolerance * pixelScale.first, Bezier::eControlPointSelectionPrefWhateverFirst, &index).first == moved->getControlPointAtIndex(0));
    EXPECT_EQ(0, index);
    const QPointF translatedPoint = positionOf(translated->getControlPointAtIndex(2)) + QPointF(13., 0.);
    index = -1;
    EXPECT_TRUE(translated->isNearbyControlPoint(translatedPoint.x(), translatedPoint.y(), kControlPointSelectionTolerance * pixelScale.first, Bezier::eControlPointSelectionPrefWhateverFirst, &index).first == translated->getControlPointAtIndex(2));
    EXPECT_EQ(2, index);
}

// The GUI bench's hover case on a small grid: feathered 24-point circles, every shape and every
// point selected, some with handles pulled out far enough from every point to be hovered on their
// own.
class RotoHoverHitTest24Points
    : public RotoHoverHitTest {
protected:
    static constexpr int kPoints = 24;

    virtual int pointsPerShape() const OVERRIDE
    {
        return kPoints;
    }

    std::size_t shapesWithCachedHandleBox() const
    {
        std::size_t count = 0;
        for (std::size_t i = 0; i < _shapes.size(); ++i) {
            Transform::Matrix3x3 transform;
            RectD box;
            if (_shapes[i]->getCachedOverlayHandleBBox(_time, &transform, &box)) {
                ++count;
            }
        }

        return count;
    }

    // Below, left of, right of and above the grid, beyond every handle.
    std::vector<QPointF> emptyPositions() const
    {
        const double midX = 20. * columns();
        const double midY = 1000. - 20. * rows();

        return std::vector<QPointF> { QPointF(midX, 1000. - 40. * rows() - 100.), QPointF(-100., midY), QPointF(40. * columns() + 100., midY), QPointF(midX, 1100.) };
    }

    // Where four shapes' corners meet: more than the tolerances from every point and curve.
    QPointF gapBelowRightOf(int shape) const
    {
        return centreOf(shape) + QPointF(20., -20.);
    }

    // Below right of a shape on the grid's left edge, away from every pulled handle.
    int plainGapShape() const
    {
        return 2 * columns();
    }

    // On the handles of the pulled points of the shapes with pulled handles, just inside and just
    // outside their tolerance, and just inside and outside the reach of two shapes' handle boxes.
    std::vector<QPointF> tangentAndBoxPositions() const
    {
        std::vector<QPointF> positions;
        const double tolerance = kControlPointSelectionTolerance * _ui->getPixelScale().first;
        const double edges[] = { tolerance - 0.01, tolerance + 0.01 };
        for (int i : tangentShapes()) {
            const std::vector<int> pulled = tangentPointsOf(i);
            for (std::size_t n = 0; n < pulled.size(); ++n) {
                const int k = pulled[n];
                double lx = 0., ly = 0., rx = 0., ry = 0.;
                const BezierCPPtr point = _shapes[i]->getControlPointAtIndex(k);
                point->getLeftBezierPointAtTime(true, _time, ViewIdx(0), &lx, &ly);
                point->getRightBezierPointAtTime(true, _time, ViewIdx(0), &rx, &ry);
                positions.push_back(QPointF(lx, ly));
                positions.push_back(QPointF(rx, ry));
                for (double d : edges) {
                    positions.push_back(QPointF(rx - d, ry));
                    positions.push_back(QPointF(rx, ry + d));
                }
            }
        }
        const int boxed[] = { 1, shapeCount() - 1 };
        for (int i : boxed) {
            Transform::Matrix3x3 transform;
            RectD box;
            if (!_shapes[i]->getCachedOverlayHandleBBox(_time, &transform, &box)) {
                continue;
            }
            const QPointF mid(0.5 * (box.x1 + box.x2), 0.5 * (box.y1 + box.y2));
            for (double d : edges) {
                positions.push_back(QPointF(box.x1 - d, mid.y()));
                positions.push_back(QPointF(box.x2 + d, mid.y()));
                positions.push_back(QPointF(mid.x(), box.y1 - d));
                positions.push_back(QPointF(mid.x(), box.y2 + d));
                positions.push_back(QPointF(box.x1 - d, box.y1 - d));
                positions.push_back(QPointF(box.x2 + d, box.y2 + d));
            }
        }

        return positions;
    }

    std::vector<QPointF> hoverPositions24() const
    {
        std::vector<QPointF> positions = gridPositions();
        const std::vector<QPointF> empty = emptyPositions();
        positions.insert(positions.end(), empty.begin(), empty.end());
        const int gaps[] = { plainGapShape(), interiorShape() - 1 };
        for (int i : gaps) {
            positions.push_back(gapBelowRightOf(i));
        }
        const std::vector<QPointF> near = tangentAndBoxPositions();
        positions.insert(positions.end(), near.begin(), near.end());

        return positions;
    }

    // How many tangent tests the hover at pos made.
    unsigned long long tangentTestsOfHover(const QPointF& pos)
    {
        const unsigned long long before = _ui->hoverTangentTestCount();
        timedHover(pos);

        return _ui->hoverTangentTestCount() - before;
    }
};

TEST_F(RotoHoverHitTest24Points, BoxedHitTestsMatchTheExactOnes)
{
    ASSERT_EQ((std::size_t)shapeCount(), shapesWithCachedHandleBox());
    {
        ExactHitTests exactPath;
        EXPECT_EQ(0u, shapesWithCachedHandleBox());
    }

    const std::vector<QPointF> positions = hoverPositions24();
    int curveHits = 0, pointHits = 0, barHits = 0, tangentHits = 0, emptyHits = 0;
    expectSameAsExact(positions, &curveHits, &pointHits, &barHits, &tangentHits, &emptyHits);
    std::cout << "RotoHoverHitTest24Points: " << positions.size() << " positions over " << shapeCount() << " shapes, " << curveHits
              << " on a curve, " << pointHits << " on a point, " << barHits << " on a feather bar, " << tangentHits
              << " on a tangent handle alone, " << emptyHits << " on nothing" << std::endl;
    EXPECT_LT(0, curveHits);
    EXPECT_LT(0, pointHits);
    EXPECT_LT(0, tangentHits);
    EXPECT_LT(0, emptyHits);
    EXPECT_LT(curveHits, (int)positions.size());

    EXPECT_EQ((std::size_t)shapeCount(), shapesWithCachedHandleBox());
}

TEST_F(RotoHoverHitTest24Points, EmptySpaceHoverTestsNoTangent)
{
    const std::vector<QPointF> empty = emptyPositions();
    for (std::size_t i = 0; i < empty.size(); ++i) {
        EXPECT_EQ(0ull, tangentTestsOfHover(empty[i])) << "at " << empty[i].x() << ", " << empty[i].y();
        EXPECT_EQ((int)eCursorDefault, (int)_ui->hoverCursor());
    }

    // Between shapes only the handle boxes in reach are tested.
    const double tolerance = kControlPointSelectionTolerance * _ui->getPixelScale().first;
    const QPointF gap = gapBelowRightOf(plainGapShape());
    unsigned long long inReach = 0;
    for (std::size_t i = 0; i < _shapes.size(); ++i) {
        Transform::Matrix3x3 transform;
        RectD box;
        ASSERT_TRUE(_shapes[i]->getCachedOverlayHandleBBox(_time, &transform, &box));
        if (!Bezier::overlayBBoxMisses(box, gap.x(), gap.y(), tolerance)) {
            inReach += kPoints;
        }
    }
    const unsigned long long gapTests = tangentTestsOfHover(gap);
    EXPECT_EQ((int)eCursorDefault, (int)_ui->hoverCursor());
    EXPECT_EQ(inReach, gapTests);
    EXPECT_LT(0ull, gapTests);
    EXPECT_LE(gapTests, 4ull * kPoints);

    // Without the boxes every selected point is tested.
    ExactHitTests exactPath;
    EXPECT_EQ((unsigned long long)shapeCount() * kPoints, tangentTestsOfHover(empty[0]));
    EXPECT_EQ((int)eCursorDefault, (int)_ui->hoverCursor());
}

// Each of the hover's hit tests visits every shape; they share one overlay lookup per shape.
TEST_F(RotoHoverHitTest24Points, EmptySpaceHoverLooksEachShapeUpOnce)
{
    std::vector<QPointF> lookedUp = emptyPositions();
    lookedUp.push_back(gapBelowRightOf(plainGapShape()));
    for (std::size_t i = 0; i < lookedUp.size(); ++i) {
        const U64 before = Bezier::getOverlayHitLookupCount();
        timedHover(lookedUp[i]);
        const U64 lookups = Bezier::getOverlayHitLookupCount() - before;
        EXPECT_LT((U64)0, lookups) << "at " << lookedUp[i].x() << ", " << lookedUp[i].y();
        EXPECT_LE(lookups, (U64)shapeCount()) << "at " << lookedUp[i].x() << ", " << lookedUp[i].y();
        EXPECT_EQ((int)eCursorDefault, (int)_ui->hoverCursor());
    }
}

// The 500-shape grid the timing bounds are budgets for. Each speed test is its own suite, so that
// each builds the grid once in a ctest process of its own.
class RotoHoverSpeed
    : public RotoHoverHitTest {
protected:
    virtual int columns() const OVERRIDE
    {
        return 25;
    }

    virtual int rows() const OVERRIDE
    {
        return 20;
    }

    virtual double gridStep() const OVERRIDE
    {
        return 124.;
    }
};

// The bound is the budget for a hover with 500 selected shapes and 2000 selected points; it
// catches a return of whole per-shape evaluations on every pen motion.
TEST_F(RotoHoverSpeed, HoverOver500SelectedShapesIsCheap)
{
    ASSERT_EQ(500, shapeCount());
    const std::vector<QPointF> positions = hoverPositions();
    std::vector<double> boxed;
    for (std::size_t i = 0; i < positions.size(); ++i) {
        boxed.push_back(timedHover(positions[i]));
    }
    std::vector<double> exact;
    {
        ExactHitTests exactPath;
        for (std::size_t i = 0; i < positions.size(); ++i) {
            exact.push_back(timedHover(positions[i]));
        }
    }
    std::sort(boxed.begin(), boxed.end());
    std::sort(exact.begin(), exact.end());
    const double medianMs = boxed[boxed.size() / 2];
    const double exactMedianMs = exact[exact.size() / 2];

    std::cout << "RotoHoverSpeed: " << positions.size() << " hovers over " << shapeCount()
              << " selected shapes, median " << medianMs << " ms (max " << boxed.back() << "), exact path median "
              << exactMedianMs << " ms (max " << exact.back() << ")" << std::endl;
    EXPECT_LE(medianMs, 10.);
}

class RotoHoverSpeed24Points
    : public RotoHoverHitTest24Points {
protected:
    virtual int columns() const OVERRIDE
    {
        return 25;
    }

    virtual int rows() const OVERRIDE
    {
        return 20;
    }

    virtual double gridStep() const OVERRIDE
    {
        return 124.;
    }
};

// Testing every selected point's tangents costs about 30 ms a hover here.
TEST_F(RotoHoverSpeed24Points, HoverOver500Selected24PointShapesIsCheap)
{
    ASSERT_EQ(500, shapeCount());
    const std::vector<QPointF> positions = hoverPositions24();
    std::vector<double> boxed;
    for (std::size_t i = 0; i < positions.size(); ++i) {
        boxed.push_back(timedHover(positions[i]));
    }
    std::sort(boxed.begin(), boxed.end());
    const double medianMs = boxed[boxed.size() / 2];

    std::cout << "RotoHoverSpeed24Points: " << positions.size() << " hovers over " << shapeCount() << " selected "
              << kPoints << "-point shapes, median " << medianMs << " ms (max " << boxed.back() << ")" << std::endl;
    EXPECT_LE(medianMs, 10.);
}

class RotoHoverSpeed24PointsEmptySpace
    : public RotoHoverSpeed24Points {
};

TEST_F(RotoHoverSpeed24PointsEmptySpace, EmptySpaceHoverIsCheap)
{
    ASSERT_EQ(500, shapeCount());
    const std::vector<QPointF> empty = emptyPositions();
    std::vector<double> times;
    for (int round = 0; round < 25; ++round) {
        for (std::size_t i = 0; i < empty.size(); ++i) {
            times.push_back(timedHover(empty[i]));
        }
    }
    std::sort(times.begin(), times.end());
    const double medianMs = times[times.size() / 2];

    std::cout << "RotoHoverSpeed24PointsEmptySpace: " << times.size() << " empty-space hovers over " << shapeCount() << " selected "
              << kPoints << "-point shapes, median " << medianMs << " ms (max " << times.back() << ")" << std::endl;
    EXPECT_LE(medianMs, 5.);
}
