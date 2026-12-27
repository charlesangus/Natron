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

#include "NodeChangeRows.h"

#include <algorithm>
#include <functional>
#include <list>
#include <map>
#include <optional>
#include <type_traits>
#include <variant>

#include <QtCore/QCoreApplication>
#include <QtCore/QStringList>

#include "Serialization/CurveSerialization.h"
#include "Serialization/KnobSerialization.h"

NATRON_NAMESPACE_ENTER

namespace {

QString
tr(const char* text)
{
    return QCoreApplication::translate("NodeChangeRows", text);
}

QString
valueText(const Serialization::KnobValueSerialization& value)
{
    return std::visit([](const auto& v) -> QString {
        using T = std::decay_t<decltype(v)>;
        if constexpr (std::is_same_v<T, bool>) {
            return v ? QString::fromUtf8("on") : QString::fromUtf8("off");
        } else if constexpr (std::is_same_v<T, std::string>) {
            return QString::fromStdString(v);
        } else {
            return QString::number(v);
        }
    },
                      value);
}

// A knob saved folded has one dimension standing for all of them.
const Serialization::KnobDimensionSerialization*
dimensionOf(const std::optional<Serialization::KnobSerialization>& knob,
            std::size_t index)
{
    if (!knob || knob->dimensions.empty()) {
        return nullptr;
    }
    if (knob->dimensions.size() == 1) {
        return &knob->dimensions[0];
    }

    return (index < knob->dimensions.size()) ? &knob->dimensions[index] : nullptr;
}

const Serialization::CurveSerialization*
curveOf(const Serialization::KnobDimensionSerialization* dimension)
{
    return (dimension && dimension->curve) ? &*dimension->curve : nullptr;
}

QString
keysText(const Serialization::CurveSerialization* curve)
{
    const std::size_t count = curve ? curve->keyframes.size() : 0;

    return (count == 1) ? tr("1 key") : tr("%1 keys").arg(count);
}

QString
dimensionText(const Serialization::KnobDimensionSerialization* dimension)
{
    if (!dimension) {
        return tr("default");
    }
    if (!dimension->expression.empty()) {
        return QString::fromUtf8("= ") + QString::fromStdString(dimension->expression);
    }
    if (dimension->master) {
        return tr("linked");
    }
    if (dimension->curve) {
        return keysText(&*dimension->curve);
    }
    if (dimension->value) {
        return valueText(*dimension->value);
    }

    return tr("default");
}

QString
timesText(const std::vector<double>& times)
{
    QStringList parts;
    for (double time : times) {
        parts << QString::number(time);
    }

    return parts.join(QString::fromUtf8(", "));
}

bool
sameKey(const Serialization::KeyFrameSerialization& a,
        const Serialization::KeyFrameSerialization& b)
{
    return (a.value == b.value) && (a.interpolation == b.interpolation) && (a.leftDerivative == b.leftDerivative) && (a.rightDerivative == b.rightDerivative)
        && (a.leftWeight == b.leftWeight) && (a.rightWeight == b.rightWeight);
}

// The key times added, removed and changed from before to after, or empty when the keys match.
QString
keyTimesText(const Serialization::CurveSerialization* before,
             const Serialization::CurveSerialization* after)
{
    std::map<double, const Serialization::KeyFrameSerialization*> beforeKeys;
    std::map<double, const Serialization::KeyFrameSerialization*> afterKeys;
    if (before) {
        for (const Serialization::KeyFrameSerialization& key : before->keyframes) {
            beforeKeys[key.time] = &key;
        }
    }
    if (after) {
        for (const Serialization::KeyFrameSerialization& key : after->keyframes) {
            afterKeys[key.time] = &key;
        }
    }
    std::vector<double> added;
    std::vector<double> removed;
    std::vector<double> changed;
    for (const std::pair<const double, const Serialization::KeyFrameSerialization*>& key : afterKeys) {
        std::map<double, const Serialization::KeyFrameSerialization*>::const_iterator old = beforeKeys.find(key.first);
        if (old == beforeKeys.end()) {
            added.push_back(key.first);
        } else if (!sameKey(*old->second, *key.second)) {
            changed.push_back(key.first);
        }
    }
    for (const std::pair<const double, const Serialization::KeyFrameSerialization*>& key : beforeKeys) {
        if (!afterKeys.count(key.first)) {
            removed.push_back(key.first);
        }
    }
    QStringList parts;
    if (!added.empty()) {
        parts << tr("added at %1").arg(timesText(added));
    }
    if (!removed.empty()) {
        parts << tr("removed at %1").arg(timesText(removed));
    }
    if (!changed.empty()) {
        parts << tr("changed at %1").arg(timesText(changed));
    }

    return parts.join(QString::fromUtf8("; "));
}

QString
knobText(const std::optional<Serialization::KnobSerialization>& knob,
         std::size_t dimensions)
{
    if (!knob) {
        return tr("default");
    }
    if (knob->stringAnimation && !knob->stringAnimation->empty()) {
        return tr("animated");
    }
    QStringList texts;
    for (std::size_t i = 0; i < dimensions; ++i) {
        texts << dimensionText(dimensionOf(knob, i));
    }
    const bool allSame = std::all_of(texts.begin(), texts.end(), [&texts](const QString& text) {
        return text == texts.front();
    });

    return allSame ? texts.front() : texts.join(QString::fromUtf8(", "));
}

QString
orDiffers(const QString& text)
{
    return text.isEmpty() ? tr("differs") : text;
}

void
knobCells(const ProjectMerge::NodeChange::KnobChange& knob,
          QString* ours,
          QString* theirs)
{
    const std::size_t beforeCount = knob.before ? knob.before->dimensions.size() : 0;
    const std::size_t afterCount = knob.after ? knob.after->dimensions.size() : 0;
    const std::size_t dimensions = std::max<std::size_t>(1, std::max(beforeCount, afterCount));

    const std::list<Serialization::CurveSerialization> noCurves;
    const std::list<Serialization::CurveSerialization>& beforeParametric = (knob.before && knob.before->parametricCurves) ? *knob.before->parametricCurves : noCurves;
    const std::list<Serialization::CurveSerialization>& afterParametric = (knob.after && knob.after->parametricCurves) ? *knob.after->parametricCurves : noCurves;
    if (!beforeParametric.empty() || !afterParametric.empty()) {
        QStringList beforeParts;
        QStringList afterParts;
        std::list<Serialization::CurveSerialization>::const_iterator b = beforeParametric.begin();
        std::list<Serialization::CurveSerialization>::const_iterator a = afterParametric.begin();
        for (int index = 0; (b != beforeParametric.end()) || (a != afterParametric.end()); ++index) {
            const Serialization::CurveSerialization* beforeCurve = (b != beforeParametric.end()) ? &*b++ : nullptr;
            const Serialization::CurveSerialization* afterCurve = (a != afterParametric.end()) ? &*a++ : nullptr;
            const QString times = keyTimesText(beforeCurve, afterCurve);
            if (!times.isEmpty()) {
                beforeParts << tr("curve %1: %2").arg(index).arg(keysText(beforeCurve));
                afterParts << tr("curve %1: %2 (%3)").arg(index).arg(keysText(afterCurve), times);
            }
        }
        *ours = orDiffers(afterParts.join(QString::fromUtf8("; ")));
        *theirs = orDiffers(beforeParts.join(QString::fromUtf8("; ")));

        return;
    }

    *ours = knobText(knob.after, dimensions);
    *theirs = knobText(knob.before, dimensions);
    QStringList times;
    for (std::size_t i = 0; i < dimensions; ++i) {
        const QString dimensionTimes = keyTimesText(curveOf(dimensionOf(knob.before, i)), curveOf(dimensionOf(knob.after, i)));
        if (!dimensionTimes.isEmpty() && !times.contains(dimensionTimes)) {
            times << dimensionTimes;
        }
    }
    if (!times.isEmpty()) {
        *ours += QString::fromUtf8(" (") + times.join(QString::fromUtf8("; ")) + QString::fromUtf8(")");
    }
    if (*ours == *theirs) {
        *ours = tr("differs");
        *theirs = tr("differs");
    }
} // knobCells

QString
sourceText(const std::string& source)
{
    return source.empty() ? tr("none") : QString::fromStdString(source);
}

NodeChangeRows::Row
flagRow(const QString& label)
{
    return NodeChangeRows::Row { label, tr("differs"), tr("differs"), std::string() };
}

} // namespace

namespace NodeChangeRows {

std::vector<Row>
table(const ProjectMerge::NodeChange& change)
{
    std::vector<Row> rows;
    switch (change.kind) {
    case ProjectMerge::NodeChange::eAdded:
        rows.push_back(Row { tr("Node"), tr("present"), tr("absent"), std::string() });
        break;
    case ProjectMerge::NodeChange::eRemoved:
        rows.push_back(Row { tr("Node"), tr("absent"), tr("present"), std::string() });
        break;
    case ProjectMerge::NodeChange::eChanged:
        if (change.renamed) {
            rows.push_back(Row { tr("Script name"), QString::fromStdString(change.scriptName), QString::fromStdString(change.previousScriptName), std::string() });
        }
        for (const ProjectMerge::NodeChange::KnobChange& knob : change.knobChanges) {
            Row row { QString::fromStdString(knob.label.empty() ? knob.name : knob.label), QString(), QString(), knob.name };
            knobCells(knob, &row.ours, &row.theirs);
            rows.push_back(row);
        }
        for (const ProjectMerge::NodeChange::InputChange& input : change.inputChanges) {
            const QString name = input.label.empty() ? tr("Input") : tr("Input %1").arg(QString::fromStdString(input.label));
            rows.push_back(Row { name, sourceText(input.after), sourceText(input.before), std::string() });
        }
        if (change.appearance) {
            rows.push_back(flagRow(tr("Appearance")));
        }
        if (change.userKnobs) {
            rows.push_back(flagRow(tr("User knobs")));
        }
        if (change.roto) {
            rows.push_back(flagRow(tr("Roto shapes")));
        }
        if (change.tracker) {
            rows.push_back(flagRow(tr("Tracks")));
        }
        if (change.recreated) {
            rows.push_back(flagRow(tr("Plug-in or group")));
        }
        break;
    }

    return rows;
} // table

Row
conflictRow(const Serialization::MergeConflict& conflict,
            const std::function<QString(const std::string&)>& nameOf)
{
    Row row { ProjectMerge::conflictLabel(conflict), tr("differs"), tr("differs"), std::string() };
    const auto knobSide = [&conflict](const Serialization::MergeConflictValue& value) {
        const std::size_t dimensions = value.knob ? std::max<std::size_t>(1, value.knob->dimensions.size()) : 1;
        if (conflict.dimension >= 0) {
            return dimensionText(dimensionOf(value.knob, (std::size_t)conflict.dimension));
        }

        return knobText(value.knob, dimensions);
    };
    const auto inputSide = [&conflict, &nameOf](const Serialization::MergeConflictValue& value) {
        for (const Serialization::MergeConflictConnection& connection : value.connections) {
            if (conflict.input.empty() || (connection.input == conflict.input)) {
                return connection.sourceId.empty() ? tr("none") : nameOf(connection.sourceId);
            }
        }

        return tr("differs");
    };
    switch (conflict.kind) {
    case Serialization::MergeConflictKind::eValue:
        row.ours = knobSide(conflict.mine);
        row.theirs = knobSide(conflict.theirs);
        row.knob = conflict.knob;
        break;
    case Serialization::MergeConflictKind::eInput:
    case Serialization::MergeConflictKind::eSpliceChoice:
        row.ours = inputSide(conflict.mine);
        row.theirs = inputSide(conflict.theirs);
        break;
    case Serialization::MergeConflictKind::eDeleteModify: {
        const bool mineDeleted = (conflict.side == Serialization::MergeSide::eMine);
        row.ours = mineDeleted ? tr("deleted") : tr("changed");
        row.theirs = mineDeleted ? tr("changed") : tr("deleted");
        break;
    }
    case Serialization::MergeConflictKind::eReparent: {
        const auto groupOf = [&nameOf](const Serialization::MergeConflictValue& value) {
            if (!value.parent) {
                return tr("differs");
            }

            return value.parent->empty() ? tr("top level") : nameOf(*value.parent);
        };
        row.ours = groupOf(conflict.mine);
        row.theirs = groupOf(conflict.theirs);
        break;
    }
    case Serialization::MergeConflictKind::eStructuralInsert:
    case Serialization::MergeConflictKind::eAdopted:
    case Serialization::MergeConflictKind::eRotoShape:
        break;
    }

    return row;
} // conflictRow

QString
text(const Row& row)
{
    const QString separator = QString::fromUtf8(" | ");

    return row.label + separator + row.ours + separator + row.theirs;
}

} // namespace NodeChangeRows

NATRON_NAMESPACE_EXIT
