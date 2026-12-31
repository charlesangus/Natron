/* ***** BEGIN LICENSE BLOCK *****
 * This file is part of Natron <https://natrongithub.github.io/>,
 * (C) 2018-2023 The Natron developers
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
#include <list>
#include <set>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include "Tests/Native/NativeTimeNodesTest.h"
#include "Tests/RenderBothWays.h"
#include "Tests/VectorFollowTestSupport.h"

#include "Engine/Bezier.h"
#include "Engine/BezierCP.h"
#include "Engine/ImageLayerDesc.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Time/VectorGenerator.h"
#include "Engine/Nodes/Transform/SplineWarp/SplineWarp.h"
#include "Engine/Nodes/Transform/SplineWarp/SplineWarpContext.h"
#include "Engine/Nodes/Transform/SplineWarp/SplineWarpCurve.h"
#include "Engine/RectI.h"
#include "Engine/RotoDrawableItem.h"
#include "Engine/UndoCommand.h"
#include "Engine/VectorFollowBake.h"
#include "Engine/VectorFollowKnobs.h"
#include "Engine/ViewIdx.h"

NATRON_NAMESPACE_ENTER

namespace {

using namespace VectorFollowTest;

class CountingPoints
    : public VectorFollowPoints {
public:
    CountingPoints(const VectorFollowPointsPtr& inner)
        : _inner(inner)
    {
    }

    virtual std::string getName() const OVERRIDE FINAL { return _inner->getName(); }
    virtual std::vector<FollowPoint> getPointsAtTime(double time) const OVERRIDE FINAL { return _inner->getPointsAtTime(time); }
    virtual std::set<int> getKeyFrames(int first, int last) const OVERRIDE FINAL { return _inner->getKeyFrames(first, last); }
    virtual void setPointsAtTime(double time, const std::vector<FollowPoint>& points) OVERRIDE FINAL
    {
        ++keysWritten;
        _inner->setPointsAtTime(time, points);
    }

    virtual void framesWritten() OVERRIDE FINAL
    {
        ++batches;
        _inner->framesWritten();
    }

    // The end of a follow dirties the host as a batch does.
    virtual void followEnded() OVERRIDE FINAL
    {
        ++batches;
        _inner->followEnded();
    }

    int keysWritten = 0;
    int batches = 0;

private:
    VectorFollowPointsPtr _inner;
};

constexpr double kFollowTolerance = 0.5;
constexpr int kStart = 5;
constexpr int kSpan = 10;
constexpr double kSourceLeft = 90.;
constexpr double kDestinationLeft = 150.;
constexpr double kBottom = 70.;
// On the bottom edge of both squares, which the motion carries along that edge for the whole span.
constexpr double kCorrespondenceParam = 0.2;

// SplineWarp over a translating texture, followed through that texture's exact vectors.
class SplineWarpFollowVectorsTest
    : public NativeTimeNodeTest {
public:
    void SetUp() override
    {
        NativeTimeNodeTest::SetUp();
        registerFollowTextureOnce();
        NodePtr texture = createNode(QString::fromUtf8(kTestPluginIDFollowTexture), 1);
        _vectors = makeVectors(texture);
        ASSERT_TRUE(bool(_vectors));
        _warpNode = createOver(PLUGINID_NATRON_SPLINEWARP, PLUGIN_MAJOR_NATRON_SPLINEWARP, texture);
        ASSERT_TRUE(bool(_warpNode));
        _warp = std::dynamic_pointer_cast<SplineWarpContext>(_warpNode->getCurveContext());
        ASSERT_TRUE(bool(_warp));
        _source = makeSquare(kSourceLeft);
        _destination = makeSquare(kDestinationLeft);
        _link = _warp->link(_source, _destination);
        ASSERT_TRUE(bool(_link));
        _warp->clearSelection(RotoItem::eSelectionReasonOther);
    }

    virtual NodePtr makeVectors(const NodePtr& /*texture*/)
    {
        return createNode(QString::fromUtf8(kTestPluginIDFollowVectors), 1);
    }

    virtual int span() const
    {
        return kSpan;
    }

    int last() const
    {
        return kStart + span();
    }

    BezierPtr makeSquare(double left) const
    {
        BezierPtr bezier = _warp->makeBezier(left, kBottom, kRotoBezierBaseName, kStart, false);
        bezier->addControlPoint(left + 40., kBottom, kStart);
        bezier->addControlPoint(left + 40., kBottom + 40., kStart);
        bezier->addControlPoint(left, kBottom + 40., kStart);
        bezier->setCurveFinished(true);

        return bezier;
    }

    VectorFollowParams params() const
    {
        VectorFollowParams params;
        params.source = _vectors;
        params.first = kStart;
        params.last = last();
        params.model = VectorFollowModel::ePerPoint;

        return params;
    }

    static FollowPoint positionAt(const BezierPtr& bezier,
                                  int index,
                                  double time)
    {
        FollowPoint p;
        bezier->getControlPointAtIndex(index)->getPositionAtTime(false, time, ViewIdx(0), &p.x, &p.y);

        return p;
    }

    static std::size_t keyCount(const BezierPtr& bezier)
    {
        std::set<double> keys;
        bezier->getKeyframeTimes(&keys);

        return keys.size();
    }

    void settle() const
    {
        ASSERT_TRUE(settleFollowLayers(std::list<RotoDrawableItemPtr> { _source, _destination }, kStart, last()));
    }

    // Where each end of correspondence 0 lies on its curve at time.
    void correspondenceAt(double time,
                          Point* source,
                          Point* destination) const
    {
        double s = 0.;
        double d = 0.;
        ASSERT_TRUE(_link->getCorrespondence(0, time, &s, &d));
        *source = SplineWarpCurveShape::fromBezier(*_source, time).pointAt(s);
        *destination = SplineWarpCurveShape::fromBezier(*_destination, time).pointAt(d);
    }

    void expectTheLinkSurvives() const
    {
        ASSERT_EQ(_warp->getLinks().size(), 1u);
        EXPECT_EQ(_warp->getLink(_source), _link);
        EXPECT_EQ(_warp->getLink(_destination), _link);
        EXPECT_EQ(_link->getSource(), _source);
        EXPECT_EQ(_link->getDestination(), _destination);
    }

    void expectFollowed(const BezierPtr& bezier,
                        const FollowPoint& start) const
    {
        settle();
        EXPECT_TRUE(followLayerOf(bezier) != 0) << bezier->getScriptName();
        EXPECT_EQ(keyCount(bezier), 1u) << bezier->getScriptName();
        EXPECT_EQ(followedKeyTimes(bezier).size(), (std::size_t)span() + 1) << bezier->getScriptName();
        const FollowPoint end = positionAt(bezier, 0, last());
        EXPECT_NEAR(end.x, start.x + kShiftX * span(), kFollowTolerance) << bezier->getScriptName();
        EXPECT_NEAR(end.y, start.y + kShiftY * span(), kFollowTolerance) << bezier->getScriptName();
    }

    void expectStill(const BezierPtr& bezier,
                     double left) const
    {
        EXPECT_TRUE(followLayerOf(bezier) == 0) << bezier->getScriptName();
        EXPECT_EQ(keyCount(bezier), 1u) << bezier->getScriptName();
        const FollowPoint end = positionAt(bezier, 0, last());
        EXPECT_DOUBLE_EQ(end.x, left) << bezier->getScriptName();
        EXPECT_DOUBLE_EQ(end.y, kBottom) << bezier->getScriptName();
    }

    // Each end moves with the picture under it and is keyed where its curve passes nearest.
    void expectACorrespondencePointFollowsAlongItsCurves()
    {
        ASSERT_EQ(_warp->addCorrespondence(_link, kCorrespondenceParam, kCorrespondenceParam), 0);
        Point sourceStart;
        Point destinationStart;
        correspondenceAt(kStart, &sourceStart, &destinationStart);
        ASSERT_NEAR(sourceStart.y, kBottom, 1e-9);
        ASSERT_NEAR(destinationStart.y, kBottom, 1e-9);

        VectorFollowParams follow = params();
        VectorFollowPointsPtr points = _warp->makeCorrespondenceFollowPoints(_link, 0);
        ASSERT_TRUE(bool(points));
        follow.points.push_back(points);
        EXPECT_FALSE(bool(_warp->makeCorrespondenceFollowPoints(_link, 1)));

        UndoCommandPtr undo;
        const VectorFollowReport report = _warp->followVectors(follow, &undo);
        ASSERT_TRUE(report.error.empty()) << report.error;
        ASSERT_EQ(report.shapes.size(), 1u);
        EXPECT_FALSE(report.shapes[0].stopped);
        ASSERT_TRUE(bool(undo));

        Point sourceEnd;
        Point destinationEnd;
        correspondenceAt(last(), &sourceEnd, &destinationEnd);
        EXPECT_NEAR(sourceEnd.x, sourceStart.x + kShiftX * span(), kFollowTolerance);
        EXPECT_NEAR(sourceEnd.y, kBottom, 1e-6);
        EXPECT_NEAR(destinationEnd.x, destinationStart.x + kShiftX * span(), kFollowTolerance);
        EXPECT_NEAR(destinationEnd.y, kBottom, 1e-6);

        const std::vector<SplineWarpCorrespondence> all = _link->getCorrespondences();
        ASSERT_EQ(all.size(), 1u);
        EXPECT_EQ(all[0].source.getKeyFrameTimes().size(), (std::size_t)span() + 1);
        EXPECT_EQ(all[0].destination.getKeyFrameTimes().size(), (std::size_t)span() + 1);

        expectStill(_source, kSourceLeft);
        expectStill(_destination, kDestinationLeft);
        expectTheLinkSurvives();

        undo->undo();
        const std::vector<SplineWarpCorrespondence> back = _link->getCorrespondences();
        ASSERT_EQ(back.size(), 1u);
        EXPECT_FALSE(back[0].source.isAnimated());
        EXPECT_FALSE(back[0].destination.isAnimated());
        EXPECT_DOUBLE_EQ(back[0].source.getStaticValue(), kCorrespondenceParam);
        EXPECT_DOUBLE_EQ(back[0].destination.getStaticValue(), kCorrespondenceParam);
    }

    std::vector<float> renderAt(double time) const
    {
        std::vector<RenderedPlane> planes;
        std::string error;
        const bool ok = renderNodePlanesDirect(_warpNode, time, ViewIdx(0), 0, RectI(70, 40, 210, 130), std::list<ImageLayerDesc>(1, ImageLayerDesc::getRGBAComponents()), &planes, &error);
        EXPECT_TRUE(ok) << error;
        if (!ok || (planes.size() != 1)) {
            return std::vector<float>();
        }

        return planes[0].pixels;
    }

    static double largestDifference(const std::vector<float>& a,
                                    const std::vector<float>& b)
    {
        EXPECT_EQ(a.size(), b.size());
        double largest = 0.;
        for (std::size_t i = 0; i < std::min(a.size(), b.size()); ++i) {
            largest = std::max(largest, (double)std::abs(a[i] - b[i]));
        }

        return largest;
    }

    NodePtr _vectors;
    NodePtr _warpNode;
    SplineWarpContextPtr _warp;
    BezierPtr _source;
    BezierPtr _destination;
    SplineWarpLinkPtr _link;
};

TEST_F(SplineWarpFollowVectorsTest, TheVectorsInputFeedsOnlyTheFollowAndShowsItsViewerRow)
{
    EXPECT_EQ(_warpNode->getInputNumberFromLabel(kVectorFollowInputLabel), kSplineWarpInputVectors);
    EffectInstancePtr effect = _warpNode->getEffectInstance();
    EXPECT_TRUE(effect->isInputOptional(kSplineWarpInputVectors));
    EXPECT_FALSE(effect->isInputMask(kSplineWarpInputVectors));
    EXPECT_TRUE(effect->isInputFirstOnSide(kSplineWarpInputVectors));
    EXPECT_FALSE(effect->isInputFirstOnSide(kSplineWarpInputSource));
    EXPECT_FALSE(bool(_warpNode->getKnobByName("followSource")));

    const char* viewerKnobs[] = {
        "followModel",
        "followRangeBackward",
        "followBackwardToStart",
        "followBackwardOne",
        "followForwardOne",
        "followForwardToEnd",
        "followRangeForward",
        "blendBetweenKeys",
        "followConfidenceThreshold",
    };
    const auto sectionNamed = [&](const char* name, const char* label) {
        KnobIPtr knob = _warpNode->getKnobByName(name);
        EXPECT_TRUE(bool(std::dynamic_pointer_cast<KnobSeparator>(knob))) << name;
        if (knob) {
            EXPECT_EQ(knob->getLabel(), std::string(label)) << name;
        }

        return knob;
    };
    KnobIPtr follow = sectionNamed("follow", "Follow");
    KnobIPtr followLayer = sectionNamed("followLayer", "Follow Layer");
    KnobIPtr reduce = sectionNamed("reduce", "Reduce");
    ASSERT_TRUE(follow && followLayer && reduce);
    const char* followPanelKnobs[] = {
        "followForwardLayer",
        "followBackwardLayer",
        "followConfidenceLayer",
        "followIn",
        "followOut",
    };
    const auto expectViewerSecret = [&](bool secret) {
        for (const char* name : viewerKnobs) {
            KnobIPtr knob = _warpNode->getKnobByName(name);
            ASSERT_TRUE(bool(knob)) << name;
            EXPECT_EQ(knob->getInViewerContextSecret(), secret) << name;
            EXPECT_EQ(knob->getIsSecret(), secret) << name;
        }
        for (const char* name : followPanelKnobs) {
            EXPECT_EQ(_warpNode->getKnobByName(name)->getIsSecret(), secret) << name;
        }
        EXPECT_EQ(follow->getIsSecret(), secret);
        EXPECT_FALSE(followLayer->getIsSecret());
        EXPECT_FALSE(reduce->getIsSecret());
    };
    expectViewerSecret(true);

    // Each section label sits on the panel right above the knobs it heads.
    const KnobPagePtr page = follow->getTopLevelPage();
    ASSERT_TRUE(bool(page));
    const std::vector<KnobIPtr> children = page->getChildren();
    const auto indexOf = [&](const char* name) {
        const KnobIPtr knob = _warpNode->getKnobByName(name);
        const auto it = std::find(children.begin(), children.end(), knob);
        EXPECT_TRUE(it != children.end()) << name;

        return (int)(it - children.begin());
    };
    EXPECT_EQ(indexOf("follow") + 1, indexOf("followForwardLayer"));
    EXPECT_LT(indexOf("followForwardLayer"), indexOf("followOut"));
    EXPECT_EQ(indexOf("followLayer") + 1, indexOf("followLayerEnabled"));
    EXPECT_EQ(indexOf("reduce") + 1, indexOf("reduceKeyframes"));
    EXPECT_LT(indexOf("followOut"), indexOf("followLayer"));
    EXPECT_LT(indexOf("bakeFollowLayer"), indexOf("reduce"));
    EXPECT_LT(indexOf("reduceKeyframes"), indexOf("reduceOut"));

    // Reduction needs no vectors, so it stays on the panel while the Follow section hides.
    for (const char* name : { "reduceKeyframes", "reduceTolerance", "reduceRange", "reduceIn", "reduceOut" }) {
        KnobIPtr knob = _warpNode->getKnobByName(name);
        ASSERT_TRUE(bool(knob)) << name;
        EXPECT_FALSE(effect->isInViewerUIKnob(knob)) << name;
        EXPECT_EQ(knob->getTopLevelPage(), page) << name;
    }
    for (const char* name : { "reduceKeyframes", "reduceTolerance", "reduceRange" }) {
        EXPECT_FALSE(_warpNode->getKnobByName(name)->getIsSecret()) << name;
    }
    for (const char* name : { "reduceIn", "reduceOut" }) {
        EXPECT_TRUE(_warpNode->getKnobByName(name)->getIsSecret()) << name;
    }
    KnobChoicePtr reduceRange = std::dynamic_pointer_cast<KnobChoice>(_warpNode->getKnobByName("reduceRange"));
    ASSERT_TRUE(bool(reduceRange));
    reduceRange->setValue(1, ViewSpec::all(), 0);
    for (const char* name : { "reduceIn", "reduceOut" }) {
        EXPECT_FALSE(_warpNode->getKnobByName(name)->getIsSecret()) << name;
    }
    reduceRange->setValue(0, ViewSpec::all(), 0);

    ASSERT_TRUE(_warpNode->connectInput(_vectors, kSplineWarpInputVectors));
    expectViewerSecret(false);
    const FramesNeededMap frames = effect->getFramesNeeded_public(effect->getRenderHash(), kStart, ViewIdx(0), 0);
    EXPECT_EQ(frames.count(kSplineWarpInputVectors), 0u);
    EXPECT_EQ(frames.count(kSplineWarpInputSource), 1u);

    _warpNode->disconnectInput(kSplineWarpInputVectors);
    expectViewerSecret(true);
}

TEST_F(SplineWarpFollowVectorsTest, ASourceCurveFollowsWhileItsDestinationStays)
{
    const FollowPoint start = positionAt(_source, 0, kStart);
    VectorFollowParams follow = params();
    follow.items.push_back(_source);

    UndoCommandPtr undo;
    const VectorFollowReport report = _warp->followVectors(follow, &undo);
    ASSERT_TRUE(report.error.empty()) << report.error;
    ASSERT_EQ(report.shapes.size(), 1u);
    EXPECT_FALSE(report.shapes[0].stopped);
    EXPECT_TRUE(bool(undo));

    expectFollowed(_source, start);
    expectStill(_destination, kDestinationLeft);
    expectTheLinkSurvives();
}

TEST_F(SplineWarpFollowVectorsTest, ADestinationCurveFollowsWhileItsSourceStays)
{
    const FollowPoint start = positionAt(_destination, 0, kStart);
    VectorFollowParams follow = params();
    follow.items.push_back(_destination);

    UndoCommandPtr undo;
    const VectorFollowReport report = _warp->followVectors(follow, &undo);
    ASSERT_TRUE(report.error.empty()) << report.error;
    ASSERT_EQ(report.shapes.size(), 1u);
    EXPECT_FALSE(report.shapes[0].stopped);

    expectFollowed(_destination, start);
    expectStill(_source, kSourceLeft);
    expectTheLinkSurvives();
}

TEST_F(SplineWarpFollowVectorsTest, ACorrespondencePointFollowsAlongItsCurves)
{
    expectACorrespondencePointFollowsAlongItsCurves();
}

// The warp field is cached by the node's hash, which the follow's keys must move.
TEST_F(SplineWarpFollowVectorsTest, ARenderAfterTheFollowShowsTheNewKeys)
{
    const std::vector<float> before = renderAt(last());
    ASSERT_FALSE(before.empty());

    VectorFollowParams follow = params();
    follow.items.push_back(_source);
    UndoCommandPtr undo;
    const VectorFollowReport report = _warp->followVectors(follow, &undo);
    ASSERT_TRUE(report.error.empty()) << report.error;
    ASSERT_TRUE(bool(undo));
    settle();

    const std::vector<float> after = renderAt(last());
    EXPECT_GT(largestDifference(after, before), 1e-3);

    undo->undo();
    settle();
    EXPECT_LT(largestDifference(renderAt(last()), before), 1e-6);
}

// Only the correspondence moves here, so a changed render can only come from its keys.
TEST_F(SplineWarpFollowVectorsTest, ARenderAfterACorrespondenceOnlyFollowShowsTheNewKeys)
{
    ASSERT_EQ(_warp->addCorrespondence(_link, kCorrespondenceParam, kCorrespondenceParam), 0);
    const std::vector<float> before = renderAt(last());
    ASSERT_FALSE(before.empty());

    VectorFollowParams follow = params();
    follow.points.push_back(_warp->makeCorrespondenceFollowPoints(_link, 0));
    UndoCommandPtr undo;
    const VectorFollowReport report = _warp->followVectors(follow, &undo);
    ASSERT_TRUE(report.error.empty()) << report.error;
    ASSERT_TRUE(bool(undo));
    EXPECT_EQ(keyCount(_source), 1u);
    EXPECT_EQ(keyCount(_destination), 1u);
    EXPECT_TRUE(_link->getCorrespondences()[0].source.isAnimated());

    const std::vector<float> after = renderAt(last());
    EXPECT_GT(largestDifference(after, before), 1e-3);

    undo->undo();
    EXPECT_LT(largestDifference(renderAt(last()), before), 1e-6);
}

TEST_F(SplineWarpFollowVectorsTest, ACorrespondenceFollowDirtiesOncePerFrameBatchNotPerKey)
{
    ASSERT_EQ(_warp->addCorrespondence(_link, kCorrespondenceParam, kCorrespondenceParam), 0);
    const std::shared_ptr<CountingPoints> counting = std::make_shared<CountingPoints>(_warp->makeCorrespondenceFollowPoints(_link, 0));

    VectorFollowParams follow = params();
    follow.points.push_back(counting);
    UndoCommandPtr undo;
    const VectorFollowReport report = _warp->followVectors(follow, &undo);
    ASSERT_TRUE(report.error.empty()) << report.error;
    EXPECT_GT(counting->keysWritten, 1);
    EXPECT_GE(counting->batches, 1);
    EXPECT_LT(counting->batches, counting->keysWritten);
}

TEST_F(SplineWarpFollowVectorsTest, OneUndoRevertsTheCurvesAndTheCorrespondence)
{
    ASSERT_EQ(_warp->addCorrespondence(_link, kCorrespondenceParam, kCorrespondenceParam), 0);
    const FollowPoint sourceStart = positionAt(_source, 0, last());
    const FollowPoint destinationStart = positionAt(_destination, 0, last());

    VectorFollowParams follow = params();
    follow.items.push_back(_source);
    follow.items.push_back(_destination);
    follow.points.push_back(_warp->makeCorrespondenceFollowPoints(_link, 0));

    UndoCommandPtr undo;
    const VectorFollowReport report = _warp->followVectors(follow, &undo);
    ASSERT_TRUE(report.error.empty()) << report.error;
    ASSERT_EQ(report.shapes.size(), 3u);
    ASSERT_TRUE(bool(undo));
    settle();
    EXPECT_EQ(keyCount(_source), 1u);
    EXPECT_EQ(keyCount(_destination), 1u);
    EXPECT_GT(followedKeyTimes(_source).size(), 1u);
    EXPECT_GT(followedKeyTimes(_destination).size(), 1u);
    double followedSource = 0.;
    double followedDestination = 0.;
    ASSERT_TRUE(_link->getCorrespondence(0, last(), &followedSource, &followedDestination));
    EXPECT_TRUE(_link->getCorrespondences()[0].source.isAnimated());

    undo->undo();
    settle();
    EXPECT_TRUE(followLayerOf(_source) == 0);
    EXPECT_TRUE(followLayerOf(_destination) == 0);
    EXPECT_EQ(keyCount(_source), 1u);
    EXPECT_EQ(keyCount(_destination), 1u);
    EXPECT_DOUBLE_EQ(positionAt(_source, 0, last()).x, sourceStart.x);
    EXPECT_DOUBLE_EQ(positionAt(_source, 0, last()).y, sourceStart.y);
    EXPECT_DOUBLE_EQ(positionAt(_destination, 0, last()).x, destinationStart.x);
    EXPECT_DOUBLE_EQ(positionAt(_destination, 0, last()).y, destinationStart.y);
    const std::vector<SplineWarpCorrespondence> back = _link->getCorrespondences();
    ASSERT_EQ(back.size(), 1u);
    EXPECT_FALSE(back[0].source.isAnimated());
    EXPECT_FALSE(back[0].destination.isAnimated());
    expectTheLinkSurvives();

    undo->redo();
    settle();
    EXPECT_EQ(keyCount(_source), 1u);
    EXPECT_EQ(followedKeyTimes(_source).size(), (std::size_t)span() + 1);
    double redoneSource = 0.;
    double redoneDestination = 0.;
    ASSERT_TRUE(_link->getCorrespondence(0, last(), &redoneSource, &redoneDestination));
    EXPECT_DOUBLE_EQ(redoneSource, followedSource);
    EXPECT_DOUBLE_EQ(redoneDestination, followedDestination);
}

// Over the vectors VectorGenerator solves from the texture, so a follow keys what the solver reports.
class SplineWarpFollowSolvedVectorsTest
    : public SplineWarpFollowVectorsTest {
public:
    NodePtr makeVectors(const NodePtr& texture) override
    {
        NodePtr vectors = createOver(PLUGINID_NATRON_VECTORGENERATOR, PLUGIN_MAJOR_NATRON_VECTORGENERATOR, texture);
        // Medium solves at half resolution and undershoots this half-pixel motion.
        setKnob<KnobChoice>(vectors, kVectorGeneratorParamQuality, (int)eFlowQualityFine);

        return vectors;
    }

    // Each frame is a whole Fine solve, which takes seconds in a debug build.
    int span() const override
    {
        return 3;
    }
};

TEST_F(SplineWarpFollowSolvedVectorsTest, ACorrespondencePointFollowsAlongItsCurves)
{
    expectACorrespondencePointFollowsAlongItsCurves();
}

} // anonymous namespace

NATRON_NAMESPACE_EXIT
