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

#ifndef Engine_PyNotify_h
#define Engine_PyNotify_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <QString>

NATRON_NAMESPACE_ENTER
NATRON_PYTHON_NAMESPACE_ENTER

/**
 * @brief Posts a notification for App.notify. severity is "info", "warning" or "error". actions is null,
 * None, or a list or tuple of (label, callable) pairs; each becomes a button on the notification that calls
 * its callable with no arguments on the main thread, and an exception it raises is reported as an error
 * notification. On a bad argument a Python exception is set and nothing is posted. The GIL must be held.
 **/
void notifyFromPython(const QString& severity, const QString& title, const QString& message, PyObject* actions);

NATRON_PYTHON_NAMESPACE_EXIT
NATRON_NAMESPACE_EXIT

#endif // Engine_PyNotify_h
