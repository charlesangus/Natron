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

#ifndef Engine_Kernel_KernelDiagnostics_h
#define Engine_Kernel_KernelDiagnostics_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <cstdint>
#include <string>
#include <vector>

#include "Global/GlobalDefines.h"

#include "Engine/Kernel/KernelLexer.h"
#include "Engine/Kernel/KernelTypes.h"

NATRON_NAMESPACE_ENTER

/** @brief What a name offered by KernelSourceDiagnoser::kernelInputAttributes() stands for. */
enum class KernelAttributeClass : std::uint8_t {
    ePoint,
    ePrimitive,
    eVertex,
    eDetail,
    // A volume grid, read as @name.
    eGrid,
    // A local of a kernel graph's Code node.
    eVariable,
};

struct KernelInputAttribute {
    std::string name;
    KernelType type;
    KernelAttributeClass attributeClass = KernelAttributeClass::ePoint;
};

/**
 * @brief Implemented by a node whose kernel code an editor can check while the user types. The
 * editor finds it by a dynamic_cast of the node's effect; a node that is not one has no diagnosis.
 **/
class KernelSourceDiagnoser {
public:
    virtual ~KernelSourceDiagnoser() = default;

    /**
     * @brief Compiles source as the node would cook it in place of its kernel code, against the
     * node's binding as its last cook saw it, or an empty input when it has not cooked. Returns
     * false and fills error, with a 1-based line and column counted in source, on the first error.
     * Attributes the binding would create on write are not errors. Reads the node's knobs but never
     * changes them, its caches or any render state. Any thread, including while the node cooks.
     **/
    virtual bool diagnoseKernelSource(const std::string& /*source*/,
                                      KernelCompileError& /*error*/) const
    {
        return true;
    }

    /**
     * @brief The names, kernel types and classes the node's last cook saw on input, or, for a
     * Code node, its declared inputs and outputs as eVariable entries on input 0. Empty when it
     * has not cooked, when the input was not connected, and for an input the node lacks. Never
     * cooks anything and keeps no geometry alive. Any thread.
     **/
    virtual std::vector<KernelInputAttribute> kernelInputAttributes(int /*input*/) const
    {
        return std::vector<KernelInputAttribute>();
    }

    /** @brief The script names of the user parameters the ch functions read, as Create Parameters makes them. Any thread. */
    virtual std::vector<std::string> kernelParameterNames() const
    {
        return std::vector<std::string>();
    }
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Kernel_KernelDiagnostics_h
