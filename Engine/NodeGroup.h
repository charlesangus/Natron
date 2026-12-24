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

#ifndef NODEGROUP_H
#define NODEGROUP_H

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <list>
#include <map>
#include <set>
#include <string>
#include <unordered_set>

CLANG_DIAG_OFF(deprecated)
CLANG_DIAG_OFF(uninitialized)
#include <QCoreApplication>
CLANG_DIAG_ON(deprecated)
CLANG_DIAG_ON(uninitialized)

#include "Engine/OutputEffectInstance.h"
#include "Engine/ViewIdx.h"
#include "Engine/EngineFwd.h"

#include "Serialization/SerializationFwd.h"

#define kNatronGroupInputIsMaskParamName "isMask"
#define kNatronGroupInputIsOptionalParamName "optional"
#define kNatronGroupInputOrderParamName "inputOrder"

NATRON_NAMESPACE_ENTER


struct NodeCollectionPrivate;

class NodeCollection
{
    Q_DECLARE_TR_FUNCTIONS(NodeCollection)

public:
    NodeCollection(const AppInstancePtr& app);

    virtual ~NodeCollection();

    void setNodeGraphPointer(NodeGraphI* graph);

    void discardNodeGraphPointer();

    NodeGraphI* getNodeGraph() const;
    AppInstancePtr getApplication() const;

    /**
     * @brief Returns a copy of the nodes within the collection. MT-safe.
     **/
    NodesList getNodes() const;

    /**
     * @brief Same as getNodes() except that this function recurse in sub-groups.
     **/
    void getNodes_recursive(NodesList& nodes, bool onlyActive) const;

    /**
     * @brief Adds a node to the collection. MT-safe.
     **/
    void addNode(const NodePtr& node);

    /**
     * @brief Removes a node from the collection. MT-safe.
     **/
    void removeNode(const Node* node);

    /**
     * @brief Get the last node added with the given id
     **/
    NodePtr getLastNode(const std::string& pluginID) const;

    /**
     * @brief Makes @p node the one template display node of this collection and clears the flag on every
     * other node of it. A null @p node, or one without the template flag, leaves no template node.
     * Nodes of sub-groups are not touched.
     **/
    void setTemplateNode(const NodePtr& node);

    /**
     * @brief The nodes of this collection that currently have the template flag on.
     **/
    NodesList getTemplateNodes() const;

    /**
     * @brief Removes all nodes within the collection. MT-safe.
     **/
    void clearNodesBlocking();
    void clearNodesNonBlocking();

private:

    void clearNodesInternal(bool blocking);

public:

    /**
     * @brief Set the name of the node to be a unique node name within the collection. MT-safe.
     **/
    void initNodeName(const std::string& pluginLabel, std::string* nodeName);

    /**
     * @brief Given the baseName, set in nodeName a possible script-name for the node.
     * @param appendDigit If a node with the same script-name exists, try to add digits at the end until no match is found
     * @param errorIfExists If a node with the same script-name exists, error
     * This function throws a runtime exception with the error message in case of error.
     **/
    void checkNodeName(const Node* node, const std::string& baseName, bool appendDigit, bool errorIfExists, std::string* nodeName);

    /**
     * @brief Returns true if there is one or more nodes in the collection.
     **/
    bool hasNodes() const;

    /**
     * @brief Returns true if a node is currently rendering in this collection. This is recursive and will look
     * into all sub collections too
     **/
    bool hasNodeRendering() const;

    /**
     * @brief Connects the node 'input' to the node 'output' on the input number 'inputNumber'
     * of the node 'output'. If 'force' is true, then it will disconnect any previous connection
     * existing on 'inputNumber' and connect the previous input as input of the new 'input' node.
     **/
    static bool connectNodes(int inputNumber, const NodePtr& input, const NodePtr& output, bool force = false);

    /**
     * @brief Same as above where inputName is the name of the node input.
     **/
    bool connectNodes(int inputNumber, const std::string & inputName, const NodePtr& output);

    /**
     * @brief Disconnects the node 'input' and 'output' if any connection between them is existing.
     * If autoReconnect is true, after disconnecting 'input' and 'output', if the 'input' had only
     * 1 input, and it was connected, it will connect output to the input of  'input'.
     **/
    static bool disconnectNodes(const NodePtr& input, const NodePtr& output, bool autoReconnect = false);


    /**
     * @brief Attempts to connect automatically selected and created together, depending on their role (output / filter / input).
     **/
    bool autoConnectNodes(const NodePtr& selected, const NodePtr& created);

    /**
     * @brief Returns true if a node has the give name n in the group. This is not called recursively on subgroups.
     **/
    bool checkIfNodeNameExists(const std::string & n, const Node* caller) const;

    /**
     * @brief Returns true if a node has the give label n in the group. This is not called recursively on subgroups.
     **/
    bool checkIfNodeLabelExists(const std::string & n, const Node* caller) const;

    /**
     * @brief Returns n if no other node of the group has it as script-name (label if label is
     * true), else the first free of base, base_2, base_3, ... where base is n without an
     * "_<digits>" suffix.
     **/
    std::string findAvailableNodeName(const std::string& n, bool label, const Node* caller) const;

    /**
     * @brief While one exists, the name checks of this collection look the names up in an
     * index instead of scanning its nodes, and the searches for a free numbered name start
     * past the numbers already found taken. Open one around the creation of many nodes.
     **/
    class NamingBatch {
        NodeCollectionPtr _collection;

    public:
        explicit NamingBatch(const NodeCollectionPtr& collection);
        ~NamingBatch();
    };

    /**
     * @brief Called by a node whose script-name, label or cache ID changed, with the names it
     * gave up, so that an open NamingBatch keeps up.
     **/
    void notifyNodeNamesChanged(const NodePtr& node, const std::string& oldScriptName, const std::string& oldLabel);

    /**
     * @brief Called by a node of the collection that is deactivated, freeing its names.
     **/
    void notifyNodeNamesFreed(const Node* node);

    /**
     * @brief For tests: how many times a name check scanned all the nodes of a collection.
     **/
    static U64 getNodeNameScanCount();

    /**
     * @brief Returns a pointer to a node whose name is the same as the name given in parameter.
     * If no such node could be found, NULL is returned.
     **/
    NodePtr getNodeByName(const std::string & name) const;

    /**
     * @brief Appends the activated nodes of this collection having one of the given script-names,
     * in no particular order.
     **/
    void getActivatedNodesNamed(const std::unordered_set<std::string>& names, NodesList* nodes) const;

    /**
     * @brief Given a fully specified name, e.g: Group1.Group2.Blur1.1, this function extracts the first node name (starting from the left)
     * and put it in the variable 'name'. In this example, name = Group1
     * The 'remainder' contains the rest of the string, without the separating '.', i.e in this example: Group2.Blur1.1
     **/
    static void getNodeNameAndRemainder_LeftToRight(const std::string& fullySpecifiedName, std::string& name, std::string& remainder);

    /**
     * @brief Same as getNodeNameAndRemainder_LeftToRight excepts that this function scans the fullySpecifiedName from right to left,
     * hence in the example above, name = Blur1.1 and remainder = Group1.Group2
     **/
    static void getNodeNameAndRemainder_RightToLeft(const std::string& fullySpecifiedName, std::string& name, std::string& remainder);

    /**
     * @brief Same as getNodeByName() but recursive on each sub groups. As a node in a subgroup can have the same name
     * of a node in another group, the node name is "specified", e.g: <g>group1</g><g>group1</g>Blur1 to uniquely identify it.
     * @see Node::getFullySpecifiedName
     **/
    NodePtr getNodeByFullySpecifiedName(const std::string& fullySpecifiedName) const;

    /**
     * @brief Refresh recursively all previews and all viewers of each node and each sub-group
     **/
    void refreshViewersAndPreviews();
    void refreshPreviews();
    void forceRefreshPreviews();

    void quitAnyProcessingForAllNodes_non_blocking();
    void quitAnyProcessingForAllNodes_blocking();

    /**
     * @brief For all active nodes, find all file-paths that uses the given projectPathName and if the location was valid,
     * change the file-path to be relative to the newProjectPath.
     **/
    void fixRelativeFilePaths(const std::string& projectPathName, const std::string& newProjectPath, bool blockEval);

    /**
     * @brief Get a list of all active nodes
     **/
    void getActiveNodes(NodesList* nodes) const;

    void getActiveNodesExpandGroups(NodesList* nodes) const;

    /**
     * @brief Fills serialization with the active nodes of the collection that are part of the
     * project, leaving out the instances of a multi-instance node: their parent saves them.
     **/
    void nodesToSerialization(Serialization::NodeCollectionSerialization* serialization) const;

    /**
     * @brief Creates the nodes saved in serializedNodes in group, or with createNodes false
     * restores them onto the nodes a PyPlug already created there, then connects them and
     * stores their knob links. moduleUpdatesProcessed remembers, per PyPlug module, whether the
     * user chose to update a saved instance to the PyPlug version found on disk. Returns false
     * if an error was written to the error log.
     **/
    static bool restoreFromSerialization(const std::list<Serialization::NodeSerializationPtr>& serializedNodes,
                                         const NodeCollectionPtr& group,
                                         bool createNodes,
                                         std::map<std::string, bool>* moduleUpdatesProcessed);

    /**
     * @brief Get all viewers in the group and sub groups
     **/
    void getViewers(std::list<ViewerInstance*>* viewers) const;

    /**
     * @brief Get all Writers in the group and sub groups
     **/
    void getWriters(std::list<OutputEffectInstance*>* writers) const;

public:


    /**
     * @brief Computes the union of the frame range of all readers in the group and subgroups.
     **/
    void recomputeFrameRangeForAllReaders(int* firstFrame, int* lastFrame);

    void forceComputeInputDependentDataOnAllTrees();

    /**
     * @brief Callback called when a node of the collection is being deactivated
     **/
    virtual void notifyNodeDeactivated(const NodePtr& /*node*/) {}

    /**
     * @brief Callback called when a node of the collection is being activated
     **/
    virtual void notifyNodeActivated(const NodePtr& /*node*/) {}

    /**
     * @brief Callback called when an active node of the collection is deactivated to be
     * destroyed, which does not call notifyNodeDeactivated(). The node already says it is being
     * destroyed and still says it is active. It may be destroyed from its deleter, with no owner
     * left to hand out, so only its address is given.
     **/
    virtual void notifyNodeDestroying(const Node* /*node*/) { }

    /**
     * @brief Callback called when an input of the group changed
     **/
    virtual void notifyInputOptionalStateChanged(const NodePtr& /*node*/) {}

    /**
     * @brief Callback called when an input of the group changed
     **/
    virtual void notifyInputMaskStateChanged(const NodePtr& /*node*/) {}

    /**
     * @brief Called when the order key (EffectInstance::getGroupInputOrder()) of a group input
     * connector of the collection changed.
     **/
    virtual void notifyInputOrderChanged(const NodePtr& /*node*/) { }

    /**
     * @brief Callback called when a node of the collection is being activated
     **/
    virtual void notifyNodeNameChanged(const NodePtr& /*node*/) {}

    void exportGroupToPython(const QString& pluginID,
                             const QString& pluginLabel,
                             const QString& pluginDescription,
                             const QString& pluginIconPath,
                             const QString& pluginGrouping,
                             int version,
                             QString& output);

private:
    void quitAnyProcessingInternal(bool blocking);

    std::unique_ptr<NodeCollectionPrivate> _imp;
};


struct NodeGroupPrivate;
class NodeGroup
    : public OutputEffectInstance, public NodeCollection
{
GCC_DIAG_SUGGEST_OVERRIDE_OFF
    Q_OBJECT
GCC_DIAG_SUGGEST_OVERRIDE_ON

public:

    static EffectInstance* BuildEffect(NodePtr n)
    {
        return new NodeGroup(n);
    }

    NodeGroup(const NodePtr &node);

    virtual ~NodeGroup();

    virtual int getMajorVersion() const OVERRIDE WARN_UNUSED_RETURN
    {
        return 1;
    }

    virtual int getMinorVersion() const OVERRIDE WARN_UNUSED_RETURN
    {
        return 0;
    }

    virtual std::string getPluginID() const OVERRIDE WARN_UNUSED_RETURN
    {
        return PLUGINID_NATRON_GROUP;
    }

    virtual std::string getPluginLabel() const OVERRIDE WARN_UNUSED_RETURN
    {
        return "Group";
    }

    virtual void getPluginGrouping(std::list<std::string>* grouping) const OVERRIDE
    {
        grouping->push_back(PLUGIN_GROUP_OTHER);
    }

    virtual RenderSafetyEnum renderThreadSafety() const OVERRIDE WARN_UNUSED_RETURN
    {
        return eRenderSafetyFullySafeFrame;
    }

    virtual bool isOutput() const OVERRIDE WARN_UNUSED_RETURN
    {
        return false;
    }

    // A group carries whatever its inner graph does: Node resolves its output from what feeds its
    // GroupOutput, and each input from what that input's GroupInput feeds inside.
    virtual DataKindEnum getOutputDataKind() const OVERRIDE WARN_UNUSED_RETURN
    {
        return eDataKindPolymorphic;
    }

    virtual DataKindEnum getInputDataKind(int /*inputNb*/) const OVERRIDE WARN_UNUSED_RETURN
    {
        return eDataKindPolymorphic;
    }

    virtual int getNInputs() const OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual bool isInputOptional(int inputNb) const OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual bool isInputMask(int inputNb) const OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual std::string getPluginDescription() const OVERRIDE WARN_UNUSED_RETURN;
    virtual std::string getInputLabel(int inputNb) const OVERRIDE WARN_UNUSED_RETURN;
    virtual double getCurrentTime() const OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual ViewIdx getCurrentView() const OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual void addAcceptedComponents(int inputNb, std::list<ImageLayerDesc>* comps) OVERRIDE FINAL;
    virtual void addSupportedBitDepth(std::list<ImageBitDepthEnum>* depths) const OVERRIDE FINAL;
    virtual void notifyNodeDeactivated(const NodePtr& node) OVERRIDE;
    virtual void notifyNodeActivated(const NodePtr& node) OVERRIDE;
    virtual void notifyInputOptionalStateChanged(const NodePtr& node) OVERRIDE FINAL;
    virtual void notifyInputMaskStateChanged(const NodePtr& node) OVERRIDE FINAL;
    virtual void notifyInputOrderChanged(const NodePtr& node) OVERRIDE FINAL;
    virtual void notifyNodeNameChanged(const NodePtr& node) OVERRIDE;
    virtual LayerKnobSpec getLayerKnobSpec() const OVERRIDE WARN_UNUSED_RETURN { return LayerKnobSpec(); }

    virtual bool isHostChannelSelectorSupported(bool* defaultR, bool* defaultG, bool* defaultB, bool* defaultA) const OVERRIDE WARN_UNUSED_RETURN;
    virtual void purgeCaches() OVERRIDE FINAL;
    virtual void appendNodeContentHash(ContentHasher& h) const OVERRIDE;
    virtual void appendExtraHashSources(std::vector<NodePtr>* sources) const OVERRIDE;
    virtual void appendHashLeafDependents(std::vector<NodePtr>* leaves) const OVERRIDE;

    /**
     * @brief Whether the group renders as what feeds its Output: graph walks then step through it,
     * through its GroupInput nodes to its inputs and through its Output to its outputs, and it
     * is an identity of that node. A group that produces a result of its own from the nodes
     * inside answers false and is walked and hashed as any other node. Any thread.
     **/
    virtual bool isPassThrough() const WARN_UNUSED_RETURN
    {
        return true;
    }

    // What feeds the Output: rendered directly, the group is an identity of it.
    virtual EffectInstancePtr getInternalIdentitySource() const OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual StatusEnum getRegionOfDefinition(U64 hash, double time, const RenderScale& scale, ViewIdx view, RectD* rod) OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual void getDeepLayers(double time, ViewIdx view, std::list<ImageLayerDesc>* layers) OVERRIDE FINAL;

    NodePtr getOutputNode(bool useGuiConnexions) const;

    NodePtr getOutputNodeInput(bool useGuiConnexions) const;

    NodePtr getRealInputForInput(bool useGuiConnexions, const NodePtr& input) const;

    /**
     * @brief The GroupInput node inside this group that stands for its input inputNb, or null.
     **/
    NodePtr getGroupInputNode(int inputNb) const;

    void getInputs(std::vector<NodePtr>* inputs, bool useGuiConnexions) const;

    void getInputsOutputs(NodesList* nodes, bool useGuiConnexions) const;

    void dequeueConnexions();

    bool getIsDeactivatingGroup() const;
    void setIsDeactivatingGroup(bool b);

    bool getIsActivatingGroup() const;
    void setIsActivatingGroup(bool b);

    void setSubGraphEditable(bool editable);
    bool isSubGraphEditable() const;

    virtual bool isSubGraphUserVisible() const
    {
        return true;
    }

    KnobButtonPtr getExportAsPyPlugButton() const;
    KnobButtonPtr getConvertToGroupButton() const;

Q_SIGNALS:

    void graphEditableChanged(bool);

protected:
    virtual bool isIdentity(double time,
                            const RenderScale& scale,
                            const RectI& roi,
                            ViewIdx view,
                            double* inputTime,
                            ViewIdx* inputView,
                            int* inputNb) OVERRIDE WARN_UNUSED_RETURN;
    virtual void getFrameRange(double* first, double* last) OVERRIDE FINAL;
    virtual void addProducedPlanes(double time, ViewIdx view, std::list<ImageLayerDesc>* planes) OVERRIDE FINAL;

    virtual void initializeKnobs() OVERRIDE;

private:
    // Gives node an order key past the group's other inputs when it has none or another input
    // already holds its key.
    void assignGroupInputOrder(const NodePtr& node);

    virtual bool knobChanged(KnobI * k, ValueChangedReasonEnum reason,
                             ViewSpec /*view*/,
                             double /*time*/,
                             bool /*originatedFromMainThread*/) OVERRIDE;
    std::unique_ptr<NodeGroupPrivate> _imp;
};

NATRON_NAMESPACE_EXIT

#endif // NODEGROUP_H
