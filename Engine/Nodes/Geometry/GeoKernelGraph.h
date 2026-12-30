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

#ifndef Engine_Nodes_Geometry_GeoKernelGraph_h
#define Engine_Nodes_Geometry_GeoKernelGraph_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <atomic>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

#include "Engine/Geo/GeoKernelBinding.h"
#include "Engine/Nodes/Geometry/GeoKernelCook.h"
#include "Engine/Nodes/Network/Kernel/KernelContext.h"
#include "Engine/Nodes/Network/NetworkBuilder.h"

#define PLUGINID_NATRON_GEOKERNELGRAPH "GeoKernelGraph"

#define kGeoKernelGraphParamRunOver "runOver"
#define kGeoKernelGraphParamGroup "group"
#define kGeoKernelGraphParamViewCode "viewCode"
#define kGeoKernelGraphParamGeneratedCode "generatedCode"
#define kGeoKernelGraphParamCodeErrorLine "codeErrorLine"

NATRON_NAMESPACE_ENTER

struct KernelGenOptions;
struct KernelGenResult;

/**
 * @brief The kernel context of geometry: programs run over points, primitives, vertices or the
 * whole detail of the first of two geometry inputs.
 **/
class GeoKernelContext
    : public KernelContext {
public:
    static const GeoKernelContext& instance();

    /** @brief The binding for a run over runOver, reading the ch functions from parameters, which must outlive it. */
    std::unique_ptr<GeoKernelBinding> createGeoBinding(GeoAttribClassEnum runOver,
                                                       const GeoKernelParameters* parameters = nullptr) const;

    virtual std::string getName() const OVERRIDE FINAL WARN_UNUSED_RETURN;

    virtual std::string getId() const OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        return kKernelContextIdGeometry;
    }

    virtual std::unique_ptr<KernelBinding> createBinding(int domain) const OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual const std::vector<KernelContextBuiltin>& getBuiltins() const OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual const std::vector<KernelContextAttribute>& getStandardAttributes() const OVERRIDE FINAL WARN_UNUSED_RETURN;

    virtual int getInputCount() const OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        return 2;
    }

    virtual std::string getInputLabel(int inputNb) const OVERRIDE FINAL WARN_UNUSED_RETURN;

    // Input 1's counts through npoints(1) and its relatives; the element numbers and time are input 0's.
    virtual std::string readInputBuiltin(int inputNb,
                                         const std::string& name) const OVERRIDE FINAL WARN_UNUSED_RETURN;
};

/**
 * @brief A network builder for geometry kernels: the kernel nodes inside it make one program that
 * runs over the points, primitives, vertices or detail of the geometry of its Input 0, and
 * Input 1 supplies a second geometry to read. Its inputs are the Input nodes inside.
 **/
class GeoKernelGraph
    : public NetworkBuilder,
      public KernelContextProvider {
public:
    static EffectInstance* BuildEffect(NodePtr n)
    {
        return new GeoKernelGraph(n);
    }

    explicit GeoKernelGraph(const NodePtr& node);

    static std::vector<std::string> builderTargets();

    virtual ~GeoKernelGraph();

    virtual int getMajorVersion() const OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        return 1;
    }

    virtual int getMinorVersion() const OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        return 0;
    }

    virtual std::string getPluginID() const OVERRIDE WARN_UNUSED_RETURN
    {
        return PLUGINID_NATRON_GEOKERNELGRAPH;
    }

    virtual std::string getPluginLabel() const OVERRIDE WARN_UNUSED_RETURN
    {
        return "Geo Kernel Graph";
    }

    virtual std::string getPluginDescription() const OVERRIDE WARN_UNUSED_RETURN;

    virtual void getPluginGrouping(std::list<std::string>* grouping) const OVERRIDE;

    virtual void getPluginSearchAliases(std::vector<std::string>* aliases) const OVERRIDE;

    virtual DataKindEnum getOutputDataKind() const OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        return eDataKindGeometry;
    }

    virtual DataKindEnum getInputDataKind(int /*inputNb*/) const OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        return eDataKindGeometry;
    }

    virtual const KernelContext& getKernelContext() const OVERRIDE WARN_UNUSED_RETURN
    {
        return GeoKernelContext::instance();
    }

    // A new graph holds an Input node for each input of its context, in a column, with the Output to their right.
    virtual void populateNewGraph() OVERRIDE;

    virtual int getGraphInputCount() const OVERRIDE FINAL WARN_UNUSED_RETURN;

    // The label of the Input node, which the inherited label would strip of its "Input".
    virtual std::string getInputLabel(int inputNb) const OVERRIDE FINAL WARN_UNUSED_RETURN;

    // Also folds in the Write Attribute and Parameter nodes, which the kernel reads without the result node reading them, and those in Groups.
    virtual void appendNodeContentHash(ContentHasher& h) const OVERRIDE FINAL;
    virtual void appendExtraHashSources(std::vector<NodePtr>* sources) const OVERRIDE FINAL;

    virtual void abortCooksStaleAfterEdit() OVERRIDE FINAL;
    virtual void onNodeHashChanged(U64 hash) OVERRIDE FINAL;

    /** @brief The generated source and where it came from, for showing it. */
    struct CodeSnapshot {
        std::string source;
        // The lines, from 1, of each emitted node.
        std::map<NodePtr, std::vector<int>> nodeLines;
        // The line of source the last cook failed to compile, from 1; zero when it did not fail on this source.
        int errorLine = 0;
    };

    /**
     * @brief The source of the network as the last cook generated it while no edit has come since,
     * otherwise generated now at the current time, with the attributes the last cook's input
     * had (see useCookedAttributes()). Main thread.
     **/
    CodeSnapshot getCodeSnapshot() const WARN_UNUSED_RETURN;

protected:
    /** @brief True to hide Run Over and always run over points. */
    virtual bool runsOverPointsOnly() const
    {
        return false;
    }

    /**
     * @brief Fills setup as a cook at time and view sees it, generating the network's code with
     * attributeExists telling which attributes the geometry run over has, into *generated. setup
     * is blank for blank code. Otherwise its program is null when the code does not generate or
     * compile, and compileError then holds the error a cook reports. Returns the compiled program,
     * null for blank code or generation errors.
     **/
    std::shared_ptr<const GeoKernelCook::Compiled> kernelSetup(double time,
                                                               ViewIdx view,
                                                               const std::function<bool(const std::string&)>& attributeExists,
                                                               KernelGenResult* generated,
                                                               GeoKernelSetup* setup) const;

    /**
     * @brief Sets options.attributeExists to answer as the last cook's input did, while one is
     * recorded for the current Run Over. A name it was never asked about is taken to exist and
     * sets *unknown, if given.
     **/
    void useCookedAttributes(KernelGenOptions* options,
                             bool* unknown) const;

private:
    // A persistent message a cook posted on an inner node.
    struct InnerMessage {
        MessageTypeEnum type;
        std::string text;
    };

    virtual void initializeKnobs() OVERRIDE FINAL;
    virtual RenderContextReadSet getExtraContextReads() const OVERRIDE FINAL;
    virtual StatusEnum getPreferredMetadataAt(double time,
                                              ViewIdx view,
                                              NodeMetadata& metadata) OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual StatusEnum renderGeometry(const GeoRenderActionArgs& args,
                                      GeoDetailConstPtr* outputDetail,
                                      std::string* errorMessage) OVERRIDE FINAL WARN_UNUSED_RETURN;

    GeoAttribClassEnum runOver() const;

    // The inner nodes besides the result's upstream whose content the generated kernel depends on.
    std::vector<NodePtr> extraHashNodes() const;

    // The labels of the Groups between this graph and node, outermost first, then node's, joined by " / ".
    std::string innerPath(const NodePtr& node) const;

    /**
     * @brief Posts messages on the inner nodes and clears the ones an earlier cook posted that are
     * neither reposted nor replaced since.
     **/
    void postInnerMessages(const std::map<NodePtr, InnerMessage>& messages);

    // Brings generatedCode and codeErrorLine up to date; always runs on the main thread.
    void refreshCodeKnobs();

    // Asks the main thread to refreshCodeKnobs(): render threads and hash recomputes must not set knobs.
    void scheduleCodeRefresh();

    /**
     * @brief Clears the error a cook posted for code that did not generate or compile once the
     * network has been edited into code that does, judged with the attributes the last cook's
     * input had; it leaves the error when the code reads one that cook never looked up, or when
     * a cook records while it judges. Main thread.
     **/
    void clearFixedCodeError();

    // What the last cook generated and how it fared, under _codeLock.
    struct CookedCode {
        CodeSnapshot code;
        // _codeEdits when the cook started; stale once an edit moved it on.
        std::uint64_t edits = 0;
        bool valid = false;
        // Whether each attribute the generator asked about was on the cooked input, and the
        // class it was looked up in, so the main thread can generate the code the cook did.
        std::map<std::string, bool> attributes;
        GeoAttribClassEnum attributeClass {};
    };

    /**
     * @brief Records a cook's result and whether it posted a code error. Any thread.
     **/
    void recordCooked(CookedCode cooked,
                      bool codeError);

    KnobChoiceWPtr _runOver;
    KnobStringWPtr _group;
    KnobStringWPtr _generatedCode;
    KnobIntWPtr _codeErrorLine;

    mutable std::mutex _codeLock;
    CookedCode _cookedCode;
    std::atomic<std::uint64_t> _codeEdits { 0 };
    std::atomic<bool> _codeRefreshPending { false };
    // A cook that hits the geometry cache never runs renderGeometry, so an error posted for an
    // earlier network would outlive an edit back to a state that cooked cleanly before.
    std::atomic<bool> _codeErrorPosted { false };
    // Counts recordCooked() calls, under _codeLock: a main-thread clear stands down when a cook
    // recorded since it looked.
    std::uint64_t _cookCount = 0;

    GeoKernelCook _cook;
    // Metadata compiles sources generated without the input geometry, which would evict the
    // render's program from a shared cache.
    GeoKernelCook _metadataCook;

    std::mutex _innerMessagesLock;
    std::vector<std::pair<NodeWPtr, InnerMessage>> _innerMessages;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Geometry_GeoKernelGraph_h
