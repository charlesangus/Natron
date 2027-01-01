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

#include <cstddef>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include <QCoreApplication>

#include "BaseTest.h"
#include "GeoRenderTestEffect.h"

#include "Engine/AppInstance.h"
#include "Engine/AppManager.h"
#include "Engine/CreateNodeArgs.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/NodeGroup.h"
#include "Engine/Nodes/Geometry/GeoTransform.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetCookContext.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetGeometry.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetNode.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetSampleSet.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetwork.h"
#include "Engine/Project.h"

NATRON_NAMESPACE_USING

namespace {
const double kTolerance = 1e-9;
} // namespace

class CurveNetGeometryTest
    : public BaseTest {
protected:
    virtual void SetUp() OVERRIDE
    {
        BaseTest::SetUp();
        getApp()->getProject()->reset(false, true);
        appPTR->clearAllCaches();
    }

    virtual void TearDown() OVERRIDE
    {
        appPTR->clearAllCaches();
        getApp()->getProject()->reset(false, true);
        BaseTest::TearDown();
    }

    NodePtr create(const std::string& pluginId,
                   const NodeCollectionPtr& collection,
                   const std::string& name)
    {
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

    // The test triangle, (0,0,0), (1,0,0) and (0,1,0), moved along x by 0, 1 and 2 at frames 1, 2 and 3.
    NodePtr createMovingTriangle()
    {
        const NodePtr triangle = create(kTestPluginIDGeoRenderTriangle, getApp()->getProject(), "Triangle");
        const NodePtr transform = create(PLUGINID_NATRON_GEOTRANSFORM, getApp()->getProject(), "Move");
        if (!triangle || !transform) {
            return NodePtr();
        }
        EXPECT_TRUE(transform->connectInput(triangle, 0));
        KnobDouble* const translate = dynamic_cast<KnobDouble*>(transform->getKnobByName(kGeoTransformParamTranslate).get());
        EXPECT_TRUE(translate != nullptr);
        if (!translate) {
            return NodePtr();
        }
        for (int frame = 1; frame <= 3; ++frame) {
            translate->setValueAtTime(frame, frame - 1., ViewSpec::all(), 0);
        }

        return transform;
    }

    // A Geometry node over frames 1 to 3, in a network of its own, reading source.
    NodePtr createReader(const std::string& source,
                         const std::string& group,
                         const std::string& attributes)
    {
        const NodePtr network = create(PLUGINID_NATRON_CURVENETWORK, getApp()->getProject(), "Net");
        if (!network) {
            return NodePtr();
        }
        const NodePtr reader = create(PLUGINID_CURVE_GEOMETRY, std::dynamic_pointer_cast<NodeCollection>(network->getEffectInstance()), "Reader");
        if (!effectOf(reader)) {
            return NodePtr();
        }
        KnobChoice* const range = dynamic_cast<KnobChoice*>(attribute(reader, kCurveNetNodeParamRange).get());
        KnobDouble* const start = dynamic_cast<KnobDouble*>(attribute(reader, kCurveNetNodeParamStart).get());
        KnobDouble* const end = dynamic_cast<KnobDouble*>(attribute(reader, kCurveNetNodeParamEnd).get());
        KnobString* const sourceKnob = dynamic_cast<KnobString*>(attribute(reader, kCurveNetGeometryParamSource).get());
        KnobString* const groupKnob = dynamic_cast<KnobString*>(attribute(reader, kCurveNetGeometryParamGroup).get());
        KnobString* const attributesKnob = dynamic_cast<KnobString*>(attribute(reader, kCurveNetGeometryParamAttributes).get());
        EXPECT_TRUE(range && start && end && sourceKnob && groupKnob && attributesKnob);
        if (!range || !start || !end || !sourceKnob || !groupKnob || !attributesKnob) {
            return NodePtr();
        }
        range->setValue((int)CurveNetRangeMode::Custom);
        start->setValue(1.);
        end->setValue(3.);
        groupKnob->setValue(group);
        attributesKnob->setValue(attributes);
        sourceKnob->setValue(source);
        pumpPosted();

        return reader;
    }

    static CurveNetGeometry* effectOf(const NodePtr& node)
    {
        return node ? dynamic_cast<CurveNetGeometry*>(node->getEffectInstance().get()) : nullptr;
    }

    static KnobIPtr attribute(const NodePtr& node,
                              const std::string& name)
    {
        return effectOf(node)->getAttributeKnob(name);
    }

    static void pumpPosted()
    {
        for (int i = 0; i < 20; ++i) {
            QCoreApplication::processEvents();
        }
    }

    static bool cook(const NodePtr& node,
                     CurveNetSampleSet* set,
                     std::vector<std::string>* warnings,
                     std::string* error)
    {
        CurveNetCookSettings settings;
        if (!effectOf(node)->resolveCookSettings(&settings, error)) {
            return false;
        }
        const CurveNetCookContext context(settings, {}, nullptr, nullptr, [warnings](const std::string& text) {
            warnings->push_back(text);
        });

        return effectOf(node)->cook(context, set, error);
    }

    static void expectSamples(const CurveNetSampleSet& set,
                              const std::string& name,
                              const std::vector<double>& expected)
    {
        const auto* const curve = set.find(name);
        ASSERT_TRUE(curve != nullptr) << name;
        const std::vector<double> samples = curve->samples();
        ASSERT_EQ(expected.size(), samples.size()) << name;
        for (std::size_t i = 0; i < expected.size(); ++i) {
            EXPECT_NEAR(expected[i], samples[i], kTolerance) << name << " sample " << i;
        }
    }
};

TEST_F(CurveNetGeometryTest, PointPositionsPerFrame)
{
    ASSERT_TRUE(bool(createMovingTriangle()));
    const NodePtr reader = createReader("Move", "", "P");
    ASSERT_TRUE(bool(reader));
    CurveNetSampleSet set;
    std::vector<std::string> warnings;
    std::string error;
    ASSERT_TRUE(cook(reader, &set, &warnings, &error)) << error;

    EXPECT_EQ((std::size_t)9, set.curveCount());
    expectSamples(set, "P_x_0", { 0., 1., 2. });
    expectSamples(set, "P_x_1", { 1., 2., 3. });
    expectSamples(set, "P_x_2", { 0., 1., 2. });
    expectSamples(set, "P_y_2", { 1., 1., 1. });
    expectSamples(set, "P_z_1", { 0., 0., 0. });
    EXPECT_TRUE(warnings.empty());
}

TEST_F(CurveNetGeometryTest, GroupSubset)
{
    ASSERT_TRUE(bool(createMovingTriangle()));
    const NodePtr reader = createReader("Move", "1-2", "P");
    ASSERT_TRUE(bool(reader));
    CurveNetSampleSet set;
    std::vector<std::string> warnings;
    std::string error;
    ASSERT_TRUE(cook(reader, &set, &warnings, &error)) << error;

    EXPECT_EQ((std::size_t)6, set.curveCount());
    EXPECT_TRUE(set.find("P_x_0") == nullptr);
    expectSamples(set, "P_x_1", { 1., 2., 3. });
    expectSamples(set, "P_y_2", { 1., 1., 1. });
    EXPECT_TRUE(warnings.empty());
}

TEST_F(CurveNetGeometryTest, MissingPointHoldsAndWarns)
{
    ASSERT_TRUE(bool(createMovingTriangle()));
    // Point 1 is at x = 3 at frame 3, so leaves the group there.
    const NodePtr reader = createReader("Move", "@P.x<2.5", "P");
    ASSERT_TRUE(bool(reader));
    CurveNetSampleSet set;
    std::vector<std::string> warnings;
    std::string error;
    ASSERT_TRUE(cook(reader, &set, &warnings, &error)) << error;

    expectSamples(set, "P_x_0", { 0., 1., 2. });
    expectSamples(set, "P_x_1", { 1., 2., 2. });
    expectSamples(set, "P_y_1", { 0., 0., 0. });
    expectSamples(set, "P_x_2", { 0., 1., 2. });
    ASSERT_EQ((std::size_t)1, warnings.size());
    EXPECT_NE(std::string::npos, warnings[0].find("Point 1")) << warnings[0];
}
