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

#include "Engine/Nodes/Scene/UsdIncludes.h"

#include "Global/Macros.h"

#include <algorithm>
#include <memory>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include <QFile>
#include <QString>
#include <QTemporaryDir>
#include <QThreadPool>

#include "Engine/AppInstance.h"
#include "Engine/AppManager.h"
#include "Engine/CreateNodeArgs.h"
#include "Engine/EffectInstance.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/NodeGroup.h"
#include "Engine/Nodes/Scene/PrimSelector.h"
#include "Engine/Nodes/Scene/SceneNodeKnobs.h"
#include "Engine/Nodes/Scene/SceneQueryPool.h"
#include "Engine/Nodes/Scene/USDCube.h"
#include "Engine/Nodes/Scene/USDEditTransform.h"
#include "Engine/Nodes/Scene/USDMerge.h"
#include "Engine/Project.h"
#include "Engine/SceneLoadSet.h"
#include "Engine/ScenePayload.h"
#include "Engine/ViewIdx.h"

#include "Gui/SceneTransformTarget.h"
#include "Gui/UndoHistory.h"

NATRON_NAMESPACE_USING

namespace {
const double kFrame = 1.;

NodeCollectionPtr
interiorOf(const NodePtr& group)
{
    return std::dynamic_pointer_cast<NodeCollection>(group->getEffectInstance());
}

KnobStringPtr
patternKnobOf(const NodePtr& node)
{
    return std::dynamic_pointer_cast<KnobString>(node->getKnobByName(kUSDEditTransformParamPrimPattern));
}

KnobDoublePtr
translateKnobOf(const NodePtr& node)
{
    return std::dynamic_pointer_cast<KnobDouble>(node->getKnobByName(kSceneParamTranslate));
}

// Matches by knob text only, walking the chain from the Output up, so the processor nearest the
// Output (the strongest) wins and nothing is evaluated.
NodePtr
findTransformEdit(const NodePtr& group,
                  const std::string& primPath)
{
    NodeGroup* groupEffect = group->isEffectGroup();
    if (!groupEffect) {
        return NodePtr();
    }
    const NodePtr output = groupEffect->getOutputNode(false);
    const NodePtr input = groupEffect->getGroupInputNode(0);
    if (!output) {
        return NodePtr();
    }
    for (NodePtr node = output->getRealInput(0); node && (node != input); node = node->getRealInput(0)) {
        if ((node->getPluginID() != std::string(PLUGINID_NATRON_USDEDITTRANSFORM)) || node->isNodeDisabled()) {
            continue;
        }
        const KnobStringPtr pattern = patternKnobOf(node);
        if (pattern && (pattern->getValue() == primPath)) {
            return node;
        }
    }

    return NodePtr();
}

NodePtr
acquireTransformEdit(const NodePtr& group,
                     const std::string& primPath,
                     UndoHistory* history,
                     const QString& text)
{
    NodePtr found = findTransformEdit(group, primPath);
    if (found) {
        return found;
    }
    NodeGroup* groupEffect = group->isEffectGroup();
    const NodeCollectionPtr interior = interiorOf(group);
    const AppInstancePtr app = group->getApp();
    if (!groupEffect || !interior || !app) {
        return NodePtr();
    }
    const NodePtr output = groupEffect->getOutputNode(false);
    if (!output) {
        return NodePtr();
    }
    CreateNodeArgs args(PLUGINID_NATRON_USDEDITTRANSFORM, interior);
    args.setProperty<bool>(kCreateNodeArgsPropAutoConnect, false);
    args.setProperty<bool>(kCreateNodeArgsPropSettingsOpened, false);
    const NodePtr node = app->createNode(args);
    if (!node) {
        return NodePtr();
    }
    NodePtr last = output->getRealInput(0);
    if (!last) {
        last = groupEffect->getGroupInputNode(0);
    }
    if (last && !node->connectInput(last, 0)) {
        return NodePtr();
    }
    if (!output->replaceInput(node, 0)) {
        return NodePtr();
    }
    const KnobStringPtr pattern = patternKnobOf(node);
    if (!pattern) {
        return NodePtr();
    }
    applySceneStringEdit(node, pattern, pattern->getValue(), primPath, history, text);

    return node;
}

void
readWorldTranslation(const NodePtr& node,
                     const char* primPath,
                     PXR_NS::GfVec3d* translation)
{
    ScenePayload payload;
    std::string error;

    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk,
              node->getEffectInstance()->evaluateScene(EffectInstance::EvaluateSceneArgs(kFrame, ViewIdx(0)), &payload, &error))
        << error;
    SceneQueryPool::Lease lease = SceneQueryPool::instance().borrow(payload, std::make_shared<const SceneLoadSet>(SceneLoadSet::none()), &error);
    PXR_NS::UsdStageRefPtr stage = lease.getStage();
    ASSERT_TRUE(bool(stage)) << error;
    const PXR_NS::UsdPrim prim = stage->GetPrimAtPath(PXR_NS::SdfPath(primPath));
    ASSERT_TRUE(prim.IsValid()) << primPath;
    *translation = PXR_NS::UsdGeomXformable(prim).ComputeLocalToWorldTransform(PXR_NS::UsdTimeCode(kFrame)).ExtractTranslation();
}

void
expectTranslation(const PXR_NS::GfVec3d& expected,
                  const PXR_NS::GfVec3d& actual)
{
    for (int i = 0; i < 3; ++i) {
        EXPECT_NEAR(expected[i], actual[i], 1e-9) << "component " << i;
    }
}
} // anonymous namespace

class EditScopeSpikeTest
    : public ::testing::Test {
protected:
    void SetUp() override
    {
        _app = appPTR->getTopLevelInstance();
        ASSERT_TRUE(bool(_app));
        _app->getProject()->reset(false, true);
        NodeCollectionPtr root = _app->getProject();
        _cubeA = create(PLUGINID_NATRON_USDCUBE, root);
        _cubeB = create(PLUGINID_NATRON_USDCUBE, root);
        _mergeUp = create(PLUGINID_NATRON_USDMERGE, root);
        _group = create(PLUGINID_NATRON_GROUP, root);
        ASSERT_TRUE(_cubeA && _cubeB && _mergeUp && _group);
        _input = create(PLUGINID_NATRON_INPUT, interiorOf(_group));
        _output = create(PLUGINID_NATRON_OUTPUT, interiorOf(_group));
        _mergeDown = create(PLUGINID_NATRON_USDMERGE, root);
        ASSERT_TRUE(_input && _output && _mergeDown);
        KnobString* pathA = dynamic_cast<KnobString*>(_cubeA->getKnobByName(kSceneParamPrimPath).get());
        KnobString* pathB = dynamic_cast<KnobString*>(_cubeB->getKnobByName(kSceneParamPrimPath).get());
        ASSERT_TRUE(pathA && pathB);
        pathA->setValue(std::string("/BoxA"));
        pathB->setValue(std::string("/BoxB"));
        ASSERT_TRUE(_mergeUp->connectInput(_cubeA, 0));
        ASSERT_TRUE(_mergeUp->connectInput(_cubeB, 1));
        ASSERT_TRUE(_output->connectInput(_input, 0));
        ASSERT_TRUE(_group->connectInput(_mergeUp, 0));
        ASSERT_TRUE(_mergeDown->connectInput(_group, 0));
    }

    void TearDown() override
    {
        _history.clear();
        SceneQueryPool::instance().releaseIdle();
        if (_app) {
            _app->getProject()->reset(false, true);
        }
        QThreadPool::globalInstance()->waitForDone();
    }

    NodePtr create(const char* pluginID,
                   const NodeCollectionPtr& parent)
    {
        CreateNodeArgs args(pluginID, parent);
        args.setProperty<bool>(kCreateNodeArgsPropAutoConnect, false);
        args.setProperty<bool>(kCreateNodeArgsPropNodeGroupDisableCreateInitialNodes, true);

        return _app->createNode(args);
    }

    // One gesture: find or create the prim's processor and move it, in one undo step.
    NodePtr move(const std::string& primPath,
                 const PXR_NS::GfVec3d& translate)
    {
        const QString text = QString::fromUtf8("Move ") + QString::fromStdString(primPath);

        _history.openStep(text);
        const NodePtr edit = acquireTransformEdit(_group, primPath, &_history, text);
        const KnobDoublePtr knob = edit ? translateKnobOf(edit) : KnobDoublePtr();
        if (knob) {
            std::vector<SceneKnobEdit> edits;
            for (int d = 0; d < 3; ++d) {
                edits.push_back(makeSceneKnobEdit(knob, d, kFrame, translate[d]));
            }
            applySceneKnobEdits(edit, kFrame, edits, &_history, text);
        }
        _history.closeStep();

        return edit;
    }

    AppInstancePtr _app;
    NodePtr _cubeA, _cubeB, _mergeUp, _group, _input, _output, _mergeDown;
    UndoHistory _history;
};

TEST_F(EditScopeSpikeTest, AnEmptyScopeIsSkippedByGetInputAndFoundByGetRealInput)
{
    EXPECT_EQ(_mergeUp, _mergeDown->getInput(0));
    EXPECT_EQ(_group, _mergeDown->getRealInput(0));
    EXPECT_EQ(_input, _output->getRealInput(0));

    PXR_NS::GfVec3d boxA;
    ASSERT_NO_FATAL_FAILURE(readWorldTranslation(_mergeDown, "/BoxA", &boxA));
    expectTranslation(PXR_NS::GfVec3d(0.), boxA);

    const NodePtr edit = move("/BoxA", PXR_NS::GfVec3d(1., 0., 0.));
    ASSERT_TRUE(bool(edit));
    EXPECT_EQ(edit, _mergeDown->getInput(0));
    EXPECT_EQ(interiorOf(_group), edit->getGroup());
    EXPECT_EQ(_group, _mergeDown->getRealInput(0));
}

TEST_F(EditScopeSpikeTest, AcquireMovesThePrimDownstreamAndKeepsOneProcessorPerPrim)
{
    const NodePtr editA = move("/BoxA", PXR_NS::GfVec3d(2., 0., 0.));
    ASSERT_TRUE(bool(editA));
    EXPECT_EQ(1, _history.count());
    EXPECT_EQ(interiorOf(_group), editA->getGroup());
    EXPECT_EQ(editA, _output->getRealInput(0));
    EXPECT_EQ(_input, editA->getRealInput(0));

    PXR_NS::GfVec3d boxA, boxB;
    ASSERT_NO_FATAL_FAILURE(readWorldTranslation(_mergeDown, "/BoxA", &boxA));
    ASSERT_NO_FATAL_FAILURE(readWorldTranslation(_mergeDown, "/BoxB", &boxB));
    expectTranslation(PXR_NS::GfVec3d(2., 0., 0.), boxA);
    expectTranslation(PXR_NS::GfVec3d(0.), boxB);

    EXPECT_EQ(editA, acquireTransformEdit(_group, "/BoxA", &_history, QString::fromUtf8("Find")));
    EXPECT_EQ(1, _history.count());

    const NodePtr editB = move("/BoxB", PXR_NS::GfVec3d(0., 3., 0.));
    ASSERT_TRUE(bool(editB));
    EXPECT_NE(editA, editB);
    EXPECT_EQ(2, _history.count());
    EXPECT_EQ(editB, _output->getRealInput(0));
    EXPECT_EQ(editA, editB->getRealInput(0));
    EXPECT_EQ(editA, findTransformEdit(_group, "/BoxA"));
    EXPECT_EQ(editB, findTransformEdit(_group, "/BoxB"));

    ASSERT_NO_FATAL_FAILURE(readWorldTranslation(_mergeDown, "/BoxA", &boxA));
    ASSERT_NO_FATAL_FAILURE(readWorldTranslation(_mergeDown, "/BoxB", &boxB));
    expectTranslation(PXR_NS::GfVec3d(2., 0., 0.), boxA);
    expectTranslation(PXR_NS::GfVec3d(0., 3., 0.), boxB);

    std::size_t transforms = 0;
    for (const NodePtr& node : interiorOf(_group)->getNodes()) {
        if (node->getPluginID() == std::string(PLUGINID_NATRON_USDEDITTRANSFORM)) {
            ++transforms;
        }
    }
    EXPECT_EQ(2u, transforms);
}

// Node creation and the reconnect have undo commands only in the node graph, which needs a Gui,
// so a headless history undoes the knob writes and leaves the created node wired in place.
TEST_F(EditScopeSpikeTest, OneUndoRevertsTheGesturesKnobWritesButNotTheCreatedNode)
{
    const NodePtr edit = move("/BoxA", PXR_NS::GfVec3d(2., 0., 0.));
    ASSERT_TRUE(bool(edit));
    ASSERT_EQ(1, _history.count());
    const std::string name = edit->getScriptName();

    _history.undo();
    EXPECT_FALSE(_history.canUndo());

    const KnobStringPtr pattern = patternKnobOf(edit);
    const KnobDoublePtr translate = translateKnobOf(edit);
    ASSERT_TRUE(pattern && translate);
    EXPECT_EQ(std::string(), pattern->getValue());
    for (int d = 0; d < 3; ++d) {
        EXPECT_DOUBLE_EQ(0., translate->getValue(d));
    }
    PXR_NS::GfVec3d boxA;
    ASSERT_NO_FATAL_FAILURE(readWorldTranslation(_mergeDown, "/BoxA", &boxA));
    expectTranslation(PXR_NS::GfVec3d(0.), boxA);

    EXPECT_EQ(edit, interiorOf(_group)->getNodeByName(name));
    EXPECT_TRUE(edit->isActivated());
    EXPECT_EQ(edit, _output->getRealInput(0));
    EXPECT_EQ(_input, edit->getRealInput(0));

    EXPECT_FALSE(bool(findTransformEdit(_group, "/BoxA")));

    _history.redo();
    EXPECT_EQ(std::string("/BoxA"), pattern->getValue());
    EXPECT_DOUBLE_EQ(2., translate->getValue(0));
}

TEST_F(EditScopeSpikeTest, TheScopeRoundTripsThroughAProjectSaveWithItsProcessor)
{
    const NodePtr edit = move("/BoxA", PXR_NS::GfVec3d(2., 0., 0.));
    ASSERT_TRUE(bool(edit));
    const std::string groupName = _group->getScriptName();
    const std::string editName = edit->getScriptName();
    const std::string outputName = _output->getScriptName();
    const std::string inputName = _input->getScriptName();
    const std::string mergeName = _mergeDown->getScriptName();

    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString dirPath = tmp.path() + QLatin1Char('/');
    const QString fileName = QString::fromUtf8("edit-scope.ntpz");
    ProjectPtr project = _app->getProject();
    QString savedFilePath;
    ASSERT_TRUE(project->saveProject(dirPath, fileName, &savedFilePath));
    ASSERT_TRUE(QFile::exists(savedFilePath));

    _history.clear();
    project->reset(false, true);
    ASSERT_TRUE(project->loadProject(dirPath, fileName));

    const NodePtr group = project->getNodeByName(groupName);
    const NodePtr mergeDown = project->getNodeByName(mergeName);
    ASSERT_TRUE(group && mergeDown);
    const NodeCollectionPtr interior = interiorOf(group);
    ASSERT_TRUE(bool(interior));
    const NodePtr loadedEdit = interior->getNodeByName(editName);
    const NodePtr loadedOutput = interior->getNodeByName(outputName);
    const NodePtr loadedInput = interior->getNodeByName(inputName);
    ASSERT_TRUE(loadedEdit && loadedOutput && loadedInput);
    EXPECT_EQ(std::string(PLUGINID_NATRON_USDEDITTRANSFORM), loadedEdit->getPluginID());
    EXPECT_EQ(loadedEdit, loadedOutput->getRealInput(0));
    EXPECT_EQ(loadedInput, loadedEdit->getRealInput(0));
    EXPECT_EQ(group, mergeDown->getRealInput(0));

    const KnobStringPtr pattern = patternKnobOf(loadedEdit);
    const KnobDoublePtr translate = translateKnobOf(loadedEdit);
    ASSERT_TRUE(pattern && translate);
    EXPECT_EQ(std::string("/BoxA"), pattern->getValue());
    EXPECT_DOUBLE_EQ(2., translate->getValue(0));
    EXPECT_EQ(loadedEdit, findTransformEdit(group, "/BoxA"));

    PXR_NS::GfVec3d boxA;
    ASSERT_NO_FATAL_FAILURE(readWorldTranslation(mergeDown, "/BoxA", &boxA));
    expectTranslation(PXR_NS::GfVec3d(2., 0., 0.), boxA);
}

TEST_F(EditScopeSpikeTest, APatternWithSpaceSeparatedPathsIsAUnion)
{
    const std::string paths("/BoxA /BoxB");

    PrimSelector::Reach reach;
    std::string error;
    ASSERT_TRUE(PrimSelector::getReach(paths, &reach, &error)) << error;
    EXPECT_TRUE(reach.literalOnly);
    std::vector<std::string> literals = reach.literals;
    std::sort(literals.begin(), literals.end());
    EXPECT_EQ(std::vector<std::string>({ "/BoxA", "/BoxB" }), literals);

    const NodePtr edit = move("/BoxA", PXR_NS::GfVec3d(1., 0., 0.));
    ASSERT_TRUE(bool(edit));
    const KnobStringPtr pattern = patternKnobOf(edit);
    ASSERT_TRUE(bool(pattern));
    pattern->setValue(paths);

    PXR_NS::GfVec3d boxA, boxB;
    ASSERT_NO_FATAL_FAILURE(readWorldTranslation(_mergeDown, "/BoxA", &boxA));
    ASSERT_NO_FATAL_FAILURE(readWorldTranslation(_mergeDown, "/BoxB", &boxB));
    expectTranslation(PXR_NS::GfVec3d(1., 0., 0.), boxA);
    expectTranslation(PXR_NS::GfVec3d(1., 0., 0.), boxB);
}
