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
#include <atomic>
#include <cfloat>
#include <climits>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

#include <QtCore/QCoreApplication>
#include <QtCore/QString>
#include <QtCore/QThread>

#include <ofxNatron.h>

#include "Engine/AppInstance.h"
#include "Engine/AppManager.h"
#include "Engine/ChoiceOption.h"
#include "Engine/ContentHasher.h"
#include "Engine/GpuContext.h"
#include "Engine/GpuWeight.h"
#include "Engine/Image.h"
#include "Engine/ImageLayerDesc.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/NodeMetadata.h"
#include "Engine/Nodes/Image/ExtentKnobs.h"
#include "Engine/Nodes/Loop/LoopBegin.h"
#include "Engine/Nodes/Loop/LoopFrameCache.h"
#include "Engine/ParallelRenderArgs.h"
#include "Engine/RectD.h"

#ifdef NATRON_HAVE_GPU
#include "Engine/Gpu/GpuRuntime.h"
#include "Engine/Nodes/Fluid/Fluid2DGpu.h"
#endif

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

namespace {
std::atomic<bool> gForceGpuPlacement { false };
}

void
Fluid2D::forceGpuPlacementForTests(bool force)
{
    gForceGpuPlacement.store(force);
}

struct Fluid2D::Series {
    LoopFrameSeries key;
    // Held while frames are stepped, so each frame of a series is simulated once.
    QMutex driving;
    // The rest under driving.
    Fluid2DSolver solver;
    // The frame solver last stepped to; its warm start only fits the step after it.
    int solverFrame = INT_MIN;
#ifdef NATRON_HAVE_GPU
    Fluid2DGpu gpuSolver;
    // As solverFrame, for gpuSolver.
    int gpuSolverFrame = INT_MIN;
#endif
};

struct Fluid2D::InputPlanes {
    std::vector<float> density;
    std::vector<float> temperature;
    std::vector<float> velocityX;
    std::vector<float> velocityY;
    std::vector<float> collision;

    Fluid2DInputs inputs(int width,
                         int height) const
    {
        Fluid2DInputs in;
        in.width = width;
        in.height = height;
        in.sourceDensity = density.empty() ? nullptr : density.data();
        in.sourceTemperature = temperature.empty() ? nullptr : temperature.data();
        in.velocityX = velocityX.empty() ? nullptr : velocityX.data();
        in.velocityY = velocityY.empty() ? nullptr : velocityY.data();
        in.collision = collision.empty() ? nullptr : collision.data();

        return in;
    }
};

Fluid2D::Fluid2D(NodePtr node)
    : NativeEffectBase(node)
    , _frameCache(new LoopFrameCache(LoopFrameBudget::shared()))
    , _stepCount(0)
    , _gpuStepCount(0)
    , _resetGeneration(0)
    , _progressShown(false)
    , _warnedHash(0)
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
    const KnobButtonPtr reset = _reset.lock();
    if (reset && (k == reset.get())) {
        onReset();

        return true;
    }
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

namespace {
const float kLumaRed = 0.2126f;
const float kLumaGreen = 0.7152f;
const float kLumaBlue = 0.0722f;

float
channelValue(const float* pixel,
             int nComps,
             int channel)
{
    auto at = [&](int c) {
        return (c < nComps) ? pixel[c] : 0.f;
    };

    if (channel == eFluid2DChannelLuminance) {
        return (nComps == 1) ? 0.f : (kLumaRed * at(0) + kLumaGreen * at(1) + kLumaBlue * at(2));
    }
    // A single-channel image is an alpha mask.
    if (nComps == 1) {
        return (channel == eFluid2DChannelAlpha) ? pixel[0] : 0.f;
    }

    return at(channel);
}

// channel of src over window, row-major from the bottom row, zero where src does not reach.
std::vector<float>
windowPlane(const ImagePtr& src,
            const RectI& window,
            int channel)
{
    std::vector<float> plane((std::size_t)window.width() * (std::size_t)window.height(), 0.f);

    if (!src || (src->getBitDepth() != eImageBitDepthFloat)) {
        return plane;
    }
    const int nComps = (int)src->getComponentsCount();
    const RectI covered = window.intersect(src->getBounds());
    if ((nComps <= 0) || covered.isNull()) {
        return plane;
    }
    Image::ReadAccess access(src.get());
    for (int y = covered.y1; y < covered.y2; ++y) {
        const float* row = (const float*)access.pixelAt(covered.x1, y);
        if (!row) {
            continue;
        }
        float* out = &plane[(std::size_t)(y - window.y1) * (std::size_t)window.width() + (std::size_t)(covered.x1 - window.x1)];
        for (int x = 0; x < covered.width(); ++x) {
            out[x] = channelValue(row + (std::size_t)x * nComps, nComps, channel);
        }
    }

    return plane;
}

struct AreaTap {
    int index;
    float weight;
};

// For each of targetCount equal cells over sourceCount pixels, the pixels it overlaps and the
// fraction of the cell each covers, so a resample keeps the mean of what it covers.
std::vector<std::vector<AreaTap>>
areaTaps(int sourceCount,
         int targetCount)
{
    std::vector<std::vector<AreaTap>> taps((std::size_t)targetCount);
    const double size = (double)sourceCount / (double)targetCount;

    for (int t = 0; t < targetCount; ++t) {
        const double a = t * size;
        const double b = (t + 1) * size;
        const int first = std::max(0, (int)std::floor(a));
        const int last = std::min(sourceCount, (int)std::ceil(b));
        for (int k = first; k < last; ++k) {
            const double overlap = std::min(b, (double)(k + 1)) - std::max(a, (double)k);
            if (overlap > 0.) {
                taps[(std::size_t)t].push_back(AreaTap { k, (float)(overlap / size) });
            }
        }
    }

    return taps;
}

std::vector<float>
resampleArea(const std::vector<float>& source,
             int sourceWidth,
             int sourceHeight,
             int width,
             int height)
{
    if ((sourceWidth == width) && (sourceHeight == height)) {
        return source;
    }
    const std::vector<std::vector<AreaTap>> xTaps = areaTaps(sourceWidth, width);
    const std::vector<std::vector<AreaTap>> yTaps = areaTaps(sourceHeight, height);
    std::vector<float> rows((std::size_t)width * (std::size_t)sourceHeight, 0.f);

    for (int y = 0; y < sourceHeight; ++y) {
        const float* in = &source[(std::size_t)y * (std::size_t)sourceWidth];
        float* out = &rows[(std::size_t)y * (std::size_t)width];
        for (int x = 0; x < width; ++x) {
            float sum = 0.f;
            for (const AreaTap& tap : xTaps[(std::size_t)x]) {
                sum += tap.weight * in[tap.index];
            }
            out[x] = sum;
        }
    }
    std::vector<float> result((std::size_t)width * (std::size_t)height, 0.f);
    for (int y = 0; y < height; ++y) {
        float* out = &result[(std::size_t)y * (std::size_t)width];
        for (const AreaTap& tap : yTaps[(std::size_t)y]) {
            const float* in = &rows[(std::size_t)tap.index * (std::size_t)width];
            for (int x = 0; x < width; ++x) {
                out[x] += tap.weight * in[x];
            }
        }
    }

    return result;
}

void
scaleValues(std::vector<float>* values,
            float factor)
{
    for (float& value : *values) {
        value *= factor;
    }
}

// The node's progress task while frames are stepped; one at a time per node.
class StepProgress {
public:
    StepProgress(EffectInstance* effect,
                 std::atomic<bool>* shown)
        : _app(effect->getApp())
        , _node(effect->getNode())
        , _shown(shown)
    {
    }

    ~StepProgress()
    {
        if (!_started) {
            return;
        }
        const AppInstancePtr app = _app.lock();
        const NodePtr node = _node.lock();
        if (app && node) {
            app->progressEnd(node);
        }
        _shown->store(false);
    }

    StepProgress(const StepProgress&) = delete;
    StepProgress& operator=(const StepProgress&) = delete;

    void start(const std::string& message)
    {
        const AppInstancePtr app = _app.lock();
        const NodePtr node = _node.lock();

        if (!app || !node || _started || _shown->exchange(true)) {
            return;
        }
        _started = true;
        // From another thread the task is registered later, when the main thread gets to it:
        // until then an update finds none, which is no cancel.
        _registered = !qApp || (QThread::currentThread() == qApp->thread());
        app->progressStart(node, message, std::string(), true);
    }

    // False only when the user cancelled the task.
    bool update(double progress)
    {
        const AppInstancePtr app = _app.lock();
        const NodePtr node = _node.lock();

        if (!_started || !app || !node) {
            return true;
        }
        if (app->progressUpdate(node, progress)) {
            _registered = true;

            return true;
        }

        return !_registered;
    }

private:
    const AppInstanceWPtr _app;
    const NodeWPtr _node;
    std::atomic<bool>* const _shown;
    bool _started = false;
    bool _registered = false;
};
} // anon namespace

LoopFrameCache*
Fluid2D::frameCache() const
{
    return _frameCache.get();
}

U64
Fluid2D::simulationHash() const
{
    std::vector<std::pair<std::string, U64>> entries;

    for (const KnobIPtr& knob : getKnobs_mt_safe()) {
        if (!knob || !knob->isRenderHashed()) {
            continue;
        }
        entries.push_back(std::make_pair(knob->getName(), knob->getContentHash()));
    }
    std::sort(entries.begin(), entries.end());
    ContentHasher h;
    h.appendString(std::string("Fluid2D simulation"));
    h.appendU64(entries.size());
    for (const std::pair<std::string, U64>& entry : entries) {
        h.appendString(entry.first);
        h.appendU64(entry.second);
    }
    h.appendU64(_resetGeneration.load());
    const NodePtr node = getNode();
    for (int i = 0; i < getNInputs(); ++i) {
        const NodePtr inputNode = node ? node->getInput(i) : NodePtr();
        const EffectInstancePtr input = inputNode ? inputNode->getEffectInstance() : EffectInstancePtr();
        h.appendBool(bool(input));
        if (input) {
            h.appendU64(input->getHash());
        }
    }

    return h.finalize();
}

void
Fluid2D::appendNodeContentHash(ContentHasher& h) const
{
    // A reset renders the frames again, which the cached outputs would otherwise stand in for.
    h.appendU64(_resetGeneration.load());
}

FramesNeededMap
Fluid2D::getFramesNeeded(double /*time*/,
                         ViewIdx /*view*/)
{
    return FramesNeededMap();
}

void
Fluid2D::onReset()
{
    ++_resetGeneration;
    _frameCache->clear();
    const NodePtr node = getNode();
    if (!node || !node->isActivated()) {
        return;
    }
    node->markHashDirty();
    const AppInstancePtr app = getApp();
    if (app && qApp && (QThread::currentThread() == qApp->thread())) {
        app->renderAllViewers(true);
    }
}

void
Fluid2D::refreshSolverWarning(U64 hash,
                              const std::string& message)
{
    QMutexLocker k(&_messageMutex);

    if (message.empty()) {
        if (!_posted.empty() && (_warnedHash != hash)) {
            refreshLoopMessage(getNode(), eMessageTypeWarning, std::string(), &_posted);
        }

        return;
    }
    if (_warnedHash == hash) {
        return;
    }
    _warnedHash = hash;
    refreshLoopMessage(getNode(), eMessageTypeWarning, message, &_posted);
}

EffectInstance::RenderRoIRetCode
Fluid2D::pullInputs(int frame,
                    ViewIdx view,
                    bool byPassCache,
                    int width,
                    int height,
                    InputPlanes* planes)
{
    *planes = InputPlanes();
    const double time = (double)frame;
    int formatWidth = 0;
    int formatHeight = 0;
    double par = 1.;
    if (!getFormat(time, view, &formatWidth, &formatHeight, &par) || (formatWidth <= 0) || (formatHeight <= 0)) {
        return eRenderRoIRetCodeOk;
    }
    const KnobChoicePtr densityKnob = _densityChannel.lock();
    const KnobChoicePtr temperatureKnob = _temperatureChannel.lock();
    const int densityChannel = densityKnob ? (int)densityKnob->getValueAtTime(time, 0, view) : (int)eFluid2DChannelAlpha;
    const int temperatureChannel = temperatureKnob ? (int)temperatureKnob->getValueAtTime(time, 0, view) : (int)eFluid2DChannelAlpha;
    // At full resolution over the whole format, whatever the render asks of this node.
    const RectI window(0, 0, formatWidth, formatHeight);
    auto inGrid = [&](const ImagePtr& src, int channel) {
        return resampleArea(windowPlane(src, window, channel), formatWidth, formatHeight, width, height);
    };

    for (int inputNb = 0; inputNb < getNInputs(); ++inputNb) {
        const EffectInstancePtr input = getInput(inputNb);
        if (!input) {
            continue;
        }
        if ((inputNb == kInputSource) && (densityChannel == eFluid2DChannelNone) && (temperatureChannel == eFluid2DChannelNone)) {
            continue;
        }
        if (aborted()) {
            return eRenderRoIRetCodeAborted;
        }
        ImagePtr src;
        {
            InputContextArgs context(this, input, inputNb, time, view);
            RenderRoIArgs args(time,
                               RenderScale::identity,
                               0,
                               view,
                               byPassCache,
                               window,
                               RectD(),
                               std::list<ImageLayerDesc>(1, ImageLayerDesc::getRGBAComponents()),
                               eImageBitDepthFloat,
                               false,
                               this,
                               eStorageModeRAM,
                               time);
            std::map<ImageLayerDesc, ImagePtr> images;
            const RenderRoIRetCode code = renderInputOrTakeFromStore(input, inputNb, &args, &images, this, &context);
            if (code != eRenderRoIRetCodeOk) {
                return code;
            }
            if (!images.empty()) {
                src = images.begin()->second;
            }
        }
        if (inputNb == kInputSource) {
            if (densityChannel != eFluid2DChannelNone) {
                planes->density = inGrid(src, densityChannel);
            }
            if (temperatureChannel != eFluid2DChannelNone) {
                planes->temperature = inGrid(src, temperatureChannel);
            }
        } else if (inputNb == kInputVelocity) {
            // Full-resolution pixels per frame to cells per frame.
            planes->velocityX = inGrid(src, eFluid2DChannelRed);
            planes->velocityY = inGrid(src, eFluid2DChannelGreen);
            scaleValues(&planes->velocityX, (float)width / (float)formatWidth);
            scaleValues(&planes->velocityY, (float)height / (float)formatHeight);
        } else if (inputNb == kInputCollision) {
            planes->collision = inGrid(src, eFluid2DChannelAlpha);
        }
    }

    return eRenderRoIRetCodeOk;
}

EffectInstance::RenderRoIRetCode
Fluid2D::simulatedFrame(int frame,
                        ViewIdx view,
                        bool byPassCache,
                        Fluid2DGrid* grid)
{
    *grid = Fluid2DGrid();
    const KnobIntPtr startKnob = _startFrame.lock();
    const int start = startKnob ? (int)startKnob->getValue() : 1;
    int width = 0;
    int height = 0;
    if (!getDomainSize((double)frame, view, &width, &height)) {
        return eRenderRoIRetCodeFailed;
    }
    if (frame < start) {
        *grid = Fluid2DGrid(width, height);

        return eRenderRoIRetCodeOk;
    }

    LoopFrameSeries key;
    // Taken once: an edit made while the frames step does not mix generations in a series.
    key.hash = simulationHash();
    key.view = view;
    refreshSolverWarning(key.hash, std::string());
    _frameCache->purgeOtherGenerations(key.hash);
    ImagePtr stored = _frameCache->lookup(key, frame);
    if (stored) {
        return fluid2DUnpack(*stored, grid) ? eRenderRoIRetCodeOk : eRenderRoIRetCodeFailed;
    }

    std::shared_ptr<Series> series;
    {
        QMutexLocker k(&_seriesMutex);
        _series.erase(std::remove_if(_series.begin(), _series.end(), [&key](const std::shared_ptr<Series>& s) { return (s->key.hash != key.hash) && (s.use_count() == 1); }), _series.end());
        for (const std::shared_ptr<Series>& s : _series) {
            if (s->key == key) {
                series = s;
                break;
            }
        }
        if (!series) {
            series = std::make_shared<Series>();
            series->key = key;
            _series.push_back(series);
        }
    }
    while (!series->driving.tryLock(50)) {
        if (aborted()) {
            return eRenderRoIRetCodeAborted;
        }
    }
    struct DrivingUnlock {
        QMutex* mutex;
        ~DrivingUnlock()
        {
            mutex->unlock();
        }
    } drivingUnlock { &series->driving };

    // Another render may have stepped there meanwhile.
    stored = _frameCache->lookup(key, frame);
    if (stored) {
        return fluid2DUnpack(*stored, grid) ? eRenderRoIRetCodeOk : eRenderRoIRetCodeFailed;
    }
    int from = start;
    int found = 0;
    ImagePtr previous;
    Fluid2DGrid state;
    if ((frame > start) && _frameCache->nearestBefore(key, frame, &found, &previous) && (found >= start) && previous && fluid2DUnpack(*previous, &state) && (state.width == width) && (state.height == height)) {
        from = found + 1;
    } else {
        state = Fluid2DGrid(width, height);
    }
#ifdef NATRON_HAVE_GPU
    // Asked once per run of frames: a decline holds for the whole run, as does a failure.
    std::shared_ptr<void> runtimeHold;
    gpu::GpuRuntime* runtime = nullptr;
    {
        GpuContext* const gpuContext = appPTR ? appPTR->getGpuContext() : nullptr;
        if (gpuContext && gpuContext->isAvailable()) {
            const double cells = (double)width * (double)height;
            const double weight = cells * (double)readParams((double)frame, view).substeps * kGpuPointWeight;
            if (gForceGpuPlacement.load() || gpuWeightAccepts(cells, weight, true)) {
                runtimeHold = gpuContext->holdRuntime();
                runtime = runtimeHold ? gpuContext->runtime() : nullptr;
                if (runtime && runtime->isLost()) {
                    runtime = nullptr;
                }
            }
        }
    }
#endif

    const int total = frame - from + 1;
    StepProgress progress(this, &_progressShown);
    if (total > 2) {
        progress.start(tr("Simulating frames %1 to %2").arg(from).arg(frame).toStdString());
    }
    RenderCancellation cancel(this);
    const int maxThreads = appPTR->getNCPUsAvailableForEffect();
    for (int j = from; j <= frame; ++j) {
        if (aborted()) {
            return eRenderRoIRetCodeAborted;
        }
        InputPlanes planes;
        const RenderRoIRetCode code = pullInputs(j, view, byPassCache, width, height, &planes);
        if (code != eRenderRoIRetCodeOk) {
            return code;
        }
        Fluid2DParams params = readParams((double)j, view);
        params.turbulenceTime = (float)(j - start);
        const Fluid2DPressureResult* result = nullptr;
#ifdef NATRON_HAVE_GPU
        if (runtime) {
            if (series->gpuSolverFrame != j - 1) {
                series->gpuSolver.reset();
            }
            const Fluid2DGpuStatusEnum status = series->gpuSolver.step(*runtime, &state, planes.inputs(width, height), params, 1.f, [&cancel]() { return cancel.check(); });
            if (status == eFluid2DGpuDone) {
                series->gpuSolverFrame = j;
                ++_gpuStepCount;
                result = &series->gpuSolver.lastPressure();
            } else {
                series->gpuSolverFrame = INT_MIN;
                if (status == eFluid2DGpuCancelled) {
                    return aborted() ? eRenderRoIRetCodeAborted : eRenderRoIRetCodeFailed;
                }
                runtime = nullptr;
            }
        }
#endif
        if (!result) {
            if (series->solverFrame != j - 1) {
                series->solver.reset();
            }
            if (!series->solver.step(&state, planes.inputs(width, height), params, 1.f, cancel, maxThreads)) {
                // A step stopped part way leaves the solver's warm start from no stored frame.
                series->solverFrame = INT_MIN;

                return aborted() ? eRenderRoIRetCodeAborted : eRenderRoIRetCodeFailed;
            }
            series->solverFrame = j;
            result = &series->solver.lastPressure();
        }
        ++_stepCount;
        const Fluid2DPressureResult& pressure = *result;
        if (!pressure.converged) {
            refreshSolverWarning(key.hash,
                                 tr("The pressure solve stopped at Max V-Cycles before reaching Tolerance at frame %1 (residual %2); "
                                    "the fluid is a little compressible there. Raise Max V-Cycles or Tolerance.")
                                     .arg(j)
                                     .arg((double)pressure.residual)
                                     .toStdString());
        }
        _frameCache->insert(key, start, j, fluid2DPack(state));
        if (!progress.update((double)(j - from + 1) / (double)total)) {
            // Cancelled: the frames stepped so far are kept, this one is not output.
            return eRenderRoIRetCodeFailed;
        }
    }
    *grid = std::move(state);

    return eRenderRoIRetCodeOk;
} // Fluid2D::simulatedFrame

namespace {
// The cells of one axis that an output pixel reads, with their weights. A pixel finer than
// a cell reads two cells bilinearly; a coarser one averages the cells under its footprint by
// overlap, so the result for a pixel depends on that pixel alone and never on the window.
struct AxisTaps {
    int first = 0;
    int count = 0;
    std::vector<float> weights;
};

void
buildAxisTaps(int pixel,
              double cellsPerPixel,
              int cells,
              AxisTaps* taps)
{
    taps->weights.clear();
    taps->first = 0;
    taps->count = 0;
    if (cellsPerPixel <= 1.) {
        const double centre = (pixel + 0.5) * cellsPerPixel - 0.5;
        const double base = std::floor(centre);
        const float t = (float)(centre - base);
        const int a = std::min(cells - 1, std::max(0, (int)base));
        const int b = std::min(cells - 1, std::max(0, (int)base + 1));
        taps->first = a;
        if (a == b) {
            taps->count = 1;
            taps->weights.push_back(1.f);
        } else {
            taps->count = 2;
            taps->weights.push_back(1.f - t);
            taps->weights.push_back(t);
        }

        return;
    }
    // A pixel past the format's edge averages only the part of its footprint inside it.
    const double lo = std::min((double)cells, std::max(0., pixel * cellsPerPixel));
    const double hi = std::min((double)cells, std::max(0., (pixel + 1) * cellsPerPixel));
    if (hi <= lo) {
        return;
    }
    const int i0 = (int)std::floor(lo);
    const int i1 = std::min(cells, (int)std::ceil(hi));
    taps->first = i0;
    taps->count = i1 - i0;
    for (int i = i0; i < i1; ++i) {
        const double overlap = std::min(hi, (double)(i + 1)) - std::max(lo, (double)i);
        taps->weights.push_back((float)(overlap / (hi - lo)));
    }
}
} // namespace

StatusEnum
Fluid2D::writeOutput(const RenderActionArgs& args,
                     const Fluid2DGrid& grid)
{
    int formatWidth = 0;
    int formatHeight = 0;
    double par = 1.;
    const bool simulated = (grid.width > 0) && (grid.height > 0) && getFormat(args.time, args.view, &formatWidth, &formatHeight, &par) && (formatWidth > 0) && (formatHeight > 0);
    // Format pixels per output pixel. The pixel aspect scales the canonical width and the
    // format width alike, so it does not enter the pixel-to-cell mapping.
    const double step = (double)(1u << args.mappedScale.toMipmapLevel());
    const double cellsPerPixelX = simulated ? step * (double)grid.width / (double)formatWidth : 1.;
    const double cellsPerPixelY = simulated ? step * (double)grid.height / (double)formatHeight : 1.;
    RenderCancellation cancel(this);
    const int maxThreads = appPTR->getNCPUsAvailableForEffect();

    // vel is stored on faces in cells per frame; the output is collocated, in full-res pixels per frame.
    std::vector<float> velocityX;
    std::vector<float> velocityY;
    bool velocityNeeded = false;
    for (std::list<std::pair<ImageLayerDesc, ImagePtr>>::const_iterator it = args.outputLayers.begin(); it != args.outputLayers.end(); ++it) {
        velocityNeeded = velocityNeeded || (it->second && it->first.getLayerID() == kFluid2DLayerVelocity);
    }
    if (simulated && velocityNeeded) {
        const float toPixelsX = (float)formatWidth / (float)grid.width;
        const float toPixelsY = (float)formatHeight / (float)grid.height;
        velocityX.resize(grid.cellCount());
        velocityY.resize(grid.cellCount());
        const int rows = grid.height;
        const int bands = std::max(1, std::min(rows, std::max(1, maxThreads) * 4));
        parallelForCancellable(bands, maxThreads, cancel, [&](int band) {
            const int j0 = (int)((long long)rows * band / bands);
            const int j1 = (int)((long long)rows * (band + 1) / bands);
            for (int j = j0; j < j1; ++j) {
                for (int i = 0; i < grid.width; ++i) {
                    const std::size_t cell = (std::size_t)j * grid.cellStride() + i;
                    velocityX[cell] = 0.5f * (grid.u[(std::size_t)j * grid.uStride() + i] + grid.u[(std::size_t)j * grid.uStride() + i + 1]) * toPixelsX;
                    velocityY[cell] = 0.5f * (grid.v[(std::size_t)j * grid.vStride() + i] + grid.v[(std::size_t)(j + 1) * grid.vStride() + i]) * toPixelsY;
                }
            }
        });
    }

    for (std::list<std::pair<ImageLayerDesc, ImagePtr>>::const_iterator it = args.outputLayers.begin(); it != args.outputLayers.end(); ++it) {
        const ImagePtr& image = it->second;
        if (!image) {
            continue;
        }
        if (image->getBitDepth() != eImageBitDepthFloat) {
            return eStatusFailed;
        }
        const RectI area = args.roi.intersect(image->getBounds());
        if (area.isNull()) {
            continue;
        }
        const std::string& layer = it->first.getLayerID();
        const int nComps = (int)image->getComponentsCount();
        // The field each output channel reads; null channels are zero.
        std::vector<const float*> sources((std::size_t)nComps, nullptr);
        if (simulated) {
            for (int c = 0; c < nComps; ++c) {
                if (layer == kFluid2DLayerTemperature) {
                    sources[c] = (c == 0) ? grid.temperature.data() : nullptr;
                } else if (layer == kFluid2DLayerVelocity) {
                    sources[c] = (c == 0) ? velocityX.data() : ((c == 1) ? velocityY.data() : nullptr);
                } else if (layer == kFluid2DLayerDensity) {
                    sources[c] = (c == 0) ? grid.density.data() : nullptr;
                } else {
                    // The colour plane previews the density in every channel.
                    sources[c] = grid.density.data();
                }
            }
        }

        std::vector<AxisTaps> columns((std::size_t)area.width());
        if (simulated) {
            for (int x = area.x1; x < area.x2; ++x) {
                buildAxisTaps(x, cellsPerPixelX, grid.width, &columns[(std::size_t)(x - area.x1)]);
            }
        }
        Image::WriteAccess access(image.get());
        const int rows = area.height();
        const int bands = std::max(1, std::min(rows, std::max(1, maxThreads) * 4));
        parallelForCancellable(bands, maxThreads, cancel, [&](int band) {
            AxisTaps rowTaps;
            const int r0 = (int)((long long)rows * band / bands);
            const int r1 = (int)((long long)rows * (band + 1) / bands);
            for (int r = r0; r < r1; ++r) {
                if (cancel.check()) {
                    return;
                }
                const int y = area.y1 + r;
                float* row = (float*)access.pixelAt(area.x1, y);
                if (!row) {
                    continue;
                }
                std::fill(row, row + (std::size_t)area.width() * (std::size_t)nComps, 0.f);
                if (!simulated) {
                    continue;
                }
                buildAxisTaps(y, cellsPerPixelY, grid.height, &rowTaps);
                for (int x = 0; x < area.width(); ++x) {
                    const AxisTaps& col = columns[(std::size_t)x];
                    float* pixel = row + (std::size_t)x * nComps;
                    for (int c = 0; c < nComps; ++c) {
                        const float* src = sources[c];
                        if (!src) {
                            continue;
                        }
                        double sum = 0.;
                        for (int j = 0; j < rowTaps.count; ++j) {
                            const float* line = src + (std::size_t)(rowTaps.first + j) * grid.cellStride() + col.first;
                            double lineSum = 0.;
                            for (int i = 0; i < col.count; ++i) {
                                lineSum += (double)col.weights[i] * (double)line[i];
                            }
                            sum += (double)rowTaps.weights[j] * lineSum;
                        }
                        pixel[c] = (float)sum;
                    }
                }
            }
        });
    }

    return eStatusOK;
} // Fluid2D::writeOutput

StatusEnum
Fluid2D::render(const RenderActionArgs& args)
{
    Fluid2DGrid grid;
    const RenderRoIRetCode code = simulatedFrame((int)std::floor(args.time), args.view, args.byPassCache, &grid);

    if (code == eRenderRoIRetCodeAborted) {
        return eStatusOK;
    }
    if (code != eRenderRoIRetCodeOk) {
        return eStatusFailed;
    }

    return writeOutput(args, grid);
}

NATRON_NAMESPACE_EXIT
