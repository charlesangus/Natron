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

#include "GeoGroupMenu.h"

#include <vector>

#include <QCoreApplication>
#include <QGuiApplication>
#include <QKeyEvent>
#include <QLineEdit>
#include <QMouseEvent>
#include <QWidgetAction>

#include "Engine/Geo/GeoGroupSummary.h"
#include "Engine/Nodes/NodeSpec.h"

NATRON_NAMESPACE_ENTER

namespace {

QString
tr(const char* text)
{
    return QCoreApplication::translate("GeoGroupMenu", text);
}

struct ClassInfo {
    unsigned flag;
    GeoAttribClassEnum cls;
    const char* tag;
};

const ClassInfo kClasses[] = {
    { eGeoGroupClassPoints, eGeoAttribClassPoint, "points" },
    { eGeoGroupClassPrimitives, eGeoAttribClassPrimitive, "primitives" },
    { eGeoGroupClassEdges, eGeoAttribClassPoint, "edges" },
};

const std::vector<GeoGroupSummaryEntry>&
groupsOf(const GeoGroupSummary& summary,
         unsigned flag)
{
    switch (flag) {
    case eGeoGroupClassPoints:
        return summary.points;
    case eGeoGroupClassPrimitives:
        return summary.primitives;
    default:
        return summary.edges;
    }
}

struct Entry {
    QString label;
    QString term;
};

} // namespace

GeoGroupMenu::GeoGroupMenu(QWidget* parent)
    : QMenu(parent)
    , _filterAction(new QWidgetAction(this))
    , _filter(new QLineEdit(this))
    , _triggerModifiers(Qt::NoModifier)
{
    setObjectName(QString::fromUtf8("knobGeoGroupMenuPopup"));
    setToolTipsVisible(true);
    _filter->setObjectName(QString::fromUtf8("knobGeoGroupFilter"));
    _filter->setPlaceholderText(tr("More... type to filter"));
    _filter->setClearButtonEnabled(true);
    _filterAction->setDefaultWidget(_filter);
    QObject::connect(_filter, &QLineEdit::textChanged, this, [this]() { rebuild(); });
    QObject::connect(this, &QMenu::triggered, this, [this](QAction* action) { onTriggered(action); });
}

void
GeoGroupMenu::setPickFunction(const PickFunction& pick)
{
    _pick = pick;
}

void
GeoGroupMenu::setContent(const Content& content)
{
    _content = content;
    _filter->blockSignals(true);
    _filter->clear();
    _filter->blockSignals(false);
    removeAction(_filterAction);
    rebuild();
}

void
GeoGroupMenu::rebuild()
{
    // Removing the filter's action would hide its line edit and take the focus away from it
    // while the user types, so it stays and only the actions after it are replaced.
    for (QAction* action : actions()) {
        if (action == _filterAction) {
            continue;
        }
        removeAction(action);
        if (action->parent() == this) {
            delete action;
        }
    }
    if (!_content.summary) {
        QAction* none = addAction(_content.unavailable.isEmpty() ? tr("Input not cooked yet") : _content.unavailable);
        none->setObjectName(QString::fromUtf8("knobGeoGroupUnavailable"));
        none->setEnabled(false);

        return;
    }
    const GeoGroupSummary& summary = *_content.summary;
    const QString filter = _filter->text().trimmed();
    bool overflow = false;
    bool listedAny = false;
    bool anyTruncated = false;

    auto addEntries = [&](const QString& title, const std::vector<Entry>& entries, bool truncated) {
        if (entries.empty()) {
            return;
        }
        if (truncated || (int(entries.size()) > kMaxEntries)) {
            overflow = true;
        }
        QAction* header = this->addSection(title);
        header->setObjectName(QString::fromUtf8("knobGeoGroupSection"));
        int shown = 0;
        for (const Entry& entry : entries) {
            if (!filter.isEmpty() && !entry.term.contains(filter, Qt::CaseInsensitive)) {
                continue;
            }
            if (shown == kMaxEntries) {
                overflow = true;
                break;
            }
            QAction* action = addAction(entry.label);
            action->setObjectName(QString::fromUtf8("knobGeoGroupEntry"));
            action->setData(entry.term);
            action->setToolTip(tr("Click replaces the field with %1; Ctrl+click adds it.").arg(entry.term));
            ++shown;
            listedAny = true;
        }
        if (truncated) {
            anyTruncated = true;
            QAction* note = addAction(tr("Showing the first %1 values; type others in the field").arg(kGeoGroupSummaryMaxValues));
            note->setObjectName(QString::fromUtf8("knobGeoGroupTruncated"));
            note->setEnabled(false);
        }
    };

    std::vector<Entry> groups;
    for (const ClassInfo& info : kClasses) {
        if (!(_content.classes & info.flag)) {
            continue;
        }
        for (const GeoGroupSummaryEntry& group : groupsOf(summary, info.flag)) {
            const QString name = QString::fromStdString(group.name);
            const QString label = _content.tagged ? tr("%1  (%2 %3)").arg(name).arg(group.count).arg(tr(info.tag)) : tr("%1  (%2)").arg(name).arg(group.count);
            groups.push_back(Entry { label, name });
        }
    }
    addEntries(tr("Groups"), groups, false);

    for (const ClassInfo& info : kClasses) {
        if (!(_content.classes & info.flag) || (info.flag == eGeoGroupClassEdges)) {
            continue;
        }
        for (const GeoAttributeValueSummary& values : summary.values) {
            if (values.cls != info.cls) {
                continue;
            }
            std::vector<Entry> entries;
            for (const GeoGroupSummaryEntry& value : values.values) {
                const QString term = QString::fromStdString(geoAttributeValueTerm(values.attribute, value.name));
                if (term.isEmpty()) {
                    continue;
                }
                entries.push_back(Entry { tr("%1  (%2)").arg(term).arg(value.count), term });
            }
            const QString title = QString::fromUtf8("@") + QString::fromStdString(values.attribute);
            addEntries(_content.tagged ? tr("%1 (%2)").arg(title, tr(info.tag)) : title, entries, values.truncated);
        }
    }

    if ((overflow || !filter.isEmpty()) && !actions().contains(_filterAction)) {
        insertAction(actions().isEmpty() ? nullptr : actions().front(), _filterAction);
    }
    if (!listedAny) {
        QString text = tr("No groups");
        if (!filter.isEmpty()) {
            text = anyTruncated ? tr("Nothing matches in the first %1 values; type the value in the field").arg(kGeoGroupSummaryMaxValues) : tr("Nothing matches");
        }
        QAction* none = addAction(text);
        none->setObjectName(QString::fromUtf8("knobGeoGroupUnavailable"));
        none->setEnabled(false);
    }
}

void
GeoGroupMenu::mouseReleaseEvent(QMouseEvent* e)
{
    _triggerModifiers = e->modifiers();
    QMenu::mouseReleaseEvent(e);
    _triggerModifiers = Qt::NoModifier;
}

void
GeoGroupMenu::keyPressEvent(QKeyEvent* e)
{
    _triggerModifiers = e->modifiers();
    QMenu::keyPressEvent(e);
    _triggerModifiers = Qt::NoModifier;
}

void
GeoGroupMenu::onTriggered(QAction* action)
{
    const QString term = action ? action->data().toString() : QString();
    if (term.isEmpty() || !_pick) {
        return;
    }
    const bool append = (_triggerModifiers | QGuiApplication::keyboardModifiers()) & Qt::ControlModifier;
    _pick(term, append);
}

NATRON_NAMESPACE_EXIT
