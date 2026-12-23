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

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "PyroFieldKernelGpu.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <memory>
#include <span>
#include <string>
#include <vector>

#include "Engine/Geo/GeoKernelBinding.h"
#include "Engine/Geo/Sparse/SparseTileVDB.h"
#include "Engine/Kernel/KernelRunner.h"

#ifdef NATRON_HAVE_GPU
#include "Engine/Geo/GeoKernelGpuRunner.h"
#include "Engine/Gpu/GpuBuffer.h"
#include "Engine/Gpu/GpuBufferPool.h"
#include "Engine/Gpu/GpuKernel.h"
#include "Engine/Gpu/GpuRecord.h"
#include "Engine/Gpu/GpuRuntime.h"
#include "Engine/Gpu/GpuTransfer.h"
#endif

NATRON_NAMESPACE_ENTER

const char* const kPyroFieldKernelGpuRunawayMessage = "a loop ran past the GPU iteration budget";

namespace {

using B = KernelBaseType;

bool
isUniformBuiltin(const std::string& name)
{
    return (name == "Frame") || (name == "Time") || (name == "TimeInc");
}

bool
isParameterReader(const std::string& name)
{
    return (name == "ch") || (name == "chf") || (name == "chi") || (name == "chv");
}

class FieldGpuTarget : public KernelGpuTarget {
public:
    KernelGpuForm bindingForm(const KernelProgramBinding& b, std::string* why) const override
    {
        if (b.input != 0) {
            if (why) {
                *why = "reads of Side Input run on the CPU";
            }
            return KernelGpuForm::eUnsupported;
        }
        if (b.variable.kind == KernelVariableKind::eBuiltin) {
            return isUniformBuiltin(b.name) ? KernelGpuForm::eUniform : KernelGpuForm::ePerElement;
        }
        // Left to the CPU run, which fails with the error message such a binding deserves.
        if (b.type.array || !((b.type.base == B::eFloat) || (b.type.base == B::eVector))) {
            if (why) {
                *why = kernelTypeName(b.type) + " values run on the CPU";
            }
            return KernelGpuForm::eUnsupported;
        }
        return KernelGpuForm::ePerElement;
    }

    KernelGpuForm functionForm(const KernelProgramFunction& function) const override
    {
        if ((function.provider == KernelFunctionProvider::eBinding) && isParameterReader(function.signature.name)) {
            return KernelGpuForm::eUniform;
        }
        return KernelGpuForm::eUnsupported;
    }
};

} // namespace

const KernelGpuTarget&
pyroFieldKernelGpuTarget()
{
    static const FieldGpuTarget target;
    return target;
}

#ifdef NATRON_HAVE_GPU

namespace {

// KernelVariable::domain of a field that Group leaves out, as PyroFieldKernelBinding binds it.
constexpr std::int32_t kExcludedDomain = 1;

constexpr std::uint32_t kNoColumn = 0xffffffffu;
constexpr std::uint64_t kThreads = 256;
constexpr std::uint64_t kMaxGroupsX = 65535;
constexpr std::uint64_t kMinBufferBytes = 16;
constexpr std::size_t kUpdateBytes = 65536;

// Each element may take at least this many backward jumps; dispatches shrink until it can.
constexpr std::uint32_t kMinJumpBudget = 4096;

// The backward jumps a dispatch may take in all, in batchWork() units, as for a geometry kernel:
// a batch of runaway loops stays well inside the submit timeout.
constexpr std::uint64_t kJumpsPerBatchWork = 4;

enum class Gather : std::uint32_t {
    eZero = 0,
    eField = 1,
    eVelocity = 2,
    ePosition = 3,
    eIndex = 4,
};

enum class Scatter : std::uint32_t {
    eField = 0,
    eVelocity = 1,
};

constexpr std::uint32_t kSkipUnchanged = 1u;

// PyroFieldColumnsPush in pyro_field_columns.slang.
struct FieldColumnsPush {
    std::uint32_t first = 0;
    std::uint32_t count = 0;
    std::uint32_t stride = 0;
    std::uint32_t groupsX = 0;
    std::uint32_t mode = 0;
    std::uint32_t flags = 0;
    std::uint32_t column0 = kNoColumn;
    std::uint32_t column1 = kNoColumn;
    std::uint32_t column2 = kNoColumn;
    std::uint32_t shadow0 = kNoColumn;
    std::uint32_t shadow1 = kNoColumn;
    std::uint32_t shadow2 = kNoColumn;
    std::uint32_t components = 1;
    std::uint32_t scalarTiles = 0;
    std::uint32_t velocityTiles = 0;
    std::uint32_t axis = 0;
    float originX = 0.f;
    float originY = 0.f;
    float originZ = 0.f;
    float voxelSize = 0.f;
    float latticeScale = 1.f;
    float invLatticeScale = 1.f;
    float backgroundX = 0.f;
    float backgroundY = 0.f;
    float backgroundZ = 0.f;
};
static_assert(sizeof(FieldColumnsPush) == 25 * 4, "FieldColumnsPush must match the shader's push constants");

// A gather or scatter of one binding.
struct Pass {
    std::uint32_t mode = 0;
    std::uint32_t flags = 0;
    std::array<std::uint32_t, 3> columns = { kNoColumn, kNoColumn, kNoColumn };
    std::array<std::uint32_t, 3> shadows = { kNoColumn, kNoColumn, kNoColumn };
    std::uint32_t components = 1;
    std::uint32_t axis = 0;
    // The field read or written, null for none.
    const gpu::GpuBuffer* field = nullptr;
};

gpu::GpuStatus
failure(const std::string& message)
{
    gpu::GpuStatus s;
    s.result = VK_ERROR_INITIALIZATION_FAILED;
    s.message = message;
    return s;
}

std::array<std::uint32_t, 3>
groupGrid(std::uint64_t cells,
          std::uint32_t* groupsX)
{
    const std::uint64_t groups = std::max<std::uint64_t>((cells + kThreads - 1) / kThreads, 1);
    const std::uint64_t x = std::min(groups, kMaxGroupsX);
    *groupsX = static_cast<std::uint32_t>(x);
    const std::uint64_t y = (groups + x - 1) / x;
    return { static_cast<std::uint32_t>(x * kThreads), static_cast<std::uint32_t>(y), 1u };
}

bool
jumpsBack(const KernelProgram& program)
{
    for (std::size_t k = 0; k < program.instructions.size(); ++k) {
        const KernelInstruction& in = program.instructions[k];
        if (((in.op == KernelOp::eJump) || (in.op == KernelOp::eJumpIfNone)) && (in.imm >= 0) && (std::size_t(in.imm) <= k)) {
            return true;
        }
    }
    return false;
}

std::uint32_t
floatWord(double value)
{
    const float f = static_cast<float>(value);
    std::uint32_t w;
    std::memcpy(&w, &f, sizeof w);
    return w;
}

std::uint32_t
registerWord(const KernelRegisters& regs,
             const KernelOperand& o)
{
    if (o.bank == KernelBank::eInt) {
        return std::uint32_t(regs.i(o.reg)[0]);
    }
    std::uint32_t w;
    std::memcpy(&w, regs.f(o.reg), sizeof w);
    return w;
}

// The uniform words of plan: the builtins' values and the parameter readers' results.
bool
uniformWords(const KernelProgram& program,
             const KernelGpuPlan& plan,
             const PyroFieldKernelRunOptions& options,
             std::vector<std::uint32_t>& words,
             std::string* error)
{
    words.assign(plan.uniforms.size(), 0u);
    KernelRegisters regs(program);
    const std::int32_t mask = 1;
    for (std::size_t u = 0; u < plan.uniforms.size(); ++u) {
        const KernelGpuUniform& uniform = plan.uniforms[u];
        if (uniform.binding >= 0) {
            const std::string& name = program.bindings[std::size_t(uniform.binding)].name;
            words[u] = floatWord(name == "Frame" ? options.frame : name == "Time" ? options.time
                                                                                  : options.timeInc);
            continue;
        }
        if (uniform.instruction < 0) {
            continue;
        }
        const KernelInstruction& in = program.instructions[std::size_t(uniform.instruction)];
        const KernelProgramFunction& function = program.functions[std::size_t(in.imm)];
        const std::span<const KernelOperand> operands(program.operands.data() + in.operandBegin, in.operandCount);
        const std::size_t resultCount = std::size_t(std::max(in.b, 0));
        const std::string* parameter = (operands.size() > resultCount) ? kernelConstantString(program, operands[resultCount]) : nullptr;
        if (!parameter) {
            *error = "'" + function.signature.name + "' needs a literal name";
            return false;
        }
        const std::string problem = geoKernelParameterError(options.parameters, function.signature.name, *parameter);
        if (!problem.empty()) {
            *error = problem;
            return false;
        }
        const KernelCall call { program,
                                std::uint32_t(uniform.instruction),
                                function,
                                regs,
                                &mask,
                                1,
                                operands.subspan(0, resultCount),
                                operands.subspan(resultCount) };
        geoKernelReadParameter(call, options.parameters->find(*parameter)->second);
        words[u] = registerWord(regs, uniform.operand);
    }
    return true;
}

// The gathers and scatters of program's per-voxel bindings.
struct Passes {
    std::vector<Pass> gathers;
    std::vector<Pass> scatters;
    bool velocity = false;
    std::uint32_t columnCount = 0;
};

bool
buildPasses(const KernelProgram& program,
            const KernelGpuPlan& plan,
            const SparseTileField& field,
            const SparseTileFieldGpu& device,
            Passes& passes,
            std::string* error)
{
    const auto columnOf = [&](const KernelProgramBinding& b, std::size_t component) {
        const KernelBank bank = kernelBankOf(b.type);
        for (std::size_t c = 0; c < plan.columns.size(); ++c) {
            if ((plan.columns[c].bank == bank) && (plan.columns[c].reg == b.registers[component])) {
                return std::uint32_t(c);
            }
        }
        return kNoColumn;
    };
    const auto loadedColumnOf = [&](const KernelProgramBinding& b, std::size_t component) {
        const std::uint32_t c = columnOf(b, component);
        return ((c != kNoColumn) && plan.columns[c].load) ? c : kNoColumn;
    };

    passes.columnCount = std::uint32_t(plan.columns.size());
    for (const KernelProgramBinding& b : program.bindings) {
        if ((b.input != 0) || (b.variable.kind == KernelVariableKind::eBuiltin && isUniformBuiltin(b.name))) {
            continue;
        }
        Pass gather;
        const std::size_t count = std::min<std::size_t>(b.registers.size(), 3);
        for (std::size_t k = 0; k < count; ++k) {
            gather.columns[k] = loadedColumnOf(b, k);
        }
        if (b.variable.kind == KernelVariableKind::eBuiltin) {
            if (b.name == "P") {
                gather.mode = std::uint32_t(Gather::ePosition);
            } else {
                gather.mode = std::uint32_t(Gather::eIndex);
                gather.axis = (b.name == "iy") ? 1u : (b.name == "iz") ? 2u
                                                                       : 0u;
            }
            passes.gathers.push_back(gather);
            continue;
        }
        const bool vector = b.type.base == B::eVector;
        const std::string what = "the field '" + b.name + "'";
        if (b.variable.domain == kExcludedDomain) {
            gather.mode = std::uint32_t(Gather::eZero);
            passes.gathers.push_back(gather);
            continue;
        }
        if (b.name == kSparseTileVelocityGridName) {
            if (!vector) {
                *error = what + " holds vectors";
                return false;
            }
            gather.mode = std::uint32_t(Gather::eVelocity);
            if (b.written) {
                passes.velocity = true;
                for (std::uint32_t k = 0; k < 3; ++k) {
                    gather.shadows[k] = passes.columnCount + k;
                }
                passes.columnCount += 3;
                Pass scatter;
                scatter.mode = std::uint32_t(Scatter::eVelocity);
                scatter.flags = b.needsGather ? kSkipUnchanged : 0u;
                for (std::size_t k = 0; k < 3; ++k) {
                    scatter.columns[k] = columnOf(b, k);
                }
                scatter.shadows = gather.shadows;
                passes.scatters.push_back(scatter);
            }
            passes.gathers.push_back(gather);
            continue;
        }
        const int scalar = field.scalarFieldIndex(b.name);
        const int vec = field.vectorFieldIndex(b.name);
        if ((vector && (vec < 0) && (scalar >= 0)) || (!vector && (scalar < 0) && (vec >= 0))) {
            *error = what + " holds " + (vector ? "scalars" : "vectors");
            return false;
        }
        const int index = vector ? vec : scalar;
        if ((index < 0) || (index >= (vector ? device.vectorFieldCount() : device.scalarFieldCount()))) {
            if (b.written) {
                *error = "no field named '" + b.name + "' to write";
                return false;
            }
            gather.mode = std::uint32_t(Gather::eZero);
            passes.gathers.push_back(gather);
            continue;
        }
        gather.mode = std::uint32_t(Gather::eField);
        gather.components = vector ? 3u : 1u;
        gather.field = vector ? &device.vectorData(index) : &device.scalarData(index);
        passes.gathers.push_back(gather);
        if (b.written) {
            Pass scatter = gather;
            scatter.mode = std::uint32_t(Scatter::eField);
            for (std::size_t k = 0; k < count; ++k) {
                scatter.columns[k] = columnOf(b, k);
            }
            passes.scatters.push_back(scatter);
        }
    }
    return true;
}

// Voxels per dispatch of the generated shader and the jump budget of each, as a geometry kernel's
// GPU run sizes them.
void
batching(const KernelProgram& program,
         const KernelGpuPlan& plan,
         std::uint64_t batchWork,
         std::uint64_t& elements,
         std::uint64_t& elementWork,
         std::uint32_t& jumpBudget)
{
    elementWork = geoKernelGpuElementWork(program, plan);
    std::uint64_t n = std::max<std::uint64_t>(batchWork / elementWork, 1);
    const bool loops = jumpsBack(program);
    const std::uint64_t jumps = batchWork * kJumpsPerBatchWork;
    if (loops) {
        n = std::min<std::uint64_t>(n, std::max<std::uint64_t>(jumps / kMinJumpBudget, 1));
    }
    n = std::min<std::uint64_t>(n, kMaxGroupsX * kKernelGpuGroupSize);
    n = std::max<std::uint64_t>(n - n % kKernelGpuGroupSize, kKernelGpuGroupSize);
    elements = n;
    jumpBudget = loops ? std::uint32_t(std::clamp<std::uint64_t>(jumps / n, kMinJumpBudget, kKernelGpuJumpBudget)) : kKernelGpuJumpBudget;
}

gpu::GpuStatus
uploadWords(gpu::GpuRecordContext& context,
            std::span<const std::uint32_t> words,
            gpu::GpuBuffer*& out)
{
    gpu::GpuStatus st = context.scratch(std::max<VkDeviceSize>(words.size_bytes(), kMinBufferBytes), out);
    if (!st) {
        return st;
    }
    const std::span<const std::byte> all = std::as_bytes(words);
    for (std::size_t at = 0; st && (at < all.size()); at += kUpdateBytes) {
        st = context.updateBuffer(*out, VkDeviceSize(at), all.subspan(at, std::min(kUpdateBytes, all.size() - at)));
    }
    return st;
}

} // namespace

gpu::GpuStatus
pyroFieldKernelRecordGpu(PyroMicrosolverGpu& recorder,
                         const KernelProgram& program,
                         const KernelGpuPlan& plan,
                         const SparseTileField& field,
                         SparseTileFieldGpu& device,
                         const PyroFieldKernelRunOptions& options)
{
    if (!plan.runsOnGpu()) {
        return failure(plan.cpuOnlyReason);
    }
    const std::uint32_t tiles = device.tileCount();
    if (tiles == 0) {
        return {};
    }
    std::string error;
    Passes passes;
    if (!buildPasses(program, plan, field, device, passes, &error)) {
        return failure(error);
    }
    std::vector<std::uint32_t> words;
    if (!uniformWords(program, plan, options, words, &error)) {
        return failure(error);
    }

    gpu::GpuRuntime& runtime = recorder.runtime();
    gpu::GpuRecordContext& ctx = recorder.context();
    std::shared_ptr<gpu::GpuKernel> kernel;
    gpu::GpuStatus st = ctx.runtimeKernel(plan.source, gpu::ShaderStage::Compute, "main", kernel);
    if (!st || !kernel) {
        if (st.aborted) {
            return st;
        }
        return failure("the GPU compiler rejected the kernel" + (st.message.empty() ? std::string() : ": " + st.message));
    }

    const bool loops = jumpsBack(program);
    const std::uint64_t voxelBytes = std::uint64_t(kSparseTileVoxels) * sizeof(float);
    const std::uint64_t tileBytes = std::uint64_t(std::max<std::uint32_t>(passes.columnCount, 1)) * voxelBytes;
    const std::uint64_t limit = ctx.maxScratchBytes();
    if (tileBytes > limit) {
        return failure("the GPU has no room for a tile of the kernel's values");
    }
    if (passes.velocity && (std::uint64_t(tiles) * voxelBytes > limit)) {
        return failure("the GPU has no room for the change to the velocity");
    }
    const std::uint32_t chunkTiles = std::uint32_t(std::min<std::uint64_t>(tiles, limit / tileBytes));
    const std::uint32_t stride = chunkTiles * std::uint32_t(kSparseTileVoxels);

    gpu::GpuBuffer* empty = nullptr;
    gpu::GpuBuffer* uni = nullptr;
    gpu::GpuBuffer* columns = nullptr;
    if (!(st = ctx.scratch(kMinBufferBytes, empty)) || !(st = uploadWords(ctx, std::span<const std::uint32_t>(words), uni))
        || !(st = ctx.scratch(std::uint64_t(chunkTiles) * tileBytes, columns))) {
        return st;
    }
    // A kernel that loops is read back after a flush, which frees the context's scratch buffers.
    gpu::GpuBufferHandle statusHandle;
    gpu::GpuBuffer* status = nullptr;
    if (loops) {
        if (!(st = runtime.acquire(kMinBufferBytes, statusHandle)) || !statusHandle) {
            return st ? failure("the GPU has no room for the kernel's status") : st;
        }
        status = &statusHandle.buffer();
    } else if (!(st = ctx.scratch(kMinBufferBytes, status))) {
        return st;
    }
    if (!(st = ctx.fillBuffer(*status, kMinBufferBytes, 0u))) {
        return st;
    }
    std::array<gpu::GpuBuffer*, 3> delta = { empty, empty, empty };
    if (passes.velocity) {
        for (gpu::GpuBuffer*& plane : delta) {
            if (!(st = ctx.scratch(std::uint64_t(tiles) * voxelBytes, plane))) {
                return st;
            }
        }
    }

    const SparseTileGpuGeometry& g = device.geometry();
    const bool hasVelocity = device.velocityTileCount() > 0;
    const SparseTileVec3f background = field.velocityBackground();
    FieldColumnsPush base;
    base.stride = stride;
    base.scalarTiles = tiles;
    base.velocityTiles = device.velocityTileCount();
    base.originX = g.originX;
    base.originY = g.originY;
    base.originZ = g.originZ;
    base.voxelSize = g.voxelSize;
    base.latticeScale = static_cast<float>(field.velocityVoxelScale());
    base.invLatticeScale = static_cast<float>(1. / field.velocityVoxelScale());
    base.backgroundX = background[0];
    base.backgroundY = background[1];
    base.backgroundZ = background[2];

    const auto dispatch = [&](gpu::GpuKernelId id, const Pass& pass, std::uint32_t first, std::uint64_t cells, const gpu::GpuBuffer* data,
                              bool velocityInputs) {
        FieldColumnsPush push = base;
        push.first = first;
        push.count = std::uint32_t(cells);
        push.mode = pass.mode;
        push.flags = pass.flags;
        push.column0 = pass.columns[0];
        push.column1 = pass.columns[1];
        push.column2 = pass.columns[2];
        push.shadow0 = pass.shadows[0];
        push.shadow1 = pass.shadows[1];
        push.shadow2 = pass.shadows[2];
        push.components = pass.components;
        push.axis = pass.axis;
        const std::array<std::uint32_t, 3> threads = groupGrid(cells, &push.groupsX);
        const bool velocity = velocityInputs && hasVelocity;
        return ctx.dispatch(id,
                            { &device.coords(), &device.neighbours(), &device.velocityCoords(), &device.velocityNeighbours(),
                              velocity ? &device.velocityData(0) : empty, velocity ? &device.velocityData(1) : empty,
                              velocity ? &device.velocityData(2) : empty, data ? data : empty, columns, status, delta[0], delta[1],
                              delta[2] },
                            push, threads);
    };

    std::vector<gpu::GpuBinding> bindings;
    for (const gpu::GpuKernelBinding& b : kernel->bindings()) {
        if (b.binding == 0) {
            bindings.push_back(gpu::GpuBinding::storage(0, *columns));
        } else if (b.binding == 1) {
            bindings.push_back(gpu::GpuBinding::storage(1, *uni));
        } else if (b.binding == 2) {
            bindings.push_back(gpu::GpuBinding::storage(2, *status));
        }
    }
    std::uint64_t band = 0;
    std::uint64_t elementWork = 1;
    std::uint32_t jumpBudget = kKernelGpuJumpBudget;
    batching(program, plan, ctx.batchWork(), band, elementWork, jumpBudget);

    for (std::uint32_t slot = 0; slot < tiles; slot += chunkTiles) {
        const std::uint32_t first = slot * std::uint32_t(kSparseTileVoxels);
        const std::uint32_t count = std::min(chunkTiles, tiles - slot) * std::uint32_t(kSparseTileVoxels);
        for (const Pass& pass : passes.gathers) {
            if ((pass.columns == std::array<std::uint32_t, 3> { kNoColumn, kNoColumn, kNoColumn })
                && (pass.shadows == std::array<std::uint32_t, 3> { kNoColumn, kNoColumn, kNoColumn })) {
                continue;
            }
            if (!(st = dispatch(gpu::GpuKernelId::pyro_field_gather, pass, first, count, pass.field, pass.mode == std::uint32_t(Gather::eVelocity)))) {
                return st;
            }
        }
        ctx.computeBarrier();
        for (std::uint64_t at = 0; at < count; at += band) {
            const std::uint64_t n = std::min<std::uint64_t>(band, count - at);
            const std::array<std::uint32_t, 4> push { std::uint32_t(at), count, stride, jumpBudget };
            static_assert(sizeof(push) == kKernelGpuPushBytes);
            if (!(st = ctx.dispatchBindings(kernel, bindings, std::as_bytes(std::span(push)), { std::uint32_t(n), 1, 1 }))) {
                return st;
            }
            ctx.computeBarrier();
            if (!(st = ctx.chargeWork(n * elementWork))) {
                return st;
            }
        }
        for (const Pass& pass : passes.scatters) {
            if (!(st = dispatch(gpu::GpuKernelId::pyro_field_scatter, pass, first, count, pass.field, false))) {
                return st;
            }
        }
        ctx.computeBarrier();
    }

    if (passes.velocity && hasVelocity) {
        for (std::uint32_t axis = 0; axis < 3; ++axis) {
            Pass spread;
            spread.axis = axis;
            if (!(st = dispatch(gpu::GpuKernelId::pyro_field_spread, spread, 0, std::uint64_t(device.velocityTileCount()) * kSparseTileVoxels,
                                &device.velocityData(int(axis)), false))) {
                return st;
            }
        }
        ctx.computeBarrier();
    }

    if (!loops) {
        return {};
    }
    if (!(st = recorder.flush())) {
        return st;
    }
    std::uint32_t runaway = 0;
    gpu::TimelineValue done;
    if (!(st = runtime.download(*status, 0, gpu::HostRange { &runaway, sizeof runaway }, done)) || !(st = runtime.wait(done))) {
        return st;
    }
    if (runaway != 0) {
        return failure(kPyroFieldKernelGpuRunawayMessage);
    }
    return {};
}

#endif // NATRON_HAVE_GPU

NATRON_NAMESPACE_EXIT
