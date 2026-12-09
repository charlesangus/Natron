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

#ifndef Engine_Nodes_Scene_Shaders_MtlxShaderNode_h
#define Engine_Nodes_Scene_Shaders_MtlxShaderNode_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <atomic>
#include <map>
#include <string>
#include <vector>

#include "Engine/Nodes/Network/NetworkNode.h"
#include "Engine/UndoRecorder.h"

// The choice of nodedef. Not "type": some MaterialX nodes have an input of that name.
#define kMtlxShaderNodeParamType "nodeType"
// Whether the Type was chosen by hand; until then the first connection chooses it.
#define kMtlxShaderNodeParamTypeSet "nodeTypeSet"

NATRON_NAMESPACE_ENTER

struct MtlxNodeVariant;

/**
 * @brief A MaterialX node: one plug-in per node name, whose Type knob chooses the nodedef. The
 * chosen nodedef's layout gives the node's knobs, ports, outputs and shader id.
 *
 * Until the Type is chosen by hand, a node still on its first Type with no input connected takes
 * a connection any of its types takes, and switches to the type that takes it. Changing the Type
 * rebuilds the knobs, carrying the values over where the types convert, and cuts the connections
 * that no longer type-check, warning with their names.
 **/
class MtlxShaderNode
    : public NetworkNode {
public:
    static EffectInstance* BuildEffect(NodePtr node);

    explicit MtlxShaderNode(NodePtr node);

    virtual ~MtlxShaderNode();

    // The index of the current variant in findMtlxNodeVariants() of the plug-in.
    int getVariantIndex() const
    {
        return _variant.load(std::memory_order_acquire);
    }

    // Whether the Type was chosen by hand.
    bool isTypeSet() const;

    virtual bool hasVaryingOutputs() const OVERRIDE
    {
        return true;
    }

    // Sets the Type to the first one, the current one first, with an output that feeds input.
    virtual void followPipeInput(const PortDescriptor& input,
                                 const std::vector<std::string>& inputTargets) OVERRIDE;

    virtual std::vector<PortDescriptor> acceptedInputPorts(const NetworkAttribute& attribute) const OVERRIDE;

    // What a Type change can change: the Type, the attribute knobs' values and the links.
    struct TypeState;

    TypeState captureTypeState() const;

    // Main thread.
    void applyTypeState(const TypeState& state);

protected:
    virtual void initializeKnobs() OVERRIDE;

    virtual bool knobChanged(KnobI* k,
                             ValueChangedReasonEnum reason,
                             ViewSpec view,
                             double time,
                             bool originatedFromMainThread) OVERRIDE WARN_UNUSED_RETURN;

    virtual void onPortConnected(int inputNb) OVERRIDE;

    virtual void onAboutToLoadKnobs(const Serialization::NodeSerializationPtr& serialization) OVERRIDE;

private:
    struct Link {
        NodeWPtr downstream;
        std::string input;
        NodeWPtr upstream;
        // Empty for the upstream node's first output.
        std::string output;
        std::string description;
    };

    bool isUntyped() const;

    /**
     * @brief Sets the Type knob without marking it chosen by hand. newLink names the input whose
     * connection asks for the type, if any: undoing the type change cuts that connection, which
     * the type it returns to does not take.
     **/
    void setTypeInternally(int index,
                           const std::string& newLink = std::string());

    /**
     * @brief Records the change from before to the node's state now in the undo step open on the
     * application's recorder, so that undoing the edit that changed the Type, or the connection
     * that typed the node, also restores the values and links the change reset or cut.
     **/
    void recordTypeChange(const UndoRecorderPtr& recorder,
                          const TypeState& before);

    UndoRecorderPtr recordingUndoRecorder() const;

    /**
     * @brief Makes variant index the node's layout. With adapt, the values carry over and the
     * links that no longer type-check are cut, with a warning; a load does neither.
     **/
    void switchVariant(int index,
                       bool adapt);

    void collectLinks(std::vector<Link>* inputs,
                      std::vector<Link>* outputs) const;

    void carryValues(const NetworkNodeLayout& before,
                     const std::map<std::string, KnobIPtr>& previous);

    std::vector<std::string> cutBrokenLinks(const std::vector<Link>& inputs,
                                            const std::vector<Link>& outputs);

    void scheduleGuiRefresh();

    const std::vector<MtlxNodeVariant>* _variants;
    std::atomic<int> _variant;
    KnobChoiceWPtr _typeKnob;
    KnobBoolWPtr _typeSetKnob;
    bool _settingType;
    bool _applyingTypeState;
    std::atomic<bool> _guiRefreshPending;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Scene_Shaders_MtlxShaderNode_h
