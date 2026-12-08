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

#include "Menu.h"

#include <stdexcept>

#include "Gui/GuiApplicationManager.h"
CLANG_DIAG_OFF(deprecated)
CLANG_DIAG_OFF(uninitialized)
#include <QAction>
#include <QActionEvent>
#include <QApplication>
#include <QToolTip>
GCC_DIAG_UNUSED_PRIVATE_FIELD_OFF
// /opt/local/include/QtGui/qmime.h:119:10: warning: private field 'type' is not used [-Wunused-private-field]
#include <QHelpEvent>
GCC_DIAG_UNUSED_PRIVATE_FIELD_ON
CLANG_DIAG_ON(deprecated)
CLANG_DIAG_ON(uninitialized)

NATRON_NAMESPACE_ENTER
Menu::Menu(const QString &title,
           QWidget *parent)
    : QMenu(title, parent)
{
    setFont( QApplication::font() ); // necessary, or the labels will get the default font size
}

Menu::Menu(QWidget* parent)
    : QMenu(parent)
{
    setFont( QApplication::font() ); // necessary, or the labels will get the default font size
}

MenuWithToolTips::MenuWithToolTips(QWidget* parent)
    : Menu(parent)
{
}

bool
MenuWithToolTips::event (QEvent* e)
{
    if (e->type() == QEvent::ToolTip) {
        const QHelpEvent* helpEvent = dynamic_cast<QHelpEvent*>(e);
        assert(helpEvent);

        QAction* action = activeAction();
        if (!helpEvent || !action) {
            return false;
        }
        if ( action->text() != action->toolTip() ) {
            QToolTip::showText( helpEvent->globalPos(), action->toolTip() );
        }
    } else {
        QToolTip::hideText();
    }

    return QMenu::event(e);
}

NATRON_NAMESPACE_ANONYMOUS_ENTER

const char* const kMenuPropFlowsIntoColumns = "natronFlowsIntoColumns";

class ColumnFlowFilter
    : public QObject {
public:
    explicit ColumnFlowFilter(QObject* parent)
        : QObject(parent)
    {
    }

    virtual bool eventFilter(QObject* watched,
                             QEvent* e) OVERRIDE FINAL
    {
        if (e->type() == QEvent::ActionAdded) {
            QAction* action = static_cast<QActionEvent*>(e)->action();
            if (action) {
                flowMenuIntoColumns(action->menu());
            }
        }

        return QObject::eventFilter(watched, e);
    }
};

NATRON_NAMESPACE_ANONYMOUS_EXIT

void
flowMenuIntoColumns(QMenu* menu)
{
    if (!menu || menu->property(kMenuPropFlowsIntoColumns).toBool()) {
        return;
    }
    menu->setProperty(kMenuPropFlowsIntoColumns, true);
    // QMenu starts a new column only when its style says it may not scroll, and the application
    // style sheet's menu-scrollable rule overrides a proxy style's answer. A widget style sheet
    // outranks the application's while its other menu rules, hence the theme, stay in effect.
    menu->setStyleSheet(QString::fromUtf8("QMenu { menu-scrollable: 0; }"));
    // Submenus parented elsewhere do not inherit the widget style sheet, so each one gets its own.
    menu->installEventFilter(new ColumnFlowFilter(menu));
    const QList<QAction*> actions = menu->actions();
    for (QAction* action : actions) {
        flowMenuIntoColumns(action->menu());
    }
}

NATRON_NAMESPACE_EXIT
