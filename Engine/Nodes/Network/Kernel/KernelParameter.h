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

#ifndef Engine_Nodes_Network_Kernel_KernelParameter_h
#define Engine_Nodes_Network_Kernel_KernelParameter_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "Engine/EngineFwd.h"
#include "Engine/Geo/GeoKernelBinding.h"
#include "Engine/Nodes/Network/Kernel/KernelNode.h"
#include "Engine/Nodes/Network/NetworkBuilder.h"

#define PLUGINID_KERNEL_PARAMETER "kernel_Parameter"

#define kKernelParameterParamType "type"
#define kKernelParameterParamName "parameterName"
#define kKernelParameterParamShowOnBuilderPanel "showOnBuilderPanel"
#define kKernelParameterParamFloatValue "floatValue"
#define kKernelParameterParamIntValue "intValue"
#define kKernelParameterParamToggleValue "toggleValue"
#define kKernelParameterParamVectorValue "vectorValue"
#define kKernelParameterParamColorValue "colorValue"
#define kKernelParameterParamStringValue "stringValue"
#define kKernelParameterParamRampValue "rampValue"
// Ramp only: where the ramp is read, an optional input.
#define kKernelParameterParamPosition "position"
#define kKernelParameterValueOutput "value"

// What a Parameter is called when its node's script name gives no usable parameter name.
#define kKernelParameterFallbackName "parameter"

NATRON_NAMESPACE_ENTER

// In the order of the Type knob's entries.
enum class KernelParameterType {
    Float = 0,
    Int,
    Toggle,
    Vector,
    Color,
    String,
    Ramp,
};

/**
 * @brief A value of a kernel builder that the kernel reads with the ch function of its type, by
 * name. It can be shown on the builder's panel as a control, an alias of its value knob. The
 * value never appears in the generated source, so animating it does not recompile the kernel.
 **/
class KernelParameterNode
    : public KernelNode {
public:
    static EffectInstance* BuildEffect(NodePtr node)
    {
        return new KernelParameterNode(node);
    }

    explicit KernelParameterNode(NodePtr node);

    virtual ~KernelParameterNode();

    // Any thread.
    KernelParameterType getType() const;

    // Any thread.
    std::string getParameterName() const;

    // The attribute, and knob name, holding the value of a parameter of type.
    static const char* valueAttribute(KernelParameterType type);

    // The ch function that reads a parameter of type.
    static const char* readFunction(KernelParameterType type);

    // The knob holding the value of the current type.
    KnobIPtr getValueKnob() const;

    KnobBoolPtr getShowOnBuilderPanelKnob() const;

    /**
     * @brief The builder control the value knob is an alias of; null when it is not shown on the
     * builder's panel.
     **/
    KnobIPtr getBuilderControl() const;

    /**
     * @brief Why the parameter name cannot be read by the kernel, empty when it can: it is not a
     * valid parameter name, it is a built-in control of the builder (Run Over, Group), or an
     * earlier Parameter of the builder has it. Any thread.
     *
     * A Parameter inside a Group belongs to the builder around the outermost Group, whose kernel
     * reads it: that builder's panel shows it, and its name is unique among the builder's
     * Parameters and those of every Group nested in it.
     **/
    std::string getNameProblem() const;

    /**
     * @brief The parameters of every active Parameter node of builder and of the Groups nested in
     * it, in graph order, at time, as the ch functions read them, keyed by parameter name. A Parameter whose name has a problem is left out, and
     * of two with one name the earlier wins. Reads the value knobs, shown on the panel or not.
     * Any thread.
     **/
    static GeoKernelParameters readParameters(const NetworkBuilder& builder,
                                              double time,
                                              ViewIdx view);

    // "<output> = chf("<name>");" or the ch function of the type; a ramp reads at its position input.
    virtual std::string expandCode(const std::function<std::string(const std::string&)>& input,
                                   const std::function<std::string(const std::string&)>& output) const OVERRIDE;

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

    // Shows a parameter that starts shown, once the node has its final name and group.
    virtual void onEffectCreated(bool mayCreateFileDialog,
                                 const CreateNodeArgs& args) OVERRIDE;

    virtual bool knobChanged(KnobI* k,
                             ValueChangedReasonEnum reason,
                             ViewSpec view,
                             double time,
                             bool originatedFromMainThread) OVERRIDE WARN_UNUSED_RETURN;

    virtual void onScriptNameChanged(const std::string& fullyQualifiedName) OVERRIDE;

private:
    // Shows the value knob of the current type and hides the others.
    void refreshValueKnobs();

    // Shows the position input of a ramp and removes it from the other types.
    void refreshPositionPort();

    // The node's script name made a parameter name no other Parameter of the builder has.
    std::string getDefaultParameterName() const;

    /**
     * @brief Makes the builder's panel match Show On Builder Panel: a control named after the
     * parameter, aliasing the current value knob, or none; a name with a problem gets a warning
     * instead. A control no other knob aliases any more is removed. Main thread.
     **/
    void syncBuilderControl();

    // syncBuilderControl() of every other Parameter of the builder, whose name problems depend on this name. Main thread.
    void syncSiblings();

    // Removes the builder control when the node is deleted. Main thread.
    void releaseBuilderControl();
};

/** @brief Registers the Parameter plug-in for the kernel target. Main thread, once; later calls do nothing. */
void registerKernelParameterPlugin();

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Network_Kernel_KernelParameter_h
