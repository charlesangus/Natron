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

#include "PopWind.h"

#include <QtCore/QString>

#include "Engine/KnobTypes.h"
#include "Engine/Nodes/Geometry/GeoAttribOpsCommon.h"

NATRON_NAMESPACE_ENTER

bool
PopWind::apply(GeoDetailBuilder& builder,
               const PopForceCommonParams& common,
               const PopWindParams& params,
               PopForceResult* result,
               std::string* error)
{
    return popForceApply(builder, common, ePopForceWritesForce, [&params](const PopForcePoint& point, float* force) {
        const double k = point.scale * params.airResistance;
        for (int c = 0; c < 3; ++c) {
            force[c] += (float)(k * (params.wind[(std::size_t)c] - (double)point.velocity[c]));
        } }, result, error);
}

ParticleGpuStatusEnum
PopWind::recordGpu(ParticleGpuState& state,
                   gpu::GpuRecordContext& context,
                   const PopForceCommonParams& common,
                   const PopWindParams& params,
                   std::string* error)
{
    PopGpuDispatch dispatch;
    dispatch.kernel = ePopGpuKernelWind;
    for (std::size_t c = 0; c < 3; ++c) {
        dispatch.values[c] = (float)params.wind[c];
    }
    dispatch.values[3] = (float)params.airResistance;

    return PopForceCommon::recordGpu(state, context, common, dispatch, error);
}

bool
PopWind::gpuFormRuns(double time,
                     ViewSpec view,
                     std::string* reason) const
{
    return commonGpuFormRuns(time, view, reason);
}

ParticleGpuStatusEnum
PopWind::recordGpuForm(ParticleGpuState& state,
                       gpu::GpuRecordContext& context,
                       double time,
                       ViewSpec view,
                       bool /*byPassCache*/,
                       std::string* error) const
{
    return recordGpu(state, context, readCommonParams(time, view), readParams(time, view), error);
}

PopWind::PopWind(NodePtr node)
    : PopForceNode(node)
{
}

PopWind::~PopWind()
{
}

const NodeSpec*
PopWind::nodeSpec() const
{
    return staticNodeSpec<kNodeSpec>();
}

void
PopWind::initializeKnobs()
{
    KnobPagePtr page = createKnob<KnobPage>(tr("Controls").toStdString());

    addCommonKnobs(page, tr("the wind"));

    const PopWindParams defaults;
    KnobDoublePtr wind = GeoAttribOps::geoOpsAddDoubleKnob(this, page, tr("Wind"), kPopWindParamWind,
                                                           tr("The velocity of the air, in units per second. The particles "
                                                              "speed up or slow down until they move at it."),
                                                           3, 0., -10., 10.);
    for (int d = 0; d < 3; ++d) {
        wind->setDefaultValue(defaults.wind[(std::size_t)d], d);
    }
    _wind = wind;

    _airResistance = GeoAttribOps::geoOpsAddDoubleKnob(this, page, tr("Air Resistance"), kPopWindParamAirResistance,
                                                       tr("How strongly the particles are pulled to the wind's velocity: the "
                                                          "force is Air Resistance times the difference between the wind's "
                                                          "velocity and the particle's. A particle of mass m closes about "
                                                          "two thirds of that difference in m / Air Resistance seconds. 0 "
                                                          "leaves the particles alone."),
                                                       1, defaults.airResistance, 0., 10.);
}

PopWindParams
PopWind::readParams(double time,
                    ViewSpec view) const
{
    PopWindParams p;
    for (int d = 0; d < 3; ++d) {
        p.wind[(std::size_t)d] = GeoAttribOps::valueAt<KnobDouble, double>(_wind, p.wind[(std::size_t)d], time, view, d);
    }
    p.airResistance = GeoAttribOps::valueAt<KnobDouble, double>(_airResistance, p.airResistance, time, view);

    return p;
}

StatusEnum
PopWind::renderGeometry(const GeoRenderActionArgs& args,
                        GeoDetailConstPtr* outputDetail,
                        std::string* errorMessage)
{
    const PopForceCommonParams common = readCommonParams(args.time, args.view);
    const PopWindParams p = readParams(args.time, args.view);

    return renderForce(args, [&](GeoDetailBuilder& builder, PopForceResult* result, std::string* error) { return apply(builder, common, p, result, error); }, outputDetail, errorMessage);
}

NATRON_NAMESPACE_EXIT
