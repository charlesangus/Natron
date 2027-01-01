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

#include <list>
#include <string>
#include <utility>
#include <vector>

#include <gtest/gtest.h>

#include "BaseTest.h"

#include "Engine/AppInstance.h"
#include "Engine/CreateNodeArgs.h"
#include "Engine/EffectInstance.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/NodeGroup.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetKnobDrivers.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetWave.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetwork.h"
#include "Engine/Project.h"
#include "Engine/TrackMarker.h"
#include "Engine/TrackerContext.h"
#include "Engine/ViewIdx.h"

using NATRON_NAMESPACE::BaseTest;
using NATRON_NAMESPACE::CreateNodeArgs;
using NATRON_NAMESPACE::CurveNetKnobDrivers;
using NATRON_NAMESPACE::KnobDoublePtr;
using NATRON_NAMESPACE::KnobIPtr;
using NATRON_NAMESPACE::NodeCollection;
using NATRON_NAMESPACE::NodeCollectionPtr;
using NATRON_NAMESPACE::NodePtr;
using NATRON_NAMESPACE::TrackerContextPtr;
using NATRON_NAMESPACE::TrackMarkerPtr;
using NATRON_NAMESPACE::ViewSpec;

class Tracker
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
};

TEST_F(Tracker, DrivenTrackRefused)
{
    const NodePtr tracker = create(PLUGINID_NATRON_TRACKER, "Follow");
    const NodePtr net = create(PLUGINID_NATRON_CURVENETWORK, "Net");
    ASSERT_TRUE(tracker && net);
    const NodePtr driver = create(PLUGINID_CURVE_WAVE, "Driver", net);
    ASSERT_TRUE(bool(driver));
    const TrackerContextPtr context = tracker->getTrackerContext();
    ASSERT_TRUE(bool(context));
    const TrackMarkerPtr spot = context->createMarker();
    const TrackMarkerPtr loose = context->createMarker();
    ASSERT_TRUE(spot && loose);
    ASSERT_TRUE(spot->setScriptName("Spot"));
    ASSERT_TRUE(loose->setScriptName("Loose"));
    const KnobDoublePtr centre = spot->getCenterKnob();
    centre->setValueAtTime(1., 12., ViewSpec::all(), 0);

    const std::list<TrackMarkerPtr> both = { loose, spot };
    EXPECT_EQ("", context->getTrackingRefusal(both));

    CurveNetKnobDrivers* const drivers = getApp()->getCurveNetKnobDrivers();
    ASSERT_TRUE(drivers != nullptr);
    drivers->setDriven(driver, { { KnobIPtr(centre), 1 } });
    EXPECT_EQ("Cannot track Spot: " + driver->getFullyQualifiedName() + " drives its center.", context->getTrackingRefusal(both));
    EXPECT_EQ("", context->getTrackingRefusal({ loose }));

    // A refused job leaves the track's keys alone and does not start.
    context->trackMarkers(both, 1, 5, 1, nullptr);
    EXPECT_FALSE(context->isCurrentlyTracking());
    EXPECT_EQ(1, centre->getKeyFramesCount(ViewSpec(0), 0));
    EXPECT_EQ(12., centre->getValueAtTime(1., 0));

    drivers->setDriven(driver, {});
    EXPECT_EQ("", context->getTrackingRefusal(both));
}
