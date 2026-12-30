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

#ifndef Gui_KernelCodeWindow_h
#define Gui_KernelCodeWindow_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <QPointer>
#include <QWidget>

#include "Engine/EngineFwd.h"
#include "Gui/GuiFwd.h"

NATRON_NAMESPACE_ENTER

class KernelCodeEdit;
class KernelCodeStatusLine;

/**
 * @brief The floating window that edits a kernel-code knob next to its inline editor. It holds a
 * second KernelCodeEdit on the same knob; the knob widget keeps the two texts equal and commits.
 *
 * The window closes, committing a pending edit, when the watched panel is hidden. Its size and
 * position are remembered in the user settings.
 **/
class KernelCodeWindow
    : public QWidget {
    GCC_DIAG_SUGGEST_OVERRIDE_OFF
    Q_OBJECT
    GCC_DIAG_SUGGEST_OVERRIDE_ON

public:
    KernelCodeWindow(const KnobGuiPtr& knob,
                     QWidget* watchedPanel,
                     QWidget* parent = 0);

    virtual ~KernelCodeWindow();

    KernelCodeEdit* editor() const
    {
        return _editor;
    }

protected:
    virtual void closeEvent(QCloseEvent* e) OVERRIDE FINAL;
    virtual bool eventFilter(QObject* watched,
                             QEvent* e) OVERRIDE FINAL;

private:
    KernelCodeEdit* _editor;
    KernelCodeStatusLine* _status;
    QPointer<QWidget> _watchedPanel;
};

NATRON_NAMESPACE_EXIT

#endif // Gui_KernelCodeWindow_h
