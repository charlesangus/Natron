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

#include "PyNotify.h"

#include <memory>
#include <stdexcept>
#include <string>
#include <vector>

#include "Engine/AppManager.h"
#include "Engine/NotificationCenter.h"

#include "Global/PythonUtils.h"

NATRON_NAMESPACE_ENTER
NATRON_PYTHON_NAMESPACE_ENTER

namespace {

// The text of the pending Python exception, which is cleared. The GIL must be held.
std::string
takePythonError()
{
    PyObject* type = nullptr;
    PyObject* value = nullptr;
    PyObject* traceback = nullptr;

    PyErr_Fetch(&type, &value, &traceback);
    std::string text;
    if (value) {
        PyObject* str = PyObject_Str(value);
        if (str) {
            text = PyStringToStdString(str);
            Py_DECREF(str);
        } else {
            PyErr_Clear();
        }
    }
    if (text.empty() && type && PyType_Check(type)) {
        PyObject* name = PyObject_GetAttrString(type, "__name__");
        if (name) {
            text = PyStringToStdString(name);
            Py_DECREF(name);
        } else {
            PyErr_Clear();
        }
    }
    Py_XDECREF(type);
    Py_XDECREF(value);
    Py_XDECREF(traceback);

    return text;
}

// A notification may outlive the interpreter, so the reference is only released while Python runs.
std::shared_ptr<PyObject>
holdPythonObject(PyObject* object)
{
    Py_INCREF(object);

    return std::shared_ptr<PyObject>(object, [](PyObject* o) {
        if (!Py_IsInitialized()) {
            return;
        }
        PythonGILLocker pgl;
        Py_DECREF(o);
    });
}

bool
parseActions(PyObject* actions,
             std::vector<NotificationAction>* parsed)
{
    if (!actions || (actions == Py_None)) {
        return true;
    }
    if (!PyList_Check(actions) && !PyTuple_Check(actions)) {
        PyErr_SetString(PyExc_TypeError, "App.notify: actions must be a list of (label, callable) tuples.");

        return false;
    }
    const Py_ssize_t size = PySequence_Size(actions);
    for (Py_ssize_t i = 0; i < size; ++i) {
        PyObject* item = PySequence_GetItem(actions, i);
        const bool isPair = item && (PyTuple_Check(item) || PyList_Check(item)) && (PySequence_Size(item) == 2);
        PyObject* label = isPair ? PySequence_GetItem(item, 0) : nullptr;
        PyObject* callable = isPair ? PySequence_GetItem(item, 1) : nullptr;
        const bool valid = label && callable && PyUnicode_Check(label) && PyCallable_Check(callable);
        if (valid) {
            NotificationAction action;
            action.label = QString::fromStdString(PyStringToStdString(label));
            std::shared_ptr<PyObject> held = holdPythonObject(callable);
            action.callback = [held]() {
                bool failed = false;
                std::string error;
                {
                    PythonGILLocker pgl;
                    PyObject* result = PyObject_CallObject(held.get(), nullptr);
                    if (result) {
                        Py_DECREF(result);
                    } else {
                        failed = true;
                        error = takePythonError();
                    }
                }
                if (failed) {
                    throw std::runtime_error(error.empty() ? std::string("Python exception") : error);
                }
            };
            parsed->push_back(action);
        }
        Py_XDECREF(label);
        Py_XDECREF(callable);
        Py_XDECREF(item);
        if (!valid) {
            PyErr_SetString(PyExc_TypeError, "App.notify: each action must be a (label, callable) tuple with a str label.");

            return false;
        }
    }

    return true;
}

} // anon namespace

void
notifyFromPython(const QString& severity,
                 const QString& title,
                 const QString& message,
                 PyObject* actions)
{
    if ((severity != QLatin1String("info")) && (severity != QLatin1String("warning")) && (severity != QLatin1String("error"))) {
        PyErr_SetString(PyExc_ValueError, "App.notify: severity must be \"info\", \"warning\" or \"error\".");

        return;
    }
    std::vector<NotificationAction> parsed;
    if (!parseActions(actions, &parsed)) {
        return;
    }
    const std::string titleStr = title.toStdString();
    const std::string messageStr = message.toStdString();
    if (severity == QLatin1String("info")) {
        Notifications::info(titleStr, messageStr, parsed);
    } else if (severity == QLatin1String("warning")) {
        Notifications::warning(titleStr, messageStr, parsed);
    } else {
        Notifications::error(titleStr, messageStr, parsed);
    }
}

NATRON_PYTHON_NAMESPACE_EXIT
NATRON_NAMESPACE_EXIT
