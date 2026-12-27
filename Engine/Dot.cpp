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

#include "Dot.h"

#include <cassert>
#include <stdexcept>

#include "Engine/Anchor.h"
#include "Engine/AppManager.h"
#include "Engine/CreateNodeArgs.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"

NATRON_NAMESPACE_ENTER

std::string
Dot::getPluginDescription() const
{
    return "Does not do anything to the input image, this is used in the node graph to make bends in the links. A labelled Dot is "
           "a dot anchor that Links can carry.";
}

void
Dot::initializeKnobs()
{
    KnobPagePtr page = AppManager::createKnob<KnobPage>(this, std::string("Controls"));
    KnobStringPtr id = AppManager::createKnob<KnobString>(this, std::string("Anchor ID"));

    id->setName(kAnchorParamAnchorId);
    id->setAnimationEnabled(false);
    id->setEvaluateOnChange(false);
    id->setHashExempt(true);
    id->setSecretByDefault(true);
    id->setSecret(true);
    page->addKnob(id);

    KnobBoolPtr dotAnchor = AppManager::createKnob<KnobBool>(this, std::string("Dot Anchor"));
    dotAnchor->setName(kDotParamDotAnchor);
    dotAnchor->setDefaultValue(false);
    dotAnchor->setAnimationEnabled(false);
    dotAnchor->setEvaluateOnChange(false);
    dotAnchor->setHashExempt(true);
    dotAnchor->setSecretByDefault(true);
    dotAnchor->setSecret(true);
    page->addKnob(dotAnchor);

    KnobBoolPtr jumpOnly = AppManager::createKnob<KnobBool>(this, std::string("Jump To Anchor Only"));
    jumpOnly->setName(kAnchorParamJumpToAnchorOnly);
    jumpOnly->setHintToolTip(std::string("When checked, jumping to this dot anchor centres on it alone. Otherwise the view fits it "
                                         "together with everything upstream of it."));
    jumpOnly->setDefaultValue(false);
    jumpOnly->setAnimationEnabled(false);
    jumpOnly->setEvaluateOnChange(false);
    jumpOnly->setHashExempt(true);
    jumpOnly->setSecretByDefault(true);
    jumpOnly->setSecret(true);
    page->addKnob(jumpOnly);
}

void
Dot::onEffectCreated(bool /*mayCreateFileDialog*/,
                     const CreateNodeArgs& args)
{
    const NodePtr node = getNode();

    KnobBoolPtr jumpOnly = getKnobByNameAndType<KnobBool>(kAnchorParamJumpToAnchorOnly);
    if (jumpOnly) {
        jumpOnly->setSecret(!Anchor::isDotAnchor(node));
    }
    if (Anchor::isDotAnchor(node)) {
        Anchor::settleCreatedAnchor(node, args.getProperty<bool>(kCreateNodeArgsPropFreshAnchorId),
                                    args.getProperty<NodePtr>(kCreateNodeArgsPropReplacedNode));
    }
    const NodeWPtr weak = node;
    QObject::connect(node.get(), &Node::nodeExtraLabelChanged, this, [weak](const QString&) {
        const NodePtr self = weak.lock();
        if (self && Anchor::isDotAnchor(self)) {
            Anchor::adoptOrphanedLinks(self);
        }
    });
}

bool
Dot::knobChanged(KnobI* k,
                 ValueChangedReasonEnum /*reason*/,
                 ViewSpec /*view*/,
                 double /*time*/,
                 bool /*originatedFromMainThread*/)
{
    if (!k || (k->getName() != kDotParamDotAnchor)) {
        return false;
    }
    const NodePtr node = getNode();
    const bool promoted = Anchor::isDotAnchor(node);
    KnobBoolPtr jumpOnly = getKnobByNameAndType<KnobBool>(kAnchorParamJumpToAnchorOnly);

    if (jumpOnly) {
        jumpOnly->setSecret(!promoted);
    }
    if (promoted) {
        KnobStringPtr id = getKnobByNameAndType<KnobString>(kAnchorParamAnchorId);
        if (id && id->getValue().empty()) {
            Anchor::settleCreatedAnchor(node, false, NodePtr());
        } else {
            Anchor::adoptOrphanedLinks(node);
        }
    }

    return true;
}

NATRON_NAMESPACE_EXIT
