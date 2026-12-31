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

#ifndef Engine_Nodes_Pyro_PyroMerge_h
#define Engine_Nodes_Pyro_PyroMerge_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <string>

#include "Engine/EngineFwd.h"
#include "Engine/Nodes/NativeEffectBase.h"

#define PLUGINID_NATRON_PYROMERGE "PyroMerge"

NATRON_NAMESPACE_ENTER

inline constexpr int kPyroMergeInputCount = 32;

/**
 * @brief Joins pyro microsolver chains: the solver runs its inputs' chains in input order.
 * It is not a step itself.
 **/
class PyroMerge
    : public NativeEffectBase {
public:
    static constexpr InputSpec kInputs[] = {
        InputSpec { .label = "Input 1", .kind = eDataKindNetwork, .optional = true },
        InputSpec { .label = "Input ", .kind = eDataKindNetwork, .role = InputRole::Variadic, .optional = true, .count = kPyroMergeInputCount - 1, .firstNumber = 2 },
    };

    static constexpr NodeSpec kNodeSpec = {
        .id = PLUGINID_NATRON_PYROMERGE,
        .label = "PyroMerge",
        .description = "Joins pyro microsolver chains. PyroSolver runs the chain on Input 1 first, then the one on Input 2, "
                       "and so on, and then continues with the nodes downstream. Disabled, it runs Input 1 only.",
        .grouping = PLUGIN_GROUP_PYRO,
        .majorVersion = 1,
        .minorVersion = 0,
        .icon = NATRON_IMAGES_PATH "NativeNodes/PyroMerge.svg",
        .outputKind = eDataKindNetwork,
        .inputs = kInputs,
        .mainInput = 0,
    };

    static EffectInstance* BuildEffect(NodePtr node)
    {
        return new PyroMerge(node);
    }

    explicit PyroMerge(NodePtr node);
    virtual ~PyroMerge();

    virtual bool refusesInputNode(int inputNb,
                                  const Node& upstream,
                                  std::string* reason) const OVERRIDE FINAL WARN_UNUSED_RETURN;

private:
    virtual const NodeSpec* nodeSpec() const OVERRIDE FINAL WARN_UNUSED_RETURN;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Pyro_PyroMerge_h
