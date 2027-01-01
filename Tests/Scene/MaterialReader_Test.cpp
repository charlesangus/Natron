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

#include "Engine/Nodes/Scene/UsdIncludes.h"

#include "Global/Macros.h"

#include <algorithm>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

#include <gtest/gtest.h>

#include "Engine/Nodes/Scene/Shaders/MaterialReader.h"

NATRON_NAMESPACE_USING
PXR_NAMESPACE_USING_DIRECTIVE

using namespace MaterialReader;

namespace {
const char* const kBlenderScene = NATRON_TESTS_FIXTURES_DIR "/material-edit/blender-shape.usda";
const char* const kEdgeScene = NATRON_TESTS_FIXTURES_DIR "/material-edit/edge-cases.usda";
const char* const kUsdMtlxDocument = NATRON_TESTS_FIXTURES_DIR "/material-edit/usdmtlx-duplicate.mtlx";

UsdStageRefPtr
openStage(const char* path,
          UsdStage::InitialLoadSet load = UsdStage::LoadAll)
{
    return UsdStage::Open(std::string(path), load);
}

std::string
problemsText(const MaterialDescription& description)
{
    std::ostringstream text;
    for (const Problem& problem : description.problems) {
        text << "[" << (int)problem.kind << "] " << problem.path.GetString() << ": " << problem.message << "\n";
    }

    return text.str();
}

int
countProblems(const MaterialDescription& description,
              ProblemKindEnum kind)
{
    return (int)std::count_if(description.problems.begin(), description.problems.end(), [kind](const Problem& problem) { return problem.kind == kind; });
}

const Problem*
findProblem(const MaterialDescription& description,
            ProblemKindEnum kind)
{
    for (const Problem& problem : description.problems) {
        if (problem.kind == kind) {
            return &problem;
        }
    }

    return nullptr;
}

const Input*
findInput(const std::vector<Input>& inputs,
          const char* name)
{
    for (const Input& input : inputs) {
        if (input.name == name) {
            return &input;
        }
    }

    return nullptr;
}

bool
hasConnection(const MaterialDescription& description,
              const char* target,
              const char* source)
{
    for (const Connection& connection : description.connections) {
        if ((connection.target == SdfPath(target)) && (connection.source == SdfPath(source))) {
            return true;
        }
    }

    return false;
}

bool
hasOutput(const std::vector<Output>& outputs,
          const char* name)
{
    for (const Output& output : outputs) {
        if (output.name == name) {
            return true;
        }
    }

    return false;
}

bool
contains(const std::string& text,
         const std::string& part)
{
    return text.find(part) != std::string::npos;
}

// Reads a path that fails before any prim is read, and returns its only problem.
Problem
refusal(const UsdStageRefPtr& stage,
        const std::string& path)
{
    const MaterialDescription description = readMaterial(stage, path);
    EXPECT_FALSE(description.read) << path;
    EXPECT_TRUE(description.terminals.empty()) << path;
    EXPECT_TRUE(description.shaders.empty()) << path;
    EXPECT_EQ(description.problems.size(), 1u) << path << "\n"
                                               << problemsText(description);

    return description.problems.empty() ? Problem() : description.problems.front();
}
} // anonymous namespace

TEST(MaterialReader, ReadsTheBlenderShape)
{
    const UsdStageRefPtr stage = openStage(kBlenderScene);
    ASSERT_TRUE(stage);
    const MaterialDescription description = readMaterial(stage, "/Looks/Body");

    ASSERT_TRUE(description.read);
    EXPECT_TRUE(description.problems.empty()) << problemsText(description);
    EXPECT_EQ(description.material, SdfPath("/Looks/Body"));

    ASSERT_EQ(description.terminals.size(), 1u);
    const Terminal& surface = description.terminals.front();
    EXPECT_EQ(surface.terminal, eTerminalSurface);
    EXPECT_EQ(surface.output, TfToken("mtlx:surface"));
    EXPECT_EQ(surface.renderContext, TfToken("mtlx"));
    EXPECT_EQ(surface.source, SdfPath("/Looks/Body/Surface.outputs:surface"));
    EXPECT_FALSE(description.findTerminal(eTerminalDisplacement));
    EXPECT_FALSE(description.findTerminal(eTerminalVolume));

    ASSERT_EQ(description.renderContexts.size(), 2u);
    EXPECT_NE(std::find(description.renderContexts.begin(), description.renderContexts.end(), TfToken("mtlx")), description.renderContexts.end());
    EXPECT_NE(std::find(description.renderContexts.begin(), description.renderContexts.end(), TfToken()), description.renderContexts.end());
    EXPECT_TRUE(description.nativeNetworks.empty());

    // The preview surface on outputs:surface is not the MaterialX network, and Stray is unreached.
    EXPECT_EQ(description.shaders.size(), 8u);
    EXPECT_FALSE(description.findShader(SdfPath("/Looks/Body/Preview")));
    EXPECT_FALSE(description.findShader(SdfPath("/Looks/Body/NodeGraphs/Stray")));
    EXPECT_EQ(description.unreachedShaders, 1);

    const Shader* surfaceShader = description.findShader(SdfPath("/Looks/Body/Surface"));
    ASSERT_TRUE(surfaceShader);
    EXPECT_EQ(surfaceShader->id, TfToken("ND_surface"));
    EXPECT_TRUE(surfaceShader->hasNodeDef);
    EXPECT_TRUE(surfaceShader->graph.IsEmpty());
    EXPECT_TRUE(hasOutput(surfaceShader->outputs, "surface"));

    const Shader* height = description.findShader(SdfPath("/Looks/Body/NodeGraphs/Height"));
    ASSERT_TRUE(height);
    EXPECT_EQ(height->id, TfToken("ND_heighttonormal_vector3"));
    EXPECT_TRUE(height->hasNodeDef);
    EXPECT_EQ(height->graph, SdfPath("/Looks/Body/NodeGraphs"));

    ASSERT_EQ(description.graphs.size(), 1u);
    const NodeGraph& graph = description.graphs.front();
    EXPECT_EQ(graph.path, SdfPath("/Looks/Body/NodeGraphs"));
    EXPECT_TRUE(graph.inputs.empty());
    EXPECT_EQ(graph.outputs.size(), 3u);
    EXPECT_TRUE(hasOutput(graph.outputs, "Mix_BSDF_out"));
    EXPECT_TRUE(graph.graphs.empty());
    EXPECT_EQ(graph.shaders.size(), 7u);

    EXPECT_TRUE(hasConnection(description, "/Looks/Body.outputs:mtlx:surface", "/Looks/Body/Surface.outputs:surface"));
    EXPECT_TRUE(hasConnection(description, "/Looks/Body/Surface.inputs:bsdf", "/Looks/Body/NodeGraphs.outputs:Mix_BSDF_out"));
    EXPECT_TRUE(hasConnection(description, "/Looks/Body/NodeGraphs.outputs:Mix_BSDF_out", "/Looks/Body/NodeGraphs/Mix.outputs:out"));
    EXPECT_TRUE(hasConnection(description, "/Looks/Body/NodeGraphs/Mix.inputs:fg", "/Looks/Body/NodeGraphs/Diffuse.outputs:out"));
    EXPECT_TRUE(hasConnection(description, "/Looks/Body/NodeGraphs/Diffuse.inputs:roughness", "/Looks/Body.inputs:roughness"));

    const Input* roughness = findInput(description.interfaceInputs, "roughness");
    ASSERT_TRUE(roughness);
    ASSERT_TRUE(roughness->value.IsHolding<float>());
    EXPECT_FLOAT_EQ(roughness->value.UncheckedGet<float>(), 0.4f);

    const Shader* mix = description.findShader(SdfPath("/Looks/Body/NodeGraphs/Mix"));
    ASSERT_TRUE(mix);
    const Input* amount = findInput(mix->inputs, "mix");
    ASSERT_TRUE(amount);
    ASSERT_TRUE(amount->value.IsHolding<float>());
    EXPECT_FLOAT_EQ(amount->value.UncheckedGet<float>(), 0.3f);
    EXPECT_TRUE(amount->samples.empty());
}

TEST(MaterialReader, KeepsTimeSamples)
{
    const MaterialDescription description = readMaterial(openStage(kBlenderScene), "/Looks/Body");
    const Shader* glossy = description.findShader(SdfPath("/Looks/Body/NodeGraphs/Glossy"));
    ASSERT_TRUE(glossy);
    const Input* weight = findInput(glossy->inputs, "weight");
    ASSERT_TRUE(weight);
    EXPECT_TRUE(weight->value.IsEmpty());
    ASSERT_EQ(weight->samples.size(), 2u);
    EXPECT_DOUBLE_EQ(weight->samples[0].time, 1.);
    ASSERT_TRUE(weight->samples[0].value.IsHolding<float>());
    EXPECT_FLOAT_EQ(weight->samples[0].value.UncheckedGet<float>(), 0.25f);
    EXPECT_DOUBLE_EQ(weight->samples[1].time, 10.);
    ASSERT_TRUE(weight->samples[1].value.IsHolding<float>());
    EXPECT_FLOAT_EQ(weight->samples[1].value.UncheckedGet<float>(), 0.75f);
}

TEST(MaterialReader, KeepsColourSpaces)
{
    const MaterialDescription description = readMaterial(openStage(kBlenderScene), "/Looks/Body");
    const Shader* image = description.findShader(SdfPath("/Looks/Body/NodeGraphs/Image"));
    ASSERT_TRUE(image);
    const Input* file = findInput(image->inputs, "file");
    ASSERT_TRUE(file);
    EXPECT_EQ(file->colorSpace, TfToken("srgb_texture"));
    EXPECT_TRUE(file->value.IsHolding<SdfAssetPath>());

    const Shader* diffuse = description.findShader(SdfPath("/Looks/Body/NodeGraphs/Diffuse"));
    ASSERT_TRUE(diffuse);
    const Input* color = findInput(diffuse->inputs, "color");
    ASSERT_TRUE(color);
    EXPECT_TRUE(color->colorSpace.IsEmpty());
}

TEST(MaterialReader, RefusesPathsThatNameNoMaterial)
{
    const UsdStageRefPtr stage = openStage(kEdgeScene);
    ASSERT_TRUE(stage);

    EXPECT_EQ(refusal(stage, "").kind, eProblemKindNoPath);
    EXPECT_EQ(refusal(stage, "not a path!").kind, eProblemKindInvalidPath);
    EXPECT_EQ(refusal(stage, "Looks/Universal").kind, eProblemKindInvalidPath);

    const Problem missing = refusal(stage, "/Looks/Nowhere");
    EXPECT_EQ(missing.kind, eProblemKindMissing);
    EXPECT_EQ(missing.path, SdfPath("/Looks/Nowhere"));

    const Problem notMaterial = refusal(stage, "/Looks/NotMaterial");
    EXPECT_EQ(notMaterial.kind, eProblemKindNotMaterial);
    EXPECT_TRUE(contains(notMaterial.message, "Xform")) << notMaterial.message;

    EXPECT_EQ(refusal(UsdStageRefPtr(), "/Looks/Universal").kind, eProblemKindMissing);
}

TEST(MaterialReader, NamesTheUnloadedPayloadAndNeverLoadsIt)
{
    const UsdStageRefPtr stage = openStage(kEdgeScene, UsdStage::LoadNone);
    ASSERT_TRUE(stage);
    const Problem unloaded = refusal(stage, "/Asset/Mat");
    EXPECT_EQ(unloaded.kind, eProblemKindUnloaded);
    EXPECT_EQ(unloaded.path, SdfPath("/Asset"));
    EXPECT_TRUE(contains(unloaded.message, "/Asset")) << unloaded.message;
    EXPECT_FALSE(stage->GetPrimAtPath(SdfPath("/Asset")).IsLoaded());
    EXPECT_FALSE(stage->GetPrimAtPath(SdfPath("/Asset/Mat")).IsValid());

    // Loaded, the same material is on the stage and reads.
    const MaterialDescription loaded = readMaterial(openStage(kEdgeScene), "/Asset/Mat");
    EXPECT_TRUE(loaded.read) << problemsText(loaded);
    EXPECT_FALSE(loaded.hasProblem(eProblemKindUnloaded));
}

TEST(MaterialReader, RefusesAMaterialInsideAnInstance)
{
    const UsdStageRefPtr stage = openStage(kEdgeScene);
    ASSERT_TRUE(stage);
    ASSERT_TRUE(stage->GetPrimAtPath(SdfPath("/Instanced/Mat")).IsInstanceProxy());
    const Problem instance = refusal(stage, "/Instanced/Mat");
    EXPECT_EQ(instance.kind, eProblemKindInstance);
    EXPECT_EQ(instance.path, SdfPath("/Instanced"));
    EXPECT_TRUE(contains(instance.message, "instance /Instanced,")) << instance.message;
}

TEST(MaterialReader, SaysWhichNetworksAMaterialWithoutMaterialXHas)
{
    const MaterialDescription description = readMaterial(openStage(kEdgeScene), "/Looks/PreviewOnly");
    ASSERT_TRUE(description.read);
    EXPECT_TRUE(description.terminals.empty());
    EXPECT_TRUE(description.shaders.empty());
    EXPECT_EQ(description.unreachedShaders, 0);
    EXPECT_EQ(description.renderContexts.size(), 2u);

    const Problem* none = findProblem(description, eProblemKindNoMaterialXNetwork);
    ASSERT_TRUE(none) << problemsText(description);
    EXPECT_EQ(none->path, SdfPath("/Looks/PreviewOnly"));
    EXPECT_TRUE(contains(none->message, "universal (outputs:surface)")) << none->message;
    EXPECT_TRUE(contains(none->message, "cycles (outputs:cycles:surface)")) << none->message;

    const MaterialDescription empty = readMaterial(openStage(kEdgeScene), "/Asset/Mat");
    const Problem* nothing = findProblem(empty, eProblemKindNoMaterialXNetwork);
    ASSERT_TRUE(nothing) << problemsText(empty);
    EXPECT_TRUE(contains(nothing->message, "no other network")) << nothing->message;
}

TEST(MaterialReader, ReadsMaterialXOnTheUniversalOutput)
{
    const MaterialDescription description = readMaterial(openStage(kEdgeScene), "/Looks/Universal");
    ASSERT_TRUE(description.read);
    EXPECT_TRUE(description.problems.empty()) << problemsText(description);
    ASSERT_EQ(description.terminals.size(), 1u);
    const Terminal& surface = description.terminals.front();
    EXPECT_EQ(surface.terminal, eTerminalSurface);
    EXPECT_EQ(surface.output, TfToken("surface"));
    EXPECT_TRUE(surface.renderContext.IsEmpty());
    EXPECT_EQ(surface.source, SdfPath("/Looks/Universal/Surface.outputs:out"));
    ASSERT_EQ(description.shaders.size(), 1u);
    EXPECT_EQ(description.shaders.front().id, TfToken("ND_standard_surface_surfaceshader"));
    EXPECT_TRUE(findInput(description.shaders.front().inputs, "base"));
}

TEST(MaterialReader, NotesNativeNetworksPerRenderer)
{
    const MaterialDescription description = readMaterial(openStage(kEdgeScene), "/Looks/Native");
    ASSERT_TRUE(description.read);
    ASSERT_EQ(description.terminals.size(), 1u);
    EXPECT_EQ(description.terminals.front().renderContext, TfToken("mtlx"));
    ASSERT_EQ(description.shaders.size(), 1u);
    EXPECT_EQ(description.shaders.front().path, SdfPath("/Looks/Native/Surface"));
    EXPECT_EQ(description.unreachedShaders, 0);

    ASSERT_EQ(description.nativeNetworks.size(), 2u);
    bool cycles = false;
    bool moonray = false;
    for (const NativeNetwork& native : description.nativeNetworks) {
        if (native.renderContext == TfToken("cycles")) {
            cycles = true;
            EXPECT_EQ(native.output, TfToken("cycles:surface"));
        } else if (native.renderContext == TfToken("moonray")) {
            moonray = true;
            EXPECT_EQ(native.output, TfToken("moonray:surface"));
        }
    }
    EXPECT_TRUE(cycles);
    EXPECT_TRUE(moonray);
    ASSERT_EQ(countProblems(description, eProblemKindNativeNetwork), 2) << problemsText(description);
    bool namesCycles = false;
    bool namesMoonray = false;
    for (const Problem& problem : description.problems) {
        if (problem.kind == eProblemKindNativeNetwork) {
            namesCycles = namesCycles || contains(problem.message, "outputs:cycles:surface");
            namesMoonray = namesMoonray || contains(problem.message, "outputs:moonray:surface");
        }
    }
    EXPECT_TRUE(namesCycles);
    EXPECT_TRUE(namesMoonray);
    EXPECT_FALSE(description.hasProblem(eProblemKindNoMaterialXNetwork));
}

TEST(MaterialReader, KeepsAnOlderNodeDefVersion)
{
    const MaterialDescription description = readMaterial(openStage(kEdgeScene), "/Looks/Shaders");
    ASSERT_TRUE(description.read);
    const Shader* surface = description.findShader(SdfPath("/Looks/Shaders/Surface"));
    ASSERT_TRUE(surface);
    EXPECT_EQ(surface->id, TfToken("ND_standard_surface_surfaceshader_100"));
    EXPECT_TRUE(surface->hasNodeDef);
    EXPECT_EQ(surface->currentNodeDef, "ND_standard_surface_surfaceshader");
    ASSERT_EQ(surface->inputsMissingFromCurrent.size(), 1u);
    EXPECT_EQ(surface->inputsMissingFromCurrent.front(), TfToken("legacy_sheen"));
    const Problem* older = findProblem(description, eProblemKindOlderNodeDef);
    ASSERT_TRUE(older) << problemsText(description);
    EXPECT_EQ(older->path, SdfPath("/Looks/Shaders/Surface"));
    EXPECT_TRUE(contains(older->message, "legacy_sheen")) << older->message;
}

TEST(MaterialReader, RepresentsShadersWithoutANodeDefAsPlaceholders)
{
    const MaterialDescription description = readMaterial(openStage(kEdgeScene), "/Looks/Shaders");
    ASSERT_TRUE(description.read);

    const Shader* custom = description.findShader(SdfPath("/Looks/Shaders/Custom"));
    ASSERT_TRUE(custom);
    EXPECT_EQ(custom->id, TfToken("ND_studio_custom_color3"));
    EXPECT_FALSE(custom->hasNodeDef);
    EXPECT_EQ(custom->outputs.size(), 2u);
    EXPECT_TRUE(hasOutput(custom->outputs, "rgb"));
    EXPECT_TRUE(hasOutput(custom->outputs, "alpha"));
    EXPECT_TRUE(findInput(custom->inputs, "gain"));
    EXPECT_TRUE(hasConnection(description, "/Looks/Shaders/Surface.inputs:base_color", "/Looks/Shaders/Custom.outputs:rgb"));
    const Problem* unknown = findProblem(description, eProblemKindUnknownShaderId);
    ASSERT_TRUE(unknown) << problemsText(description);
    EXPECT_EQ(unknown->path, SdfPath("/Looks/Shaders/Custom"));

    const Shader* blank = description.findShader(SdfPath("/Looks/Shaders/Blank"));
    ASSERT_TRUE(blank);
    EXPECT_TRUE(blank->id.IsEmpty());
    EXPECT_FALSE(blank->hasNodeDef);
    ASSERT_EQ(blank->outputs.size(), 1u);
    EXPECT_EQ(blank->outputs.front().name, TfToken("result"));
    const Problem* noId = findProblem(description, eProblemKindNoShaderId);
    ASSERT_TRUE(noId) << problemsText(description);
    EXPECT_EQ(noId->path, SdfPath("/Looks/Shaders/Blank"));
    EXPECT_TRUE(contains(noId->message, "result")) << noId->message;

    const Problem* broken = findProblem(description, eProblemKindBrokenConnection);
    ASSERT_TRUE(broken) << problemsText(description);
    EXPECT_EQ(broken->path, SdfPath("/Looks/Shaders/Surface.inputs:coat"));
}

TEST(MaterialReader, NamesATerminalConnectedToAMissingProperty)
{
    const UsdStageRefPtr stage = UsdStage::CreateInMemory();
    ASSERT_TRUE(stage->GetRootLayer()->ImportFromString("#usda 1.0\n"
                                                        "def Material \"Broken\"\n"
                                                        "{\n"
                                                        "    token outputs:mtlx:surface.connect = </Broken/Gone.outputs:out>\n"
                                                        "    token outputs:cycles:surface.connect = </Broken/Gone.outputs:out>\n"
                                                        "}\n"));
    const MaterialDescription description = readMaterial(stage, "/Broken");
    ASSERT_TRUE(description.read);
    EXPECT_TRUE(description.terminals.empty());
    EXPECT_EQ(1, countProblems(description, eProblemKindBrokenConnection)) << problemsText(description);
    const Problem* broken = findProblem(description, eProblemKindBrokenConnection);
    ASSERT_TRUE(broken) << problemsText(description);
    EXPECT_EQ(broken->path, SdfPath("/Broken.outputs:mtlx:surface"));
    EXPECT_TRUE(contains(broken->message, "/Broken/Gone.outputs:out")) << broken->message;
}

TEST(MaterialReader, DoesNotReadTheUsdMtlxDuplicateNodeGraph)
{
    const UsdStageRefPtr stage = openStage(kUsdMtlxDocument);
    ASSERT_TRUE(stage);
    const char* const material = "/MaterialX/Materials/OpenPbr";
    // usdMtlx authors a second copy of Graph under the material's NodeGraphs, which nothing reads.
    ASSERT_TRUE(stage->GetPrimAtPath(SdfPath("/MaterialX/Materials/OpenPbr/NodeGraphs/Graph/Noise")).IsValid());

    const MaterialDescription description = readMaterial(stage, material);
    ASSERT_TRUE(description.read);
    EXPECT_FALSE(description.hasProblem(eProblemKindNoShaderId)) << problemsText(description);
    EXPECT_FALSE(description.hasProblem(eProblemKindUnknownShaderId)) << problemsText(description);

    ASSERT_EQ(description.terminals.size(), 1u);
    EXPECT_EQ(description.terminals.front().source, SdfPath("/MaterialX/Materials/OpenPbr/Surface.outputs:surface"));

    EXPECT_EQ(description.shaders.size(), 5u);
    const SdfPath duplicate("/MaterialX/Materials/OpenPbr/NodeGraphs/Graph");
    for (const Shader& shader : description.shaders) {
        EXPECT_FALSE(shader.path.HasPrefix(duplicate)) << shader.path.GetString();
    }
    EXPECT_TRUE(description.findShader(SdfPath("/MaterialX/Materials/OpenPbr/Graph/Noise")));
    EXPECT_TRUE(description.findShader(SdfPath("/MaterialX/Materials/OpenPbr/NodeGraphs/Image")));
    EXPECT_EQ(description.unreachedShaders, 3);

    EXPECT_FALSE(description.findGraph(duplicate));
    EXPECT_EQ(description.graphs.size(), 2u);
    const NodeGraph* graph = description.findGraph(SdfPath("/MaterialX/Materials/OpenPbr/Graph"));
    ASSERT_TRUE(graph);
    EXPECT_EQ(graph->shaders.size(), 3u);
    const Input* scale = findInput(graph->inputs, "scale");
    ASSERT_TRUE(scale);
    ASSERT_TRUE(scale->value.IsHolding<float>());
    EXPECT_FLOAT_EQ(scale->value.UncheckedGet<float>(), 4.f);
    EXPECT_TRUE(hasConnection(description, "/MaterialX/Materials/OpenPbr/Graph/Scaled.inputs:in2", "/MaterialX/Materials/OpenPbr/Graph.inputs:scale"));

    const NodeGraph* loose = description.findGraph(SdfPath("/MaterialX/Materials/OpenPbr/NodeGraphs"));
    ASSERT_TRUE(loose);
    EXPECT_TRUE(loose->graphs.empty());
    ASSERT_EQ(loose->shaders.size(), 1u);
    EXPECT_EQ(loose->shaders.front(), SdfPath("/MaterialX/Materials/OpenPbr/NodeGraphs/Image"));

    const Shader* image = description.findShader(SdfPath("/MaterialX/Materials/OpenPbr/NodeGraphs/Image"));
    ASSERT_TRUE(image);
    const Input* file = findInput(image->inputs, "file");
    ASSERT_TRUE(file);
    EXPECT_EQ(file->colorSpace, TfToken("srgb_texture"));

    EXPECT_TRUE(findInput(description.interfaceInputs, "base_weight"));
    EXPECT_TRUE(hasConnection(description, "/MaterialX/Materials/OpenPbr/Surface.inputs:base_weight", "/MaterialX/Materials/OpenPbr.inputs:base_weight"));
}

TEST(MaterialReader, ReadsOffTheMainThread)
{
    const UsdStageRefPtr stage = openStage(kBlenderScene);
    ASSERT_TRUE(stage);
    MaterialDescription description;
    std::thread reader([&]() { description = readMaterial(stage, "/Looks/Body"); });
    reader.join();
    EXPECT_TRUE(description.read);
    EXPECT_EQ(description.shaders.size(), 8u);
}
