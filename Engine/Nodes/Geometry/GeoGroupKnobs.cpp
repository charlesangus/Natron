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

#include "GeoGroupKnobs.h"

#include <cctype>
#include <vector>

#include <QObject>

#include "Engine/AppManager.h"
#include "Engine/ChoiceOption.h"
#include "Engine/KnobTypes.h"

NATRON_NAMESPACE_ENTER

namespace {

const char kGuessId[] = "guess";

QString
classLabel(GeoSelectionClassEnum cls)
{
    switch (cls) {
    case eGeoSelectionClassPoints:
        return QObject::tr("Points");
    case eGeoSelectionClassVertices:
        return QObject::tr("Vertices");
    case eGeoSelectionClassPrimitives:
        return QObject::tr("Primitives");
    case eGeoSelectionClassEdges:
        return QObject::tr("Edges");
    }

    return QObject::tr("Points");
}

QString
classToolTip(GeoSelectionClassEnum cls)
{
    switch (cls) {
    case eGeoSelectionClassPoints:
        return QObject::tr("Read the group as points. A primitive group selects the points of its primitives, an edge group "
                           "their endpoints, a vertex group the points the vertices sit on.");
    case eGeoSelectionClassVertices:
        return QObject::tr("Read the group as vertices. A point group selects the vertices on its points, a primitive group "
                           "the vertices of its primitives, an edge group the vertices on its endpoints.");
    case eGeoSelectionClassPrimitives:
        return QObject::tr("Read the group as primitives. A point group selects the primitives whose points are all in it, "
                           "a vertex group those whose vertices are all in it, an edge group those whose edges are all in it.");
    case eGeoSelectionClassEdges:
        return QObject::tr("Read the group as edges, named by point paths such as p0-1-2 or edge groups. A point group "
                           "selects the edges with both ends in it, a vertex group the edges through its points, a primitive "
                           "group the edges of its primitives.");
    }

    return QString();
}

} // anonymous namespace

std::string
geoKnobLabelFromScriptName(std::string_view scriptName)
{
    std::string label;
    for (std::size_t i = 0; i < scriptName.size(); ++i) {
        const unsigned char c = (unsigned char)scriptName[i];
        if (i == 0) {
            label.push_back((char)std::toupper(c));
            continue;
        }
        const unsigned char previous = (unsigned char)scriptName[i - 1];
        if (std::isupper(c) && !std::isupper(previous)) {
            label.push_back(' ');
        }
        label.push_back((char)c);
    }

    return label;
}

void
GeoGroupKnobs::declare(KnobHolder* holder,
                       const GeoAttribOps::GeoOpsKnobParent& parent,
                       const char* groupName,
                       const char* typeName,
                       const GeoGroupSelectionRules& rules,
                       const QString& subject)
{
    _rules = rules;

    const QString groupToolTip = subject + QLatin1Char(' ')
        + QObject::tr("A blank group selects everything. Terms are group names or globs over them, element numbers and "
                      "ranges (0-10, 0-20:2), attribute comparisons such as @P.y>0 and \"*\"; \"!term\" selects what the "
                      "term does not and \"^term\" removes it from the selection. A group of another class than the one "
                      "read is converted. A point group selects the vertices on its points, the primitives whose points "
                      "are all in it and the edges with both ends in it. A vertex group selects the points they sit on, "
                      "the primitives whose vertices are all in it and the edges through its points. A primitive group "
                      "selects all its points, vertices and edges. An edge group selects its endpoints, the vertices on "
                      "them and the primitives whose edges are all in it.");
    KnobStringPtr group = GeoAttribOps::geoOpsAddStringKnob(holder, parent, QString::fromStdString(geoKnobLabelFromScriptName(groupName)),
                                                            groupName, groupToolTip, std::string());
    _group = group;
    if (group) {
        std::vector<int> classes;
        for (GeoSelectionClassEnum cls : rules.classes) {
            classes.push_back((int)cls);
        }
        group->setGeoGroupRules(classes, (int)rules.fallback);
    }

    if (rules.classes.size() < 2 || !typeName) {
        return;
    }
    std::vector<ChoiceOption> options;
    for (GeoSelectionClassEnum cls : rules.classes) {
        options.push_back(ChoiceOption(geoSelectionClassId(cls), classLabel(cls).toStdString(), classToolTip(cls).toStdString()));
    }
    const QString fallback = classLabel(rules.fallback).toLower();
    options.push_back(ChoiceOption(kGuessId, QObject::tr("Guess from Group").toStdString(),
                                   QObject::tr("Read the group in the class its names belong to: primitive groups before point "
                                               "groups before vertex groups before edge groups, point paths such as p0-1 as "
                                               "edges, \"@attribute\" as its attribute's class. A group naming none reads as %1; "
                                               "one mixing classes is an error.")
                                       .arg(fallback)
                                       .toStdString()));
    KnobChoicePtr menu = GeoAttribOps::geoOpsAddChoiceKnob(holder, parent, QString::fromStdString(geoKnobLabelFromScriptName(typeName)),
                                                           typeName, QObject::tr("The class the group is read in."), options,
                                                           (int)options.size() - 1);
    _type = menu;
}

void
GeoGroupKnobs::setClassKnob(const char* classKnob)
{
    if (const KnobStringPtr group = _group.lock()) {
        group->setGeoGroupClassKnob(classKnob ? std::string(classKnob) : std::string());
    }
}

std::string
GeoGroupKnobs::pattern(double time,
                       ViewSpec view) const
{
    if (const KnobStringPtr group = _group.lock()) {
        return group->getValueAtTime(time, 0, view);
    }

    return std::string();
}

std::optional<GeoSelectionClassEnum>
GeoGroupKnobs::type(double time,
                    ViewSpec view) const
{
    const KnobChoicePtr menu = _type.lock();
    if (!menu) {
        return std::nullopt;
    }
    GeoSelectionClassEnum cls = eGeoSelectionClassPoints;
    if (!geoSelectionClassFromId(menu->getEntry(menu->getValueAtTime(time, 0, view)).id, &cls)) {
        return std::nullopt;
    }

    return cls;
}

bool
GeoGroupKnobs::select(const GeoDetail& detail,
                      double time,
                      ViewSpec view,
                      GeoGroupSelection* selection,
                      std::string* error) const
{
    return geoResolveGroupSelection(detail, pattern(time, view), type(time, view), _rules, selection, error);
}

bool
GeoGroupKnobs::selectAs(const GeoDetail& detail,
                        GeoSelectionClassEnum cls,
                        double time,
                        ViewSpec view,
                        GeoGroupSelection* selection,
                        std::string* error) const
{
    GeoGroupSelectionRules rules;
    rules.classes = { cls };
    rules.fallback = cls;

    return geoResolveGroupSelection(detail, pattern(time, view), cls, rules, selection, error);
}

NATRON_NAMESPACE_EXIT
