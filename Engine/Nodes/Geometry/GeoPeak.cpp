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

#include "GeoPeak.h"

#include <array>
#include <cmath>
#include <cstddef>
#include <exception>
#include <memory>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include <QString>

#include "Engine/KnobTypes.h"
#include "Engine/Nodes/Geometry/GeoAttribOpsCommon.h"
#include "Engine/Nodes/Geometry/GeoInterpolate.h"
#include "Engine/Nodes/Geometry/GeoNormals.h"

NATRON_NAMESPACE_ENTER

namespace {

template <typename T>
T
valueAt(const std::weak_ptr<Knob<T>>& knob,
        T fallback,
        double time,
        ViewSpec view)
{
    if (const std::shared_ptr<Knob<T>> locked = knob.lock()) {
        return locked->getValueAtTime(time, 0, view);
    }

    return fallback;
}

bool
computePointNormals(GeoDetailBuilder& builder,
                    std::string* error)
{
    GeoNormalsParams normals;
    normals.target = eGeoNormalsTargetPoints;
    normals.weighting = eGeoNormalsWeightingArea;

    return GeoNormals::computeNormals(builder, normals, error);
}
} // anonymous namespace

bool
GeoPeak::peak(GeoDetailBuilder& builder,
              const GeoPeakParams& params,
              std::string* error)
{
    GeoElementMask selected;
    if (!geoSelectElements(builder.detail(), eGeoAttribClassPoint, params.group, &selected, error)) {
        return false;
    }
    const bool hadPointNormals = builder.detail().findAttribute(eGeoAttribClassPoint, "N") != nullptr;

    // Normals computed for the move alone live in a copy so the output keeps no N it did not have.
    GeoDetailBuilder scratch(builder.detail());
    const bool useStored = params.usePointNormals && hadPointNormals;
    if (!useStored && !computePointNormals(scratch, error)) {
        return false;
    }
    const GeoAttribute* normals = scratch.detail().findAttribute(eGeoAttribClassPoint, "N");
    if (!normals || normals->isArray() || normals->tupleSize() != 3 || (normals->storage() != eGeoStorageFloat32 && normals->storage() != eGeoStorageFloat64)) {
        if (error) {
            *error = "GeoPeak: the point attribute N must be a float vector of three components";
        }

        return false;
    }

    const GeoDetail& detail = builder.detail();
    std::vector<std::pair<std::size_t, std::array<double, 3>>> moves;
    for (const std::size_t p : geoLiveOffsets(detail.pointMap())) {
        if (p >= selected.size() || !selected[p] || std::size_t(normals->size()) <= p) {
            continue;
        }
        std::array<double, 3> n { 0., 0., 0. };
        geoReadNumeric(*normals, p, n);
        const double length = std::sqrt(n[0] * n[0] + n[1] * n[1] + n[2] * n[2]);
        if (!(length > 0.)) {
            continue;
        }
        const std::array<double, 3> position = detail.pointPosition(GeoOffset(p));
        const double scale = params.distance / length;
        moves.push_back({ p, { position[0] + n[0] * scale, position[1] + n[1] * scale, position[2] + n[2] * scale } });
    }
    for (const auto& [p, position] : moves) {
        builder.setPointPosition(GeoOffset(p), position[0], position[1], position[2]);
    }
    if (params.updateNormals && hadPointNormals) {
        return computePointNormals(builder, error);
    }

    return true;
}

GeoPeak::GeoPeak(NodePtr node)
    : NativeEffectBase(node)
{
}

GeoPeak::~GeoPeak()
{
}

const NodeSpec*
GeoPeak::nodeSpec() const
{
    return staticNodeSpec<kNodeSpec>();
}

void
GeoPeak::initializeKnobs()
{
    KnobPagePtr page = createKnob<KnobPage>(tr("Controls").toStdString());

    KnobStringPtr group = createKnob<KnobString>(tr("Group").toStdString());
    group->setName(kGeoPeakParamGroup);
    group->setHintToolTip(tr("The points to move: element numbers and ranges (0-10, 0-20:2), group names or globs, "
                             "* for everything, @attribute comparisons, and the prefixes ! (everything the term does not "
                             "select) and ^ (remove the term's elements). Blank means every point.")
                              .toStdString());
    group->setAnimationEnabled(false);
    page->addKnob(group);
    GeoAttribOps::geoOpsAddSeparator(this, page, "groupSeparator");
    _group = group;

    KnobDoublePtr distance = createKnob<KnobDouble>(tr("Distance").toStdString());
    distance->setName(kGeoPeakParamDistance);
    distance->setHintToolTip(tr("How far each point moves along its normal. Negative values move it the other way.").toStdString());
    distance->setDefaultValue(0.1);
    distance->setDisplayMinimum(-1.);
    distance->setDisplayMaximum(1.);
    page->addKnob(distance);
    _distance = distance;

    KnobBoolPtr use = createKnob<KnobBool>(tr("Use Point Normals").toStdString());
    use->setName(kGeoPeakParamUsePointNormals);
    use->setHintToolTip(tr("Moves along the point attribute N when the geometry has one. Without N, or with this off, the normals "
                           "are computed from the polygons, area weighted, and not added to the output.")
                            .toStdString());
    use->setDefaultValue(true);
    use->setAnimationEnabled(false);
    page->addKnob(use);
    _usePointNormals = use;

    KnobBoolPtr update = createKnob<KnobBool>(tr("Update Normals").toStdString());
    update->setName(kGeoPeakParamUpdateNormals);
    update->setHintToolTip(tr("Recomputes the point attribute N from the moved polygons. Has no effect when the geometry "
                              "has no point N.")
                               .toStdString());
    update->setDefaultValue(true);
    update->setAnimationEnabled(false);
    page->addKnob(update);
    _updateNormals = update;
}

StatusEnum
GeoPeak::renderGeometry(const GeoRenderActionArgs& args,
                        GeoDetailConstPtr* outputDetail,
                        std::string* errorMessage)
{
    GeoPeakParams p;
    p.group = valueAt<std::string>(_group, p.group, args.time, args.view);
    p.distance = valueAt<double>(_distance, p.distance, args.time, args.view);
    p.usePointNormals = valueAt<bool>(_usePointNormals, p.usePointNormals, args.time, args.view);
    p.updateNormals = valueAt<bool>(_updateNormals, p.updateNormals, args.time, args.view);

    return renderGeometryFromInput(args, 0, [&p](GeoDetailBuilder& detail, std::string* error) {
        try {
            return peak(detail, p, error) ? eStatusOK : eStatusFailed;
        } catch (const std::exception& e) {
            if (error) {
                *error = e.what();
            }

            return eStatusFailed;
        } }, outputDetail, errorMessage);
}

NATRON_NAMESPACE_EXIT
