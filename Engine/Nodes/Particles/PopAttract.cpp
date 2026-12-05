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

#include "PopAttract.h"

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <unordered_map>
#include <vector>

#include <QtCore/QString>

#include "Engine/AppManager.h"
#include "Engine/ChoiceOption.h"
#include "Engine/Geo/GeoPointTree.h"
#include "Engine/KnobTypes.h"
#include "Engine/Nodes/Geometry/GeoAttribOpsCommon.h"
#include "Engine/Nodes/Particles/PopSource.h"

NATRON_NAMESPACE_ENTER

namespace {
typedef std::array<double, 3> Vec3;

// The id attribute's first component per offset, or empty when there is none. Ids are whole
// numbers; a fractional one is rounded to the nearest.
bool
readIds(const GeoDetail& detail,
        std::vector<std::int64_t>* ids,
        std::string* error)
{
    ids->clear();
    const GeoAttribute* id = detail.findAttribute(eGeoAttribClassPoint, kGeoParticleAttrId);
    if (!id) {
        return true;
    }
    if (!GeoAttribOps::requireNumeric(*id, error)) {
        return false;
    }
    std::vector<double> values;
    GeoAttribOps::readAll(*id, values);
    const std::size_t stride = (std::size_t)id->tupleSize();
    ids->resize(stride > 0 ? values.size() / stride : 0);
    for (std::size_t i = 0; i < ids->size(); ++i) {
        const double v = values[i * stride];
        (*ids)[i] = std::isfinite(v) ? (std::int64_t)std::llround(v) : -1;
    }

    return true;
}
} // anonymous namespace

bool
PopAttract::apply(GeoDetailBuilder& builder,
                  const PopForceCommonParams& common,
                  const PopAttractParams& params,
                  const GeoDetail* targets,
                  PopForceResult* result,
                  std::string* error)
{
    if (!common.enable) {
        return true;
    }

    const auto spring = [&params](const PopForcePoint& point, const Vec3& target, float* force) {
        for (int c = 0; c < 3; ++c) {
            const std::size_t k = (std::size_t)c;
            force[c] += (float)(point.scale * (params.strength * (target[k] - point.position[k]) - params.damping * (double)point.velocity[c]));
        }
    };

    if (params.mode == ePopAttractModeGoal) {
        return popForceApply(builder, common, ePopForceWritesForce, [&](const PopForcePoint& point, float* force) { spring(point, params.goal, force); }, result, error);
    }

    if (!targets || (targets->pointCount() == 0)) {
        if (result) {
            result->info = "PopAttract has no target points, so it leaves the particles alone. Connect points to Targets, or use the Goal mode.";
        }

        return true;
    }

    const std::vector<Vec3> targetPositions = geoPointPositions(*targets);
    const GeoIndexMap& targetMap = targets->pointMap();

    if (params.match == ePopAttractMatchNearest) {
        const std::shared_ptr<const GeoPointTree> tree = GeoPointTree::forDetail(*targets);
        if (!tree) {
            return true;
        }

        return popForceApply(builder, common, ePopForceWritesForce, [&](const PopForcePoint& point, float* force) {
            const GeoIndex nearest = tree->nearest(point.position);
            if (nearest < 0) {
                return;
            }
            spring(point, targetPositions[(std::size_t)targetMap.offsetFromIndex(nearest)], force); }, result, error);
    }

    // By id: a target without ids is numbered by point, as particles without ids are, and the
    // first target with an id wins over later ones.
    std::vector<std::int64_t> targetIds;
    if (!readIds(*targets, &targetIds, error)) {
        return false;
    }
    std::unordered_map<std::int64_t, GeoOffset> byId;
    byId.reserve((std::size_t)targets->pointCount());
    targetMap.forEachLive([&](GeoIndex index, GeoOffset offset) {
        const std::int64_t id = targetIds.empty() ? (std::int64_t)index : targetIds[(std::size_t)offset];
        byId.emplace(id, offset);
    });
    std::vector<std::int64_t> particleIds;
    if (!readIds(builder.detail(), &particleIds, error)) {
        return false;
    }

    return popForceApply(builder, common, ePopForceWritesForce, [&](const PopForcePoint& point, float* force) {
        const std::int64_t id = particleIds.empty() ? (std::int64_t)point.index : particleIds[(std::size_t)point.offset];
        const auto found = byId.find(id);
        if (found == byId.end()) {
            return;
        }
        spring(point, targetPositions[(std::size_t)found->second], force); }, result, error);
} // PopAttract::apply

PopAttract::PopAttract(NodePtr node)
    : PopForceNode(node)
{
}

PopAttract::~PopAttract()
{
}

const NodeSpec*
PopAttract::nodeSpec() const
{
    return staticNodeSpec<kNodeSpec>();
}

void
PopAttract::initializeKnobs()
{
    using namespace GeoAttribOps;

    KnobPagePtr page = createKnob<KnobPage>(tr("Controls").toStdString());

    addCommonKnobs(page, tr("the pull"));

    const PopAttractParams defaults;
    {
        std::vector<ChoiceOption> options;
        options.push_back(ChoiceOption("goal", tr("Goal").toStdString(),
                                       tr("Pulls every particle to the Goal position.").toStdString()));
        options.push_back(ChoiceOption("targets", tr("Targets").toStdString(),
                                       tr("Pulls each particle to a point of the Targets input, chosen by Match.").toStdString()));
        _mode = geoOpsAddChoiceKnob(this, page, tr("Mode"), kPopAttractParamMode,
                                    tr("What the particles are pulled to."), options, (int)defaults.mode);
    }
    _goal = geoOpsAddDoubleKnob(this, page, tr("Goal"), kPopAttractParamGoal,
                                tr("The position every particle is pulled to in Goal mode. It can be animated; the "
                                   "particles follow it through the substeps."),
                                3, 0., -10., 10.);
    {
        std::vector<ChoiceOption> options;
        options.push_back(ChoiceOption("id", tr("Id").toStdString(),
                                       tr("The target whose id attribute equals the particle's id. Without an id "
                                          "attribute, a point's number is its id. A particle with no such target is "
                                          "left alone.")
                                           .toStdString()));
        options.push_back(ChoiceOption("nearest", tr("Nearest").toStdString(),
                                       tr("The target point nearest the particle, at each substep.").toStdString()));
        _match = geoOpsAddChoiceKnob(this, page, tr("Match"), kPopAttractParamMatch,
                                     tr("How each particle picks its target point in Targets mode."), options, (int)defaults.match);
    }
    _strength = geoOpsAddDoubleKnob(this, page, tr("Strength"), kPopAttractParamStrength,
                                    tr("The force per unit of distance between a particle and its target. Higher values "
                                       "pull harder; values large against mass / substep length overshoot, so add "
                                       "substeps on ParticleSolverEnd."),
                                    1, defaults.strength, 0., 20.);
    _damping = geoOpsAddDoubleKnob(this, page, tr("Damping"), kPopAttractParamDamping,
                                   tr("The force per unit of velocity against the particle's motion, so it settles on "
                                      "its target instead of swinging about it. 2 * sqrt(Strength * mass) settles fastest "
                                      "without overshooting; less swings, more creeps."),
                                   1, defaults.damping, 0., 20.);

    updateVisibility();
}

void
PopAttract::updateVisibility()
{
    const KnobChoicePtr mode = _mode.lock();
    if (!mode) {
        return;
    }
    const bool goal = mode->getValue() == (int)ePopAttractModeGoal;
    if (const KnobDoublePtr knob = _goal.lock()) {
        knob->setSecret(!goal);
    }
    if (const KnobChoicePtr knob = _match.lock()) {
        knob->setSecret(goal);
    }
}

void
PopAttract::onKnobsLoaded()
{
    updateVisibility();
}

bool
PopAttract::knobChanged(KnobI* k,
                        ValueChangedReasonEnum /*reason*/,
                        ViewSpec /*view*/,
                        double /*time*/,
                        bool /*originatedFromMainThread*/)
{
    const KnobChoicePtr mode = _mode.lock();
    if (mode && (k == mode.get())) {
        updateVisibility();

        return true;
    }

    return false;
}

FramesNeededMap
PopAttract::getFramesNeeded(double time,
                            ViewIdx view)
{
    FramesNeededMap frames = NativeEffectBase::getFramesNeeded(time, view);
    FramesNeededMap::iterator targets = frames.find(1);

    // A substep falls between frames: the targets are read at the frames on either side.
    if (targets != frames.end()) {
        std::vector<RangeD> ranges;
        RangeD before;
        before.min = before.max = std::floor(time);
        ranges.push_back(before);
        if (std::ceil(time) != std::floor(time)) {
            RangeD after;
            after.min = after.max = std::ceil(time);
            ranges.push_back(after);
        }
        targets->second.clear();
        targets->second[view] = ranges;
    }

    return frames;
}

StatusEnum
PopAttract::renderGeometry(const GeoRenderActionArgs& args,
                           GeoDetailConstPtr* outputDetail,
                           std::string* errorMessage)
{
    using GeoAttribOps::valueAt;

    const PopForceCommonParams common = readCommonParams(args.time, args.view);
    PopAttractParams p;
    const int mode = valueAt<KnobChoice, int>(_mode, (int)p.mode, args.time, args.view);
    p.mode = mode == (int)ePopAttractModeTargets ? ePopAttractModeTargets : ePopAttractModeGoal;
    for (int d = 0; d < 3; ++d) {
        p.goal[(std::size_t)d] = valueAt<KnobDouble, double>(_goal, p.goal[(std::size_t)d], args.time, args.view, d);
    }
    const int match = valueAt<KnobChoice, int>(_match, (int)p.match, args.time, args.view);
    p.match = match == (int)ePopAttractMatchNearest ? ePopAttractMatchNearest : ePopAttractMatchId;
    p.strength = valueAt<KnobDouble, double>(_strength, p.strength, args.time, args.view);
    p.damping = valueAt<KnobDouble, double>(_damping, p.damping, args.time, args.view);

    GeoDetailConstPtr targets;
    if (p.mode == ePopAttractModeTargets) {
        const double before = std::floor(args.time);
        const double after = std::ceil(args.time);
        const GeoDetailConstPtr first = args.getInputDetail(1, before);
        const GeoDetailConstPtr second = (after != before) ? args.getInputDetail(1, after) : first;
        targets = popSourceInterpolate(first, second, args.time - before);
    }

    return renderForce(args, [&](GeoDetailBuilder& builder, PopForceResult* result, std::string* error) { return apply(builder, common, p, targets.get(), result, error); }, outputDetail, errorMessage);
}

NATRON_NAMESPACE_EXIT
