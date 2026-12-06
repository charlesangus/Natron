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

#include "PopCollide.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <exception>
#include <future>
#include <initializer_list>
#include <limits>
#include <map>
#include <span>
#include <string>
#include <tuple>
#include <variant>
#include <vector>

#include <QtCore/QString>

#include "Engine/AppInstance.h"
#include "Engine/AppManager.h"
#include "Engine/ChoiceOption.h"
#include "Engine/ContentHasher.h"
#include "Engine/Geo/NanoVdbUpload.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Geometry/GeoNodeKnobUtils.h"
#include "Engine/Nodes/Loop/LoopBlock.h"
#include "Engine/Nodes/Particles/ParticleSolverEnd.h"
#include "Engine/ParallelRenderArgs.h"
#include "Engine/RenderContext.h"

#ifdef NATRON_HAVE_GPU
#include "Engine/Gpu/GpuBuffer.h"
#include "Engine/Gpu/GpuKernelRegistry.h"
#include "Engine/Gpu/GpuRecord.h"
#endif

NATRON_NAMESPACE_ENTER

namespace {
// Built fields kept: the two frames a substep reads and the next one.
constexpr std::size_t kMaxCachedFields = 3;
// Built velocities kept: one for each of the two frames a substep reads, and the next pair.
constexpr std::size_t kMaxCachedVelocities = 4;
// A voxel this many times the particle spacing blurs the collider the particles see.
constexpr double kCoarseVoxelRatio = 4.;

template <typename T>
T
valueAt(const std::weak_ptr<Knob<T>>& knob,
        T fallback,
        double time,
        ViewSpec view,
        int dimension = 0)
{
    if (const std::shared_ptr<Knob<T>> locked = knob.lock()) {
        return locked->getValueAtTime(time, dimension, view);
    }

    return fallback;
}

// The substep's length in frames and its index, from the loop's context; outside a particle
// solver a step is a frame, ending at the time rendered.
void
readLoop(const RenderContextPtr& context,
         double* frames,
         std::int64_t* substep)
{
    *frames = 1.;
    *substep = 0;
    if (!context) {
        return;
    }
    if (const RenderContextValue* value = context->find(RenderContextName::loop("dt"))) {
        if (const double* dt = std::get_if<double>(value)) {
            *frames = *dt;
        }
    }
    if (const RenderContextValue* value = context->find(RenderContextName::loop("substep"))) {
        if (const std::int64_t* index = std::get_if<std::int64_t>(value)) {
            *substep = *index;
        }
    }
}

std::string
formatLength(double value)
{
    char buffer[64];
    std::snprintf(buffer, sizeof(buffer), "%.4g", value);

    return buffer;
}

struct FieldBuild {
    std::shared_ptr<const GeoSdfField> field;
    std::string info;
    std::string error;
    bool aborted = false;
};

struct VelocityBuild {
    std::shared_ptr<const GeoSdfVelocity> velocity;
    std::string error;
    bool aborted = false;
};

// Values by key, each built once however many renders ask for it at a time, the least recently
// used dropped past capacity. A failed or aborted build is not kept.
template <typename Key, typename Value>
class OnceCache {
public:
    explicit OnceCache(std::size_t capacity)
        : _capacity(capacity)
    {
    }

    template <typename Build>
    Value get(const Key& key,
              const Build& build,
              const std::function<bool()>& aborted)
    {
        for (;;) {
            std::shared_future<Value> future;
            std::promise<Value> promise;
            std::uint64_t serial = 0;
            {
                std::lock_guard<std::mutex> lock(_mutex);
                const auto found = _entries.find(key);
                if (found != _entries.end()) {
                    found->second.lastUse = ++_clock;
                    future = found->second.value;
                } else {
                    future = promise.get_future().share();
                    serial = ++_clock;
                    _entries[key] = Entry { future, serial, serial };
                    evict();
                }
            }
            if (serial != 0) {
                Value value;
                try {
                    value = build();
                } catch (const std::exception& e) {
                    value.error = e.what();
                }
                if (value.aborted || !value.error.empty()) {
                    std::lock_guard<std::mutex> lock(_mutex);
                    const auto found = _entries.find(key);
                    if ((found != _entries.end()) && (found->second.serial == serial)) {
                        _entries.erase(found);
                    }
                }
                promise.set_value(value);

                return value;
            }
            Value value = future.get();
            // Another render's abort stopped the build this one waited for.
            if (value.aborted && !(aborted && aborted())) {
                continue;
            }

            return value;
        }
    }

private:
    struct Entry {
        std::shared_future<Value> value;
        std::uint64_t serial = 0;
        std::uint64_t lastUse = 0;
    };

    void evict()
    {
        while (_entries.size() > _capacity) {
            auto oldest = _entries.begin();
            for (auto it = _entries.begin(); it != _entries.end(); ++it) {
                if (it->second.lastUse < oldest->second.lastUse) {
                    oldest = it;
                }
            }
            _entries.erase(oldest);
        }
    }

    const std::size_t _capacity;
    std::mutex _mutex;
    std::map<Key, Entry> _entries;
    std::uint64_t _clock = 0;
};

typedef std::tuple<std::uint64_t, double> FieldKey;
typedef std::tuple<std::uint64_t, std::uint64_t, double, double> VelocityKey;

} // anonymous namespace

struct PopCollide::BuildCaches {
    OnceCache<FieldKey, FieldBuild> fields { kMaxCachedFields };
    OnceCache<VelocityKey, VelocityBuild> velocities { kMaxCachedVelocities };
};

PopCollide::PopCollide(NodePtr node)
    : NativeEffectBase(node)
    , _caches(new BuildCaches)
{
}

PopCollide::~PopCollide()
{
}

const NodeSpec*
PopCollide::nodeSpec() const
{
    return staticNodeSpec<kNodeSpec>();
}

void
PopCollide::initializeKnobs()
{
    KnobPagePtr page = createKnob<KnobPage>(tr("Controls").toStdString());

    KnobChoicePtr response = createKnob<KnobChoice>(tr("Response").toStdString());
    response->setName(kPopCollideParamResponse);
    response->setHintToolTip(tr("What a particle does when it hits the collider.").toStdString());
    {
        std::vector<ChoiceOption> options;
        options.push_back(ChoiceOption("bounce", tr("Bounce").toStdString(),
                                       tr("Bounces off the surface, keeping Restitution of the speed it hit it with.").toStdString()));
        options.push_back(ChoiceOption("slide", tr("Slide").toStdString(),
                                       tr("Stays on the surface and slides along it.").toStdString()));
        options.push_back(ChoiceOption("stick", tr("Stick").toStdString(),
                                       tr("Sets stuck and moves with the surface from then on, until stuck is set back to 0.").toStdString()));
        options.push_back(ChoiceOption("kill", tr("Kill").toStdString(),
                                       tr("Sets dead: the solver removes the particle at the end of the substep.").toStdString()));
        response->populateChoices(options);
    }
    response->setDefaultValue((int)eGeoSdfCollideResponseBounce);
    response->setAnimationEnabled(false);
    page->addKnob(response);
    _response = response;

    KnobDoublePtr restitution = createKnob<KnobDouble>(tr("Restitution").toStdString());
    restitution->setName(kPopCollideParamRestitution);
    restitution->setHintToolTip(tr("The share of the speed into the surface a bouncing particle keeps, away from it: 1 "
                                   "bounces back as high, 0 does not bounce.")
                                    .toStdString());
    restitution->setDefaultValue(0.5);
    restitution->setMinimum(0.);
    restitution->setDisplayMinimum(0.);
    restitution->setDisplayMaximum(1.);
    page->addKnob(restitution);
    _restitution = restitution;

    KnobDoublePtr friction = createKnob<KnobDouble>(tr("Friction").toStdString());
    friction->setName(kPopCollideParamFriction);
    friction->setHintToolTip(tr("How much a hit slows a particle along the surface, relative to the surface: each "
                                "hit takes away Friction times the speed it takes away into the surface. 0 keeps the "
                                "speed along the surface; a particle resting on the surface under gravity stops "
                                "sooner the higher it is, however many substeps the solver takes. Values above 1 are "
                                "allowed.")
                                 .toStdString());
    friction->setDefaultValue(0.);
    friction->setMinimum(0.);
    friction->setDisplayMinimum(0.);
    friction->setDisplayMaximum(1.);
    page->addKnob(friction);
    _friction = friction;

    KnobDoublePtr voxelSize = createKnob<KnobDouble>(tr("Voxel Size").toStdString());
    voxelSize->setName(kPopCollideParamVoxelSize);
    voxelSize->setHintToolTip(tr("The size of the voxels of the distance field the Collision Geometry's polygons become. "
                                 "Smaller follows the surface more closely and costs more memory. A distance VDB on "
                                 "the input keeps its own voxels.")
                                  .toStdString());
    voxelSize->setDefaultValue(0.05);
    voxelSize->setMinimum(1e-5);
    voxelSize->setDisplayMinimum(0.001);
    voxelSize->setDisplayMaximum(1.);
    voxelSize->setAnimationEnabled(false);
    page->addKnob(voxelSize);
    _voxelSize = voxelSize;

    KnobBoolPtr groundPlane = AppManager::createKnob<KnobBool>(this, tr("Ground Plane").toStdString());
    groundPlane->setName(kPopCollideParamGroundPlane);
    groundPlane->setHintToolTip(tr("Also collides with an infinite plane through Ground Position, facing Ground Normal. "
                                   "It works without any Collision Geometry.")
                                    .toStdString());
    groundPlane->setDefaultValue(false);
    groundPlane->setAnimationEnabled(false);
    page->addKnob(groundPlane);
    _groundPlane = groundPlane;

    KnobDoublePtr groundPosition = createKnob<KnobDouble>(tr("Ground Position").toStdString(), 3);
    groundPosition->setName(kPopCollideParamGroundPosition);
    groundPosition->setHintToolTip(tr("A point on the ground plane.").toStdString());
    for (int i = 0; i < 3; ++i) {
        groundPosition->setDefaultValue(0., i);
        groundPosition->setDisplayMinimum(-10., i);
        groundPosition->setDisplayMaximum(10., i);
    }
    page->addKnob(groundPosition);
    _groundPosition = groundPosition;

    KnobDoublePtr groundNormal = createKnob<KnobDouble>(tr("Ground Normal").toStdString(), 3);
    groundNormal->setName(kPopCollideParamGroundNormal);
    groundNormal->setHintToolTip(tr("The direction the ground plane faces: particles stay on this side of it.").toStdString());
    groundNormal->setDefaultValue(0., 0);
    groundNormal->setDefaultValue(1., 1);
    groundNormal->setDefaultValue(0., 2);
    for (int i = 0; i < 3; ++i) {
        groundNormal->setDisplayMinimum(-1., i);
        groundNormal->setDisplayMaximum(1., i);
    }
    page->addKnob(groundNormal);
    _groundNormal = groundNormal;
} // PopCollide::initializeKnobs

void
PopCollide::updateVisibility()
{
    const KnobChoicePtr response = _response.lock();
    const KnobBoolPtr groundPlane = _groundPlane.lock();
    if (!response || !groundPlane) {
        return;
    }
    const int r = response->getValue();
    const bool ground = groundPlane->getValue();

    if (const KnobDoublePtr restitution = _restitution.lock()) {
        restitution->setSecret(r != eGeoSdfCollideResponseBounce);
    }
    if (const KnobDoublePtr friction = _friction.lock()) {
        friction->setSecret((r != eGeoSdfCollideResponseBounce) && (r != eGeoSdfCollideResponseSlide));
    }
    if (const KnobDoublePtr groundPosition = _groundPosition.lock()) {
        groundPosition->setSecret(!ground);
    }
    if (const KnobDoublePtr groundNormal = _groundNormal.lock()) {
        groundNormal->setSecret(!ground);
    }
}

void
PopCollide::onKnobsLoaded()
{
    updateVisibility();
}

bool
PopCollide::knobChanged(KnobI* k,
                        ValueChangedReasonEnum /*reason*/,
                        ViewSpec /*view*/,
                        double /*time*/,
                        bool /*originatedFromMainThread*/)
{
    const KnobChoicePtr response = _response.lock();
    const KnobBoolPtr groundPlane = _groundPlane.lock();
    if ((response && k == response.get()) || (groundPlane && k == groundPlane.get())) {
        updateVisibility();

        return true;
    }

    return false;
}

GeoSdfCollideParams
PopCollide::readParams(double time,
                       ViewIdx view) const
{
    GeoSdfCollideParams p;
    const int response = valueAt<int>(_response, (int)p.response, time, view);

    if ((response >= eGeoSdfCollideResponseBounce) && (response <= eGeoSdfCollideResponseKill)) {
        p.response = (GeoSdfCollideResponseEnum)response;
    }
    p.restitution = valueAt<double>(_restitution, p.restitution, time, view);
    p.friction = valueAt<double>(_friction, p.friction, time, view);
    p.groundPlane = valueAt<bool>(_groundPlane, p.groundPlane, time, view);
    for (int i = 0; i < 3; ++i) {
        p.groundOrigin[i] = valueAt<double>(_groundPosition, p.groundOrigin[i], time, view, i);
        p.groundNormal[i] = valueAt<double>(_groundNormal, p.groundNormal[i], time, view, i);
    }

    return p;
}

FramesNeededMap
PopCollide::getFramesNeeded(double time,
                            ViewIdx view)
{
    FramesNeededMap frames = NativeEffectBase::getFramesNeeded(time, view);
    FramesNeededMap::iterator collider = frames.find(1);

    // A substep ends at time and starts up to a frame before it: the collider is read at the
    // frames on either side of that span.
    if (collider != frames.end()) {
        std::vector<RangeD> ranges;
        RangeD before;
        RangeD after;
        after.min = after.max = std::ceil(time);
        before.min = before.max = (std::floor(time) == time) ? time - 1. : std::floor(time);
        ranges.push_back(before);
        ranges.push_back(after);
        collider->second.clear();
        collider->second[view] = ranges;
    }

    return frames;
}

RenderContextReadSet
PopCollide::getExtraContextReads() const
{
    RenderContextReadSet reads;

    reads.add(RenderContextName::loop("dt"));
    reads.add(RenderContextName::loop("substep"));

    return reads;
}

void
PopCollide::appendNodeContentHash(ContentHasher& h) const
{
    // The enclosing solver's integrator and space shape the predicted step and the response;
    // GeoSolverEnd marks the body dirty when its knobs change.
    h.appendI64((std::int64_t)solverIntegrator());
    h.appendI64((std::int64_t)solverSpace());
    h.appendI64((std::int64_t)colliderId());
}

std::shared_ptr<ParticleSolverEnd>
PopCollide::enclosingSolver() const
{
    for (const NodePtr& end : LoopBlocks::enclosingEnds(getNode())) {
        const EffectInstancePtr effect = end ? end->getEffectInstance() : EffectInstancePtr();
        if (std::shared_ptr<ParticleSolverEnd> solver = std::dynamic_pointer_cast<ParticleSolverEnd>(effect)) {
            return solver;
        }
    }

    return std::shared_ptr<ParticleSolverEnd>();
}

GeoParticleIntegratorEnum
PopCollide::solverIntegrator() const
{
    const std::shared_ptr<ParticleSolverEnd> solver = enclosingSolver();

    return solver ? solver->getIntegrator() : eGeoParticleIntegratorSymplecticEuler;
}

GeoParticleSpaceEnum
PopCollide::solverSpace() const
{
    const std::shared_ptr<ParticleSolverEnd> solver = enclosingSolver();

    return solver ? solver->getSpace() : eGeoParticleSpace3D;
}

bool
PopCollide::insideSolver() const
{
    return enclosingSolver() != nullptr;
}

std::int32_t
PopCollide::colliderId() const
{
    const NodePtr node = getNode();
    const std::string name = node ? node->getFullyQualifiedName() : std::string();
    std::uint32_t hash = 2166136261u;

    for (const char c : name) {
        hash ^= (std::uint32_t)(unsigned char)c;
        hash *= 16777619u;
    }
    // stuckid 0 is a particle no collider has claimed.
    const std::int32_t id = (std::int32_t)(hash & 0x7fffffffu);

    return (id != 0) ? id : 1;
}

std::shared_ptr<const GeoSdfField>
PopCollide::field(const GeoDetail& collider,
                  double voxelSize,
                  const std::function<bool()>& aborted,
                  std::string* info,
                  std::string* error) const
{
    const std::function<void(const std::string&)> estimated = geoEstimatePoster(getNode());
    const FieldBuild built = _caches->fields.get(FieldKey(collider.contentHash(), voxelSize), [&]() {
        FieldBuild b;
        b.field = geoBuildSdfField(collider, voxelSize, &b.info, &b.error, estimated);

        return b; }, aborted);

    if (!built.info.empty()) {
        *info = built.info;
    }
    if (!built.error.empty()) {
        *error = built.error;
    }

    return built.field;
}

std::shared_ptr<const GeoSdfVelocity>
PopCollide::velocity(const GeoDetail& collider,
                     const GeoDetail* other,
                     double secondsToOther,
                     const GeoSdfField& sdf,
                     const std::function<bool()>& aborted) const
{
    const VelocityKey key(collider.contentHash(), other ? other->contentHash() : 0, geoSdfFieldVoxelSize(sdf), secondsToOther);
    const VelocityBuild built = _caches->velocities.get(key, [&]() {
        VelocityBuild b;
        b.velocity = geoBuildSdfVelocity(collider, sdf, geoColliderPointVelocities(collider, other, secondsToOther), aborted);
        b.aborted = !b.velocity && aborted && aborted();

        return b; }, aborted);

    return built.velocity;
}

bool
PopCollide::buildStep(double time,
                      double frames,
                      double voxelSize,
                      const GeoDetailConstPtr& colliderBefore,
                      const GeoDetailConstPtr& colliderAfter,
                      const std::function<bool()>& abortCheck,
                      GeoSdfCollideStep* step,
                      std::string* info,
                      std::string* error) const
{
    const double fps = getApp() ? getApp()->getProjectFrameRate() : 0.;
    step->integrator = solverIntegrator();
    step->planar = solverSpace() == eGeoParticleSpace2D;
    step->seconds = (fps > 0.) ? frames / fps : 0.;
    step->frames = frames;
    step->startFrame = time - frames;

    const double after = std::ceil(time);
    const double before = (std::floor(time) == time) ? time - 1. : std::floor(time);
    const double secondsBetween = (fps > 0.) ? (after - before) / fps : 0.;

    if (colliderBefore) {
        step->before.field = field(*colliderBefore, voxelSize, abortCheck, info, error);
    }
    if (error->empty() && colliderAfter) {
        if (colliderBefore && (colliderAfter->contentHash() == colliderBefore->contentHash())) {
            step->after.field = step->before.field;
        } else {
            step->after.field = field(*colliderAfter, voxelSize, abortCheck, info, error);
        }
    }
    if (!error->empty()) {
        return false;
    }
    if (step->before.field && step->after.field && (step->before.field != step->after.field)) {
        step->before.velocity = velocity(*colliderBefore, colliderAfter.get(), secondsBetween, *step->before.field, abortCheck);
        step->after.velocity = velocity(*colliderAfter, colliderBefore.get(), -secondsBetween, *step->after.field, abortCheck);
    } else if (step->before.field) {
        step->before.velocity = velocity(*colliderBefore, nullptr, 0., *step->before.field, abortCheck);
    } else if (step->after.field) {
        step->before = step->after;
        step->after = GeoSdfColliderFrame();
        step->before.velocity = velocity(*colliderAfter, nullptr, 0., *step->before.field, abortCheck);
    }
    if (after > before) {
        step->weightStart = std::clamp((step->startFrame - before) / (after - before), 0., 1.);
        step->weightEnd = std::clamp((time - before) / (after - before), 0., 1.);
    }

    return true;
} // PopCollide::buildStep

StatusEnum
PopCollide::renderGeometry(const GeoRenderActionArgs& args,
                           GeoDetailConstPtr* outputDetail,
                           std::string* errorMessage)
{
    GeoSdfCollideParams params = readParams(args.time, args.view);
    params.colliderId = colliderId();
    const double voxelSize = valueAt<double>(_voxelSize, 0.05, args.time, args.view);
    const std::function<bool()> abortCheck = [this]() { return aborted(); };

    double frames = 1.;
    std::int64_t substep = 0;
    readLoop(getCurrentRenderContext(), &frames, &substep);
    const bool solver = insideSolver();

    GeoSdfCollideStep step;
    const double after = std::ceil(args.time);
    const double before = (std::floor(args.time) == args.time) ? args.time - 1. : std::floor(args.time);
    const GeoDetailConstPtr colliderBefore = args.getInputDetail(1, before);
    const GeoDetailConstPtr colliderAfter = args.getInputDetail(1, after);

    std::string info;
    std::string error;
    if (!buildStep(args.time, frames, voxelSize, colliderBefore, colliderAfter, abortCheck, &step, &info, &error)) {
        if (errorMessage) {
            *errorMessage = "PopCollide: " + error;
        }

        return eStatusFailed;
    }
    if (aborted()) {
        if (errorMessage) {
            *errorMessage = "aborted";
        }

        return eStatusFailed;
    }

    std::vector<std::string> notes = stepNotes(step, info, colliderBefore || colliderAfter, params);

    const std::shared_ptr<const GeoSdfField>& sdf = step.before.field;
    const GeoSdfCollideStep& collideStep = step;
    std::string spacing;
    const GeoBuildFunc collide = [&](GeoDetailBuilder& particles,
                                     std::string* buildError) {
        spacing = spacingNote(particles.detail(), sdf, substep);
        try {
            if (!geoSdfCollide(particles, params, collideStep, nullptr, buildError, abortCheck)) {
                return eStatusFailed;
            }
            // Only a particle solver ends a substep's collisions; elsewhere this node does.
            if (!solver) {
                geoSdfCollideEndStep(particles);
            }

            return eStatusOK;
        } catch (const std::exception& e) {
            *buildError = std::string("PopCollide: ") + e.what();

            return eStatusFailed;
        }
    };
    const StatusEnum status = renderGeometryFromInput(args, 0, collide, outputDetail, errorMessage);
    if (!spacing.empty()) {
        notes.push_back(spacing);
    }
    if (status != eStatusOK) {
        notes.clear();
    }
    showNotes(notes);

    return status;
} // PopCollide::renderGeometry

std::vector<std::string>
PopCollide::stepNotes(const GeoSdfCollideStep& step,
                      const std::string& info,
                      bool collider,
                      const GeoSdfCollideParams& params) const
{
    std::vector<std::string> notes;
    for (const std::shared_ptr<const GeoSdfField>& f : { step.before.field, step.after.field }) {
        if (f && !geoSdfFieldNote(*f).empty() && (std::find(notes.begin(), notes.end(), geoSdfFieldNote(*f)) == notes.end())) {
            notes.push_back(geoSdfFieldNote(*f));
        }
    }
    if (!info.empty()) {
        notes.push_back(info);
    }
    if (!collider && !params.groundPlane) {
        notes.push_back(tr("Nothing to collide with: connect Collision Geometry or turn on Ground Plane.").toStdString());
    }

    return notes;
}

std::string
PopCollide::spacingNote(const GeoDetail& particles,
                        const std::shared_ptr<const GeoSdfField>& sdf,
                        std::int64_t substep) const
{
    if (!sdf) {
        return std::string();
    }
    // The particles' spacing barely changes within a frame: it is read at its first substep.
    if (substep != 0) {
        std::lock_guard<std::mutex> lock(_spacingMutex);

        return _spacingNote;
    }
    std::string note;
    const double spacing = geoParticleSpacing(particles);
    const double voxel = geoSdfFieldVoxelSize(*sdf);
    if ((spacing > 0.) && (voxel > kCoarseVoxelRatio * spacing)) {
        const QString voxelText = QString::fromStdString(formatLength(voxel));
        const QString spacingText = QString::fromStdString(formatLength(spacing));
        note = geoSdfFieldFromGrid(*sdf)
            ? tr("The voxels of the collision VDB (%1) are much larger than the spacing of the particles "
                 "(about %2): a VDB with voxels near %2 follows the collider more closely.")
                  .arg(voxelText, spacingText)
                  .toStdString()
            : tr("The voxels (%1) are much larger than the spacing of the particles (about %2): a Voxel "
                 "Size near %2 follows the collider more closely.")
                  .arg(voxelText, spacingText)
                  .toStdString();
    }
    {
        std::lock_guard<std::mutex> lock(_spacingMutex);
        _spacingNote = note;
    }

    return note;
}

void
PopCollide::showNotes(const std::vector<std::string>& notes) const
{
    const NodePtr node = getNode();
    if (!node) {
        return;
    }
    if (notes.empty()) {
        node->clearPersistentMessage(false);
    } else {
        node->setQuietInfoMessage(geoJoinNotes(notes));
    }
}

namespace {

void
setGpuError(std::string* error,
            const std::string& what)
{
    if (error) {
        *error = what;
    }
}

GeoAttributeDesc
residentDesc(const char* name,
             GeoStorageEnum storage,
             int tupleSize,
             GeoTypeInfoEnum typeInfo)
{
    GeoAttributeDesc desc;
    desc.name = name;
    desc.storage = storage;
    desc.tupleSize = tupleSize;
    desc.typeInfo = typeInfo;

    return desc;
}

// The attributes geoSdfCollide() adds to the particles, dead apart.
std::vector<GeoAttributeDesc>
collideAttributes()
{
    return {
        residentDesc(kGeoParticleAttrStuck, eGeoStorageInt32, 1, eGeoTypeInfoNone),
        residentDesc(kGeoParticleAttrStuckId, eGeoStorageInt32, 1, eGeoTypeInfoNone),
        residentDesc(kGeoParticleAttrHitNum, eGeoStorageInt32, 1, eGeoTypeInfoNone),
        residentDesc(kGeoParticleAttrHitTime, eGeoStorageFloat32, 1, eGeoTypeInfoNone),
        residentDesc(kGeoParticleAttrHitPos, eGeoStorageFloat32, 3, eGeoTypeInfoPoint),
        residentDesc(kGeoParticleAttrHitN, eGeoStorageFloat32, 3, eGeoTypeInfoNormal),
        residentDesc(kGeoParticleAttrHitV, eGeoStorageFloat32, 3, eGeoTypeInfoVector),
        residentDesc(kGeoParticleAttrCollideShift, eGeoStorageFloat32, 3, eGeoTypeInfoVector),
    };
}

#ifdef NATRON_HAVE_GPU

// popcollide.slang's CollideParams.
struct CollideGpuParams {
    std::uint32_t first = 0;
    std::uint32_t bound = 0;
    std::uint32_t stride = 0;
    std::uint32_t options = 0;
    std::uint32_t colP = 0;
    std::uint32_t colV = 0;
    std::uint32_t colForce = 0;
    std::uint32_t colMass = 0;
    std::uint32_t colDead = 0;
    std::uint32_t colStuck = 0;
    std::uint32_t colStuckId = 0;
    std::uint32_t colShift = 0;
    std::uint32_t colHitNum = 0;
    std::uint32_t colHitTime = 0;
    std::uint32_t colHitPos = 0;
    std::uint32_t colHitN = 0;
    std::uint32_t colHitV = 0;
    std::uint32_t pad0 = 0;
    std::uint32_t pad1 = 0;
    std::uint32_t pad2 = 0;
};
static_assert(sizeof(CollideGpuParams) == 80);

constexpr std::uint32_t kNoColumn = 0xffffffffu;
constexpr std::uint32_t kClearHits = 1u;

// popcollide.slang's kConst* words.
enum : std::size_t {
    kConstFlags = 0,
    kConstIntegrator = 1,
    kConstResponse = 2,
    kConstColliderId = 3,
    kConstGridFirst = 4,
    kConstGridSecond = 5,
    kConstVelocityFirst = 6,
    kConstVelocitySecond = 7,
    kConstDt = 8,
    kConstWeightStart = 9,
    kConstWeightEnd = 10,
    kConstVoxel = 11,
    kConstOffset = 12,
    kConstShellFirst = 13,
    kConstShellSecond = 14,
    kConstRestitution = 15,
    kConstFriction = 16,
    kConstStartFrame = 17,
    kConstFrames = 18,
    kConstLo = 19,
    kConstHi = 22,
    kConstGroundOrigin = 25,
    kConstGroundNormal = 28,
    kConstWords = 31,
};

// popcollide.slang's flag bits.
constexpr std::uint32_t kHasFirst = 1u;
constexpr std::uint32_t kHasSecond = 2u;
constexpr std::uint32_t kFirstVelocity = 4u;
constexpr std::uint32_t kSecondVelocity = 8u;
constexpr std::uint32_t kBounded = 16u;
constexpr std::uint32_t kGround = 32u;
constexpr std::uint32_t kPlanar = 64u;

// GeoSdfCollide.cpp's surface offsets.
constexpr double kSurfaceOffsetVoxels = 0.01;
constexpr double kGroundSurfaceOffset = 1e-4;

// A particle near the collider samples the field up to thousands of times.
constexpr std::uint64_t kCollideWork = 256u;
constexpr std::size_t kUpdateBytes = 65536u;
// Small enough that particles marching along a collider split into submits an abort can fall
// between, each well inside the device timeout.
constexpr std::size_t kCollideBand = 16384u;

std::uint32_t
floatBits(double value)
{
    const float f = (float)value;
    std::uint32_t bits = 0;
    std::memcpy(&bits, &f, sizeof(bits));

    return bits;
}

void
setFloats(std::array<std::uint32_t, kConstWords>* words,
          std::size_t at,
          const std::array<double, 3>& v)
{
    for (std::size_t c = 0; c < 3; ++c) {
        (*words)[at + c] = floatBits(v[c]);
    }
}

// What geoSdfCollide()'s checks refuse: a resident attribute of its name with another type.
bool
typedAs(const GeoDetail& detail,
        const GeoAttributeDesc& desc)
{
    const GeoAttribute* a = detail.findAttribute(eGeoAttribClassPoint, desc.name);

    return !a || ((a->desc().storage == desc.storage) && (a->desc().tupleSize == desc.tupleSize));
}

#endif // NATRON_HAVE_GPU

} // anonymous namespace

void
PopCollide::gpuResidentAttributes(double time,
                                  ViewSpec view,
                                  std::vector<GeoAttributeDesc>* attributes) const
{
    for (const GeoAttributeDesc& desc : collideAttributes()) {
        attributes->push_back(desc);
    }
    if (readParams(time, view.isAll() ? ViewIdx(0) : ViewIdx(view.value())).response == eGeoSdfCollideResponseKill) {
        attributes->push_back(residentDesc(kGeoParticleAttrDead, eGeoStorageInt32, 1, eGeoTypeInfoNone));
    }
}

bool
PopCollide::gpuFormRuns(double /*time*/,
                        ViewSpec /*view*/,
                        std::string* /*reason*/) const
{
    return true;
}

bool
PopCollide::gpuReadsSideInputs(double /*time*/,
                               ViewSpec /*view*/) const
{
    return true;
}

ParticleGpuStatusEnum
PopCollide::recordGpuForm(ParticleGpuState& state,
                          gpu::GpuRecordContext& context,
                          double time,
                          ViewSpec view,
                          bool byPassCache,
                          std::string* error) const
{
    return recordGpuCollide(state, context, time, view, byPassCache, true, nullptr, error);
}

#ifndef NATRON_HAVE_GPU

ParticleGpuStatusEnum
PopCollide::recordGpuCollide(ParticleGpuState&,
                             gpu::GpuRecordContext&,
                             double,
                             ViewSpec,
                             bool,
                             bool,
                             std::unique_ptr<NanoVdbDeviceGrids>*,
                             std::string* error) const
{
    setGpuError(error, "built without the GPU backend");

    return eParticleGpuFailed;
}

ParticleGpuStatusEnum
PopCollide::recordGpu(ParticleGpuState&,
                      gpu::GpuRecordContext&,
                      const GeoSdfCollideParams&,
                      const GeoSdfCollideStep&,
                      bool,
                      std::unique_ptr<NanoVdbDeviceGrids>*,
                      std::string* error)
{
    setGpuError(error, "built without the GPU backend");

    return eParticleGpuFailed;
}

#else // NATRON_HAVE_GPU

ParticleGpuStatusEnum
PopCollide::recordGpuCollide(ParticleGpuState& state,
                             gpu::GpuRecordContext& context,
                             double time,
                             ViewSpec view,
                             bool byPassCache,
                             bool firstInStep,
                             std::unique_ptr<NanoVdbDeviceGrids>* grids,
                             std::string* error) const
{
    const ViewIdx viewIdx = view.isAll() ? ViewIdx(0) : ViewIdx(view.value());
    GeoSdfCollideParams params = readParams(time, viewIdx);
    params.colliderId = colliderId();
    const double voxelSize = valueAt<double>(_voxelSize, 0.05, time, viewIdx);
    const std::function<bool()> abortCheck = [this]() { return aborted(); };

    // The solver opens the substep's context on this thread for the inputs to evaluate under.
    RenderContextPtr renderContext;
    if (!ActionContextScope::current(&renderContext)) {
        renderContext = getCurrentRenderContext();
    }
    double frames = 1.;
    std::int64_t substep = 0;
    readLoop(renderContext, &frames, &substep);

    const EffectInstancePtr input = getInput(1);
    const auto evaluate = [&](double t,
                              GeoDetailConstPtr* detail) {
        if (!input || !input->producesGeometryData()) {
            return eRenderRoIRetCodeOk;
        }
        std::string inputError;
        const RenderRoIRetCode code = input->evaluateGeometry(EvaluateGeometryArgs(t, viewIdx, byPassCache, renderContext), detail, &inputError);
        if (code != eRenderRoIRetCodeOk) {
            setGpuError(error, (code == eRenderRoIRetCodeAborted) ? std::string("aborted") : inputError);
        }

        return code;
    };
    const double after = std::ceil(time);
    const double before = (std::floor(time) == time) ? time - 1. : std::floor(time);
    GeoDetailConstPtr colliderBefore;
    GeoDetailConstPtr colliderAfter;
    RenderRoIRetCode code = evaluate(before, &colliderBefore);
    if (code == eRenderRoIRetCodeOk) {
        code = evaluate(after, &colliderAfter);
    }
    if (code != eRenderRoIRetCodeOk) {
        return (code == eRenderRoIRetCodeAborted) ? eParticleGpuAborted : eParticleGpuFailed;
    }

    GeoSdfCollideStep step;
    std::string info;
    std::string buildError;
    if (!buildStep(time, frames, voxelSize, colliderBefore, colliderAfter, abortCheck, &step, &info, &buildError)) {
        setGpuError(error, "PopCollide: " + buildError);

        return eParticleGpuFailed;
    }
    if (aborted()) {
        setGpuError(error, "aborted");

        return eParticleGpuAborted;
    }

    const ParticleGpuStatusEnum recorded = recordGpu(state, context, params, step, firstInStep, grids, error);
    if (recorded == eParticleGpuDone) {
        std::vector<std::string> notes = stepNotes(step, info, colliderBefore || colliderAfter, params);
        // At a frame's first substep, where the spacing is measured, source() holds the
        // particles the CPU form reads.
        const std::string spacing = spacingNote(state.source(), step.before.field, substep);
        if (!spacing.empty()) {
            notes.push_back(spacing);
        }
        showNotes(notes);
    }

    return recorded;
} // PopCollide::recordGpuCollide

ParticleGpuStatusEnum
PopCollide::recordGpu(ParticleGpuState& state,
                      gpu::GpuRecordContext& context,
                      const GeoSdfCollideParams& params,
                      const GeoSdfCollideStep& step,
                      bool firstInStep,
                      std::unique_ptr<NanoVdbDeviceGrids>* grids,
                      std::string* error)
{
    std::vector<GeoAttributeDesc> needed = collideAttributes();
    if (params.response == eGeoSdfCollideResponseKill) {
        needed.push_back(residentDesc(kGeoParticleAttrDead, eGeoStorageInt32, 1, eGeoTypeInfoNone));
    }
    for (const GeoAttributeDesc& desc : needed) {
        if (!typedAs(state.source(), desc)) {
            setGpuError(error, "PopCollide: the point attribute '" + desc.name + "' has the wrong type");

            return eParticleGpuFailed;
        }
        if (state.column(desc.name) < 0) {
            setGpuError(error, "PopCollide: the particles on the GPU lack " + desc.name);

            return eParticleGpuFailed;
        }
    }
    const int colP = state.column(GeoDetail::kPositionName);
    const int colV = state.column(kGeoParticleAttrVelocity);
    const int colForce = state.column(kGeoParticleAttrForce);
    if ((colP < 0) || (colV < 0) || (colForce < 0)) {
        setGpuError(error, "PopCollide: the particles on the GPU lack P, v or force");

        return eParticleGpuFailed;
    }
    const auto optional = [&](const char* name) {
        const int c = state.column(name);

        return (c < 0) ? kNoColumn : (std::uint32_t)c;
    };

    // StepCollider's colliders: the field before, or after alone, then after when it differs.
    const GeoSdfColliderFrame* first = step.before.field ? &step.before : (step.after.field ? &step.after : nullptr);
    const GeoSdfColliderFrame* second = (step.before.field && step.after.field && (step.after.field != step.before.field)) ? &step.after : nullptr;
    std::array<std::shared_ptr<const NanoVdbGrid>, 4> nano;
    std::string nanoError;
    if (first) {
        nano[0] = geoSdfFieldNanoVdb(*first->field, &nanoError);
        if (nano[0] && first->velocity) {
            nano[2] = geoSdfVelocityNanoVdb(*first->velocity, &nanoError);
        }
    }
    if (second && nanoError.empty()) {
        nano[1] = geoSdfFieldNanoVdb(*second->field, &nanoError);
        if (nano[1] && second->velocity) {
            nano[3] = geoSdfVelocityNanoVdb(*second->velocity, &nanoError);
        }
    }
    if (!nanoError.empty()) {
        setGpuError(error, "PopCollide: " + nanoError);

        return eParticleGpuFailed;
    }

    std::shared_ptr<NanoVdbDeviceGrids> held;
    const NanoVdbDeviceGrids* device = nullptr;
    gpu::GpuBuffer* gridBuffer = nullptr;
    gpu::GpuStatus st;
    if (first) {
        const std::span<const std::shared_ptr<const NanoVdbGrid>> wanted(nano.data(), nano.size());
        if (grids && *grids && (*grids)->holds(wanted)) {
            device = grids->get();
        } else {
            std::string uploadError;
            std::unique_ptr<NanoVdbDeviceGrids> uploaded = NanoVdbDeviceGrids::upload(state.runtime(), wanted, &uploadError);
            if (!uploaded) {
                setGpuError(error, "PopCollide: " + uploadError);

                return eParticleGpuFailed;
            }
            if (grids) {
                if (*grids) {
                    context.hold(std::shared_ptr<NanoVdbDeviceGrids>(std::move(*grids)));
                }
                *grids = std::move(uploaded);
                device = grids->get();
            } else {
                held = std::shared_ptr<NanoVdbDeviceGrids>(std::move(uploaded));
                context.hold(held);
                device = held.get();
            }
        }
        gridBuffer = device->buffer();
    } else {
        st = context.scratch(VkDeviceSize(16), gridBuffer);
        if (st && !gridBuffer) {
            setGpuError(error, "PopCollide: the GPU has no room for the collision");

            return eParticleGpuFailed;
        }
    }

    std::array<std::uint32_t, kConstWords> words {};
    std::uint32_t flags = 0;
    double voxel = std::numeric_limits<double>::infinity();
    if (first) {
        flags |= kHasFirst;
        voxel = geoSdfFieldVoxelSize(*first->field);
        words[kConstGridFirst] = device->offset(0);
        words[kConstShellFirst] = floatBits(geoSdfFieldShell(*first->field));
        if (nano[2]) {
            flags |= kFirstVelocity;
            words[kConstVelocityFirst] = device->offset(2);
        }
    }
    if (second) {
        flags |= kHasSecond;
        voxel = std::min(voxel, geoSdfFieldVoxelSize(*second->field));
        words[kConstGridSecond] = device->offset(1);
        words[kConstShellSecond] = floatBits(geoSdfFieldShell(*second->field));
        if (nano[3]) {
            flags |= kSecondVelocity;
            words[kConstVelocitySecond] = device->offset(3);
        }
    }
    std::array<double, 3> lo { 0., 0., 0. };
    std::array<double, 3> hi { 0., 0., 0. };
    bool bounded = first && geoSdfFieldBounds(*first->field, &lo, &hi);
    if (bounded && second) {
        std::array<double, 3> lo2 { 0., 0., 0. };
        std::array<double, 3> hi2 { 0., 0., 0. };
        bounded = geoSdfFieldBounds(*second->field, &lo2, &hi2);
        for (int c = 0; c < 3; ++c) {
            lo[c] = std::min(lo[c], lo2[c]);
            hi[c] = std::max(hi[c], hi2[c]);
        }
    }
    if (bounded) {
        flags |= kBounded;
    }
    if (params.groundPlane) {
        flags |= kGround;
    }
    if (step.planar) {
        flags |= kPlanar;
    }
    // openvdb's Vec3d::normalize(), as StepCollider normalises the ground normal.
    std::array<double, 3> groundNormal = params.groundNormal;
    const double length = std::sqrt(groundNormal[0] * groundNormal[0] + groundNormal[1] * groundNormal[1] + groundNormal[2] * groundNormal[2]);
    if (!(std::fabs(length) > 1e-7)) {
        groundNormal = { 0., 1., 0. };
    } else {
        for (double& c : groundNormal) {
            c *= 1. / length;
        }
    }
    words[kConstFlags] = flags;
    words[kConstIntegrator] = (std::uint32_t)step.integrator;
    words[kConstResponse] = (std::uint32_t)params.response;
    std::memcpy(&words[kConstColliderId], &params.colliderId, sizeof(std::uint32_t));
    words[kConstDt] = floatBits(step.seconds);
    words[kConstWeightStart] = floatBits(step.weightStart);
    words[kConstWeightEnd] = floatBits(step.weightEnd);
    words[kConstVoxel] = floatBits(voxel);
    words[kConstOffset] = floatBits(first ? kSurfaceOffsetVoxels * voxel : kGroundSurfaceOffset);
    words[kConstRestitution] = floatBits(params.restitution);
    words[kConstFriction] = floatBits(params.friction);
    words[kConstStartFrame] = floatBits(step.startFrame);
    words[kConstFrames] = floatBits(step.frames);
    setFloats(&words, kConstLo, lo);
    setFloats(&words, kConstHi, hi);
    setFloats(&words, kConstGroundOrigin, params.groundOrigin);
    setFloats(&words, kConstGroundNormal, groundNormal);

    gpu::GpuBuffer* constBuffer = nullptr;
    if (st) {
        st = context.scratch(VkDeviceSize(sizeof(words)), constBuffer);
    }
    if (st && !constBuffer) {
        setGpuError(error, "PopCollide: the GPU has no room for the collision");

        return eParticleGpuFailed;
    }
    if (st) {
        const std::span<const std::byte> bytes = std::as_bytes(std::span<const std::uint32_t>(words));
        for (std::size_t at = 0; st && at < bytes.size(); at += kUpdateBytes) {
            st = context.updateBuffer(*constBuffer, VkDeviceSize(at), bytes.subspan(at, std::min(kUpdateBytes, bytes.size() - at)));
        }
    }

    CollideGpuParams p;
    p.options = firstInStep ? kClearHits : 0u;
    p.colP = (std::uint32_t)colP;
    p.colV = (std::uint32_t)colV;
    p.colForce = (std::uint32_t)colForce;
    p.colMass = optional(kGeoParticleAttrMass);
    p.colDead = optional(kGeoParticleAttrDead);
    p.colStuck = (std::uint32_t)state.column(kGeoParticleAttrStuck);
    p.colStuckId = (std::uint32_t)state.column(kGeoParticleAttrStuckId);
    p.colShift = (std::uint32_t)state.column(kGeoParticleAttrCollideShift);
    p.colHitNum = (std::uint32_t)state.column(kGeoParticleAttrHitNum);
    p.colHitTime = (std::uint32_t)state.column(kGeoParticleAttrHitTime);
    p.colHitPos = (std::uint32_t)state.column(kGeoParticleAttrHitPos);
    p.colHitN = (std::uint32_t)state.column(kGeoParticleAttrHitN);
    p.colHitV = (std::uint32_t)state.column(kGeoParticleAttrHitV);
    for (std::size_t i = 0; st && i < state.chunkCount(); ++i) {
        const ParticleGpuChunk chunk = state.chunk(i);
        const gpu::GpuBuffer* const buffers[] = { chunk.data, chunk.meta, gridBuffer, constBuffer };
        CollideGpuParams cp = p;
        cp.bound = chunk.bound;
        cp.stride = chunk.capacity;
        for (std::size_t at = 0; st && at < chunk.bound; at += kCollideBand) {
            cp.first = (std::uint32_t)at;
            const std::uint32_t threads = (std::uint32_t)std::min<std::size_t>(kCollideBand, chunk.bound - at);
            st = context.dispatch(gpu::GpuKernelId::popcollide, std::span<const gpu::GpuBuffer* const>(buffers), std::as_bytes(std::span(&cp, 1)), { threads, 1u, 1u });
            if (st) {
                context.computeBarrier();
                st = context.chargeWork(std::uint64_t(threads) * kCollideWork);
            }
        }
    }
    if (!st) {
        setGpuError(error, std::string("the GPU collision could not be recorded") + (st.message.empty() ? std::string() : ": " + st.message));

        return st.aborted ? eParticleGpuAborted : eParticleGpuFailed;
    }

    return eParticleGpuDone;
} // PopCollide::recordGpu

#endif // NATRON_HAVE_GPU

NATRON_NAMESPACE_EXIT
