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

#include "GeoAttribOpsCommon.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <limits>
#include <span>
#include <sstream>
#include <type_traits>

#include "Engine/AppManager.h"
#include "Engine/Geo/GeoGroupSelection.h"

NATRON_NAMESPACE_ENTER

namespace GeoAttribOps {
namespace {
    template <typename T>
    T
    fromDouble(double v)
    {
        if constexpr (std::is_floating_point_v<T>) {
            return static_cast<T>(v);
        } else {
            if (std::isnan(v)) {
                return 0;
            }
            if (v >= (double)std::numeric_limits<T>::max()) {
                return std::numeric_limits<T>::max();
            }
            if (v <= (double)std::numeric_limits<T>::lowest()) {
                return std::numeric_limits<T>::lowest();
            }

            return static_cast<T>(std::llround(v));
        }
    }

    template <typename T>
    void
    readTyped(const GeoAttribute& attribute,
              std::vector<double>& out)
    {
        const std::size_t tupleSize = (std::size_t)attribute.tupleSize();
        out.assign(attribute.size() * tupleSize, 0.);
        std::vector<T> chunk;
        for (std::size_t page = 0; page < attribute.pageCount(); ++page) {
            const std::size_t begin = page << kGeoPageBits;
            const std::size_t count = attribute.pageElementCount(page);
            chunk.resize(count * tupleSize);
            attribute.copyDense<T>(begin, begin + count, std::span<T>(chunk));
            for (std::size_t i = 0; i < chunk.size(); ++i) {
                out[begin * tupleSize + i] = (double)chunk[i];
            }
        }
    }

    template <typename T>
    void
    editTyped(GeoAttribute& attribute,
              const GeoElementMask& mask,
              const TupleEditor& edit)
    {
        const std::size_t tupleSize = (std::size_t)attribute.tupleSize();
        std::vector<T> chunk;
        double tuple[GeoAttribute::kMaxTupleSize];
        for (std::size_t page = 0; page < attribute.pageCount(); ++page) {
            const std::size_t begin = page << kGeoPageBits;
            const std::size_t count = attribute.pageElementCount(page);
            const std::size_t end = std::min(begin + count, mask.size());
            bool any = false;
            for (std::size_t o = begin; o < end && !any; ++o) {
                any = mask[o] != 0;
            }
            if (!any) {
                continue;
            }
            chunk.resize(count * tupleSize);
            attribute.copyDense<T>(begin, begin + count, std::span<T>(chunk));
            for (std::size_t o = begin; o < end; ++o) {
                if (!mask[o]) {
                    continue;
                }
                T* element = chunk.data() + (o - begin) * tupleSize;
                for (std::size_t c = 0; c < tupleSize; ++c) {
                    tuple[c] = (double)element[c];
                }
                edit(o, tuple);
                for (std::size_t c = 0; c < tupleSize; ++c) {
                    element[c] = fromDouble<T>(tuple[c]);
                }
            }
            attribute.scatterDense<T>(begin, begin + count, std::span<const T>(chunk));
        }
    }

    Vec3
    tupleAt(const std::vector<double>& values,
            int tupleSize,
            std::size_t offset)
    {
        Vec3 v = { 0., 0., 0. };
        const std::size_t base = offset * (std::size_t)tupleSize;
        for (int c = 0; c < std::min(tupleSize, 3); ++c) {
            v[(std::size_t)c] = values[base + (std::size_t)c];
        }

        return v;
    }
} // anonymous namespace

bool
selectElements(const GeoDetail& detail,
               GeoAttribClassEnum cls,
               const std::string& group,
               GeoElementMask* mask,
               std::string* error)
{
    if (cls == eGeoAttribClassDetail) {
        mask->assign(1, char(1));

        return true;
    }

    return geoSelectGroupAs(detail, group, geoSelectionClassOf(cls), mask, error);
}

bool
requireNumeric(const GeoAttribute& attribute,
               std::string* error)
{
    if (attribute.storage() != eGeoStorageString && attribute.storage() != eGeoStorageDict && !attribute.isArray()) {
        return true;
    }
    if (error) {
        *error = "The attribute \"" + attribute.name() + "\" holds " + geoKindOf(attribute.desc()) + ", which this node cannot change.";
    }

    return false;
}

GeoAttribute*
writableNumericAttribute(GeoDetailBuilder& builder,
                         GeoAttribClassEnum cls,
                         const GeoAttributeDesc& newDesc,
                         std::string* error)
{
    if (cls == eGeoAttribClassPoint && newDesc.name == GeoDetail::kPositionName) {
        return &builder.positionForWriting();
    }
    if (const GeoAttribute* existing = builder.detail().findAttribute(cls, newDesc.name)) {
        if (!requireNumeric(*existing, error)) {
            return nullptr;
        }

        return builder.attributeForWriting(cls, newDesc.name);
    }

    return &builder.addAttribute(cls, newDesc);
}

void
readAll(const GeoAttribute& attribute,
        std::vector<double>& out)
{
    switch (attribute.storage()) {
    case eGeoStorageInt32:
        readTyped<std::int32_t>(attribute, out);
        break;
    case eGeoStorageInt64:
        readTyped<std::int64_t>(attribute, out);
        break;
    case eGeoStorageFloat32:
        readTyped<float>(attribute, out);
        break;
    case eGeoStorageFloat64:
        readTyped<double>(attribute, out);
        break;
    case eGeoStorageString:
    case eGeoStorageDict:
        out.assign(attribute.size() * (std::size_t)attribute.tupleSize(), 0.);
        break;
    }
}

void
editSelected(GeoAttribute& attribute,
             const GeoElementMask& mask,
             const TupleEditor& edit)
{
    switch (attribute.storage()) {
    case eGeoStorageInt32:
        editTyped<std::int32_t>(attribute, mask, edit);
        break;
    case eGeoStorageInt64:
        editTyped<std::int64_t>(attribute, mask, edit);
        break;
    case eGeoStorageFloat32:
        editTyped<float>(attribute, mask, edit);
        break;
    case eGeoStorageFloat64:
        editTyped<double>(attribute, mask, edit);
        break;
    case eGeoStorageString:
    case eGeoStorageDict:
        break;
    }
}

bool
elementPositions(const GeoDetail& detail,
                 GeoAttribClassEnum cls,
                 const std::string& attributeName,
                 const GeoElementMask& mask,
                 std::vector<Vec3>& out,
                 std::string* error)
{
    out.assign(detail.elementOffsetSize(cls), Vec3 { 0., 0., 0. });
    if (cls == eGeoAttribClassDetail) {
        return true;
    }
    const GeoAttribute* own = detail.findAttribute(cls, attributeName);
    const GeoAttribute* source = own ? own : detail.findAttribute(eGeoAttribClassPoint, attributeName);
    if (!source) {
        if (error) {
            *error = "The position attribute \"" + attributeName + "\" does not exist.";
        }

        return false;
    }
    if (!requireNumeric(*source, error)) {
        return false;
    }
    std::vector<double> values;
    readAll(*source, values);
    const int tupleSize = source->tupleSize();
    for (std::size_t o = 0; o < mask.size(); ++o) {
        if (!mask[o]) {
            continue;
        }
        if (own || cls == eGeoAttribClassPoint) {
            out[o] = tupleAt(values, tupleSize, o);
        } else if (cls == eGeoAttribClassVertex) {
            out[o] = tupleAt(values, tupleSize, (std::size_t)detail.vertexPoint((GeoOffset)o));
        } else {
            const GeoVertexRange range = detail.primitiveVertices((GeoOffset)o);
            Vec3 sum = { 0., 0., 0. };
            for (GeoOffset i = 0; i < range.count; ++i) {
                const Vec3 p = tupleAt(values, tupleSize, (std::size_t)detail.vertexPoint(range.start + i));
                for (std::size_t k = 0; k < 3; ++k) {
                    sum[k] += p[k];
                }
            }
            if (range.count > 0) {
                for (std::size_t k = 0; k < 3; ++k) {
                    sum[k] /= (double)range.count;
                }
            }
            out[o] = sum;
        }
    }

    return true;
}

std::vector<std::string>
splitNames(const std::string& list)
{
    std::vector<std::string> names;
    std::istringstream stream(list);
    std::string name;
    while (stream >> name) {
        names.push_back(name);
    }

    return names;
}

void
GeoOpsKnobParent::addKnob(const KnobIPtr& knob) const
{
    if (_group) {
        _group->addKnob(knob);
    } else {
        _page->addKnob(knob);
    }
}

KnobGroupPtr
geoOpsAddGroup(KnobHolder* holder,
               const KnobPagePtr& page,
               const QString& label,
               const char* name,
               bool open)
{
    KnobGroupPtr group = AppManager::createKnob<KnobGroup>(holder, label);
    group->setName(name);
    group->setDefaultValue(open);
    page->addKnob(group);

    return group;
}

KnobSeparatorPtr
geoOpsAddSeparator(KnobHolder* holder,
                   const GeoOpsKnobParent& parent,
                   const char* name,
                   const QString& label)
{
    KnobSeparatorPtr separator = AppManager::createKnob<KnobSeparator>(holder, label.toStdString(), 1, false);
    separator->setName(name);
    separator->setIsPersistent(false);
    parent.addKnob(separator);

    return separator;
}

void
geoOpsEnableWhen(const KnobBoolPtr& toggle,
                 const KnobIPtr& field)
{
    if (toggle && field) {
        field->setAllDimensionsEnabled(toggle->getValue());
    }
}

KnobStringPtr
geoOpsAddStringKnob(KnobHolder* holder,
                    const GeoOpsKnobParent& page,
                    const QString& label,
                    const char* name,
                    const QString& toolTip,
                    const std::string& defaultValue)
{
    KnobStringPtr knob = AppManager::createKnob<KnobString>(holder, label);
    knob->setName(name);
    knob->setHintToolTip(toolTip.toStdString());
    knob->setDefaultValue(defaultValue);
    knob->setAnimationEnabled(false);
    page.addKnob(knob);

    return knob;
}

KnobBoolPtr
geoOpsAddBoolKnob(KnobHolder* holder,
                  const GeoOpsKnobParent& page,
                  const QString& label,
                  const char* name,
                  const QString& toolTip,
                  bool defaultValue)
{
    KnobBoolPtr knob = AppManager::createKnob<KnobBool>(holder, label);
    knob->setName(name);
    knob->setHintToolTip(toolTip.toStdString());
    knob->setDefaultValue(defaultValue);
    knob->setAnimationEnabled(false);
    page.addKnob(knob);

    return knob;
}

KnobIntPtr
geoOpsAddIntKnob(KnobHolder* holder,
                 const GeoOpsKnobParent& page,
                 const QString& label,
                 const char* name,
                 const QString& toolTip,
                 int defaultValue,
                 int minimum,
                 int maximum,
                 int displayMaximum)
{
    KnobIntPtr knob = AppManager::createKnob<KnobInt>(holder, label);
    knob->setName(name);
    knob->setHintToolTip(toolTip.toStdString());
    knob->setDefaultValue(defaultValue);
    knob->setMinimum(minimum);
    knob->setMaximum(maximum);
    knob->setDisplayMinimum(minimum);
    knob->setDisplayMaximum(displayMaximum);
    page.addKnob(knob);

    return knob;
}

KnobDoublePtr
geoOpsAddDoubleKnob(KnobHolder* holder,
                    const GeoOpsKnobParent& page,
                    const QString& label,
                    const char* name,
                    const QString& toolTip,
                    int dimensions,
                    double defaultValue,
                    double displayMinimum,
                    double displayMaximum)
{
    KnobDoublePtr knob = AppManager::createKnob<KnobDouble>(holder, label, dimensions);
    knob->setName(name);
    knob->setHintToolTip(toolTip.toStdString());
    for (int d = 0; d < dimensions; ++d) {
        knob->setDefaultValue(defaultValue, d);
        knob->setDisplayMinimum(displayMinimum, d);
        knob->setDisplayMaximum(displayMaximum, d);
    }
    page.addKnob(knob);

    return knob;
}

KnobChoicePtr
geoOpsAddChoiceKnob(KnobHolder* holder,
                    const GeoOpsKnobParent& page,
                    const QString& label,
                    const char* name,
                    const QString& toolTip,
                    const std::vector<ChoiceOption>& options,
                    int defaultValue)
{
    KnobChoicePtr knob = AppManager::createKnob<KnobChoice>(holder, label);
    knob->setName(name);
    knob->setHintToolTip(toolTip.toStdString());
    knob->populateChoices(options);
    knob->setDefaultValue(defaultValue);
    knob->setAnimationEnabled(false);
    page.addKnob(knob);

    return knob;
}

GeoAttribClassEnum
attributeClassFromIndex(int index)
{
    switch (index) {
    case 1:
        return eGeoAttribClassVertex;
    case 2:
        return eGeoAttribClassPrimitive;
    case 3:
        return eGeoAttribClassDetail;
    default:
        return eGeoAttribClassPoint;
    }
}

std::vector<ChoiceOption>
attributeClassOptions()
{
    std::vector<ChoiceOption> options;
    options.push_back(ChoiceOption("points", QObject::tr("Points").toStdString(), QObject::tr("Points.").toStdString()));
    options.push_back(ChoiceOption("vertices", QObject::tr("Vertices").toStdString(), QObject::tr("Vertices.").toStdString()));
    options.push_back(ChoiceOption("primitives", QObject::tr("Primitives").toStdString(), QObject::tr("Primitives.").toStdString()));
    options.push_back(ChoiceOption("detail", QObject::tr("Detail").toStdString(), QObject::tr("The geometry as a whole, one value.").toStdString()));

    return options;
}
} // namespace GeoAttribOps

NATRON_NAMESPACE_EXIT
