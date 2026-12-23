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

#ifndef Engine_Geo_Pyro_PyroFieldKernel_h
#define Engine_Geo_Pyro_PyroFieldKernel_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "Global/GlobalDefines.h"

#include "Engine/Geo/GeoKernelBinding.h"
#include "Engine/Geo/Pyro/PyroMicrosolver.h"
#include "Engine/Geo/Sparse/SparseTileField.h"
#include "Engine/Kernel/KernelBinding.h"
#include "Engine/Kernel/KernelRunner.h"

NATRON_NAMESPACE_ENTER

/** @brief A field of the simulation that a field kernel binds as @name. */
struct PyroFieldKernelField {
    std::string name;
    PyroResidentField::Type type = PyroResidentField::Type::eScalar;
    // Never set on an excluded field.
    bool writable = true;
    // Resident, but left out by Group: reads give 0 and writes are compile errors.
    bool excluded = false;
};

/**
 * @brief What a field kernel compiles against: the simulation's fields, the velocity among them as
 * the vector field "vel". A written @name that is no field of the layout is created, as a scalar
 * or a vector by the type the snippet gives it, when it matches both Group and Writable; any
 * other write that the layout does not allow is a compile error. sideFields are those of the side
 * input, input 1, when it is known; reading one as the other kind of value is a compile error.
 **/
struct PyroFieldKernelLayout {
    std::vector<PyroFieldKernelField> fields;
    std::vector<PyroFieldKernelField> sideFields;
    std::string group = "*";
    std::string writable = "*";

    const PyroFieldKernelField* find(std::string_view name) const;
    const PyroFieldKernelField* findSide(std::string_view name) const;

    /** @brief Equal for layouts a program compiles the same against. */
    std::string key() const;
};

/**
 * @brief The layout of @p field: its scalar and vector fields and the velocity, those matching
 * @p group (geoNameMatchesPattern(), blank binding them all) bound and the others excluded, the
 * bound ones writable when they match @p writable (blank allowing none).
 **/
PyroFieldKernelLayout pyroFieldKernelLayout(const SparseTileField& field,
                                            const std::string& group,
                                            const std::string& writable);

/** @brief The scalar and vector fields of @p side, as PyroFieldKernelLayout::sideFields holds them. */
std::vector<PyroFieldKernelField> pyroFieldKernelSideFields(const SparseTileField& side);

/**
 * @brief Exposes a layout to the kernel language, for a run over the voxels of a simulation's active
 * tiles.
 *
 * @name is the field named name at the voxel centre: a float for a scalar field, a vector for a
 * vector field. @vel is the velocity interpolated to the voxel centre from its faces; what the
 * snippet adds to it is spread back onto the faces. @opinput1_name reads the field named name of
 * the side input at the voxel centre. An unprefixed name takes its field's type, when the layout
 * holds it. Reading a field that is not there gives 0.
 *
 * Builtins (read-only): @P (the voxel centre in world space), @ix @iy @iz, @Frame, @Time (in
 * simulated seconds) and @TimeInc (the substep, in simulated seconds).
 *
 * Functions, whose input and field arguments must be literals; input 0 is the simulation, input 1
 * the side input:
 *   volumesample(input, field, P)    trilinear sample at world position P (float or vector)
 *   volumesamplev(input, field, P)   the vector form
 *   volumegradient(input, field, P)  world-space gradient of a scalar field at P
 * Every read of input 0 sees the fields as they were before the run. A missing field reads as 0.
 *
 * Parameter readers: ch chf chi chv chs chramp, as GeoKernelBinding has them.
 **/
class PyroFieldKernelBinding : public KernelBinding {
public:
    /** @brief layout and parameters, when given, must outlive the binding. */
    explicit PyroFieldKernelBinding(const PyroFieldKernelLayout& layout,
                                    const GeoKernelParameters* parameters = nullptr);

    std::optional<KernelVariable> builtinVariable(std::string_view name) const override;
    KernelBindResult bindAttribute(const KernelAttributeRequest& request) const override;
    std::optional<KernelType> attributeType(std::string_view name,
                                            std::int32_t input) const override;
    void functions(std::string_view name, std::vector<KernelFunctionSignature>& overloads) const override;
    std::string checkLiteralArgument(const KernelFunctionSignature& function,
                                     std::size_t argument,
                                     const KernelLiteral& value) const override;
    std::string checkLiteralArguments(const KernelFunctionSignature& function,
                                      const std::vector<std::optional<KernelLiteral>>& arguments) const override;

private:
    const PyroFieldKernelLayout& _layout;
    const GeoKernelParameters* _parameters;
};

/** @brief The fields besides the velocity that a program compiled against PyroFieldKernelBinding writes. */
std::vector<PyroResidentField> pyroFieldKernelWrittenFields(const KernelProgram& program);

/** @brief Whether such a program writes @vel. */
bool pyroFieldKernelWritesVelocity(const KernelProgram& program);

/** @brief Whether such a program reads input 0 away from the voxel it runs on, through volumesample() or volumegradient(). */
bool pyroFieldKernelReadsNeighbours(const KernelProgram& program);

struct PyroFieldKernelRunOptions {
    double frame = 0.;
    // Simulated seconds.
    double time = 0.;
    double timeInc = 0.;
    // 0 uses the current thread budget.
    int threads = 0;
    std::function<bool()> aborted;
    const GeoKernelParameters* parameters = nullptr;
    // The side input's fields, on any lattice; null reads as empty.
    const SparseTileField* side = nullptr;
};

/**
 * @brief Runs a program compiled against PyroFieldKernelBinding once per voxel of @p field's
 * active tiles, in parallel over the tiles. A written field @p field lacks is added first, at 0.
 * Results do not depend on the thread count. A run that fails or is aborted may leave the written
 * fields partly written.
 **/
KernelRunResult pyroFieldKernelRun(const KernelProgram& program,
                                   SparseTileField& field,
                                   const PyroFieldKernelRunOptions& options = PyroFieldKernelRunOptions());

NATRON_NAMESPACE_EXIT

#endif // Engine_Geo_Pyro_PyroFieldKernel_h
