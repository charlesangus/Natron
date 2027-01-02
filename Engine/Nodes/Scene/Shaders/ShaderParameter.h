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

#ifndef Engine_Nodes_Scene_Shaders_ShaderParameter_h
#define Engine_Nodes_Scene_Shaders_ShaderParameter_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <string>
#include <vector>

#include "Engine/Nodes/Network/NetworkNode.h"

#define PLUGINID_NATRON_SHADERPARAMETER "ShaderParameter"

#define kShaderParameterParamType "type"
#define kShaderParameterParamName "parameterName"
#define kShaderParameterParamShowOnBuilderPanel "showOnBuilderPanel"
#define kShaderParameterParamFloatValue "floatValue"
#define kShaderParameterParamIntValue "intValue"
#define kShaderParameterParamBoolValue "boolValue"
#define kShaderParameterParamVectorValue "vectorValue"
#define kShaderParameterParamColorValue "colorValue"
#define kShaderParameterParamStringValue "stringValue"
#define kShaderParameterParamBooleanValue "booleanValue"
#define kShaderParameterParamColor4Value "color4Value"
#define kShaderParameterParamVector2Value "vector2Value"
#define kShaderParameterParamVector4Value "vector4Value"
#define kShaderParameterParamFilenameValue "filenameValue"
// Secret and saved: the material input the Parameter was loaded from, as a property path such as
// /Looks/M.inputs:roughness.
#define kShaderParameterParamSourceProperty "sourceProperty"

// The name a Parameter falls back to when its node has no script name a USD identifier can start from.
#define kShaderParameterFallbackName "parameter"

NATRON_NAMESPACE_ENTER

// In the order of the Type knob's entries. The last five feed MaterialX inputs, whose boolean,
// colour4, vector2, vector4 and filename types no other target has.
enum class ShaderParameterType {
    Float = 0,
    Int,
    Bool,
    Vector,
    Color,
    String,
    Boolean,
    Color4,
    Vector2,
    Vector4,
    Filename,
};

/**
 * @brief A value of a material builder's network that every renderer reads: authored as the
 * input inputs:<name> of the material, which each shader input it feeds connects to, so that it
 * can be set or overridden on the material without opening the network. Optionally shown on the
 * builder's panel as a control, an alias of its value knob.
 **/
class ShaderParameter
    : public NetworkNode {
public:
    static EffectInstance* BuildEffect(NodePtr node)
    {
        return new ShaderParameter(node);
    }

    explicit ShaderParameter(NodePtr node);

    virtual ~ShaderParameter();

    // Any thread.
    ShaderParameterType getType() const;

    // The name of the material's interface input, without its inputs: namespace. Any thread.
    std::string getParameterName() const;

    // The attribute, and knob name, holding the value of a parameter of type.
    static const char* valueAttribute(ShaderParameterType type);

    // Main thread.
    void setSourceProperty(const std::string& propertyPath);

    // Any thread.
    std::string getSourceProperty() const;

    // The knob holding the value of the current type.
    KnobIPtr getValueKnob() const;

    // Whether knob holds the value of one of the types.
    bool isValueKnob(const KnobI* knob) const;

    KnobBoolPtr getShowOnBuilderPanelKnob() const;

    /**
     * @brief The builder control the value knob is an alias of: the knob the value is read from,
     * null when it is not shown on the builder's panel.
     **/
    KnobIPtr getBuilderControl() const;

    /**
     * @brief name made a USD identifier: every character one cannot hold becomes '_', and one
     * starting with a digit gets a leading '_'. An empty name becomes kShaderParameterFallbackName.
     **/
    static std::string sanitizeName(const std::string& name);

    // One output, whose type follows the Type knob.
    virtual const std::vector<OutputPortDescriptor>& getOutputPorts() const OVERRIDE;

    virtual bool hasVaryingOutputs() const OVERRIDE
    {
        return true;
    }

    // Sets the Type to the one that input reads without converting, else to the first that feeds it.
    virtual void followPipeInput(const PortDescriptor& input,
                                 const std::vector<std::string>& inputTargets) OVERRIDE;

protected:
    virtual void initializeKnobs() OVERRIDE;

    virtual void onKnobsLoaded() OVERRIDE;

    virtual bool knobChanged(KnobI* k,
                             ValueChangedReasonEnum reason,
                             ViewSpec view,
                             double time,
                             bool originatedFromMainThread) OVERRIDE WARN_UNUSED_RETURN;

    virtual void onScriptNameChanged(const std::string& fullyQualifiedName) OVERRIDE;

private:
    // Shows the value knob of the current type and hides the others.
    void refreshValueKnobs();

    /**
     * @brief Makes the builder's panel match Show On Builder Panel: a control named after the
     * parameter, aliasing the current value knob, or none. A control no other knob aliases any
     * more is removed. Main thread.
     **/
    void syncBuilderControl();

    /**
     * @brief Removes the builder control when the node is deleted, as the toggle off does; undoing
     * the deletion reactivates the node, which shows it again. A control other knobs alias stays,
     * aliased by the value knob still. Main thread.
     **/
    void releaseBuilderControl();

    std::string getDefaultParameterName() const;

    KnobStringWPtr _sourceProperty;
};

/**
 * @brief The Parameter node's layout: a Type, a Parameter Name, a Show On Builder Panel toggle and
 * one value knob per type, every shader target, no inputs and one output.
 **/
NetworkNodeLayout shaderParameterLayout();

// Adds the Parameter node's layout and registers its plug-in. Main thread, at startup.
void registerShaderParameterPlugin();

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Scene_Shaders_ShaderParameter_h
