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

#include "PyCurveNet.h"

#include <vector>

#include "Engine/AppInstance.h"
#include "Engine/AppManager.h"
#include "Engine/EffectInstance.h"
#include "Engine/Knob.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/NodeGroup.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetCookable.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetKnobPaths.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetNode.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetReadPins.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetwork.h"
#include "Engine/Project.h"
#include "Engine/PyRFV.h"
#include "Engine/TimeLine.h"

NATRON_NAMESPACE_ENTER

namespace PyCurveNet {

const char* const kMainGlobalName = "NatronEngine_curveNet";

namespace {

    const char* const kProjectPrefix = "app.";

    NodePtr
    readerNode(const KnobI* reader)
    {
        const EffectInstance* const effect = reader ? dynamic_cast<const EffectInstance*>(reader->getHolder()) : nullptr;

        return effect ? effect->getNode() : NodePtr();
    }

    AppInstancePtr
    appOf(const KnobI* reader)
    {
        KnobHolder* const holder = reader ? reader->getHolder() : nullptr;
        const AppInstancePtr app = holder ? holder->getApp() : AppInstancePtr();

        return app ? app : appPTR->getTopLevelInstance();
    }

    std::vector<std::string>
    split(const std::string& path)
    {
        std::vector<std::string> parts;
        std::size_t begin = 0;
        for (;;) {
            const std::size_t end = path.find('/', begin);
            parts.push_back(path.substr(begin, (end == std::string::npos) ? std::string::npos : end - begin));
            if (end == std::string::npos) {
                return parts;
            }
            begin = end + 1;
        }
    }

    // What the node gives before its first cook.
    double
    defaultValueOf(const NodePtr& node)
    {
        const KnobIPtr knob = node->getKnobByName(kCurveNetNodeParamDefaultValue);
        KnobDouble* const value = dynamic_cast<KnobDouble*>(knob.get());
        if (!value) {
            return 0.;
        }
        // The expression reads the curve, not this knob: a recorder of its own takes the read.
        ExpressionReadRecorder discarded(nullptr, -1, ViewIdx(0));

        return value->getValue();
    }

    PyObject*
    curveNetCall(PyObject* /*self*/,
                 PyObject* args,
                 PyObject* kwargs)
    {
        static const char* keywords[] = { "path", "frame", nullptr };
        const char* pathText = nullptr;
        PyObject* frameObject = Py_None;
        if (!PyArg_ParseTupleAndKeywords(args, kwargs, "s|O:curveNet", const_cast<char**>(keywords), &pathText, &frameObject)) {
            return nullptr;
        }

        const KnobI* knob = nullptr;
        bool hasTime = false;
        double time = 0.;
        ViewIdx view(0);
        const bool inExpression = PyRFV::getEvaluatingExpression(&knob, &hasTime, &time, &view);
        if (!inExpression || !hasTime) {
            if (knob) {
                time = knob->getCurrentTime();
            } else {
                const AppInstancePtr app = appOf(nullptr);
                const TimeLinePtr timeline = app ? app->getTimeLine() : TimeLinePtr();
                time = timeline ? (double)timeline->currentFrame() : 0.;
            }
        }
        double frame = time;
        if (frameObject != Py_None) {
            frame = PyFloat_AsDouble(frameObject);
            if ((frame == -1.) && PyErr_Occurred()) {
                return nullptr;
            }
        }

        const std::string path(pathText);
        Location location;
        std::string error;
        switch (resolve(knob, path, &location, &error)) {
        case ResolveResult::eResolved:
            break;
        case ResolveResult::eMalformed:
            PyErr_SetString(PyExc_ValueError, error.c_str());

            return nullptr;
        case ResolveResult::eMissing:
            PyErr_SetString(PyExc_NameError, error.c_str());

            return nullptr;
        }
        ExpressionReadRecorder::recordCurveRead(location.node);

        const AppInstancePtr app = location.node->getApp();
        CurveNetReadPins* const pins = app ? app->getCurveNetReadPins() : nullptr;
        // The pin, not the node's current hash, is what the reading knob's hash folds: waiting for
        // a newer set would cache its values under the hash of the pinned one.
        CurveNetReadPins::PinConstPtr pin = pins ? pins->pin(location.node) : CurveNetReadPins::PinConstPtr();
        if (pin && !pin->set) {
            if (const CurveNetReadPins::PinConstPtr waited = pins->pinForRender(location.node)) {
                pin = waited;
            }
        }
        if (!pin || !pin->set) {
            return PyFloat_FromDouble(defaultValueOf(location.node));
        }
        const CurveNetSampleSet::SampledCurve* const curve = pin->set->find(location.curve);
        if (!curve) {
            const std::string missing = "curveNet(): " + path.substr(0, path.rfind('/')) + " has no curve named " + location.curve;
            PyErr_SetString(PyExc_NameError, missing.c_str());

            return nullptr;
        }

        return PyFloat_FromDouble(curve->sample(frame));
    } // curveNetCall

    PyMethodDef curveNetDefinition = {
        "curveNet",
        (PyCFunction)(void (*)(void))&curveNetCall,
        METH_VARARGS | METH_KEYWORDS,
        "curveNet(path, frame=None): the value at frame, by default the time evaluated at, of the "
        "curve \"<network>/<node>/<curve>\", or \"<network>/<curve>\" of the network's Output node. "
        "Before the node's first cook it is the node's Default Value.",
    };
} // anonymous namespace

ResolveResult
resolve(const KnobI* reader,
        const std::string& path,
        Location* location,
        std::string* error)
{
    const std::vector<std::string> parts = split(path);
    bool malformed = (parts.size() < 2) || (parts.size() > 3);
    for (const std::string& part : parts) {
        malformed = malformed || part.empty();
    }
    if (malformed) {
        *error = "curveNet() takes \"<network>/<node>/<curve>\" or \"<network>/<curve>\", not \"" + path + "\"";

        return ResolveResult::eMalformed;
    }

    std::string networkPath = parts[0];
    const bool projectOnly = networkPath.compare(0, std::char_traits<char>::length(kProjectPrefix), kProjectPrefix) == 0;
    if (projectOnly) {
        networkPath.erase(0, std::char_traits<char>::length(kProjectPrefix));
    }
    const NodePtr reading = readerNode(reader);
    NodePtr network;
    if (reading) {
        network = CurveNetKnobPaths::findNode(reading, networkPath, projectOnly);
    } else if (const AppInstancePtr app = appOf(reader)) {
        const ProjectPtr project = app->getProject();
        network = project ? project->getNodeByFullySpecifiedName(networkPath) : NodePtr();
    }
    CurveNetwork* const isNetwork = network ? dynamic_cast<CurveNetwork*>(network->getEffectInstance().get()) : nullptr;
    if (!isNetwork || !network->isActivated()) {
        *error = "curveNet(): there is no curve network named " + parts[0];

        return ResolveResult::eMissing;
    }

    NodePtr node;
    if (parts.size() == 3) {
        node = isNetwork->getNodeByFullySpecifiedName(parts[1]);
        const EffectInstancePtr effect = node ? node->getEffectInstance() : EffectInstancePtr();
        if (!dynamic_cast<CurveNetCookable*>(effect.get()) || !node->isActivated()) {
            *error = "curveNet(): " + parts[0] + " has no curve node named " + parts[1];

            return ResolveResult::eMissing;
        }
    } else {
        node = isNetwork->getResultNode();
        if (!node || !node->isActivated()) {
            *error = "curveNet(): " + parts[0] + " has no Output node";

            return ResolveResult::eMissing;
        }
    }

    location->network = network;
    location->node = node;
    location->curve = parts.back();

    return ResolveResult::eResolved;
} // resolve

void
ensureDeclared()
{
    PyObject* const mainModule = NATRON_PYTHON_NAMESPACE::getMainModule();
    if (!mainModule || PyObject_HasAttrString(mainModule, kMainGlobalName)) {
        return;
    }
    PyObject* const function = PyCFunction_NewEx(&curveNetDefinition, nullptr, nullptr);
    if (!function) {
        PyErr_Print();

        return;
    }
    PyObject_SetAttrString(mainModule, kMainGlobalName, function);
    Py_DECREF(function);
}

} // namespace PyCurveNet

NATRON_NAMESPACE_EXIT
