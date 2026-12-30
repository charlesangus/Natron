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

#include <array>
#include <chrono>
#include <string>
#include <thread>
#include <vector>

#include <gtest/gtest.h>

#include <QCoreApplication>
#include <QString>

#include "BaseTest.h"

#include "Engine/AbortableRenderInfo.h"
#include "Engine/AppInstance.h"
#include "Engine/AppManager.h"
#include "Engine/EffectInstance.h"
#include "Engine/Geo/GeoVDB.h"
#include "Engine/Geo/VolumeGuides.h"
#include "Engine/GeoDetail.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Geometry/GeoPrimitive.h"
#include "Engine/Nodes/Geometry/VDBFromPolygons.h"
#include "Engine/Nodes/Geometry/VolumeVisualize.h"
#include "Engine/ParallelRenderArgs.h"
#include "Engine/TimeLine.h"

NATRON_NAMESPACE_USING

namespace {

constexpr double kVoxel = 0.2;

class VolumeVisualizeRangeTest
    : public BaseTest {
protected:
    virtual void TearDown() OVERRIDE
    {
        for (auto it = _nodes.rbegin(); it != _nodes.rend(); ++it) {
            appPTR->removeAllCacheEntriesForHolder(it->get(), true);
            (*it)->destroyNode(false, false);
        }
        _nodes.clear();
        BaseTest::TearDown();
    }

    NodePtr add(const char* pluginID)
    {
        NodePtr node = createNode(QString::fromUtf8(pluginID));

        EXPECT_TRUE(node != NULL) << pluginID;
        if (node) {
            _nodes.push_back(node);
        }

        return node;
    }

    template <typename KnobT, typename T>
    static void set(const NodePtr& node,
                    const char* name,
                    T value,
                    int dimension = 0)
    {
        std::shared_ptr<KnobT> knob = std::dynamic_pointer_cast<KnobT>(node->getKnobByName(name));
        ASSERT_TRUE(knob != NULL) << name;
        knob->setValue(value, ViewSpec::all(), dimension);
    }

    static double rangeOf(const NodePtr& node,
                          int dimension)
    {
        KnobDoublePtr knob = std::dynamic_pointer_cast<KnobDouble>(node->getKnobByName(kVolumeVisualizeParamRange));
        EXPECT_TRUE(knob != NULL);

        return knob ? knob->getValue(dimension) : 0.;
    }

    static std::string messageOf(const NodePtr& node)
    {
        QString message;
        int type = 0;
        node->getPersistentMessage(&message, &type, false);

        return message.toStdString();
    }

    // A fog sphere of radius 1 around the origin, named density.
    NodePtr sphereVolume()
    {
        NodePtr sphere = add(PLUGINID_NATRON_GEOPRIMITIVE);
        NodePtr volume = add(PLUGINID_NATRON_VDBFROMPOLYGONS);
        if (!sphere || !volume) {
            return NodePtr();
        }
        set<KnobChoice>(sphere, kGeoPrimitiveParamType, (int)eGeoShapeSphere);
        set<KnobDouble>(sphere, kGeoPrimitiveParamSphereRadius, 1.);
        connectNodes(sphere, volume, 0, true);
        set<KnobBool>(volume, kVDBFromPolygonsParamFogVDB, true);
        set<KnobBool>(volume, kVDBFromPolygonsParamDistanceVDB, false);
        set<KnobDouble>(volume, kVDBFromPolygonsParamVoxelSize, kVoxel);

        return volume;
    }

    GeoDetailConstPtr detailAt(const NodePtr& node,
                               double time)
    {
        ParallelRenderArgsSetter frameRenderArgs(time,
                                                 ViewIdx(0),
                                                 true /*isRenderUserInteraction*/,
                                                 false /*isSequential*/,
                                                 AbortableRenderInfo::create(true, 0),
                                                 node,
                                                 0 /*textureIndex*/,
                                                 getApp()->getTimeLine().get(),
                                                 NodePtr(),
                                                 false /*isAnalysis*/,
                                                 false /*draftMode*/,
                                                 RenderStatsPtr());
        GeoDetailConstPtr detail;
        std::string error;
        EXPECT_EQ(EffectInstance::eRenderRoIRetCodeOk,
                  node->getEffectInstance()->evaluateGeometry(EffectInstance::EvaluateGeometryArgs(time, ViewIdx(0), false), &detail, &error))
            << error;
        EXPECT_TRUE(detail != NULL);

        return detail;
    }

    // Processes events until Range's low end leaves `from`, for up to a minute.
    static void waitForRangeToLeave(const NodePtr& node,
                                    double from)
    {
        const std::chrono::steady_clock::time_point start = std::chrono::steady_clock::now();
        while ((rangeOf(node, 0) == from) && (std::chrono::steady_clock::now() - start < std::chrono::seconds(60))) {
            QCoreApplication::processEvents();
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
    }

    // Processes events until a message naming Compute Range other than its progress shows, for up to a minute.
    static void waitForComputeRangeMessage(const NodePtr& node)
    {
        const std::chrono::steady_clock::time_point start = std::chrono::steady_clock::now();
        while (std::chrono::steady_clock::now() - start < std::chrono::seconds(60)) {
            const std::string message = messageOf(node);
            if ((message.find("Compute Range") != std::string::npos) && (message.find("computing") == std::string::npos)) {
                return;
            }
            QCoreApplication::processEvents();
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
    }

    std::vector<NodePtr> _nodes;
};

} // namespace

TEST_F(VolumeVisualizeRangeTest, ComputeRangeFillsRangeFromTheDrawnGrid)
{
    NodePtr volume = sphereVolume();
    NodePtr visualize = add(PLUGINID_NATRON_VOLUMEVISUALIZE);
    ASSERT_TRUE(volume && visualize);
    connectNodes(volume, visualize, 0, true);
    set<KnobDouble>(visualize, kVolumeVisualizeParamRange, -5., 0);
    set<KnobDouble>(visualize, kVolumeVisualizeParamRange, 7., 1);
    KnobButtonPtr compute = std::dynamic_pointer_cast<KnobButton>(visualize->getKnobByName(kVolumeVisualizeParamComputeRange));
    ASSERT_TRUE(compute != NULL);

    const double time = (double)getApp()->getTimeLine()->currentFrame();
    const GeoDetailConstPtr input = detailAt(volume, time);
    ASSERT_TRUE(input != NULL);
    const std::vector<VolumeGuideGrid> grids = volumeGuideGridsOf(*input, "*");
    ASSERT_FALSE(grids.empty());
    std::array<double, 2> expected = { 0., 0. };
    ASSERT_TRUE(geoVDBValueRange(*grids.front().grid, &expected));
    // The inside of a fog sphere is fully dense.
    EXPECT_NEAR(1., expected[1], 1e-6);

    (void)detailAt(visualize, time);
    (void)compute->trigger();
    waitForRangeToLeave(visualize, -5.);
    EXPECT_DOUBLE_EQ(expected[0], rangeOf(visualize, 0));
    EXPECT_DOUBLE_EQ(expected[1], rangeOf(visualize, 1));
    EXPECT_EQ(std::string::npos, messageOf(visualize).find("Compute Range")) << messageOf(visualize);
}

TEST_F(VolumeVisualizeRangeTest, AFrameTheNodeLastDrewElsewhereStillGetsItsRange)
{
    NodePtr volume = sphereVolume();
    NodePtr visualize = add(PLUGINID_NATRON_VOLUMEVISUALIZE);
    ASSERT_TRUE(volume && visualize);
    connectNodes(volume, visualize, 0, true);
    set<KnobDouble>(visualize, kVolumeVisualizeParamRange, -5., 0);
    set<KnobDouble>(visualize, kVolumeVisualizeParamRange, 7., 1);
    KnobButtonPtr compute = std::dynamic_pointer_cast<KnobButton>(visualize->getKnobByName(kVolumeVisualizeParamComputeRange));
    ASSERT_TRUE(compute != NULL);

    const double time = (double)getApp()->getTimeLine()->currentFrame();
    // Drawing the current frame and then another leaves the current one to the cache.
    (void)detailAt(visualize, time);
    (void)detailAt(visualize, time + 5.);
    (void)compute->trigger();
    waitForRangeToLeave(visualize, -5.);
    EXPECT_NEAR(1., rangeOf(visualize, 1), 1e-6);
    EXPECT_LT(rangeOf(visualize, 0), rangeOf(visualize, 1));
    EXPECT_EQ(std::string::npos, messageOf(visualize).find("Compute Range")) << messageOf(visualize);
}

TEST_F(VolumeVisualizeRangeTest, PressingWithNothingOnTheSourceKeepsRangeAndSaysWhy)
{
    NodePtr visualize = add(PLUGINID_NATRON_VOLUMEVISUALIZE);
    ASSERT_TRUE(visualize != NULL);
    set<KnobDouble>(visualize, kVolumeVisualizeParamRange, -5., 0);
    set<KnobDouble>(visualize, kVolumeVisualizeParamRange, 7., 1);
    KnobButtonPtr compute = std::dynamic_pointer_cast<KnobButton>(visualize->getKnobByName(kVolumeVisualizeParamComputeRange));
    ASSERT_TRUE(compute != NULL);

    (void)compute->trigger();
    EXPECT_EQ(-5., rangeOf(visualize, 0));
    EXPECT_EQ(7., rangeOf(visualize, 1));
    EXPECT_NE(std::string::npos, messageOf(visualize).find("found nothing on the Source input")) << messageOf(visualize);
}

TEST_F(VolumeVisualizeRangeTest, AGroupMatchingNoGridKeepsRangeAndSaysWhy)
{
    NodePtr volume = sphereVolume();
    NodePtr visualize = add(PLUGINID_NATRON_VOLUMEVISUALIZE);
    ASSERT_TRUE(volume && visualize);
    connectNodes(volume, visualize, 0, true);
    set<KnobString>(visualize, kVolumeVisualizeParamGroup, std::string("nothing"));
    KnobButtonPtr compute = std::dynamic_pointer_cast<KnobButton>(visualize->getKnobByName(kVolumeVisualizeParamComputeRange));
    ASSERT_TRUE(compute != NULL);

    (void)compute->trigger();
    waitForComputeRangeMessage(visualize);
    EXPECT_EQ(0., rangeOf(visualize, 0));
    EXPECT_EQ(1., rangeOf(visualize, 1));
    EXPECT_NE(std::string::npos, messageOf(visualize).find("no VDB primitive matching Group")) << messageOf(visualize);
}
