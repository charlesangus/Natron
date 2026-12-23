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

#ifndef Engine_Kernel_KernelGpuCodegen_h
#define Engine_Kernel_KernelGpuCodegen_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include "Global/GlobalDefines.h"

#include "Engine/Kernel/KernelBinding.h"
#include "Engine/Kernel/KernelTypes.h"

NATRON_NAMESPACE_ENTER

/** @brief How a value a context provides reaches a GPU run. */
enum class KernelGpuForm : std::uint8_t {
    // A value per element: a binding is loaded before the body and stored after it, and a function
    // runs in the shader.
    ePerElement,
    // One value for the whole run, which the host evaluates.
    eUniform,
    eUnsupported,
};

/**
 * @brief A register the body loads or stores per element. With the default target, column c of
 * element e is word c * stride + e of the data buffer; floats are stored as their bits.
 **/
struct KernelGpuColumn {
    KernelBank bank = KernelBank::eFloat;
    std::int32_t reg = 0;
    // Loaded into the register before the body runs; otherwise the register starts at zero.
    bool load = false;
    // Stored back after the body ran.
    bool store = false;
    // The register is component component of KernelProgram::bindings[binding].
    std::int32_t binding = -1;
    std::uint32_t component = 0;
};

/** @brief One argument operand of a KernelGpuCall: a vector argument is one per component. */
struct KernelGpuArgument {
    // The variable holding it, a float or an int; empty for a string, which has none.
    std::string name;
    // Its value when that is known at compile time, as it is for every constant parameter;
    // otherwise of type eVoid.
    KernelLiteral literal;
};

/** @brief A call of a context function whose form is ePerElement. */
struct KernelGpuCall {
    const KernelProgram& program;
    const KernelInstruction& instruction;
    const KernelProgramFunction& function;
    // The variables to assign, one per component of the return value and then of each output.
    std::vector<std::string> results;
    std::vector<KernelGpuArgument> arguments;
};

/**
 * @brief What a context (geometry, and later others) can hand to a GPU run. The generator asks it
 * about every binding and every context function the program uses, so it never sees the
 * context's data types.
 *
 * The virtuals with a default place GLSL text of the target's own in the shader; the defaults read
 * and write the data buffer KernelGpuPlan describes. They belong together: a target replacing
 * mainHead() or bufferDeclarations() also replaces the loads and stores that relied on them. Text
 * must not reuse the generator's names: the variables f<number>, i<number>, pc and jumps, the
 * blocks uni, status and push, and the helper functions the generated source defines (kFDiv,
 * kNoise3 and the like). It should avoid two shapes that crash lavapipe: a helper returning early,
 * and a loop bounded by a push constant that writes an array at a variable index.
 **/
class KernelGpuTarget {
public:
    virtual ~KernelGpuTarget() = default;

    /** @brief why receives a short reason when the result is eUnsupported. */
    virtual KernelGpuForm bindingForm(const KernelProgramBinding& binding, std::string* why) const = 0;

    /**
     * @brief eUniform when every call of function gives the same results throughout a run, so the
     * host can evaluate it once; ePerElement when callText() can lower it; eUnsupported otherwise.
     **/
    virtual KernelGpuForm functionForm(const KernelProgramFunction& function) const = 0;

    /**
     * @brief Whole lines declaring the buffers elements are loaded from and stored to, in set 0 at
     * any binding but 1 and 2, which hold the uniforms and the status.
     **/
    virtual std::string bufferDeclarations() const;

    /**
     * @brief Members, each ending in a semicolon, that follow the generator's four in the push
     * constant block "push", from byte kKernelGpuPushBytes on.
     **/
    virtual std::string pushMembers() const;

    /** @brief Whole lines placed just before main(), after the generator's own helpers. */
    virtual std::string helperFunctions() const;

    /**
     * @brief The first statements of main(): what the loads, stores and calls need to know the
     * element, and the return of a thread that has none.
     **/
    virtual std::string mainHead() const;

    /**
     * @brief The expression a loaded column starts with, an int for a column of the int bank and a
     * float otherwise. index is column's place in KernelGpuPlan::columns.
     **/
    virtual std::string loadValue(std::size_t index, const KernelGpuColumn& column,
                                  const KernelProgramBinding& binding) const;

    /**
     * @brief The statements storing the variable value to a column after the body; empty to drop
     * it. A program stopped by the jump budget does not reach them.
     **/
    virtual std::string storeStatement(std::size_t index, const KernelGpuColumn& column,
                                       const KernelProgramBinding& binding, const std::string& value) const;

    /**
     * @brief Appends to out the statements of a call, which run in a scope of their own on the
     * elements the call applies to. A result may be the same variable as an argument, so they read
     * every argument before assigning a result. False when the call has no GPU form, with an
     * optional short reason in why.
     **/
    virtual bool callText(const KernelGpuCall& call, std::string& out, std::string* why) const;
};

/**
 * @brief One word of the uniform buffer: a register of a uniform binding, or a result of a call
 * the host evaluates, whichever of binding and instruction is set.
 **/
struct KernelGpuUniform {
    KernelOperand operand;
    std::int32_t binding = -1;
    std::int32_t instruction = -1;
    std::uint32_t result = 0;
};

/**
 * @brief A program lowered to a GLSL compute shader, entry point "main", one thread per element.
 *
 * Descriptor set 0: binding 0 "data" (the columns, read and written), unless the target declares
 * buffers of its own, binding 1 "uni" (the uniforms, read only), binding 2 "status" (one word, set
 * to non-zero when an element ran past the jump budget, after which the outputs must be discarded).
 * A binding the program does not use may be absent from the compiled module. Push constants: first,
 * count, stride and jump budget, four uints, then any the target adds; thread t runs element
 * first + t when that is below count, unless the target's mainHead() decides otherwise.
 **/
struct KernelGpuPlan {
    // Empty when the program can run on the GPU.
    std::string cpuOnlyReason;
    // The builtin, function or variable that keeps the program on the CPU, when one does.
    std::string cpuOnlyName;
    std::string source;
    std::vector<KernelGpuColumn> columns;
    std::vector<KernelGpuUniform> uniforms;

    bool runsOnGpu() const
    {
        return cpuOnlyReason.empty();
    }
};

inline constexpr std::uint32_t kKernelGpuGroupSize = 64;
inline constexpr std::uint32_t kKernelGpuPushBytes = 16;

/** @brief The most backward jumps a run may let one element take before giving it up as runaway. */
inline constexpr std::uint32_t kKernelGpuJumpBudget = 1u << 24;

KernelGpuPlan kernelGpuPlan(const KernelProgram& program, const KernelGpuTarget& target);

NATRON_NAMESPACE_EXIT

#endif // Engine_Kernel_KernelGpuCodegen_h
