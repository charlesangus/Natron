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

#include <chrono>
#include <functional>
#include <memory>

#include <QCoreApplication>
#include <QThread>
#include <QThreadPool>
#include <QUndoCommand>
#include <QUndoStack>

#include <gtest/gtest.h>

#include "Engine/AppInstance.h"
#include "Engine/AppManager.h"
#include "Engine/CreateNodeArgs.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/NodeGroup.h"
#include "Engine/Nodes/Network/Channel/ChannelConstant.h"
#include "Engine/Nodes/Network/Channel/ChannelCookScheduler.h"
#include "Engine/Nodes/Network/Channel/ChannelNetwork.h"
#include "Engine/Nodes/Network/Channel/ChannelOutput.h"
#include "Engine/Project.h"

#include "Gui/KnobGuiContainerI.h"
#include "Gui/KnobGuiValue.h"
#include "Gui/KnobUndoCommand.h"

NATRON_NAMESPACE_USING

namespace {

// A settings panel's undo stack without the panel, so KnobUndoCommand runs as it does from the GUI.
class UndoStackContainer
    : public KnobGuiContainerI {
public:
    virtual Gui* getGui() const OVERRIDE FINAL
    {
        return nullptr;
    }

    virtual const QUndoCommand* getLastUndoCommand() const OVERRIDE FINAL
    {
        return undoStack.index() > 0 ? undoStack.command(undoStack.index() - 1) : nullptr;
    }

    virtual void pushUndoCommand(QUndoCommand* cmd) OVERRIDE FINAL
    {
        undoStack.push(cmd);
    }

    virtual KnobGuiPtr getKnobGui(const KnobIPtr& /*knob*/) const OVERRIDE FINAL
    {
        return KnobGuiPtr();
    }

    virtual int getItemsSpacingOnSameLine() const OVERRIDE FINAL
    {
        return 0;
    }

    mutable QUndoStack undoStack;
};

class ChannelNetworkUndoTest
    : public ::testing::Test {
protected:
    virtual void SetUp() OVERRIDE
    {
        _app = appPTR->getTopLevelInstance();
        ASSERT_TRUE(bool(_app));
        _app->getProject()->reset(false, true);
        _container = create(PLUGINID_NATRON_CHANNELNETWORK, _app->getProject());
        ASSERT_TRUE(bool(_container));
        _output = networkOf(_container) ? networkOf(_container)->getResultNode() : NodePtr();
        _constant = create(PLUGINID_CHANNEL_CONSTANT, std::dynamic_pointer_cast<NodeCollection>(_container->getEffectInstance()));
        ASSERT_TRUE(_output && _constant);
    }

    virtual void TearDown() OVERRIDE
    {
        _constant.reset();
        _output.reset();
        _container.reset();
        if (_app) {
            _app->getProject()->reset(false, true);
        }
        QThreadPool::globalInstance()->waitForDone();
    }

    NodePtr create(const char* pluginId,
                   const NodeCollectionPtr& collection)
    {
        CreateNodeArgs args(pluginId, collection);
        args.setProperty<bool>(kCreateNodeArgsPropAutoConnect, false);
        args.setProperty<bool>(kCreateNodeArgsPropAddUndoRedoCommand, false);
        args.setProperty<bool>(kCreateNodeArgsPropSettingsOpened, false);
        args.setProperty<bool>(kCreateNodeArgsPropAllowNonUserCreatablePlugins, true);

        return _app->createNode(args);
    }

    static ChannelNetwork* networkOf(const NodePtr& node)
    {
        return node ? dynamic_cast<ChannelNetwork*>(node->getEffectInstance().get()) : nullptr;
    }

    ChannelCookScheduler& scheduler()
    {
        return *_app->getChannelCookScheduler();
    }

    // The Output's published first sample once it is up to date, -1 for a set with no channel and
    // -2 for none. The limit only ends a wait that would hang.
    double cookedValue()
    {
        const std::chrono::steady_clock::time_point limit = std::chrono::steady_clock::now() + std::chrono::seconds(60);
        for (int i = 0; i < 20; ++i) {
            QCoreApplication::processEvents();
        }
        while (scheduler().published(_output).cooking) {
            if (std::chrono::steady_clock::now() > limit) {
                ADD_FAILURE() << "the Output never finished cooking";

                return -3.;
            }
            QCoreApplication::processEvents();
            QThread::msleep(1);
        }
        const ChannelSampleSetConstPtr set = scheduler().published(_output).set;
        if (!set) {
            return -2.;
        }

        return (set->channelCount() > 0) ? set->channel(0).samples().front() : -1.;
    }

    AppInstancePtr _app;
    NodePtr _container;
    NodePtr _output;
    NodePtr _constant;
};

} // namespace

TEST_F(ChannelNetworkUndoTest, UndoRestoresKey)
{
    NetworkNode* const constantEffect = dynamic_cast<NetworkNode*>(_constant->getEffectInstance().get());
    NetworkNode* const outputEffect = dynamic_cast<NetworkNode*>(_output->getEffectInstance().get());
    ASSERT_TRUE(constantEffect != nullptr);
    ASSERT_TRUE(outputEffect != nullptr);
    ASSERT_TRUE(outputEffect->connectPort(0, _constant, std::string()));

    const KnobDoublePtr value = std::dynamic_pointer_cast<KnobDouble>(_constant->getKnobByName("row1Value"));
    ASSERT_TRUE(bool(value));
    value->setValue(2.);
    ASSERT_EQ(2., cookedValue());
    const U64 containerHash = _container->getContentHash();
    const U64 outputHash = _output->getContentHash();
    const ChannelSampleSetConstPtr original = scheduler().published(_output).set;

    UndoStackContainer container;
    const KnobGuiPtr gui = std::make_shared<KnobGuiDouble>(value, &container);
    gui->pushUndoCommand(new KnobUndoCommand<double>(gui, 2., 7., 0, false));
    ASSERT_EQ(1, container.undoStack.count());
    EXPECT_NE(containerHash, _container->getContentHash());
    EXPECT_NE(outputHash, _output->getContentHash());
    EXPECT_EQ(7., cookedValue());

    container.undoStack.undo();
    EXPECT_EQ(containerHash, _container->getContentHash());
    EXPECT_EQ(outputHash, _output->getContentHash());
    EXPECT_EQ(2., cookedValue());
    EXPECT_EQ(original, scheduler().published(_output).set);

    container.undoStack.redo();
    EXPECT_NE(containerHash, _container->getContentHash());
    EXPECT_EQ(7., cookedValue());

    container.undoStack.undo();
    EXPECT_EQ(containerHash, _container->getContentHash());
    EXPECT_EQ(2., cookedValue());
}
