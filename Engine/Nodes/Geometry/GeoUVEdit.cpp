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

#include "GeoUVEdit.h"

#include <algorithm>
#include <charconv>
#include <cstddef>
#include <exception>
#include <string_view>
#include <system_error>
#include <utility>

#include <QString>

#include "Engine/ChoiceOption.h"
#include "Engine/Geo/GeoUVView.h"
#include "Engine/KnobTypes.h"

NATRON_NAMESPACE_ENTER

namespace {

const char kFormatVersion[] = "1";
const char kDefaultUVName[] = "uv";

void
appendNumber(std::string* out,
             double value)
{
    char buffer[64];
    const std::to_chars_result r = std::to_chars(buffer, buffer + sizeof(buffer), value);
    out->append(buffer, r.ptr);
}

void
appendNumber(std::string* out,
             GeoIndex value)
{
    char buffer[32];
    const std::to_chars_result r = std::to_chars(buffer, buffer + sizeof(buffer), value);
    out->append(buffer, r.ptr);
}

std::vector<std::string_view>
splitOn(std::string_view s,
        char separator)
{
    std::vector<std::string_view> parts;
    std::size_t start = 0;
    while (start <= s.size()) {
        const std::size_t end = s.find(separator, start);
        const std::size_t stop = (end == std::string_view::npos) ? s.size() : end;
        parts.push_back(s.substr(start, stop - start));
        if (end == std::string_view::npos) {
            break;
        }
        start = end + 1;
    }

    return parts;
}

// The space-separated words of a record, empty words dropped.
std::vector<std::string_view>
words(std::string_view record)
{
    std::vector<std::string_view> out;
    for (std::string_view w : splitOn(record, ' ')) {
        if (!w.empty()) {
            out.push_back(w);
        }
    }

    return out;
}

template <typename T>
bool
parseNumber(std::string_view s,
            T* value)
{
    const char* end = s.data() + s.size();
    const std::from_chars_result r = std::from_chars(s.data(), end, *value);

    return (r.ec == std::errc()) && (r.ptr == end);
}

bool
isUVAttribute(const GeoAttribute* attribute)
{
    return attribute && !attribute->isArray() && (attribute->tupleSize() >= 2) && (attribute->tupleSize() <= 4)
        && ((attribute->storage() == eGeoStorageFloat32) || (attribute->storage() == eGeoStorageFloat64));
}

const char*
classWord(GeoAttribClassEnum cls)
{
    return (cls == eGeoAttribClassPoint) ? "point" : "vertex";
}

void
hashWord(std::uint64_t* hash,
         std::uint64_t word)
{
    // FNV-1a, a byte at a time so every bit of the word reaches the hash.
    for (int i = 0; i < 8; ++i) {
        *hash ^= (word >> (8 * i)) & 0xffu;
        *hash *= 0x100000001b3ull;
    }
}

bool
validElements(const GeoDetail& detail,
              GeoAttribClassEnum cls,
              std::span<const GeoIndex> elements,
              std::span<const std::array<double, 2>> deltas)
{
    if ((elements.size() != deltas.size()) || ((cls != eGeoAttribClassVertex) && (cls != eGeoAttribClassPoint))) {
        return false;
    }
    const GeoIndex count = detail.indexMap(cls).size();

    return std::all_of(elements.begin(), elements.end(), [count](GeoIndex e) { return (e >= 0) && (e < count); });
}

void
startOn(GeoUVEditData* data,
        const GeoDetail& detail,
        GeoAttribClassEnum cls)
{
    if (!data->matches(detail, cls)) {
        data->offsets.clear();
    }
    data->attributeClass = cls;
    data->topology = GeoUVEdit::topologyFingerprint(detail);
}

void
storeOffset(GeoUVEditData* data,
            GeoIndex element,
            const std::array<double, 2>& offset)
{
    if ((offset[0] == 0.) && (offset[1] == 0.)) {
        data->offsets.erase(element);
    } else {
        data->offsets[element] = offset;
    }
}

template <typename T>
void
offsetUVs(GeoAttribute* uv,
          const std::vector<std::pair<GeoOffset, std::array<double, 2>>>& moves)
{
    for (const auto& [offset, delta] : moves) {
        const std::size_t o = std::size_t(offset);
        uv->set<T>(o, T(double(uv->get<T>(o, 0)) + delta[0]), 0);
        uv->set<T>(o, T(double(uv->get<T>(o, 1)) + delta[1]), 1);
    }
}
} // anonymous namespace

bool
GeoUVEditData::matches(const GeoDetail& detail,
                       GeoAttribClassEnum cls) const
{
    return empty() || ((attributeClass == cls) && (topology == GeoUVEdit::topologyFingerprint(detail)));
}

std::string
GeoUVEditData::encode() const
{
    if (empty()) {
        return std::string();
    }
    std::string out = kFormatVersion;
    out += ';';
    out += (attributeClass == eGeoAttribClassPoint) ? 'p' : 'v';
    out += ' ';
    char hex[17];
    const std::to_chars_result r = std::to_chars(hex, hex + sizeof(hex), topology, 16);
    out.append(std::size_t(16) - std::size_t(r.ptr - hex), '0');
    out.append(hex, r.ptr);
    for (const auto& [element, offset] : offsets) {
        out += ';';
        appendNumber(&out, element);
        for (double v : offset) {
            out += ' ';
            appendNumber(&out, v);
        }
    }

    return out;
}

bool
GeoUVEditData::decode(const std::string& text,
                      GeoUVEditData* data,
                      std::string* error)
{
    *data = GeoUVEditData();
    if (std::all_of(text.begin(), text.end(), [](char c) { return c == ' '; })) {
        return true;
    }
    auto fail = [&](const std::string& why) {
        if (error) {
            *error = why;
        }
        *data = GeoUVEditData();

        return false;
    };
    const std::vector<std::string_view> records = splitOn(text, ';');
    if ((records.size() < 2) || (words(records[0]).size() != 1) || (words(records[0])[0] != kFormatVersion)) {
        return fail("The uv edits are in an unknown format.");
    }
    const std::vector<std::string_view> header = words(records[1]);
    if ((header.size() != 2) || ((header[0] != "v") && (header[0] != "p")) || (header[1].size() != 16)) {
        return fail("The uv edits have a malformed class or topology fingerprint.");
    }
    data->attributeClass = (header[0] == "p") ? eGeoAttribClassPoint : eGeoAttribClassVertex;
    {
        const char* end = header[1].data() + header[1].size();
        const std::from_chars_result r = std::from_chars(header[1].data(), end, data->topology, 16);
        if ((r.ec != std::errc()) || (r.ptr != end)) {
            return fail("The uv edits have a malformed topology fingerprint.");
        }
    }
    if (records.size() < 3) {
        return fail("The uv edits name no element.");
    }
    for (std::size_t i = 2; i < records.size(); ++i) {
        const std::vector<std::string_view> w = words(records[i]);
        GeoIndex element = -1;
        if ((w.size() != 3) || !parseNumber(w[0], &element) || (element < 0)) {
            return fail("A uv edit names no element.");
        }
        std::array<double, 2> offset;
        if (!parseNumber(w[1], &offset[0]) || !parseNumber(w[2], &offset[1])) {
            return fail("A uv edit has a malformed offset.");
        }
        if (!data->offsets.emplace(element, offset).second) {
            return fail("A uv edit names an element twice.");
        }
    }

    return true;
} // GeoUVEditData::decode

std::uint64_t
GeoUVEdit::topologyFingerprint(const GeoDetail& detail)
{
    std::uint64_t hash = 0xcbf29ce484222325ull;
    hashWord(&hash, std::uint64_t(detail.pointCount()));
    hashWord(&hash, std::uint64_t(detail.vertexCount()));
    hashWord(&hash, std::uint64_t(detail.primitiveCount()));
    const GeoIndexMap& points = detail.pointMap();
    const GeoIndexMap& vertices = detail.vertexMap();
    detail.primitiveMap().forEachLive([&](GeoIndex, GeoOffset primitive) {
        const GeoVertexRange range = detail.primitiveVertices(primitive);
        hashWord(&hash, std::uint64_t(detail.primitiveType(primitive)));
        hashWord(&hash, std::uint64_t(range.count));
        for (GeoOffset k = 0; k < range.count; ++k) {
            const GeoOffset vertex = range.start + k;
            hashWord(&hash, std::uint64_t(vertices.indexFromOffset(vertex)));
            hashWord(&hash, std::uint64_t(points.indexFromOffset(detail.vertexPoint(vertex))));
        }
    });

    return hash;
}

GeoUVEditTarget
GeoUVEdit::resolveTarget(const GeoDetail& detail,
                         const std::string& name)
{
    GeoUVEditTarget target;
    if (isUVAttribute(detail.findAttribute(eGeoAttribClassVertex, name))) {
        target.found = true;
        target.attributeClass = eGeoAttribClassVertex;
    } else if (isUVAttribute(detail.findAttribute(eGeoAttribClassPoint, name))) {
        target.found = true;
        target.attributeClass = eGeoAttribClassPoint;
    }

    return target;
}

bool
GeoUVEdit::apply(GeoDetailBuilder& builder,
                 const std::string& name,
                 const GeoUVEditData& data,
                 std::string* warning)
{
    if (data.empty()) {
        return true;
    }
    const GeoDetail& detail = builder.detail();
    const GeoUVEditTarget target = resolveTarget(detail, name);
    QString why;
    if (!target.found) {
        why = tr("The input has no vertex or point uv attribute named \"%1\"").arg(QString::fromStdString(name));
    } else if (target.attributeClass != data.attributeClass) {
        why = tr("The edits were made on a %1 attribute, but \"%2\" is on %3s")
                  .arg(QString::fromUtf8(classWord(data.attributeClass)))
                  .arg(QString::fromStdString(name))
                  .arg(QString::fromUtf8(classWord(target.attributeClass)));
    } else if (topologyFingerprint(detail) != data.topology) {
        why = tr("The input's points, vertices or faces are not the ones the edits were made on");
    }
    if (!why.isEmpty()) {
        if (warning) {
            *warning = tr("%1: the %2 uv edits are not applied. Connect the input they were made on, or press Reset.")
                           .arg(why)
                           .arg(qulonglong(data.offsets.size()))
                           .toStdString();
        }

        return false;
    }

    const GeoIndexMap& map = detail.indexMap(data.attributeClass);
    std::vector<std::pair<GeoOffset, std::array<double, 2>>> moves;
    moves.reserve(data.offsets.size());
    for (const auto& [element, offset] : data.offsets) {
        if (element < map.size()) {
            moves.emplace_back(map.offsetFromIndex(element), offset);
        }
    }
    GeoAttribute* uv = builder.attributeForWriting(data.attributeClass, name);
    if (!uv) {
        return false;
    }
    if (uv->storage() == eGeoStorageFloat64) {
        offsetUVs<double>(uv, moves);
    } else {
        offsetUVs<float>(uv, moves);
    }

    return true;
} // GeoUVEdit::apply

bool
GeoUVEdit::addOffsets(GeoUVEditData* data,
                      const GeoDetail& detail,
                      GeoAttribClassEnum cls,
                      std::span<const GeoIndex> elements,
                      std::span<const std::array<double, 2>> deltas)
{
    if (!data || !validElements(detail, cls, elements, deltas)) {
        return false;
    }
    startOn(data, detail, cls);
    for (std::size_t i = 0; i < elements.size(); ++i) {
        std::array<double, 2> offset = deltas[i];
        const auto it = data->offsets.find(elements[i]);
        if (it != data->offsets.end()) {
            offset[0] += it->second[0];
            offset[1] += it->second[1];
        }
        storeOffset(data, elements[i], offset);
    }

    return true;
}

bool
GeoUVEdit::setOffsets(GeoUVEditData* data,
                      const GeoDetail& detail,
                      GeoAttribClassEnum cls,
                      std::span<const GeoIndex> elements,
                      std::span<const std::array<double, 2>> deltas)
{
    if (!data || !validElements(detail, cls, elements, deltas)) {
        return false;
    }
    startOn(data, detail, cls);
    for (std::size_t i = 0; i < elements.size(); ++i) {
        storeOffset(data, elements[i], deltas[i]);
    }

    return true;
}

GeoUVEdit::GeoUVEdit(NodePtr node)
    : NativeEffectBase(node)
{
}

GeoUVEdit::~GeoUVEdit()
{
}

const NodeSpec*
GeoUVEdit::nodeSpec() const
{
    return staticNodeSpec<kNodeSpec>();
}

KnobStringPtr
GeoUVEdit::getEditsKnob() const
{
    return _edits.lock();
}

GeoUVEditData
GeoUVEdit::getEdits() const
{
    GeoUVEditData data;
    if (const KnobStringPtr knob = _edits.lock()) {
        std::string ignored;
        GeoUVEditData::decode(knob->getValue(), &data, &ignored);
    }

    return data;
}

void
GeoUVEdit::writeEdits(const GeoUVEditData& data)
{
    const KnobStringPtr knob = _edits.lock();
    if (!knob) {
        return;
    }
    const std::string text = data.encode();
    if (knob->getValue() == text) {
        return;
    }
    setMultipleParamsEditLevel(KnobHolder::eMultipleParamsEditOnCreateNewCommand);
    knob->setValueFromPlugin(text, ViewSpec::all(), 0);
    setMultipleParamsEditLevel(KnobHolder::eMultipleParamsEditOff);
}

bool
GeoUVEdit::editDeltas(const GeoDetail& detail,
                      std::span<const GeoIndex> elements,
                      std::span<const std::array<double, 2>> deltas,
                      bool add)
{
    const GeoUVEditTarget target = resolveTarget(detail, getUVAttributeName());
    if (!target.found) {
        return false;
    }
    GeoUVEditData data = getEdits();
    const bool ok = add ? addOffsets(&data, detail, target.attributeClass, elements, deltas)
                        : setOffsets(&data, detail, target.attributeClass, elements, deltas);
    if (!ok) {
        return false;
    }
    writeEdits(data);

    return true;
}

bool
GeoUVEdit::addDeltas(const GeoDetail& detail,
                     std::span<const GeoIndex> elements,
                     std::span<const std::array<double, 2>> deltas)
{
    return editDeltas(detail, elements, deltas, true);
}

bool
GeoUVEdit::setDeltas(const GeoDetail& detail,
                     std::span<const GeoIndex> elements,
                     std::span<const std::array<double, 2>> deltas)
{
    return editDeltas(detail, elements, deltas, false);
}

std::string
GeoUVEdit::getUVAttributeName() const
{
    const KnobChoicePtr choice = _uvAttribute.lock();
    const std::string name = choice ? choice->getActiveEntry().id : std::string();

    return name.empty() ? std::string(kDefaultUVName) : name;
}

bool
GeoUVEdit::getEditedClass(GeoAttribClassEnum* cls) const
{
    std::lock_guard<std::mutex> lock(_cookMutex);
    if (!_cookSeen || !_cookTarget.found) {
        return false;
    }
    if (cls) {
        *cls = _cookTarget.attributeClass;
    }

    return true;
}

GeoDetailConstPtr
GeoUVEdit::getCookedOutput() const
{
    std::lock_guard<std::mutex> lock(_cookMutex);

    return _cookOutput;
}

void
GeoUVEdit::initializeKnobs()
{
    KnobPagePtr page = createKnob<KnobPage>(tr("Controls").toStdString());

    KnobChoicePtr uvAttribute = createKnob<KnobChoice>(tr("UV Attribute").toStdString());
    uvAttribute->setName(kGeoUVEditParamUVAttribute);
    uvAttribute->setHintToolTip(tr("The uv attribute the edits move: a float vertex or point attribute of two or three "
                                   "components. The menu lists those the input has once the node has cooked. A vertex "
                                   "attribute is used when both classes have the name. Edits on vertices move one face "
                                   "corner each; edits on points move the point in every face that shares it.")
                                    .toStdString());
    {
        std::vector<ChoiceOption> choices;
        choices.push_back(ChoiceOption(kDefaultUVName, kDefaultUVName, ""));
        uvAttribute->populateChoices(choices);
    }
    uvAttribute->setDefaultValue(0);
    uvAttribute->setAnimationEnabled(false);
    page->addKnob(uvAttribute);
    _uvAttribute = uvAttribute;

    KnobStringPtr editedClass = createKnob<KnobString>(tr("Edited Class").toStdString());
    editedClass->setName(kGeoUVEditParamEditedClass);
    editedClass->setHintToolTip(tr("Whether the edits move vertex uvs or point uvs, as found on the input when the node last cooked.")
                                    .toStdString());
    editedClass->setAsLabel();
    editedClass->setAnimationEnabled(false);
    editedClass->setEvaluateOnChange(false);
    editedClass->setIsPersistent(false);
    page->addKnob(editedClass);
    _editedClass = editedClass;

    KnobButtonPtr reset = createKnob<KnobButton>(tr("Reset").toStdString());
    reset->setName(kGeoUVEditParamReset);
    reset->setHintToolTip(tr("Removes every uv edit, so the input passes through unchanged.").toStdString());
    page->addKnob(reset);
    _reset = reset;

    // Written by drags in the UV view, which keep it consistent with the input; typing into it
    // could only break that.
    KnobStringPtr edits = createKnob<KnobString>(tr("Edits").toStdString());
    edits->setName(kGeoUVEditParamEdits);
    edits->setHintToolTip(tr("The uv offsets dragged in the UV view, with the class and topology of the input they were made on.")
                              .toStdString());
    edits->setAnimationEnabled(false);
    edits->setSecret(true);
    page->addKnob(edits);
    _edits = edits;
}

bool
GeoUVEdit::knobChanged(KnobI* k,
                       ValueChangedReasonEnum /*reason*/,
                       ViewSpec /*view*/,
                       double /*time*/,
                       bool /*originatedFromMainThread*/)
{
    const KnobButtonPtr reset = _reset.lock();
    if (!reset || (k != reset.get())) {
        return false;
    }
    writeEdits(GeoUVEditData());

    return true;
}

void
GeoUVEdit::refreshFromCook()
{
    _refreshPending = false;
    std::vector<std::string> names;
    GeoUVEditTarget target;
    {
        std::lock_guard<std::mutex> lock(_cookMutex);
        names = _cookNames;
        target = _cookTarget;
    }
    if (const KnobChoicePtr choice = _uvAttribute.lock()) {
        std::vector<ChoiceOption> options;
        for (const std::string& name : names) {
            options.push_back(ChoiceOption(name, name, ""));
        }
        // An input without uvs keeps the menu as it was, so the choice is not lost while it is disconnected.
        if (!options.empty()) {
            choice->populateChoices(options);
        }
    }
    if (const KnobStringPtr editedClass = _editedClass.lock()) {
        const QString text = !target.found ? tr("None: UV Attribute is not on the input.")
            : (target.attributeClass == eGeoAttribClassPoint)
            ? tr("Point: each edit moves the point's uv in every face that shares it.")
            : tr("Vertex: each edit moves the uv of one face corner.");
        if (editedClass->getValue() != text.toStdString()) {
            editedClass->setValue(text.toStdString());
        }
    }
}

StatusEnum
GeoUVEdit::renderGeometry(const GeoRenderActionArgs& args,
                          GeoDetailConstPtr* outputDetail,
                          std::string* errorMessage)
{
    const KnobStringPtr knob = _edits.lock();
    GeoUVEditData data;
    std::string decodeError;
    if (knob && !GeoUVEditData::decode(knob->getValueAtTime(args.time, 0, args.view), &data, &decodeError)) {
        if (errorMessage) {
            *errorMessage = decodeError;
        }
        clearPersistentMessage(false);

        return eStatusFailed;
    }
    const std::string name = getUVAttributeName();
    std::string warning;
    std::vector<std::string> names;
    GeoUVEditTarget target;
    const StatusEnum status = renderGeometryFromInput(args, 0, [&](GeoDetailBuilder& detail, std::string* error) {
        try {
            names = geoUVAttributeNames(detail.detail());
            target = resolveTarget(detail.detail(), name);
            apply(detail, name, data, &warning);

            return eStatusOK;
        } catch (const std::exception& e) {
            if (error) {
                *error = e.what();
            }

            return eStatusFailed;
        } }, outputDetail, errorMessage);
    if (status != eStatusOK) {
        return status;
    }
    if (warning.empty()) {
        clearPersistentMessage(false);
    } else {
        setPersistentMessage(eMessageTypeWarning, warning);
    }

    bool changed = false;
    {
        std::lock_guard<std::mutex> lock(_cookMutex);
        changed = !_cookSeen || (_cookNames != names) || (_cookTarget.found != target.found)
            || (_cookTarget.attributeClass != target.attributeClass);
        _cookSeen = true;
        _cookNames = std::move(names);
        _cookTarget = target;
        _cookOutput = outputDetail ? *outputDetail : GeoDetailConstPtr();
    }
    // Knobs are only changed on the main thread, and a cook runs on a render thread.
    if (changed && !_refreshPending.exchange(true)) {
        QMetaObject::invokeMethod(this, [this]() { refreshFromCook(); }, Qt::QueuedConnection);
    }

    return status;
}

NATRON_NAMESPACE_EXIT
