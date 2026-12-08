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

#include <memory>
#include <string>

#include <QCoreApplication>
#include <QElapsedTimer>
#include <QThread>
#include <QThreadPool>
#include <QUndoCommand>
#include <QUndoStack>

#include <gtest/gtest.h>

#include "Engine/AppInstance.h"
#include "Engine/AppManager.h"
#include "Engine/CreateNodeArgs.h"
#include "Engine/KnobFile.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Scene/USDVolume.h"
#include "Engine/Project.h"
#include "Engine/ViewIdx.h"
#include "Gui/KnobGuiBool.h"
#include "Gui/KnobGuiContainerI.h"
#include "Gui/KnobGuiFile.h"
#include "Gui/KnobGuiString.h"
#include "Gui/KnobUndoCommand.h"

NATRON_NAMESPACE_USING

namespace {
const char* const kSphere1 = NATRON_TESTS_FIXTURES_DIR "/volume-sphere.0001.vdb";
const char* const kGrids = NATRON_TESTS_FIXTURES_DIR "/volume-grids.vdb";

// A settings panel's undo stack without the panel: pushes land on a real QUndoStack, so
// KnobUndoCommand's redo() and undo() run as they do from the GUI, without creating a widget.
class UndoStackKnobGuiContainer
    : public KnobGuiContainerI {
public:
    UndoStackKnobGuiContainer()
        : KnobGuiContainerI()
    {
    }

    virtual Gui* getGui() const OVERRIDE FINAL
    {
        return 0;
    }

    virtual const QUndoCommand* getLastUndoCommand() const OVERRIDE FINAL
    {
        return undoStack.index() > 0 ? undoStack.command(undoStack.index() - 1) : 0;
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

class USDVolumeUndoTest
    : public ::testing::Test {
protected:
    virtual void SetUp() OVERRIDE
    {
        _app = appPTR->getTopLevelInstance();
        ASSERT_TRUE(bool(_app));
        _app->getProject()->reset(false, true);
    }

    virtual void TearDown() OVERRIDE
    {
        if (_app) {
            _app->getProject()->reset(false, true);
        }
        QThreadPool::globalInstance()->waitForDone();
    }

    // The files are listed on a worker whose result is applied through the event loop.
    static void waitForListing(const NodePtr& node)
    {
        USDVolume* volume = dynamic_cast<USDVolume*>(node->getEffectInstance().get());
        ASSERT_TRUE(volume != NULL);
        QElapsedTimer timer;
        timer.start();
        while (volume->isListingFiles() && (timer.elapsed() < 30000)) {
            QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
            QThread::msleep(2);
        }
        EXPECT_FALSE(volume->isListingFiles());
    }

    AppInstancePtr _app;
};
} // namespace

// Undoing an edit of a row made before the file changed and changed back reaches the row's knob.
TEST_F(USDVolumeUndoTest, UndoOfARowEditSurvivesAFileChange)
{
    CreateNodeArgs args(PLUGINID_NATRON_USDVOLUME, _app->getProject());
    NodePtr node = _app->createNode(args);
    ASSERT_TRUE(bool(node));
    KnobFilePtr file = std::dynamic_pointer_cast<KnobFile>(node->getKnobByName(kUSDVolumeParamFile));
    ASSERT_TRUE(bool(file));
    file->setValue(std::string(kSphere1), ViewSpec::all(), 0, eValueChangedReasonUserEdited, 0);
    waitForListing(node);

    KnobBoolPtr velocity = std::dynamic_pointer_cast<KnobBool>(node->getKnobByName("velocityGrid"));
    KnobStringPtr velocityName = std::dynamic_pointer_cast<KnobString>(node->getKnobByName("velocityFieldName"));
    ASSERT_TRUE(bool(velocity));
    ASSERT_TRUE(bool(velocityName));
    ASSERT_TRUE(velocity->getValue());

    UndoStackKnobGuiContainer container;
    KnobGuiPtr velocityGui = std::make_shared<KnobGuiBool>(velocity, &container);
    KnobGuiPtr velocityNameGui = std::make_shared<KnobGuiString>(velocityName, &container);
    KnobGuiPtr fileGui = std::make_shared<KnobGuiFile>(file, &container);

    velocityGui->pushUndoCommand(new KnobUndoCommand<bool>(velocityGui, true, false, 0, false));
    velocityNameGui->pushUndoCommand(new KnobUndoCommand<std::string>(velocityNameGui, std::string("velocity"), std::string("vel"), 0, false));
    fileGui->pushUndoCommand(new KnobUndoCommand<std::string>(fileGui, file->getValue(), std::string(kGrids), 0, false));
    waitForListing(node);
    ASSERT_EQ(3, container.undoStack.count());
    EXPECT_TRUE(velocity->getIsSecret());

    container.undoStack.undo();
    waitForListing(node);
    EXPECT_EQ(std::string(kSphere1), file->getValue());
    EXPECT_FALSE(velocity->getIsSecret());
    EXPECT_TRUE(velocity == std::dynamic_pointer_cast<KnobBool>(node->getKnobByName("velocityGrid")));

    container.undoStack.undo();
    EXPECT_EQ(std::string("velocity"), velocityName->getValue());
    container.undoStack.undo();
    EXPECT_TRUE(velocity->getValue());

    container.undoStack.redo();
    container.undoStack.redo();
    EXPECT_FALSE(velocity->getValue());
    EXPECT_EQ(std::string("vel"), velocityName->getValue());
    container.undoStack.redo();
    waitForListing(node);
    EXPECT_EQ(std::string(kGrids), file->getValue());
    EXPECT_TRUE(velocity->getIsSecret());
    EXPECT_FALSE(velocity->getValue());
}
