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
#include <memory>
#include <string>
#include <thread>
#include <vector>

#include <gtest/gtest.h>

#include <QString>

#include "BaseTest.h"
#include "CacheMemoryPressureGuard.h"
#include "Scene/ShaderManifestTestUtils.h"

#include "Engine/AbortableRenderInfo.h"
#include "Engine/AppInstance.h"
#include "Engine/AppManager.h"
#include "Engine/EffectInstance.h"
#include "Engine/Geo/GeoKernelBinding.h"
#include "Engine/GeoDetail.h"
#include "Engine/Kernel/KernelDiagnostics.h"
#include "Engine/Kernel/KernelParser.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/NodeGroup.h"
#include "Engine/Nodes/Geometry/GeoKernelGraph.h"
#include "Engine/Nodes/Geometry/GeoPrimitive.h"
#include "Engine/Nodes/Geometry/GeoWrangle.h"
#include "Engine/Nodes/Geometry/VolumeWrangle.h"
#include "Engine/Nodes/Network/Kernel/KernelStructureNodes.h"
#include "Engine/Nodes/Particles/ParticleKernelGraph.h"
#include "Engine/Nodes/Particles/ParticleWrangle.h"
#include "Engine/ParallelRenderArgs.h"
#include "Engine/TimeLine.h"
#include "Engine/ViewIdx.h"

NATRON_NAMESPACE_USING

class KernelDiagnosticsTest
    : public BaseTest {
protected:
    DisableUnreachableRAMPurging _noPurging;

    virtual void SetUp() OVERRIDE
    {
        BaseTest::SetUp();
        _cube = createNode(QString::fromUtf8(PLUGINID_NATRON_GEOPRIMITIVE));
        ASSERT_TRUE(_cube != NULL);
        KnobChoicePtr type = std::dynamic_pointer_cast<KnobChoice>(_cube->getKnobByName(kGeoPrimitiveParamType));
        ASSERT_TRUE(type != NULL);
        type->setValue((int)eGeoShapeCube);
        _nodes.push_back(_cube);
    }

    virtual void TearDown() OVERRIDE
    {
        for (auto it = _nodes.rbegin(); it != _nodes.rend(); ++it) {
            appPTR->removeAllCacheEntriesForHolder(it->get(), true);
            (*it)->destroyNode(false, false);
        }
        _nodes.clear();
        _cube.reset();
        BaseTest::TearDown();
    }

    // A node of pluginID reading the cube, its snippet knob set to snippet.
    NodePtr wrangle(const char* pluginID,
                    const char* snippetKnob,
                    const std::string& snippet)
    {
        NodePtr node = createNode(QString::fromUtf8(pluginID));
        EXPECT_TRUE(node != NULL) << pluginID;
        if (!node) {
            return node;
        }
        _nodes.push_back(node);
        connectNodes(_cube, node, 0, true);
        setString(node, snippetKnob, snippet);

        return node;
    }

    // A Code node inside a new kernel graph of graphID.
    NodePtr codeNodeIn(const char* graphID)
    {
        NodePtr graph = createShaderNode(getApp(), graphID, getApp()->getProject());
        EXPECT_TRUE(graph != nullptr) << graphID;
        if (!graph) {
            return graph;
        }
        _nodes.push_back(graph);
        NodePtr code = createShaderNode(getApp(), PLUGINID_KERNEL_CODE, std::dynamic_pointer_cast<NodeGroup>(graph->getEffectInstance()));
        EXPECT_TRUE(code != nullptr);

        return code;
    }

    static void setString(const NodePtr& node,
                          const char* name,
                          const std::string& value)
    {
        KnobStringPtr knob = std::dynamic_pointer_cast<KnobString>(node->getKnobByName(name));
        ASSERT_TRUE(knob != NULL) << name;
        knob->setValue(value);
    }

    static std::string stringOf(const NodePtr& node,
                                const char* name)
    {
        KnobStringPtr knob = std::dynamic_pointer_cast<KnobString>(node->getKnobByName(name));

        return knob ? knob->getValue() : std::string();
    }

    static const KernelSourceDiagnoser* diagnoserOf(const NodePtr& node)
    {
        return node ? dynamic_cast<const KernelSourceDiagnoser*>(node->getEffectInstance().get()) : nullptr;
    }

    EffectInstance::RenderRoIRetCode pull(const NodePtr& node,
                                          double time,
                                          GeoDetailConstPtr* detail,
                                          std::string* error)
    {
        AbortableRenderInfoPtr abortInfo = AbortableRenderInfo::create(true, 0);
        ParallelRenderArgsSetter frameRenderArgs(time,
                                                 ViewIdx(0),
                                                 true /*isRenderUserInteraction*/,
                                                 false /*isSequential*/,
                                                 abortInfo,
                                                 node,
                                                 0 /*textureIndex*/,
                                                 getApp()->getTimeLine().get(),
                                                 NodePtr(),
                                                 false /*isAnalysis*/,
                                                 false /*draftMode*/,
                                                 RenderStatsPtr());

        return node->getEffectInstance()->evaluateGeometry(EffectInstance::EvaluateGeometryArgs(time, ViewIdx(0)), detail, error);
    }

    // Cooks node over frames on another thread while diagnosing broken and clean on this one;
    // every diagnosis must give the same answer as the first.
    void diagnoseWhileCooking(const NodePtr& node,
                              const std::string& broken,
                              const std::string& clean)
    {
        const KernelSourceDiagnoser* diagnoser = diagnoserOf(node);
        ASSERT_TRUE(diagnoser != nullptr);
        KernelCompileError expected;
        ASSERT_FALSE(diagnoser->diagnoseKernelSource(broken, expected));

        std::atomic<bool> done { false };
        std::atomic<int> cooked { 0 };
        std::thread cook([&]() {
            for (int frame = 1; frame <= 30; ++frame) {
                GeoDetailConstPtr detail;
                std::string error;
                (void)pull(node, (double)frame, &detail, &error);
                cooked.fetch_add(1);
            }
            done = true;
        });
        int rounds = 0;
        int wrong = 0;
        while (!done.load() || (rounds == 0)) {
            KernelCompileError error;
            if (diagnoser->diagnoseKernelSource(broken, error) || (error.line != expected.line) || (error.column != expected.column)) {
                ++wrong;
            }
            KernelCompileError none;
            if (!diagnoser->diagnoseKernelSource(clean, none)) {
                ++wrong;
            }
            ++rounds;
        }
        cook.join();
        EXPECT_EQ(30, cooked.load());
        EXPECT_EQ(0, wrong) << "of " << rounds << " rounds";
    }

    NodePtr _cube;
    std::vector<NodePtr> _nodes;
};

TEST_F(KernelDiagnosticsTest, GeoWrangleReportsTheParserError)
{
    const std::string broken = "@P += ;";
    NodePtr node = wrangle(PLUGINID_NATRON_GEOWRANGLE, kGeoWrangleParamSnippet, "@P.y += 1;");
    const KernelSourceDiagnoser* diagnoser = diagnoserOf(node);
    ASSERT_TRUE(diagnoser != nullptr);

    KernelCompileError error;
    EXPECT_FALSE(diagnoser->diagnoseKernelSource(broken, error));
    EXPECT_EQ(1, error.line);
    EXPECT_EQ(7, error.column) << error.message;
    EXPECT_FALSE(error.message.empty());

    const GeoKernelBinding binding(eGeoAttribClassPoint);
    KernelProgram program;
    KernelCompileError direct;
    ASSERT_FALSE(kernelCompile(broken, binding, program, direct));
    EXPECT_EQ(direct.line, error.line);
    EXPECT_EQ(direct.column, error.column);
    EXPECT_EQ(direct.message, error.message);
}

TEST_F(KernelDiagnosticsTest, GeoWrangleCountsLinesOfTheSource)
{
    NodePtr node = wrangle(PLUGINID_NATRON_GEOWRANGLE, kGeoWrangleParamSnippet, "");
    const KernelSourceDiagnoser* diagnoser = diagnoserOf(node);
    ASSERT_TRUE(diagnoser != nullptr);

    KernelCompileError error;
    EXPECT_FALSE(diagnoser->diagnoseKernelSource("@P.y += 1;\n@P += ;", error));
    EXPECT_EQ(2, error.line);
    EXPECT_EQ(7, error.column) << error.message;
}

TEST_F(KernelDiagnosticsTest, GeoWrangleCleanSnippetsPass)
{
    NodePtr node = wrangle(PLUGINID_NATRON_GEOWRANGLE, kGeoWrangleParamSnippet, "");
    const KernelSourceDiagnoser* diagnoser = diagnoserOf(node);
    ASSERT_TRUE(diagnoser != nullptr);

    KernelCompileError error;
    EXPECT_TRUE(diagnoser->diagnoseKernelSource("@P.y += 1;", error)) << error.line << ":" << error.column << " " << error.message;
    // An attribute the input lacks is created on write.
    EXPECT_TRUE(diagnoser->diagnoseKernelSource("f@brandNew = @P.x;", error)) << error.line << ":" << error.column << " " << error.message;
    EXPECT_TRUE(diagnoser->diagnoseKernelSource("", error)) << error.message;
}

TEST_F(KernelDiagnosticsTest, DiagnosingLeavesTheSnippetAlone)
{
    NodePtr node = wrangle(PLUGINID_NATRON_GEOWRANGLE, kGeoWrangleParamSnippet, "@P.y += 1;");
    const KernelSourceDiagnoser* diagnoser = diagnoserOf(node);
    ASSERT_TRUE(diagnoser != nullptr);

    KernelCompileError error;
    EXPECT_FALSE(diagnoser->diagnoseKernelSource("@P += ;", error));
    EXPECT_EQ(std::string("@P.y += 1;"), stringOf(node, kGeoWrangleParamSnippet));

    GeoDetailConstPtr detail;
    std::string cookError;
    EXPECT_EQ(EffectInstance::eRenderRoIRetCodeOk, pull(node, 1., &detail, &cookError)) << cookError;
    EXPECT_TRUE(detail != nullptr);
}

TEST_F(KernelDiagnosticsTest, VolumeWrangleReportsTheParserError)
{
    NodePtr node = wrangle(PLUGINID_NATRON_VOLUMEWRANGLE, kVolumeWrangleParamSnippet, "");
    const KernelSourceDiagnoser* diagnoser = diagnoserOf(node);
    ASSERT_TRUE(diagnoser != nullptr);

    KernelCompileError error;
    EXPECT_FALSE(diagnoser->diagnoseKernelSource("@density += ;", error));
    EXPECT_EQ(1, error.line);
    EXPECT_EQ(13, error.column) << error.message;

    EXPECT_TRUE(diagnoser->diagnoseKernelSource("@density *= 2;", error)) << error.line << ":" << error.column << " " << error.message;
    // Before any cook a grid the snippet writes is one the run would create.
    EXPECT_TRUE(diagnoser->diagnoseKernelSource("f@newGrid = @density;", error)) << error.line << ":" << error.column << " " << error.message;
}

TEST_F(KernelDiagnosticsTest, ParticleWrangleReportsTheParserError)
{
    NodePtr node = wrangle(PLUGINID_NATRON_PARTICLEWRANGLE, kGeoWrangleParamSnippet, kParticleWrangleDefaultSnippet);
    const KernelSourceDiagnoser* diagnoser = diagnoserOf(node);
    ASSERT_TRUE(diagnoser != nullptr);

    KernelCompileError error;
    EXPECT_FALSE(diagnoser->diagnoseKernelSource("v@force += ;", error));
    EXPECT_EQ(1, error.line);
    EXPECT_EQ(12, error.column) << error.message;

    EXPECT_TRUE(diagnoser->diagnoseKernelSource(kParticleWrangleDefaultSnippet, error)) << error.line << ":" << error.column << " " << error.message;
    EXPECT_TRUE(diagnoser->diagnoseKernelSource("v@v *= 0.5;", error)) << error.line << ":" << error.column << " " << error.message;
}

TEST_F(KernelDiagnosticsTest, CodeNodeCountsFromItsFirstLine)
{
    NodePtr code = codeNodeIn(PLUGINID_NATRON_GEOKERNELGRAPH);
    const KernelSourceDiagnoser* diagnoser = diagnoserOf(code);
    ASSERT_TRUE(diagnoser != nullptr);

    KernelCompileError error;
    EXPECT_FALSE(diagnoser->diagnoseKernelSource("result = ;", error));
    EXPECT_EQ(1, error.line);
    EXPECT_EQ(10, error.column) << error.message;

    EXPECT_FALSE(diagnoser->diagnoseKernelSource("float a = value;\nresult = ;", error));
    EXPECT_EQ(2, error.line);
    EXPECT_EQ(10, error.column) << error.message;

    // The parser meets the end at the scope's own closing brace, past the code.
    EXPECT_FALSE(diagnoser->diagnoseKernelSource("if (value > 0) {\nresult = value;", error));
    EXPECT_EQ(2, error.line);
    EXPECT_EQ(16, error.column) << error.message;
}

TEST_F(KernelDiagnosticsTest, CodeNodeCleanCodePasses)
{
    NodePtr code = codeNodeIn(PLUGINID_NATRON_GEOKERNELGRAPH);
    const KernelSourceDiagnoser* diagnoser = diagnoserOf(code);
    ASSERT_TRUE(diagnoser != nullptr);

    KernelCompileError error;
    EXPECT_TRUE(diagnoser->diagnoseKernelSource("result = value * 2;", error)) << error.line << ":" << error.column << " " << error.message;
    EXPECT_TRUE(diagnoser->diagnoseKernelSource("@P.y += 1;\nresult = value;", error)) << error.line << ":" << error.column << " " << error.message;
}

TEST_F(KernelDiagnosticsTest, CodeNodeInAParticleGraph)
{
    NodePtr code = codeNodeIn(PLUGINID_NATRON_PARTICLEKERNELGRAPH);
    const KernelSourceDiagnoser* diagnoser = diagnoserOf(code);
    ASSERT_TRUE(diagnoser != nullptr);

    KernelCompileError error;
    EXPECT_TRUE(diagnoser->diagnoseKernelSource("v@force += {0, -9.8, 0};\nresult = value;", error)) << error.line << ":" << error.column << " " << error.message;
    EXPECT_FALSE(diagnoser->diagnoseKernelSource("v@force += ;", error));
    EXPECT_EQ(1, error.line);
    EXPECT_EQ(12, error.column) << error.message;
}

TEST_F(KernelDiagnosticsTest, GeoWrangleDiagnosesWhileItCooks)
{
    NodePtr node = wrangle(PLUGINID_NATRON_GEOWRANGLE, kGeoWrangleParamSnippet, "@P.y += @Frame * 0.001;");
    ASSERT_TRUE(node != NULL);
    diagnoseWhileCooking(node, "@P += ;", "@P.y += 1;");
}

TEST_F(KernelDiagnosticsTest, VolumeWrangleDiagnosesWhileItCooks)
{
    NodePtr node = wrangle(PLUGINID_NATRON_VOLUMEWRANGLE, kVolumeWrangleParamSnippet, "float d = @density + @Frame;");
    ASSERT_TRUE(node != NULL);
    diagnoseWhileCooking(node, "float d = ;", "float d = @density;");
}
