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
#include <sstream>
#include <string>
#include <thread>
#include <vector>

#include <gtest/gtest.h>

#include "KnobExpressionTestHelpers.h"

#include "Engine/AppManager.h"

NATRON_NAMESPACE_USING
NATRON_PYTHON_NAMESPACE_USING

using namespace KnobExpressionTestHelpers;

namespace {

double
readAtView(const KnobDoubleBasePtr& knob,
           double time,
           int view)
{
    return knob->getValueAtTime(time, 0, ViewSpec(view), false);
}

struct ExpressionCounters {
    U64 evaluations;
    U64 droppedByGeneration;
    U64 droppedByBindings;
    U64 clears;

    ExpressionCounters()
        : evaluations(KnobHelper::getExpressionEvaluationCount())
        , droppedByGeneration(KnobHelper::getExpressionResultStoresDroppedByGeneration())
        , droppedByBindings(KnobHelper::getExpressionResultStoresDroppedByBindings())
        , clears(KnobHelper::getExpressionResultClears())
    {
    }

    std::string deltaSince(const ExpressionCounters& before) const
    {
        std::ostringstream ss;
        ss << "evaluations +" << (evaluations - before.evaluations)
           << ", stores dropped by generation +" << (droppedByGeneration - before.droppedByGeneration)
           << ", stores dropped by bindings +" << (droppedByBindings - before.droppedByBindings)
           << ", clears +" << (clears - before.clears);

        return ss.str();
    }
};

} // namespace

class KnobExpressionCacheTest
    : public KnobExpressionTestBase {
protected:
    // A Grade whose offset is the knob under test and whose mix it may read.
    void makeHolder(double mixValue)
    {
        holder = createNamedNode(getApp(), kGradePluginID, "Holder");
        ASSERT_TRUE(holder != nullptr);
        offset = doubleKnob(holder, "offset");
        mix = doubleKnob(holder, "mix");
        ASSERT_TRUE(offset != nullptr);
        ASSERT_TRUE(mix != nullptr);
        mix->setValue(mixValue, ViewSpec::all(), 0);
    }

    bool classify(const std::string& expression)
    {
        offset->setExpression(0, expression, false, false);

        return offset->isExpressionTimeIndependent(0);
    }

    NodePtr holder;
    KnobDoubleBasePtr offset;
    KnobDoubleBasePtr mix;
};

// Each view keeps its own result, and a clear drops those of every view.
TEST_F(KnobExpressionCacheTest, ResultsAreKeptPerView)
{
    getApp()->getProject()->createProjectViews(std::vector<std::string>(1, "Right"));
    ASSERT_EQ(2, getApp()->getProject()->getProjectViewsCount());
    makeHolder(0.5);
    ASSERT_NO_THROW(offset->setExpression(0, "view * 10 + 1", false, true));
    // Setting the expression may have evaluated it already.
    static_cast<KnobI*>(offset.get())->clearExpressionsResults(0);

    ExpressionCounters before;
    EXPECT_DOUBLE_EQ(1., readAtView(offset, 3., 0));
    EXPECT_DOUBLE_EQ(11., readAtView(offset, 3., 1));
    {
        const ExpressionCounters now;
        EXPECT_EQ(2u, now.evaluations - before.evaluations) << now.deltaSince(before);
    }

    before = ExpressionCounters();
    EXPECT_DOUBLE_EQ(1., readAtView(offset, 3., 0));
    EXPECT_DOUBLE_EQ(11., readAtView(offset, 3., 1));
    {
        const ExpressionCounters now;
        EXPECT_EQ(0u, now.evaluations - before.evaluations) << now.deltaSince(before);
    }

    static_cast<KnobI*>(offset.get())->clearExpressionsResults(0);
    before = ExpressionCounters();
    EXPECT_DOUBLE_EQ(11., readAtView(offset, 3., 1));
    EXPECT_DOUBLE_EQ(1., readAtView(offset, 3., 0));
    {
        const ExpressionCounters now;
        EXPECT_EQ(2u, now.evaluations - before.evaluations) << now.deltaSince(before);
    }
}

TEST_F(KnobExpressionCacheTest, ClassifiesTimeIndependence)
{
    makeHolder(0.25);

    EXPECT_TRUE(classify("2*3"));
    EXPECT_TRUE(classify("thisNode.mix.get()*2"));
    EXPECT_TRUE(classify("-thisNode.mix.getValue(0) * 1e-3 + 2 * 3"));
    NodePtr other = createNamedNode(getApp(), kGradePluginID, "Other");
    ASSERT_TRUE(other != nullptr);
    EXPECT_TRUE(classify("Other.mix.get() if thisNode.mix.get() > 0 else 1"));

    EXPECT_FALSE(classify("frame*2"));
    EXPECT_FALSE(classify("time*2"));
    EXPECT_FALSE(classify("random()"));
    EXPECT_FALSE(classify("min(1, 2)"));
    EXPECT_FALSE(classify("sqrt(4.)"));
    EXPECT_FALSE(classify("view + 1"));
    EXPECT_FALSE(classify("thisNode.mix.getValueAtTime(1)"));
    EXPECT_FALSE(classify("int(thisNode.metadata('exr/tag', 1) or 0)"));
    EXPECT_FALSE(classify("(1).__class__.__name__ == 'int'"));
    EXPECT_FALSE(classify("1..__class__ is float"));

    offset->setExpression(0, "ret = 2 * thisNode.mix.get()", true, false);
    EXPECT_TRUE(offset->isExpressionTimeIndependent(0));
    offset->setExpression(0, "a = 2\nret = a * 3", true, false);
    EXPECT_FALSE(offset->isExpressionTimeIndependent(0));

    // A knob read becoming animated makes the expression dependent, through the listener refresh.
    EXPECT_TRUE(classify("thisNode.mix.get()"));
    mix->setValueAtTime(1., 0.25, ViewSpec::all(), 0);
    mix->setValueAtTime(10., 0.75, ViewSpec::all(), 0);
    EXPECT_FALSE(offset->isExpressionTimeIndependent(0));
    EXPECT_DOUBLE_EQ(0.25, readAt(offset, 1.));
    EXPECT_DOUBLE_EQ(0.75, readAt(offset, 10.));

    offset->clearExpression(0, true);
    EXPECT_FALSE(offset->isExpressionTimeIndependent(0));
}

// A call of a bare name resolves from __main__ on every read, so rebinding it changes the value
// at times the cache would otherwise answer for.
TEST_F(KnobExpressionCacheTest, GlobalFunctionCallIsTimeDependent)
{
    makeHolder(0.25);
    run("def expressionCacheTestFn(x):\n    return 3.\n");
    ASSERT_NO_THROW(offset->setExpression(0, "expressionCacheTestFn(1)", false, true));
    EXPECT_FALSE(offset->isExpressionTimeIndependent(0));
    EXPECT_DOUBLE_EQ(3., readAt(offset, 1.));

    run("expressionCacheTestFn = lambda x: 7.");
    EXPECT_DOUBLE_EQ(7., readAt(offset, 2.));
}

// A clone evaluates under its own holder: the source's kept result, which names its own node's
// knobs, never answers for it.
TEST_F(KnobExpressionCacheTest, CloneDoesNotCopyKeptResults)
{
    makeHolder(0.25);
    NodePtr other = createNamedNode(getApp(), kGradePluginID, "Destination");
    ASSERT_TRUE(other != nullptr);
    KnobDoubleBasePtr otherOffset = doubleKnob(other, "offset");
    KnobDoubleBasePtr otherMix = doubleKnob(other, "mix");
    ASSERT_TRUE(otherOffset != nullptr);
    ASSERT_TRUE(otherMix != nullptr);
    otherMix->setValue(0.75, ViewSpec::all(), 0);

    ASSERT_NO_THROW(offset->setExpression(0, "thisNode.mix.get() * 2", false, true));
    ASSERT_TRUE(offset->isExpressionTimeIndependent(0));
    EXPECT_DOUBLE_EQ(0.5, readAt(offset, 1.));

    otherOffset->clone(static_cast<KnobI*>(offset.get()));
    EXPECT_DOUBLE_EQ(1.5, readAt(otherOffset, 1.));
    EXPECT_DOUBLE_EQ(1.5, readAt(otherOffset, 9.));
    EXPECT_DOUBLE_EQ(0.5, readAt(offset, 9.));
}

// A knob read that already reads something else, here an expression of its own, is not static.
TEST_F(KnobExpressionCacheTest, KnobReadWithAnExpressionIsDependent)
{
    makeHolder(0.25);
    ASSERT_NO_THROW(mix->setExpression(0, "frame * 0.01", false, true));
    EXPECT_FALSE(classify("thisNode.mix.get() * 2"));
    EXPECT_DOUBLE_EQ(0.02, readAt(offset, 1.));
    EXPECT_DOUBLE_EQ(0.2, readAt(offset, 10.));
}

// A time-independent expression is evaluated once per view for every frame, and again once a
// knob it reads changes.
TEST_F(KnobExpressionCacheTest, TimeIndependentExpressionEvaluatesOnce)
{
    getApp()->getProject()->createProjectViews(std::vector<std::string>(1, "Right"));
    ASSERT_EQ(2, getApp()->getProject()->getProjectViewsCount());
    makeHolder(0.25);
    ASSERT_NO_THROW(offset->setExpression(0, "thisNode.mix.get() * 2", false, true));
    ASSERT_TRUE(offset->isExpressionTimeIndependent(0));
    // Setting the expression may have evaluated it already.
    static_cast<KnobI*>(offset.get())->clearExpressionsResults(0);

    ExpressionCounters before;
    for (int frame = 1; frame <= 100; ++frame) {
        EXPECT_DOUBLE_EQ(0.5, readAtView(offset, frame, 0));
    }
    {
        const ExpressionCounters now;
        EXPECT_EQ(1u, now.evaluations - before.evaluations) << now.deltaSince(before);
    }

    before = ExpressionCounters();
    for (int frame = 1; frame <= 100; ++frame) {
        EXPECT_DOUBLE_EQ(0.5, readAtView(offset, frame + 0.5, 1));
    }
    {
        const ExpressionCounters now;
        EXPECT_EQ(1u, now.evaluations - before.evaluations) << now.deltaSince(before);
    }

    // The value read after the edit is the new one, so the kept result was dropped.
    mix->setValue(0.75, ViewSpec::all(), 0);
    EXPECT_DOUBLE_EQ(1.5, readAtView(offset, 42., 0));
    // The edit's own work, such as the refresh of the knob's listeners, may have evaluated the
    // expression already: the next read is counted from a clear.
    static_cast<KnobI*>(offset.get())->clearExpressionsResults(0);
    before = ExpressionCounters();
    EXPECT_DOUBLE_EQ(1.5, readAtView(offset, 43., 0));
    {
        const ExpressionCounters now;
        EXPECT_EQ(1u, now.evaluations - before.evaluations) << now.deltaSince(before);
    }
    before = ExpressionCounters();
    for (int frame = 1; frame <= 100; ++frame) {
        EXPECT_DOUBLE_EQ(1.5, readAtView(offset, frame, 0));
    }
    {
        const ExpressionCounters now;
        EXPECT_EQ(0u, now.evaluations - before.evaluations) << now.deltaSince(before);
    }

    // Once the knob read is animated each frame has its own result. The mix is capped at 1, and
    // 1.5 is what the kept result of the static value would answer.
    mix->setValueAtTime(1., 0.25, ViewSpec::all(), 0);
    mix->setValueAtTime(11., 0.5, ViewSpec::all(), 0);
    EXPECT_DOUBLE_EQ(0.5, readAtView(offset, 1., 0));
    EXPECT_DOUBLE_EQ(1., readAtView(offset, 11., 0));
    EXPECT_DOUBLE_EQ(0.75, readAtView(offset, 6., 0));
}

// A kept result never answers for another expression, whether it was kept for a time or for all.
TEST_F(KnobExpressionCacheTest, ReplacingAnExpressionDropsItsResults)
{
    makeHolder(0.25);
    ASSERT_NO_THROW(offset->setExpression(0, "2*3", false, true));
    ASSERT_TRUE(offset->isExpressionTimeIndependent(0));
    EXPECT_DOUBLE_EQ(6., readAt(offset, 5.));
    ASSERT_NO_THROW(offset->setExpression(0, "2*4", false, true));
    EXPECT_DOUBLE_EQ(8., readAt(offset, 5.));
    EXPECT_DOUBLE_EQ(8., readAt(offset, 6.));

    ASSERT_NO_THROW(offset->setExpression(0, "frame*2", false, true));
    ASSERT_FALSE(offset->isExpressionTimeIndependent(0));
    EXPECT_DOUBLE_EQ(10., readAt(offset, 5.));
    ASSERT_NO_THROW(offset->setExpression(0, "frame*3", false, true));
    EXPECT_DOUBLE_EQ(15., readAt(offset, 5.));

    // A time-dependent result kept for a time does not answer once the new expression is static.
    ASSERT_NO_THROW(offset->setExpression(0, "2*3", false, true));
    EXPECT_DOUBLE_EQ(6., readAt(offset, 5.));
}

// A knob read that stops being animated makes the expression time-independent again.
TEST_F(KnobExpressionCacheTest, RemovingAnimationRestoresTimeIndependence)
{
    makeHolder(0.25);
    ASSERT_NO_THROW(offset->setExpression(0, "thisNode.mix.get() * 2", false, true));
    ASSERT_TRUE(offset->isExpressionTimeIndependent(0));
    mix->setValueAtTime(1., 0.25, ViewSpec::all(), 0);
    mix->setValueAtTime(11., 0.5, ViewSpec::all(), 0);
    EXPECT_FALSE(offset->isExpressionTimeIndependent(0));
    EXPECT_DOUBLE_EQ(0.5, readAt(offset, 1.));

    mix->removeAnimation(ViewSpec::all(), 0);
    mix->setValue(0.4, ViewSpec::all(), 0);
    EXPECT_TRUE(offset->isExpressionTimeIndependent(0));
    static_cast<KnobI*>(offset.get())->clearExpressionsResults(0);

    const ExpressionCounters before;
    for (int frame = 1; frame <= 50; ++frame) {
        EXPECT_DOUBLE_EQ(0.8, readAt(offset, frame));
    }
    const ExpressionCounters now;
    EXPECT_EQ(1u, now.evaluations - before.evaluations) << now.deltaSince(before);
}

// Reads of a kept result from many threads are all served by the one evaluation.
TEST_F(KnobExpressionCacheTest, ConcurrentReadsAreServedFromTheCache)
{
    makeHolder(0.25);
    ASSERT_NO_THROW(offset->setExpression(0, "thisNode.mix.get() * 2", false, true));
    ASSERT_TRUE(offset->isExpressionTimeIndependent(0));
    static_cast<KnobI*>(offset.get())->clearExpressionsResults(0);
    ASSERT_DOUBLE_EQ(0.5, readAtView(offset, 1., 0));

    const int kReaders = 8;
    const int kReads = 100000;
    std::atomic<int> wrong { 0 };
    const KnobDoubleBasePtr knob = offset;
    const ExpressionCounters before;
    {
        PythonUnlockedWhileWaiting unlocked;
        std::vector<std::thread> readers;
        for (int t = 0; t < kReaders; ++t) {
            readers.emplace_back([&, t]() {
                for (int i = 0; i < kReads; ++i) {
                    if (readAtView(knob, (double)((i + t) % 100), 0) != 0.5) {
                        ++wrong;
                    }
                }
            });
        }
        for (std::thread& reader : readers) {
            reader.join();
        }
    }
    const ExpressionCounters now;
    EXPECT_EQ(0, wrong.load());
    EXPECT_EQ(0u, now.evaluations - before.evaluations) << now.deltaSince(before);
}

// Reads of a kept result from many threads all see it while another thread clears and fills it.
TEST_F(KnobExpressionCacheTest, ConcurrentReadsWithAClearer)
{
    makeHolder(0.25);
    ASSERT_NO_THROW(offset->setExpression(0, "thisNode.mix.get() * 2", false, true));
    ASSERT_TRUE(offset->isExpressionTimeIndependent(0));
    ASSERT_DOUBLE_EQ(0.5, readAtView(offset, 1., 0));

    const int kReaders = 8;
    const int kReads = 100000;
    const ExpressionCounters before;
    std::atomic<int> wrong { 0 };
    std::atomic<int> readersLeft { kReaders };
    std::atomic<int> clears { 0 };
    const KnobDoubleBasePtr knob = offset;
    {
        // A reader missing a result evaluates the expression, which takes the Python lock.
        PythonUnlockedWhileWaiting unlocked;
        std::vector<std::thread> readers;
        for (int t = 0; t < kReaders; ++t) {
            readers.emplace_back([&, t]() {
                for (int i = 0; i < kReads; ++i) {
                    if (readAtView(knob, (double)((i + t) % 100), 0) != 0.5) {
                        ++wrong;
                    }
                }
                --readersLeft;
            });
        }
        std::thread clearer([&]() {
            while (readersLeft.load() > 0) {
                static_cast<KnobI*>(knob.get())->clearExpressionsResults(0);
                ++clears;
                if (readAtView(knob, 1., 0) != 0.5) {
                    ++wrong;
                }
                std::this_thread::sleep_for(std::chrono::microseconds(100));
            }
        });
        for (std::thread& reader : readers) {
            reader.join();
        }
        clearer.join();
    }
    const ExpressionCounters now;
    EXPECT_EQ(0, wrong.load());
    EXPECT_GT(clears.load(), 0);
    // Each clear lets every thread that misses before the next store evaluate once.
    EXPECT_LE(now.evaluations - before.evaluations, (U64)(clears.load() + 1) * (kReaders + 1)) << now.deltaSince(before);
}
