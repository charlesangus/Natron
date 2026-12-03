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
#include <cmath>
#include <map>
#include <set>
#include <sstream>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QString>
#include <QTemporaryDir>

#include <pxr/usd/usd/attribute.h>
#include <pxr/usd/usd/prim.h>
#include <pxr/usd/usd/stage.h>

#include "Scene/CyclesShaderTestUtils.h"

#include "Engine/EffectInstance.h"
#include "Engine/Nodes/Scene/SceneOps.h"
#include "Engine/Nodes/Scene/Shaders/ShaderParameter.h"
#include "Engine/ScenePayload.h"

NATRON_NAMESPACE_USING
using namespace CyclesShaderTestUtils;

namespace {
const char* const kKnownIssues = NATRON_TESTS_FIXTURES_DIR "/../Scene/CyclesShaderKnownIssues.json";
const char* const kAlphaHalves = NATRON_TESTS_FIXTURES_DIR "/scene-cycles-alpha-halves.png";
const char* const kRejectedFixture = NATRON_TESTS_FIXTURES_DIR "/scene-cycles-rejected.usda";

// The reason the user accepted for each Cycles shader node id that still warns when rendered.
std::map<std::string, std::string>
knownIssues()
{
    std::map<std::string, std::string> ret;
    QFile file(QString::fromUtf8(kKnownIssues));
    if (!file.open(QIODevice::ReadOnly)) {
        ADD_FAILURE() << "cannot read " << kKnownIssues;

        return ret;
    }
    QJsonParseError error;
    const QJsonDocument document = QJsonDocument::fromJson(file.readAll(), &error);
    if (!document.isObject()) {
        ADD_FAILURE() << kKnownIssues << " is not a JSON object of shader id to reason: " << error.errorString().toStdString();

        return ret;
    }
    const QJsonObject issues = document.object();
    for (QJsonObject::const_iterator it = issues.begin(); it != issues.end(); ++it) {
        ret[it.key().toStdString()] = it.value().toString().toStdString();
    }

    return ret;
}

bool
allFinite(const CyclesRender& render)
{
    for (float v : render.rgba.pixels) {
        if (!std::isfinite(v)) {
            return false;
        }
    }

    return true;
}
} // anon namespace

class USDRenderCyclesShadersTest
    : public CyclesShaderTest {
protected:
    // What rendering shader on its terminal brings that the plain emission baseline did not: the
    // node's warning, the delegate's warnings and pixels that are not finite. Empty when clean.
    std::string problemsOf(const CyclesRender& render,
                           const CyclesRender& baseline)
    {
        std::ostringstream ret;
        if (!render.warning.empty() && (render.warning != baseline.warning)) {
            ret << "node warning: " << render.warning << "\n";
        }
        const std::set<std::string> known(baseline.delegateWarnings.begin(), baseline.delegateWarnings.end());
        for (const std::string& message : render.delegateWarnings) {
            if (!known.count(message)) {
                ret << "delegate warning: " << message << "\n";
            }
        }
        if (!allFinite(render)) {
            ret << "pixels that are not finite\n";
        }

        return ret.str();
    }

    // Wires a node of id into the material by what it gives: a closure to the surface terminal, or
    // the volume one for a volume closure; a displacement to the displacement terminal; anything
    // else to the colour or strength of an emission on the surface. The nodes made are added to
    // made. False, with *why set, for a node no terminal can take.
    bool wire(const std::string& id,
              const std::string& kind,
              std::vector<NodePtr>* made,
              std::string* why)
    {
        NodePtr node = shader(id);
        if (!node) {
            *why = "it cannot be created";

            return false;
        }
        made->push_back(node);
        const std::vector<OutputPortDescriptor>& outputs = shaderEffect(node)->getOutputPorts();
        if (outputs.empty()) {
            *why = "it has no output";

            return false;
        }
        if (kind == "displacement") {
            return connectTerminal(node, outputs[0].name, "cycles_displacement");
        }
        if (outputs[0].typeClass == PortTypeClass::Closure) {
            return connectTerminal(node, outputs[0].name, (outputs[0].name == "volume") ? "cycles_volume" : "cycles_surface");
        }
        NodePtr emission = shader("cycles_emission");
        if (!emission) {
            *why = "there is no emission to show it through";

            return false;
        }
        made->push_back(emission);
        NetworkNode* to = shaderEffect(emission);
        (void)to->showPort("color");
        (void)to->showPort("strength");
        for (const OutputPortDescriptor& output : outputs) {
            for (const char* port : { "color", "strength" }) {
                if (NetworkNode::checkConnection(*shaderEffect(node), output.name, *to, port) == NetworkNode::eConnectionOk) {
                    return connect(node, output.name, emission, port) && connectTerminal(emission, "emission", "cycles_surface");
                }
            }
        }
        *why = "no output of it connects to an emission's colour or strength";

        return false;
    }
};

// Every Cycles shader node renders on its terminal with nothing for the node or the delegate to
// warn about, but those listed in CyclesShaderKnownIssues.json with the reason the user accepted.
// A listed node that renders clean is a stale entry and fails too, so the list only shrinks.
TEST_F(USDRenderCyclesShadersTest, EveryShaderRendersOnItsTerminalWithoutWarnings)
{
    if (!CyclesTestUtils::cyclesOrSkip()) {
        return;
    }
    ASSERT_TRUE(buildGraph(kBoxFixture, kBox));
    const std::map<std::string, std::string> known = knownIssues();
    const QJsonArray nodes = shaderManifest("cycles").value(QLatin1String("nodes")).toArray();
    ASSERT_GT(nodes.size(), 0);

    CyclesRender baseline;
    {
        NodePtr emission = shader("cycles_emission");
        ASSERT_TRUE(connectTerminal(emission, "emission", "cycles_surface"));
        ASSERT_TRUE(render(&baseline));
        emission->destroyNode(true, false);
    }

    std::set<std::string> ids;
    std::map<std::string, std::string> problems;
    for (const QJsonValue& value : nodes) {
        const QJsonObject node = value.toObject();
        const std::string id = node.value(QLatin1String("id")).toString().toStdString();
        const std::string kind = node.value(QLatin1String("kind")).toString().toStdString();
        ids.insert(id);
        SCOPED_TRACE(id);

        std::vector<NodePtr> made;
        std::string why;
        if (!wire(id, kind, &made, &why)) {
            // Cycles fills its AOV output nodes from the render's own AOVs: hdCycles adds them to
            // every material, so a node of that type has no output for a material to reach it by.
            EXPECT_EQ("cycles_aov_output", id) << "no terminal takes it: " << why;
        } else {
            CyclesRender rendered;
            if (render(&rendered)) {
                const std::string found = problemsOf(rendered, baseline);
                if (!found.empty()) {
                    problems[id] = found;
                }
            }
        }
        for (const NodePtr& n : made) {
            n->destroyNode(true, false);
        }
    }

    for (const std::pair<const std::string, std::string>& problem : problems) {
        EXPECT_TRUE(known.count(problem.first)) << problem.first << " renders with\n"
                                                << problem.second;
    }
    for (const std::pair<const std::string, std::string>& issue : known) {
        EXPECT_TRUE(ids.count(issue.first)) << kKnownIssues << " lists " << issue.first << ", which is no Cycles shader node";
        EXPECT_TRUE(!ids.count(issue.first) || problems.count(issue.first)) << issue.first << " now renders clean: remove it from " << kKnownIssues
                                                                            << " (\"" << issue.second << "\")";
    }
}

// The Alpha output of an image texture drives a mix: the image is clear on its left half and opaque
// on its right, so the plane shows the mix's first colour on the left and its second on the right.
TEST_F(USDRenderCyclesShadersTest, AnImageTexturesAlphaOutputDrivesAMix)
{
    if (!CyclesTestUtils::cyclesOrSkip()) {
        return;
    }
    ASSERT_TRUE(buildGraph(kPlaneFixture, kPlane));
    NodePtr texture = shader("cycles_image_texture");
    NodePtr mix = shader("cycles_mix");
    NodePtr emission = shader("cycles_emission");
    ASSERT_TRUE(texture && mix && emission);
    ASSERT_TRUE(setText(texture, "filename", std::string(kAlphaHalves)));
    ASSERT_TRUE(setText(texture, "interpolation", std::string("closest")));
    ASSERT_TRUE(set(mix, "color1", { 1., 0., 0. }));
    ASSERT_TRUE(set(mix, "color2", { 0., 1., 0. }));
    ASSERT_TRUE(set(emission, "strength", { 1. }));
    ASSERT_TRUE(connect(texture, "alpha", mix, "fac"));
    ASSERT_TRUE(connect(mix, "color", emission, "color"));
    ASSERT_TRUE(connectTerminal(emission, "emission", "cycles_surface"));

    CyclesRender rendered;
    ASSERT_TRUE(render(&rendered));
    EXPECT_TRUE(rendered.warning.empty()) << rendered.warning;
    const float* left = pixelAt(rendered, 14, kSize / 2);
    const float* right = pixelAt(rendered, 34, kSize / 2);
    EXPECT_NEAR(1.f, left[0], 0.05f);
    EXPECT_NEAR(0.f, left[1], 0.05f);
    EXPECT_NEAR(0.f, right[0], 0.05f);
    EXPECT_NEAR(1.f, right[1], 0.05f);
    EXPECT_NEAR(1.f, left[3], 1e-3f);
    EXPECT_NEAR(1.f, right[3], 1e-3f);
}

// A texture mapping attribute, whose name holds a dot, is authored as a namespaced input that
// Cycles reads back into its socket: scaling the mapping changes the checker without a rejection.
TEST_F(USDRenderCyclesShadersTest, ADottedAttributeReachesItsCyclesSocket)
{
    if (!CyclesTestUtils::cyclesOrSkip()) {
        return;
    }
    ASSERT_TRUE(buildGraph(kPlaneFixture, kPlane));
    NodePtr checker = shader("cycles_checker_texture");
    NodePtr emission = shader("cycles_emission");
    ASSERT_TRUE(checker && emission);
    ASSERT_TRUE(set(checker, "color1", { 0., 0., 0. }));
    ASSERT_TRUE(set(checker, "color2", { 1., 1., 1. }));
    ASSERT_TRUE(set(emission, "strength", { 1. }));
    ASSERT_TRUE(connect(checker, "color", emission, "color"));
    ASSERT_TRUE(connectTerminal(emission, "emission", "cycles_surface"));
    CyclesRender unscaled;
    ASSERT_TRUE(render(&unscaled));
    EXPECT_TRUE(unscaled.warning.empty()) << unscaled.warning;

    ASSERT_TRUE(set(checker, "tex_mapping.scale", { 3., 3., 3. }));
    ScenePayload payload;
    std::string error;
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, _builder->getEffectInstance()->evaluateScene(EffectInstance::EvaluateSceneArgs(1., ViewIdx(0)), &payload, &error)) << error;
    const PXR_NS::UsdStageRefPtr stage = SceneOps::compose(payload);
    ASSERT_TRUE(bool(stage));
    const PXR_NS::UsdPrim prim = stage->GetPrimAtPath(PXR_NS::SdfPath(std::string(kMaterialPath) + "/cycles/" + checker->getScriptName_mt_safe()));
    ASSERT_TRUE(bool(prim)) << "the builder authored no checker";
    EXPECT_TRUE(prim.GetAttribute(PXR_NS::TfToken("inputs:tex_mapping:scale")).HasAuthoredValue());

    CyclesRender scaled;
    ASSERT_TRUE(render(&scaled));
    EXPECT_TRUE(scaled.warning.empty()) << scaled.warning;
    EXPECT_GT(meanDifference(unscaled, scaled), 0.05);
}

// An untouched Color Ramp is opaque: its Alpha output is 1 wherever the ramp is read, as Cycles
// makes a ramp whose alpha was never edited.
TEST_F(USDRenderCyclesShadersTest, AnUntouchedColorRampsAlphaIsOne)
{
    if (!CyclesTestUtils::cyclesOrSkip()) {
        return;
    }
    ASSERT_TRUE(buildGraph(kPlaneFixture, kPlane));
    NodePtr ramp = shader("cycles_rgb_ramp");
    NodePtr emission = shader("cycles_emission");
    ASSERT_TRUE(ramp && emission);
    ASSERT_TRUE(set(emission, "color", { 1., 1., 1. }));
    ASSERT_TRUE(connect(ramp, "alpha", emission, "strength"));
    ASSERT_TRUE(connectTerminal(emission, "emission", "cycles_surface"));

    for (double fac : { 0., 0.5 }) {
        ASSERT_TRUE(set(ramp, "fac", { fac }));
        CyclesRender rendered;
        ASSERT_TRUE(render(&rendered));
        EXPECT_TRUE(rendered.warning.empty()) << rendered.warning;
        const float* centre = pixelAt(rendered, kSize / 2, kSize / 2);
        for (int c = 0; c < 3; ++c) {
            EXPECT_NEAR(1.f, centre[c], 0.05f) << "channel " << c << " at fac " << fac;
        }
    }
}

// What Cycles cannot take of a material reaches the render node's warning, naming the material and
// each part: a parameter the node lacks, a menu value it lacks, a node type Cycles does not have
// and settings it rejects. The rest of the material still renders.
TEST_F(USDRenderCyclesShadersTest, WhatTheDelegateRejectsIsNamedInTheNodeWarning)
{
    if (!CyclesTestUtils::cyclesOrSkip()) {
        return;
    }
    NodePtr read = createNode(QString::fromUtf8(PLUGINID_NATRON_USDREAD));
    NodePtr settings = createNode(QString::fromUtf8(PLUGINID_NATRON_USDRENDERSETTINGS));
    _render = createNode(QString::fromUtf8(PLUGINID_NATRON_USDRENDER));
    ASSERT_TRUE(read && settings && _render);
    KnobFile* file = dynamic_cast<KnobFile*>(read->getKnobByName(kUSDReadParamFile).get());
    KnobChoice* renderer = dynamic_cast<KnobChoice*>(_render->getKnobByName(kUSDRenderParamRenderer).get());
    ASSERT_TRUE(file && renderer);
    file->setValue(std::string(kRejectedFixture));
    ASSERT_TRUE(selectEntry(renderer, kRenderDelegateCyclesId));
    connectNodes(read, settings, 0, true);
    connectNodes(settings, _render, 0, true);
    ASSERT_TRUE(RenderSettingsTestUtils::configure(settings, kCamera, kSize, kSize));

    CyclesRender rendered;
    ASSERT_TRUE(render(&rendered));
    const std::string& warning = rendered.warning;
    for (const char* part : { "/World/Looks/Bad", "'Glossy'", "not_a_socket", "not_a_distribution", "'Ghost'", "cycles_no_such_node", "no_such_setting", "sideways" }) {
        EXPECT_NE(std::string::npos, warning.find(part)) << "the warning does not name " << part << ":\n"
                                                         << warning;
    }
    // Only the delegate names a node type Cycles does not have.
    const std::size_t first = warning.find("cycles_no_such_node");
    EXPECT_EQ(std::string::npos, warning.find("cycles_no_such_node", first + 1)) << warning;
    EXPECT_NEAR(1.f, pixelAt(rendered, kSize / 2, kSize / 2)[3], 1e-3f);
}

// A material's interface input (inputs:tint on the Material prim) with time samples drives a Cycles
// shader input through a connection: the render follows the samples, red at frame 1, green at frame 2.
TEST_F(USDRenderCyclesShadersTest, AnInterfaceInputDrivesAShaderInputOverTime)
{
    if (!CyclesTestUtils::cyclesOrSkip()) {
        return;
    }
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString path = tmp.path() + QString::fromUtf8("/interface-input.usda");
    QFile stage(path);
    ASSERT_TRUE(stage.open(QIODevice::WriteOnly));
    stage.write(
        "#usda 1.0\n"
        "(\n"
        "    defaultPrim = \"World\"\n"
        "    upAxis = \"Y\"\n"
        ")\n"
        "\n"
        "def Xform \"World\"\n"
        "{\n"
        "    def Mesh \"Card\" (\n"
        "        prepend apiSchemas = [\"MaterialBindingAPI\"]\n"
        "    )\n"
        "    {\n"
        "        int[] faceVertexCounts = [4]\n"
        "        int[] faceVertexIndices = [0, 1, 2, 3]\n"
        "        point3f[] points = [(-3, -3, 0), (3, -3, 0), (3, 3, 0), (-3, 3, 0)]\n"
        "        uniform token subdivisionScheme = \"none\"\n"
        "        rel material:binding = </World/Looks/Mat>\n"
        "    }\n"
        "\n"
        "    def Scope \"Looks\"\n"
        "    {\n"
        "        def Material \"Mat\"\n"
        "        {\n"
        "            color3f inputs:tint.timeSamples = {\n"
        "                1: (1, 0, 0),\n"
        "                2: (0, 1, 0),\n"
        "            }\n"
        "            token outputs:cycles:surface.connect = </World/Looks/Mat/Glow.outputs:emission>\n"
        "\n"
        "            def Shader \"Glow\"\n"
        "            {\n"
        "                uniform token info:id = \"cycles_emission\"\n"
        "                color3f inputs:color.connect = </World/Looks/Mat.inputs:tint>\n"
        "                float inputs:strength = 1\n"
        "                token outputs:emission\n"
        "            }\n"
        "        }\n"
        "    }\n"
        "\n"
        "    def Camera \"Cam\"\n"
        "    {\n"
        "        float focalLength = 35\n"
        "        float horizontalAperture = 20.955\n"
        "        float verticalAperture = 20.955\n"
        "        double3 xformOp:translate = (0, 0, 10)\n"
        "        uniform token[] xformOpOrder = [\"xformOp:translate\"]\n"
        "    }\n"
        "}\n");
    stage.close();

    NodePtr read = createNode(QString::fromUtf8(PLUGINID_NATRON_USDREAD));
    NodePtr settings = createNode(QString::fromUtf8(PLUGINID_NATRON_USDRENDERSETTINGS));
    _render = createNode(QString::fromUtf8(PLUGINID_NATRON_USDRENDER));
    ASSERT_TRUE(read && settings && _render);
    KnobFile* file = dynamic_cast<KnobFile*>(read->getKnobByName(kUSDReadParamFile).get());
    KnobChoice* renderer = dynamic_cast<KnobChoice*>(_render->getKnobByName(kUSDRenderParamRenderer).get());
    ASSERT_TRUE(file && renderer);
    file->setValue(path.toStdString());
    ASSERT_TRUE(selectEntry(renderer, kRenderDelegateCyclesId));
    connectNodes(read, settings, 0, true);
    connectNodes(settings, _render, 0, true);
    ASSERT_TRUE(RenderSettingsTestUtils::configure(settings, kCamera, kSize, kSize));

    CyclesRender first;
    ASSERT_TRUE(render(&first, 1.));
    EXPECT_TRUE(first.warning.empty()) << first.warning;
    const float* one = pixelAt(first, kSize / 2, kSize / 2);
    EXPECT_GT(one[0], 2.f * one[1]) << "frame 1: red " << one[0] << ", green " << one[1];
    EXPECT_GT(one[0], 2.f * one[2]) << "frame 1: red " << one[0] << ", blue " << one[2];

    CyclesRender second;
    ASSERT_TRUE(render(&second, 2.));
    EXPECT_TRUE(second.warning.empty()) << second.warning;
    const float* two = pixelAt(second, kSize / 2, kSize / 2);
    EXPECT_GT(two[1], 2.f * two[0]) << "frame 2: red " << two[0] << ", green " << two[1];
    EXPECT_GT(two[1], 2.f * two[2]) << "frame 2: green " << two[1] << ", blue " << two[2];
}

// A builder's colour Parameter, keyed red at frame 1 and green at frame 2, drives an emission.
TEST_F(USDRenderCyclesShadersTest, AnAnimatedParameterDrivesAShaderInputOverTime)
{
    if (!CyclesTestUtils::cyclesOrSkip()) {
        return;
    }
    ASSERT_TRUE(buildGraph(kPlaneFixture, kPlane));
    NodePtr parameter = shader(PLUGINID_NATRON_SHADERPARAMETER);
    NodePtr emission = shader("cycles_emission");
    ASSERT_TRUE(parameter && emission);
    ASSERT_TRUE(setText(parameter, kShaderParameterParamType, std::string("color")));
    KnobColorPtr tint = std::dynamic_pointer_cast<KnobColor>(shaderEffect(parameter)->getAttributeKnob(kShaderParameterParamColorValue));
    ASSERT_TRUE(tint != nullptr);
    const double red[] = { 1., 0., 0. };
    const double green[] = { 0., 1., 0. };
    for (int c = 0; c < 3; ++c) {
        tint->setValueAtTime(1., red[c], ViewSpec::all(), c);
        tint->setValueAtTime(2., green[c], ViewSpec::all(), c);
    }
    ASSERT_TRUE(set(emission, "strength", { 1. }));
    ASSERT_TRUE(connect(parameter, std::string(), emission, "color"));
    ASSERT_TRUE(connectTerminal(emission, "emission", "cycles_surface"));

    CyclesRender first;
    ASSERT_TRUE(render(&first, 1.));
    EXPECT_TRUE(first.warning.empty()) << first.warning;
    const float* one = pixelAt(first, kSize / 2, kSize / 2);
    EXPECT_GT(one[0], 2.f * one[1]) << "frame 1: red " << one[0] << ", green " << one[1];
    EXPECT_GT(one[0], 2.f * one[2]) << "frame 1: red " << one[0] << ", blue " << one[2];

    CyclesRender second;
    ASSERT_TRUE(render(&second, 2.));
    const float* two = pixelAt(second, kSize / 2, kSize / 2);
    EXPECT_GT(two[1], 2.f * two[0]) << "frame 2: red " << two[0] << ", green " << two[1];
    EXPECT_GT(two[1], 2.f * two[2]) << "frame 2: green " << two[1] << ", blue " << two[2];
}

// A Float Parameter feeding a colour input reaches Cycles as a grey colour: brighter when the
// value rises, with equal channels.
TEST_F(USDRenderCyclesShadersTest, AFloatParameterFeedsAColourInputAsGrey)
{
    if (!CyclesTestUtils::cyclesOrSkip()) {
        return;
    }
    ASSERT_TRUE(buildGraph(kPlaneFixture, kPlane));
    NodePtr parameter = shader(PLUGINID_NATRON_SHADERPARAMETER);
    NodePtr emission = shader("cycles_emission");
    ASSERT_TRUE(parameter && emission);
    KnobDoublePtr level = std::dynamic_pointer_cast<KnobDouble>(shaderEffect(parameter)->getAttributeKnob(kShaderParameterParamFloatValue));
    ASSERT_TRUE(level != nullptr);
    level->setValueAtTime(1., 0.05, ViewSpec::all(), 0);
    level->setValueAtTime(2., 0.9, ViewSpec::all(), 0);
    ASSERT_TRUE(set(emission, "strength", { 1. }));
    ASSERT_TRUE(connect(parameter, std::string(), emission, "color"));
    ASSERT_TRUE(connectTerminal(emission, "emission", "cycles_surface"));

    CyclesRender dim;
    ASSERT_TRUE(render(&dim, 1.));
    EXPECT_TRUE(dim.warning.empty()) << dim.warning;
    CyclesRender bright;
    ASSERT_TRUE(render(&bright, 2.));
    const float* one = pixelAt(dim, kSize / 2, kSize / 2);
    const float* two = pixelAt(bright, kSize / 2, kSize / 2);
    EXPECT_GT(two[0], 4.f * one[0]) << "frame 1 " << one[0] << ", frame 2 " << two[0];
    EXPECT_NEAR(two[0], two[1], 0.05f);
    EXPECT_NEAR(two[0], two[2], 0.05f);
    EXPECT_GT(two[0], 0.5f);
}
