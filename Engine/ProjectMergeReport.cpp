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

#include "ProjectMerge.h"

#include <type_traits>
#include <variant>

#include <QtCore/QCoreApplication>
#include <QtCore/QStringList>

#include "Serialization/CurveSerialization.h"
#include "Serialization/KnobSerialization.h"

NATRON_NAMESPACE_ENTER

namespace ProjectMerge {
namespace {

    QString
    tr(const char* text)
    {
        return QCoreApplication::translate("ProjectMerge", text);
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

    QString
    dimensionText(const Serialization::KnobDimensionSerialization& dimension)
    {
        if (!dimension.expression.empty()) {
            return QString::fromUtf8("= ") + QString::fromStdString(dimension.expression);
        }
        if (dimension.master) {
            return tr("linked");
        }
        if (dimension.curve) {
            const std::size_t count = dimension.curve->keyframes.size();

            return (count == 1) ? tr("1 key") : tr("%1 keys").arg(count);
        }
        if (dimension.value) {
            return valueText(*dimension.value);
        }

        return tr("default");
    }

    QString
    knobText(const std::optional<Serialization::KnobSerialization>& knob)
    {
        if (!knob || knob->dimensions.empty()) {
            return tr("default");
        }
        QStringList parts;
        for (const Serialization::KnobDimensionSerialization& dimension : knob->dimensions) {
            parts << dimensionText(dimension);
        }
        if (parts.size() == 1) {
            return parts.front();
        }

        return QString::fromUtf8("(") + parts.join(QString::fromUtf8(", ")) + QString::fromUtf8(")");
    }

    QString
    sourceText(const std::string& source)
    {
        return source.empty() ? tr("unconnected") : QString::fromStdString(source);
    }

    void
    appendSection(QStringList* lines,
                  const QString& heading,
                  const QStringList& entries)
    {
        lines->push_back(heading);
        if (entries.isEmpty()) {
            lines->push_back(QString::fromUtf8("  ") + tr("none"));
        }
        for (const QString& entry : entries) {
            lines->push_back(QString::fromUtf8("  ") + entry);
        }
    }
} // anon namespace

QString
changeReport(const ChangeSummary& summary)
{
    const QString arrow = QString::fromUtf8(" \xe2\x86\x92 ");
    QStringList added;
    QStringList removed;
    QStringList moved;
    QStringList knobs;
    QStringList connections;
    for (const NodeChange& change : summary.nodes) {
        const QString name = QString::fromStdString(change.scriptName);
        const QString described = name + QString::fromUtf8(" (") + QString::fromStdString(change.pluginID) + QString::fromUtf8(")");
        if (change.kind == NodeChange::eAdded) {
            added << described;
            continue;
        }
        if (change.kind == NodeChange::eRemoved) {
            removed << described;
            continue;
        }
        if (change.renamed) {
            moved << tr("%1 renamed from %2").arg(name).arg(QString::fromStdString(change.previousScriptName));
        }
        if (change.moved) {
            moved << name;
        }
        for (const NodeChange::KnobChange& knob : change.knobChanges) {
            knobs << name + QString::fromUtf8(".") + QString::fromStdString(knob.name) + QString::fromUtf8(": ") + knobText(knob.before) + arrow + knobText(knob.after);
        }
        for (const NodeChange::InputChange& input : change.inputChanges) {
            connections << tr("%1 input %2: %3").arg(name).arg(QString::fromStdString(input.label)).arg(sourceText(input.before) + arrow + sourceText(input.after));
        }
    }
    for (const std::string& knob : summary.projectKnobs) {
        knobs << tr("Project.%1").arg(QString::fromStdString(knob));
    }

    QStringList lines;
    appendSection(&lines, tr("Nodes added:"), added);
    appendSection(&lines, tr("Nodes removed:"), removed);
    appendSection(&lines, tr("Nodes moved or renamed:"), moved);
    appendSection(&lines, tr("Knobs changed:"), knobs);
    appendSection(&lines, tr("Connections changed:"), connections);

    return lines.join(QString::fromUtf8("\n"));
}
} // namespace ProjectMerge

NATRON_NAMESPACE_EXIT
