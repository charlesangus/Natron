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

#include "ParticleDrag.h"

#include <QtCore/QString>

#include "Engine/KnobTypes.h"
#include "Engine/Nodes/Geometry/GeoAttribOpsCommon.h"

NATRON_NAMESPACE_ENTER

bool
ParticleDrag::apply(GeoDetailBuilder& builder,
                    const ParticleForceCommonParams& common,
                    const ParticleDragParams& params,
                    ParticleForceResult* result,
                    std::string* error)
{
    return particleForceApply(builder, common, eParticleForceWritesForce, [&params](const ParticleForcePoint& point, float* force) {
        const double k = point.scale * params.drag;
        for (int c = 0; c < 3; ++c) {
            force[c] -= (float)(k * (double)point.velocity[c]);
        } }, result, error);
}

ParticleGpuStatusEnum
ParticleDrag::recordGpu(ParticleGpuState& state,
                        gpu::GpuRecordContext& context,
                        const ParticleForceCommonParams& common,
                        const ParticleDragParams& params,
                        std::string* error)
{
    ParticleGpuDispatch dispatch;
    dispatch.kernel = eParticleGpuKernelDrag;
    dispatch.values[0] = (float)params.drag;

    return ParticleForceCommon::recordGpu(state, context, common, dispatch, error);
}

bool
ParticleDrag::gpuFormRuns(double time,
                          ViewSpec view,
                          std::string* reason) const
{
    return commonGpuFormRuns(time, view, reason);
}

ParticleGpuStatusEnum
ParticleDrag::recordGpuForm(ParticleGpuState& state,
                            gpu::GpuRecordContext& context,
                            double time,
                            ViewSpec view,
                            bool /*byPassCache*/,
                            std::string* error) const
{
    return recordGpu(state, context, readCommonParams(time, view), readParams(time, view), error);
}

ParticleDrag::ParticleDrag(NodePtr node)
    : ParticleForceNode(node)
{
}

ParticleDrag::~ParticleDrag()
{
}

const NodeSpec*
ParticleDrag::nodeSpec() const
{
    return staticNodeSpec<kNodeSpec>();
}

void
ParticleDrag::initializeKnobs()
{
    KnobPagePtr page = createKnob<KnobPage>(tr("Controls").toStdString());

    addCommonKnobs(page, tr("the drag"));

    _drag = GeoAttribOps::geoOpsAddDoubleKnob(this, page, tr("Drag"), kParticleDragParamDrag,
                                              tr("The force against the motion per unit of velocity. A particle of mass m "
                                                 "loses about two thirds of its speed in m / Drag seconds. 0 leaves the "
                                                 "particles alone; a negative value speeds them up."),
                                              1, ParticleDragParams().drag, 0., 10.);
}

ParticleDragParams
ParticleDrag::readParams(double time,
                         ViewSpec view) const
{
    ParticleDragParams p;
    p.drag = GeoAttribOps::valueAt<KnobDouble, double>(_drag, p.drag, time, view);

    return p;
}

StatusEnum
ParticleDrag::renderGeometry(const GeoRenderActionArgs& args,
                             GeoDetailConstPtr* outputDetail,
                             std::string* errorMessage)
{
    const ParticleForceCommonParams common = readCommonParams(args.time, args.view);
    const ParticleDragParams p = readParams(args.time, args.view);

    return renderForce(args, [&](GeoDetailBuilder& builder, ParticleForceResult* result, std::string* error) { return apply(builder, common, p, result, error); }, outputDetail, errorMessage);
}

NATRON_NAMESPACE_EXIT
