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
#include <future>
#include <list>
#include <memory>
#include <string>
#include <thread>
#include <vector>

#include <gtest/gtest.h>

#include <QString>

#include "BaseTest.h"

#include "Engine/AppInstance.h"
#include "Engine/Bezier.h"
#include "Engine/EffectInstance.h"
#include "Engine/Node.h"
#include "Engine/OverlayDrawList.h"
#include "Engine/OverlaySupport.h"
#include "Engine/Project.h"
#include "Engine/RectD.h"
#include "Engine/RotoContext.h"
#include "Engine/RotoItem.h"
#include "Engine/RotoLayer.h"
#include "Engine/RotoPaint.h"
#include "Engine/RotoPaintInteract.h"

NATRON_NAMESPACE_USING

namespace {

// A read that waited on the held mutex would take kHoldLimit; a prompt one takes far less than kPromptMs.
const std::chrono::milliseconds kHoldLimit(10000);
const double kPromptMs = 2000.;

double
msSince(std::chrono::steady_clock::time_point start)
{
    return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
}

// Draws are recorded, not rendered.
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

// Holds the context mutex on its own thread, as a render thread would, until release() or kHoldLimit.
class ContextMutexHolder {
public:
    explicit ContextMutexHolder(const RotoContextPtr& context)
    {
        std::future<void> held = _held.get_future();
        std::shared_future<void> released = _released.get_future().share();
        _thread = std::thread([context, released, this]() {
            std::shared_ptr<void> hold = context->holdContextMutexForTests();
            _held.set_value();
            released.wait_for(kHoldLimit);
            hold.reset();
        });
        held.wait();
    }

    ~ContextMutexHolder()
    {
        release();
    }

    void release()
    {
        if (_thread.joinable()) {
            _released.set_value();
            _thread.join();
        }
    }

private:
    std::promise<void> _held;
    std::promise<void> _released;
    std::thread _thread;
};

std::vector<RotoDrawableItem*>
itemsOf(const RotoCurveContext::RenderOrderConstPtr& order)
{
    std::vector<RotoDrawableItem*> items;
    for (std::vector<RotoDrawableItemWPtr>::const_iterator it = order->items.begin(); it != order->items.end(); ++it) {
        items.push_back(it->lock().get());
    }

    return items;
}

std::vector<RotoDrawableItem*>
itemsOf(const std::list<RotoDrawableItemPtr>& list)
{
    std::vector<RotoDrawableItem*> items;
    for (std::list<RotoDrawableItemPtr>::const_iterator it = list.begin(); it != list.end(); ++it) {
        items.push_back(it->get());
    }

    return items;
}

} // namespace

class RotoRenderOrderSnapshotTest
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

    NodePtr _node;
    EffectInstancePtr _effect;
    RotoPaintInteractPtr _ui;
    RotoContextPtr _context;
    double _time = 0.;
    std::vector<BezierPtr> _shapes;
};

TEST_F(RotoRenderOrderSnapshotTest, ReadWhileAnotherThreadHoldsTheContextMutexReturnsThePublishedOrder)
{
    const RotoCurveContext::RenderOrderConstPtr published = _context->getRenderOrder();
    ASSERT_TRUE(published != nullptr);
    const std::vector<RotoDrawableItem*> expected = itemsOf(_context->getCurvesByRenderOrder());
    ASSERT_EQ(3u, expected.size());

    RotoCurveContext::RenderOrderConstPtr read;
    std::list<RotoDrawableItemPtr> curves;
    double elapsedMs = 0.;
    {
        ContextMutexHolder holder(_context);
        const std::chrono::steady_clock::time_point start = std::chrono::steady_clock::now();
        read = _context->getRenderOrder();
        curves = _context->getCurvesByRenderOrder();
        elapsedMs = msSince(start);
        holder.release();
    }

    EXPECT_LT(elapsedMs, kPromptMs);
    EXPECT_EQ(published.get(), read.get());
    EXPECT_EQ(expected, itemsOf(curves));
}

TEST_F(RotoRenderOrderSnapshotTest, EditsPublishANewOrder)
{
    const RotoCurveContext::RenderOrderConstPtr first = _context->getRenderOrder();
    EXPECT_EQ(first.get(), _context->getRenderOrder().get());
    ASSERT_EQ(3u, first->items.size());

    BezierPtr added = _context->makeSquare(400., 20., 40., _time);
    ASSERT_NE(added, nullptr);
    const RotoCurveContext::RenderOrderConstPtr afterAdd = _context->getRenderOrder();
    EXPECT_NE(first.get(), afterAdd.get());
    const std::vector<RotoDrawableItem*> addedItems = itemsOf(afterAdd);
    ASSERT_EQ(4u, addedItems.size());
    EXPECT_NE(addedItems.end(), std::find(addedItems.begin(), addedItems.end(), added.get()));
    EXPECT_EQ(addedItems, itemsOf(_context->getCurvesByRenderOrder(false)));

    // A read while another thread holds the mutex gets the order the edit published.
    {
        ContextMutexHolder holder(_context);
        EXPECT_EQ(afterAdd.get(), _context->getRenderOrder().get());
        holder.release();
    }

    _shapes[1]->setGloballyActivated(false, true);
    const RotoCurveContext::RenderOrderConstPtr afterDeactivate = _context->getRenderOrder();
    EXPECT_NE(afterAdd.get(), afterDeactivate.get());
    const std::vector<RotoDrawableItem*> active = itemsOf(_context->getCurvesByRenderOrder());
    EXPECT_EQ(3u, active.size());
    EXPECT_EQ(active.end(), std::find(active.begin(), active.end(), _shapes[1].get()));
    EXPECT_EQ(4u, _context->getCurvesByRenderOrder(false).size());

    _context->removeItem(_shapes[0]);
    const RotoCurveContext::RenderOrderConstPtr afterRemove = _context->getRenderOrder();
    EXPECT_NE(afterDeactivate.get(), afterRemove.get());
    const std::vector<RotoDrawableItem*> remaining = itemsOf(_context->getCurvesByRenderOrder(false));
    EXPECT_EQ(3u, remaining.size());
    EXPECT_EQ(remaining.end(), std::find(remaining.begin(), remaining.end(), _shapes[0].get()));
}

TEST_F(RotoRenderOrderSnapshotTest, CurvesOverlayDrawsWhileAnotherThreadHoldsTheContextMutex)
{
    RecordingViewport viewport;
    _effect->setCurrentViewportForOverlays_public(&viewport);
    _ui->drawCurvesOverlay(_time);
    const std::size_t drawnBefore = viewport.drawn.size();
    ASSERT_GT(drawnBefore, 0u);
    viewport.drawn.clear();

    double elapsedMs = 0.;
    {
        ContextMutexHolder holder(_context);
        const std::chrono::steady_clock::time_point start = std::chrono::steady_clock::now();
        _ui->drawCurvesOverlay(_time);
        elapsedMs = msSince(start);
        holder.release();
    }
    _effect->setCurrentViewportForOverlays_public(NULL);

    EXPECT_LT(elapsedMs, kPromptMs);
    EXPECT_EQ(drawnBefore, viewport.drawn.size());
}
