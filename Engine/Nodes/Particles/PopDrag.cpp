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

#include "PopDrag.h"

#include <QtCore/QString>

#include "Engine/KnobTypes.h"
#include "Engine/Nodes/Geometry/GeoAttribOpsCommon.h"

NATRON_NAMESPACE_ENTER

bool
PopDrag::apply(GeoDetailBuilder& builder,
               const PopForceCommonParams& common,
               const PopDragParams& params,
               PopForceResult* result,
               std::string* error)
{
    return popForceApply(builder, common, ePopForceWritesForce, [&params](const PopForcePoint& point, float* force) {
        const double k = point.scale * params.drag;
        for (int c = 0; c < 3; ++c) {
            force[c] -= (float)(k * (double)point.velocity[c]);
        } }, result, error);
}

ParticleGpuStatusEnum
PopDrag::recordGpu(ParticleGpuState& state,
                   gpu::GpuRecordContext& context,
                   const PopForceCommonParams& common,
                   const PopDragParams& params,
                   std::string* error)
{
    PopGpuDispatch dispatch;
    dispatch.kernel = ePopGpuKernelDrag;
    dispatch.values[0] = (float)params.drag;

    return PopForceCommon::recordGpu(state, context, common, dispatch, error);
}

bool
PopDrag::gpuFormRuns(double time,
                     ViewSpec view,
                     std::string* reason) const
{
    return commonGpuFormRuns(time, view, reason);
}

ParticleGpuStatusEnum
PopDrag::recordGpuForm(ParticleGpuState& state,
                       gpu::GpuRecordContext& context,
                       double time,
                       ViewSpec view,
                       bool /*byPassCache*/,
                       std::string* error) const
{
    return recordGpu(state, context, readCommonParams(time, view), readParams(time, view), error);
}

PopDrag::PopDrag(NodePtr node)
    : PopForceNode(node)
{
}

PopDrag::~PopDrag()
{
}

const NodeSpec*
PopDrag::nodeSpec() const
{
    return staticNodeSpec<kNodeSpec>();
}

void
PopDrag::initializeKnobs()
{
    KnobPagePtr page = createKnob<KnobPage>(tr("Controls").toStdString());

    addCommonKnobs(page, tr("the drag"));

    _drag = GeoAttribOps::geoOpsAddDoubleKnob(this, page, tr("Drag"), kPopDragParamDrag,
                                              tr("The force against the motion per unit of velocity. A particle of mass m "
                                                 "loses about two thirds of its speed in m / Drag seconds. 0 leaves the "
                                                 "particles alone; a negative value speeds them up."),
                                              1, PopDragParams().drag, 0., 10.);
}

PopDragParams
PopDrag::readParams(double time,
                    ViewSpec view) const
{
    PopDragParams p;
    p.drag = GeoAttribOps::valueAt<KnobDouble, double>(_drag, p.drag, time, view);

    return p;
}

StatusEnum
PopDrag::renderGeometry(const GeoRenderActionArgs& args,
                        GeoDetailConstPtr* outputDetail,
                        std::string* errorMessage)
{
    const PopForceCommonParams common = readCommonParams(args.time, args.view);
    const PopDragParams p = readParams(args.time, args.view);

    return renderForce(args, [&](GeoDetailBuilder& builder, PopForceResult* result, std::string* error) { return apply(builder, common, p, result, error); }, outputDetail, errorMessage);
}

NATRON_NAMESPACE_EXIT
