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

#include <memory>
#include <string>

#include <QString>

#include <gtest/gtest.h>

#include "BaseTest.h"

#include "Engine/AppInstance.h"
#include "Engine/Bezier.h"
#include "Engine/BezierCP.h"
#include "Engine/ContentHasher.h"
#include "Engine/EffectInstance.h"
#include "Engine/KnobTypes.h"
#include "Engine/KnobValueOverride.h"
#include "Engine/Node.h"
#include "Engine/Project.h"
#include "Engine/RotoContext.h"
#include "Engine/RotoLayer.h"
#include "Engine/TimeLine.h"
#include "Engine/TrackMarker.h"
#include "Engine/TrackerContext.h"
#include "Engine/ViewIdx.h"

NATRON_NAMESPACE_USING

namespace {

// value + slope * time, hashed by its serial as an export's override is by its read pin. An
// additive one is an offset added to the point's own position.
class LineOverride
    : public KnobValueOverride {
public:
    LineOverride(double value,
                 double slope,
                 U64 serial,
                 bool additive)
        : _value(value)
        , _slope(slope)
        , _serial(serial)
        , _additive(additive)
    {
    }

    virtual bool valueAt(double time,
                         double* out) const OVERRIDE
    {
        *out = _value + _slope * time;

        return true;
    }

    virtual void appendContentHash(ContentHasher& h) const OVERRIDE
    {
        h.appendU64(_serial);
    }

    virtual bool isAdditive() const OVERRIDE
    {
        return _additive;
    }

private:
    double _value, _slope;
    U64 _serial;
    bool _additive;
};

KnobValueOverridePtr
line(double value,
     double slope = 0.,
     U64 serial = 1,
     bool additive = false)
{
    return std::make_shared<const LineOverride>(value, slope, serial, additive);
}

struct Pose {
    double x, y, lx, ly, rx, ry;
};

Pose
poseOf(const BezierCP& point,
       bool useGui,
       double time)
{
    Pose p;
    point.getPositionAtTime(useGui, time, ViewIdx(0), &p.x, &p.y);
    point.getLeftBezierPointAtTime(useGui, time, ViewIdx(0), &p.lx, &p.ly, false);
    point.getRightBezierPointAtTime(useGui, time, ViewIdx(0), &p.rx, &p.ry, false);

    return p;
}

void
expectPose(const Pose& expected,
           const Pose& actual,
           const std::string& what)
{
    EXPECT_DOUBLE_EQ(expected.x, actual.x) << what;
    EXPECT_DOUBLE_EQ(expected.y, actual.y) << what;
    EXPECT_DOUBLE_EQ(expected.lx, actual.lx) << what;
    EXPECT_DOUBLE_EQ(expected.ly, actual.ly) << what;
    EXPECT_DOUBLE_EQ(expected.rx, actual.rx) << what;
    EXPECT_DOUBLE_EQ(expected.ry, actual.ry) << what;
}

Pose
shifted(const Pose& p,
        double dx,
        double dy)
{
    Pose s = { p.x + dx, p.y + dy, p.lx + dx, p.ly + dy, p.rx + dx, p.ry + dy };

    return s;
}

} // anon namespace

class BezierPointOverride
    : public BaseTest {
protected:
    NodePtr _roto;
    RotoContextPtr _context;

    virtual void SetUp() OVERRIDE
    {
        BaseTest::SetUp();
        getApp()->getProject()->reset(false, true);
        getApp()->getTimeLine()->seekFrame(1, false, NULL, eTimelineChangeReasonOtherSeek);
    }

    virtual void TearDown() OVERRIDE
    {
        _context.reset();
        _roto.reset();
        getApp()->getProject()->reset(false, true);
        BaseTest::TearDown();
    }

    // A square keyed at frames 1 and 3, its first point moved by (5, -4) at frame 3.
    BezierPtr makeShape()
    {
        _roto = createNode(QString::fromUtf8(PLUGINID_NATRON_ROTO));
        if (!_roto) {
            return BezierPtr();
        }
        _context = _roto->getRotoContext();
        if (!_context) {
            return BezierPtr();
        }
        _context->setAutoKeyingEnabled(true);
        _context->setRippleEditEnabled(false);
        BezierPtr shape = _context->makeSquare(10., 30., 12., 1.);
        if (!shape) {
            return shape;
        }
        shape->setKeyframe(3.);
        shape->movePointByIndex(0, 3., 5., -4.);

        return shape;
    }
};

TEST_F(BezierPointOverride, OverridesBothSides)
{
    BezierPtr shape = makeShape();
    ASSERT_TRUE(bool(shape));
    BezierCPPtr point = shape->getControlPointAtIndex(0);
    BezierCPPtr feather = shape->getFeatherPointAtIndex(0);
    ASSERT_TRUE(point && feather);

    const Pose keyed1 = poseOf(*point, false, 1.);
    const Pose keyed3 = poseOf(*point, false, 3.);
    const Pose feather3 = poseOf(*feather, false, 3.);

    ASSERT_TRUE(shape->setPointOverride(0, false, 0, line(100., 10.)));
    EXPECT_TRUE(shape->hasPointOverrides());
    EXPECT_TRUE(bool(shape->getPointOverride(0, false, 0)));
    EXPECT_FALSE(bool(shape->getPointOverride(0, false, 1)));

    for (int gui = 0; gui < 2; ++gui) {
        const std::string side = gui ? "gui" : "render";
        const Pose driven = poseOf(*point, gui == 1, 3.);
        EXPECT_DOUBLE_EQ(130., driven.x) << side;
        EXPECT_DOUBLE_EQ(keyed3.y, driven.y) << side;
        const double dx = 130. - keyed3.x;
        EXPECT_DOUBLE_EQ(keyed3.lx + dx, driven.lx) << side;
        EXPECT_DOUBLE_EQ(keyed3.ly, driven.ly) << side;
        EXPECT_DOUBLE_EQ(keyed3.rx + dx, driven.rx) << side;
        EXPECT_DOUBLE_EQ(keyed3.ry, driven.ry) << side;
        EXPECT_DOUBLE_EQ(110., poseOf(*point, gui == 1, 1.).x) << side;
        EXPECT_DOUBLE_EQ(keyed1.y, poseOf(*point, gui == 1, 1.).y) << side;
        expectPose(shifted(feather3, dx, 0.), poseOf(*feather, gui == 1, 3.), "feather " + side);
    }

    ASSERT_TRUE(shape->setPointOverride(0, true, 1, line(-7.)));
    EXPECT_DOUBLE_EQ(-7., poseOf(*feather, false, 3.).y);
    EXPECT_DOUBLE_EQ(feather3.x + 130. - keyed3.x, poseOf(*feather, false, 3.).x);

    EXPECT_FALSE(shape->setPointOverride(4, false, 0, line(1.)));
    EXPECT_FALSE(shape->setPointOverride(0, false, 2, line(1.)));

    // A driven point wins over its track link, on the components it drives.
    NodePtr tracker = createNode(QString::fromUtf8(PLUGINID_NATRON_TRACKER));
    ASSERT_TRUE(tracker && tracker->getTrackerContext());
    TrackMarkerPtr marker = tracker->getTrackerContext()->createMarker();
    ASSERT_TRUE(bool(marker));
    for (int f = 1; f <= 3; ++f) {
        marker->getCenterKnob()->setValueAtTime(f, 50. + f, ViewSpec::all(), 0);
        marker->getCenterKnob()->setValueAtTime(f, 20. + 2. * f, ViewSpec::all(), 1);
    }
    ASSERT_TRUE(shape->setPointOverride(0, false, 0, line(100.)));
    shape->linkPointToTrack(0, marker, 1.);
    const double linkedY1 = poseOf(*point, false, 1.).y;
    const Pose linked3 = poseOf(*point, false, 3.);
    EXPECT_DOUBLE_EQ(100., linked3.x);
    EXPECT_DOUBLE_EQ(linkedY1 + 4., linked3.y);
}

TEST_F(BezierPointOverride, HashMoves)
{
    BezierPtr shape = makeShape();
    ASSERT_TRUE(bool(shape));

    const U64 keyed = shape->getContentHash();
    ASSERT_TRUE(shape->setPointOverride(1, false, 1, line(4., 0., 1)));
    const U64 driven = shape->getContentHash();
    EXPECT_NE(keyed, driven);

    // The same values under a new serial: the exporter cooked again.
    ASSERT_TRUE(shape->setPointOverride(1, false, 1, line(4., 0., 2)));
    const U64 recooked = shape->getContentHash();
    EXPECT_NE(driven, recooked);

    ASSERT_TRUE(shape->setPointOverride(1, false, 1, KnobValueOverridePtr()));
    EXPECT_EQ(keyed, shape->getContentHash());
}

TEST_F(BezierPointOverride, ClearRestoresKeys)
{
    BezierPtr shape = makeShape();
    ASSERT_TRUE(bool(shape));
    BezierCPPtr point = shape->getControlPointAtIndex(0);
    ASSERT_TRUE(bool(point));

    const Pose keyed1 = poseOf(*point, false, 1.);
    const Pose keyed3 = poseOf(*point, false, 3.);
    const int keys = shape->getKeyframesCount();

    ASSERT_TRUE(shape->setPointOverride(0, false, 0, line(-50.)));
    ASSERT_TRUE(shape->setPointOverride(0, false, 1, line(60.)));
    EXPECT_EQ(keys, shape->getKeyframesCount());

    // Undo and redo clone a saved copy back into the live shape; the slot stays driven.
    BezierPtr copy = std::make_shared<Bezier>(_context, "copy", RotoLayerPtr(), false);
    copy->clone(shape.get());
    EXPECT_FALSE(copy->hasPointOverrides());
    shape->clone(copy.get());
    point = shape->getControlPointAtIndex(0);
    ASSERT_TRUE(bool(point));
    EXPECT_DOUBLE_EQ(-50., poseOf(*point, false, 3.).x);
    EXPECT_DOUBLE_EQ(60., poseOf(*point, true, 3.).y);

    ASSERT_TRUE(shape->setPointOverride(0, false, 0, KnobValueOverridePtr()));
    ASSERT_TRUE(shape->setPointOverride(0, false, 1, KnobValueOverridePtr()));
    EXPECT_FALSE(shape->hasPointOverrides());
    for (int gui = 0; gui < 2; ++gui) {
        expectPose(keyed1, poseOf(*point, gui == 1, 1.), gui ? "gui at 1" : "render at 1");
        expectPose(keyed3, poseOf(*point, gui == 1, 3.), gui ? "gui at 3" : "render at 3");
    }
    EXPECT_EQ(keys, shape->getKeyframesCount());
}

TEST_F(BezierPointOverride, RenderDuringSwapConsistent)
{
    BezierPtr shape = makeShape();
    ASSERT_TRUE(bool(shape));
    BezierCPPtr point = shape->getControlPointAtIndex(2);
    ASSERT_TRUE(bool(point));

    const Pose keyed = poseOf(*point, false, 3.);
    const U64 keyedHash = shape->getContentHash();
    {
        RenderingFlagSetter rendering(_roto);
        ASSERT_TRUE(_roto->isNodeRendering());
        ASSERT_TRUE(shape->setPointOverride(2, false, 0, line(1.)));
        ASSERT_TRUE(shape->setPointOverride(2, false, 1, line(2.)));
        // The render reads what it started with.
        expectPose(keyed, poseOf(*point, false, 3.), "render during render");
        EXPECT_FALSE(point->hasPositionOverride(false));
        EXPECT_EQ(keyedHash, shape->getContentHash());
        const Pose shown = poseOf(*point, true, 3.);
        EXPECT_DOUBLE_EQ(1., shown.x);
        EXPECT_DOUBLE_EQ(2., shown.y);
    }
    ASSERT_FALSE(_roto->isNodeRendering());
    shape->dequeueGuiActions();

    const Pose written = poseOf(*point, false, 3.);
    EXPECT_DOUBLE_EQ(1., written.x);
    EXPECT_DOUBLE_EQ(2., written.y);
    EXPECT_NE(keyedHash, shape->getContentHash());
    expectPose(poseOf(*point, true, 3.), written, "sides after write-back");
}

TEST_F(BezierPointOverride, UndrivenFeatherFollowsPoint)
{
    BezierPtr shape = makeShape();
    ASSERT_TRUE(bool(shape));
    BezierCPPtr point = shape->getControlPointAtIndex(0);
    BezierCPPtr feather = shape->getFeatherPointAtIndex(0);
    ASSERT_TRUE(point && feather);
    // A feather offset from its point tells following apart from copying the point.
    shape->moveFeatherByIndex(0, 3., -6., 2.);

    const Pose point1 = poseOf(*point, false, 1.);
    const Pose point3 = poseOf(*point, false, 3.);
    const Pose feather1 = poseOf(*feather, false, 1.);
    const Pose feather3 = poseOf(*feather, false, 3.);
    const Pose other3 = poseOf(*shape->getFeatherPointAtIndex(1), false, 3.);
    const U64 keyedHash = shape->getContentHash();

    ASSERT_TRUE(shape->setPointOverride(0, false, 0, line(40., 2.)));
    ASSERT_TRUE(shape->setPointOverride(0, false, 1, line(-20., -1.)));
    EXPECT_FALSE(bool(shape->getPointOverride(0, true, 0)));
    EXPECT_FALSE(bool(shape->getPointOverride(0, true, 1)));
    EXPECT_FALSE(feather->hasPositionOverride(true));

    for (int gui = 0; gui < 2; ++gui) {
        const std::string side = gui ? "gui" : "render";
        expectPose(shifted(feather1, 42. - point1.x, -21. - point1.y), poseOf(*feather, gui == 1, 1.), "feather at 1 " + side);
        expectPose(shifted(feather3, 46. - point3.x, -23. - point3.y), poseOf(*feather, gui == 1, 3.), "feather at 3 " + side);
        expectPose(other3, poseOf(*shape->getFeatherPointAtIndex(1), gui == 1, 3.), "other feather " + side);
    }
    EXPECT_NE(keyedHash, shape->getContentHash());

    // Undo and redo clone new points into the shape; the new feather follows the new point.
    BezierPtr copy = std::make_shared<Bezier>(_context, "copy", RotoLayerPtr(), false);
    copy->clone(shape.get());
    shape->clone(copy.get());
    feather = shape->getFeatherPointAtIndex(0);
    ASSERT_TRUE(bool(feather));
    expectPose(shifted(feather3, 46. - point3.x, -23. - point3.y), poseOf(*feather, false, 3.), "feather after clone");
}

TEST_F(BezierPointOverride, DrivenFeatherOverridesFollow)
{
    BezierPtr shape = makeShape();
    ASSERT_TRUE(bool(shape));
    BezierCPPtr point = shape->getControlPointAtIndex(2);
    BezierCPPtr feather = shape->getFeatherPointAtIndex(2);
    ASSERT_TRUE(point && feather);

    const Pose point3 = poseOf(*point, false, 3.);
    const Pose feather3 = poseOf(*feather, false, 3.);

    ASSERT_TRUE(shape->setPointOverride(2, false, 0, line(500.)));
    ASSERT_TRUE(shape->setPointOverride(2, false, 1, line(600.)));
    ASSERT_TRUE(shape->setPointOverride(2, true, 0, line(7.)));
    ASSERT_TRUE(shape->setPointOverride(2, true, 1, line(-9.)));

    for (int gui = 0; gui < 2; ++gui) {
        expectPose(shifted(feather3, 7. - feather3.x, -9. - feather3.y), poseOf(*feather, gui == 1, 3.), gui ? "gui" : "render");
    }

    // Undriving the feather alone hands it back to the point it pairs with.
    ASSERT_TRUE(shape->setPointOverride(2, true, 0, KnobValueOverridePtr()));
    ASSERT_TRUE(shape->setPointOverride(2, true, 1, KnobValueOverridePtr()));
    expectPose(shifted(feather3, 500. - point3.x, 600. - point3.y), poseOf(*feather, false, 3.), "followed again");
}

TEST_F(BezierPointOverride, XOnlyDriveMovesFeatherX)
{
    BezierPtr shape = makeShape();
    ASSERT_TRUE(bool(shape));
    BezierCPPtr point = shape->getControlPointAtIndex(1);
    BezierCPPtr feather = shape->getFeatherPointAtIndex(1);
    ASSERT_TRUE(point && feather);

    const Pose point3 = poseOf(*point, false, 3.);
    const Pose feather3 = poseOf(*feather, false, 3.);

    ASSERT_TRUE(shape->setPointOverride(1, false, 0, line(-15.)));
    for (int gui = 0; gui < 2; ++gui) {
        expectPose(shifted(feather3, -15. - point3.x, 0.), poseOf(*feather, gui == 1, 3.), gui ? "gui" : "render");
    }

    // A y drive on the feather alone leaves its x following the point.
    ASSERT_TRUE(shape->setPointOverride(1, true, 1, line(33.)));
    expectPose(shifted(feather3, -15. - point3.x, 33. - feather3.y), poseOf(*feather, false, 3.), "feather y driven");
}

TEST_F(BezierPointOverride, ClearRestoresFeatherKeys)
{
    BezierPtr shape = makeShape();
    ASSERT_TRUE(bool(shape));
    BezierCPPtr feather = shape->getFeatherPointAtIndex(3);
    ASSERT_TRUE(bool(feather));

    const Pose feather1 = poseOf(*feather, false, 1.);
    const Pose feather3 = poseOf(*feather, false, 3.);
    const U64 keyedHash = shape->getContentHash();
    const int keys = shape->getKeyframesCount();

    ASSERT_TRUE(shape->setPointOverride(3, false, 0, line(80., 3.)));
    ASSERT_TRUE(shape->setPointOverride(3, false, 1, line(-80.)));
    EXPECT_NE(feather3.x, poseOf(*feather, false, 3.).x);

    shape->clearPointOverrides();
    EXPECT_FALSE(shape->hasPointOverrides());
    for (int gui = 0; gui < 2; ++gui) {
        expectPose(feather1, poseOf(*feather, gui == 1, 1.), gui ? "gui at 1" : "render at 1");
        expectPose(feather3, poseOf(*feather, gui == 1, 3.), gui ? "gui at 3" : "render at 3");
    }
    EXPECT_EQ(keyedHash, shape->getContentHash());
    EXPECT_EQ(keys, shape->getKeyframesCount());
}

TEST_F(BezierPointOverride, FollowingFeatherDuringRender)
{
    BezierPtr shape = makeShape();
    ASSERT_TRUE(bool(shape));
    BezierCPPtr point = shape->getControlPointAtIndex(2);
    BezierCPPtr feather = shape->getFeatherPointAtIndex(2);
    ASSERT_TRUE(point && feather);

    const Pose point3 = poseOf(*point, false, 3.);
    const Pose feather3 = poseOf(*feather, false, 3.);
    {
        RenderingFlagSetter rendering(_roto);
        ASSERT_TRUE(_roto->isNodeRendering());
        ASSERT_TRUE(shape->setPointOverride(2, false, 0, line(1.)));
        expectPose(feather3, poseOf(*feather, false, 3.), "render during render");
        expectPose(shifted(feather3, 1. - point3.x, 0.), poseOf(*feather, true, 3.), "gui during render");
    }
    ASSERT_FALSE(_roto->isNodeRendering());
    shape->dequeueGuiActions();
    expectPose(shifted(feather3, 1. - point3.x, 0.), poseOf(*feather, false, 3.), "render after write-back");
}

// The parameter is whether the overrides are additive.
class BezierPointOverrideMode
    : public BezierPointOverride,
      public ::testing::WithParamInterface<bool> {
};

TEST_P(BezierPointOverrideMode, PointAndFeatherLeaderCompose)
{
    const bool additive = GetParam();
    BezierPtr shape = makeShape();
    ASSERT_TRUE(bool(shape));
    BezierCPPtr point = shape->getControlPointAtIndex(0);
    BezierCPPtr feather = shape->getFeatherPointAtIndex(0);
    ASSERT_TRUE(point && feather);
    shape->moveFeatherByIndex(0, 3., -6., 2.);

    const double times[] = { 1., 2., 3. };
    Pose keyed[3], keyedFeather[3];
    for (int i = 0; i < 3; ++i) {
        keyed[i] = poseOf(*point, false, times[i]);
        keyedFeather[i] = poseOf(*feather, false, times[i]);
    }

    ASSERT_TRUE(shape->setPointOverride(0, false, 0, line(4., 1., 1, additive)));
    ASSERT_TRUE(shape->setPointOverride(0, false, 1, line(-2., 0., 1, additive)));
    for (int gui = 0; gui < 2; ++gui) {
        for (int i = 0; i < 3; ++i) {
            const std::string what = std::string(gui ? "gui" : "render") + " at " + std::to_string(times[i]);
            const double x = 4. + times[i];
            const double dx = additive ? x : x - keyed[i].x;
            const double dy = additive ? -2. : -2. - keyed[i].y;
            expectPose(shifted(keyed[i], dx, dy), poseOf(*point, gui == 1, times[i]), "point " + what);
            expectPose(shifted(keyedFeather[i], dx, dy), poseOf(*feather, gui == 1, times[i]), "feather " + what);
        }
    }

    // A driven feather axis takes its own override and still follows on the other axis.
    ASSERT_TRUE(shape->setPointOverride(0, true, 1, line(7., 0., 1, additive)));
    for (int i = 0; i < 3; ++i) {
        const Pose f = poseOf(*feather, false, times[i]);
        const double x = 4. + times[i];
        EXPECT_DOUBLE_EQ(keyedFeather[i].x + (additive ? x : x - keyed[i].x), f.x);
        EXPECT_DOUBLE_EQ(additive ? keyedFeather[i].y + 7. : 7., f.y);
    }

    ASSERT_TRUE(shape->setPointOverride(0, true, 1, KnobValueOverridePtr()));
    ASSERT_TRUE(shape->setPointOverride(0, false, 0, KnobValueOverridePtr()));
    ASSERT_TRUE(shape->setPointOverride(0, false, 1, KnobValueOverridePtr()));
    for (int i = 0; i < 3; ++i) {
        expectPose(keyed[i], poseOf(*point, false, times[i]), "cleared point");
        expectPose(keyedFeather[i], poseOf(*feather, false, times[i]), "cleared feather");
    }
}

INSTANTIATE_TEST_CASE_P(Modes, BezierPointOverrideMode, ::testing::Values(false, true));

TEST_F(BezierPointOverride, ModeMovesHash)
{
    BezierPtr shape = makeShape();
    ASSERT_TRUE(bool(shape));
    ASSERT_TRUE(shape->setPointOverride(1, false, 1, line(4., 0., 1)));
    const U64 replaced = shape->getContentHash();
    ASSERT_TRUE(shape->setPointOverride(1, false, 1, line(4., 0., 1, true)));
    EXPECT_NE(replaced, shape->getContentHash());
    ASSERT_TRUE(shape->setPointOverride(1, false, 1, line(4., 0., 1)));
    EXPECT_EQ(replaced, shape->getContentHash());
}

TEST_F(BezierPointOverride, AdditiveDragKeysOwnValue)
{
    BezierPtr shape = makeShape();
    ASSERT_TRUE(bool(shape));
    BezierCPPtr point = shape->getControlPointAtIndex(0);
    BezierCPPtr feather = shape->getFeatherPointAtIndex(0);
    ASSERT_TRUE(point && feather);
    const Pose keyed1 = poseOf(*point, false, 1.);
    const Pose keyed3 = poseOf(*point, false, 3.);
    const Pose keyedFeather3 = poseOf(*feather, false, 3.);

    ASSERT_TRUE(shape->setPointOverride(0, false, 0, line(4., 1., 1, true)));
    ASSERT_TRUE(shape->setPointOverride(0, false, 1, line(-2., 0., 1, true)));
    EXPECT_TRUE(point->hasPositionOverride(true));
    EXPECT_FALSE(point->hasReplacingPositionOverride(true));

    // Drag the composed point to (100, 50) at frame 3, where the layer adds (7, -2).
    const Pose composed3 = poseOf(*point, true, 3.);
    const Pose composedFeather3 = poseOf(*feather, true, 3.);
    const double dx = 100. - composed3.x;
    const double dy = 50. - composed3.y;
    shape->movePointByIndex(0, 3., dx, dy);
    // The feather moves along only where it sits on its point; either way it keeps its own keys.
    const bool featherMoved = poseOf(*feather, true, 3.).x != composedFeather3.x;
    for (int gui = 0; gui < 2; ++gui) {
        const Pose moved = poseOf(*point, gui == 1, 3.);
        EXPECT_DOUBLE_EQ(100., moved.x) << gui;
        EXPECT_DOUBLE_EQ(50., moved.y) << gui;
        expectPose(shifted(keyed1, 5., -2.), poseOf(*point, gui == 1, 1.), gui ? "gui at 1" : "render at 1");
    }

    ASSERT_TRUE(shape->setPointOverride(0, false, 0, KnobValueOverridePtr()));
    ASSERT_TRUE(shape->setPointOverride(0, false, 1, KnobValueOverridePtr()));
    for (int gui = 0; gui < 2; ++gui) {
        const Pose stored = poseOf(*point, gui == 1, 3.);
        EXPECT_DOUBLE_EQ(100. - 7., stored.x) << gui;
        EXPECT_DOUBLE_EQ(50. + 2., stored.y) << gui;
        expectPose(shifted(keyed3, dx, dy), stored, gui ? "gui stored" : "render stored");
        expectPose(featherMoved ? shifted(keyedFeather3, dx, dy) : keyedFeather3, poseOf(*feather, gui == 1, 3.), gui ? "gui feather" : "render feather");
        expectPose(keyed1, poseOf(*point, gui == 1, 1.), gui ? "gui untouched at 1" : "render untouched at 1");
    }
}

TEST_F(BezierPointOverride, ReplacingDriveStillLocks)
{
    BezierPtr shape = makeShape();
    ASSERT_TRUE(bool(shape));
    BezierCPPtr point = shape->getControlPointAtIndex(0);
    ASSERT_TRUE(bool(point));
    ASSERT_TRUE(shape->setPointOverride(0, false, 0, line(4.)));
    EXPECT_TRUE(point->hasReplacingPositionOverride(true));
    ASSERT_TRUE(shape->setPointOverride(0, false, 1, line(-2., 0., 1, true)));
    EXPECT_TRUE(point->hasReplacingPositionOverride(true));
    ASSERT_TRUE(shape->setPointOverride(0, false, 0, line(4., 0., 1, true)));
    EXPECT_FALSE(point->hasReplacingPositionOverride(true));
}
