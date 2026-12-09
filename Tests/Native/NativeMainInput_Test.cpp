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

#include <string>
#include <vector>

#include <gtest/gtest.h>

#include <QString>

#include "BaseTest.h"

#include "Engine/AbortableRenderInfo.h"
#include "Engine/AppInstance.h"
#include "Engine/EffectInstance.h"
#include "Engine/GeoDetail.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Deep/DeepConstant.h"
#include "Engine/Nodes/Deep/DeepMerge.h"
#include "Engine/Nodes/Generator/CheckerBoard.h"
#include "Engine/Nodes/Generator/Constant.h"
#include "Engine/Nodes/Geometry/GeoAttribTransfer.h"
#include "Engine/Nodes/Geometry/GeoBoolean.h"
#include "Engine/Nodes/Geometry/GeoPrimitive.h"
#include "Engine/Nodes/Geometry/VDBCombine.h"
#include "Engine/Nodes/Metadata/MetadataCompare.h"
#include "Engine/Nodes/Metadata/MetadataCopy.h"
#include "Engine/Nodes/Particles/ParticleEmit.h"
#include "Engine/Nodes/Scene/USDCube.h"
#include "Engine/Nodes/Scene/USDReference.h"
#include "Engine/Nodes/Scene/USDSphere.h"
#include "Engine/Nodes/Transform/STMap.h"
#include "Engine/ParallelRenderArgs.h"
#include "Engine/RectI.h"
#include "Engine/RenderScale.h"
#include "Engine/TimeLine.h"
#include "Engine/ViewIdx.h"

NATRON_NAMESPACE_USING

namespace {
const double kTime = 1.;
} // namespace

// Nodes whose input 0 carries the stream they modify while another input's label would pick
// itself as the one passed through: disabled, each outputs input 0.
class NativeMainInputTest
    : public BaseTest {
protected:
    virtual void TearDown() OVERRIDE
    {
        for (auto it = _nodes.rbegin(); it != _nodes.rend(); ++it) {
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

    NodePtr primitive(GeoShapeEnum shape)
    {
        NodePtr node = add(PLUGINID_NATRON_GEOPRIMITIVE);

        if (node) {
            KnobChoicePtr type = std::dynamic_pointer_cast<KnobChoice>(node->getKnobByName(kGeoPrimitiveParamType));
            EXPECT_TRUE(type != NULL);
            if (type) {
                type->setValue((int)shape);
            }
        }

        return node;
    }

    U64 geometryHash(const NodePtr& node)
    {
        ParallelRenderArgsSetter frameRenderArgs(kTime,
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
                  node->getEffectInstance()->evaluateGeometry(EffectInstance::EvaluateGeometryArgs(kTime, ViewIdx(0), true), &detail, &error))
            << error;

        return detail ? detail->contentHash() : 0;
    }

    /**
     * @brief Connects mainStream to input mainInput of a new pluginID node and sideStream to the
     * other of inputs 0 and 1, disables it and checks that it passes mainStream through.
     * Returns the node.
     **/
    NodePtr expectDisabledPassesInputZero(const char* pluginID,
                                          const NodePtr& mainStream,
                                          const NodePtr& sideStream,
                                          int mainInput = 0)
    {
        NodePtr node = add(pluginID);
        EXPECT_TRUE(mainStream != NULL);
        EXPECT_TRUE(sideStream != NULL);
        if (!node || !mainStream || !sideStream) {
            return NodePtr();
        }
        const std::string what = pluginID;
        connectNodes(mainStream, node, mainInput, true);
        connectNodes(sideStream, node, 1 - mainInput, true);
        node->getDisabledKnob()->setValue(true);
        const EffectInstancePtr effect = node->getEffectInstance();

        EXPECT_EQ(mainInput, effect->getMainInput()) << what;
        EXPECT_EQ(mainInput, node->getPreferredInput()) << what;
        EXPECT_TRUE(node->getPreferredInputNode() == mainStream) << what;
        EXPECT_TRUE(effect->getNearestNonDisabled(kTime) == mainStream->getEffectInstance()) << what;
        double inputTime = 0.;
        ViewIdx inputView(0);
        int inputNb = -2;
        EXPECT_TRUE(effect->isIdentity_public(false, effect->getRenderHash(), kTime, RenderScale::identity, RectI(), ViewIdx(0), &inputTime, &inputView, &inputNb)) << what;
        EXPECT_EQ(mainInput, inputNb) << what;
        EXPECT_DOUBLE_EQ(kTime, inputTime) << what;

        return node;
    }

    // Disconnects mainStream from node: a disabled node without its main stream passes no input
    // rather than a side one, and a node created after a selected one takes it as its main stream.
    void expectNoPassThroughWithoutMain(const NodePtr& node,
                                        const NodePtr& mainStream,
                                        int mainInput = 0)
    {
        const std::string what = node->getPluginID();
        disconnectNodes(mainStream, node, true);
        EXPECT_EQ(-1, node->getPreferredInput()) << what;
        EXPECT_TRUE(node->getPreferredInputNode() == NULL) << what;
        EXPECT_EQ(mainInput, node->getPreferredInputForConnection()) << what;
    }

    void expectGeometryNode(const char* pluginID)
    {
        NodePtr mainStream = primitive(eGeoShapeCube);
        NodePtr sideStream = primitive(eGeoShapeSphere);
        NodePtr node = expectDisabledPassesInputZero(pluginID, mainStream, sideStream);
        ASSERT_TRUE(node != NULL);
        const U64 mainHash = geometryHash(mainStream);
        EXPECT_NE(mainHash, geometryHash(sideStream)) << pluginID;
        EXPECT_EQ(mainHash, geometryHash(node)) << pluginID;
        expectNoPassThroughWithoutMain(node, mainStream);
    }

    std::vector<NodePtr> _nodes;
};

TEST_F(NativeMainInputTest, ParticleEmitPassesTheParticles)
{
    expectGeometryNode(PLUGINID_NATRON_PARTICLEEMIT);
}

TEST_F(NativeMainInputTest, GeoAttribTransferPassesTheDestination)
{
    expectGeometryNode(PLUGINID_NATRON_GEOATTRIBTRANSFER);
}

TEST_F(NativeMainInputTest, GeoBooleanPassesA)
{
    expectGeometryNode(PLUGINID_NATRON_GEOBOOLEAN);
}

TEST_F(NativeMainInputTest, VDBCombinePassesA)
{
    expectGeometryNode(PLUGINID_NATRON_VDBCOMBINE);
}

TEST_F(NativeMainInputTest, MetadataComparePassesA)
{
    NodePtr mainStream = add(PLUGINID_NATRON_CONSTANT);
    NodePtr node = expectDisabledPassesInputZero(PLUGINID_NATRON_METADATACOMPARE, mainStream, add(PLUGINID_NATRON_CHECKERBOARD));
    ASSERT_TRUE(node != NULL);
    expectNoPassThroughWithoutMain(node, mainStream);
}

TEST_F(NativeMainInputTest, MetadataCopyPassesA)
{
    NodePtr mainStream = add(PLUGINID_NATRON_CONSTANT);
    NodePtr node = expectDisabledPassesInputZero(PLUGINID_NATRON_METADATACOPY, mainStream, add(PLUGINID_NATRON_CHECKERBOARD));
    ASSERT_TRUE(node != NULL);
    expectNoPassThroughWithoutMain(node, mainStream);
}

TEST_F(NativeMainInputTest, DeepMergePassesB)
{
    NodePtr mainStream = add(PLUGINID_NATRON_DEEPCONSTANT);
    NodePtr node = expectDisabledPassesInputZero(PLUGINID_NATRON_DEEPMERGE, mainStream, add(PLUGINID_NATRON_DEEPCONSTANT), 1);
    ASSERT_TRUE(node != NULL);
    expectNoPassThroughWithoutMain(node, mainStream, 1);
}

TEST_F(NativeMainInputTest, USDReferencePassesTheScene)
{
    NodePtr mainStream = add(PLUGINID_NATRON_USDCUBE);
    NodePtr node = expectDisabledPassesInputZero(PLUGINID_NATRON_USDREFERENCE, mainStream, add(PLUGINID_NATRON_USDSPHERE));
    ASSERT_TRUE(node != NULL);
    expectNoPassThroughWithoutMain(node, mainStream);
}

// A node that declares no main input keeps choosing by its labels: STMap passes its Source, not
// the UV map on input 0.
TEST_F(NativeMainInputTest, STMapKeepsPassingItsSource)
{
    NodePtr uv = add(PLUGINID_NATRON_CONSTANT);
    NodePtr source = add(PLUGINID_NATRON_CHECKERBOARD);
    NodePtr node = add(PLUGINID_NATRON_STMAP);
    ASSERT_TRUE(uv != NULL);
    ASSERT_TRUE(source != NULL);
    ASSERT_TRUE(node != NULL);
    connectNodes(uv, node, 0, true);
    connectNodes(source, node, 1, true);
    node->getDisabledKnob()->setValue(true);
    EXPECT_EQ(-1, node->getEffectInstance()->getMainInput());
    EXPECT_EQ(1, node->getPreferredInput());
    EXPECT_TRUE(node->getPreferredInputNode() == source);
}
