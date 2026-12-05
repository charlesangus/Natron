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

#include "PopSpeedLimit.h"

#include <algorithm>
#include <cmath>

#include <QtCore/QString>

#include "Engine/KnobTypes.h"
#include "Engine/Nodes/Geometry/GeoAttribOpsCommon.h"

NATRON_NAMESPACE_ENTER

bool
PopSpeedLimit::apply(GeoDetailBuilder& builder,
                     const PopForceCommonParams& common,
                     const PopSpeedLimitParams& params,
                     PopForceResult* result,
                     std::string* error)
{
    return popForceApply(builder, common, ePopForceWritesVelocity, [&params](const PopForcePoint& point, float* v) {
        const double speed = std::sqrt((double)v[0] * v[0] + (double)v[1] * v[1] + (double)v[2] * v[2]);
        // A particle at rest has no direction to speed up along.
        if (!(speed > 0.) || !std::isfinite(speed)) {
            return;
        }
        const double low = point.scale * params.minimumSpeed;
        const double high = point.scale * params.maximumSpeed;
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
        const double k = target / speed;
        for (int c = 0; c < 3; ++c) {
            v[c] = (float)((double)v[c] * k);
        } }, result, error);
}

PopSpeedLimit::PopSpeedLimit(NodePtr node)
    : PopForceNode(node)
{
}

PopSpeedLimit::~PopSpeedLimit()
{
}

const NodeSpec*
PopSpeedLimit::nodeSpec() const
{
    return staticNodeSpec<kNodeSpec>();
}

void
PopSpeedLimit::initializeKnobs()
{
    KnobPagePtr page = createKnob<KnobPage>(tr("Controls").toStdString());

    addCommonKnobs(page, tr("the limits"));

    const PopSpeedLimitParams defaults;
    _minimumSpeed = GeoAttribOps::geoOpsAddDoubleKnob(this, page, tr("Minimum Speed"), kPopSpeedLimitParamMinimumSpeed,
                                                      tr("The slowest a moving particle may go, in units per second. Slower "
                                                         "particles are sped up along their direction; a particle at rest "
                                                         "stays at rest. 0 for no minimum."),
                                                      1, defaults.minimumSpeed, 0., 10.);
    _maximumSpeed = GeoAttribOps::geoOpsAddDoubleKnob(this, page, tr("Maximum Speed"), kPopSpeedLimitParamMaximumSpeed,
                                                      tr("The fastest a particle may go, in units per second. Faster particles "
                                                         "are slowed along their direction. When it is below Minimum Speed it "
                                                         "wins."),
                                                      1, defaults.maximumSpeed, 0., 100.);
}

StatusEnum
PopSpeedLimit::renderGeometry(const GeoRenderActionArgs& args,
                              GeoDetailConstPtr* outputDetail,
                              std::string* errorMessage)
{
    const PopForceCommonParams common = readCommonParams(args.time, args.view);
    PopSpeedLimitParams p;
    p.minimumSpeed = GeoAttribOps::valueAt<KnobDouble, double>(_minimumSpeed, p.minimumSpeed, args.time, args.view);
    p.maximumSpeed = GeoAttribOps::valueAt<KnobDouble, double>(_maximumSpeed, p.maximumSpeed, args.time, args.view);

    return renderForce(args, [&](GeoDetailBuilder& builder, PopForceResult* result, std::string* error) { return apply(builder, common, p, result, error); }, outputDetail, errorMessage);
}

NATRON_NAMESPACE_EXIT
