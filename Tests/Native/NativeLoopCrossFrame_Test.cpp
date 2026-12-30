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
#include <cmath>
#include <condition_variable>
#include <initializer_list>
#include <list>
#include <map>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include <gtest/gtest.h>

#include <QString>
#include <QtCore/QCoreApplication>
#include <QtCore/QFileInfo>
#include <QtCore/QTemporaryDir>
#include <QtCore/QThreadPool>

#include "BaseTest.h"
#include "ContextTestEffects.h"
#include "CountingTestEffect.h"
#include "NativeParity.h"
#include "RenderBothWays.h"

#include "Engine/AppInstance.h"
#include "Engine/EffectInstance.h"
#include "Engine/Format.h"
#include "Engine/Image.h"
#include "Engine/ImageLayerDesc.h"
#include "Engine/KnobFile.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Color/Grade.h"
#include "Engine/Nodes/Filter/Blur.h"
#include "Engine/Nodes/Generator/Constant.h"
#include "Engine/Nodes/Image/ExtentKnobs.h"
#include "Engine/Nodes/Image/Resampler.h"
#include "Engine/Nodes/Loop/LoopBegin.h"
#include "Engine/Nodes/Loop/LoopEnd.h"
#include "Engine/Nodes/Loop/LoopFrameBake.h"
#include "Engine/Nodes/Loop/LoopFrameCache.h"
#include "Engine/Nodes/Merge/Merge.h"
#include "Engine/Nodes/Transform/Crop.h"
#include "Engine/Nodes/Transform/Transform.h"
#include "Engine/Project.h"
#include "Engine/RectI.h"
#include "Engine/RenderScheduler.h"
#include "Engine/ViewIdx.h"

NATRON_NAMESPACE_USING

namespace {

enum RenderPull { eRenderPullDirect,
                  eRenderPullScheduled };

const int kDotSize = 4;

// node's RGBA over roi at time, rendered the way mode renders a frame.
bool
renderAt(const NodePtr& node,
         double time,
         const RectI& roi,
         RenderPull mode,
         bool byPassCache,
         RenderedPlane* plane)
{
    std::vector<RenderedPlane> planes;
    std::string error;

    if (!(mode == eRenderPullScheduled
              ? renderNodePlanesScheduled(node, time, ViewIdx(0), 0, roi, byPassCache, &planes, &error)
              : renderNodePlanesDirect(node, time, ViewIdx(0), 0, roi, std::list<ImageLayerDesc>(1, ImageLayerDesc::getRGBAComponents()), &planes, &error, byPassCache))) {
        ADD_FAILURE() << error;

        return false;
    }
    for (const RenderedPlane& candidate : planes) {
        if (candidate.layer == ImageLayerDesc::getRGBAComponents()) {
            *plane = candidate;

            return true;
        }
    }
    ADD_FAILURE() << "no RGBA plane was rendered";

    return false;
}

// The red value of pixel x,y of plane, -1 outside it.
float
redAt(const RenderedPlane& plane,
      int x,
      int y)
{
    if ((x < plane.window.x1) || (x >= plane.window.x2) || (y < plane.window.y1) || (y >= plane.window.y2)) {
        ADD_FAILURE() << "pixel " << x << "," << y << " is outside the rendered window";

        return -1.f;
    }
    const std::size_t nComps = plane.channels.empty() ? 1 : plane.channels.size();
    const std::size_t index = ((std::size_t)(y - plane.window.y1) * (std::size_t)plane.window.width() + (std::size_t)(x - plane.window.x1)) * nComps;

    return (index < plane.pixels.size()) ? plane.pixels[index] : -1.f;
}

void
expectSamePixels(const RenderedPlane& expected,
                 const RenderedPlane& actual,
                 float tolerance,
                 const std::string& what)
{
    ASSERT_EQ(expected.window, actual.window) << what;
    ASSERT_EQ(expected.channels, actual.channels) << what;
    ASSERT_EQ(expected.pixels.size(), actual.pixels.size()) << what;
    for (std::size_t i = 0; i < expected.pixels.size(); ++i) {
        const bool same = (tolerance == 0.f) ? (expected.pixels[i] == actual.pixels[i]) : (std::fabs(expected.pixels[i] - actual.pixels[i]) <= tolerance);
        if (!same) {
            ADD_FAILURE() << what << ": value " << i << ": " << expected.pixels[i] << " != " << actual.pixels[i];

            return;
        }
    }
}

class ThreadCountGuard {
public:
    explicit ThreadCountGuard(int count)
        : _saved(QThreadPool::globalInstance()->maxThreadCount())
    {
        QThreadPool::globalInstance()->setMaxThreadCount(count);
    }

    ~ThreadCountGuard()
    {
        QThreadPool::globalInstance()->setMaxThreadCount(_saved);
    }

    ThreadCountGuard(const ThreadCountGuard&) = delete;
    ThreadCountGuard& operator=(const ThreadCountGuard&) = delete;

private:
    int _saved;
};
} // namespace

class NativeLoopCrossFrameTest
    : public BaseTest {
protected:
    virtual void SetUp() OVERRIDE
    {
        BaseTest::SetUp();
        getApp()->getProject()->reset(false, true);
    }

    virtual void TearDown() OVERRIDE
    {
        getApp()->getProject()->reset(false, true);
        BaseTest::TearDown();
    }

    NodePtr createConstant(double value)
    {
        NodePtr node = createNode(QString::fromUtf8(PLUGINID_NATRON_CONSTANT));

        EXPECT_TRUE(node && setKnobValues(node, kConstantParamColor, { value }));

        return node;
    }

    // A kDotSize square of value, its bottom-left corner at x(frame), y.
    NodePtr createDot(const NodePtr& constant,
                      double y,
                      const std::map<int, double>& xAtFrame)
    {
        NodePtr crop = createNode(QString::fromUtf8(PLUGINID_NATRON_CROP), PLUGIN_MAJOR_NATRON_CROP);

        EXPECT_TRUE(bool(crop));
        if (!crop) {
            return NodePtr();
        }
        EXPECT_TRUE(crop->connectInput(constant, 0));
        EXPECT_TRUE(setKnobValues(crop, kNativeGeneratorParamSize, { (double)kDotSize, (double)kDotSize }));
        EXPECT_TRUE(setKnobValues(crop, kCropParamSoftness, { 0. }));
        EXPECT_TRUE(setKnobValues(crop, kNativeGeneratorParamBottomLeft, { xAtFrame.empty() ? 0. : xAtFrame.begin()->second, y }));
        if (xAtFrame.size() > 1) {
            KnobDoublePtr bottomLeft = std::dynamic_pointer_cast<KnobDouble>(crop->getKnobByName(kNativeGeneratorParamBottomLeft));
            EXPECT_TRUE(bool(bottomLeft));
            if (bottomLeft) {
                for (std::map<int, double>::const_iterator it = xAtFrame.begin(); it != xAtFrame.end(); ++it) {
                    bottomLeft->setValueAtTime((double)it->first, it->second, ViewSpec::all(), 0);
                    bottomLeft->setValueAtTime((double)it->first, y, ViewSpec::all(), 1);
                }
            }
        }

        return crop;
    }

    NodePtr createLoopBegin(const NodePtr& input)
    {
        NodePtr node = createNode(QString::fromUtf8(PLUGINID_NATRON_LOOPBEGIN));

        EXPECT_TRUE(node && node->connectInput(input, 0));

        return node;
    }

    // A LoopEnd named name in mode over count iterations, Cross Frame from startFrame when crossFrame.
    NodePtr createLoopEnd(const std::string& name,
                          const std::string& mode,
                          int count,
                          bool crossFrame,
                          int startFrame,
                          const NodePtr& tail)
    {
        NodePtr node = createNode(QString::fromUtf8(PLUGINID_NATRON_LOOPEND));

        EXPECT_TRUE(bool(node));
        if (!node) {
            return NodePtr();
        }
        KnobStringPtr nameKnob = std::dynamic_pointer_cast<KnobString>(node->getKnobByName(kLoopEndParamName));
        EXPECT_TRUE(bool(nameKnob));
        if (nameKnob) {
            nameKnob->setValue(name);
        }
        EXPECT_TRUE(setKnobValues(node, kLoopEndParamIterations, { (double)count }));
        EXPECT_TRUE(setKnobValue(node, kLoopEndParamMode, mode));
        if (mode == kLoopEndParamModeAccumulate) {
            EXPECT_TRUE(setKnobValue(node, kLoopEndParamOperation, std::string(kLoopEndParamOperationSum)));
        }
        EXPECT_TRUE(setKnobValues(node, kLoopEndParamCrossFrame, { crossFrame ? 1. : 0. }));
        EXPECT_TRUE(setKnobValues(node, kLoopEndParamStartFrame, { (double)startFrame }));
        EXPECT_TRUE(node->connectInput(tail, 0));

        return node;
    }

    static LoopFrameCache* frameCacheOf(const NodePtr& end)
    {
        std::shared_ptr<LoopEnd> effect = end ? std::dynamic_pointer_cast<LoopEnd>(end->getEffectInstance()) : std::shared_ptr<LoopEnd>();

        return effect ? effect->crossFrameCache() : 0;
    }

    static std::shared_ptr<LoopEnd> loopEndOf(const NodePtr& end)
    {
        return end ? std::dynamic_pointer_cast<LoopEnd>(end->getEffectInstance()) : std::shared_ptr<LoopEnd>();
    }

    static bool setCacheFile(const NodePtr& end,
                             const QString& pattern)
    {
        KnobOutputFilePtr cacheFile = end ? std::dynamic_pointer_cast<KnobOutputFile>(end->getKnobByName(kLoopEndParamCacheFile)) : KnobOutputFilePtr();

        if (!cacheFile) {
            return false;
        }
        cacheFile->setValue(pattern.toStdString());

        return true;
    }

    // The red value of the baked image at x,y. A baked file stores the frame's region of
    // definition, unclipped, and the format is its display window: a pixel inside the display
    // window but outside the stored data window is black (0) by design. A pixel outside both is
    // a test error, as is a pixel outside the data window when no display window is given.
    static float bakedRedAt(const ImagePtr& image,
                            int x,
                            int y,
                            const RectI* displayWindow = 0)
    {
        if (image && !image->getBounds().contains(x, y) && displayWindow && displayWindow->contains(x, y)) {
            return 0.f;
        }
        if (!image || !image->getBounds().contains(x, y)) {
            ADD_FAILURE() << "pixel " << x << "," << y << " is outside the baked frame";

            return -1.f;
        }
        Image::ReadAccess access = image->getReadRights();
        const float* pixel = (const float*)access.pixelAt(x, y);

        return pixel ? pixel[0] : -1.f;
    }

    static void persistentMessageOf(const NodePtr& node,
                                    QString* message,
                                    int* type)
    {
        *type = 0;
        node->getPersistentMessage(message, type, false);
    }

    // A dot near the right edge of the format, pushed past it by frames 2 to 4 and brought back by
    // 5 to 7: a Feedback loop of one Transform, Cross Frame from frame 1.
    struct Drift {
        NodePtr end;
        int right = 0;
    };

    Drift createDrift()
    {
        Drift d;
        Format format;
        getApp()->getProject()->getProjectDefaultFormat(&format);
        d.right = format.x2;
        const double shift = 40.;

        NodePtr constant = createConstant(1.);
        NodePtr dot = createDot(constant, 10., std::map<int, double>({ { 1, (double)(d.right - 8) } }));
        NodePtr begin = createLoopBegin(dot);
        NodePtr transform = createNode(QString::fromUtf8(PLUGINID_NATRON_TRANSFORM), PLUGIN_MAJOR_NATRON_TRANSFORM);
        EXPECT_TRUE(constant && dot && begin && transform);
        if (!transform) {
            return d;
        }
        EXPECT_TRUE(setKnobValue(transform, kResamplerParamFilterType, std::string("impulse")));
        KnobDoublePtr translate = std::dynamic_pointer_cast<KnobDouble>(transform->getKnobByName(kTransformNodeParamTranslate));
        EXPECT_TRUE(bool(translate));
        if (!translate) {
            return d;
        }
        for (int frame = 1; frame <= 8; ++frame) {
            const double x = (frame == 1) || (frame == 8) ? 0. : ((frame <= 4) ? shift : -shift);
            translate->setValueAtTime((double)frame, x, ViewSpec::all(), 0);
            translate->setValueAtTime((double)frame, 0., ViewSpec::all(), 1);
        }
        EXPECT_TRUE(transform->connectInput(begin, 0));
        d.end = createLoopEnd("drift", kLoopEndParamModeFeedback, 1, true, 1, transform);

        return d;
    }

    // Each frame, the trail of the frame before at 0.9 under a dot 10 px further right.
    struct Trail {
        NodePtr constant, dot, begin, grade, merge, end;
    };

    Trail createTrail(int startFrame)
    {
        Trail t;
        std::map<int, double> xAtFrame;

        for (int frame = 0; frame <= 30; ++frame) {
            xAtFrame[frame] = 10. * frame;
        }
        t.constant = createConstant(1.);
        t.dot = createDot(t.constant, 10., xAtFrame);
        t.begin = createLoopBegin(t.dot);
        t.grade = createNode(QString::fromUtf8(PLUGINID_NATRON_GRADE), PLUGIN_MAJOR_NATRON_GRADE);
        t.merge = createNode(QString::fromUtf8(PLUGINID_NATRON_NATIVE_MERGE), PLUGIN_MAJOR_NATRON_NATIVE_MERGE);
        EXPECT_TRUE(t.constant && t.dot && t.begin && t.grade && t.merge);
        if (!t.grade || !t.merge) {
            return t;
        }
        EXPECT_TRUE(setKnobValues(t.grade, kGradeParamMultiply, { 0.9 }));
        EXPECT_TRUE(setKnobValue(t.merge, kNativeMergeParamOperation, std::string("max")));
        EXPECT_TRUE(t.grade->connectInput(t.begin, 0));
        EXPECT_TRUE(t.merge->connectInput(t.grade, 0));
        EXPECT_TRUE(t.merge->connectInput(t.dot, 1));
        t.end = createLoopEnd("trail", kLoopEndParamModeAccumulate, 1, true, startFrame, t.merge);

        return t;
    }

    // A dot moving 8 px a frame, x = 8 t, keyed every quarter frame so that each substep of a
    // 4-iteration loop lands on a key: whole pixels at every sample.
    NodePtr createQuarterKeyedDot(const NodePtr& constant,
                                  double y)
    {
        NodePtr dot = createDot(constant, y, std::map<int, double>({ { 0, 0. } }));
        KnobDoublePtr bottomLeft = dot ? std::dynamic_pointer_cast<KnobDouble>(dot->getKnobByName(kNativeGeneratorParamBottomLeft)) : KnobDoublePtr();

        EXPECT_TRUE(bool(bottomLeft));
        if (!bottomLeft) {
            return dot;
        }
        for (int quarter = 0; quarter <= 24; ++quarter) {
            const double time = quarter / 4.;
            bottomLeft->setValueAtTime(time, 8. * time, ViewSpec::all(), 0);
            bottomLeft->setValueAtTime(time, y, ViewSpec::all(), 1);
        }

        return dot;
    }

    // Feedback over four substeps a frame, Cross Frame from frame 1: each substep keeps the brighter
    // of what came before and the dot.
    struct Smear {
        NodePtr constant, dot, begin, merge, end;
    };

    Smear createSmear(const NodePtr& side = NodePtr())
    {
        Smear m;

        m.constant = createConstant(1.);
        m.dot = createQuarterKeyedDot(m.constant, 10.);
        m.begin = createLoopBegin(m.dot);
        m.merge = createNode(QString::fromUtf8(PLUGINID_NATRON_NATIVE_MERGE), PLUGIN_MAJOR_NATRON_NATIVE_MERGE);
        EXPECT_TRUE(m.constant && m.dot && m.begin && m.merge);
        if (!m.merge) {
            return m;
        }
        EXPECT_TRUE(setKnobValue(m.merge, kNativeMergeParamOperation, std::string("max")));
        EXPECT_TRUE(m.merge->connectInput(m.begin, 0));
        EXPECT_TRUE(m.merge->connectInput(side ? side : m.dot, 1));
        m.end = createLoopEnd("smear", kLoopEndParamModeFeedback, 4, true, 1, m.merge);

        return m;
    }
};

static const RectI kTrailWindow(0, 8, 216, 16);

// Frame 10 of the trail is the analytic decay, and an edit to the dot reaches it.
TEST_F(NativeLoopCrossFrameTest, ATrailDecaysFrameByFrameAndFollowsEdits)
{
    Trail t = createTrail(1);
    ASSERT_TRUE(bool(t.end));

    RenderedPlane plane;
    ASSERT_TRUE(renderAt(t.end, 10., kTrailWindow, eRenderPullDirect, false, &plane));
    // The dot covers 11,11 at frame 1 only: nine frames of decay since.
    EXPECT_NEAR(std::pow(0.9, 9), redAt(plane, 11, 11), 1e-5);
    EXPECT_NEAR(std::pow(0.9, 5), redAt(plane, 51, 11), 1e-5);
    EXPECT_EQ(1.f, redAt(plane, 101, 11));
    EXPECT_EQ(0.f, redAt(plane, 111, 11));
    EXPECT_EQ(0.f, redAt(plane, 11, 9));

    ASSERT_TRUE(setKnobValues(t.constant, kConstantParamColor, { 0.5 }));
    ASSERT_TRUE(renderAt(t.end, 10., kTrailWindow, eRenderPullDirect, false, &plane));
    EXPECT_NEAR(0.5 * std::pow(0.9, 9), redAt(plane, 11, 11), 1e-5);
    EXPECT_EQ(0.5f, redAt(plane, 101, 11));
    ASSERT_TRUE(renderAt(t.end, 10., kTrailWindow, eRenderPullScheduled, false, &plane));
    EXPECT_NEAR(0.5 * std::pow(0.9, 9), redAt(plane, 11, 11), 1e-5);
}

// Jumping to frame 20 on an empty cache renders what playing 1 to 20 renders, and scrubbing back
// renders the frames played.
TEST_F(NativeLoopCrossFrameTest, JumpingAheadAndScrubbingBackMatchPlayback)
{
    Trail t = createTrail(1);
    ASSERT_TRUE(bool(t.end));
    LoopFrameCache* cache = frameCacheOf(t.end);
    ASSERT_TRUE(cache != 0);

    RenderedPlane jumped;
    ASSERT_TRUE(renderAt(t.end, 20., kTrailWindow, eRenderPullDirect, true, &jumped));

    cache->clear();
    std::vector<RenderedPlane> played(21);
    for (int frame = 1; frame <= 20; ++frame) {
        ASSERT_TRUE(renderAt(t.end, (double)frame, kTrailWindow, eRenderPullDirect, true, &played[frame]));
    }
    expectSamePixels(jumped, played[20], 0.f, "frame 20, jumped to and played");

    for (int frame = 19; frame >= 1; frame -= 3) {
        RenderedPlane scrubbed;
        ASSERT_TRUE(renderAt(t.end, (double)frame, kTrailWindow, eRenderPullScheduled, true, &scrubbed));
        expectSamePixels(played[frame], scrubbed, 0.f, "frame " + std::to_string(frame) + " scrubbed back to");
    }
}

// Under Feedback, each frame's iterations are substeps: frame F of a 4-iteration loop is 4·F
// iterations of the same body.
TEST_F(NativeLoopCrossFrameTest, FeedbackIterationsAreSubstepsOfEachFrame)
{
    NodePtr constant = createConstant(1.);
    NodePtr dot = createDot(constant, 20., std::map<int, double>({ { 1, 20. } }));
    ASSERT_TRUE(constant && dot);

    NodePtr nodes[2][4];
    const std::string names[2] = { "sim", "ref" };
    const int frame = 3;
    for (int i = 0; i < 2; ++i) {
        NodePtr begin = createLoopBegin(dot);
        NodePtr blur = createNode(QString::fromUtf8(PLUGINID_NATRON_BLUR), PLUGIN_MAJOR_NATRON_BLUR);
        NodePtr grade = createNode(QString::fromUtf8(PLUGINID_NATRON_GRADE), PLUGIN_MAJOR_NATRON_GRADE);
        ASSERT_TRUE(begin && blur && grade);
        ASSERT_TRUE(setKnobValues(blur, kBlurParamSize, { 2. }));
        ASSERT_TRUE(setKnobValues(blur, kBlurParamCropToFormat, { 0. }));
        ASSERT_TRUE(setKnobValues(grade, kGradeParamMultiply, { 1.5 }));
        ASSERT_TRUE(blur->connectInput(begin, 0));
        ASSERT_TRUE(grade->connectInput(blur, 0));
        // The reference runs every substep of frames 1 to 3 in one loop.
        NodePtr end = (i == 0) ? createLoopEnd(names[i], kLoopEndParamModeFeedback, 4, true, 1, grade)
                               : createLoopEnd(names[i], kLoopEndParamModeFeedback, 4 * frame, false, 1, grade);
        ASSERT_TRUE(bool(end));
        nodes[i][0] = begin;
        nodes[i][1] = blur;
        nodes[i][2] = grade;
        nodes[i][3] = end;
    }

    const RectI roi(0, 0, 64, 48);
    RenderedPlane simulated, reference;
    ASSERT_TRUE(renderAt(nodes[1][3], (double)frame, roi, eRenderPullDirect, true, &reference));
    ASSERT_TRUE(renderAt(nodes[0][3], (double)frame, roi, eRenderPullDirect, true, &simulated));
    // A different render structure: equal up to rounding.
    expectSamePixels(reference, simulated, 1e-5f, "frame 3 of 4 substeps against 12 iterations");
    EXPECT_GT(redAt(simulated, 22, 22), 0.f);
}

// Under a budget that keeps a few frames, the frames recomputed from a checkpoint are those
// rendered with room for every frame.
TEST_F(NativeLoopCrossFrameTest, FramesRecomputedFromACheckpointAreBitIdentical)
{
    Trail t = createTrail(1);
    ASSERT_TRUE(bool(t.end));
    LoopFrameCache* cache = frameCacheOf(t.end);
    ASSERT_TRUE(cache != 0);
    cache->setBudget((std::size_t)1 << 32);

    std::vector<RenderedPlane> expected(21);
    for (int frame = 1; frame <= 20; ++frame) {
        ASSERT_TRUE(renderAt(t.end, (double)frame, kTrailWindow, eRenderPullDirect, true, &expected[frame]));
    }
    const std::size_t everyFrame = cache->bytes();
    ASSERT_GT(everyFrame, (std::size_t)0);

    cache->clear();
    cache->setBudget(everyFrame / 5);
    RenderedPlane plane;
    ASSERT_TRUE(renderAt(t.end, 20., kTrailWindow, eRenderPullDirect, true, &plane));
    expectSamePixels(expected[20], plane, 0.f, "frame 20 under the tight budget");
    EXPECT_LE(cache->bytes(), everyFrame / 5);
    const int order[] = { 7, 13, 2, 19, 20, 11 };
    for (int frame : order) {
        ASSERT_TRUE(renderAt(t.end, (double)frame, kTrailWindow, eRenderPullScheduled, true, &plane));
        expectSamePixels(expected[frame], plane, 0.f, "frame " + std::to_string(frame) + " recomputed");
    }
}

// One thread or several, either scheduler: the same frame, bit for bit.
TEST_F(NativeLoopCrossFrameTest, ThreadCountsAndSchedulersAgree)
{
    Trail t = createTrail(1);
    ASSERT_TRUE(bool(t.end));
    LoopFrameCache* cache = frameCacheOf(t.end);
    ASSERT_TRUE(cache != 0);

    RenderedPlane expected;
    bool first = true;
    const RenderPull modes[] = { eRenderPullDirect, eRenderPullScheduled };
    const int threads[] = { 1, 4 };
    for (RenderPull mode : modes) {
        for (int count : threads) {
            ThreadCountGuard guard(count);
            cache->clear();
            RenderedPlane plane;
            ASSERT_TRUE(renderAt(t.end, 12., kTrailWindow, mode, true, &plane));
            if (first) {
                expected = plane;
                first = false;
            } else {
                expectSamePixels(expected, plane, 0.f, std::string(mode == eRenderPullDirect ? "direct" : "scheduled") + ", " + std::to_string(count) + " threads");
            }
        }
    }
}

// Before the start frame and at it, the LoopBegin passes its input through.
TEST_F(NativeLoopCrossFrameTest, BeforeTheStartFrameTheInputPassesThrough)
{
    Trail t = createTrail(5);
    ASSERT_TRUE(bool(t.end));

    for (int frame = 3; frame <= 5; ++frame) {
        RenderedPlane plane;
        ASSERT_TRUE(renderAt(t.end, (double)frame, kTrailWindow, eRenderPullDirect, false, &plane));
        EXPECT_EQ(1.f, redAt(plane, 10 * frame + 1, 11)) << "frame " << frame;
        EXPECT_EQ(0.f, redAt(plane, 10 * (frame - 1) + 1, 11)) << "frame " << frame;
    }
    RenderedPlane plane;
    ASSERT_TRUE(renderAt(t.end, 6., kTrailWindow, eRenderPullDirect, false, &plane));
    EXPECT_NEAR(0.9, redAt(plane, 51, 11), 1e-6);
    EXPECT_EQ(0.f, redAt(plane, 41, 11));
}

// Two LoopBegins open the trail: the one feeding back carries the frame before, the one the
// LoopEnd's Feedback Loop Begins leaves unticked brings in the moving dot, so the trail matches
// the one-begin trail. With both feeding back the dot is never added again and frame 1's image
// holds.
TEST_F(NativeLoopCrossFrameTest, AnUntickedLoopBeginPassesItsInputThrough)
{
    Trail t = createTrail(1);
    ASSERT_TRUE(bool(t.end));
    NodePtr source = createLoopBegin(t.dot);
    ASSERT_TRUE(bool(source));
    std::shared_ptr<LoopEnd> end = loopEndOf(t.end);
    ASSERT_TRUE(bool(end));
    end->setFeedsBack(source, false);
    ASSERT_FALSE(end->feedsBack(source));
    ASSERT_TRUE(t.merge->replaceInput(source, 1));
    EXPECT_EQ(2u, end->getLoopBegins().size());
    // Wiring the body refreshes the LoopEnd once the event loop runs.
    QCoreApplication::processEvents();
    EXPECT_FALSE(t.end->getKnobByName(kLoopEndParamPassThroughBegins)->getIsSecret());
    EXPECT_FALSE(static_cast<const LoopBegin*>(source->getEffectInstance().get())->feedsBack());
    EXPECT_EQ(std::vector<NodePtr>({ t.begin }), end->getChainingBegins());
    EXPECT_EQ(end, LoopEnd::chainingEndOf(t.begin));
    EXPECT_FALSE(bool(LoopEnd::chainingEndOf(source)));

    RenderedPlane plane;
    ASSERT_TRUE(renderAt(t.end, 10., kTrailWindow, eRenderPullDirect, false, &plane));
    EXPECT_NEAR(std::pow(0.9, 9), redAt(plane, 11, 11), 1e-5);
    EXPECT_NEAR(std::pow(0.9, 5), redAt(plane, 51, 11), 1e-5);
    EXPECT_EQ(1.f, redAt(plane, 101, 11));
    EXPECT_EQ(0.f, redAt(plane, 111, 11));
    RenderedPlane scheduled;
    ASSERT_TRUE(renderAt(t.end, 10., kTrailWindow, eRenderPullScheduled, false, &scheduled));
    expectSamePixels(plane, scheduled, 0.f, "frame 10, two LoopBegins, direct and scheduled");

    end->setFeedsBack(source, true);
    ASSERT_TRUE(end->feedsBack(source));
    EXPECT_EQ(2u, end->getChainingBegins().size());
    ASSERT_TRUE(renderAt(t.end, 10., kTrailWindow, eRenderPullDirect, false, &plane));
    EXPECT_EQ(1.f, redAt(plane, 11, 11));
    EXPECT_EQ(0.f, redAt(plane, 51, 11));
    EXPECT_EQ(0.f, redAt(plane, 101, 11));
}

// The frames keep what leaves the format: a dot pushed past its right edge comes back.
TEST_F(NativeLoopCrossFrameTest, ATrailLeavingTheFormatComesBack)
{
    Drift drift = createDrift();
    ASSERT_TRUE(bool(drift.end));
    const NodePtr& end = drift.end;
    const int right = drift.right;

    const RectI inside(right - 16, 8, right, 16);
    // Across the edge: a window wholly outside the frame's region renders no plane in a direct pull.
    const RectI across(right - 16, 8, right + 132, 16);
    RenderedPlane plane;
    ASSERT_TRUE(renderAt(end, 4., across, eRenderPullDirect, false, &plane));
    EXPECT_EQ(1.f, redAt(plane, right + 114, 11)) << "frame 4, past the format";
    EXPECT_EQ(0.f, redAt(plane, right - 6, 11)) << "frame 4, inside the format";

    for (RenderPull mode : { eRenderPullDirect, eRenderPullScheduled }) {
        LoopFrameCache* cache = frameCacheOf(end);
        ASSERT_TRUE(cache != 0);
        cache->clear();
        ASSERT_TRUE(renderAt(end, 7., inside, mode, true, &plane));
        EXPECT_EQ(1.f, redAt(plane, right - 6, 11)) << "frame 7, back in the format";
        EXPECT_EQ(0.f, redAt(plane, right - 12, 11)) << "frame 7, left of the dot";
    }
}

// Bake writes each frame from the start frame to Bake End, stamped with the loop's hash, and
// Clear Cache forgets the frames in RAM and leaves the files.
TEST_F(NativeLoopCrossFrameTest, BakingWritesEachFrameWithTheLoopHash)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    Trail t = createTrail(1);
    ASSERT_TRUE(bool(t.end));
    std::shared_ptr<LoopEnd> end = loopEndOf(t.end);
    ASSERT_TRUE(bool(end));
    ASSERT_TRUE(setCacheFile(t.end, dir.path() + QString::fromUtf8("/trail.####.exr")));
    ASSERT_TRUE(setKnobValues(t.end, kLoopEndParamBakeEnd, { 6. }));

    std::string error;
    ASSERT_TRUE(end->bakeFrames(false, &error)) << error;
    const U64 hash = end->simulationHash();
    for (int frame = 1; frame <= 6; ++frame) {
        const std::string path = end->bakedFramePath(frame);
        ASSERT_TRUE(QFileInfo(QString::fromUtf8(path.c_str())).isFile()) << path;
        LoopFrameBake::FrameInfo info;
        ASSERT_TRUE(LoopFrameBake::readFrameInfo(path, &info, &error)) << error;
        EXPECT_TRUE(info.hasHash) << "frame " << frame;
        EXPECT_EQ(hash, info.hash) << "frame " << frame;
        EXPECT_EQ(info.regionOfDefinition.toPixelEnclosing(0, 1.), info.bounds) << "frame " << frame;
    }
    EXPECT_FALSE(QFileInfo(QString::fromUtf8(end->bakedFramePath(7).c_str())).exists());

    LoopFrameBake::FrameInfo info;
    ImagePtr baked = LoopFrameBake::readFrame(end->bakedFramePath(6), ImageLayerDesc::getRGBAComponents(), &info, &error);
    ASSERT_TRUE(bool(baked)) << error;
    EXPECT_EQ(1.f, bakedRedAt(baked, 61, 11));
    EXPECT_NEAR(0.9, bakedRedAt(baked, 51, 11), 1e-6);
    EXPECT_NEAR(std::pow(0.9, 5), bakedRedAt(baked, 11, 11), 1e-5);

    LoopFrameCache* cache = frameCacheOf(t.end);
    ASSERT_TRUE(cache != 0);
    EXPECT_LT(0u, cache->bytes());
    KnobButtonPtr clearCache = std::dynamic_pointer_cast<KnobButton>(t.end->getKnobByName(kLoopEndParamClearCache));
    ASSERT_TRUE(bool(clearCache));
    clearCache->trigger();
    EXPECT_EQ(0u, cache->bytes());
    EXPECT_TRUE(QFileInfo(QString::fromUtf8(end->bakedFramePath(6).c_str())).isFile());
}

// A baked frame is stored whole: its data window reaches past the format where the frame does.
TEST_F(NativeLoopCrossFrameTest, ABakedFrameKeepsWhatLeavesTheFormat)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    Drift drift = createDrift();
    ASSERT_TRUE(bool(drift.end));
    std::shared_ptr<LoopEnd> end = loopEndOf(drift.end);
    ASSERT_TRUE(bool(end));
    ASSERT_TRUE(setCacheFile(drift.end, dir.path() + QString::fromUtf8("/drift.####.exr")));
    ASSERT_TRUE(setKnobValues(drift.end, kLoopEndParamBakeEnd, { 4. }));

    std::string error;
    ASSERT_TRUE(end->bakeFrames(false, &error)) << error;
    LoopFrameBake::FrameInfo info;
    ImagePtr baked = LoopFrameBake::readFrame(end->bakedFramePath(4), ImageLayerDesc::getRGBAComponents(), &info, &error);
    ASSERT_TRUE(bool(baked)) << error;
    EXPECT_LE(drift.right + 116, info.bounds.x2);
    EXPECT_EQ(1.f, bakedRedAt(baked, drift.right + 114, 11)) << "frame 4, past the format";
    Format format;
    getApp()->getProject()->getProjectDefaultFormat(&format);
    const RectI display(format.x1, format.y1, format.x2, format.y2);
    EXPECT_EQ(0.f, bakedRedAt(baked, drift.right - 6, 11, &display)) << "frame 4, inside the format, outside the stored window";
}

// With Load From Cache, a baked simulation renders none of its body up to the last frame baked,
// and continues from it past the bake; after an upstream edit the frames still load, with a warning.
TEST_F(NativeLoopCrossFrameTest, BakedFramesLoadWithoutRenderingTheBody)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    NodePtr constant = createConstant(0.25);
    NodePtr begin = createLoopBegin(constant);
    NodePtr counting = createNode(QString::fromUtf8(kTestPluginIDCounting));
    ASSERT_TRUE(constant && begin && counting);
    ASSERT_TRUE(setKnobValues(counting, "value", { 0.5 }));
    ASSERT_TRUE(counting->connectInput(begin, 0));
    // Four substeps a frame, each adding 0.5.
    NodePtr endNode = createLoopEnd("sim", kLoopEndParamModeFeedback, 4, true, 1, counting);
    ASSERT_TRUE(bool(endNode));
    std::shared_ptr<LoopEnd> end = loopEndOf(endNode);
    ASSERT_TRUE(bool(end));
    const RectI window(0, 0, kCountingTestSize, kCountingTestSize);

    RenderedPlane computed;
    ASSERT_TRUE(renderAt(endNode, 12., window, eRenderPullDirect, true, &computed));
    EXPECT_EQ(24.25f, redAt(computed, 0, 0));

    ASSERT_TRUE(setCacheFile(endNode, dir.path() + QString::fromUtf8("/sim.####.exr")));
    ASSERT_TRUE(setKnobValues(endNode, kLoopEndParamBakeEnd, { 12. }));
    std::string error;
    ASSERT_TRUE(end->bakeFrames(false, &error)) << error;
    LoopFrameCache* cache = frameCacheOf(endNode);
    ASSERT_TRUE(cache != 0);
    cache->clear();
    ASSERT_TRUE(setKnobValues(endNode, kLoopEndParamLoadFromCache, { 1. }));

    for (RenderPull mode : { eRenderPullDirect, eRenderPullScheduled }) {
        cache->clear();
        CountingTestRegistry::reset();
        RenderedPlane loaded;
        ASSERT_TRUE(renderAt(endNode, 12., window, mode, true, &loaded));
        EXPECT_EQ(0, CountingTestRegistry::renders(counting)) << "mode " << (int)mode;
        expectSamePixels(computed, loaded, 0.f, "frame 12 loaded");
    }
    QString message;
    int type = 0;
    persistentMessageOf(endNode, &message, &type);
    EXPECT_TRUE(message.isEmpty()) << message.toStdString();

    // Past the bake: two frames of four substeps from the last frame baked.
    CountingTestRegistry::reset();
    RenderedPlane past;
    ASSERT_TRUE(renderAt(endNode, 14., window, eRenderPullDirect, true, &past));
    EXPECT_EQ(28.25f, redAt(past, 0, 0));
    EXPECT_EQ(8, CountingTestRegistry::renders(counting));

    ASSERT_TRUE(setKnobValues(constant, kConstantParamColor, { 0.5 }));
    CountingTestRegistry::reset();
    RenderedPlane edited;
    ASSERT_TRUE(renderAt(endNode, 12., window, eRenderPullDirect, true, &edited));
    EXPECT_EQ(0, CountingTestRegistry::renders(counting));
    expectSamePixels(computed, edited, 0.f, "frame 12 loaded after an upstream edit");
    persistentMessageOf(endNode, &message, &type);
    EXPECT_FALSE(message.isEmpty());
    EXPECT_EQ((int)eMessageTypeWarning, type);
}

// Under Load From Cache, turning it on and each bake move the body's hashes on, so the images the
// body cached from the other source or an earlier bake's files are not reused.
TEST_F(NativeLoopCrossFrameTest, ABakeMovesTheBodyHashesOnUnderLoadFromCache)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    Trail t = createTrail(1);
    ASSERT_TRUE(bool(t.end));
    std::shared_ptr<LoopEnd> end = loopEndOf(t.end);
    ASSERT_TRUE(bool(end));
    ASSERT_TRUE(setCacheFile(t.end, dir.path() + QString::fromUtf8("/trail.####.exr")));
    ASSERT_TRUE(setKnobValues(t.end, kLoopEndParamBakeEnd, { 3. }));
    std::string error;
    ASSERT_TRUE(end->bakeFrames(false, &error)) << error;

    const EffectInstancePtr begin = t.begin->getEffectInstance();
    const EffectInstancePtr grade = t.grade->getEffectInstance();
    const U64 beginComputing = begin->getRenderHash();
    const U64 gradeComputing = grade->getRenderHash();
    ASSERT_TRUE(setKnobValues(t.end, kLoopEndParamLoadFromCache, { 1. }));
    const U64 beginLoading = begin->getRenderHash();
    const U64 gradeLoading = grade->getRenderHash();
    EXPECT_NE(beginComputing, beginLoading);
    EXPECT_NE(gradeComputing, gradeLoading);

    ASSERT_TRUE(end->bakeFrames(false, &error)) << error;
    EXPECT_NE(beginLoading, begin->getRenderHash());
    EXPECT_NE(gradeLoading, grade->getRenderHash());
}

// Destroying a LoopEnd while its bake renders cancels the bake and waits for its thread.
TEST_F(NativeLoopCrossFrameTest, DestroyingALoopEndMidBakeCancelsTheBake)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    NodePtr constant = createConstant(0.25);
    NodePtr begin = createLoopBegin(constant);
    NodePtr counting = createNode(QString::fromUtf8(kTestPluginIDCounting));
    ASSERT_TRUE(constant && begin && counting);
    ASSERT_TRUE(counting->connectInput(begin, 0));
    NodePtr endNode = createLoopEnd("sim", kLoopEndParamModeFeedback, 4, true, 1, counting);
    ASSERT_TRUE(bool(endNode));
    std::shared_ptr<LoopEnd> end = loopEndOf(endNode);
    ASSERT_TRUE(bool(end));
    ASSERT_TRUE(setCacheFile(endNode, dir.path() + QString::fromUtf8("/sim.####.exr")));
    ASSERT_TRUE(setKnobValues(endNode, kLoopEndParamBakeEnd, { 50. }));

    std::mutex mutex;
    std::condition_variable changed;
    bool entered = false;
    bool released = false;
    CountingTestRegistry::reset();
    CountingTestRegistry::setRenderHook([&](const Node*) {
        std::unique_lock<std::mutex> l(mutex);
        entered = true;
        changed.notify_all();
        changed.wait(l, [&]() { return released; });
    });
    // A failed assertion must not leave the bake held up in the hook.
    struct Release {
        std::mutex* mutex;
        std::condition_variable* changed;
        bool* released;
        ~Release()
        {
            {
                std::lock_guard<std::mutex> l(*mutex);
                *released = true;
                changed->notify_all();
            }
            CountingTestRegistry::reset();
        }
    } release { &mutex, &changed, &released };
    ASSERT_TRUE(end->startBake());
    {
        std::unique_lock<std::mutex> l(mutex);
        ASSERT_TRUE(changed.wait_for(l, std::chrono::seconds(60), [&]() { return entered; }));
    }
    EXPECT_TRUE(end->isBaking());
    // Released only once the destroy waits on the bake, which a render holds up meanwhile.
    std::thread releaser([&]() {
        std::this_thread::sleep_for(std::chrono::milliseconds(200));
        std::lock_guard<std::mutex> l(mutex);
        released = true;
        changed.notify_all();
    });
    endNode->destroyNode(true, false);
    releaser.join();

    EXPECT_FALSE(end->isBaking());
    EXPECT_FALSE(QFileInfo(QString::fromUtf8(end->bakedFramePath(50).c_str())).exists());
    QCoreApplication::processEvents();
}

// A body node asking its LoopBegin for another frame than the one before fails the render at
// once, with an error on the LoopEnd, instead of waiting for a frame that would never come.
TEST_F(NativeLoopCrossFrameTest, ABodyAskingAnotherFrameOfItsLoopFailsAtOnce)
{
    NodePtr constant = createConstant(1.);
    NodePtr begin = createLoopBegin(constant);
    NodePtr shift = createNode(QString::fromUtf8(kTestPluginIDContextLoopFrameShift));
    ASSERT_TRUE(constant && begin && shift);
    ASSERT_TRUE(shift->connectInput(begin, 0));
    NodePtr end = createLoopEnd("shifted", kLoopEndParamModeAccumulate, 1, true, 1, shift);
    ASSERT_TRUE(bool(end));
    const RectI window(0, 0, kCountingTestSize, kCountingTestSize);

    ThreadCountGuard threads(4);
    for (RenderPull mode : { eRenderPullDirect, eRenderPullScheduled }) {
        LoopFrameCache* cache = frameCacheOf(end);
        ASSERT_TRUE(cache != 0);
        cache->clear();
        end->clearPersistentMessage(false);
        std::vector<RenderedPlane> planes;
        std::string error;
        const bool rendered = (mode == eRenderPullScheduled)
            ? renderNodePlanesScheduled(end, 3., ViewIdx(0), 0, window, true, &planes, &error)
            : renderNodePlanesDirect(end, 3., ViewIdx(0), 0, window, std::list<ImageLayerDesc>(1, ImageLayerDesc::getRGBAComponents()), &planes, &error, true);
        EXPECT_FALSE(rendered) << "mode " << (int)mode;
        QString message;
        int type = 0;
        persistentMessageOf(end, &message, &type);
        EXPECT_EQ((int)eMessageTypeError, type) << "mode " << (int)mode;
        EXPECT_TRUE(message.contains(QString::fromUtf8("loops.shifted.frame"))) << message.toStdString();
    }
}

// With Subframes, the substeps of frame f sample an animated input at f - 1 + (k + 1) / 4: a dot
// moving 8 px a frame leaves an unbroken smear 2 px a substep. Without it, every substep samples
// the whole frame and the smear has gaps.
TEST_F(NativeLoopCrossFrameTest, SubstepsSampleTheInputBetweenFrames)
{
    Smear m = createSmear();
    ASSERT_TRUE(bool(m.end));
    LoopFrameCache* cache = frameCacheOf(m.end);
    ASSERT_TRUE(cache != 0);
    const RectI window(0, 8, 40, 16);

    for (RenderPull mode : { eRenderPullDirect, eRenderPullScheduled }) {
        cache->clear();
        RenderedPlane plane;
        ASSERT_TRUE(renderAt(m.end, 3., window, mode, true, &plane));
        // The dot at 0.25, the first substep of frame 1, starts at x = 2; at frame 3 it ends at 28.
        EXPECT_EQ(0.f, redAt(plane, 1, 11)) << "mode " << (int)mode;
        for (int x = 2; x < 28; ++x) {
            EXPECT_EQ(1.f, redAt(plane, x, 11)) << "mode " << (int)mode << ", x " << x;
        }
        EXPECT_EQ(0.f, redAt(plane, 28, 11)) << "mode " << (int)mode;
    }

    ASSERT_TRUE(setKnobValues(m.end, kLoopEndParamSubframes, { 0. }));
    cache->clear();
    RenderedPlane whole;
    ASSERT_TRUE(renderAt(m.end, 3., window, eRenderPullDirect, true, &whole));
    const int covered[] = { 8, 11, 16, 19, 24, 27 };
    const int gaps[] = { 2, 7, 12, 15, 20, 23 };
    for (int x : covered) {
        EXPECT_EQ(1.f, redAt(whole, x, 11)) << "x " << x;
    }
    for (int x : gaps) {
        EXPECT_EQ(0.f, redAt(whole, x, 11)) << "x " << x;
    }
}

// Each substep time is its own cache entry for an animated body node: a cached node fed by an
// animated plate renders once for the four substeps of a frame at the whole frame, and once more
// for each of the three fractional times with Subframes.
TEST_F(NativeLoopCrossFrameTest, SubstepTimesAreCachedApart)
{
    NodePtr constant = createConstant(1.);
    // The counting node reads its input at the corner of its render window, the origin: the plate
    // moves like the dot but covers the origin at every sampled time.
    NodePtr plate = createDot(constant, -8., std::map<int, double>({ { 0, -48. } }));
    NodePtr counting = createNode(QString::fromUtf8(kTestPluginIDCounting));
    ASSERT_TRUE(constant && plate && counting);
    ASSERT_TRUE(setKnobValues(plate, kNativeGeneratorParamSize, { 64., 64. }));
    KnobDoublePtr bottomLeft = std::dynamic_pointer_cast<KnobDouble>(plate->getKnobByName(kNativeGeneratorParamBottomLeft));
    ASSERT_TRUE(bool(bottomLeft));
    for (int quarter = 0; quarter <= 8; ++quarter) {
        const double time = quarter / 4.;
        bottomLeft->setValueAtTime(time, 8. * time - 48., ViewSpec::all(), 0);
        bottomLeft->setValueAtTime(time, -8., ViewSpec::all(), 1);
    }
    ASSERT_TRUE(setKnobValues(counting, "value", { 0. }));
    ASSERT_TRUE(setKnobValues(counting, "cacheOutput", { 1. }));
    ASSERT_TRUE(counting->connectInput(plate, 0));
    Smear m = createSmear(counting);
    ASSERT_TRUE(bool(m.end));
    LoopFrameCache* cache = frameCacheOf(m.end);
    ASSERT_TRUE(cache != 0);
    const RectI window(0, 0, kCountingTestSize, kCountingTestSize);
    ThreadCountGuard threads(1);

    ASSERT_TRUE(setKnobValues(m.end, kLoopEndParamSubframes, { 0. }));
    cache->clear();
    CountingTestRegistry::reset();
    RenderedPlane plane;
    ASSERT_TRUE(renderAt(m.end, 1., window, eRenderPullDirect, false, &plane));
    EXPECT_EQ(1, CountingTestRegistry::renders(counting));
    for (double time : CountingTestRegistry::renderTimes(counting)) {
        EXPECT_EQ(1., time);
    }

    ASSERT_TRUE(setKnobValues(m.end, kLoopEndParamSubframes, { 1. }));
    cache->clear();
    CountingTestRegistry::reset();
    ASSERT_TRUE(renderAt(m.end, 1., window, eRenderPullDirect, false, &plane));
    EXPECT_EQ(3, CountingTestRegistry::renders(counting));
    // The counting node ignores the time it is asked for, like a reader of whole frames: it is
    // still asked for the fractional times, and renders.
    const std::vector<double> times = CountingTestRegistry::renderTimes(counting);
    EXPECT_EQ(3u, times.size());
    int fractional = 0;
    for (double time : times) {
        EXPECT_GE(time, 0.25);
        EXPECT_LE(time, 1.);
        fractional += (time != std::floor(time)) ? 1 : 0;
    }
    EXPECT_GE(fractional, 2);
}
