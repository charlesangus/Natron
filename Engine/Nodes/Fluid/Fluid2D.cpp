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

#include "Fluid2D.h"

#include <algorithm>
#include <cfloat>
#include <climits>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

#include <QtCore/QString>

#include <ofxNatron.h>

#include "Engine/ChoiceOption.h"
#include "Engine/Image.h"
#include "Engine/ImageLayerDesc.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/NodeMetadata.h"
#include "Engine/Nodes/Image/ExtentKnobs.h"
#include "Engine/RectD.h"

NATRON_NAMESPACE_ENTER

namespace {
constexpr double kDefaultTurbulenceScale = 48.;

// Per cell of one hierarchy level: both face couplings, the inverse diagonal, the prolongation
// norm, and the V-cycle's correction, right-hand side and residual.
constexpr std::size_t kLevelFloatsPerCell = 7;
// Per finest cell: pressure, right-hand side, residual, direction and product.
constexpr std::size_t kFinestFloatsPerCell = 5;
// Per finest cell: the singular-component label and the solid mask.
constexpr std::size_t kFinestOtherPerCell = 2;
// The coarser levels together hold at most as many cells as the finest, since each at least
// halves the one above.
constexpr std::size_t kCoarseLevelsCellRatio = 1;

std::size_t
cellCount(int width,
          int height)
{
    return (std::size_t)width * (std::size_t)height;
}

std::string
formatBytes(std::size_t bytes)
{
    static const char* const units[] = { "B", "KB", "MB", "GB", "TB" };
    double value = (double)bytes;
    int unit = 0;

    while ((value >= 1024.) && (unit < 4)) {
        value /= 1024.;
        ++unit;
    }
    char text[64];
    std::snprintf(text, sizeof(text), "%.1f %s", value, units[unit]);

    return text;
}

ChoiceOption
option(const char* id,
       const QString& label,
       const QString& hint)
{
    return ChoiceOption(id, label.toStdString(), hint.toStdString());
}

std::vector<ChoiceOption>
channelOptions(const QString& what)
{
    std::vector<ChoiceOption> options;

    options.push_back(option("red", EffectInstance::tr("Red"), EffectInstance::tr("The red channel is the %1.").arg(what)));
    options.push_back(option("green", EffectInstance::tr("Green"), EffectInstance::tr("The green channel is the %1.").arg(what)));
    options.push_back(option("blue", EffectInstance::tr("Blue"), EffectInstance::tr("The blue channel is the %1.").arg(what)));
    options.push_back(option("alpha", EffectInstance::tr("Alpha"), EffectInstance::tr("The alpha channel is the %1.").arg(what)));
    options.push_back(option("luminance", EffectInstance::tr("Luminance"), EffectInstance::tr("The luminance of the colour is the %1.").arg(what)));
    options.push_back(option("none", EffectInstance::tr("None"), EffectInstance::tr("Nothing is added to the %1.").arg(what)));

    return options;
}
} // anon namespace

std::size_t
fluid2DEstimateMemoryBytes(int width,
                           int height)
{
    if ((width <= 0) || (height <= 0)) {
        return 0;
    }
    const std::size_t cells = cellCount(width, height);
    const std::size_t stateFloats = 2 * cells + cellCount(width + 1, height) + cellCount(width, height + 1);
    const std::size_t levelFloats = kLevelFloatsPerCell * cells * (1 + kCoarseLevelsCellRatio);
    const std::size_t finestFloats = (kFinestFloatsPerCell + kFinestOtherPerCell) * cells;

    return (stateFloats + levelFloats + finestFloats) * sizeof(float);
}

Fluid2D::Fluid2D(NodePtr node)
    : NativeEffectBase(node)
{
}

Fluid2D::~Fluid2D()
{
}

const NodeSpec*
Fluid2D::nodeSpec() const
{
    return staticNodeSpec<kNodeSpec>();
}

void
Fluid2D::initializeKnobs()
{
    KnobPagePtr page = createKnob<KnobPage>(tr("Controls").toStdString());

    const ExtentKnobs::FormatKnobSet formatKnobs = ExtentKnobs::createFormatKnobs(this, page);
    _format = formatKnobs.choice;
    _formatSize = formatKnobs.size;
    _formatPar = formatKnobs.par;
    formatKnobs.choice->setHintToolTip(tr("The image format the simulation domain is based on. The domain is this format times Resolution Scale.").toStdString());

    auto group = [&](const char* name, const QString& label) {
        KnobGroupPtr g = createKnob<KnobGroup>(label.toStdString());
        g->setName(name);
        g->setDefaultValue(true);
        page->addKnob(g);

        return g;
    };
    auto addDouble = [&](const auto& parent, KnobDoubleWPtr* out, const char* name, const QString& label, const QString& hint, double value, double min, double displayMin, double displayMax) {
        KnobDoublePtr knob = createKnob<KnobDouble>(label.toStdString());
        knob->setName(name);
        knob->setHintToolTip(hint.toStdString());
        knob->setDefaultValue(value);
        knob->setMinimum(min);
        knob->setMaximum(DBL_MAX);
        knob->setDisplayMinimum(displayMin);
        knob->setDisplayMaximum(displayMax);
        parent->addKnob(knob);
        *out = knob;
    };
    auto addInt = [&](const auto& parent, KnobIntWPtr* out, const char* name, const QString& label, const QString& hint, int value, int min, int displayMin, int displayMax) {
        KnobIntPtr knob = createKnob<KnobInt>(label.toStdString());
        knob->setName(name);
        knob->setHintToolTip(hint.toStdString());
        knob->setDefaultValue(value);
        knob->setMinimum(min);
        knob->setMaximum(INT_MAX);
        knob->setDisplayMinimum(displayMin);
        knob->setDisplayMaximum(displayMax);
        parent->addKnob(knob);
        *out = knob;
    };
    auto addChoice = [&](const auto& parent, KnobChoiceWPtr* out, const char* name, const QString& label, const QString& hint, const std::vector<ChoiceOption>& options, int value) {
        KnobChoicePtr knob = createKnob<KnobChoice>(label.toStdString());
        knob->setName(name);
        knob->setHintToolTip(hint.toStdString());
        knob->populateChoices(options);
        knob->setDefaultValue(value);
        knob->setAnimationEnabled(false);
        parent->addKnob(knob);
        *out = knob;
    };

    addDouble(page, &_resolutionScale, kFluid2DParamResolutionScale, tr("Resolution Scale"),
              tr("Multiplies the Format's size to give the simulation grid, so 0.5 simulates on a quarter of the cells. "
                 "The grid is the same whatever the viewer's proxy scale or region of interest, so the look never "
                 "depends on them. A bigger grid is finer but slower and needs more memory; see Info."),
              1., 0.01, 0.1, 4.);
    {
        std::vector<ChoiceOption> options;
        options.push_back(option("open", tr("Open"), tr("Fluid flows out through the edges of the domain and the edge pixels are repeated outside it.")));
        options.push_back(option("closed", tr("Closed"), tr("The edges are walls: the fluid cannot cross them and is kept inside.")));
        options.push_back(option("padded", tr("Padded"), tr("Everything outside the domain is empty and at rest, so fluid that crosses an edge is lost.")));
        addChoice(page, &_boundary, kFluid2DParamBoundary, tr("Boundary"), tr("What happens at the edges of the domain."), options, (int)eFluid2DBoundaryOpen);
    }

    KnobGroupPtr source = group("sourceGroup", tr("Source"));
    addChoice(source, &_densityChannel, kFluid2DParamDensityChannel, tr("Density Channel"),
              tr("The channel of the Source image that adds smoke to the simulation each frame."),
              channelOptions(tr("density")), (int)eFluid2DChannelAlpha);
    addChoice(source, &_temperatureChannel, kFluid2DParamTemperatureChannel, tr("Temperature Channel"),
              tr("The channel of the Source image that adds heat to the simulation each frame. Hot fluid rises when Buoyancy is above 0."),
              channelOptions(tr("temperature")), (int)eFluid2DChannelAlpha);

    KnobGroupPtr velocity = group("velocityGroup", tr("Velocity"));
    {
        std::vector<ChoiceOption> options;
        options.push_back(option("add", tr("Add"), tr("The Velocity image pushes the fluid: its values are added to the fluid's velocity each frame.")));
        options.push_back(option("set", tr("Set"), tr("The Velocity image replaces the fluid's velocity wherever it is connected.")));
        addChoice(velocity, &_velocityMode, kFluid2DParamVelocityMode, tr("Velocity Mode"), tr("How the Velocity image meets the fluid's own velocity."), options, (int)eFluid2DVelocityInputAdd);
    }
    addDouble(velocity, &_velocityScale, kFluid2DParamVelocityScale, tr("Velocity Scale"),
              tr("Multiplies the Velocity image. Negative values reverse it."),
              1., -DBL_MAX, -10., 10.);

    KnobGroupPtr solver = group("solverGroup", tr("Solver"));
    {
        std::vector<ChoiceOption> options;
        options.push_back(option("semiLagrangian", tr("Semi-Lagrangian"), tr("The fastest and most stable way to carry the fluid along, but it smooths fine detail away.")));
        options.push_back(option("macCormack", tr("MacCormack"), tr("Keeps more detail than Semi-Lagrangian, with a limiter that stops overshoot.")));
        options.push_back(option("bfecc", tr("BFECC"), tr("Also keeps detail by correcting the error of a forward and backward pass; slightly softer than MacCormack but steadier.")));
        addChoice(solver, &_advection, kFluid2DParamAdvection, tr("Advection"), tr("How density, temperature and velocity are carried along by the flow."), options, (int)eFluid2DAdvectionMacCormack);
    }
    addDouble(solver, &_tolerance, kFluid2DParamTolerance, tr("Tolerance"),
              tr("How much squeezing or stretching of the fluid the pressure solve may leave behind. Smaller values keep the fluid more incompressible but need more V-Cycles."),
              1e-4, 1e-9, 1e-6, 1e-2);
    addInt(solver, &_maxVCycles, kFluid2DParamMaxVCycles, tr("Max V-Cycles"),
           tr("The most pressure solver iterations per substep. If it runs out before reaching Tolerance, the last result is used and the node warns."),
           30, 1, 1, 100);
    addDouble(solver, &_buoyancy, kFluid2DParamBuoyancy, tr("Buoyancy"),
              tr("How strongly temperature lifts the fluid: the upward acceleration per unit of temperature."),
              1., -DBL_MAX, -1., 1.);
    addDouble(solver, &_densityWeight, kFluid2DParamDensityWeight, tr("Density Weight"),
              tr("How strongly density pulls the fluid down: the downward acceleration per unit of density."),
              0., -DBL_MAX, -1., 1.);
    addDouble(solver, &_dissipation, kFluid2DParamDissipation, tr("Dissipation"),
              tr("How fast density fades away. 0 keeps it forever; higher values fade it sooner."),
              0., 0., 0., 1.);
    addDouble(solver, &_cooling, kFluid2DParamCooling, tr("Cooling"),
              tr("How fast temperature fades away. 0 keeps the heat forever; higher values cool it sooner."),
              0.1, 0., 0., 1.);
    addDouble(solver, &_vorticity, kFluid2DParamVorticity, tr("Vorticity"),
              tr("Adds back the swirls that advection smooths out. Higher values give more small eddies."),
              0.2, 0., 0., 1.);
    addDouble(solver, &_turbulence, kFluid2DParamTurbulence, tr("Turbulence"),
              tr("The strength of a swirling noise that stirs the fluid. 0 turns it off."),
              0., 0., 0., 1.);
    addDouble(solver, &_turbulenceScale, kFluid2DParamTurbulenceScale, tr("Turbulence Scale"),
              tr("The size of the turbulence's swirls, in simulation cells. Smaller values give finer swirls; below about 48 the noise stops being divergence-free and the pressure solve has to remove more of it."),
              kDefaultTurbulenceScale, 1., 4., 512.);
    addInt(solver, &_turbulenceSeed, kFluid2DParamTurbulenceSeed, tr("Turbulence Seed"),
           tr("Changes the turbulence's pattern without changing its look."),
           0, 0, 0, 100);

    KnobGroupPtr time = group("timeGroup", tr("Time"));
    addInt(time, &_startFrame, kFluid2DParamStartFrame, tr("Start Frame"),
           tr("The frame the simulation starts from, empty. Frames before it show the empty start state."),
           1, INT_MIN, 0, 100);
    addInt(time, &_substeps, kFluid2DParamSubsteps, tr("Substeps"),
           tr("How many simulation steps make up one frame. More substeps follow fast motion more accurately but cost proportionally more."),
           1, 1, 1, 10);
    {
        KnobButtonPtr reset = createKnob<KnobButton>(tr("Reset").toStdString());
        reset->setName(kFluid2DParamReset);
        reset->setHintToolTip(tr("Throws away the simulated frames so the simulation runs again from Start Frame.").toStdString());
        reset->setEvaluateOnChange(false);
        time->addKnob(reset);
        _reset = reset;
    }

    KnobStringPtr info = createKnob<KnobString>(tr("Info").toStdString());
    info->setName(kFluid2DParamInfo);
    info->setHintToolTip(tr("The simulation grid size and the memory it needs, in the pressure solver and the fluid state together.").toStdString());
    info->setAnimationEnabled(false);
    info->setAsLabel();
    info->setIsPersistent(false);
    info->setEvaluateOnChange(false);
    page->addKnob(info);
    _info = info;

    refreshInfo();
}

void
Fluid2D::onKnobsLoaded()
{
    refreshInfo();
}

bool
Fluid2D::knobChanged(KnobI* k,
                     ValueChangedReasonEnum /*reason*/,
                     ViewSpec /*view*/,
                     double /*time*/,
                     bool /*originatedFromMainThread*/)
{
    const KnobChoicePtr format = _format.lock();
    const KnobIntPtr size = _formatSize.lock();
    const KnobDoublePtr par = _formatPar.lock();
    const KnobDoublePtr scale = _resolutionScale.lock();

    if ((format && (k == format.get())) || (size && (k == size.get())) || (par && (k == par.get())) || (scale && (k == scale.get()))) {
        refreshInfo();

        return true;
    }

    return false;
}

void
Fluid2D::refreshInfo()
{
    const KnobStringPtr info = _info.lock();
    if (!info) {
        return;
    }
    int width = 0;
    int height = 0;
    if (!getDomainSize(0., ViewIdx(0), &width, &height)) {
        return;
    }
    const std::string text = tr("%1 x %2 cells, about %3 of memory.")
                                 .arg(width)
                                 .arg(height)
                                 .arg(QString::fromStdString(formatBytes(fluid2DEstimateMemoryBytes(width, height))))
                                 .toStdString();
    if (info->getValue() != text) {
        info->setValue(text);
    }
}

bool
Fluid2D::getFormat(double time,
                   ViewIdx view,
                   int* width,
                   int* height,
                   double* par) const
{
    const KnobIntPtr size = _formatSize.lock();
    const KnobDoublePtr parKnob = _formatPar.lock();

    if (!size || !parKnob) {
        return false;
    }
    *width = std::max(0, (int)size->getValueAtTime(time, 0, view));
    *height = std::max(0, (int)size->getValueAtTime(time, 1, view));
    *par = parKnob->getValueAtTime(time, 0, view);

    return true;
}

bool
Fluid2D::getDomainSize(double time,
                       ViewIdx view,
                       int* width,
                       int* height) const
{
    int formatWidth = 0;
    int formatHeight = 0;
    double par = 1.;
    const KnobDoublePtr scaleKnob = _resolutionScale.lock();

    if (!scaleKnob || !getFormat(time, view, &formatWidth, &formatHeight, &par)) {
        return false;
    }
    const double scale = std::max(0., scaleKnob->getValueAtTime(time, 0, view));

    *width = std::max(1, (int)std::lround(formatWidth * scale));
    *height = std::max(1, (int)std::lround(formatHeight * scale));

    return true;
}

Fluid2DParams
Fluid2D::readParams(double time,
                    ViewIdx view) const
{
    Fluid2DParams p;
    auto value = [&](const KnobDoubleWPtr& weak, double fallback) {
        const KnobDoublePtr knob = weak.lock();

        return knob ? knob->getValueAtTime(time, 0, view) : fallback;
    };
    auto integer = [&](const KnobIntWPtr& weak, int fallback) {
        const KnobIntPtr knob = weak.lock();

        return knob ? (int)knob->getValueAtTime(time, 0, view) : fallback;
    };
    auto choice = [&](const KnobChoiceWPtr& weak, int fallback) {
        const KnobChoicePtr knob = weak.lock();

        return knob ? (int)knob->getValueAtTime(time, 0, view) : fallback;
    };

    p.boundary = (Fluid2DBoundaryEnum)choice(_boundary, (int)p.boundary);
    p.advection = (Fluid2DAdvectionEnum)choice(_advection, (int)p.advection);
    p.velocityMode = (Fluid2DVelocityInputEnum)choice(_velocityMode, (int)p.velocityMode);
    p.velocityScale = (float)value(_velocityScale, p.velocityScale);
    p.buoyancy = (float)value(_buoyancy, p.buoyancy);
    p.densityWeight = (float)value(_densityWeight, p.densityWeight);
    p.dissipation = (float)std::max(0., value(_dissipation, p.dissipation));
    p.cooling = (float)std::max(0., value(_cooling, p.cooling));
    p.vorticity = (float)std::max(0., value(_vorticity, p.vorticity));
    p.turbulence = (float)std::max(0., value(_turbulence, p.turbulence));
    p.turbulenceScale = (float)std::max(1., value(_turbulenceScale, kDefaultTurbulenceScale));
    p.turbulenceSeed = (std::uint32_t)std::max(0, integer(_turbulenceSeed, 0));
    p.tolerance = (float)std::max(0., value(_tolerance, p.tolerance));
    p.maxVCycles = std::max(1, integer(_maxVCycles, p.maxVCycles));
    p.substeps = std::max(1, integer(_substeps, p.substeps));

    return p;
}

void
Fluid2D::addSupportedBitDepth(std::list<ImageBitDepthEnum>* depths) const
{
    depths->push_back(eImageBitDepthFloat);
}

StatusEnum
Fluid2D::getRegionOfDefinition(U64 /*hash*/,
                               double time,
                               const RenderScale& /*scale*/,
                               ViewIdx view,
                               RectD* rod)
{
    int formatWidth = 0;
    int formatHeight = 0;
    double par = 1.;

    if (!getFormat(time, view, &formatWidth, &formatHeight, &par)) {
        return eStatusReplyDefault;
    }
    *rod = RectD(0., 0., formatWidth * par, formatHeight);

    return eStatusOK;
}

void
Fluid2D::getRegionsOfInterest(double time,
                              const RenderScale& /*scale*/,
                              const RectD& outputRoD,
                              const RectD& /*renderWindow*/,
                              ViewIdx view,
                              RoIMap* ret)
{
    // The whole format at full resolution is asked for, so any source can be resampled into the grid.
    RectD domain = outputRoD;
    int formatWidth = 0;
    int formatHeight = 0;
    double par = 1.;
    if (getFormat(time, view, &formatWidth, &formatHeight, &par)) {
        domain = RectD(0., 0., formatWidth * par, formatHeight);
    }
    for (int i = 0; i < getNInputs(); ++i) {
        const EffectInstancePtr input = getInput(i);
        if (input) {
            ret->insert(std::make_pair(input, domain));
        }
    }
}

void
Fluid2D::addProducedPlanes(double /*time*/,
                           ViewIdx /*view*/,
                           std::list<ImageLayerDesc>* planes)
{
    static const char* const velocityChannels[] = { "x", "y" };

    planes->push_back(ImageLayerDesc(kFluid2DLayerDensity, std::vector<std::string>(1, "density")));
    planes->push_back(ImageLayerDesc(kFluid2DLayerTemperature, std::vector<std::string>(1, "temperature")));
    planes->push_back(ImageLayerDesc(kFluid2DLayerVelocity, std::vector<std::string>(velocityChannels, velocityChannels + 2)));
}

bool
Fluid2D::getInputLayersRead(int /*inputNb*/,
                            double /*time*/,
                            ViewIdx /*view*/,
                            std::list<ImageLayerDesc>* layers)
{
    // The inputs are read as colour; the produced planes exist only on the output.
    layers->push_back(ImageLayerDesc::getRGBAComponents());

    return true;
}

StatusEnum
Fluid2D::getPreferredMetadataAt(double time,
                                ViewIdx view,
                                NodeMetadata& metadata)
{
    int formatWidth = 0;
    int formatHeight = 0;
    double par = 1.;

    if (!getFormat(time, view, &formatWidth, &formatHeight, &par)) {
        return eStatusFailed;
    }
    metadata.setBitDepth(-1, eImageBitDepthFloat);
    metadata.setComponentsType(-1, eImageComponentsTypeColor);
    metadata.setNComps(-1, 4);
    metadata.setIsFrameVarying(true);
    metadata.setOutputFormat(RectI(0, 0, formatWidth, formatHeight));
    metadata.setPixelAspectRatio(-1, par);

    return eStatusOK;
}

StatusEnum
Fluid2D::render(const RenderActionArgs& args)
{
    for (std::list<std::pair<ImageLayerDesc, ImagePtr>>::const_iterator it = args.outputLayers.begin(); it != args.outputLayers.end(); ++it) {
        const ImagePtr& image = it->second;
        if (!image) {
            continue;
        }
        if (image->getBitDepth() != eImageBitDepthFloat) {
            return eStatusFailed;
        }
        const RectI bounds = image->getBounds();
        if (bounds.isNull()) {
            continue;
        }
        Image::WriteAccess access(image.get());
        float* pixels = (float*)access.pixelAt(bounds.x1, bounds.y1);
        std::fill(pixels, pixels + (std::size_t)bounds.width() * (std::size_t)bounds.height() * (std::size_t)image->getComponentsCount(), 0.f);
    }

    return eStatusOK;
}

NATRON_NAMESPACE_EXIT
