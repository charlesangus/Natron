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

#include "ParticleSpeedLimit.h"

#include <algorithm>
#include <cmath>

#include <QtCore/QString>

#include "Engine/KnobTypes.h"
#include "Engine/Nodes/Geometry/GeoAttribOpsCommon.h"

NATRON_NAMESPACE_ENTER

bool
ParticleSpeedLimit::apply(GeoDetailBuilder& builder,
                          const ParticleForceCommonParams& common,
                          const ParticleSpeedLimitParams& params,
                          ParticleForceResult* result,
                          std::string* error)
{
    return particleForceApply(builder, common, eParticleForceWritesVelocity, [&params](const ParticleForcePoint& point, float* v) {
        const double speed = std::sqrt((double)v[0] * v[0] + (double)v[1] * v[1] + (double)v[2] * v[2]);
        // A particle at rest has no direction to speed up along.
        if (!(speed > 0.) || !std::isfinite(speed)) {
            return;
        }
        const double blend = std::min(std::max(point.scale, 0.), 1.);
        if (!(blend > 0.)) {
            return;
        }
        const double low = params.planar ? params.pixelMinimumSpeed : params.minimumSpeed;
        const double high = params.planar ? params.pixelMaximumSpeed : params.maximumSpeed;
        double target = speed;
        if (target < low) {
            target = low;
        }
        // The maximum wins when the limits cross.
        if (target > high) {
            target = std::max(high, 0.);
        }
        if (target == speed) {
            return;
        }
        // Mixing two vectors along the same direction mixes their lengths.
        const double k = 1. + blend * (target / speed - 1.);
        for (int c = 0; c < 3; ++c) {
            v[c] = (float)((double)v[c] * k);
        } }, result, error);
}

ParticleGpuStatusEnum
ParticleSpeedLimit::recordGpu(ParticleGpuState& state,
                              gpu::GpuRecordContext& context,
                              const ParticleForceCommonParams& common,
                              const ParticleSpeedLimitParams& params,
                              std::string* error)
{
    ParticleGpuDispatch dispatch;
    dispatch.kernel = eParticleGpuKernelSpeedLimit;
    dispatch.values[0] = (float)(params.planar ? params.pixelMinimumSpeed : params.minimumSpeed);
    dispatch.values[1] = (float)(params.planar ? params.pixelMaximumSpeed : params.maximumSpeed);

    return ParticleForceCommon::recordGpu(state, context, common, dispatch, error);
}

bool
ParticleSpeedLimit::gpuFormRuns(double time,
                                ViewSpec view,
                                std::string* reason) const
{
    return commonGpuFormRuns(time, view, reason);
}

ParticleGpuStatusEnum
ParticleSpeedLimit::recordGpuForm(ParticleGpuState& state,
                                  gpu::GpuRecordContext& context,
                                  double time,
                                  ViewSpec view,
                                  bool /*byPassCache*/,
                                  std::string* error) const
{
    return recordGpu(state, context, readCommonParams(time, view), readParams(time, view), error);
}

ParticleSpeedLimit::ParticleSpeedLimit(NodePtr node)
    : ParticleForceNode(node)
{
}

ParticleSpeedLimit::~ParticleSpeedLimit()
{
}

const NodeSpec*
ParticleSpeedLimit::nodeSpec() const
{
    return staticNodeSpec<kNodeSpec>();
}

void
ParticleSpeedLimit::initializeKnobs()
{
    KnobPagePtr page = createKnob<KnobPage>(tr("Controls").toStdString());

    addCommonKnobs(page, tr("the limits"),
                   tr("A point attribute with one component, such as a float, that blends each particle between its "
                      "own speed (0, the limits are off for it) and its limited speed (1, or more), particle by "
                      "particle. Blank applies the limits in full everywhere. An attribute that does not exist is an "
                      "error."));

    const ParticleSpeedLimitParams defaults;
    _minimumSpeed = GeoAttribOps::geoOpsAddDoubleKnob(this, page, tr("Minimum Speed"), kParticleSpeedLimitParamMinimumSpeed,
                                                      tr("The slowest a moving particle may go in a solver whose Space is 3D, in "
                                                         "scene units per second. Slower particles are sped up along their "
                                                         "direction; a particle at rest stays at rest. 0 for no minimum."),
                                                      1, defaults.minimumSpeed, 0., 10.);
    _pixelMinimumSpeed = GeoAttribOps::geoOpsAddDoubleKnob(this, page, tr("Pixel Minimum Speed"), kParticleSpeedLimitParamPixelMinimumSpeed,
                                                           tr("The slowest a moving particle may go in a solver whose Space is 2D, in "
                                                              "pixels per second. Slower particles are sped up along their "
                                                              "direction; a particle at rest stays at rest. 0 for no minimum."),
                                                           1, defaults.pixelMinimumSpeed, 0., 5000.);
    _maximumSpeed = GeoAttribOps::geoOpsAddDoubleKnob(this, page, tr("Maximum Speed"), kParticleSpeedLimitParamMaximumSpeed,
                                                      tr("The fastest a particle may go in a solver whose Space is 3D, in "
                                                         "scene units per second. Faster particles are slowed along their "
                                                         "direction. When it is below Minimum Speed it wins."),
                                                      1, defaults.maximumSpeed, 0., 100.);
    _pixelMaximumSpeed = GeoAttribOps::geoOpsAddDoubleKnob(this, page, tr("Pixel Maximum Speed"), kParticleSpeedLimitParamPixelMaximumSpeed,
                                                           tr("The fastest a particle may go in a solver whose Space is 2D, in "
                                                              "pixels per second. Faster particles are slowed along their "
                                                              "direction. When it is below Minimum Speed it wins."),
                                                           1, defaults.pixelMaximumSpeed, 0., 5000.);
}

ParticleSpeedLimitParams
ParticleSpeedLimit::readParams(double time,
                               ViewSpec view) const
{
    ParticleSpeedLimitParams p;
    p.minimumSpeed = GeoAttribOps::valueAt<KnobDouble, double>(_minimumSpeed, p.minimumSpeed, time, view);
    p.pixelMinimumSpeed = GeoAttribOps::valueAt<KnobDouble, double>(_pixelMinimumSpeed, p.pixelMinimumSpeed, time, view);
    p.maximumSpeed = GeoAttribOps::valueAt<KnobDouble, double>(_maximumSpeed, p.maximumSpeed, time, view);
    p.pixelMaximumSpeed = GeoAttribOps::valueAt<KnobDouble, double>(_pixelMaximumSpeed, p.pixelMaximumSpeed, time, view);
    p.planar = solverPlanar();

    return p;
}

StatusEnum
ParticleSpeedLimit::renderGeometry(const GeoRenderActionArgs& args,
                                   GeoDetailConstPtr* outputDetail,
                                   std::string* errorMessage)
{
    const ParticleForceCommonParams common = readCommonParams(args.time, args.view);
    const ParticleSpeedLimitParams p = readParams(args.time, args.view);

    return renderForce(args, [&](GeoDetailBuilder& builder, ParticleForceResult* result, std::string* error) { return apply(builder, common, p, result, error); }, outputDetail, errorMessage);
}

NATRON_NAMESPACE_EXIT
