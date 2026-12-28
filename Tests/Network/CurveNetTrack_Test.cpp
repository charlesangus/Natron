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
#include <cstddef>
#include <functional>
#include <string>
#include <vector>

#include <QCoreApplication>
#include <QThread>

#include <gtest/gtest.h>

#include "BaseTest.h"

#include "Engine/AppInstance.h"
#include "Engine/CreateNodeArgs.h"
#include "Engine/EffectInstance.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/NodeGroup.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetExport.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetExports.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetNode.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetTrack.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetwork.h"
#include "Engine/Project.h"
#include "Engine/TrackMarker.h"
#include "Engine/TrackerContext.h"
#include "Engine/ViewIdx.h"

NATRON_NAMESPACE_USING

namespace {
const double kTolerance = 1e-9;
typedef std::vector<std::string> Names;
} // namespace

class CurveNetTrackTest
    : public BaseTest {
protected:
    virtual void SetUp() OVERRIDE
    {
        BaseTest::SetUp();
        getApp()->getProject()->reset(false, true);
        KnobInt* range = dynamic_cast<KnobInt*>(getApp()->getProject()->getKnobByName("frameRange").get());
        ASSERT_TRUE(range != nullptr);
        range->setValue(1, ViewSpec::all(), 0);
        range->setValue(10, ViewSpec::all(), 1);
        tracker = create(PLUGINID_NATRON_TRACKER, "Follow");
        ASSERT_TRUE(tracker && tracker->getTrackerContext());
        net = create(PLUGINID_NATRON_CURVENETWORK, "Net");
        ASSERT_TRUE(bool(net));
        reader = create(PLUGINID_CURVE_TRACK, "Reader", net);
        ASSERT_TRUE(reader && effectOf(reader));
        setRange(reader, 1., 10.);
    }

    virtual void TearDown() OVERRIDE
    {
        reader.reset();
        net.reset();
        tracker.reset();
        getApp()->getProject()->reset(false, true);
        BaseTest::TearDown();
    }

    NodePtr create(const std::string& pluginId,
                   const std::string& name,
                   const NodePtr& group = NodePtr())
    {
        const NodeCollectionPtr collection = group ? std::dynamic_pointer_cast<NodeCollection>(group->getEffectInstance()) : NodeCollectionPtr(getApp()->getProject());
        CreateNodeArgs args(pluginId, collection);
        args.setProperty<bool>(kCreateNodeArgsPropAutoConnect, false);
        args.setProperty<bool>(kCreateNodeArgsPropAddUndoRedoCommand, false);
        args.setProperty<bool>(kCreateNodeArgsPropSettingsOpened, false);
        args.setProperty<bool>(kCreateNodeArgsPropAllowNonUserCreatablePlugins, true);
        const NodePtr node = getApp()->createNode(args);
        EXPECT_TRUE(node != nullptr) << pluginId;
        if (node) {
            node->setScriptName(name);
        }

        return node;
    }

    // A track of Follow named name, its centre keyed at frames 1, 4 and 10 off a curved path.
    TrackMarkerPtr createTrack(const std::string& name)
    {
        const TrackMarkerPtr track = tracker->getTrackerContext()->createMarker();
        EXPECT_TRUE(bool(track));
        if (!track) {
            return track;
        }
        EXPECT_TRUE(track->setScriptName(name));
        const KnobDoublePtr centre = track->getCenterKnob();
        for (double frame : { 1., 4., 10. }) {
            centre->setValueAtTime(frame, 20. + 3. * frame + 0.25 * frame * frame, ViewSpec::all(), 0);
            centre->setValueAtTime(frame, 15. - frame, ViewSpec::all(), 1);
        }

        return track;
    }

    static CurveNetNode* effectOf(const NodePtr& node)
    {
        return node ? dynamic_cast<CurveNetNode*>(node->getEffectInstance().get()) : nullptr;
    }

    static void setText(const NodePtr& node,
                        const std::string& name,
                        const std::string& text)
    {
        KnobString* const knob = dynamic_cast<KnobString*>(effectOf(node)->getAttributeKnob(name).get());
        ASSERT_TRUE(knob != nullptr) << name;
        knob->setValue(text);
    }

    static void setToggle(const NodePtr& node,
                          const std::string& name,
                          bool on)
    {
        KnobBool* const knob = dynamic_cast<KnobBool*>(effectOf(node)->getAttributeKnob(name).get());
        ASSERT_TRUE(knob != nullptr) << name;
        knob->setValue(on);
    }

    static void setRange(const NodePtr& node,
                         double start,
                         double end)
    {
        KnobChoice* const range = dynamic_cast<KnobChoice*>(effectOf(node)->getAttributeKnob(kCurveNetNodeParamRange).get());
        KnobDouble* const first = dynamic_cast<KnobDouble*>(effectOf(node)->getAttributeKnob(kCurveNetNodeParamStart).get());
        KnobDouble* const last = dynamic_cast<KnobDouble*>(effectOf(node)->getAttributeKnob(kCurveNetNodeParamEnd).get());
        ASSERT_TRUE(range && first && last);
        range->setValue((int)CurveNetRangeMode::Custom);
        first->setValue(start);
        last->setValue(end);
    }

    static bool cook(const NodePtr& node,
                     CurveNetSampleSet* set,
                     std::string* error)
    {
        CurveNetCookSettings settings;
        if (!effectOf(node)->resolveCookSettings(&settings, error)) {
            return false;
        }

        return effectOf(node)->cook(CurveNetCookContext(settings), set, error);
    }

    static Names cookedNames(const NodePtr& node)
    {
        CurveNetSampleSet set;
        std::string error;
        EXPECT_TRUE(cook(node, &set, &error)) << error;
        Names names;
        for (std::size_t i = 0; i < set.curveCount(); ++i) {
            names.push_back(set.curve(i).name());
        }

        return names;
    }

    static std::string cookError(const NodePtr& node)
    {
        CurveNetSampleSet set;
        std::string error;
        cook(node, &set, &error);

        return error;
    }

    static std::vector<double> samplesOf(const CurveNetSampleSet& set,
                                         const std::string& name)
    {
        const auto* const curve = set.find(name);

        return curve ? curve->samples() : std::vector<double>();
    }

    // Runs the event loop until done() holds. The limit only ends a test that would hang.
    static bool pumpUntil(const std::function<bool()>& done)
    {
        const std::chrono::steady_clock::time_point limit = std::chrono::steady_clock::now() + std::chrono::seconds(60);
        while (!done()) {
            if (std::chrono::steady_clock::now() > limit) {
                return false;
            }
            QCoreApplication::processEvents();
            QThread::msleep(1);
        }

        return true;
    }

    static void pumpPosted()
    {
        for (int i = 0; i < 20; ++i) {
            QCoreApplication::processEvents();
        }
    }

    NodePtr tracker;
    NodePtr net;
    NodePtr reader;
};

TEST_F(CurveNetTrackTest, PositionIsCenterPlusOffset)
{
    const TrackMarkerPtr spot = createTrack("Spot");
    ASSERT_TRUE(bool(spot));
    const KnobDoublePtr offset = spot->getOffsetKnob();
    offset->setValue(2., ViewSpec::all(), 0);
    offset->setValue(-1.5, ViewSpec::all(), 1);
    const KnobDoublePtr error = spot->getErrorKnob();
    for (int frame = 1; frame <= 10; ++frame) {
        error->setValueAtTime(frame, 0.01 * frame, ViewSpec::all(), 0);
    }

    setText(reader, kCurveNetTrackParamSource, "Follow");
    EXPECT_EQ(Names({ "Spot_x", "Spot_y" }), cookedNames(reader));

    CurveNetSampleSet set;
    std::string message;
    ASSERT_TRUE(cook(reader, &set, &message)) << message;
    const std::vector<double> xs = samplesOf(set, "Spot_x");
    const std::vector<double> ys = samplesOf(set, "Spot_y");
    ASSERT_EQ(10u, xs.size());
    ASSERT_EQ(10u, ys.size());
    const KnobDoublePtr centre = spot->getCenterKnob();
    for (int frame = 1; frame <= 10; ++frame) {
        EXPECT_NEAR(centre->getValueAtTime(frame, 0) + 2., xs[frame - 1], kTolerance) << frame;
        EXPECT_NEAR(centre->getValueAtTime(frame, 1) - 1.5, ys[frame - 1], kTolerance) << frame;
    }

    setToggle(reader, kCurveNetTrackParamError, true);
    setToggle(reader, kCurveNetTrackParamPattern, true);
    EXPECT_EQ(Names({ "Spot_x", "Spot_y", "Spot_error",
                      "Spot_patternTopLeft_x", "Spot_patternTopLeft_y", "Spot_patternTopRight_x", "Spot_patternTopRight_y",
                      "Spot_patternBtmRight_x", "Spot_patternBtmRight_y", "Spot_patternBtmLeft_x", "Spot_patternBtmLeft_y" }),
              cookedNames(reader));
    set = CurveNetSampleSet();
    ASSERT_TRUE(cook(reader, &set, &message)) << message;
    const std::vector<double> errors = samplesOf(set, "Spot_error");
    const std::vector<double> cornerX = samplesOf(set, "Spot_patternBtmRight_x");
    const std::vector<double> cornerY = samplesOf(set, "Spot_patternBtmRight_y");
    ASSERT_EQ(10u, errors.size());
    ASSERT_EQ(10u, cornerX.size());
    ASSERT_EQ(10u, cornerY.size());
    const KnobDoublePtr corner = spot->getPatternBtmRightKnob();
    for (int frame = 1; frame <= 10; ++frame) {
        EXPECT_NEAR(0.01 * frame, errors[frame - 1], kTolerance) << frame;
        EXPECT_NEAR(corner->getValueAtTime(frame, 0) + centre->getValueAtTime(frame, 0) + 2., cornerX[frame - 1], kTolerance) << frame;
        EXPECT_NEAR(corner->getValueAtTime(frame, 1) + centre->getValueAtTime(frame, 1) - 1.5, cornerY[frame - 1], kTolerance) << frame;
    }

    // An edit of the track moves the reader's hash.
    reader->refreshHashNow();
    const U64 hash = reader->getContentHash();
    centre->setValueAtTime(4., 99., ViewSpec::all(), 0);
    pumpPosted();
    reader->refreshHashNow();
    EXPECT_NE(hash, reader->getContentHash());
}

TEST_F(CurveNetTrackTest, RoundTripExact)
{
    const TrackMarkerPtr spot = createTrack("Spot");
    const TrackMarkerPtr dest = tracker->getTrackerContext()->createMarker();
    ASSERT_TRUE(spot && dest);
    ASSERT_TRUE(dest->setScriptName("Dest"));
    spot->getOffsetKnob()->setValue(0.75, ViewSpec::all(), 0);
    const NodePtr exporter = create(PLUGINID_CURVE_EXPORT, "Exporter", net);
    ASSERT_TRUE(bool(exporter));
    ASSERT_TRUE(exporter->connectInput(reader, 0));

    setText(reader, kCurveNetTrackParamSource, "Follow");
    setText(reader, kCurveNetTrackParamTracks, "Spot");
    KnobChoice* const match = dynamic_cast<KnobChoice*>(exporter->getKnobByName(kCurveNetExportParamMatch).get());
    KnobString* const targets = dynamic_cast<KnobString*>(exporter->getKnobByName(kCurveNetExportParamTargets).get());
    ASSERT_TRUE(match && targets);
    match->setValue((int)CurveNetExportMatch::InOrder);
    targets->setValue("Follow.Dest.centerPoint");

    const KnobDoublePtr from = spot->getCenterKnob();
    const KnobDoublePtr to = dest->getCenterKnob();
    ASSERT_TRUE(pumpUntil([&]() { return to->getValueAtTime(10., 0) == from->getValueAtTime(10., 0) + 0.75; }));
    EXPECT_TRUE(getApp()->getCurveNetExports()->getMessage(exporter).empty()) << getApp()->getCurveNetExports()->getMessage(exporter);
    // Driving one track of the Tracker does not refuse reading another.
    EXPECT_EQ("", cookError(reader));
    for (int frame = 1; frame <= 10; ++frame) {
        EXPECT_NEAR(from->getValueAtTime(frame, 0) + 0.75, to->getValueAtTime(frame, 0), kTolerance) << frame;
        EXPECT_NEAR(from->getValueAtTime(frame, 1), to->getValueAtTime(frame, 1), kTolerance) << frame;
    }

    // Reading the driven track as well closes a cycle.
    setText(reader, kCurveNetTrackParamTracks, "*");
    pumpPosted();
    const std::string error = cookError(reader);
    EXPECT_NE(std::string::npos, error.find("Dest.centerPoint")) << error;
    EXPECT_NE(std::string::npos, error.find("is driven by this network, which reads the tracks of Follow")) << error;
}

TEST_F(CurveNetTrackTest, ReadsExportedTrackAtEveryFrame)
{
    const TrackMarkerPtr spot = createTrack("Spot");
    const TrackMarkerPtr dest = tracker->getTrackerContext()->createMarker();
    ASSERT_TRUE(spot && dest);
    ASSERT_TRUE(dest->setScriptName("Dest"));
    const NodePtr exporter = create(PLUGINID_CURVE_EXPORT, "Exporter", net);
    ASSERT_TRUE(bool(exporter));
    ASSERT_TRUE(exporter->connectInput(reader, 0));
    setText(reader, kCurveNetTrackParamSource, "Follow");
    setText(reader, kCurveNetTrackParamTracks, "Spot");
    KnobChoice* const match = dynamic_cast<KnobChoice*>(exporter->getKnobByName(kCurveNetExportParamMatch).get());
    KnobString* const targets = dynamic_cast<KnobString*>(exporter->getKnobByName(kCurveNetExportParamTargets).get());
    ASSERT_TRUE(match && targets);
    match->setValue((int)CurveNetExportMatch::InOrder);
    targets->setValue("Follow.Dest.centerPoint");

    const KnobDoublePtr from = spot->getCenterKnob();
    const KnobDoublePtr to = dest->getCenterKnob();
    ASSERT_TRUE(pumpUntil([&]() { return to->getValueAtTime(10., 0) == from->getValueAtTime(10., 0); }));
    ASSERT_FALSE(to->isAnimated(0, ViewIdx(0)));

    const NodePtr back = create(PLUGINID_NATRON_CURVENETWORK, "Back");
    ASSERT_TRUE(bool(back));
    const NodePtr again = create(PLUGINID_CURVE_TRACK, "Again", back);
    ASSERT_TRUE(again && effectOf(again));
    setRange(again, 1., 10.);
    setText(again, kCurveNetTrackParamSource, "Follow");
    setText(again, kCurveNetTrackParamTracks, "Dest");
    pumpPosted();

    CurveNetSampleSet set;
    std::string message;
    ASSERT_TRUE(cook(again, &set, &message)) << message;
    const std::vector<double> xs = samplesOf(set, "Dest_x");
    const std::vector<double> ys = samplesOf(set, "Dest_y");
    ASSERT_EQ(10u, xs.size());
    ASSERT_EQ(10u, ys.size());
    for (int frame = 1; frame <= 10; ++frame) {
        EXPECT_NEAR(from->getValueAtTime(frame, 0), xs[frame - 1], kTolerance) << frame;
        EXPECT_NEAR(from->getValueAtTime(frame, 1), ys[frame - 1], kTolerance) << frame;
    }
}

TEST_F(CurveNetTrackTest, DisabledTrackSkipped)
{
    const TrackMarkerPtr spot = createTrack("Spot");
    const TrackMarkerPtr off = createTrack("Off");
    ASSERT_TRUE(spot && off);
    setText(reader, kCurveNetTrackParamSource, "Follow");
    EXPECT_EQ(Names({ "Spot_x", "Spot_y", "Off_x", "Off_y" }), cookedNames(reader));

    off->getEnabledKnob()->setValue(false);
    pumpPosted();
    EXPECT_EQ(Names({ "Spot_x", "Spot_y" }), cookedNames(reader));

    // Enabled at one frame of the range is enough to keep its curves.
    off->getEnabledKnob()->setValueAtTime(1., false, ViewSpec::all(), 0);
    off->getEnabledKnob()->setValueAtTime(5., true, ViewSpec::all(), 0);
    off->getEnabledKnob()->setValueAtTime(6., false, ViewSpec::all(), 0);
    pumpPosted();
    EXPECT_EQ(Names({ "Spot_x", "Spot_y", "Off_x", "Off_y" }), cookedNames(reader));

    setRange(reader, 7., 10.);
    EXPECT_EQ(Names({ "Spot_x", "Spot_y" }), cookedNames(reader));
}
