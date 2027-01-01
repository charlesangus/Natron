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

#ifndef Engine_Nodes_Network_NetworkNode_h
#define Engine_Nodes_Network_NetworkNode_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <atomic>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include "Global/Enums.h"

#include "Engine/EngineFwd.h"
#include "Engine/Nodes/NativeEffectBase.h"
#include "Engine/Nodes/Network/NetworkPorts.h"
#include "Engine/Nodes/Network/PortDescriptor.h"
#include "Engine/UndoCommand.h"

#include "Serialization/SerializationFwd.h"

// The shown ports, in input order, space separated.
#define kNetworkNodeParamPorts "ports"
// The output each input reads, as label=output entries; an input without one reads the first.
#define kNetworkNodeParamInputOutputs "inputOutputs"
// How the node's port rows are folded, a NetworkPortFold.
#define kNetworkNodeParamPortFold "portFold"
// The pages whose port group is collapsed on the node, one per line.
#define kNetworkNodeParamCollapsedGroups "collapsedGroups"
// A node starting with more ports than this starts folded to its connected ports.
#define kNetworkNodeFoldPortCount 20

NATRON_NAMESPACE_ENTER

enum class NetworkKnobKind {
    // A port only: the attribute has no value.
    None,
    Double,
    Int,
    Bool,
    Choice,
    Color,
    String,
    File,
    // One curve per dimension over [0, 1]: a ramp, or a lookup the target samples.
    Parametric,
    // A list of rows, one per line, the values of a row space separated.
    Table,
};

/**
 * @brief Which port rows a network node draws.
 **/
enum class NetworkPortFold {
    // Every shown port.
    All = 0,
    // The connected inputs and every output.
    Connected = 1,
    // No rows: the pipes land on the header's sides.
    Header = 2,
};

struct NetworkCurvePoint {
    double x = 0.;
    double y = 0.;
    KeyframeTypeEnum interpolation = eKeyframeTypeLinear;
};

struct NetworkChoice {
    std::string id;
    std::string label;
    // What the target writes for the choice.
    std::string value;
};

/**
 * @brief One attribute of a network node: a knob, a port, or both.
 **/
struct NetworkAttribute {
    std::string name;
    std::string label;
    std::string hint;
    std::string page;
    // The group within the page, empty for none.
    std::string group;
    NetworkKnobKind knob = NetworkKnobKind::None;
    int dimensions = 1;
    std::vector<double> defaults;
    // A Parametric knob's default control points, one list per dimension; an empty list is the
    // identity curve.
    std::vector<std::vector<NetworkCurvePoint>> curves;
    // The ramp this attribute holds one array of (its positions, values or interpolations). The
    // attributes of a ramp share one Parametric knob, named after the ramp.
    std::string ramp;
    // Which array of its ramp the attribute holds: positions, values or interpolation_types.
    std::string rampArray;
    // The default of a String, File or Table knob.
    std::string defaultText;
    std::vector<NetworkChoice> choices;
    int defaultChoice = 0;
    std::vector<std::string> dimensionNames;
    // A Double or Int knob's values below it read as it.
    bool hasMinimum = false;
    double minimum = 0.;
    bool hasDisplayMinimum = false;
    double displayMinimum = 0.;
    bool hasDisplayMaximum = false;
    double displayMaximum = 1.;
    // The attribute can be shown as a port.
    bool linkable = false;
    // The attribute is always a port and has no knob.
    bool portOnly = false;
    // shown is false here: whether it is shown is the node's state.
    PortDescriptor port;
    // The targets whose nodes the port takes, when narrower than the node's: a node holding one
    // port per target refuses another target's node on each.
    std::vector<std::string> targets;
    // The attribute names an image file. Its port takes an image, through an Input of the builder,
    // and no network node; the image is then read through these other attributes' values (name,
    // value as the manifest names it) so that its pixels reach the shader as they are.
    bool image = false;
    std::vector<std::pair<std::string, std::string>> imageSettings;
    // An image attribute that names a VDB file: its port takes geometry, whose VDB grids reach
    // the shader through a cache file, the grid read named by the attribute vdbGrid.
    bool vdb = false;
    std::string vdbGrid;
};

/**
 * @brief What one network plug-in builds: identity, the targets it supports, its attributes
 * on their pages, its named outputs and the ports a new node starts with.
 **/
struct NetworkNodeLayout {
    std::string pluginId;
    // The identifier the target knows the node by (a shader's info:id), when the plug-in ID cannot
    // be it because another target's node already has that ID. Empty means the plug-in ID.
    std::string shaderId;
    std::string label;
    std::string description;
    // A menu path whose levels are separated by '/'.
    std::string grouping;
    // The submenu of its target's left toolbar button the node is listed in; empty lists it
    // directly in the button's menu.
    std::string category;
    // The resource path of the icon the node's menu entries show; empty for none.
    std::string icon;
    std::vector<std::string> targets;
    std::vector<std::string> pages;
    std::vector<NetworkAttribute> attributes;
    std::vector<OutputPortDescriptor> outputs;
    // For nodes whose outputs follow their knobs (NetworkNode::hasVaryingOutputs()): every output
    // one can have, which offering the plug-in for a dragged pipe considers. Empty means outputs.
    std::vector<OutputPortDescriptor> possibleOutputs;
    // For nodes that take another layout from their first connection (see
    // NetworkNode::acceptedInputPorts()): every layout a new node of pluginId can take, its own
    // included, which offering the plug-in for a pipe held by its output end considers. Null
    // means the layout alone. The layouts live as long as the process.
    std::vector<const NetworkNodeLayout*> (*variantLayouts)(const std::string& pluginId) = nullptr;
    std::vector<std::string> defaultPorts;
    // Lowercase words the Tab menu matches like the label, so that a type name finds the node.
    std::vector<std::string> searchAliases;
    // The node a builder reads its result from (see NetworkBuilder::getResultNode()): a builder
    // holds one, and users cannot delete it.
    bool builderResult = false;
    // A typed input or output of a Group (see NetworkBuilder::acceptsGroupConnectors()): only a
    // Group's graph holds one.
    bool groupConnector = false;
    // An input of a kernel graph (see NetworkBuilder::getGraphInputCount()): the graph holds a
    // fixed number, and users cannot delete them.
    bool graphInput = false;
    // A node a builder hosting it holds exactly one of from its creation on (see
    // NetworkBuilder::populateNewGraph()): another is refused, users cannot delete it, and no
    // menu offers it.
    bool builderUnique = false;
    // The plug-in is left out of the node menus (NetworkBuilder::networkMenuPlugins()), though a
    // builder still takes its nodes: something else creates them.
    bool unlisted = false;
    // Builds the plug-in's nodes, for a plug-in whose nodes are a subclass; null builds a NetworkNode.
    EffectInstance* (*buildEffect)(NodePtr node) = nullptr;

    const std::string& getShaderId() const
    {
        return shaderId.empty() ? pluginId : shaderId;
    }
};

/**
 * @brief The one class every network plug-in builds: a node of a port network (shaders,
 * kernels, curves), reading its layout from its plug-in ID. Every attribute with a value is a
 * knob; the shown ones are also inputs, in the order of the ports knob, and the output each
 * input reads is named on the downstream node. A network node joins network nodes only and is
 * never rendered: what reads the network walks it.
 **/
class NetworkNode
    : public NativeEffectBase,
      public NetworkPorts {
public:
    static EffectInstance* BuildEffect(NodePtr node);

    explicit NetworkNode(NodePtr node);

    NetworkNode(const NetworkNode&) = delete;
    NetworkNode& operator=(const NetworkNode&) = delete;

    virtual ~NetworkNode();

    /**
     * @brief Adds layout to the layouts plug-ins build from, replacing one with its plug-in ID.
     * A replaced layout stays alive, for the nodes built from it. Main thread.
     **/
    static const NetworkNodeLayout* addLayout(const NetworkNodeLayout& layout);

    // Fills in a layout, or sets the error and returns false.
    typedef std::function<bool(NetworkNodeLayout* layout, std::string* error)> LayoutBuilder;

    /**
     * @brief Registers how the layout of pluginId is built: on the first findLayout() of it, so that
     * a layout no node is built from costs nothing. A layout addLayout() added wins. Main thread.
     **/
    static void addLayoutBuilder(const std::string& pluginId, const LayoutBuilder& builder);

    /**
     * @brief The layout of pluginId, built on the first call when it has a builder. Null when
     * there is none, or its builder fails, which is reported once.
     **/
    static const NetworkNodeLayout* findLayout(const std::string& pluginId);

    /**
     * @brief Registers the plug-in of layout, which must have been added or have a builder; only
     * its plug-in ID, label, grouping, icon and targets are read. It is for internal use only: hidden
     * from the nodes menu, created by ID or from the menu of a builder's graph. Returns null when
     * registration fails.
     **/
    static Plugin* registerPlugin(const NetworkNodeLayout& layout);

    // The plug-in ID and targets of every plug-in registerPlugin() registered, in its order.
    static std::vector<std::pair<std::string, std::vector<std::string>>> registeredPlugins();

    /**
     * @brief The layouts a new node of layout can have (see NetworkNodeLayout::variantLayouts), in
     * their order, whose attribute named attribute is a port taking output, of a node built for
     * outputTargets.
     **/
    static std::vector<const NetworkNodeLayout*> layoutsTakingOutput(const NetworkNodeLayout& layout,
                                                                     const std::string& attribute,
                                                                     const std::vector<std::string>& outputTargets,
                                                                     const OutputPortDescriptor& output);

    /**
     * @brief The layout the node has now: its plug-in's, unless a subclass replaced it. Any thread;
     * every layout a node can have outlives the node.
     **/
    const NetworkNodeLayout& layout() const
    {
        return *_layout.load(std::memory_order_acquire);
    }

    // The identifier the target knows the node by now. Any thread.
    virtual std::string getShaderId() const
    {
        return layout().getShaderId();
    }

    const NetworkAttribute* findAttribute(const std::string& name) const;

    bool isUserDeletable() const
    {
        return !layout().builderResult && !layout().graphInput && !layout().builderUnique;
    }

    virtual NodePtr getPortsNode() const OVERRIDE FINAL;

    virtual const std::vector<std::string>& getPortTargets() const OVERRIDE FINAL
    {
        return layout().targets;
    }

    /**
     * @brief The node's outputs: its layout's, unless hasVaryingOutputs(). Any thread; the vector
     * must outlive the node.
     **/
    virtual const std::vector<OutputPortDescriptor>& getOutputPorts() const OVERRIDE
    {
        return layout().outputs;
    }

    /**
     * @brief Whether getOutputPorts() changes with the node's knobs, emitting Node::outputsChanged()
     * when it does.
     **/
    virtual bool hasVaryingOutputs() const OVERRIDE
    {
        return false;
    }

    /**
     * @brief The port attribute describes on this node: its layout's, unless hasVaryingInputs().
     * Main thread; the result is read by getInputPortDescriptor(), getPortDescriptors() and
     * checkConnection().
     **/
    virtual PortDescriptor describeInputPort(const NetworkAttribute& attribute) const
    {
        return attribute.port;
    }

    /**
     * @brief Whether describeInputPort() changes with the node's knobs; the node then calls
     * refreshInputPorts() when it does.
     **/
    virtual bool hasVaryingInputs() const
    {
        return false;
    }

    /**
     * @brief Whether attribute's port on this node may read output, of a node built for
     * outputTargets, on inputTargets: canConnectPorts() against one of acceptedInputPorts(), unless
     * the node retypes the port to what it is connected to. *reason, if given, receives why not.
     **/
    virtual bool acceptsInput(const NetworkAttribute& attribute,
                              const std::vector<std::string>& outputTargets,
                              const OutputPortDescriptor& output,
                              const std::vector<std::string>& inputTargets,
                              std::string* reason) const;

    /**
     * @brief For a node with varying outputs created from a pipe held by an input: sets its knobs so
     * that an output feeds input, of a node built for inputTargets, when one can. Main thread.
     **/
    virtual void followPipeInput(const PortDescriptor& /*input*/,
                                 const std::vector<std::string>& /*inputTargets*/)
    {
    }

    /**
     * @brief The shown ports, in input order. Any thread.
     **/
    virtual std::vector<std::string> getPorts() const OVERRIDE FINAL;

    virtual std::optional<PortDescriptor> getInputPortDescriptor(int inputNb) const OVERRIDE FINAL;

    /**
     * @brief The attribute of inputLabel must be a port of this node: an image file port refuses
     * any output (see checkImagePortInput()), a port narrowed to targets refuses other targets' nodes, and acceptsInput()
     * judges the types.
     **/
    virtual ConnectionCheckEnum checkPortInput(const std::string& inputLabel,
                                               const std::vector<std::string>& outputTargets,
                                               const OutputPortDescriptor& output,
                                               std::string* reason) const OVERRIDE FINAL;

    /**
     * @brief An image file port takes a file path of its own port's type, on a shared target.
     **/
    virtual ConnectionCheckEnum checkImagePortInput(const std::string& inputLabel,
                                                    const std::vector<std::string>& outputTargets,
                                                    const OutputPortDescriptor& output,
                                                    std::string* reason) const OVERRIDE FINAL;

    /**
     * @brief The descriptor of every attribute that can be a port, in layout order, each with its
     * shown state.
     **/
    std::vector<PortDescriptor> getPortDescriptors() const;

    /**
     * @brief Makes ports the node's inputs, in that order. Connections follow their port by
     * label; a removed port's connection is disconnected. Names that are not linkable attributes,
     * or repeat, are dropped, and port-only attributes missing from ports are added at the end.
     * Main thread.
     **/
    void setPorts(const std::vector<std::string>& ports);

    /**
     * @brief Adds attribute to the ports, after the others. False, changing nothing, when it is
     * not a linkable attribute. Main thread.
     **/
    bool showPort(const std::string& attribute);

    /**
     * @brief Removes attribute from the ports, disconnecting it. False, changing nothing, for a
     * port-only attribute or one that is not an attribute. Main thread.
     **/
    bool hidePort(const std::string& attribute);

    /**
     * @brief The script name of the knob of attribute: the attribute's name, with every character
     * a script name cannot hold replaced by '_'. The port keeps the attribute's own name.
     **/
    static std::string knobNameOf(const std::string& attribute);

    /**
     * @brief The knob of attribute, null for a port-only attribute or one that is not an attribute.
     **/
    KnobIPtr getAttributeKnob(const std::string& attribute) const;

    /**
     * @brief A layout of the node and the attribute knobs made for it, which replaceLayout()
     * replaces together. Never changed once published.
     **/
    struct AttributeKnobs {
        const NetworkNodeLayout* layout = nullptr;
        // Attributes of one ramp share a knob.
        std::map<std::string, KnobIPtr> knobs;

        KnobIPtr knob(const std::string& attribute) const;
    };

    typedef std::shared_ptr<const AttributeKnobs> AttributeKnobsPtr;

    /**
     * @brief The layout and its attribute knobs as one snapshot, for a reader on another thread
     * that walks the attributes and reads their knobs: layout() and getAttributeKnob() read apart
     * may straddle a layout change. Any thread.
     **/
    AttributeKnobsPtr getAttributeKnobs() const;

    /**
     * @brief The attribute knob is the knob, or a variant knob (addVariantKnob()), of; empty when
     * it is no attribute's, or the knob of several (a ramp's).
     **/
    std::string findKnobAttribute(const KnobI* knob) const;

    /**
     * @brief The fold a new node of layout starts in: Connected when it starts with more than
     * kNetworkNodeFoldPortCount ports, All otherwise. Saved nodes keep their fold whatever their
     * port count becomes.
     **/
    static NetworkPortFold defaultPortFold(const NetworkNodeLayout& layout);

    NetworkPortFold getPortFold() const;

    // Main thread.
    void setPortFold(NetworkPortFold fold);

    // The pages whose port group is collapsed.
    std::vector<std::string> getCollapsedGroups() const;

    bool isGroupCollapsed(const std::string& page) const;

    // Main thread.
    void setCollapsedGroups(const std::vector<std::string>& pages);

    static bool canShowPort(const NetworkAttribute& attribute)
    {
        return attribute.linkable;
    }

    static bool canHidePort(const NetworkAttribute& attribute)
    {
        return attribute.linkable && !attribute.portOnly;
    }

    /**
     * @brief Whether source, which is no network node, may feed input inputNb: an Input of a
     * builder feeds image file ports (NetworkAttribute::image) and nothing else.
     **/
    virtual ConnectionCheckEnum checkGroupInputConnection(const Node& source,
                                                          int inputNb) const OVERRIDE;

    /**
     * @brief The ports input attribute accepts in acceptsInput(): one of them must take the
     * output. describeInputPort() by default. Any thread.
     **/
    virtual std::vector<PortDescriptor> acceptedInputPorts(const NetworkAttribute& attribute) const
    {
        return { describeInputPort(attribute) };
    }

protected:
    /**
     * @brief Called once input inputNb is connected to a node and the output it reads is settled,
     * except in a load or a paste. Main thread.
     **/
    virtual void onPortConnected(int /*inputNb*/)
    {
    }

    /**
     * @brief Called on the node input inputNb of reader reads, through Dots, once reader's
     * onPortConnected() ran for it. Main thread.
     **/
    virtual void onReaderConnected(const NetworkNode& /*reader*/,
                                   int /*inputNb*/)
    {
    }

    /**
     * @brief Called first when a node is about to load serialization's knob values, so that a
     * subclass can shape its knobs for them. Main thread.
     **/
    virtual void onAboutToLoadKnobs(const Serialization::NodeSerializationPtr& /*serialization*/)
    {
    }

    /**
     * @brief Makes next the node's layout: the attribute knobs, their variant knobs and their groups
     * are deleted and next's attribute knobs created, and the ports become those shown before that
     * next or the extra attributes have, then next's default ports that were no attribute before. A connection whose port goes away is undone; the others
     * stay, typed or not. Returns the deleted knobs by attribute name, which hold their values
     * still. next must outlive the node. Main thread.
     **/
    std::map<std::string, KnobIPtr> replaceLayout(const NetworkNodeLayout& next);

    // The page the hidden knobs are on, which holds the knobs of attributes without a page.
    KnobPagePtr getFirstPage() const
    {
        return _firstPage.lock();
    }

    // The node node passes on through Dots, node itself when it is no Dot.
    static NodePtr sourceThroughDots(const NodePtr& node);

    virtual KnobStringPtr getInputOutputsKnob() const OVERRIDE FINAL;

    /**
     * @brief Republishes the shown inputs' descriptors from describeInputPort() and emits
     * Node::outputsChanged() so the node's ports are redrawn. Connections that no longer
     * type-check stay, and checkConnection() reports them. Main thread.
     **/
    void refreshInputPorts();

    /**
     * @brief Makes attributes, which should be port-only, the node's attributes besides its
     * layout's, for a node whose ports the user defines. Only the attributes change: call
     * setPorts() with no ports afterwards, on a live node, to show them in order. An earlier
     * list stays in memory until the node is deleted, so pointers findAttribute() gave stay
     * valid. Main thread.
     **/
    void setExtraAttributes(std::vector<NetworkAttribute> attributes);

    /**
     * @brief Creates another knob of attribute, of variant's kind, dimensions, defaults, name and
     * label, placed after the attribute's knob and its earlier variants. A connection to the
     * attribute's port disables it like the attribute's own knob, and its show-port button
     * shows the attribute's port: for an input whose value type changes with the node's state,
     * each type then has a knob of its own. Null when the attribute has no knob. Main thread,
     * from initializeKnobs().
     **/
    KnobIPtr addVariantKnob(const std::string& attribute,
                            const NetworkAttribute& variant);

    // The list setExtraAttributes() set last, null before the first.
    const std::vector<NetworkAttribute>* getExtraAttributes() const
    {
        return _extraAttributes.load(std::memory_order_acquire);
    }

    /**
     * @brief Makes the next setPorts() treat port from as the same port as to: the connection
     * and the output name it reads stay with it, whatever its place in the list. Call it when
     * the user renamed the attribute, after setExtraAttributes(). Main thread.
     **/
    void renamePort(const std::string& from,
                    const std::string& to);

    /**
     * @brief Publishes the layout's default ports and the extra attributes as the inputs; for
     * a constructor, before the node has any connection.
     **/
    void publishDefaultPorts();

    /**
     * @brief Called first when the node's saved state is about to be loaded, to set the extra
     * attributes from serialization before the saved ports are applied.
     **/
    virtual void restoreExtraAttributes(const Serialization::NodeSerializationPtr& /*serialization*/)
    {
    }

    virtual void initializeKnobs() OVERRIDE;

    virtual void onKnobsLoaded() OVERRIDE;

    virtual bool knobChanged(KnobI* k,
                             ValueChangedReasonEnum reason,
                             ViewSpec view,
                             double time,
                             bool originatedFromMainThread) OVERRIDE WARN_UNUSED_RETURN;

private:
    struct SpecStorage {
        std::vector<std::string> labels;
        std::vector<PortDescriptor> ports;
    };

    // The inputs follow the ports, which change at run time, so the spec has none: the input
    // readers below read the published ports instead, which a reader on another thread can hold.
    virtual const NodeSpec* nodeSpec() const OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        return &_spec;
    }

    virtual bool refusesInputNode(int inputNb,
                                  const Node& upstream,
                                  std::string* reason) const OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual int getNInputs() const OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual std::string getInputLabel(int inputNb) const OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual bool isInputOptional(int inputNb) const OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual bool isInputMask(int inputNb) const OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual DataKindEnum getInputDataKind(int inputNb) const OVERRIDE FINAL WARN_UNUSED_RETURN;

    std::shared_ptr<const SpecStorage> currentSpec() const
    {
        return _current.load(std::memory_order_acquire);
    }

    virtual void onKnobsAboutToBeLoaded(const Serialization::NodeSerializationPtr& serialization) OVERRIDE FINAL;

    virtual StatusEnum render(const RenderActionArgs& args) OVERRIDE FINAL WARN_UNUSED_RETURN;

    virtual void onInputChanged(int inputNb) OVERRIDE FINAL;

    virtual void onInputConnectionChanged(int inputNb) OVERRIDE FINAL;

    std::vector<std::string> sanitizePorts(const std::vector<std::string>& ports) const;

    void publishSpec(const std::vector<std::string>& ports);

    void applyPorts(const std::vector<std::string>& ports);

    // Creates current's pages that do not exist yet and its attribute knobs, then makes current
    // and the knobs the node's layout and attribute knobs.
    void createAttributeKnobs(const NetworkNodeLayout& current);

    void refreshKnobsEnabled();

    static void enableUnlinkedDimensions(KnobI* knob);

    // Writes text to the ports knob without calling knobChanged().
    void writePortsKnob(const std::string& text);

    // Tells the builder this node sits in that its graph changed.
    void noteBuilderEdited() const;

    std::atomic<const NetworkNodeLayout*> _layout;
    NodeSpec _spec;
    std::atomic<std::shared_ptr<const SpecStorage>> _current;
    // applyPorts() disconnects ports that move and reconnects them at their new index; their
    // output names and knob states must survive that.
    bool _applyingPorts;
    // The port renamed by the edit applyPorts() is about to apply: from and to.
    std::pair<std::string, std::string> _pendingRename;
    // Written on the main thread only.
    std::atomic<AttributeKnobsPtr> _attributeKnobs;
    std::vector<KnobIWPtr> _attributeGroups;
    KnobPageWPtr _firstPage;
    std::multimap<std::string, KnobIWPtr> _variantKnobs;
    // The attributes setExtraAttributes() set: the latest, and every list ever set.
    std::atomic<const std::vector<NetworkAttribute>*> _extraAttributes;
    std::vector<std::unique_ptr<const std::vector<NetworkAttribute>>> _extraHistory;
    // The knobs disabled because a port of theirs is connected; only these are enabled again, so
    // a knob disabled for any other reason stays disabled.
    std::set<KnobI*> _disabledKnobs;
    KnobStringWPtr _portsKnob;
    KnobStringWPtr _inputOutputsKnob;
    KnobIntWPtr _portFoldKnob;
    KnobStringWPtr _collapsedGroupsKnob;
};

/**
 * @brief Replaces the ports of a network node, undoably: undo restores the ports, their
 * connections and the outputs they read.
 **/
class NetworkEditPortsCommand
    : public UndoCommand {
public:
    NetworkEditPortsCommand(const NodePtr& node,
                            const std::vector<std::string>& ports,
                            const std::string& text = "Edit Ports");

    virtual void redo() OVERRIDE FINAL;

    virtual void undo() OVERRIDE FINAL;

private:
    NodeWPtr _node;
    std::vector<std::string> _before;
    std::vector<std::string> _after;
    std::map<std::string, NodeWPtr> _connections;
    std::map<std::string, std::string> _outputs;
};

/**
 * @brief The NetworkEditPortsCommand that shows (or hides) attribute of node. False when node
 * is not a network node or attribute cannot be shown (or hidden); command is then null, and
 * also when attribute already is (or is not) a port.
 **/
bool makeNetworkPortCommand(const NodePtr& node,
                            const std::string& attribute,
                            bool show,
                            UndoCommandPtr* command);

/**
 * @brief Shows attribute of node, a network node, through a NetworkEditPortsCommand pushed on
 * node. True when attribute is then a port; false, pushing nothing, when node is not a network
 * node or attribute is not linkable. Main thread.
 **/
bool showNetworkPort(const NodePtr& node,
                     const std::string& attribute);

/**
 * @brief Hides attribute of node, a network node, through a NetworkEditPortsCommand pushed on
 * node, disconnecting it. True when attribute is then not a port; false, pushing nothing, when
 * node is not a network node or attribute is port-only or not an attribute. Main thread.
 **/
bool hideNetworkPort(const NodePtr& node,
                     const std::string& attribute);

/**
 * @brief Sets the fold and the collapsed port groups of a network node, undoably.
 **/
class NetworkPresentationCommand
    : public UndoCommand {
public:
    NetworkPresentationCommand(const NodePtr& node,
                               NetworkPortFold fold,
                               const std::vector<std::string>& collapsedGroups,
                               const std::string& text);

    virtual void redo() OVERRIDE FINAL;

    virtual void undo() OVERRIDE FINAL;

private:
    void apply(NetworkPortFold fold,
               const std::vector<std::string>& collapsedGroups);

    NodeWPtr _node;
    NetworkPortFold _beforeFold;
    NetworkPortFold _afterFold;
    std::vector<std::string> _beforeGroups;
    std::vector<std::string> _afterGroups;
};

/**
 * @brief Folds node, a network node, to fold through a NetworkPresentationCommand pushed on
 * node. False, pushing nothing, when node is not a network node; true without pushing when it
 * already is folded so. Main thread.
 **/
bool setNetworkPortFold(const NodePtr& node,
                        NetworkPortFold fold);

/**
 * @brief Collapses (or expands) the port group of page on node, a network node, through a
 * NetworkPresentationCommand pushed on node. False, pushing nothing, when node is not a network
 * node; true without pushing when the group already is so. Main thread.
 **/
bool setNetworkGroupCollapsed(const NodePtr& node,
                              const std::string& page,
                              bool collapsed);

/**
 * @brief The knob a network node holds for attribute, created on holder with the attribute's
 * label, defaults and range and named after the attribute (or its ramp), on no page yet. Null for
 * an attribute that is a port only.
 **/
KnobIPtr createNetworkAttributeKnob(EffectInstance* holder,
                                    const NetworkAttribute& attribute);

std::string networkJoinPorts(const std::vector<std::string>& ports);

std::vector<std::string> networkSplitPorts(const std::string& text);

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Network_NetworkNode_h
