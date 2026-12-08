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

#include "VDBSmoothSDF.h"

#include <exception>
#include <string>
#include <vector>

#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Geometry/GeoNodeKnobUtils.h"

NATRON_NAMESPACE_ENTER

bool
VDBSmoothSDF::apply(GeoDetailBuilder& builder,
                    const VDBSmoothSDFParams& params,
                    const GeoDetail* mask,
                    VDBNotes* notes,
                    std::string* error)
{
    if (params.filterVoxelRadius < 1) {
        return vdbFail(error, "The filter voxel radius must be at least 1.");
    }
    if (params.iterations < 0) {
        return vdbFail(error, "The iterations cannot be negative.");
    }

    return vdbFilterSdfs(builder, params.filter, mask, notes, error, [&](auto& filter, const openvdb::FloatGrid* alpha, double /*voxelSize*/) {
        for (int i = 0; i < params.iterations; ++i) {
            switch (params.operation) {
            case eVDBSmoothSDFOperationMean:
                filter.mean(params.filterVoxelRadius, alpha);
                break;
            case eVDBSmoothSDFOperationGaussian:
                filter.gaussian(params.filterVoxelRadius, alpha);
                break;
            case eVDBSmoothSDFOperationMedian:
                filter.median(params.filterVoxelRadius, alpha);
                break;
            case eVDBSmoothSDFOperationMeanCurvature:
                filter.meanCurvature(alpha);
                break;
            case eVDBSmoothSDFOperationLaplacian:
                filter.laplacian(alpha);
                break;
            }
        }
    });
}

VDBSmoothSDF::VDBSmoothSDF(NodePtr node)
    : NativeEffectBase(node)
{
}

VDBSmoothSDF::~VDBSmoothSDF()
{
}

const NodeSpec*
VDBSmoothSDF::nodeSpec() const
{
    return staticNodeSpec<kNodeSpec>();
}

void
VDBSmoothSDF::initializeKnobs()
{
    const VDBSmoothSDFParams defaults;
    KnobPagePtr page = createKnob<KnobPage>(tr("Controls").toStdString());

    _filter.createSelection(this, page,
                            tr("The VDB primitives to smooth, by name: space-separated globs, ^ in front of one to "
                               "leave out what it matches. Only SDFs of float or double values are smoothed.")
                                .toStdString());
    {
        std::vector<ChoiceOption> operations;
        operations.push_back(ChoiceOption("mean", tr("Mean").toStdString(),
                                          tr("The average of the distances in a cube around each voxel, a box blur.")
                                              .toStdString()));
        operations.push_back(ChoiceOption("gaussian", tr("Gaussian").toStdString(),
                                          tr("A gaussian-weighted average of the distances around each voxel.")
                                              .toStdString()));
        operations.push_back(ChoiceOption("median", tr("Median").toStdString(),
                                          tr("The middle value of the distances around each voxel, which removes "
                                             "spikes without letting them spread.")
                                              .toStdString()));
        operations.push_back(ChoiceOption("meanCurvature", tr("Mean Curvature Flow").toStdString(),
                                          tr("Move the surface along its normals by its mean curvature, flattening "
                                             "bumps and dents and leaving flat regions alone.")
                                              .toStdString()));
        operations.push_back(ChoiceOption("laplacian", tr("Laplacian Flow").toStdString(),
                                          tr("Move the surface along its normals by the Laplacian of the distances.")
                                              .toStdString()));
        _operation = geoAddChoiceKnob(this, page, tr("Operation").toStdString(), kVDBSmoothSDFParamOperation,
                                      tr("How the surface is smoothed.").toStdString(), operations,
                                      int(defaults.operation));
    }
    _filter.createUniformScaling(this, page);
    const auto addInt = [&](const QString& label, const char* name, const QString& toolTip, int value, int minimum,
                            int displayMaximum) {
        KnobIntPtr knob = geoAddKnob<KnobInt>(this, page, label.toStdString(), name, toolTip.toStdString());
        knob->setAnimationEnabled(true);
        knob->setDefaultValue(value);
        knob->setMinimum(minimum);
        knob->setDisplayMinimum(minimum);
        knob->setDisplayMaximum(displayMaximum);

        return knob;
    };
    _filterVoxelRadius = addInt(tr("Filter Voxel Radius"), kVDBSmoothSDFParamFilterVoxelRadius,
                                tr("How many voxels the Mean, Gaussian and Median filters reach on each side. They "
                                   "read a cube of voxels, so the work grows with the cube of the radius."),
                                defaults.filterVoxelRadius, 1, 5);
    _iterations = addInt(tr("Iterations"), kVDBSmoothSDFParamIterations,
                         tr("How many times the smoothing runs. 0 leaves the grids as they are."),
                         defaults.iterations, 0, 10);
    _filter.createMaskAndTrim(this, page);

    updateVisibility();
} // VDBSmoothSDF::initializeKnobs

void
VDBSmoothSDF::updateVisibility()
{
    _filter.updateVisibility();
    const KnobChoicePtr operation = _operation.lock();
    const int op = operation ? operation->getValue() : int(eVDBSmoothSDFOperationMean);
    geoSetKnobVisible(_filterVoxelRadius, op <= eVDBSmoothSDFOperationMedian);
}

void
VDBSmoothSDF::onKnobsLoaded()
{
    updateVisibility();
}

bool
VDBSmoothSDF::knobChanged(KnobI* k,
                          ValueChangedReasonEnum /*reason*/,
                          ViewSpec /*view*/,
                          double /*time*/,
                          bool /*originatedFromMainThread*/)
{
    const KnobChoicePtr operation = _operation.lock();
    if (_filter.drivesVisibility(k) || (operation && (k == operation.get()))) {
        updateVisibility();

        return true;
    }

    return false;
}

VDBSmoothSDFParams
VDBSmoothSDF::readParams(double time,
                         ViewSpec view) const
{
    VDBSmoothSDFParams p;
    p.filter = _filter.read(time, view);
    const int operation = geoKnobValueAt<int>(_operation, int(p.operation), time, view);
    if ((operation >= eVDBSmoothSDFOperationMean) && (operation <= eVDBSmoothSDFOperationLaplacian)) {
        p.operation = VDBSmoothSDFOperationEnum(operation);
    }
    p.filterVoxelRadius = geoKnobValueAt<int>(_filterVoxelRadius, p.filterVoxelRadius, time, view);
    p.iterations = geoKnobValueAt<int>(_iterations, p.iterations, time, view);

    return p;
}

StatusEnum
VDBSmoothSDF::renderGeometry(const GeoRenderActionArgs& args,
                             GeoDetailConstPtr* outputDetail,
                             std::string* errorMessage)
{
    const VDBSmoothSDFParams params = readParams(args.time, args.view);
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
