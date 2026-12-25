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

#ifndef Engine_Nodes_Network_CurveNet_CurveKernelBinding_h
#define Engine_Nodes_Network_CurveNet_CurveKernelBinding_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "Engine/Geo/GeoKernelBinding.h"
#include "Engine/Kernel/KernelBinding.h"
#include "Engine/Kernel/KernelRunner.h"
#include "Engine/Kernel/KernelTypes.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetOperator.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetSampleSet.h"
#include "Engine/Nodes/Network/Kernel/KernelContext.h"

#define kKernelContextIdCurve "curve"

NATRON_NAMESPACE_ENTER

enum class CurveKernelParameterKind : std::uint8_t {
    eNumber,
    eString,
    eRamp,
};

/**
 * @brief A parameter a curve kernel reads through the ch functions. A number has up to three
 * components, and a reader asking for more gets zeros. When perSample is empty a number is
 * values throughout; otherwise perSample holds one entry per component, its values over the
 * samples of each curve the kernel runs on. ramp must be callable from any thread.
 **/
struct CurveKernelParameter {
    CurveKernelParameterKind kind = CurveKernelParameterKind::eNumber;
    int components = 1;
    std::array<double, 3> values { 0., 0., 0. };
    std::vector<CurveNetOperator::CurveKnobValues> perSample;
    std::string string;
    std::function<double(double)> ramp;
};

typedef std::map<std::string, CurveKernelParameter, std::less<>> CurveKernelParameters;

/** @brief The same parameters, each the same at every sample. */
CurveKernelParameters curveKernelParametersFrom(const GeoKernelParameters& parameters);

/**
 * @brief Exposes curves to the kernel language, for a run over the samples of some curves of
 * input 0, one curve at a time.
 *
 * Builtins: @I (sample index), @C (the curve's index in input 0), @NumSamples (of the curve),
 * @NumCurves (of input 0), @Frame (of the sample) and @Time (the sample's frame in seconds, over
 * the curve's frame rate).
 *
 * Attributes: @V, a float, is the sample's value, read and written. @opinput1_V reads input 1's
 * curve of the same name at the sample's frame, through its interpolation and extend modes, or
 * the default value of the curve being run when input 1 has no such curve.
 *
 * Functions: curveSample(input, curve, index) reads the curve named curve of input 0 or 1 at a
 * sample index, and curveSampleAt(input, curve, frame) at a frame, both through the curve's
 * interpolation and extend modes, and both 0 when there is no such curve; input must be the
 * literal 0 or 1. curveName() is the name of the curve being run. Input 0 is the curves as they
 * were before the run.
 *
 * Parameter readers: ch chf (float), chi (int), chv (vector), chs (string), chramp(name, x)
 * (float). The name must be a literal naming one of the parameters the binding was given, of a
 * kind the reader accepts; that is checked when the kernel compiles.
 **/
class CurveKernelBinding : public KernelBinding {
public:
    /** @brief parameters, when given, must outlive the binding; only names and kinds are read. */
    explicit CurveKernelBinding(const CurveKernelParameters* parameters = nullptr);

    std::optional<KernelVariable> builtinVariable(std::string_view name) const override;
    KernelBindResult bindAttribute(const KernelAttributeRequest& request) const override;
    void functions(std::string_view name, std::vector<KernelFunctionSignature>& overloads) const override;

    /// Every function signature the binding provides, in table order.
    static std::vector<KernelFunctionSignature> functionSignatures();
    /// Every builtin variable the binding provides, with its type, in name order.
    static std::vector<std::pair<std::string, KernelType>> builtinVariables();
    std::string checkLiteralArgument(const KernelFunctionSignature& function,
                                     std::size_t argument,
                                     const KernelLiteral& value) const override;

private:
    const CurveKernelParameters* _parameters;
};

/** @brief The kernel context of a curve kernel graph: two inputs and the attribute V. */
class CurveKernelContext
    : public KernelContext {
public:
    static const CurveKernelContext& instance();

    virtual std::string getName() const OVERRIDE FINAL WARN_UNUSED_RETURN;

    virtual std::string getId() const OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        return kKernelContextIdCurve;
    }

    virtual std::unique_ptr<KernelBinding> createBinding(int domain) const OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual const std::vector<KernelContextBuiltin>& getBuiltins() const OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual const std::vector<KernelContextAttribute>& getStandardAttributes() const OVERRIDE FINAL WARN_UNUSED_RETURN;

    virtual int getInputCount() const OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        return 2;
    }

    virtual std::string getInputLabel(int inputNb) const OVERRIDE FINAL WARN_UNUSED_RETURN;

    // The counts of input 1 are not readable in the language, so its Input node only offers Frame and Time.
    virtual bool hasInputBuiltin(int inputNb, const std::string& name) const OVERRIDE FINAL WARN_UNUSED_RETURN;

    virtual std::string getOutputDescription() const OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual std::string getOutputPortHint(const KernelContextAttribute& attribute) const OVERRIDE FINAL WARN_UNUSED_RETURN;
};

/** @brief One curve of a run: its index in input 0 and the description the run writes. */
struct CurveKernelItem {
    std::size_t curve = 0;
    // Starts as the input curve's, with as many samples; the run writes the samples of V.
    CurveNetDescription* description = nullptr;
};

struct CurveKernelRunOptions {
    // 0 uses the current thread budget.
    int threads = 0;
    std::function<bool()> aborted;
    // What the ch functions read; must outlive the run.
    const CurveKernelParameters* parameters = nullptr;
};

/**
 * @brief Runs program, compiled against a CurveKernelBinding given the same parameter names and
 * kinds, over every sample of each item, the items in parallel. second may be null. A failure
 * leaves the descriptions partly written.
 **/
KernelRunResult curveKernelRun(const KernelProgram& program,
                               const CurveNetSampleSet& input,
                               const CurveNetSampleSet* second,
                               std::span<const CurveKernelItem> items,
                               const CurveKernelRunOptions& options);

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Network_CurveNet_CurveKernelBinding_h
