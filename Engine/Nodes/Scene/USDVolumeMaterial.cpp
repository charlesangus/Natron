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
#include <utility>

#include "Engine/AppInstance.h"
#include "Engine/AppManager.h"
#include "Engine/ContentHasher.h"
#include "Engine/KnobTypes.h"
#include "Engine/Nodes/Scene/SceneCaches.h"
#include "Engine/Nodes/Scene/SceneNodeAuthoring.h"
#include "Engine/Nodes/Scene/SceneNodeKnobs.h"
#include "Engine/Nodes/Scene/SceneOps.h"
#include "Engine/Nodes/Scene/UsdIncludes.h"
#include "Engine/Project.h"
#include "Engine/ProjectColorManagement.h"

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

KnobParametricPtr
makeRampKnob(USDVolumeMaterial* holder,
             const KnobPagePtr& page,
             const QString& label,
             const char* name,
             const QString& toolTip)
{
    KnobParametricPtr ramp = AppManager::createKnob<KnobParametric>(holder, label, 3);

    ramp->setName(name);
    ramp->setHintToolTip(toolTip);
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

    return ramp;
}

KnobDoublePtr
makeRangeKnob(USDVolumeMaterial* holder,
              const KnobPagePtr& page,
              const QString& label,
              const char* name,
              const QString& toolTip)
{
    KnobDoublePtr range = AppManager::createKnob<KnobDouble>(holder, label, 2);

    range->setName(name);
    range->setHintToolTip(toolTip);
    range->setDimensionName(0, "min");
    range->setDimensionName(1, "max");
    range->setDefaultValue(0., 0);
    range->setDefaultValue(1., 1);
    range->setDisplayMinimum(0., 0);
    range->setDisplayMinimum(0., 1);
    range->setDisplayMaximum(1., 0);
    range->setDisplayMaximum(1., 1);
    page->addKnob(range);

    return range;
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

std::string
USDVolumeMaterial::getStormSecondRampStopName(int index)
{
    return "secondEmissionRamp" + std::to_string(index);
}

namespace {
// The second radiation constant in micrometre kelvins.
constexpr double kPlanckC2 = 14387.769;

double
blackbodyWavelengthMicrons(int index)
{
    return (USDVolumeMaterial::kBlackbodyFirstNm + USDVolumeMaterial::kBlackbodyStepNm * index) * 1e-3;
}

// A multi-lobe Gaussian fit of the CIE 1931 2-degree colour matching functions, accurate to a
// few percent, far below what a volume's glow can show.
double
cmfLobe(double nm,
        double mean,
        double sigmaLow,
        double sigmaHigh)
{
    const double t = (nm - mean) / ((nm < mean) ? sigmaLow : sigmaHigh);

    return std::exp(-0.5 * t * t);
}

std::array<double, 3>
colorMatching(double nm)
{
    return { 1.056 * cmfLobe(nm, 599.8, 37.9, 31.0) + 0.362 * cmfLobe(nm, 442.0, 16.0, 26.7) - 0.065 * cmfLobe(nm, 501.1, 20.4, 26.2),
             0.821 * cmfLobe(nm, 568.8, 46.9, 40.5) + 0.286 * cmfLobe(nm, 530.9, 16.3, 31.1),
             1.217 * cmfLobe(nm, 437.0, 11.8, 36.0) + 0.681 * cmfLobe(nm, 459.0, 26.0, 13.8) };
}

// The Planck term with the wavelength's fifth power left to the weights; written with exp(-x) so
// that it falls to 0 instead of overflowing at low temperatures.
double
planckTerm(int index,
           double kelvin)
{
    const double e = std::exp(-kPlanckC2 / (blackbodyWavelengthMicrons(index) * kelvin));

    return e / (1. - e);
}

typedef std::array<std::array<double, 3>, USDVolumeMaterial::kBlackbodyWavelengths> BlackbodyWeights;

const BlackbodyWeights&
blackbodyWeights()
{
    static const BlackbodyWeights weights = [] {
        BlackbodyWeights out;
        double referenceY = 0.;
        for (int i = 0; i < USDVolumeMaterial::kBlackbodyWavelengths; ++i) {
            const double nm = USDVolumeMaterial::kBlackbodyFirstNm + USDVolumeMaterial::kBlackbodyStepNm * i;
            const double fifth = std::pow(blackbodyWavelengthMicrons(i), 5.);
            const std::array<double, 3> cmf = colorMatching(nm);
            for (int c = 0; c < 3; ++c) {
                out[i][c] = cmf[c] / fifth;
            }
            referenceY += out[i][1] * planckTerm(i, USDVolumeMaterial::kBlackbodyReferenceKelvin);
        }
        for (std::array<double, 3>& weight : out) {
            for (double& w : weight) {
                w /= referenceY;
            }
        }

        return out;
    }();

    return weights;
}

// CIE XYZ D65 to linear Rec.709, row-major: the colour of a working space with no matrix.
const double kXyzToRec709[9] = { 3.2404542, -1.5371385, -0.4985314,
                                 -0.9692660, 1.8760108, 0.0415560,
                                 0.0556434, -0.2040259, 1.0572252 };

// A project with a config and a working space that authoring cannot convert into, so falls back
// to Rec.709: no project or config is the long-standing Rec.709 case, which goes unreported.
bool
workingSpaceFallsBackToRec709(const KnobHolder* holder)
{
    const AppInstancePtr app = holder ? holder->getApp() : AppInstancePtr();
    const ProjectPtr project = app ? app->getProject() : ProjectPtr();
    const ProjectColorManagementPtr cm = project ? project->getColorManagement() : ProjectColorManagementPtr();
    if (!cm || !cm->getConfig() || project->getWorkingColorSpace().empty()) {
        return false;
    }
    double xyzToWorking[9];

    return !USDVolumeMaterial::getXyzToWorking(holder, xyzToWorking);
}

std::array<double, 3>
blackbodyXYZ(double kelvin)
{
    std::array<double, 3> xyz { 0., 0., 0. };
    if (!(kelvin > 0.)) {
        return xyz;
    }
    const BlackbodyWeights& weights = blackbodyWeights();
    for (int i = 0; i < USDVolumeMaterial::kBlackbodyWavelengths; ++i) {
        const double planck = planckTerm(i, kelvin);
        for (int c = 0; c < 3; ++c) {
            xyz[c] += weights[i][c] * planck;
        }
    }

    return xyz;
}
} // anonymous namespace

std::array<double, 3>
USDVolumeMaterial::getBlackbodyWeights(int index)
{
    if ((index < 0) || (index >= kBlackbodyWavelengths)) {
        return { 0., 0., 0. };
    }

    return blackbodyWeights()[index];
}

USDVolumeMaterial::RampColor
USDVolumeMaterial::getBlackbodyEmissionRec709(double kelvin)
{
    return getBlackbodyEmission(kelvin, kXyzToRec709);
}

USDVolumeMaterial::RampColor
USDVolumeMaterial::getBlackbodyEmission(double kelvin,
                                        const double xyzToWorking[9])
{
    const std::array<double, 3> xyz = blackbodyXYZ(kelvin);
    RampColor rgb;
    for (int r = 0; r < 3; ++r) {
        const double value = xyzToWorking[3 * r] * xyz[0] + xyzToWorking[3 * r + 1] * xyz[1] + xyzToWorking[3 * r + 2] * xyz[2];
        rgb[r] = (float)(std::max)(value, 0.);
    }

    return rgb;
}

bool
USDVolumeMaterial::getXyzToWorking(const KnobHolder* holder,
                                   double xyzToWorking[9])
{
    const AppInstancePtr app = holder ? holder->getApp() : AppInstancePtr();
    const ProjectPtr project = app ? app->getProject() : ProjectPtr();
    const ProjectColorManagementPtr cm = project ? project->getColorManagement() : ProjectColorManagementPtr();
    double m[9];
    if (!cm || !cm->getWorkingToXYZ(m)) {
        return false;
    }
    const double c0 = m[4] * m[8] - m[5] * m[7];
    const double c1 = m[5] * m[6] - m[3] * m[8];
    const double c2 = m[3] * m[7] - m[4] * m[6];
    const double det = m[0] * c0 + m[1] * c1 + m[2] * c2;
    if (!(std::fabs(det) > 0.) || !std::isfinite(det)) {
        return false;
    }
    const double inverse[9] = { c0, m[2] * m[7] - m[1] * m[8], m[1] * m[5] - m[2] * m[4],
                                c1, m[0] * m[8] - m[2] * m[6], m[2] * m[3] - m[0] * m[5],
                                c2, m[1] * m[6] - m[0] * m[7], m[0] * m[4] - m[1] * m[3] };
    for (int i = 0; i < 9; ++i) {
        xyzToWorking[i] = inverse[i] / det;
    }

    return true;
}

double
USDVolumeMaterial::getBlackbodyLuminance(double kelvin)
{
    return blackbodyXYZ(kelvin)[1];
}

double
USDVolumeMaterial::getBlackbodyFitOffset()
{
    const double tr = kBlackbodyReferenceKelvin;

    return -(kBlackbodyFitInverse / tr + kBlackbodyFitInverseSquare / (tr * tr) + kBlackbodyFitLog * std::log(tr));
}

double
USDVolumeMaterial::getBlackbodyLuminanceFit(double kelvin)
{
    const double t = (std::max)(kelvin, kBlackbodyKelvinFloor);
    const double u = 1. / t;

    return std::exp(u * (kBlackbodyFitInverse + kBlackbodyFitInverseSquare * u) + getBlackbodyFitOffset() + kBlackbodyFitLog * std::log(t));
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
                                          "in the Ramp emission mode the ramp's colour; the Blackbody mode uses Intensity instead. 0, the default, gives off none. "
                                          "Cycles: emission_strength, multiplied by the emission grid in the Grid "
                                          "mode. MoonRay: emission_intensity. Storm: scales its emission."),
                                       0., 0., DBL_MAX, 10.);
    _emissionColor = makeColorKnob(this, page, tr("Emission Color"), kUSDVolumeMaterialParamEmissionColor,
                                   tr("The colour of the light the volume gives off, in the project working space, "
                                      "in the Grid emission mode; MoonRay also uses it with Emission Color Field named and no second or scatter emission. Cycles and MoonRay: "
                                      "emission_color."),
                                   1.);
    {
        KnobChoicePtr mode = AppManager::createKnob<KnobChoice>(this, tr("Emission Mode"));
        mode->setName(kUSDVolumeMaterialParamEmissionMode);
        mode->setHintToolTip(tr("How the volume's emission is coloured.\n"
                                "Grid: Emission Strength x the emission grid x the flat Emission Color. Cycles: "
                                "emission_strength the grid's attribute times Emission Strength through a math node.\n"
                                "Ramp: Emission Strength x Emission Color Ramp's colour at the emission grid's value, so "
                                "that, for example, the hottest parts of a fire glow yellow-white and the coolest dark red. "
                                "The ramp's colour carries the brightness too, so its black start gives off nothing. "
                                "Cycles: the grid's attribute through a map_range and an rgb_ramp into emission_color. "
                                "Storm: the ramp sampled at %1 evenly spaced stops. MoonRay: an OpenVdbMap of the emission "
                                "grid through a RampMap into emission_color, over a field of ones bound as emission.\n"
                                "Blackbody: the light a blackbody gives off at the temperature Temperature Field holds, "
                                "times Intensity, its colour and brightness both following the temperature (see Kelvin "
                                "Min and Normalize). Cycles: a blackbody node into emission_color and math nodes for the "
                                "brightness. Storm: the Planck spectrum summed in the shader. MoonRay: an OpenVdbMap of the "
                                "bound volume's temperature grid through a RampMap tabulating the Planck colour into "
                                "emission_color, which MoonRay multiplies by the field bound as emission. Emission Grid, "
                                "Emission Color Field, Emission Strength and Emission Color do not apply. Like the "
                                "other colours of this node, the Planck colour is in the project working space; a "
                                "working space with no linear matrix to CIE XYZ, such as a log one, gives linear "
                                "Rec.709 and a warning. Cycles converts it into the scene_linear space of the "
                                "preferences' colour configuration, not the project's, so it matches the other "
                                "renderers only while the two are the same space.")
                                 .arg(kStormRampStops));
        std::vector<ChoiceOption> options;
        options.push_back(ChoiceOption("grid", tr("Grid").toStdString(), ""));
        options.push_back(ChoiceOption("ramp", tr("Ramp").toStdString(), ""));
        options.push_back(ChoiceOption("blackbody", tr("Blackbody").toStdString(), ""));
        mode->populateChoices(options);
        mode->setDefaultValue((int)eUSDVolumeMaterialEmissionModeGrid);
        mode->setAnimationEnabled(false);
        page->addKnob(mode);
        _emissionMode = mode;
    }
    _emissionColorRamp = makeRampKnob(this, page, tr("Emission Color Ramp"), kUSDVolumeMaterialParamEmissionColorRamp,
                                      tr("The emission colour, in the project working space, for each emission grid value "
                                         "Emission Range maps onto 0 to 1, one curve per channel; values past the range take "
                                         "the colour at its nearer end. The default runs from black through red and orange to "
                                         "a yellowish white. Applies only in the Ramp emission mode; MoonRay samples it as a RampMap of %1 stops.")
                                          .arg(kMoonRayRampStops));
    _emissionRange = makeRangeKnob(this, page, tr("Emission Range"), kUSDVolumeMaterialParamEmissionRange,
                                   tr("The emission grid values at the start and the end of Emission Color Ramp: the "
                                      "first is coloured as the ramp's left end, the second as its right end. Cycles: "
                                      "map_range's from_min and from_max."));
    _temperatureField = makeGridKnob(this, page, tr("Temperature Field"), kUSDVolumeMaterialParamTemperatureField,
                                     tr("The field the Blackbody emission mode reads the temperature from, by the name the "
                                        "volume binds it under. Empty, the volume gives off no light and the node warns. "
                                        "Cycles: the attribute read. Storm: the field read. MoonRay: OpenVdbMap's grid_name, "
                                        "the grid of that name in the bound volume's file."),
                                     "temperature");
    _kelvinMin = makeDoubleKnob(this, page, tr("Kelvin Min"), kUSDVolumeMaterialParamKelvinMin,
                                tr("With Normalize on, the temperature in kelvin a Temperature Field value of 0 stands "
                                   "for; values between 0 and 1 run linearly to Kelvin Max. Whether Normalize is on or "
                                   "not, temperatures outside Kelvin Min to Kelvin Max clamp to the nearer end, in every "
                                   "renderer. Cycles: map_range's to_min and the clamp node's min. Storm: kelvinMin. "
                                   "MoonRay: the cool end of its Planck table."),
                                0., 0., DBL_MAX, 10000.);
    _kelvinMax = makeDoubleKnob(this, page, tr("Kelvin Max"), kUSDVolumeMaterialParamKelvinMax,
                                tr("With Normalize on, the temperature in kelvin a Temperature Field value of 1 stands "
                                   "for. Hotter temperatures clamp to it, whether Normalize is on or not, so raise it "
                                   "for a field in kelvin that runs hotter. Cycles: map_range's to_max and the clamp "
                                   "node's max. Storm: kelvinMax. MoonRay: the hot end of its Planck table."),
                                3000., 0., DBL_MAX, 10000.);
    _intensity = makeDoubleKnob(this, page, tr("Intensity"), kUSDVolumeMaterialParamIntensity,
                                tr("Scales the Blackbody emission. At 1 a point at %1 K gives off light of luminance 1 "
                                   "per unit of length; a hotter one is much brighter, as a blackbody is, and a colder "
                                   "one dimmer, down to nothing well below 1000 K. Cycles: the emission_strength the "
                                   "brightness nodes give, times Intensity. Storm: emissionStrength. MoonRay: emission_intensity.")
                                    .arg(kBlackbodyReferenceKelvin),
                                1., 0., DBL_MAX, 10.);
    {
        KnobBoolPtr normalize = AppManager::createKnob<KnobBool>(this, tr("Normalize"));
        normalize->setName(kUSDVolumeMaterialParamNormalize);
        normalize->setHintToolTip(tr("On, the default, Temperature Field holds values from 0 to 1, as the pyro solver "
                                     "writes them, mapped onto Kelvin Min to Kelvin Max, values below 0 or above 1 "
                                     "clamping to those ends. Off, it holds kelvin, read as they are, but clamped to "
                                     "Kelvin Min to Kelvin Max."));
        normalize->setDefaultValue(true);
        normalize->setAnimationEnabled(false);
        page->addKnob(normalize);
        _normalize = normalize;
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
                                    "read the field named. MoonRay, in the Ramp mode or with a Second or Scatter Emission, "
                                    "reads the grid of that name in the bound volume's file through OpenVdbMap, over an "
                                    "emission field of ones. In the plain Grid mode it reads only the field bound as "
                                    "field:emission whatever this says, and only when its grid is an RGB (vec3) one: it "
                                    "renders the volume without a float emission field, and a volume without an emission "
                                    "field does not glow."),
                                 std::string());
    _emissionColorField = makeGridKnob(this, page, tr("Emission Color Field"), kUSDVolumeMaterialParamEmissionColorField,
                                       tr("An RGB (vec3) field holding the emission's colour and brightness, by the name the "
                                          "volume binds it under. Named, in the Grid and Ramp emission modes it "
                                          "replaces Emission Grid, Emission Color and the emission ramp: the volume gives off "
                                          "the field's colour times Emission Strength, so set Emission Strength above 0. Empty, "
                                          "the default, keeps the emission those controls give. Cycles: the field's attribute "
                                          "colour into emission_color, with emission_strength Emission Strength. Storm: the "
                                          "field read as a colour. MoonRay reads the field bound as field:emission whatever "
                                          "this says, times Emission Color and Emission Strength."),
                                       std::string());
    _secondEmissionField = makeGridKnob(this, page, tr("Second Emission Field"), kUSDVolumeMaterialParamSecondEmissionField,
                                        tr("The field a second emission, added to the one above, is read from, by the name the "
                                           "volume binds it under: a flame grid, for example, glowing beside a smoke's "
                                           "temperature. Empty, the default, adds none. Cycles: an attribute, and the sum of the "
                                           "emissions into emission_color. Storm: the field read. MoonRay: OpenVdbMap's grid_name, "
                                           "the grid of that name in the bound volume's file, and an OpMap sum into "
                                           "emission_color over a field of ones bound as emission."),
                                        std::string());
    {
        KnobChoicePtr mode = AppManager::createKnob<KnobChoice>(this, tr("Second Emission Mode"));
        mode->setName(kUSDVolumeMaterialParamSecondEmissionMode);
        mode->setHintToolTip(tr("How the second emission is coloured.\n"
                                "Color: Second Emission Strength x the second field x the flat Second Emission Color.\n"
                                "Ramp: Second Emission Strength x Second Emission Color Ramp's colour at the second field's "
                                "value, the ramp carrying the brightness as well as the hue. Storm samples the ramp at %1 "
                                "evenly spaced stops and MoonRay at %2.")
                                 .arg(kStormRampStops)
                                 .arg(kMoonRayRampStops));
        std::vector<ChoiceOption> options;
        options.push_back(ChoiceOption("color", tr("Color").toStdString(), ""));
        options.push_back(ChoiceOption("ramp", tr("Ramp").toStdString(), ""));
        mode->populateChoices(options);
        mode->setDefaultValue((int)eUSDVolumeMaterialSecondEmissionModeColor);
        mode->setAnimationEnabled(false);
        page->addKnob(mode);
        _secondEmissionMode = mode;
    }
    _secondEmissionColor = makeColorKnob(this, page, tr("Second Emission Color"), kUSDVolumeMaterialParamSecondEmissionColor,
                                         tr("The colour of the second emission, in the project working space, in its Color "
                                            "mode."),
                                         1.);
    _secondEmissionColorRamp = makeRampKnob(this, page, tr("Second Emission Color Ramp"), kUSDVolumeMaterialParamSecondEmissionColorRamp,
                                            tr("The second emission's colour, in the project working space, for each second "
                                               "field value Second Emission Range maps onto 0 to 1, one curve per channel; values "
                                               "past the range take the colour at its nearer end. Applies only in the second "
                                               "emission's Ramp mode."));
    _secondEmissionRange = makeRangeKnob(this, page, tr("Second Emission Range"), kUSDVolumeMaterialParamSecondEmissionRange,
                                         tr("The second field values at the start and the end of Second Emission Color Ramp."));
    _secondEmissionStrength = makeDoubleKnob(this, page, tr("Second Emission Strength"), kUSDVolumeMaterialParamSecondEmissionStrength,
                                             tr("How much light the second emission gives off, scaling the second field's values "
                                                "or, in its Ramp mode, the ramp's colour."),
                                             1., 0., DBL_MAX, 10.);
    _scatterEmissionField = makeGridKnob(this, page, tr("Scatter Emission Field"), kUSDVolumeMaterialParamScatterEmissionField,
                                         tr("A field whose values scale Scatter Emission Color, added to the other emissions, by "
                                            "the name the volume binds it under: a blurred copy of a fire's flame grid, for "
                                            "example, gives the soft glow its light scattered through the smoke would. Empty, the "
                                            "default, adds none. Authored as the second emission is in each renderer."),
                                         std::string());
    {
        KnobColorPtr scatter = makeColorKnob(this, page, tr("Scatter Emission Color"), kUSDVolumeMaterialParamScatterEmissionColor,
                                             tr("The colour of the scatter emission, in the project working space."),
                                             1.);
        scatter->setDefaultValue(0.45, 1);
        scatter->setDefaultValue(0.15, 2);
        _scatterEmissionColor = scatter;
    }
    _scatterEmissionStrength = makeDoubleKnob(this, page, tr("Scatter Emission Strength"), kUSDVolumeMaterialParamScatterEmissionStrength,
                                              tr("How much light the scatter emission gives off, scaling the scatter field's values."),
                                              1., 0., DBL_MAX, 10.);

    // The Planck colour is authored in the project working space: the project pushes its config
    // and working space into these, which changes the node's hash and so re-authors the layer.
    KnobStringPtr configFile = AppManager::createKnob<KnobString>(this, tr("Ocio Config File"));
    configFile->setName("ocioConfigFile");
    configFile->setAnimationEnabled(false);
    configFile->setIsPersistent(false);
    configFile->setSecret(true);
    page->addKnob(configFile);
    KnobStringPtr workingSpace = AppManager::createKnob<KnobString>(this, tr("Ocio Working Space"));
    workingSpace->setName("ocioWorkingSpace");
    workingSpace->setAnimationEnabled(false);
    workingSpace->setIsPersistent(false);
    workingSpace->setSecret(true);
    page->addKnob(workingSpace);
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
    KnobChoicePtr emissionModeKnob = _emissionMode.lock();
    KnobParametricPtr emissionColorRamp = _emissionColorRamp.lock();
    KnobDoublePtr emissionRange = _emissionRange.lock();
    KnobStringPtr temperatureFieldKnob = _temperatureField.lock();
    KnobDoublePtr kelvinMin = _kelvinMin.lock();
    KnobDoublePtr kelvinMax = _kelvinMax.lock();
    KnobDoublePtr intensity = _intensity.lock();
    KnobBoolPtr normalizeKnob = _normalize.lock();
    KnobStringPtr secondFieldKnob = _secondEmissionField.lock();
    KnobChoicePtr secondModeKnob = _secondEmissionMode.lock();
    KnobColorPtr secondColor = _secondEmissionColor.lock();
    KnobParametricPtr secondColorRamp = _secondEmissionColorRamp.lock();
    KnobDoublePtr secondRange = _secondEmissionRange.lock();
    KnobDoublePtr secondStrength = _secondEmissionStrength.lock();
    KnobStringPtr scatterFieldKnob = _scatterEmissionField.lock();
    KnobColorPtr scatterColor = _scatterEmissionColor.lock();
    KnobDoublePtr scatterStrength = _scatterEmissionStrength.lock();
    if (!density || !color || !absorption || !anisotropy || !emissionStrength || !emissionColor || !densityGridKnob || !emissionGridKnob || !emissionColorFieldKnob || !emissionModeKnob || !emissionColorRamp || !emissionRange
        || !temperatureFieldKnob || !kelvinMin || !kelvinMax || !intensity || !normalizeKnob || !secondFieldKnob || !secondModeKnob || !secondColor || !secondColorRamp || !secondRange || !secondStrength
        || !scatterFieldKnob || !scatterColor || !scatterStrength) {
        *errorMessage = tr("The node is being destroyed").toStdString();

        return false;
    }
    const std::string densityGrid = densityGridKnob->getValue();
    std::string emissionGrid = emissionGridKnob->getValue();
    if (emissionGrid.empty()) {
        emissionGrid = densityGrid;
    }
    const std::string emissionColorField = emissionColorFieldKnob->getValue();
    const std::string temperatureField = temperatureFieldKnob->getValue();
    const bool normalize = normalizeKnob->getValue();
    double xyzToWorking[9];
    if (!getXyzToWorking(this, xyzToWorking)) {
        std::copy(kXyzToRec709, kXyzToRec709 + 9, xyzToWorking);
    }
    const std::string secondField = secondFieldKnob->getValue();
    const bool secondRamp = (secondModeKnob->getValue() == (int)eUSDVolumeMaterialSecondEmissionModeRamp);
    const std::string scatterField = scatterFieldKnob->getValue();
    const bool hasSecond = !secondField.empty();
    const bool hasScatter = !scatterField.empty();
    // A second or scatter emission makes every renderer sum colours for its emission, the primary
    // one included, instead of giving the volume a colour and a strength.
    const bool sumsEmissions = hasSecond || hasScatter;

    // What each renderer's emission is made of: the mode, with a colour field taking over the grid
    // modes, and a blackbody without its temperature field giving off nothing.
    enum EmissionKindEnum {
        eEmissionKindGrid,
        eEmissionKindRamp,
        eEmissionKindColorField,
        eEmissionKindBlackbody,
        eEmissionKindNone,
    };
    EmissionKindEnum kind = eEmissionKindGrid;
    switch ((USDVolumeMaterialEmissionModeEnum)emissionModeKnob->getValue()) {
    case eUSDVolumeMaterialEmissionModeRamp:
        kind = emissionColorField.empty() ? eEmissionKindRamp : eEmissionKindColorField;
        break;
    case eUSDVolumeMaterialEmissionModeBlackbody:
        kind = temperatureField.empty() ? eEmissionKindNone : eEmissionKindBlackbody;
        break;
    case eUSDVolumeMaterialEmissionModeGrid:
    default:
        kind = emissionColorField.empty() ? eEmissionKindGrid : eEmissionKindColorField;
        break;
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
    const std::function<RampColor(double)> rampAt = [&emissionColorRamp](double position) { return rampColorAt(emissionColorRamp, position); };
    const std::function<RampColor(double)> secondRampAt = [&secondColorRamp](double position) { return rampColorAt(secondColorRamp, position); };
    const auto scaledColorAt = [&colorAt, &floatAt](const KnobColorPtr& colorKnob,
                                                    const KnobDoublePtr& strengthKnob) {
        const std::function<PXR_NS::GfVec3f(double)> colorOf = colorAt(colorKnob);
        const std::function<float(double)> strengthOf = floatAt(strengthKnob);

        return std::function<PXR_NS::GfVec3f(double)>([colorOf, strengthOf](double frame) { return colorOf(frame) * strengthOf(frame); });
    };
    const auto greyAt = [&floatAt](const KnobDoublePtr& knob) {
        const std::function<float(double)> valueOf = floatAt(knob);

        return std::function<PXR_NS::GfVec3f(double)>([valueOf](double frame) { const float v = valueOf(frame); return PXR_NS::GfVec3f(v, v, v); });
    };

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
    const auto setConstant = [](PXR_NS::UsdShadeShader shader,
                                const char* name,
                                double value) {
        const PXR_NS::UsdShadeInput input = shader.CreateInput(PXR_NS::TfToken(name), PXR_NS::SdfValueTypeNames->Float);

        return input && input.Set((float)value);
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
    const auto setBound = [&edit](PXR_NS::UsdShadeShader shader,
                                  const char* name,
                                  const KnobDoublePtr& range,
                                  int dimension) {
        const PXR_NS::UsdShadeInput input = shader.CreateInput(PXR_NS::TfToken(name), PXR_NS::SdfValueTypeNames->Float);

        return input && authorValue(input.GetAttr(), edit, isAnimated(range), [&range, dimension](double frame) { return (float)range->getValueAtTime(frame, dimension); });
    };
    const auto setRangeBound = [&setBound, &emissionRange](PXR_NS::UsdShadeShader shader,
                                                           const char* name,
                                                           int dimension) {
        return setBound(shader, name, emissionRange, dimension);
    };
    const auto connectVolume = [&material](const char* context,
                                           PXR_NS::UsdShadeShader shader,
                                           const char* outputName) {
        const PXR_NS::UsdShadeOutput output = shader.CreateOutput(PXR_NS::TfToken(outputName), PXR_NS::SdfValueTypeNames->Token);

        return output && material.CreateVolumeOutput(PXR_NS::TfToken(context)).ConnectToSource(output);
    };
    const auto floatOutput = [](PXR_NS::UsdShadeShader shader,
                                const char* name) {
        return shader.CreateOutput(PXR_NS::TfToken(name), PXR_NS::SdfValueTypeNames->Float);
    };

    // Cycles. Its own emission is uniform wherever the volume is, so the emission grid, read as an
    // attribute, has to drive it to follow the grid as in the other renderers: in the Grid mode it
    // scales Emission Strength, in the Ramp mode it picks the ramp's colour, black at the ramp's
    // start. A colour field already carries its brightness, so it is the emission colour as it is.
    // With a second or scatter emission each emission is a colour scaled by a vector_math node
    // and their sum the emission colour, at a strength of 1. hdCycles finds the volume terminal by
    // the shader output named Volume.
    {
        PXR_NS::UsdShadeShader volume = defineShader(kUSDVolumeMaterialCyclesShader, "cycles_principled_volume", std::string());
        const bool readsGrid = (kind == eEmissionKindGrid) || (kind == eEmissionKindRamp);
        PXR_NS::UsdShadeShader grid = readsGrid ? defineShader(kUSDVolumeMaterialCyclesEmissionGrid, "cycles_attribute", std::string()) : PXR_NS::UsdShadeShader();
        const auto math = [&defineShader, &setToken](const char* name,
                                                     const char* type) {
            PXR_NS::UsdShadeShader shader = defineShader(name, "cycles_math", std::string());

            return (shader && setToken(shader, "math_type", type)) ? shader : PXR_NS::UsdShadeShader();
        };
        const auto vectorMath = [&defineShader, &setToken](const char* name,
                                                           const char* type) {
            PXR_NS::UsdShadeShader shader = defineShader(name, "cycles_vector_math", std::string());

            return (shader && setToken(shader, "math_type", type)) ? shader : PXR_NS::UsdShadeShader();
        };
        // Where the primary emission's colour and strength go: the volume's own inputs, or a
        // vector_math scale whose product joins the sum.
        const bool primaryTerm = sumsEmissions && (kind != eEmissionKindNone);
        PXR_NS::UsdShadeShader sink = primaryTerm ? vectorMath(kUSDVolumeMaterialCyclesPrimaryEmission, "scale") : volume;
        const char* sinkColor = primaryTerm ? "vector1" : "emission_color";
        const char* sinkStrength = primaryTerm ? "scale" : "emission_strength";
        // rgb_ramp is a table of evenly spaced colours, and takes an alpha per colour.
        const auto setRampTable = [](PXR_NS::UsdShadeShader ramp,
                                     const std::function<RampColor(double)>& at) {
            const std::vector<RampColor> stops = sampleRamp(at, kCyclesRampStops);
            PXR_NS::VtVec3fArray colors(stops.size());
            for (std::size_t i = 0; i < stops.size(); ++i) {
                colors[i] = PXR_NS::GfVec3f(stops[i][0], stops[i][1], stops[i][2]);
            }
            const PXR_NS::UsdShadeInput rampColors = ramp.CreateInput(PXR_NS::TfToken("ramp"), PXR_NS::SdfValueTypeNames->Color3fArray);
            const PXR_NS::UsdShadeInput rampAlphas = ramp.CreateInput(PXR_NS::TfToken("ramp_alpha"), PXR_NS::SdfValueTypeNames->FloatArray);

            return rampColors && rampColors.Set(colors) && rampAlphas && rampAlphas.Set(PXR_NS::VtFloatArray(stops.size(), 1.f));
        };
        const auto colorFieldOk = [&]() {
            PXR_NS::UsdShadeShader field = defineShader(kUSDVolumeMaterialCyclesEmissionColorField, "cycles_attribute", std::string());

            return field
                && setString(field, "attribute", emissionColorField)
                && connect(sink, sinkColor, PXR_NS::SdfValueTypeNames->Color3f, field.CreateOutput(PXR_NS::TfToken("Color"), PXR_NS::SdfValueTypeNames->Color3f))
                && setFloat(sink, sinkStrength, emissionStrength);
        };
        const auto gridOk = [&]() {
            PXR_NS::UsdShadeShader emission = math(kUSDVolumeMaterialCyclesEmission, "multiply");

            return emission
                && connect(emission, "value1", PXR_NS::SdfValueTypeNames->Float, floatOutput(grid, "Fac"))
                && setFloat(emission, "value2", emissionStrength)
                && connect(sink, sinkStrength, PXR_NS::SdfValueTypeNames->Float, floatOutput(emission, "Value"))
                && setColor(sink, sinkColor, isAnimated(emissionColor), colorAt(emissionColor));
        };
        const auto rampOk = [&]() {
            PXR_NS::UsdShadeShader range = defineShader(kUSDVolumeMaterialCyclesEmissionRange, "cycles_map_range", std::string());
            PXR_NS::UsdShadeShader ramp = defineShader(kUSDVolumeMaterialCyclesEmissionRamp, "cycles_rgb_ramp", std::string());
            if (!range || !ramp) {
                return false;
            }

            return connect(range, "value", PXR_NS::SdfValueTypeNames->Float, floatOutput(grid, "Fac"))
                && setRangeBound(range, "from_min", 0)
                && setRangeBound(range, "from_max", 1)
                && connect(ramp, "fac", PXR_NS::SdfValueTypeNames->Float, floatOutput(range, "Result"))
                && setRampTable(ramp, rampAt)
                && connect(sink, sinkColor, PXR_NS::SdfValueTypeNames->Color3f, ramp.CreateOutput(PXR_NS::TfToken("Color"), PXR_NS::SdfValueTypeNames->Color3f))
                && setFloat(sink, sinkStrength, emissionStrength);
        };
        // The blackbody node gives the colour at luminance 1, so the brightness is the luminance
        // fit getBlackbodyLuminanceFit() computes, built from math nodes, times Intensity.
        const auto blackbodyOk = [&]() {
            PXR_NS::UsdShadeShader temperature = defineShader(kUSDVolumeMaterialCyclesTemperature, "cycles_attribute", std::string());
            PXR_NS::UsdShadeShader blackbody = defineShader(kUSDVolumeMaterialCyclesBlackbody, "cycles_blackbody", std::string());
            PXR_NS::UsdShadeShader floor = math(kUSDVolumeMaterialCyclesKelvinFloor, "maximum");
            PXR_NS::UsdShadeShader inverse = math(kUSDVolumeMaterialCyclesInverseKelvin, "divide");
            PXR_NS::UsdShadeShader slope = math(kUSDVolumeMaterialCyclesLuminanceSlope, "multiply_add");
            PXR_NS::UsdShadeShader inverseTerms = math(kUSDVolumeMaterialCyclesLuminanceInverseTerms, "multiply_add");
            PXR_NS::UsdShadeShader logKelvin = math(kUSDVolumeMaterialCyclesLogKelvin, "logarithm");
            PXR_NS::UsdShadeShader exponent = math(kUSDVolumeMaterialCyclesLuminanceExponent, "multiply_add");
            PXR_NS::UsdShadeShader luminance = math(kUSDVolumeMaterialCyclesLuminance, "exponent");
            PXR_NS::UsdShadeShader emission = math(kUSDVolumeMaterialCyclesEmission, "multiply");
            if (!temperature || !blackbody || !floor || !inverse || !slope || !inverseTerms || !logKelvin || !exponent || !luminance || !emission
                || !setString(temperature, "attribute", temperatureField)) {
                return false;
            }
            PXR_NS::UsdShadeOutput kelvin = floatOutput(temperature, "Fac");
            if (normalize) {
                PXR_NS::UsdShadeShader range = defineShader(kUSDVolumeMaterialCyclesKelvin, "cycles_map_range", std::string());
                if (!range
                    || !connect(range, "value", PXR_NS::SdfValueTypeNames->Float, kelvin)
                    || !setConstant(range, "from_min", 0.)
                    || !setConstant(range, "from_max", 1.)
                    || !setFloat(range, "to_min", kelvinMin)
                    || !setFloat(range, "to_max", kelvinMax)) {
                    return false;
                }
                kelvin = floatOutput(range, "Result");
            }
            // MoonRay's Planck table spans Kelvin Min to Kelvin Max only, so hotter and colder
            // temperatures are clamped to its ends here too; range takes the bounds either way round.
            PXR_NS::UsdShadeShader bounds = defineShader(kUSDVolumeMaterialCyclesKelvinClamp, "cycles_clamp", std::string());
            if (!bounds
                || !setToken(bounds, "clamp_type", "range")
                || !connect(bounds, "value", PXR_NS::SdfValueTypeNames->Float, kelvin)
                || !setFloat(bounds, "min", kelvinMin)
                || !setFloat(bounds, "max", kelvinMax)) {
                return false;
            }
            kelvin = floatOutput(bounds, "Result");

            return connect(blackbody, "temperature", PXR_NS::SdfValueTypeNames->Float, kelvin)
                && connect(sink, sinkColor, PXR_NS::SdfValueTypeNames->Color3f, blackbody.CreateOutput(PXR_NS::TfToken("Color"), PXR_NS::SdfValueTypeNames->Color3f))
                && connect(floor, "value1", PXR_NS::SdfValueTypeNames->Float, kelvin)
                && setConstant(floor, "value2", kBlackbodyKelvinFloor)
                && setConstant(inverse, "value1", 1.)
                && connect(inverse, "value2", PXR_NS::SdfValueTypeNames->Float, floatOutput(floor, "Value"))
                && connect(slope, "value1", PXR_NS::SdfValueTypeNames->Float, floatOutput(inverse, "Value"))
                && setConstant(slope, "value2", kBlackbodyFitInverseSquare)
                && setConstant(slope, "value3", kBlackbodyFitInverse)
                && connect(inverseTerms, "value1", PXR_NS::SdfValueTypeNames->Float, floatOutput(slope, "Value"))
                && connect(inverseTerms, "value2", PXR_NS::SdfValueTypeNames->Float, floatOutput(inverse, "Value"))
                && setConstant(inverseTerms, "value3", getBlackbodyFitOffset())
                && connect(logKelvin, "value1", PXR_NS::SdfValueTypeNames->Float, floatOutput(floor, "Value"))
                && setConstant(logKelvin, "value2", std::exp(1.))
                && connect(exponent, "value1", PXR_NS::SdfValueTypeNames->Float, floatOutput(logKelvin, "Value"))
                && setConstant(exponent, "value2", kBlackbodyFitLog)
                && connect(exponent, "value3", PXR_NS::SdfValueTypeNames->Float, floatOutput(inverseTerms, "Value"))
                && connect(luminance, "value1", PXR_NS::SdfValueTypeNames->Float, floatOutput(exponent, "Value"))
                && connect(emission, "value1", PXR_NS::SdfValueTypeNames->Float, floatOutput(luminance, "Value"))
                && setFloat(emission, "value2", intensity)
                && connect(sink, sinkStrength, PXR_NS::SdfValueTypeNames->Float, floatOutput(emission, "Value"));
        };
        const auto primaryOk = [&]() {
            switch (kind) {
            case eEmissionKindGrid:
                return gridOk();
            case eEmissionKindRamp:
                return rampOk();
            case eEmissionKindColorField:
                return colorFieldOk();
            case eEmissionKindBlackbody:
                return blackbodyOk();
            case eEmissionKindNone:
                break;
            }

            return sumsEmissions || setConstant(volume, "emission_strength", 0.);
        };
        const auto attribute = [&defineShader, &setString, &floatOutput](const char* name,
                                                                         const std::string& field) {
            PXR_NS::UsdShadeShader shader = defineShader(name, "cycles_attribute", std::string());

            return (shader && setString(shader, "attribute", field)) ? floatOutput(shader, "Fac") : PXR_NS::UsdShadeOutput();
        };
        const auto vectorOutput = [](PXR_NS::UsdShadeShader shader) {
            return shader ? shader.CreateOutput(PXR_NS::TfToken("Vector"), PXR_NS::SdfValueTypeNames->Float3) : PXR_NS::UsdShadeOutput();
        };
        const auto secondTerm = [&]() {
            const PXR_NS::UsdShadeOutput field = attribute(kUSDVolumeMaterialCyclesSecondEmissionGrid, secondField);
            PXR_NS::UsdShadeShader term = vectorMath(kUSDVolumeMaterialCyclesSecondEmission, "scale");
            if (!field || !term) {
                return PXR_NS::UsdShadeOutput();
            }
            if (!secondRamp) {
                const bool ok = setColor(term, "vector1", isAnimated(secondColor) || isAnimated(secondStrength), scaledColorAt(secondColor, secondStrength))
                    && connect(term, "scale", PXR_NS::SdfValueTypeNames->Float, field);

                return ok ? vectorOutput(term) : PXR_NS::UsdShadeOutput();
            }
            PXR_NS::UsdShadeShader range = defineShader(kUSDVolumeMaterialCyclesSecondEmissionRange, "cycles_map_range", std::string());
            PXR_NS::UsdShadeShader ramp = defineShader(kUSDVolumeMaterialCyclesSecondEmissionRamp, "cycles_rgb_ramp", std::string());
            const bool ok = range && ramp
                && connect(range, "value", PXR_NS::SdfValueTypeNames->Float, field)
                && setBound(range, "from_min", secondRange, 0)
                && setBound(range, "from_max", secondRange, 1)
                && connect(ramp, "fac", PXR_NS::SdfValueTypeNames->Float, floatOutput(range, "Result"))
                && setRampTable(ramp, secondRampAt)
                && connect(term, "vector1", PXR_NS::SdfValueTypeNames->Color3f, ramp.CreateOutput(PXR_NS::TfToken("Color"), PXR_NS::SdfValueTypeNames->Color3f))
                && setFloat(term, "scale", secondStrength);

            return ok ? vectorOutput(term) : PXR_NS::UsdShadeOutput();
        };
        const auto scatterTerm = [&]() {
            const PXR_NS::UsdShadeOutput field = attribute(kUSDVolumeMaterialCyclesScatterEmissionGrid, scatterField);
            PXR_NS::UsdShadeShader term = vectorMath(kUSDVolumeMaterialCyclesScatterEmission, "scale");
            const bool ok = field && term
                && setColor(term, "vector1", isAnimated(scatterColor) || isAnimated(scatterStrength), scaledColorAt(scatterColor, scatterStrength))
                && connect(term, "scale", PXR_NS::SdfValueTypeNames->Float, field);

            return ok ? vectorOutput(term) : PXR_NS::UsdShadeOutput();
        };
        const auto emissionOk = [&]() {
            if (!sink || !primaryOk()) {
                return false;
            }
            if (!sumsEmissions) {
                return true;
            }
            std::vector<PXR_NS::UsdShadeOutput> terms;
            if (primaryTerm) {
                terms.push_back(vectorOutput(sink));
            }
            if (hasSecond) {
                terms.push_back(secondTerm());
            }
            if (hasScatter) {
                terms.push_back(scatterTerm());
            }
            const char* const sums[] = { kUSDVolumeMaterialCyclesEmissionSum, kUSDVolumeMaterialCyclesEmissionTotal };
            PXR_NS::UsdShadeOutput total = terms[0];
            for (std::size_t i = 1; i < terms.size(); ++i) {
                PXR_NS::UsdShadeShader sum = vectorMath(sums[i - 1], "add");
                if (!sum
                    || !connect(sum, "vector1", PXR_NS::SdfValueTypeNames->Float3, total)
                    || !connect(sum, "vector2", PXR_NS::SdfValueTypeNames->Float3, terms[i])) {
                    return false;
                }
                total = vectorOutput(sum);
            }

            return connect(volume, "emission_color", PXR_NS::SdfValueTypeNames->Color3f, total)
                && setConstant(volume, "emission_strength", 1.);
        };
        const bool ok = volume
            && (!readsGrid || (grid && setString(grid, "attribute", emissionGrid)))
            && setFloat(volume, "density", density)
            && setColor(volume, "color", isAnimated(color), colorAt(color))
            && setColor(volume, "absorption_color", isAnimated(absorption), colorAt(absorption))
            && setFloat(volume, "anisotropy", anisotropy)
            && emissionOk()
            && setString(volume, "density_attribute", densityGrid)
            && connectVolume("cycles", volume, "Volume");
        if (!ok) {
            *errorMessage = tr("USD could not author the Cycles volume shader of the material at %1.").arg(pathString).toStdString();

            return false;
        }
    }

    // MoonRay reads its volume's density and emission fields by their fixed names, so neither grid
    // name reaches its BaseVolume, which gives off the field bound as emission times emission_color.
    {
        PXR_NS::UsdShadeShader volume = defineShader(kUSDVolumeMaterialMoonRayShader, "BaseVolume", std::string());
        // A ramp colours by the grid's value, which only maps can read, so the Ramp mode takes the
        // map chain a second or scatter emission brings in even alone, and looks the same either way.
        const bool mapsEmission = sumsEmissions || (kind == eEmissionKindRamp);
        const auto mapOutput = [](PXR_NS::UsdShadeShader shader) { return shader.CreateOutput(PXR_NS::TfToken("out"), PXR_NS::SdfValueTypeNames->Token); };
        // An OpenVdbMap reading from OpenVdbGeometry samples the volume the material is bound to
        // (MoonRayVolumeFields.h), and RampMap holds the Planck colour, brightness included, at
        // evenly spaced temperatures. Its positions are the grid's own values: 0 to 1 normalized,
        // else kelvin, from the cooler of Kelvin Min and Kelvin Max to the hotter.
        const auto blackbodyOk = [&]() {
            PXR_NS::UsdShadeShader temperature = defineShader(kUSDVolumeMaterialMoonRayTemperature, "OpenVdbMap", std::string());
            PXR_NS::UsdShadeShader channel = defineShader(kUSDVolumeMaterialMoonRayTemperatureChannel, "RgbToFloatMap", std::string());
            PXR_NS::UsdShadeShader ramp = defineShader(kUSDVolumeMaterialMoonRayBlackbody, "RampMap", std::string());
            if (!temperature || !channel || !ramp) {
                return false;
            }
            const auto kelvinAt = [&kelvinMin, &kelvinMax, normalize](double frame,
                                                                      int i) {
                double low = kelvinMin->getValueAtTime(frame, 0);
                double high = kelvinMax->getValueAtTime(frame, 0);
                if (!normalize && (high < low)) {
                    std::swap(low, high);
                }

                return low + (high - low) * (double(i) / (kMoonRayBlackbodyStops - 1));
            };
            const auto positionsAt = [&kelvinAt, normalize](double frame) {
                PXR_NS::VtFloatArray positions(kMoonRayBlackbodyStops);
                for (int i = 0; i < kMoonRayBlackbodyStops; ++i) {
                    positions[i] = normalize ? (float)(double(i) / (kMoonRayBlackbodyStops - 1)) : (float)kelvinAt(frame, i);
                }
                // Equal kelvin bounds would give RampMap knots at one position.
                for (int i = 1; i < kMoonRayBlackbodyStops; ++i) {
                    positions[i] = (std::max)(positions[i], std::nextafter(positions[i - 1], FLT_MAX));
                }

                return positions;
            };
            const auto colorsAt = [&kelvinAt, &xyzToWorking](double frame) {
                PXR_NS::VtVec3fArray colors(kMoonRayBlackbodyStops);
                for (int i = 0; i < kMoonRayBlackbodyStops; ++i) {
                    const RampColor rgb = getBlackbodyEmission(kelvinAt(frame, i), xyzToWorking);
                    colors[i] = PXR_NS::GfVec3f(rgb[0], rgb[1], rgb[2]);
                }

                return colors;
            };
            const bool kelvinAnimated = isAnimated(kelvinMin) || isAnimated(kelvinMax);
            const PXR_NS::UsdShadeInput positions = ramp.CreateInput(PXR_NS::TfToken("positions"), PXR_NS::SdfValueTypeNames->FloatArray);
            const PXR_NS::UsdShadeInput colors = ramp.CreateInput(PXR_NS::TfToken("colors"), PXR_NS::SdfValueTypeNames->Color3fArray);
            const PXR_NS::UsdShadeInput interpolations = ramp.CreateInput(PXR_NS::TfToken("interpolations"), PXR_NS::SdfValueTypeNames->IntArray);
            const int kLinear = 1;

            return setToken(temperature, "vdb_source", "from OpenVdbGeometry")
                && setString(temperature, "grid_name", temperatureField)
                && connect(channel, "input", PXR_NS::SdfValueTypeNames->Color3f, temperature.CreateOutput(PXR_NS::TfToken("out"), PXR_NS::SdfValueTypeNames->Token))
                && setToken(channel, "mode", "r")
                && connect(ramp, "input", PXR_NS::SdfValueTypeNames->Float, channel.CreateOutput(PXR_NS::TfToken("out"), PXR_NS::SdfValueTypeNames->Token))
                && setToken(ramp, "ramp_type", "input")
                && positions && authorValue(positions.GetAttr(), edit, kelvinAnimated && !normalize, positionsAt)
                && colors && authorValue(colors.GetAttr(), edit, kelvinAnimated, colorsAt)
                && interpolations && interpolations.Set(PXR_NS::VtIntArray(kMoonRayBlackbodyStops, kLinear))
                && (mapsEmission || (connect(volume, "emission_color", PXR_NS::SdfValueTypeNames->Color3f, mapOutput(ramp)) && setFloat(volume, "emission_intensity", intensity)));
        };
        const auto emissionOk = [&]() {
            switch (kind) {
            case eEmissionKindNone:
                return setConstant(volume, "emission_intensity", 0.);
            case eEmissionKindBlackbody:
                return blackbodyOk();
            case eEmissionKindGrid:
            case eEmissionKindRamp:
            case eEmissionKindColorField:
                break;
            }

            return setFloat(volume, "emission_intensity", emissionStrength)
                && setColor(volume, "emission_color", isAnimated(emissionColor), colorAt(emissionColor));
        };
        // The emission grids, unlike the field bound as emission, are read through OpenVdbMaps,
        // their float value taken from the red channel as the temperature's is.
        const auto gridMap = [&defineShader, &setToken, &setString](const char* name,
                                                                    const std::string& grid) {
            PXR_NS::UsdShadeShader map = defineShader(name, "OpenVdbMap", std::string());

            return (map && setToken(map, "vdb_source", "from OpenVdbGeometry") && setString(map, "grid_name", grid)) ? map : PXR_NS::UsdShadeShader();
        };
        const auto gridValue = [&](const char* mapName,
                                   const char* channelName,
                                   const std::string& grid) {
            PXR_NS::UsdShadeShader map = gridMap(mapName, grid);
            PXR_NS::UsdShadeShader channel = defineShader(channelName, "RgbToFloatMap", std::string());
            const bool ok = map && channel
                && connect(channel, "input", PXR_NS::SdfValueTypeNames->Color3f, mapOutput(map))
                && setToken(channel, "mode", "r");

            return ok ? mapOutput(channel) : PXR_NS::UsdShadeOutput();
        };
        const auto opMap = [&](const char* name,
                               const char* operation,
                               const PXR_NS::UsdShadeOutput& op1) {
            PXR_NS::UsdShadeShader op = defineShader(name, "OpMap", std::string());
            const bool ok = op
                && setToken(op, "operation", operation)
                && connect(op, "op1", PXR_NS::SdfValueTypeNames->Color3f, op1);

            return ok ? op : PXR_NS::UsdShadeShader();
        };
        const auto scaled = [&](const char* name,
                                const PXR_NS::UsdShadeOutput& source,
                                bool animated,
                                const std::function<PXR_NS::GfVec3f(double)>& factorAt) {
            PXR_NS::UsdShadeShader op = opMap(name, "multiply", source);

            return (op && setColor(op, "op2", animated, factorAt)) ? mapOutput(op) : PXR_NS::UsdShadeOutput();
        };
        // A RampMap of the ramp at evenly spaced values of the input from range's first value to
        // its second, ordered as RampMap needs them, holding the colour at the nearer end past them.
        const auto rampOf = [&](const char* name,
                                const PXR_NS::UsdShadeOutput& input,
                                const std::function<RampColor(double)>& at,
                                const KnobDoublePtr& range) {
            PXR_NS::UsdShadeShader ramp = defineShader(name, "RampMap", std::string());
            if (!ramp || !input) {
                return PXR_NS::UsdShadeOutput();
            }
            const std::vector<RampColor> stops = sampleRamp(at, kMoonRayRampStops);
            const auto reversedAt = [&range](double frame) { return range->getValueAtTime(frame, 1) < range->getValueAtTime(frame, 0); };
            const auto positionsAt = [&range, &reversedAt](double frame) {
                const double low = range->getValueAtTime(frame, 0);
                const double high = range->getValueAtTime(frame, 1);
                PXR_NS::VtFloatArray positions(kMoonRayRampStops);
                for (int i = 0; i < kMoonRayRampStops; ++i) {
                    const int stop = reversedAt(frame) ? (kMoonRayRampStops - 1 - i) : i;
                    positions[i] = (float)(low + (high - low) * (double(stop) / (kMoonRayRampStops - 1)));
                }
                // Equal bounds would give RampMap knots at one position.
                for (int i = 1; i < kMoonRayRampStops; ++i) {
                    positions[i] = (std::max)(positions[i], std::nextafter(positions[i - 1], FLT_MAX));
                }

                return positions;
            };
            const auto colorsAt = [&stops, &reversedAt](double frame) {
                PXR_NS::VtVec3fArray colors(kMoonRayRampStops);
                for (int i = 0; i < kMoonRayRampStops; ++i) {
                    const RampColor& rgb = stops[reversedAt(frame) ? (kMoonRayRampStops - 1 - i) : i];
                    colors[i] = PXR_NS::GfVec3f(rgb[0], rgb[1], rgb[2]);
                }

                return colors;
            };
            const PXR_NS::UsdShadeInput positions = ramp.CreateInput(PXR_NS::TfToken("positions"), PXR_NS::SdfValueTypeNames->FloatArray);
            const PXR_NS::UsdShadeInput colors = ramp.CreateInput(PXR_NS::TfToken("colors"), PXR_NS::SdfValueTypeNames->Color3fArray);
            const PXR_NS::UsdShadeInput interpolations = ramp.CreateInput(PXR_NS::TfToken("interpolations"), PXR_NS::SdfValueTypeNames->IntArray);
            const int kLinear = 1;
            const bool ok = connect(ramp, "input", PXR_NS::SdfValueTypeNames->Float, input)
                && setToken(ramp, "ramp_type", "input")
                && positions && authorValue(positions.GetAttr(), edit, isAnimated(range), positionsAt)
                && colors && authorValue(colors.GetAttr(), edit, isAnimated(range), colorsAt)
                && interpolations && interpolations.Set(PXR_NS::VtIntArray(kMoonRayRampStops, kLinear));

            return ok ? mapOutput(ramp) : PXR_NS::UsdShadeOutput();
        };
        const auto primaryTerm = [&]() {
            switch (kind) {
            case eEmissionKindGrid:
                return scaled(kUSDVolumeMaterialMoonRayPrimaryEmission, gridValue(kUSDVolumeMaterialMoonRayEmissionGrid, kUSDVolumeMaterialMoonRayEmissionChannel, emissionGrid),
                              isAnimated(emissionColor) || isAnimated(emissionStrength), scaledColorAt(emissionColor, emissionStrength));
            case eEmissionKindRamp:
                return scaled(kUSDVolumeMaterialMoonRayPrimaryEmission,
                              rampOf(kUSDVolumeMaterialMoonRayEmissionRamp, gridValue(kUSDVolumeMaterialMoonRayEmissionGrid, kUSDVolumeMaterialMoonRayEmissionChannel, emissionGrid), rampAt, emissionRange),
                              isAnimated(emissionStrength), greyAt(emissionStrength));
            case eEmissionKindColorField: {
                PXR_NS::UsdShadeShader field = gridMap(kUSDVolumeMaterialMoonRayEmissionGrid, emissionColorField);

                return field ? scaled(kUSDVolumeMaterialMoonRayPrimaryEmission, mapOutput(field), isAnimated(emissionStrength), greyAt(emissionStrength)) : PXR_NS::UsdShadeOutput();
            }
            case eEmissionKindBlackbody: {
                const PXR_NS::UsdPrim ramp = stage->GetPrimAtPath(path.AppendChild(PXR_NS::TfToken(kUSDVolumeMaterialMoonRayBlackbody)));

                return ramp ? scaled(kUSDVolumeMaterialMoonRayPrimaryEmission, mapOutput(PXR_NS::UsdShadeShader(ramp)), isAnimated(intensity), greyAt(intensity)) : PXR_NS::UsdShadeOutput();
            }
            case eEmissionKindNone:
                break;
            }

            return PXR_NS::UsdShadeOutput();
        };
        const auto secondTerm = [&]() {
            const PXR_NS::UsdShadeOutput value = gridValue(kUSDVolumeMaterialMoonRaySecondEmissionGrid, kUSDVolumeMaterialMoonRaySecondEmissionChannel, secondField);
            if (!secondRamp) {
                return scaled(kUSDVolumeMaterialMoonRaySecondEmission, value, isAnimated(secondColor) || isAnimated(secondStrength), scaledColorAt(secondColor, secondStrength));
            }

            return scaled(kUSDVolumeMaterialMoonRaySecondEmission, rampOf(kUSDVolumeMaterialMoonRaySecondEmissionRamp, value, secondRampAt, secondRange),
                          isAnimated(secondStrength), greyAt(secondStrength));
        };
        const auto scatterTerm = [&]() {
            return scaled(kUSDVolumeMaterialMoonRayScatterEmission,
                          gridValue(kUSDVolumeMaterialMoonRayScatterEmissionGrid, kUSDVolumeMaterialMoonRayScatterEmissionChannel, scatterField),
                          isAnimated(scatterColor) || isAnimated(scatterStrength), scaledColorAt(scatterColor, scatterStrength));
        };
        // MoonRay's emission is the field bound as emission, which MoonRayVolumeFields makes ones
        // under kUSDVolumeMaterialMoonRayEmission, times emission_color, so the sum of the
        // emissions is the colour. That node is always the last sum, with black added to a single
        // emission, for MoonRayVolumeFields to find.
        const auto sumOk = [&]() {
            if (!mapsEmission) {
                return true;
            }
            std::vector<PXR_NS::UsdShadeOutput> terms;
            if (kind != eEmissionKindNone) {
                terms.push_back(primaryTerm());
            }
            if (hasSecond) {
                terms.push_back(secondTerm());
            }
            if (hasScatter) {
                terms.push_back(scatterTerm());
            }
            for (const PXR_NS::UsdShadeOutput& term : terms) {
                if (!term) {
                    return false;
                }
            }
            PXR_NS::UsdShadeOutput total = terms[0];
            if (terms.size() > 2) {
                PXR_NS::UsdShadeShader sum = opMap(kUSDVolumeMaterialMoonRayEmissionSum, "add", total);
                if (!sum || !connect(sum, "op2", PXR_NS::SdfValueTypeNames->Color3f, terms[1])) {
                    return false;
                }
                total = mapOutput(sum);
            }
            PXR_NS::UsdShadeShader emission = opMap(kUSDVolumeMaterialMoonRayEmission, "add", total);
            const bool added = emission
                && ((terms.size() > 1) ? connect(emission, "op2", PXR_NS::SdfValueTypeNames->Color3f, terms.back())
                                       : setColor(emission, "op2", false, [](double) { return PXR_NS::GfVec3f(0.f); }));

            return added
                && connect(volume, "emission_color", PXR_NS::SdfValueTypeNames->Color3f, mapOutput(emission))
                && setConstant(volume, "emission_intensity", 1.);
        };
        const bool ok = volume
            && setFloat(volume, "attenuation_intensity", density)
            && setColor(volume, "attenuation_color", scatterAnimated, extinctionAt)
            && setColor(volume, "diffuse_color", scatterAnimated, [&colorAt, &color, &extinctionAt](double frame) { return moonRayDiffuseColor(colorAt(color)(frame), extinctionAt(frame)); })
            && setFloat(volume, "anisotropy", anisotropy)
            && (mapsEmission ? ((kind != eEmissionKindBlackbody) || blackbodyOk()) && sumOk() : emissionOk())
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
        const auto setOn = [](PXR_NS::UsdShadeShader shader,
                              const char* name) {
            const PXR_NS::UsdShadeInput on = shader.CreateInput(PXR_NS::TfToken(name), PXR_NS::SdfValueTypeNames->Float);

            return on && on.Set(1.f);
        };
        // Storm types a field input's accessor by the reader connected to it, and an unconnected
        // input has no accessor taking a position, so the colour field and the temperature take
        // over emissionField instead of glslfx inputs of their own that would go unconnected by
        // default. With no emission it still reads the density grid, at a strength of 0.
        const auto emissionFieldOk = [&]() {
            switch (kind) {
            case eEmissionKindColorField:
                return setOn(volume, kUSDVolumeMaterialStormUseEmissionColorField)
                    && connect(volume, "emissionField", PXR_NS::SdfValueTypeNames->Float3, fieldReader(kUSDVolumeMaterialStormEmissionColorField, emissionColorField, "HwFieldReader_float3", PXR_NS::SdfValueTypeNames->Float3));
            case eEmissionKindBlackbody:
                return connect(volume, "emissionField", PXR_NS::SdfValueTypeNames->Float, fieldReader(kUSDVolumeMaterialStormEmissionField, temperatureField));
            case eEmissionKindNone:
                return connect(volume, "emissionField", PXR_NS::SdfValueTypeNames->Float, fieldReader(kUSDVolumeMaterialStormEmissionField, densityGrid));
            case eEmissionKindGrid:
            case eEmissionKindRamp:
                break;
            }

            return connect(volume, "emissionField", PXR_NS::SdfValueTypeNames->Float, fieldReader(kUSDVolumeMaterialStormEmissionField, emissionGrid));
        };
        const auto rampOk = [&]() {
            if (!setOn(volume, kUSDVolumeMaterialStormUseEmissionRamp) || !setRangeBound(volume, kUSDVolumeMaterialStormEmissionRangeMin, 0) || !setRangeBound(volume, kUSDVolumeMaterialStormEmissionRangeMax, 1)) {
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
        const auto blackbodyOk = [&]() {
            const char* const rowNames[3] = { kUSDVolumeMaterialStormBlackbodyXyzToWorkingR, kUSDVolumeMaterialStormBlackbodyXyzToWorkingG,
                                              kUSDVolumeMaterialStormBlackbodyXyzToWorkingB };
            for (int r = 0; r < 3; ++r) {
                const PXR_NS::UsdShadeInput row = volume.CreateInput(PXR_NS::TfToken(rowNames[r]), PXR_NS::SdfValueTypeNames->Float3);
                if (!row || !row.Set(PXR_NS::GfVec3f((float)xyzToWorking[3 * r], (float)xyzToWorking[3 * r + 1], (float)xyzToWorking[3 * r + 2]))) {
                    return false;
                }
            }

            return setOn(volume, kUSDVolumeMaterialStormUseBlackbody)
                && setConstant(volume, kUSDVolumeMaterialStormBlackbodyNormalize, normalize ? 1. : 0.)
                && setFloat(volume, kUSDVolumeMaterialParamKelvinMin, kelvinMin)
                && setFloat(volume, kUSDVolumeMaterialParamKelvinMax, kelvinMax);
        };
        // The second and scatter field inputs read the density grid at a strength of 0 when off,
        // as every field input needs a reader.
        const auto secondOk = [&]() {
            const bool fieldOk = connect(volume, kUSDVolumeMaterialStormSecondEmissionField, PXR_NS::SdfValueTypeNames->Float,
                                         fieldReader(kUSDVolumeMaterialStormSecondEmissionGrid, hasSecond ? secondField : densityGrid));
            if (!fieldOk || !hasSecond) {
                return fieldOk && setConstant(volume, kUSDVolumeMaterialParamSecondEmissionStrength, 0.);
            }
            if (!setFloat(volume, kUSDVolumeMaterialParamSecondEmissionStrength, secondStrength)
                || !setColor(volume, kUSDVolumeMaterialParamSecondEmissionColor, isAnimated(secondColor), colorAt(secondColor))) {
                return false;
            }
            if (!secondRamp) {
                return true;
            }
            if (!setOn(volume, kUSDVolumeMaterialStormUseSecondEmissionRamp)
                || !setBound(volume, kUSDVolumeMaterialStormSecondEmissionRangeMin, secondRange, 0)
                || !setBound(volume, kUSDVolumeMaterialStormSecondEmissionRangeMax, secondRange, 1)) {
                return false;
            }
            const std::vector<RampColor> stops = sampleRamp(secondRampAt, kStormRampStops);
            for (int i = 0; i < kStormRampStops; ++i) {
                const PXR_NS::UsdShadeInput stop = volume.CreateInput(PXR_NS::TfToken(getStormSecondRampStopName(i)), PXR_NS::SdfValueTypeNames->Color3f);
                if (!stop || !stop.Set(PXR_NS::GfVec3f(stops[i][0], stops[i][1], stops[i][2]))) {
                    return false;
                }
            }

            return true;
        };
        const auto scatterOk = [&]() {
            const bool fieldOk = connect(volume, kUSDVolumeMaterialStormScatterEmissionField, PXR_NS::SdfValueTypeNames->Float,
                                         fieldReader(kUSDVolumeMaterialStormScatterEmissionGrid, hasScatter ? scatterField : densityGrid));
            if (!fieldOk || !hasScatter) {
                return fieldOk && setConstant(volume, kUSDVolumeMaterialParamScatterEmissionStrength, 0.);
            }

            return setFloat(volume, kUSDVolumeMaterialParamScatterEmissionStrength, scatterStrength)
                && setColor(volume, kUSDVolumeMaterialParamScatterEmissionColor, isAnimated(scatterColor), colorAt(scatterColor));
        };
        const auto strengthOk = [&]() {
            switch (kind) {
            case eEmissionKindBlackbody:
                return setFloat(volume, "emissionStrength", intensity);
            case eEmissionKindNone:
                return setConstant(volume, "emissionStrength", 0.);
            case eEmissionKindGrid:
            case eEmissionKindRamp:
            case eEmissionKindColorField:
                break;
            }

            return setFloat(volume, "emissionStrength", emissionStrength);
        };
        const bool ok = volume
            && connect(volume, "densityField", PXR_NS::SdfValueTypeNames->Float, fieldReader(kUSDVolumeMaterialStormDensityField, densityGrid))
            && emissionFieldOk()
            && setFloat(volume, "density", density)
            && setColor(volume, "color", isAnimated(color), colorAt(color))
            && setColor(volume, "absorptionColor", isAnimated(absorption), colorAt(absorption))
            && setFloat(volume, "anisotropy", anisotropy)
            && strengthOk()
            && setColor(volume, "emissionColor", isAnimated(emissionColor), colorAt(emissionColor))
            && ((kind != eEmissionKindRamp) || rampOk())
            && ((kind != eEmissionKindBlackbody) || blackbodyOk())
            && secondOk()
            && scatterOk()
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
    const KnobChoicePtr mode = _emissionMode.lock();
    const KnobStringPtr temperatureField = _temperatureField.lock();
    const bool blackbody = mode && (mode->getValue() == (int)eUSDVolumeMaterialEmissionModeBlackbody);
    if (blackbody && temperatureField && temperatureField->getValue().empty()) {
        setPersistentMessage(eMessageTypeWarning,
                             tr("Emission Mode is Blackbody but Temperature Field is empty, so the volume gives off no light.").toStdString());
    } else if (blackbody && workingSpaceFallsBackToRec709(this)) {
        setPersistentMessage(eMessageTypeWarning,
                             tr("The project working space has no linear matrix to CIE XYZ, so the blackbody colour is "
                                "linear Rec.709.")
                                 .toStdString());
    } else {
        clearPersistentMessage(false);
    }

    return eStatusOK;
} // USDVolumeMaterial::renderScene

NATRON_NAMESPACE_EXIT
