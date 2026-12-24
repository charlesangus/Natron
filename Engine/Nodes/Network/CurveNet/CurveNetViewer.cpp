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

#include "CurveNetViewer.h"

#include <algorithm>
#include <mutex>
#include <vector>

#include <QCoreApplication>
#include <QObject>
#include <QThread>

#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/NodeGroup.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetPortTypes.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetwork.h"
#include "Engine/ViewerInputLocks.h"

NATRON_NAMESPACE_ENTER

NATRON_NAMESPACE_ANONYMOUS_ENTER

const char* const kViewerPage = "Controls";
const char* const kCurveNetViewerNodeParamHideInputs = "hideInputs";

std::string
lockedInputName(int number)
{
    return "lockedInput" + std::to_string(number);
}

NetworkNodeLayout
viewerLayout()
{
    NetworkNodeLayout layout;

    layout.pluginId = PLUGINID_CURVE_VIEWER;
    layout.label = "Curve Viewer";
    layout.description = "Picks what the Curve Editor shows of the curve network: the curves connected to its "
                         "shown input. Inside the network's node graph or the Curve Editor, the number keys 1 to 9 "
                         "and 0 show inputs 1 to 10, and with a node selected in the node graph they connect it to "
                         "that input first. It passes nothing on: the network's result is still what its Output "
                         "node reads.";
    layout.grouping = "Curves";
    layout.icon = NATRON_IMAGES_PATH "NativeNodes/CurveNetViewer.png";
    layout.targets = { kCurveNetTarget };
    layout.pages = { kViewerPage };
    layout.builderUnique = true;
    layout.searchAliases = { "viewer", "view", "show", "display", "preview" };
    layout.buildEffect = &CurveNetViewer::BuildEffect;

    NetworkAttribute shown;
    shown.name = kCurveNetViewerParamShownInput;
    shown.label = "Shown Input";
    shown.hint = "The input whose curves the Curve Editor shows, from 1 to 10. Input 1 is the first port, "
                 "Input 2 the second, and so on; Show Port adds the hidden ones.";
    shown.page = kViewerPage;
    shown.knob = NetworkKnobKind::Int;
    shown.defaults = { 1. };
    shown.hasMinimum = true;
    shown.minimum = 1.;
    shown.hasDisplayMinimum = true;
    shown.displayMinimum = 1.;
    shown.hasDisplayMaximum = true;
    shown.displayMaximum = CurveNetViewer::kInputCount;
    layout.attributes = { shown };

    for (int number = 1; number <= CurveNetViewer::kInputCount; ++number) {
        NetworkAttribute in;
        in.name = CurveNetViewer::inputPortName(number);
        in.label = "Input " + std::to_string(number);
        in.hint = "Curves the Curve Editor shows while Shown Input is " + std::to_string(number) + ".";
        in.page = kViewerPage;
        in.linkable = true;
        // Port-only attributes are always shown, so only the first one is: the others stay
        // hidden until the user shows them.
        in.portOnly = (number == 1);
        in.port.attribute = in.name;
        in.port.type = kCurveNetPortType;
        in.port.typeClass = PortTypeClass::Curve;
        in.port.page = kViewerPage;
        // The Curve Editor shows a node's curves, so the Output node, which has no output, can be
        // viewed too.
        in.port.wholeNode = true;
        layout.attributes.push_back(in);
    }
    for (int number = 1; number <= CurveNetViewer::kInputCount; ++number) {
        NetworkAttribute lock;
        lock.name = lockedInputName(number);
        lock.label = "Locked Input " + std::to_string(number);
        lock.hint = "The script name of the node input " + std::to_string(number) + " is locked to, empty for none.";
        lock.page = kViewerPage;
        lock.knob = NetworkKnobKind::String;
        layout.attributes.push_back(lock);
    }
    layout.defaultPorts = { CurveNetViewer::inputPortName(1) };

    return layout;
}

NATRON_NAMESPACE_ANONYMOUS_EXIT

EffectInstance*
CurveNetViewer::BuildEffect(NodePtr node)
{
    return new CurveNetViewer(node);
}

CurveNetViewer::CurveNetViewer(NodePtr node)
    : NetworkNode(node)
{
    if (node) {
        QObject::connect(node.get(), &Node::inputChanged, this, [this](int) { notifyNetwork(); });
        // The Node page is made after the plug-in's own knobs, so its Hide Inputs default is set
        // once it exists, before a saved value is read.
        QObject::connect(node.get(), &Node::knobsInitialized, this, [this]() {
            const NodePtr self = getNode();
            const KnobBoolPtr hideInputs = self ? std::dynamic_pointer_cast<KnobBool>(self->getKnobByName(kCurveNetViewerNodeParamHideInputs)) : KnobBoolPtr();
            if (hideInputs) {
                hideInputs->setDefaultValue(true);
            }
        });
    }
}

CurveNetViewer::~CurveNetViewer()
{
    QObject::disconnect(_labelWatch);
}

void
CurveNetViewer::initializeKnobs()
{
    NetworkNode::initializeKnobs();
    for (int number = 1; number <= kInputCount; ++number) {
        if (const KnobIPtr lock = getAttributeKnob(lockedInputName(number))) {
            lock->setSecretByDefault(true);
            lock->setAnimationEnabled(false);
        }
    }
}

std::string
CurveNetViewer::inputPortName(int number)
{
    return "input" + std::to_string(number);
}

int
CurveNetViewer::getShownInput() const
{
    const KnobIntPtr knob = std::dynamic_pointer_cast<KnobInt>(getAttributeKnob(kCurveNetViewerParamShownInput));
    const int number = knob ? knob->getValue() : 1;

    return std::max(1, std::min(kInputCount, number));
}

void
CurveNetViewer::setShownInput(int number)
{
    const KnobIntPtr knob = std::dynamic_pointer_cast<KnobInt>(getAttributeKnob(kCurveNetViewerParamShownInput));
    const int clamped = std::max(1, std::min(kInputCount, number));
    if (knob && (knob->getValue() != clamped)) {
        ignore_result(knob->setValue(clamped));
    }
}

NodePtr
CurveNetViewer::getShownInputNode() const
{
    const NodePtr node = getNode();
    const std::vector<std::string> ports = getPorts();
    const std::vector<std::string>::const_iterator found = std::find(ports.begin(), ports.end(), inputPortName(getShownInput()));

    return (node && (found != ports.end())) ? node->getInput((int)(found - ports.begin())) : NodePtr();
}

int
CurveNetViewer::revealInput(int number)
{
    if ((number < 1) || (number > kInputCount)) {
        return -1;
    }
    const std::string port = inputPortName(number);
    std::vector<std::string> ports = getPorts();
    if (std::find(ports.begin(), ports.end(), port) == ports.end()) {
        if (!showPort(port)) {
            return -1;
        }
        ports = getPorts();
    }
    const std::vector<std::string>::const_iterator found = std::find(ports.begin(), ports.end(), port);

    return (found != ports.end()) ? (int)(found - ports.begin()) : -1;
}

bool
CurveNetViewer::knobChanged(KnobI* k,
                            ValueChangedReasonEnum reason,
                            ViewSpec view,
                            double time,
                            bool originatedFromMainThread)
{
    const bool handled = NetworkNode::knobChanged(k, reason, view, time, originatedFromMainThread);

    if (QThread::currentThread() != qApp->thread()) {
        return handled;
    }
    if ((k == getAttributeKnob(kCurveNetViewerParamShownInput).get()) || (k->getName() == kNetworkNodeParamPorts)) {
        notifyNetwork();
    }

    return handled;
}

int
CurveNetViewer::getLockableInputCount() const
{
    return kInputCount;
}

std::string
CurveNetViewer::getLockedInput(int slot) const
{
    const KnobStringPtr knob = ((slot >= 0) && (slot < kInputCount)) ? std::dynamic_pointer_cast<KnobString>(getAttributeKnob(lockedInputName(slot + 1))) : KnobStringPtr();

    return knob ? knob->getValue() : std::string();
}

void
CurveNetViewer::setLockedInput(int slot,
                               const std::string& nodeName)
{
    const KnobStringPtr knob = ((slot >= 0) && (slot < kInputCount)) ? std::dynamic_pointer_cast<KnobString>(getAttributeKnob(lockedInputName(slot + 1))) : KnobStringPtr();
    if (!knob || (knob->getValue() == nodeName)) {
        return;
    }
    ignore_result(knob->setValue(nodeName));
    refreshLockDecoration();
}

void
CurveNetViewer::refreshLockDecoration()
{
    const NodePtr node = getNode();
    if (!node || (QThread::currentThread() != qApp->thread())) {
        return;
    }
    const NodePtr viewed = getShownInputNode();
    watchViewedLabel(viewed);
    const QString lockLines = viewerLockLines(*this);
    QString lines;
    if (viewed) {
        lines = QString::fromUtf8("Viewing: %1").arg(QString::fromUtf8(viewed->getLabel().c_str()));
    }
    if (!lockLines.isEmpty()) {
        lines += (lines.isEmpty() ? QString() : QString::fromUtf8("\n")) + lockLines;
    }

    const KnobStringPtr label = std::dynamic_pointer_cast<KnobString>(node->getKnobByName(kUserLabelKnobName));
    if (label) {
        const std::string updated = withViewerLabelLines(QString::fromUtf8(label->getValue().c_str()), lines, true).toStdString();
        if (updated != label->getValue()) {
            ignore_result(label->setValue(updated));
        }
    }
    _lockColour.update(*node, !lockLines.isEmpty());
}

bool
CurveNetViewer::getColourToSave(bool* hasColour,
                                double* rgb) const
{
    const NodePtr node = getNode();

    return node && _lockColour.getColourToSave(*node, hasColour, rgb);
}

int
CurveNetViewer::revealLockableInput(int slot)
{
    return revealInput(slot + 1);
}

// A renamed viewed node changes the "Viewing:" line, though nothing of the viewer changes.
void
CurveNetViewer::watchViewedLabel(const NodePtr& viewed)
{
    if (_labelWatched.lock() == viewed) {
        return;
    }
    QObject::disconnect(_labelWatch);
    _labelWatched = viewed;
    if (viewed) {
        _labelWatch = QObject::connect(viewed.get(), &Node::labelChanged, this, [this](QString) { refreshLockDecoration(); });
    }
}

void
CurveNetViewer::notifyNetwork()
{
    refreshLockDecoration();
    const NodePtr node = getNode();
    const NodeCollectionPtr group = node ? node->getGroup() : NodeCollectionPtr();
    if (CurveNetwork* network = dynamic_cast<CurveNetwork*>(group.get())) {
        network->requestEditorNodeRefresh();
    }
}

void
registerCurveNetViewerPlugin()
{
    static std::once_flag once;

    std::call_once(once, []() {
        if (const NetworkNodeLayout* layout = NetworkNode::addLayout(viewerLayout())) {
            (void)NetworkNode::registerPlugin(*layout);
        }
    });
}

NATRON_NAMESPACE_EXIT
