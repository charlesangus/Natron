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

#include "ParticleAxisForce.h"

#include <cmath>

#include <QtCore/QString>

#include "Engine/KnobTypes.h"
#include "Engine/Nodes/Geometry/GeoAttribOpsCommon.h"

NATRON_NAMESPACE_ENTER

namespace {
typedef std::array<double, 3> Vec3;

// 1 up to radius, easing to 0 over falloff beyond it.
double
fade(double r,
     double radius,
     double falloff)
{
    if (r <= radius) {
        return 1.;
    }
    if (!(falloff > 0.)) {
        return 0.;
    }
    const double t = (r - radius) / falloff;
    if (t >= 1.) {
        return 0.;
    }

    return 1. - t * t * (3. - 2. * t);
}
} // anonymous namespace

bool
ParticleAxisForce::apply(GeoDetailBuilder& builder,
                         const ParticleForceCommonParams& common,
                         const ParticleAxisForceParams& params,
                         ParticleForceResult* result,
                         std::string* error)
{
    if (!common.enable) {
        return true;
    }
    const double length = std::sqrt(params.axis[0] * params.axis[0] + params.axis[1] * params.axis[1] + params.axis[2] * params.axis[2]);
    if (!(length > 0.) || !std::isfinite(length)) {
        if (error) {
            *error = "the axis must have a length";
        }

        return false;
    }
    const Vec3 a = { params.axis[0] / length, params.axis[1] / length, params.axis[2] / length };

    return particleForceApply(builder, common, eParticleForceWritesForce, [&](const ParticleForcePoint& point, float* force) {
        Vec3 d;
        for (std::size_t c = 0; c < 3; ++c) {
            d[c] = point.position[c] - params.center[c];
        }
        const double along = d[0] * a[0] + d[1] * a[1] + d[2] * a[2];
        Vec3 radial;
        for (std::size_t c = 0; c < 3; ++c) {
            radial[c] = d[c] - along * a[c];
        }
        const double r = std::sqrt(radial[0] * radial[0] + radial[1] * radial[1] + radial[2] * radial[2]);
        const double w = fade(r, params.radius, params.falloff);
        if (!(w > 0.)) {
            return;
        }
        Vec3 wind = { params.liftSpeed * a[0], params.liftSpeed * a[1], params.liftSpeed * a[2] };
        // On the axis there is no direction around it or toward it.
        if (r > 0.) {
            const Vec3 out = { radial[0] / r, radial[1] / r, radial[2] / r };
            const Vec3 around = { a[1] * out[2] - a[2] * out[1], a[2] * out[0] - a[0] * out[2], a[0] * out[1] - a[1] * out[0] };
            for (std::size_t c = 0; c < 3; ++c) {
                wind[c] += params.orbitSpeed * around[c] - params.suctionSpeed * out[c];
            }
        }
        // Fading the grip rather than the air leaves particles beyond the falloff untouched.
        const double k = point.scale * params.airResistance * w;
        for (int c = 0; c < 3; ++c) {
            force[c] += (float)(k * (wind[(std::size_t)c] - (double)point.velocity[c]));
        } }, result, error);
} // ParticleAxisForce::apply

ParticleGpuStatusEnum
ParticleAxisForce::recordGpu(ParticleGpuState& state,
                             gpu::GpuRecordContext& context,
                             const ParticleForceCommonParams& common,
                             const ParticleAxisForceParams& params,
                             std::string* error)
{
    if (!common.enable) {
        return eParticleGpuDone;
    }
    const double length = std::sqrt(params.axis[0] * params.axis[0] + params.axis[1] * params.axis[1] + params.axis[2] * params.axis[2]);
    if (!(length > 0.) || !std::isfinite(length)) {
        if (error) {
            *error = "the axis must have a length";
        }

        return eParticleGpuFailed;
    }
    ParticleGpuDispatch dispatch;
    dispatch.kernel = eParticleGpuKernelAxis;
    for (std::size_t c = 0; c < 3; ++c) {
        dispatch.values[c] = (float)params.center[c];
        dispatch.values[4 + c] = (float)(params.axis[c] / length);
    }
    dispatch.values[3] = (float)params.radius;
    dispatch.values[7] = (float)params.falloff;
    dispatch.values[8] = (float)params.orbitSpeed;
    dispatch.values[9] = (float)params.suctionSpeed;
    dispatch.values[10] = (float)params.liftSpeed;
    dispatch.values[11] = (float)params.airResistance;

    return ParticleForceCommon::recordGpu(state, context, common, dispatch, error);
}

bool
ParticleAxisForce::gpuFormRuns(double time,
                               ViewSpec view,
                               std::string* reason) const
{
    return commonGpuFormRuns(time, view, reason);
}

ParticleGpuStatusEnum
ParticleAxisForce::recordGpuForm(ParticleGpuState& state,
                                 gpu::GpuRecordContext& context,
                                 double time,
                                 ViewSpec view,
                                 bool /*byPassCache*/,
                                 std::string* error) const
{
    return recordGpu(state, context, readCommonParams(time, view), readParams(time, view), error);
}

ParticleAxisForce::ParticleAxisForce(NodePtr node)
    : ParticleForceNode(node)
{
}

ParticleAxisForce::~ParticleAxisForce()
{
}

const NodeSpec*
ParticleAxisForce::nodeSpec() const
{
    return staticNodeSpec<kNodeSpec>();
}

void
ParticleAxisForce::initializeKnobs()
{
    using namespace GeoAttribOps;

    KnobPagePtr page = createKnob<KnobPage>(tr("Controls").toStdString());

    addCommonKnobs(page, tr("the swirl"));

    const ParticleAxisForceParams defaults;
    _center = geoOpsAddDoubleKnob(this, page, tr("Center"), kParticleAxisForceParamCenter,
                                  tr("A point the axis passes through."),
                                  3, 0., -10., 10.);
    KnobDoublePtr axis = geoOpsAddDoubleKnob(this, page, tr("Axis"), kParticleAxisForceParamAxis,
                                             tr("The direction of the axis. Only its direction counts; a zero axis is an "
                                                "error. Orbit Speed turns counterclockwise looking down the axis from its "
                                                "tip, and Lift Speed goes toward the tip."),
                                             3, 0., -1., 1.);
    for (int d = 0; d < 3; ++d) {
        axis->setDefaultValue(defaults.axis[(std::size_t)d], d);
    }
    _axis = axis;
    _radius = geoOpsAddDoubleKnob(this, page, tr("Radius"), kParticleAxisForceParamRadius,
                                  tr("The distance from the axis within which the swirl is at full strength."),
                                  1, defaults.radius, 0., 10.);
    _falloff = geoOpsAddDoubleKnob(this, page, tr("Falloff"), kParticleAxisForceParamFalloff,
                                   tr("The width beyond Radius over which the swirl eases to nothing. 0 gives a hard edge "
                                      "at Radius."),
                                   1, defaults.falloff, 0., 10.);
    _orbitSpeed = geoOpsAddDoubleKnob(this, page, tr("Orbit Speed"), kParticleAxisForceParamOrbitSpeed,
                                      tr("The speed of the air around the axis, in units per second, the same at every "
                                         "distance within Radius. A negative value turns the other way."),
                                      1, defaults.orbitSpeed, -10., 10.);
    _suctionSpeed = geoOpsAddDoubleKnob(this, page, tr("Suction Speed"), kParticleAxisForceParamSuctionSpeed,
                                        tr("The speed of the air toward the axis, in units per second. A negative value "
                                           "blows the particles away from it."),
                                        1, defaults.suctionSpeed, -10., 10.);
    _liftSpeed = geoOpsAddDoubleKnob(this, page, tr("Lift Speed"), kParticleAxisForceParamLiftSpeed,
                                     tr("The speed of the air along the axis, toward its tip, in units per second."),
                                     1, defaults.liftSpeed, -10., 10.);
    _airResistance = geoOpsAddDoubleKnob(this, page, tr("Air Resistance"), kParticleAxisForceParamAirResistance,
                                         tr("How strongly the particles are pulled to the air's velocity, as in ParticleWind. "
                                            "Low values let the particles fly out of the swirl; high values make them "
                                            "follow it closely, and need more substeps on ParticleLoopEnd."),
                                         1, defaults.airResistance, 0., 10.);
}

ParticleAxisForceParams
ParticleAxisForce::readParams(double time,
                              ViewSpec view) const
{
    using GeoAttribOps::valueAt;

    ParticleAxisForceParams p;
    for (int d = 0; d < 3; ++d) {
        const std::size_t k = (std::size_t)d;
        p.center[k] = valueAt<KnobDouble, double>(_center, p.center[k], time, view, d);
        p.axis[k] = valueAt<KnobDouble, double>(_axis, p.axis[k], time, view, d);
    }
    p.radius = valueAt<KnobDouble, double>(_radius, p.radius, time, view);
    p.falloff = valueAt<KnobDouble, double>(_falloff, p.falloff, time, view);
    p.orbitSpeed = valueAt<KnobDouble, double>(_orbitSpeed, p.orbitSpeed, time, view);
    p.suctionSpeed = valueAt<KnobDouble, double>(_suctionSpeed, p.suctionSpeed, time, view);
    p.liftSpeed = valueAt<KnobDouble, double>(_liftSpeed, p.liftSpeed, time, view);
    p.airResistance = valueAt<KnobDouble, double>(_airResistance, p.airResistance, time, view);

    return p;
}

StatusEnum
ParticleAxisForce::renderGeometry(const GeoRenderActionArgs& args,
                                  GeoDetailConstPtr* outputDetail,
                                  std::string* errorMessage)
{
    const ParticleForceCommonParams common = readCommonParams(args.time, args.view);
    const ParticleAxisForceParams p = readParams(args.time, args.view);

    return renderForce(args, [&](GeoDetailBuilder& builder, ParticleForceResult* result, std::string* error) { return apply(builder, common, p, result, error); }, outputDetail, errorMessage);
}

NATRON_NAMESPACE_EXIT
