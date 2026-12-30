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
#include <fstream>
#include <functional>
#include <iostream>
#include <list>
#include <map>
#include <set>
#include <sstream>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include <QString>
#include <QTemporaryDir>

#ifdef emit
#define NATRON_USDRENDERCYCLESMTLX_TEST_RESTORE_EMIT
#undef emit
#endif
#include <pxr/imaging/hd/dataSourceMaterialNetworkInterface.h>
#include <pxr/imaging/hd/materialNetworkInterface.h>
#include <pxr/imaging/hd/materialSchema.h>
#include <pxr/imaging/hd/sceneIndex.h>
#include <pxr/usd/sdf/path.h>
#include <pxr/usd/usd/stage.h>
#include <pxr/usdImaging/usdImaging/sceneIndices.h>
#include <pxr/usdImaging/usdImaging/stageSceneIndex.h>
#ifdef NATRON_USDRENDERCYCLESMTLX_TEST_RESTORE_EMIT
#undef NATRON_USDRENDERCYCLESMTLX_TEST_RESTORE_EMIT
#define emit
#endif

#include "BaseTest.h"
#include "CyclesTestUtils.h"
#include "Engine/EffectInstance.h"
#include "Engine/ImageLayerDesc.h"
#include "Engine/KnobFile.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Scene/CyclesAovs.h"
#include "Engine/Nodes/Scene/HydraRenderImpl.h"
#include "Engine/Nodes/Scene/LiveTextureStore.h"
#include "Engine/Nodes/Scene/Mtlx/MtlxCyclesBackend.h"
#include "Engine/Nodes/Scene/Mtlx/MtlxCyclesSurfaces.h"
#include "Engine/Nodes/Scene/Mtlx/MtlxLibrary.h"
#include "Engine/Nodes/Scene/Mtlx/MtlxSceneIndex.h"
#include "Engine/Nodes/Scene/SceneQueryPool.h"
#include "Engine/Nodes/Scene/USDRead.h"
#include "Engine/Nodes/Scene/USDRender.h"
#include "Engine/Nodes/Scene/USDRenderSettings.h"
#include "Engine/ViewIdx.h"
#include "RenderBothWays.h"
#include "RenderSettingsTestUtils.h"

NATRON_NAMESPACE_USING
PXR_NAMESPACE_USING_DIRECTIVE

namespace {
const int kSize = 32;
const char* const kCamera = "/World/Cam";

std::string
messageOf(const NodePtr& node)
{
    QString message;
    int type = 0;
    node->getPersistentMessage(&message, &type, false);

    return message.toStdString();
}

// The network the Cycles backend translates the material on a stage file into, one line per node
// with its type, parameters and connections, for failure messages. The delegate sees this network
// after the live-texture filter has acted on it.
std::string
describeTranslation(const std::string& stagePath,
                    const char* materialPath)
{
    const UsdStageRefPtr stage = UsdStage::Open(stagePath);
    if (!stage) {
        return "cannot open " + stagePath;
    }
    const UsdImagingSceneIndices indices = UsdImagingCreateSceneIndices(UsdImagingCreateSceneIndicesInfo());
    indices.stageSceneIndex->SetStage(stage);
    indices.stageSceneIndex->ApplyPendingUpdates();
    const MtlxSceneIndexRefPtr index = MtlxSceneIndex::New(indices.finalSceneIndex, mtlxCyclesBackend(), nullptr);
    const SdfPath path(materialPath);
    const HdSceneIndexPrim prim = index->GetPrim(path);
    const HdContainerDataSourceHandle material = prim.dataSource ? HdContainerDataSource::Cast(prim.dataSource->Get(HdMaterialSchemaTokens->material)) : HdContainerDataSourceHandle();
    const HdContainerDataSourceHandle network = material ? HdContainerDataSource::Cast(material->Get(TfToken(kMtlxCyclesContext))) : HdContainerDataSourceHandle();
    if (!network) {
        return std::string("no translated network at ") + materialPath;
    }
    HdDataSourceMaterialNetworkInterface read(path, network, HdContainerDataSourceHandle());
    std::ostringstream out;
    for (const TfToken& terminal : read.GetTerminalNames()) {
        const HdMaterialNetworkInterface::InputConnection upstream = read.GetTerminalConnection(terminal).second;
        out << "terminal " << terminal << " <- " << upstream.upstreamNodeName << '.' << upstream.upstreamOutputName << '\n';
    }
    for (const TfToken& node : read.GetNodeNames()) {
        out << node << " -> " << read.GetNodeType(node) << '\n';
        for (const TfToken& parameter : read.GetAuthoredNodeParameterNames(node)) {
            out << "    " << parameter << " = " << read.GetNodeParameterValue(node, parameter) << '\n';
        }
        for (const TfToken& input : read.GetNodeInputConnectionNames(node)) {
            for (const HdMaterialNetworkInterface::InputConnection& c : read.GetNodeInputConnection(node, input)) {
                out << "    " << input << " <- " << c.upstreamNodeName << '.' << c.upstreamOutputName << '\n';
            }
        }
    }

    return out.str();
}

// Whether the node holds a warning or error; an info message only notes an approximated input.
bool
hasWarning(const NodePtr& node)
{
    QString message;
    int type = 0;
    node->getPersistentMessage(&message, &type, false);

    return node->hasPersistentMessage() && type != eMessageTypeInfo;
}

// A sphere under a white dome, so a diffuse surface reads its base colour back.
const char* const kStage = "#usda 1.0\n(\n    defaultPrim = \"World\"\n    metersPerUnit = 1\n    upAxis = \"Y\"\n)\n\n"
                           "def Xform \"World\"\n{\n"
                           "    def Camera \"Cam\"\n    {\n        float focalLength = 35\n        float horizontalAperture = 36\n"
                           "        float verticalAperture = 36\n        float2 clippingRange = (0.1, 100)\n"
                           "        double3 xformOp:translate = (0, 0, 6)\n        uniform token[] xformOpOrder = [\"xformOp:translate\"]\n    }\n"
                           "    def DomeLight \"Fill\"\n    {\n        float inputs:intensity = 1\n    }\n"
                           "    def Sphere \"Ball\" (\n        prepend apiSchemas = [\"MaterialBindingAPI\"]\n    )\n    {\n"
                           "        double radius = 1.5\n        rel material:binding = </MaterialX/Materials/Mat>\n    }\n}\n\n"
                           "def Scope \"MaterialX\" (\n    references = @./material.mtlx@</MaterialX>\n)\n{\n}\n";

std::string
surfaceDocument(const std::string& nodes,
                const std::string& baseColor)
{
    return "<?xml version=\"1.0\"?>\n<materialx version=\"1.39\" colorspace=\"lin_rec709\">\n" + nodes
        + "  <standard_surface name=\"Surface\" type=\"surfaceshader\">\n" + baseColor
        + "    <input name=\"specular_roughness\" type=\"float\" value=\"0.6\" />\n"
          "  </standard_surface>\n"
          "  <surfacematerial name=\"Mat\" type=\"material\">\n"
          "    <input name=\"surfaceshader\" type=\"surfaceshader\" nodename=\"Surface\" />\n"
          "  </surfacematerial>\n</materialx>\n";
}

const char* const kConstantTimesHalf = "  <constant name=\"Base\" type=\"color3\">\n"
                                       "    <input name=\"value\" type=\"color3\" value=\"0.5, 0.5, 0.5\" />\n  </constant>\n"
                                       "  <multiply name=\"Product\" type=\"color3\">\n"
                                       "    <input name=\"in1\" type=\"color3\" nodename=\"Base\" />\n"
                                       "    <input name=\"in2\" type=\"color3\" value=\"0.5, 0.5, 0.5\" />\n  </multiply>\n";

const char* const kProductAsBaseColor = "    <input name=\"base_color\" type=\"color3\" nodename=\"Product\" />\n";

std::string
literalBaseColor(const char* value)
{
    return std::string("    <input name=\"base_color\" type=\"color3\" value=\"") + value + "\" />\n";
}

// flake2d is implemented only in shading-language source, with no nodegraph the translator could
// inline, so a material using it cannot be translated.
const char* const kNoiseNode = "  <flake2d name=\"Flake\" type=\"multioutput\" />\n"
                               "  <convert name=\"Noise\" type=\"color3\">\n"
                               "    <input name=\"in\" type=\"float\" nodename=\"Flake\" output=\"rand\" />\n"
                               "  </convert>\n";
const char* const kNoiseAsBaseColor = "    <input name=\"base_color\" type=\"color3\" nodename=\"Noise\" />\n";

std::string
materialDocument(const std::string& category,
                 const std::string& inputs)
{
    return "<?xml version=\"1.0\"?>\n<materialx version=\"1.39\" colorspace=\"lin_rec709\">\n  <" + category
        + " name=\"Surface\" type=\"surfaceshader\">\n" + inputs + "  </" + category + ">\n"
                                                                                       "  <surfacematerial name=\"Mat\" type=\"material\">\n"
                                                                                       "    <input name=\"surfaceshader\" type=\"surfaceshader\" nodename=\"Surface\" />\n"
                                                                                       "  </surfacematerial>\n</materialx>\n";
}

std::string
input(const char* name,
      const char* type,
      const char* value)
{
    return std::string("    <input name=\"") + name + "\" type=\"" + type + "\" value=\"" + value + "\" />\n";
}

std::string
number(const char* name,
       const char* value)
{
    return input(name, "float", value);
}

std::string
rgb(const char* name,
    const char* value)
{
    return input(name, "color3", value);
}

std::string
integer(const char* name,
        const char* value)
{
    return input(name, "integer", value);
}

enum class Check {
    Neutral, // grey between lo and hi
    Red, // red at least lo times the larger of green and blue
    Ordered, // red above green above blue, red at least lo times blue
    Green, // green above lo, red and blue small beside it
    Clear, // alpha under 0.1
    Opaque, // alpha over 0.9
    Finite // renders with no fallback
};

struct Expectation {
    const char* name;
    const char* category;
    std::string inputs;
    Check check;
    float lo;
    float hi;
};

// One sphere per surface at its defaults and with one lobe set away from them, under a white dome.
// The thresholds are loose: they tell a lobe that took effect from one that was dropped.
std::vector<Expectation>
surfaceExpectations()
{
    return {
        { "standard defaults", "standard_surface", std::string(), Check::Neutral, 0.3f, 1.2f },
        { "standard red base", "standard_surface", rgb("base_color", "1, 0, 0") + number("base", "1"), Check::Red, 3.f, 0.f },
        { "standard metal", "standard_surface", number("metalness", "1") + rgb("base_color", "0.9, 0.5, 0.1") + number("specular_roughness", "0.6"), Check::Ordered, 2.f, 0.f },
        { "standard red glass", "standard_surface", number("transmission", "1") + rgb("transmission_color", "1, 0, 0"), Check::Red, 2.f, 0.f },
        { "standard red coat", "standard_surface", rgb("base_color", "1, 1, 1") + number("coat", "1") + rgb("coat_color", "1, 0, 0"), Check::Red, 2.f, 0.f },
        { "standard red subsurface", "standard_surface", number("subsurface", "1") + rgb("subsurface_color", "1, 0, 0") + number("subsurface_scale", "0.1"), Check::Red, 1.5f, 0.f },
        { "standard emission", "standard_surface", number("base", "0") + number("emission", "1") + rgb("emission_color", "0, 1, 0"), Check::Green, 0.5f, 0.f },
        { "standard clear", "standard_surface", rgb("opacity", "0, 0, 0"), Check::Clear, 0.f, 0.f },
        { "standard sheen", "standard_surface", number("sheen", "1") + rgb("sheen_color", "1, 1, 1"), Check::Finite, 0.f, 0.f },
        { "standard thin film", "standard_surface", number("thin_film_thickness", "400") + number("metalness", "1"), Check::Finite, 0.f, 0.f },
        { "standard anisotropy", "standard_surface", number("specular_anisotropy", "0.8") + number("specular_rotation", "0.25") + number("metalness", "1"), Check::Finite, 0.f, 0.f },
        { "standard dropped inputs", "standard_surface", number("transmission", "0.5") + number("transmission_depth", "1") + number("transmission_dispersion", "0.5") + number("coat", "0.5") + number("coat_anisotropy", "0.5") + number("coat_affect_color", "1"), Check::Finite, 0.f, 0.f },
        { "standard thin walled", "standard_surface", input("thin_walled", "boolean", "true") + number("transmission", "1"), Check::Finite, 0.f, 0.f },

        { "open_pbr defaults", "open_pbr_surface", std::string(), Check::Neutral, 0.3f, 1.2f },
        { "open_pbr red base", "open_pbr_surface", rgb("base_color", "1, 0, 0"), Check::Red, 3.f, 0.f },
        { "open_pbr metal", "open_pbr_surface", number("base_metalness", "1") + rgb("base_color", "0.9, 0.5, 0.1") + number("specular_roughness", "0.6"), Check::Ordered, 2.f, 0.f },
        { "open_pbr red glass", "open_pbr_surface", number("transmission_weight", "1") + rgb("transmission_color", "1, 0, 0"), Check::Red, 2.f, 0.f },
        { "open_pbr red coat", "open_pbr_surface", rgb("base_color", "1, 1, 1") + number("coat_weight", "1") + rgb("coat_color", "1, 0, 0"), Check::Red, 2.f, 0.f },
        { "open_pbr red subsurface", "open_pbr_surface", number("subsurface_weight", "1") + rgb("subsurface_color", "1, 0, 0") + number("subsurface_radius", "0.1"), Check::Red, 1.5f, 0.f },
        { "open_pbr emission", "open_pbr_surface", rgb("base_color", "0, 0, 0") + number("emission_luminance", "1") + rgb("emission_color", "0, 1, 0"), Check::Green, 0.5f, 0.f },
        { "open_pbr clear", "open_pbr_surface", number("geometry_opacity", "0"), Check::Clear, 0.f, 0.f },
        { "open_pbr fuzz", "open_pbr_surface", number("fuzz_weight", "1") + rgb("fuzz_color", "1, 1, 1"), Check::Finite, 0.f, 0.f },
        { "open_pbr thin film", "open_pbr_surface", number("thin_film_weight", "1") + number("thin_film_thickness", "0.4") + number("base_metalness", "1"), Check::Finite, 0.f, 0.f },
        { "open_pbr anisotropy", "open_pbr_surface", number("specular_roughness_anisotropy", "0.8") + number("base_metalness", "1"), Check::Finite, 0.f, 0.f },
        { "open_pbr dropped inputs", "open_pbr_surface", number("transmission_weight", "0.5") + number("transmission_depth", "1") + number("coat_weight", "0.5") + number("coat_darkening", "0.5") + number("coat_roughness_anisotropy", "0.5"), Check::Finite, 0.f, 0.f },

        { "UsdPreviewSurface defaults", "UsdPreviewSurface", std::string(), Check::Neutral, 0.1f, 0.5f },
        { "UsdPreviewSurface red diffuse", "UsdPreviewSurface", rgb("diffuseColor", "1, 0, 0"), Check::Red, 3.f, 0.f },
        { "UsdPreviewSurface metal", "UsdPreviewSurface", number("metallic", "1") + rgb("diffuseColor", "0.9, 0.5, 0.1") + number("roughness", "0.6"), Check::Ordered, 2.f, 0.f },
        { "UsdPreviewSurface red specular workflow", "UsdPreviewSurface", integer("useSpecularWorkflow", "1") + rgb("diffuseColor", "0, 0, 0") + rgb("specularColor", "1, 0, 0"), Check::Red, 4.f, 0.f },
        { "UsdPreviewSurface emission", "UsdPreviewSurface", rgb("diffuseColor", "0, 0, 0") + rgb("emissiveColor", "0, 1, 0"), Check::Green, 0.5f, 0.f },
        { "UsdPreviewSurface clear", "UsdPreviewSurface", number("opacity", "0"), Check::Clear, 0.f, 0.f },
        { "UsdPreviewSurface cutout below", "UsdPreviewSurface", number("opacity", "0.5") + number("opacityThreshold", "0.8"), Check::Clear, 0.f, 0.f },
        { "UsdPreviewSurface cutout above", "UsdPreviewSurface", number("opacity", "0.9") + number("opacityThreshold", "0.8"), Check::Opaque, 0.f, 0.f },
        { "UsdPreviewSurface clearcoat", "UsdPreviewSurface", number("clearcoat", "1") + number("clearcoatRoughness", "0.1"), Check::Finite, 0.f, 0.f },
        { "UsdPreviewSurface tangent normal", "UsdPreviewSurface", input("normal", "vector3", "0.3, 0, 0.95"), Check::Finite, 0.f, 0.f },

        { "gltf_pbr defaults", "gltf_pbr", std::string(), Check::Neutral, 0.3f, 1.2f },
        { "gltf_pbr red base", "gltf_pbr", number("metallic", "0") + rgb("base_color", "1, 0, 0"), Check::Red, 3.f, 0.f },
        { "gltf_pbr metal", "gltf_pbr", rgb("base_color", "0.9, 0.5, 0.1") + number("metallic", "1") + number("roughness", "0.6"), Check::Ordered, 2.f, 0.f },
        { "gltf_pbr red glass", "gltf_pbr", number("metallic", "0") + rgb("base_color", "1, 0, 0") + number("transmission", "1"), Check::Red, 2.f, 0.f },
        { "gltf_pbr emission", "gltf_pbr", number("metallic", "0") + rgb("base_color", "0, 0, 0") + rgb("emissive", "0, 1, 0"), Check::Green, 0.5f, 0.f },
        { "gltf_pbr opaque ignores alpha", "gltf_pbr", integer("alpha_mode", "0") + number("alpha", "0"), Check::Opaque, 0.f, 0.f },
        { "gltf_pbr blend clear", "gltf_pbr", integer("alpha_mode", "2") + number("alpha", "0"), Check::Clear, 0.f, 0.f },
        { "gltf_pbr mask below", "gltf_pbr", integer("alpha_mode", "1") + number("alpha", "0.3") + number("alpha_cutoff", "0.5"), Check::Clear, 0.f, 0.f },
        { "gltf_pbr mask above", "gltf_pbr", integer("alpha_mode", "1") + number("alpha", "0.7") + number("alpha_cutoff", "0.5"), Check::Opaque, 0.f, 0.f },
        { "gltf_pbr sheen", "gltf_pbr", number("metallic", "0") + rgb("sheen_color", "1, 1, 1") + number("sheen_roughness", "0.3"), Check::Finite, 0.f, 0.f },
        { "gltf_pbr clearcoat", "gltf_pbr", number("metallic", "0") + number("clearcoat", "1") + number("clearcoat_roughness", "0.1"), Check::Finite, 0.f, 0.f },
        { "gltf_pbr iridescence", "gltf_pbr", number("iridescence", "1") + number("iridescence_thickness", "400"), Check::Finite, 0.f, 0.f },
        { "gltf_pbr anisotropy", "gltf_pbr", number("anisotropy_strength", "0.8") + number("anisotropy_rotation", "1.5"), Check::Finite, 0.f, 0.f },

        { "disney_principled defaults", "disney_principled", std::string(), Check::Neutral, 0.08f, 0.5f },
        { "disney_principled red base", "disney_principled", rgb("baseColor", "1, 0, 0"), Check::Red, 3.f, 0.f },
        { "disney_principled metal", "disney_principled", number("metallic", "1") + rgb("baseColor", "0.9, 0.5, 0.1") + number("roughness", "0.6"), Check::Ordered, 2.f, 0.f },
        { "disney_principled red glass", "disney_principled", rgb("baseColor", "1, 0, 0") + number("specTrans", "1"), Check::Red, 2.f, 0.f },
        { "disney_principled sheen", "disney_principled", number("sheen", "1") + number("sheenTint", "0.5"), Check::Finite, 0.f, 0.f },
        { "disney_principled clearcoat", "disney_principled", number("clearcoat", "1") + number("clearcoatGloss", "0.5"), Check::Finite, 0.f, 0.f },
        { "disney_principled subsurface", "disney_principled", number("subsurface", "1") + rgb("subsurfaceDistance", "1, 0.2, 0.1"), Check::Finite, 0.f, 0.f },
        { "disney_principled anisotropy", "disney_principled", number("anisotropic", "0.8") + number("metallic", "1"), Check::Finite, 0.f, 0.f },
    };
}

float
brightness(const float* pixel)
{
    return (pixel[0] + pixel[1] + pixel[2]) / 3.f;
}

std::size_t
pixelIndex(int x,
           int y)
{
    return (std::size_t)y * (std::size_t)kSize + (std::size_t)x;
}
} // anon namespace

class USDRenderCyclesMtlxTest
    : public BaseTest {
protected:
    virtual void SetUp() OVERRIDE
    {
        BaseTest::SetUp();
        HydraRender::setRendererSettings(kRenderDelegateCyclesId, CyclesTestUtils::fixedSampling(16));
    }

    virtual void TearDown() OVERRIDE
    {
        HydraRender::setRendererSettings(kRenderDelegateCyclesId, std::map<std::string, PXR_NS::VtValue>());
        HydraRender::releaseAllCpuEngines();
        SceneQueryPool::instance().releaseIdle();
        BaseTest::TearDown();
    }

    static bool write(const QString& path,
                      const std::string& text)
    {
        std::ofstream out(path.toStdString().c_str());
        out << text;

        return bool(out);
    }

    // Renders the sphere of a stage whose material is the document, on a fresh engine; the render
    // node is kept in *render for its messages. False after a gtest failure.
    bool renderMaterial(const std::string& document,
                        std::vector<float>* rgba,
                        NodePtr* render,
                        const std::function<void()>& beforeRender = std::function<void()>(),
                        bool keepCaches = false)
    {
        HydraRender::releaseAllCpuEngines();
        const QString dir = _dir.path();
        const QString stage = dir + QString::fromUtf8("/stage") + QString::number(_files) + QString::fromUtf8(".usda");
        // A path of its own per render: the layer registry hands back a layer still open under the same path with its old contents.
        const QString materialName = QString::fromUtf8("material") + QString::number(_files) + QString::fromUtf8(".mtlx");
        const QString mtlx = dir + QString::fromUtf8("/") + materialName;
        std::string stageText = _stageText;
        for (std::size_t at = stageText.find("material.mtlx"); at != std::string::npos; at = stageText.find("material.mtlx", at)) {
            stageText.replace(at, 13, materialName.toStdString());
        }
        ++_files;
        if (!_dir.isValid() || !write(stage, stageText) || !write(mtlx, document)) {
            ADD_FAILURE() << "cannot write the stage under " << dir.toStdString();

            return false;
        }

        return renderStageFile(stage, kSize, rgba, render, beforeRender, keepCaches);
    }

    // Renders the stage file through kCamera at size x size pixels with Cycles. False after a gtest
    // failure.
    bool renderStageFile(const QString& stage,
                         int size,
                         std::vector<float>* rgba,
                         NodePtr* render,
                         const std::function<void()>& beforeRender = std::function<void()>(),
                         bool keepCaches = false)
    {
        NodePtr read = createNode(QString::fromUtf8(PLUGINID_NATRON_USDREAD));
        NodePtr settings = createNode(QString::fromUtf8(PLUGINID_NATRON_USDRENDERSETTINGS));
        *render = createNode(QString::fromUtf8(PLUGINID_NATRON_USDRENDER));
        if (!read || !settings || !*render) {
            ADD_FAILURE() << "a 3D node is not registered";

            return false;
        }
        KnobFile* file = dynamic_cast<KnobFile*>(read->getKnobByName(kUSDReadParamFile).get());
        KnobChoice* renderer = dynamic_cast<KnobChoice*>((*render)->getKnobByName(kUSDRenderParamRenderer).get());
        if (!file || !renderer) {
            ADD_FAILURE() << "USDRead or USDRender lacks a knob";

            return false;
        }
        file->setValue(stage.toStdString());
        bool found = false;
        const std::vector<ChoiceOption> entries = renderer->getEntries_mt_safe();
        for (std::size_t i = 0; i < entries.size() && !found; ++i) {
            if (entries[i].id == kRenderDelegateCyclesId) {
                renderer->setValue((int)i);
                found = true;
            }
        }
        if (!found) {
            ADD_FAILURE() << "the Renderer menu has no " << kRenderDelegateCyclesId;

            return false;
        }
        connectNodes(read, settings, 0, true);
        connectNodes(settings, *render, 0, true);
        if (_transparentBackground) {
            KnobBool* transparent = dynamic_cast<KnobBool*>(settings->getKnobByName(kUSDRenderSettingsParamTransparentBackground).get());
            if (!transparent) {
                ADD_FAILURE() << "USDRenderSettings lacks the transparent background knob";

                return false;
            }
            transparent->setValue(true);
        }
        if (!RenderSettingsTestUtils::configure(settings, kCamera, size, size)) {
            return false;
        }
        std::list<ImageLayerDesc> layers;
        layers.push_back(ImageLayerDesc::getRGBAComponents());
        std::vector<RenderedPlane> planes;
        std::string error;
        if (beforeRender) {
            beforeRender();
        }
        if (!renderNodePlanesDirect(*render, 1., ViewIdx(0), 0, RectI(0, 0, size, size), layers, &planes, &error, !keepCaches)) {
            ADD_FAILURE() << error;

            return false;
        }
        if (planes.size() != 1 || planes[0].pixels.size() != (std::size_t)size * (std::size_t)size * 4) {
            ADD_FAILURE() << "the render is not one RGBA plane of the format";

            return false;
        }
        *rgba = planes[0].pixels;

        return true;
    }

    // The stage file the last renderMaterial() wrote.
    std::string lastStagePath() const
    {
        return (_dir.path() + QString::fromUtf8("/stage") + QString::number(_files - 1) + QString::fromUtf8(".usda")).toStdString();
    }

    QTemporaryDir _dir;
    int _files = 0;
    std::string _stageText = kStage;
    // Whether the dome stays out of the camera's view, so alpha is the coverage of the geometry.
    bool _transparentBackground = false;
};

TEST_F(USDRenderCyclesMtlxTest, BackendIsRegisteredForCycles)
{
    bool found = false;
    for (const std::string& name : MtlxSceneIndex::registeredRenderers()) {
        found = found || (name == kMtlxCyclesRenderer);
    }
    EXPECT_TRUE(found);
    const std::shared_ptr<const MtlxBackend> backend = MtlxSceneIndex::makeBackend(kMtlxCyclesRenderer);
    ASSERT_TRUE(backend != nullptr);
    EXPECT_EQ(std::string("cycles"), backend->context());
    EXPECT_EQ(std::string("surface"), backend->terminal(MtlxTerminal::Surface));
    for (const char* nodeDef : { "ND_constant_float", "ND_constant_color3", "ND_multiply_float", "ND_multiply_color3", "ND_normal_vector3", "ND_tangent_vector3", "ND_texcoord_vector2", "ND_position_vector3", "ND_bitangent_vector3", "ND_image_color3", "ND_image_float", "ND_geompropvalue_color4", "ND_geomcolor_color3", "ND_normalmap_float", "ND_frame_float", "ND_time_float" }) {
        EXPECT_TRUE(backend->isAtomic(nodeDef)) << nodeDef;
    }
    EXPECT_TRUE(backend->mapsDirectly("ND_standard_surface_surfaceshader"));
    EXPECT_TRUE(backend->mapsDirectly("ND_bump_vector3"));
}

TEST_F(USDRenderCyclesMtlxTest, FallbackIsAMagentaPrincipledBsdf)
{
    const MtlxNetwork fallback = MtlxSceneIndex::makeBackend(kMtlxCyclesRenderer)->fallback();
    ASSERT_EQ(1u, fallback.nodes.size());
    EXPECT_EQ(std::string("cycles_principled_bsdf"), fallback.nodes.begin()->second.nodeDef);
    ASSERT_EQ(1u, fallback.terminals.count("surface"));
    EXPECT_EQ(fallback.nodes.begin()->first, fallback.terminals.at("surface").node);
}

// A constant of 0.5 times 0.5 into base_color lights the sphere as a literal base_color of 0.25
// does, since both reach the same Principled BSDF with the same sampling and seed.
TEST_F(USDRenderCyclesMtlxTest, ConstantIntoMultiplyIntoSurfaceMatchesTheLiteralValue)
{
    if (!CyclesTestUtils::cyclesOrSkip()) {
        return;
    }
    std::vector<float> network;
    std::vector<float> literal;
    std::vector<float> brighter;
    NodePtr render;
    ASSERT_TRUE(renderMaterial(surfaceDocument(kConstantTimesHalf, kProductAsBaseColor), &network, &render));
    EXPECT_FALSE(render->hasPersistentMessage()) << messageOf(render);
    ASSERT_TRUE(renderMaterial(surfaceDocument(std::string(), literalBaseColor("0.25, 0.25, 0.25")), &literal, &render));
    ASSERT_TRUE(renderMaterial(surfaceDocument(std::string(), literalBaseColor("0.8, 0.8, 0.8")), &brighter, &render));

    const std::size_t centre = pixelIndex(kSize / 2, kSize / 2);
    for (int c = 0; c < 3; ++c) {
        EXPECT_GT(network[centre * 4 + c], 0.02f);
        EXPECT_NEAR(literal[centre * 4 + c], network[centre * 4 + c], 0.02f * literal[centre * 4 + c] + 1e-4f) << "channel " << c;
        EXPECT_GT(brighter[centre * 4 + c], 1.5f * network[centre * 4 + c]) << "channel " << c;
    }
}

// The network cannot be translated, so the sphere gets the flat magenta fallback and the render
// says why.
TEST_F(USDRenderCyclesMtlxTest, UntranslatableMaterialRendersMagentaWithAWarning)
{
    if (!CyclesTestUtils::cyclesOrSkip()) {
        return;
    }
    std::vector<float> rgba;
    NodePtr render;
    ASSERT_TRUE(renderMaterial(surfaceDocument(kNoiseNode, kNoiseAsBaseColor), &rgba, &render));

    const std::size_t centre = pixelIndex(kSize / 2, kSize / 2);
    const float red = rgba[centre * 4];
    const float green = rgba[centre * 4 + 1];
    const float blue = rgba[centre * 4 + 2];
    EXPECT_GT(red, 0.5f);
    EXPECT_NEAR(red, blue, 0.1f * red);
    EXPECT_LT(green, 0.1f * red);

    ASSERT_TRUE(render->hasPersistentMessage());
    QString message;
    int type = 0;
    render->getPersistentMessage(&message, &type, false);
    EXPECT_NE(std::string::npos, message.toStdString().find("cannot translate MaterialX node ND_flake2d")) << message.toStdString();
}

class USDRenderCyclesMtlxSurfacesTest
    : public USDRenderCyclesMtlxTest {
protected:
    virtual void SetUp() OVERRIDE
    {
        USDRenderCyclesMtlxTest::SetUp();
        _transparentBackground = true;
    }

    bool renderCentre(const std::string& category,
                      const std::string& inputs,
                      float* pixel)
    {
        std::vector<float> rgba;
        NodePtr render;
        if (!renderMaterial(materialDocument(category, inputs), &rgba, &render)) {
            return false;
        }
        EXPECT_FALSE(hasWarning(render)) << category << "\n"
                                         << inputs << "\n"
                                         << messageOf(render);
        const std::size_t centre = pixelIndex(kSize / 2, kSize / 2);
        for (int c = 0; c < 4; ++c) {
            pixel[c] = rgba[centre * 4 + c];
            EXPECT_TRUE(std::isfinite(pixel[c])) << category << "\n"
                                                 << inputs;
        }

        return true;
    }
};

TEST_F(USDRenderCyclesMtlxSurfacesTest, EveryInputOfEachSurfaceIsInItsTable)
{
    const std::shared_ptr<const MtlxBackend> backend = MtlxSceneIndex::makeBackend(kMtlxCyclesRenderer);
    ASSERT_TRUE(backend != nullptr);
    const std::set<std::string> sockets = { "base_color", "metallic", "roughness", "ior", "alpha", "thin_wall", "normal", "diffuse_roughness", "subsurface_weight", "subsurface_scale", "subsurface_radius", "subsurface_ior", "subsurface_anisotropy", "specular_ior_level", "specular_tint", "anisotropic", "anisotropic_rotation", "tangent", "transmission_weight", "sheen_weight", "sheen_roughness", "sheen_tint", "coat_weight", "coat_roughness", "coat_ior", "coat_tint", "coat_normal", "emission_color", "emission_strength", "thin_film_thickness", "thin_film_ior" };
    const std::vector<MtlxCyclesSurfaceTable>& tables = mtlxCyclesSurfaceTables();
    EXPECT_EQ(5u, tables.size());
    for (const MtlxCyclesSurfaceTable& table : tables) {
        SCOPED_TRACE(table.nodeDef);
        const MaterialX::NodeDefPtr nodeDef = MtlxLibrary::standard().nodeDef(table.nodeDef);
        ASSERT_TRUE(nodeDef != nullptr);
        std::set<std::string> declared;
        for (const MaterialX::InputPtr& declaredInput : nodeDef->getActiveInputs()) {
            declared.insert(declaredInput->getName());
        }
        std::set<std::string> tabled;
        for (const MtlxCyclesSurfaceInput& row : table.inputs) {
            SCOPED_TRACE(row.input);
            EXPECT_TRUE(tabled.insert(row.input).second) << "listed twice";
            EXPECT_EQ(1u, declared.count(row.input)) << "not an input of the nodedef";
            if (row.conversion == MtlxCyclesConversion::Dropped) {
                EXPECT_EQ(std::string(), std::string(row.socket));
                EXPECT_NE(std::string(), std::string(row.note)) << "a dropped input says why";
                EXPECT_TRUE(row.approximate);
            } else {
                EXPECT_EQ(1u, sockets.count(row.socket)) << "not a principled_bsdf socket: " << row.socket;
            }
            if (row.conversion == MtlxCyclesConversion::Computed) {
                EXPECT_NE(std::string(), std::string(row.note)) << "a computed input says how";
            }
        }
        for (const std::string& name : declared) {
            EXPECT_EQ(1u, tabled.count(name)) << "input '" << name << "' is not in the table";
        }

        EXPECT_TRUE(backend->mapsDirectly(table.nodeDef));
        const MtlxNodeMapping* mapping = backend->mapping(table.nodeDef);
        ASSERT_TRUE(mapping != nullptr);
        EXPECT_TRUE(bool(mapping->expand));
        for (const MtlxCyclesSurfaceInput& row : table.inputs) {
            const auto it = mapping->inputs.find(row.input);
            ASSERT_TRUE(it != mapping->inputs.end()) << row.input;
            EXPECT_EQ(row.approximate, it->second.approximate) << row.input;
        }
    }
}

TEST_F(USDRenderCyclesMtlxSurfacesTest, EverySurfaceRendersAtDefaultsAndPerLobe)
{
    if (!CyclesTestUtils::cyclesOrSkip()) {
        return;
    }
    for (const Expectation& expectation : surfaceExpectations()) {
        SCOPED_TRACE(expectation.name);
        float p[4];
        ASSERT_TRUE(renderCentre(expectation.category, expectation.inputs, p));
        const float maxGB = std::max(p[1], p[2]);
        switch (expectation.check) {
        case Check::Neutral:
            EXPECT_GT(p[0], expectation.lo);
            EXPECT_LT(p[0], expectation.hi);
            EXPECT_NEAR(p[0], p[1], 0.1f * p[0]);
            EXPECT_NEAR(p[1], p[2], 0.1f * p[0]);
            EXPECT_GT(p[3], 0.9f);
            break;
        case Check::Red:
            EXPECT_GT(p[0], 0.02f);
            EXPECT_GT(p[0], expectation.lo * maxGB);
            break;
        case Check::Ordered:
            EXPECT_GT(p[0], p[1]);
            EXPECT_GT(p[1], p[2]);
            EXPECT_GT(p[0], expectation.lo * p[2]);
            break;
        case Check::Green:
            EXPECT_GT(p[1], expectation.lo);
            EXPECT_LT(p[0], 0.15f * p[1]);
            EXPECT_LT(p[2], 0.15f * p[1]);
            break;
        case Check::Clear:
            EXPECT_LT(p[3], 0.1f);
            break;
        case Check::Opaque:
            EXPECT_GT(p[3], 0.9f);
            break;
        case Check::Finite:
            EXPECT_GT(p[3], 0.f);
            break;
        }
    }
}

// The weight multiplies the colour: half the weight gives about half the diffuse brightness, the
// specular layer's share being the same in both.
TEST_F(USDRenderCyclesMtlxSurfacesTest, WeightsScaleTheirColours)
{
    if (!CyclesTestUtils::cyclesOrSkip()) {
        return;
    }
    float full[4];
    float half[4];
    ASSERT_TRUE(renderCentre("standard_surface", number("base", "0.8") + rgb("base_color", "1, 1, 1"), full));
    ASSERT_TRUE(renderCentre("standard_surface", number("base", "0.4") + rgb("base_color", "1, 1, 1"), half));
    EXPECT_GT(brightness(half), 0.35f * brightness(full));
    EXPECT_LT(brightness(half), 0.75f * brightness(full));

    ASSERT_TRUE(renderCentre("open_pbr_surface", number("base_weight", "1") + rgb("base_color", "1, 1, 1"), full));
    ASSERT_TRUE(renderCentre("open_pbr_surface", number("base_weight", "0.5") + rgb("base_color", "1, 1, 1"), half));
    EXPECT_GT(brightness(half), 0.35f * brightness(full));
    EXPECT_LT(brightness(half), 0.75f * brightness(full));
}

// A black base shows the specular layer alone, which the specular weight turns up and down.
TEST_F(USDRenderCyclesMtlxSurfacesTest, SpecularWeightScalesTheReflection)
{
    if (!CyclesTestUtils::cyclesOrSkip()) {
        return;
    }
    float off[4];
    float on[4];
    ASSERT_TRUE(renderCentre("standard_surface", number("base", "0") + number("specular", "0"), off));
    ASSERT_TRUE(renderCentre("standard_surface", number("base", "0") + number("specular", "1"), on));
    EXPECT_GT(brightness(on), brightness(off) + 0.01f);

    ASSERT_TRUE(renderCentre("open_pbr_surface", rgb("base_color", "0, 0, 0") + number("specular_weight", "0"), off));
    ASSERT_TRUE(renderCentre("open_pbr_surface", rgb("base_color", "0, 0, 0") + number("specular_weight", "1"), on));
    EXPECT_GT(brightness(on), brightness(off) + 0.01f);

    ASSERT_TRUE(renderCentre("gltf_pbr", number("metallic", "0") + rgb("base_color", "0, 0, 0") + number("specular", "0"), off));
    ASSERT_TRUE(renderCentre("gltf_pbr", number("metallic", "0") + rgb("base_color", "0, 0, 0") + number("specular", "1"), on));
    EXPECT_GT(brightness(on), brightness(off) + 0.01f);
}

// specularTint blends the specular colour from white toward the base colour, here black.
TEST_F(USDRenderCyclesMtlxSurfacesTest, DisneySpecularTintBlendsTowardTheBaseColour)
{
    if (!CyclesTestUtils::cyclesOrSkip()) {
        return;
    }
    float white[4];
    float tinted[4];
    ASSERT_TRUE(renderCentre("disney_principled", rgb("baseColor", "0, 0, 0") + number("specularTint", "0"), white));
    ASSERT_TRUE(renderCentre("disney_principled", rgb("baseColor", "0, 0, 0") + number("specularTint", "1"), tinted));
    EXPECT_GT(brightness(white), brightness(tinted) + 0.01f);
}

class USDRenderCyclesMtlxClosuresTest
    : public USDRenderCyclesMtlxTest {
protected:
    // Registers the backend without the direct surface entries for the scope of a test.
    class InliningBackendScope {
    public:
        InliningBackendScope()
        {
            MtlxSceneIndex::registerBackend(kMtlxCyclesRenderer, []() { return mtlxCyclesInliningBackend(); });
        }

        ~InliningBackendScope()
        {
            MtlxSceneIndex::registerBackend(kMtlxCyclesRenderer, []() { return mtlxCyclesBackend(); });
        }
    };

    bool renderDocument(const std::string& document,
                        float* pixel,
                        bool* hasMessage,
                        bool* hasWarn = nullptr)
    {
        std::vector<float> rgba;
        NodePtr render;
        if (!renderMaterial(document, &rgba, &render)) {
            return false;
        }
        *hasMessage = render->hasPersistentMessage();
        if (hasWarn) {
            *hasWarn = hasWarning(render);
        }
        if (*hasMessage) {
            std::cerr << "persistent message: " << messageOf(render) << "\n";
        }
        const std::size_t centre = pixelIndex(kSize / 2, kSize / 2);
        for (int c = 0; c < 4; ++c) {
            pixel[c] = rgba[centre * 4 + c];
            EXPECT_TRUE(std::isfinite(pixel[c]));
        }

        return true;
    }
};

// Inlining standard_surface to its closures is an approximation of the direct mapping to the
// Principled BSDF, so only the order of the brightnesses and their rough size must agree: within a
// factor of 1.5 at fixed sampling and seed on a dome-lit sphere.
TEST_F(USDRenderCyclesMtlxClosuresTest, InlinedStandardSurfaceStaysNearItsDirectMapping)
{
    if (!CyclesTestUtils::cyclesOrSkip()) {
        return;
    }
    const std::string inputs[] = {
        number("base", "0.8") + rgb("base_color", "0.8, 0.8, 0.8"),
        number("base", "0.8") + rgb("base_color", "0.9, 0.3, 0.2") + number("specular_roughness", "0.4"),
        number("base", "1") + number("metalness", "1") + rgb("base_color", "0.9, 0.7, 0.4") + number("specular_roughness", "0.3"),
    };
    for (std::size_t i = 0; i < sizeof(inputs) / sizeof(inputs[0]); ++i) {
        const std::string document = materialDocument("standard_surface", inputs[i]);
        float direct[4];
        float inlined[4];
        bool directMessage = false;
        bool inlinedMessage = false;
        bool inlinedWarning = false;
        ASSERT_TRUE(renderDocument(document, direct, &directMessage));
        EXPECT_FALSE(directMessage) << inputs[i];
        {
            InliningBackendScope scope;
            ASSERT_TRUE(renderDocument(document, inlined, &inlinedMessage, &inlinedWarning));
        }
        EXPECT_FALSE(inlinedWarning) << "the inlined surface fell back\n"
                                     << inputs[i];
        ASSERT_GT(brightness(direct), 0.f);
        const float ratio = brightness(inlined) / brightness(direct);
        EXPECT_GT(ratio, 1.f / 1.5f) << inputs[i];
        EXPECT_LT(ratio, 1.5f) << inputs[i];
    }
}

// A dielectric layered over a conductor, wired by hand, translates with no fallback; the layer's approximation note is only informational.
TEST_F(USDRenderCyclesMtlxClosuresTest, DielectricOverConductorLayerRendersWithoutFallback)
{
    if (!CyclesTestUtils::cyclesOrSkip()) {
        return;
    }
    const std::string document = "<?xml version=\"1.0\"?>\n<materialx version=\"1.39\" colorspace=\"lin_rec709\">\n"
                                 "  <dielectric_bsdf name=\"Top\" type=\"BSDF\">\n"
                                 "    <input name=\"ior\" type=\"float\" value=\"1.5\" />\n"
                                 "    <input name=\"roughness\" type=\"vector2\" value=\"0.2, 0.2\" />\n"
                                 "  </dielectric_bsdf>\n"
                                 "  <conductor_bsdf name=\"Base\" type=\"BSDF\">\n"
                                 "    <input name=\"ior\" type=\"color3\" value=\"0.2, 0.9, 1.1\" />\n"
                                 "    <input name=\"extinction\" type=\"color3\" value=\"3.9, 2.4, 2.2\" />\n"
                                 "    <input name=\"roughness\" type=\"vector2\" value=\"0.3, 0.3\" />\n"
                                 "  </conductor_bsdf>\n"
                                 "  <layer name=\"Layered\" type=\"BSDF\">\n"
                                 "    <input name=\"top\" type=\"BSDF\" nodename=\"Top\" />\n"
                                 "    <input name=\"base\" type=\"BSDF\" nodename=\"Base\" />\n"
                                 "  </layer>\n"
                                 "  <surface name=\"Surface\" type=\"surfaceshader\">\n"
                                 "    <input name=\"bsdf\" type=\"BSDF\" nodename=\"Layered\" />\n"
                                 "  </surface>\n"
                                 "  <surfacematerial name=\"Mat\" type=\"material\">\n"
                                 "    <input name=\"surfaceshader\" type=\"surfaceshader\" nodename=\"Surface\" />\n"
                                 "  </surfacematerial>\n</materialx>\n";
    float pixel[4];
    bool hasMessage = true;
    bool hasWarn = true;
    ASSERT_TRUE(renderDocument(document, pixel, &hasMessage, &hasWarn));
    EXPECT_FALSE(hasWarn);
    EXPECT_GT(brightness(pixel), 0.f);
}

// A square plane of 4 units at the origin under the same camera and dome, which a texture or a
// position reads back across. Its UVs run 0..1 over the plane.
class USDRenderCyclesMtlxGeometryTest
    : public USDRenderCyclesMtlxTest {
protected:
    virtual void SetUp() OVERRIDE
    {
        USDRenderCyclesMtlxTest::SetUp();
        _stageText = planeStage("(0, 0, 0)");
    }

    virtual void TearDown() OVERRIDE
    {
        LiveTextureStore::instance().clear();
        USDRenderCyclesMtlxTest::TearDown();
    }

    static std::string planeStage(const char* translate)
    {
        const std::string head(kStage);
        const std::string camera = head.substr(0, head.find("    def Sphere"));
        return camera
            + "    def Mesh \"Plane\" (\n        prepend apiSchemas = [\"MaterialBindingAPI\"]\n    )\n    {\n"
              "        point3f[] points = [(-2, -2, 0), (2, -2, 0), (2, 2, 0), (-2, 2, 0)]\n"
              "        int[] faceVertexCounts = [4]\n        int[] faceVertexIndices = [0, 1, 2, 3]\n"
              "        uniform token subdivisionScheme = \"none\"\n"
              "        texCoord2f[] primvars:st = [(0, 0), (1, 0), (1, 1), (0, 1)] (\n            interpolation = \"vertex\"\n        )\n"
              "        rel material:binding = </MaterialX/Materials/Mat>\n"
              "        double3 xformOp:translate = "
            + translate
            + "\n        uniform token[] xformOpOrder = [\"xformOp:translate\"]\n    }\n}\n\n"
              "def Scope \"MaterialX\" (\n    references = @./material.mtlx@</MaterialX>\n)\n{\n}\n";
    }

    // A surface that shows its emission colour as it is.
    static std::string emissiveDocument(const std::string& nodes,
                                        const std::string& emission)
    {
        return surfaceDocument(nodes, input("base", "float", "0") + input("specular", "float", "0") + input("emission", "float", "1") + emission);
    }

    // The colour at column x, row y counted from the bottom, of a render of the plane.
    bool renderPlane(const std::string& nodes,
                     const std::string& emission,
                     std::vector<float>* rgba)
    {
        NodePtr render;

        return renderMaterial(emissiveDocument(nodes, emission), rgba, &render);
    }

    // Plane pixel column or row px to the plane's own 0..1, for a plane of 4 units at distance
    // `distance` from a 35 mm lens on a 36 mm aperture.
    static float planeCoordinate(int px,
                                 float distance,
                                 float offset)
    {
        const float halfSpan = distance * 18.f / 35.f;

        return ((px + 0.5f - kSize / 2) / (kSize / 2) * halfSpan - offset) / 4.f + 0.5f;
    }
};

TEST_F(USDRenderCyclesMtlxGeometryTest, TiledImageWithAUvOffsetMatchesTheTextureAnalytically)
{
    if (!CyclesTestUtils::cyclesOrSkip()) {
        return;
    }
    const std::string path = NATRON_TESTS_FIXTURES_DIR "/moonray-texture.png";
    const std::string nodes = "  <tiledimage name=\"Tex\" type=\"color3\">\n"
                              "    <input name=\"file\" type=\"filename\" value=\""
        + path + "\" colorspace=\"lin_rec709\" />\n"
                 "    <input name=\"uvtiling\" type=\"vector2\" value=\"0.5, 1\" />\n"
                 "    <input name=\"uvoffset\" type=\"vector2\" value=\"-0.5, 0\" />\n"
                 "  </tiledimage>\n";
    std::vector<float> rgba;
    ASSERT_TRUE(renderPlane(nodes, "    <input name=\"emission_color\" type=\"color3\" nodename=\"Tex\" />\n", &rgba));
    // The texture's ramp half is read at u' = u / 2 + 1 / 2: red follows u', blue is its opposite and
    // green falls with v, as the file's rows run from the top.
    for (int py = 12; py < 20; py += 3) {
        for (int px = 12; px < 20; px += 3) {
            const float u = planeCoordinate(px, 6.f, 0.f) * 0.5f + 0.5f;
            const float v = planeCoordinate(py, 6.f, 0.f);
            const float* pixel = &rgba[4 * pixelIndex(px, py)];
            EXPECT_NEAR(u, pixel[0], 0.05f) << px << "," << py;
            EXPECT_NEAR(1.f - v, pixel[1], 0.05f) << px << "," << py;
            EXPECT_NEAR(1.f - u, pixel[2], 0.05f) << px << "," << py;
        }
    }
}

TEST_F(USDRenderCyclesMtlxGeometryTest, ANatronImageRendersThroughImageTexture)
{
    if (!CyclesTestUtils::cyclesOrSkip()) {
        return;
    }
    // Caches are kept through the render: bypassing them empties the live texture store first.
    const int size = 8;
    std::shared_ptr<LiveTextureBuffer> buffer = LiveTextureBuffer::create(size, size);
    ASSERT_TRUE(bool(buffer));
    for (int y = 0; y < size; ++y) {
        float* row = buffer->getRow(y);
        for (int x = 0; x < size; ++x) {
            row[4 * x + 0] = (float)x / (float)(size - 1);
            row[4 * x + 1] = (float)y / (float)(size - 1);
            row[4 * x + 2] = 0.25f;
            row[4 * x + 3] = 1.f;
        }
    }
    const std::string uri = LiveTextureSource::makeUri("Tex", "rgba", 0x5eedULL);
    const std::string nodes = "  <image name=\"Tex\" type=\"color3\">\n"
                              "    <input name=\"file\" type=\"filename\" value=\""
        + uri + "\" colorspace=\"lin_rec709\" />\n"
                "  </image>\n";
    std::vector<float> rgba;
    NodePtr render;
    ASSERT_TRUE(renderMaterial(emissiveDocument(nodes, "    <input name=\"emission_color\" type=\"color3\" nodename=\"Tex\" />\n"), &rgba, &render, [&uri, &buffer]() { LiveTextureStore::instance().insert(uri, buffer); }, true /*keepCaches*/));
    // Bilinear between texel centres: the colour is (8t - 1/2) / 7 along each axis.
    for (int p : { 13, 16, 19 }) {
        const float* pixel = &rgba[4 * pixelIndex(p, p)];
        const float t = planeCoordinate(p, 6.f, 0.f);
        const float expected = (size * t - 0.5f) / (size - 1);
        EXPECT_NEAR(expected, pixel[0], 0.08f) << p;
        EXPECT_NEAR(expected, pixel[1], 0.08f) << p;
        EXPECT_NEAR(0.25f, pixel[2], 0.05f) << p;
    }
    if (HasFailure()) {
        const bool stored = bool(LiveTextureStore::instance().find(uri));
        std::cerr << "persistent message: \"" << messageOf(render) << "\"\nlive texture " << uri << (stored ? " is" : " is NOT") << " in the store\n"
                  << "translated network (before the live-texture filter):\n"
                  << describeTranslation(lastStagePath(), "/MaterialX/Materials/Mat") << std::flush;
    }
}

TEST_F(USDRenderCyclesMtlxGeometryTest, AMissingNatronImageRendersTheMissingColour)
{
    if (!CyclesTestUtils::cyclesOrSkip()) {
        return;
    }
    const std::string uri = LiveTextureSource::makeUri("Gone", "rgba", 0x5eedULL);
    const std::string nodes = "  <image name=\"Tex\" type=\"color3\">\n"
                              "    <input name=\"file\" type=\"filename\" value=\""
        + uri + "\" colorspace=\"lin_rec709\" />\n"
                "  </image>\n";
    std::vector<float> rgba;
    NodePtr render;
    ASSERT_TRUE(renderMaterial(emissiveDocument(nodes, "    <input name=\"emission_color\" type=\"color3\" nodename=\"Tex\" />\n"), &rgba, &render));
    EXPECT_FALSE(render->hasPersistentMessage()) << messageOf(render);
    for (int p : { 13, 16, 19 }) {
        const float* pixel = &rgba[4 * pixelIndex(p, p)];
        EXPECT_NEAR(kLiveTextureMissingColour[0], pixel[0], 0.05f) << p;
        EXPECT_NEAR(kLiveTextureMissingColour[1], pixel[1], 0.05f) << p;
        EXPECT_NEAR(kLiveTextureMissingColour[2], pixel[2], 0.05f) << p;
    }
}

namespace {
// An 8x8 file of constant 8-bit grey 128, which hex tiling leaves constant whatever it does to the
// coordinates: its blend weights sum to one.
const char* const kHexGreyFile = NATRON_TESTS_FIXTURES_DIR "/png-8bit.png";
const float kHexGreyLinear = 128.f / 255.f;
const float kHexGreySrgbDecoded = 0.2159f;

std::string
hexTiledImage(const char* type,
              const std::string& file,
              const char* colourSpace)
{
    return std::string("  <hextiledimage name=\"Tex\" type=\"") + type + "\">\n"
        + "    <input name=\"file\" type=\"filename\" value=\"" + file + "\" colorspace=\"" + colourSpace + "\" />\n"
        + "  </hextiledimage>\n";
}
} // anon namespace

TEST_F(USDRenderCyclesMtlxGeometryTest, HexTiledImageReachesTheSurfaceInItsTaggedColourSpace)
{
    if (!CyclesTestUtils::cyclesOrSkip()) {
        return;
    }
    const struct {
        const char* colourSpace;
        float expected;
    } spaces[] = { { "lin_rec709", kHexGreyLinear }, { "srgb_texture", kHexGreySrgbDecoded } };
    for (const auto& space : spaces) {
        std::vector<float> rgba;
        NodePtr render;
        ASSERT_TRUE(renderMaterial(emissiveDocument(hexTiledImage("color3", kHexGreyFile, space.colourSpace), "    <input name=\"emission_color\" type=\"color3\" nodename=\"Tex\" />\n"), &rgba, &render));
        EXPECT_FALSE(render->hasPersistentMessage()) << messageOf(render);
        for (int p : { 13, 16, 19 }) {
            const float* pixel = &rgba[4 * pixelIndex(p, p)];
            for (int c = 0; c < 3; ++c) {
                EXPECT_NEAR(space.expected, pixel[c], 0.03f) << space.colourSpace << " pixel " << p << " channel " << c;
            }
        }
    }
}

TEST_F(USDRenderCyclesMtlxGeometryTest, HexTiledImageColour4ReachesTheSurfaceInItsTaggedColourSpace)
{
    if (!CyclesTestUtils::cyclesOrSkip()) {
        return;
    }
    const std::string nodes = hexTiledImage("color4", kHexGreyFile, "srgb_texture")
        + "  <convert name=\"Conv\" type=\"color3\">\n"
          "    <input name=\"in\" type=\"color4\" nodename=\"Tex\" />\n"
          "  </convert>\n";
    std::vector<float> rgba;
    NodePtr render;
    ASSERT_TRUE(renderMaterial(emissiveDocument(nodes, "    <input name=\"emission_color\" type=\"color3\" nodename=\"Conv\" />\n"), &rgba, &render));
    EXPECT_FALSE(render->hasPersistentMessage()) << messageOf(render);
    for (int p : { 13, 16, 19 }) {
        const float* pixel = &rgba[4 * pixelIndex(p, p)];
        for (int c = 0; c < 3; ++c) {
            EXPECT_NEAR(kHexGreySrgbDecoded, pixel[c], 0.03f) << "pixel " << p << " channel " << c;
        }
    }
}

// With no file every tap reads the default, the flat tangent-space normal, so the result is the
// geometry's normal; shown as a colour against the normal node's own.
TEST_F(USDRenderCyclesMtlxGeometryTest, HexTiledNormalMapWithNoFileIsTheUnperturbedNormal)
{
    if (!CyclesTestUtils::cyclesOrSkip()) {
        return;
    }
    const std::string asColour = "  <convert name=\"Conv\" type=\"color3\">\n"
                                 "    <input name=\"in\" type=\"vector3\" nodename=\"N\" />\n"
                                 "  </convert>\n";
    const std::string emission = "    <input name=\"emission_color\" type=\"color3\" nodename=\"Conv\" />\n";
    std::vector<float> mapped;
    std::vector<float> geometric;
    NodePtr render;
    ASSERT_TRUE(renderMaterial(emissiveDocument("  <hextilednormalmap name=\"N\" type=\"vector3\" />\n" + asColour, emission), &mapped, &render));
    EXPECT_FALSE(render->hasPersistentMessage()) << messageOf(render);
    ASSERT_TRUE(renderMaterial(emissiveDocument("  <normal name=\"N\" type=\"vector3\">\n"
                                                "    <input name=\"space\" type=\"string\" value=\"world\" />\n"
                                                "  </normal>\n"
                                                    + asColour,
                                                emission),
                               &geometric, &render));
    for (int p : { 13, 16, 19 }) {
        const std::size_t at = 4 * pixelIndex(p, p);
        EXPECT_NEAR(1.f, geometric[at + 2], 0.05f) << "the plane faces the camera along +z, pixel " << p;
        for (int c = 0; c < 3; ++c) {
            EXPECT_NEAR(geometric[at + c], mapped[at + c], 0.02f) << "pixel " << p << " channel " << c;
        }
    }
}

TEST_F(USDRenderCyclesMtlxGeometryTest, ANatronImageRendersThroughHexTiledImage)
{
    if (!CyclesTestUtils::cyclesOrSkip()) {
        return;
    }
    // A constant colour, which the tiling leaves as it is. Caches are kept through the render:
    // bypassing them empties the live texture store first.
    const int size = 8;
    std::shared_ptr<LiveTextureBuffer> buffer = LiveTextureBuffer::create(size, size);
    ASSERT_TRUE(bool(buffer));
    for (int y = 0; y < size; ++y) {
        float* row = buffer->getRow(y);
        for (int x = 0; x < size; ++x) {
            row[4 * x + 0] = 0.25f;
            row[4 * x + 1] = 0.5f;
            row[4 * x + 2] = 0.75f;
            row[4 * x + 3] = 1.f;
        }
    }
    const std::string uri = LiveTextureSource::makeUri("Tex", "rgba", 0x5eedULL);
    std::vector<float> rgba;
    NodePtr render;
    ASSERT_TRUE(renderMaterial(emissiveDocument(hexTiledImage("color3", uri, "lin_rec709"), "    <input name=\"emission_color\" type=\"color3\" nodename=\"Tex\" />\n"), &rgba, &render, [&uri, &buffer]() { LiveTextureStore::instance().insert(uri, buffer); }, true /*keepCaches*/));
    for (int p : { 13, 16, 19 }) {
        const float* pixel = &rgba[4 * pixelIndex(p, p)];
        EXPECT_NEAR(0.25f, pixel[0], 0.03f) << p;
        EXPECT_NEAR(0.5f, pixel[1], 0.03f) << p;
        EXPECT_NEAR(0.75f, pixel[2], 0.03f) << p;
    }
    if (HasFailure()) {
        const bool stored = bool(LiveTextureStore::instance().find(uri));
        std::cerr << "persistent message: \"" << messageOf(render) << "\"\nlive texture " << uri << (stored ? " is" : " is NOT") << " in the store\n"
                  << "translated network (before the live-texture filter):\n"
                  << describeTranslation(lastStagePath(), "/MaterialX/Materials/Mat") << std::flush;
    }
}

TEST_F(USDRenderCyclesMtlxGeometryTest, AMissingNatronImageInAHexTiledImageRendersTheMissingColour)
{
    if (!CyclesTestUtils::cyclesOrSkip()) {
        return;
    }
    const std::string uri = LiveTextureSource::makeUri("Gone", "rgba", 0x5eedULL);
    std::vector<float> rgba;
    NodePtr render;
    ASSERT_TRUE(renderMaterial(emissiveDocument(hexTiledImage("color3", uri, "lin_rec709"), "    <input name=\"emission_color\" type=\"color3\" nodename=\"Tex\" />\n"), &rgba, &render));
    EXPECT_FALSE(render->hasPersistentMessage()) << messageOf(render);
    for (int p : { 13, 16, 19 }) {
        const float* pixel = &rgba[4 * pixelIndex(p, p)];
        EXPECT_NEAR(kLiveTextureMissingColour[0], pixel[0], 0.05f) << p;
        EXPECT_NEAR(kLiveTextureMissingColour[1], pixel[1], 0.05f) << p;
        EXPECT_NEAR(kLiveTextureMissingColour[2], pixel[2], 0.05f) << p;
    }
}

TEST_F(USDRenderCyclesMtlxGeometryTest, AWorldPositionDrivesColourOnAMovedObject)
{
    if (!CyclesTestUtils::cyclesOrSkip()) {
        return;
    }
    _stageText = planeStage("(1, 0, 0.5)");
    const std::string nodes = "  <position name=\"Pos\" type=\"vector3\">\n"
                              "    <input name=\"space\" type=\"string\" value=\"world\" />\n"
                              "  </position>\n"
                              "  <convert name=\"Conv\" type=\"color3\">\n"
                              "    <input name=\"in\" type=\"vector3\" nodename=\"Pos\" />\n"
                              "  </convert>\n";
    std::vector<float> rgba;
    ASSERT_TRUE(renderPlane(nodes, "    <input name=\"emission_color\" type=\"color3\" nodename=\"Conv\" />\n", &rgba));
    // The plane moved to z = 0.5 and x = 1, so the world z is 0.5 where the object's would be 0, and
    // the world x of a column is its view-space x at that depth.
    const int px = 20;
    const float* pixel = &rgba[4 * pixelIndex(px, 16)];
    const float x = (px + 0.5f - kSize / 2) / (kSize / 2) * 5.5f * 18.f / 35.f;
    EXPECT_NEAR(x, pixel[0], 0.08f);
    EXPECT_NEAR(0.5f, pixel[2], 0.05f);
}

// A plane lit by a low dome and a raking distant light, so a tilt of its shading normal moves its
// brightness. The backend is registered with bump, as the plane is not subdivided and true
// displacement would leave it flat.
class USDRenderCyclesMtlxDisplacementTest
    : public USDRenderCyclesMtlxGeometryTest {
protected:
    virtual void SetUp() OVERRIDE
    {
        USDRenderCyclesMtlxGeometryTest::SetUp();
        registerDisplacementMethod("bump");
        std::string stage = planeStage("(0, 0, 0)");
        const std::string dome = "inputs:intensity = 1\n";
        stage.replace(stage.find(dome), dome.size(), "inputs:intensity = 0.1\n");
        const std::string plane = "    def Mesh \"Plane\"";
        stage.insert(stage.find(plane),
                     "    def DistantLight \"Sun\"\n    {\n        float inputs:intensity = 3\n        float inputs:angle = 0\n"
                     "        double3 xformOp:rotateXYZ = (0, 60, 0)\n        uniform token[] xformOpOrder = [\"xformOp:rotateXYZ\"]\n    }\n");
        _stageText = stage;
    }

    virtual void TearDown() OVERRIDE
    {
        registerDisplacementMethod("true");
        USDRenderCyclesMtlxGeometryTest::TearDown();
    }

    static void registerDisplacementMethod(const std::string& method)
    {
        MtlxSceneIndex::registerBackend(kMtlxCyclesRenderer, [method]() { return mtlxCyclesBackend(method); });
    }

    // The material with a displacement shader of the given scale and type, or without one when scale
    // is null. The height is the object-space x, so it slopes across the plane.
    static std::string displacementDocument(const char* scale,
                                            bool vector)
    {
        std::string nodes = "  <position name=\"Pos\" type=\"vector3\">\n    <input name=\"space\" type=\"string\" value=\"object\" />\n  </position>\n"
                            "  <dotproduct name=\"Height\" type=\"float\">\n"
                            "    <input name=\"in1\" type=\"vector3\" nodename=\"Pos\" />\n"
                            "    <input name=\"in2\" type=\"vector3\" value=\"1, 0, 0\" />\n  </dotproduct>\n";
        std::string terminal;
        if (scale) {
            if (vector) {
                nodes += "  <convert name=\"HeightVector\" type=\"vector3\">\n    <input name=\"in\" type=\"float\" nodename=\"Height\" />\n  </convert>\n"
                         "  <displacement name=\"Disp\" type=\"displacementshader\">\n"
                         "    <input name=\"displacement\" type=\"vector3\" nodename=\"HeightVector\" />\n";
            } else {
                nodes += "  <displacement name=\"Disp\" type=\"displacementshader\">\n"
                         "    <input name=\"displacement\" type=\"float\" nodename=\"Height\" />\n";
            }
            nodes += std::string("    <input name=\"scale\" type=\"float\" value=\"") + scale + "\" />\n  </displacement>\n";
            terminal = "    <input name=\"displacementshader\" type=\"displacementshader\" nodename=\"Disp\" />\n";
        }

        return "<?xml version=\"1.0\"?>\n<materialx version=\"1.39\" colorspace=\"lin_rec709\">\n" + nodes
            + "  <standard_surface name=\"Surface\" type=\"surfaceshader\">\n"
              "    <input name=\"base\" type=\"float\" value=\"0.8\" />\n    <input name=\"specular\" type=\"float\" value=\"0\" />\n"
              "  </standard_surface>\n"
              "  <surfacematerial name=\"Mat\" type=\"material\">\n"
              "    <input name=\"surfaceshader\" type=\"surfaceshader\" nodename=\"Surface\" />\n"
            + terminal + "  </surfacematerial>\n</materialx>\n";
    }

    // The mean of the red channel over the middle of the plane; -1 after a gtest failure.
    float middleBrightness(const char* scale,
                           bool vector,
                           bool* hasMessage = nullptr)
    {
        std::vector<float> rgba;
        NodePtr render;
        if (!renderMaterial(displacementDocument(scale, vector), &rgba, &render)) {
            return -1.f;
        }
        if (hasMessage) {
            *hasMessage = render->hasPersistentMessage();
            if (*hasMessage) {
                std::cerr << "persistent message: " << messageOf(render) << "\n";
            }
        }
        float sum = 0.f;
        for (int y = 13; y < 19; ++y) {
            for (int x = 13; x < 19; ++x) {
                sum += rgba[4 * pixelIndex(x, y)];
            }
        }

        return sum / 36.f;
    }
};

// Displacement acts as bump here, so a height sloping toward the light brightens the plane and one
// sloping away darkens it; with the displacement terminal gone the plane is as flat as it was.
TEST_F(USDRenderCyclesMtlxDisplacementTest, DisplacementFloatTiltsTheShadingAndRemovingTheTerminalRestoresIt)
{
    if (!CyclesTestUtils::cyclesOrSkip()) {
        return;
    }
    const float flat = middleBrightness(nullptr, false);
    const float raised = middleBrightness("0.5", false);
    const float restored = middleBrightness(nullptr, false);
    const float lowered = middleBrightness("-0.5", false);
    ASSERT_GT(flat, 0.01f);
    EXPECT_NEAR(flat, restored, 0.02f * flat);
    EXPECT_GT(std::fabs(raised - flat), 0.1f * flat) << "flat " << flat << ", +0.5 " << raised;
    EXPECT_GT(std::fabs(lowered - flat), 0.1f * flat) << "flat " << flat << ", -0.5 " << lowered;
    EXPECT_LT((raised - flat) * (lowered - flat), 0.f) << "opposite scales must move the brightness opposite ways: " << raised << ", " << lowered << " about " << flat;
}

TEST_F(USDRenderCyclesMtlxDisplacementTest, DisplacementVector3RendersWithoutFallback)
{
    if (!CyclesTestUtils::cyclesOrSkip()) {
        return;
    }
    bool hasMessage = true;
    const float brightness = middleBrightness("0.5", true, &hasMessage);
    EXPECT_GT(brightness, 0.f);
    EXPECT_FALSE(hasMessage);
}

// The volume fixture's smoke, in front of its emissive backdrop, with the material bound to the
// smoke. The materials weigh their medium by the density grid, which also has Cycles load the grid.
class USDRenderCyclesMtlxVolumeTest
    : public USDRenderCyclesMtlxTest {
protected:
    virtual void SetUp() OVERRIDE
    {
        USDRenderCyclesMtlxTest::SetUp();
        _stageText = "#usda 1.0\n(\n    defaultPrim = \"World\"\n    metersPerUnit = 1\n    upAxis = \"Y\"\n)\n\n"
                     "def Xform \"World\" (\n    references = @"
            + std::string(NATRON_TESTS_FIXTURES_DIR) + "/scene-volume.usda@</World>\n)\n{\n"
                                                       "    over \"Smoke\" (\n        prepend apiSchemas = [\"MaterialBindingAPI\"]\n    )\n    {\n"
                                                       "        rel material:binding = </MaterialX/Materials/Mat>\n    }\n}\n\n"
                                                       "def Scope \"MaterialX\" (\n    references = @./material.mtlx@</MaterialX>\n)\n{\n}\n";
    }

    // The volume shader nodes, weighed by the density grid, and the material using them; empty nodes
    // give a material with no volume terminal.
    static std::string volumeDocument(const std::string& vdfOrEdfNodes,
                                      const std::string& volumeInputs)
    {
        const std::string terminal = volumeInputs.empty() ? std::string() : "    <input name=\"volumeshader\" type=\"volumeshader\" nodename=\"Vol\" />\n";
        const std::string volume = volumeInputs.empty() ? std::string() : "  <volume name=\"Vol\" type=\"volumeshader\">\n" + volumeInputs + "  </volume>\n";

        return "<?xml version=\"1.0\"?>\n<materialx version=\"1.39\" colorspace=\"lin_rec709\">\n"
               "  <geompropvalue name=\"Density\" type=\"float\">\n    <input name=\"geomprop\" type=\"string\" value=\"density\" />\n  </geompropvalue>\n"
            + vdfOrEdfNodes + volume
            + "  <standard_surface name=\"Surface\" type=\"surfaceshader\" />\n"
              "  <surfacematerial name=\"Mat\" type=\"material\">\n"
              "    <input name=\"surfaceshader\" type=\"surfaceshader\" nodename=\"Surface\" />\n"
            + terminal + "  </surfacematerial>\n</materialx>\n";
    }

    // A volume terminal that absorbs nothing. A material with no volume terminal gets the default
    // volume, which dims the sphere, so it is not the clear baseline to compare an effect against.
    static std::string clearDocument()
    {
        return volumeDocument(weightedVdf("absorption_vdf", "    <input name=\"absorption\" type=\"vector3\" value=\"0, 0, 0\" />\n"), "    <input name=\"vdf\" type=\"VDF\" nodename=\"Weighted\" />\n");
    }

    // A VDF node named Vdf weighed by the density, as Weighted.
    static std::string weightedVdf(const char* category,
                                   const std::string& inputs)
    {
        return std::string("  <") + category + " name=\"Vdf\" type=\"VDF\">\n" + inputs + "  </" + category + ">\n"
                                                                                                              "  <multiply name=\"Weighted\" type=\"VDF\">\n"
                                                                                                              "    <input name=\"in1\" type=\"VDF\" nodename=\"Vdf\" />\n"
                                                                                                              "    <input name=\"in2\" type=\"float\" nodename=\"Density\" />\n  </multiply>\n";
    }

    // The mean of one channel over a block of the sphere's middle, which falls left of centre on
    // frame 1; -1 after a gtest failure.
    float sphereMean(const std::string& document,
                     int channel)
    {
        std::vector<float> rgba;
        NodePtr render;
        if (!renderMaterial(document, &rgba, &render)) {
            return -1.f;
        }
        float sum = 0.f;
        for (int y = 15; y < 18; ++y) {
            for (int x = 10; x < 13; ++x) {
                sum += rgba[4 * pixelIndex(x, y) + channel];
            }
        }

        return sum / 9.f;
    }
};

TEST_F(USDRenderCyclesMtlxVolumeTest, AbsorptionVdfDarkensTheBackdropAndRemovingTheTerminalRestoresIt)
{
    if (!CyclesTestUtils::cyclesOrSkip()) {
        return;
    }
    const std::string nodes = "  <absorption_vdf name=\"Vdf\" type=\"VDF\">\n    <input name=\"absorption\" type=\"vector3\" value=\"8, 8, 8\" />\n  </absorption_vdf>\n"
                              "  <multiply name=\"Weighted\" type=\"VDF\">\n"
                              "    <input name=\"in1\" type=\"VDF\" nodename=\"Vdf\" />\n"
                              "    <input name=\"in2\" type=\"float\" nodename=\"Density\" />\n  </multiply>\n";
    const std::string volume = "    <input name=\"vdf\" type=\"VDF\" nodename=\"Weighted\" />\n";
    const float clear = sphereMean(clearDocument(), 1);
    const float defaulted = sphereMean(volumeDocument(std::string(), std::string()), 1);
    const float absorbed = sphereMean(volumeDocument(nodes, volume), 1);
    const float restored = sphereMean(volumeDocument(std::string(), std::string()), 1);
    ASSERT_GT(clear, 0.1f);
    EXPECT_LT(absorbed, 0.7f * clear) << "clear " << clear << ", absorbed " << absorbed << ", default volume " << defaulted;
    EXPECT_NEAR(defaulted, restored, 0.02f * defaulted) << "default volume " << defaulted << ", restored " << restored << ", clear " << clear;
}

// An anisotropic VDF is an absorption plus a scattering medium; its extinction is the sum, so it
// dims the backdrop at least as much as its absorption alone.
TEST_F(USDRenderCyclesMtlxVolumeTest, AnisotropicVdfAbsorbsAndScatters)
{
    if (!CyclesTestUtils::cyclesOrSkip()) {
        return;
    }
    const std::string nodes = "  <anisotropic_vdf name=\"Vdf\" type=\"VDF\">\n"
                              "    <input name=\"absorption\" type=\"vector3\" value=\"4, 4, 4\" />\n"
                              "    <input name=\"scattering\" type=\"vector3\" value=\"4, 4, 4\" />\n"
                              "    <input name=\"anisotropy\" type=\"float\" value=\"0.3\" />\n  </anisotropic_vdf>\n"
                              "  <multiply name=\"Weighted\" type=\"VDF\">\n"
                              "    <input name=\"in1\" type=\"VDF\" nodename=\"Vdf\" />\n"
                              "    <input name=\"in2\" type=\"float\" nodename=\"Density\" />\n  </multiply>\n";
    const std::string volume = "    <input name=\"vdf\" type=\"VDF\" nodename=\"Weighted\" />\n";
    const float clear = sphereMean(clearDocument(), 1);
    const float medium = sphereMean(volumeDocument(nodes, volume), 1);
    ASSERT_GT(clear, 0.1f);
    EXPECT_LT(medium, 0.9f * clear) << "clear " << clear << ", medium " << medium;
}

// The volume's EDF becomes an emission closure on the volume output: a red emitter adds red over
// the neutral backdrop and nothing to the other channels' ordering.
TEST_F(USDRenderCyclesMtlxVolumeTest, VolumeEdfEmitsIntoTheVolume)
{
    if (!CyclesTestUtils::cyclesOrSkip()) {
        return;
    }
    const std::string nodes = "  <uniform_edf name=\"Edf\" type=\"EDF\">\n    <input name=\"color\" type=\"color3\" value=\"40, 0, 0\" />\n  </uniform_edf>\n"
                              "  <multiply name=\"Weighted\" type=\"EDF\">\n"
                              "    <input name=\"in1\" type=\"EDF\" nodename=\"Edf\" />\n"
                              "    <input name=\"in2\" type=\"float\" nodename=\"Density\" />\n  </multiply>\n";
    const std::string volume = "    <input name=\"edf\" type=\"EDF\" nodename=\"Weighted\" />\n";
    const std::string clear = clearDocument();
    const float clearRed = sphereMean(clear, 0);
    const float clearGreen = sphereMean(clear, 1);
    const std::string document = volumeDocument(nodes, volume);
    const float red = sphereMean(document, 0);
    const float green = sphereMean(document, 1);
    ASSERT_GT(clearGreen, 0.1f);
    EXPECT_GT(red / green, 1.3f * (clearRed / clearGreen)) << "red/green " << red / green << " against " << clearRed / clearGreen << " without the volume; red " << red << ", green " << green << ", clear red " << clearRed << ", clear green " << clearGreen;
    if (HasFailure()) {
        const std::string translation = describeTranslation(lastStagePath(), "/MaterialX/Materials/Mat");
        const float defaultedRed = sphereMean(volumeDocument(std::string(), std::string()), 0);
        const float defaultedGreen = sphereMean(volumeDocument(std::string(), std::string()), 1);
        const std::string edfVolume = "    <input name=\"edf\" type=\"EDF\" nodename=\"Edf\" />\n";
        const std::string strongEdf = "  <uniform_edf name=\"Edf\" type=\"EDF\">\n    <input name=\"color\" type=\"color3\" value=\"40, 0, 0\" />\n  </uniform_edf>\n";
        const std::string weakEdf = "  <uniform_edf name=\"Edf\" type=\"EDF\">\n    <input name=\"color\" type=\"color3\" value=\"2, 0, 0\" />\n  </uniform_edf>\n";
        const std::string strongDocument = volumeDocument(strongEdf, edfVolume);
        const float strongRed = sphereMean(strongDocument, 0);
        const float strongGreen = sphereMean(strongDocument, 1);
        const std::string weakDocument = volumeDocument(weakEdf, edfVolume);
        const float weakRed = sphereMean(weakDocument, 0);
        const float weakGreen = sphereMean(weakDocument, 1);
        std::cerr << "diagnostics (red, green): density-weighted (40,0,0) " << red << ", " << green
                  << "; no volume terminal (default volume) " << defaultedRed << ", " << defaultedGreen
                  << "; clear volume " << clearRed << ", " << clearGreen
                  << "; (40,0,0) without density " << strongRed << ", " << strongGreen
                  << "; (2,0,0) without density " << weakRed << ", " << weakGreen << '\n';
        std::cerr << "translated network of the emitting volume:\n"
                  << translation << std::flush;
    }
}

// A subdivided plane, diced finely, in front of the camera with a constant height displacement of
// one unit toward it.
class USDRenderCyclesMtlxTrueDisplacementTest
    : public USDRenderCyclesMtlxDisplacementTest {
protected:
    virtual void SetUp() OVERRIDE
    {
        USDRenderCyclesMtlxDisplacementTest::SetUp();
        _transparentBackground = true;
        std::string stage = planeStage("(0, 0, 0)");
        const std::string none = "\"none\"";
        stage.replace(stage.find(none), none.size(), "\"catmullClark\"");
        _stageText = stage;
        std::map<std::string, PXR_NS::VtValue> settings = CyclesTestUtils::fixedSampling(16);
        settings["natron:subdivisionSurfaces"] = PXR_NS::VtValue(true);
        settings["natron:dicingRate"] = PXR_NS::VtValue(1.f);
        HydraRender::setRendererSettings(kRenderDelegateCyclesId, settings);
    }

    static std::string raisedDocument()
    {
        return "<?xml version=\"1.0\"?>\n<materialx version=\"1.39\" colorspace=\"lin_rec709\">\n"
               "  <displacement name=\"Disp\" type=\"displacementshader\">\n"
               "    <input name=\"displacement\" type=\"float\" value=\"1\" />\n"
               "    <input name=\"scale\" type=\"float\" value=\"1\" />\n"
               "  </displacement>\n"
               "  <standard_surface name=\"Surface\" type=\"surfaceshader\">\n"
               "    <input name=\"base\" type=\"float\" value=\"0.8\" />\n"
               "  </standard_surface>\n"
               "  <surfacematerial name=\"Mat\" type=\"material\">\n"
               "    <input name=\"surfaceshader\" type=\"surfaceshader\" nodename=\"Surface\" />\n"
               "    <input name=\"displacementshader\" type=\"displacementshader\" nodename=\"Disp\" />\n"
               "  </surfacematerial>\n</materialx>\n";
    }

    // The pixels the plane covers, by alpha; -1 after a gtest failure.
    int coverage(const std::string& document)
    {
        std::vector<float> rgba;
        NodePtr render;
        if (!renderMaterial(document, &rgba, &render)) {
            return -1;
        }
        int covered = 0;
        for (std::size_t i = 3; i < rgba.size(); i += 4) {
            if (rgba[i] > 0.5f) {
                ++covered;
            }
        }

        return covered;
    }
};

// The plane is 4 units wide at 6 units from the lens, so lifting it one unit toward the camera
// scales its footprint by (6 / 5)^2: true displacement moves the diced geometry and widens the
// silhouette, where bump leaves it as the undisplaced plane.
TEST_F(USDRenderCyclesMtlxTrueDisplacementTest, TrueDisplacementMovesTheSilhouetteWhereBumpDoesNot)
{
    if (!CyclesTestUtils::cyclesOrSkip()) {
        return;
    }
    registerDisplacementMethod("bump");
    const int bump = coverage(raisedDocument());
    const int flat = coverage(displacementDocument(nullptr, false));
    registerDisplacementMethod("true");
    const int raised = coverage(raisedDocument());
    ASSERT_GT(flat, 100);
    EXPECT_NEAR(flat, bump, 0.03f * flat) << "bump must leave the geometry where it was";
    EXPECT_GT(raised, 1.25f * flat) << "true displacement covered " << raised << " pixels against " << flat << " flat";
}

namespace {
const char* const kHeightFixture = NATRON_TESTS_FIXTURES_DIR "/mtlx/height-to-normal.usda";
const char* const kHeightImage = NATRON_TESTS_FIXTURES_DIR "/mtlx/height-to-normal-sine.exr";
const double kPi = 3.14159265358979323846;
// The fixture frames u in [0, 1] across the render, so a column is 1 / kBumpSize of a UV unit.
const int kBumpSize = 64;
// The sun's angle off the plane's normal, toward +u in the fixture.
const double kSunTiltDegrees = 45.;
// MaterialX's SOBEL_SCALE_FACTOR, by which heighttonormal divides the slope.
const double kSlopeDivisor = 16.;
// Cycles' Bump node samples the height again this fraction of a pixel's footprint away, its
// default Filter Width, and takes the slope from that forward difference.
const double kBumpFilterWidth = 0.1;

// The fixture's World with body added to it.
std::string
heightStage(const std::string& body)
{
    return "#usda 1.0\n(\n    defaultPrim = \"World\"\n    metersPerUnit = 0.01\n    upAxis = \"Y\"\n)\n\n"
           "def Xform \"World\" (\n    references = @"
        + std::string(kHeightFixture) + "@</World>\n)\n{\n" + body + "}\n";
}

// The fixture's Bumped material with its Bump's scale and its Tiling of the UVs set.
std::string
bumpedOverrides(double scale,
                double tiling)
{
    return "    over \"Looks\"\n    {\n        over \"Bumped\"\n        {\n"
           "            over \"Bump\"\n            {\n                float inputs:scale = "
        + std::to_string(scale) + "\n            }\n"
                                  "            over \"Tiling\"\n            {\n                float2 inputs:in2 = ("
        + std::to_string(tiling) + ", " + std::to_string(tiling) + ")\n            }\n        }\n    }\n";
}

// The plane bound to the network Blender's MaterialX export writes for a bump: inside a nodegraph,
// one channel of an image through heighttonormal into a normalmap that every BSDF reads for its
// normal, the BSDFs mixed and layered into the graph's output, and an ND_surface outside it.
std::string
blenderMaterial(double scale)
{
    const std::string graph = "</World/Looks/Blender/NodeGraphs/";
    const std::string open = "            def Shader \"";
    const std::string head = "\"\n            {\n                uniform token info:id = \"";
    const std::string close = "            }\n";
    const std::string normal = "                float3 inputs:normal.connect = " + graph + "Bump.outputs:out>\n";
    return "    over \"Plane\"\n    {\n        rel material:binding = </World/Looks/Blender>\n    }\n"
           "    over \"Looks\"\n    {\n        def Material \"Blender\"\n        {\n"
           "            token outputs:mtlx:surface.connect = </World/Looks/Blender/Surface.outputs:out>\n"
           "            def Shader \"Surface\"\n            {\n                uniform token info:id = \"ND_surface\"\n"
           "                token inputs:bsdf.connect = </World/Looks/Blender/NodeGraphs.outputs:BSDF_out>\n"
           "                token outputs:out\n            }\n"
           "            def NodeGraph \"NodeGraphs\"\n            {\n"
           "            token outputs:BSDF_out.connect = "
        + graph + "Layer.outputs:out>\n"
        + open + "Image" + head + "ND_image_vector4\"\n                asset inputs:file = @" + kHeightImage + "@\n"
        + "                string inputs:filtertype = \"linear\"\n                string inputs:uaddressmode = \"periodic\"\n"
          "                string inputs:vaddressmode = \"periodic\"\n                float4 outputs:out\n"
        + close
        + open + "Channel" + head + "ND_extract_vector4\"\n                float4 inputs:in.connect = " + graph + "Image.outputs:out>\n"
        + "                int inputs:index = 0\n                float outputs:out\n"
        + close
        + open + "Height" + head + "ND_heighttonormal_vector3\"\n                float inputs:in.connect = " + graph + "Channel.outputs:out>\n"
        + "                float inputs:scale = " + std::to_string(scale) + "\n                float3 outputs:out\n"
        + close
        + open + "Bump" + head + "ND_normalmap_float\"\n                float3 inputs:in.connect = " + graph + "Height.outputs:out>\n"
        + "                float inputs:scale = 1\n                float3 outputs:out\n"
        + close
        + open + "Diffuse" + head + "ND_oren_nayar_diffuse_bsdf\"\n                float inputs:weight = 1\n"
        + "                color3f inputs:color = (0.8, 0.8, 0.8)\n                float inputs:roughness = 0\n" + normal
        + "                token outputs:out\n"
        + close
        + open + "Translucent" + head + "ND_translucent_bsdf\"\n                color3f inputs:color = (0.8, 0.8, 0.8)\n" + normal
        + "                token outputs:out\n"
        + close
        + open + "Mix" + head + "ND_mix_bsdf\"\n                token inputs:bg.connect = " + graph + "Diffuse.outputs:out>\n"
        + "                token inputs:fg.connect = " + graph + "Translucent.outputs:out>\n"
        + "                float inputs:mix = 0\n                token outputs:out\n"
        + close
        + open + "Gloss" + head + "ND_dielectric_bsdf\"\n                float inputs:weight = 0.5\n"
        + "                float inputs:ior = 1.45\n                float2 inputs:roughness = (0.5, 0.5)\n"
          "                color3f inputs:tint = (1, 1, 1)\n                string inputs:scatter_mode = \"R\"\n"
        + normal + "                token outputs:out\n"
        + close
        + open + "Layer" + head + "ND_layer_bsdf\"\n                token inputs:top.connect = " + graph + "Gloss.outputs:out>\n"
        + "                token inputs:base.connect = " + graph + "Mix.outputs:out>\n                token outputs:out\n"
        + close
        + "            }\n        }\n    }\n";
}

// The mean of channel c over each column, left to right.
std::vector<double>
columnMeans(const std::vector<float>& rgba,
            int size,
            int c)
{
    std::vector<double> means((std::size_t)size, 0.);
    for (int y = 0; y < size; ++y) {
        for (int x = 0; x < size; ++x) {
            means[(std::size_t)x] += rgba[((std::size_t)y * size + x) * 4 + c];
        }
    }
    for (double& mean : means) {
        mean /= size;
    }
    return means;
}

std::vector<double>
ratios(const std::vector<double>& bumped,
       const std::vector<double>& flat)
{
    std::vector<double> out(bumped.size(), 0.);
    for (std::size_t i = 0; i < bumped.size() && i < flat.size(); ++i) {
        out[i] = flat[i] > 0. ? bumped[i] / flat[i] : 0.;
    }
    return out;
}

// The bumped plane's diffuse shading over the flat plane's, column by column. MaterialX's
// heighttonormal tilts the tangent-space normal to normalize(-k dh/du, 0, 1) with k = scale / 16,
// for h = 0.5 + 0.5 sin(2 pi tiling u); Cycles takes dh/du as its Bump's forward difference over
// kBumpFilterWidth of a column. Lambert's cosine to the tilted sun over its cosine to the flat
// normal is then scaled by Cycles' bump map correction, the GGX shadowing term it applies to a
// diffuse closure whose normal is bent, and averaged over the UVs of each column.
std::vector<double>
expectedRatios(double scale,
               double tiling,
               int size)
{
    const double step = kBumpFilterWidth / size;
    const double tilt = kSunTiltDegrees * kPi / 180.;
    const double tan2Tilt = std::tan(tilt) * std::tan(tilt);
    const int perColumn = 32;
    std::vector<double> out((std::size_t)size, 0.);
    for (int i = 0; i < size; ++i) {
        double sum = 0.;
        for (int j = 0; j < perColumn; ++j) {
            const double u = (i + (j + 0.5) / perColumn) / size;
            const double slope = 0.5 * (std::sin(2. * kPi * tiling * (u + step)) - std::sin(2. * kPi * tiling * u)) / step;
            const double lean = -scale / kSlopeDivisor * slope;
            const double cosine = (lean * std::sin(tilt) + std::cos(tilt)) / (std::sqrt(1. + lean * lean) * std::cos(tilt));
            const double alpha2 = std::min(1., 0.125 * lean * lean);
            const double shadowing = 2. / (1. + std::sqrt(1. + alpha2 * tan2Tilt));
            sum += cosine * shadowing;
        }
        out[(std::size_t)i] = sum / perColumn;
    }
    return out;
}

double
meanOf(const std::vector<double>& values)
{
    double sum = 0.;
    for (double v : values) {
        sum += v;
    }
    return values.empty() ? 0. : sum / (double)values.size();
}

std::size_t
peakColumn(const std::vector<double>& values)
{
    return (std::size_t)(std::max_element(values.begin(), values.end()) - values.begin());
}

// How far shading across the columns follows cos(2 pi tiling u): negative where it is darkest as
// the height rises toward the sun.
double
risingFactor(const std::vector<double>& values,
             double tiling)
{
    const double mean = meanOf(values);
    double sum = 0.;
    for (std::size_t i = 0; i < values.size(); ++i) {
        sum += (values[i] - mean) * std::cos(2. * kPi * tiling * (i + 0.5) / (double)values.size());
    }
    return values.empty() ? 0. : 2. * sum / (double)values.size();
}

// The expectation models Cycles' own finite difference and bump map correction, so what is left is
// what it cannot pin down: the difference runs along the surface differential Cycles picks, which
// need not be u, moving the phase by up to a twentieth of a column; linear texture filtering makes
// the slope a chord of one or a few texels of a 256 texel period, under 0.1% short; the pixel filter
// blurs the tiling-4 peak by under 0.01; and 16 samples a pixel over 64 rows a column leave
// sub-percent noise. Those sum to about 0.01 at the peak. The tolerances are MoonRay's, which leave
// several times that, and stay well under the bump's own effect: a mean of 0.88 and a peak of 1.38
// at tiling 4, a peak of 1.17 at tiling 1. The mean barely moves at tiling 1, so there the peak, its
// column and the rising factor carry the comparison.
const double kMeanTolerance = 0.02;
const double kPeakTolerance = 0.04;
// A render and its mirror differ by the same filters and noise, at different phases.
const double kMirrorTolerance = 0.04;
// The share of the rising factor the analytic one must match.
const double kRisingTolerance = 0.25;
} // anon namespace

class USDRenderCyclesMtlxBumpTest
    : public USDRenderCyclesMtlxTest {
protected:
    // Renders the fixture with body added to its World. False after a gtest failure.
    bool renderHeight(const std::string& body,
                      std::vector<float>* rgba,
                      NodePtr* render)
    {
        HydraRender::releaseAllCpuEngines();
        const QString stage = _dir.path() + QString::fromUtf8("/height") + QString::number(_files) + QString::fromUtf8(".usda");
        ++_files;
        if (!_dir.isValid() || !write(stage, heightStage(body))) {
            ADD_FAILURE() << "cannot write the stage under " << _dir.path().toStdString();

            return false;
        }
        return renderStageFile(stage, kBumpSize, rgba, render);
    }

    // The green channel's column means of a render with no warning; empty after a gtest failure.
    std::vector<double> columns(const std::string& body)
    {
        std::vector<float> rgba;
        NodePtr render;
        if (!renderHeight(body, &rgba, &render)) {
            return std::vector<double>();
        }
        EXPECT_FALSE(hasWarning(render)) << messageOf(render);
        return columnMeans(rgba, kBumpSize, 1);
    }

    // The flat plane's columns: the same network at a scale of zero, evenly lit.
    std::vector<double> flatColumns(const std::string& body)
    {
        const std::vector<double> lines = columns(body);
        const double mean = meanOf(lines);
        EXPECT_GT(mean, 0.02) << "the flat plane renders black";
        for (double line : lines) {
            EXPECT_NEAR(mean, line, 0.02 * mean) << "the flat plane is not evenly lit";
        }
        return lines;
    }

    // The mean and the peak against MaterialX's, and the sign of the lean: Cycles' Bump tilts the
    // normal toward -grad h, so with the sun toward +u a positive scale darkens where the height
    // rises toward +u, and the brightest column is where it falls fastest.
    static void expectAnalytic(const std::vector<double>& measured,
                               double scale,
                               double tiling,
                               const std::string& label)
    {
        ASSERT_EQ((std::size_t)kBumpSize, measured.size()) << label;
        const std::vector<double> expected = expectedRatios(scale, tiling, kBumpSize);
        EXPECT_NEAR(meanOf(expected), meanOf(measured), kMeanTolerance) << label;
        EXPECT_NEAR(*std::max_element(expected.begin(), expected.end()), *std::max_element(measured.begin(), measured.end()), kPeakTolerance) << label;

        const double rising = risingFactor(measured, tiling);
        if (scale > 0.) {
            EXPECT_LT(rising, 0.) << label << ": the bump leans toward +grad h";
        } else {
            EXPECT_GT(rising, 0.) << label << ": a negative scale does not lean toward +grad h";
        }
        EXPECT_NEAR(risingFactor(expected, tiling), rising, kRisingTolerance * std::fabs(risingFactor(expected, tiling))) << label;

        // Every period holds an equal peak, so noise alone picks which one is the brightest.
        const int period = (int)(kBumpSize / tiling);
        const int distance = std::abs((int)peakColumn(expected) - (int)peakColumn(measured)) % period;
        const int wrapped = std::min(distance, period - distance);
        EXPECT_LE(wrapped, (int)(kBumpSize / (8. * tiling))) << label << ": the brightest column is " << peakColumn(measured) << ", expected " << peakColumn(expected);
    }

    // A negative scale is the positive one's bump half a period along.
    static void expectMirrored(const std::vector<double>& positive,
                               const std::vector<double>& negative,
                               double tiling,
                               const std::string& label)
    {
        ASSERT_EQ(positive.size(), negative.size()) << label;
        const std::size_t half = (std::size_t)(positive.size() / (2. * tiling));
        double worst = 0.;
        for (std::size_t i = 0; i < positive.size(); ++i) {
            worst = std::max(worst, std::fabs(negative[i] - positive[(i + half) % positive.size()]));
        }
        EXPECT_LT(worst, kMirrorTolerance) << label;
    }
};

TEST_F(USDRenderCyclesMtlxBumpTest, HeightShadesAsMaterialXAtUvScales1And4AndMirrorsWhenNegative)
{
    if (!CyclesTestUtils::cyclesOrSkip()) {
        return;
    }
    const std::vector<double> flat = flatColumns(bumpedOverrides(0., 1.));
    ASSERT_EQ((std::size_t)kBumpSize, flat.size());
    for (double tiling : { 1., 4. }) {
        const std::string label = "tiling " + std::to_string(tiling);
        const std::vector<double> positive = ratios(columns(bumpedOverrides(1., tiling)), flat);
        expectAnalytic(positive, 1., tiling, label + ", scale 1");
        const std::vector<double> negative = ratios(columns(bumpedOverrides(-1., tiling)), flat);
        expectAnalytic(negative, -1., tiling, label + ", scale -1");
        expectMirrored(positive, negative, tiling, label);
    }
}

// The specular layer adds its own bent highlight, so only the lean's sign and rough size are held
// to MaterialX's diffuse expectation here.
TEST_F(USDRenderCyclesMtlxBumpTest, BlenderShapedBsdfNetworkWithAnImageHeightRendersWithoutFallback)
{
    if (!CyclesTestUtils::cyclesOrSkip()) {
        return;
    }
    std::vector<float> rgba;
    NodePtr render;
    ASSERT_TRUE(renderHeight(blenderMaterial(1.), &rgba, &render));
    EXPECT_FALSE(hasWarning(render)) << messageOf(render) << "\n"
                                     << describeTranslation(QString::fromUtf8("%1/height%2.usda").arg(_dir.path()).arg(_files - 1).toStdString(), "/World/Looks/Blender");
    const double red = meanOf(columnMeans(rgba, kBumpSize, 0));
    const double green = meanOf(columnMeans(rgba, kBumpSize, 1));
    EXPECT_GT(green, 0.02) << "the plane renders black";
    EXPECT_NEAR(red, green, 0.1 * red) << "the plane is not grey, as the fallback's magenta is not";

    const std::vector<double> flat = flatColumns(blenderMaterial(0.));
    ASSERT_EQ((std::size_t)kBumpSize, flat.size());
    const std::vector<double> bumped = ratios(columnMeans(rgba, kBumpSize, 1), flat);
    EXPECT_LT(risingFactor(bumped, 1.), -0.25 * std::fabs(risingFactor(expectedRatios(1., 1., kBumpSize), 1.))) << "the bump does not lean toward -grad h";
}
