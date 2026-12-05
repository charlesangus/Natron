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
#include <cmath>
#include <cstdio>
#include <exception>
#include <future>
#include <initializer_list>
#include <map>
#include <string>
#include <tuple>
#include <variant>
#include <vector>

#include <QtCore/QString>

#include "Engine/AppInstance.h"
#include "Engine/AppManager.h"
#include "Engine/ChoiceOption.h"
#include "Engine/ContentHasher.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Geometry/GeoNodeKnobUtils.h"
#include "Engine/Nodes/Loop/LoopBlock.h"
#include "Engine/Nodes/Particles/ParticleSolverEnd.h"
#include "Engine/RenderContext.h"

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
    // The enclosing solver's integrator shapes the predicted step; GeoSolverEnd marks the body
    // dirty when its knobs change.
    h.appendI64((std::int64_t)solverIntegrator());
    h.appendI64((std::int64_t)colliderId());
}

GeoParticleIntegratorEnum
PopCollide::solverIntegrator() const
{
    for (const NodePtr& end : LoopBlocks::enclosingEnds(getNode())) {
        const EffectInstancePtr effect = end ? end->getEffectInstance() : EffectInstancePtr();
        if (const std::shared_ptr<ParticleSolverEnd> solver = std::dynamic_pointer_cast<ParticleSolverEnd>(effect)) {
            return solver->getIntegrator();
        }
    }

    return eGeoParticleIntegratorSymplecticEuler;
}

bool
PopCollide::insideSolver() const
{
    for (const NodePtr& end : LoopBlocks::enclosingEnds(getNode())) {
        const EffectInstancePtr effect = end ? end->getEffectInstance() : EffectInstancePtr();
        if (std::dynamic_pointer_cast<ParticleSolverEnd>(effect)) {
            return true;
        }
    }

    return false;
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
                  std::string* error)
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
                     const std::function<bool()>& aborted)
{
    const VelocityKey key(collider.contentHash(), other ? other->contentHash() : 0, geoSdfFieldVoxelSize(sdf), secondsToOther);
    const VelocityBuild built = _caches->velocities.get(key, [&]() {
        VelocityBuild b;
        b.velocity = geoBuildSdfVelocity(collider, sdf, geoColliderPointVelocities(collider, other, secondsToOther), aborted);
        b.aborted = !b.velocity && aborted && aborted();

        return b; }, aborted);

    return built.velocity;
}

StatusEnum
PopCollide::renderGeometry(const GeoRenderActionArgs& args,
                           GeoDetailConstPtr* outputDetail,
                           std::string* errorMessage)
{
    GeoSdfCollideParams params = readParams(args.time, args.view);
    params.colliderId = colliderId();
    const double voxelSize = valueAt<double>(_voxelSize, 0.05, args.time, args.view);
    const std::function<bool()> abortCheck = [this]() { return aborted(); };

    // Outside a particle solver a step is a frame, ending at the time rendered.
    double frames = 1.;
    std::int64_t substep = 0;
    if (const RenderContextPtr context = getCurrentRenderContext()) {
        if (const RenderContextValue* value = context->find(RenderContextName::loop("dt"))) {
            if (const double* dt = std::get_if<double>(value)) {
                frames = *dt;
            }
        }
        if (const RenderContextValue* value = context->find(RenderContextName::loop("substep"))) {
            if (const std::int64_t* index = std::get_if<std::int64_t>(value)) {
                substep = *index;
            }
        }
    }
    const double fps = getApp() ? getApp()->getProjectFrameRate() : 0.;
    const bool solver = insideSolver();

    GeoSdfCollideStep step;
    step.integrator = solverIntegrator();
    step.seconds = (fps > 0.) ? frames / fps : 0.;
    step.frames = frames;
    step.startFrame = args.time - frames;

    const double after = std::ceil(args.time);
    const double before = (std::floor(args.time) == args.time) ? args.time - 1. : std::floor(args.time);
    const GeoDetailConstPtr colliderBefore = args.getInputDetail(1, before);
    const GeoDetailConstPtr colliderAfter = args.getInputDetail(1, after);
    const double secondsBetween = (fps > 0.) ? (after - before) / fps : 0.;

    std::string info;
    std::string error;
    if (colliderBefore) {
        step.before.field = field(*colliderBefore, voxelSize, abortCheck, &info, &error);
    }
    if (error.empty() && colliderAfter) {
        if (colliderBefore && (colliderAfter->contentHash() == colliderBefore->contentHash())) {
            step.after.field = step.before.field;
        } else {
            step.after.field = field(*colliderAfter, voxelSize, abortCheck, &info, &error);
        }
    }
    if (!error.empty()) {
        if (errorMessage) {
            *errorMessage = "PopCollide: " + error;
        }

        return eStatusFailed;
    }
    if (step.before.field && step.after.field && (step.before.field != step.after.field)) {
        step.before.velocity = velocity(*colliderBefore, colliderAfter.get(), secondsBetween, *step.before.field, abortCheck);
        step.after.velocity = velocity(*colliderAfter, colliderBefore.get(), -secondsBetween, *step.after.field, abortCheck);
    } else if (step.before.field) {
        step.before.velocity = velocity(*colliderBefore, nullptr, 0., *step.before.field, abortCheck);
    } else if (step.after.field) {
        step.before = step.after;
        step.after = GeoSdfColliderFrame();
        step.before.velocity = velocity(*colliderAfter, nullptr, 0., *step.before.field, abortCheck);
    }
    if (aborted()) {
        if (errorMessage) {
            *errorMessage = "aborted";
        }

        return eStatusFailed;
    }
    if (after > before) {
        step.weightStart = std::clamp((step.startFrame - before) / (after - before), 0., 1.);
        step.weightEnd = std::clamp((args.time - before) / (after - before), 0., 1.);
    }

    std::vector<std::string> notes;
    for (const std::shared_ptr<const GeoSdfField>& f : { step.before.field, step.after.field }) {
        if (f && !geoSdfFieldNote(*f).empty() && (std::find(notes.begin(), notes.end(), geoSdfFieldNote(*f)) == notes.end())) {
            notes.push_back(geoSdfFieldNote(*f));
        }
    }
    if (!info.empty()) {
        notes.push_back(info);
    }
    if (!colliderBefore && !colliderAfter && !params.groundPlane) {
        notes.push_back(tr("Nothing to collide with: connect Collision Geometry or turn on Ground Plane.").toStdString());
    }

    const std::shared_ptr<const GeoSdfField>& sdf = step.before.field;
    const GeoSdfCollideStep& collideStep = step;
    std::string spacingNote;
    const GeoBuildFunc collide = [&](GeoDetailBuilder& particles,
                                     std::string* buildError) {
        // The particles' spacing barely changes within a frame: it is read at its first substep.
        if (sdf && (substep == 0)) {
            const double spacing = geoParticleSpacing(particles.detail());
            const double voxel = geoSdfFieldVoxelSize(*sdf);
            if ((spacing > 0.) && (voxel > kCoarseVoxelRatio * spacing)) {
                const QString voxelText = QString::fromStdString(formatLength(voxel));
                const QString spacingText = QString::fromStdString(formatLength(spacing));
                spacingNote = geoSdfFieldFromGrid(*sdf)
                    ? tr("The voxels of the collision VDB (%1) are much larger than the spacing of the particles "
                         "(about %2): a VDB with voxels near %2 follows the collider more closely.")
                          .arg(voxelText, spacingText)
                          .toStdString()
                    : tr("The voxels (%1) are much larger than the spacing of the particles (about %2): a Voxel "
                         "Size near %2 follows the collider more closely.")
                          .arg(voxelText, spacingText)
                          .toStdString();
            }
            std::lock_guard<std::mutex> lock(_spacingMutex);
            _spacingNote = spacingNote;
        } else if (sdf) {
            std::lock_guard<std::mutex> lock(_spacingMutex);
            spacingNote = _spacingNote;
        }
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
    if (!spacingNote.empty()) {
        notes.push_back(spacingNote);
    }
    const NodePtr node = getNode();
    if ((status == eStatusOK) && !notes.empty() && node) {
        node->setQuietInfoMessage(geoJoinNotes(notes));
    } else {
        clearPersistentMessage(false);
    }

    return status;
} // PopCollide::renderGeometry

NATRON_NAMESPACE_EXIT
