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

#ifndef NATRON_GUI_CLICKABLELABEL_H
#define NATRON_GUI_CLICKABLELABEL_H

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

CLANG_DIAG_OFF(deprecated)
CLANG_DIAG_OFF(uninitialized)
#include <QEnterEvent>
#include <QObject>
#include <QPoint>
CLANG_DIAG_ON(deprecated)
CLANG_DIAG_ON(uninitialized)

#include "Global/QtCompat.h"
#include "Gui/Label.h"
#include "Gui/GuiFwd.h"

NATRON_NAMESPACE_ENTER

class ClickableLabel
    : public Label
{
GCC_DIAG_SUGGEST_OVERRIDE_OFF
    Q_OBJECT
GCC_DIAG_SUGGEST_OVERRIDE_ON
    // properties
    Q_PROPERTY(bool dirty READ getDirty WRITE setDirty)
    Q_PROPERTY(int animation READ getAnimation WRITE setAnimation)
    Q_PROPERTY(bool readOnly READ isReadOnly WRITE setReadOnly)
    Q_PROPERTY(bool sunkenStyle READ isSunken WRITE setSunken)
    Q_PROPERTY(bool linked READ isLinked WRITE setLinked)
    Q_PROPERTY(bool editModeSelected READ isEditModeSelected WRITE setEditModeSelected)

public:

    ClickableLabel(const QPixmap &icon,
                   QWidget *parent);


    ClickableLabel(const QString &text,
                   QWidget *parent);

    virtual ~ClickableLabel() OVERRIDE
    {
    }

    void setClicked(bool b)
    {
        _toggled = b;
    }

    void setDirty(bool b);

    bool getDirty() const
    {
        return _dirty;
    }

    ///Updates the text as setText does but also keeps the current color info
    void setText_overload(const QString & str);

    int getAnimation() const
    {
        return _animation;
    }

    void setAnimation(int i);

    bool isReadOnly() const
    {
        return _readOnly;
    }

    void setReadOnly(bool readOnly);

    bool isSunken() const
    {
        return _sunkenStyle;
    }

    void setSunken(bool s);

    /**
     * @brief Whether the label names a parameter that is linked: the stylesheet gives it the link colour.
     **/
    bool isLinked() const
    {
        return _linked;
    }

    void setLinked(bool linked);

    void setBold(bool b);

    virtual bool canAlter() const OVERRIDE FINAL;

    /**
     * @brief Whether the label names the knob Edit Mode is aimed at: the stylesheet highlights it.
     **/
    bool isEditModeSelected() const
    {
        return _editModeSelected;
    }

    void setEditModeSelected(bool selected);

Q_SIGNALS:
    void clicked(bool);

protected:

    virtual void mousePressEvent(QMouseEvent* e) OVERRIDE;

    void toggleAndEmitClicked();

private:

    virtual void changeEvent(QEvent* e) OVERRIDE FINAL;

private:
    bool _toggled;
    bool _bold;
    bool _dirty;
    bool _readOnly;
    int _animation;
    bool _sunkenStyle;
    bool _linked;
    bool _editModeSelected;
};

/**
 * @brief A knob's label. Unlike ClickableLabel it clicks on a left release that no drag began, so
 * that a drag starting on it never acts as a click.
 **/
class KnobClickableLabel
    : public ClickableLabel
{
    GCC_DIAG_SUGGEST_OVERRIDE_OFF
    Q_OBJECT
    GCC_DIAG_SUGGEST_OVERRIDE_ON

public:

    KnobClickableLabel(const QPixmap& icon,
                       const KnobGuiPtr& knob,
                       QWidget* parent = 0);

    KnobClickableLabel(const QString& text,
                       const KnobGuiPtr& knob,
                       QWidget* parent = 0);

    virtual ~KnobClickableLabel();

    KnobGuiPtr getKnobGui() const;

    /**
     * @brief Whether the clicked() being emitted ends a double-click: the release of its second
     * press.
     **/
    bool isFinishingDoubleClick() const
    {
        return _doubleClickArmed;
    }

Q_SIGNALS:
    void doubleClicked();

private:

    virtual void enterEvent(QEnterEvent* e) OVERRIDE FINAL;
    virtual void leaveEvent(QEvent* e) OVERRIDE FINAL;
    virtual void keyPressEvent(QKeyEvent* e) OVERRIDE FINAL;
    virtual void keyReleaseEvent(QKeyEvent* e) OVERRIDE FINAL;
    virtual void mousePressEvent(QMouseEvent* e) OVERRIDE FINAL;
    virtual void mouseMoveEvent(QMouseEvent* e) OVERRIDE FINAL;
    virtual void mouseReleaseEvent(QMouseEvent* e) OVERRIDE FINAL;
    virtual void mouseDoubleClickEvent(QMouseEvent* e) OVERRIDE FINAL;
    virtual void dragEnterEvent(QDragEnterEvent* e) OVERRIDE FINAL;
    virtual void dragMoveEvent(QDragMoveEvent* e) OVERRIDE FINAL;
    virtual void dropEvent(QDropEvent* e) OVERRIDE FINAL;
    virtual void focusInEvent(QFocusEvent* e) OVERRIDE FINAL;
    virtual void focusOutEvent(QFocusEvent* e) OVERRIDE FINAL;
    void armClick(QMouseEvent* e);

    KnobWidgetDnDPtr _dnd;
    KnobGuiWPtr _knob;
    QPoint _pressPos;
    bool _clickArmed;
    bool _doubleClickArmed;
};

NATRON_NAMESPACE_EXIT

#endif // NATRON_GUI_CLICKABLELABEL_H
