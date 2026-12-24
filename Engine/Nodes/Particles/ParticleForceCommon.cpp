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

#include "ParticleForceCommon.h"

#include <algorithm>
#include <exception>
#include <string>

#include <QtCore/QString>

#include "Engine/AppInstance.h"
#include "Engine/AppManager.h"
#include "Engine/ContentHasher.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Geometry/GeoAttribOpsCommon.h"
#include "Engine/Nodes/Particles/ParticleSolverEnd.h"

NATRON_NAMESPACE_ENTER

namespace {

bool
checkType(const GeoAttribute* attribute,
          GeoStorageEnum storage,
          int tupleSize,
          const char* what,
          std::string* error)
{
    if (attribute && ((attribute->storage() != storage) || (attribute->tupleSize() != tupleSize) || attribute->isArray())) {
        if (error) {
            *error = std::string("the point attribute '") + attribute->name() + "' must be " + what;
        }

        return false;
    }

    return true;
}

void
addVector(GeoDetailBuilder& builder,
          const char* name)
{
    if (builder.detail().findAttribute(eGeoAttribClassPoint, name)) {
        return;
    }
    GeoAttributeDesc desc;
    desc.name = name;
    desc.storage = eGeoStorageFloat32;
    desc.tupleSize = 3;
    desc.typeInfo = eGeoTypeInfoVector;
    builder.addAttribute(eGeoAttribClassPoint, desc);
}

bool
isBlank(const std::string& s)
{
    return s.find_first_not_of(" \t") == std::string::npos;
}

std::string
trimmed(const std::string& s)
{
    const std::size_t first = s.find_first_not_of(" \t");
    if (first == std::string::npos) {
        return std::string();
    }
    const std::size_t last = s.find_last_not_of(" \t");

    return s.substr(first, last - first + 1);
}
} // anonymous namespace

namespace ParticleForceCommon {

bool
preparePoints(GeoDetailBuilder& builder,
              std::string* error)
{
    const GeoDetail& detail = builder.detail();

    if (!checkType(detail.findAttribute(eGeoAttribClassPoint, kGeoParticleAttrVelocity), eGeoStorageFloat32, 3, "a float vector", error)
        || !checkType(detail.findAttribute(eGeoAttribClassPoint, kGeoParticleAttrForce), eGeoStorageFloat32, 3, "a float vector", error)
        || !checkType(detail.findAttribute(eGeoAttribClassPoint, kGeoParticleAttrMass), eGeoStorageFloat32, 1, "a float", error)) {
        return false;
    }
    addVector(builder, kGeoParticleAttrVelocity);
    addVector(builder, kGeoParticleAttrForce);

    return true;
}

bool
selectPoints(const GeoDetail& detail,
             const ParticleForceCommonParams& params,
             GeoElementMask* mask,
             std::vector<double>* scales,
             std::string* error)
{
    if (!geoSelectElements(detail, eGeoAttribClassPoint, params.group, mask, error)) {
        return false;
    }
    scales->clear();
    if (isBlank(params.scaleAttribute)) {
        return true;
    }
    const std::string name = trimmed(params.scaleAttribute);
    const GeoAttribute* attribute = detail.findAttribute(eGeoAttribClassPoint, name);
    if (!attribute) {
        if (error) {
            *error = "the point attribute '" + name + "' does not exist";
        }

        return false;
    }
    if (!GeoAttribOps::requireNumeric(*attribute, error)) {
        return false;
    }
    if (attribute->tupleSize() != 1) {
        if (error) {
            *error = "the scale attribute '" + name + "' must have one component";
        }

        return false;
    }
    GeoAttribOps::readAll(*attribute, *scales);

    return true;
}

bool
pageSelected(const GeoElementMask& mask,
             std::size_t page)
{
    const std::size_t begin = page << kGeoPageBits;
    const std::size_t end = std::min(mask.size(), begin + kGeoPageSize);

    for (std::size_t i = begin; i < end; ++i) {
        if (mask[i]) {
            return true;
        }
    }

    return false;
}

ParticleGpuStatusEnum
recordGpu(ParticleGpuState& state,
          gpu::GpuRecordContext& context,
          const ParticleForceCommonParams& common,
          ParticleGpuDispatch dispatch,
          std::string* error)
{
    if (!common.enable) {
        return eParticleGpuDone;
    }
    dispatch.selection.byCompare = false;
    dispatch.selection.group = common.group;
    dispatch.scaleAttribute = isBlank(common.scaleAttribute) ? std::string() : trimmed(common.scaleAttribute);

    return ParticleGpu::record(state, context, dispatch, error);
}
} // namespace ParticleForceCommon

ParticleForceNode::ParticleForceNode(NodePtr node)
    : NativeEffectBase(node)
{
}

ParticleForceNode::~ParticleForceNode()
{
}

void
ParticleForceNode::addCommonKnobs(const KnobPagePtr& page,
                                  const QString& what,
                                  const QString& scaleToolTip)
{
    KnobBoolPtr enable = AppManager::createKnob<KnobBool>(this, tr("Enable").toStdString());
    enable->setName(kParticleForceParamEnable);
    enable->setHintToolTip(tr("Applies %1 when on; off leaves the particles as they are. It can be animated.").arg(what).toStdString());
    enable->setDefaultValue(true);
    page->addKnob(enable);
    _enable = enable;

    _group = GeoAttribOps::geoOpsAddStringKnob(this, page, tr("Group"), kParticleForceParamGroup,
                                               tr("The particles that take %1: point numbers and ranges (0-10, 0-20:2), group "
                                                  "names or globs, * for everything, @attribute comparisons (@P.x<0), and the "
                                                  "prefixes ! (everything the term does not select) and ^ (remove the term's "
                                                  "points). Blank is every particle.")
                                                   .arg(what),
                                               std::string());

    const QString scaleHint = !scaleToolTip.isEmpty() ? scaleToolTip
                                                      : tr("A point attribute with one component, such as a float, that multiplies "
                                                           "%1 particle by particle. Blank applies it in full everywhere. An "
                                                           "attribute that does not exist is an error.")
                                                            .arg(what);
    _scaleAttribute = GeoAttribOps::geoOpsAddStringKnob(this, page, tr("Scale Attribute"), kParticleForceParamScaleAttribute, scaleHint, std::string());
}

ParticleForceCommonParams
ParticleForceNode::readCommonParams(double time,
                                    ViewSpec view) const
{
    ParticleForceCommonParams p;

    p.enable = GeoAttribOps::valueAt<KnobBool, bool>(_enable, p.enable, time, view);
    p.group = GeoAttribOps::valueAt<KnobString, std::string>(_group, p.group, time, view);
    p.scaleAttribute = GeoAttribOps::valueAt<KnobString, std::string>(_scaleAttribute, p.scaleAttribute, time, view);

    return p;
}

bool
ParticleForceNode::commonGpuFormRuns(double time,
                                     ViewSpec view,
                                     std::string* reason) const
{
    const ParticleForceCommonParams common = readCommonParams(time, view);

    return !common.enable || ParticleGpu::patternRunsOnGpu(common.group, reason);
}

double
ParticleForceNode::framesPerSecond() const
{
    const AppInstancePtr app = getApp();

    return app ? app->getProjectFrameRate() : 0.;
}

bool
ParticleForceNode::solverPlanar() const
{
    return ParticleSolverEnd::spaceEnclosing(getNode()) == eGeoParticleSpace2D;
}

void
ParticleForceNode::appendNodeContentHash(ContentHasher& h) const
{
    // The enclosing solver's Space picks between the 3D and the pixel controls.
    // ParticleSolverEnd::appendExtraHashDependents() makes this node hash again when it changes.
    h.appendBool(solverPlanar());
}

StatusEnum
ParticleForceNode::renderForce(const GeoRenderActionArgs& args,
                               const ApplyFunc& apply,
                               GeoDetailConstPtr* outputDetail,
                               std::string* errorMessage)
{
    ParticleForceResult result;
    const StatusEnum status = renderGeometryFromInput(args, 0, [&](GeoDetailBuilder& builder, std::string* error) {
        try {
            return apply(builder, &result, error) ? eStatusOK : eStatusFailed;
        } catch (const std::exception& e) {
            if (error) {
                *error = e.what();
            }

            return eStatusFailed;
        } }, outputDetail, errorMessage);

    if ((status == eStatusOK) && (result.massless > 0)) {
        setPersistentMessage(eMessageTypeWarning,
                             tr("%1 particles have a mass of 0 or less and take no force.").arg((qlonglong)result.massless).toStdString());
    } else if ((status == eStatusOK) && !result.info.empty()) {
        if (const NodePtr infoNode = getNode()) {
            infoNode->setQuietInfoMessage(result.info);
        }
    } else {
        clearPersistentMessage(false);
    }

    return status;
}

NATRON_NAMESPACE_EXIT
