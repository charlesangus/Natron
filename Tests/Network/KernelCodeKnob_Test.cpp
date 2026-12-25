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

#include <gtest/gtest.h>

#include <QString>

#include "BaseTest.h"
#include "Scene/ShaderManifestTestUtils.h"

#include "Engine/AppInstance.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/NodeGroup.h"
#include "Engine/Nodes/Geometry/GeoKernelGraph.h"
#include "Engine/Nodes/Geometry/GeoWrangle.h"
#include "Engine/Nodes/Geometry/VolumeWrangle.h"
#include "Engine/Nodes/Network/Kernel/KernelStructureNodes.h"
#include "Engine/Nodes/Network/NetworkNode.h"
#include "Engine/Nodes/Particles/ParticleKernelGraph.h"
#include "Engine/Nodes/Particles/ParticleWrangle.h"
#include "Engine/Project.h"

NATRON_NAMESPACE_USING

class KernelCodeKnobTest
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
                   const NodeCollectionPtr& collection)
    {
        NodePtr node = createShaderNode(getApp(), pluginId, collection);
        EXPECT_TRUE(node != nullptr) << pluginId;

        return node;
    }

    static void expectKernelCode(const NodePtr& node,
                                 const char* knobName,
                                 const std::string& context)
    {
        ASSERT_TRUE(node != nullptr);
        const NetworkNode* network = dynamic_cast<const NetworkNode*>(node->getEffectInstance().get());
        const KnobIPtr found = network ? network->getAttributeKnob(knobName) : KnobIPtr();
        const KnobStringPtr knob = std::dynamic_pointer_cast<KnobString>(found ? found : node->getKnobByName(knobName));
        ASSERT_TRUE(knob != nullptr) << knobName;
        EXPECT_TRUE(knob->isKernelCode()) << knobName;
        EXPECT_TRUE(knob->isMultiLine()) << knobName;
        EXPECT_EQ(knob->getKernelContext(), context) << knobName;
    }
};

TEST_F(KernelCodeKnobTest, GeoWrangleSnippetIsGeometryKernelCode)
{
    expectKernelCode(create(PLUGINID_NATRON_GEOWRANGLE, getApp()->getProject()), kGeoWrangleParamSnippet, "geometry");
}

TEST_F(KernelCodeKnobTest, ParticleWrangleSnippetIsParticleKernelCode)
{
    expectKernelCode(create(PLUGINID_NATRON_PARTICLEWRANGLE, getApp()->getProject()), kGeoWrangleParamSnippet, "particles");
}

TEST_F(KernelCodeKnobTest, VolumeWrangleSnippetIsVolumeKernelCode)
{
    expectKernelCode(create(PLUGINID_NATRON_VOLUMEWRANGLE, getApp()->getProject()), kVolumeWrangleParamSnippet, "volume");
}

TEST_F(KernelCodeKnobTest, GeoKernelGraphGeneratedCodeIsGeometryKernelCode)
{
    expectKernelCode(create(PLUGINID_NATRON_GEOKERNELGRAPH, getApp()->getProject()), kGeoKernelGraphParamGeneratedCode, "geometry");
}

TEST_F(KernelCodeKnobTest, ParticleKernelGraphGeneratedCodeIsParticleKernelCode)
{
    expectKernelCode(create(PLUGINID_NATRON_PARTICLEKERNELGRAPH, getApp()->getProject()), kGeoKernelGraphParamGeneratedCode, "particles");
}

TEST_F(KernelCodeKnobTest, CodeNodeTakesTheContextOfItsGraph)
{
    const NodePtr geoGraph = create(PLUGINID_NATRON_GEOKERNELGRAPH, getApp()->getProject());
    ASSERT_TRUE(geoGraph != nullptr);
    expectKernelCode(create(PLUGINID_KERNEL_CODE, std::dynamic_pointer_cast<NodeGroup>(geoGraph->getEffectInstance())),
                     kKernelCodeParamCode, "geometry");

    const NodePtr particleGraph = create(PLUGINID_NATRON_PARTICLEKERNELGRAPH, getApp()->getProject());
    ASSERT_TRUE(particleGraph != nullptr);
    expectKernelCode(create(PLUGINID_KERNEL_CODE, std::dynamic_pointer_cast<NodeGroup>(particleGraph->getEffectInstance())),
                     kKernelCodeParamCode, "particles");
}
