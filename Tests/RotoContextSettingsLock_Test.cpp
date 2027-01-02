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

#include <atomic>
#include <chrono>
#include <future>
#include <memory>
#include <thread>
#include <vector>

#include <gtest/gtest.h>

#include <QString>

#include "BaseTest.h"

#include "Engine/AppInstance.h"
#include "Engine/Bezier.h"
#include "Engine/Node.h"
#include "Engine/Project.h"
#include "Engine/RectD.h"
#include "Engine/RippleEditKeys.h"
#include "Engine/RotoContext.h"
#include "Engine/RotoItem.h"
#include "Engine/RotoLayer.h"

NATRON_NAMESPACE_USING

namespace {

// Bounds the test if a read does wait on the held mutex: the holder gives up after this long and
// reports it, so a blocking read fails instead of hanging.
const std::chrono::milliseconds kHoldLimit(10000);

// Holds the context mutex on its own thread, as a render thread would, until release() or kHoldLimit.
class ContextMutexHolder {
public:
    explicit ContextMutexHolder(const RotoContextPtr& context)
        : _gaveUp(false)
    {
        std::future<void> held = _held.get_future();
        std::shared_future<void> released = _released.get_future().share();
        _thread = std::thread([context, released, this]() {
            std::shared_ptr<void> hold = context->holdContextMutexForTests();
            _held.set_value();
            if (released.wait_for(kHoldLimit) == std::future_status::timeout) {
                _gaveUp = true;
            }
            hold.reset();
        });
        held.wait();
    }

    ~ContextMutexHolder()
    {
        release();
    }

    // False when the holder gave up at kHoldLimit before the test let go of it.
    bool heldUntilReleased()
    {
        release();

        return !_gaveUp;
    }

private:
    void release()
    {
        if (_thread.joinable()) {
            _released.set_value();
            _thread.join();
        }
    }

    std::promise<void> _held;
    std::promise<void> _released;
    std::thread _thread;
    std::atomic<bool> _gaveUp;
};

bool
sameRect(const RectD& a,
         const RectD& b)
{
    return (a.x1 == b.x1) && (a.y1 == b.y1) && (a.x2 == b.x2) && (a.y2 == b.y2);
}

} // namespace

class RotoContextSettingsLockTest
    : public BaseTest {
protected:
    void SetUp() OVERRIDE
    {
        BaseTest::SetUp();
        getApp()->getProject()->reset(false, true);

        _node = createNode(QString::fromUtf8(PLUGINID_NATRON_ROTO));
        ASSERT_NE(_node, nullptr);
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
        _shapes.clear();
        _context.reset();
        _node.reset();
        getApp()->getProject()->reset(false, true);
        BaseTest::TearDown();
    }

    NodePtr _node;
    RotoContextPtr _context;
    double _time = 0.;
    std::vector<BezierPtr> _shapes;
};

TEST_F(RotoContextSettingsLockTest, SettingsReadAndWriteWhileAnotherThreadHoldsTheContextMutex)
{
    _context->setAutoKeyingEnabled(true);
    _context->setFeatherLinkEnabled(false);
    _context->setRippleEditEnabled(false);
    _context->setRippleEditMode(eRippleEditModeAll);
    _context->setRippleEditRange(1., 100.);

    bool autoKeying = false;
    bool featherLink = true;
    bool rippleEdit = true;
    RippleEditModeEnum mode = eRippleEditModeRange;
    RippleEditKeys keys;
    RippleEditKeys keysAfterEdit;
    bool held = false;
    {
        ContextMutexHolder holder(_context);
        autoKeying = _context->isAutoKeyingEnabled();
        featherLink = _context->isFeatherLinkEnabled();
        rippleEdit = _context->isRippleEditEnabled();
        mode = _context->getRippleEditMode();
        keys = _context->getRippleEditKeys();

        _context->setAutoKeyingEnabled(false);
        _context->setFeatherLinkEnabled(true);
        _context->setRippleEditEnabled(true);
        _context->setRippleEditMode(eRippleEditModeRange);
        _context->setRippleEditRange(5., 25.);
        keysAfterEdit = _context->getRippleEditKeys();
        held = holder.heldUntilReleased();
    }

    EXPECT_TRUE(held);
    EXPECT_TRUE(autoKeying);
    EXPECT_FALSE(featherLink);
    EXPECT_FALSE(rippleEdit);
    EXPECT_EQ(eRippleEditModeAll, mode);
    EXPECT_FALSE(keys.enabled);
    EXPECT_EQ(eRippleEditModeAll, keys.mode);
    EXPECT_EQ(1., keys.rangeFirst);
    EXPECT_EQ(100., keys.rangeLast);

    EXPECT_FALSE(_context->isAutoKeyingEnabled());
    EXPECT_TRUE(_context->isFeatherLinkEnabled());
    EXPECT_TRUE(keysAfterEdit.enabled);
    EXPECT_EQ(eRippleEditModeRange, keysAfterEdit.mode);
    EXPECT_EQ(5., keysAfterEdit.rangeFirst);
    EXPECT_EQ(25., keysAfterEdit.rangeLast);
}

TEST_F(RotoContextSettingsLockTest, MaskRegionOfDefinitionWhileAnotherThreadHoldsTheContextMutex)
{
    RectD expected;
    _context->getMaskRegionOfDefinition(_time, ViewIdx(0), &expected);
    ASSERT_FALSE(expected.isNull());

    RectD rod;
    bool held = false;
    {
        ContextMutexHolder holder(_context);
        // The render threads' path: off the main thread, as RotoPaint and OFX clips call it.
        std::thread render([this, &rod]() {
            _context->getMaskRegionOfDefinition(_time, ViewIdx(0), &rod);
        });
        render.join();
        held = holder.heldUntilReleased();
    }

    EXPECT_TRUE(held);
    EXPECT_TRUE(sameRect(expected, rod));
}

TEST_F(RotoContextSettingsLockTest, MaskRegionOfDefinitionCoversShapesInDeactivatedLayers)
{
    RectD all;
    _context->getMaskRegionOfDefinition(_time, ViewIdx(0), &all);

    RotoLayerPtr layer = _context->addLayer();
    ASSERT_NE(layer, nullptr);
    BezierPtr far = _context->makeSquare(1000., 1000., 40., _time);
    ASSERT_NE(far, nullptr);
    if (far->getParentLayer() != layer) {
        far->getParentLayer()->removeItem(far);
        layer->insertItem(far, 0);
    }
    ASSERT_EQ(layer, far->getParentLayer());
    layer->setGloballyActivated(false, false);
    ASSERT_TRUE(far->isActivated(_time));

    RectD withFar;
    _context->getMaskRegionOfDefinition(_time, ViewIdx(0), &withFar);
    EXPECT_GE(withFar.x2, 1000.);
    EXPECT_LE(withFar.x1, all.x1);
}
