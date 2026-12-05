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
#include <string>
#include <variant>
#include <vector>

#include <QtCore/QString>

#include "Engine/AppInstance.h"
#include "Engine/AppManager.h"
#include "Engine/ChoiceOption.h"
#include "Engine/ContentHasher.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Loop/LoopBlock.h"
#include "Engine/Nodes/Particles/ParticleSolverEnd.h"
#include "Engine/RenderContext.h"

NATRON_NAMESPACE_ENTER

namespace {
// Built fields and velocities kept, enough for the two frames a substep reads and the next pair.
constexpr std::size_t kMaxCachedEntries = 8;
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
} // anonymous namespace

PopCollide::PopCollide(NodePtr node)
    : NativeEffectBase(node)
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
    friction->setHintToolTip(tr("The share of the speed along the surface a hit takes away: 0 keeps it, 1 stops the "
                                "particle moving along the surface, or makes it move with a moving one.")
                                 .toStdString());
    friction->setDefaultValue(0.);
    friction->setMinimum(0.);
    friction->setMaximum(1.);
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

    return reads;
}

void
PopCollide::appendNodeContentHash(ContentHasher& h) const
{
    // The enclosing solver's integrator shapes the predicted step; GeoSolverEnd marks the body
    // dirty when its knobs change.
    h.appendI64((std::int64_t)solverIntegrator());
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

std::shared_ptr<const GeoSdfField>
PopCollide::field(const GeoDetail& collider,
                  double voxelSize,
                  std::string* info,
                  std::string* error)
{
    const std::tuple<std::uint64_t, double> key(collider.contentHash(), voxelSize);
    {
        std::lock_guard<std::mutex> lock(_cacheMutex);
        const auto found = _fields.find(key);
        if (found != _fields.end()) {
            return found->second;
        }
    }
    const std::shared_ptr<const GeoSdfField> built = geoBuildSdfField(collider, voxelSize, info, error);
    if (built) {
        std::lock_guard<std::mutex> lock(_cacheMutex);
        if (_fields.size() >= kMaxCachedEntries) {
            _fields.clear();
        }
        _fields[key] = built;
    }

    return built;
}

std::shared_ptr<const GeoSdfVelocity>
PopCollide::velocity(const GeoDetail& collider,
                     const GeoDetail* other,
                     double secondsToOther,
                     const GeoSdfField& sdf)
{
    const std::tuple<std::uint64_t, std::uint64_t, double, double> key(collider.contentHash(), other ? other->contentHash() : 0,
                                                                       geoSdfFieldVoxelSize(sdf), secondsToOther);
    {
        std::lock_guard<std::mutex> lock(_cacheMutex);
        const auto found = _velocities.find(key);
        if (found != _velocities.end()) {
            return found->second;
        }
    }
    const std::shared_ptr<const GeoSdfVelocity> built = geoBuildSdfVelocity(collider, sdf, geoColliderPointVelocities(collider, other, secondsToOther));
    std::lock_guard<std::mutex> lock(_cacheMutex);
    if (_velocities.size() >= kMaxCachedEntries) {
        _velocities.clear();
    }
    _velocities[key] = built;

    return built;
}

StatusEnum
PopCollide::renderGeometry(const GeoRenderActionArgs& args,
                           GeoDetailConstPtr* outputDetail,
                           std::string* errorMessage)
{
    const GeoSdfCollideParams params = readParams(args.time, args.view);
    const double voxelSize = valueAt<double>(_voxelSize, 0.05, args.time, args.view);

    // Outside a particle solver a step is a frame, ending at the time rendered.
    double frames = 1.;
    if (const RenderContextPtr context = getCurrentRenderContext()) {
        if (const RenderContextValue* value = context->find(RenderContextName::loop("dt"))) {
            if (const double* dt = std::get_if<double>(value)) {
                frames = *dt;
            }
        }
    }
    const double fps = getApp() ? getApp()->getProjectFrameRate() : 0.;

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
        step.before.field = field(*colliderBefore, voxelSize, &info, &error);
    }
    if (error.empty() && colliderAfter) {
        if (colliderBefore && (colliderAfter->contentHash() == colliderBefore->contentHash())) {
            step.after.field = step.before.field;
        } else {
            step.after.field = field(*colliderAfter, voxelSize, &info, &error);
        }
    }
    if (!error.empty()) {
        if (errorMessage) {
            *errorMessage = "PopCollide: " + error;
        }

        return eStatusFailed;
    }
    if (step.before.field && step.after.field && (step.before.field != step.after.field)) {
        step.before.velocity = velocity(*colliderBefore, colliderAfter.get(), secondsBetween, *step.before.field);
        step.after.velocity = velocity(*colliderAfter, colliderBefore.get(), -secondsBetween, *step.after.field);
    } else if (step.before.field) {
        step.before.velocity = velocity(*colliderBefore, nullptr, 0., *step.before.field);
    } else if (step.after.field) {
        step.before = step.after;
        step.after = GeoSdfColliderFrame();
        step.before.velocity = velocity(*colliderAfter, nullptr, 0., *step.before.field);
    }
    if (after > before) {
        step.weightStart = std::clamp((step.startFrame - before) / (after - before), 0., 1.);
        step.weightEnd = std::clamp((args.time - before) / (after - before), 0., 1.);
    }
    if (!colliderBefore && !colliderAfter && !params.groundPlane) {
        info = tr("Nothing to collide with: connect Collision Geometry or turn on Ground Plane.").toStdString();
    }

    const std::shared_ptr<const GeoSdfField>& sdf = step.before.field;
    const GeoSdfCollideStep& collideStep = step;
    const GeoBuildFunc collide = [&](GeoDetailBuilder& particles,
                                     std::string* buildError) {
        if (sdf) {
            const double spacing = geoParticleSpacing(particles.detail());
            const double voxel = geoSdfFieldVoxelSize(*sdf);
            if ((spacing > 0.) && (voxel > kCoarseVoxelRatio * spacing)) {
                info = tr("The voxels (%1) are much larger than the spacing of the particles (about %2): a Voxel Size "
                          "near %2 follows the collider more closely.")
                           .arg(QString::fromStdString(formatLength(voxel)), QString::fromStdString(formatLength(spacing)))
                           .toStdString();
            }
        }
        try {
            return geoSdfCollide(particles, params, collideStep, nullptr, buildError) ? eStatusOK : eStatusFailed;
        } catch (const std::exception& e) {
            *buildError = std::string("PopCollide: ") + e.what();

            return eStatusFailed;
        }
    };
    const StatusEnum status = renderGeometryFromInput(args, 0, collide, outputDetail, errorMessage);
    if ((status == eStatusOK) && !info.empty()) {
        setPersistentMessage(eMessageTypeInfo, info);
    } else {
        clearPersistentMessage(false);
    }

    return status;
} // PopCollide::renderGeometry

NATRON_NAMESPACE_EXIT
