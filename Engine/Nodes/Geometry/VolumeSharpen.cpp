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

#include "VolumeSharpen.h"

#include <exception>
#include <limits>
#include <string>

#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Geometry/GeoNodeKnobUtils.h"

NATRON_NAMESPACE_ENTER

bool
VolumeSharpen::apply(GeoDetailBuilder& builder,
                     const VolumeSharpenParams& params,
                     const GeoDetail* mask,
                     VDBNotes* notes,
                     std::string* error,
                     const VolumeFilterExec& exec)
{
    return volumeFilterApply(builder, params.filter, &params, mask, notes, error, exec);
}

VolumeSharpen::VolumeSharpen(NodePtr node)
    : NativeEffectBase(node)
{
}

VolumeSharpen::~VolumeSharpen()
{
}

const NodeSpec*
VolumeSharpen::nodeSpec() const
{
    return staticNodeSpec<kNodeSpec>();
}

void
VolumeSharpen::initializeKnobs()
{
    const VolumeSharpenParams defaults;
    KnobPagePtr page = createKnob<KnobPage>(tr("Controls").toStdString());
    _filter.createFilter(this, page,
                         tr("The VDB primitives to sharpen, by name: space-separated globs, ^ in front of one to "
                            "leave out what it matches. Grids of float or double numbers or vectors that are not "
                            "SDFs are sharpened.")
                             .toStdString(),
                         tr("The radius, in Radius Units, of the blur each voxel is pushed away from. Larger radii "
                            "sharpen broader features. 0 leaves the grids as they are.")
                             .toStdString(),
                         tr("How many times the sharpening runs, each on the result of the last. 0 leaves the grids "
                            "as they are.")
                             .toStdString());
    {
        KnobDoublePtr knob = geoAddDoubleKnob(this, page, tr("Amount").toStdString(), kVolumeFilterParamAmount,
                                              tr("How far each voxel moves away from the blur, as a multiple of its "
                                                 "difference from it. Negative values blur instead.")
                                                  .toStdString(),
                                              defaults.amount, std::numeric_limits<double>::lowest(), 5.);
        knob->setDisplayMinimum(0.);
        knob->setAnimationEnabled(true);
        _amount = knob;
    }
    {
        KnobDoublePtr knob = geoAddDoubleKnob(this, page, tr("Threshold").toStdString(), kVolumeFilterParamThreshold,
                                              tr("Voxels that differ from the blur by this much or less, the length "
                                                 "of the difference for vectors, keep their values, so noise in flat "
                                                 "regions is not amplified.")
                                                  .toStdString(),
                                              defaults.threshold, 0., 1.);
        knob->setAnimationEnabled(true);
        _threshold = knob;
    }
    _filter.createMask(this, page);
    _filter.createUseGpu(this, page);
    _filter.updateVisibility();
}

void
VolumeSharpen::onKnobsLoaded()
{
    _filter.updateVisibility();
}

bool
VolumeSharpen::knobChanged(KnobI* k,
                           ValueChangedReasonEnum /*reason*/,
                           ViewSpec /*view*/,
                           double /*time*/,
                           bool /*originatedFromMainThread*/)
{
    if (_filter.drivesVisibility(k)) {
        _filter.updateVisibility();

        return true;
    }

    return false;
}

VolumeSharpenParams
VolumeSharpen::readParams(double time,
                          ViewSpec view) const
{
    VolumeSharpenParams p;
    p.filter = _filter.read(time, view);
    p.amount = geoKnobValueAt<double>(_amount, p.amount, time, view);
    p.threshold = geoKnobValueAt<double>(_threshold, p.threshold, time, view);

    return p;
}

StatusEnum
VolumeSharpen::renderGeometry(const GeoRenderActionArgs& args,
                              GeoDetailConstPtr* outputDetail,
                              std::string* errorMessage)
{
    const VolumeSharpenParams params = readParams(args.time, args.view);
    const GeoDetailConstPtr mask = args.getInputDetail(1);
    const VolumeFilterUseGpuEnum useGpu = _filter.readUseGpu();
    VDBNotes notes;
    const StatusEnum status = renderGeometryFromInput(args, 0, [&](GeoDetailBuilder& detail, std::string* error) {
        try {
            VolumeFilterExec exec;
            exec.aborted = [this] { return aborted(); };
            const VolumeFilterGpu held = volumeFilterChooseGpu(useGpu, detail.detail(), params.filter, exec.aborted, &notes);
            exec.runtime = held.runtime;
            exec.gpuAnySize = (useGpu == eVolumeFilterUseGpuOn);

            return apply(detail, params, mask.get(), &notes, error, exec) ? eStatusOK : eStatusFailed;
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
