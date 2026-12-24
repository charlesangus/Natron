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

#ifndef Engine_Geo_GeoKernelBinding_h
#define Engine_Geo_GeoKernelBinding_h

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
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "Global/GlobalDefines.h"

#include "Engine/GeoDetail.h"
#include "Engine/Kernel/KernelBinding.h"
#include "Engine/Kernel/KernelGpuCodegen.h"
#include "Engine/Kernel/KernelRunner.h"

NATRON_NAMESPACE_ENTER

/**
 * @brief Exposes geometry to the kernel language for a run over one element class.
 *
 * Builtins: @ptnum @primnum @vtxnum @elemnum @numpt @numprim @numvtx @numelem @Frame @Time
 * @TimeInc.
 * Element numbers are dense; an element number that does not apply to the run class is -1.
 *
 * An @ attribute is looked up when the kernel runs: in the run class first, then, for a vertex
 * run, the vertex's point and primitive, then the detail. Missing attributes read as zero, and a
 * written attribute that does not exist is created on the run class. @opinputN_name reads the
 * element with the same number in input N.
 *
 * Functions: point prim vertex detail (any non-array result), npoints nprimitives nvertices,
 * nearpoint nearpoints, xyzdist minpos intersect primuv, inpointgroup inprimgroup setpointgroup
 * setprimgroup, addpoint addprim addvertex removepoint removeprim setprimvertex. Their input and
 * geometry handle arguments and their attribute and group names must be literals; the only
 * writable geometry handle is 0.
 *
 * The surface queries answer against the input's polygons through its GeoBVH, built once per
 * run and cached with the input. xyzdist(input[, "primgroup"], position) is the distance to the
 * closest surface point, or -1 when there is none; xyzdist(input[, "primgroup"], position,
 * &prim, &uv[, maxdistance]) also writes that point's primitive number and parametric uv (z 0),
 * or -1 and zero on a miss. minpos(input[, "primgroup"], position[, maxdistance]) is that point,
 * or the position itself when there is none. intersect(input[, "primgroup"], origin, direction,
 * &position, &uvw) returns the primitive the ray first hits, -1 for none, along origin +
 * t * direction for t in [0, 1], and writes the hit position and parametric uv (z 0), or
 * origin + direction and zero on a miss. An empty group name means every primitive. primuv(input, "name", primnum, uvw) interpolates a vertex or point
 * attribute at a primitive's parametric uv (see GeoBVH), or reads a primitive or detail one;
 * it reads zero for a primitive that is not a polygon and for a missing attribute.
 *
 * Parameter readers: ch chf (float), chi (int), chv (vector), chs (string), chramp(name, x)
 * (float). The name must be a literal naming one of the parameters the binding was given, of a
 * kind the reader accepts; that is checked when the kernel compiles.
 **/
enum class GeoKernelParameterKind : std::uint8_t {
    eNumber,
    eString,
    eRamp,
};

/**
 * @brief A parameter of the kernel's owner, read through the ch functions. A number has up to
 * three components; a reader asking for more gets zeros. ramp must be callable from any thread.
 **/
struct GeoKernelParameter {
    GeoKernelParameterKind kind = GeoKernelParameterKind::eNumber;
    int components = 1;
    std::array<double, 3> values { 0., 0., 0. };
    std::string string;
    std::function<double(double)> ramp;
};

typedef std::map<std::string, GeoKernelParameter, std::less<>> GeoKernelParameters;

/**
 * @brief Why the ch reader function (ch chf chi chv chs chramp) cannot read the parameter name
 * from parameters, which may be null; empty when it can.
 **/
std::string geoKernelParameterError(const GeoKernelParameters* parameters,
                                    std::string_view function,
                                    const std::string& name);

/**
 * @brief Runs call, a call of the ch reader its signature names with the result type of that
 * reader, over the masked lanes.
 **/
void geoKernelReadParameter(const KernelCall& call,
                            const GeoKernelParameter& parameter);

class GeoKernelBinding : public KernelBinding {
public:
    /** @brief parameters, when given, must outlive the binding; only names and kinds are read. */
    explicit GeoKernelBinding(GeoAttribClassEnum runOver,
                              const GeoKernelParameters* parameters = nullptr);

    GeoAttribClassEnum runOver() const
    {
        return _runOver;
    }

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
    GeoAttribClassEnum _runOver;
    const GeoKernelParameters* _parameters;
};

struct GeoKernelRunOptions {
    double frame = 0.;
    double time = 0.;
    // Seconds one step of the run covers: a frame, or a solver substep.
    double timeInc = 0.;
    // 0 uses the current thread budget.
    int threads = 0;
    std::function<bool()> aborted;
    // When not empty, only the members of this group of the run class run; ignored for a detail
    // run. A group input 0 lacks fails the run.
    std::string group;
    // What the ch functions read; must outlive the run.
    const GeoKernelParameters* parameters = nullptr;
};

struct GeoKernelRunResult {
    KernelRunStatus status = KernelRunStatus::eDone;
    std::string error;
    // The input 0 geometry unchanged unless status is eDone.
    GeoDetail detail;
    std::uint64_t batches = 0;
};

/**
 * @brief Runs a program compiled against GeoKernelBinding(runOver) over every live element of
 * that class in inputs[0] (only the members of options.group when set), or once for the detail
 * class. A program reading parameters needs options.parameters to hold every one it names.
 * inputs[0] must not be null; other inputs may be, and then read as empty geometry.
 **/
GeoKernelRunResult geoKernelRun(const KernelProgram& program,
                                GeoAttribClassEnum runOver,
                                std::span<const GeoDetail* const> inputs,
                                const GeoKernelRunOptions& options = GeoKernelRunOptions());

/**
 * @brief What geometry hands to a GPU run: attributes and element numbers of input 0 per element,
 * the element counts, @Frame, @Time, npoints nprimitives nvertices and the numeric ch readers as
 * uniforms. String and array values, other inputs' attributes and every other function stay on the
 * CPU.
 **/
const KernelGpuTarget& geoKernelGpuTarget();

/**
 * @brief The values of a GPU plan's columns for every element a run covers, in run order: column c
 * of element e is words[c * count + e]. Columns the plan does not load hold zero.
 **/
struct GeoKernelDenseValues {
    std::size_t count = 0;
    std::vector<std::uint32_t> words;
    // One word per KernelGpuPlan::uniforms entry, floats as their bits.
    std::vector<std::uint32_t> uniforms;
};

/**
 * @brief Computes the plan's stored columns in place. eDone keeps them; eFailed gives the run up
 * with error as the reason, and eAborted ends it.
 **/
typedef std::function<KernelRunResult(GeoKernelDenseValues& values)> GeoKernelDenseBody;

/**
 * @brief As geoKernelRun, with the program's body replaced by body, which works on values gathered
 * for plan (a plan of program against geoKernelGpuTarget() that runs on the GPU). When body gives
 * the run up, declined receives its reason and the result is a failure to discard. A plan that
 * stores no column never calls body and gives input 0 back.
 **/
GeoKernelRunResult geoKernelRunDense(const KernelProgram& program,
                                     const KernelGpuPlan& plan,
                                     GeoAttribClassEnum runOver,
                                     std::span<const GeoDetail* const> inputs,
                                     const GeoKernelRunOptions& options,
                                     const GeoKernelDenseBody& body,
                                     std::string& declined);

/**
 * @brief Whether a kernel running over runOver on detail, as its input 0, finds the attribute name
 * when it reads @name: on its own class, or on the class a read falls back to.
 **/
bool geoKernelFindsAttribute(const GeoDetail& detail,
                             GeoAttribClassEnum runOver,
                             std::string_view name);

/** @brief Whether a program compiled against GeoKernelBinding reads @Frame or @Time. */
bool geoKernelReadsTime(const KernelProgram& program);

/**
 * @brief Compiles source against GeoKernelBinding(runOver, options.parameters) and runs it; a
 * compile error fails the run.
 **/
GeoKernelRunResult geoKernelRun(std::string_view source,
                                GeoAttribClassEnum runOver,
                                std::span<const GeoDetail* const> inputs,
                                const GeoKernelRunOptions& options = GeoKernelRunOptions());

NATRON_NAMESPACE_EXIT

#endif // Engine_Geo_GeoKernelBinding_h
