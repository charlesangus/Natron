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

#ifndef Engine_Nodes_Scene_Shaders_ShaderGroup_h
#define Engine_Nodes_Scene_Shaders_ShaderGroup_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <list>
#include <optional>
#include <string>
#include <vector>

#include "Engine/Nodes/Network/NetworkGroup.h"
#include "Engine/Nodes/Network/NetworkNode.h"
#include "Engine/Nodes/Scene/Shaders/ShaderParameter.h"

#define PLUGINID_NATRON_SHADERGROUP "ShaderGroup"
#define PLUGINID_NATRON_SHADERGROUPINPUT "ShaderGroupInput"
#define PLUGINID_NATRON_SHADERGROUPOUTPUT "ShaderGroupOutput"

// Group Input and Group Output: the name of the Group's port the connector is, as typed; empty
// names it after the node.
#define kShaderGroupParamPortName "portName"
// Group Input and Group Output: the type of the Group's port, an id of shaderGroupPortTypes().
#define kShaderGroupParamType "type"
// The inner port of a connector: a Group Input's output, a Group Output's input.
#define kShaderGroupValuePort "value"
// Group Output: the secret, saved key the Group orders its outputs by.
#define kShaderGroupOutputParamOrder "outputOrder"
// Group Output: secret and saved, set once its Type is chosen, by hand or by a first connection.
#define kShaderGroupOutputParamTypeSet "typeSet"

NATRON_NAMESPACE_ENTER

/**
 * @brief A type a Group port can have: a type of one or more shader targets, with its class in
 * them. The targets' type tables give them all.
 **/
struct ShaderGroupPortType {
    // The Type knob's option id: the type, followed by its targets when another target names
    // another class the same.
    std::string id;
    std::string label;
    // The targets' own name for the type.
    std::string type;
    PortTypeClass typeClass = PortTypeClass::Custom;
    std::vector<std::string> targets;
    // The Parameter value a Group Input of the type holds; none for a type without values, such
    // as closures, BSDFs and arrays.
    std::optional<ShaderParameterType> valueType;
};

// Every type of every shader target, ordered by type name. Any thread; built once.
const std::vector<ShaderGroupPortType>& shaderGroupPortTypes();

// The index in shaderGroupPortTypes() of id; -1 when there is none.
int shaderGroupPortTypeIndex(const std::string& id);

/**
 * @brief Registers the Group Input and Group Output plug-ins of the shader targets. Main thread,
 * once; later calls do nothing.
 **/
void registerShaderGroupPlugins();

/**
 * @brief What Group Input and Group Output share: a Port Name naming the Group's port and a Type
 * typing it and the connector's inner value port.
 **/
class ShaderGroupConnectorNode
    : public NetworkNode,
      public NetworkGroupConnector {
public:
    // The Port Name, trimmed and made a USD identifier as a Parameter Name is; empty when unset.
    virtual std::string getPortName() const OVERRIDE FINAL;

    // getPortName(), else the node's label made a USD identifier.
    virtual std::string getEffectivePortName() const OVERRIDE FINAL;

    // The Type's type name in its targets.
    virtual std::string getPortType() const OVERRIDE FINAL;

    // The entry of shaderGroupPortTypes() the Type picks. Any thread.
    const ShaderGroupPortType& getPortTypeEntry() const;

    int getPortTypeIndex() const;

protected:
    explicit ShaderGroupConnectorNode(NodePtr node);

    // Sets the Type without marking it chosen by hand.
    void setPortTypeIndex(int index);

    // Whether the Type is being set by setPortTypeIndex().
    bool isSettingPortType() const
    {
        return _settingType;
    }

    virtual void onKnobsLoaded() OVERRIDE;

    virtual bool knobChanged(KnobI* k,
                             ValueChangedReasonEnum reason,
                             ViewSpec view,
                             double time,
                             bool originatedFromMainThread) OVERRIDE WARN_UNUSED_RETURN;

    // Called when the Type changed, before the Group hears of it. Main thread.
    virtual void onPortTypeChanged()
    {
    }

    // Tells the enclosing Group its ports changed.
    void notifyGroup() const;

private:
    bool _settingType;
};

/**
 * @brief Group Input: one input of the enclosing Group. Inside, its value output carries what
 * the Group's input of the same name reads. A type with values holds one, which the Group's
 * panel shows while the input is not connected.
 **/
class ShaderGroupInputNode
    : public ShaderGroupConnectorNode {
public:
    static EffectInstance* BuildEffect(NodePtr node)
    {
        return new ShaderGroupInputNode(node);
    }

    explicit ShaderGroupInputNode(NodePtr node);

    virtual bool isGroupInputConnector() const OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        return true;
    }

    virtual int getGroupInputOrder() const OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual void setGroupInputOrder(int order) OVERRIDE FINAL;

    virtual bool isGroupOutputPort() const OVERRIDE FINAL
    {
        return false;
    }

    // One output, typed by the Type.
    virtual const std::vector<OutputPortDescriptor>& getOutputPorts() const OVERRIDE FINAL;

    virtual bool hasVaryingOutputs() const OVERRIDE FINAL
    {
        return true;
    }

    // A Group Input of a filename or asset type stands for an image of the Group's Input outside.
    virtual bool carriesImagePath() const OVERRIDE FINAL;

    // Sets the Type to input's own type, else to the first that feeds it.
    virtual void followPipeInput(const PortDescriptor& input,
                                 const std::vector<std::string>& inputTargets) OVERRIDE FINAL;

    // The knob holding the value of the Type; null for a type without values.
    KnobIPtr getValueKnob() const;

protected:
    virtual void initializeKnobs() OVERRIDE FINAL;

    virtual void onKnobsLoaded() OVERRIDE FINAL;

    virtual bool knobChanged(KnobI* k,
                             ValueChangedReasonEnum reason,
                             ViewSpec view,
                             double time,
                             bool originatedFromMainThread) OVERRIDE FINAL WARN_UNUSED_RETURN;

    virtual void onPortTypeChanged() OVERRIDE FINAL;

private:
    // Shows the value knob of the Type and hides the others.
    void refreshValueKnobs();

    KnobIntWPtr _order;
};

/**
 * @brief Group Output: one output of the enclosing Group, named by its Port Name, carrying what
 * its value input reads. Until its Type is chosen, its first connection picks it.
 **/
class ShaderGroupOutputNode
    : public ShaderGroupConnectorNode {
public:
    static EffectInstance* BuildEffect(NodePtr node)
    {
        return new ShaderGroupOutputNode(node);
    }

    explicit ShaderGroupOutputNode(NodePtr node);

    virtual bool isGroupOutputPort() const OVERRIDE FINAL
    {
        return true;
    }

    virtual int getOutputOrder() const OVERRIDE FINAL;
    virtual void setOutputOrder(int order) OVERRIDE FINAL;

    // Whether the Type was chosen, so that a connection no longer picks it.
    bool isTypeSet() const;

    // The value port typed by the Type.
    virtual PortDescriptor describeInputPort(const NetworkAttribute& attribute) const OVERRIDE FINAL;

    virtual bool hasVaryingInputs() const OVERRIDE FINAL
    {
        return true;
    }

    // The value port takes what one of the accepted types takes on that type's own targets.
    virtual bool acceptsInput(const NetworkAttribute& attribute,
                              const std::vector<std::string>& outputTargets,
                              const OutputPortDescriptor& output,
                              const std::vector<std::string>& inputTargets,
                              std::string* reason) const OVERRIDE FINAL;

    // Every type while the Type is not chosen; the Type's otherwise.
    virtual std::vector<PortDescriptor> acceptedInputPorts(const NetworkAttribute& attribute) const OVERRIDE FINAL;

    // Applies a Type and chosen state, as undoing the Type a connection picked does.
    void applyTypeState(int index,
                        bool typeSet);

protected:
    virtual void initializeKnobs() OVERRIDE FINAL;

    virtual void onKnobsLoaded() OVERRIDE FINAL;

    virtual bool knobChanged(KnobI* k,
                             ValueChangedReasonEnum reason,
                             ViewSpec view,
                             double time,
                             bool originatedFromMainThread) OVERRIDE FINAL WARN_UNUSED_RETURN;

    // Picks the Type from the first connection.
    virtual void onPortConnected(int inputNb) OVERRIDE FINAL;

    virtual void onPortTypeChanged() OVERRIDE FINAL;

private:
    KnobIntWPtr _order;
    KnobBoolWPtr _typeSet;
    bool _applyingTypeState;
};

/**
 * @brief A Group of shader nodes: a builder nested in a material network, or in another Group,
 * that shows its connectors as ports. Its inputs are its Group Input nodes, in their order keys'
 * order, each named by its Port Name and typed by its Type; its outputs are its Group Output
 * nodes, likewise. Each Group Input of a type with values has a control on the Group's panel,
 * an alias of its value, in input order, disabled while the input is connected. A Group holds
 * neither the builder's Inputs nor its Output, and connectors live in Groups only.
 **/
class ShaderGroup
    : public NetworkGroup {
public:
    static EffectInstance* BuildEffect(NodePtr n)
    {
        return new ShaderGroup(n);
    }

    explicit ShaderGroup(const NodePtr& node);

    virtual ~ShaderGroup();

    static std::vector<std::string> builderTargets();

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
        return PLUGINID_NATRON_SHADERGROUP;
    }

    virtual std::string getPluginLabel() const OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        return "Group";
    }

    virtual std::string getPluginDescription() const OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual void getPluginGrouping(std::list<std::string>* grouping) const OVERRIDE FINAL;

    // The Group Input node of input inputNb; null when there is none.
    ShaderGroupInputNode* getShaderGroupInput(int inputNb) const;

    // The panel control of input inputNb; null when it has none.
    KnobIPtr getInputControl(int inputNb) const;

    // A new Group holds a float Group Input wired to a Group Output.
    virtual void populateNewGraph() OVERRIDE FINAL;

    // The input's type and class are its Group Input's.
    virtual std::optional<PortDescriptor> getInputPortDescriptor(int inputNb) const OVERRIDE FINAL;

    // An input of a filename or asset type takes an image from an Input of the builder.
    virtual ConnectionCheckEnum checkGroupInputConnection(const Node& source,
                                                          int inputNb) const OVERRIDE FINAL;

    /**
     * @brief Makes the panel controls match the Group Inputs: one per input of a type with values,
     * in input order, enabled unless the input is connected. Main thread; does nothing in a load,
     * which restores the controls itself.
     **/
    void syncInputControls();

    /**
     * @brief Sets the node's warning from getProblem(), the Group Outputs with nothing connected
     * and the inputs whose control could not be made. Main thread.
     **/
    void refreshWarning();

protected:
    virtual PortTypeClass getPortTypeClass(const std::string& type) const OVERRIDE FINAL;

    virtual OutputPortDescriptor describeGroupOutput(const NetworkGroupConnector& connector) const OVERRIDE FINAL;

    virtual std::vector<std::string> getInputPortTargets(int inputNb) const OVERRIDE FINAL;

    virtual void initializeKnobs() OVERRIDE FINAL;

private:
    bool _syncingControls;
    // The inputs whose control a knob of the Group's own name keeps from being made.
    std::vector<std::string> _blockedControls;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Scene_Shaders_ShaderGroup_h
