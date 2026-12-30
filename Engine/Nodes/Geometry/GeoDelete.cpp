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

#include "GeoDelete.h"

#include <cstddef>
#include <cstdint>
#include <exception>
#include <set>
#include <span>
#include <string>
#include <vector>

#include "Engine/AppManager.h"
#include "Engine/ChoiceOption.h"
#include "Engine/Geo/GeoGroupOps.h"
#include "Engine/KnobTypes.h"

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
} // anonymous namespace

namespace {

const GeoGroupSelectionRules kGroupRules { { eGeoSelectionClassPoints, eGeoSelectionClassPrimitives, eGeoSelectionClassEdges },
                                           eGeoSelectionClassPrimitives };
} // anonymous namespace

bool
GeoDelete::deleteElements(GeoDetailBuilder& builder,
                          const GeoDeleteParams& params,
                          std::string* error)
{
    const GeoDetail& detail = builder.detail();
    GeoGroupSelection selection;
    if (!geoResolveGroupSelection(detail, params.group, params.groupType, kGroupRules, &selection, error)) {
        return false;
    }
    GeoSelectionClassEnum groupClass = params.groupType.value_or(eGeoSelectionClassPrimitives);
    if (!selection.everything()) {
        groupClass = selection.groupClass();
    }
    // Points and edges delete points, so a primitive using any of them goes too; only a
    // primitive selection deletes primitives alone.
    const GeoAttribClassEnum cls = groupClass == eGeoSelectionClassPrimitives ? eGeoAttribClassPrimitive : eGeoAttribClassPoint;
    GeoElementMask selected = selection.elements(detail, cls);
    selected.resize(detail.elementOffsetSize(cls), 0);
    if (params.deleteNonSelected) {
        detail.indexMap(cls).forEachLive([&](GeoIndex /*index*/, GeoOffset offset) {
            selected[std::size_t(offset)] = !selected[std::size_t(offset)];
        });
    }
    const std::vector<GeoOffset> doomed = geoMaskedOffsets(selected);
    if (doomed.empty()) {
        return true;
    }

    if (cls == eGeoAttribClassPrimitive) {
        builder.deletePrimitives(doomed, params.deleteUnusedPoints);

        return true;
    }

    std::vector<GeoOffset> primitives;
    detail.primitiveMap().forEachLive([&](GeoIndex /*index*/, GeoOffset prim) {
        const GeoVertexRange range = detail.primitiveVertices(prim);
        for (GeoOffset v = range.start; v < range.start + range.count; ++v) {
            if (selected[std::size_t(detail.vertexPoint(v))]) {
                primitives.push_back(prim);
                break;
            }
        }
    });
    if (!primitives.empty()) {
        builder.deletePrimitives(primitives, false);
    }
    builder.deletePoints(doomed, eGeoPointDeleteDegenerate);

    return true;
}

GeoDelete::GeoDelete(NodePtr node)
    : NativeEffectBase(node)
{
}

GeoDelete::~GeoDelete()
{
}

const NodeSpec*
GeoDelete::nodeSpec() const
{
    return staticNodeSpec<kNodeSpec>();
}

void
GeoDelete::initializeKnobs()
{
    KnobPagePtr page = createKnob<KnobPage>(tr("Controls").toStdString());

    _group.declare(this, page, kGeoDeleteParamGroup, kGeoDeleteParamGroupType, kGroupRules,
                   tr("The elements to delete. Deleting points or edges deletes the points and every primitive using any of "
                      "them; Delete Non Selected with a blank group keeps everything."));

    KnobBoolPtr nonSelected = AppManager::createKnob<KnobBool>(this, tr("Delete Non Selected").toStdString());
    nonSelected->setName(kGeoDeleteParamDeleteNonSelected);
    nonSelected->setHintToolTip(tr("Deletes every element the group does not select, keeping only the selection.").toStdString());
    nonSelected->setDefaultValue(false);
    nonSelected->setAnimationEnabled(false);
    page->addKnob(nonSelected);
    _deleteNonSelected = nonSelected;

    KnobBoolPtr unused = AppManager::createKnob<KnobBool>(this, tr("Delete Unused Points").toStdString());
    unused->setName(kGeoDeleteParamDeleteUnusedPoints);
    unused->setHintToolTip(tr("Also deletes the points no remaining primitive uses.").toStdString());
    unused->setDefaultValue(true);
    unused->setAnimationEnabled(false);
    page->addKnob(unused);
    _deleteUnusedPoints = unused;

    updateVisibility();
}

void
GeoDelete::updateVisibility()
{
    const KnobChoicePtr groupType = _group.typeKnob();
    const KnobBoolPtr unused = _deleteUnusedPoints.lock();
    if (groupType && unused) {
        const std::string type = groupType->getEntry(groupType->getValue()).id;
        unused->setSecret(type == geoSelectionClassId(eGeoSelectionClassPoints) || type == geoSelectionClassId(eGeoSelectionClassEdges));
    }
}

void
GeoDelete::onKnobsLoaded()
{
    updateVisibility();
}

bool
GeoDelete::knobChanged(KnobI* k,
                       ValueChangedReasonEnum /*reason*/,
                       ViewSpec /*view*/,
                       double /*time*/,
                       bool /*originatedFromMainThread*/)
{
    const KnobChoicePtr groupType = _group.typeKnob();
    if (groupType && k == groupType.get()) {
        updateVisibility();

        return true;
    }

    return false;
}

StatusEnum
GeoDelete::renderGeometry(const GeoRenderActionArgs& args,
                          GeoDetailConstPtr* outputDetail,
                          std::string* errorMessage)
{
    GeoDeleteParams p;
    p.group = _group.pattern(args.time, args.view);
    p.groupType = _group.type(args.time, args.view);
    p.deleteNonSelected = valueAt<bool>(_deleteNonSelected, p.deleteNonSelected, args.time, args.view);
    p.deleteUnusedPoints = valueAt<bool>(_deleteUnusedPoints, p.deleteUnusedPoints, args.time, args.view);

    return renderGeometryFromInput(args, 0, [&p](GeoDetailBuilder& detail, std::string* error) {
        try {
            return deleteElements(detail, p, error) ? eStatusOK : eStatusFailed;
        } catch (const std::exception& e) {
            if (error) {
                *error = e.what();
            }

            return eStatusFailed;
        } }, outputDetail, errorMessage);
}

NATRON_NAMESPACE_EXIT
