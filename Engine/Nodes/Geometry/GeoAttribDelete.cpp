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

#include "GeoAttribDelete.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <exception>
#include <memory>
#include <string>
#include <vector>

#include "Engine/AppManager.h"
#include "Engine/Geo/GeoOpUtils.h"
#include "Engine/KnobTypes.h"
#include "Engine/Nodes/Geometry/GeoAttribOpsCommon.h"

NATRON_NAMESPACE_ENTER

namespace {

constexpr std::array<GeoAttribClassEnum, kGeoAttribClassCount> kClasses = {
    eGeoAttribClassPoint,
    eGeoAttribClassVertex,
    eGeoAttribClassPrimitive,
    eGeoAttribClassDetail,
};

bool
isPosition(GeoAttribClassEnum cls,
           const std::string& name)
{
    return cls == eGeoAttribClassPoint && name == GeoDetail::kPositionName;
}

template <typename T>
T
valueAt(const std::weak_ptr<Knob<T>>& knob,
        T fallback,
        double time,
        ViewSpec view)
{
    if (const std::shared_ptr<Knob<T>> locked = knob.lock()) {
        // knobChanged reports ViewSpec::all() for changes that apply to every view, which a value read rejects.
        return locked->getValueAtTime(time, 0, view.isAll() ? ViewSpec(0) : view);
    }

    return fallback;
}
} // anonymous namespace

std::string
GeoAttribDelete::effectivePattern(const GeoAttribDeleteParams& params,
                                  GeoAttribClassEnum cls,
                                  const GeoDetail* reference)
{
    const std::string& typed = params.patterns[std::size_t(cls)];
    if (!params.prependReference || !reference) {
        return typed;
    }
    std::string pattern;
    const std::size_t count = reference->attributeCount(cls);
    for (std::size_t i = 0; i < count; ++i) {
        pattern += reference->attribute(cls, i).name();
        pattern += ' ';
    }

    return pattern + typed;
}

bool
GeoAttribDelete::namesPosition(const GeoAttribDeleteParams& params)
{
    const std::string& typed = params.patterns[std::size_t(eGeoAttribClassPoint)];
    const std::vector<std::string> terms = GeoAttribOps::splitNames(typed);
    const bool selectsPosition = geoNameMatchesPattern(typed, GeoDetail::kPositionName);
    if (params.deleteNonSelected) {
        const std::string excluded = std::string("^") + GeoDetail::kPositionName;

        return std::find(terms.begin(), terms.end(), excluded) != terms.end() && !selectsPosition;
    }

    return std::find(terms.begin(), terms.end(), GeoDetail::kPositionName) != terms.end() && selectsPosition;
}

std::array<std::vector<std::string>, kGeoAttribClassCount>
GeoAttribDelete::deleteAttributes(GeoDetailBuilder& builder,
                                  const GeoAttribDeleteParams& params,
                                  const GeoDetail* reference,
                                  bool* namedPosition)
{
    std::array<std::vector<std::string>, kGeoAttribClassCount> removed;
    if (namedPosition) {
        *namedPosition = false;
    }
    const GeoDetail input = builder.detail();
    for (const GeoAttribClassEnum cls : kClasses) {
        const std::string pattern = effectivePattern(params, cls, reference);
        std::vector<std::string>& names = removed[std::size_t(cls)];
        const std::size_t count = input.attributeCount(cls);
        for (std::size_t i = 0; i < count; ++i) {
            const std::string& name = input.attribute(cls, i).name();
            if (isPosition(cls, name)) {
                continue;
            }
            if (geoNameMatchesPattern(pattern, name) != params.deleteNonSelected) {
                names.push_back(name);
            }
        }
        for (const std::string& name : names) {
            builder.removeAttribute(cls, name);
        }
    }

    if (namedPosition) {
        *namedPosition = namesPosition(params);
    }

    return removed;
}

GeoAttribDelete::GeoAttribDelete(NodePtr node)
    : NativeEffectBase(node)
{
}

GeoAttribDelete::~GeoAttribDelete()
{
}

const NodeSpec*
GeoAttribDelete::nodeSpec() const
{
    return staticNodeSpec<kNodeSpec>();
}

void
GeoAttribDelete::initializeKnobs()
{
    KnobPagePtr page = createKnob<KnobPage>(tr("Controls").toStdString());

    KnobBoolPtr prepend = AppManager::createKnob<KnobBool>(this, tr("Prepend Reference").toStdString());
    prepend->setName(kGeoAttribDeleteParamPrependReference);
    prepend->setHintToolTip(tr("Puts the names of the Reference input's attributes of each class before that class's pattern, so the attributes the Reference has are selected too. "
                               "A term of the pattern starting with ^ can still remove them again. The Reference input is only read while this is on.")
                                .toStdString());
    prepend->setDefaultValue(false);
    prepend->setAnimationEnabled(false);
    page->addKnob(prepend);
    _prependReference = prepend;

    KnobBoolPtr nonSelected = AppManager::createKnob<KnobBool>(this, tr("Delete Non Selected").toStdString());
    nonSelected->setName(kGeoAttribDeleteParamDeleteNonSelected);
    nonSelected->setHintToolTip(tr("Keeps the attributes the patterns select and deletes every other one, class by class. A blank pattern then deletes every attribute of its class. "
                                   "P is always kept.")
                                    .toStdString());
    nonSelected->setDefaultValue(false);
    nonSelected->setAnimationEnabled(false);
    page->addKnob(nonSelected);
    _deleteNonSelected = nonSelected;

    const QString patternHint = tr("Names or globs (* matches any run of characters, ? one character), separated by spaces. "
                                   "A term starting with ^ removes the names it matches. A pattern that matches nothing changes nothing.");
    const auto addPattern = [&](GeoAttribClassEnum cls, const char* name, const QString& label, const QString& what) {
        KnobStringPtr knob = createKnob<KnobString>(label.toStdString());
        knob->setName(name);
        knob->setHintToolTip((what + QLatin1Char(' ') + patternHint).toStdString());
        knob->setAnimationEnabled(false);
        page->addKnob(knob);
        _patterns[std::size_t(cls)] = knob;
    };
    addPattern(eGeoAttribClassPoint, kGeoAttribDeleteParamPointAttributes, tr("Point Attributes"),
               tr("The point attributes to delete. P is never deleted."));
    addPattern(eGeoAttribClassVertex, kGeoAttribDeleteParamVertexAttributes, tr("Vertex Attributes"),
               tr("The vertex attributes to delete."));
    addPattern(eGeoAttribClassPrimitive, kGeoAttribDeleteParamPrimitiveAttributes, tr("Primitive Attributes"),
               tr("The primitive attributes to delete."));
    addPattern(eGeoAttribClassDetail, kGeoAttribDeleteParamDetailAttributes, tr("Detail Attributes"),
               tr("The detail attributes to delete."));
}

GeoAttribDeleteParams
GeoAttribDelete::readParams(double time,
                            ViewSpec view) const
{
    GeoAttribDeleteParams p;
    p.prependReference = valueAt<bool>(_prependReference, p.prependReference, time, view);
    p.deleteNonSelected = valueAt<bool>(_deleteNonSelected, p.deleteNonSelected, time, view);
    for (const GeoAttribClassEnum cls : kClasses) {
        p.patterns[std::size_t(cls)] = valueAt<std::string>(_patterns[std::size_t(cls)], std::string(), time, view);
    }

    return p;
}

FramesNeededMap
GeoAttribDelete::getFramesNeeded(double time,
                                 ViewIdx view)
{
    FramesNeededMap frames = NativeEffectBase::getFramesNeeded(time, view);
    // Without Prepend Reference the Reference input does not change the result, so it is not cooked.
    if (!readParams(time, view).prependReference) {
        frames.erase(1);
    }

    return frames;
}

void
GeoAttribDelete::onKnobsLoaded()
{
    updatePositionMessage(0., ViewSpec(0));
}

bool
GeoAttribDelete::knobChanged(KnobI* k,
                             ValueChangedReasonEnum /*reason*/,
                             ViewSpec view,
                             double time,
                             bool /*originatedFromMainThread*/)
{
    const KnobIPtr watched[] = { _deleteNonSelected.lock(), _patterns[std::size_t(eGeoAttribClassPoint)].lock() };
    for (const KnobIPtr& knob : watched) {
        if (knob && (k == knob.get())) {
            updatePositionMessage(time, view);

            return true;
        }
    }

    return false;
}

void
GeoAttribDelete::updatePositionMessage(double time,
                                       ViewSpec view)
{
    if (namesPosition(readParams(time, view))) {
        setPersistentMessage(eMessageTypeInfo, tr("P is never deleted, so the point pattern leaves it in place.").toStdString());
    } else {
        clearPersistentMessage(false);
    }
}

StatusEnum
GeoAttribDelete::renderGeometry(const GeoRenderActionArgs& args,
                                GeoDetailConstPtr* outputDetail,
                                std::string* errorMessage)
{
    const GeoAttribDeleteParams params = readParams(args.time, args.view);
    const GeoDetailConstPtr reference = params.prependReference ? args.getInputDetail(1) : GeoDetailConstPtr();
    return renderGeometryFromInput(args, 0, [&params, &reference](GeoDetailBuilder& detail, std::string* error) {
        try {
            deleteAttributes(detail, params, reference.get(), nullptr);

            return eStatusOK;
        } catch (const std::exception& e) {
            if (error) {
                *error = e.what();
            }

            return eStatusFailed;
        } }, outputDetail, errorMessage);
}

NATRON_NAMESPACE_EXIT
