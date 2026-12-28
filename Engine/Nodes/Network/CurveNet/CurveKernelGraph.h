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

#ifndef Engine_Nodes_Network_CurveNet_CurveKernelGraph_h
#define Engine_Nodes_Network_CurveNet_CurveKernelGraph_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <atomic>
#include <list>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "Engine/EngineFwd.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Network/CurveNet/CurveKernelBinding.h"
#include "Engine/Nodes/Network/CurveNet/CurveKernelCook.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetCookable.h"
#include "Engine/Nodes/Network/Kernel/KernelContext.h"
#include "Engine/Nodes/Network/NetworkBuilder.h"
#include "Engine/Nodes/Network/NetworkPorts.h"

#define PLUGINID_CURVE_KERNELGRAPH "curve_KernelGraph"

#define kCurveKernelGraphParamScope "scope"
// The names the View Code dialog finds the button and the code knobs by, shared with every kernel graph.
#define kCurveKernelGraphParamViewCode "viewCode"
#define kCurveKernelGraphParamGeneratedCode "generatedCode"
#define kCurveKernelGraphParamCodeErrorLine "codeErrorLine"

NATRON_NAMESPACE_ENTER

namespace CurveNetExportFlag {
class Follower;
}

/**
 * @brief A curve kernel built from a network of kernel nodes, sitting in a curve network. Its
 * ports are in and in1, standing for the Input 0 and Input 1 nodes inside, and out. The kernel
 * runs once for each sample of each curve of in whose name Scope matches, as a Curve Wrangle
 * snippet does (CurveKernelBinding); the other curves pass through. The graph ends in a curve
 * Output whose V input, when connected, is the sample's new value.
 *
 * The code is generated and compiled on the main thread, when a cook is resolved, and published
 * to the cook as one immutable object. Messages about the network go on the inner nodes.
 **/
class CurveKernelGraph
    : public NetworkBuilder,
      public NetworkPorts,
      public KernelContextProvider,
      public KernelCodeSource,
      public CurveNetCookable {
public:
    static EffectInstance* BuildEffect(NodePtr n)
    {
        return new CurveKernelGraph(n);
    }

    explicit CurveKernelGraph(const NodePtr& node);

    virtual ~CurveKernelGraph();

    // The targets it builds for: its inner nodes are kernel nodes.
    static std::vector<std::string> builderTargets();

    // The targets of the graphs it sits in: curve networks.
    static std::vector<std::string> hostTargets();

    virtual int getMajorVersion() const OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        return 1;
    }

    virtual int getMinorVersion() const OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        return 0;
    }

    virtual std::string getPluginID() const OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        return PLUGINID_CURVE_KERNELGRAPH;
    }

    virtual std::string getPluginLabel() const OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        return "Curve Kernel Graph";
    }

    virtual std::string getPluginDescription() const OVERRIDE FINAL WARN_UNUSED_RETURN;

    virtual void getPluginGrouping(std::list<std::string>* grouping) const OVERRIDE FINAL;

    virtual DataKindEnum getOutputDataKind() const OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        return eDataKindNetwork;
    }

    virtual DataKindEnum getInputDataKind(int /*inputNb*/) const OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        return eDataKindNetwork;
    }

    virtual const KernelContext& getKernelContext() const OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        return CurveKernelContext::instance();
    }

    // A new graph holds its Input 0 and Input 1 in a column, with the Output to their right.
    virtual void populateNewGraph() OVERRIDE FINAL;

    virtual int getGraphInputCount() const OVERRIDE FINAL WARN_UNUSED_RETURN;

    // Its result is the curve Output, never the geometry kernel graph's.
    virtual bool acceptsResultPlugin(const std::string& pluginId) const OVERRIDE FINAL WARN_UNUSED_RETURN;

    // The port name of the input: in, then in1.
    virtual std::string getInputLabel(int inputNb) const OVERRIDE FINAL WARN_UNUSED_RETURN;

    // Also folds in the inner nodes the kernel reads without the result node reading them.
    virtual void appendNodeContentHash(ContentHasher& h) const OVERRIDE FINAL;
    virtual void appendExtraHashSources(std::vector<NodePtr>* sources) const OVERRIDE FINAL;

    virtual void abortCooksStaleAfterEdit() OVERRIDE FINAL;
    virtual void onNodeHashChanged(U64 hash) OVERRIDE FINAL;

    /**
     * @brief The source of the network generated now, with the line that fails to compile, if
     * any. Main thread.
     **/
    virtual CodeSnapshot getCodeSnapshot() const OVERRIDE FINAL WARN_UNUSED_RETURN;

    // NetworkPorts
    virtual NodePtr getPortsNode() const OVERRIDE FINAL;
    virtual const std::vector<std::string>& getPortTargets() const OVERRIDE FINAL;
    virtual std::vector<std::string> getPorts() const OVERRIDE FINAL;
    virtual std::optional<PortDescriptor> getInputPortDescriptor(int inputNb) const OVERRIDE FINAL;
    virtual const std::vector<OutputPortDescriptor>& getOutputPorts() const OVERRIDE FINAL;

    virtual bool hasVaryingOutputs() const OVERRIDE FINAL
    {
        return false;
    }

    virtual ConnectionCheckEnum checkPortInput(const std::string& inputLabel,
                                               const std::vector<std::string>& outputTargets,
                                               const OutputPortDescriptor& output,
                                               std::string* reason) const OVERRIDE FINAL;
    virtual ConnectionCheckEnum checkGroupInputConnection(const Node& source,
                                                          int inputNb) const OVERRIDE FINAL;

    // CurveNetCookable

    /**
     * @brief The project's frame rate and range, the Curve page, and the network compiled for
     * the cook; posts the messages about the network on its inner nodes. False when the project's
     * settings cannot be cooked. Main thread.
     **/
    virtual bool resolveCookSettings(CurveNetCookSettings* settings,
                                     std::string* error) const OVERRIDE FINAL;

    // When it or a group around it is disabled, read at frame 1.
    virtual bool passesFirstInputThrough() const OVERRIDE FINAL WARN_UNUSED_RETURN;

    virtual bool cook(const CurveNetCookContext& context,
                      CurveNetSampleSet* out,
                      std::string* error) OVERRIDE FINAL;

    // Its curves keep their input's ranges, but the cook settings hold the project's.
    virtual bool dependsOnProjectFrameRange() const OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        return true;
    }

    virtual void quitBackgroundWork(bool blocking) OVERRIDE FINAL;

protected:
    virtual KnobStringPtr getInputOutputsKnob() const OVERRIDE FINAL;

private:
    // A persistent message posted on an inner node.
    struct InnerMessage {
        MessageTypeEnum type;
        std::string text;
    };

    // What a cook runs, made on the main thread.
    struct Setup {
        std::string scope;
        // Why the cook fails, when the network does not generate or compile.
        std::string error;
        // The network writes nothing, so the curves pass through.
        bool blank = false;
        std::shared_ptr<const CurveKernelCook::Compiled> compiled;
        // The parameters as read at the whole-cook frame; those of sampled are read per sample.
        CurveKernelParameters parameters;
        std::vector<std::pair<std::string, KnobIPtr>> sampled;
    };

    virtual void initializeKnobs() OVERRIDE FINAL;
    virtual void onKnobsLoaded() OVERRIDE FINAL;
    virtual void onReadDependenciesChanged(const KnobIPtr& reader,
                                           int dimension,
                                           KnobReadDependencyChangeEnum change,
                                           const std::string& oldName,
                                           const std::string& newName) OVERRIDE FINAL;
    virtual void onNodesPasted(const std::map<std::string, std::string>& oldNewScriptNames,
                               const NodesList& pasted) OVERRIDE FINAL;
    virtual void onInputChanged(int inputNb) OVERRIDE FINAL;
    virtual void onInputConnectionChanged(int inputNb) OVERRIDE FINAL;

    /**
     * @brief Generates and compiles the network at the whole-cook frame. *messages receives the
     * messages of the inner nodes and *code the source. Main thread.
     **/
    std::shared_ptr<const Setup> makeSetup(std::map<NodePtr, InnerMessage>* messages,
                                           CodeSnapshot* code) const;

    // The Parameter nodes' number knobs, by parameter name, which a cook reads per sample.
    std::vector<std::pair<std::string, KnobIPtr>> parameterNodeKnobs(const CurveKernelParameters& parameters) const;

    // The inner nodes besides the result's upstream whose content the generated kernel depends on.
    std::vector<NodePtr> extraHashNodes() const;

    // The labels of the Groups between this graph and node, outermost first, then node's, joined by " / ".
    std::string innerPath(const NodePtr& node) const;

    /**
     * @brief Posts messages on the inner nodes and clears the ones posted earlier that are not
     * posted again. Main thread.
     **/
    void postInnerMessages(const std::map<NodePtr, InnerMessage>& messages) const;

    // Brings the code knobs and the inner messages up to date with the network. Main thread.
    void refreshCode();

    // Asks the main thread to refreshCode(), which a hash recompute must not do itself.
    void scheduleCodeRefresh();

    KnobStringWPtr _scope;
    KnobChoiceWPtr _interpolation;
    KnobChoiceWPtr _extendLeft;
    KnobChoiceWPtr _extendRight;
    KnobBoolWPtr _useDefaultValue;
    KnobDoubleWPtr _defaultValue;
    KnobStringWPtr _generatedCode;
    KnobIntWPtr _codeErrorLine;
    KnobStringWPtr _inputOutputs;

    CurveKernelCook _cook;

    mutable std::mutex _setupLock;
    mutable std::shared_ptr<const Setup> _setup;

    std::atomic<bool> _codeRefreshPending { false };
    std::unique_ptr<Node::HashMarkObserver> _hashMarks;
    std::unique_ptr<CurveNetExportFlag::Follower> _exportFlag;

    mutable std::mutex _innerMessagesLock;
    mutable std::vector<std::pair<NodeWPtr, InnerMessage>> _innerMessages;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Network_CurveNet_CurveKernelGraph_h
