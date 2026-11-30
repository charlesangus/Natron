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

#include "USDVolumeMaterial.h"

#include <algorithm>
#include <cfloat>
#include <cmath>
#include <functional>
#include <string>

#include "Engine/AppManager.h"
#include "Engine/ContentHasher.h"
#include "Engine/KnobTypes.h"
#include "Engine/Nodes/Scene/SceneCaches.h"
#include "Engine/Nodes/Scene/SceneNodeAuthoring.h"
#include "Engine/Nodes/Scene/SceneNodeKnobs.h"
#include "Engine/Nodes/Scene/SceneOps.h"
#include "Engine/Nodes/Scene/UsdIncludes.h"

NATRON_NAMESPACE_ENTER

namespace {
KnobDoublePtr
makeDoubleKnob(USDVolumeMaterial* holder,
               const KnobPagePtr& page,
               const QString& label,
               const char* name,
               const QString& toolTip,
               double defaultValue,
               double minimum,
               double maximum,
               double displayMaximum)
{
    KnobDoublePtr knob = AppManager::createKnob<KnobDouble>(holder, label);

    knob->setName(name);
    knob->setHintToolTip(toolTip);
    knob->setDefaultValue(defaultValue);
    knob->setMinimum(minimum);
    knob->setMaximum(maximum);
    knob->setDisplayMinimum(minimum);
    knob->setDisplayMaximum(displayMaximum);
    page->addKnob(knob);

    return knob;
}

KnobColorPtr
makeColorKnob(USDVolumeMaterial* holder,
              const KnobPagePtr& page,
              const QString& label,
              const char* name,
              const QString& toolTip,
              double defaultValue)
{
    KnobColorPtr knob = AppManager::createKnob<KnobColor>(holder, label, 3);

    knob->setName(name);
    knob->setHintToolTip(toolTip);
    for (int d = 0; d < 3; ++d) {
        knob->setDefaultValue(defaultValue, d);
    }
    page->addKnob(knob);

    return knob;
}

KnobStringPtr
makeGridKnob(USDVolumeMaterial* holder,
             const KnobPagePtr& page,
             const QString& label,
             const char* name,
             const QString& toolTip,
             const std::string& defaultValue)
{
    KnobStringPtr knob = AppManager::createKnob<KnobString>(holder, label);

    knob->setName(name);
    knob->setHintToolTip(toolTip);
    knob->setDefaultValue(defaultValue);
    knob->setAnimationEnabled(false);
    page->addKnob(knob);

    return knob;
}

// Cycles' principled volume extinction for a scattering colour and an absorption colour, per
// channel: colour + (1 - colour)(1 - sqrt(absorption)), each factor clamped at 0 as Cycles does.
PXR_NS::GfVec3f
extinctionColor(const PXR_NS::GfVec3f& color,
                const PXR_NS::GfVec3f& absorption)
{
    PXR_NS::GfVec3f out;
    for (int c = 0; c < 3; ++c) {
        const float scatter = std::max(color[c], 0.f);
        out[c] = scatter + std::max(1.f - scatter, 0.f) * std::max(1.f - std::sqrt(std::max(absorption[c], 0.f)), 0.f);
    }

    return out;
}

// MoonRay scatters diffuse_color times the extinction, so the scattering colour over the
// extinction colour gives the scattering Cycles gives.
PXR_NS::GfVec3f
moonRayDiffuseColor(const PXR_NS::GfVec3f& color,
                    const PXR_NS::GfVec3f& extinction)
{
    PXR_NS::GfVec3f out;
    for (int c = 0; c < 3; ++c) {
        out[c] = (extinction[c] > 0.f) ? std::max(color[c], 0.f) / extinction[c] : 0.f;
    }

    return out;
}
} // anonymous namespace

USDVolumeMaterial::USDVolumeMaterial(NodePtr node)
    : NativeEffectBase(node)
{
}

USDVolumeMaterial::~USDVolumeMaterial()
{
}

const NodeSpec*
USDVolumeMaterial::nodeSpec() const
{
    return staticNodeSpec<kNodeSpec>();
}

std::string
USDVolumeMaterial::getShaderPath()
{
    SceneCaches::registerLiveTextures(nullptr);
    const PXR_NS::PlugPluginPtr plugin = PXR_NS::PlugRegistry::GetInstance().GetPluginWithName("natronLiveTexture");

    return plugin ? plugin->FindPluginResource(kUSDVolumeMaterialShaderFile, true) : std::string();
}

void
USDVolumeMaterial::onScriptNameChanged(const std::string& /*fullyQualifiedName*/)
{
    followSceneNodeRename(_primPath.lock(), getSceneNodeDefaultPrimPath(this, "VolumeMaterial"));
}

void
USDVolumeMaterial::initializeKnobs()
{
    KnobPagePtr page = createKnob<KnobPage>(tr("Controls"));

    _primPath = createScenePrimPathKnob(this, page, getSceneNodeDefaultPrimPath(this, "VolumeMaterial"),
                                        tr("The path of the material prim the node authors. Its shaders are authored under it."));

    _density = makeDoubleKnob(this, page, tr("Density"), kUSDVolumeMaterialParamDensity,
                              tr("How thick the volume is: the density grid's values are multiplied by it. 0 makes the "
                                 "volume invisible apart from its emission. Cycles: density. MoonRay: attenuation_intensity. "
                                 "Storm: scales its extinction and scattering."),
                              1., 0., DBL_MAX, 10.);
    _color = makeColorKnob(this, page, tr("Color"), kUSDVolumeMaterialParamColor,
                           tr("The colour of the light the volume scatters, its albedo, in the project working space. "
                              "Cycles: color. MoonRay: diffuse_color, divided by the extinction colour (see Absorption "
                              "Color) since MoonRay scales its scattering by the extinction. Storm scatters one value for "
                              "all channels, the colour's luminance, and shows the colour itself as a soft glow where the "
                              "volume is dense, so the viewer has the hue without the renderers' coloured lighting."),
                           0.5);
    _absorptionColor = makeColorKnob(this, page, tr("Absorption Color"), kUSDVolumeMaterialParamAbsorptionColor,
                                     tr("The colour of the light the volume lets through where it absorbs rather than "
                                        "scatters: black, the default, absorbs every channel alike. The extinction per "
                                        "channel is Density x (Color + (1 - Color)(1 - sqrt(Absorption Color))). Cycles: "
                                        "absorption_color. MoonRay: attenuation_color, set to that extinction colour. Storm "
                                        "takes its luminance, so its shadows through the volume stay grey."),
                                     0.);
    _anisotropy = makeDoubleKnob(this, page, tr("Anisotropy"), kUSDVolumeMaterialParamAnisotropy,
                                 tr("Which way the volume scatters light: 0 alike in every direction, towards 1 onwards "
                                    "along the light's path (bright when looking towards the light), towards -1 back the "
                                    "way the light came. A Henyey-Greenstein phase in every renderer."),
                                 0., -1., 1., 1.);
    _anisotropy.lock()->setDisplayMinimum(-1.);
    _emissionStrength = makeDoubleKnob(this, page, tr("Emission Strength"), kUSDVolumeMaterialParamEmissionStrength,
                                       tr("How much light the volume gives off, scaling the emission grid's values. 0, the "
                                          "default, gives off none. Cycles: emission_strength, multiplied by the emission "
                                          "grid. MoonRay: emission_intensity. Storm: scales its emission."),
                                       0., 0., DBL_MAX, 10.);
    _emissionColor = makeColorKnob(this, page, tr("Emission Color"), kUSDVolumeMaterialParamEmissionColor,
                                   tr("The colour of the light the volume gives off, in the project working space. "
                                      "Cycles and MoonRay: emission_color."),
                                   1.);
    _densityGrid = makeGridKnob(this, page, tr("Density Grid"), kUSDVolumeMaterialParamDensityGrid,
                                tr("The field the density is read from: the name the volume binds it under (its field:<name> "
                                   "relationship), as USDVolume's Field Name. Cycles: density_attribute. Storm: the field "
                                   "it reads. MoonRay always reads the field bound as field:density, whatever this says."),
                                "density");
    _emissionGrid = makeGridKnob(this, page, tr("Emission Grid"), kUSDVolumeMaterialParamEmissionGrid,
                                 tr("The field the emission is read from, by the name the volume binds it under. Empty, the "
                                    "default, uses the density grid, so the volume glows where it is dense. Cycles and Storm "
                                    "read the field named. MoonRay reads the field bound as field:emission when the volume "
                                    "has one, and the density field otherwise."),
                                 std::string());
} // USDVolumeMaterial::initializeKnobs

bool
USDVolumeMaterial::authorLayer(const SceneLayerEdit& edit,
                               const std::string& shaderPath,
                               std::string* errorMessage) const
{
    PXR_NS::SdfPath path;

    if (!SceneNodeAuthoring::getPrimPath(_primPath.lock(), &path, errorMessage)) {
        return false;
    }
    PXR_NS::UsdStageRefPtr stage = SceneNodeAuthoring::openLayerStage(edit, errorMessage);
    if (!stage) {
        return false;
    }
    KnobDoublePtr density = _density.lock();
    KnobColorPtr color = _color.lock();
    KnobColorPtr absorption = _absorptionColor.lock();
    KnobDoublePtr anisotropy = _anisotropy.lock();
    KnobDoublePtr emissionStrength = _emissionStrength.lock();
    KnobColorPtr emissionColor = _emissionColor.lock();
    KnobStringPtr densityGridKnob = _densityGrid.lock();
    KnobStringPtr emissionGridKnob = _emissionGrid.lock();
    if (!density || !color || !absorption || !anisotropy || !emissionStrength || !emissionColor || !densityGridKnob || !emissionGridKnob) {
        *errorMessage = tr("The node is being destroyed").toStdString();

        return false;
    }
    const std::string densityGrid = densityGridKnob->getValue();
    std::string emissionGrid = emissionGridKnob->getValue();
    if (emissionGrid.empty()) {
        emissionGrid = densityGrid;
    }

    using SceneNodeAuthoring::authorValue;
    using SceneNodeAuthoring::isAnimated;
    const auto floatAt = [](const KnobDoublePtr& knob) {
        return [knob](double frame) { return (float)knob->getValueAtTime(frame, 0); };
    };
    const auto colorAt = [](const KnobColorPtr& knob) {
        return [knob](double frame) {
            return PXR_NS::GfVec3f((float)knob->getValueAtTime(frame, 0), (float)knob->getValueAtTime(frame, 1), (float)knob->getValueAtTime(frame, 2));
        };
    };
    const auto extinctionAt = [&colorAt, &color, &absorption](double frame) { return extinctionColor(colorAt(color)(frame), colorAt(absorption)(frame)); };
    const bool scatterAnimated = isAnimated(color) || isAnimated(absorption);

    const QString pathString = QString::fromStdString(path.GetString());
    const PXR_NS::UsdShadeMaterial material = PXR_NS::UsdShadeMaterial::Define(stage, path);
    if (!material) {
        *errorMessage = tr("USD could not define a material at %1.").arg(pathString).toStdString();

        return false;
    }
    // Defines the shader name under the material, of id or, for an empty id, of shaderPath's glslfx.
    const auto defineShader = [&stage, &path](const char* name,
                                              const char* id,
                                              const std::string& source) {
        PXR_NS::UsdShadeShader shader = PXR_NS::UsdShadeShader::Define(stage, path.AppendChild(PXR_NS::TfToken(name)));
        const bool ok = shader && (id ? bool(shader.CreateIdAttr(PXR_NS::VtValue(PXR_NS::TfToken(id)))) : shader.SetSourceAsset(PXR_NS::SdfAssetPath(source), PXR_NS::TfToken("glslfx")));

        return ok ? shader : PXR_NS::UsdShadeShader();
    };
    const auto setString = [](PXR_NS::UsdShadeShader shader,
                              const char* name,
                              const std::string& value) {
        const PXR_NS::UsdShadeInput input = shader.CreateInput(PXR_NS::TfToken(name), PXR_NS::SdfValueTypeNames->String);

        return input && input.Set(value);
    };
    const auto setToken = [](PXR_NS::UsdShadeShader shader,
                             const char* name,
                             const std::string& value) {
        const PXR_NS::UsdShadeInput input = shader.CreateInput(PXR_NS::TfToken(name), PXR_NS::SdfValueTypeNames->Token);

        return input && input.Set(PXR_NS::TfToken(value));
    };
    const auto setFloat = [&edit, &floatAt](PXR_NS::UsdShadeShader shader,
                                            const char* name,
                                            const KnobDoublePtr& knob) {
        const PXR_NS::UsdShadeInput input = shader.CreateInput(PXR_NS::TfToken(name), PXR_NS::SdfValueTypeNames->Float);

        return input && authorValue(input.GetAttr(), edit, isAnimated(knob), floatAt(knob));
    };
    const auto setColor = [&edit](PXR_NS::UsdShadeShader shader,
                                  const char* name,
                                  bool animated,
                                  const std::function<PXR_NS::GfVec3f(double)>& valueAt) {
        const PXR_NS::UsdShadeInput input = shader.CreateInput(PXR_NS::TfToken(name), PXR_NS::SdfValueTypeNames->Color3f);

        return input && authorValue(input.GetAttr(), edit, animated, valueAt);
    };
    const auto connect = [](PXR_NS::UsdShadeShader shader,
                            const char* input,
                            const PXR_NS::SdfValueTypeName& type,
                            const PXR_NS::UsdShadeOutput& source) {
        const PXR_NS::UsdShadeInput in = shader.CreateInput(PXR_NS::TfToken(input), type);

        return source && in && in.ConnectToSource(source);
    };
    const auto connectVolume = [&material](const char* context,
                                           PXR_NS::UsdShadeShader shader,
                                           const char* outputName) {
        const PXR_NS::UsdShadeOutput output = shader.CreateOutput(PXR_NS::TfToken(outputName), PXR_NS::SdfValueTypeNames->Token);

        return output && material.CreateVolumeOutput(PXR_NS::TfToken(context)).ConnectToSource(output);
    };

    // Cycles. Its own emission is uniform wherever the volume is, so the emission grid, read as an
    // attribute, scales Emission Strength to make it follow the grid as in the other renderers.
    // hdCycles finds the volume terminal by the shader output named Volume.
    {
        PXR_NS::UsdShadeShader volume = defineShader(kUSDVolumeMaterialCyclesShader, "cycles_principled_volume", std::string());
        PXR_NS::UsdShadeShader grid = defineShader(kUSDVolumeMaterialCyclesEmissionGrid, "cycles_attribute", std::string());
        PXR_NS::UsdShadeShader emission = defineShader(kUSDVolumeMaterialCyclesEmission, "cycles_math", std::string());
        const bool ok = volume && grid && emission
            && setString(grid, "attribute", emissionGrid)
            && setToken(emission, "math_type", "multiply")
            && connect(emission, "value1", PXR_NS::SdfValueTypeNames->Float, grid.CreateOutput(PXR_NS::TfToken("Fac"), PXR_NS::SdfValueTypeNames->Float))
            && setFloat(emission, "value2", emissionStrength)
            && setFloat(volume, "density", density)
            && setColor(volume, "color", isAnimated(color), colorAt(color))
            && setColor(volume, "absorption_color", isAnimated(absorption), colorAt(absorption))
            && setFloat(volume, "anisotropy", anisotropy)
            && connect(volume, "emission_strength", PXR_NS::SdfValueTypeNames->Float, emission.CreateOutput(PXR_NS::TfToken("Value"), PXR_NS::SdfValueTypeNames->Float))
            && setColor(volume, "emission_color", isAnimated(emissionColor), colorAt(emissionColor))
            && setString(volume, "density_attribute", densityGrid)
            && connectVolume("cycles", volume, "Volume");
        if (!ok) {
            *errorMessage = tr("USD could not author the Cycles volume shader of the material at %1.").arg(pathString).toStdString();

            return false;
        }
    }

    // MoonRay reads its volume's density and emission fields by their fixed names, so neither grid
    // name reaches it.
    {
        PXR_NS::UsdShadeShader volume = defineShader(kUSDVolumeMaterialMoonRayShader, "BaseVolume", std::string());
        const bool ok = volume
            && setFloat(volume, "attenuation_intensity", density)
            && setColor(volume, "attenuation_color", scatterAnimated, extinctionAt)
            && setColor(volume, "diffuse_color", scatterAnimated, [&colorAt, &color, &extinctionAt](double frame) { return moonRayDiffuseColor(colorAt(color)(frame), extinctionAt(frame)); })
            && setFloat(volume, "anisotropy", anisotropy)
            && setFloat(volume, "emission_intensity", emissionStrength)
            && setColor(volume, "emission_color", isAnimated(emissionColor), colorAt(emissionColor))
            && connectVolume("moonray", volume, "volume");
        if (!ok) {
            *errorMessage = tr("USD could not author the MoonRay volume shader of the material at %1.").arg(pathString).toStdString();

            return false;
        }
    }

    // Storm reads fields only through field reader nodes connected to the shader's inputs.
    {
        PXR_NS::UsdShadeShader volume = defineShader(kUSDVolumeMaterialStormShader, nullptr, shaderPath);
        const auto fieldReader = [&defineShader, &setToken](const char* name,
                                                            const std::string& fieldName) {
            PXR_NS::UsdShadeShader reader = defineShader(name, "HwFieldReader_float", std::string());
            const bool ok = reader && setToken(reader, "fieldname", fieldName);

            return ok ? reader.CreateOutput(PXR_NS::TfToken("result"), PXR_NS::SdfValueTypeNames->Float) : PXR_NS::UsdShadeOutput();
        };
        const bool ok = volume
            && connect(volume, "densityField", PXR_NS::SdfValueTypeNames->Float, fieldReader(kUSDVolumeMaterialStormDensityField, densityGrid))
            && connect(volume, "emissionField", PXR_NS::SdfValueTypeNames->Float, fieldReader(kUSDVolumeMaterialStormEmissionField, emissionGrid))
            && setFloat(volume, "density", density)
            && setColor(volume, "color", isAnimated(color), colorAt(color))
            && setColor(volume, "absorptionColor", isAnimated(absorption), colorAt(absorption))
            && setFloat(volume, "anisotropy", anisotropy)
            && setFloat(volume, "emissionStrength", emissionStrength)
            && setColor(volume, "emissionColor", isAnimated(emissionColor), colorAt(emissionColor))
            && connectVolume("glslfx", volume, "volume");
        if (!ok) {
            *errorMessage = tr("USD could not author the Storm volume shader of the material at %1.").arg(pathString).toStdString();

            return false;
        }
    }

    return true;
} // USDVolumeMaterial::authorLayer

StatusEnum
USDVolumeMaterial::renderScene(const SceneRenderActionArgs& /*args*/,
                               ScenePayload* outputScene,
                               std::string* errorMessage)
{
    const std::string shaderPath = getShaderPath();
    if (shaderPath.empty()) {
        *errorMessage = tr("The volume shader %1 is missing from this installation (Resources/usd/natronLiveTexture).")
                            .arg(QString::fromUtf8(kUSDVolumeMaterialShaderFile))
                            .toStdString();
        setPersistentMessage(eMessageTypeError, *errorMessage);

        return eStatusFailed;
    }
    ContentHasher facts;
    facts.appendString(shaderPath);
    SceneLayerReads reads;
    reads.upstream = SceneLayerMemo::Key::eUpstreamReadFacts;
    reads.factsDigest = facts.finalize();
    if (!emitSceneLayer(ScenePayload(), reads, [this, &shaderPath](const SceneLayerEdit& edit, std::string* error) { return authorLayer(edit, shaderPath, error); }, outputScene, errorMessage)) {
        setPersistentMessage(eMessageTypeError, *errorMessage);

        return eStatusFailed;
    }
    clearPersistentMessage(false);

    return eStatusOK;
} // USDVolumeMaterial::renderScene

NATRON_NAMESPACE_EXIT
