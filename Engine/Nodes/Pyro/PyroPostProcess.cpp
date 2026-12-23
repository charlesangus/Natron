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

#include "PyroPostProcess.h"

#include <cctype>
#include <exception>
#include <string>
#include <vector>

#include <QString>

#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Geometry/GeoNodeKnobUtils.h"

NATRON_NAMESPACE_ENTER

using namespace GeoAttribOps;

namespace {

// "maxResolution" -> "Max Resolution".
QString
labelFor(const char* scriptName)
{
    std::string label;
    for (const char* c = scriptName; *c; ++c) {
        const unsigned char ch = (unsigned char)*c;
        if (label.empty()) {
            label += (char)std::toupper(ch);
            continue;
        }
        if (std::isupper(ch)) {
            label += ' ';
        }
        label += (char)ch;
    }

    return QString::fromStdString(label);
}

} // anonymous namespace

void
PyroPostKnobs::create(KnobHolder* holder,
                      const GeoOpsKnobParent& parent,
                      bool ownWind)
{
    const std::vector<KnobIPtr> before = holder->getKnobs_mt_safe();
    const PyroPostParams d;

    _vectorVdbs = geoOpsAddStringKnob(holder, parent, labelFor(kPyroPostParamVectorVdbs), kPyroPostParamVectorVdbs,
                                      QObject::tr("Space-separated names, with wildcards, of vector volumes. The float volumes "
                                                  "named name.x, name.y and name.z for each match are merged into one vector "
                                                  "volume named name."),
                                      d.vectorVdbs);
    _combineVolumes = geoOpsAddBoolKnob(holder, parent, labelFor(kPyroPostParamCombineVolumes), kPyroPostParamCombineVolumes,
                                        QObject::tr("Combines volumes that share a name into one, taking the larger value where "
                                                    "they overlap."),
                                        d.combineVolumes);

    _addWind = geoOpsAddBoolKnob(holder, parent, labelFor(kPyroPostParamAddWindToVelocityField), kPyroPostParamAddWindToVelocityField,
                                 QObject::tr("Adds the wind to the velocity volume's active voxels: Wind Direction, normalised, "
                                             "times Wind Speed."),
                                 d.addWind);
    _velocityVolume = geoOpsAddStringKnob(holder, parent, labelFor(kPyroPostParamVelocityVolume), kPyroPostParamVelocityVolume,
                                          QObject::tr("The vector volume the wind is added to."), d.velocityVolume);
    if (ownWind) {
        const KnobDoublePtr direction = geoOpsAddDoubleKnob(holder, parent, labelFor(kPyroPostParamWindDirection), kPyroPostParamWindDirection,
                                                            QObject::tr("The direction the wind blows in. Its length does not matter."), 3, 0., -1., 1.);
        for (int axis = 0; axis < 3; ++axis) {
            direction->setDefaultValue(d.windDirection[std::size_t(axis)], axis);
        }
        _windDirection = direction;
        _windSpeed = geoOpsAddDoubleKnob(holder, parent, labelFor(kPyroPostParamWindSpeed), kPyroPostParamWindSpeed,
                                         QObject::tr("The wind's speed, in world units per second."), 1, d.windSpeed, 0., 10.);
    }
    geoOpsEnableWhen(_addWind.lock(), _velocityVolume.lock());
    if (ownWind) {
        geoOpsEnableWhen(_addWind.lock(), _windDirection.lock());
        geoOpsEnableWhen(_addWind.lock(), _windSpeed.lock());
    }

    _densityVolume = geoOpsAddStringKnob(holder, parent, labelFor(kPyroPostParamDensityVolume), kPyroPostParamDensityVolume,
                                         QObject::tr("The density volume Flame Density raises."), d.densityVolume);
    _flameVolume = geoOpsAddStringKnob(holder, parent, labelFor(kPyroPostParamFlameVolume), kPyroPostParamFlameVolume,
                                       QObject::tr("The flame volume Flame Density reads."), d.flameVolume);
    _flameDensity = geoOpsAddDoubleKnob(holder, parent, labelFor(kPyroPostParamFlameDensity), kPyroPostParamFlameDensity,
                                        QObject::tr("Raises the density volume to the flame volume times this wherever that is "
                                                    "larger, so flame without smoke still has the density a renderer needs to "
                                                    "draw it. 0 leaves the density as it is."),
                                        1, d.flameDensity, 0., 10.);

    _cullVolume = geoOpsAddBoolKnob(holder, parent, labelFor(kPyroPostParamCullVolume), kPyroPostParamCullVolume,
                                    QObject::tr("Deactivates voxels, so the volumes keep fewer of them. With a Cull Mask Volume, "
                                                "every other volume keeps only the voxels where the mask is active and at least "
                                                "Cull Threshold. Without one, each volume drops its voxels whose value, or vector "
                                                "length, is below Cull Threshold."),
                                    d.cullVolume);
    _cullMaskVolume = geoOpsAddStringKnob(holder, parent, labelFor(kPyroPostParamCullMaskVolume), kPyroPostParamCullMaskVolume,
                                          QObject::tr("The float volume whose active region is kept. Empty, or a name that is no "
                                                      "float volume, culls each volume by its own values."),
                                          d.cullMaskVolume);
    _cullThreshold = geoOpsAddDoubleKnob(holder, parent, labelFor(kPyroPostParamCullThreshold), kPyroPostParamCullThreshold,
                                         QObject::tr("Voxels below this value are culled."), 1, d.cullThreshold, 0., 1.);
    geoOpsEnableWhen(_cullVolume.lock(), _cullMaskVolume.lock());
    geoOpsEnableWhen(_cullVolume.lock(), _cullThreshold.lock());

    _resampleVolumes = geoOpsAddStringKnob(holder, parent, labelFor(kPyroPostParamResampleVolumes), kPyroPostParamResampleVolumes,
                                           QObject::tr("Space-separated names, with wildcards, of the volumes Voxel Size Scale "
                                                       "resamples. A component volume such as vel.x matches as vel too."),
                                           d.resampleVolumes);
    _voxelSizeScale = geoOpsAddDoubleKnob(holder, parent, labelFor(kPyroPostParamVoxelSizeScale), kPyroPostParamVoxelSizeScale,
                                          QObject::tr("Scales the voxel size of the Resample Volumes: 2 doubles it, which halves "
                                                      "the voxels along each axis. 1 leaves the volumes as they are."),
                                          1, d.voxelSizeScale, 0.1, 8.);

    _useHalfFloat = geoOpsAddBoolKnob(holder, parent, labelFor(kPyroPostParamUseHalfFloat), kPyroPostParamUseHalfFloat,
                                      QObject::tr("Rounds the float and vector volumes' values to half precision and marks them "
                                                  "to be stored as 16-bit floats, which halves the size of a saved file. A "
                                                  "reader that wants 32-bit floats still reads them."),
                                      d.use16BitFloat);
    _computeMinMax = geoOpsAddBoolKnob(holder, parent, labelFor(kPyroPostParamComputeMinMaxValues), kPyroPostParamComputeMinMaxValues,
                                       QObject::tr("Stores each float or vector volume's smallest and largest value, or vector "
                                                   "length, in its metadata as pyroMin and pyroMax."),
                                       d.computeMinMax);

    for (const KnobIPtr& k : holder->getKnobs_mt_safe()) {
        bool existed = false;
        for (const KnobIPtr& b : before) {
            existed = existed || (b.get() == k.get());
        }
        if (k && !existed) {
            _owned.insert(k.get());
        }
    }
}

void
PyroPostKnobs::setWindSource(const KnobDoublePtr& speed,
                             const KnobDoublePtr& direction)
{
    _windSpeed = speed;
    _windDirection = direction;
}

void
PyroPostKnobs::addOwned(const KnobIPtr& knob)
{
    if (knob) {
        _owned.insert(knob.get());
    }
}

bool
PyroPostKnobs::owns(const KnobI* knob) const
{
    return _owned.count(knob) != 0;
}

PyroPostParams
PyroPostKnobs::readParams(double time,
                          ViewSpec view) const
{
    PyroPostParams p;
    p.addWind = geoKnobValueAt<bool>(_addWind, p.addWind, time, view);
    p.velocityVolume = geoKnobValueAt<std::string>(_velocityVolume, p.velocityVolume, time, view);
    for (int axis = 0; axis < 3; ++axis) {
        p.windDirection[std::size_t(axis)] = geoKnobValueAt<double>(_windDirection, p.windDirection[std::size_t(axis)], time, view, axis);
    }
    p.windSpeed = geoKnobValueAt<double>(_windSpeed, p.windSpeed, time, view);
    p.computeMinMax = geoKnobValueAt<bool>(_computeMinMax, p.computeMinMax, time, view);
    p.combineVolumes = geoKnobValueAt<bool>(_combineVolumes, p.combineVolumes, time, view);
    p.use16BitFloat = geoKnobValueAt<bool>(_useHalfFloat, p.use16BitFloat, time, view);
    p.cullVolume = geoKnobValueAt<bool>(_cullVolume, p.cullVolume, time, view);
    p.cullMaskVolume = geoKnobValueAt<std::string>(_cullMaskVolume, p.cullMaskVolume, time, view);
    p.cullThreshold = geoKnobValueAt<double>(_cullThreshold, p.cullThreshold, time, view);
    p.resampleVolumes = geoKnobValueAt<std::string>(_resampleVolumes, p.resampleVolumes, time, view);
    p.voxelSizeScale = geoKnobValueAt<double>(_voxelSizeScale, p.voxelSizeScale, time, view);
    p.flameDensity = geoKnobValueAt<double>(_flameDensity, p.flameDensity, time, view);
    p.vectorVdbs = geoKnobValueAt<std::string>(_vectorVdbs, p.vectorVdbs, time, view);
    p.densityVolume = geoKnobValueAt<std::string>(_densityVolume, p.densityVolume, time, view);
    p.flameVolume = geoKnobValueAt<std::string>(_flameVolume, p.flameVolume, time, view);

    return p;
}

PyroPostProcess::PyroPostProcess(NodePtr node)
    : NativeEffectBase(node)
{
}

PyroPostProcess::~PyroPostProcess()
{
}

const NodeSpec*
PyroPostProcess::nodeSpec() const
{
    return staticNodeSpec<kNodeSpec>();
}

void
PyroPostProcess::initializeKnobs()
{
    _post.create(this, createKnob<KnobPage>(tr("Post Process").toStdString()));
}

PyroPostParams
PyroPostProcess::readParams(double time,
                            ViewSpec view) const
{
    return _post.readParams(time, view);
}

StatusEnum
PyroPostProcess::renderGeometry(const GeoRenderActionArgs& args,
                                GeoDetailConstPtr* outputDetail,
                                std::string* errorMessage)
{
    const PyroPostParams params = readParams(args.time, args.view);
    const GeoVDBAbortFunc stop = [this]() {
        return aborted();
    };
    std::vector<std::string> notes;
    const StatusEnum status = renderGeometryFromInput(args, 0, [&](GeoDetailBuilder& detail, std::string* error) {
        try {
            return pyroPostProcessDetail(detail, params, &notes, error, stop) ? eStatusOK : eStatusFailed;
        } catch (const std::exception& e) {
            if (error) {
                *error = e.what();
            }

            return eStatusFailed;
        } }, outputDetail, errorMessage);
    if (status == eStatusOK) {
        const NodePtr node = getNode();
        if (node) {
            node->setQuietInfoMessage(geoJoinNotes(notes));
        }
    }

    return status;
}

NATRON_NAMESPACE_EXIT
