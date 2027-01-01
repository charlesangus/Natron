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

#ifndef Engine_Nodes_Scene_Shaders_ShaderPlaceholder_h
#define Engine_Nodes_Scene_Shaders_ShaderPlaceholder_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <atomic>
#include <deque>
#include <mutex>
#include <string>
#include <vector>

#include "Engine/Nodes/Network/NetworkNode.h"

#define PLUGINID_NATRON_SHADERPLACEHOLDER "ShaderPlaceholder"

// The prim the placeholder stands for, shown read-only.
#define kShaderPlaceholderParamPrimPath "primPath"
// The info:id of the prim's shader, shown read-only; empty for a shader without one.
#define kShaderPlaceholderParamShaderId "placeholderShaderId"
// The secret, saved list of the outputs found on the prim, one "name<TAB>type" per line.
#define kShaderPlaceholderParamOutputs "placeholderOutputs"

NATRON_NAMESPACE_ENTER

/**
 * @brief A shader of the stage that has no node: an unknown nodedef, or a prim with no info:id.
 * It has no inputs and one output per output found on the prim, and is read-only: a shader
 * connected to one is authored as a connection to the prim's output, and the prim itself is
 * never authored. Created by the node that loads the material, never from a menu.
 **/
class ShaderPlaceholder
    : public NetworkNode {
public:
    static EffectInstance* BuildEffect(NodePtr node)
    {
        return new ShaderPlaceholder(node);
    }

    explicit ShaderPlaceholder(NodePtr node);

    virtual ~ShaderPlaceholder();

    /**
     * @brief Makes the placeholder stand for the shader at primPath, whose info:id is shaderId
     * (empty for none) and which has outputs. An output's name is its name without the outputs:
     * namespace, its type a MaterialX type name; a type class left Custom is taken from that
     * table. Main thread.
     **/
    void setPlaceholderShape(const std::string& primPath,
                             const std::string& shaderId,
                             const std::vector<OutputPortDescriptor>& outputs);

    // The prim path the placeholder stands for. Any thread.
    std::string getPrimPath() const;

    // The info:id of the prim's shader; empty for none. Any thread.
    std::string getPlaceholderShaderId() const;

    // One output per output of the prim. Any thread.
    virtual const std::vector<OutputPortDescriptor>& getOutputPorts() const OVERRIDE FINAL;

    virtual bool hasVaryingOutputs() const OVERRIDE FINAL
    {
        return true;
    }

protected:
    virtual void initializeKnobs() OVERRIDE FINAL;

    virtual void onKnobsLoaded() OVERRIDE FINAL;

    virtual bool knobChanged(KnobI* k,
                             ValueChangedReasonEnum reason,
                             ViewSpec view,
                             double time,
                             bool originatedFromMainThread) OVERRIDE FINAL WARN_UNUSED_RETURN;

private:
    // Publishes the outputs the Outputs knob holds, telling the node when they changed. Main thread.
    void refreshOutputs();

    // Every list ever published stays until the node is deleted, as getOutputPorts() hands out references.
    std::mutex _historyMutex;
    std::deque<std::vector<OutputPortDescriptor>> _history;
    std::atomic<const std::vector<OutputPortDescriptor>*> _outputs;
};

NetworkNodeLayout shaderPlaceholderLayout();

// Adds the placeholder's layout and registers its plug-in, left out of the menus. Main thread, at startup.
void registerShaderPlaceholderPlugin();

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Scene_Shaders_ShaderPlaceholder_h
