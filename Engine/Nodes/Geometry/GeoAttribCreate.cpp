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

#include "GeoAttribCreate.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <type_traits>
#include <vector>

#include "Engine/AppManager.h"
#include "Engine/ChoiceOption.h"
#include "Engine/Geo/GeoDictJson.h"
#include "Engine/KnobTypes.h"

NATRON_NAMESPACE_ENTER

namespace {

constexpr int kMaxTuple = GeoAttribute::kMaxTupleSize;

bool
isBlank(const std::string& text)
{
    return text.find_first_not_of(" \t\r\n") == std::string::npos;
}

bool
qualifierFits(GeoTypeInfoEnum info,
              int tupleSize)
{
    switch (info) {
    case eGeoTypeInfoNone:
        return true;
    case eGeoTypeInfoPoint:
    case eGeoTypeInfoColour:
        return tupleSize == 3 || tupleSize == 4;
    case eGeoTypeInfoVector:
    case eGeoTypeInfoNormal:
        return tupleSize == 3;
    case eGeoTypeInfoQuaternion:
        return tupleSize == 4;
    case eGeoTypeInfoMatrix:
        return tupleSize == 9 || tupleSize == 16;
    case eGeoTypeInfoTextureCoord:
        return tupleSize == 2 || tupleSize == 3;
    }

    return false;
}

GeoTypeInfoEnum
explicitTypeInfo(GeoAttribCreateQualifierEnum q)
{
    switch (q) {
    case eGeoAttribCreateQualifierPosition:
        return eGeoTypeInfoPoint;
    case eGeoAttribCreateQualifierVector:
        return eGeoTypeInfoVector;
    case eGeoAttribCreateQualifierNormal:
        return eGeoTypeInfoNormal;
    case eGeoAttribCreateQualifierColor:
        return eGeoTypeInfoColour;
    case eGeoAttribCreateQualifierQuaternion:
        return eGeoTypeInfoQuaternion;
    case eGeoAttribCreateQualifierMatrix:
        return eGeoTypeInfoMatrix;
    case eGeoAttribCreateQualifierTextureCoord:
        return eGeoTypeInfoTextureCoord;
    case eGeoAttribCreateQualifierGuess:
    case eGeoAttribCreateQualifierNone:
        break;
    }

    return eGeoTypeInfoNone;
}

bool
isArrayType(GeoAttribCreateTypeEnum t)
{
    return t == eGeoAttribCreateTypeFloatArray || t == eGeoAttribCreateTypeIntegerArray || t == eGeoAttribCreateTypeStringArray || t == eGeoAttribCreateTypeDictionaryArray;
}

/** @brief The description an entry asks for, before it is merged with an existing attribute. */
bool
requestedDesc(const GeoAttribCreateEntry& entry,
              const std::string& name,
              GeoAttributeDesc* desc,
              std::string* error)
{
    desc->name = name;
    desc->isArray = isArrayType(entry.type);
    desc->tupleSize = std::clamp(entry.size, 1, kMaxTuple);
    switch (entry.type) {
    case eGeoAttribCreateTypeFloat:
    case eGeoAttribCreateTypeFloatArray:
        desc->storage = entry.precision64 ? eGeoStorageFloat64 : eGeoStorageFloat32;
        break;
    case eGeoAttribCreateTypeInteger:
    case eGeoAttribCreateTypeIntegerArray:
        desc->storage = entry.precision64 ? eGeoStorageInt64 : eGeoStorageInt32;
        break;
    case eGeoAttribCreateTypeVector:
        desc->storage = entry.precision64 ? eGeoStorageFloat64 : eGeoStorageFloat32;
        desc->tupleSize = 3;
        break;
    case eGeoAttribCreateTypeString:
    case eGeoAttribCreateTypeStringArray:
        desc->storage = eGeoStorageString;
        desc->tupleSize = 1;
        break;
    case eGeoAttribCreateTypeDictionary:
    case eGeoAttribCreateTypeDictionaryArray:
        desc->storage = eGeoStorageDict;
        desc->tupleSize = 1;
        break;
    }
    desc->typeInfo = eGeoTypeInfoNone;
    // The Type Qualifier is hidden for every other type, so a value left over from a type switch must not count.
    const bool carriesInfo = entry.type == eGeoAttribCreateTypeFloat || entry.type == eGeoAttribCreateTypeVector;
    if (!carriesInfo) {
        return true;
    }
    if (entry.qualifier == eGeoAttribCreateQualifierGuess) {
        desc->typeInfo = GeoAttribCreate::guessTypeInfo(name, desc->tupleSize);
        if (desc->typeInfo == eGeoTypeInfoNone && entry.type == eGeoAttribCreateTypeVector) {
            desc->typeInfo = eGeoTypeInfoVector;
        }
    } else if (entry.qualifier != eGeoAttribCreateQualifierNone) {
        const GeoTypeInfoEnum info = explicitTypeInfo(entry.qualifier);
        if (!qualifierFits(info, desc->tupleSize)) {
            *error = "The attribute \"" + name + "\" has " + std::to_string(desc->tupleSize) + " components, which its type qualifier does not allow.";

            return false;
        }
        desc->typeInfo = info;
    }

    return true;
}

std::vector<std::size_t>
liveOffsets(const GeoDetail& detail,
            GeoAttribClassEnum cls)
{
    if (cls == eGeoAttribClassDetail) {
        return { 0 };
    }

    return geoLiveOffsets(detail.indexMap(cls));
}

/** @brief The elements a group pattern selects, converted to each class on demand. */
class GroupSelection {
public:
    GroupSelection(const GeoDetail& detail,
                   const GeoAttribCreateParams& params)
        : _detail(detail)
        , _params(params)
        , _resolved(false)
        , _everything(isBlank(params.group))
        , _fromClass(eGeoAttribClassPoint)
    {
        for (bool& d : _done) {
            d = false;
        }
    }

    /** @brief The storage offsets to write; empty and @p all set when the group is blank or the class is the detail. */
    bool offsets(GeoAttribClassEnum cls,
                 std::vector<std::size_t>* out,
                 bool* all,
                 std::string* error)
    {
        out->clear();
        *all = _everything || cls == eGeoAttribClassDetail;
        if (*all) {
            return true;
        }
        if (!_done[cls]) {
            if (!resolve(error)) {
                return false;
            }
            _masks[cls] = convert(cls);
            _done[cls] = true;
        }
        const GeoElementMask& mask = _masks[cls];
        for (std::size_t i = 0; i < mask.size(); ++i) {
            if (mask[i]) {
                out->push_back(i);
            }
        }

        return true;
    }

private:
    bool resolve(std::string* error)
    {
        if (_resolved) {
            return true;
        }
        switch (_params.groupType) {
        case eGeoAttribCreateGroupPoints:
            _fromClass = eGeoAttribClassPoint;
            break;
        case eGeoAttribCreateGroupVertices:
            _fromClass = eGeoAttribClassVertex;
            break;
        case eGeoAttribCreateGroupPrimitives:
            _fromClass = eGeoAttribClassPrimitive;
            break;
        case eGeoAttribCreateGroupGuess: {
            const GeoGroupTypeEnum allowed[] = { eGeoGroupTypePoints, eGeoGroupTypePrimitives };
            GeoGroupTypeEnum type = eGeoGroupTypePoints;
            if (!geoGuessGroupType(_detail, _params.group, allowed, eGeoGroupTypePoints, &type, error)) {
                return false;
            }
            _fromClass = type == eGeoGroupTypePrimitives ? eGeoAttribClassPrimitive : eGeoAttribClassPoint;
            break;
        }
        }
        GeoElementMask mask(_detail.elementOffsetSize(_fromClass), 0);
        if (!geoSelectElements(_detail, _fromClass, _params.group, &mask, error)) {
            return false;
        }
        _masks[_fromClass] = std::move(mask);
        _done[_fromClass] = true;
        _resolved = true;

        return true;
    }

    GeoElementMask convert(GeoAttribClassEnum to) const
    {
        const GeoDetail& d = _detail;
        const GeoElementMask& from = _masks[_fromClass];
        if (to == _fromClass) {
            return from;
        }
        GeoElementMask out(d.elementOffsetSize(to), 0);
        auto vertexSelected = [&](GeoOffset v) {
            return _fromClass == eGeoAttribClassPoint ? from[std::size_t(d.vertexPoint(v))] != 0 : from[std::size_t(v)] != 0;
        };
        if (to == eGeoAttribClassVertex) {
            d.vertexMap().forEachLive([&](GeoIndex /*index*/, GeoOffset v) {
                if (_fromClass == eGeoAttribClassPoint) {
                    out[std::size_t(v)] = from[std::size_t(d.vertexPoint(v))];
                }
            });
            if (_fromClass == eGeoAttribClassPrimitive) {
                d.primitiveMap().forEachLive([&](GeoIndex /*index*/, GeoOffset prim) {
                    if (from[std::size_t(prim)]) {
                        const GeoVertexRange r = d.primitiveVertices(prim);
                        for (GeoOffset v = r.start; v < r.start + r.count; ++v) {
                            out[std::size_t(v)] = 1;
                        }
                    }
                });
            }
        } else if (to == eGeoAttribClassPoint) {
            if (_fromClass == eGeoAttribClassVertex) {
                d.vertexMap().forEachLive([&](GeoIndex /*index*/, GeoOffset v) {
                    if (from[std::size_t(v)]) {
                        out[std::size_t(d.vertexPoint(v))] = 1;
                    }
                });
            } else {
                d.primitiveMap().forEachLive([&](GeoIndex /*index*/, GeoOffset prim) {
                    if (from[std::size_t(prim)]) {
                        const GeoVertexRange r = d.primitiveVertices(prim);
                        for (GeoOffset v = r.start; v < r.start + r.count; ++v) {
                            out[std::size_t(d.vertexPoint(v))] = 1;
                        }
                    }
                });
            }
        } else {
            d.primitiveMap().forEachLive([&](GeoIndex /*index*/, GeoOffset prim) {
                const GeoVertexRange r = d.primitiveVertices(prim);
                bool every = r.count > 0;
                for (GeoOffset v = r.start; every && v < r.start + r.count; ++v) {
                    every = vertexSelected(v);
                }
                out[std::size_t(prim)] = every ? 1 : 0;
            });
        }

        return out;
    }

    const GeoDetail& _detail;
    const GeoAttribCreateParams& _params;
    bool _resolved;
    bool _everything;
    GeoAttribClassEnum _fromClass;
    GeoElementMask _masks[kGeoAttribClassCount];
    bool _done[kGeoAttribClassCount];
};

template <typename T>
T
toComponent(double v)
{
    if constexpr (std::is_integral_v<T>) {
        return static_cast<T>(std::llround(v));
    } else {
        return static_cast<T>(v);
    }
}

template <typename T>
std::vector<T>
tupleOf(const std::array<double, 4>& values,
        int tupleSize)
{
    std::vector<T> tuple(std::size_t(tupleSize), T(0));
    for (int c = 0; c < std::min(tupleSize, 4); ++c) {
        tuple[std::size_t(c)] = toComponent<T>(values[std::size_t(c)]);
    }

    return tuple;
}

template <typename T>
void
writeTuple(GeoAttribute& a,
           const std::vector<T>& tuple,
           bool all,
           const std::vector<std::size_t>& offsets)
{
    if (all) {
        a.template fill<T>(0, a.size(), std::span<const T>(tuple));

        return;
    }
    for (const std::size_t off : offsets) {
        a.template setTuple<T>(off, std::span<const T>(tuple));
    }
}

template <typename F>
void
visitNumeric(GeoStorageEnum storage,
             F&& f)
{
    switch (storage) {
    case eGeoStorageInt32:
        f(std::int32_t());
        break;
    case eGeoStorageInt64:
        f(std::int64_t());
        break;
    case eGeoStorageFloat32:
        f(float());
        break;
    case eGeoStorageFloat64:
        f(double());
        break;
    case eGeoStorageString:
    case eGeoStorageDict:
        break;
    }
}

std::string
entryError(const std::string& name,
           const std::string& what)
{
    return "The attribute \"" + name + "\" " + what;
}
} // anonymous namespace

GeoTypeInfoEnum
GeoAttribCreate::guessTypeInfo(const std::string& name,
                               int tupleSize)
{
    GeoTypeInfoEnum info = eGeoTypeInfoNone;
    if (name == "N") {
        info = eGeoTypeInfoNormal;
    } else if (name == "Cd") {
        info = eGeoTypeInfoColour;
    } else if (name == "P") {
        info = eGeoTypeInfoPoint;
    } else if (name == "uv") {
        info = eGeoTypeInfoTextureCoord;
    } else if (name == "orient") {
        info = eGeoTypeInfoQuaternion;
    } else if (name == "v" || name == "up") {
        info = eGeoTypeInfoVector;
    } else if (name == "transform") {
        info = eGeoTypeInfoMatrix;
    }

    return qualifierFits(info, tupleSize) ? info : eGeoTypeInfoNone;
}

bool
GeoAttribCreate::createAttributes(GeoDetailBuilder& builder,
                                  const GeoAttribCreateParams& params,
                                  std::string* error,
                                  std::vector<std::string>* warnings)
{
    const GeoDetail input = builder.detail();
    GroupSelection selection(input, params);
    std::vector<std::size_t> offsets;
    for (const GeoAttribCreateEntry& entry : params.entries) {
        if (!entry.enable) {
            continue;
        }
        if (isBlank(entry.name)) {
            *error = "An attribute has no name.";

            return false;
        }
        const std::string name = params.encodeInvalidNames ? geoEncodeAttribName(entry.name) : entry.name;
        if (!geoIsValidAttribName(name)) {
            *error = entryError(name, "has a name that is not valid: use letters, digits and underscores, not starting with a digit, or turn on Encode Invalid Attribute Names.");

            return false;
        }
        const GeoAttribClassEnum cls = GeoAttribClassEnum(entry.cls);
        if (cls == eGeoAttribClassPoint && name == GeoDetail::kPositionName) {
            *error = "The position attribute P already exists and cannot be created.";

            return false;
        }
        GeoAttributeDesc desc;
        if (!requestedDesc(entry, name, &desc, error)) {
            return false;
        }

        const GeoAttribute* existing = input.findAttribute(cls, name);
        bool keepExisting = false;
        if (existing) {
            switch (entry.existing) {
            case eGeoAttribCreateExistingError:
                *error = entryError(name, "already exists.");

                return false;
            case eGeoAttribCreateExistingWarning:
                if (warnings) {
                    warnings->push_back(entryError(name, "already exists and was left as it is."));
                }
                continue;
            case eGeoAttribCreateExistingReplace:
                break;
            case eGeoAttribCreateExistingBetter: {
                const std::optional<GeoAttributeDesc> promoted = geoPromotedDesc(desc, existing->desc());
                if (!promoted) {
                    *error = entryError(name, "already exists with a type that cannot be merged with the requested one.");

                    return false;
                }
                desc = *promoted;
                keepExisting = true;
                break;
            }
            }
        }

        const std::size_t count = input.elementOffsetSize(cls);
        const bool parseDict = entry.writeValues && entry.type == eGeoAttribCreateTypeDictionary;
        GeoDictConstPtr dict;
        if (parseDict) {
            try {
                dict = geoDictFromJson(entry.dictionary);
            } catch (const GeoDictJsonError& e) {
                const std::size_t bytes = std::min(e.offset(), entry.dictionary.size());
                const std::size_t character = std::size_t(std::count_if(entry.dictionary.begin(), entry.dictionary.begin() + std::ptrdiff_t(bytes),
                                                                        [](char c) { return (static_cast<unsigned char>(c) & 0xC0) != 0x80; }));
                *error = entryError(name, "has invalid dictionary text at character " + std::to_string(character) + ": " + e.message());

                return false;
            }
        }

        GeoAttribute result;
        if (keepExisting && existing->desc() == desc) {
            result = *existing;
        } else if (keepExisting) {
            result = GeoAttribute(desc, 0);
            geoAdoptDefault(*existing, result);
            result.resize(count);
            const std::vector<std::size_t> live = liveOffsets(input, cls);
            geoCopyAttributeElements(*existing, live, result, live);
        } else {
            result = GeoAttribute(desc, 0);
            if (!desc.isArray) {
                visitNumeric(desc.storage, [&](auto zero) {
                    using T = decltype(zero);
                    const std::vector<T> tuple = tupleOf<T>(entry.defaultValue, desc.tupleSize);
                    result.template setDefault<T>(std::span<const T>(tuple));
                });
            }
            result.resize(count);
        }

        if (entry.writeValues && !desc.isArray) {
            bool all = false;
            if (!selection.offsets(cls, &offsets, &all, error)) {
                return false;
            }
            if (desc.storage == eGeoStorageString) {
                const std::vector<std::int32_t> tuple(std::size_t(desc.tupleSize), result.internString(entry.text));
                writeTuple<std::int32_t>(result, tuple, all, offsets);
            } else if (desc.storage == eGeoStorageDict) {
                if (!dict) {
                    *error = entryError(name, "has no dictionary to write.");

                    return false;
                }
                const std::vector<std::int32_t> tuple(std::size_t(desc.tupleSize), result.internDict(dict));
                writeTuple<std::int32_t>(result, tuple, all, offsets);
            } else {
                visitNumeric(desc.storage, [&](auto zero) {
                    using T = decltype(zero);
                    writeTuple<T>(result, tupleOf<T>(entry.value, desc.tupleSize), all, offsets);
                });
            }
        }
        builder.addAttribute(cls, result.desc()) = std::move(result);
    }

    return true;
}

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

template <typename KNOB, typename T>
T
entryValue(const NativeKnobRepeat& repeat,
           int block,
           const char* stem,
           T fallback,
           double time,
           ViewSpec view,
           int dimension = 0)
{
    if (const std::shared_ptr<KNOB> knob = repeat.getKnob<KNOB>(block, stem)) {
        return knob->getValueAtTime(time, dimension, view);
    }

    return fallback;
}

ChoiceOption
option(const char* id,
       const QString& label,
       const QString& hint = QString())
{
    return ChoiceOption(id, label.toStdString(), hint.toStdString());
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
} // anonymous namespace

RepeatedBlockSpec
GeoAttribCreate::entrySpec()
{
    RepeatedBlockSpec spec;
    spec.countName = kGeoAttribCreateParamCount;
    spec.countLabel = tr("Number Of Attributes").toStdString();
    spec.countHint = tr("How many attributes this node creates, each with its own controls.").toStdString();
    spec.countDefault = 1;
    spec.countMinimum = 0;
    spec.countMaximum = 64;
    spec.groupStem = "attribute";
    spec.groupLabel = tr("Attribute").toStdString();
    spec.groupLabelShowsIndex = true;
    spec.knobNamesCarryGroup = true;

    RepeatedKnobSpec enable;
    enable.type = RepeatedKnobSpec::Type::Bool;
    enable.stem = kGeoAttribCreateEntryEnable;
    enable.label = tr("Enable").toStdString();
    enable.hint = tr("Turns this attribute off without deleting its settings.").toStdString();
    enable.defaults = { 1. };
    enable.animates = false;
    spec.knobs.push_back(enable);

    RepeatedKnobSpec name;
    name.type = RepeatedKnobSpec::Type::String;
    name.stem = kGeoAttribCreateEntryName;
    name.label = tr("Name").toStdString();
    name.hint = tr("The attribute's name. A name that is not made of letters, digits and underscores, or that starts with a digit, is an error unless Encode Invalid Attribute Names is on.").toStdString();
    name.defaultString = "attribute1";
    name.animates = false;
    name.configure = [](const KnobIPtr& knob, int block) {
        if (const KnobStringPtr k = std::dynamic_pointer_cast<KnobString>(knob)) {
            k->setDefaultValue("attribute" + std::to_string(block));
        }
    };
    spec.knobs.push_back(name);

    spec.knobs.push_back(choiceSpec(kGeoAttribCreateEntryExisting, tr("Existing Name"),
                                    tr("What to do when the input already has an attribute of this name and class."),
                                    { option("better", tr("Use the better type, size and precision"),
                                             tr("Keeps the existing attribute and widens it to the larger of the two sizes, the higher precision and float over integer. Elements outside the group keep their values.")),
                                      option("error", tr("Error"), tr("The node shows an error.")),
                                      option("warning", tr("Warning"), tr("The existing attribute is kept and this entry is skipped, with a warning.")),
                                      option("replace", tr("Replace"), tr("The existing attribute is replaced.")) }));

    spec.knobs.push_back(choiceSpec(kGeoAttribCreateEntryClass, tr("Class"), tr("The kind of element the attribute is on."),
                                    { option("point", tr("Point")), option("vertex", tr("Vertex")), option("primitive", tr("Primitive")),
                                      option("detail", tr("Detail"), tr("One value for the whole geometry.")) }));

    spec.knobs.push_back(choiceSpec(kGeoAttribCreateEntryType, tr("Type"), tr("The type of the attribute's values."),
                                    { option("float", tr("Float")), option("integer", tr("Integer")),
                                      option("vector", tr("Vector"), tr("Three floats.")), option("string", tr("String")),
                                      option("floatArray", tr("Float Array"), tr("A list of floats on each element; it starts empty.")),
                                      option("integerArray", tr("Integer Array"), tr("A list of integers on each element; it starts empty.")),
                                      option("stringArray", tr("String Array"), tr("A list of strings on each element; it starts empty.")),
                                      option("dictionary", tr("Dictionary"), tr("A dictionary of keys and values on each element, written as JSON.")),
                                      option("dictionaryArray", tr("Dictionary Array"), tr("A list of dictionaries on each element; it starts empty.")) }));

    spec.knobs.push_back(choiceSpec(kGeoAttribCreateEntryQualifier, tr("Type Qualifier"),
                                    tr("What the components mean, which decides how transforms treat the attribute. Only floats that are not arrays carry one, and the size must suit it."),
                                    { option("guess", tr("Guess from name"), tr("N is a normal, Cd a colour, P a position, uv a texture coordinate, orient a quaternion, v and up vectors and transform a matrix; other names have none.")),
                                      option("none", tr("None")), option("position", tr("Position")), option("vector", tr("Vector")),
                                      option("normal", tr("Normal")), option("color", tr("Color")), option("quaternion", tr("Quaternion")),
                                      option("matrix", tr("Transform Matrix")), option("texcoord", tr("Texture Coordinate")) }));

    spec.knobs.push_back(choiceSpec(kGeoAttribCreateEntryPrecision, tr("Precision"), tr("The bits of each float or integer."),
                                    { option("32", tr("32-bit")), option("64", tr("64-bit")) }));

    RepeatedKnobSpec size;
    size.type = RepeatedKnobSpec::Type::Int;
    size.stem = kGeoAttribCreateEntrySize;
    size.label = tr("Size").toStdString();
    size.hint = tr("The number of components of each value, from 1 to 16.").toStdString();
    size.defaults = { 1. };
    size.minimum = 1;
    size.maximum = kMaxTuple;
    size.animates = false;
    spec.knobs.push_back(size);

    RepeatedKnobSpec def;
    def.type = RepeatedKnobSpec::Type::Double;
    def.stem = kGeoAttribCreateEntryDefault;
    def.label = tr("Default").toStdString();
    def.hint = tr("The value of every element the group does not select. Components past the size are ignored, and components past the fourth are zero.").toStdString();
    def.dimension = 4;
    def.defaults = { 0., 0., 0., 0. };
    def.animates = false;
    spec.knobs.push_back(def);

    RepeatedKnobSpec write;
    write.type = RepeatedKnobSpec::Type::Bool;
    write.stem = kGeoAttribCreateEntryWriteValues;
    write.label = tr("Write Values").toStdString();
    write.hint = tr("Writes the value below on the elements the group selects. Off leaves every element at the default. Arrays take no values. To set a value per element, use GeoWrangle.").toStdString();
    write.defaults = { 1. };
    write.animates = false;
    spec.knobs.push_back(write);

    RepeatedKnobSpec value;
    value.type = RepeatedKnobSpec::Type::Double;
    value.stem = kGeoAttribCreateEntryValue;
    value.label = tr("Value").toStdString();
    value.hint = tr("The value of the elements the group selects. Components past the size are ignored, and components past the fourth are zero.").toStdString();
    value.dimension = 4;
    value.defaults = { 0., 0., 0., 0. };
    spec.knobs.push_back(value);

    RepeatedKnobSpec text;
    text.type = RepeatedKnobSpec::Type::String;
    text.stem = kGeoAttribCreateEntryString;
    text.label = tr("String").toStdString();
    text.hint = tr("The value of the elements the group selects.").toStdString();
    text.animates = false;
    spec.knobs.push_back(text);

    RepeatedKnobSpec dict;
    dict.type = RepeatedKnobSpec::Type::String;
    dict.stem = kGeoAttribCreateEntryDictionary;
    dict.label = tr("Dictionary").toStdString();
    dict.hint = tr("The value of the elements the group selects, as a JSON object. Invalid text is an error that gives the character it was found at.").toStdString();
    dict.defaultString = "{}";
    dict.animates = false;
    dict.configure = [](const KnobIPtr& knob, int /*block*/) {
        if (const KnobStringPtr k = std::dynamic_pointer_cast<KnobString>(knob)) {
            k->setAsMultiLine();
        }
    };
    spec.knobs.push_back(dict);

    return spec;
}

GeoAttribCreate::GeoAttribCreate(NodePtr node)
    : NativeEffectBase(node)
    , _entries(entrySpec())
{
}

GeoAttribCreate::~GeoAttribCreate()
{
}

const NodeSpec*
GeoAttribCreate::nodeSpec() const
{
    return staticNodeSpec<kNodeSpec>();
}

void
GeoAttribCreate::initializeKnobs()
{
    KnobPagePtr page = createKnob<KnobPage>(tr("Controls").toStdString());

    KnobStringPtr group = createKnob<KnobString>(tr("Group").toStdString());
    group->setName(kGeoAttribCreateParamGroup);
    group->setHintToolTip(tr("The elements that receive the value: element numbers and ranges (0-10, 0-20:2), group names or globs, "
                             "* for everything, @attribute comparisons (@P.x<0), and the prefixes ! (everything the "
                             "term does not select) and ^ (remove the term's elements). Blank means every element. "
                             "A group of another class than an attribute is converted to it.")
                              .toStdString());
    group->setAnimationEnabled(false);
    page->addKnob(group);
    _group = group;

    KnobChoicePtr groupType = AppManager::createKnob<KnobChoice>(this, tr("Group Type").toStdString());
    groupType->setName(kGeoAttribCreateParamGroupType);
    groupType->setHintToolTip(tr("Whether the group pattern selects points, vertices or primitives.").toStdString());
    std::vector<ChoiceOption> types;
    types.push_back(option("guess", tr("Guess from Group"),
                           tr("The class the group pattern names: a group name means the class that has it, and plain numbers mean points.")));
    types.push_back(option("points", tr("Points")));
    types.push_back(option("vertices", tr("Vertices")));
    types.push_back(option("primitives", tr("Primitives")));
    groupType->populateChoices(types);
    groupType->setDefaultValue((int)eGeoAttribCreateGroupGuess);
    groupType->setAnimationEnabled(false);
    page->addKnob(groupType);
    _groupType = groupType;

    KnobBoolPtr encode = AppManager::createKnob<KnobBool>(this, tr("Encode Invalid Attribute Names").toStdString());
    encode->setName(kGeoAttribCreateParamEncodeInvalidNames);
    encode->setHintToolTip(tr("Turns a name that is not valid into one that is, so any text can name an attribute. Other nodes show the encoded name; an encoded name can be turned back into the text.").toStdString());
    encode->setDefaultValue(false);
    encode->setAnimationEnabled(false);
    page->addKnob(encode);
    _encodeNames = encode;

    _entries.create(this, page);
    updateVisibility();
}

void
GeoAttribCreate::updateEntryVisibility(int block)
{
    const auto choice = [&](const char* stem) {
        const KnobChoicePtr k = _entries.getKnob<KnobChoice>(block, stem);

        return k ? k->getValue() : 0;
    };
    const int type = choice(kGeoAttribCreateEntryType);
    const bool isArray = type == eGeoAttribCreateTypeFloatArray || type == eGeoAttribCreateTypeIntegerArray || type == eGeoAttribCreateTypeStringArray || type == eGeoAttribCreateTypeDictionaryArray;
    const bool numeric = type == eGeoAttribCreateTypeFloat || type == eGeoAttribCreateTypeInteger || type == eGeoAttribCreateTypeVector;
    const bool numericOrArray = numeric || type == eGeoAttribCreateTypeFloatArray || type == eGeoAttribCreateTypeIntegerArray;
    bool write = true;
    if (const KnobBoolPtr w = _entries.getKnob<KnobBool>(block, kGeoAttribCreateEntryWriteValues)) {
        write = w->getValue();
    }
    const auto setSecret = [&](const char* stem, bool secret) {
        if (const KnobIPtr k = _entries.getKnob(block, stem)) {
            k->setSecret(secret);
        }
    };
    setSecret(kGeoAttribCreateEntryQualifier, type != eGeoAttribCreateTypeFloat && type != eGeoAttribCreateTypeVector);
    setSecret(kGeoAttribCreateEntryPrecision, !numericOrArray);
    setSecret(kGeoAttribCreateEntrySize, !(type == eGeoAttribCreateTypeFloat || type == eGeoAttribCreateTypeInteger || type == eGeoAttribCreateTypeFloatArray || type == eGeoAttribCreateTypeIntegerArray));
    setSecret(kGeoAttribCreateEntryDefault, !numeric);
    setSecret(kGeoAttribCreateEntryWriteValues, isArray);
    setSecret(kGeoAttribCreateEntryValue, !numeric || !write);
    setSecret(kGeoAttribCreateEntryString, type != eGeoAttribCreateTypeString || !write);
    setSecret(kGeoAttribCreateEntryDictionary, type != eGeoAttribCreateTypeDictionary || !write);
}

void
GeoAttribCreate::updateVisibility()
{
    const int count = _entries.getBlockCount();
    for (int block = 1; block <= count; ++block) {
        updateEntryVisibility(block);
    }
}

void
GeoAttribCreate::onKnobsAboutToBeLoaded(const Serialization::NodeSerializationPtr& serialization)
{
    _entries.onKnobsAboutToBeLoaded(serialization);
}

void
GeoAttribCreate::onKnobsLoaded()
{
    _entries.onKnobsLoaded();
    updateVisibility();
}

bool
GeoAttribCreate::knobChanged(KnobI* k,
                             ValueChangedReasonEnum /*reason*/,
                             ViewSpec /*view*/,
                             double /*time*/,
                             bool /*originatedFromMainThread*/)
{
    if (_entries.onKnobChanged(k)) {
        updateVisibility();

        return true;
    }
    const int block = _entries.blockOfKnob(k);
    if (block > 0) {
        updateEntryVisibility(block);

        return true;
    }

    return false;
}

StatusEnum
GeoAttribCreate::renderGeometry(const GeoRenderActionArgs& args,
                                GeoDetailConstPtr* outputDetail,
                                std::string* errorMessage)
{
    GeoAttribCreateParams p;
    p.group = valueAt<std::string>(_group, p.group, args.time, args.view);
    const int groupType = valueAt<int>(_groupType, (int)p.groupType, args.time, args.view);
    if (groupType >= eGeoAttribCreateGroupGuess && groupType <= eGeoAttribCreateGroupPrimitives) {
        p.groupType = (GeoAttribCreateGroupTypeEnum)groupType;
    }
    p.encodeInvalidNames = valueAt<bool>(_encodeNames, p.encodeInvalidNames, args.time, args.view);

    const int count = _entries.getBlockCount();
    for (int block = 1; block <= count; ++block) {
        GeoAttribCreateEntry e;
        const NativeKnobRepeat& r = _entries;
        e.enable = entryValue<KnobBool>(r, block, kGeoAttribCreateEntryEnable, e.enable, args.time, args.view);
        e.name = entryValue<KnobString>(r, block, kGeoAttribCreateEntryName, e.name, args.time, args.view);
        e.existing = (GeoAttribCreateExistingEnum)std::clamp(entryValue<KnobChoice>(r, block, kGeoAttribCreateEntryExisting, 0, args.time, args.view), 0, (int)eGeoAttribCreateExistingReplace);
        e.cls = (GeoAttribCreateClassEnum)std::clamp(entryValue<KnobChoice>(r, block, kGeoAttribCreateEntryClass, 0, args.time, args.view), 0, (int)eGeoAttribCreateClassDetail);
        e.type = (GeoAttribCreateTypeEnum)std::clamp(entryValue<KnobChoice>(r, block, kGeoAttribCreateEntryType, 0, args.time, args.view), 0, (int)eGeoAttribCreateTypeDictionaryArray);
        e.qualifier = (GeoAttribCreateQualifierEnum)std::clamp(entryValue<KnobChoice>(r, block, kGeoAttribCreateEntryQualifier, 0, args.time, args.view), 0, (int)eGeoAttribCreateQualifierTextureCoord);
        e.precision64 = entryValue<KnobChoice>(r, block, kGeoAttribCreateEntryPrecision, 0, args.time, args.view) == 1;
        e.size = entryValue<KnobInt>(r, block, kGeoAttribCreateEntrySize, e.size, args.time, args.view);
        for (int c = 0; c < 4; ++c) {
            e.defaultValue[std::size_t(c)] = entryValue<KnobDouble>(r, block, kGeoAttribCreateEntryDefault, 0., args.time, args.view, c);
            e.value[std::size_t(c)] = entryValue<KnobDouble>(r, block, kGeoAttribCreateEntryValue, 0., args.time, args.view, c);
        }
        e.writeValues = entryValue<KnobBool>(r, block, kGeoAttribCreateEntryWriteValues, e.writeValues, args.time, args.view);
        e.text = entryValue<KnobString>(r, block, kGeoAttribCreateEntryString, e.text, args.time, args.view);
        e.dictionary = entryValue<KnobString>(r, block, kGeoAttribCreateEntryDictionary, e.dictionary, args.time, args.view);
        p.entries.push_back(std::move(e));
    }

    std::vector<std::string> warnings;
    const StatusEnum status = renderGeometryFromInput(args, 0, [&p, &warnings](GeoDetailBuilder& detail, std::string* error) {
        try {
            return createAttributes(detail, p, error, &warnings) ? eStatusOK : eStatusFailed;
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
