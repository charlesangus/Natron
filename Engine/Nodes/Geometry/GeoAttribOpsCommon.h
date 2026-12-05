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

#ifndef Engine_Nodes_Geometry_GeoAttribOpsCommon_h
#define Engine_Nodes_Geometry_GeoAttribOpsCommon_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <array>
#include <cstddef>
#include <functional>
#include <string>
#include <vector>

#include <QObject>
#include <QString>

#include "Engine/ChoiceOption.h"
#include "Engine/EngineFwd.h"
#include "Engine/Geo/GeoOpUtils.h"
#include "Engine/GeoDetail.h"
#include "Engine/KnobTypes.h"

NATRON_NAMESPACE_ENTER

/** @brief Helpers shared by the attribute operators GeoAttribNoise, GeoAttribBlur and GeoAttribRandomize. */
namespace GeoAttribOps {
typedef std::array<double, 3> Vec3;

/** @brief Edits one element's tuple in place; @p offset is the element's storage offset. */
typedef std::function<void(std::size_t offset, double* tuple)> TupleEditor;

/**
 * @brief The elements a group pattern selects in a class, one flag per storage offset. The
 * detail class has one element, which every pattern selects.
 **/
bool selectElements(const GeoDetail& detail,
                    GeoAttribClassEnum cls,
                    const std::string& group,
                    GeoElementMask* mask,
                    std::string* error);

/** @brief False, with *error naming the attribute, for text, dict and array attributes. */
bool requireNumeric(const GeoAttribute& attribute,
                    std::string* error);

/**
 * @brief The attribute of that name, created from @p newDesc when absent, for writing. P is
 * the position attribute. Fails like requireNumeric() for an existing text, dict or array attribute.
 **/
GeoAttribute* writableNumericAttribute(GeoDetailBuilder& builder,
                                       GeoAttribClassEnum cls,
                                       const GeoAttributeDesc& newDesc,
                                       std::string* error);

/** @brief Every element's tuple as doubles, tombstones included; read one page at a time. */
void readAll(const GeoAttribute& attribute,
             std::vector<double>& out);

/**
 * @brief Calls @p edit for each selected element with its tuple as doubles and stores the
 * result back in the attribute's own storage, rounded and clamped for integer storage. Only
 * pages holding a selected element are read or written, so the rest stay shared.
 **/
void editSelected(GeoAttribute& attribute,
                  const GeoElementMask& mask,
                  const TupleEditor& edit);

/**
 * @brief The position each selected element is sampled at, indexed by storage offset (other
 * entries are zero). Read from the named attribute of the class when it has one; otherwise from
 * the named point attribute, through the element's point (vertices) or the mean of its points
 * (primitives). The detail class is at the origin. Fails when no such attribute exists or it is
 * not numeric.
 **/
bool elementPositions(const GeoDetail& detail,
                      GeoAttribClassEnum cls,
                      const std::string& attributeName,
                      const GeoElementMask& mask,
                      std::vector<Vec3>& out,
                      std::string* error);

/** @brief The space-separated names in @p list. */
std::vector<std::string> splitNames(const std::string& list);

/** @brief Where a geoOps knob goes: straight onto a page, or into a group on one. */
class GeoOpsKnobParent {
public:
    GeoOpsKnobParent(const KnobPagePtr& page)
        : _page(page)
    {
    }

    GeoOpsKnobParent(const KnobGroupPtr& group)
        : _group(group)
    {
    }

    void addKnob(const KnobIPtr& knob) const;

private:
    KnobPagePtr _page;
    KnobGroupPtr _group;
};

/** @brief A twirl-down group on @p page, open when @p open is true. */
KnobGroupPtr geoOpsAddGroup(KnobHolder* holder, const KnobPagePtr& page, const QString& label, const char* name, bool open);
/** @brief A non-persistent separator, titled by @p label when it is not empty. */
KnobSeparatorPtr geoOpsAddSeparator(KnobHolder* holder, const GeoOpsKnobParent& parent, const char* name,
                                    const QString& label = QString());

/** @brief Enables @p field only while @p toggle is on. */
void geoOpsEnableWhen(const KnobBoolPtr& toggle, const KnobIPtr& field);

KnobStringPtr geoOpsAddStringKnob(KnobHolder* holder, const GeoOpsKnobParent& page, const QString& label, const char* name,
                                  const QString& toolTip, const std::string& defaultValue);
KnobBoolPtr geoOpsAddBoolKnob(KnobHolder* holder, const GeoOpsKnobParent& page, const QString& label, const char* name,
                              const QString& toolTip, bool defaultValue);
KnobIntPtr geoOpsAddIntKnob(KnobHolder* holder, const GeoOpsKnobParent& page, const QString& label, const char* name,
                            const QString& toolTip, int defaultValue, int minimum, int maximum, int displayMaximum);
/** @brief A double knob of 1 to 4 dimensions, all defaulting to @p defaultValue. */
KnobDoublePtr geoOpsAddDoubleKnob(KnobHolder* holder, const GeoOpsKnobParent& page, const QString& label, const char* name,
                                  const QString& toolTip, int dimensions, double defaultValue, double displayMinimum,
                                  double displayMaximum);
KnobChoicePtr geoOpsAddChoiceKnob(KnobHolder* holder, const GeoOpsKnobParent& page, const QString& label, const char* name,
                                  const QString& toolTip, const std::vector<ChoiceOption>& options, int defaultValue);

/** @brief The class knob's value as an attribute class: points, vertices, primitives, detail. */
GeoAttribClassEnum attributeClassFromIndex(int index);
/** @brief The choices of the class knob, in the order attributeClassFromIndex() reads. */
std::vector<ChoiceOption> attributeClassOptions();

template <typename K, typename T>
T
valueAt(const std::weak_ptr<K>& knob,
        T fallback,
        double time,
        ViewSpec view,
        int dimension = 0)
{
    if (const std::shared_ptr<K> locked = knob.lock()) {
        return (T)locked->getValueAtTime(time, dimension, view);
    }

    return fallback;
}
} // namespace GeoAttribOps

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Geometry_GeoAttribOpsCommon_h
