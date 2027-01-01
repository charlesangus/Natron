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
#include <vector>

#include <gtest/gtest.h>

#include <QCoreApplication>
#include <QObject>
#include <QString>

#include "BaseTest.h"
#include "ViewerInstanceTestAccess.h"

#include "Engine/AbortableRenderInfo.h"
#include "Engine/AppInstance.h"
#include "Engine/EffectInstance.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Color/Grade.h"
#include "Engine/Project.h"
#include "Engine/UpdateViewerParams.h"
#include "Engine/ViewerInstance.h"

NATRON_NAMESPACE_USING

namespace {

// A viewer request keeps the effect of its input alive, but not the input's node: deleting the node while the
// render runs leaves the request holding an effect whose node is gone. These tests build that state directly,
// since a real render needs a UI context a test does not have.
class ViewerInputDeletionTest
    : public BaseTest {
protected:
    virtual void SetUp() OVERRIDE
    {
        BaseTest::SetUp();
        getApp()->getProject()->reset(false, true);
        NodePtr node = createNode(QString::fromUtf8(PLUGINID_NATRON_VIEWER));
        ASSERT_TRUE(bool(node));
        viewer = dynamic_cast<ViewerInstance*>(node->getEffectInstance().get());
        ASSERT_TRUE(viewer != 0);
        QObject::connect(viewer, &ViewerInstance::staleChanged, viewer, [this](bool stale) {
            transitions.push_back(stale);
        });
    }

    EffectInstancePtr effectOfDestroyedNode()
    {
        NodePtr grade = createNode(QString::fromUtf8(PLUGINID_NATRON_GRADE), PLUGIN_MAJOR_NATRON_GRADE);
        if (!grade) {
            return EffectInstancePtr();
        }
        const EffectInstancePtr effect = grade->getEffectInstance();
        grade->destroyNode(true, false);
        grade.reset();
        drain();

        return effect;
    }

    void initArgs(const EffectInstancePtr& input,
                  const AbortableRenderInfoPtr& abortInfo,
                  ViewerArgs* args)
    {
        args->activeInputToRender = input;
        args->deepUpstream = false;
        args->activeInputIndex = 0;
        args->params = std::make_shared<UpdateViewerParams>();
        args->params->textureIndex = 0;
        args->params->time = 1;
        args->params->view = ViewIdx(0);
        args->params->abortInfo = abortInfo;
        args->params->roi = RectI(0, 0, 16, 16);
    }

    void drain()
    {
        QCoreApplication::processEvents();
    }

    ViewerInstance* viewer = 0;
    std::vector<bool> transitions;
};

} // namespace

TEST_F(ViewerInputDeletionTest, RenderOfDestroyedInputEndsWithoutImage)
{
    const EffectInstancePtr input = effectOfDestroyedNode();
    ASSERT_TRUE(bool(input));
    ASSERT_FALSE(bool(input->getNode()));

    const AbortableRenderInfoPtr abortInfo = ViewerInstanceTestAccess::requestRenderInfo(viewer, 0, true, false);
    ASSERT_TRUE(bool(abortInfo));
    EXPECT_TRUE(viewer->isStale());

    ViewerArgs args;
    initArgs(input, abortInfo, &args);
    EXPECT_EQ(ViewerInstance::eViewerRenderRetCodeRedraw, ViewerInstanceTestAccess::renderViewer(viewer, &args));
    EXPECT_FALSE(viewer->isStale());
}

TEST_F(ViewerInputDeletionTest, CompletionOfDestroyedInputEndsWithoutImage)
{
    const EffectInstancePtr input = effectOfDestroyedNode();
    ASSERT_TRUE(bool(input));
    ASSERT_FALSE(bool(input->getNode()));

    const AbortableRenderInfoPtr abortInfo = ViewerInstanceTestAccess::requestRenderInfo(viewer, 0, true, false);
    ASSERT_TRUE(bool(abortInfo));
    EXPECT_TRUE(viewer->isStale());

    ViewerArgs args;
    initArgs(input, abortInfo, &args);
    EXPECT_EQ(ViewerInstance::eViewerRenderRetCodeRedraw, ViewerInstanceTestAccess::completePreparedRender(viewer, &args, args.params->roi));
    EXPECT_FALSE(viewer->isStale());
}

TEST_F(ViewerInputDeletionTest, EndingTheSameRenderTwiceChangesNothing)
{
    const EffectInstancePtr input = effectOfDestroyedNode();
    ASSERT_TRUE(bool(input));
    ASSERT_FALSE(bool(input->getNode()));

    const AbortableRenderInfoPtr abortInfo = ViewerInstanceTestAccess::requestRenderInfo(viewer, 0, true, false);
    ASSERT_TRUE(bool(abortInfo));

    ViewerArgs args;
    initArgs(input, abortInfo, &args);
    EXPECT_EQ(ViewerInstance::eViewerRenderRetCodeRedraw, ViewerInstanceTestAccess::completePreparedRender(viewer, &args, args.params->roi));
    viewer->renderEndedWithoutImage(0, abortInfo->getRenderAge());
    EXPECT_FALSE(viewer->isStale());
    drain();
    ASSERT_EQ(2u, transitions.size());
    EXPECT_TRUE(transitions[0]);
    EXPECT_FALSE(transitions[1]);
}

TEST_F(ViewerInputDeletionTest, EndedRenderOfDestroyedInputLeavesANewerRequestStale)
{
    const EffectInstancePtr input = effectOfDestroyedNode();
    ASSERT_TRUE(bool(input));
    ASSERT_FALSE(bool(input->getNode()));

    const AbortableRenderInfoPtr older = ViewerInstanceTestAccess::requestRenderInfo(viewer, 0, true, false);
    const U64 newer = ViewerInstanceTestAccess::requestRender(viewer, 0, true, false);
    ASSERT_TRUE(bool(older));

    ViewerArgs args;
    initArgs(input, older, &args);
    EXPECT_EQ(ViewerInstance::eViewerRenderRetCodeRedraw, ViewerInstanceTestAccess::completePreparedRender(viewer, &args, args.params->roi));
    EXPECT_TRUE(viewer->isStale());
    viewer->renderEndedWithoutImage(0, newer);
    EXPECT_FALSE(viewer->isStale());
}
