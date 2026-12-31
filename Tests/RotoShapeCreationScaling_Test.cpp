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

#include <chrono>
#include <cstdio>
#include <iostream>
#include <list>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include <QString>

#include "BaseTest.h"

#include "Engine/AppInstance.h"
#include "Engine/Bezier.h"
#include "Engine/Node.h"
#include "Engine/Project.h"
#include "Engine/RotoContext.h"
#include "Engine/RotoItem.h"
#include "Engine/RotoStrokeItem.h"
#include "Engine/RotoWorkCounters.h"

NATRON_NAMESPACE_USING

namespace {

struct Snapshot {
    unsigned long long values[RotoWorkCounters::eCounterCount];
    std::chrono::steady_clock::time_point when;

    static Snapshot take()
    {
        Snapshot s;
        for (int i = 0; i < RotoWorkCounters::eCounterCount; ++i) {
            s.values[i] = RotoWorkCounters::get((RotoWorkCounters::CounterEnum)i);
        }
        s.when = std::chrono::steady_clock::now();

        return s;
    }
};

const char*
counterLabel(int counter)
{
    switch (counter) {
    case RotoWorkCounters::eCounterTreeRefreshes:
        return "treeRefresh";
    case RotoWorkCounters::eCounterNodesConnectionRefreshes:
        return "connRefresh";
    case RotoWorkCounters::eCounterLayerItemListCopies:
        return "listCopies";
    case RotoWorkCounters::eCounterLayerItemsCopied:
        return "itemsCopied";
    case RotoWorkCounters::eCounterPreviousItemLookups:
        return "prevLookups";
    case RotoWorkCounters::eCounterItemByNameCalls:
        return "byNameCalls";
    case RotoWorkCounters::eCounterItemByNameCompared:
        return "byNameCmp";
    case RotoWorkCounters::eCounterProxyKnobStateRefreshes:
        return "proxyRefresh";
    case RotoWorkCounters::eCounterTransformKnobTieRefreshes:
        return "tieRefresh";
    default:
        return "?";
    }
}

} // namespace

// Prints, per block of shapes, the counters' growth and the wall time. Nothing is bounded yet.
class RotoShapeCreationScalingTest
    : public BaseTest {
protected:
    static constexpr int kShapes = 200;
    static constexpr int kBlock = 20;

    void SetUp() OVERRIDE
    {
        BaseTest::SetUp();
        getApp()->getProject()->reset(false, true);

        _node = createNode(QString::fromUtf8(PLUGINID_NATRON_ROTO));
        ASSERT_NE(_node, nullptr);
        _context = _node->getRotoContext();
        ASSERT_NE(_context, nullptr);
        _time = _context->getTimelineCurrentTime();
    }

    void TearDown() OVERRIDE
    {
        _shapes.clear();
        _items.clear();
        _context.reset();
        _node.reset();
        getApp()->getProject()->reset(false, true);
        BaseTest::TearDown();
    }

    void printHeader(const char* title) const
    {
        std::printf("RotoShapeCreationScaling %s\n  %6s %9s", title, "shapes", "ms");
        for (int i = 0; i < RotoWorkCounters::eCounterCount; ++i) {
            std::printf(" %12s", counterLabel(i));
        }
        std::printf("\n");
    }

    void printRow(int shapes, const Snapshot& before, const Snapshot& after) const
    {
        const double ms = std::chrono::duration<double, std::milli>(after.when - before.when).count();
        std::printf("  %6d %9.2f", shapes, ms);
        for (int i = 0; i < RotoWorkCounters::eCounterCount; ++i) {
            std::printf(" %12llu", after.values[i] - before.values[i]);
        }
        std::printf("\n");
        std::fflush(stdout);
    }

    BezierPtr addSquare(int index)
    {
        const double x = 5. + 40. * (index % 25);
        const double y = 995. - 40. * (index / 25);

        return _context->makeSquare(x, y, 30., _time);
    }

    // Adds count Beziers, one row per block of kBlock.
    bool addShapes(int count)
    {
        Snapshot before = Snapshot::take();
        for (int i = 0; i < count; ++i) {
            BezierPtr shape = addSquare((int)_shapes.size());
            if (!shape) {
                return false;
            }
            _shapes.push_back(shape);
            _items.push_back(shape);
            if (_shapes.size() % kBlock == 0) {
                const Snapshot after = Snapshot::take();
                printRow((int)_shapes.size(), before, after);
                before = Snapshot::take();
            }
        }

        return true;
    }

    NodePtr _node;
    RotoContextPtr _context;
    std::vector<BezierPtr> _shapes;
    std::list<RotoItemPtr> _items;
    double _time = 0.;
};

TEST_F(RotoShapeCreationScalingTest, CreateIsLinear)
{
    printHeader("CreateIsLinear (counter growth per block of inserts)");
    ASSERT_TRUE(addShapes(kShapes));
    EXPECT_EQ((std::size_t)kShapes, _shapes.size());
}

TEST_F(RotoShapeCreationScalingTest, SelectAllIsLinear)
{
    ASSERT_TRUE(addShapes(kShapes));
    _context->clearSelection(RotoItem::eSelectionReasonOther);

    printHeader("SelectAllIsLinear (select all of N shapes)");
    for (int n = kBlock; n <= kShapes; n += kBlock) {
        std::list<RotoItemPtr> subset;
        std::list<RotoItemPtr>::const_iterator it = _items.begin();
        for (int i = 0; i < n; ++i, ++it) {
            subset.push_back(*it);
        }
        const Snapshot before = Snapshot::take();
        _context->select(subset, RotoItem::eSelectionReasonSettingsPanel);
        const Snapshot after = Snapshot::take();
        printRow(n, before, after);
        _context->clearSelection(RotoItem::eSelectionReasonOther);
    }
}

TEST_F(RotoShapeCreationScalingTest, DeleteIsLinear)
{
    ASSERT_TRUE(addShapes(kShapes));
    _context->clearSelection(RotoItem::eSelectionReasonOther);

    // The remove-items command removes one item at a time, as below.
    printHeader("DeleteIsLinear (delete the first N/4 shapes, one removeItem each)");
    const int toDelete = kShapes / 4;
    Snapshot before = Snapshot::take();
    for (int i = 0; i < toDelete; ++i) {
        _context->removeItem(_shapes[i], RotoItem::eSelectionReasonSettingsPanel);
        if ((i + 1) % 10 == 0) {
            const Snapshot after = Snapshot::take();
            printRow(i + 1, before, after);
            before = Snapshot::take();
        }
    }
}

TEST_F(RotoShapeCreationScalingTest, MixedBezierAndStroke)
{
    printHeader("MixedBezierAndStroke (a stroke after every Bezier)");
    const int pairs = 40;
    Snapshot before = Snapshot::take();
    for (int i = 0; i < pairs; ++i) {
        BezierPtr shape = addSquare(i);
        ASSERT_NE(shape, nullptr);
        RotoStrokeItemPtr stroke = _context->makeStroke(eRotoStrokeTypeSolid, "stroke", false);
        ASSERT_NE(stroke, nullptr);
        _shapes.push_back(shape);
        _items.push_back(shape);
        _items.push_back(stroke);
        if ((i + 1) % 10 == 0) {
            const Snapshot after = Snapshot::take();
            printRow(2 * (i + 1), before, after);
            before = Snapshot::take();
        }
    }
}
