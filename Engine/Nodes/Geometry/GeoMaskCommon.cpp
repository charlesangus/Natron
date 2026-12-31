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

#include "GeoMaskCommon.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <memory>
#include <span>

#include <QCoreApplication>

#include "Engine/AppManager.h"
#include "Engine/Curve.h"
#include "Engine/Geo/GeoAttribRamp.h"
#include "Engine/Geo/GeoGroupSelection.h"
#include "Engine/KnobTypes.h"
#include "Engine/Nodes/Geometry/GeoMerge.h"

NATRON_NAMESPACE_ENTER

namespace {
QString
maskTr(const char* text)
{
    return QCoreApplication::translate("GeoMask", text);
}
} // anonymous namespace

double
geoMaskCombine(GeoMaskOperationEnum op,
               double existing,
               double value)
{
    switch (op) {
    case eGeoMaskOperationSet:
        return value;
    case eGeoMaskOperationAdd:
        return existing + value;
    case eGeoMaskOperationSubtract:
        return existing - value;
    case eGeoMaskOperationMultiply:
        return existing * value;
    case eGeoMaskOperationDivide:
        return (value == 0.) ? existing : existing / value;
    case eGeoMaskOperationMaximum:
        return std::max(existing, value);
    case eGeoMaskOperationMinimum:
        return std::min(existing, value);
    }

    return value;
}

std::vector<ChoiceOption>
geoMaskOperationOptions()
{
    std::vector<ChoiceOption> options;
    options.push_back(ChoiceOption("set", maskTr("Set").toStdString(), maskTr("Replace the value.").toStdString()));
    options.push_back(ChoiceOption("add", maskTr("Add").toStdString(), maskTr("Add to the value.").toStdString()));
    options.push_back(ChoiceOption("subtract", maskTr("Subtract").toStdString(), maskTr("Subtract from the value.").toStdString()));
    options.push_back(ChoiceOption("multiply", maskTr("Multiply").toStdString(), maskTr("Multiply the value.").toStdString()));
    options.push_back(ChoiceOption("divide", maskTr("Divide").toStdString(), maskTr("Divide the value; where the divisor is 0 the value is kept.").toStdString()));
    options.push_back(ChoiceOption("maximum", maskTr("Maximum").toStdString(), maskTr("Keep the larger of the two.").toStdString()));
    options.push_back(ChoiceOption("minimum", maskTr("Minimum").toStdString(), maskTr("Keep the smaller of the two.").toStdString()));

    return options;
}

GeoMaskOperationEnum
geoMaskOperationFromIndex(int index)
{
    if ((index < (int)eGeoMaskOperationSet) || (index > (int)eGeoMaskOperationMinimum)) {
        return eGeoMaskOperationSet;
    }

    return (GeoMaskOperationEnum)index;
}

void
geoMaskSetupRamp(const KnobParametricPtr& ramp)
{
    if (!ramp) {
        return;
    }
    ramp->setParametricRange(0., 1.);
    ramp->setDisplayMinimumsAndMaximums(std::vector<double>(1, 0.), std::vector<double>(1, 1.));
    for (const double key : { 0., 1. }) {
        StatusEnum stat = ramp->addControlPoint(eValueChangedReasonPluginEdited, 0, key, key, eKeyframeTypeLinear);
        Q_UNUSED(stat);
    }
    ramp->setDefaultCurvesFromCurves();
}

std::function<double(double)>
geoMaskRampOf(const KnobParametricWPtr& ramp)
{
    const KnobParametricPtr locked = ramp.lock();
    if (!locked) {
        return {};
    }
    const CurvePtr curve = locked->getParametricCurve(0);
    if (!curve) {
        return {};
    }
    std::shared_ptr<const Curve> copy = curve->makeLockedCopy();
    if (copy->getKeyFramesCount() == 0) {
        return {};
    }
    // Past its end keys the ramp holds their values instead of extending their slopes.
    const double first = copy->getMinimumTimeCovered();
    const double last = copy->getMaximumTimeCovered();

    return [copy, first, last](double x) {
        return copy->getValueAt(std::clamp(x, first, last));
    };
}

GeoAttribute*
geoMaskWritableAttribute(GeoDetailBuilder& builder,
                         const std::string& name,
                         std::string* error)
{
    if (name.empty()) {
        if (error) {
            *error = maskTr("The mask needs an attribute name.").toStdString();
        }

        return nullptr;
    }
    GeoAttributeDesc desc;
    desc.name = name;
    desc.storage = eGeoStorageFloat32;
    desc.tupleSize = 1;
    desc.typeInfo = eGeoTypeInfoNone;

    return GeoAttribOps::writableNumericAttribute(builder, eGeoAttribClassPoint, desc, error);
}

double
geoMaskOutputValue(const GeoMaskOutputParams& params,
                   double existing,
                   double value)
{
    double v = value;
    if (params.enableRemap && params.remap) {
        v = params.remap(v);
    }
    const double combined = geoMaskCombine(params.operation, existing, v);
    double result = existing + (combined - existing) * params.blend;
    if (!std::isfinite(result)) {
        result = existing;
    }
    if (params.clamp) {
        result = std::clamp(result, 0., 1.);
    }

    return result;
}

bool
geoMaskApply(GeoDetailBuilder& builder,
             const GeoElementMask& points,
             const std::vector<double>& values,
             const GeoMaskOutputParams& params,
             std::string* error)
{
    GeoAttribute* attribute = geoMaskWritableAttribute(builder, params.attribute, error);
    if (!attribute) {
        return false;
    }
    GeoAttribOps::editSelected(*attribute, points, [&](std::size_t offset, double* tuple) {
        const double value = (offset < values.size()) ? values[offset] : 0.;
        tuple[0] = geoMaskOutputValue(params, tuple[0], value);
    });

    return true;
}

bool
geoMaskSelectPoints(const GeoGroupKnobs& group,
                    const GeoDetail& detail,
                    double time,
                    ViewSpec view,
                    GeoElementMask* points,
                    std::string* error)
{
    GeoGroupSelection selection;
    if (!group.select(detail, time, view, &selection, error)) {
        return false;
    }
    *points = selection.points(detail);

    return true;
}

void
geoMaskDeclareGroup(GeoGroupKnobs* group,
                    KnobHolder* holder,
                    const KnobPagePtr& page)
{
    group->declare(holder, page, kGeoMaskParamGroup, kGeoMaskParamGroupType,
                   { { eGeoSelectionClassPoints, eGeoSelectionClassVertices, eGeoSelectionClassPrimitives }, eGeoSelectionClassPoints },
                   maskTr("The points whose mask is written; vertices and primitives select their points."));
}

KnobStringPtr
geoMaskDeclareAttribute(KnobHolder* holder,
                        const GeoAttribOps::GeoOpsKnobParent& parent)
{
    return GeoAttribOps::geoOpsAddStringKnob(holder, parent, maskTr("Attribute"), kGeoMaskParamAttribute,
                                             maskTr("The float point attribute the mask is written to. One that does not exist is "
                                                    "created at 0."),
                                             kGeoMaskDefaultAttribute);
}

void
GeoMaskOutputKnobs::declare(KnobHolder* holder,
                            const KnobPagePtr& page)
{
    using namespace GeoAttribOps;

    _attribute = geoMaskDeclareAttribute(holder, page);

    const KnobGroupPtr output = geoOpsAddGroup(holder, page, maskTr("Output"), "output", true);
    KnobBoolPtr enable = geoOpsAddBoolKnob(holder, output, maskTr("Enable Remap"), kGeoMaskParamEnableRemap,
                                           maskTr("Passes the mask through the Remap ramp before it is combined."), false);
    _enableRemap = enable;

    KnobParametricPtr remap = AppManager::createKnob<KnobParametric>(holder, maskTr("Remap"), 1);
    remap->setName(kGeoMaskParamRemap);
    remap->setHintToolTip(maskTr("The new mask value for each value from 0 to 1.").toStdString());
    remap->setDimensionName(0, "mask");
    geoMaskSetupRamp(remap);
    output->addKnob(remap);
    _remap = remap;

    _operation = geoOpsAddChoiceKnob(holder, output, maskTr("Operation"), kGeoMaskParamOperation,
                                     maskTr("How the mask combines with the value the attribute already holds. A new "
                                            "attribute starts at 0."),
                                     geoMaskOperationOptions(), 0);
    _blend = geoOpsAddDoubleKnob(holder, output, maskTr("Blend"), kGeoMaskParamBlend,
                                 maskTr("How far the result moves from the value the attribute held: 0 keeps it, 1 "
                                        "takes the result."),
                                 1, 1., 0., 1.);
    _clamp = geoOpsAddBoolKnob(holder, output, maskTr("Clamp"), kGeoMaskParamClamp,
                               maskTr("Keeps the result between 0 and 1."), true);
    updateEnabled();
}

GeoMaskOutputParams
GeoMaskOutputKnobs::read(double time,
                         ViewSpec view) const
{
    using GeoAttribOps::valueAt;
    GeoMaskOutputParams p;
    p.attribute = valueAt<KnobString, std::string>(_attribute, p.attribute, time, view);
    p.enableRemap = valueAt<KnobBool, bool>(_enableRemap, p.enableRemap, time, view);
    if (p.enableRemap) {
        p.remap = geoMaskRampOf(_remap);
    }
    p.operation = geoMaskOperationFromIndex(valueAt<KnobChoice, int>(_operation, 0, time, view));
    p.blend = valueAt<KnobDouble, double>(_blend, p.blend, time, view);
    p.clamp = valueAt<KnobBool, bool>(_clamp, p.clamp, time, view);

    return p;
}

void
GeoMaskOutputKnobs::updateEnabled()
{
    if (const KnobParametricPtr remap = _remap.lock()) {
        GeoAttribOps::geoOpsEnableWhen(_enableRemap.lock(), remap);
    }
}

bool
GeoMaskOutputKnobs::isToggle(const KnobI* k) const
{
    const KnobBoolPtr enable = _enableRemap.lock();

    return enable && (k == enable.get());
}

GeoDetailConstPtr
geoMaskFalseColour(const GeoDetailConstPtr& output,
                   const std::string& attribute)
{
    if (!output) {
        return output;
    }
    const GeoAttribute* source = output->findAttribute(eGeoAttribClassPoint, attribute);
    if (!source || source->isArray() || (source->storage() == eGeoStorageString) || (source->storage() == eGeoStorageDict)) {
        return output;
    }
    std::vector<double> values;
    GeoAttribOps::readAll(*source, values);
    const std::size_t stride = (std::size_t)source->tupleSize();
    const std::vector<std::size_t> offsets = geoLiveOffsets(output->pointMap());

    GeoDetailBuilder builder(*output);
    builder.removeAttribute(eGeoAttribClassVertex, "Cd");
    builder.removeAttribute(eGeoAttribClassPrimitive, "Cd");
    builder.removeAttribute(eGeoAttribClassPoint, "Cd");
    GeoAttributeDesc desc;
    desc.name = "Cd";
    desc.storage = eGeoStorageFloat32;
    desc.tupleSize = 3;
    desc.typeInfo = eGeoTypeInfoColour;
    GeoAttribute& cd = builder.addAttribute(eGeoAttribClassPoint, desc);
    for (const std::size_t offset : offsets) {
        const std::size_t at = offset * stride;
        const double v = (at < values.size()) ? values[at] : 0.;
        const GeoColour3 c = geoVisualiserRampColour(eGeoVisualiserRampInfraRed, std::isfinite(v) ? v : 0.);
        cd.setTuple<float>(offset, std::span<const float>(c.data(), 3));
    }

    return std::make_shared<const GeoDetail>(builder.finish());
}

GeoMaskDisplayNode::~GeoMaskDisplayNode()
{
}

bool
GeoMaskDisplayState::setActive(bool active)
{
    if (_active.exchange(active) == active) {
        return false;
    }
    ++_revision;

    return true;
}

U64
GeoMaskDisplayState::revision() const
{
    return _active.load() ? _revision.load() : 0;
}

GeoDetailConstPtr
GeoMaskDisplayState::displayDetail(const GeoDetailConstPtr& output,
                                   const std::string& attribute) const
{
    if (!output || !_active.load()) {
        return output;
    }
    std::lock_guard<std::mutex> guard(_lock);
    if ((_source != output) || (_attribute != attribute) || !_result) {
        _result = geoMaskFalseColour(output, attribute);
        _source = output;
        _attribute = attribute;
    }

    return _result;
}

void
GeoMaskGuideState::setShown(bool shown)
{
    if (_shown.exchange(shown) != shown) {
        ++_revision;
    }
}

void
GeoMaskGuideState::setGuide(const GeoDetailConstPtr& guide)
{
    std::lock_guard<std::mutex> lock(_lock);
    if (_guide != guide) {
        _guide = guide;
        ++_revision;
    }
}

U64
GeoMaskGuideState::revision() const
{
    return _shown.load() ? _revision.load() : 0;
}

GeoDetailConstPtr
GeoMaskGuideState::compose(const GeoDetailConstPtr& display) const
{
    if (!display || !_shown.load()) {
        return display;
    }
    std::lock_guard<std::mutex> lock(_lock);
    if (!_guide) {
        return display;
    }
    if ((_source != display) || (_composedGuide != _guide) || !_result) {
        const GeoDetailConstPtr inputs[] = { display, _guide };
        std::vector<std::string> warnings;
        _result = std::make_shared<const GeoDetail>(GeoMerge::merge(std::span<const GeoDetailConstPtr>(inputs, 2), &warnings));
        _source = display;
        _composedGuide = _guide;
    }

    return _result;
}

U64
geoMaskDisplayRevision(const GeoMaskDisplayState& display,
                       const GeoMaskGuideState& guide)
{
    const U64 a = display.revision();
    const U64 b = guide.revision();
    if ((a == 0) && (b == 0)) {
        return 0;
    }

    return (a * 0x9E3779B97F4A7C15ULL) ^ (b + 0x632BE59BD9B4E019ULL);
}

NATRON_NAMESPACE_EXIT
