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

#include "GeoKernelGpuRunner.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <functional>
#include <memory>
#include <optional>
#include <utility>
#include <vector>

#include "Engine/Geo/GeoGroup.h"
#include "Engine/Geo/GeoOpUtils.h"
#include "Engine/Geo/GeoPage.h"
#include "Engine/GpuWeight.h"

#ifdef NATRON_HAVE_GPU
#include "Engine/Gpu/GpuBuffer.h"
#include "Engine/Gpu/GpuKernel.h"
#include "Engine/Gpu/GpuRecord.h"
#include "Engine/Gpu/GpuRuntime.h"
#endif

NATRON_NAMESPACE_ENTER

namespace {

bool
jumpsBack(const KernelProgram& program)
{
    for (std::size_t k = 0; k < program.instructions.size(); ++k) {
        const KernelInstruction& in = program.instructions[k];
        if ((in.op == KernelOp::eJump || in.op == KernelOp::eJumpIfNone) && in.imm >= 0 && std::size_t(in.imm) <= k) {
            return true;
        }
    }
    return false;
}

bool
storesAny(const KernelGpuPlan& plan)
{
    return std::any_of(plan.columns.begin(), plan.columns.end(), [](const KernelGpuColumn& c) { return c.store; });
}

// Instructions of a kernel that weigh as much as one Point node's work on a pixel: a colour op's
// handful of operations on each of four channels.
constexpr double kInstructionsPerPointWeight = 16.;

#ifdef NATRON_HAVE_GPU

// Each element may take at least this many backward jumps; batches shrink until it can.
constexpr std::uint32_t kMinJumpBudget = 4096;

// The backward jumps a batch may take in all, in batchWork() units: a jump costs a few
// instructions, so this keeps a batch of runaway loops well inside the submit timeout.
constexpr std::uint64_t kJumpsPerBatchWork = 4;

bool
stopRequested(const GeoKernelRunOptions& options)
{
    return options.aborted && options.aborted();
}

KernelRunResult
gpuFailure(const std::string& what, const gpu::GpuStatus& status, const GeoKernelRunOptions& options)
{
    KernelRunResult r;
    r.status = status.aborted || stopRequested(options) ? KernelRunStatus::eAborted : KernelRunStatus::eFailed;
    r.error = what + (status.message.empty() ? std::string() : ": " + status.message);
    return r;
}

// Elements per chunk: a multiple of the page size whose data buffer the largest bindable scratch
// buffer holds.
std::size_t
chunkElements(std::size_t columns, std::uint64_t maxBufferBytes)
{
    const std::uint64_t bytesPerElement = std::uint64_t(std::max<std::size_t>(columns, 1)) * 4u;
    std::uint64_t n = maxBufferBytes / bytesPerElement;
    n -= n % kGeoPageSize;
    return std::size_t(std::max<std::uint64_t>(n, kGeoPageSize));
}

struct Batching {
    // Elements per dispatch, a multiple of the group size whose group count fits the 65535 every
    // device allows in x.
    std::size_t elements = kKernelGpuGroupSize;
    std::uint64_t elementWork = 1;
    std::uint32_t jumpBudget = kKernelGpuJumpBudget;
};

Batching
batching(const KernelProgram& program, const KernelGpuPlan& plan, std::uint64_t batchWork)
{
    Batching b;
    b.elementWork = geoKernelGpuElementWork(program, plan);
    std::uint64_t n = std::max<std::uint64_t>(batchWork / b.elementWork, 1);
    const bool loops = jumpsBack(program);
    const std::uint64_t jumps = batchWork * kJumpsPerBatchWork;
    if (loops) {
        n = std::min<std::uint64_t>(n, std::max<std::uint64_t>(jumps / kMinJumpBudget, 1));
    }
    n = std::min<std::uint64_t>(n, std::uint64_t(65535) * kKernelGpuGroupSize);
    n = std::max<std::uint64_t>(n - n % kKernelGpuGroupSize, kKernelGpuGroupSize);
    b.elements = std::size_t(n);
    if (loops) {
        b.jumpBudget = std::uint32_t(std::clamp<std::uint64_t>(jumps / n, kMinJumpBudget, kKernelGpuJumpBudget));
    }
    return b;
}

gpu::GpuStatus
waitAll(gpu::GpuRuntime& runtime, const std::vector<gpu::TimelineValue>& done, gpu::GpuStatus st)
{
    for (const gpu::TimelineValue& v : done) {
        const gpu::GpuStatus w = runtime.wait(v);
        if (st && !w) {
            st = w;
        }
    }
    return st;
}

// Runs elements [begin, begin + n) of values, uploading each loaded column's range and
// downloading each stored one in place.
KernelRunResult
runChunk(gpu::GpuRuntime& runtime, const KernelGpuPlan& plan, const Batching& batch, const GeoKernelRunOptions& options,
         GeoKernelDenseValues& values, std::size_t begin, std::size_t n)
{
    std::unique_ptr<gpu::GpuRecordContext> rec;
    gpu::GpuStatus st = runtime.note(runtime.newRecordContext(rec));
    if (!st || !rec) {
        return gpuFailure("the GPU could not record", st, options);
    }
    if (options.aborted) {
        rec->setAbortCheck(options.aborted);
    }
    std::shared_ptr<gpu::GpuKernel> kernel;
    st = runtime.note(rec->runtimeKernel(plan.source, gpu::ShaderStage::Compute, "main", kernel));
    if (!st || !kernel) {
        return gpuFailure("the GPU compiler rejected the kernel", st, options);
    }

    const std::size_t columns = plan.columns.size();
    const VkDeviceSize columnBytes = VkDeviceSize(n * sizeof(std::uint32_t));
    const VkDeviceSize dataBytes = std::max<VkDeviceSize>(columnBytes * columns, sizeof(std::uint32_t));
    std::vector<std::uint32_t> uniformWords = values.uniforms;
    uniformWords.resize(std::max<std::size_t>(uniformWords.size(), 1), 0u);
    const VkDeviceSize uniformBytes = VkDeviceSize(uniformWords.size() * sizeof(std::uint32_t));
    gpu::GpuBuffer* data = nullptr;
    gpu::GpuBuffer* uni = nullptr;
    gpu::GpuBuffer* status = nullptr;
    if (!(st = runtime.note(rec->scratch(dataBytes, data))) || !data || !(st = runtime.note(rec->scratch(uniformBytes, uni))) || !uni
        || !(st = runtime.note(rec->scratch(sizeof(std::uint32_t), status))) || !status) {
        return gpuFailure("the GPU has no room for the kernel's values", st, options);
    }

    std::uint32_t runaway = 0;
    std::vector<gpu::TimelineValue> done;
    const auto upload = [&](void* src, VkDeviceSize bytes, gpu::GpuBuffer& dst, VkDeviceSize offset) {
        gpu::TimelineValue v;
        const gpu::GpuStatus s = runtime.upload(gpu::HostRange { src, bytes }, dst, offset, v);
        if (s) {
            done.push_back(v);
        }
        return s;
    };
    st = upload(uniformWords.data(), uniformBytes, *uni, 0);
    if (st) {
        st = upload(&runaway, sizeof runaway, *status, 0);
    }
    for (std::size_t c = 0; st && c < columns; ++c) {
        if (plan.columns[c].load) {
            st = upload(values.words.data() + c * values.count + begin, columnBytes, *data, VkDeviceSize(c) * columnBytes);
        }
    }
    st = waitAll(runtime, done, st);
    if (!st) {
        return gpuFailure("the GPU upload failed", st, options);
    }

    std::vector<gpu::GpuBinding> bindings;
    for (const gpu::GpuKernelBinding& b : kernel->bindings()) {
        if (b.binding == 0) {
            bindings.push_back(gpu::GpuBinding::storage(0, *data));
        } else if (b.binding == 1) {
            bindings.push_back(gpu::GpuBinding::storage(1, *uni));
        } else if (b.binding == 2) {
            bindings.push_back(gpu::GpuBinding::storage(2, *status));
        }
    }
    for (std::size_t first = 0; first < n; first += batch.elements) {
        const std::size_t band = std::min(batch.elements, n - first);
        const std::array<std::uint32_t, 4> push { std::uint32_t(first), std::uint32_t(n), std::uint32_t(n), batch.jumpBudget };
        static_assert(sizeof(push) == kKernelGpuPushBytes);
        st = rec->dispatchBindings(kernel, bindings, std::as_bytes(std::span(push)), { std::uint32_t(band), 1, 1 });
        if (st) {
            rec->computeBarrier();
            st = rec->chargeWork(std::uint64_t(band) * batch.elementWork);
        }
        if (!st) {
            return gpuFailure("the GPU dispatch failed", runtime.note(st), options);
        }
    }
    const std::size_t batches = rec->batchCount();
    st = runtime.note(rec->submitAndWait(30'000'000'000ull, options.aborted ? options.aborted : std::function<bool()>()));
    if (!st) {
        return gpuFailure("the GPU run failed", st, options);
    }

    const auto download = [&](gpu::GpuBuffer& src, VkDeviceSize offset, void* dst, VkDeviceSize bytes) {
        gpu::TimelineValue v;
        const gpu::GpuStatus s = runtime.download(src, offset, gpu::HostRange { dst, bytes }, v);
        if (s) {
            done.push_back(v);
        }
        return s;
    };
    done.clear();
    st = waitAll(runtime, done, download(*status, 0, &runaway, sizeof runaway));
    if (!st) {
        return gpuFailure("the GPU download failed", st, options);
    }
    if (runaway != 0) {
        KernelRunResult r;
        r.status = KernelRunStatus::eFailed;
        r.error = "a loop ran past the GPU iteration budget";
        return r;
    }
    done.clear();
    for (std::size_t c = 0; st && c < columns; ++c) {
        if (plan.columns[c].store) {
            st = download(*data, VkDeviceSize(c) * columnBytes, values.words.data() + c * values.count + begin, columnBytes);
        }
    }
    st = waitAll(runtime, done, st);
    if (!st) {
        return gpuFailure("the GPU download failed", st, options);
    }
    KernelRunResult r;
    r.batches = batches;
    return r;
}

KernelRunResult
runOnGpu(gpu::GpuRuntime& runtime, const KernelProgram& program, const KernelGpuPlan& plan, std::uint64_t maxBytes,
         std::uint64_t batchWork, const GeoKernelRunOptions& options, GeoKernelDenseValues& values)
{
    KernelRunResult result;
    const std::size_t chunk = chunkElements(plan.columns.size(), maxBytes);
    const Batching batch = batching(program, plan, batchWork);
    for (std::size_t begin = 0; begin < values.count; begin += chunk) {
        const KernelRunResult r = runChunk(runtime, plan, batch, options, values, begin, std::min(chunk, values.count - begin));
        if (r.status != KernelRunStatus::eDone) {
            return r;
        }
        result.batches += r.batches;
    }
    return result;
}

#endif // NATRON_HAVE_GPU

} // namespace

std::uint64_t
geoKernelGpuElementWork(const KernelProgram& program, const KernelGpuPlan& plan)
{
    return std::max<std::uint64_t>(std::uint64_t(program.instructions.size()) + plan.columns.size(), 1);
}

bool
geoKernelGpuPlaced(const KernelProgram& program, const KernelGpuPlan& plan, std::size_t elements)
{
    if (!plan.runsOnGpu() || !storesAny(plan)) {
        return false;
    }
    const double pixels = double(elements) * double(std::max<std::size_t>(plan.columns.size(), 1)) / 4.;
    const double weight = double(program.instructions.size()) / kInstructionsPerPointWeight;
    return gpuWeightAccepts(pixels, weight, jumpsBack(program));
}

GeoKernelGpuRunResult
geoKernelRunGpu(const KernelProgram& program, const KernelGpuPlan& plan, GeoAttribClassEnum runOver,
                std::span<const GeoDetail* const> inputs, const GeoKernelRunOptions& options, gpu::GpuRuntime* runtime)
{
    GeoKernelGpuRunResult out;
    if (plan.runsOnGpu() && !storesAny(plan)) {
        std::string declined;
        out.result = geoKernelRunDense(
            program, plan, runOver, inputs, options, [](GeoKernelDenseValues&) { return KernelRunResult(); }, declined);
        return out;
    }
#ifdef NATRON_HAVE_GPU
    if (runtime && !runtime->isLost()) {
        if (!plan.runsOnGpu()) {
            out.fallback = plan.cpuOnlyReason;
        } else {
            std::uint64_t maxBytes = 0;
            std::uint64_t batchWork = 0;
            std::unique_ptr<gpu::GpuRecordContext> probe;
            gpu::GpuStatus st = runtime->note(runtime->newRecordContext(probe));
            std::shared_ptr<gpu::GpuKernel> kernel;
            if (!st || !probe) {
                out.fallback = gpuFailure("the GPU could not record", st, options).error;
            } else if (!(st = runtime->note(probe->runtimeKernel(plan.source, gpu::ShaderStage::Compute, "main", kernel))) || !kernel) {
                out.fallback = gpuFailure("the GPU compiler rejected the kernel", st, options).error;
                out.compilerRejected = st.result == VK_ERROR_INITIALIZATION_FAILED && !runtime->isLost();
            } else {
                maxBytes = probe->maxScratchBytes();
                batchWork = probe->batchWork();
                if (maxBytes < std::uint64_t(std::max<std::size_t>(plan.columns.size(), 1)) * 4u * kGeoPageSize) {
                    out.fallback = "the GPU's storage buffers are too small for a page of elements";
                }
            }
            kernel.reset();
            probe.reset();
            if (out.fallback.empty()) {
                std::string declined;
                out.result = geoKernelRunDense(
                    program, plan, runOver, inputs, options,
                    [&](GeoKernelDenseValues& values) { return runOnGpu(*runtime, program, plan, maxBytes, batchWork, options, values); },
                    declined);
                if (declined.empty()) {
                    out.ranOnGpu = out.result.status == KernelRunStatus::eDone;
                    return out;
                }
                out.fallback = declined;
            }
        }
    }
#else
    (void)runtime;
#endif
    out.result = geoKernelRun(program, runOver, inputs, options);
    return out;
}

namespace {

class ResidentGpuTarget : public KernelGpuTarget {
public:
    KernelGpuForm bindingForm(const KernelProgramBinding& b, std::string* why) const override
    {
        if (b.input == 1 && b.variable.kind == KernelVariableKind::eAttribute && !b.type.array
            && b.type.base != KernelBaseType::eString && geoGroupAttributeName(b.name).empty()) {
            return KernelGpuForm::ePerElement;
        }
        return geoKernelGpuTarget().bindingForm(b, why);
    }

    KernelGpuForm functionForm(const KernelProgramFunction& function) const override
    {
        return geoKernelGpuTarget().functionForm(function);
    }
};

bool
isBuiltin(const KernelProgramBinding& b, const char* name)
{
    return b.variable.kind == KernelVariableKind::eBuiltin && b.name == name;
}

std::uint32_t
floatWord(float v)
{
    std::uint32_t w;
    std::memcpy(&w, &v, sizeof w);
    return w;
}

std::int32_t
toInt32(double value)
{
    if (!(value == value)) {
        return 0;
    }
    if (value >= 2147483647.) {
        return INT32_MAX;
    }
    if (value <= -2147483648.) {
        return INT32_MIN;
    }
    return std::int32_t(value);
}

std::uint32_t
countWord(std::int64_t n)
{
    return std::uint32_t(std::int32_t(std::clamp<std::int64_t>(n, INT32_MIN, INT32_MAX)));
}

// The register word a component of a numeric attribute gathers to. A staged gather, input 0's run
// class attributes, converts 64-bit ints to float directly; the others go through double.
std::uint32_t
attributeWord(const GeoAttribute& a, std::size_t offset, int component, bool intRegister, bool staged)
{
    switch (a.storage()) {
    case eGeoStorageInt32: {
        const std::int32_t v = a.get<std::int32_t>(offset, component);
        return intRegister ? std::uint32_t(v) : floatWord(float(v));
    }
    case eGeoStorageInt64: {
        const std::int64_t v = a.get<std::int64_t>(offset, component);
        if (intRegister) {
            return countWord(v);
        }
        return floatWord(staged ? float(v) : float(double(v)));
    }
    case eGeoStorageFloat32: {
        const float v = a.get<float>(offset, component);
        return intRegister ? std::uint32_t(toInt32(double(v))) : floatWord(v);
    }
    case eGeoStorageFloat64: {
        const double v = a.get<double>(offset, component);
        return intRegister ? std::uint32_t(toInt32(v)) : floatWord(float(v));
    }
    case eGeoStorageString:
    case eGeoStorageDict:
        break;
    }
    return 0u;
}

bool
canRead(const GeoAttribute& a, KernelType type)
{
    return a.storage() != eGeoStorageDict && a.isArray() == type.array && (a.storage() == eGeoStorageString) == (type.base == KernelBaseType::eString);
}

std::string
typeMismatch(const std::string& name, const char* cls, const GeoAttribute& a, KernelType type)
{
    std::string stored = a.storage() == eGeoStorageDict ? "dict" : a.storage() == eGeoStorageString ? "string"
                                                                                                    : std::to_string(a.tupleSize()) + "-component number";
    if (a.isArray()) {
        stored += " array";
    }
    return std::string("the ") + cls + " attribute '" + name + "' holds a " + stored + " and cannot be used as " + kernelTypeName(type);
}

std::string
asRegister(bool intRegister, const std::string& word)
{
    return intRegister ? "int(" + word + ")" : "uintBitsToFloat(" + word + ")";
}

std::string
columnWord(std::size_t column)
{
    return "data.w[" + std::to_string(column) + "u * push.stride + e]";
}

std::string
uniformWord(std::size_t index)
{
    return "uni.w[" + std::to_string(index) + "]";
}

const char* const kMainHead = "\nvoid main()\n{\nuint e = push.first + gl_GlobalInvocationID.x;\nif (e >= push.count) {\nreturn;\n}\n";

const char* const kSideDeclarations = "\nlayout(std430, set = 0, binding = 3) readonly buffer Side { uint w[]; } side;\n"
                                      "uint kSide(uint off, uint n, uint i)\n{\nreturn i < n ? side.w[off + i] : 0u;\n}\n";

// A program rewritten to run in place on resident particles: its column loads and stores move to
// the resident columns, and values that are not resident come from uniforms or the side buffer.
struct ResidentKernel {
    std::string source;
    // The plan's uniforms, then the chunk's first element number at baseWord, then the rest.
    std::vector<std::uint32_t> uniforms;
    std::size_t baseWord = 0;
    std::vector<std::uint32_t> side;
};

class ResidentBuilder {
public:
    ResidentBuilder(const KernelProgram& program, const KernelGpuPlan& plan, const ParticleGpuState& state,
                    const GeoDetail* second, const GeoKernelRunOptions& options, ResidentKernel& out)
        : _program(program)
        , _plan(plan)
        , _state(state)
        , _source(state.source())
        , _second(second)
        , _options(options)
        , _out(out)
    {
    }

    bool build(std::string* error)
    {
        _out.uniforms.assign(_plan.uniforms.size(), 0u);
        _out.baseWord = _out.uniforms.size();
        _out.uniforms.push_back(0u);
        if (!uniforms() || !columns() || !group()) {
            if (error) {
                *error = _error;
            }
            return false;
        }
        std::sort(_edits.begin(), _edits.end(), [](const Edit& a, const Edit& b) { return a.at > b.at; });
        _out.source = _plan.source;
        for (const Edit& e : _edits) {
            _out.source.replace(e.at, e.length, e.text);
        }
        return true;
    }

private:
    enum class Count {
        ePoints,
        ePrimitives,
        eVertices,
    };

    struct Edit {
        std::size_t at = 0;
        std::size_t length = 0;
        std::string text;
    };

    bool fail(const std::string& error)
    {
        _error = error;
        return false;
    }

    bool edit(const std::string& find, std::string text)
    {
        const std::size_t at = _plan.source.find(find);
        if (at == std::string::npos || _plan.source.find(find, at + 1) != std::string::npos) {
            return fail("the GPU kernel does not have the expected form");
        }
        _edits.push_back(Edit { at, find.size(), std::move(text) });
        return true;
    }

    std::size_t addUniform(std::uint32_t word)
    {
        _out.uniforms.push_back(word);
        return _out.uniforms.size() - 1;
    }

    // The kSide() read of a table of words, without its index argument and closing parenthesis.
    std::string addTable(const std::vector<std::uint32_t>& words)
    {
        const std::size_t offset = _out.side.size();
        _out.side.insert(_out.side.end(), words.begin(), words.end());
        const std::size_t offsetWord = addUniform(std::uint32_t(offset));
        const std::size_t countWord = addUniform(std::uint32_t(words.size()));
        return "kSide(" + uniformWord(offsetWord) + ", " + uniformWord(countWord) + ", ";
    }

    bool originColumn(std::string* word)
    {
        const int column = _state.originColumn();
        if (column < 0) {
            return fail("the particles have no origin column");
        }
        *word = columnWord(std::size_t(column));
        return true;
    }

    std::string elementNumber() const
    {
        return "(" + uniformWord(_out.baseWord) + " + e)";
    }

    bool uniforms()
    {
        KernelRegisters registers(_program);
        const std::int32_t mask = 1;
        for (std::size_t u = 0; u < _plan.uniforms.size(); ++u) {
            const KernelGpuUniform& uniform = _plan.uniforms[u];
            std::uint32_t word = 0;
            if (uniform.binding >= 0) {
                if (!bindingUniform(_program.bindings[std::size_t(uniform.binding)], &word)) {
                    return false;
                }
            } else if (uniform.instruction >= 0) {
                if (!callUniform(registers, mask, uniform, &word)) {
                    return false;
                }
            }
            _out.uniforms[u] = word;
        }
        return true;
    }

    // The particles' point count is the device's; their primitives and vertices do not follow the
    // particles that die on the device, so only their absence reads the same as on the CPU.
    bool particleCount(Count count, std::uint32_t* word)
    {
        if (count == Count::ePoints) {
            *word = countWord(std::int64_t(_state.liveBound()));
            return true;
        }
        const bool primitives = count == Count::ePrimitives;
        if ((primitives ? _source.primitiveCount() : _source.vertexCount()) != 0) {
            return fail(std::string("reads of the particles' ") + (primitives ? "primitive" : "vertex") + " count run on the CPU");
        }
        *word = 0u;
        return true;
    }

    bool bindingUniform(const KernelProgramBinding& b, std::uint32_t* word)
    {
        if (isBuiltin(b, "numpt") || isBuiltin(b, "numelem")) {
            return particleCount(Count::ePoints, word);
        }
        if (isBuiltin(b, "numprim")) {
            return particleCount(Count::ePrimitives, word);
        }
        if (isBuiltin(b, "numvtx")) {
            return particleCount(Count::eVertices, word);
        }
        if (isBuiltin(b, "Frame")) {
            *word = floatWord(float(_options.frame));
            return true;
        }
        if (isBuiltin(b, "Time")) {
            *word = floatWord(float(_options.time));
            return true;
        }
        return fail("'" + b.name + "' has no form on resident particles");
    }

    bool callUniform(KernelRegisters& registers, const std::int32_t& mask, const KernelGpuUniform& uniform, std::uint32_t* word)
    {
        const KernelInstruction& in = _program.instructions[std::size_t(uniform.instruction)];
        const KernelProgramFunction& function = _program.functions[std::size_t(in.imm)];
        const std::string& name = function.signature.name;
        const std::span<const KernelOperand> operands(_program.operands.data() + in.operandBegin, in.operandCount);
        const std::size_t resultCount = std::size_t(std::max(in.b, 0));
        if (operands.size() <= resultCount) {
            return fail("'" + name + "' has no arguments");
        }
        const KernelOperand argument = operands[resultCount];
        if (name == "npoints" || name == "nprimitives" || name == "nvertices") {
            const std::optional<std::int32_t> handle = kernelConstantInt(_program, argument);
            if (!handle) {
                return fail("'" + name + "' needs a literal input number");
            }
            const Count count = name == "npoints" ? Count::ePoints : name == "nprimitives" ? Count::ePrimitives
                                                                                           : Count::eVertices;
            if (*handle == 0) {
                return particleCount(count, word);
            }
            std::int64_t n = 0;
            if (*handle == 1 && _second) {
                n = count == Count::ePoints ? _second->pointCount() : count == Count::ePrimitives ? _second->primitiveCount()
                                                                                                  : _second->vertexCount();
            }
            *word = countWord(n);
            return true;
        }
        const std::string* parameter = kernelConstantString(_program, argument);
        if (!parameter) {
            return fail("'" + name + "' needs a literal name");
        }
        const std::string problem = geoKernelParameterError(_options.parameters, name, *parameter);
        if (!problem.empty()) {
            return fail(problem);
        }
        const KernelCall call { _program,
                                std::uint32_t(uniform.instruction),
                                function,
                                registers,
                                &mask,
                                1,
                                operands.subspan(0, resultCount),
                                operands.subspan(resultCount) };
        try {
            geoKernelReadParameter(call, _options.parameters->find(*parameter)->second);
        } catch (const std::exception& e) {
            return fail(e.what());
        }
        if (uniform.operand.bank == KernelBank::eInt) {
            *word = std::uint32_t(registers.i(uniform.operand.reg)[0]);
        } else {
            *word = floatWord(registers.f(uniform.operand.reg)[0]);
        }
        return true;
    }

    bool columns()
    {
        for (std::size_t c = 0; c < _plan.columns.size(); ++c) {
            const KernelGpuColumn& col = _plan.columns[c];
            const KernelProgramBinding* binding = nullptr;
            int component = 0;
            for (const KernelProgramBinding& b : _program.bindings) {
                if (kernelBankOf(b.type) != col.bank) {
                    continue;
                }
                const auto at = std::find(b.registers.begin(), b.registers.end(), col.reg);
                if (at != b.registers.end()) {
                    binding = &b;
                    component = int(at - b.registers.begin());
                    break;
                }
            }
            if (!binding) {
                return fail("the GPU kernel does not have the expected form");
            }
            const bool intRegister = col.bank == KernelBank::eInt;
            const std::string reg = (intRegister ? "i" : "f") + std::to_string(col.reg);
            std::string load;
            int store = -1;
            if (!column(*binding, component, intRegister, col.store, &load, &store)) {
                return false;
            }
            const std::string word = columnWord(c);
            if (col.load && !edit("\n" + reg + " = " + asRegister(intRegister, word) + ";\n", "\n" + reg + " = " + load + ";\n")) {
                return false;
            }
            if (col.store) {
                if (store < 0) {
                    return fail("the GPU kernel does not have the expected form");
                }
                const std::string target = columnWord(std::size_t(store));
                const bool intStorage = _state.columns()[std::size_t(store)].storage == eGeoStorageInt32;
                std::string value;
                if (intRegister) {
                    value = intStorage ? "uint(" + reg + ")" : "floatBitsToUint(float(" + reg + "))";
                } else {
                    value = intStorage ? "uint(kF2I(" + reg + "))" : "floatBitsToUint(" + reg + ")";
                }
                const std::string planned = word + " = " + (intRegister ? "uint(" + reg + ")" : "floatBitsToUint(" + reg + ")") + ";\n";
                if (!edit("\n" + planned, "\n" + target + " = " + value + ";\n")) {
                    return false;
                }
            }
        }
        return true;
    }

    std::string zero(bool intRegister) const
    {
        return intRegister ? "0" : "0.0";
    }

    std::string constant(bool intRegister, std::uint32_t word)
    {
        return asRegister(intRegister, uniformWord(addUniform(word)));
    }

    // load receives the register's value; store, for a written binding, the resident column.
    bool column(const KernelProgramBinding& b, int component, bool intRegister, bool written, std::string* load, int* store)
    {
        if (b.variable.kind == KernelVariableKind::eBuiltin) {
            if (isBuiltin(b, "ptnum") || isBuiltin(b, "elemnum")) {
                *load = intRegister ? "int" + elementNumber() : "float" + elementNumber();
            } else if (isBuiltin(b, "primnum") || isBuiltin(b, "vtxnum")) {
                *load = constant(intRegister, intRegister ? std::uint32_t(-1) : floatWord(-1.f));
            } else if (isBuiltin(b, "TimeInc")) {
                *load = constant(intRegister, intRegister ? std::uint32_t(toInt32(_options.timeInc)) : floatWord(float(_options.timeInc)));
            } else {
                return fail("'" + b.name + "' has no form on resident particles");
            }
            return true;
        }
        if (b.input == 1) {
            return secondColumn(b, component, intRegister, load);
        }
        if (b.input != 0) {
            return fail("reads of input " + std::to_string(b.input) + " run on the CPU");
        }
        const int components = kernelComponentCount(b.type.base);
        if (_state.column(b.name, 0) >= 0) {
            int tuple = 0;
            while (_state.column(b.name, tuple) >= 0) {
                ++tuple;
            }
            if (written && tuple != components) {
                return fail("the point attribute '" + b.name + "' holds a " + std::to_string(tuple) + "-component number and cannot be used as "
                            + kernelTypeName(b.type));
            }
            if (component >= tuple) {
                *load = zero(intRegister);
                return true;
            }
            const int resident = _state.column(b.name, component);
            const bool intStorage = _state.columns()[std::size_t(resident)].storage == eGeoStorageInt32;
            const std::string word = columnWord(std::size_t(resident));
            if (intRegister) {
                *load = intStorage ? "int(" + word + ")" : "kF2I(uintBitsToFloat(" + word + "))";
            } else {
                *load = intStorage ? "float(int(" + word + "))" : "uintBitsToFloat(" + word + ")";
            }
            *store = resident;
            return true;
        }
        if (const GeoAttribute* a = _source.findAttribute(eGeoAttribClassPoint, b.name)) {
            if (written) {
                return fail("writes of the point attribute '" + b.name + "', which is not resident on the GPU, run on the CPU");
            }
            if (!canRead(*a, b.type)) {
                return fail(typeMismatch(b.name, "point", *a, b.type));
            }
            if (component >= a->tupleSize()) {
                *load = zero(intRegister);
                return true;
            }
            std::string origin;
            if (!originColumn(&origin)) {
                return false;
            }
            const std::size_t n = std::min<std::size_t>(std::size_t(_source.pointCount()), a->size());
            std::vector<std::uint32_t> words(n);
            for (std::size_t o = 0; o < n; ++o) {
                words[o] = attributeWord(*a, o, component, intRegister, true);
            }
            *load = asRegister(intRegister, addTable(words) + origin + ")");
            return true;
        }
        if (const GeoAttribute* d = _source.findAttribute(eGeoAttribClassDetail, b.name)) {
            if (written) {
                return fail("'" + b.name + "' is a detail attribute; a point kernel writes point attributes");
            }
            if (!canRead(*d, b.type)) {
                return fail(typeMismatch(b.name, "detail", *d, b.type));
            }
            *load = component < d->tupleSize() ? constant(intRegister, attributeWord(*d, 0, component, intRegister, false)) : zero(intRegister);
            return true;
        }
        if (written) {
            return fail("the point attribute '" + b.name + "' is not resident on the GPU");
        }
        *load = zero(intRegister);
        return true;
    }

    bool secondColumn(const KernelProgramBinding& b, int component, bool intRegister, std::string* load)
    {
        *load = zero(intRegister);
        if (!_second) {
            return true;
        }
        if (const GeoAttribute* a = _second->findAttribute(eGeoAttribClassPoint, b.name)) {
            if (!canRead(*a, b.type)) {
                return fail(typeMismatch(b.name, "point", *a, b.type));
            }
            if (component >= a->tupleSize()) {
                return true;
            }
            std::vector<std::uint32_t> words(std::size_t(_second->pointCount()), 0u);
            _second->pointMap().forEachLive([&](GeoIndex index, GeoOffset offset) {
                if (std::size_t(index) < words.size() && std::size_t(offset) < a->size()) {
                    words[std::size_t(index)] = attributeWord(*a, std::size_t(offset), component, intRegister, false);
                }
            });
            *load = asRegister(intRegister, addTable(words) + elementNumber() + ")");
            return true;
        }
        if (const GeoAttribute* d = _second->findAttribute(eGeoAttribClassDetail, b.name)) {
            if (!canRead(*d, b.type)) {
                return fail(typeMismatch(b.name, "detail", *d, b.type));
            }
            if (component < d->tupleSize()) {
                *load = constant(intRegister, attributeWord(*d, 0, component, intRegister, false));
            }
        }
        return true;
    }

    bool group()
    {
        if (!edit(kMainHead, kSideDeclarations + std::string(kMainHead))) {
            return false;
        }
        Edit& head = _edits.back();
        if (_options.group.empty()) {
            return true;
        }
        const GeoElementGroup* g = _source.findGroup(eGeoAttribClassPoint, _options.group);
        if (!g) {
            return fail("the geometry has no point group named '" + _options.group + "'");
        }
        std::string origin;
        if (!originColumn(&origin)) {
            return false;
        }
        std::vector<std::uint32_t> members(std::size_t(_source.pointCount()), 0u);
        for (std::size_t o = 0; o < members.size(); ++o) {
            members[o] = g->contains(GeoOffset(o)) ? 1u : 0u;
        }
        head.text += "if (" + addTable(members) + origin + ") == 0u) {\nreturn;\n}\n";
        return true;
    }

    const KernelProgram& _program;
    const KernelGpuPlan& _plan;
    const ParticleGpuState& _state;
    const GeoDetail& _source;
    const GeoDetail* _second;
    const GeoKernelRunOptions& _options;
    ResidentKernel& _out;
    std::vector<Edit> _edits;
    std::string _error;
};

#ifdef NATRON_HAVE_GPU

// The most bytes one updateBuffer() writes.
constexpr std::size_t kUpdateBytes = 65536u;

gpu::GpuStatus
uploadWords(gpu::GpuRecordContext& context, std::span<const std::uint32_t> words, gpu::GpuBuffer*& out)
{
    const std::size_t bytes = std::max<std::size_t>(words.size_bytes(), 16u);
    gpu::GpuStatus st = context.scratch(VkDeviceSize(bytes), out);
    if (!st || !out) {
        return st;
    }
    const std::span<const std::byte> all = std::as_bytes(words);
    for (std::size_t at = 0; st && at < all.size(); at += kUpdateBytes) {
        st = context.updateBuffer(*out, VkDeviceSize(at), all.subspan(at, std::min(kUpdateBytes, all.size() - at)));
    }
    return st;
}

#endif // NATRON_HAVE_GPU

} // namespace

const KernelGpuTarget&
geoKernelResidentGpuTarget()
{
    static const ResidentGpuTarget target;
    return target;
}

std::string
geoKernelResidentProblem(const KernelProgram& program, const KernelGpuPlan& plan)
{
    if (!plan.runsOnGpu()) {
        return plan.cpuOnlyReason;
    }
    for (const KernelProgramBinding& b : program.bindings) {
        if (b.written && b.input != 0) {
            return "'@opinput" + std::to_string(b.input) + "_" + b.name + "' is read-only";
        }
    }
    if (jumpsBack(program)) {
        return "loops run on the CPU in a particle solver";
    }
    return std::string();
}

bool
geoKernelResidentNeedsCounts(const KernelProgram& program)
{
    for (const KernelProgramBinding& b : program.bindings) {
        if (isBuiltin(b, "ptnum") || isBuiltin(b, "elemnum") || isBuiltin(b, "numpt") || isBuiltin(b, "numelem")) {
            return true;
        }
        if (b.input == 1 && b.variable.kind == KernelVariableKind::eAttribute) {
            return true;
        }
    }
    for (const KernelProgramFunction& f : program.functions) {
        if (f.provider == KernelFunctionProvider::eBinding && f.signature.name == "npoints") {
            return true;
        }
    }
    return false;
}

bool
geoKernelGpuCompiles(const std::string& source, gpu::GpuRuntime& runtime, std::string* why, bool* rejected)
{
    if (rejected) {
        *rejected = false;
    }
#ifdef NATRON_HAVE_GPU
    std::unique_ptr<gpu::GpuRecordContext> probe;
    gpu::GpuStatus st = runtime.note(runtime.newRecordContext(probe));
    if (!st || !probe) {
        if (why) {
            *why = "the GPU could not record" + (st.message.empty() ? std::string() : ": " + st.message);
        }
        return false;
    }
    std::shared_ptr<gpu::GpuKernel> kernel;
    st = runtime.note(probe->runtimeKernel(source, gpu::ShaderStage::Compute, "main", kernel));
    if (!st || !kernel) {
        if (why) {
            *why = "the GPU compiler rejected the kernel" + (st.message.empty() ? std::string() : ": " + st.message);
        }
        if (rejected) {
            *rejected = st.result == VK_ERROR_INITIALIZATION_FAILED && !runtime.isLost();
        }
        return false;
    }
    return true;
#else
    (void)source;
    (void)runtime;
    if (why) {
        *why = "built without the GPU backend";
    }
    return false;
#endif
}

ParticleGpuStatusEnum
geoKernelRecordResident(const KernelProgram& program, const KernelGpuPlan& plan, ParticleGpuState& state,
                        gpu::GpuRecordContext& context, const GeoDetail* second, const GeoKernelRunOptions& options,
                        std::string* error)
{
    const auto failed = [error](const std::string& why) {
        if (error) {
            *error = why;
        }
        return eParticleGpuFailed;
    };
    const std::string problem = geoKernelResidentProblem(program, plan);
    if (!problem.empty()) {
        return failed(problem);
    }
#ifdef NATRON_HAVE_GPU
    if (storesAny(plan) && geoKernelResidentNeedsCounts(program) && !state.syncCounts(error)) {
        return eParticleGpuFailed;
    }
    ResidentKernel resident;
    std::string why;
    if (!ResidentBuilder(program, plan, state, second, options, resident).build(&why)) {
        return failed(why);
    }
    if (!storesAny(plan)) {
        return eParticleGpuDone;
    }

    std::shared_ptr<gpu::GpuKernel> kernel;
    gpu::GpuStatus st = context.runtimeKernel(resident.source, gpu::ShaderStage::Compute, "main", kernel);
    if (!st || !kernel) {
        if (st.aborted) {
            return eParticleGpuAborted;
        }
        return failed("the GPU compiler rejected the kernel" + (st.message.empty() ? std::string() : ": " + st.message));
    }
    gpu::GpuBuffer* side = nullptr;
    gpu::GpuBuffer* status = nullptr;
    st = uploadWords(context, std::span<const std::uint32_t>(resident.side), side);
    if (st && side) {
        const std::array<std::uint32_t, 1> runaway { 0u };
        st = uploadWords(context, std::span<const std::uint32_t>(runaway), status);
    }
    std::uint32_t base = 0;
    for (std::size_t i = 0; st && status && i < state.chunkCount(); ++i) {
        const ParticleGpuChunk chunk = state.chunk(i);
        if (chunk.bound == 0) {
            continue;
        }
        resident.uniforms[resident.baseWord] = base;
        base += chunk.bound;
        gpu::GpuBuffer* uni = nullptr;
        st = uploadWords(context, std::span<const std::uint32_t>(resident.uniforms), uni);
        if (!st || !uni) {
            break;
        }
        std::vector<gpu::GpuBinding> bindings;
        for (const gpu::GpuKernelBinding& b : kernel->bindings()) {
            if (b.binding == 0) {
                bindings.push_back(gpu::GpuBinding::storage(0, *chunk.data));
            } else if (b.binding == 1) {
                bindings.push_back(gpu::GpuBinding::storage(1, *uni));
            } else if (b.binding == 2) {
                bindings.push_back(gpu::GpuBinding::storage(2, *status));
            } else if (b.binding == 3) {
                bindings.push_back(gpu::GpuBinding::storage(3, *side));
            }
        }
        constexpr std::size_t kBand = std::size_t(65535) * kKernelGpuGroupSize;
        for (std::size_t first = 0; st && first < chunk.bound; first += kBand) {
            const std::size_t band = std::min<std::size_t>(kBand, chunk.bound - first);
            const std::array<std::uint32_t, 4> push { std::uint32_t(first), chunk.bound, chunk.capacity, kKernelGpuJumpBudget };
            static_assert(sizeof(push) == kKernelGpuPushBytes);
            st = context.dispatchBindings(kernel, bindings, std::as_bytes(std::span(push)), { std::uint32_t(band), 1, 1 });
        }
    }
    if (st && (!side || !status)) {
        return failed("the GPU has no room for the kernel's values");
    }
    if (st) {
        context.computeBarrier();
        st = context.chargeWork(std::uint64_t(state.liveBound()) * geoKernelGpuElementWork(program, plan));
    }
    if (!st) {
        if (st.aborted) {
            return eParticleGpuAborted;
        }
        return failed("the GPU kernel could not be recorded" + (st.message.empty() ? std::string() : ": " + st.message));
    }
    return eParticleGpuDone;
#else
    (void)state;
    (void)context;
    (void)second;
    (void)options;
    return failed("built without the GPU backend");
#endif
}

NATRON_NAMESPACE_EXIT
