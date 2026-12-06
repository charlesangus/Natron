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

#include "GeoAttribPromote.h"

#include <algorithm>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <map>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "Engine/AppManager.h"
#include "Engine/ChoiceOption.h"
#include "Engine/Geo/GeoOpUtils.h"
#include "Engine/KnobTypes.h"
#include "Engine/Nodes/Geometry/GeoAttribOpsCommon.h"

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

bool
isBlank(const std::string& text)
{
    return text.find_first_not_of(" \t\r\n") == std::string::npos;
}

const char*
className(GeoAttribClassEnum cls)
{
    switch (cls) {
    case eGeoAttribClassPoint:
        return "point";
    case eGeoAttribClassVertex:
        return "vertex";
    case eGeoAttribClassPrimitive:
        return "primitive";
    case eGeoAttribClassDetail:
        return "detail";
    }

    return "";
}

std::vector<std::string>
splitTerms(const std::string& text)
{
    std::vector<std::string> terms;
    std::string current;
    for (const char ch : text) {
        if (ch == ' ' || ch == '\t' || ch == '\r' || ch == '\n') {
            if (!current.empty()) {
                terms.push_back(std::move(current));
                current.clear();
            }
        } else {
            current += ch;
        }
    }
    if (!current.empty()) {
        terms.push_back(std::move(current));
    }

    return terms;
}

bool
matchCapturing(std::string_view pattern,
               std::string_view s,
               std::vector<std::string>& captures)
{
    if (pattern.empty()) {
        return s.empty();
    }
    if (pattern.front() == '*') {
        for (std::size_t len = 0; len <= s.size(); ++len) {
            captures.emplace_back(s.substr(0, len));
            if (matchCapturing(pattern.substr(1), s.substr(len), captures)) {
                return true;
            }
            captures.pop_back();
        }

        return false;
    }
    if (s.empty()) {
        return false;
    }
    if (pattern.front() == '?') {
        captures.emplace_back(s.substr(0, 1));
        if (matchCapturing(pattern.substr(1), s.substr(1), captures)) {
            return true;
        }
        captures.pop_back();

        return false;
    }

    return pattern.front() == s.front() && matchCapturing(pattern.substr(1), s.substr(1), captures);
}

std::int64_t
componentKey(const GeoAttribute& a,
             std::size_t offset,
             int component)
{
    switch (a.storage()) {
    case eGeoStorageInt32:
    case eGeoStorageString:
    case eGeoStorageDict:
        return a.get<std::int32_t>(offset, component);
    case eGeoStorageInt64:
        return a.get<std::int64_t>(offset, component);
    case eGeoStorageFloat32:
        return std::int64_t(std::bit_cast<std::uint32_t>(a.get<float>(offset, component)));
    case eGeoStorageFloat64:
        return std::bit_cast<std::int64_t>(a.get<double>(offset, component));
    }

    return 0;
}

struct Promotion {
    GeoAttribute source;
    std::string name;
    GeoAttributeDesc desc;
};
} // anonymous namespace

bool
GeoAttribPromote::renameByPattern(const std::string& originalPattern,
                                  const std::string& newPattern,
                                  const std::string& originalName,
                                  std::string* result)
{
    for (const std::string& term : splitTerms(originalPattern)) {
        if (term.front() == '^') {
            continue;
        }
        std::vector<std::string> captures;
        if (!matchCapturing(term, originalName, captures)) {
            continue;
        }
        std::string out;
        std::size_t next = 0;
        for (const char ch : newPattern) {
            if (ch == '*' || ch == '?') {
                if (next < captures.size()) {
                    out += captures[next];
                }
                ++next;
            } else {
                out += ch;
            }
        }
        *result = out;

        return true;
    }

    return false;
}

bool
GeoAttribPromote::promoteAttributes(GeoDetailBuilder& builder,
                                    const GeoAttribPromoteParams& params,
                                    std::string* error,
                                    std::vector<std::string>* warnings)
{
    const GeoAttribClassEnum from = params.originalClass;
    const GeoAttribClassEnum to = params.newClass;
    const bool usePiece = params.usePieceAttribute && to != eGeoAttribClassDetail;
    const auto fail = [&](const std::string& why) {
        if (error) {
            *error = why;
        }

        return false;
    };
    const auto warn = [&](const std::string& why) {
        if (warnings) {
            warnings->push_back(why);
        }

        return true;
    };

    if (from == to && !usePiece) {
        return warn(std::string("The new class is the original class (") + className(from) + "), so nothing was promoted.");
    }
    const GeoDetail input = builder.detail();

    std::vector<Promotion> promotions;
    if (!isBlank(params.originalName)) {
        for (std::size_t i = 0; i < input.attributeCount(from); ++i) {
            const GeoAttribute& a = input.attribute(from, i);
            if (geoNameMatchesPattern(params.originalName, a.name())) {
                promotions.push_back({ a, a.name(), a.desc() });
            }
        }
    }
    if (promotions.empty()) {
        return warn(isBlank(params.originalName) ? "Original Name is empty, so nothing was promoted."
                                                 : "No " + std::string(className(from)) + " attribute matches '" + params.originalName + "'.");
    }

    const bool rename = params.changeNewName && !isBlank(params.newName);
    for (Promotion& p : promotions) {
        const std::string sourceName = p.name;
        if (rename && !renameByPattern(params.originalName, params.newName, sourceName, &p.name)) {
            return fail("Attribute '" + sourceName + "' could not be renamed.");
        }
        if (!geoIsValidAttribName(p.name)) {
            return fail("'" + p.name + "' is not a valid attribute name.");
        }
        if (to == eGeoAttribClassPoint && p.name == GeoDetail::kPositionName) {
            return fail("The point position P cannot be a promotion's destination.");
        }
        const std::optional<GeoAttributeDesc> desc = geoReduceDesc(p.source.desc(), params.method, error);
        if (!desc) {
            return false;
        }
        p.desc = *desc;
        p.desc.name = p.name;
    }
    for (std::size_t i = 0; i < promotions.size(); ++i) {
        for (std::size_t j = i + 1; j < promotions.size(); ++j) {
            if (promotions[i].name == promotions[j].name) {
                return fail("More than one attribute would be promoted to '" + promotions[i].name + "'; put a * in New Name to keep them apart.");
            }
        }
    }

    GeoAttribute piece;
    if (usePiece) {
        const GeoAttribute* found = input.findAttribute(to, params.pieceAttribute);
        if (!found) {
            return fail("The piece attribute '" + params.pieceAttribute + "' is not a " + className(to) + " attribute.");
        }
        if (found->isArray()) {
            return fail("The piece attribute '" + params.pieceAttribute + "' cannot be an array.");
        }
        piece = *found;
    }

    std::vector<std::size_t> destinations;
    if (to == eGeoAttribClassDetail) {
        destinations.push_back(0);
    } else {
        input.indexMap(to).forEachLive([&](GeoIndex /*index*/, GeoOffset offset) {
            destinations.push_back(std::size_t(offset));
        });
    }
    std::vector<std::size_t> allSources;
    if (to == eGeoAttribClassDetail) {
        input.indexMap(from).forEachLive([&](GeoIndex /*index*/, GeoOffset offset) {
            allSources.push_back(std::size_t(offset));
        });
    }

    const std::shared_ptr<const GeoReverseTopology> reverse = input.reverseTopology();
    std::vector<GeoOffset> scratch;
    const auto sourcesOf = [&](std::size_t dest, std::vector<std::size_t>& out) {
        if (from == eGeoAttribClassDetail) {
            out.push_back(0);
        } else if (from == to) {
            out.push_back(dest);
        } else if (to == eGeoAttribClassDetail) {
            out.insert(out.end(), allSources.begin(), allSources.end());
        } else if (to == eGeoAttribClassPoint) {
            if (from == eGeoAttribClassVertex) {
                for (const GeoOffset v : reverse->pointVertices(GeoOffset(dest))) {
                    out.push_back(std::size_t(v));
                }
            } else {
                reverse->pointPrimitives(GeoOffset(dest), input.topology(), scratch);
                for (const GeoOffset prim : scratch) {
                    out.push_back(std::size_t(prim));
                }
            }
        } else if (to == eGeoAttribClassVertex) {
            out.push_back(std::size_t(from == eGeoAttribClassPoint ? input.vertexPoint(GeoOffset(dest)) : input.vertexPrimitive(GeoOffset(dest))));
        } else {
            const GeoVertexRange range = input.primitiveVertices(GeoOffset(dest));
            for (GeoOffset v = range.start; v < range.start + range.count; ++v) {
                out.push_back(std::size_t(from == eGeoAttribClassPoint ? input.vertexPoint(v) : v));
            }
        }
    };

    struct Group {
        std::vector<std::size_t> destinations;
        std::vector<std::size_t> sources;
    };
    std::vector<Group> groups;
    if (usePiece) {
        std::map<std::vector<std::int64_t>, std::size_t> pieceOf;
        for (const std::size_t dest : destinations) {
            std::vector<std::int64_t> key(std::size_t(piece.tupleSize()));
            for (std::size_t c = 0; c < key.size(); ++c) {
                key[c] = componentKey(piece, dest, int(c));
            }
            const auto it = pieceOf.try_emplace(std::move(key), groups.size()).first;
            if (it->second == groups.size()) {
                groups.emplace_back();
            }
            groups[it->second].destinations.push_back(dest);
            sourcesOf(dest, groups[it->second].sources);
        }
        for (Group& g : groups) {
            geoSortUnique(g.sources);
        }
    } else {
        groups.reserve(destinations.size());
        for (const std::size_t dest : destinations) {
            Group g;
            g.destinations.push_back(dest);
            sourcesOf(dest, g.sources);
            geoSortUnique(g.sources);
            groups.push_back(std::move(g));
        }
    }

    const bool writeIndex = params.useIndexAttribute && geoReduceHasWinner(params.method);
    std::vector<std::string> indexNames;
    if (writeIndex) {
        if (!geoIsValidAttribName(params.indexAttribute)) {
            return fail("'" + params.indexAttribute + "' is not a valid attribute name.");
        }
        for (const Promotion& p : promotions) {
            indexNames.push_back(promotions.size() == 1 ? params.indexAttribute : params.indexAttribute + "_" + p.name);
        }
        // Each output is created by erasing any attribute of its name first, so an index name equal to
        // another output would erase that output, or the attribute about to be written through.
        for (const std::string& indexName : indexNames) {
            if (!geoIsValidAttribName(indexName)) {
                return fail("'" + indexName + "' is not a valid attribute name.");
            }
            for (const Promotion& p : promotions) {
                if (p.name == indexName) {
                    return fail("The index attribute '" + indexName + "' has the name of a promoted attribute; choose another Index Attribute.");
                }
            }
            if (usePiece && indexName == params.pieceAttribute) {
                return fail("The index attribute '" + indexName + "' has the name of the piece attribute; choose another Index Attribute.");
            }
            if (to == eGeoAttribClassPoint && indexName == GeoDetail::kPositionName) {
                return fail("The point position P cannot be the index attribute.");
            }
        }
    }
    for (std::size_t i = 0; i < promotions.size(); ++i) {
        const Promotion& p = promotions[i];
        builder.removeAttribute(to, p.name);
        GeoAttribute* indexAttribute = nullptr;
        if (writeIndex) {
            const std::string& indexName = indexNames[i];
            builder.removeAttribute(to, indexName);
            GeoAttributeDesc indexDesc;
            indexDesc.name = indexName;
            indexDesc.storage = eGeoStorageInt32;
            indexAttribute = &builder.addAttribute(to, indexDesc);
            const std::int32_t none = -1;
            indexAttribute->fill<std::int32_t>(0, indexAttribute->size(), std::span<const std::int32_t>(&none, 1));
        }
        GeoAttribute& dst = builder.addAttribute(to, p.desc);
        for (const Group& g : groups) {
            std::size_t winner = kGeoReduceNoWinner;
            if (!geoReduceInto(p.source, g.sources, {}, params.method, dst, g.destinations.front(), &winner, error)) {
                return false;
            }
            for (std::size_t k = 0; k < g.destinations.size(); ++k) {
                if (k > 0 && !g.sources.empty()) {
                    dst.copyElement(g.destinations[k], g.destinations.front());
                }
                if (indexAttribute && winner != kGeoReduceNoWinner) {
                    const std::int32_t index = from == eGeoAttribClassDetail ? 0 : std::int32_t(input.indexMap(from).indexFromOffset(GeoOffset(winner)));
                    indexAttribute->set<std::int32_t>(g.destinations[k], index);
                }
            }
        }
    }

    for (const Promotion& p : promotions) {
        const std::string& original = p.source.name();
        const bool forced = from == eGeoAttribClassVertex && to == eGeoAttribClassPoint && p.name == original;
        const bool replaced = from == to && p.name == original;
        const bool isPosition = from == eGeoAttribClassPoint && original == GeoDetail::kPositionName;
        if ((params.deleteOriginal || forced) && !replaced && !isPosition) {
            builder.removeAttribute(from, original);
        }
    }

    return true;
}

GeoAttribPromote::GeoAttribPromote(NodePtr node)
    : NativeEffectBase(node)
{
}

GeoAttribPromote::~GeoAttribPromote()
{
}

const NodeSpec*
GeoAttribPromote::nodeSpec() const
{
    return staticNodeSpec<kNodeSpec>();
}

namespace {

std::vector<ChoiceOption>
classOptions(const QString& hint)
{
    std::vector<ChoiceOption> options;
    options.push_back(ChoiceOption("point", "Point", hint.toStdString()));
    options.push_back(ChoiceOption("vertex", "Vertex", ""));
    options.push_back(ChoiceOption("primitive", "Primitive", ""));
    options.push_back(ChoiceOption("detail", "Detail", ""));

    return options;
}
} // anonymous namespace

void
GeoAttribPromote::initializeKnobs()
{
    KnobPagePtr page = createKnob<KnobPage>(tr("Controls").toStdString());

    KnobStringPtr originalName = createKnob<KnobString>(tr("Original Name").toStdString());
    originalName->setName(kGeoAttribPromoteParamOriginalName);
    originalName->setHintToolTip(tr("The attributes to promote: names or globs (* matches any run of characters, ? one character), "
                                    "separated by spaces. A term starting with ^ removes the names it matches.")
                                     .toStdString());
    originalName->setAnimationEnabled(false);
    page->addKnob(originalName);
    _originalName = originalName;

    KnobChoicePtr originalClass = AppManager::createKnob<KnobChoice>(this, tr("Original Class").toStdString());
    originalClass->setName(kGeoAttribPromoteParamOriginalClass);
    originalClass->setHintToolTip(tr("The class the attributes are promoted from.").toStdString());
    originalClass->populateChoices(classOptions(QString()));
    originalClass->setDefaultValue((int)eGeoAttribClassPoint);
    originalClass->setAnimationEnabled(false);
    page->addKnob(originalClass);
    _originalClass = originalClass;

    KnobChoicePtr newClass = AppManager::createKnob<KnobChoice>(this, tr("New Class").toStdString());
    newClass->setName(kGeoAttribPromoteParamNewClass);
    newClass->setHintToolTip(tr("The class the attributes are promoted to. The same class as the original does nothing unless a piece attribute is used.").toStdString());
    newClass->populateChoices(classOptions(QString()));
    newClass->setDefaultValue((int)eGeoAttribClassPrimitive);
    newClass->setAnimationEnabled(false);
    page->addKnob(newClass);
    _newClass = newClass;

    GeoAttribOps::geoOpsAddSeparator(this, page, "methodSeparator");
    KnobChoicePtr method = AppManager::createKnob<KnobChoice>(this, tr("Promotion Method").toStdString());
    method->setName(kGeoAttribPromoteParamMethod);
    method->setHintToolTip(tr("How the values of the elements that meet at a destination element are combined, per component. "
                              "Strings support only Mode, First Match, Last Match, Array of All and Unique Values; "
                              "dictionaries merge their keys for the numeric methods, the later element winning a key.")
                               .toStdString());
    std::vector<ChoiceOption> methods;
    for (int i = 0; i < kGeoPromoteMethodCount; ++i) {
        methods.push_back(ChoiceOption(geoReduceMethodLabel((GeoReduceMethodEnum)i), geoReduceMethodLabel((GeoReduceMethodEnum)i), ""));
    }
    method->populateChoices(methods);
    method->setDefaultValue((int)eGeoReduceMaximum);
    method->setAnimationEnabled(false);
    page->addKnob(method);
    _method = method;

    KnobBoolPtr usePiece = AppManager::createKnob<KnobBool>(this, tr("Use Piece Attribute").toStdString());
    usePiece->setName(kGeoAttribPromoteParamUsePieceAttribute);
    usePiece->setHintToolTip(tr("Promotes per piece: the new class's elements that share a value of the piece attribute all take the "
                                "result over every element any of them gathers from. Ignored when promoting to the detail.")
                                 .toStdString());
    usePiece->setDefaultValue(false);
    usePiece->setAnimationEnabled(false);
    page->addKnob(usePiece);
    _usePiece = usePiece;

    KnobStringPtr piece = createKnob<KnobString>(tr("Piece Attribute").toStdString());
    piece->setName(kGeoAttribPromoteParamPieceAttribute);
    piece->setHintToolTip(tr("The attribute of the new class that names each element's piece: a string, integer or float.").toStdString());
    piece->setDefaultValue("name");
    piece->setAnimationEnabled(false);
    page->addKnob(piece);
    _piece = piece;

    KnobBoolPtr useIndex = AppManager::createKnob<KnobBool>(this, tr("Use Index Attribute").toStdString());
    useIndex->setName(kGeoAttribPromoteParamUseIndexAttribute);
    useIndex->setHintToolTip(tr("Records which element supplied the result as an integer attribute on the new class: its element "
                                "number in the original class, -1 when nothing was gathered. For Maximum, Minimum, Mode and Median "
                                "the first component decides.")
                                 .toStdString());
    useIndex->setDefaultValue(false);
    useIndex->setAnimationEnabled(false);
    page->addKnob(useIndex);
    _useIndex = useIndex;

    KnobStringPtr index = createKnob<KnobString>(tr("Index Attribute").toStdString());
    index->setName(kGeoAttribPromoteParamIndexAttribute);
    index->setHintToolTip(tr("The name of the index attribute. With several promoted attributes each gets this name followed by _ and its new name.").toStdString());
    index->setDefaultValue("index");
    index->setAnimationEnabled(false);
    page->addKnob(index);
    _index = index;

    GeoAttribOps::geoOpsAddSeparator(this, page, "newNameSeparator");
    KnobBoolPtr changeName = AppManager::createKnob<KnobBool>(this, tr("Change New Name").toStdString());
    changeName->setName(kGeoAttribPromoteParamChangeNewName);
    changeName->setHintToolTip(tr("Gives the promoted attributes another name.").toStdString());
    changeName->setDefaultValue(false);
    changeName->setAnimationEnabled(false);
    page->addKnob(changeName);
    _changeName = changeName;

    KnobStringPtr newName = createKnob<KnobString>(tr("New Name").toStdString());
    newName->setName(kGeoAttribPromoteParamNewName);
    newName->setHintToolTip(tr("The new name. Each * or ? stands for what the matching wildcard of Original Name matched, in order, so "
                               "promoting instance* as my*instance renames instanceA to myAinstance. Needed with a wildcard in "
                               "Original Name when more than one attribute matches.")
                                .toStdString());
    newName->setAnimationEnabled(false);
    page->addKnob(newName);
    _newName = newName;

    KnobBoolPtr deleteOriginal = AppManager::createKnob<KnobBool>(this, tr("Delete Original").toStdString());
    deleteOriginal->setName(kGeoAttribPromoteParamDeleteOriginal);
    deleteOriginal->setHintToolTip(tr("Removes the original attributes. Promoting vertex attributes to points under the same name always removes them, "
                                      "as a vertex and a point attribute cannot share a name. P is never removed.")
                                       .toStdString());
    deleteOriginal->setDefaultValue(true);
    deleteOriginal->setAnimationEnabled(false);
    page->addKnob(deleteOriginal);
    _deleteOriginal = deleteOriginal;

    updateVisibility();
}

void
GeoAttribPromote::updateVisibility()
{
    const KnobBoolPtr usePiece = _usePiece.lock();
    const KnobStringPtr piece = _piece.lock();
    if (usePiece && piece) {
        piece->setAllDimensionsEnabled(usePiece->getValue());
    }
    const KnobBoolPtr useIndex = _useIndex.lock();
    const KnobStringPtr index = _index.lock();
    const KnobChoicePtr method = _method.lock();
    if (useIndex && index && method) {
        const bool winner = geoReduceHasWinner((GeoReduceMethodEnum)method->getValue());
        useIndex->setSecret(!winner);
        index->setSecret(!winner);
        index->setAllDimensionsEnabled(useIndex->getValue());
    }
    const KnobBoolPtr changeName = _changeName.lock();
    const KnobStringPtr newName = _newName.lock();
    if (changeName && newName) {
        newName->setAllDimensionsEnabled(changeName->getValue());
    }
}

void
GeoAttribPromote::onKnobsLoaded()
{
    updateVisibility();
}

bool
GeoAttribPromote::knobChanged(KnobI* k,
                              ValueChangedReasonEnum /*reason*/,
                              ViewSpec /*view*/,
                              double /*time*/,
                              bool /*originatedFromMainThread*/)
{
    const KnobI* watched[] = { _usePiece.lock().get(), _useIndex.lock().get(), _method.lock().get(), _changeName.lock().get() };
    for (const KnobI* w : watched) {
        if (w && k == w) {
            updateVisibility();

            return true;
        }
    }

    return false;
}

StatusEnum
GeoAttribPromote::renderGeometry(const GeoRenderActionArgs& args,
                                 GeoDetailConstPtr* outputDetail,
                                 std::string* errorMessage)
{
    GeoAttribPromoteParams p;
    p.originalName = valueAt<std::string>(_originalName, p.originalName, args.time, args.view);
    p.originalClass = (GeoAttribClassEnum)std::clamp(valueAt<int>(_originalClass, (int)p.originalClass, args.time, args.view), 0, (int)eGeoAttribClassDetail);
    p.newClass = (GeoAttribClassEnum)std::clamp(valueAt<int>(_newClass, (int)p.newClass, args.time, args.view), 0, (int)eGeoAttribClassDetail);
    p.usePieceAttribute = valueAt<bool>(_usePiece, p.usePieceAttribute, args.time, args.view);
    p.pieceAttribute = valueAt<std::string>(_piece, p.pieceAttribute, args.time, args.view);
    p.method = (GeoReduceMethodEnum)std::clamp(valueAt<int>(_method, (int)p.method, args.time, args.view), 0, kGeoPromoteMethodCount - 1);
    p.useIndexAttribute = valueAt<bool>(_useIndex, p.useIndexAttribute, args.time, args.view);
    p.indexAttribute = valueAt<std::string>(_index, p.indexAttribute, args.time, args.view);
    p.changeNewName = valueAt<bool>(_changeName, p.changeNewName, args.time, args.view);
    p.newName = valueAt<std::string>(_newName, p.newName, args.time, args.view);
    p.deleteOriginal = valueAt<bool>(_deleteOriginal, p.deleteOriginal, args.time, args.view);

    std::vector<std::string> warnings;
    const StatusEnum status = renderGeometryFromInput(args, 0, [&p, &warnings](GeoDetailBuilder& detail, std::string* error) {
        try {
            return promoteAttributes(detail, p, error, &warnings) ? eStatusOK : eStatusFailed;
        } catch (const std::exception& e) {
            if (error) {
                *error = e.what();
            }

            return eStatusFailed;
        } }, outputDetail, errorMessage);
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
}

NATRON_NAMESPACE_EXIT
