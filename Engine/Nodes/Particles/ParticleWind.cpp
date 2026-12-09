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

#include "ParticleWind.h"

#include <QtCore/QString>

#include "Engine/KnobTypes.h"
#include "Engine/Nodes/Geometry/GeoAttribOpsCommon.h"

NATRON_NAMESPACE_ENTER

bool
ParticleWind::apply(GeoDetailBuilder& builder,
                    const ParticleForceCommonParams& common,
                    const ParticleWindParams& params,
                    ParticleForceResult* result,
                    std::string* error)
{
    const std::array<double, 3>& wind = params.planar ? params.pixelWind : params.wind;

    return particleForceApply(builder, common, eParticleForceWritesForce, [&params, &wind](const ParticleForcePoint& point, float* force) {
        const double k = point.scale * params.airResistance;
        for (int c = 0; c < 3; ++c) {
            force[c] += (float)(k * (wind[(std::size_t)c] - (double)point.velocity[c]));
        } }, result, error);
}

ParticleGpuStatusEnum
ParticleWind::recordGpu(ParticleGpuState& state,
                        gpu::GpuRecordContext& context,
                        const ParticleForceCommonParams& common,
                        const ParticleWindParams& params,
                        std::string* error)
{
    ParticleGpuDispatch dispatch;
    dispatch.kernel = eParticleGpuKernelWind;
    const std::array<double, 3>& wind = params.planar ? params.pixelWind : params.wind;
    for (std::size_t c = 0; c < 3; ++c) {
        dispatch.values[c] = (float)wind[c];
    }
    dispatch.values[3] = (float)params.airResistance;

    return ParticleForceCommon::recordGpu(state, context, common, dispatch, error);
}

bool
ParticleWind::gpuFormRuns(double time,
                          ViewSpec view,
                          std::string* reason) const
{
    return commonGpuFormRuns(time, view, reason);
}

ParticleGpuStatusEnum
ParticleWind::recordGpuForm(ParticleGpuState& state,
                            gpu::GpuRecordContext& context,
                            double time,
                            ViewSpec view,
                            bool /*byPassCache*/,
                            std::string* error) const
{
    return recordGpu(state, context, readCommonParams(time, view), readParams(time, view), error);
}

ParticleWind::ParticleWind(NodePtr node)
    : ParticleForceNode(node)
{
}

ParticleWind::~ParticleWind()
{
}

const NodeSpec*
ParticleWind::nodeSpec() const
{
    return staticNodeSpec<kNodeSpec>();
}

void
ParticleWind::initializeKnobs()
{
    KnobPagePtr page = createKnob<KnobPage>(tr("Controls").toStdString());

    addCommonKnobs(page, tr("the wind"));

    const ParticleWindParams defaults;
    KnobDoublePtr wind = GeoAttribOps::geoOpsAddDoubleKnob(this, page, tr("Wind"), kParticleWindParamWind,
                                                           tr("The velocity of the air in a solver whose Space is 3D, in "
                                                              "scene units per second. The particles speed up or slow down "
                                                              "until they move at it."),
                                                           3, 0., -10., 10.);
    for (int d = 0; d < 3; ++d) {
        wind->setDefaultValue(defaults.wind[(std::size_t)d], d);
    }
    _wind = wind;

    KnobDoublePtr pixelWind = GeoAttribOps::geoOpsAddDoubleKnob(this, page, tr("Pixel Wind"), kParticleWindParamPixelWind,
                                                                tr("The velocity of the air in a solver whose Space is 2D, in "
                                                                   "pixels per second. The particles speed up or slow down "
                                                                   "until they move at it."),
                                                                3, 0., -500., 500.);
    for (int d = 0; d < 3; ++d) {
        pixelWind->setDefaultValue(defaults.pixelWind[(std::size_t)d], d);
    }
    _pixelWind = pixelWind;

    _airResistance = GeoAttribOps::geoOpsAddDoubleKnob(this, page, tr("Air Resistance"), kParticleWindParamAirResistance,
                                                       tr("How strongly the particles are pulled to the wind's velocity: the "
                                                          "force is Air Resistance times the difference between the wind's "
                                                          "velocity and the particle's. A particle of mass m closes about "
                                                          "two thirds of that difference in m / Air Resistance seconds. 0 "
                                                          "leaves the particles alone."),
                                                       1, defaults.airResistance, 0., 10.);
}

ParticleWindParams
ParticleWind::readParams(double time,
                         ViewSpec view) const
{
    ParticleWindParams p;
    for (int d = 0; d < 3; ++d) {
        p.wind[(std::size_t)d] = GeoAttribOps::valueAt<KnobDouble, double>(_wind, p.wind[(std::size_t)d], time, view, d);
        p.pixelWind[(std::size_t)d] = GeoAttribOps::valueAt<KnobDouble, double>(_pixelWind, p.pixelWind[(std::size_t)d], time, view, d);
    }
    p.planar = solverPlanar();
    p.airResistance = GeoAttribOps::valueAt<KnobDouble, double>(_airResistance, p.airResistance, time, view);

    return p;
}

StatusEnum
ParticleWind::renderGeometry(const GeoRenderActionArgs& args,
                             GeoDetailConstPtr* outputDetail,
                             std::string* errorMessage)
{
    const ParticleForceCommonParams common = readCommonParams(args.time, args.view);
    const ParticleWindParams p = readParams(args.time, args.view);

    return renderForce(args, [&](GeoDetailBuilder& builder, ParticleForceResult* result, std::string* error) { return apply(builder, common, p, result, error); }, outputDetail, errorMessage);
}

NATRON_NAMESPACE_EXIT
