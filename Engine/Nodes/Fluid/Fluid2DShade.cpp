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

#include "Fluid2DShade.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include <QString>

#include "Engine/AppInstance.h"
#include "Engine/AppManager.h"
#include "Engine/ChoiceOption.h"
#include "Engine/Image.h"
#include "Engine/KnobTypes.h"
#include "Engine/NodeMetadata.h"
#include "Engine/Nodes/Fluid/Fluid2DLayers.h"
#include "Engine/Nodes/IO/IoColorSpace.h"
#include "Engine/Nodes/Image/ColorMath.h"
#include "Engine/Nodes/Image/CurveSnapshot.h"
#include "Engine/Nodes/Image/PassExecutor.h"
#include "Engine/Nodes/Image/PixelKernel.h"
#include "Engine/Nodes/Image/StagePlan.h"
#include "Engine/Nodes/NativeEffectBase.h"
#include "Engine/Nodes/Raw/RawColorMath.h"
#include "Engine/Project.h"
#include "Engine/ProjectColorManagement.h"
#include "Engine/RectI.h"
#include "Engine/TimeLine.h"

#ifdef NATRON_HAVE_GPU
#include "Engine/Gpu/GpuRecord.h"
#endif

NATRON_NAMESPACE_ENTER

namespace {
const char* const kXyzD65Role = "cie_xyz_d65_interchange";

const char* const kLayerNames[3] = { kFluid2DLayerDensity, kFluid2DLayerFlame, kFluid2DLayerTemperature };
const int kLayerDensity = 0;
const int kLayerFlame = 1;
const int kLayerTemperature = 2;

// Flags of Fluid2DShadeGpuParams, as fluid2dshade.slang reads them.
const uint32_t kFluid2DShadeGpuFromTemperature = 1;

struct LayerGpuParams {
    uint32_t offset = 0;
    uint32_t stride = 0;
    int32_t x1 = 0;
    int32_t y1 = 0;
    int32_t x2 = 0;
    int32_t y2 = 0;
    uint32_t comps = 0;
};

// fluid2dshade.slang's parameter block, word for word.
struct Fluid2DShadeGpuParams {
    uint32_t flags = 0;
    float absorption = 0.f;
    float scatter[3] = { 0.f, 0.f, 0.f };
    float intensity = 0.f;
    float low = 0.f;
    float high = 1.f;
    LayerGpuParams layers[3];
    float emission[Fluid2DShade::kEmissionTableSize * 3] = {};
};
static_assert(sizeof(Fluid2DShadeGpuParams) == (29 + Fluid2DShade::kEmissionTableSize * 3) * 4, "fluid2dshade.slang reads this block by word");

float
cleanValue(float v)
{
    return std::isfinite(v) ? std::max(v, 0.f) : 0.f;
}

// The XYZ of a black body at tempK divided by its Y; returns that Y, 0 when there is no light.
double
normalisedBlackBodyXyz(double tempK,
                       double xyz[3])
{
    const RawColorMath::Vec3 raw = RawColorMath::blackBodyXyz(tempK);
    const double Y = raw[1];
    for (int c = 0; c < 3; ++c) {
        xyz[c] = (Y > 0.) ? raw[c] / Y : 0.;
    }

    return (Y > 0.) ? Y : 0.;
}

// The black body's XYZ across a temperature range, normalised to Y = 1, with each entry's
// luminance before that.
struct BlackBodyTable {
    double minT = 0.;
    double maxT = 0.;
    std::vector<double> luminance;
    std::vector<float> xyz;
    double brightest = 0.;
};

// Every tile of a frame asks for the same range, and the Planck sum over the observer is the
// bulk of building the shading, so the last range is kept for all instances to share.
std::shared_ptr<const BlackBodyTable>
blackBodyTable(double minT,
               double maxT)
{
    static std::mutex mutex;
    static std::shared_ptr<const BlackBodyTable> last;
    {
        std::lock_guard<std::mutex> lock(mutex);
        if (last && (last->minT == minT) && (last->maxT == maxT)) {
            return last;
        }
    }
    const int n = Fluid2DShade::kEmissionTableSize;
    std::shared_ptr<BlackBodyTable> table = std::make_shared<BlackBodyTable>();
    table->minT = minT;
    table->maxT = maxT;
    table->luminance.assign((std::size_t)n, 0.);
    table->xyz.assign((std::size_t)n * 3, 0.f);
    for (int i = 0; i < n; ++i) {
        const double t = minT + (maxT - minT) * (double)i / (double)(n - 1);
        double entry[3];
        table->luminance[i] = normalisedBlackBodyXyz(t, entry);
        table->brightest = std::max(table->brightest, table->luminance[i]);
        for (int c = 0; c < 3; ++c) {
            table->xyz[(std::size_t)i * 3 + c] = (float)entry[c];
        }
    }
    std::lock_guard<std::mutex> lock(mutex);
    last = table;

    return table;
}

struct LayerView {
    ImagePtr image;
    std::shared_ptr<Image::ReadAccess> access;
    const float* pixels = nullptr;
    RectI bounds;
    int nComps = 0;

    float at(int x,
             int y) const
    {
        if (!pixels || (x < bounds.x1) || (x >= bounds.x2) || (y < bounds.y1) || (y >= bounds.y2)) {
            return 0.f;
        }

        return pixels[((std::size_t)(y - bounds.y1) * (std::size_t)bounds.width() + (std::size_t)(x - bounds.x1)) * (std::size_t)nComps];
    }
};
} // namespace

Fluid2DShade::Fluid2DShade(NodePtr node)
    : StagedImageEffect(node)
{
}

Fluid2DShade::~Fluid2DShade()
{
}

const NodeSpec*
Fluid2DShade::nodeSpec() const
{
    return &kFluid2DShadeNodeSpec;
}

const ImagePipelineSpec&
Fluid2DShade::imagePipelineSpec() const
{
    return staticImagePipelineSpec<kFluid2DShadePipeline, kFluid2DShadeNodeSpec>();
}

std::string
Fluid2DShade::getInputHint(int inputNb) const
{
    if (inputNb == kFluid2DShadeInputSource) {
        return tr("The fluid to shade: a Fluid2D, or an image carrying its density, flame and temperature layers.").toStdString();
    }

    return EffectInstance::getInputHint(inputNb);
}

void
Fluid2DShade::initializeKnobs()
{
    KnobPagePtr page = createControlsPage();

    KnobDoublePtr absorption = createKnob<KnobDouble>(tr("Absorption"));
    absorption->setName(kFluid2DShadeParamAbsorption);
    absorption->setHintToolTip(tr("How much light the smoke blocks per unit of density. The smoke's alpha is "
                                  "1 - exp(-density x Absorption), so higher values make thin smoke opaque."));
    absorption->setMinimum(0.);
    absorption->setDisplayMinimum(0.);
    absorption->setDisplayMaximum(10.);
    absorption->setDefaultValue(1.);
    page->addKnob(absorption);
    _absorption = absorption;

    KnobColorPtr scatter = createKnob<KnobColor>(tr("Scatter Color"), 3);
    scatter->setName(kFluid2DShadeParamScatterColor);
    scatter->setHintToolTip(tr("The colour of the smoke where it is fully opaque. Thinner smoke shows the same colour "
                               "times its alpha."));
    for (int i = 0; i < 3; ++i) {
        scatter->setMinimum(0., i);
        scatter->setDisplayMinimum(0., i);
        scatter->setDisplayMaximum(1., i);
        scatter->setDefaultValue(0.8, i);
    }
    page->addKnob(scatter);
    _scatterColor = scatter;

    KnobChoicePtr mode = createKnob<KnobChoice>(tr("Emission Mode"));
    mode->setName(kFluid2DShadeParamEmissionMode);
    mode->setHintToolTip(tr("Where the colour of the fire comes from."));
    {
        std::vector<ChoiceOption> options;
        options.push_back(ChoiceOption(kFluid2DShadeEmissionBlackbody, tr("Blackbody").toStdString(),
                                       tr("The colour of a black body, from Min Temperature where the colour source is 0 to Max "
                                          "Temperature where it is 1.")
                                           .toStdString()));
        options.push_back(ChoiceOption(kFluid2DShadeEmissionRamp, tr("Ramp").toStdString(),
                                       tr("The colour of the Ramp curves at the colour source.").toStdString()));
        mode->populateChoices(options);
    }
    mode->setDefaultValue(0);
    page->addKnob(mode);
    _emissionMode = mode;

    KnobChoicePtr source = createKnob<KnobChoice>(tr("Color Source"));
    source->setName(kFluid2DShadeParamColorSource);
    source->setHintToolTip(tr("The layer that picks the fire's colour, mapped to 0 to 1 by Color Source Low and Color "
                              "Source High. How bright the fire is always follows the flame layer."));
    {
        std::vector<ChoiceOption> options;
        options.push_back(ChoiceOption(kFluid2DShadeColorSourceFlame, tr("Flame").toStdString(),
                                       tr("The flame layer: strong flame is hotter.").toStdString()));
        options.push_back(ChoiceOption(kFluid2DShadeColorSourceTemperature, tr("Temperature").toStdString(),
                                       tr("The temperature layer: hot fluid is hotter, whatever is burning.").toStdString()));
        source->populateChoices(options);
    }
    source->setDefaultValue(0);
    page->addKnob(source);
    _colorSource = source;

    KnobDoublePtr low = createKnob<KnobDouble>(tr("Color Source Low"));
    low->setName(kFluid2DShadeParamColorSourceLow);
    low->setHintToolTip(tr("The value of the colour source that maps to 0: Min Temperature, or the start of the Ramp."));
    low->setDisplayMinimum(0.);
    low->setDisplayMaximum(1.);
    low->setDefaultValue(0.);
    low->setAddNewLine(false);
    page->addKnob(low);
    _colorSourceLow = low;

    KnobDoublePtr high = createKnob<KnobDouble>(tr("Color Source High"));
    high->setName(kFluid2DShadeParamColorSourceHigh);
    high->setHintToolTip(tr("The value of the colour source that maps to 1: Max Temperature, or the end of the Ramp. "
                            "Values beyond Low and High hold the colour at either end."));
    high->setDisplayMinimum(0.);
    high->setDisplayMaximum(5.);
    // Just under the flame of a full unit of fuel at Fluid2D's default Burn Rate and one substep,
    // 1 - exp(-0.5), so the default fire reaches Max Temperature instead of staying a dull red.
    // More substeps only raise the flame.
    high->setDefaultValue(0.35);
    page->addKnob(high);
    _colorSourceHigh = high;

    KnobDoublePtr minTemperature = createKnob<KnobDouble>(tr("Min Temperature"));
    minTemperature->setName(kFluid2DShadeParamMinTemperature);
    minTemperature->setHintToolTip(tr("The black body temperature, in kelvin, where the colour source is at Color Source "
                                      "Low: the colour of the faintest fire."));
    minTemperature->setMinimum(1.);
    minTemperature->setDisplayMinimum(500.);
    minTemperature->setDisplayMaximum(10000.);
    minTemperature->setDefaultValue(1000.);
    minTemperature->setAddNewLine(false);
    page->addKnob(minTemperature);
    _minTemperature = minTemperature;

    KnobDoublePtr maxTemperature = createKnob<KnobDouble>(tr("Max Temperature"));
    maxTemperature->setName(kFluid2DShadeParamMaxTemperature);
    maxTemperature->setHintToolTip(tr("The black body temperature, in kelvin, where the colour source is at Color Source "
                                      "High: the colour of the strongest fire."));
    maxTemperature->setMinimum(1.);
    maxTemperature->setDisplayMinimum(500.);
    maxTemperature->setDisplayMaximum(10000.);
    maxTemperature->setDefaultValue(3000.);
    page->addKnob(maxTemperature);
    _maxTemperature = maxTemperature;

    KnobBoolPtr physical = createKnob<KnobBool>(tr("Physical"));
    physical->setName(kFluid2DShadeParamPhysical);
    physical->setHintToolTip(tr("Off: every temperature glows with the same luminance, so Intensity alone sets how bright "
                                "the fire is. On: cooler temperatures are as much dimmer than Max Temperature as a real "
                                "black body is, which is many times dimmer, with Max Temperature at Intensity."));
    physical->setDefaultValue(false);
    page->addKnob(physical);
    _physical = physical;

    KnobParametricPtr ramp = createKnob<KnobParametric>(tr("Ramp"), 3);
    ramp->setName(kFluid2DShadeParamRamp);
    ramp->setHintToolTip(tr("The fire's colour against the colour source, from Color Source Low at the left to Color "
                            "Source High at the right, one curve per channel, in the working space."));
    ramp->setDimensionName(0, "red");
    ramp->setDimensionName(1, "green");
    ramp->setDimensionName(2, "blue");
    // The red, green and blue colours share one Rec. 709 luminance.
    ramp->setCurveColor(0, 0.711519527404004, 0.164533420851110, 0.164533420851110);
    ramp->setCurveColor(1, 0., 0.546986106552894, 0.);
    ramp->setCurveColor(2, 0.288480472595996, 0.288480472595996, 0.835466579148890);
    ramp->setParametricRange(0., 1.);
    ramp->setDisplayMinimumsAndMaximums(std::vector<double>(3, 0.), std::vector<double>(3, 1.));
    {
        struct Point {
            int curve;
            double x;
            double y;
        };
        // A dull red that warms through orange to a pale yellow.
        const Point points[] = {
            { 0, 0., 0.3 },
            { 0, 0.4, 1. },
            { 0, 1., 1. },
            { 1, 0., 0.02 },
            { 1, 0.5, 0.35 },
            { 1, 1., 0.85 },
            { 2, 0., 0. },
            { 2, 0.7, 0.04 },
            { 2, 1., 0.45 },
        };
        for (const Point& p : points) {
            StatusEnum added = ramp->addControlPoint(eValueChangedReasonPluginEdited, p.curve, p.x, p.y, eKeyframeTypeLinear);
            Q_UNUSED(added);
        }
    }
    ramp->setDefaultCurvesFromCurves();
    page->addKnob(ramp);
    _ramp = ramp;

    KnobDoublePtr intensity = createKnob<KnobDouble>(tr("Intensity"));
    intensity->setName(kFluid2DShadeParamIntensity);
    intensity->setHintToolTip(tr("Multiplies the fire's light. The fire adds Intensity x flame x its colour over the "
                                 "smoke, and leaves the alpha alone."));
    intensity->setMinimum(0.);
    intensity->setDisplayMinimum(0.);
    intensity->setDisplayMaximum(10.);
    // Bright enough for that flame to outshine opaque smoke at the default Scatter Color.
    intensity->setDefaultValue(3.);
    page->addKnob(intensity);
    _intensity = intensity;

    updateEnabled(0., ViewIdx(0));
} // Fluid2DShade::initializeKnobs

void
Fluid2DShade::updateEnabled(double time,
                            ViewIdx view)
{
    KnobChoicePtr mode = _emissionMode.lock();
    if (!mode) {
        return;
    }
    const bool blackbody = mode->getValueAtTime(time, 0, view) == 0;
    const KnobIPtr blackbodyKnobs[] = { _minTemperature.lock(), _maxTemperature.lock(), _physical.lock() };
    for (const KnobIPtr& knob : blackbodyKnobs) {
        if (knob) {
            knob->setAllDimensionsEnabled(blackbody);
        }
    }
    KnobParametricPtr ramp = _ramp.lock();
    if (ramp) {
        ramp->setAllDimensionsEnabled(!blackbody);
    }
}

void
Fluid2DShade::onKnobsLoaded()
{
    AppInstancePtr app = getApp();
    updateEnabled(app ? app->getTimeLine()->currentFrame() : 0., ViewIdx(0));
}

bool
Fluid2DShade::knobChanged(KnobI* k,
                          ValueChangedReasonEnum /*reason*/,
                          ViewSpec view,
                          double time,
                          bool /*originatedFromMainThread*/)
{
    KnobChoicePtr mode = _emissionMode.lock();
    if (mode && (k == mode.get())) {
        updateEnabled(time, (view.isAll() || view.isCurrent()) ? ViewIdx(0) : ViewIdx(view));

        return true;
    }

    return false;
}

StatusEnum
Fluid2DShade::getPreferredMetadataAt(double time,
                                     ViewIdx view,
                                     NodeMetadata& metadata)
{
    const StatusEnum status = StagedImageEffect::getPreferredMetadataAt(time, view, metadata);
    if (status != eStatusOK) {
        return status;
    }
    metadata.setNComps(-1, 4);
    metadata.setComponentsType(-1, eImageComponentsTypeColor);
    metadata.setBitDepth(-1, eImageBitDepthFloat);

    return eStatusOK;
}

bool
Fluid2DShade::readsTemperature(double time,
                               ViewIdx view) const
{
    KnobChoicePtr source = _colorSource.lock();

    return source && (source->getValueAtTime(time, 0, view) == 1);
}

void
Fluid2DShade::resolveLayers(double time,
                            ViewIdx view,
                            bool fromTemperature,
                            ImageLayerDesc layers[3],
                            bool valid[3]) const
{
    for (int i = 0; i < 3; ++i) {
        layers[i] = ImageLayerDesc();
        valid[i] = false;
    }
    if (!getInput(kFluid2DShadeInputSource)) {
        return;
    }
    std::list<ImageLayerDesc> present;
    // Resolving only reads the input's layers.
    const_cast<Fluid2DShade*>(this)->getPresentLayers(time, view, kFluid2DShadeInputSource, &present);
    for (int i = 0; i < 3; ++i) {
        if ((i == kLayerTemperature) && !fromTemperature) {
            continue;
        }
        for (const ImageLayerDesc& layer : present) {
            if (!layer.isColorLayer() && (layer.getLayerID() == kLayerNames[i]) && (layer.getNumComponents() >= 1)) {
                layers[i] = layer;
                valid[i] = true;
                break;
            }
        }
    }
}

void
Fluid2DShade::addInputLayersNeeded(double time,
                                   ViewIdx view,
                                   const std::list<ImageLayerDesc>& producedPlanes,
                                   EffectInstance::ComponentsNeededMap* comps)
{
    StagedImageEffect::addInputLayersNeeded(time, view, producedPlanes, comps);
    ImageLayerDesc layers[3];
    bool valid[3];
    resolveLayers(time, view, readsTemperature(time, view), layers, valid);
    std::list<ImageLayerDesc>& needed = (*comps)[kFluid2DShadeInputSource];
    for (int i = 0; i < 3; ++i) {
        if (valid[i] && (ImageLayerDesc::findEquivalentLayer(layers[i], needed.begin(), needed.end()) == needed.end())) {
            needed.push_back(layers[i]);
        }
    }
}

bool
Fluid2DShade::isOpIdentity(double /*time*/,
                           const RenderScale& /*scale*/,
                           const RectI& /*roi*/,
                           ViewIdx /*view*/)
{
    return false;
}

double
Fluid2DShade::blackBodyRgb(double tempK,
                           const double xyzToRgb[9],
                           float rgb[3])
{
    double xyz[3];
    const double Y = normalisedBlackBodyXyz(tempK, xyz);
    for (int c = 0; c < 3; ++c) {
        const double v = xyzToRgb[3 * c] * xyz[0] + xyzToRgb[3 * c + 1] * xyz[1] + xyzToRgb[3 * c + 2] * xyz[2];
        rgb[c] = (float)std::max(0., v);
    }

    return Y;
}

Fluid2DShade::Shading
Fluid2DShade::shading(double time,
                      ViewIdx view) const
{
    Shading s;
    if (KnobDoublePtr k = _absorption.lock()) {
        s.absorption = (float)std::max(0., k->getValueAtTime(time, 0, view));
    }
    if (KnobColorPtr k = _scatterColor.lock()) {
        for (int c = 0; c < 3; ++c) {
            s.scatter[c] = (float)std::max(0., k->getValueAtTime(time, c, view));
        }
    }
    if (KnobDoublePtr k = _intensity.lock()) {
        s.intensity = (float)std::max(0., k->getValueAtTime(time, 0, view));
    }
    s.fromTemperature = readsTemperature(time, view);
    if (KnobDoublePtr k = _colorSourceLow.lock()) {
        s.low = (float)k->getValueAtTime(time, 0, view);
    }
    if (KnobDoublePtr k = _colorSourceHigh.lock()) {
        s.high = (float)k->getValueAtTime(time, 0, view);
    }
    KnobChoicePtr mode = _emissionMode.lock();
    const bool ramp = mode && (mode->getValueAtTime(time, 0, view) == 1);

    const int n = kEmissionTableSize;
    s.emission.assign((std::size_t)n * 3, 0.f);
    if (ramp) {
        KnobParametricPtr table = _ramp.lock();
        if (table) {
            for (int c = 0; c < 3; ++c) {
                const CurveSnapshot curve(table->getParametricCurve(c));
                for (int i = 0; i < n; ++i) {
                    const double v = curve.valueAt((double)i / (double)(n - 1));
                    s.emission[(std::size_t)i * 3 + c] = std::isfinite(v) ? (float)std::max(0., v) : 0.f;
                }
            }
        }

        return s;
    }

    double minT = 1000.;
    double maxT = 3000.;
    bool physical = false;
    if (KnobDoublePtr k = _minTemperature.lock()) {
        minT = std::max(1., k->getValueAtTime(time, 0, view));
    }
    if (KnobDoublePtr k = _maxTemperature.lock()) {
        maxT = std::max(1., k->getValueAtTime(time, 0, view));
    }
    if (KnobBoolPtr k = _physical.lock()) {
        physical = k->getValueAtTime(time, 0, view);
    }

    const std::shared_ptr<const BlackBodyTable> table = blackBodyTable(minT, maxT);
    const std::vector<double>& luminance = table->luminance;
    const std::vector<float>& xyz = table->xyz;
    const double brightest = table->brightest;

    // The working space is read the way the colour nodes read it: a matrix from XYZ when it has
    // one, otherwise the project's OCIO conversion from the XYZ D65 interchange role.
    AppInstancePtr app = getApp();
    ProjectPtr project = app ? app->getProject() : ProjectPtr();
    ProjectColorManagementPtr cm = project ? project->getColorManagement() : ProjectColorManagementPtr();
    double w[9];
    bool converted = false;
    if (cm && !cm->getWorkingToXYZ(w)) {
        std::string error;
        OCIO_NAMESPACE::ConstCPUProcessorRcPtr fromXyz;
        if (IoColorSpace::processor(*project, kXyzD65Role, project->getWorkingColorSpace(), {}, &fromXyz, &error)) {
            s.emission = xyz;
            converted = !fromXyz || IoColorSpace::convertRow(*fromXyz, s.emission.data(), n, 3, &error);
        }
    }
    if (!converted) {
        ColorMath::workingToXYZ(this, w);
        const std::optional<RawColorMath::Mat3> toWorking = RawColorMath::invert(RawColorMath::Mat3 { w[0], w[1], w[2], w[3], w[4], w[5], w[6], w[7], w[8] });
        for (int i = 0; i < n; ++i) {
            const float* in = &xyz[(std::size_t)i * 3];
            for (int c = 0; c < 3; ++c) {
                s.emission[(std::size_t)i * 3 + c] = toWorking
                    ? (float)((*toWorking)[3 * c] * in[0] + (*toWorking)[3 * c + 1] * in[1] + (*toWorking)[3 * c + 2] * in[2])
                    : in[c];
            }
        }
    }
    for (int i = 0; i < n; ++i) {
        const float scale = (physical && (brightest > 0.)) ? (float)(luminance[i] / brightest) : 1.f;
        for (int c = 0; c < 3; ++c) {
            float& v = s.emission[(std::size_t)i * 3 + c];
            // A black body colder than the gamut can show has negative components, which would
            // subtract light from the smoke behind it.
            v = std::isfinite(v) ? std::max(0.f, v) * scale : 0.f;
        }
    }

    return s;
} // Fluid2DShade::shading

void
Fluid2DShade::shadePixel(const Shading& s,
                         float density,
                         float flame,
                         float temperature,
                         float rgba[4])
{
    const float d = cleanValue(density);
    const float f = cleanValue(flame);
    const float alpha = 1.f - std::exp(-d * s.absorption);

    const float source = s.fromTemperature ? cleanValue(temperature) : f;
    const float range = s.high - s.low;
    float u = (range != 0.f) ? (source - s.low) / range : ((source >= s.low) ? 1.f : 0.f);
    u = (u > 0.f) ? std::min(u, 1.f) : 0.f;

    const int n = kEmissionTableSize;
    const float x = u * (float)(n - 1);
    const int i0 = std::min((int)std::floor(x), n - 2);
    const float t = x - (float)i0;
    const bool haveTable = s.emission.size() >= (std::size_t)n * 3;
    for (int c = 0; c < 3; ++c) {
        float e = 0.f;
        if (haveTable) {
            const float a = s.emission[(std::size_t)i0 * 3 + c];
            const float b = s.emission[(std::size_t)(i0 + 1) * 3 + c];
            e = (a + (b - a) * t) * s.intensity * f;
        }
        rgba[c] = s.scatter[c] * alpha + e;
    }
    rgba[3] = alpha;
}

StatusEnum
Fluid2DShade::renderOp(const RenderActionArgs& args,
                       const StagePlan& /*plan*/)
{
    const Shading s = shading(args.time, args.view);
    ImageLayerDesc layers[3];
    bool valid[3];
    resolveLayers(args.time, args.view, s.fromTemperature, layers, valid);

    // Every image is fetched before any is locked: fetching renders upstream, which may write
    // into a cached image this render would otherwise already hold a read lock on.
    LayerView views[3];
    for (int i = 0; i < 3; ++i) {
        if (!valid[i]) {
            continue;
        }
        RectI layerRoI;
        views[i].image = getImage(kFluid2DShadeInputSource, args.time, args.mappedScale, args.view, NULL, &layers[i], false /*mapToClipPrefs*/, false /*dontUpscale*/, eStorageModeRAM, NULL, &layerRoI);
        if (!PassExec::isFloatImage(views[i].image)) {
            return eStatusFailed;
        }
    }

    struct Plane {
        ImagePtr dst;
        int nComps = 0;
        std::shared_ptr<Image::WriteAccess> access;
    };
    std::vector<Plane> planes;
    for (std::list<std::pair<ImageLayerDesc, ImagePtr>>::const_iterator it = args.outputLayers.begin(); it != args.outputLayers.end(); ++it) {
        if (!it->second) {
            continue;
        }
        if (!PassExec::isFloatImage(it->second)) {
            return eStatusFailed;
        }
        Plane plane;
        plane.dst = it->second;
        plane.nComps = (int)plane.dst->getComponentsCount();
        planes.push_back(plane);
    }

    const RectI& roi = args.roi;
    if ((roi.width() <= 0) || (roi.height() <= 0) || planes.empty()) {
        return eStatusOK;
    }

    // Images are locked and their bounds read here, on the calling thread; the band threads only
    // read through these.
    for (LayerView& v : views) {
        if (!v.image) {
            continue;
        }
        v.access = std::make_shared<Image::ReadAccess>(v.image.get());
        v.bounds = v.image->getBounds();
        v.nComps = (int)v.image->getComponentsCount();
        v.pixels = (v.bounds.isNull() || (v.nComps < 1)) ? nullptr : (const float*)v.access->pixelAt(v.bounds.x1, v.bounds.y1);
    }
    for (Plane& plane : planes) {
        plane.access = std::make_shared<Image::WriteAccess>(plane.dst.get());
    }

    const int nThreads = appPTR->getNCPUsAvailableForEffect();
    std::vector<RectI> bandRects;
    makeStageRowBands(roi, nThreads, &bandRects);
    std::vector<std::pair<std::size_t, RectI>> bands;
    for (std::size_t p = 0; p < planes.size(); ++p) {
        for (const RectI& band : bandRects) {
            bands.push_back(std::make_pair(p, band));
        }
    }

    RenderCancellation cancel(this);
    const std::function<void(int)> renderBand = [&](int bandIndex) {
        const Plane& plane = planes[bands[bandIndex].first];
        const RectI& band = bands[bandIndex].second;
        const int nComps = plane.nComps;
        for (int y = band.y1; y < band.y2; ++y) {
            if ((((y - band.y1) % PassExec::kAbortCheckLines) == 0) && cancel.check()) {
                break;
            }
            float* dstPix = (float*)plane.access->pixelAt(roi.x1, y);
            if (!dstPix) {
                continue;
            }
            for (int x = roi.x1; x < roi.x2; ++x, dstPix += nComps) {
                float rgba[4];
                shadePixel(s, views[kLayerDensity].at(x, y), views[kLayerFlame].at(x, y), views[kLayerTemperature].at(x, y), rgba);
                for (int c = 0; c < nComps; ++c) {
                    dstPix[c] = (c < 4) ? rgba[pixelKernelChannelBit(nComps, c)] : 0.f;
                }
            }
        }
    };
    parallelForCancellable((int)bands.size(), nThreads, cancel, renderBand);

    return eStatusOK;
} // Fluid2DShade::renderOp

bool
Fluid2DShade::canRenderOpOnGpu(const GpuQuery& query) const
{
#ifdef NATRON_HAVE_GPU
    return (query.bitDepth == eImageBitDepthFloat) && canRunStagesGpu(resolveGpuPlan(query), query);
#else
    Q_UNUSED(query);

    return false;
#endif
}

bool
Fluid2DShade::getOpGpuInputLayer(int inputNb,
                                 const ImageLayerDesc& plane,
                                 double time,
                                 ViewIdx view,
                                 ImageLayerDesc* layer) const
{
    stageGpuInputLayer(*this, inputNb, plane, time, view, layer);

    return true;
}

bool
Fluid2DShade::getGpuExtraInputLayers(int inputNb,
                                     const ImageLayerDesc& plane,
                                     double time,
                                     ViewIdx view,
                                     std::vector<ImageLayerDesc>* layers) const
{
    if (inputNb != kFluid2DShadeInputSource) {
        return true;
    }
    ImageLayerDesc resolved[3];
    bool valid[3];
    resolveLayers(time, view, readsTemperature(time, view), resolved, valid);
    for (int i = 0; i < 3; ++i) {
        if (!valid[i] || (resolved[i] == plane) || (std::find(layers->begin(), layers->end(), resolved[i]) != layers->end())) {
            continue;
        }
        layers->push_back(resolved[i]);
    }

    return true;
}

StatusEnum
Fluid2DShade::renderOpGpu(const GpuRenderArgs& args)
{
#ifdef NATRON_HAVE_GPU
    const GpuQuery& query = args.query;
    if (!canRenderOpOnGpu(query)) {
        return eStatusFailed;
    }
    const Shading s = shading(query.time, query.view);
    ImageLayerDesc layers[3];
    bool valid[3];
    resolveLayers(query.time, query.view, s.fromTemperature, layers, valid);

    const StagePlan plan = resolveGpuPlan(query);
    GpuRenderArgs cropped = args;
    const int sourceInput = plan.sourceInput;
    if ((sourceInput >= 0) && (sourceInput < (int)cropped.inputs.size())) {
        if (!stageGpuInputView(*this, args, sourceInput, &cropped.inputs[sourceInput])) {
            return eStatusFailed;
        }
    }

    // The Source's view of layer, cropped to its region of definition as a CPU image is: the
    // plane's own view when layer is the plane, else the extra layer handed over for it.
    const auto layerView = [&](const ImageLayerDesc& layer, GpuImageView* out) -> bool {
        *out = GpuImageView();
        if (kFluid2DShadeInputSource >= (int)args.inputs.size()) {
            return true;
        }
        GpuRenderArgs one = args;
        if (layer == query.plane) {
            one.inputs[kFluid2DShadeInputSource] = args.inputs[kFluid2DShadeInputSource];
        } else {
            bool found = false;
            for (const GpuLayerInput& input : args.layerInputs) {
                if ((input.inputNb == kFluid2DShadeInputSource) && (input.layer == layer)) {
                    one.inputs[kFluid2DShadeInputSource] = input.view;
                    found = true;
                    break;
                }
            }
            if (!found) {
                return true;
            }
        }

        return stageGpuInputView(*this, one, kFluid2DShadeInputSource, out);
    };

    Fluid2DShadeGpuParams params;
    GpuImageView views[3];
    for (int i = 0; i < 3; ++i) {
        if (!valid[i]) {
            continue;
        }
        if (!layerView(layers[i], &views[i])) {
            return eStatusFailed;
        }
        if (views[i].buffer) {
            LayerGpuParams& l = params.layers[i];
            l.offset = (uint32_t)(views[i].byteOffset / sizeof(float));
            l.stride = (uint32_t)views[i].rowStrideFloats;
            l.x1 = views[i].bounds.x1;
            l.y1 = views[i].bounds.y1;
            l.x2 = views[i].bounds.x2;
            l.y2 = views[i].bounds.y2;
            l.comps = (uint32_t)views[i].nComps;
        }
    }
    if (s.fromTemperature) {
        params.flags |= kFluid2DShadeGpuFromTemperature;
    }
    params.absorption = s.absorption;
    for (int c = 0; c < 3; ++c) {
        params.scatter[c] = s.scatter[c];
    }
    params.intensity = s.intensity;
    params.low = s.low;
    params.high = s.high;
    std::copy(s.emission.begin(), s.emission.begin() + std::min(s.emission.size(), (std::size_t)kEmissionTableSize * 3), params.emission);

    PixelKernelGpu op;
    op.kernel = (int)gpu::GpuKernelId::fluid2dshade;
    op.setParams(params);

    return recordStagesGpuKernelInputs(plan, cropped, op, std::span<const GpuImageView>(views, 3));
#else
    Q_UNUSED(args);

    return eStatusFailed;
#endif
} // Fluid2DShade::renderOpGpu

NATRON_NAMESPACE_EXIT
