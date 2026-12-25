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

#ifndef Gui_OverflowBar_h
#define Gui_OverflowBar_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <vector>

#include <QtCore/QPointer>
#include <QtCore/QSize>
#include <QtWidgets/QWidget>

#include "Gui/GuiFwd.h"

class QAction;
class QFrame;
class QMenu;
class QToolButton;
class QWidgetAction;

NATRON_NAMESPACE_ENTER

/**
 * @brief A vertical or horizontal bar of buttons, separators, stretches and widgets, laid out in
 * the order they were added. When they do not fit, the trailing entries are hidden and a "»"
 * button (named "overflowButton") at the end of the bar opens a menu (named "overflowMenu")
 * listing them in the same order: actions directly, buttons with a menu as submenus, widgets
 * through their QWidgetAction stand-in. A widget without a stand-in cannot move to the menu, so
 * it stays in place and clips, and only the entries after it fold.
 *
 * A button added from a QAction drives that action, as does its entry in the menu, so a checkable
 * action shows the same checked state in both. Buttons are sized like the viewer bars' icon
 * buttons. minimumSizeHint() is one button plus the "»" button along the bar, so the bar never
 * keeps its pane from shrinking; sizeHint() is what every entry needs.
 *
 * The bar lays out its children itself; it has no QLayout. Its contents margins pad the entries.
 **/
class OverflowBar : public QWidget {
    Q_OBJECT

public:
    explicit OverflowBar(Qt::Orientation orientation, QWidget* parent = 0);
    virtual ~OverflowBar() OVERRIDE;

    Qt::Orientation orientation() const;

    // The gap between consecutive entries along the bar, in pixels; 0 by default.
    void setSpacing(int spacing);
    int spacing() const;

    /**
     * @brief Appends a tool button showing action (its default action), sized like the viewer
     * bars' icon buttons, and returns it. If the action has a menu the button pops it up and the
     * overflow menu shows it as a submenu.
     **/
    QToolButton* addActionButton(QAction* action);

    /**
     * @brief Appends a button made elsewhere (SceneBar::makeIconButton, for instance). In the
     * overflow menu it is its default action if it has one, else a submenu if it has a menu, else
     * an entry that clicks it and mirrors its checked and enabled state. An icon-only button's
     * entry is named by the text before the first ':' of its tooltip.
     *
     * A button with a default action leaves the bar while that action is hidden. The bar shows and
     * hides every other button itself, so callers must not hide one: the next layout shows it again.
     **/
    void addButton(QToolButton* button);

    QFrame* addSeparator();

    // Appends a gap that takes the space the entries leave over; stretches share it equally.
    void addStretch();

    /**
     * @brief Appends widget, at its size hint along the bar, centred across it. standIn is what the
     * overflow menu shows while the widget is folded; it must not use widget itself as its
     * default widget, since the menu would take the widget from the bar. Hiding the stand-in
     * takes the widget off the bar, as hiding an action does its button.
     **/
    void addWidget(QWidget* widget, QWidgetAction* standIn = 0);

    QToolButton* buttonForAction(const QAction* action) const;

    QToolButton* overflowButton() const;
    QMenu* overflowMenu() const;

    // How many entries the menu lists, separators excluded; 0 when everything fits.
    int hiddenEntryCount() const;

    virtual QSize sizeHint() const OVERRIDE FINAL;
    virtual QSize minimumSizeHint() const OVERRIDE FINAL;

protected:
    virtual void resizeEvent(QResizeEvent* e) OVERRIDE FINAL;
    virtual bool event(QEvent* e) OVERRIDE FINAL;

private:
    enum EntryKindEnum {
        eEntryKindButton,
        eEntryKindSeparator,
        eEntryKindStretch,
        eEntryKindWidget
    };

    struct Entry {
        EntryKindEnum kind;
        QPointer<QWidget> widget;
        // The button's action, or the widget's stand-in.
        QPointer<QAction> action;
        // A widget without a stand-in: it cannot move to the menu.
        bool fixedInPlace;
        // The action's visibility as last seen, so that only a change of it relays the bar out.
        bool visible;

        Entry()
            : kind(eEntryKindStretch)
            , widget()
            , action()
            , fixedInPlace(false)
            , visible(true)
        {
        }
    };

    void appendEntry(const Entry& entry);
    void watchVisibility(QAction* action);
    bool isPresent(const Entry& entry) const;
    int lengthOf(const Entry& entry) const;
    int thicknessOf(const Entry& entry) const;
    int buttonLength() const;
    int contentLength() const;
    int contentThickness() const;
    void relayout();
    void rebuildMenu();
    void place(QWidget* widget, int along, int length, int across, int thickness, int barThickness);
    QSize oriented(int along, int across) const;

    Qt::Orientation _orientation;
    int _spacing;
    std::vector<Entry> _entries;
    QToolButton* _overflowButton;
    QMenu* _overflowMenu;
    std::vector<int> _hidden;
    bool _relayingOut;
};

/**
 * @brief A row that clips its content instead of squeezing it. The content (content(), given its
 * own layout by the caller) is laid out at least at its minimum size and cut off at the row's edge,
 * so the row's minimum width is 0 while its height and preferred size are the content's.
 **/
class ClippingRow : public QWidget {
public:
    explicit ClippingRow(QWidget* parent = 0);
    virtual ~ClippingRow() OVERRIDE;

    QWidget* content() const;

    virtual QSize sizeHint() const OVERRIDE FINAL;
    virtual QSize minimumSizeHint() const OVERRIDE FINAL;

protected:
    virtual void resizeEvent(QResizeEvent* e) OVERRIDE FINAL;
    virtual bool event(QEvent* e) OVERRIDE FINAL;

private:
    void placeContent();

    QWidget* _content;
};

/**
 * @brief Fills panel with a frameless, resizable scroll area and returns the widget the panel's
 * content goes in, to be given its own layout by the caller. While the panel is at least as large
 * as the content's minimum, the content fills it as it would without the scroll area; below that
 * the content scrolls, so the panel's minimum size is the scroll area's. The scroll area leaves
 * key presses to the panel, so shortcuts the panel handles still reach it.
 **/
QWidget* makeScrollingPanelBody(QWidget* panel);

NATRON_NAMESPACE_EXIT

#endif // Gui_OverflowBar_h
