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

#ifndef Engine_Nodes_RFV_RFVSet_h
#define Engine_Nodes_RFV_RFVSet_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <string>
#include <vector>

#include "Engine/EngineFwd.h"
#include "Engine/Nodes/NativeEffectBase.h"

#define PLUGINID_NATRON_RFVSET "RFVSet"

#define kRFVSetParamPage "variables"
#define kRFVSetParamPageLabel "Variables"
#define kRFVSetParamVariables "localVariables"
#define kRFVSetParamVariablesLabel "Local Variables"
#define kRFVSetParamGlobalVariables "globalVariables"
#define kRFVSetParamGlobalVariablesLabel "Global Variables"
#define kRFVSetParamExistingVariable "existingVariable"
#define kRFVSetParamExistingVariableLabel "Existing Variable"
#define kRFVSetParamExistingVariableHint "Adds to this node a variable declared on the project or on another RFVSet "                           \
                                         "node, with the same type, dimensions and default, starting from its current value. It is not linked " \
                                         "to the one it was taken from. It goes in this group when the project declares its name, and in the "  \
                                         "Local Variables group otherwise."
#define kRFVSetExistingVariablePrompt "Add existing variable..."

NATRON_NAMESPACE_ENTER

inline constexpr InputSpec kRFVSetInputs[] = {
    InputSpec { .label = "Source", .kind = eDataKindPolymorphic },
};

/**
 * @brief Declares Reverse-Flow Variables for everything upstream of it. The variables are the
 * children of its two RFV groups, user groups on a user page so that the variables the user adds
 * are saved with the node. The Global Variables group holds the variables whose names the project
 * also declares, after the drop-down that adds an existing variable; the Local Variables group holds
 * the others. The node forwards its input unchanged, whatever its data kind.
 **/
class RFVSet
    : public NativeEffectBase {
public:
    static EffectInstance* BuildEffect(NodePtr node)
    {
        return new RFVSet(node);
    }

    explicit RFVSet(NodePtr node)
        : NativeEffectBase(node)
        , _variables()
        , _globalVariables()
        , _existingVariable()
    {
    }

    /**
     * @brief Lists in the existing-variable drop-down, after its prompt, the variables
     * RFV::getExistingVariables() finds for this node.
     **/
    void refreshExistingVariables();

    /**
     * @brief Moves to the Global Variables group the variables of the Local Variables group whose names
     * the project declares, and back the variables of the Global Variables group whose names it
     * does not. Returns whether any moved; the caller rebuilds the user knobs' GUI then.
     **/
    bool refreshVariableGroups();

private:
    /**
     * @brief Adds the variable chosen in the existing-variable drop-down, as one undo step, and
     * puts the drop-down back on its prompt. knobChanged() queues it rather than calls it: the
     * add rebuilds the user knobs' GUI, the drop-down's included.
     **/
    void addExistingVariableNow(const std::string& name);

    static constexpr NodeSpec kNodeSpec = {
        .id = PLUGINID_NATRON_RFVSET,
        .label = "RFVSet",
        .description = "Sets Reverse-Flow Variables for the nodes upstream of it. Each parameter in its "
                       "Variables and Global Variables groups is one variable, named by the parameter's script name. "
                       "The node passes its input through unchanged.",
        .grouping = PLUGIN_GROUP_RFV,
        .majorVersion = 1,
        .minorVersion = 0,
        .icon = NATRON_ICONS_PATH "natron/rfv.svg",
        .outputKind = eDataKindPolymorphic,
        .inputs = kRFVSetInputs,
    };

    virtual const NodeSpec* nodeSpec() const OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        return staticNodeSpec<kNodeSpec>();
    }

    virtual Route route(double time,
                        ViewIdx view) OVERRIDE FINAL WARN_UNUSED_RETURN;

    /**
     * @brief Requests the input under one context: the incoming one with this node's variables set
     * over it, each evaluated at time under the incoming context, so that a variable's expression
     * reading rfv sees what the nodes downstream set.
     **/
    virtual bool getInputContexts(int inputNb,
                                  double time,
                                  ViewIdx view,
                                  const RenderContextPtr& context,
                                  std::vector<RenderContextPtr>* contexts) const OVERRIDE FINAL;

    /**
     * @brief The variables this node declares, as its declaration snapshot holds them (see
     * RFV::getDeclarationSnapshot()), whatever the nodes upstream read of them.
     **/
    virtual RenderContextReadSet getOverriddenContextVariables(int inputNb) const OVERRIDE FINAL WARN_UNUSED_RETURN;

    /**
     * @brief FileStampRegistry::sessionStamp() when this node sets a project variable and a file
     * path upstream spells one: what that path names here is stamped only into the context keys of
     * the nodes upstream (see KnobFile::appendContextFileStamps()), and the nodes below key their
     * results by hashes alone, so they must not find them in the disk cache in a later launch.
     **/
    virtual void appendNodeContentHash(ContentHasher& h) const OVERRIDE FINAL;

    virtual void initializeKnobs() OVERRIDE FINAL;

    virtual bool knobChanged(KnobI* k,
                             ValueChangedReasonEnum reason,
                             ViewSpec view,
                             double time,
                             bool originatedFromMainThread) OVERRIDE FINAL;

    virtual void onUserKnobsChanged() OVERRIDE FINAL;

    virtual void onSettingsPanelOpened() OVERRIDE FINAL;

    virtual void refreshChoiceEntries(KnobChoice* knob) OVERRIDE FINAL;

    KnobGroupWPtr _variables;
    KnobGroupWPtr _globalVariables;
    KnobChoiceWPtr _existingVariable;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_RFV_RFVSet_h
