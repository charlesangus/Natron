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

#include "VDBReshapeSDF.h"

#include <cmath>
#include <exception>
#include <string>
#include <type_traits>
#include <vector>

#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Geometry/GeoNodeKnobUtils.h"

NATRON_NAMESPACE_ENTER

namespace {

openvdb::math::BiasedGradientScheme
renormScheme(VDBReshapeSDFAccuracyEnum accuracy)
{
    switch (accuracy) {
    case eVDBReshapeSDFAccuracyFirst:
        return openvdb::math::FIRST_BIAS;
    case eVDBReshapeSDFAccuracySecond:
        return openvdb::math::SECOND_BIAS;
    case eVDBReshapeSDFAccuracyThird:
        return openvdb::math::THIRD_BIAS;
    case eVDBReshapeSDFAccuracyWeno5:
        return openvdb::math::WENO5_BIAS;
    case eVDBReshapeSDFAccuracyHjWeno5:
        return openvdb::math::HJWENO5_BIAS;
    }

    return openvdb::math::FIRST_BIAS;
}

} // anonymous namespace

bool
VDBReshapeSDF::apply(GeoDetailBuilder& builder,
                     const VDBReshapeSDFParams& params,
                     const GeoDetail* mask,
                     VDBNotes* notes,
                     std::string* error)
{
    const double amount = params.useWorldSpaceForOffset ? params.worldOffset : params.voxelOffset;
    if (!std::isfinite(amount)) {
        return vdbFail(error, "The offset must be a finite number.");
    }

    return vdbFilterSdfs(builder, params.filter, mask, notes, error, [&](auto& filter, const openvdb::FloatGrid* alpha, double voxelSize) {
        using ValueT = typename std::decay_t<decltype(filter)>::ValueType;
        filter.setSpatialScheme(renormScheme(params.renormAccuracy));
        // LevelSetFilter::offset() adds to the distances, so a positive offset moves the surface in.
        const ValueT distance = ValueT(params.useWorldSpaceForOffset ? amount : amount * voxelSize);
        const auto dilate = [&] {
            filter.offset(-distance, alpha);
        };
        const auto erode = [&] {
            filter.offset(distance, alpha);
        };
        switch (params.operation) {
        case eVDBReshapeSDFOperationDilate:
            dilate();
            break;
        case eVDBReshapeSDFOperationErode:
            erode();
            break;
        case eVDBReshapeSDFOperationOpen:
            erode();
            dilate();
            break;
        case eVDBReshapeSDFOperationClose:
            dilate();
            erode();
            break;
        }
    });
}

VDBReshapeSDF::VDBReshapeSDF(NodePtr node)
    : NativeEffectBase(node)
{
}

VDBReshapeSDF::~VDBReshapeSDF()
{
}

const NodeSpec*
VDBReshapeSDF::nodeSpec() const
{
    return staticNodeSpec<kNodeSpec>();
}

void
VDBReshapeSDF::initializeKnobs()
{
    const VDBReshapeSDFParams defaults;
    KnobPagePtr page = createKnob<KnobPage>(tr("Controls").toStdString());

    _filter.createSelection(this, page,
                            tr("The VDB primitives to reshape, by name: space-separated globs, ^ in front of one to "
                               "leave out what it matches. Only SDFs of float or double values are reshaped.")
                                .toStdString());
    {
        std::vector<ChoiceOption> operations;
        operations.push_back(ChoiceOption("dilate", tr("Dilate").toStdString(),
                                          tr("Move the surface out along its normals by the offset.").toStdString()));
        operations.push_back(ChoiceOption("erode", tr("Erode").toStdString(),
                                          tr("Move the surface in along its normals by the offset.").toStdString()));
        operations.push_back(ChoiceOption("open", tr("Open").toStdString(),
                                          tr("Erode, then dilate by the same offset: islands and ridges thinner than "
                                             "twice the offset disappear.")
                                              .toStdString()));
        operations.push_back(ChoiceOption("close", tr("Close").toStdString(),
                                          tr("Dilate, then erode by the same offset: holes and gaps narrower than "
                                             "twice the offset fill in.")
                                              .toStdString()));
        _operation = geoAddChoiceKnob(this, page, tr("Operation").toStdString(), kVDBReshapeSDFParamOperation,
                                      tr("How the surface is reshaped.").toStdString(), operations,
                                      int(defaults.operation));
    }
    _filter.createUniformScaling(this, page);
    _useWorldSpaceForOffset = geoAddBoolKnob(this, page, tr("Use World Space For Offset").toStdString(),
                                             kVDBReshapeSDFParamUseWorldSpaceForOffset,
                                             tr("Give the offset in world units as World Offset instead of in voxels as "
                                                "Voxel Offset.")
                                                 .toStdString(),
                                             defaults.useWorldSpaceForOffset);
    KnobDoublePtr voxelOffset = geoAddDoubleKnob(this, page, tr("Voxel Offset").toStdString(), kVDBReshapeSDFParamVoxelOffset,
                                                 tr("How far the surface moves, in voxels.").toStdString(),
                                                 defaults.voxelOffset, 0., 10.);
    _voxelOffset = voxelOffset;
    KnobDoublePtr worldOffset = geoAddDoubleKnob(this, page, tr("World Offset").toStdString(), kVDBReshapeSDFParamWorldOffset,
                                                 tr("How far the surface moves, in world units.").toStdString(),
                                                 defaults.worldOffset, 0., 1.);
    _worldOffset = worldOffset;
    {
        std::vector<ChoiceOption> schemes;
        schemes.push_back(ChoiceOption("first", tr("First Order").toStdString(), tr("Fastest.").toStdString()));
        schemes.push_back(ChoiceOption("second", tr("Second Order").toStdString(), ""));
        schemes.push_back(ChoiceOption("third", tr("Third Order").toStdString(), ""));
        schemes.push_back(ChoiceOption("weno5", tr("Fifth Order WENO").toStdString(), ""));
        schemes.push_back(ChoiceOption("hjweno5", tr("Fifth Order HJ WENO").toStdString(),
                                       tr("Most accurate, slowest.").toStdString()));
        _renormAccuracy = geoAddChoiceKnob(this, page, tr("Renorm Accuracy").toStdString(), kVDBReshapeSDFParamRenormAccuracy,
                                           tr("The scheme that restores the distances after each step of the move. "
                                              "Later ones are slower and more accurate.")
                                               .toStdString(),
                                           schemes, int(defaults.renormAccuracy));
    }
    _filter.createMaskAndTrim(this, page);

    updateVisibility();
} // VDBReshapeSDF::initializeKnobs

void
VDBReshapeSDF::updateVisibility()
{
    _filter.updateVisibility();
    const KnobBoolPtr world = _useWorldSpaceForOffset.lock();
    const bool inWorld = world && world->getValue();
    geoSetKnobVisible(_voxelOffset, !inWorld);
    geoSetKnobVisible(_worldOffset, inWorld);
}

void
VDBReshapeSDF::onKnobsLoaded()
{
    updateVisibility();
}

bool
VDBReshapeSDF::knobChanged(KnobI* k,
                           ValueChangedReasonEnum /*reason*/,
                           ViewSpec /*view*/,
                           double /*time*/,
                           bool /*originatedFromMainThread*/)
{
    const KnobBoolPtr world = _useWorldSpaceForOffset.lock();
    if (_filter.drivesVisibility(k) || (world && (k == world.get()))) {
        updateVisibility();

        return true;
    }

    return false;
}

VDBReshapeSDFParams
VDBReshapeSDF::readParams(double time,
                          ViewSpec view) const
{
    VDBReshapeSDFParams p;
    p.filter = _filter.read(time, view);
    const int operation = geoKnobValueAt<int>(_operation, int(p.operation), time, view);
    if ((operation >= eVDBReshapeSDFOperationDilate) && (operation <= eVDBReshapeSDFOperationClose)) {
        p.operation = VDBReshapeSDFOperationEnum(operation);
    }
    p.useWorldSpaceForOffset = geoKnobValueAt<bool>(_useWorldSpaceForOffset, p.useWorldSpaceForOffset, time, view);
    p.voxelOffset = geoKnobValueAt<double>(_voxelOffset, p.voxelOffset, time, view);
    p.worldOffset = geoKnobValueAt<double>(_worldOffset, p.worldOffset, time, view);
    const int accuracy = geoKnobValueAt<int>(_renormAccuracy, int(p.renormAccuracy), time, view);
    if ((accuracy >= eVDBReshapeSDFAccuracyFirst) && (accuracy <= eVDBReshapeSDFAccuracyHjWeno5)) {
        p.renormAccuracy = VDBReshapeSDFAccuracyEnum(accuracy);
    }

    return p;
}

StatusEnum
VDBReshapeSDF::renderGeometry(const GeoRenderActionArgs& args,
                              GeoDetailConstPtr* outputDetail,
                              std::string* errorMessage)
{
    const VDBReshapeSDFParams params = readParams(args.time, args.view);
    const GeoDetailConstPtr mask = args.getInputDetail(1);
    VDBNotes notes;
    const StatusEnum status = renderGeometryFromInput(args, 0, [&](GeoDetailBuilder& detail, std::string* error) {
        try {
            return apply(detail, params, mask.get(), &notes, error) ? eStatusOK : eStatusFailed;
        } catch (const std::exception& e) {
            if (error) {
                *error = e.what();
            }

            return eStatusFailed;
        } }, outputDetail, errorMessage);
    if (status == eStatusOK) {
        const NodePtr node = getNode();
        if (!notes.warnings.empty()) {
            notes.warnings.insert(notes.warnings.end(), notes.info.begin(), notes.info.end());
            setPersistentMessage(eMessageTypeWarning, geoJoinNotes(notes.warnings));
        } else if (!notes.info.empty() && node) {
            node->setQuietInfoMessage(geoJoinNotes(notes.info));
        } else {
            clearPersistentMessage(false);
        }
    }

    return status;
}

NATRON_NAMESPACE_EXIT
