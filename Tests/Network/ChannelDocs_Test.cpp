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

#include "Global/Macros.h"

#include <string>
#include <vector>

#include <QFile>
#include <QString>

#include <gtest/gtest.h>

#include "BaseTest.h"

#include "Engine/AppInstance.h"
#include "Engine/CreateNodeArgs.h"
#include "Engine/Knob.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Network/Channel/ChannelConstant.h"
#include "Engine/Nodes/Network/Channel/ChannelFetch.h"
#include "Engine/Nodes/Network/Channel/ChannelNetwork.h"
#include "Engine/Nodes/Network/Channel/ChannelNoise.h"
#include "Engine/Nodes/Network/Channel/ChannelOutput.h"
#include "Engine/Nodes/Network/Channel/ChannelWave.h"
#include "Engine/Project.h"

using NATRON_NAMESPACE::BaseTest;
using NATRON_NAMESPACE::KnobGroup;
using NATRON_NAMESPACE::KnobIPtr;
using NATRON_NAMESPACE::KnobPage;
using NATRON_NAMESPACE::KnobSeparator;
using NATRON_NAMESPACE::KnobsVec;
using NATRON_NAMESPACE::NodePtr;

class ChannelNetwork
    : public BaseTest {
protected:
    virtual void TearDown() OVERRIDE
    {
        getApp()->getProject()->reset(false, true);
        BaseTest::TearDown();
    }

    NodePtr create(const char* pluginID)
    {
        NATRON_NAMESPACE::CreateNodeArgs args(pluginID, getApp()->getProject());
        args.setProperty<bool>(kCreateNodeArgsPropAutoConnect, false);
        args.setProperty<bool>(kCreateNodeArgsPropAddUndoRedoCommand, false);
        args.setProperty<bool>(kCreateNodeArgsPropSettingsOpened, false);
        args.setProperty<bool>(kCreateNodeArgsPropAllowNonUserCreatablePlugins, true);

        return getApp()->createNode(args);
    }

    // Every knob the node declares and shows needs a hint and a **Label** entry in docs, when set.
    void expectKnobsDocumented(const char* pluginID,
                               const char* docs)
    {
        const NodePtr node = create(pluginID);
        ASSERT_TRUE(bool(node)) << pluginID;
        QString text;
        if (docs) {
            QFile file(QString::fromUtf8(":/Docs/Nodes/") + QString::fromUtf8(docs));
            ASSERT_TRUE(file.open(QIODevice::ReadOnly | QIODevice::Text)) << docs;
            text = QString::fromUtf8(file.readAll());
        }
        const KnobsVec knobs = node->getEffectInstance()->getKnobs_mt_safe();
        std::size_t checked = 0;
        for (const KnobIPtr& knob : knobs) {
            if (knob->getDefaultIsSecret() || !knob->isDeclaredByPlugin()) {
                continue;
            }
            if (dynamic_cast<KnobGroup*>(knob.get()) || dynamic_cast<KnobPage*>(knob.get()) || dynamic_cast<KnobSeparator*>(knob.get())) {
                continue;
            }
            const std::string& name = knob->getName();
            if ((name.rfind("NatronOfxParam", 0) == 0) || (name == "exportAsPyPlug")) {
                continue;
            }
            ++checked;
            EXPECT_FALSE(knob->getHintToolTip().empty()) << pluginID << ": " << name << " has no hint";
            if (docs) {
                const QString entry = QString::fromUtf8("**") + QString::fromUtf8(knob->getLabel().c_str()) + QString::fromUtf8("**");
                EXPECT_TRUE(text.contains(entry)) << pluginID << ": " << name << " has no " << entry.toStdString() << " entry in " << docs;
            }
        }
        if (docs && (std::string(pluginID) != PLUGINID_NATRON_CHANNELNETWORK)) {
            EXPECT_GT(checked, 0u) << pluginID;
        }
    }
};

TEST_F(ChannelNetwork, EveryKnobHasHintAndDocEntry)
{
    expectKnobsDocumented(PLUGINID_CHANNEL_CONSTANT, "channel_Constant.md");
    expectKnobsDocumented(PLUGINID_CHANNEL_WAVE, "channel_Wave.md");
    expectKnobsDocumented(PLUGINID_CHANNEL_NOISE, "channel_Noise.md");
    expectKnobsDocumented(PLUGINID_CHANNEL_FETCH, "channel_Fetch.md");
    expectKnobsDocumented(PLUGINID_NATRON_CHANNELNETWORK, "ChannelNetwork.md");
    expectKnobsDocumented(PLUGINID_CHANNEL_OUTPUT, nullptr);
}
