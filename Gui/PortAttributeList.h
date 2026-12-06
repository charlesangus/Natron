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

#ifndef Gui_PortAttributeList_h
#define Gui_PortAttributeList_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <string>
#include <vector>

#include <QtCore/QString>
#include <QtCore/QStringList>
#include <QtWidgets/QFrame>

#include "Engine/EngineFwd.h"
#include "Gui/GuiFwd.h"

class QLabel;
class QLineEdit;
class QTreeWidget;
class QTreeWidgetItem;

NATRON_NAMESPACE_ENTER

/**
 * @brief An attribute of a network node that a pipe can be bound to.
 **/
struct PortAttributeEntry {
    std::string attribute;
    QString label;
    std::string page;
    // Whether the attribute already is a port of the node.
    bool isPort = false;
};

/**
 * @brief The popup a pipe dropped on a port node's body opens: a filter field over the node's
 * attributes the pipe can feed, under a heading per page, ports or not. Clicking an attribute,
 * or pressing Return in the filter field, picks it: the current one, else the first listed. Up
 * and Down move the current one.
 *
 * The popup, its filter field, its list and its message line are named "portAttributeList",
 * "portAttributeFilter", "portAttributeTree" and "portAttributeMessage". In the list, a page
 * heading holds its page in data(0, Qt::UserRole + 1) and an attribute its name in
 * data(0, Qt::UserRole).
 **/
class PortAttributeList
    : public QFrame {
    GCC_DIAG_SUGGEST_OVERRIDE_OFF
    Q_OBJECT
    GCC_DIAG_SUGGEST_OVERRIDE_ON

public:
    /**
     * @brief The attributes of target, a network node, that output of source can feed, grouped
     * by page in the order of the knobs' pages, then in layout order. None when either node is not
     * a network node, source lacks output, or the connection would make a cycle.
     **/
    static std::vector<PortAttributeEntry> compatibleAttributes(const NodePtr& target,
                                                                const NodePtr& source,
                                                                const std::string& output);

    PortAttributeList(const QString& title,
                      const std::vector<PortAttributeEntry>& entries,
                      QWidget* parent = nullptr);

    ~PortAttributeList() override;

    // Shows the popup with its top left corner at globalPos, moved inside the screen.
    void popupAt(const QPoint& globalPos);

    // The attributes the filter leaves, top to bottom.
    Q_INVOKABLE QStringList listedAttributes() const;

    // The pages with an attribute the filter leaves, top to bottom.
    Q_INVOKABLE QStringList listedPages() const;

public Q_SLOTS:
    // Closes and emits attributePicked(); does nothing when attribute is not in the list.
    void pick(const QString& attribute);

    void setFilterText(const QString& text);

Q_SIGNALS:
    void attributePicked(const QString& attribute);

protected:
    bool eventFilter(QObject* watched, QEvent* e) override;

    void keyPressEvent(QKeyEvent* e) override;

private:
    void applyFilter();

    void pickItem(QTreeWidgetItem* item);

    // The attribute items the filter leaves, top to bottom.
    std::vector<QTreeWidgetItem*> listedItems() const;

    QTreeWidgetItem* firstListed() const;

    // Moves the current item step attributes down the list, past the page headings.
    void stepCurrent(int step);

    QLabel* _title;
    QLineEdit* _filter;
    QTreeWidget* _tree;
    QLabel* _message;
    bool _empty;
};

NATRON_NAMESPACE_EXIT

#endif // Gui_PortAttributeList_h
