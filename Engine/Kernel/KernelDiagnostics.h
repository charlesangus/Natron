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

#include <string>

#include "Global/GlobalDefines.h"

#include "Engine/Kernel/KernelLexer.h"

NATRON_NAMESPACE_ENTER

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
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Kernel_KernelDiagnostics_h
