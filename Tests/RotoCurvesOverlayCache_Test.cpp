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
#include <cmath>
#include <functional>
#include <list>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include <gtest/gtest.h>

#include <QString>

#include "BaseTest.h"

#include "Engine/AppInstance.h"
#include "Engine/Bezier.h"
#include "Engine/BezierCP.h"
#include "Engine/EffectInstance.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/OverlayDrawList.h"
#include "Engine/OverlayDrawListPen.h"
#include "Engine/OverlaySupport.h"
#include "Engine/Project.h"
#include "Engine/RectD.h"
#include "Engine/RotoContext.h"
#include "Engine/RotoItem.h"
#include "Engine/RotoLayer.h"
#include "Engine/RotoPaint.h"
#include "Engine/RotoPaintInteract.h"
#include "Engine/TimeLine.h"
#include "Engine/TrackMarker.h"
#include "Engine/TrackerContext.h"
#include "Engine/ViewIdx.h"

NATRON_NAMESPACE_USING

namespace {

// One screen pixel is pixelSize canonical units. Draws are recorded, not rendered.
class RecordingViewport
    : public OverlaySupport {
public:
    std::vector<const OverlayDrawList*> drawn;
    double pixelSize = 1.;
    // getOverlayPixelScale() over getPixelScale(), as under a downstream transform.
    double overlayFactor = 1.;

    virtual void swapOpenGLBuffers() OVERRIDE FINAL { }

    virtual void redraw() OVERRIDE FINAL { }

    virtual void getViewportSize(double& width, double& height) const OVERRIDE FINAL
    {
        width = 1000.;
        height = 1000.;
    }

    virtual void getPixelScale(double& xScale, double& yScale) const OVERRIDE FINAL
    {
        xScale = pixelSize;
        yScale = pixelSize;
    }

    virtual void getOverlayPixelScale(double& xScale, double& yScale) const OVERRIDE FINAL
    {
        xScale = pixelSize * overlayFactor;
        yScale = pixelSize * overlayFactor;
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

} // namespace

namespace {

const int kManyShapes = 100;
const int kManyShapesColumns = 25;

// Adds shapes to context until it holds kManyShapes, laid out on a grid clear of the fixture's first
// three. The shapes are appended to shapes.
void
addGridShapes(const RotoContextPtr& context,
              double time,
              std::vector<BezierPtr>* shapes)
{
    const int first = (int)shapes->size();
    for (int i = first; i < kManyShapes; ++i) {
        const int cell = i - first;
        const double x = 5. + 40. * (cell % kManyShapesColumns);
        const double y = 995. - 40. * (cell / kManyShapesColumns);
        BezierPtr shape = context->makeSquare(x, y, 30., time);
        ASSERT_TRUE(shape != nullptr);
        shapes->push_back(shape);
    }
}

// Makes exactly the shapes at the indices selected, as the interact's selection holds them.
void
applySelection(const RotoContextPtr& context,
               const RotoPaintInteractPtr& ui,
               const std::vector<BezierPtr>& shapes,
               const std::vector<std::size_t>& indices)
{
    context->clearSelection(RotoItem::eSelectionReasonOther);
    ui->selectedItems.clear();
    for (std::size_t i = 0; i < indices.size(); ++i) {
        context->select(shapes[indices[i]], RotoItem::eSelectionReasonOverlayInteract);
        ui->selectedItems.push_back(shapes[indices[i]]);
    }
}

} // namespace

// Three shapes in render order with the middle one selected: the curves draw as three lists, and
// an edit or a hover on one shape rebuilds only the list holding it.
class RotoCurvesOverlayCacheTest
    : public BaseTest {
protected:
    void SetUp() OVERRIDE
    {
        BaseTest::SetUp();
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
        for (int i = 0; i < 3; ++i) {
            BezierPtr shape = _context->makeSquare(10. + 100. * i, 20., 40., _time);
            ASSERT_NE(shape, nullptr);
            _shapes.push_back(shape);
        }
        // Selected through the context: removing an item resyncs the interact's selection from it.
        _context->clearSelection(RotoItem::eSelectionReasonOther);
        _context->select(_shapes[1], RotoItem::eSelectionReasonOther);
        ASSERT_EQ(1u, _ui->selectedItems.size());
        ASSERT_EQ(_shapes[1].get(), _ui->selectedItems.front().get());
        _effect->setCurrentViewportForOverlays_public(&_viewport);
    }

    void TearDown() OVERRIDE
    {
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

    // The lists rebuilt by one redraw of the curves.
    unsigned long long redraw()
    {
        const unsigned long long before = _ui->curvesOverlayRebuildCount();

        _viewport.drawn.clear();
        _ui->drawCurvesOverlay(_time);

        return _ui->curvesOverlayRebuildCount() - before;
    }

    // The index in _shapes of the shape that list starts with, -1 if none.
    int shapeAt(const OverlayDrawList* list) const
    {
        if (list->points().empty()) {
            return -1;
        }
        const double x = list->points().front().x;
        for (std::size_t i = 0; i < _shapes.size(); ++i) {
            if (!_shapes[i]) {
                continue;
            }
            const double left = 10. + 100. * i;
            if ((x >= left - 1.) && (x <= left + 41.)) {
                return (int)i;
            }
        }

        return -1;
    }

    // The index in _shapes of the item drawn at position in render order.
    int shapeInRenderOrder(std::size_t position) const
    {
        const std::list<RotoDrawableItemPtr> order = _context->getCurvesByRenderOrder();
        std::list<RotoDrawableItemPtr>::const_iterator it = order.begin();
        for (std::size_t i = 0; (i < position) && (it != order.end()); ++i) {
            ++it;
        }
        if (it == order.end()) {
            return -1;
        }
        for (std::size_t i = 0; i < _shapes.size(); ++i) {
            if (_shapes[i] && (_shapes[i].get() == it->get())) {
                return (int)i;
            }
        }

        return -1;
    }

    // Selects every control point of the shape with its feather point, as a click on the shape does.
    void selectPointsOf(std::size_t shape)
    {
        const std::list<BezierCPPtr>& cps = _shapes[shape]->getControlPoints();
        const std::list<BezierCPPtr>& fps = _shapes[shape]->getFeatherPoints();
        ASSERT_EQ(cps.size(), fps.size());
        _ui->selectedCps.clear();
        std::list<BezierCPPtr>::const_iterator fp = fps.begin();
        for (std::list<BezierCPPtr>::const_iterator cp = cps.begin(); cp != cps.end(); ++cp, ++fp) {
            _ui->selectedCps.push_back(std::make_pair(*cp, *fp));
        }
    }

    // How many times one whole overlay pass, the curves then the tools, computed the selected
    // points' box.
    unsigned long long redrawPass()
    {
        const unsigned long long before = _ui->selectedCpsBoxComputeCount();

        redraw();
        _ui->drawOverlay(_time);

        return _ui->selectedCpsBoxComputeCount() - before;
    }

    // The position among the lists of the last redraw of the one starting with the shape, -1 if none.
    int listOf(std::size_t shape) const
    {
        for (std::size_t i = 0; i < _viewport.drawn.size(); ++i) {
            if (shapeAt(_viewport.drawn[i]) == (int)shape) {
                return (int)i;
            }
        }

        return -1;
    }

    std::vector<unsigned long long> buildIds() const
    {
        std::vector<unsigned long long> ids;
        for (std::size_t i = 0; i < _viewport.drawn.size(); ++i) {
            ids.push_back(_viewport.drawn[i]->buildId());
        }

        return ids;
    }

    // Asserts that of the lists of the last redraw only the one at position changed since before.
    void expectOnlyListRebuilt(const std::vector<unsigned long long>& before,
                               int position) const
    {
        const std::vector<unsigned long long> after = buildIds();
        ASSERT_EQ(before.size(), after.size());
        for (std::size_t i = 0; i < after.size(); ++i) {
            if ((int)i == position) {
                EXPECT_NE(before[i], after[i]) << i;
            } else {
                EXPECT_EQ(before[i], after[i]) << i;
            }
        }
    }

    static std::size_t pointPrimitiveCount(const OverlayDrawList* list)
    {
        std::size_t count = 0;
        for (std::size_t i = 0; i < list->primitives().size(); ++i) {
            if (list->primitives()[i].type == OverlayDrawList::ePrimitiveTypePoints) {
                ++count;
            }
        }

        return count;
    }

    // Changes the shapes of a context, such as removing or moving one. Applied to the fixture's
    // context and to a fresh one alike.
    typedef std::function<void(const RotoContextPtr&, std::vector<BezierPtr>*)> ShapeChange;

    // Sets up kManyShapes shapes with every fifth selected, drawn twice so that the caches are warm.
    // Fills selected with the selected indices.
    void warmManyShapes(std::vector<std::size_t>* selected);

    // Applies change to the shapes, selects the shapes at selected and redraws; returns how many
    // lists the redraw rebuilt.
    unsigned long long changeAndRedraw(const std::vector<std::size_t>& selected,
                                       const ShapeChange& change);

    // The content hash of each list the last redraw drew, in drawing order. It covers everything a
    // list draws, colours and glyphs included.
    std::vector<U64> drawnHashes() const;

    // Applies the same change and selection to a fresh node, draws it once with empty caches and
    // returns what it drew.
    std::vector<U64> drawnByFreshCache(const std::vector<std::size_t>& selected,
                                       const ShapeChange& change);

    NodePtr _node;
    EffectInstancePtr _effect;
    RotoContextPtr _context;
    RotoPaintInteractPtr _ui;
    std::vector<BezierPtr> _shapes;
    RecordingViewport _viewport;
    double _time = 0.;
};

void
RotoCurvesOverlayCacheTest::warmManyShapes(std::vector<std::size_t>* selected)
{
    addGridShapes(_context, _time, &_shapes);
    ASSERT_EQ((std::size_t)kManyShapes, _shapes.size());
    selected->clear();
    for (std::size_t i = 0; i < _shapes.size(); i += 5) {
        selected->push_back(i);
    }
    applySelection(_context, _ui, _shapes, *selected);
    EXPECT_NE(0u, redraw());
    EXPECT_EQ(0u, redraw());
}

unsigned long long
RotoCurvesOverlayCacheTest::changeAndRedraw(const std::vector<std::size_t>& selected,
                                            const ShapeChange& change)
{
    if (change) {
        change(_context, &_shapes);
    }
    applySelection(_context, _ui, _shapes, selected);

    return redraw();
}

std::vector<U64>
RotoCurvesOverlayCacheTest::drawnHashes() const
{
    std::vector<U64> hashes;
    for (std::size_t i = 0; i < _viewport.drawn.size(); ++i) {
        hashes.push_back(OverlayDrawListPen::contentHash(*_viewport.drawn[i]));
    }

    return hashes;
}

std::vector<U64>
RotoCurvesOverlayCacheTest::drawnByFreshCache(const std::vector<std::size_t>& selected,
                                              const ShapeChange& change)
{
    std::vector<U64> hashes;
    NodePtr freshNode = createNode(QString::fromUtf8(PLUGINID_NATRON_ROTO));
    EXPECT_TRUE(freshNode != nullptr);
    if (!freshNode) {
        return hashes;
    }
    EffectInstancePtr freshEffect = freshNode->getEffectInstance();
    RotoPaint* freshRoto = dynamic_cast<RotoPaint*>(freshEffect.get());
    EXPECT_TRUE(freshRoto != nullptr);
    if (!freshRoto) {
        return hashes;
    }
    RotoPaintInteractPtr freshUi = freshRoto->getInteract();
    RotoContextPtr freshContext = freshNode->getRotoContext();
    EXPECT_TRUE(freshUi != nullptr);
    EXPECT_TRUE(freshContext != nullptr);
    if (!freshUi || !freshContext) {
        return hashes;
    }
    std::vector<BezierPtr> freshShapes;
    for (int i = 0; i < 3; ++i) {
        BezierPtr shape = freshContext->makeSquare(10. + 100. * i, 20., 40., _time);
        EXPECT_TRUE(shape != nullptr);
        freshShapes.push_back(shape);
    }
    addGridShapes(freshContext, _time, &freshShapes);
    EXPECT_EQ((std::size_t)kManyShapes, freshShapes.size());
    if (change) {
        change(freshContext, &freshShapes);
    }
    applySelection(freshContext, freshUi, freshShapes, selected);
    RecordingViewport freshViewport;
    freshEffect->setCurrentViewportForOverlays_public(&freshViewport);
    freshUi->drawCurvesOverlay(_time);
    freshEffect->setCurrentViewportForOverlays_public(NULL);
    for (std::size_t i = 0; i < freshViewport.drawn.size(); ++i) {
        hashes.push_back(OverlayDrawListPen::contentHash(*freshViewport.drawn[i]));
    }

    return hashes;
}

TEST_F(RotoCurvesOverlayCacheTest, OneListPerSelectedShapeAndPerRunBetween)
{
    EXPECT_EQ(3u, redraw());
    ASSERT_EQ(3u, _viewport.drawn.size());
    for (std::size_t i = 0; i < _viewport.drawn.size(); ++i) {
        EXPECT_FALSE(_viewport.drawn[i]->empty()) << i;
    }

    _ui->selectedItems.clear();
    EXPECT_EQ(1u, redraw());
    EXPECT_EQ(1u, _viewport.drawn.size());
}

TEST_F(RotoCurvesOverlayCacheTest, UnchangedRedrawRebuildsNothing)
{
    redraw();
    const std::vector<const OverlayDrawList*> first = _viewport.drawn;
    std::vector<unsigned long long> ids;
    for (std::size_t i = 0; i < first.size(); ++i) {
        ids.push_back(first[i]->buildId());
    }

    EXPECT_EQ(0u, redraw());
    ASSERT_EQ(first, _viewport.drawn);
    for (std::size_t i = 0; i < first.size(); ++i) {
        EXPECT_EQ(ids[i], first[i]->buildId()) << i;
    }
}

TEST_F(RotoCurvesOverlayCacheTest, MovingTheSelectedShapeRebuildsOnlyItsList)
{
    redraw();
    const std::vector<const OverlayDrawList*> lists = _viewport.drawn;
    ASSERT_EQ(3u, lists.size());
    const unsigned long long before[3] = { lists[0]->buildId(), lists[1]->buildId(), lists[2]->buildId() };

    for (int step = 1; step <= 3; ++step) {
        _shapes[1]->movePointByIndex(0, _time, 2., 1.);
        EXPECT_EQ(1u, redraw()) << step;
        ASSERT_EQ(lists, _viewport.drawn) << step;
    }
    EXPECT_EQ(before[0], lists[0]->buildId());
    EXPECT_NE(before[1], lists[1]->buildId());
    EXPECT_EQ(before[2], lists[2]->buildId());
}

TEST_F(RotoCurvesOverlayCacheTest, HoveringAFeatherBarRebuildsOnlyTheSelectedShape)
{
    redraw();
    _ui->featherBarBeingHovered = std::make_pair(_shapes[1]->getControlPointAtIndex(0), _shapes[1]->getFeatherPointAtIndex(0));
    EXPECT_EQ(1u, redraw());
    _ui->featherBarBeingHovered = std::make_pair(BezierCPPtr(), BezierCPPtr());
    EXPECT_EQ(1u, redraw());
}

TEST_F(RotoCurvesOverlayCacheTest, MovingAnUnselectedShapeRebuildsOnlyItsRun)
{
    redraw();
    _shapes[2]->movePointByIndex(0, _time, 2., 1.);
    EXPECT_EQ(1u, redraw());
}

TEST_F(RotoCurvesOverlayCacheTest, ListsFollowRenderOrderWithTheSelectedShapeBetweenItsNeighbours)
{
    redraw();
    ASSERT_EQ(3u, _viewport.drawn.size());
    EXPECT_EQ(1, shapeInRenderOrder(1));
    for (std::size_t i = 0; i < 3; ++i) {
        EXPECT_EQ(shapeInRenderOrder(i), shapeAt(_viewport.drawn[i])) << i;
    }
    EXPECT_EQ(0u, pointPrimitiveCount(_viewport.drawn[0]));
    EXPECT_NE(0u, pointPrimitiveCount(_viewport.drawn[1]));
    EXPECT_EQ(0u, pointPrimitiveCount(_viewport.drawn[2]));
}

TEST_F(RotoCurvesOverlayCacheTest, DeletingTheLastShapeDropsTheTrailingList)
{
    redraw();
    const std::vector<const OverlayDrawList*> lists = _viewport.drawn;
    ASSERT_EQ(3u, lists.size());
    const unsigned long long before[2] = { lists[0]->buildId(), lists[1]->buildId() };

    const int last = shapeInRenderOrder(2);
    ASSERT_NE(-1, last);
    _context->removeItem(_shapes[last]);
    _shapes[last].reset();

    EXPECT_EQ(0u, redraw());
    ASSERT_EQ(2u, _viewport.drawn.size());
    EXPECT_EQ(lists[0], _viewport.drawn[0]);
    EXPECT_EQ(lists[1], _viewport.drawn[1]);
    EXPECT_EQ(before[0], lists[0]->buildId());
    EXPECT_EQ(before[1], lists[1]->buildId());
}

TEST_F(RotoCurvesOverlayCacheTest, DeletingTheFirstShapeRebuildsNoOtherList)
{
    redraw();
    const int first = shapeInRenderOrder(0);
    ASSERT_NE(-1, first);
    _context->removeItem(_shapes[first]);
    _shapes[first].reset();

    EXPECT_EQ(0u, redraw());
    ASSERT_EQ(2u, _viewport.drawn.size());
    EXPECT_EQ(1, shapeAt(_viewport.drawn[0]));
    EXPECT_NE(0u, pointPrimitiveCount(_viewport.drawn[0]));
    EXPECT_EQ(shapeInRenderOrder(1), shapeAt(_viewport.drawn[1]));
    EXPECT_EQ(0u, pointPrimitiveCount(_viewport.drawn[1]));
}

TEST_F(RotoCurvesOverlayCacheTest, SelectingAnotherShapeRepartitionsTheLists)
{
    redraw();
    const int first = shapeInRenderOrder(0);
    ASSERT_NE(-1, first);
    _ui->selectedItems.clear();
    _ui->selectedItems.push_back(_shapes[first]);

    EXPECT_EQ(2u, redraw());
    ASSERT_EQ(2u, _viewport.drawn.size());
    EXPECT_EQ(first, shapeAt(_viewport.drawn[0]));
    EXPECT_NE(0u, pointPrimitiveCount(_viewport.drawn[0]));
    EXPECT_EQ(shapeInRenderOrder(1), shapeAt(_viewport.drawn[1]));
    EXPECT_EQ(0u, pointPrimitiveCount(_viewport.drawn[1]));
}

TEST_F(RotoCurvesOverlayCacheTest, LockingTheSelectedShapeRebuildsItWithoutControlPoints)
{
    redraw();
    ASSERT_EQ(3u, _viewport.drawn.size());
    const OverlayDrawList* selectedList = _viewport.drawn[1];
    ASSERT_NE(0u, pointPrimitiveCount(selectedList));

    // Any other reason deselects the locked shape; the overlay reason keeps it selected.
    _shapes[1]->setLocked(true, false, RotoItem::eSelectionReasonOverlayInteract);
    ASSERT_EQ(1u, _ui->selectedItems.size());
    EXPECT_EQ(1u, redraw());
    ASSERT_EQ(3u, _viewport.drawn.size());
    EXPECT_EQ(selectedList, _viewport.drawn[1]);
    EXPECT_EQ(0u, pointPrimitiveCount(selectedList));
}

TEST_F(RotoCurvesOverlayCacheTest, LockingTheSelectedShapeFromThePanelDeselectsItIntoOneList)
{
    redraw();
    ASSERT_EQ(3u, _viewport.drawn.size());

    _shapes[1]->setLocked(true, false, RotoItem::eSelectionReasonSettingsPanel);
    EXPECT_TRUE(_ui->selectedItems.empty());
    EXPECT_EQ(1u, redraw());
    ASSERT_EQ(1u, _viewport.drawn.size());
    EXPECT_EQ(0u, pointPrimitiveCount(_viewport.drawn[0]));
}

TEST_F(RotoCurvesOverlayCacheTest, HidingTheLastShapeDropsItsListAndShowingItRebuildsOnlyThat)
{
    redraw();
    const std::vector<const OverlayDrawList*> lists = _viewport.drawn;
    ASSERT_EQ(3u, lists.size());

    const int last = shapeInRenderOrder(2);
    ASSERT_NE(-1, last);
    _shapes[last]->setGloballyActivated(false, true);
    EXPECT_EQ(0u, redraw());
    ASSERT_EQ(2u, _viewport.drawn.size());
    EXPECT_EQ(lists[0], _viewport.drawn[0]);
    EXPECT_EQ(lists[1], _viewport.drawn[1]);

    _shapes[last]->setGloballyActivated(true, true);
    EXPECT_EQ(1u, redraw());
    ASSERT_EQ(3u, _viewport.drawn.size());
    EXPECT_EQ(lists[0], _viewport.drawn[0]);
    EXPECT_EQ(lists[1], _viewport.drawn[1]);
    EXPECT_EQ(last, shapeAt(_viewport.drawn[2]));
}

TEST_F(RotoCurvesOverlayCacheTest, MovingTheSelectedShapeToAnEndOfTheRenderOrderMergesTheOthers)
{
    redraw();
    RotoLayerPtr layer = _shapes[1]->getParentLayer();
    ASSERT_NE(layer, nullptr);
    layer->insertItem(_shapes[1], 0);
    const int position = (shapeInRenderOrder(0) == 1) ? 0 : ((shapeInRenderOrder(2) == 1) ? 2 : -1);
    ASSERT_NE(-1, position);
    const std::size_t selectedList = (position == 0) ? 0 : 1;

    redraw();
    ASSERT_EQ(2u, _viewport.drawn.size());
    EXPECT_EQ(1, shapeAt(_viewport.drawn[selectedList]));
    EXPECT_NE(0u, pointPrimitiveCount(_viewport.drawn[selectedList]));
    EXPECT_EQ(0u, pointPrimitiveCount(_viewport.drawn[1 - selectedList]));
    EXPECT_EQ(shapeInRenderOrder(position == 0 ? 1 : 0), shapeAt(_viewport.drawn[1 - selectedList]));
}

TEST_F(RotoCurvesOverlayCacheTest, WithEveryShapeSelectedAHoverOrAPointClickRebuildsOnlyThatShape)
{
    _ui->selectedItems.clear();
    for (std::size_t i = 0; i < _shapes.size(); ++i) {
        _ui->selectedItems.push_back(_shapes[i]);
    }
    EXPECT_EQ(3u, redraw());
    ASSERT_EQ(3u, _viewport.drawn.size());

    _ui->featherBarBeingHovered = std::make_pair(_shapes[1]->getControlPointAtIndex(0), _shapes[1]->getFeatherPointAtIndex(0));
    EXPECT_EQ(1u, redraw());
    _ui->featherBarBeingHovered = std::make_pair(BezierCPPtr(), BezierCPPtr());
    EXPECT_EQ(1u, redraw());

    _ui->selectedCps.push_back(std::make_pair(_shapes[2]->getControlPointAtIndex(1), _shapes[2]->getFeatherPointAtIndex(1)));
    EXPECT_EQ(1u, redraw());
    _ui->selectedCps.push_back(std::make_pair(_shapes[0]->getControlPointAtIndex(1), _shapes[0]->getFeatherPointAtIndex(1)));
    EXPECT_EQ(1u, redraw());
    _ui->selectedCps.clear();
    EXPECT_EQ(2u, redraw());
}

namespace {

bool
drawsPointNear(const OverlayDrawList* list,
               double x,
               double y)
{
    for (std::size_t i = 0; i < list->points().size(); ++i) {
        if ((std::fabs(list->points()[i].x - x) < 1e-3) && (std::fabs(list->points()[i].y - y) < 1e-3)) {
            return true;
        }
    }

    return false;
}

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

} // namespace

TEST_F(RotoCurvesOverlayCacheTest, UnchangedRedrawKeepsTheSelectionSplit)
{
    selectPointsOf(1);
    redraw();
    const unsigned long long splits = _ui->curvesOverlaySelectionBuildCount();
    for (int i = 0; i < 3; ++i) {
        EXPECT_EQ(0u, redraw()) << i;
    }
    EXPECT_EQ(splits, _ui->curvesOverlaySelectionBuildCount());

    // Clearing an empty list changes nothing.
    _ui->clearCPSSelection();
    redraw();
    const unsigned long long cleared = _ui->curvesOverlaySelectionBuildCount();
    EXPECT_EQ(splits + 1, cleared);
    _ui->clearCPSSelection();
    EXPECT_EQ(0u, redraw());
    EXPECT_EQ(cleared, _ui->curvesOverlaySelectionBuildCount());
}

TEST_F(RotoCurvesOverlayCacheTest, SelectingAndDeselectingAPointRebuildsOnlyItsShape)
{
    redraw();
    ASSERT_EQ(3u, _viewport.drawn.size());
    const int selectedList = listOf(1);
    ASSERT_NE(-1, selectedList);
    std::vector<unsigned long long> before = buildIds();
    unsigned long long splits = _ui->curvesOverlaySelectionBuildCount();
    _ui->selectedCps.push_back(std::make_pair(_shapes[1]->getControlPointAtIndex(1), _shapes[1]->getFeatherPointAtIndex(1)));
    EXPECT_EQ(1u, redraw());
    expectOnlyListRebuilt(before, selectedList);
    EXPECT_EQ(splits + 1, _ui->curvesOverlaySelectionBuildCount());
    EXPECT_EQ(0u, redraw());

    before = buildIds();
    splits = _ui->curvesOverlaySelectionBuildCount();
    _ui->clearCPSSelection();
    EXPECT_EQ(1u, redraw());
    expectOnlyListRebuilt(before, selectedList);
    EXPECT_EQ(splits + 1, _ui->curvesOverlaySelectionBuildCount());
    EXPECT_EQ(0u, redraw());
}

TEST_F(RotoCurvesOverlayCacheTest, HoveringAndDraggingAFeatherBarRebuildOnlyItsShape)
{
    _ui->selectedItems.clear();
    for (std::size_t i = 0; i < _shapes.size(); ++i) {
        _ui->selectedItems.push_back(_shapes[i]);
    }
    redraw();
    ASSERT_EQ(3u, _viewport.drawn.size());
    const int hoveredList = listOf(2);
    ASSERT_NE(-1, hoveredList);
    const unsigned long long splits = _ui->curvesOverlaySelectionBuildCount();
    const SelectedCP bar = std::make_pair(_shapes[2]->getControlPointAtIndex(0), _shapes[2]->getFeatherPointAtIndex(0));

    std::vector<unsigned long long> before = buildIds();
    _ui->featherBarBeingHovered = bar;
    EXPECT_EQ(1u, redraw());
    expectOnlyListRebuilt(before, hoveredList);
    EXPECT_EQ(0u, redraw());

    before = buildIds();
    _ui->featherBarBeingHovered = SelectedCP();
    _ui->featherBarBeingDragged = bar;
    _ui->state = eEventStateDraggingFeatherBar;
    EXPECT_EQ(1u, redraw());
    expectOnlyListRebuilt(before, hoveredList);
    EXPECT_EQ(0u, redraw());

    before = buildIds();
    _ui->state = eEventStateNone;
    _ui->featherBarBeingDragged = SelectedCP();
    EXPECT_EQ(1u, redraw());
    expectOnlyListRebuilt(before, hoveredList);
    EXPECT_EQ(0u, redraw());

    // The hover and drag state is read on every pass; the selection split stays.
    EXPECT_EQ(splits, _ui->curvesOverlaySelectionBuildCount());
}

// With every shape and the linked shape's points selected, the track moves one point and only
// that shape's list is rebuilt.
TEST_F(RotoCurvesOverlayCacheTest, MovingALinkedTrackRebuildsOnlyItsShapeWithEveryShapeSelected)
{
    NodePtr tracker = createNode(QString::fromUtf8(PLUGINID_NATRON_TRACKER));
    ASSERT_TRUE(tracker != nullptr);
    ASSERT_TRUE(tracker->getTrackerContext() != nullptr);
    TrackMarkerPtr marker = tracker->getTrackerContext()->createMarker();
    ASSERT_TRUE(marker != nullptr);
    KnobDoublePtr centre = marker->getCenterKnob();
    ASSERT_TRUE(centre != nullptr);
    centre->setValueAtTime(_time, 200., ViewSpec::all(), 0);
    centre->setValueAtTime(_time, 300., ViewSpec::all(), 1);
    _shapes[1]->linkPointToTrack(0, marker, _time);
    ASSERT_TRUE(_shapes[1]->hasTrackLinks());
    EXPECT_FALSE(_shapes[0]->hasTrackLinks());
    EXPECT_FALSE(_shapes[2]->hasTrackLinks());

    _ui->selectedItems.clear();
    for (std::size_t i = 0; i < _shapes.size(); ++i) {
        _ui->selectedItems.push_back(_shapes[i]);
    }
    selectPointsOf(1);
    redraw();
    ASSERT_EQ(3u, _viewport.drawn.size());
    const int linkedList = listOf(1);
    ASSERT_NE(-1, linkedList);
    EXPECT_EQ(0u, redraw());
    const unsigned long long splits = _ui->curvesOverlaySelectionBuildCount();

    BezierCPPtr cp = _shapes[1]->getControlPointAtIndex(0);
    ASSERT_TRUE(cp != nullptr);
    double x0 = 0., y0 = 0.;
    ASSERT_TRUE(cp->getPositionAtTime(false, _time, ViewIdx(0), &x0, &y0));

    const std::vector<unsigned long long> before = buildIds();
    centre->setValueAtTime(_time, 230., ViewSpec::all(), 0);
    centre->setValueAtTime(_time, 320., ViewSpec::all(), 1);
    EXPECT_EQ(1u, redraw());
    expectOnlyListRebuilt(before, linkedList);
    EXPECT_TRUE(drawsPointNear(_viewport.drawn[linkedList], x0 + 30., y0 + 20.));
    EXPECT_FALSE(drawsPointNear(_viewport.drawn[linkedList], x0, y0));
    EXPECT_EQ(splits, _ui->curvesOverlaySelectionBuildCount());
    EXPECT_EQ(0u, redraw());
}

// A point linked to a track moves when the track does, with no Roto knob changing: the shape's
// list is rebuilt and draws the point where the track put it.
TEST_F(RotoCurvesOverlayCacheTest, TrackLinkedPointMoveRebuildsItsList)
{
    NodePtr tracker = createNode(QString::fromUtf8(PLUGINID_NATRON_TRACKER));
    ASSERT_TRUE(tracker != nullptr);
    ASSERT_TRUE(tracker->getTrackerContext() != nullptr);
    TrackMarkerPtr marker = tracker->getTrackerContext()->createMarker();
    ASSERT_TRUE(marker != nullptr);
    KnobDoublePtr centre = marker->getCenterKnob();
    ASSERT_TRUE(centre != nullptr);
    centre->setValueAtTime(_time, 200., ViewSpec::all(), 0);
    centre->setValueAtTime(_time, 300., ViewSpec::all(), 1);
    _shapes[1]->linkPointToTrack(0, marker, _time);
    ASSERT_TRUE(_shapes[1]->hasTrackLinks());

    redraw();
    const std::vector<const OverlayDrawList*> lists = _viewport.drawn;
    ASSERT_EQ(3u, lists.size());
    int selectedList = -1;
    for (std::size_t i = 0; i < lists.size(); ++i) {
        if (shapeAt(lists[i]) == 1) {
            selectedList = (int)i;
        }
    }
    ASSERT_NE(-1, selectedList);
    BezierCPPtr cp = _shapes[1]->getControlPointAtIndex(0);
    ASSERT_TRUE(cp != nullptr);
    double x0, y0;
    ASSERT_TRUE(cp->getPositionAtTime(false, _time, ViewIdx(0), &x0, &y0));
    EXPECT_TRUE(drawsPointNear(lists[selectedList], x0, y0));
    const unsigned long long before = lists[selectedList]->buildId();
    EXPECT_EQ(0u, redraw());

    centre->setValueAtTime(_time, 230., ViewSpec::all(), 0);
    centre->setValueAtTime(_time, 320., ViewSpec::all(), 1);
    double x1, y1;
    ASSERT_TRUE(cp->getPositionAtTime(false, _time, ViewIdx(0), &x1, &y1));
    EXPECT_NEAR(x0 + 30., x1, 1e-6);
    EXPECT_NEAR(y0 + 20., y1, 1e-6);

    EXPECT_EQ(1u, redraw());
    ASSERT_EQ(lists, _viewport.drawn);
    EXPECT_NE(before, lists[selectedList]->buildId());
    EXPECT_TRUE(drawsPointNear(lists[selectedList], x1, y1));
    EXPECT_FALSE(drawsPointNear(lists[selectedList], x0, y0));
    EXPECT_EQ(0u, redraw());
}

// An animated transform knob moves the shape when only the time changes, and moving back to the
// first time draws the shape where it was.
TEST_F(RotoCurvesOverlayCacheTest, AnimatedTransformKnobChangedByTimeRedrawsTheList)
{
    KnobDoublePtr translate = translateKnobOf(_shapes[1]->getKnobs());
    ASSERT_TRUE(translate != nullptr);
    const double first = _time;
    const double second = _time + 10.;
    translate->setValueAtTime(first, 0., ViewSpec::all(), 0);
    translate->setValueAtTime(second, 50., ViewSpec::all(), 0);

    redraw();
    BezierOverlayPolygonsConstPtr atFirst = _shapes[1]->getOverlayPolygons(first, true);
    ASSERT_TRUE(atFirst != nullptr);
    ASSERT_GE(atFirst->curve.size(), 2u);
    const double firstX = atFirst->curve[0];
    const double firstY = atFirst->curve[1];
    const std::vector<const OverlayDrawList*> lists = _viewport.drawn;
    ASSERT_EQ(3u, lists.size());
    int selectedList = -1;
    for (std::size_t i = 0; i < lists.size(); ++i) {
        if (drawsPointNear(lists[i], firstX, firstY)) {
            selectedList = (int)i;
        }
    }
    ASSERT_NE(-1, selectedList);

    _time = second;
    EXPECT_LE(1u, redraw());
    ASSERT_EQ(lists, _viewport.drawn);
    BezierOverlayPolygonsConstPtr atSecond = _shapes[1]->getOverlayPolygons(second, true);
    ASSERT_TRUE(atSecond != nullptr);
    ASSERT_GE(atSecond->curve.size(), 2u);
    EXPECT_NEAR(firstX + 50., atSecond->curve[0], 1e-3);
    EXPECT_NEAR(firstY, atSecond->curve[1], 1e-3);
    EXPECT_TRUE(drawsPointNear(lists[selectedList], atSecond->curve[0], atSecond->curve[1]));
    EXPECT_FALSE(drawsPointNear(lists[selectedList], firstX, firstY));
    EXPECT_EQ(0u, redraw());

    _time = first;
    EXPECT_LE(1u, redraw());
    EXPECT_TRUE(drawsPointNear(lists[selectedList], firstX, firstY));
}

// The layer's transform moves every shape in it with no shape knob changing.
TEST_F(RotoCurvesOverlayCacheTest, LayerTransformMoveRebuildsTheShapesLists)
{
    RotoLayerPtr layer = _shapes[1]->getParentLayer();
    ASSERT_TRUE(layer != nullptr);
    KnobDoublePtr translate = translateKnobOf(layer->getKnobs());
    ASSERT_TRUE(translate != nullptr);

    redraw();
    BezierOverlayPolygonsConstPtr before = _shapes[1]->getOverlayPolygons(_time, true);
    ASSERT_TRUE(before != nullptr);
    ASSERT_GE(before->curve.size(), 2u);
    const double x0 = before->curve[0];
    const double y0 = before->curve[1];
    EXPECT_EQ(0u, redraw());

    translate->setValue(25., ViewSpec::all(), 1);
    EXPECT_EQ(3u, redraw());
    BezierOverlayPolygonsConstPtr after = _shapes[1]->getOverlayPolygons(_time, true);
    ASSERT_TRUE(after != nullptr);
    ASSERT_GE(after->curve.size(), 2u);
    EXPECT_NEAR(x0, after->curve[0], 1e-3);
    EXPECT_NEAR(y0 + 25., after->curve[1], 1e-3);
    bool drawn = false;
    for (std::size_t i = 0; i < _viewport.drawn.size(); ++i) {
        drawn = drawn || drawsPointNear(_viewport.drawn[i], after->curve[0], after->curve[1]);
    }
    EXPECT_TRUE(drawn);
    EXPECT_EQ(0u, redraw());
}

// The selected points' box is computed again only when what it is computed from changes.
TEST_F(RotoCurvesOverlayCacheTest, UnchangedPassKeepsTheSelectedPointsBox)
{
    selectPointsOf(1);
    EXPECT_EQ(1u, redrawPass());
    const QRectF box = _ui->selectedCpsBbox;
    EXPECT_TRUE(_ui->showCpsBbox);
    for (int i = 0; i < 3; ++i) {
        EXPECT_EQ(0u, redrawPass()) << i;
    }
    EXPECT_EQ(box, _ui->selectedCpsBbox);

    // A pen event computes the box after its edit; the next pass cannot know what it read.
    _ui->computeSelectedCpsBBOX();
    EXPECT_EQ(1u, redrawPass());
    EXPECT_EQ(0u, redrawPass());

    selectPointsOf(2);
    EXPECT_EQ(1u, redrawPass());
    EXPECT_NEAR(box.left() + 100., _ui->selectedCpsBbox.left(), 1e-6);
    EXPECT_EQ(0u, redrawPass());

    _ui->clearCPSSelection();
    EXPECT_EQ(0u, redrawPass());
    selectPointsOf(2);
    EXPECT_EQ(1u, redrawPass());
    EXPECT_NEAR(box.left() + 100., _ui->selectedCpsBbox.left(), 1e-6);
}

TEST_F(RotoCurvesOverlayCacheTest, TransformKnobMoveUpdatesTheSelectedPointsBox)
{
    KnobDoublePtr translate = translateKnobOf(_shapes[1]->getKnobs());
    ASSERT_TRUE(translate != nullptr);
    selectPointsOf(1);
    redrawPass();
    const QRectF before = _ui->selectedCpsBbox;
    EXPECT_EQ(0u, redrawPass());

    translate->setValue(25., ViewSpec::all(), 0);
    EXPECT_EQ(1u, redrawPass());
    EXPECT_NEAR(before.left() + 25., _ui->selectedCpsBbox.left(), 1e-6);
    EXPECT_NEAR(before.right() + 25., _ui->selectedCpsBbox.right(), 1e-6);
    EXPECT_EQ(0u, redrawPass());
}

TEST_F(RotoCurvesOverlayCacheTest, MovingASelectedPointUpdatesTheSelectedPointsBox)
{
    selectPointsOf(1);
    redrawPass();
    const QRectF before = _ui->selectedCpsBbox;
    EXPECT_EQ(0u, redrawPass());

    // Point 0 is a left corner of the square.
    _shapes[1]->movePointByIndex(0, _time, -5., 0.);
    EXPECT_EQ(1u, redrawPass());
    EXPECT_NEAR(before.left() - 5., _ui->selectedCpsBbox.left(), 1e-6);
    EXPECT_NEAR(before.right(), _ui->selectedCpsBbox.right(), 1e-6);
    EXPECT_EQ(0u, redrawPass());
}

// The track moves the linked point with no Roto knob or point edit.
TEST_F(RotoCurvesOverlayCacheTest, MovingALinkedTrackUpdatesTheSelectedPointsBox)
{
    NodePtr tracker = createNode(QString::fromUtf8(PLUGINID_NATRON_TRACKER));
    ASSERT_TRUE(tracker != nullptr);
    ASSERT_TRUE(tracker->getTrackerContext() != nullptr);
    TrackMarkerPtr marker = tracker->getTrackerContext()->createMarker();
    ASSERT_TRUE(marker != nullptr);
    KnobDoublePtr centre = marker->getCenterKnob();
    ASSERT_TRUE(centre != nullptr);
    centre->setValueAtTime(_time, 200., ViewSpec::all(), 0);
    centre->setValueAtTime(_time, 300., ViewSpec::all(), 1);
    _shapes[1]->linkPointToTrack(0, marker, _time);
    ASSERT_TRUE(_shapes[1]->hasTrackLinks());

    selectPointsOf(1);
    redrawPass();
    const QRectF before = _ui->selectedCpsBbox;
    EXPECT_EQ(0u, redrawPass());

    BezierCPPtr cp = _shapes[1]->getControlPointAtIndex(0);
    ASSERT_TRUE(cp != nullptr);
    double x0 = 0., y0 = 0.;
    cp->getPositionAtTime(true, _time, ViewIdx(0), &x0, &y0);
    // The box stores the highest y as its top; the move below must raise that edge and stay inside the right one.
    ASSERT_NEAR(before.top(), y0, 1e-6);
    ASSERT_LT(x0 + 30., before.right());

    centre->setValueAtTime(_time, 230., ViewSpec::all(), 0);
    centre->setValueAtTime(_time, 320., ViewSpec::all(), 1);
    EXPECT_EQ(1u, redrawPass());
    double x1 = 0., y1 = 0.;
    cp->getPositionAtTime(true, _time, ViewIdx(0), &x1, &y1);
    EXPECT_NEAR(x0 + 30., x1, 1e-6);
    EXPECT_NEAR(y0 + 20., y1, 1e-6);
    EXPECT_NEAR(before.top() + 20., _ui->selectedCpsBbox.top(), 1e-6);
    EXPECT_NEAR(before.right(), _ui->selectedCpsBbox.right(), 1e-6);
    EXPECT_NEAR(before.bottom(), _ui->selectedCpsBbox.bottom(), 1e-6);
    EXPECT_EQ(0u, redrawPass());
}

TEST_F(RotoCurvesOverlayCacheTest, ChangingTimeUpdatesTheSelectedPointsBox)
{
    KnobDoublePtr translate = translateKnobOf(_shapes[1]->getKnobs());
    ASSERT_TRUE(translate != nullptr);
    const double first = _time;
    const double second = _time + 10.;
    translate->setValueAtTime(first, 0., ViewSpec::all(), 0);
    translate->setValueAtTime(second, 50., ViewSpec::all(), 0);

    selectPointsOf(1);
    redrawPass();
    const QRectF atFirst = _ui->selectedCpsBbox;
    EXPECT_EQ(0u, redrawPass());

    getApp()->getTimeLine()->seekFrame((SequenceTime)second, false, NULL, eTimelineChangeReasonOtherSeek);
    ASSERT_EQ(second, _context->getTimelineCurrentTime());
    _time = second;
    EXPECT_EQ(1u, redrawPass());
    EXPECT_NEAR(atFirst.left() + 50., _ui->selectedCpsBbox.left(), 1e-6);
    EXPECT_EQ(0u, redrawPass());

    getApp()->getTimeLine()->seekFrame((SequenceTime)first, false, NULL, eTimelineChangeReasonOtherSeek);
    ASSERT_EQ(first, _context->getTimelineCurrentTime());
    _time = first;
    EXPECT_EQ(1u, redrawPass());
    EXPECT_NEAR(atFirst.left(), _ui->selectedCpsBbox.left(), 1e-6);
    EXPECT_EQ(0u, redrawPass());
}

// The points per segment of a closed curve's polygon, each segment but the last point it shares.
static int
pointsPerSegment(const std::vector<float>& polygon,
                 int segments)
{
    return (int)(polygon.size() / 2) / segments + 1;
}

// Zooming past a sqrt(2) step of the pixel size evaluates the curves again for the new zoom;
// zooming within one does not.
TEST_F(RotoCurvesOverlayCacheTest, ZoomPastAPixelSizeStepRebuildsTheLists)
{
    selectPointsOf(1);
    redrawPass();
    EXPECT_EQ(0u, redraw());
    BezierOverlayPolygonsConstPtr atOne = _shapes[1]->getOverlayPolygons(_time, true);
    ASSERT_TRUE(atOne != nullptr);

    _viewport.pixelSize = 0.5;
    EXPECT_EQ(3u, redraw());
    EXPECT_EQ(0u, redraw());
    BezierOverlayPolygonsConstPtr atHalf = _shapes[1]->getOverlayPolygons(_time, true);
    ASSERT_TRUE(atHalf != nullptr);
    EXPECT_NE(atOne.get(), atHalf.get());
    EXPECT_GT(atHalf->curve.size(), atOne->curve.size());
    redrawPass();
    EXPECT_EQ(0u, redrawPass());

    // 0.6 lies in the step starting at 0.5.
    _viewport.pixelSize = 0.6;
    EXPECT_EQ(0u, redraw());
    EXPECT_EQ(atHalf.get(), _shapes[1]->getOverlayPolygons(_time, true).get());
    EXPECT_EQ(0u, redrawPass());

    _viewport.pixelSize = 1.;
    EXPECT_EQ(3u, redraw());
    EXPECT_EQ(0u, redraw());
}

// The curves are as dense as the overlay pixel scale asks, whatever the viewport's own pixel
// scale, and the caches follow a change of it without any key of their own.
TEST_F(RotoCurvesOverlayCacheTest, CurveDensityFollowsTheOverlayPixelScale)
{
    const int sides = 4;
    redraw();
    EXPECT_EQ(0u, redraw());
    BezierOverlayPolygonsConstPtr plain = _shapes[1]->getOverlayPolygons(_time, true);
    ASSERT_TRUE(plain != nullptr);
    EXPECT_EQ(40 / Bezier::kOverlayPixelsPerPoint, pointsPerSegment(plain->curve, sides));
    const std::vector<U64> plainHashes = drawnHashes();

    _viewport.overlayFactor = 0.5;
    EXPECT_EQ(3u, redraw());
    EXPECT_EQ(0u, redraw());
    BezierOverlayPolygonsConstPtr dense = _shapes[1]->getOverlayPolygons(_time, true);
    ASSERT_TRUE(dense != nullptr);
    EXPECT_NE(plain.get(), dense.get());
    EXPECT_EQ(2 * pointsPerSegment(plain->curve, sides), pointsPerSegment(dense->curve, sides));
    EXPECT_EQ(2 * pointsPerSegment(plain->feather, sides), pointsPerSegment(dense->feather, sides));
    const std::vector<U64> denseHashes = drawnHashes();
    ASSERT_EQ(plainHashes.size(), denseHashes.size());
    for (std::size_t i = 0; i < plainHashes.size(); ++i) {
        EXPECT_NE(plainHashes[i], denseHashes[i]) << i;
    }

    _viewport.overlayFactor = 2.;
    EXPECT_EQ(3u, redraw());
    BezierOverlayPolygonsConstPtr sparse = _shapes[1]->getOverlayPolygons(_time, true);
    ASSERT_TRUE(sparse != nullptr);
    EXPECT_EQ(40 / (2 * Bezier::kOverlayPixelsPerPoint), pointsPerSegment(sparse->curve, sides));

    _viewport.overlayFactor = 1.;
    EXPECT_EQ(3u, redraw());
    EXPECT_EQ(0u, redraw());
    BezierOverlayPolygonsConstPtr back = _shapes[1]->getOverlayPolygons(_time, true);
    ASSERT_TRUE(back != nullptr);
    EXPECT_EQ(plain->curve, back->curve);
    EXPECT_EQ(plain->feather, back->feather);
    EXPECT_EQ(plainHashes, drawnHashes());
}

// A segment gets about one point per kOverlayPixelsPerPoint screen pixels of its length, within
// the floor and the cap. Each side of the square is a straight 40 unit segment.
TEST_F(RotoCurvesOverlayCacheTest, SegmentPointCountFollowsItsScreenLength)
{
    const BezierPtr& square = _shapes[0];
    const int sides = 4;

    BezierOverlayPolygonsConstPtr p = square->getOverlayPolygons(_time, true, 1.);
    ASSERT_TRUE(p != nullptr);
    EXPECT_EQ(40 / Bezier::kOverlayPixelsPerPoint, pointsPerSegment(p->curve, sides));
    EXPECT_EQ(40 / Bezier::kOverlayPixelsPerPoint, pointsPerSegment(p->feather, sides));

    p = square->getOverlayPolygons(_time, true, 0.5);
    EXPECT_EQ(2 * 40 / Bezier::kOverlayPixelsPerPoint, pointsPerSegment(p->curve, sides));
    EXPECT_EQ(2 * 40 / Bezier::kOverlayPixelsPerPoint, pointsPerSegment(p->feather, sides));

    // Sized for the finer end of the zoom band 0.6 falls in.
    p = square->getOverlayPolygons(_time, true, 0.6);
    EXPECT_EQ(2 * 40 / Bezier::kOverlayPixelsPerPoint, pointsPerSegment(p->curve, sides));

    p = square->getOverlayPolygons(_time, true, 0.25);
    EXPECT_EQ(4 * 40 / Bezier::kOverlayPixelsPerPoint, pointsPerSegment(p->curve, sides));

    p = square->getOverlayPolygons(_time, true, 4.);
    EXPECT_EQ(Bezier::kOverlayMinPointsPerSegment, pointsPerSegment(p->curve, sides));

    p = square->getOverlayPolygons(_time, true, 0.01);
    EXPECT_EQ(Bezier::kOverlayMaxPointsPerSegment, pointsPerSegment(p->curve, sides));

    // The polygon still runs along the square's sides.
    for (std::size_t i = 0; i + 1 < p->curve.size(); i += 2) {
        const double x = p->curve[i];
        const double y = p->curve[i + 1];
        const bool onSide = (std::abs(x - 10.) < 1e-3) || (std::abs(x - 50.) < 1e-3) || (std::abs(y - 20.) < 1e-3) || (std::abs(y + 20.) < 1e-3);
        EXPECT_TRUE(onSide) << x << " " << y;
    }
}

// 100 shapes with every fifth one selected draw as about 40 lists: each selected shape alone and
// the unselected shapes between two selected ones together. Selecting an unselected shape inside a
// run of unselected shapes splits that run into the shapes before it, the shape itself and the shapes
// after it. So at most three lists hold content that no list held before, and every other list keeps
// its content and its build.
TEST_F(RotoCurvesOverlayCacheTest, SelectingOneOf100ShapesUploadsOnlyTheListsAroundIt)
{
    std::vector<std::size_t> selected;
    warmManyShapes(&selected);
    ASSERT_LE((std::size_t)kManyShapes / 5, _viewport.drawn.size());
    const std::vector<unsigned long long> before = buildIds();
    const std::set<unsigned long long> beforeIds(before.begin(), before.end());
    ASSERT_EQ(before.size(), beforeIds.size());

    // Index 52 sits between the selected 50 and 55, in the middle of the render order.
    selected.insert(selected.begin() + 11, 52);
    const unsigned long long rebuilt = changeAndRedraw(selected, ShapeChange());
    EXPECT_LE(rebuilt, 3u);
    std::size_t newBuilds = 0;
    for (std::size_t i = 0; i < _viewport.drawn.size(); ++i) {
        if (beforeIds.find(_viewport.drawn[i]->buildId()) == beforeIds.end()) {
            ++newBuilds;
        }
    }
    EXPECT_LE(newBuilds, 3u);

    // The lists after the change draw what lists built from nothing draw for the same selection.
    EXPECT_TRUE(drawnHashes() == drawnByFreshCache(selected, ShapeChange()));
}

// Deselecting the selected shape 50 joins the unselected shapes 46 to 49 before it, itself and the
// unselected 51 to 54 after it into one run, whose first item, last item and count no list had.
// That run is the only list rebuilt; the lists on either side keep their runs.
TEST_F(RotoCurvesOverlayCacheTest, DeselectingOneOf100ShapesRebuildsOnlyTheMergedRun)
{
    std::vector<std::size_t> selected;
    warmManyShapes(&selected);
    const std::size_t listsBefore = _viewport.drawn.size();

    selected.erase(std::find(selected.begin(), selected.end(), (std::size_t)50));
    EXPECT_LE(changeAndRedraw(selected, ShapeChange()), 1u);
    EXPECT_EQ(listsBefore - 2, _viewport.drawn.size());
    EXPECT_TRUE(drawnHashes() == drawnByFreshCache(selected, ShapeChange()));
}

// Deleting the unselected shape 52 shortens the run 51 to 54 to three shapes, which is a run no list
// held. That run is the only list rebuilt, and the number of lists is unchanged.
TEST_F(RotoCurvesOverlayCacheTest, DeletingOneOf100ShapesRebuildsOnlyItsRun)
{
    std::vector<std::size_t> selected;
    warmManyShapes(&selected);
    const std::size_t listsBefore = _viewport.drawn.size();

    const ShapeChange removeMiddle = [](const RotoContextPtr& context, std::vector<BezierPtr>* shapes) {
        context->removeItem((*shapes)[52]);
        (*shapes)[52].reset();
    };
    EXPECT_LE(changeAndRedraw(selected, removeMiddle), 1u);
    EXPECT_EQ(listsBefore, _viewport.drawn.size());
    EXPECT_TRUE(drawnHashes() == drawnByFreshCache(selected, removeMiddle));
}

// A new unselected shape put next to shape 52 lengthens the run 51 to 54 to five shapes, which is a
// run no list held. That run is the only list rebuilt, and the number of lists is unchanged.
TEST_F(RotoCurvesOverlayCacheTest, InsertingOneShapeAmong100RebuildsOnlyItsRun)
{
    std::vector<std::size_t> selected;
    warmManyShapes(&selected);
    const std::size_t listsBefore = _viewport.drawn.size();

    const double time = _time;
    const ShapeChange insertMiddle = [time](const RotoContextPtr& context, std::vector<BezierPtr>* shapes) {
        BezierPtr added = context->makeSquare(5., 1100., 30., time);
        ASSERT_TRUE(added != nullptr);
        RotoLayerPtr layer = (*shapes)[52]->getParentLayer();
        ASSERT_TRUE(layer != nullptr);
        layer->insertItem(added, layer->getChildIndex((*shapes)[52]));
        shapes->push_back(added);
    };
    EXPECT_LE(changeAndRedraw(selected, insertMiddle), 1u);
    EXPECT_EQ(listsBefore, _viewport.drawn.size());
    EXPECT_TRUE(drawnHashes() == drawnByFreshCache(selected, insertMiddle));
}

// With every shape selected each one is its own list.
TEST_F(RotoCurvesOverlayCacheTest, SelectingAll100ShapesDrawsWhatAFreshCacheDraws)
{
    std::vector<std::size_t> selected;
    warmManyShapes(&selected);

    selected.clear();
    for (std::size_t i = 0; i < _shapes.size(); ++i) {
        selected.push_back(i);
    }
    changeAndRedraw(selected, ShapeChange());
    EXPECT_EQ(_shapes.size(), _viewport.drawn.size());
    EXPECT_TRUE(drawnHashes() == drawnByFreshCache(selected, ShapeChange()));
}

TEST_F(RotoCurvesOverlayCacheTest, SelectingTheSameShapesAgainUploadsNothing)
{
    addGridShapes(_context, _time, &_shapes);
    std::vector<std::size_t> selected;
    for (std::size_t i = 0; i < _shapes.size(); i += 5) {
        selected.push_back(i);
    }
    applySelection(_context, _ui, _shapes, selected);
    redraw();
    const std::vector<unsigned long long> before = buildIds();

    applySelection(_context, _ui, _shapes, selected);
    EXPECT_EQ(0u, redraw());
    EXPECT_TRUE(before == buildIds());
}

TEST(OverlayDrawListRunCaches, EntriesKeepTheirAddressUntilAPassDoesNotFindThem)
{
    OverlayDrawListRunCaches<int> caches;
    int items[4];
    const OverlayDrawListRunKey a = { &items[0], &items[1], 2 };
    const OverlayDrawListRunKey b = { &items[2], &items[3], 2 };
    const OverlayDrawListRunKey c = { &items[0], &items[3], 4 };

    caches.restart();
    OverlayDrawListRunCaches<int>::Entry* entryA = &caches.find(a);
    OverlayDrawListRunCaches<int>::Entry* entryB = &caches.find(b);
    caches.trim();
    EXPECT_NE(entryA, entryB);
    EXPECT_EQ(2u, caches.size());
    ASSERT_TRUE(entryA->cache.rebuildFor(1) != nullptr);

    // Found again: same entry, same address, and nothing to rebuild.
    caches.restart();
    EXPECT_EQ(entryA, &caches.find(a));
    EXPECT_EQ(entryB, &caches.find(b));
    OverlayDrawListRunCaches<int>::Entry* entryC = &caches.find(c);
    EXPECT_NE(entryC, entryA);
    EXPECT_NE(entryC, entryB);
    caches.trim();
    EXPECT_EQ(3u, caches.size());
    EXPECT_TRUE(entryA->cache.rebuildFor(1) == nullptr);

    // Not looked up in a pass: trim() erases it.
    caches.restart();
    EXPECT_EQ(entryA, &caches.find(a));
    caches.trim();
    EXPECT_EQ(1u, caches.size());
    EXPECT_EQ(entryA, &caches.find(a));
}
