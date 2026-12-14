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

struct FireRampStop {
    double position;
    float rgb[3];
};

const FireRampStop kFireRamp[] = {
    { 0., { 0.f, 0.f, 0.f } },
    { 0.25, { 0.5f, 0.02f, 0.f } },
    { 0.5, { 1.f, 0.2f, 0.01f } },
    { 0.75, { 1.f, 0.55f, 0.1f } },
    { 1., { 1.f, 0.9f, 0.6f } },
};
const int kFireRampStops = (int)(sizeof(kFireRamp) / sizeof(kFireRamp[0]));

USDVolumeMaterial::RampColor
rampColorAt(const KnobParametricPtr& ramp,
            double position)
{
    USDVolumeMaterial::RampColor color;
    for (int c = 0; c < 3; ++c) {
        double value = 0.;
        if (ramp->getValue(c, position, &value) != eStatusOK) {
            value = 0.;
        }
        color[c] = (float)value;
    }

    return color;
}

// Paints the ramp's colours behind its curves, across the whole height of the view.
void
installRampPainter(const KnobParametricPtr& ramp)
{
    const KnobParametricWPtr weakRamp = ramp;

    ramp->setBackgroundPainter([weakRamp](const ParametricBackgroundContext& context) {
        ParametricBackground background;
        const KnobParametricPtr knob = weakRamp.lock();
        const double x0 = (std::max)(0., context.xMin);
        const double x1 = (std::min)(1., context.xMax);
        if (!knob || !(x1 > x0)) {
            return background;
        }
        const int kSliceWidthPixels = 2;
        const int kMaxSlices = 512;
        int slices = 1;
        if (context.pixelScaleX > 0.) {
            slices = (int)std::ceil((x1 - x0) / (kSliceWidthPixels * context.pixelScaleX));
        }
        slices = (std::max)(1, (std::min)(slices, kMaxSlices));
        background.quads.resize(slices);
        for (int i = 0; i < slices; ++i) {
            const double left = x0 + (x1 - x0) * double(i) / slices;
            const double right = x0 + (x1 - x0) * double(i + 1) / slices;
            const USDVolumeMaterial::RampColor leftColor = rampColorAt(knob, left);
            const USDVolumeMaterial::RampColor rightColor = rampColorAt(knob, right);
            ParametricBackgroundQuad& quad = background.quads[i];
            quad.v[0] = ParametricBackgroundVertex(left, context.yMin, leftColor[0], leftColor[1], leftColor[2]);
            quad.v[1] = ParametricBackgroundVertex(right, context.yMin, rightColor[0], rightColor[1], rightColor[2]);
            quad.v[2] = ParametricBackgroundVertex(right, context.yMax, rightColor[0], rightColor[1], rightColor[2]);
            quad.v[3] = ParametricBackgroundVertex(left, context.yMax, leftColor[0], leftColor[1], leftColor[2]);
        }

        return background;
    });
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

USDVolumeMaterial::RampColor
USDVolumeMaterial::getFireRampColor(double position)
{
    if (position <= kFireRamp[0].position) {
        return { kFireRamp[0].rgb[0], kFireRamp[0].rgb[1], kFireRamp[0].rgb[2] };
    }
    for (int i = 1; i < kFireRampStops; ++i) {
        const FireRampStop& below = kFireRamp[i - 1];
        const FireRampStop& above = kFireRamp[i];
        if (position <= above.position) {
            const float t = (float)((position - below.position) / (above.position - below.position));
            RampColor color;
            for (int c = 0; c < 3; ++c) {
                color[c] = below.rgb[c] + t * (above.rgb[c] - below.rgb[c]);
            }

            return color;
        }
    }
    const FireRampStop& last = kFireRamp[kFireRampStops - 1];

    return { last.rgb[0], last.rgb[1], last.rgb[2] };
}

std::vector<USDVolumeMaterial::RampColor>
USDVolumeMaterial::sampleRamp(const std::function<RampColor(double)>& colorAt,
                              int count)
{
    std::vector<RampColor> stops;
    stops.reserve((std::size_t)(std::max)(count, 0));
    for (int i = 0; i < count; ++i) {
        stops.push_back(colorAt((count > 1) ? double(i) / (count - 1) : 0.));
    }

    return stops;
}

std::string
USDVolumeMaterial::getStormRampStopName(int index)
{
    return "emissionRamp" + std::to_string(index);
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
    _emissionStrength = makeDoubleKnob(this, page, tr("Emission Strength"), kUSDVolumeMaterialParamEmissionStrength,
                                       tr("How much light the volume gives off, scaling the emission grid's values, or "
                                          "with Use Emission Ramp on the ramp's colour. 0, the default, gives off none. "
                                          "Cycles: emission_strength, multiplied by the emission grid where the ramp is "
                                          "off. MoonRay: emission_intensity. Storm: scales its emission."),
                                       0., 0., DBL_MAX, 10.);
    _emissionColor = makeColorKnob(this, page, tr("Emission Color"), kUSDVolumeMaterialParamEmissionColor,
                                   tr("The colour of the light the volume gives off, in the project working space, "
                                      "where Use Emission Ramp is off; MoonRay always uses it. Cycles and MoonRay: "
                                      "emission_color."),
                                   1.);
    {
        KnobBoolPtr useRamp = AppManager::createKnob<KnobBool>(this, tr("Use Emission Ramp"));
        useRamp->setName(kUSDVolumeMaterialParamUseEmissionRamp);
        useRamp->setHintToolTip(tr("Colour the emission by the emission grid's value through Emission Color Ramp "
                                   "instead of the flat Emission Color, so that, for example, the hottest parts of a "
                                   "fire glow yellow-white and the coolest dark red. The ramp's colour carries the "
                                   "brightness too, so its black start gives off nothing, and Emission Strength scales "
                                   "the colour rather than the grid. Cycles: the grid's attribute through a map_range "
                                   "and an rgb_ramp into emission_color, with emission_strength Emission Strength. Storm: the ramp sampled at %1 evenly spaced stops. MoonRay cannot "
                                   "drive a colour by a volume's own grid and keeps Emission Color.")
                                    .arg(kStormRampStops));
        useRamp->setDefaultValue(false);
        page->addKnob(useRamp);
        _useEmissionRamp = useRamp;
    }
    {
        KnobParametricPtr ramp = AppManager::createKnob<KnobParametric>(this, tr("Emission Color Ramp"), 3);
        ramp->setName(kUSDVolumeMaterialParamEmissionColorRamp);
        ramp->setHintToolTip(tr("The emission colour, in the project working space, for each emission grid value "
                                "Emission Range maps onto 0 to 1, one curve per channel; values past the range take "
                                "the colour at its nearer end. The default runs from black through red and orange to "
                                "a yellowish white. Applies only with Use Emission Ramp on; Cycles and Storm only."));
        ramp->setDimensionName(0, "red");
        ramp->setDimensionName(1, "green");
        ramp->setDimensionName(2, "blue");
        ramp->setCurveColor(0, 0.711519527404004, 0.164533420851110, 0.164533420851110);
        ramp->setCurveColor(1, 0., 0.546986106552894, 0.);
        ramp->setCurveColor(2, 0.288480472595996, 0.288480472595996, 0.835466579148890);
        ramp->setParametricRange(0., 1.);
        ramp->setDisplayMinimumsAndMaximums(std::vector<double>(3, 0.), std::vector<double>(3, 1.));
        for (int c = 0; c < 3; ++c) {
            for (const FireRampStop& stop : kFireRamp) {
                const StatusEnum added = ramp->addControlPoint(eValueChangedReasonPluginEdited, c, stop.position, stop.rgb[c], eKeyframeTypeLinear);
                Q_UNUSED(added);
            }
        }
        ramp->setDefaultCurvesFromCurves();
        page->addKnob(ramp);
        installRampPainter(ramp);
        _emissionColorRamp = ramp;
    }
    {
        KnobDoublePtr range = AppManager::createKnob<KnobDouble>(this, tr("Emission Range"), 2);
        range->setName(kUSDVolumeMaterialParamEmissionRange);
        range->setHintToolTip(tr("The emission grid values at the start and the end of Emission Color Ramp: the "
                                 "first is coloured as the ramp's left end, the second as its right end. Cycles: "
                                 "map_range's from_min and from_max."));
        range->setDimensionName(0, "min");
        range->setDimensionName(1, "max");
        range->setDefaultValue(0., 0);
        range->setDefaultValue(1., 1);
        range->setDisplayMinimum(0., 0);
        range->setDisplayMinimum(0., 1);
        range->setDisplayMaximum(1., 0);
        range->setDisplayMaximum(1., 1);
        page->addKnob(range);
        _emissionRange = range;
    }
    _densityGrid = makeGridKnob(this, page, tr("Density Grid"), kUSDVolumeMaterialParamDensityGrid,
                                tr("The field the density is read from: the name the volume binds it under (its field:<name> "
                                   "relationship), as USDVolume's Field Name. Cycles: density_attribute. Storm: the field "
                                   "it reads. MoonRay reads the field bound as field:density whatever this says, or, in a "
                                   "volume with no float one, its first float field by name."),
                                "density");
    _emissionGrid = makeGridKnob(this, page, tr("Emission Grid"), kUSDVolumeMaterialParamEmissionGrid,
                                 tr("The field the emission is read from, by the name the volume binds it under. Empty, the "
                                    "default, uses the density grid, so the volume glows where it is dense. Cycles and Storm "
                                    "read the field named. MoonRay reads only the field bound as field:emission, and only when "
                                    "its grid is an RGB (vec3) one: it renders the volume without a float emission field, and "
                                    "a volume without an emission field does not glow in MoonRay."),
                                 std::string());
    _emissionColorField = makeGridKnob(this, page, tr("Emission Color Field"), kUSDVolumeMaterialParamEmissionColorField,
                                       tr("An RGB (vec3) field holding the emission's colour and brightness, by the name the "
                                          "volume binds it under, such as the emission grid a pyro bake writes. Named, it "
                                          "replaces Emission Grid, Emission Color and the emission ramp: the volume gives off "
                                          "the field's colour times Emission Strength, so set Emission Strength above 0. Empty, "
                                          "the default, keeps the emission those controls give. Cycles: the field's attribute "
                                          "colour into emission_color, with emission_strength Emission Strength. Storm: the "
                                          "field read as a colour. MoonRay reads the field bound as field:emission whatever "
                                          "this says, times Emission Color and Emission Strength."),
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
    KnobStringPtr emissionColorFieldKnob = _emissionColorField.lock();
    KnobBoolPtr useEmissionRamp = _useEmissionRamp.lock();
    KnobParametricPtr emissionColorRamp = _emissionColorRamp.lock();
    KnobDoublePtr emissionRange = _emissionRange.lock();
    if (!density || !color || !absorption || !anisotropy || !emissionStrength || !emissionColor || !densityGridKnob || !emissionGridKnob || !emissionColorFieldKnob || !useEmissionRamp || !emissionColorRamp || !emissionRange) {
        *errorMessage = tr("The node is being destroyed").toStdString();

        return false;
    }
    const std::string densityGrid = densityGridKnob->getValue();
    std::string emissionGrid = emissionGridKnob->getValue();
    if (emissionGrid.empty()) {
        emissionGrid = densityGrid;
    }
    const std::string emissionColorField = emissionColorFieldKnob->getValue();
    const bool useColorField = !emissionColorField.empty();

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
    const bool useRamp = useEmissionRamp->getValue();
    const std::function<RampColor(double)> rampAt = [&emissionColorRamp](double position) { return rampColorAt(emissionColorRamp, position); };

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
    const auto setRangeBound = [&edit, &emissionRange](PXR_NS::UsdShadeShader shader,
                                                       const char* name,
                                                       int dimension) {
        const PXR_NS::UsdShadeInput input = shader.CreateInput(PXR_NS::TfToken(name), PXR_NS::SdfValueTypeNames->Float);

        return input && authorValue(input.GetAttr(), edit, isAnimated(emissionRange), [&emissionRange, dimension](double frame) { return (float)emissionRange->getValueAtTime(frame, dimension); });
    };
    const auto connectVolume = [&material](const char* context,
                                           PXR_NS::UsdShadeShader shader,
                                           const char* outputName) {
        const PXR_NS::UsdShadeOutput output = shader.CreateOutput(PXR_NS::TfToken(outputName), PXR_NS::SdfValueTypeNames->Token);

        return output && material.CreateVolumeOutput(PXR_NS::TfToken(context)).ConnectToSource(output);
    };

    // Cycles. Its own emission is uniform wherever the volume is, so the emission grid, read as an
    // attribute, has to drive it to follow the grid as in the other renderers: with the ramp off it
    // scales Emission Strength, with it on it picks the ramp's colour, black at the ramp's start. A
    // colour field already carries its brightness, so it is the emission colour as it is.
    // hdCycles finds the volume terminal by the shader output named Volume.
    {
        PXR_NS::UsdShadeShader volume = defineShader(kUSDVolumeMaterialCyclesShader, "cycles_principled_volume", std::string());
        PXR_NS::UsdShadeShader grid = useColorField ? PXR_NS::UsdShadeShader() : defineShader(kUSDVolumeMaterialCyclesEmissionGrid, "cycles_attribute", std::string());
        const auto colorFieldOk = [&]() {
            PXR_NS::UsdShadeShader field = defineShader(kUSDVolumeMaterialCyclesEmissionColorField, "cycles_attribute", std::string());

            return field
                && setString(field, "attribute", emissionColorField)
                && connect(volume, "emission_color", PXR_NS::SdfValueTypeNames->Color3f, field.CreateOutput(PXR_NS::TfToken("Color"), PXR_NS::SdfValueTypeNames->Color3f))
                && setFloat(volume, "emission_strength", emissionStrength);
        };
        const auto emissionOk = [&]() {
            if (!useRamp) {
                PXR_NS::UsdShadeShader emission = defineShader(kUSDVolumeMaterialCyclesEmission, "cycles_math", std::string());

                return emission
                    && setToken(emission, "math_type", "multiply")
                    && connect(emission, "value1", PXR_NS::SdfValueTypeNames->Float, grid.CreateOutput(PXR_NS::TfToken("Fac"), PXR_NS::SdfValueTypeNames->Float))
                    && setFloat(emission, "value2", emissionStrength)
                    && connect(volume, "emission_strength", PXR_NS::SdfValueTypeNames->Float, emission.CreateOutput(PXR_NS::TfToken("Value"), PXR_NS::SdfValueTypeNames->Float))
                    && setColor(volume, "emission_color", isAnimated(emissionColor), colorAt(emissionColor));
            }
            PXR_NS::UsdShadeShader range = defineShader(kUSDVolumeMaterialCyclesEmissionRange, "cycles_map_range", std::string());
            PXR_NS::UsdShadeShader ramp = defineShader(kUSDVolumeMaterialCyclesEmissionRamp, "cycles_rgb_ramp", std::string());
            if (!range || !ramp) {
                return false;
            }
            // rgb_ramp is a table of evenly spaced colours, and takes an alpha per colour.
            const std::vector<RampColor> stops = sampleRamp(rampAt, kCyclesRampStops);
            PXR_NS::VtVec3fArray colors(stops.size());
            for (std::size_t i = 0; i < stops.size(); ++i) {
                colors[i] = PXR_NS::GfVec3f(stops[i][0], stops[i][1], stops[i][2]);
            }
            const PXR_NS::UsdShadeInput rampColors = ramp.CreateInput(PXR_NS::TfToken("ramp"), PXR_NS::SdfValueTypeNames->Color3fArray);
            const PXR_NS::UsdShadeInput rampAlphas = ramp.CreateInput(PXR_NS::TfToken("ramp_alpha"), PXR_NS::SdfValueTypeNames->FloatArray);

            return connect(range, "value", PXR_NS::SdfValueTypeNames->Float, grid.CreateOutput(PXR_NS::TfToken("Fac"), PXR_NS::SdfValueTypeNames->Float))
                && setRangeBound(range, "from_min", 0)
                && setRangeBound(range, "from_max", 1)
                && connect(ramp, "fac", PXR_NS::SdfValueTypeNames->Float, range.CreateOutput(PXR_NS::TfToken("Result"), PXR_NS::SdfValueTypeNames->Float))
                && rampColors && rampColors.Set(colors)
                && rampAlphas && rampAlphas.Set(PXR_NS::VtFloatArray(stops.size(), 1.f))
                && connect(volume, "emission_color", PXR_NS::SdfValueTypeNames->Color3f, ramp.CreateOutput(PXR_NS::TfToken("Color"), PXR_NS::SdfValueTypeNames->Color3f))
                && setFloat(volume, "emission_strength", emissionStrength);
        };
        const bool ok = volume
            && (useColorField || (grid && setString(grid, "attribute", emissionGrid)))
            && setFloat(volume, "density", density)
            && setColor(volume, "color", isAnimated(color), colorAt(color))
            && setColor(volume, "absorption_color", isAnimated(absorption), colorAt(absorption))
            && setFloat(volume, "anisotropy", anisotropy)
            && (useColorField ? colorFieldOk() : emissionOk())
            && setString(volume, "density_attribute", densityGrid)
            && connectVolume("cycles", volume, "Volume");
        if (!ok) {
            *errorMessage = tr("USD could not author the Cycles volume shader of the material at %1.").arg(pathString).toStdString();

            return false;
        }
    }

    // MoonRay reads its volume's density and emission fields by their fixed names, so neither grid
    // name reaches it. Nor does the emission ramp: its maps cannot read a volume's own grids, only
    // a .vdb file by its path.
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
                                                            const std::string& fieldName,
                                                            const char* id = "HwFieldReader_float",
                                                            const PXR_NS::SdfValueTypeName& type = PXR_NS::SdfValueTypeNames->Float) {
            PXR_NS::UsdShadeShader reader = defineShader(name, id, std::string());
            const bool ok = reader && setToken(reader, "fieldname", fieldName);

            return ok ? reader.CreateOutput(PXR_NS::TfToken("result"), type) : PXR_NS::UsdShadeOutput();
        };
        // Storm types a field input's accessor by the reader connected to it, and an unconnected
        // input has no accessor taking a position, so the colour field takes over emissionField
        // instead of a glslfx input of its own that would go unconnected by default.
        const auto emissionFieldOk = [&]() {
            if (!useColorField) {
                return connect(volume, "emissionField", PXR_NS::SdfValueTypeNames->Float, fieldReader(kUSDVolumeMaterialStormEmissionField, emissionGrid));
            }
            const PXR_NS::UsdShadeInput on = volume.CreateInput(PXR_NS::TfToken(kUSDVolumeMaterialStormUseEmissionColorField), PXR_NS::SdfValueTypeNames->Float);

            return on && on.Set(1.f)
                && connect(volume, "emissionField", PXR_NS::SdfValueTypeNames->Float3, fieldReader(kUSDVolumeMaterialStormEmissionColorField, emissionColorField, "HwFieldReader_float3", PXR_NS::SdfValueTypeNames->Float3));
        };
        const auto rampOk = [&]() {
            if (!useRamp || useColorField) {
                return true;
            }
            const PXR_NS::UsdShadeInput on = volume.CreateInput(PXR_NS::TfToken(kUSDVolumeMaterialParamUseEmissionRamp), PXR_NS::SdfValueTypeNames->Float);
            if (!on || !on.Set(1.f) || !setRangeBound(volume, kUSDVolumeMaterialStormEmissionRangeMin, 0) || !setRangeBound(volume, kUSDVolumeMaterialStormEmissionRangeMax, 1)) {
                return false;
            }
            const std::vector<RampColor> stops = sampleRamp(rampAt, kStormRampStops);
            for (int i = 0; i < kStormRampStops; ++i) {
                const PXR_NS::UsdShadeInput stop = volume.CreateInput(PXR_NS::TfToken(getStormRampStopName(i)), PXR_NS::SdfValueTypeNames->Color3f);
                if (!stop || !stop.Set(PXR_NS::GfVec3f(stops[i][0], stops[i][1], stops[i][2]))) {
                    return false;
                }
            }

            return true;
        };
        const bool ok = volume
            && connect(volume, "densityField", PXR_NS::SdfValueTypeNames->Float, fieldReader(kUSDVolumeMaterialStormDensityField, densityGrid))
            && emissionFieldOk()
            && setFloat(volume, "density", density)
            && setColor(volume, "color", isAnimated(color), colorAt(color))
            && setColor(volume, "absorptionColor", isAnimated(absorption), colorAt(absorption))
            && setFloat(volume, "anisotropy", anisotropy)
            && setFloat(volume, "emissionStrength", emissionStrength)
            && setColor(volume, "emissionColor", isAnimated(emissionColor), colorAt(emissionColor))
            && rampOk()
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
