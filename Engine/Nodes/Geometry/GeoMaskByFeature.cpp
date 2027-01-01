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

#include "GeoMaskByFeature.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstddef>
#include <limits>
#include <memory>
#include <string>
#include <vector>

#include <QString>

#include "Engine/AppInstance.h"
#include "Engine/AppManager.h"
#include "Engine/EffectInstance.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Geometry/GeoAttribOpsCommon.h"
#include "Engine/Nodes/Geometry/GeoInterpolate.h"
#include "Engine/Nodes/Geometry/GeoNormals.h"
#include "Engine/Nodes/Scene/SceneNodeAuthoring.h"

NATRON_NAMESPACE_ENTER

namespace {
constexpr double kNaN = std::numeric_limits<double>::quiet_NaN();

QString
featureTr(const char* text)
{
    return QCoreApplication::translate("GeoMaskByFeature", text);
}

const GeoAttribute*
numericPointAttribute(const GeoDetail& detail,
                      const std::string& name,
                      int minimumTupleSize,
                      std::string* error)
{
    const GeoAttribute* attribute = detail.findAttribute(eGeoAttribClassPoint, name);
    if (!attribute) {
        if (error) {
            *error = featureTr("GeoMaskByFeature: the input has no point attribute %1.").arg(QString::fromStdString(name)).toStdString();
        }

        return nullptr;
    }
    if (!geoIsNumeric(*attribute) || (attribute->tupleSize() < minimumTupleSize)) {
        if (error) {
            *error = featureTr("GeoMaskByFeature: the point attribute %1 must be numeric with at least %2 components.")
                         .arg(QString::fromStdString(name))
                         .arg(minimumTupleSize)
                         .toStdString();
        }

        return nullptr;
    }

    return attribute;
}

bool
normalised(std::array<double, 3>* v)
{
    const double length = std::sqrt((*v)[0] * (*v)[0] + (*v)[1] * (*v)[1] + (*v)[2] * (*v)[2]);
    if (!(length > 0.) || !std::isfinite(length)) {
        return false;
    }
    for (double& c : *v) {
        c /= length;
    }

    return true;
}

bool
slopeValues(const GeoDetail& detail,
            const GeoMaskByFeatureParams& params,
            std::vector<double>* values,
            std::string* error)
{
    const GeoAttribute* upAttribute = nullptr;
    if (params.slope.useAttribute) {
        upAttribute = numericPointAttribute(detail, params.slope.attribute, 3, error);
        if (!upAttribute) {
            return false;
        }
    }
    const GeoAttribute* stored = detail.findAttribute(eGeoAttribClassPoint, "N");
    const bool useStored = stored && geoIsNumeric(*stored) && (stored->tupleSize() == 3);
    // Normals computed for the test alone live in a copy, so the output gains no N.
    std::unique_ptr<GeoDetailBuilder> scratch;
    const GeoAttribute* normals = stored;
    if (!useStored) {
        scratch.reset(new GeoDetailBuilder(detail));
        GeoNormalsParams normalParams;
        normalParams.target = eGeoNormalsTargetPoints;
        normalParams.weighting = eGeoNormalsWeightingArea;
        if (!GeoNormals::computeNormals(*scratch, normalParams, error)) {
            return false;
        }
        normals = scratch->detail().findAttribute(eGeoAttribClassPoint, "N");
    }
    if (!normals || !geoIsNumeric(*normals) || (normals->tupleSize() != 3)) {
        if (error) {
            *error = featureTr("GeoMaskByFeature: the point normals could not be found or computed.").toStdString();
        }

        return false;
    }
    std::array<double, 3> fixedUp = params.up;
    const bool fixedUpValid = normalised(&fixedUp);
    std::vector<double> tuple(upAttribute ? (std::size_t)upAttribute->tupleSize() : 3);
    for (const std::size_t p : geoLiveOffsets(detail.pointMap())) {
        if ((p >= values->size()) || (p >= (std::size_t)normals->size())) {
            continue;
        }
        std::array<double, 3> n { 0., 0., 0. };
        geoReadNumeric(*normals, p, n);
        std::array<double, 3> up = fixedUp;
        bool upValid = fixedUpValid;
        if (upAttribute) {
            upValid = false;
            if (p < (std::size_t)upAttribute->size()) {
                geoReadNumeric(*upAttribute, p, tuple);
                up = { tuple[0], tuple[1], tuple[2] };
                upValid = normalised(&up);
            }
        }
        if (!upValid || !normalised(&n)) {
            continue;
        }
        (*values)[p] = n[0] * up[0] + n[1] * up[1] + n[2] * up[2];
    }

    return true;
}

bool
altitudeValues(const GeoDetail& detail,
               const GeoMaskByFeatureParams& params,
               std::vector<double>* values,
               std::string* error)
{
    const GeoAttribute* attribute = nullptr;
    if (params.altitude.useAttribute) {
        attribute = numericPointAttribute(detail, params.altitude.attribute, 1, error);
        if (!attribute) {
            return false;
        }
    }
    std::vector<double> tuple(attribute ? (std::size_t)attribute->tupleSize() : 1);
    for (const std::size_t p : geoLiveOffsets(detail.pointMap())) {
        if (p >= values->size()) {
            continue;
        }
        if (attribute) {
            if (p < (std::size_t)attribute->size()) {
                geoReadNumeric(*attribute, p, tuple);
                (*values)[p] = tuple[0];
            }
        } else {
            (*values)[p] = detail.pointPosition((GeoOffset)p)[1];
        }
    }

    return true;
}

GeoMaskOutputParams
sectionOutput(const GeoMaskFeatureSection& section)
{
    GeoMaskOutputParams out;
    out.enableRemap = bool(section.remap);
    out.remap = section.remap;
    out.operation = section.operation;
    out.blend = section.blend;
    out.clamp = false;

    return out;
}
} // anonymous namespace

double
geoMaskFeatureFit(double value,
                  double inputMin,
                  double inputMax)
{
    if (!std::isfinite(value)) {
        return value;
    }
    const double span = inputMax - inputMin;
    if (!(std::abs(span) > 0.) || !std::isfinite(span)) {
        return value >= inputMin ? 1. : 0.;
    }

    return std::clamp((value - inputMin) / span, 0., 1.);
}

bool
geoMaskFeatureValues(const GeoDetail& detail,
                     GeoMaskFeatureEnum feature,
                     const GeoMaskByFeatureParams& params,
                     std::vector<double>* values,
                     std::string* error)
{
    values->assign(detail.elementOffsetSize(eGeoAttribClassPoint), kNaN);

    return (feature == eGeoMaskFeatureSlope) ? slopeValues(detail, params, values, error) : altitudeValues(detail, params, values, error);
}

bool
geoMaskFeatureRange(const GeoDetail& detail,
                    GeoMaskFeatureEnum feature,
                    const GeoMaskByFeatureParams& params,
                    const GeoElementMask& points,
                    std::array<double, 2>* range,
                    std::string* error)
{
    std::vector<double> values;
    if (!geoMaskFeatureValues(detail, feature, params, &values, error)) {
        return false;
    }
    double low = std::numeric_limits<double>::infinity();
    double high = -std::numeric_limits<double>::infinity();
    for (const std::size_t p : geoLiveOffsets(detail.pointMap())) {
        if (!points.empty() && ((p >= points.size()) || !points[p])) {
            continue;
        }
        if ((p < values.size()) && std::isfinite(values[p])) {
            low = std::min(low, values[p]);
            high = std::max(high, values[p]);
        }
    }
    if (!(low <= high)) {
        if (error) {
            *error = featureTr("GeoMaskByFeature: no selected point has a value to measure.").toStdString();
        }

        return false;
    }
    *range = { low, high };

    return true;
}

bool
geoMaskByFeatureApply(GeoDetailBuilder& builder,
                      const GeoElementMask& points,
                      const GeoMaskByFeatureParams& params,
                      std::string* error)
{
    std::vector<double> slope;
    std::vector<double> altitude;
    if (params.slope.enable && !geoMaskFeatureValues(builder.detail(), eGeoMaskFeatureSlope, params, &slope, error)) {
        return false;
    }
    if (params.altitude.enable && !geoMaskFeatureValues(builder.detail(), eGeoMaskFeatureAltitude, params, &altitude, error)) {
        return false;
    }
    GeoAttribute* attribute = geoMaskWritableAttribute(builder, params.attribute, error);
    if (!attribute) {
        return false;
    }
    const GeoMaskOutputParams slopeOut = sectionOutput(params.slope);
    const GeoMaskOutputParams altitudeOut = sectionOutput(params.altitude);
    GeoAttribOps::editSelected(*attribute, points, [&](std::size_t offset, double* tuple) {
        if (params.slope.enable && (offset < slope.size())) {
            tuple[0] = geoMaskOutputValue(slopeOut, tuple[0], geoMaskFeatureFit(slope[offset], params.slope.inputMin, params.slope.inputMax));
        }
        if (params.altitude.enable && (offset < altitude.size())) {
            tuple[0] = geoMaskOutputValue(altitudeOut, tuple[0], geoMaskFeatureFit(altitude[offset], params.altitude.inputMin, params.altitude.inputMax));
        }
    });

    return true;
}

GeoMaskByFeature::GeoMaskByFeature(NodePtr node)
    : NativeEffectBase(node)
{
}

GeoMaskByFeature::~GeoMaskByFeature()
{
    _jobs.cancelAll();
}

const NodeSpec*
GeoMaskByFeature::nodeSpec() const
{
    return staticNodeSpec<kNodeSpec>();
}

void
GeoMaskByFeature::initializeKnobs()
{
    using namespace GeoAttribOps;

    KnobPagePtr page = createKnob<KnobPage>(tr("Controls").toStdString());
    geoMaskDeclareGroup(&_group, this, page);
    _attribute = geoMaskDeclareAttribute(this, page);

    const auto addRamp = [this](const KnobGroupPtr& group, const char* name, const QString& hint) {
        KnobParametricPtr remap = AppManager::createKnob<KnobParametric>(this, tr("Remap"), 1);
        remap->setName(name);
        remap->setHintToolTip(hint.toStdString());
        remap->setDimensionName(0, "mask");
        geoMaskSetupRamp(remap);
        group->addKnob(remap);

        return remap;
    };
    const auto addButton = [this](const KnobGroupPtr& group, const QString& label, const char* name, const QString& hint) {
        KnobButtonPtr button = AppManager::createKnob<KnobButton>(this, label.toStdString());
        button->setName(name);
        button->setHintToolTip(hint.toStdString());
        button->setEvaluateOnChange(false);
        group->addKnob(button);

        return button;
    };

    const KnobGroupPtr slope = geoOpsAddGroup(this, page, tr("Slope"), "slope", true);
    _slope.enable = geoOpsAddBoolKnob(this, slope, tr("Enable Slope"), kGeoMaskByFeatureParamEnableSlope,
                                      tr("Masks by how closely the surface faces the up direction."), true);
    _slope.operation = geoOpsAddChoiceKnob(this, slope, tr("Operation"), kGeoMaskByFeatureParamSlopeOperation,
                                           tr("How the slope mask combines with the value the attribute already holds. A new attribute starts at 0."),
                                           geoMaskOperationOptions(), 0);
    _slope.blend = geoOpsAddDoubleKnob(this, slope, tr("Blend"), kGeoMaskByFeatureParamSlopeBlend,
                                       tr("How far the result moves from the value the attribute held: 0 keeps it, 1 takes the result."),
                                       1, 1., 0., 1.);
    _up = geoOpsAddDoubleKnob(this, slope, tr("Up"), kGeoMaskByFeatureParamUp,
                              tr("The direction a flat surface faces. The slope value is the dot product of the point normal and this direction, both normalised: 1 facing it, 0 side on, -1 facing away."),
                              3, 0., -1., 1.);
    if (const KnobDoublePtr up = _up.lock()) {
        up->setDefaultValue(1., 1);
    }
    _slope.useAttribute = geoOpsAddBoolKnob(this, slope, tr("Use Up Attribute"), kGeoMaskByFeatureParamUseUpAttribute,
                                            tr("Reads the up direction of each point from Up Attribute instead of Up."), false);
    _slope.attribute = geoOpsAddStringKnob(this, slope, tr("Up Attribute"), kGeoMaskByFeatureParamUpAttribute,
                                           tr("The point vector attribute holding each point's up direction."), "up");
    _slope.computeRange = addButton(slope, tr("Compute Slope Range"), kGeoMaskByFeatureParamComputeSlopeRange,
                                    tr("Sets Input Min and Input Max to the lowest and highest slope value of the selected points at the current frame."));
    _slope.inputMin = geoOpsAddDoubleKnob(this, slope, tr("Input Min"), kGeoMaskByFeatureParamSlopeInputMin,
                                          tr("The slope value that maps to 0. Values below it are 0."), 1, 0., -1., 1.);
    _slope.inputMax = geoOpsAddDoubleKnob(this, slope, tr("Input Max"), kGeoMaskByFeatureParamSlopeInputMax,
                                          tr("The slope value that maps to 1. Values above it are 1. Equal to Input Min, the mask is a hard step."), 1, 1., -1., 1.);
    _slope.useRamp = geoOpsAddBoolKnob(this, slope, tr("Use Ramp"), kGeoMaskByFeatureParamSlopeUseRamp,
                                       tr("Passes the fitted slope through the Remap ramp before it is combined."), false);
    _slope.remap = addRamp(slope, kGeoMaskByFeatureParamSlopeRemap, tr("The slope mask for each fitted value from 0 to 1."));

    const KnobGroupPtr altitude = geoOpsAddGroup(this, page, tr("Altitude"), "altitude", true);
    _altitude.enable = geoOpsAddBoolKnob(this, altitude, tr("Enable Altitude"), kGeoMaskByFeatureParamEnableAltitude,
                                         tr("Masks by the height of each point, after the slope."), false);
    _altitude.operation = geoOpsAddChoiceKnob(this, altitude, tr("Operation"), kGeoMaskByFeatureParamAltitudeOperation,
                                              tr("How the altitude mask combines with the value so far."),
                                              geoMaskOperationOptions(), 0);
    _altitude.blend = geoOpsAddDoubleKnob(this, altitude, tr("Blend"), kGeoMaskByFeatureParamAltitudeBlend,
                                          tr("How far the result moves from the value so far: 0 keeps it, 1 takes the result."),
                                          1, 1., 0., 1.);
    _altitude.useAttribute = geoOpsAddBoolKnob(this, altitude, tr("Use Altitude Attribute"), kGeoMaskByFeatureParamUseAltitudeAttribute,
                                               tr("Reads each point's height from Altitude Attribute instead of its Y position."), false);
    _altitude.attribute = geoOpsAddStringKnob(this, altitude, tr("Altitude Attribute"), kGeoMaskByFeatureParamAltitudeAttribute,
                                              tr("The numeric point attribute holding each point's height; a vector uses its first component."), "altitude");
    _altitude.computeRange = addButton(altitude, tr("Compute Altitude Range"), kGeoMaskByFeatureParamComputeAltitudeRange,
                                       tr("Sets Input Min and Input Max to the lowest and highest altitude of the selected points at the current frame."));
    _altitude.inputMin = geoOpsAddDoubleKnob(this, altitude, tr("Input Min"), kGeoMaskByFeatureParamAltitudeInputMin,
                                             tr("The altitude that maps to 0. Lower points are 0."), 1, 0., -10., 10.);
    _altitude.inputMax = geoOpsAddDoubleKnob(this, altitude, tr("Input Max"), kGeoMaskByFeatureParamAltitudeInputMax,
                                             tr("The altitude that maps to 1. Higher points are 1. Equal to Input Min, the mask is a hard step."), 1, 1., -10., 10.);
    _altitude.useRamp = geoOpsAddBoolKnob(this, altitude, tr("Use Ramp"), kGeoMaskByFeatureParamAltitudeUseRamp,
                                          tr("Passes the fitted altitude through the Remap ramp before it is combined."), false);
    _altitude.remap = addRamp(altitude, kGeoMaskByFeatureParamAltitudeRemap, tr("The altitude mask for each fitted value from 0 to 1."));

    updateEnabled();
}

void
GeoMaskByFeature::updateEnabled()
{
    using GeoAttribOps::geoOpsEnableWhen;
    for (const SectionKnobs* section : { &_slope, &_altitude }) {
        const KnobBoolPtr useAttribute = section->useAttribute.lock();
        if (const KnobStringPtr attribute = section->attribute.lock()) {
            geoOpsEnableWhen(useAttribute, attribute);
        }
        if (const KnobParametricPtr remap = section->remap.lock()) {
            geoOpsEnableWhen(section->useRamp.lock(), remap);
        }
    }
    const KnobBoolPtr useUp = _slope.useAttribute.lock();
    if (const KnobDoublePtr up = _up.lock()) {
        up->setAllDimensionsEnabled(!(useUp && useUp->getValue()));
    }
}

void
GeoMaskByFeature::onKnobsLoaded()
{
    updateEnabled();
}

void
GeoMaskByFeature::quitBackgroundWork(bool blocking)
{
    NativeEffectBase::quitBackgroundWork(blocking);
    _jobs.cancelAll();
}

bool
GeoMaskByFeature::knobChanged(KnobI* k,
                              ValueChangedReasonEnum /*reason*/,
                              ViewSpec /*view*/,
                              double /*time*/,
                              bool /*originatedFromMainThread*/)
{
    const auto is = [k](const auto& weak) {
        const auto locked = weak.lock();

        return locked && (k == locked.get());
    };
    if (is(_slope.computeRange)) {
        startComputeRange(eGeoMaskFeatureSlope);

        return true;
    }
    if (is(_altitude.computeRange)) {
        startComputeRange(eGeoMaskFeatureAltitude);

        return true;
    }
    if (is(_slope.useAttribute) || is(_slope.useRamp) || is(_altitude.useAttribute) || is(_altitude.useRamp)) {
        updateEnabled();

        return true;
    }

    return false;
}

void
GeoMaskByFeature::startComputeRange(GeoMaskFeatureEnum feature)
{
    const SectionKnobs& section = (feature == eGeoMaskFeatureSlope) ? _slope : _altitude;
    const KnobButtonPtr button = section.computeRange.lock();
    if (!button) {
        return;
    }
    const EffectInstanceWPtr weakSelf = shared_from_this();
    const double time = getCurrentTime();
    NodeBackgroundJobs::ExplainedRangeCompute compute =
        [weakSelf, feature, time](const std::atomic<bool>* /*cancelled*/, std::array<double, 2>& range, std::string* missing) -> bool {
        // The worker may hold the last reference to the node; it is released on the main thread.
        SceneNodeAuthoring::EffectReleasedOnMainThread held(weakSelf.lock());
        const GeoMaskByFeature* self = dynamic_cast<const GeoMaskByFeature*>(held.get().get());

        return self && self->computeRange(feature, time, &range, missing);
    };
    const std::string computing = tr("%1: measuring the input.").arg(QString::fromStdString(button->getLabel())).toStdString();
    const std::string missing = tr("%1: the input has no value to measure.").arg(QString::fromStdString(button->getLabel())).toStdString();
    _jobs.startRangeJob(button, section.inputMin, section.inputMax, compute, computing, missing,
                        [this](MessageTypeEnum type, const std::string& message) {
                            if (message.empty()) {
                                clearPersistentMessage(false);
                            } else {
                                setPersistentMessage(type, message);
                            }
                        });
}

bool
GeoMaskByFeature::computeRange(GeoMaskFeatureEnum feature,
                               double time,
                               std::array<double, 2>* range,
                               std::string* error) const
{
    const EffectInstancePtr input = getInput(0);
    if (!input) {
        if (error) {
            *error = tr("GeoMaskByFeature: connect an input to measure.").toStdString();
        }

        return false;
    }
    GeoDetailConstPtr detail;
    std::string evaluateError;
    if ((input->evaluateGeometry(EffectInstance::EvaluateGeometryArgs(time, ViewIdx(0)), &detail, &evaluateError) != EffectInstance::eRenderRoIRetCodeOk) || !detail) {
        if (error) {
            *error = evaluateError.empty() ? tr("GeoMaskByFeature: the input could not be evaluated.").toStdString() : evaluateError;
        }

        return false;
    }
    const GeoMaskByFeatureParams params = readParams(time, ViewIdx(0));
    GeoElementMask points;
    if (!geoMaskSelectPoints(_group, *detail, time, ViewIdx(0), &points, error)) {
        return false;
    }

    return geoMaskFeatureRange(*detail, feature, params, points, range, error);
}

void
GeoMaskByFeature::readSection(const SectionKnobs& knobs,
                              double time,
                              ViewSpec view,
                              GeoMaskFeatureSection* section)
{
    using GeoAttribOps::valueAt;
    section->enable = valueAt<KnobBool, bool>(knobs.enable, section->enable, time, view);
    section->operation = geoMaskOperationFromIndex(valueAt<KnobChoice, int>(knobs.operation, 0, time, view));
    section->blend = valueAt<KnobDouble, double>(knobs.blend, 1., time, view);
    section->inputMin = valueAt<KnobDouble, double>(knobs.inputMin, 0., time, view);
    section->inputMax = valueAt<KnobDouble, double>(knobs.inputMax, 1., time, view);
    section->remap = valueAt<KnobBool, bool>(knobs.useRamp, false, time, view) ? geoMaskRampOf(knobs.remap) : std::function<double(double)>();
    section->useAttribute = valueAt<KnobBool, bool>(knobs.useAttribute, false, time, view);
    section->attribute = valueAt<KnobString, std::string>(knobs.attribute, section->attribute, time, view);
}

GeoMaskByFeatureParams
GeoMaskByFeature::readParams(double time,
                             ViewSpec view) const
{
    using GeoAttribOps::valueAt;
    GeoMaskByFeatureParams p;
    p.attribute = valueAt<KnobString, std::string>(_attribute, p.attribute, time, view);
    p.slope.enable = true;
    p.slope.attribute = "up";
    readSection(_slope, time, view, &p.slope);
    for (int c = 0; c < 3; ++c) {
        p.up[(std::size_t)c] = valueAt<KnobDouble, double>(_up, p.up[(std::size_t)c], time, view, c);
    }
    p.altitude.attribute = "altitude";
    readSection(_altitude, time, view, &p.altitude);

    return p;
}

StatusEnum
GeoMaskByFeature::renderGeometry(const GeoRenderActionArgs& args,
                                 GeoDetailConstPtr* outputDetail,
                                 std::string* errorMessage)
{
    const GeoMaskByFeatureParams params = readParams(args.time, args.view);
    const double time = args.time;
    const ViewIdx view = args.view;

    return renderGeometryFromInput(args, 0, [&](GeoDetailBuilder& builder, std::string* error) {
        GeoElementMask points;
        if (!geoMaskSelectPoints(_group, builder.detail(), time, view, &points, error)) {
            return eStatusFailed;
        }

        return geoMaskByFeatureApply(builder, points, params, error) ? eStatusOK : eStatusFailed; }, outputDetail, errorMessage);
}

void
GeoMaskByFeature::setMaskDisplayActive(bool active)
{
    if (_display.setActive(active) && getApp()) {
        getApp()->renderAllViewers(true);
    }
}

bool
GeoMaskByFeature::isMaskDisplayActive() const
{
    return _display.isActive();
}

U64
GeoMaskByFeature::getViewerDisplayRevision() const
{
    return _display.revision();
}

GeoDetailConstPtr
GeoMaskByFeature::getViewerDisplayDetail(const GeoDetailConstPtr& output) const
{
    const KnobStringPtr attribute = _attribute.lock();

    return _display.displayDetail(output, attribute ? attribute->getValue() : std::string(kGeoMaskDefaultAttribute));
}

NATRON_NAMESPACE_EXIT
