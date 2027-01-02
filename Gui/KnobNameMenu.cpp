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

#include "KnobNameMenu.h"

#include <QCoreApplication>
#include <QLineEdit>
#include <QWidgetAction>

NATRON_NAMESPACE_ENTER

namespace {

QString
tr(const char* text)
{
    return QCoreApplication::translate("KnobNameMenu", text);
}

} // namespace

KnobNameMenu::KnobNameMenu(QWidget* parent)
    : QMenu(parent)
    , _listing(false)
    , _filterAction(new QWidgetAction(this))
    , _filter(new QLineEdit(this))
{
    setObjectName(QString::fromUtf8("knobNameMenuPopup"));
    setToolTipsVisible(true);
    _filter->setObjectName(QString::fromUtf8("knobNameMenuFilter"));
    _filter->setPlaceholderText(tr("Type to filter"));
    _filter->setClearButtonEnabled(true);
    _filterAction->setDefaultWidget(_filter);
    addAction(_filterAction);
    QObject::connect(_filter, &QLineEdit::textChanged, this, [this]() { rebuild(); });
    QObject::connect(this, &QMenu::triggered, this, [this](QAction* action) { onTriggered(action); });
}

void
KnobNameMenu::setPickFunction(const PickFunction& pick)
{
    _pick = pick;
}

void
KnobNameMenu::setListing()
{
    _entries.clear();
    _unavailable.clear();
    _listing = true;
    _filter->blockSignals(true);
    _filter->clear();
    _filter->blockSignals(false);
    rebuild();
}

void
KnobNameMenu::setEntries(const std::vector<KnobString::NameMenuEntry>& entries,
                         const QString& unavailable)
{
    _entries = entries;
    _unavailable = unavailable;
    _listing = false;
    rebuild();
}

void
KnobNameMenu::rebuild()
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
    QString none;
    if (_listing) {
        none = tr("Listing...");
    } else if (_entries.empty()) {
        none = _unavailable.isEmpty() ? tr("Nothing to list") : _unavailable;
    } else {
        const QString filter = _filter->text().trimmed();
        bool listedAny = false;
        for (const KnobString::NameMenuEntry& entry : _entries) {
            const QString name = QString::fromStdString(entry.name);
            if (!filter.isEmpty() && !name.contains(filter, Qt::CaseInsensitive)) {
                continue;
            }
            const QString note = QString::fromStdString(entry.note);
            QAction* action = addAction(note.isEmpty() ? name : tr("%1  (%2)").arg(name, note));
            action->setObjectName(QString::fromUtf8("knobNameMenuEntry"));
            action->setData(name);
            action->setToolTip(tr("Replaces the field with %1.").arg(name));
            listedAny = true;
        }
        if (!listedAny) {
            none = tr("Nothing matches; any name can still be typed in the field");
        }
    }
    if (!none.isEmpty()) {
        QAction* action = addAction(none);
        action->setObjectName(QString::fromUtf8("knobNameMenuUnavailable"));
        action->setEnabled(false);
    }
}

void
KnobNameMenu::onTriggered(QAction* action)
{
    const QString name = action ? action->data().toString() : QString();
    if (name.isEmpty() || !_pick) {
        return;
    }
    _pick(name);
}

NATRON_NAMESPACE_EXIT
