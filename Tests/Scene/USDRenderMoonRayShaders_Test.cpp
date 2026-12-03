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
#include <iostream>
#include <list>
#include <map>
#include <regex>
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

#include <pxr/base/vt/array.h>
#include <pxr/usd/usd/attribute.h>
#include <pxr/usd/usd/prim.h>
#include <pxr/usd/usd/stage.h>
#include <pxr/usd/usdShade/material.h>

#include "Scene/MoonRayShaderTestUtils.h"

#include "Engine/Curve.h"
#include "Engine/EffectInstance.h"
#include "Engine/Nodes/Scene/SceneOps.h"
#include "Engine/Nodes/Scene/Shaders/ShaderParameter.h"
#include "Engine/ScenePayload.h"

NATRON_NAMESPACE_USING
using namespace MoonRayShaderTestUtils;

namespace {
const char* const kKnownIssues = NATRON_TESTS_FIXTURES_DIR "/../Scene/MoonRayShaderKnownIssues.json";
const char* const kHalves = NATRON_TESTS_FIXTURES_DIR "/scene-moonray-halves.png";
const char* const kRejectedFixture = NATRON_TESTS_FIXTURES_DIR "/scene-moonray-rejected.usda";
// The suites the every-shader render is split across.
const int kShaderShards = 4;

// The reason the user accepted for each MoonRay shader node id that still warns when rendered.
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

// What MoonRay says when it refuses a shader the sweep leaves at its defaults because an input the
// shader cannot do without is unset there, with why that is the defaults' doing and not a fault of
// the authoring. A pattern matches a reason whole.
struct DefaultsReason {
    const char* pattern;
    const char* why;
};

const DefaultsReason kDefaultsReasons[] = {
    { "FATAL: failed to open texture file \"\" \\(\\)", "the texture's file is empty by default" },
    { "texture:  is not valid", "the texture's file is empty by default" },
    { "You must specify a valid \\.vdb filename", "the .vdb file is empty by default" },
    { "CombineNormalMap: No input normal objects provided\\.", "the normal inputs are unbound by default" },
    { "CombineNormalMap not connected properly", "the normal inputs are unbound by default" },
    { "part \"\" fail to provide primitive attribute \"scatter_tag\" required by shading network \"[^\"]*\"", "the map reads a scatter_tag primvar the box has not" },
    { "part \"\" fail to provide primitive attribute \"ref_P\" required by shading network \"[^\"]*\"", "the map reads reference positions (ref_P) the box has not" },
};

// When warning is only MoonRay's refusal of materials, every one for a reason of kDefaultsReasons,
// a line per refusal with why it is accepted; empty otherwise, a refusal list cut short included.
std::string
defaultsRefusals(const std::string& warning)
{
    static const std::string head = "MoonRay could not render these materials as authored: ";
    if (warning.compare(0, head.size(), head) != 0) {
        return std::string();
    }
    std::string ret;
    size_t at = head.size();
    for (;;) {
        bool matched = false;
        for (const DefaultsReason& reason : kDefaultsReasons) {
            const std::regex refusal(std::string("/[^ ]+ \\(") + reason.pattern + "\\)");
            std::smatch found;
            if (std::regex_search(warning.cbegin() + at, warning.cend(), found, refusal, std::regex_constants::match_continuous)) {
                ret += found.str() + ": " + reason.why + "\n";
                at += found.length();
                matched = true;
                break;
            }
        }
        if (!matched) {
            return std::string();
        }
        if (at == warning.size()) {
            return ret;
        }
        if (warning.compare(at, 2, ", ") != 0) {
            return std::string();
        }
        at += 2;
    }
}

bool
allFinite(const MoonRayRender& render)
{
    for (float v : render.rgba.pixels) {
        if (!std::isfinite(v)) {
            return false;
        }
    }

    return true;
}

// The plug-in ID of a node of the MoonRay manifest: its plugin_id, or its id when it has none.
std::string
pluginIdOf(const QJsonObject& node)
{
    const QString pluginId = node.value(QLatin1String("plugin_id")).toString();

    return (pluginId.isEmpty() ? node.value(QLatin1String("id")).toString() : pluginId).toStdString();
}
} // anon namespace

class USDRenderMoonRayShadersTest
    : public MoonRayShaderTest {
protected:
    // What rendering a shader on its terminal brings that the plain DwaBaseMaterial baseline did
    // not: the node's warning, the delegate's warnings and pixels that are not finite. Empty when
    // clean. A node warning that only refuses the shader's unset inputs at its defaults is no
    // problem: its refusals go to *accepted instead.
    std::string problemsOf(const MoonRayRender& render,
                           const MoonRayRender& baseline,
                           std::string* accepted)
    {
        std::ostringstream ret;
        accepted->clear();
        if (!render.warning.empty() && (render.warning != baseline.warning)) {
            *accepted = defaultsRefusals(render.warning);
            if (accepted->empty()) {
                ret << "node warning: " << render.warning << "\n";
            }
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

    // Wires a node of pluginId into the material by its kind: a material to the surface terminal,
    // a displacement or volume to its own terminal, a normal map to the input normal of a
    // DwaBaseMaterial on the surface, and a map to the first colour or number of that material it
    // connects to. The nodes made are added to made. False, with *why set, for a node no terminal
    // can take.
    bool wire(const std::string& pluginId,
              const std::string& kind,
              std::vector<NodePtr>* made,
              std::string* why)
    {
        NodePtr node = shader(pluginId);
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
        if (kind == "material") {
            return bindMaterialInputs(node, made, why) && connectTerminal(node, outputs[0].name, "moonray_surface");
        }
        if (kind == "displacement") {
            return connectTerminal(node, outputs[0].name, "moonray_displacement");
        }
        if (kind == "volume") {
            return connectTerminal(node, outputs[0].name, "moonray_volume");
        }
        NodePtr material = shader("DwaBaseMaterial");
        if (!material) {
            *why = "there is no DwaBaseMaterial to show it through";

            return false;
        }
        made->push_back(material);
        NetworkNode* to = shaderEffect(material);
        const std::vector<std::string> ports = (kind == "normal_map") ? std::vector<std::string>(1, "input_normal")
                                                                      : std::vector<std::string> { "albedo", "roughness", "input_normal" };
        for (const std::string& port : ports) {
            (void)to->showPort(port);
            if (NetworkNode::checkConnection(*shaderEffect(node), outputs[0].name, *to, port) == NetworkNode::eConnectionOk) {
                return connect(node, outputs[0].name, material, port) && connectTerminal(material, "out", "moonray_surface");
            }
        }
        *why = "its output connects to no colour, number or normal of a DwaBaseMaterial";

        return false;
    }

    // A material that layers, mixes or switches others fails or shows nothing with its material
    // inputs unbound, so its first two get a plain material of the interface each takes: a hair
    // material where a hair layer is taken, a DwaBaseMaterial otherwise.
    bool bindMaterialInputs(const NodePtr& node,
                            std::vector<NodePtr>* made,
                            std::string* why)
    {
        int bound = 0;
        for (const NetworkAttribute& attribute : shaderEffect(node)->layout().attributes) {
            if (bound == 2) {
                break;
            }
            if (!attribute.portOnly || (attribute.port.typeClass != PortTypeClass::Closure)) {
                continue;
            }
            const std::string feeder = (attribute.port.type == "DwaBaseHairLayerable") ? "HairMaterial_v3" : "DwaBaseMaterial";
            NodePtr material = shader(feeder);
            if (!material) {
                *why = "there is no " + feeder + " to bind to " + attribute.name;

                return false;
            }
            made->push_back(material);
            if (!connect(material, "out", node, attribute.name)) {
                *why = feeder + " does not bind to " + attribute.name;

                return false;
            }
            ++bound;
        }

        return true;
    }

    // Renders every MoonRay shader node whose place in the manifest is shard modulo kShaderShards on
    // its terminal; see the tests below.
    void renderEveryShaderOfShard(int shard)
    {
        if (!moonRayOrSkip()) {
            return;
        }
        ASSERT_TRUE(buildGraph(kBoxFixture, kBox));
        const std::map<std::string, std::string> known = knownIssues();
        const QJsonArray nodes = shaderManifest("moonray").value(QLatin1String("nodes")).toArray();
        ASSERT_GT(nodes.size(), 0);
        MoonRayRender baseline;
        {
            NodePtr material = shader("DwaBaseMaterial");
            ASSERT_TRUE(connectTerminal(material, "out", "moonray_surface"));
            ASSERT_TRUE(render(&baseline));
            EXPECT_TRUE(baseline.warning.empty()) << baseline.warning;
            material->destroyNode(true, false);
        }
        std::set<std::string> ids;
        std::set<std::string> rendered;
        std::map<std::string, std::string> problems;
        for (int i = 0; i < nodes.size(); ++i) {
            const QJsonObject node = nodes[i].toObject();
            const std::string id = node.value(QLatin1String("id")).toString().toStdString();
            const std::string kind = node.value(QLatin1String("kind")).toString().toStdString();
            ids.insert(id);
            if (i % kShaderShards != shard) {
                continue;
            }
            rendered.insert(id);
            SCOPED_TRACE(id);
            // The watchdog keeps the phase's pointer, past this test's locals.
            static std::list<std::string> phases;
            phases.push_back("shader " + id);
            TestWatchdog::setPhase(phases.back().c_str());
            std::vector<NodePtr> made;
            std::string why;
            std::string result = "clean";
            if (!wire(pluginIdOf(node), kind, &made, &why)) {
                problems[id] = "no terminal takes it: " + why + "\n";
                result = problems[id];
            } else {
                MoonRayRender image;
                std::string failure;
                if (render(&image, &failure)) {
                    std::string accepted;
                    const std::string found = problemsOf(image, baseline, &accepted);
                    if (!found.empty()) {
                        problems[id] = found;
                        result = found;
                    } else if (!accepted.empty()) {
                        result = "refused at its defaults only:\n" + accepted;
                    }
                } else {
                    problems[id] = "the render failed: " + failure + "\n";
                    result = problems[id];
                }
            }
            std::cout << "[ moonray  ] " << id << " (" << kind << "): " << result << (result == "clean" ? "\n" : "") << std::flush;
            for (const NodePtr& n : made) {
                n->destroyNode(true, false);
            }
        }
        for (const std::pair<const std::string, std::string>& problem : problems) {
            EXPECT_TRUE(known.count(problem.first)) << problem.first << " renders with\n"
                                                    << problem.second;
        }
        for (const std::pair<const std::string, std::string>& issue : known) {
            if (shard == 0) {
                EXPECT_TRUE(ids.count(issue.first)) << kKnownIssues << " lists " << issue.first << ", which is no MoonRay shader node";
            }
            EXPECT_TRUE(!rendered.count(issue.first) || problems.count(issue.first)) << issue.first << " now renders clean: remove it from " << kKnownIssues
                                                                                     << " (\"" << issue.second << "\")";
        }
    }

    // The material the builder authors, composed.
    PXR_NS::UsdStageRefPtr builderStage()
    {
        ScenePayload payload;
        std::string error;
        EXPECT_EQ(EffectInstance::eRenderRoIRetCodeOk, _builder->getEffectInstance()->evaluateScene(EffectInstance::EvaluateSceneArgs(1., ViewIdx(0)), &payload, &error)) << error;

        return SceneOps::compose(payload);
    }
};

// Every MoonRay shader node renders on its terminal with nothing for the node or the delegate to
// warn about, but those listed in MoonRayShaderKnownIssues.json with the reason the user accepted,
// and those MoonRay refuses only for an input left unset at the shader's defaults (kDefaultsReasons).
// A listed node that renders clean is a stale entry and fails too, so the list only shrinks. The
// result of each node is printed. Each render starts a MoonRay render process, so the shaders are
// split across suites, each its own ctest entry within the suite timeout and the watchdog's limit.
class USDRenderMoonRayEveryShader1Test
    : public USDRenderMoonRayShadersTest {
};
class USDRenderMoonRayEveryShader2Test
    : public USDRenderMoonRayShadersTest {
};
class USDRenderMoonRayEveryShader3Test
    : public USDRenderMoonRayShadersTest {
};
class USDRenderMoonRayEveryShader4Test
    : public USDRenderMoonRayShadersTest {
};

TEST_F(USDRenderMoonRayEveryShader1Test, RendersOnItsTerminalWithoutWarnings)
{
    renderEveryShaderOfShard(0);
}

TEST_F(USDRenderMoonRayEveryShader2Test, RendersOnItsTerminalWithoutWarnings)
{
    renderEveryShaderOfShard(1);
}

TEST_F(USDRenderMoonRayEveryShader3Test, RendersOnItsTerminalWithoutWarnings)
{
    renderEveryShaderOfShard(2);
}

TEST_F(USDRenderMoonRayEveryShader4Test, RendersOnItsTerminalWithoutWarnings)
{
    renderEveryShaderOfShard(3);
}

// A material with a MoonRay surface and a universal one is authored in the moonray render context,
// and MoonRay renders that surface: the plane is the DwaBaseMaterial's green, not the preview
// surface's red.
TEST_F(USDRenderMoonRayShadersTest, TheMoonRaySurfaceWinsOverTheUniversalOne)
{
    if (!moonRayOrSkip()) {
        return;
    }
    ASSERT_TRUE(buildGraph(kPlaneFixture, kPlane));
    NodePtr dwa = shader("DwaBaseMaterial");
    NodePtr preview = shader("preview_UsdPreviewSurface");
    ASSERT_TRUE(dwa && preview);
    ASSERT_TRUE(set(dwa, "albedo", { 0.1, 0.8, 0.1 }));
    ASSERT_TRUE(set(preview, "diffuseColor", { 0.8, 0.1, 0.1 }));
    ASSERT_TRUE(connectTerminal(dwa, "out", "moonray_surface"));
    ASSERT_TRUE(connectTerminal(preview, "surface", "preview_surface"));

    const PXR_NS::UsdStageRefPtr stage = builderStage();
    ASSERT_TRUE(bool(stage));
    const PXR_NS::UsdShadeMaterial material(stage->GetPrimAtPath(PXR_NS::SdfPath(kMaterialPath)));
    ASSERT_TRUE(bool(material));
    EXPECT_TRUE(material.GetSurfaceOutput(PXR_NS::TfToken("moonray")).HasConnectedSource());
    EXPECT_TRUE(material.GetSurfaceOutput().HasConnectedSource());

    MoonRayRender rendered;
    ASSERT_TRUE(render(&rendered));
    EXPECT_TRUE(rendered.warning.empty()) << rendered.warning;
    const float* centre = pixelAt(rendered, kSize / 2, kSize / 2);
    EXPECT_GT(centre[1], 2.f * centre[0]) << "red " << centre[0] << ", green " << centre[1];
}

// A file input is authored as an asset path, which MoonRay reads as the resolved file: the plane
// shows the image's red half on its left and its green half on its right.
TEST_F(USDRenderMoonRayShadersTest, AnImageMapReadsItsAssetPath)
{
    if (!moonRayOrSkip()) {
        return;
    }
    ASSERT_TRUE(buildGraph(kPlaneFixture, kPlane));
    NodePtr image = shader("ImageMap");
    NodePtr dwa = shader("DwaBaseMaterial");
    ASSERT_TRUE(image && dwa);
    ASSERT_TRUE(setText(image, "texture", std::string(kHalves)));
    ASSERT_TRUE(connect(image, "out", dwa, "albedo"));
    ASSERT_TRUE(connectTerminal(dwa, "out", "moonray_surface"));

    MoonRayRender rendered;
    ASSERT_TRUE(render(&rendered));
    EXPECT_TRUE(rendered.warning.empty()) << rendered.warning;
    const float* left = pixelAt(rendered, 14, kSize / 2);
    const float* right = pixelAt(rendered, 34, kSize / 2);
    EXPECT_GT(left[0], 2.f * left[1]) << "left: red " << left[0] << ", green " << left[1];
    EXPECT_GT(right[1], 2.f * right[0]) << "right: red " << right[0] << ", green " << right[1];
}

// A menu is authored by the name of its entry, which MoonRay takes as the entry's value: turning
// a ramp from running along v to running along u changes the plane.
TEST_F(USDRenderMoonRayShadersTest, AMenuEntryReachesItsMoonRayValue)
{
    if (!moonRayOrSkip()) {
        return;
    }
    ASSERT_TRUE(buildGraph(kPlaneFixture, kPlane));
    NodePtr ramp = shader("RampMap");
    NodePtr dwa = shader("DwaBaseMaterial");
    ASSERT_TRUE(ramp && dwa);
    ASSERT_TRUE(connect(ramp, "out", dwa, "albedo"));
    ASSERT_TRUE(connectTerminal(dwa, "out", "moonray_surface"));
    MoonRayRender alongV;
    ASSERT_TRUE(render(&alongV));
    EXPECT_TRUE(alongV.warning.empty()) << alongV.warning;

    ASSERT_TRUE(setText(ramp, "ramp_type", std::string("u")));
    MoonRayRender alongU;
    ASSERT_TRUE(render(&alongU));
    EXPECT_TRUE(alongU.warning.empty()) << alongU.warning;
    EXPECT_GT(meanDifference(alongV, alongU), 0.01);
}

// A ramp is authored as the positions, values and interpolations arrays MoonRay reads, one entry
// per control point of its curve knob: adding a white point to the middle of a dark ramp adds an
// entry to each and brightens the plane.
TEST_F(USDRenderMoonRayShadersTest, AnEditedRampIsAuthoredAsItsArrays)
{
    if (!moonRayOrSkip()) {
        return;
    }
    ASSERT_TRUE(buildGraph(kPlaneFixture, kPlane));
    NodePtr ramp = shader("RampMap");
    NodePtr dwa = shader("DwaBaseMaterial");
    ASSERT_TRUE(ramp && dwa);
    ASSERT_TRUE(connect(ramp, "out", dwa, "albedo"));
    ASSERT_TRUE(connectTerminal(dwa, "out", "moonray_surface"));
    MoonRayRender before;
    ASSERT_TRUE(render(&before));

    const KnobParametricPtr curves = std::dynamic_pointer_cast<KnobParametric>(shaderEffect(ramp)->getAttributeKnob("positions"));
    ASSERT_TRUE(bool(curves));
    int points = 0;
    ASSERT_EQ(eStatusOK, curves->getNControlPoints(0, &points));
    for (int d = 0; d < curves->getDimension(); ++d) {
        ASSERT_EQ(eStatusOK, curves->addControlPoint(eValueChangedReasonUserEdited, d, 0.5, 1., eKeyframeTypeLinear));
    }

    const PXR_NS::UsdStageRefPtr stage = builderStage();
    ASSERT_TRUE(bool(stage));
    const PXR_NS::UsdPrim prim = stage->GetPrimAtPath(PXR_NS::SdfPath(std::string(kMaterialPath) + "/moonray/" + ramp->getScriptName_mt_safe()));
    ASSERT_TRUE(bool(prim)) << "the builder authored no ramp";
    PXR_NS::VtFloatArray positions;
    PXR_NS::VtVec3fArray colors;
    PXR_NS::VtIntArray interpolations;
    EXPECT_TRUE(prim.GetAttribute(PXR_NS::TfToken("inputs:positions")).Get(&positions));
    EXPECT_TRUE(prim.GetAttribute(PXR_NS::TfToken("inputs:colors")).Get(&colors));
    EXPECT_TRUE(prim.GetAttribute(PXR_NS::TfToken("inputs:interpolations")).Get(&interpolations));
    EXPECT_EQ((std::size_t)points + 1, positions.size());
    EXPECT_EQ(positions.size(), colors.size());
    EXPECT_EQ(positions.size(), interpolations.size());
    for (std::size_t i = 0; i < positions.size(); ++i) {
        if (positions[i] == 0.5f) {
            EXPECT_EQ(PXR_NS::GfVec3f(1.f, 1.f, 1.f), colors[i]);
            EXPECT_EQ(1, interpolations[i]);
        }
    }

    MoonRayRender after;
    ASSERT_TRUE(render(&after));
    EXPECT_TRUE(after.warning.empty()) << after.warning;
    EXPECT_GT(meanDifference(before, after), 0.01);
}

// What MoonRay cannot take of a material reaches the render node's warning, naming the material and
// each part: an attribute its shader lacks, a menu value the shader lacks and a shader MoonRay does
// not have. It is not reported as a material MoonRay could not render, and the rest still renders.
TEST_F(USDRenderMoonRayShadersTest, WhatTheDelegateRejectsIsNamedInTheNodeWarning)
{
    if (!moonRayOrSkip()) {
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
    ASSERT_TRUE(selectEntry(renderer, kMoonRayRendererId));
    connectNodes(read, settings, 0, true);
    connectNodes(settings, _render, 0, true);
    ASSERT_TRUE(RenderSettingsTestUtils::configure(settings, kCamera, kSize, kSize));

    MoonRayRender rendered;
    ASSERT_TRUE(render(&rendered));
    const std::string& warning = rendered.warning;
    for (const char* part : { "MoonRay could not take all of the material /World/Looks/Bad", "not_an_attribute", "'sideways'", "NoSuchShader" }) {
        EXPECT_NE(std::string::npos, warning.find(part)) << "the warning does not name " << part << ":\n"
                                                         << warning;
    }
    EXPECT_EQ(std::string::npos, warning.find("could not render these materials")) << warning;
    EXPECT_NEAR(1.f, pixelAt(rendered, kSize / 2, kSize / 2)[3], 1e-3f);
}

// A material's interface input (inputs:tint on the Material prim) with time samples drives a MoonRay
// shader input through a connection: the render follows the samples, red at frame 1, green at frame 2.
TEST_F(USDRenderMoonRayShadersTest, AnInterfaceInputDrivesAShaderInputOverTime)
{
    if (!moonRayOrSkip()) {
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
        "            token outputs:moonray:surface.connect = </World/Looks/Mat/Dwa.outputs:out>\n"
        "\n"
        "            def Shader \"Dwa\"\n"
        "            {\n"
        "                uniform token info:id = \"DwaBaseMaterial\"\n"
        "                color3f inputs:albedo.connect = </World/Looks/Mat.inputs:tint>\n"
        "                token outputs:out\n"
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
        "\n"
        "    def DistantLight \"Sun\"\n"
        "    {\n"
        "        float inputs:intensity = 48000\n"
        "        float inputs:angle = 0.5\n"
        "        float3 xformOp:rotateXYZ = (-35, 25, 0)\n"
        "        uniform token[] xformOpOrder = [\"xformOp:rotateXYZ\"]\n"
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
    ASSERT_TRUE(selectEntry(renderer, kMoonRayRendererId));
    connectNodes(read, settings, 0, true);
    connectNodes(settings, _render, 0, true);
    ASSERT_TRUE(RenderSettingsTestUtils::configure(settings, kCamera, kSize, kSize));

    MoonRayRender first;
    ASSERT_TRUE(render(&first, nullptr, 1.));
    EXPECT_TRUE(first.warning.empty()) << first.warning;
    const float* one = pixelAt(first, kSize / 2, kSize / 2);
    EXPECT_GT(one[0], 2.f * one[1]) << "frame 1: red " << one[0] << ", green " << one[1];
    EXPECT_GT(one[0], 2.f * one[2]) << "frame 1: red " << one[0] << ", blue " << one[2];

    MoonRayRender second;
    ASSERT_TRUE(render(&second, nullptr, 2.));
    EXPECT_TRUE(second.warning.empty()) << second.warning;
    const float* two = pixelAt(second, kSize / 2, kSize / 2);
    EXPECT_GT(two[1], 2.f * two[0]) << "frame 2: red " << two[0] << ", green " << two[1];
    EXPECT_GT(two[1], 2.f * two[2]) << "frame 2: green " << two[1] << ", blue " << two[2];
}

// A builder's colour Parameter, keyed red at frame 1 and green at frame 2, drives a material's albedo.
TEST_F(USDRenderMoonRayShadersTest, AnAnimatedParameterDrivesAShaderInputOverTime)
{
    if (!moonRayOrSkip()) {
        return;
    }
    ASSERT_TRUE(buildGraph(kPlaneFixture, kPlane));
    NodePtr parameter = shader(PLUGINID_NATRON_SHADERPARAMETER);
    NodePtr dwa = shader("DwaBaseMaterial");
    ASSERT_TRUE(parameter && dwa);
    ASSERT_TRUE(setText(parameter, kShaderParameterParamType, std::string("color")));
    KnobColorPtr tint = std::dynamic_pointer_cast<KnobColor>(shaderEffect(parameter)->getAttributeKnob(kShaderParameterParamColorValue));
    ASSERT_TRUE(tint != nullptr);
    const double red[] = { 0.8, 0.05, 0.05 };
    const double green[] = { 0.05, 0.8, 0.05 };
    for (int c = 0; c < 3; ++c) {
        tint->setValueAtTime(1., red[c], ViewSpec::all(), c);
        tint->setValueAtTime(2., green[c], ViewSpec::all(), c);
    }
    ASSERT_TRUE(connect(parameter, std::string(), dwa, "albedo"));
    ASSERT_TRUE(connectTerminal(dwa, "out", "moonray_surface"));

    MoonRayRender first;
    ASSERT_TRUE(render(&first, nullptr, 1.));
    EXPECT_TRUE(first.warning.empty()) << first.warning;
    const float* one = pixelAt(first, kSize / 2, kSize / 2);
    EXPECT_GT(one[0], 2.f * one[1]) << "frame 1: red " << one[0] << ", green " << one[1];
    EXPECT_GT(one[0], 2.f * one[2]) << "frame 1: red " << one[0] << ", blue " << one[2];

    MoonRayRender second;
    ASSERT_TRUE(render(&second, nullptr, 2.));
    const float* two = pixelAt(second, kSize / 2, kSize / 2);
    EXPECT_GT(two[1], 2.f * two[0]) << "frame 2: red " << two[0] << ", green " << two[1];
    EXPECT_GT(two[1], 2.f * two[2]) << "frame 2: green " << two[1] << ", blue " << two[2];
}

// A Float Parameter feeding a colour input reaches MoonRay as a grey albedo: brighter when the
// value rises, with near-equal channels.
TEST_F(USDRenderMoonRayShadersTest, AFloatParameterFeedsAColourInputAsGrey)
{
    if (!moonRayOrSkip()) {
        return;
    }
    ASSERT_TRUE(buildGraph(kPlaneFixture, kPlane));
    NodePtr parameter = shader(PLUGINID_NATRON_SHADERPARAMETER);
    NodePtr dwa = shader("DwaBaseMaterial");
    ASSERT_TRUE(parameter && dwa);
    KnobDoublePtr level = std::dynamic_pointer_cast<KnobDouble>(shaderEffect(parameter)->getAttributeKnob(kShaderParameterParamFloatValue));
    ASSERT_TRUE(level != nullptr);
    level->setValueAtTime(1., 0.05, ViewSpec::all(), 0);
    level->setValueAtTime(2., 0.9, ViewSpec::all(), 0);
    ASSERT_TRUE(connect(parameter, std::string(), dwa, "albedo"));
    ASSERT_TRUE(connectTerminal(dwa, "out", "moonray_surface"));

    MoonRayRender dim;
    ASSERT_TRUE(render(&dim, nullptr, 1.));
    EXPECT_TRUE(dim.warning.empty()) << dim.warning;
    MoonRayRender bright;
    ASSERT_TRUE(render(&bright, nullptr, 2.));
    const float* one = pixelAt(dim, kSize / 2, kSize / 2);
    const float* two = pixelAt(bright, kSize / 2, kSize / 2);
    EXPECT_GT(two[0], 4.f * one[0]) << "frame 1 " << one[0] << ", frame 2 " << two[0];
    EXPECT_NEAR(1.f, two[1] / std::max(two[0], 1e-6f), 0.1f) << "red " << two[0] << ", green " << two[1];
    EXPECT_NEAR(1.f, two[2] / std::max(two[0], 1e-6f), 0.1f) << "red " << two[0] << ", blue " << two[2];
}
