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

#include "PopForce.h"

#include <QtCore/QString>

#include "Engine/KnobTypes.h"
#include "Engine/Nodes/Geometry/GeoAttribOpsCommon.h"

NATRON_NAMESPACE_ENTER

bool
PopForce::apply(GeoDetailBuilder& builder,
                const PopForceCommonParams& common,
                const PopForceParams& params,
                PopForceResult* result,
                std::string* error)
{
    return popForceApply(builder, common, ePopForceWritesForce, [&params](const PopForcePoint& point, float* force) {
        for (int c = 0; c < 3; ++c) {
            const std::size_t k = (std::size_t)c;
            force[c] += (float)(point.scale * ((double)point.mass * params.gravity[k] + params.force[k]));
        } }, result, error);
}

ParticleGpuStatusEnum
PopForce::recordGpu(ParticleGpuState& state,
                    gpu::GpuRecordContext& context,
                    const PopForceCommonParams& common,
                    const PopForceParams& params,
                    std::string* error)
{
    PopGpuDispatch dispatch;
    dispatch.kernel = ePopGpuKernelForce;
    for (std::size_t c = 0; c < 3; ++c) {
        dispatch.values[c] = (float)params.gravity[c];
        dispatch.values[4 + c] = (float)params.force[c];
    }

    return PopForceCommon::recordGpu(state, context, common, dispatch, error);
}

bool
PopForce::gpuFormRuns(double time,
                      ViewSpec view,
                      std::string* reason) const
{
    return commonGpuFormRuns(time, view, reason);
}

ParticleGpuStatusEnum
PopForce::recordGpuForm(ParticleGpuState& state,
                        gpu::GpuRecordContext& context,
                        double time,
                        ViewSpec view,
                        bool /*byPassCache*/,
                        std::string* error) const
{
    return recordGpu(state, context, readCommonParams(time, view), readParams(time, view), error);
}

PopForce::PopForce(NodePtr node)
    : PopForceNode(node)
{
}

PopForce::~PopForce()
{
}

const NodeSpec*
PopForce::nodeSpec() const
{
    return staticNodeSpec<kNodeSpec>();
}

void
PopForce::initializeKnobs()
{
    KnobPagePtr page = createKnob<KnobPage>(tr("Controls").toStdString());

    addCommonKnobs(page, tr("the force"));

    const PopForceParams defaults;
    KnobDoublePtr gravity = GeoAttribOps::geoOpsAddDoubleKnob(this, page, tr("Gravity"), kPopForceParamGravity,
                                                              tr("An acceleration in units per second squared. Each particle "
                                                                 "takes its mass times it, so every particle falls alike "
                                                                 "whatever its mass. 0 for none."),
                                                              3, 0., -20., 20.);
    for (int d = 0; d < 3; ++d) {
        gravity->setDefaultValue(defaults.gravity[(std::size_t)d], d);
    }
    _gravity = gravity;

    _force = GeoAttribOps::geoOpsAddDoubleKnob(this, page, tr("Force"), kPopForceParamForce,
                                               tr("A constant force added to every particle. Divided by each particle's mass "
                                                  "when the solver moves it, so lighter particles move more."),
                                               3, 0., -20., 20.);
}

PopForceParams
PopForce::readParams(double time,
                     ViewSpec view) const
{
    PopForceParams p;
    for (int d = 0; d < 3; ++d) {
        const std::size_t k = (std::size_t)d;
        p.gravity[k] = GeoAttribOps::valueAt<KnobDouble, double>(_gravity, p.gravity[k], time, view, d);
        p.force[k] = GeoAttribOps::valueAt<KnobDouble, double>(_force, p.force[k], time, view, d);
    }

    return p;
}

StatusEnum
PopForce::renderGeometry(const GeoRenderActionArgs& args,
                         GeoDetailConstPtr* outputDetail,
                         std::string* errorMessage)
{
    const PopForceCommonParams common = readCommonParams(args.time, args.view);
    const PopForceParams p = readParams(args.time, args.view);

    return renderForce(args, [&](GeoDetailBuilder& builder, PopForceResult* result, std::string* error) { return apply(builder, common, p, result, error); }, outputDetail, errorMessage);
}

NATRON_NAMESPACE_EXIT
