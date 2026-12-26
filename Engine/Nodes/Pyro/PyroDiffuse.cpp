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

#include "Engine/Nodes/Pyro/PyroDiffuse.h"

#include <memory>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

#include "Engine/AppManager.h"
#include "Engine/Geo/Pyro/PyroSource.h"
#include "Engine/Geo/Pyro/PyroStep.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Geometry/GeoNodeKnobUtils.h"

#ifdef NATRON_HAVE_GPU
#include "Engine/GpuContext.h"
#endif

NATRON_NAMESPACE_ENTER

namespace {

constexpr int kDefaultRowCount = 1;
constexpr double kDefaultRate = 0.;

std::string
rowDefaultField(int block)
{
    return (block == 1) ? std::string(kPyroTemperatureField) : std::string();
}

#ifdef NATRON_HAVE_GPU
// Every node's cache, so a lost or torn-down runtime gets its buffers back before it goes.
struct CacheRegistry {
    std::mutex mutex;
    std::vector<std::weak_ptr<PyroDiffuseCache>> all;
};

CacheRegistry&
cacheRegistry()
{
    static CacheRegistry* registry = new CacheRegistry;

    return *registry;
}

std::vector<std::shared_ptr<PyroDiffuseCache>>
liveCaches()
{
    CacheRegistry& registry = cacheRegistry();
    std::lock_guard<std::mutex> lock(registry.mutex);
    std::vector<std::shared_ptr<PyroDiffuseCache>> live;
    std::vector<std::weak_ptr<PyroDiffuseCache>> kept;
    for (const std::weak_ptr<PyroDiffuseCache>& weak : registry.all) {
        if (std::shared_ptr<PyroDiffuseCache> cache = weak.lock()) {
            live.push_back(cache);
            kept.push_back(weak);
        }
    }
    registry.all.swap(kept);

    return live;
}

void
registerCache(const std::shared_ptr<PyroDiffuseCache>& cache)
{
    static std::once_flag registered;
    std::call_once(registered, []() {
        // A loss releaser must not wait: a cache a solve is using now is released by a later
        // recovery attempt, which cannot succeed before that solve drops its runtime hold.
        GpuContext::addLossReleaser([]() {
            for (const std::shared_ptr<PyroDiffuseCache>& cache : liveCaches()) {
                (void)cache->releaseGpuIfIdle();
            }
        });
        GpuContext::addTeardownWaiter([](const gpu::GpuRuntime& /*runtime*/) {
            for (const std::shared_ptr<PyroDiffuseCache>& cache : liveCaches()) {
                cache->releaseGpu();
            }

            return true;
        });
    });
    CacheRegistry& registry = cacheRegistry();
    std::lock_guard<std::mutex> lock(registry.mutex);
    registry.all.push_back(cache);
}
#endif // NATRON_HAVE_GPU

} // anonymous namespace

PyroDiffuse::PyroDiffuse(NodePtr node)
    : PyroMicrosolverNode(node)
    , _rows(rowSpec())
    , _cache(std::make_shared<PyroDiffuseCache>())
{
#ifdef NATRON_HAVE_GPU
    registerCache(_cache);
#endif
}

PyroDiffuse::~PyroDiffuse()
{
#ifdef NATRON_HAVE_GPU
    _cache->releaseGpu();
#endif
}

const NodeSpec*
PyroDiffuse::nodeSpec() const
{
    return staticNodeSpec<kNodeSpec>();
}

RepeatedBlockSpec
PyroDiffuse::rowSpec()
{
    RepeatedBlockSpec spec;
    spec.countName = kPyroDiffuseParamFieldsToDiffuse;
    spec.countLabel = tr("Fields To Diffuse").toStdString();
    spec.countHint = tr("How many fields this node diffuses, each at its own rate.").toStdString();
    spec.countDefault = kDefaultRowCount;
    spec.countMinimum = 0;
    spec.countMaximum = 64;
    spec.groupStem = kPyroDiffuseFieldGroup;
    spec.groupLabel = tr("Diffuse").toStdString();
    spec.groupLabelShowsIndex = true;
    spec.knobNamesCarryGroup = true;

    RepeatedKnobSpec field;
    field.type = RepeatedKnobSpec::Type::String;
    field.stem = kPyroDiffuseFieldName;
    field.label = tr("Field").toStdString();
    field.hint = tr("The scalar or vector field to diffuse; a vector field diffuses each component. Several names, "
                    "separated by spaces, diffuse each of them at the row's rate. A field the solve does not hold is left "
                    "alone, never created, and named in the PyroSolver's message. An empty name skips the row.")
                     .toStdString();
    field.animates = false;
    field.configure = [](const KnobIPtr& knob, int block) {
        if (const KnobStringPtr k = std::dynamic_pointer_cast<KnobString>(knob)) {
            k->setDefaultValue(rowDefaultField(block));
        }
    };
    spec.knobs.push_back(field);

    RepeatedKnobSpec rate;
    rate.type = RepeatedKnobSpec::Type::Double;
    rate.stem = kPyroDiffuseFieldRate;
    rate.label = tr("Rate").toStdString();
    rate.hint = tr("How fast the field spreads to neighbouring voxels, in world units squared per second. Over a second, "
                   "a rate of k spreads a point of the field by a standard deviation of the square root of 2 k along each "
                   "axis, so blurring by s world units per second takes a rate of s squared over 2. 0 leaves the field "
                   "where the smoke carries it.")
                    .toStdString();
    rate.defaults = { kDefaultRate };
    rate.minimum = 0.;
    rate.displayMinimum = 0.;
    rate.displayMaximum = 1.;
    spec.knobs.push_back(rate);

    return spec;
} // PyroDiffuse::rowSpec

void
PyroDiffuse::initializeKnobs()
{
    const PyroDiffuseSettings defaults;
    const KnobPagePtr page = createKnob<KnobPage>(tr("Controls").toStdString());

    (void)_rows.create(this, page);

    KnobDoublePtr tolerance = geoAddDoubleKnob(this, page, tr("Tolerance").toStdString(), kPyroDiffuseParamTolerance,
                                               tr("How closely each diffusion solve converges, relative to the largest value "
                                                  "solved for. Smaller is more exact and slower.")
                                                   .toStdString(),
                                               defaults.tolerance, 0., 1e-3);
    // The solve refuses a tolerance of 0, so the knob cannot reach it.
    tolerance->setMinimum(1e-12);
    _tolerance = tolerance;

    KnobIntPtr iterations = AppManager::createKnob<KnobInt>(this, tr("Max Iterations").toStdString());
    iterations->setName(kPyroDiffuseParamMaxIterations);
    iterations->setHintToolTip(tr("The most iterations each diffusion solve runs before it stops, converged or not.").toStdString());
    iterations->setDefaultValue(defaults.maxIterations);
    iterations->setMinimum(1);
    iterations->setDisplayMinimum(1);
    iterations->setDisplayMaximum(200);
    iterations->setAnimationEnabled(false);
    page->addKnob(iterations);
    _maxIterations = iterations;
    addStencilFieldKnob(page, tr("the diffusion").toStdString());
} // PyroDiffuse::initializeKnobs

PyroDiffuseSettings
PyroDiffuse::readSettings(double time,
                          ViewIdx view) const
{
    PyroDiffuseSettings s;
    const int rows = _rows.getBlockCount();
    for (int block = 1; block <= rows; ++block) {
        const KnobStringPtr name = _rows.getKnob<KnobString>(block, kPyroDiffuseFieldName);
        const std::vector<std::string> names = pyroSplitNames(name ? name->getValueAtTime(time, 0, view) : std::string());
        if (names.empty()) {
            continue;
        }
        PyroDiffuseField f;
        if (const KnobDoublePtr rate = _rows.getKnob<KnobDouble>(block, kPyroDiffuseFieldRate)) {
            f.rate = rate->getValueAtTime(time, 0, view);
        }
        if (f.rate == 0.) {
            continue;
        }
        for (const std::string& n : names) {
            f.name = n;
            s.fields.push_back(f);
        }
    }
    s.tolerance = geoKnobValueAt<double>(_tolerance, s.tolerance, time, view);
    s.maxIterations = geoKnobValueAt<int>(_maxIterations, s.maxIterations, time, view);
    s.stencil = readStencilSettings(time, view);

    return s;
}

PyroMicrosolverStepConstPtr
PyroDiffuse::makeStep(double substepTime,
                      ViewIdx view,
                      const PyroMicrosolverInputs& /*inputs*/) const
{
    PyroDiffuseSettings settings = readSettings(substepTime, view);
    if (settings.fields.empty()) {
        return PyroMicrosolverStepConstPtr();
    }

    return std::make_shared<PyroDiffuseStep>(std::move(settings), _cache);
}

bool
PyroDiffuse::knobChanged(KnobI* k,
                         ValueChangedReasonEnum /*reason*/,
                         ViewSpec /*view*/,
                         double /*time*/,
                         bool /*originatedFromMainThread*/)
{
    return _rows.onKnobChanged(k);
}

void
PyroDiffuse::onKnobsAboutToBeLoaded(const Serialization::NodeSerializationPtr& serialization)
{
    _rows.onKnobsAboutToBeLoaded(serialization);
}

void
PyroDiffuse::onKnobsLoaded()
{
    _rows.onKnobsLoaded();
}

NATRON_NAMESPACE_EXIT
