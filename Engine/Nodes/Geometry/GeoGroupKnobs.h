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

#ifndef Engine_Nodes_Geometry_GeoGroupKnobs_h
#define Engine_Nodes_Geometry_GeoGroupKnobs_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <optional>
#include <string>
#include <string_view>

#include <QString>

#include "Engine/EngineFwd.h"
#include "Engine/Geo/GeoGroupSelection.h"
#include "Engine/GeoDetail.h"
#include "Engine/Nodes/Geometry/GeoAttribOpsCommon.h"
#include "Engine/ViewIdx.h"

NATRON_NAMESPACE_ENTER

/** @brief The readable form of a knob script name: "sourceGroupType" -> "Source Group Type". */
std::string geoKnobLabelFromScriptName(std::string_view scriptName);

/**
 * @brief A node's Group knob and, when it reads its group in more than one class, its Group
 * Type menu, resolved to a GeoGroupSelection. Every node declares them through this so the
 * labels, tooltips, menu entries and Guess behave the same.
 **/
class GeoGroupKnobs {
public:
    /**
     * @brief Declares the group string knob @p groupName and, when @p rules has more than one
     * class and @p typeName is set, the Group Type menu @p typeName: the rules' classes in order,
     * then Guess from Group, which is the default. With several classes and a null @p typeName
     * the class is always guessed from the group. Labels are the readable script names. @p subject opens the
     * group tooltip and says what the selection is for ("The points to move.").
     **/
    void declare(KnobHolder* holder,
                 const GeoAttribOps::GeoOpsKnobParent& parent,
                 const char* groupName,
                 const char* typeName,
                 const GeoGroupSelectionRules& rules,
                 const QString& subject);

    /**
     * @brief Names the choice knob, outside these knobs, whose option id ("points", "vertices",
     * "primitives") picks the class the node reads the group in through selectAs() or
     * geoSelectGroupAs(), so tools that see only the group knob resolve it the same way.
     **/
    void setClassKnob(const char* classKnob);

    /** @brief Resolves the knobs at @p time over @p detail. */
    bool select(const GeoDetail& detail,
                double time,
                ViewSpec view,
                GeoGroupSelection* selection,
                std::string* error) const;

    /**
     * @brief Resolves the group in @p cls, for nodes whose class comes from another knob (an
     * attribute class menu) rather than a Group Type menu.
     **/
    bool selectAs(const GeoDetail& detail,
                  GeoSelectionClassEnum cls,
                  double time,
                  ViewSpec view,
                  GeoGroupSelection* selection,
                  std::string* error) const;

    /** @brief The group pattern at @p time. */
    std::string pattern(double time, ViewSpec view) const;

    /** @brief The Group Type's class at @p time; nullopt for Guess from Group or no menu. */
    std::optional<GeoSelectionClassEnum> type(double time, ViewSpec view) const;

    KnobStringPtr groupKnob() const { return _group.lock(); }
    KnobChoicePtr typeKnob() const { return _type.lock(); }
    const GeoGroupSelectionRules& rules() const { return _rules; }

private:
    KnobStringWPtr _group;
    KnobChoiceWPtr _type;
    GeoGroupSelectionRules _rules;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Geometry_GeoGroupKnobs_h
