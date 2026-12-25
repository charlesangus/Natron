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

#include <atomic>
#include <chrono>
#include <cstddef>
#include <functional>
#include <list>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

#include <QCoreApplication>
#include <QObject>
#include <QString>
#include <QTemporaryDir>
#include <QThread>

#include <gtest/gtest.h>

#include "BaseTest.h"
#include "TestBuiltInPlugins.h"

#include "Engine/AppInstance.h"
#include "Engine/CreateNodeArgs.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/NodeGroup.h"
#include "Engine/Nodes/Geometry/GeoKernelGraph.h"
#include "Engine/Nodes/Network/CurveNet/CurveKernelGraph.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetCookScheduler.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetNode.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetOutput.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetPortTypes.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetwork.h"
#include "Engine/Nodes/Network/Kernel/KernelContextNodes.h"
#include "Engine/Nodes/Network/Kernel/KernelGroup.h"
#include "Engine/Nodes/Network/NetworkBuilder.h"
#include "Engine/Nodes/Scene/Shaders/ShaderOutput.h"
#include "Engine/Nodes/Scene/USDMaterialBuilder.h"
#include "Engine/Project.h"

#include "Serialization/ProjectBundleTestHelpers.h"

NATRON_NAMESPACE_ENTER

namespace {

const char* const kNetworkTestPluginID = "test.natron.network.CurveNetwork";
const char* const kShaderPluginID = "cycles_principled_bsdf";

// Cooks one curve, "out": gain plus the first curve of input a. A negative gain fails.
class NetworkTestNode
    : public CurveNetNode {
public:
    static EffectInstance* build(NodePtr node)
    {
        return new NetworkTestNode(node);
    }

    explicit NetworkTestNode(NodePtr node)
        : CurveNetNode(node)
        , cookedOnMainThread(false)
    {
    }

    virtual bool cook(const CurveNetCookContext& context,
                      CurveNetSampleSet* out,
                      std::string* error) OVERRIDE
    {
        cookedOnMainThread = cookedOnMainThread || (QThread::currentThread() == qApp->thread());
        CurveNetKnobValues gain;
        if (!sampleKnob(context, getAttributeKnob("gain"), 0, &gain, error)) {
            return false;
        }
        if (gain[0] < 0.) {
            *error = (gain[0] < -10.) ? "gain is far below zero" : "gain is negative";

            return false;
        }
        const CurveNetSampleSetConstPtr in = context.input(0);
        CurveNetDescription curve = context.describeCurve("out");
        for (std::size_t i = 0; i < context.sampleCount(); ++i) {
            const double upstream = (in && (in->curveCount() > 0)) ? in->curve(0).sample(context.sampleFrame(i)) : 0.;
            curve.samples.push_back(gain[i] + upstream);
        }

        return out->addCurve(std::move(curve), error);
    }

    std::atomic<bool> cookedOnMainThread;
};

NetworkAttribute
networkTestInput(const std::string& name)
{
    NetworkAttribute attribute;

    attribute.name = name;
    attribute.label = name;
    attribute.page = "Main";
    attribute.linkable = true;
    attribute.portOnly = true;
    attribute.port.attribute = name;
    attribute.port.type = kCurveNetPortType;
    attribute.port.typeClass = PortTypeClass::Curve;
    attribute.port.page = "Main";

    return attribute;
}

NetworkNodeLayout
networkTestLayout()
{
    NetworkNodeLayout layout;

    layout.pluginId = kNetworkTestPluginID;
    layout.label = "Test Curve Network Node";
    layout.grouping = "Test/Network";
    layout.targets = { kCurveNetTarget };
    layout.pages = { "Main" };
    NetworkAttribute gain;
    gain.name = "gain";
    gain.label = "Gain";
    gain.page = "Main";
    gain.knob = NetworkKnobKind::Double;
    gain.defaults = { 1. };
    layout.attributes = { gain, networkTestInput("a"), networkTestInput("b") };
    layout.defaultPorts = { "a", "b" };
    OutputPortDescriptor out;
    out.name = "out";
    out.type = kCurveNetPortType;
    out.typeClass = PortTypeClass::Curve;
    layout.outputs = { out };
    CurveNetNode::addCurvePage(&layout);
    layout.buildEffect = &NetworkTestNode::build;

    return layout;
}

void
registerNetworkTestPluginOnce()
{
    static std::once_flag once;

    std::call_once(once, []() {
        const NetworkNodeLayout* layout = NetworkNode::addLayout(networkTestLayout());
        testRegisteredPluginIds().insert(layout->pluginId);
        (void)NetworkNode::registerPlugin(*layout);
    });
}

} // namespace

NATRON_NAMESPACE_EXIT

NATRON_NAMESPACE_USING

class CurveNetworkTest
    : public BaseTest {
protected:
    virtual void SetUp() OVERRIDE
    {
        registerNetworkTestPluginOnce();
        BaseTest::SetUp();
        getApp()->getProject()->reset(false, true);
        _container = create(PLUGINID_NATRON_CURVENETWORK, getApp()->getProject());
        _output = networkOf(_container) ? networkOf(_container)->getResultNode() : NodePtr();
    }

    virtual void TearDown() OVERRIDE
    {
        _first.reset();
        _second.reset();
        _output.reset();
        _container.reset();
        getApp()->getProject()->reset(false, true);
        BaseTest::TearDown();
    }

    NodePtr create(const std::string& pluginId,
                   const NodeCollectionPtr& collection)
    {
        CreateNodeArgs args(pluginId, collection);
        args.setProperty<bool>(kCreateNodeArgsPropAutoConnect, false);
        args.setProperty<bool>(kCreateNodeArgsPropAddUndoRedoCommand, false);
        args.setProperty<bool>(kCreateNodeArgsPropSettingsOpened, false);
        args.setProperty<bool>(kCreateNodeArgsPropAllowNonUserCreatablePlugins, true);

        return getApp()->createNode(args);
    }

    NodePtr createInside(const std::string& pluginId)
    {
        return create(pluginId, std::dynamic_pointer_cast<NodeCollection>(_container->getEffectInstance()));
    }

    static CurveNetwork* networkOf(const NodePtr& node)
    {
        return node ? dynamic_cast<CurveNetwork*>(node->getEffectInstance().get()) : nullptr;
    }

    static NetworkNode* effectOf(const NodePtr& node)
    {
        return node ? dynamic_cast<NetworkNode*>(node->getEffectInstance().get()) : nullptr;
    }

    static void setGain(const NodePtr& node,
                        double gain)
    {
        KnobDouble* const knob = dynamic_cast<KnobDouble*>(effectOf(node)->getAttributeKnob("gain").get());
        ASSERT_TRUE(knob != nullptr);
        knob->setValue(gain);
    }

    static bool connect(const NodePtr& upstream,
                        const NodePtr& downstream,
                        int input = 0)
    {
        return effectOf(downstream)->connectPort(input, upstream, std::string());
    }

    CurveNetCookScheduler& scheduler()
    {
        return *getApp()->getCurveNetCookScheduler();
    }

    // Runs the event loop until done() holds. The limit only ends a test that would hang.
    static bool pumpUntil(const std::function<bool()>& done)
    {
        const std::chrono::steady_clock::time_point limit = std::chrono::steady_clock::now() + std::chrono::seconds(60);
        while (!done()) {
            if (std::chrono::steady_clock::now() > limit) {
                return false;
            }
            QCoreApplication::processEvents();
            QThread::msleep(1);
        }

        return true;
    }

    static void pumpPosted()
    {
        for (int i = 0; i < 20; ++i) {
            QCoreApplication::processEvents();
        }
    }

    // The Output's published first sample once it is up to date, -1 for a set with no curve and
    // -2 for none. Nothing here subscribes: the container keeps its Output cooked.
    double cookedValue()
    {
        pumpPosted();
        EXPECT_TRUE(pumpUntil([this]() { return !scheduler().published(_output).cooking; }));
        const CurveNetSampleSetConstPtr set = scheduler().published(_output).set;
        if (!set) {
            return -2.;
        }

        return (set->curveCount() > 0) ? set->curve(0).samples().front() : -1.;
    }

    static std::string messageOf(const NodePtr& node)
    {
        QString message;
        int type = 0;
        node->getPersistentMessage(&message, &type, false);

        return message.toStdString();
    }

    // first feeds second, second feeds the Output; the set cooked is "out" = gain of first + gain of second.
    void buildChain(double firstGain,
                    double secondGain)
    {
        _first = createInside(kNetworkTestPluginID);
        _second = createInside(kNetworkTestPluginID);
        ASSERT_TRUE(effectOf(_first) && effectOf(_second) && effectOf(_output));
        setGain(_first, firstGain);
        setGain(_second, secondGain);
        ASSERT_TRUE(connect(_first, _second));
        ASSERT_TRUE(connect(_second, _output));
    }

    static NodePtr innerByScriptName(const NodePtr& container,
                                     const std::string& scriptName)
    {
        CurveNetwork* const network = networkOf(container);
        if (!network) {
            return NodePtr();
        }
        for (const NodePtr& node : network->getNodes()) {
            if (node->getScriptName() == scriptName) {
                return node;
            }
        }

        return NodePtr();
    }

    // Saves the project, resets it and loads the file back, then points the fixture at the loaded
    // network. With dropCooks the cooked sets are forgotten in between, as in a new session.
    bool saveAndReload(bool dropCooks,
                       std::string* yaml = nullptr)
    {
        const std::string name = _container->getScriptName();
        const std::string firstName = _first ? _first->getScriptName() : std::string();
        const std::string secondName = _second ? _second->getScriptName() : std::string();
        const ProjectPtr project = getApp()->getProject();
        QTemporaryDir tmp;
        if (!tmp.isValid()) {
            return false;
        }
        const QString fileName = QString::fromUtf8("curvenetwork.ntpz");
        if (!saveProjectBundle(project, tmp, fileName, yaml)) {
            return false;
        }
        _first.reset();
        _second.reset();
        _output.reset();
        _container.reset();
        if (dropCooks) {
            scheduler().cancelAllAndWait();
        }
        project->reset(false, true);
        if (!project->loadProject(tmp.path() + QLatin1Char('/'), fileName)) {
            return false;
        }
        _container = project->getNodeByName(name);
        if (!networkOf(_container)) {
            return false;
        }
        _output = networkOf(_container)->getResultNode();
        _first = innerByScriptName(_container, firstName);
        _second = innerByScriptName(_container, secondName);

        return bool(_output);
    }

    NodePtr _container;
    NodePtr _output;
    NodePtr _first;
    NodePtr _second;
};

TEST_F(CurveNetworkTest, CreatesOneOutput)
{
    CurveNetwork* const network = networkOf(_container);
    ASSERT_TRUE(network != nullptr);
    ASSERT_TRUE(bool(_output));

    EXPECT_EQ(PLUGINID_CURVE_OUTPUT, _output->getPluginID());
    EXPECT_EQ(2u, network->getNodes().size());
    ASSERT_TRUE(network->getCurveViewerNode() != nullptr);
    EXPECT_EQ(1u, network->getResultNodes().size());
    EXPECT_EQ(0, _container->getNInputs());
    EXPECT_EQ(eDataKindNetwork, network->getOutputDataKind());
    EXPECT_EQ(std::vector<std::string>({ kCurveNetTarget }), network->getTargets());
    std::list<std::string> grouping;
    network->getPluginGrouping(&grouping);
    EXPECT_EQ(std::list<std::string>({ PLUGIN_GROUP_OTHER }), grouping);

    network->populateNewGraph();
    EXPECT_EQ(2u, network->getNodes().size());

    // Nothing connected is an empty set, not an error.
    EXPECT_EQ(-1., cookedValue());
    EXPECT_FALSE(_output->hasPersistentMessage());
    EXPECT_FALSE(_container->hasPersistentMessage());
}

TEST_F(CurveNetworkTest, OutputCannotBeDeletedOrDuplicated)
{
    CurveNetwork* const network = networkOf(_container);
    ASSERT_TRUE(network != nullptr);
    ASSERT_TRUE(effectOf(_output) != nullptr);

    EXPECT_FALSE(effectOf(_output)->isUserDeletable());
    std::string reason;
    EXPECT_TRUE(network->refusesNewNode(PLUGINID_CURVE_OUTPUT, &reason));
    EXPECT_FALSE(reason.empty());
    EXPECT_FALSE(bool(createInside(PLUGINID_CURVE_OUTPUT)));
    EXPECT_EQ(2u, network->getNodes().size());
    EXPECT_EQ(_output, network->getResultNode());

    const NodePtr inner = createInside(kNetworkTestPluginID);
    ASSERT_TRUE(effectOf(inner) != nullptr);
    EXPECT_TRUE(effectOf(inner)->isUserDeletable());
}

TEST_F(CurveNetworkTest, RefusesShaderAndKernelNodes)
{
    CurveNetwork* const network = networkOf(_container);
    ASSERT_TRUE(network != nullptr);

    const std::vector<std::string> refused = { kShaderPluginID, PLUGINID_NATRON_SHADEROUTPUT, PLUGINID_KERNEL_READATTRIBUTE, PLUGINID_KERNEL_OUTPUT,
                                               PLUGINID_NATRON_INPUT, PLUGINID_NATRON_CURVENETWORK };
    for (const std::string& pluginId : refused) {
        std::string reason;
        EXPECT_TRUE(network->refusesNewNode(pluginId, &reason)) << pluginId;
        EXPECT_FALSE(reason.empty()) << pluginId;
        EXPECT_FALSE(bool(createInside(pluginId))) << pluginId;
    }
    EXPECT_EQ(2u, network->getNodes().size());

    EXPECT_FALSE(network->refusesNewNode(kNetworkTestPluginID, nullptr));
    EXPECT_TRUE(bool(createInside(kNetworkTestPluginID)));
    EXPECT_TRUE(bool(createInside(PLUGINID_NATRON_DOT)));
}

TEST_F(CurveNetworkTest, InnerEditChangesContainerHash)
{
    const NodePtr first = createInside(kNetworkTestPluginID);
    const NodePtr second = createInside(kNetworkTestPluginID);
    ASSERT_TRUE(effectOf(first) && effectOf(second) && effectOf(_output));

    const U64 unconnected = _container->getContentHash();
    ASSERT_TRUE(connect(second, _output));
    const U64 connected = _container->getContentHash();
    EXPECT_NE(unconnected, connected);
    ASSERT_TRUE(connect(first, second));
    const U64 chained = _container->getContentHash();
    EXPECT_NE(connected, chained);

    setGain(first, 2.);
    EXPECT_NE(chained, _container->getContentHash());
    setGain(first, 1.);
    EXPECT_EQ(chained, _container->getContentHash());

    first->setNodeDisabled(true);
    EXPECT_NE(chained, _container->getContentHash());
    first->setNodeDisabled(false);
    EXPECT_EQ(chained, _container->getContentHash());
}

TEST_F(CurveNetworkTest, DisabledNodePassesThrough)
{
    const NodePtr source = createInside(kNetworkTestPluginID);
    const NodePtr other = createInside(kNetworkTestPluginID);
    const NodePtr middle = createInside(kNetworkTestPluginID);
    ASSERT_TRUE(effectOf(source) && effectOf(other) && effectOf(middle) && effectOf(_output));
    setGain(source, 2.);
    setGain(other, 50.);
    setGain(middle, 100.);
    ASSERT_TRUE(connect(source, middle, 0));
    ASSERT_TRUE(connect(other, middle, 1));
    ASSERT_TRUE(connect(middle, _output));
    ASSERT_EQ(102., cookedValue());
    const CurveNetSampleSetConstPtr enabledSet = scheduler().published(_output).set;
    const U64 enabledHash = middle->getContentHash();

    middle->setNodeDisabled(true);
    EXPECT_NE(enabledHash, middle->getContentHash());
    EXPECT_EQ(2., cookedValue());
    // The very set of the input, found by a render thread under the disabled node too.
    const CurveNetSampleSetConstPtr sourceSet = scheduler().lookup(source);
    ASSERT_TRUE(bool(sourceSet));
    EXPECT_EQ(sourceSet, scheduler().published(_output).set);
    EXPECT_EQ(sourceSet, scheduler().lookup(middle));
    EXPECT_EQ(sourceSet, scheduler().lookup(_output));

    // An edit upstream still arrives.
    setGain(source, 3.);
    EXPECT_EQ(3., cookedValue());
    setGain(source, 2.);
    EXPECT_EQ(2., cookedValue());

    // A bad value on a disabled node does not matter.
    setGain(middle, -1.);
    EXPECT_EQ(2., cookedValue());
    EXPECT_TRUE(scheduler().published(_output).error.empty());
    setGain(middle, 100.);

    // Back on, the set cooked before is found again.
    middle->setNodeDisabled(false);
    EXPECT_EQ(enabledHash, middle->getContentHash());
    EXPECT_EQ(102., cookedValue());
    EXPECT_EQ(enabledSet, scheduler().published(_output).set);

    // With no input there is nothing to pass.
    middle->setNodeDisabled(true);
    source->setNodeDisabled(true);
    EXPECT_EQ(-1., cookedValue());
    source->setNodeDisabled(false);
    middle->setNodeDisabled(false);
    EXPECT_EQ(102., cookedValue());

    // The container disables all it holds.
    _container->setNodeDisabled(true);
    EXPECT_EQ(-1., cookedValue());
    _container->setNodeDisabled(false);
    EXPECT_EQ(102., cookedValue());
}

TEST_F(CurveNetworkTest, InnerErrorShownOnContainer)
{
    const NodePtr first = createInside(kNetworkTestPluginID);
    const NodePtr second = createInside(kNetworkTestPluginID);
    ASSERT_TRUE(effectOf(first) && effectOf(second) && effectOf(_output));
    ASSERT_TRUE(connect(first, second));
    ASSERT_TRUE(connect(second, _output));
    ASSERT_EQ(2., cookedValue());

    int changes = 0;
    bool onMainThread = true;
    const QMetaObject::Connection connection = QObject::connect(_container.get(), &Node::persistentMessageChanged, _container.get(), [&]() {
        ++changes;
        onMainThread = onMainThread && (QThread::currentThread() == qApp->thread()); }, Qt::DirectConnection);

    const std::string prefix = first->getLabel_mt_safe() + ": ";
    setGain(first, -1.);
    ASSERT_TRUE(pumpUntil([&]() { return _container->hasPersistentMessage(); }));
    EXPECT_EQ(prefix + "gain is negative", messageOf(_container));
    EXPECT_EQ("gain is negative", messageOf(first));
    EXPECT_FALSE(second->hasPersistentMessage());
    EXPECT_FALSE(_output->hasPersistentMessage());

    setGain(first, -20.);
    ASSERT_TRUE(pumpUntil([&]() { return messageOf(_container) == prefix + "gain is far below zero"; }));
    EXPECT_EQ("gain is far below zero", messageOf(first));

    // Fixing the first failure uncovers the next.
    setGain(second, -1.);
    setGain(first, 1.);
    ASSERT_TRUE(pumpUntil([&]() { return messageOf(_container) == second->getLabel_mt_safe() + ": gain is negative"; }));
    EXPECT_FALSE(first->hasPersistentMessage());

    setGain(second, 1.);
    ASSERT_TRUE(pumpUntil([&]() { return !_container->hasPersistentMessage(); }));
    EXPECT_FALSE(second->hasPersistentMessage());
    EXPECT_EQ(2., cookedValue());

    // In background mode a node signals that its message was cleared, but not that one was posted.
    EXPECT_GE(changes, 1);
    EXPECT_TRUE(onMainThread);
    EXPECT_FALSE(static_cast<NetworkTestNode*>(first->getEffectInstance().get())->cookedOnMainThread.load());
    QObject::disconnect(connection);

    // A message something else posted since is not cleared with the error.
    setGain(first, -1.);
    ASSERT_TRUE(pumpUntil([&]() { return _container->hasPersistentMessage(); }));
    _container->setPersistentMessage(eMessageTypeWarning, "unrelated");
    setGain(first, 1.);
    EXPECT_EQ(2., cookedValue());
    pumpPosted();
    EXPECT_EQ("unrelated", messageOf(_container));
}

TEST_F(CurveNetworkTest, ReadsThroughDots)
{
    const NodePtr source = createInside(kNetworkTestPluginID);
    const NodePtr dot = createInside(PLUGINID_NATRON_DOT);
    ASSERT_TRUE(effectOf(source) && dot && effectOf(_output));
    setGain(source, 4.);
    ASSERT_TRUE(dot->connectInput(source, 0));
    ASSERT_TRUE(_output->connectInput(dot, 0));

    EXPECT_EQ(4., cookedValue());
    setGain(source, 5.);
    EXPECT_EQ(5., cookedValue());
}

TEST_F(CurveNetworkTest, OutputCooksACopyOfItsInput)
{
    CurveNetOutput* const output = _output ? dynamic_cast<CurveNetOutput*>(_output->getEffectInstance().get()) : nullptr;
    ASSERT_TRUE(output != nullptr);

    CurveNetDescription description;
    description.name = "x";
    description.startFrame = 5.;
    description.sampleRate = 48.;
    description.interpolation = CurveNetInterpolation::Cubic;
    description.extendRight = CurveNetExtend::Mirror;
    description.defaultValue = 7.;
    for (int i = 0; i < 3000; ++i) {
        description.samples.push_back(i * 0.5);
    }
    const std::vector<double> samples = description.samples;
    const std::shared_ptr<CurveNetSampleSet> in = std::make_shared<CurveNetSampleSet>();
    std::string error;
    ASSERT_TRUE(in->addCurve(std::move(description), &error));

    CurveNetSampleSet out;
    ASSERT_TRUE(output->cook(CurveNetCookContext(CurveNetCookSettings(), { in }), &out, &error));
    ASSERT_EQ(1u, out.curveCount());
    const CurveNetSampleSet::SampledCurve& curve = out.curve(0);
    EXPECT_EQ("x", curve.name());
    EXPECT_EQ(5., curve.startFrame());
    EXPECT_EQ(48., curve.sampleRate());
    EXPECT_TRUE(curve.interpolation() == CurveNetInterpolation::Cubic);
    EXPECT_TRUE(curve.extendRight() == CurveNetExtend::Mirror);
    EXPECT_EQ(7., curve.defaultValue());
    EXPECT_EQ(samples, curve.samples());

    CurveNetSampleSet unconnected;
    ASSERT_TRUE(output->cook(CurveNetCookContext(CurveNetCookSettings()), &unconnected, &error));
    EXPECT_EQ(0u, unconnected.curveCount());
}

TEST_F(CurveNetworkTest, SaveLoadRestoresGraphAndKey)
{
    buildChain(2., 3.);
    ASSERT_EQ(5., cookedValue());
    const U64 containerHash = _container->getContentHash();
    const U64 outputHash = _output->getContentHash();
    const U64 firstHash = _first->getContentHash();
    const U64 secondHash = _second->getContentHash();
    const std::string firstName = _first->getScriptName();
    const std::string secondName = _second->getScriptName();
    const std::string outputName = _output->getScriptName();
    EXPECT_NE(firstHash, secondHash);

    ASSERT_TRUE(saveAndReload(false));
    ASSERT_TRUE(bool(_first) && bool(_second));
    CurveNetwork* const network = networkOf(_container);
    EXPECT_EQ(4u, network->getNodes().size());
    EXPECT_EQ(1u, network->getResultNodes().size());
    EXPECT_EQ(PLUGINID_CURVE_OUTPUT, _output->getPluginID());
    EXPECT_EQ(outputName, _output->getScriptName());
    EXPECT_EQ(_second, _output->getRealInput(0));
    EXPECT_EQ(_first, _second->getRealInput(0));
    EXPECT_FALSE(bool(_first->getRealInput(0)));
    EXPECT_FALSE(bool(_second->getRealInput(1)));

    EXPECT_EQ(firstHash, _first->getContentHash());
    EXPECT_EQ(secondHash, _second->getContentHash());
    EXPECT_EQ(outputHash, _output->getContentHash());
    EXPECT_EQ(containerHash, _container->getContentHash());
    EXPECT_EQ(5., cookedValue());
    EXPECT_FALSE(_container->hasPersistentMessage());
}

TEST_F(CurveNetworkTest, CacheNotSaved)
{
    buildChain(1000.25, 234.);
    ASSERT_EQ(1234.25, cookedValue());
    const CurveNetSampleSetConstPtr before = scheduler().published(_output).set;
    ASSERT_TRUE(bool(before));
    ASSERT_EQ(1u, before->curveCount());
    const std::vector<double> samples = before->curve(0).samples();
    EXPECT_GT(scheduler().cache().entryCount(), 0u);
    const U64 key = _output->getContentHash();

    std::string yaml;
    ASSERT_TRUE(saveAndReload(true, &yaml));
    EXPECT_EQ(std::string::npos, yaml.find("1234.25"));
    EXPECT_EQ(key, _output->getContentHash());

    // Cooks start from the event loop, so nothing is cooked or cached right after the load.
    EXPECT_EQ(0u, scheduler().cache().entryCount());
    EXPECT_FALSE(bool(scheduler().lookup(_output)));

    EXPECT_EQ(1234.25, cookedValue());
    const CurveNetSampleSetConstPtr after = scheduler().published(_output).set;
    ASSERT_TRUE(bool(after));
    ASSERT_EQ(1u, after->curveCount());
    EXPECT_EQ(samples, after->curve(0).samples());
    EXPECT_EQ(key, _output->getContentHash());
    EXPECT_TRUE(bool(scheduler().lookup(_output)));
}

TEST_F(CurveNetworkTest, RangeChangeRekeysAfterLoad)
{
    buildChain(2., 3.);
    KnobChoice* const range = dynamic_cast<KnobChoice*>(effectOf(_second)->getAttributeKnob(kCurveNetNodeParamRange).get());
    KnobDouble* const start = dynamic_cast<KnobDouble*>(effectOf(_second)->getAttributeKnob(kCurveNetNodeParamStart).get());
    KnobDouble* const end = dynamic_cast<KnobDouble*>(effectOf(_second)->getAttributeKnob(kCurveNetNodeParamEnd).get());
    ASSERT_TRUE(range != nullptr && start != nullptr && end != nullptr);
    range->setValue((int)CurveNetRangeMode::Custom);
    start->setValue(1.);
    end->setValue(10.);
    ASSERT_EQ(5., cookedValue());
    const std::size_t shortCount = scheduler().published(_output).set->curve(0).samples().size();
    const U64 shortKey = _container->getContentHash();

    ASSERT_TRUE(saveAndReload(true));
    ASSERT_TRUE(bool(_second));
    EXPECT_EQ(shortKey, _container->getContentHash());
    EXPECT_EQ(5., cookedValue());
    const CurveNetSampleSetConstPtr shortSet = scheduler().published(_output).set;
    ASSERT_TRUE(bool(shortSet));
    EXPECT_EQ(shortCount, shortSet->curve(0).samples().size());

    KnobDouble* const loadedEnd = dynamic_cast<KnobDouble*>(effectOf(_second)->getAttributeKnob(kCurveNetNodeParamEnd).get());
    ASSERT_TRUE(loadedEnd != nullptr);
    EXPECT_EQ(10., loadedEnd->getValue());
    loadedEnd->setValue(20.);
    EXPECT_NE(shortKey, _container->getContentHash());
    EXPECT_EQ(5., cookedValue());
    const CurveNetSampleSetConstPtr longSet = scheduler().published(_output).set;
    ASSERT_TRUE(bool(longSet));
    EXPECT_GT(longSet->curve(0).samples().size(), shortCount);

    loadedEnd->setValue(10.);
    EXPECT_EQ(shortKey, _container->getContentHash());
    EXPECT_EQ(5., cookedValue());
    EXPECT_EQ(shortSet, scheduler().published(_output).set);
}

TEST_F(CurveNetworkTest, CopyPasteCooksEqual)
{
    buildChain(2., 3.);
    ASSERT_EQ(5., cookedValue());
    const CurveNetSampleSetConstPtr original = scheduler().published(_output).set;
    ASSERT_TRUE(bool(original));
    const U64 containerHash = _container->getContentHash();
    const U64 outputHash = _output->getContentHash();

    Serialization::NodeSerializationPtr copy = std::make_shared<Serialization::NodeSerialization>();
    _container->toSerialization(copy.get(), false);
    CreateNodeArgs args(copy->pluginID, getApp()->getProject());
    args.setProperty<Serialization::NodeSerializationPtr>(kCreateNodeArgsPropNodeSerialization, copy);
    args.setProperty<bool>(kCreateNodeArgsPropAutoConnect, false);
    args.setProperty<bool>(kCreateNodeArgsPropAddUndoRedoCommand, false);
    args.setProperty<bool>(kCreateNodeArgsPropSettingsOpened, false);
    args.setProperty<bool>(kCreateNodeArgsPropAllowNonUserCreatablePlugins, true);
    const NodePtr pasted = getApp()->createNode(args);
    ASSERT_TRUE(bool(pasted));
    ASSERT_TRUE(pasted != _container);
    const NodeGroupPtr pastedGroup = std::dynamic_pointer_cast<NodeGroup>(pasted->getEffectInstance());
    ASSERT_TRUE(bool(pastedGroup));
    std::map<std::string, bool> moduleUpdatesProcessed;
    EXPECT_TRUE(NodeCollection::restoreFromSerialization(copy->children, pastedGroup, true, &moduleUpdatesProcessed));

    CurveNetwork* const pastedNetwork = networkOf(pasted);
    ASSERT_TRUE(pastedNetwork != nullptr);
    EXPECT_NE(_container->getScriptName(), pasted->getScriptName());
    EXPECT_EQ(4u, pastedNetwork->getNodes().size());
    EXPECT_EQ(1u, pastedNetwork->getResultNodes().size());
    const NodePtr pastedOutput = pastedNetwork->getResultNode();
    ASSERT_TRUE(bool(pastedOutput));
    EXPECT_TRUE(pastedOutput != _output);
    ASSERT_TRUE(bool(pastedOutput->getRealInput(0)));
    EXPECT_TRUE(pastedOutput->getRealInput(0) != _second);
    ASSERT_TRUE(bool(pastedOutput->getRealInput(0)->getRealInput(0)));

    // The key is the content, so the copy shares the original's cooked set.
    EXPECT_EQ(outputHash, pastedOutput->getContentHash());
    EXPECT_EQ(containerHash, pasted->getContentHash());
    pumpPosted();
    ASSERT_TRUE(pumpUntil([&]() { return !scheduler().published(pastedOutput).cooking && bool(scheduler().published(pastedOutput).set); }));
    const CurveNetSampleSetConstPtr copied = scheduler().published(pastedOutput).set;
    ASSERT_TRUE(bool(copied));
    ASSERT_EQ(1u, copied->curveCount());
    EXPECT_EQ(original->curve(0).samples(), copied->curve(0).samples());
    EXPECT_FALSE(pasted->hasPersistentMessage());

    // Editing the copy leaves the original alone.
    setGain(pastedOutput->getRealInput(0), 10.);
    EXPECT_NE(outputHash, pastedOutput->getContentHash());
    EXPECT_EQ(outputHash, _output->getContentHash());
    EXPECT_EQ(5., cookedValue());
    pasted->destroyNode(false, false);
}

TEST_F(CurveNetworkTest, OtherBuildersRefuseCurveNetNodes)
{
    const std::vector<std::string> builders = { PLUGINID_NATRON_GEOKERNELGRAPH, PLUGINID_NATRON_USDMATERIALBUILDER };
    for (const std::string& builderId : builders) {
        const NodePtr builder = create(builderId, getApp()->getProject());
        ASSERT_TRUE(bool(builder)) << builderId;
        const NetworkBuilder* const effect = dynamic_cast<const NetworkBuilder*>(builder->getEffectInstance().get());
        ASSERT_TRUE(effect != nullptr) << builderId;
        const size_t before = effect->getNodes().size();

        const std::vector<std::string> curveNetNodes = { kNetworkTestPluginID, PLUGINID_CURVE_OUTPUT };
        for (const std::string& pluginId : curveNetNodes) {
            EXPECT_TRUE(effect->acceptsPlugin(pluginId)) << builderId << " " << pluginId;
            std::string reason;
            EXPECT_TRUE(effect->refusesNewNode(pluginId, &reason)) << builderId << " " << pluginId;
            EXPECT_FALSE(reason.empty()) << builderId << " " << pluginId;
            EXPECT_FALSE(bool(create(pluginId, std::dynamic_pointer_cast<NodeCollection>(builder->getEffectInstance())))) << builderId << " " << pluginId;
        }
        EXPECT_EQ(before, effect->getNodes().size()) << builderId;
        EXPECT_FALSE(effect->refusesNewNode(PLUGINID_NATRON_DOT, nullptr)) << builderId;
        builder->destroyNode(false, false);
    }
}

TEST_F(CurveNetworkTest, AcceptsCurveKernelGraph)
{
    CurveNetwork* const network = networkOf(_container);
    ASSERT_TRUE(network != nullptr);
    std::string reason;
    EXPECT_TRUE(network->hostsPlugin(PLUGINID_CURVE_KERNELGRAPH));
    EXPECT_FALSE(network->refusesNewNode(PLUGINID_CURVE_KERNELGRAPH, &reason)) << reason;

    const NodePtr graph = createInside(PLUGINID_CURVE_KERNELGRAPH);
    ASSERT_TRUE(bool(graph));
    CurveKernelGraph* const kernelGraph = dynamic_cast<CurveKernelGraph*>(graph->getEffectInstance().get());
    ASSERT_TRUE(kernelGraph != nullptr);
    EXPECT_EQ(2, graph->getNInputs());
    EXPECT_EQ(std::vector<std::string>({ "in", "in1" }), kernelGraph->getPorts());

    // An empty network runs no writes, so the curves come out as they went in.
    const NodePtr source = createInside(kNetworkTestPluginID);
    ASSERT_TRUE(effectOf(source) != nullptr);
    setGain(source, 3.);
    ASSERT_TRUE(kernelGraph->connectPort(0, source, std::string()));
    ASSERT_TRUE(connect(graph, _output));
    EXPECT_EQ(3., cookedValue());
    EXPECT_FALSE(_container->hasPersistentMessage());

    const NodePtr material = create(PLUGINID_NATRON_USDMATERIALBUILDER, getApp()->getProject());
    NetworkBuilder* const materialBuilder = material ? dynamic_cast<NetworkBuilder*>(material->getEffectInstance().get()) : nullptr;
    ASSERT_TRUE(materialBuilder != nullptr);
    reason.clear();
    EXPECT_TRUE(materialBuilder->refusesNewNode(PLUGINID_CURVE_KERNELGRAPH, &reason) || !materialBuilder->acceptsPlugin(PLUGINID_CURVE_KERNELGRAPH));
    EXPECT_FALSE(materialBuilder->hostsPlugin(PLUGINID_CURVE_KERNELGRAPH));
    EXPECT_FALSE(bool(create(PLUGINID_CURVE_KERNELGRAPH, std::dynamic_pointer_cast<NodeCollection>(material->getEffectInstance()))));
}

TEST_F(CurveNetworkTest, StillRefusesNestedCurveNetwork)
{
    CurveNetwork* const network = networkOf(_container);
    ASSERT_TRUE(network != nullptr);
    std::string reason;
    EXPECT_TRUE(network->refusesNewNode(PLUGINID_NATRON_CURVENETWORK, &reason));
    EXPECT_FALSE(reason.empty());
    EXPECT_FALSE(bool(createInside(PLUGINID_NATRON_CURVENETWORK)));

    const NodePtr graph = createInside(PLUGINID_CURVE_KERNELGRAPH);
    ASSERT_TRUE(bool(graph));
    CurveKernelGraph* const kernelGraph = dynamic_cast<CurveKernelGraph*>(graph->getEffectInstance().get());
    ASSERT_TRUE(kernelGraph != nullptr);
    const NodeCollectionPtr inside = std::dynamic_pointer_cast<NodeCollection>(graph->getEffectInstance());
    for (const std::string& pluginId : { std::string(PLUGINID_NATRON_CURVENETWORK), std::string(PLUGINID_CURVE_KERNELGRAPH) }) {
        reason.clear();
        EXPECT_TRUE(kernelGraph->refusesNewNode(pluginId, &reason) || !kernelGraph->acceptsPlugin(pluginId)) << pluginId;
        EXPECT_FALSE(bool(create(pluginId, inside))) << pluginId;
    }
    reason.clear();
    EXPECT_TRUE(kernelGraph->refusesNewNode(PLUGINID_CURVE_KERNELGRAPH, &reason));
    EXPECT_FALSE(reason.empty());
    EXPECT_FALSE(kernelGraph->hostsPlugin(PLUGINID_CURVE_KERNELGRAPH));
    EXPECT_FALSE(kernelGraph->acceptsPlugin(PLUGINID_CURVE_KERNELGRAPH));
    EXPECT_TRUE(network->acceptsPlugin(PLUGINID_CURVE_KERNELGRAPH));
    EXPECT_FALSE(kernelGraph->refusesNewNode(PLUGINID_KERNEL_GROUP, nullptr));
    EXPECT_TRUE(bool(create(PLUGINID_KERNEL_GROUP, inside)));
}
