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

#include <list>
#include <mutex>
#include <string>
#include <vector>

#include <QFile>
#include <QString>
#include <QTemporaryDir>
#include <QtGlobal>

#include "BaseTest.h"
#include "NativeParity.h"
#include "OfxTestPlugins/natronTest/NatronTestPluginIDs.h"

#include "Engine/AbortableRenderInfo.h"
#include "Engine/AppInstance.h"
#include "Engine/AppManager.h"
#include "Engine/ChoiceOption.h"
#include "Engine/CreateNodeArgs.h"
#include "Engine/EffectInstance.h"
#include "Engine/FrameRenderContext.h"
#include "Engine/GpuPlacement.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/NodeGroup.h"
#include "Engine/Nodes/Filter/Blur.h"
#include "Engine/ParallelRenderArgs.h"
#include "Engine/Project.h"
#include "Engine/RenderScheduler.h"
#include "Engine/RenderStats.h"

NATRON_NAMESPACE_USING

namespace {

const char* const kExecutionBlurPluginID = "Blur";
const char* const kExecutionGradePluginID = "Grade";

NodePtr
createEmptyRootGroup(const ProjectPtr& project)
{
    CreateNodeArgs args(PLUGINID_NATRON_GROUP, project);

    args.setProperty<bool>(kCreateNodeArgsPropNodeGroupDisableCreateInitialNodes, true);
    args.setProperty<bool>(kCreateNodeArgsPropAutoConnect, false);

    return project->getApp()->createNode(args);
}

NodePtr
createInsideGroup(const NodePtr& group,
                  const std::string& pluginID)
{
    NodeCollectionPtr collection = std::dynamic_pointer_cast<NodeCollection>(group->getEffectInstance());

    if (!collection) {
        return NodePtr();
    }
    CreateNodeArgs args(pluginID, collection);
    args.setProperty<bool>(kCreateNodeArgsPropAutoConnect, false);

    return group->getApp()->createNode(args);
}

NodePtr
innerNodeByName(const NodePtr& group,
                const std::string& name)
{
    NodeCollectionPtr collection = std::dynamic_pointer_cast<NodeCollection>(group->getEffectInstance());

    return collection ? collection->getNodeByName(name) : NodePtr();
}

KnobChoicePtr
executionKnobOf(const NodePtr& node)
{
    return node->getEffectInstance()->getKnobByNameAndType<KnobChoice>("execution");
}

void
setExecution(const NodePtr& node,
             const char* id)
{
    KnobChoicePtr knob = executionKnobOf(node);

    if (knob) {
        knob->setValueFromID(id, 0);
    }
}

void
expectExecutionKnob(const NodePtr& node)
{
    KnobChoicePtr knob = executionKnobOf(node);

    ASSERT_TRUE(knob != nullptr);
    EXPECT_EQ(std::string("Execution"), knob->getLabel());
    EXPECT_FALSE(knob->isAnimationEnabled());
    EXPECT_TRUE(knob->isHashExempt());
    EXPECT_EQ(0, knob->getValue());

    const std::vector<ChoiceOption> entries = knob->getEntries_mt_safe();
    ASSERT_EQ(3u, entries.size());
    EXPECT_EQ(std::string("auto"), entries[0].id);
    EXPECT_EQ(std::string("cpu"), entries[1].id);
    EXPECT_EQ(std::string("gpu"), entries[2].id);
    EXPECT_EQ(std::string("Auto"), entries[0].label);
    EXPECT_EQ(std::string("CPU"), entries[1].label);
    EXPECT_EQ(std::string("GPU"), entries[2].label);
    EXPECT_EQ(Node::eExecutionAuto, node->getExecution());
}

bool
placementNeverAvailable()
{
    return false;
}

bool
placementAlwaysAvailable()
{
    return true;
}

// Restores the availability function on scope exit.
struct AvailabilityScope {
    GpuPlacementAvailableFunc saved;

    explicit AvailabilityScope(GpuPlacementAvailableFunc func)
        : saved(setGpuPlacementAvailableFunc(func))
    {
    }

    ~AvailabilityScope()
    {
        setGpuPlacementAvailableFunc(saved);
    }
};

std::mutex gLogMutex;
std::vector<std::string> gLogLines;

void
captureLog(QtMsgType,
           const QMessageLogContext&,
           const QString& message)
{
    std::lock_guard<std::mutex> k(gLogMutex);
    gLogLines.push_back(message.toStdString());
}

// Installs captureLog() and counts the lines that name a forced-GPU fallback.
struct LogCapture {
    QtMessageHandler saved;

    LogCapture()
        : saved(qInstallMessageHandler(captureLog))
    {
        std::lock_guard<std::mutex> k(gLogMutex);
        gLogLines.clear();
    }

    ~LogCapture()
    {
        qInstallMessageHandler(saved);
    }

    static int fallbackLines()
    {
        std::lock_guard<std::mutex> k(gLogMutex);
        int count = 0;
        for (const std::string& line : gLogLines) {
            if (line.find("forced GPU, ran CPU") != std::string::npos) {
                ++count;
            }
        }

        return count;
    }
};

const char* const kFallbackPrefix = "forced GPU, ran CPU: ";

// Builds the frame graph rooted at root and places it as a render does.
bool
placeFrameOf(const NodePtr& root,
             const AppInstancePtr& app)
{
    const double time = 1.;
    AbortableRenderInfoPtr abortInfo = AbortableRenderInfo::create(true, 0);
    RenderStatsPtr stats = std::make_shared<RenderStats>(false);
    ParallelRenderArgsSetter frameArgs(time,
                                       ViewIdx(0),
                                       false /*isRenderUserInteraction*/,
                                       false /*isSequential*/,
                                       abortInfo,
                                       root,
                                       0 /*textureIndex*/,
                                       app->getTimeLine().get(),
                                       NodePtr(),
                                       false /*isAnalysis*/,
                                       false /*draftMode*/,
                                       stats);
    std::shared_ptr<FrameRequestMap> request = std::make_shared<FrameRequestMap>();
    const RectD window(0, 0, 64, 64);
    if (EffectInstance::computeRequestPass(time, ViewIdx(0), 0, window, root, *request) == eStatusFailed) {
        return false;
    }
    frameArgs.updateNodesRequest(*request);

    FrameRenderContextPtr context = FrameRenderContext::create(time,
                                                               ViewIdx(0),
                                                               false /*isRenderUserInteraction*/,
                                                               false /*isSequential*/,
                                                               abortInfo,
                                                               root,
                                                               0 /*textureIndex*/,
                                                               app->getTimeLine().get(),
                                                               NodePtr(),
                                                               false /*isAnalysis*/,
                                                               false /*draftMode*/,
                                                               stats);
    context->setRequest(request);
    FrameGraph graph = RenderScheduler::buildGraph(context, root, time, ViewIdx(0), 0);
    if (graph.tasks.empty()) {
        return false;
    }
    RenderScheduler::pruneBehindCacheHits(graph, context);
    placeRenderGraph(graph, context);

    return true;
}

} // namespace

TEST_F(BaseTest, ExecutionKnobOnBlurGradeAndGroup)
{
    ProjectPtr project = getApp()->getProject();

    NodePtr blur = createNode(QString::fromUtf8(kExecutionBlurPluginID));
    NodePtr grade = createNode(QString::fromUtf8(kExecutionGradePluginID));
    NodePtr group = createEmptyRootGroup(project);

    ASSERT_TRUE(blur != nullptr);
    ASSERT_TRUE(grade != nullptr);
    ASSERT_TRUE(group != nullptr);
    expectExecutionKnob(blur);
    expectExecutionKnob(grade);
    expectExecutionKnob(group);
}

TEST_F(BaseTest, ExecutionKnobAbsentOnViewerAndBackdrop)
{
    NodePtr viewer = createNode(QString::fromUtf8(PLUGINID_NATRON_VIEWER));
    NodePtr backdrop = createNode(QString::fromUtf8(PLUGINID_NATRON_BACKDROP));

    ASSERT_TRUE(viewer != nullptr);
    ASSERT_TRUE(backdrop != nullptr);
    EXPECT_TRUE(executionKnobOf(viewer) == nullptr);
    EXPECT_TRUE(executionKnobOf(backdrop) == nullptr);
    EXPECT_EQ(Node::eExecutionAuto, viewer->getExecution());
    EXPECT_EQ(Node::eExecutionAuto, backdrop->getEffectiveExecution());
}

TEST_F(BaseTest, ExecutionKnobChangeLeavesHashUnchanged)
{
    NodePtr blur = createNode(QString::fromUtf8(kExecutionBlurPluginID));

    ASSERT_TRUE(blur != nullptr);
    const U64 before = blur->getHashValue();
    setExecution(blur, "gpu");
    EXPECT_EQ(Node::eExecutionGpu, blur->getExecution());
    EXPECT_EQ(before, blur->getHashValue());
    setExecution(blur, "cpu");
    EXPECT_EQ(Node::eExecutionCpu, blur->getExecution());
    EXPECT_EQ(before, blur->getHashValue());
}

TEST_F(BaseTest, ExecutionGroupSettingReachesAutoChild)
{
    ProjectPtr project = getApp()->getProject();

    NodePtr group = createEmptyRootGroup(project);
    ASSERT_TRUE(group != nullptr);
    NodePtr child = createInsideGroup(group, kExecutionGradePluginID);
    ASSERT_TRUE(child != nullptr);

    EXPECT_EQ(Node::eExecutionAuto, child->getEffectiveExecution());
    setExecution(group, "gpu");
    EXPECT_EQ(Node::eExecutionAuto, child->getExecution());
    EXPECT_EQ(Node::eExecutionGpu, child->getEffectiveExecution());

    setExecution(child, "cpu");
    EXPECT_EQ(Node::eExecutionCpu, child->getEffectiveExecution());
    EXPECT_EQ(Node::eExecutionGpu, group->getEffectiveExecution());
}

TEST_F(BaseTest, ExecutionChainsThroughNestedGroups)
{
    ProjectPtr project = getApp()->getProject();

    NodePtr outer = createEmptyRootGroup(project);
    ASSERT_TRUE(outer != nullptr);
    NodePtr inner = createInsideGroup(outer, PLUGINID_NATRON_GROUP);
    ASSERT_TRUE(inner != nullptr);
    NodePtr leaf = createInsideGroup(inner, kExecutionGradePluginID);
    ASSERT_TRUE(leaf != nullptr);

    setExecution(outer, "gpu");
    EXPECT_EQ(Node::eExecutionGpu, inner->getEffectiveExecution());
    EXPECT_EQ(Node::eExecutionGpu, leaf->getEffectiveExecution());

    setExecution(inner, "cpu");
    EXPECT_EQ(Node::eExecutionCpu, leaf->getEffectiveExecution());
    EXPECT_EQ(Node::eExecutionGpu, outer->getEffectiveExecution());

    setExecution(inner, "auto");
    EXPECT_EQ(Node::eExecutionGpu, leaf->getEffectiveExecution());
}

TEST_F(BaseTest, ExecutionValueSurvivesProjectReload)
{
    ProjectPtr project = getApp()->getProject();

    NodePtr blur = createNode(QString::fromUtf8(kExecutionBlurPluginID));
    NodePtr group = createEmptyRootGroup(project);

    ASSERT_TRUE(blur != nullptr);
    ASSERT_TRUE(group != nullptr);
    NodePtr child = createInsideGroup(group, kExecutionGradePluginID);
    ASSERT_TRUE(child != nullptr);

    setExecution(blur, "cpu");
    setExecution(group, "gpu");

    const std::string blurName = blur->getScriptName();
    const std::string groupName = group->getScriptName();
    const std::string childName = child->getScriptName();

    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString dirPath = tmp.path() + QLatin1Char('/');
    const QString fileName = QString::fromUtf8("execution.ntpz");

    QString savedFilePath;
    ASSERT_TRUE(project->saveProject(dirPath, fileName, &savedFilePath));
    ASSERT_TRUE(QFile::exists(savedFilePath));

    project->reset(false, true);

    ASSERT_TRUE(project->loadProject(dirPath, fileName));

    NodePtr blur2 = project->getNodeByName(blurName);
    NodePtr group2 = project->getNodeByName(groupName);

    ASSERT_TRUE(blur2 != nullptr);
    ASSERT_TRUE(group2 != nullptr);
    NodePtr child2 = innerNodeByName(group2, childName);
    ASSERT_TRUE(child2 != nullptr);

    EXPECT_EQ(Node::eExecutionCpu, blur2->getExecution());
    EXPECT_EQ(Node::eExecutionGpu, group2->getExecution());
    EXPECT_EQ(Node::eExecutionAuto, child2->getExecution());
    EXPECT_EQ(Node::eExecutionGpu, child2->getEffectiveExecution());
}

TEST_F(BaseTest, ForcedGpuWithoutDeviceRecordsFallbackAndLogsOnce)
{
    AvailabilityScope unavailable(nullptr);
    LogCapture capture;

    NodePtr source = createNode(QString::fromUtf8(kNatronTestGeneratorPluginID));
    NodePtr blur = createNode(QString::fromUtf8(kExecutionBlurPluginID));
    ASSERT_TRUE(source != nullptr);
    ASSERT_TRUE(blur != nullptr);
    // The log remembers every (node, text) for the whole process, so a name no earlier run or test used keeps this
    // test's count its own under --gtest_repeat and shuffling.
    static int runs = 0;
    blur->setScriptName("ExecutionLogOnceBlur" + std::to_string(++runs));
    ASSERT_TRUE(setKnobValues(blur, kBlurParamSize, { 5., 5. }));
    connectNodes(source, blur, 0, true);

    int changes = 0;
    QObject::connect(blur.get(), &Node::forcedGpuFallbackChanged, [&changes]() {
        ++changes;
    });

    setExecution(blur, "gpu");
    EXPECT_EQ(std::string(), blur->getForcedGpuFallbackText());
    ASSERT_TRUE(placeFrameOf(blur, getApp()));
    EXPECT_EQ(std::string(kFallbackPrefix) + "no GPU device", blur->getForcedGpuFallbackText());
    EXPECT_EQ(1, changes);
    EXPECT_EQ(1, LogCapture::fallbackLines());

    ASSERT_TRUE(placeFrameOf(blur, getApp()));
    EXPECT_EQ(std::string(kFallbackPrefix) + "no GPU device", blur->getForcedGpuFallbackText());
    EXPECT_EQ(1, changes);
    EXPECT_EQ(1, LogCapture::fallbackLines());

    setExecution(blur, "auto");
    EXPECT_EQ(std::string(), blur->getForcedGpuFallbackText());
    EXPECT_EQ(2, changes);
    ASSERT_TRUE(placeFrameOf(blur, getApp()));
    EXPECT_EQ(std::string(), blur->getForcedGpuFallbackText());
    EXPECT_EQ(2, changes);
}

TEST_F(BaseTest, ForcedGpuOnNodeWithoutGpuPathRecordsReason)
{
    AvailabilityScope available(&placementAlwaysAvailable);

    NodePtr source = createNode(QString::fromUtf8(kNatronTestGeneratorPluginID));
    ASSERT_TRUE(source != nullptr);

    setExecution(source, "gpu");
    ASSERT_TRUE(placeFrameOf(source, getApp()));
    const std::string text = source->getForcedGpuFallbackText();
    const std::string prefix = std::string(kFallbackPrefix) + "no GPU path";
    EXPECT_EQ(prefix, text.substr(0, prefix.size()));

    setExecution(source, "cpu");
    EXPECT_EQ(std::string(), source->getForcedGpuFallbackText());
}

TEST_F(BaseTest, AutoAndCpuNodesNeverRecordForcedGpuFallback)
{
    for (int available = 0; available < 2; ++available) {
        AvailabilityScope scope(available ? &placementAlwaysAvailable : &placementNeverAvailable);

        NodePtr source = createNode(QString::fromUtf8(kNatronTestGeneratorPluginID));
        NodePtr blur = createNode(QString::fromUtf8(kExecutionBlurPluginID));
        ASSERT_TRUE(source != nullptr);
        ASSERT_TRUE(blur != nullptr);
        ASSERT_TRUE(setKnobValues(blur, kBlurParamSize, { 5., 5. }));
        connectNodes(source, blur, 0, true);

        ASSERT_TRUE(placeFrameOf(blur, getApp()));
        EXPECT_EQ(std::string(), blur->getForcedGpuFallbackText());
        EXPECT_EQ(std::string(), source->getForcedGpuFallbackText());

        setExecution(blur, "cpu");
        ASSERT_TRUE(placeFrameOf(blur, getApp()));
        EXPECT_EQ(std::string(), blur->getForcedGpuFallbackText());
    }
}

TEST_F(BaseTest, ForcedGpuFallbackClearsWhenExecutionLeavesGpu)
{
    ProjectPtr project = getApp()->getProject();

    NodePtr group = createEmptyRootGroup(project);
    ASSERT_TRUE(group != nullptr);
    NodePtr child = createInsideGroup(group, kExecutionGradePluginID);
    ASSERT_TRUE(child != nullptr);

    int changes = 0;
    QObject::connect(child.get(), &Node::forcedGpuFallbackChanged, [&changes]() {
        ++changes;
    });

    setExecution(group, "gpu");
    child->setForcedGpuPlacementFallback("no GPU path");
    child->setForcedGpuRuntimeFallback("device lost");
    EXPECT_EQ(std::string(kFallbackPrefix) + "no GPU path", child->getForcedGpuFallbackText());
    const int afterSet = changes;

    child->setForcedGpuPlacementFallback(std::string());
    EXPECT_EQ(std::string(kFallbackPrefix) + "device lost", child->getForcedGpuFallbackText());
    EXPECT_EQ(afterSet + 1, changes);

    setExecution(group, "cpu");
    EXPECT_EQ(std::string(), child->getForcedGpuFallbackText());
    EXPECT_EQ(afterSet + 2, changes);
}

TEST_F(BaseTest, ChildFallbackNotifiesEveryEnclosingGroup)
{
    ProjectPtr project = getApp()->getProject();

    NodePtr outer = createEmptyRootGroup(project);
    ASSERT_TRUE(outer != nullptr);
    NodePtr inner = createInsideGroup(outer, PLUGINID_NATRON_GROUP);
    ASSERT_TRUE(inner != nullptr);
    NodePtr leaf = createInsideGroup(inner, kExecutionGradePluginID);
    ASSERT_TRUE(leaf != nullptr);

    int outerChanges = 0;
    int innerChanges = 0;
    int leafChanges = 0;
    QObject::connect(outer.get(), &Node::descendantForcedGpuFallbackChanged, [&outerChanges]() {
        ++outerChanges;
    });
    QObject::connect(inner.get(), &Node::descendantForcedGpuFallbackChanged, [&innerChanges]() {
        ++innerChanges;
    });
    QObject::connect(leaf.get(), &Node::descendantForcedGpuFallbackChanged, [&leafChanges]() {
        ++leafChanges;
    });

    leaf->setForcedGpuPlacementFallback("no GPU device");
    EXPECT_EQ(1, outerChanges);
    EXPECT_EQ(1, innerChanges);
    EXPECT_EQ(0, leafChanges);

    leaf->setForcedGpuPlacementFallback("no GPU device");
    EXPECT_EQ(1, outerChanges);

    leaf->setForcedGpuRuntimeFallback("device lost");
    EXPECT_EQ(1, outerChanges);

    leaf->deactivate(std::list<NodePtr>(), false, false, true, false);
    EXPECT_EQ(2, outerChanges);
    EXPECT_EQ(2, innerChanges);

    leaf->activate(std::list<NodePtr>(), false, false);
    EXPECT_EQ(3, outerChanges);
    EXPECT_EQ(3, innerChanges);

    inner->setForcedGpuPlacementFallback("group reason");
    EXPECT_EQ(4, outerChanges);
    EXPECT_EQ(3, innerChanges);
}
