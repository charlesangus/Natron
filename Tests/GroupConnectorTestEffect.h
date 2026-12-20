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

#ifndef Tests_GroupConnectorTestEffect_h
#define Tests_GroupConnectorTestEffect_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include <string>

#include "Global/Macros.h"

#include "Engine/AppManager.h"
#include "Engine/EngineFwd.h"
#include "Engine/KnobTypes.h"
#include "Engine/NoOpBase.h"
#include "Engine/Node.h"
#include "Engine/NodeGroup.h"

#define kTestPluginIDGroupConnector "test.natron.built-in.GroupConnector"
#define kTestGroupConnectorOrderParamName "connectorOrder"

NATRON_NAMESPACE_ENTER

// A group input connector that is not the stock Input: it keeps its order key in a knob of its
// own and reports itself optional, so a test can tell its answers from the stock node's.
class GroupConnectorTestEffect
    : public NoOpBase {
public:
    static EffectInstance* BuildEffect(NodePtr n)
    {
        return new GroupConnectorTestEffect(n);
    }

    explicit GroupConnectorTestEffect(NodePtr n)
        : NoOpBase(n)
    {
    }

    virtual std::string getPluginID() const OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        return kTestPluginIDGroupConnector;
    }

    virtual std::string getPluginLabel() const OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        return "Test Group Connector";
    }

    virtual std::string getPluginDescription() const OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        return "Adds an input to the group that contains it.";
    }

    virtual std::string getInputLabel(int /*inputNb*/) const OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        return "";
    }

    virtual int getNInputs() const OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        return 0;
    }

    virtual bool isGenerator() const OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        return true;
    }

    virtual bool isGroupInputConnector() const OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        return true;
    }

    virtual bool isGroupInputOptional() const OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        return true;
    }

    virtual int getGroupInputOrder() const OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        KnobIntPtr knob = _order.lock();

        return knob ? knob->getValue() : -1;
    }

    virtual void setGroupInputOrder(int order) OVERRIDE FINAL
    {
        KnobIntPtr knob = _order.lock();

        if (knob && (knob->getValue() != order)) {
            knob->setValue(order);
        }
    }

    virtual void initializeKnobs() OVERRIDE FINAL
    {
        KnobPagePtr page = AppManager::createKnob<KnobPage>(this, std::string("Controls"));
        page->setName("controls");

        KnobIntPtr order = AppManager::createKnob<KnobInt>(this, std::string("Connector Order"));
        order->setName(kTestGroupConnectorOrderParamName);
        order->setAnimationEnabled(false);
        order->setDefaultValue(-1);
        order->setSecret(true);
        page->addKnob(order);
        _order = order;
    }

    virtual bool knobChanged(KnobI* k,
                             ValueChangedReasonEnum /*reason*/,
                             ViewSpec /*view*/,
                             double /*time*/,
                             bool /*originatedFromMainThread*/) OVERRIDE FINAL
    {
        if (k != _order.lock().get()) {
            return false;
        }
        NodeCollectionPtr group = getNode()->getGroup();
        if (group) {
            group->notifyInputOrderChanged(getNode());
        }

        return true;
    }

private:
    KnobIntWPtr _order;
};

NATRON_NAMESPACE_EXIT

#endif // Tests_GroupConnectorTestEffect_h
