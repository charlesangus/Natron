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

#ifndef Gui_KernelFindBar_h
#define Gui_KernelFindBar_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <QPointer>
#include <QWidget>

#include "Gui/GuiFwd.h"

class QLabel;
class QLineEdit;
class QPushButton;
class QToolButton;

NATRON_NAMESPACE_ENTER

class KernelCodeEdit;

/**
 * @brief The slim find and replace bar under a KernelCodeEdit. It stays hidden until the editor
 * asks for it with Ctrl+F, Ctrl+H or a find-next key, and marks matches in the editor only while
 * it is shown.
 **/
class KernelFindBar
    : public QWidget {
    GCC_DIAG_SUGGEST_OVERRIDE_OFF
    Q_OBJECT
    GCC_DIAG_SUGGEST_OVERRIDE_ON

public:
    KernelFindBar(KernelCodeEdit* editor,
                  QWidget* parent = 0);

    virtual ~KernelFindBar();

    /**
     * @brief Shows the bar with the find field focused, and the replace row when asked.
     **/
    void openBar(bool withReplace);

    /**
     * @brief Selects the next (or previous) match, showing the bar again with its last search when
     * it is hidden, or opening it for a new search when there is none.
     **/
    void findStep(bool forward);

protected:
    virtual void showEvent(QShowEvent* e) OVERRIDE FINAL;
    virtual void hideEvent(QHideEvent* e) OVERRIDE FINAL;
    virtual bool eventFilter(QObject* watched,
                             QEvent* e) OVERRIDE FINAL;

private:
    void closeBar();
    void applyPattern();
    void updateCount();
    void setReplaceVisible(bool visible);

    /** @brief Replaces the selected match, or every match, and commits the edit to the knob. */
    void replace(bool all);

private:
    QPointer<KernelCodeEdit> _editor;
    QLineEdit* _find;
    QLineEdit* _replace;
    QToolButton* _case;
    QLabel* _count;
    QWidget* _replaceRow;
};

NATRON_NAMESPACE_EXIT

#endif // Gui_KernelFindBar_h
