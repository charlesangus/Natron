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

#include "GeoPrototypes.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <string>
#include <unordered_map>
#include <vector>

#include <QString>

#include "Engine/ChoiceOption.h"
#include "Engine/Geo/GeoOpUtils.h"
#include "Engine/KnobTypes.h"
#include "Engine/Nodes/Geometry/GeoAttribOpsCommon.h"
#include "Engine/Nodes/Geometry/GeoAttribRandomize.h"

NATRON_NAMESPACE_ENTER

namespace {

double
unitFromBits(std::uint64_t bits)
{
    return (double)(bits >> 11) * (1. / 9007199254740992.);
}

bool
fail(std::string* error,
     const std::string& message)
{
    if (error) {
        *error = message;
    }

    return false;
}

const GeoAttribute*
stringAttribute(const GeoDetail& detail,
                GeoAttribClassEnum cls,
                const std::string& name,
                const char* what,
                std::string* error)
{
    const GeoAttribute* attribute = detail.findAttribute(cls, name);
    if (!attribute) {
        fail(error, std::string("GeoPrototypes: there is no ") + what + " attribute \"" + name + "\".");

        return nullptr;
    }
    if (attribute->storage() != eGeoStorageString || attribute->isArray()) {
        fail(error, std::string("GeoPrototypes: the ") + what + " attribute \"" + name + "\" does not hold strings.");

        return nullptr;
    }

    return attribute;
}

// Matching uses the first prototype, by number, with each string.
std::unordered_map<std::string, GeoIndex>
prototypesByString(const GeoDetail& prototypes,
                   const GeoAttribute& attribute,
                   const std::vector<GeoIndex>& candidates)
{
    std::unordered_map<std::string, GeoIndex> out;
    const GeoIndexMap& prims = prototypes.primitiveMap();
    for (GeoIndex number : candidates) {
        out.emplace(std::string(attribute.getString(std::size_t(prims.offsetFromIndex(number)))), number);
    }

    return out;
}

bool
applyRow(GeoDetailBuilder& builder,
         const GeoDetail& prototypes,
         const GeoPrototypesRow& row,
         int rowNumber,
         std::string* errorMessage,
         std::vector<std::string>* warnings)
{
    const GeoDetail& detail = builder.detail();
    std::string error;
    GeoElementMask points;
    if (!GeoAttribOps::selectElements(detail, eGeoAttribClassPoint, row.pointsGroup, &points, &error)) {
        return fail(errorMessage, error);
    }
    GeoElementMask prims;
    if (!GeoAttribOps::selectElements(prototypes, eGeoAttribClassPrimitive, row.prototypesGroup, &prims, &error)) {
        return fail(errorMessage, error);
    }
    if (row.pointAttribute.empty()) {
        return fail(errorMessage, "GeoPrototypes: row " + std::to_string(rowNumber) + " needs a point attribute name.");
    }

    std::vector<GeoIndex> candidates;
    prototypes.primitiveMap().forEachLive([&](GeoIndex index, GeoOffset offset) {
        if (std::size_t(offset) < prims.size() && prims[std::size_t(offset)]) {
            candidates.push_back(index);
        }
    });

    const std::vector<GeoOffset> selected = geoMaskedOffsets(points);
    if (selected.empty()) {
        return true;
    }
    if (candidates.empty()) {
        if (warnings) {
            warnings->push_back("GeoPrototypes: row " + std::to_string(rowNumber) + "'s Prototypes Group selects no prototype; its "
                                + std::to_string(selected.size()) + " points are left unchanged.");
        }

        return true;
    }

    std::vector<GeoIndex> chosen(points.size(), -1);
    std::size_t unmatched = 0;
    switch (row.prototypeIndex) {
    case eGeoPrototypesPrototypeIndexRandom: {
        std::vector<double> ids;
        int idTupleSize = 1;
        if (const GeoAttribute* id = detail.findAttribute(eGeoAttribClassPoint, "id"); id && GeoAttribOps::requireNumeric(*id, nullptr)) {
            GeoAttribOps::readAll(*id, ids);
            idTupleSize = id->tupleSize();
        }
        const std::uint64_t seed = (std::uint64_t)(std::int64_t)row.seed;
        const GeoIndexMap& pointMap = detail.pointMap();
        for (GeoOffset offset : selected) {
            const std::size_t o = std::size_t(offset);
            const std::int64_t key = ids.empty() ? (std::int64_t)pointMap.indexFromOffset(offset) : (std::int64_t)std::llround(ids[o * std::size_t(idTupleSize)]);
            const std::size_t pick = std::min(candidates.size() - 1, (std::size_t)(unitFromBits(geoRandomBits(seed, key, 0)) * (double)candidates.size()));
            chosen[o] = candidates[pick];
        }
        break;
    }
    case eGeoPrototypesPrototypeIndexIndex: {
        const GeoAttribute* attribute = detail.findAttribute(eGeoAttribClassPoint, row.prototypeAttribute);
        if (!attribute) {
            return fail(errorMessage, "GeoPrototypes: there is no point attribute \"" + row.prototypeAttribute + "\".");
        }
        if (!GeoAttribOps::requireNumeric(*attribute, &error)) {
            return fail(errorMessage, error);
        }
        std::vector<double> values;
        GeoAttribOps::readAll(*attribute, values);
        const std::size_t tupleSize = (std::size_t)attribute->tupleSize();
        const GeoIndexMap& primMap = prototypes.primitiveMap();
        for (GeoOffset offset : selected) {
            const std::size_t o = std::size_t(offset);
            const double v = values[o * tupleSize];
            bool found = false;
            if (std::isfinite(v) && v >= 0. && v < (double)prototypes.primitiveCount()) {
                const GeoIndex number = (GeoIndex)std::llround(v);
                const GeoOffset primOffset = primMap.offsetFromIndex(number);
                found = number < prototypes.primitiveCount() && std::size_t(primOffset) < prims.size() && prims[std::size_t(primOffset)];
                if (found) {
                    chosen[o] = number;
                }
            }
            unmatched += !found;
        }
        break;
    }
    case eGeoPrototypesPrototypeIndexName:
    case eGeoPrototypesPrototypeIndexPath: {
        const GeoAttribute* pointNames = stringAttribute(detail, eGeoAttribClassPoint, row.prototypeAttribute, "point", errorMessage);
        if (!pointNames) {
            return false;
        }
        const GeoAttribute* primNames = stringAttribute(prototypes, eGeoAttribClassPrimitive, row.prototypeAttribute, "Prototypes primitive", errorMessage);
        if (!primNames) {
            return false;
        }
        const std::unordered_map<std::string, GeoIndex> byName = prototypesByString(prototypes, *primNames, candidates);
        for (GeoOffset offset : selected) {
            const auto found = byName.find(std::string(pointNames->getString(std::size_t(offset))));
            if (found == byName.end()) {
                ++unmatched;
            } else {
                chosen[std::size_t(offset)] = found->second;
            }
        }
        break;
    }
    }

    if (unmatched && warnings) {
        warnings->push_back("GeoPrototypes: row " + std::to_string(rowNumber) + " left " + std::to_string(unmatched)
                            + " points unchanged: their \"" + row.prototypeAttribute + "\" matches no prototype in its Prototypes Group.");
    }

    GeoElementMask matched(points.size(), 0);
    for (std::size_t o = 0; o < chosen.size(); ++o) {
        matched[o] = chosen[o] >= 0;
    }

    if (row.pointIndex == eGeoPrototypesPointIndexIndex) {
        GeoAttributeDesc desc;
        desc.name = row.pointAttribute;
        desc.storage = eGeoStorageInt32;
        GeoAttribute* attribute = GeoAttribOps::writableNumericAttribute(builder, eGeoAttribClassPoint, desc, &error);
        if (!attribute) {
            return fail(errorMessage, error);
        }
        GeoAttribOps::editSelected(*attribute, matched, [&chosen](std::size_t offset, double* tuple) {
            tuple[0] = (double)chosen[offset];
        });

        return true;
    }

    const char* sourceName = row.pointIndex == eGeoPrototypesPointIndexName ? "name" : "path";
    const GeoAttribute* source = stringAttribute(prototypes, eGeoAttribClassPrimitive, sourceName, "Prototypes primitive", errorMessage);
    if (!source) {
        return false;
    }
    GeoAttribute* target = nullptr;
    if (const GeoAttribute* existing = detail.findAttribute(eGeoAttribClassPoint, row.pointAttribute)) {
        if (existing->storage() != eGeoStorageString || existing->isArray()) {
            return fail(errorMessage, "GeoPrototypes: the point attribute \"" + row.pointAttribute + "\" exists and does not hold strings.");
        }
        target = builder.attributeForWriting(eGeoAttribClassPoint, row.pointAttribute);
    } else {
        target = &builder.addAttribute(eGeoAttribClassPoint, GeoAttributeDesc { row.pointAttribute, eGeoStorageString, 1, eGeoTypeInfoNone, false });
    }
    const GeoIndexMap& primMap = prototypes.primitiveMap();
    for (std::size_t o = 0; o < chosen.size(); ++o) {
        if (chosen[o] >= 0) {
            target->setString(o, source->getString(std::size_t(primMap.offsetFromIndex(chosen[o]))));
        }
    }

    return true;
} // applyRow
} // anonymous namespace

const char*
geoPrototypesPointAttributeDefault(GeoPrototypesPointIndexEnum mode)
{
    switch (mode) {
    case eGeoPrototypesPointIndexName:
        return "name";
    case eGeoPrototypesPointIndexPath:
        return "path";
    case eGeoPrototypesPointIndexIndex:
        break;
    }

    return "index";
}

const char*
geoPrototypesPrototypeAttributeDefault(GeoPrototypesPrototypeIndexEnum mode)
{
    switch (mode) {
    case eGeoPrototypesPrototypeIndexName:
        return "name";
    case eGeoPrototypesPrototypeIndexPath:
        return "path";
    case eGeoPrototypesPrototypeIndexRandom:
    case eGeoPrototypesPrototypeIndexIndex:
        break;
    }

    return "index";
}

bool
geoPrototypes(GeoDetailBuilder& builder,
              const GeoDetail& prototypes,
              const GeoPrototypesParams& params,
              std::string* errorMessage,
              std::vector<std::string>* warnings)
{
    try {
        for (std::size_t i = 0; i < params.rows.size(); ++i) {
            if (!applyRow(builder, prototypes, params.rows[i], (int)i + 1, errorMessage, warnings)) {
                return false;
            }
        }
    } catch (const std::exception& e) {
        return fail(errorMessage, e.what());
    }

    return true;
}

namespace {

RepeatedKnobSpec
stringSpec(const char* stem,
           const QString& label,
           const QString& hint,
           const char* defaultValue)
{
    RepeatedKnobSpec s;
    s.type = RepeatedKnobSpec::Type::String;
    s.stem = stem;
    s.label = label.toStdString();
    s.hint = hint.toStdString();
    s.defaultString = defaultValue;
    s.animates = false;

    return s;
}

RepeatedKnobSpec
choiceSpec(const char* stem,
           const QString& label,
           const QString& hint,
           std::vector<ChoiceOption> options)
{
    RepeatedKnobSpec s;
    s.type = RepeatedKnobSpec::Type::Choice;
    s.stem = stem;
    s.label = label.toStdString();
    s.hint = hint.toStdString();
    s.choices = std::move(options);
    s.defaults = { 0. };
    s.animates = false;

    return s;
}

bool
isAttributeDefault(const std::string& name)
{
    return name.empty() || name == "index" || name == "name" || name == "path";
}
} // anonymous namespace

RepeatedBlockSpec
GeoPrototypes::rowSpec()
{
    RepeatedBlockSpec spec;
    spec.countName = kGeoPrototypesParamGroups;
    spec.countLabel = tr("Groups").toStdString();
    spec.countHint = tr("The number of rows. They are applied in order, so a later row overrides an earlier one on the points "
                        "both select.")
                         .toStdString();
    spec.countDefault = 1;
    spec.countMinimum = 0;
    spec.countMaximum = 64;
    spec.groupStem = "group";
    spec.groupLabel = tr("Group").toStdString();
    spec.groupLabelShowsIndex = true;
    spec.knobNamesCarryGroup = true;

    spec.knobs.push_back(stringSpec(kGeoPrototypesEntryPointsGroup, tr("Points Group"),
                                    tr("The points this row assigns a prototype to. Blank selects every point."), ""));

    std::vector<ChoiceOption> written;
    written.push_back(ChoiceOption("index", tr("Index Attribute").toStdString(),
                                   tr("Writes the prototype's number, counting every primitive of the Prototypes input from 0.").toStdString()));
    written.push_back(ChoiceOption("name", tr("Name Attribute").toStdString(),
                                   tr("Writes the prototype's name primitive attribute.").toStdString()));
    written.push_back(ChoiceOption("path", tr("Path Attribute").toStdString(),
                                   tr("Writes the prototype's path primitive attribute.").toStdString()));
    spec.knobs.push_back(choiceSpec(kGeoPrototypesEntryPointIndex, tr("Point Index"),
                                    tr("What each point receives about its prototype."), written));
    spec.knobs.push_back(stringSpec(kGeoPrototypesEntryPointAttribute, tr("Point Attribute"),
                                    tr("The point attribute written. Point Index sets it to index, name or path while it holds one of those."),
                                    "index"));

    spec.knobs.push_back(stringSpec(kGeoPrototypesEntryPrototypesGroup, tr("Prototypes Group"),
                                    tr("The Prototypes primitives this row may pick. Blank selects every one."), ""));

    std::vector<ChoiceOption> picked;
    picked.push_back(ChoiceOption("random", tr("Random").toStdString(),
                                  tr("Picks a prototype at random, keyed on the point's id attribute when it has one, else its point "
                                     "number, so removing other points upstream keeps each point's pick.")
                                      .toStdString()));
    picked.push_back(ChoiceOption("index", tr("Index Attribute").toStdString(),
                                  tr("The point's integer attribute holds the prototype's number.").toStdString()));
    picked.push_back(ChoiceOption("name", tr("Name Attribute").toStdString(),
                                  tr("The point's string attribute matches the prototype's primitive attribute of the same name.").toStdString()));
    picked.push_back(ChoiceOption("path", tr("Path Attribute").toStdString(),
                                  tr("The point's string attribute matches the prototype's primitive attribute of the same name.").toStdString()));
    spec.knobs.push_back(choiceSpec(kGeoPrototypesEntryPrototypeIndex, tr("Prototype Index"),
                                    tr("How each point's prototype is picked. Points whose value matches no prototype in the group are left "
                                       "unchanged, with a warning giving their count."),
                                    picked));

    RepeatedKnobSpec seed;
    seed.type = RepeatedKnobSpec::Type::Int;
    seed.stem = kGeoPrototypesEntrySeed;
    seed.label = tr("Seed").toStdString();
    seed.hint = tr("Picks a different random set of prototypes.").toStdString();
    seed.defaults = { 0. };
    seed.minimum = -2147483647.;
    seed.maximum = 2147483647.;
    seed.displayMinimum = 0.;
    seed.displayMaximum = 100.;
    spec.knobs.push_back(seed);

    spec.knobs.push_back(stringSpec(kGeoPrototypesEntryPrototypeAttribute, tr("Prototype Attribute"),
                                    tr("The point attribute holding each point's prototype number, name or path. Name and path are "
                                       "matched against the Prototypes primitive attribute of the same name."),
                                    "index"));

    return spec;
} // GeoPrototypes::rowSpec

GeoPrototypes::GeoPrototypes(NodePtr node)
    : NativeEffectBase(node)
    , _groups(rowSpec())
{
}

GeoPrototypes::~GeoPrototypes()
{
}

const NodeSpec*
GeoPrototypes::nodeSpec() const
{
    return staticNodeSpec<kNodeSpec>();
}

void
GeoPrototypes::initializeKnobs()
{
    KnobPagePtr page = createKnob<KnobPage>(tr("Controls").toStdString());
    _groups.create(this, page);
    for (int block = 1; block <= _groups.getBlockCount(); ++block) {
        updateRowVisibility(block);
    }
}

void
GeoPrototypes::updateRowVisibility(int block)
{
    const KnobChoicePtr mode = _groups.getKnob<KnobChoice>(block, kGeoPrototypesEntryPrototypeIndex);
    const bool random = !mode || mode->getValue() == (int)eGeoPrototypesPrototypeIndexRandom;
    if (const KnobIPtr seed = _groups.getKnob(block, kGeoPrototypesEntrySeed)) {
        seed->setSecret(!random);
    }
    if (const KnobIPtr attribute = _groups.getKnob(block, kGeoPrototypesEntryPrototypeAttribute)) {
        attribute->setSecret(random);
    }
}

void
GeoPrototypes::onKnobsAboutToBeLoaded(const Serialization::NodeSerializationPtr& serialization)
{
    _groups.onKnobsAboutToBeLoaded(serialization);
}

void
GeoPrototypes::onKnobsLoaded()
{
    _groups.onKnobsLoaded();
    for (int block = 1; block <= _groups.getBlockCount(); ++block) {
        updateRowVisibility(block);
    }
}

bool
GeoPrototypes::knobChanged(KnobI* k,
                           ValueChangedReasonEnum reason,
                           ViewSpec /*view*/,
                           double /*time*/,
                           bool /*originatedFromMainThread*/)
{
    if (_groups.onKnobChanged(k)) {
        for (int block = 1; block <= _groups.getBlockCount(); ++block) {
            updateRowVisibility(block);
        }

        return true;
    }
    const int block = _groups.blockOfKnob(k);
    if (block <= 0) {
        return false;
    }
    if (reason == eValueChangedReasonUserEdited) {
        const KnobChoicePtr pointIndex = _groups.getKnob<KnobChoice>(block, kGeoPrototypesEntryPointIndex);
        const KnobChoicePtr prototypeIndex = _groups.getKnob<KnobChoice>(block, kGeoPrototypesEntryPrototypeIndex);
        KnobStringPtr attribute;
        const char* name = nullptr;
        if (pointIndex && k == pointIndex.get()) {
            attribute = _groups.getKnob<KnobString>(block, kGeoPrototypesEntryPointAttribute);
            name = geoPrototypesPointAttributeDefault((GeoPrototypesPointIndexEnum)pointIndex->getValue());
        } else if (prototypeIndex && k == prototypeIndex.get()) {
            attribute = _groups.getKnob<KnobString>(block, kGeoPrototypesEntryPrototypeAttribute);
            name = geoPrototypesPrototypeAttributeDefault((GeoPrototypesPrototypeIndexEnum)prototypeIndex->getValue());
        }
        if (attribute && name && isAttributeDefault(attribute->getValue())) {
            attribute->setValue(name);
        }
    }
    updateRowVisibility(block);

    return true;
} // GeoPrototypes::knobChanged

StatusEnum
GeoPrototypes::renderGeometry(const GeoRenderActionArgs& args,
                              GeoDetailConstPtr* outputDetail,
                              std::string* errorMessage)
{
    const GeoDetailConstPtr prototypes = args.getInputDetail(1);
    if (!prototypes) {
        if (errorMessage) {
            *errorMessage = tr("GeoPrototypes needs geometry on its Prototypes input.").toStdString();
        }

        return eStatusFailed;
    }

    GeoPrototypesParams p;
    p.rows.clear();
    for (int block = 1; block <= _groups.getBlockCount(); ++block) {
        GeoPrototypesRow row;
        if (const KnobStringPtr k = _groups.getKnob<KnobString>(block, kGeoPrototypesEntryPointsGroup)) {
            row.pointsGroup = k->getValueAtTime(args.time, 0, args.view);
        }
        if (const KnobChoicePtr k = _groups.getKnob<KnobChoice>(block, kGeoPrototypesEntryPointIndex)) {
            row.pointIndex = (GeoPrototypesPointIndexEnum)std::clamp(k->getValueAtTime(args.time, 0, args.view), 0, 2);
        }
        if (const KnobStringPtr k = _groups.getKnob<KnobString>(block, kGeoPrototypesEntryPointAttribute)) {
            row.pointAttribute = k->getValueAtTime(args.time, 0, args.view);
        }
        if (const KnobStringPtr k = _groups.getKnob<KnobString>(block, kGeoPrototypesEntryPrototypesGroup)) {
            row.prototypesGroup = k->getValueAtTime(args.time, 0, args.view);
        }
        if (const KnobChoicePtr k = _groups.getKnob<KnobChoice>(block, kGeoPrototypesEntryPrototypeIndex)) {
            row.prototypeIndex = (GeoPrototypesPrototypeIndexEnum)std::clamp(k->getValueAtTime(args.time, 0, args.view), 0, 3);
        }
        if (const KnobIntPtr k = _groups.getKnob<KnobInt>(block, kGeoPrototypesEntrySeed)) {
            row.seed = k->getValueAtTime(args.time, 0, args.view);
        }
        if (const KnobStringPtr k = _groups.getKnob<KnobString>(block, kGeoPrototypesEntryPrototypeAttribute)) {
            row.prototypeAttribute = k->getValueAtTime(args.time, 0, args.view);
        }
        p.rows.push_back(row);
    }

    std::vector<std::string> warnings;
    const StatusEnum status = renderGeometryFromInput(args, 0, [&](GeoDetailBuilder& detail, std::string* error) { return geoPrototypes(detail, *prototypes, p, error, &warnings) ? eStatusOK : eStatusFailed; }, outputDetail, errorMessage);
    if (status != eStatusOK || warnings.empty()) {
        clearPersistentMessage(false);
    } else {
        std::string text;
        for (const std::string& w : warnings) {
            text += (text.empty() ? "" : "\n") + w;
        }
        setPersistentMessage(eMessageTypeWarning, text);
    }

    return status;
} // GeoPrototypes::renderGeometry

NATRON_NAMESPACE_EXIT
