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

#include "Gui/SceneRenderRegionEdit.h"

#include <algorithm>
#include <set>
#include <vector>

#include <QtCore/QCoreApplication>

#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Scene/SceneNodeKnobs.h"
#include "Engine/Nodes/Scene/ScenePathMapping.h"
#include "Engine/Nodes/Scene/USDRenderSettings.h"
#include "Gui/SceneTransformTarget.h"

NATRON_NAMESPACE_ENTER

namespace SceneRenderRegionEdit {
namespace {
    QString
    tr(const char* text)
    {
        return QCoreApplication::translate("SceneRenderRegionEdit", text);
    }

    std::string
    primPathOf(const NodePtr& node)
    {
        KnobStringPtr knob = std::dynamic_pointer_cast<KnobString>(node->getKnobByName(kSceneParamPrimPath));

        return knob ? knob->getValue() : std::string();
    }

    bool
    isSettingsNode(const NodePtr& node)
    {
        return node->getPluginID() == PLUGINID_NATRON_USDRENDERSETTINGS;
    }

    // An empty primPath matches any USDRenderSettings node.
    NodePtr
    findUpstream(const NodePtr& node,
                 const std::string& primPath,
                 std::set<Node*>* visited)
    {
        if (!node || !visited->insert(node.get()).second) {
            return NodePtr();
        }
        const ScenePathMapping* mapping = nullptr;
        const int inputs = node->getNInputs();
        if (!node->isNodeDisabled()) {
            if (isSettingsNode(node) && (primPath.empty() || (primPathOf(node) == primPath))) {
                return node;
            }
            mapping = dynamic_cast<const ScenePathMapping*>(node->getEffectInstance().get());
        }
        for (int i = 0; i < inputs; ++i) {
            std::string inputPath = primPath;
            if (mapping && primPath.empty()) {
                if (!mapping->contributesFromInput(i)) {
                    continue;
                }
            } else if (mapping) {
                inputPath = mapping->mapToInputPath(i, primPath);
                if (inputPath.empty()) {
                    continue;
                }
            }
            NodePtr found = findUpstream(node->getInput(i), inputPath, visited);
            if (found) {
                return found;
            }
        }

        return NodePtr();
    }

    KnobDoublePtr
    dataWindowKnob(const NodePtr& node)
    {
        if (!node || !isSettingsNode(node)) {
            return KnobDoublePtr();
        }
        KnobDoublePtr knob = std::dynamic_pointer_cast<KnobDouble>(node->getKnobByName(kUSDRenderSettingsParamDataWindow));

        return (knob && (knob->getDimension() == 4)) ? knob : KnobDoublePtr();
    }
} // anon namespace

StateEnum
state(const Inputs& inputs)
{
    if (!inputs.enabled) {
        return eStateHidden;
    }
    if (!inputs.hasActivePrim) {
        return inputs.hasSettingsNodeUpstream ? eStateNoActiveSettings : eStateNoSettingsNode;
    }
    if (!inputs.lookingThroughSettingsCamera) {
        return eStateNotLookingThrough;
    }
    if (inputs.storm) {
        return eStateStorm;
    }

    return inputs.hasAuthoringNode ? eStateEditable : eStateReadOnly;
}

bool
isAvailable(const Inputs& inputs)
{
    Inputs on = inputs;
    on.enabled = true;
    const StateEnum s = state(on);

    return (s == eStateEditable) || (s == eStateReadOnly);
}

bool
drawsRegion(StateEnum state)
{
    return (state == eStateStorm) || (state == eStateReadOnly) || (state == eStateEditable);
}

bool
isEditable(StateEnum state)
{
    return state == eStateEditable;
}

QString
reason(const Inputs& inputs)
{
    Inputs on = inputs;
    on.enabled = true;
    switch (state(on)) {
    case eStateHidden:
    case eStateEditable:
        return QString();
    case eStateNoSettingsNode:
        return tr("Add a USDRenderSettings node to set a render region");
    case eStateNoActiveSettings:
        return tr("Turn on Make Active on a USDRenderSettings node to set a render region");
    case eStateNotLookingThrough:
        return tr("Look through the render settings camera to set a render region: the region is in that camera's frame");
    case eStateStorm:
        return tr("Storm renders the whole view: choose another renderer to render a region");
    case eStateReadOnly:
        return tr("The active render settings come from a file, not from a USDRenderSettings node, so the region can only be shown");
    }

    return QString();
}

NodePtr
findSettingsNode(const NodePtr& viewed,
                 const std::string& primPath)
{
    if (primPath.empty()) {
        return NodePtr();
    }
    std::set<Node*> visited;

    return findUpstream(viewed, primPath, &visited);
}

bool
hasSettingsNodeUpstream(const NodePtr& viewed)
{
    std::set<Node*> visited;

    return bool(findUpstream(viewed, std::string(), &visited));
}

bool
readDataWindow(const NodePtr& node,
               SceneRenderRegion::Rect* region)
{
    KnobDoublePtr knob = dataWindowKnob(node);
    if (!knob) {
        return false;
    }
    region->xmin = knob->getValue(0);
    region->ymin = knob->getValue(1);
    region->xmax = knob->getValue(2);
    region->ymax = knob->getValue(3);

    return true;
}

bool
writeDataWindow(const NodePtr& node,
                const SceneRenderRegion::Rect& region,
                UndoHistory* history)
{
    KnobDoublePtr knob = dataWindowKnob(node);
    if (!knob) {
        return false;
    }
    const double values[4] = { region.xmin, region.ymin, region.xmax, region.ymax };
    std::vector<SceneKnobEdit> edits;
    for (int d = 0; d < 4; ++d) {
        if (knob->getValue(d) != values[d]) {
            edits.push_back(makeSceneKnobEdit(knob, d, 0., values[d]));
        }
    }
    if (edits.empty()) {
        return false;
    }
    applySceneKnobEdits(node, 0., edits, history, tr("Render Region"));

    return true;
}
} // namespace SceneRenderRegionEdit

NATRON_NAMESPACE_EXIT
