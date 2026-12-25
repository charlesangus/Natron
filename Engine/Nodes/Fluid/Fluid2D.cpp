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
#include <functional>
#include <string>
#include <thread>
#include <vector>

#include <QtCore/QCoreApplication>
#include <QtCore/QDir>
#include <QtCore/QFileInfo>
#include <QtCore/QMetaObject>
#include <QtCore/QString>
#include <QtCore/QStringList>
#include <QtCore/QThread>

#include <SequenceParsing.h>

#include <ofxNatron.h>

#include "Engine/AbortableRenderInfo.h"
#include "Engine/AppInstance.h"
#include "Engine/AppManager.h"
#include "Engine/ChoiceOption.h"
#include "Engine/ContentHasher.h"
#include "Engine/GpuContext.h"
#include "Engine/GpuWeight.h"
#include "Engine/Image.h"
#include "Engine/ImageLayerDesc.h"
#include "Engine/KnobFile.h"
#include "Engine/KnobLayerSelect.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/NodeMetadata.h"
#include "Engine/Nodes/Image/ExtentKnobs.h"
#include "Engine/Nodes/Loop/LoopBegin.h"
#include "Engine/Nodes/Loop/LoopFrameBake.h"
#include "Engine/Nodes/Loop/LoopFrameCache.h"
#include "Engine/ParallelRenderArgs.h"
#include "Engine/Project.h"
#include "Engine/RectD.h"
#include "Engine/TLSHolder.h"

#ifdef NATRON_HAVE_GPU
#include "Engine/Gpu/GpuRuntime.h"
#include "Engine/Nodes/Fluid/Fluid2DGpu.h"
#endif

NATRON_NAMESPACE_ENTER

namespace {
constexpr double kDefaultTurbulenceScale = 48.;
constexpr double kDefaultTurbulenceMediumScale = 8.;
constexpr double kDefaultTurbulenceSmallScale = 2.;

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

std::vector<ChoiceOption>
sourceModeOptions(const QString& what)
{
    std::vector<ChoiceOption> options;

    options.push_back(option("add", EffectInstance::tr("Add"), EffectInstance::tr("The Source adds %1 each frame, so it builds up while the Source stays.").arg(what)));
    options.push_back(option("max", EffectInstance::tr("Max"), EffectInstance::tr("The %1 is raised to the Source's wherever it is lower, and left alone where it is higher.").arg(what)));
    options.push_back(option("replace", EffectInstance::tr("Replace"), EffectInstance::tr("The %1 is set to the Source's wherever the Source is above 0, lower or higher.").arg(what)));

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
    const std::size_t stateFloats = 4 * cells + cellCount(width + 1, height) + cellCount(width, height + 1);
    const std::size_t levelFloats = kLevelFloatsPerCell * cells * (1 + kCoarseLevelsCellRatio);
    const std::size_t finestFloats = (kFinestFloatsPerCell + kFinestOtherPerCell) * cells;
    // Each step works on a copy of the state and keeps the expansion's divergence beside it.
    const std::size_t stepFloats = stateFloats + cells;

    return (stateFloats + stepFloats + levelFloats + finestFloats) * sizeof(float);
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
    std::vector<float> fuel;
    std::vector<float> sourceVelocityX;
    std::vector<float> sourceVelocityY;
    std::vector<float> sourceWeight;
    std::vector<float> velocityX;
    std::vector<float> velocityY;
    std::vector<float> forceX;
    std::vector<float> forceY;
    std::vector<float> collision;
    std::vector<float> colliderX;
    std::vector<float> colliderY;

    Fluid2DInputs inputs(int width,
                         int height) const
    {
        Fluid2DInputs in;
        in.width = width;
        in.height = height;
        in.sourceDensity = density.empty() ? nullptr : density.data();
        in.sourceTemperature = temperature.empty() ? nullptr : temperature.data();
        in.sourceFuel = fuel.empty() ? nullptr : fuel.data();
        in.sourceVelocityX = sourceVelocityX.empty() ? nullptr : sourceVelocityX.data();
        in.sourceVelocityY = sourceVelocityY.empty() ? nullptr : sourceVelocityY.data();
        in.sourceWeight = sourceWeight.empty() ? nullptr : sourceWeight.data();
        in.velocityX = velocityX.empty() ? nullptr : velocityX.data();
        in.velocityY = velocityY.empty() ? nullptr : velocityY.data();
        in.forceX = forceX.empty() ? nullptr : forceX.data();
        in.forceY = forceY.empty() ? nullptr : forceY.data();
        in.collision = collision.empty() ? nullptr : collision.data();
        in.colliderX = colliderX.empty() ? nullptr : colliderX.data();
        in.colliderY = colliderY.empty() ? nullptr : colliderY.data();

        return in;
    }
};

Fluid2D::Fluid2D(NodePtr node)
    : NativeEffectBase(node)
    , _frameCache(new LoopFrameCache(LoopFrameBudget::shared()))
    , _stepCount(0)
    , _gpuStepCount(0)
    , _resetGeneration(0)
    , _editGeneration(0)
    , _progressShown(false)
    , _warnedHash(0)
    , _baking(false)
    , _bakeCancelled(false)
    , _bakeGeneration(0)
{
}

Fluid2D::~Fluid2D()
{
    cancelBake();
    {
        std::lock_guard<std::mutex> l(_bakeThreadMutex);
        // The bake let go of the last reference to this node: it ends right after.
        if (_bakeThread.joinable() && (_bakeThread.get_id() == std::this_thread::get_id())) {
            _bakeThread.detach();
        }
    }
    waitForBake();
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
    auto addLayer = [&](const auto& parent, KnobLayerSelectWPtr* out, const char* name, const QString& label, const QString& hint) {
        KnobLayerSelectPtr knob = createKnob<KnobLayerSelect>(label.toStdString());
        knob->setName(name);
        knob->setHintToolTip(hint.toStdString());
        knob->setWithChannelButtons(false);
        knob->setAllowNone(true);
        knob->setAnimationEnabled(false);
        knob->setDefaultValue(knob->encode(std::string(), std::vector<std::string>()));
        parent->addKnob(knob);
        *out = knob;

        return knob;
    };
    const QString unitsNote = tr("Read in the unit Vector Units sets.");

    addDouble(page, &_resolutionScale, kFluid2DParamResolutionScale, tr("Resolution Scale"),
              tr("Multiplies the Format's size to give the simulation grid, so 0.5 simulates on a quarter of the cells. "
                 "The grid is the same whatever the viewer's proxy scale or region of interest, so the look never "
                 "depends on them. A bigger grid is finer but slower and needs more memory; see Info."),
              1., 0.01, 0.1, 4.);
    // The grid keeps one size for a whole run of frames, so a size that varied over time could not be followed.
    _resolutionScale.lock()->setAnimationEnabled(false);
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
    addChoice(source, &_densitySourceMode, kFluid2DParamDensitySourceMode, tr("Density Source Mode"),
              tr("How the Source's density meets the smoke already there."),
              sourceModeOptions(tr("density")), (int)eFluid2DSourceMax);
    addDouble(source, &_densitySourceScale, kFluid2DParamDensitySourceScale, tr("Density Source Scale"),
              tr("Multiplies the Source's density. In Add mode it is the density added per frame."),
              1., 0., 0., 4.);
    addChoice(source, &_temperatureChannel, kFluid2DParamTemperatureChannel, tr("Temperature Channel"),
              tr("The channel of the Source image that adds heat to the simulation each frame. Hot fluid rises when Buoyancy is above 0."),
              channelOptions(tr("temperature")), (int)eFluid2DChannelAlpha);
    addChoice(source, &_temperatureSourceMode, kFluid2DParamTemperatureSourceMode, tr("Temperature Source Mode"),
              tr("How the Source's temperature meets the heat already there."),
              sourceModeOptions(tr("temperature")), (int)eFluid2DSourceMax);
    addDouble(source, &_temperatureSourceScale, kFluid2DParamTemperatureSourceScale, tr("Temperature Source Scale"),
              tr("Multiplies the Source's temperature. In Add mode it is the temperature added per frame."),
              1., 0., 0., 4.);
    addChoice(source, &_fuelChannel, kFluid2DParamFuelChannel, tr("Fuel Channel"),
              tr("The channel of the Source image that adds fuel each frame. Fuel burns where the temperature reaches "
                 "Ignition Temperature, giving off flame, heat and smoke; see Fire."),
              channelOptions(tr("fuel")), (int)eFluid2DChannelNone);
    addChoice(source, &_fuelSourceMode, kFluid2DParamFuelSourceMode, tr("Fuel Source Mode"),
              tr("How the Source's fuel meets the fuel already there."),
              sourceModeOptions(tr("fuel")), (int)eFluid2DSourceMax);
    addDouble(source, &_fuelSourceScale, kFluid2DParamFuelSourceScale, tr("Fuel Source Scale"),
              tr("Multiplies the Source's fuel. In Add mode it is the fuel added per frame."),
              1., 0., 0., 4.);
    {
        const KnobLayerSelectPtr layer = addLayer(source, &_sourceVelocityLayer, kFluid2DParamSourceVelocityLayer, tr("Source Velocity Layer"),
                                                  tr("A layer of the Source image, such as forward, whose first two channels are the velocity "
                                                     "the source moves at. Where the Source adds density, temperature or fuel, the fluid takes "
                                                     "on that velocity, so smoke follows the motion. %1 None imposes nothing; a layer the "
                                                     "Source does not have is an error. Without a Source image it is ignored.")
                                                      .arg(unitsNote));
        if (const NodePtr node = getNode()) {
            node->declareLayerKnob(layer, kInputSource, LayerKnobSpec::eRoleInputBound);
        }
    }
    addDouble(source, &_sourceVelocityScale, kFluid2DParamSourceVelocityScale, tr("Source Velocity Scale"),
              tr("Multiplies the velocity read from Source Velocity Layer. Negative values reverse it."),
              1., -DBL_MAX, -2., 2.);

    KnobGroupPtr fire = group("fireGroup", tr("Fire"));
    addDouble(fire, &_ignitionTemperature, kFluid2DParamIgnitionTemperature, tr("Ignition Temperature"),
              tr("The temperature at which fuel starts to burn."),
              0.2, -DBL_MAX, 0., 1.);
    addDouble(fire, &_burnRate, kFluid2DParamBurnRate, tr("Burn Rate"),
              tr("How fast burning fuel is used up: the fraction burned each frame is 1 - exp(-Burn Rate). 0 turns burning off."),
              0.5, 0., 0., 4.);
    addDouble(fire, &_flameLifetime, kFluid2DParamFlameLifetime, tr("Flame Lifetime"),
              tr("How many frames a flame takes to fade to about a third once its fuel stops burning. The flame "
                 "field is the fuel burned per frame, kept as it fades. 0 shows only the fuel burning this frame."),
              3., 0., 0., 20.);
    addDouble(fire, &_heatOutput, kFluid2DParamHeatOutput, tr("Heat Output"),
              tr("The temperature added per unit of fuel burned, which makes the fire rise when Buoyancy is above 0."),
              1., -DBL_MAX, 0., 4.);
    addDouble(fire, &_smokeOutput, kFluid2DParamSmokeOutput, tr("Smoke Output"),
              tr("The density added per unit of fuel burned."),
              0.3, 0., 0., 2.);
    addDouble(fire, &_expansion, kFluid2DParamExpansion, tr("Expansion"),
              tr("How much burning gas swells: the pressure solve lets the fluid spread out by this much per unit "
                 "of fuel burned per frame, pushing the fire outwards. 0 keeps the fluid incompressible."),
              0.5, -DBL_MAX, 0., 2.);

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
    {
        std::vector<ChoiceOption> options;
        options.push_back(option("pixelsPerFrame", tr("Pixels Per Frame"), tr("The vectors are in pixels per frame, as motion vectors are.")));
        options.push_back(option("pixelsPerSecond", tr("Pixels Per Second"),
                                 tr("The vectors are in pixels per second: velocities are divided by the project's frame rate, "
                                    "and the Force Layer's accelerations by its square.")));
        addChoice(velocity, &_vectorUnits, kFluid2DParamVectorUnits, tr("Vector Units"),
                  tr("The unit of the Velocity image, Source Velocity Layer, Force Layer and Collider Velocity Layer, "
                     "in full-resolution pixels of each image. The Force Layer is in pixels per frame per frame, or per "
                     "second per second. Substeps need no conversion: each substep moves its share of the frame."),
                  options, (int)eFluid2DVectorUnitsPixelsPerFrame);
    }
    {
        const KnobLayerSelectPtr layer = addLayer(velocity, &_colliderVelocityLayer, kFluid2DParamColliderVelocityLayer, tr("Collider Velocity Layer"),
                                                  tr("A layer of the Collision image, such as forward, whose first two channels are how fast "
                                                     "the colliders move. Their walls then push the fluid along at that velocity instead of "
                                                     "holding it still. %1 None keeps the colliders at rest; a layer the Collision image does "
                                                     "not have is an error. Without a Collision image it is ignored.")
                                                      .arg(unitsNote));
        if (const NodePtr node = getNode()) {
            node->declareLayerKnob(layer, kInputCollision, LayerKnobSpec::eRoleInputBound);
        }
    }
    {
        const KnobLayerSelectPtr layer = addLayer(velocity, &_forceLayer, kFluid2DParamForceLayer, tr("Force Layer"),
                                                  tr("A layer of the Source image whose first two channels are an acceleration added to "
                                                     "the fluid's velocity each frame, wherever it is not 0. %1 None adds nothing; a "
                                                     "layer the Source does not have is an error. Without a Source image it is ignored.")
                                                      .arg(unitsNote));
        if (const NodePtr node = getNode()) {
            node->declareLayerKnob(layer, kInputSource, LayerKnobSpec::eRoleInputBound);
        }
    }
    addDouble(velocity, &_forceScale, kFluid2DParamForceScale, tr("Force Scale"),
              tr("Multiplies the acceleration read from Force Layer. Negative values reverse it."),
              1., -DBL_MAX, -2., 2.);

    KnobGroupPtr solver = group("solverGroup", tr("Solver"));
    {
        std::vector<ChoiceOption> options;
        options.push_back(option("semiLagrangian", tr("Semi-Lagrangian"), tr("The fastest and most stable way to carry the fluid along, but it smooths fine detail away.")));
        options.push_back(option("macCormack", tr("MacCormack"), tr("Keeps more detail than Semi-Lagrangian, with a limiter that stops overshoot.")));
        options.push_back(option("bfecc", tr("BFECC"), tr("Also keeps detail by correcting the error of a forward and backward pass; slightly softer than MacCormack but steadier.")));
        addChoice(solver, &_advection, kFluid2DParamAdvection, tr("Advection"), tr("How density, temperature, fuel, flame and velocity are carried along by the flow."), options, (int)eFluid2DAdvectionMacCormack);
    }
    addDouble(solver, &_tolerance, kFluid2DParamTolerance, tr("Tolerance"),
              tr("How much squeezing or stretching of the fluid the pressure solve may leave behind. Smaller values keep the fluid more incompressible but need more V Cycles."),
              1e-4, 1e-9, 1e-6, 1e-2);
    addInt(solver, &_maxVCycles, kFluid2DParamMaxVCycles, tr("Max V Cycles"),
           tr("The most pressure solver iterations per substep. If it runs out before reaching Tolerance, the last result is used and the node warns."),
           30, 1, 1, 100);
    addDouble(solver, &_buoyancy, kFluid2DParamBuoyancy, tr("Buoyancy"),
              tr("How strongly temperature lifts the fluid: the upward acceleration per unit of temperature."),
              1., -DBL_MAX, -1., 1.);
    addDouble(solver, &_densityWeight, kFluid2DParamDensityWeight, tr("Density Weight"),
              tr("How strongly density pulls the fluid down: the downward acceleration per unit of density."),
              0., -DBL_MAX, -1., 1.);
    addDouble(solver, &_windDirection, kFluid2DParamWindDirection, tr("Wind Direction"),
              tr("Where the wind blows to, in degrees: 0 is to the right and 90 is up."),
              0., -DBL_MAX, -180., 180.);
    addDouble(solver, &_windSpeed, kFluid2DParamWindSpeed, tr("Wind Speed"),
              tr("How fast the wind blows, in pixels per frame. On a Format with non-square pixels a pixel's width "
                 "counts as it is displayed, the pixel aspect ratio times its height, so Wind Direction is the "
                 "angle seen in the Viewer."),
              0., 0., 0., 20.);
    addDouble(solver, &_windStrength, kFluid2DParamWindStrength, tr("Wind Strength"),
              tr("How quickly the fluid takes on the wind's velocity: the share of the difference left after a "
                 "frame is exp(-Wind Strength). 0 turns the wind off."),
              0., 0., 0., 2.);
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
    addDouble(solver, &_turbulenceMedium, kFluid2DParamTurbulenceMedium, tr("Turbulence Medium"),
              tr("The strength of a second, finer band of turbulence, its own noise, at Turbulence Medium Scale. 0 turns it off."),
              0., 0., 0., 1.);
    addDouble(solver, &_turbulenceMediumScale, kFluid2DParamTurbulenceMediumScale, tr("Turbulence Medium Scale"),
              tr("The size of the medium band's swirls, in simulation cells."),
              kDefaultTurbulenceMediumScale, 1., 2., 128.);
    addDouble(solver, &_turbulenceSmall, kFluid2DParamTurbulenceSmall, tr("Turbulence Small"),
              tr("The strength of a third, finest band of turbulence, its own noise, at Turbulence Small Scale. 0 turns it off."),
              0., 0., 0., 1.);
    addDouble(solver, &_turbulenceSmallScale, kFluid2DParamTurbulenceSmallScale, tr("Turbulence Small Scale"),
              tr("The size of the small band's swirls, in simulation cells."),
              kDefaultTurbulenceSmallScale, 1., 1., 32.);
    addInt(solver, &_turbulenceSeed, kFluid2DParamTurbulenceSeed, tr("Turbulence Seed"),
           tr("Changes the turbulence's pattern without changing its look."),
           0, 0, 0, 100);

    KnobGroupPtr time = group("timeGroup", tr("Time"));
    addInt(time, &_startFrame, kFluid2DParamStartFrame, tr("Start Frame"),
           tr("The frame the simulation starts from, empty. Frames before it show the empty start state."),
           1, INT_MIN, 0, 100);
    _startFrame.lock()->setAnimationEnabled(false);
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

    KnobGroupPtr cache = group("cacheGroup", tr("Cache"));
    {
        KnobOutputFilePtr cacheFile = createKnob<KnobOutputFile>(tr("Cache File").toStdString());
        cacheFile->setName(kFluid2DParamCacheFile);
        cacheFile->setAsOutputImageFile();
        cacheFile->setAnimationEnabled(false);
        cacheFile->setHintToolTip(tr("The EXR sequence Bake writes the frames to and Load From Cache reads them from, "
                                     "its frame number written #### or %04d, as in smoke.####.exr. Each file holds the "
                                     "whole simulation state of a frame, one pixel wider and taller than the grid, or two "
                                     "pixels more than twice its height once there is fuel or flame, and is not an image to view.")
                                      .toStdString());
        cache->addKnob(cacheFile);
        _cacheFile = cacheFile;

        KnobIntPtr bakeEnd = createKnob<KnobInt>(tr("Bake End").toStdString());
        bakeEnd->setName(kFluid2DParamBakeEnd);
        bakeEnd->setAnimationEnabled(false);
        bakeEnd->setHashExempt(true);
        bakeEnd->setHintToolTip(tr("The last frame Bake writes: it simulates Start Frame to Bake End in order.").toStdString());
        bakeEnd->setDisplayMinimum(1);
        bakeEnd->setDisplayMaximum(1000);
        bakeEnd->setDefaultValue(100);
        cache->addKnob(bakeEnd);
        _bakeEnd = bakeEnd;

        KnobButtonPtr bake = createKnob<KnobButton>(tr("Bake").toStdString());
        bake->setName(kFluid2DParamBake);
        bake->setHashExempt(true);
        bake->setEvaluateOnChange(false);
        bake->setHintToolTip(tr("Simulates Start Frame to Bake End in order, in the background, and writes each frame "
                                "to Cache File as a float EXR stamped with the simulation's settings. The progress "
                                "panel shows it and cancels it; the frames written by then stay.")
                                 .toStdString());
        cache->addKnob(bake);
        _bake = bake;

        KnobBoolPtr loadFromCache = createKnob<KnobBool>(tr("Load From Cache").toStdString());
        loadFromCache->setName(kFluid2DParamLoadFromCache);
        loadFromCache->setAnimationEnabled(false);
        loadFromCache->setDefaultValue(false);
        loadFromCache->setHintToolTip(tr("Reads the frames Cache File holds instead of simulating them, and simulates the "
                                         "frames past the last one baked from it. Frames baked under other settings are "
                                         "not used: the node warns and simulates instead. Bake again to update them.")
                                          .toStdString());
        cache->addKnob(loadFromCache);
        _loadFromCache = loadFromCache;

        KnobButtonPtr clearCache = createKnob<KnobButton>(tr("Clear Cache").toStdString());
        clearCache->setName(kFluid2DParamClearCache);
        clearCache->setHashExempt(true);
        clearCache->setEvaluateOnChange(false);
        clearCache->setHintToolTip(tr("Forgets the frames kept in RAM. The files in Cache File stay.").toStdString());
        cache->addKnob(clearCache);
        _clearCache = clearCache;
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
                     ValueChangedReasonEnum reason,
                     ViewSpec /*view*/,
                     double /*time*/,
                     bool /*originatedFromMainThread*/)
{
    // A time change moves no value at any given time, and comes at every frame of a playback.
    if (k && (reason != eValueChangedReasonTimeChanged) && k->isRenderHashed()) {
        noteEdit();
    }
    const KnobButtonPtr reset = _reset.lock();
    if (reset && (k == reset.get())) {
        onReset();

        return true;
    }
    const KnobButtonPtr bake = _bake.lock();
    if (bake && (k == bake.get())) {
        startBake();

        return true;
    }
    const KnobButtonPtr clearCache = _clearCache.lock();
    if (clearCache && (k == clearCache.get())) {
        _frameCache->clear();

        return true;
    }
    const KnobBoolPtr loadFromCache = _loadFromCache.lock();
    const KnobOutputFilePtr cacheFile = _cacheFile.lock();
    if ((loadFromCache && (k == loadFromCache.get())) || (cacheFile && (k == cacheFile.get()))) {
        // A warning about other frames than those now loaded, if any.
        refreshBakeMessage(std::string());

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
    p.turbulenceMedium = (float)std::max(0., value(_turbulenceMedium, p.turbulenceMedium));
    p.turbulenceMediumScale = (float)std::max(1., value(_turbulenceMediumScale, kDefaultTurbulenceMediumScale));
    p.turbulenceSmall = (float)std::max(0., value(_turbulenceSmall, p.turbulenceSmall));
    p.turbulenceSmallScale = (float)std::max(1., value(_turbulenceSmallScale, kDefaultTurbulenceSmallScale));
    p.turbulenceSeed = (std::uint32_t)std::max(0, integer(_turbulenceSeed, 0));
    auto mode = [&](const KnobChoiceWPtr& weak) {
        const int m = choice(weak, (int)eFluid2DSourceMax);

        return ((m >= (int)eFluid2DSourceAdd) && (m <= (int)eFluid2DSourceReplace)) ? (Fluid2DSourceModeEnum)m : eFluid2DSourceMax;
    };
    p.densitySourceMode = mode(_densitySourceMode);
    p.temperatureSourceMode = mode(_temperatureSourceMode);
    p.fuelSourceMode = mode(_fuelSourceMode);
    p.densitySourceScale = (float)std::max(0., value(_densitySourceScale, p.densitySourceScale));
    p.temperatureSourceScale = (float)std::max(0., value(_temperatureSourceScale, p.temperatureSourceScale));
    p.fuelSourceScale = (float)std::max(0., value(_fuelSourceScale, p.fuelSourceScale));
    p.ignitionTemperature = (float)value(_ignitionTemperature, p.ignitionTemperature);
    p.burnRate = (float)std::max(0., value(_burnRate, p.burnRate));
    p.flameLifetime = (float)std::max(0., value(_flameLifetime, p.flameLifetime));
    p.heatOutput = (float)value(_heatOutput, p.heatOutput);
    p.smokeOutput = (float)std::max(0., value(_smokeOutput, p.smokeOutput));
    p.expansion = (float)value(_expansion, p.expansion);
    p.forceScale = (float)value(_forceScale, p.forceScale);
    p.windStrength = (float)std::max(0., value(_windStrength, p.windStrength));
    {
        // Canonical units per frame to cells per frame, as the vector images are converted.
        int formatWidth = 0;
        int formatHeight = 0;
        double par = 1.;
        int width = 0;
        int height = 0;
        const double speed = std::max(0., value(_windSpeed, 0.));
        if ((speed > 0.) && getFormat(time, view, &formatWidth, &formatHeight, &par) && (formatWidth > 0) && (formatHeight > 0) && (par > 0.) && getDomainSize(time, view, &width, &height)) {
            const double angle = value(_windDirection, 0.) * M_PI / 180.;
            p.windX = (float)(speed * std::cos(angle) * (double)width / ((double)formatWidth * par));
            p.windY = (float)(speed * std::sin(angle) * (double)height / (double)formatHeight);
        }
    }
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
    planes->push_back(ImageLayerDesc(kFluid2DLayerFuel, std::vector<std::string>(1, "fuel")));
    planes->push_back(ImageLayerDesc(kFluid2DLayerFlame, std::vector<std::string>(1, "flame")));
}

std::string
Fluid2D::chosenLayer(const KnobLayerSelectWPtr& weak)
{
    const KnobLayerSelectPtr knob = weak.lock();
    const std::string layer = knob ? knob->getLayer() : std::string();

    return (layer == kNatronLayerSelectAll) ? std::string() : layer;
}

bool
Fluid2D::resolveVectorLayer(double time,
                            ViewIdx view,
                            int inputNb,
                            const std::string& name,
                            ImageLayerDesc* layer,
                            std::string* error)
{
    std::list<ImageLayerDesc> present;
    getPresentLayers(time, view, inputNb, &present);
    for (const ImageLayerDesc& candidate : present) {
        if (((candidate.getLayerID() == name) || (candidate.getUserFacingLabel() == name)) && (candidate.getNumComponents() >= 2)) {
            *layer = candidate;

            return true;
        }
    }
    const EffectInstancePtr input = getInput(inputNb);
    const NodePtr node = input ? input->getNode() : NodePtr();
    const std::string inputName = node ? node->getFullyQualifiedName() : getInputLabel(inputNb);
    *error = tr("%1 has no layer %2 of two channels or more").arg(QString::fromUtf8(inputName.c_str())).arg(QString::fromUtf8(name.c_str())).toStdString();

    return false;
}

bool
Fluid2D::getInputLayersRead(int inputNb,
                            double time,
                            ViewIdx view,
                            std::list<ImageLayerDesc>* layers)
{
    // The inputs are read as colour, besides the vector layers chosen of them; the produced
    // planes exist only on the output.
    layers->push_back(ImageLayerDesc::getRGBAComponents());
    std::vector<std::string> names;
    if (inputNb == kInputSource) {
        names.push_back(chosenLayer(_sourceVelocityLayer));
        names.push_back(chosenLayer(_forceLayer));
    } else if (inputNb == kInputCollision) {
        names.push_back(chosenLayer(_colliderVelocityLayer));
    }
    for (const std::string& name : names) {
        ImageLayerDesc layer;
        std::string error;
        if (!name.empty() && resolveVectorLayer(time, view, inputNb, name, &layer, &error) && (std::find(layers->begin(), layers->end(), layer) == layers->end())) {
            layers->push_back(layer);
        }
    }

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

// For each of targetCount equal cells over the first extent of sourceCount pixels, the pixels it
// overlaps and the fraction of the cell each covers, so a resample keeps the mean of what it
// covers.
std::vector<std::vector<AreaTap>>
areaTaps(int sourceCount,
         double extent,
         int targetCount)
{
    std::vector<std::vector<AreaTap>> taps((std::size_t)targetCount);
    const double size = extent / (double)targetCount;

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

// Resamples the extentX x extentY pixels at the origin of the sourceWidth x sourceHeight source,
// which may end part way through its last column or row, into width x height cells.
std::vector<float>
resampleArea(const std::vector<float>& source,
             int sourceWidth,
             int sourceHeight,
             double extentX,
             double extentY,
             int width,
             int height)
{
    if ((sourceWidth == width) && (sourceHeight == height) && (extentX == (double)sourceWidth) && (extentY == (double)sourceHeight)) {
        return source;
    }
    const std::vector<std::vector<AreaTap>> xTaps = areaTaps(sourceWidth, extentX, width);
    const std::vector<std::vector<AreaTap>> yTaps = areaTaps(sourceHeight, extentY, height);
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

LoopFrameSeries
Fluid2D::frameSeries(ViewIdx view) const
{
    LoopFrameSeries series;

    series.hash = simulationHash();
    series.contextKey = getCurrentRenderContextKey();
    series.view = view;

    return series;
}

U64
Fluid2D::simulationHash() const
{
    std::vector<std::pair<std::string, U64>> entries;

    for (const KnobIPtr& knob : getKnobs_mt_safe()) {
        if (!knob || !knob->isRenderHashed()) {
            continue;
        }
        const std::string name = knob->getName();
        // Where the frames are kept, and whether they are read, are not the simulation.
        if ((name == kFluid2DParamCacheFile) || (name == kFluid2DParamLoadFromCache)) {
            continue;
        }
        entries.push_back(std::make_pair(name, knob->getContentHash()));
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
    appendVectorRate(h);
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
    appendVectorRate(h);
    // The output reads the files of the latest bake.
    const bool loading = loadsBaked();
    h.appendBool(loading);
    if (loading) {
        h.appendU64(_bakeGeneration.load());
    }
}

void
Fluid2D::appendVectorRate(ContentHasher& h) const
{
    const KnobChoicePtr units = _vectorUnits.lock();
    const bool perSecond = units && (units->getValue() == (int)eFluid2DVectorUnitsPixelsPerSecond);
    h.appendBool(perSecond);
    if (perSecond) {
        h.appendDouble(getApp() ? getApp()->getProjectFrameRate() : 0.);
    }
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
Fluid2D::noteEdit()
{
    QMutexLocker l(&_editMutex);

    ++_editGeneration;
}

void
Fluid2D::onInputChanged(int /*inputNo*/)
{
    noteEdit();
}

void
Fluid2D::abortCooksStaleAfterEdit()
{
    noteEdit();
}

int
Fluid2D::simulationStart() const
{
    const KnobIntPtr startKnob = _startFrame.lock();

    return startKnob ? (int)startKnob->getValueAtTime(0.) : 1;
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

void
Fluid2D::refreshInputMessage(MessageTypeEnum type,
                             const std::string& message)
{
    QMutexLocker k(&_messageMutex);

    if (message.empty() && _inputPosted.empty()) {
        return;
    }
    refreshLoopMessage(getNode(), type, message, &_inputPosted);
}

void
Fluid2D::refreshBakeMessage(const std::string& message)
{
    QMutexLocker k(&_messageMutex);

    if (message.empty() && _bakePosted.empty()) {
        return;
    }
    refreshLoopMessage(getNode(), eMessageTypeWarning, message, &_bakePosted);
}

std::string
Fluid2D::bakedFramePath(int frame) const
{
    const KnobOutputFilePtr cacheFile = _cacheFile.lock();

    return bakedFramePath(cacheFile ? cacheFile->getValue() : std::string(), frame);
}

std::string
Fluid2D::bakedFramePath(const std::string& cacheFile,
                        int frame) const
{
    if (cacheFile.empty()) {
        return std::string();
    }
    std::vector<std::string> views;
    const AppInstancePtr app = getApp();
    if (app && app->getProject()) {
        views = app->getProject()->getProjectViewNames();
    }
    std::string path = SequenceParsing::generateFileNameFromPattern(cacheFile, views, frame, 0);
    if (app && app->getProject()) {
        app->getProject()->canonicalizePath(path);
    }

    return path;
}

Fluid2D::BakeSettings
Fluid2D::bakeSettings() const
{
    const KnobOutputFilePtr cacheFile = _cacheFile.lock();
    const KnobIntPtr bakeEnd = _bakeEnd.lock();
    BakeSettings settings;

    settings.cacheFile = cacheFile ? cacheFile->getValue() : std::string();
    settings.start = simulationStart();
    settings.end = bakeEnd ? (int)bakeEnd->getValue() : settings.start;

    return settings;
}

bool
Fluid2D::loadsBaked() const
{
    const KnobBoolPtr loadFromCache = _loadFromCache.lock();
    const KnobOutputFilePtr cacheFile = _cacheFile.lock();

    // A bake simulates the frames whatever the files hold.
    return !_baking.load() && loadFromCache && loadFromCache->getValue() && cacheFile && !cacheFile->getValue().empty();
}

bool
Fluid2D::loadBakedFrame(int frame,
                        int width,
                        int height,
                        ImagePtr* image,
                        Fluid2DGrid* grid)
{
    const std::string path = bakedFramePath(frame);

    if (path.empty() || !QFileInfo(QString::fromUtf8(path.c_str())).isFile()) {
        return false;
    }
    LoopFrameBake::FrameInfo info;
    std::string error;
    if (!LoopFrameBake::readFrameInfo(path, &info, &error)) {
        refreshBakeMessage(tr("Frame %1 could not be read from %2, so it is simulated: %3")
                               .arg(frame)
                               .arg(QString::fromUtf8(path.c_str()))
                               .arg(QString::fromUtf8(error.c_str()))
                               .toStdString());

        return false;
    }
    // Checked from the header, before the pixels are read.
    if (!info.hasHash || (info.hash != simulationHash())) {
        refreshBakeMessage(tr("The frames in %1 were baked under other settings than the current ones, so they are "
                              "not loaded and the frames are simulated. Bake again to update them.")
                               .arg(QString::fromUtf8(path.c_str()))
                               .toStdString());

        return false;
    }
    ImagePtr baked = LoopFrameBake::readFrame(path, ImageLayerDesc::getRGBAComponents(), &info, &error);
    if (!baked) {
        refreshBakeMessage(tr("Frame %1 could not be read from %2, so it is simulated: %3")
                               .arg(frame)
                               .arg(QString::fromUtf8(path.c_str()))
                               .arg(QString::fromUtf8(error.c_str()))
                               .toStdString());

        return false;
    }
    Fluid2DGrid unpacked;
    if (!fluid2DUnpack(*baked, &unpacked) || (unpacked.width != width) || (unpacked.height != height)) {
        refreshBakeMessage(tr("Frame %1 of %2 does not fit the simulation grid, so it is simulated.")
                               .arg(frame)
                               .arg(QString::fromUtf8(path.c_str()))
                               .toStdString());

        return false;
    }
    refreshBakeMessage(std::string());
    *image = baked;
    *grid = std::move(unpacked);

    return true;
}

bool
Fluid2D::bakeFrames(std::string* error)
{
    if (_baking.exchange(true)) {
        *error = tr("A bake of this node is running.").toStdString();

        return false;
    }
    _bakeCancelled = false;
    const bool ok = bakeSequence(bakeSettings(), error);
    _baking = false;
    onBakeFinished();

    return ok;
}

bool
Fluid2D::bakeSequence(const BakeSettings& settings,
                      std::string* error)
{
    const AppInstancePtr app = getApp();
    const NodePtr node = getNode();
    const int start = settings.start;
    const int end = settings.end;

    if (end < start) {
        *error = tr("Bake End (%1) is before Start Frame (%2).").arg(end).arg(start).toStdString();

        return false;
    }
    const std::string first = bakedFramePath(settings.cacheFile, start);
    if (first.empty()) {
        *error = tr("Cache File is empty.").toStdString();

        return false;
    }
    if (first == bakedFramePath(settings.cacheFile, start + 1)) {
        *error = tr("Cache File names every frame %1: put the frame number in it, as in smoke.####.exr.")
                     .arg(QString::fromUtf8(first.c_str()))
                     .toStdString();

        return false;
    }

    const AbortableRenderInfoPtr render = AbortableRenderInfo::create(true, 0);
    {
        QMutexLocker k(&_bakeMutex);
        _bakeRender = render;
    }
    struct RenderReset {
        QMutex* mutex;
        AbortableRenderInfoPtr* render;
        ~RenderReset()
        {
            QMutexLocker k(mutex);
            render->reset();
        }
    } renderReset { &_bakeMutex, &_bakeRender };
    if (_bakeCancelled.load()) {
        render->setAborted();
    }
    StepProgress progress(this, &_progressShown);
    progress.start(tr("Baking frames %1 to %2 to %3").arg(start).arg(end).arg(QString::fromUtf8(first.c_str())).toStdString());
    const std::function<bool()> cancelled = [this, render]() {
        return _bakeCancelled.load() || render->isAborted();
    };
    for (int frame = start; frame <= end; ++frame) {
        if (cancelled()) {
            *error = tr("The bake was cancelled before frame %1.").arg(frame).toStdString();

            return false;
        }
        // The hash of what this frame simulates from; an edit made meanwhile makes the frame stale.
        const U64 hash = simulationHash();
        Fluid2DGrid grid;
        RenderRoIRetCode code = eRenderRoIRetCodeFailed;
        {
            ParallelRenderArgsSetter frameArgs((double)frame,
                                               ViewIdx(0),
                                               true /*isRenderUserInteraction*/,
                                               false /*isSequential*/,
                                               render,
                                               node,
                                               0 /*textureIndex*/,
                                               app ? app->getTimeLine().get() : 0,
                                               NodePtr(),
                                               false /*isAnalysis*/,
                                               false /*draftMode*/,
                                               RenderStatsPtr());
            RectD window;
            bool isProjectFormat = false;
            if (getRegionOfDefinition_public(getRenderHash(), (double)frame, RenderScale::identity, ViewIdx(0), &window, &isProjectFormat) == eStatusFailed) {
                window.clear();
            }
            if (!window.isNull()) {
                FrameRequestMap request;
                if (EffectInstance::computeRequestPass((double)frame, ViewIdx(0), 0, window, node, request) != eStatusFailed) {
                    frameArgs.updateNodesRequest(request);
                }
            }
            code = simulatedFrame(frame, ViewIdx(0), true, &grid);
        }
        if ((code == eRenderRoIRetCodeAborted) || cancelled()) {
            *error = tr("The bake was cancelled at frame %1.").arg(frame).toStdString();

            return false;
        }
        if (simulationHash() != hash) {
            *error = tr("The settings were edited while frame %1 was simulated.").arg(frame).toStdString();

            return false;
        }
        if (code != eRenderRoIRetCodeOk) {
            *error = tr("Frame %1 did not simulate.").arg(frame).toStdString();

            return false;
        }
        const ImagePtr packed = fluid2DPack(grid);
        if (!packed) {
            *error = tr("Frame %1 is empty.").arg(frame).toStdString();

            return false;
        }
        const std::string path = bakedFramePath(settings.cacheFile, frame);
        QDir().mkpath(QFileInfo(QString::fromUtf8(path.c_str())).absolutePath());
        std::string writeError;
        if (!LoopFrameBake::writeFrame(path, *packed, packed->getBounds(), hash, cancelled, &writeError)) {
            *error = cancelled() ? tr("The bake was cancelled at frame %1.").arg(frame).toStdString()
                                 : tr("Frame %1 could not be written to %2: %3").arg(frame).arg(QString::fromUtf8(path.c_str())).arg(QString::fromUtf8(writeError.c_str())).toStdString();

            return false;
        }
        if (!progress.update((double)(frame - start + 1) / (double)(end - start + 1))) {
            _bakeCancelled = true;
            *error = tr("The bake was cancelled after frame %1.").arg(frame).toStdString();

            return false;
        }
    }

    return true;
} // Fluid2D::bakeSequence

bool
Fluid2D::startBake()
{
    if (_baking.exchange(true)) {
        return false;
    }
    waitForBake();
    _bakeCancelled = false;
    refreshBakeMessage(std::string());
    const NodeWPtr weakNode = getNode();
    const EffectInstanceWPtr weakSelf = shared_from_this();
    const BakeSettings settings = bakeSettings();
    std::lock_guard<std::mutex> l(_bakeThreadMutex);
    // Only weak references outlive the bake: deleting the node or closing the project cancels it
    // and waits for it. Should this thread still drop the last reference, ~Fluid2D detaches it,
    // so nothing here touches the effect after self is released.
    _bakeThread = std::thread([weakSelf, weakNode, settings]() mutable {
        EffectInstancePtr self = weakSelf.lock();
        Fluid2D* effect = dynamic_cast<Fluid2D*>(self.get());
        if (!effect) {
            return;
        }
        std::string error;
        const bool ok = effect->bakeSequence(settings, &error);
        const bool wasCancelled = effect->_bakeCancelled.load();
        appPTR->getAppTLS()->cleanupTLSForThread();
        effect->_baking = false;
        if (qApp) {
            QMetaObject::invokeMethod(qApp, [weakNode, ok, wasCancelled, error]() {
                NodePtr node = weakNode.lock();
                Fluid2D* effect = node ? dynamic_cast<Fluid2D*>(node->getEffectInstance().get()) : 0;
                if (!effect) {
                    return;
                }
                effect->onBakeFinished();
                if (!ok && !wasCancelled) {
                    QMutexLocker k(&effect->_messageMutex);
                    refreshLoopMessage(effect->getNode(), eMessageTypeError, error, &effect->_bakePosted);
                } }, Qt::QueuedConnection);
        }
        self.reset();
    });

    return true;
}

void
Fluid2D::cancelBake()
{
    _bakeCancelled = true;
    QMutexLocker k(&_bakeMutex);
    if (_bakeRender) {
        _bakeRender->setAborted();
    }
}

void
Fluid2D::waitForBake()
{
    std::lock_guard<std::mutex> l(_bakeThreadMutex);

    if (!_bakeThread.joinable() || (_bakeThread.get_id() == std::this_thread::get_id())) {
        return;
    }
    _bakeThread.join();
}

void
Fluid2D::quitBackgroundWork(bool blocking)
{
    if (_baking.load()) {
        cancelBake();
    }
    if (blocking) {
        waitForBake();
    }
}

void
Fluid2D::onBakeFinished()
{
    ++_bakeGeneration;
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
    auto channelOf = [&](const KnobChoiceWPtr& weak, int fallback) {
        const KnobChoicePtr knob = weak.lock();

        return knob ? (int)knob->getValueAtTime(time, 0, view) : fallback;
    };
    const int densityChannel = channelOf(_densityChannel, (int)eFluid2DChannelAlpha);
    const int temperatureChannel = channelOf(_temperatureChannel, (int)eFluid2DChannelAlpha);
    const int fuelChannel = channelOf(_fuelChannel, (int)eFluid2DChannelNone);
    const std::string sourceVelocityName = chosenLayer(_sourceVelocityLayer);
    const std::string forceName = chosenLayer(_forceLayer);
    const std::string colliderName = chosenLayer(_colliderVelocityLayer);
    const KnobDoublePtr sourceVelocityScaleKnob = _sourceVelocityScale.lock();
    const double sourceVelocityScale = sourceVelocityScaleKnob ? sourceVelocityScaleKnob->getValueAtTime(time, 0, view) : 1.;
    auto sourceScaleOf = [&](const KnobDoubleWPtr& weak) {
        const KnobDoublePtr knob = weak.lock();

        return (float)std::max(0., knob ? knob->getValueAtTime(time, 0, view) : 1.);
    };
    // Each substep integrates its share of the frame, so frames are the only time unit to meet.
    double perFrame = 1.;
    if (channelOf(_vectorUnits, (int)eFluid2DVectorUnitsPixelsPerFrame) == (int)eFluid2DVectorUnitsPixelsPerSecond) {
        const double fps = getApp() ? getApp()->getProjectFrameRate() : 0.;
        perFrame = (fps > 0.) ? 1. / fps : 1.;
    }
    // At full resolution over the whole format, whatever the render asks of this node.
    const RectD domain(0., 0., formatWidth * par, formatHeight);
    const NodeMetadataConstPtr metadata = getRenderMetadata(time, view);
    std::string error;

    for (int inputNb = 0; inputNb < getNInputs(); ++inputNb) {
        const EffectInstancePtr input = getInput(inputNb);
        if (!input) {
            continue;
        }
        if ((inputNb == kInputSource) && (densityChannel == eFluid2DChannelNone) && (temperatureChannel == eFluid2DChannelNone) && (fuelChannel == eFluid2DChannelNone)
            && sourceVelocityName.empty() && forceName.empty()) {
            continue;
        }
        if (aborted()) {
            return eRenderRoIRetCodeAborted;
        }
        ImageLayerDesc sourceVelocityLayer;
        ImageLayerDesc forceLayer;
        ImageLayerDesc colliderLayer;
        std::list<ImageLayerDesc> requested(1, ImageLayerDesc::getRGBAComponents());
        auto request = [&](const std::string& name, ImageLayerDesc* layer) {
            if (name.empty()) {
                return true;
            }
            if (!resolveVectorLayer(time, view, inputNb, name, layer, &error)) {
                return false;
            }
            if (std::find(requested.begin(), requested.end(), *layer) == requested.end()) {
                requested.push_back(*layer);
            }

            return true;
        };
        if (inputNb == kInputSource) {
            if (!request(sourceVelocityName, &sourceVelocityLayer) || !request(forceName, &forceLayer)) {
                break;
            }
        } else if (inputNb == kInputCollision) {
            if (!request(colliderName, &colliderLayer)) {
                break;
            }
        }
        const double inputPar = (metadata && (metadata->getPixelAspectRatio(inputNb) > 0.)) ? metadata->getPixelAspectRatio(inputNb) : par;
        const RectI window = domain.toPixelEnclosing(RenderScale::identity, inputPar);
        if (window.isNull()) {
            continue;
        }
        // The window rounds out to whole input pixels; the grid spans the domain's exact extent
        // in them, from the window's origin, as the domain starts at 0.
        const double exactWidth = domain.width() / inputPar;
        const double extentX = (std::fabs(exactWidth - (double)window.width()) < 1e-6) ? (double)window.width() : exactWidth;
        const double extentY = (double)window.height();
        auto inGrid = [&](const ImagePtr& src, int channel) {
            return resampleArea(windowPlane(src, window, channel), window.width(), window.height(), extentX, extentY, width, height);
        };
        // The input's full-resolution pixels per frame to cells per frame.
        const float toCellsX = (float)(inputPar * width / (formatWidth * par));
        const float toCellsY = (float)height / (float)formatHeight;
        auto vectorsInGrid = [&](const ImagePtr& src, double scale, std::vector<float>* x, std::vector<float>* y) {
            *x = inGrid(src, eFluid2DChannelRed);
            *y = inGrid(src, eFluid2DChannelGreen);
            scaleValues(x, (float)(scale * toCellsX));
            scaleValues(y, (float)(scale * toCellsY));
        };
        std::map<ImageLayerDesc, ImagePtr> images;
        {
            InputContextArgs context(this, input, inputNb, time, view);
            RenderRoIArgs args(time,
                               RenderScale::identity,
                               0,
                               view,
                               byPassCache,
                               window,
                               RectD(),
                               requested,
                               eImageBitDepthFloat,
                               false,
                               this,
                               eStorageModeRAM,
                               time);
            const RenderRoIRetCode code = renderInputOrTakeFromStore(input, inputNb, &args, &images, this, &context);
            if (code != eRenderRoIRetCodeOk) {
                return code;
            }
        }
        auto imageOf = [&images](const ImageLayerDesc& layer) {
            for (const std::pair<const ImageLayerDesc, ImagePtr>& image : images) {
                if (layer.isColorLayer() ? image.first.isColorLayer() : (image.first.getLayerID() == layer.getLayerID())) {
                    return image.second;
                }
            }

            return ImagePtr();
        };
        const ImagePtr src = imageOf(ImageLayerDesc::getRGBAComponents());
        if (inputNb == kInputSource) {
            if (densityChannel != eFluid2DChannelNone) {
                planes->density = inGrid(src, densityChannel);
            }
            if (temperatureChannel != eFluid2DChannelNone) {
                planes->temperature = inGrid(src, temperatureChannel);
            }
            if (fuelChannel != eFluid2DChannelNone) {
                planes->fuel = inGrid(src, fuelChannel);
            }
            if (!sourceVelocityName.empty()) {
                // The fluid takes on the source's motion where the source adds anything, as much as
                // the Source Scale knobs let it add.
                planes->sourceWeight.assign((std::size_t)width * (std::size_t)height, 0.f);
                const std::pair<const std::vector<float>*, float> fields[] = {
                    { &planes->density, sourceScaleOf(_densitySourceScale) },
                    { &planes->temperature, sourceScaleOf(_temperatureSourceScale) },
                    { &planes->fuel, sourceScaleOf(_fuelSourceScale) },
                };
                for (const std::pair<const std::vector<float>*, float>& field : fields) {
                    if (field.second <= 0.f) {
                        continue;
                    }
                    for (std::size_t k = 0; k < field.first->size(); ++k) {
                        planes->sourceWeight[k] = std::max(planes->sourceWeight[k], field.second * (*field.first)[k]);
                    }
                }
                vectorsInGrid(imageOf(sourceVelocityLayer), sourceVelocityScale * perFrame, &planes->sourceVelocityX, &planes->sourceVelocityY);
            }
            if (!forceName.empty()) {
                vectorsInGrid(imageOf(forceLayer), perFrame * perFrame, &planes->forceX, &planes->forceY);
            }
        } else if (inputNb == kInputVelocity) {
            vectorsInGrid(src, perFrame, &planes->velocityX, &planes->velocityY);
        } else if (inputNb == kInputCollision) {
            planes->collision = inGrid(src, eFluid2DChannelAlpha);
            if (!colliderName.empty()) {
                vectorsInGrid(imageOf(colliderLayer), perFrame, &planes->colliderX, &planes->colliderY);
            }
        }
    }
    if (!error.empty()) {
        refreshInputMessage(eMessageTypeError, error);

        return eRenderRoIRetCodeFailed;
    }
    QStringList notes;
    if (!getInput(kInputSource)) {
        if (!sourceVelocityName.empty()) {
            notes << tr("Source Velocity Layer is ignored: it needs a Source image to read the layer from.");
        }
        if (!forceName.empty()) {
            notes << tr("Force Layer is ignored: it needs a Source image to read the layer from.");
        }
    }
    if (!colliderName.empty() && !getInput(kInputCollision)) {
        notes << tr("Collider Velocity Layer is ignored: it needs a Collision image whose alpha says where the colliders are.");
    }
    refreshInputMessage(eMessageTypeInfo, notes.join(QLatin1Char('\n')).toStdString());

    return eRenderRoIRetCodeOk;
} // Fluid2D::pullInputs

EffectInstance::RenderRoIRetCode
Fluid2D::simulatedFrame(int frame,
                        ViewIdx view,
                        bool byPassCache,
                        Fluid2DGrid* grid)
{
    *grid = Fluid2DGrid();
    U64 generation = 0;
    {
        QMutexLocker l(&_editMutex);
        generation = _editGeneration;
    }
    const int start = simulationStart();
    int width = 0;
    int height = 0;
    // One size for the whole series: every frame steps the same grid.
    if (!getDomainSize((double)start, view, &width, &height)) {
        return eRenderRoIRetCodeFailed;
    }
    if (frame < start) {
        *grid = Fluid2DGrid(width, height);

        return eRenderRoIRetCodeOk;
    }

    // Taken once, and checked again before each frame is stored: an edit made while the frames
    // step must not leave a frame of the new settings under the old generation. The hash alone
    // misses an edit undone before the check; the edit count does not.
    const LoopFrameSeries key = frameSeries(view);
    const auto storeIfCurrent = [this, &key, generation, start](int at, const ImagePtr& image) {
        if (simulationHash() != key.hash) {
            return false;
        }
        QMutexLocker l(&_editMutex);
        if (_editGeneration != generation) {
            return false;
        }
        _frameCache->insert(key, start, at, image);

        return true;
    };
    refreshSolverWarning(key.hash, std::string());
    _frameCache->purgeOtherGenerations(key.hash);
    ImagePtr stored = _frameCache->lookup(key, frame);
    if (stored) {
        return fluid2DUnpack(*stored, grid) ? eRenderRoIRetCodeOk : eRenderRoIRetCodeFailed;
    }

    std::shared_ptr<Series> series;
    {
        QMutexLocker k(&_seriesMutex);
        // Copies are only taken under _seriesMutex, so one only this list holds is stepped by no
        // render and none can start stepping it while this runs.
        _series.erase(std::remove_if(_series.begin(), _series.end(), [&key](const std::shared_ptr<Series>& s) { return !(s->key == key) && (s.use_count() == 1); }), _series.end());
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
    // A bake steps view 0 under no render context, so its files stand for that series alone.
    const bool loading = loadsBaked();
    const bool fromFiles = loading && (key.contextKey == 0) && (view.value() == 0);
    const std::string notLoaded = tr("Load From Cache reads the baked frames into renders of the first view outside any loop or "
                                     "other render context only; this render is not one, so its frames are simulated.")
                                      .toStdString();
    if (fromFiles) {
        QMutexLocker m(&_messageMutex);
        if (_bakePosted == notLoaded) {
            refreshLoopMessage(getNode(), eMessageTypeWarning, std::string(), &_bakePosted);
        }
    } else if (loading) {
        refreshBakeMessage(notLoaded);
    }
    if (fromFiles) {
        ImagePtr baked;
        if (loadBakedFrame(frame, width, height, &baked, grid)) {
            if (!storeIfCurrent(frame, baked)) {
                *grid = Fluid2DGrid();

                return aborted() ? eRenderRoIRetCodeAborted : eRenderRoIRetCodeFailed;
            }

            return eRenderRoIRetCodeOk;
        }
        *grid = Fluid2DGrid();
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
    if (fromFiles) {
        // A later frame baked than any in RAM: the frames past the bake follow from it.
        for (int j = frame - 1; j >= from; --j) {
            ImagePtr baked;
            Fluid2DGrid bakedState;
            if (loadBakedFrame(j, width, height, &baked, &bakedState)) {
                if (!storeIfCurrent(j, baked)) {
                    return aborted() ? eRenderRoIRetCodeAborted : eRenderRoIRetCodeFailed;
                }
                state = std::move(bakedState);
                from = j + 1;
                break;
            }
        }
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
                                 tr("The pressure solve stopped at Max V Cycles before reaching Tolerance at frame %1 (residual %2); "
                                    "the fluid is a little compressible there. Raise Max V Cycles or Tolerance.")
                                     .arg(j)
                                     .arg((double)pressure.residual)
                                     .toStdString());
        }
        if (!storeIfCurrent(j, fluid2DPack(state))) {
            return aborted() ? eRenderRoIRetCodeAborted : eRenderRoIRetCodeFailed;
        }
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
                } else if (layer == kFluid2DLayerFuel) {
                    sources[c] = ((c == 0) && !grid.fuel.empty()) ? grid.fuel.data() : nullptr;
                } else if (layer == kFluid2DLayerFlame) {
                    sources[c] = ((c == 0) && !grid.flame.empty()) ? grid.flame.data() : nullptr;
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
