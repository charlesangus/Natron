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

#include "ParticleGpuForm.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstddef>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <span>

#include "Engine/Geo/GeoGroup.h"
#include "Engine/Geo/GeoParticles.h"
#include "Engine/GeoDetail.h"
#include "Engine/Nodes/Geometry/GeoAttribOpsCommon.h"

#ifdef NATRON_HAVE_GPU
#include "Engine/Gpu/GpuBuffer.h"
#include "Engine/Gpu/GpuKernelRegistry.h"
#include "Engine/Gpu/GpuRecord.h"
#endif

NATRON_NAMESPACE_ENTER

ParticleGpuForm::~ParticleGpuForm()
{
}

void
ParticleGpuForm::gpuResidentAttributes(double,
                                       ViewSpec,
                                       std::vector<GeoAttributeDesc>*) const
{
}

ParticleGpuStatusEnum
ParticleGpuForm::gpuFormReady(double,
                              ViewSpec,
                              const std::function<bool()>&,
                              std::string*) const
{
    return eParticleGpuDone;
}

bool
ParticleGpuForm::gpuReadsSideInputs(double,
                                    ViewSpec) const
{
    return false;
}

namespace {

void
setError(std::string* error,
         const std::string& what)
{
    if (error) {
        *error = what;
    }
}

// What a pattern term is once its '^' and '!' prefixes are taken off, as geoSelectElements() reads it.
std::string_view
termBody(std::string_view token,
         bool* remove,
         bool* negate)
{
    *remove = !token.empty() && token.front() == '^';
    if (*remove) {
        token.remove_prefix(1);
    }
    *negate = !token.empty() && token.front() == '!';
    if (*negate) {
        token.remove_prefix(1);
    }

    return token;
}

#ifdef NATRON_HAVE_GPU

// particleforces.slang's ParticleForcesParams.
struct ParticleGpuParams {
    std::uint32_t first = 0;
    std::uint32_t bound = 0;
    std::uint32_t stride = 0;
    std::uint32_t options = 0;
    std::uint32_t colP = 0;
    std::uint32_t colV = 0;
    std::uint32_t colForce = 0;
    std::uint32_t colMass = 0;
    std::uint32_t colScale = 0;
    std::uint32_t colOrigin = 0;
    std::uint32_t colDead = 0;
    std::uint32_t tokens = 0;
    float values[12] = {};
    std::uint32_t flags[4] = {};
};
static_assert(sizeof(ParticleGpuParams) == 112);

constexpr std::uint32_t kHasMass = 1u;
constexpr std::uint32_t kScaleColumn = 2u;
constexpr std::uint32_t kScaleInt = 4u;
constexpr std::uint32_t kScaleStatic = 8u;

constexpr std::uint32_t kTokenWords = 8u;
constexpr std::uint32_t kTokenStatic = 0u;
constexpr std::uint32_t kTokenFloat = 1u;
constexpr std::uint32_t kTokenInt = 2u;
constexpr std::uint32_t kTokenNegate = 1u;
constexpr std::uint32_t kTokenRemove = 2u;
constexpr std::uint32_t kTokenOutside = 4u;

// Elements per dispatch: 64-thread groups within the 65535 every device allows in x.
constexpr std::size_t kBand = 65535u * 64u;

// The most bytes one updateBuffer() writes.
constexpr std::size_t kUpdateBytes = 65536u;

struct Token {
    std::uint32_t kind = kTokenStatic;
    std::uint32_t flags = 0;
    std::uint32_t column = 0;
    // For a static token, the index of its plane until the program is laid out.
    std::uint32_t plane = 0;
    std::uint32_t lo = 0;
    std::uint32_t hi = 0;
};

struct Program {
    std::vector<Token> tokens;
    // One flag per point of the source.
    std::vector<GeoElementMask> planes;
};

std::uint32_t
floatBits(float f)
{
    std::uint32_t bits;
    std::memcpy(&bits, &f, sizeof bits);

    return bits;
}

std::uint32_t
intBits(std::int32_t i)
{
    return (std::uint32_t)i;
}

void
emptyRange(Token* token)
{
    if (token->kind == kTokenFloat) {
        token->lo = floatBits(std::numeric_limits<float>::infinity());
        token->hi = floatBits(-std::numeric_limits<float>::infinity());
    } else {
        token->lo = intBits(1);
        token->hi = intBits(0);
    }
}

// The floats of [lo, hi] are those x for which (double)x op v holds, every float being exact as a
// double; equality and inequality share the range, inequality flagged outside.
void
floatRange(double v,
           GeoCompareOpEnum op,
           Token* token)
{
    const float inf = std::numeric_limits<float>::infinity();
    if (std::isnan(v)) {
        emptyRange(token);
        if (op == eGeoCompareNotEqual) {
            token->flags |= kTokenOutside;
        }

        return;
    }
    const float nearest = (float)v;
    float below = nearest;
    float above = nearest;
    if ((double)nearest > v) {
        below = std::nextafter(nearest, -inf);
    } else if ((double)nearest < v) {
        above = std::nextafter(nearest, inf);
    }
    float lo = -inf;
    float hi = inf;
    bool empty = false;
    switch (op) {
    case eGeoCompareLess:
        empty = above == -inf;
        hi = std::nextafter(above, -inf);
        break;
    case eGeoCompareLessEqual:
        hi = below;
        break;
    case eGeoCompareGreater:
        empty = below == inf;
        lo = std::nextafter(below, inf);
        break;
    case eGeoCompareGreaterEqual:
        lo = above;
        break;
    case eGeoCompareEqual:
    case eGeoCompareNotEqual:
        empty = below != above;
        lo = hi = below;
        if (op == eGeoCompareNotEqual) {
            token->flags |= kTokenOutside;
        }
        break;
    }
    if (empty) {
        emptyRange(token);

        return;
    }
    token->lo = floatBits(lo);
    token->hi = floatBits(hi);
}

// The ints of [lo, hi] are those i for which (double)i op v holds.
void
intRange(double v,
         GeoCompareOpEnum op,
         Token* token)
{
    if (std::isnan(v)) {
        emptyRange(token);
        if (op == eGeoCompareNotEqual) {
            token->flags |= kTokenOutside;
        }

        return;
    }
    const double lowest = (double)std::numeric_limits<std::int32_t>::min();
    const double highest = (double)std::numeric_limits<std::int32_t>::max();
    double lo = lowest;
    double hi = highest;
    switch (op) {
    case eGeoCompareLess:
        hi = std::ceil(v) - 1.;
        break;
    case eGeoCompareLessEqual:
        hi = std::floor(v);
        break;
    case eGeoCompareGreater:
        lo = std::floor(v) + 1.;
        break;
    case eGeoCompareGreaterEqual:
        lo = std::ceil(v);
        break;
    case eGeoCompareEqual:
    case eGeoCompareNotEqual:
        if (std::floor(v) == v) {
            lo = hi = v;
        } else {
            lo = 1.;
            hi = 0.;
        }
        if (op == eGeoCompareNotEqual) {
            token->flags |= kTokenOutside;
        }
        break;
    }
    lo = std::max(lo, lowest);
    hi = std::min(hi, highest);
    if (!(lo <= hi)) {
        emptyRange(token);

        return;
    }
    token->lo = intBits((std::int32_t)lo);
    token->hi = intBits((std::int32_t)hi);
}

void
addStatic(GeoElementMask plane,
          bool negate,
          bool remove,
          Program* program)
{
    if (negate) {
        for (char& m : plane) {
            m = m ? 0 : 1;
        }
    }
    Token token;
    token.kind = kTokenStatic;
    token.flags = remove ? kTokenRemove : 0u;
    token.plane = (std::uint32_t)program->planes.size();
    program->planes.push_back(std::move(plane));
    program->tokens.push_back(token);
}

// A comparison on a resident component runs on the device; any other one selects the same points
// of the source as of the live particles, which keep its values.
void
addCompare(const ParticleGpuState& state,
           const GeoAttribCompare& compare,
           bool negate,
           bool remove,
           Program* program)
{
    const GeoDetail& source = state.source();
    const int column = state.column(compare.attribute, compare.component);
    if (column < 0) {
        GeoElementMask plane((std::size_t)source.pointCount(), 0);
        if (const GeoAttribute* attribute = source.findAttribute(eGeoAttribClassPoint, compare.attribute)) {
            for (std::size_t i = 0; i < plane.size(); ++i) {
                plane[i] = geoEvalAttribCompare(*attribute, i, compare) ? 1 : 0;
            }
        }
        addStatic(std::move(plane), negate, remove, program);

        return;
    }
    Token token;
    token.kind = state.columns()[(std::size_t)column].storage == eGeoStorageInt32 ? kTokenInt : kTokenFloat;
    token.flags = (negate ? kTokenNegate : 0u) | (remove ? kTokenRemove : 0u);
    token.column = (std::uint32_t)column;
    char* end = nullptr;
    const double value = std::strtod(compare.value.c_str(), &end);
    if (compare.value.empty() || end != compare.value.c_str() + compare.value.size()) {
        emptyRange(&token);
    } else if (token.kind == kTokenFloat) {
        floatRange(value, compare.op, &token);
    } else {
        intRange(value, compare.op, &token);
    }
    program->tokens.push_back(token);
}

bool
buildProgram(const ParticleGpuState& state,
             const ParticleGpuSelection& selection,
             Program* program,
             std::string* error)
{
    const GeoDetail& source = state.source();
    const std::size_t n = (std::size_t)source.pointCount();
    if (selection.byCompare) {
        if (!source.findAttribute(eGeoAttribClassPoint, selection.compare.attribute)) {
            setError(error, "the point attribute '" + selection.compare.attribute + "' does not exist");

            return false;
        }
        addCompare(state, selection.compare, false, false, program);

        return true;
    }
    if (!ParticleGpu::patternRunsOnGpu(selection.group, error)) {
        return false;
    }
    for (std::string_view token : geoSplitPattern(selection.group)) {
        bool remove = false;
        bool negate = false;
        const std::string_view body = termBody(token, &remove, &negate);
        if (!body.empty() && body.front() == '@') {
            GeoAttribCompare compare;
            if (!geoParseAttribCompare(body, &compare, error)) {
                return false;
            }
            addCompare(state, compare, negate, remove, program);
            continue;
        }
        GeoElementMask plane(n, 0);
        if (body == "*") {
            std::fill(plane.begin(), plane.end(), char(1));
        } else if (!body.empty()) {
            for (const std::string& name : source.groupNames(eGeoAttribClassPoint)) {
                if (!geoGlobMatch(body, name)) {
                    continue;
                }
                if (const GeoElementGroup* group = source.findGroup(eGeoAttribClassPoint, name)) {
                    group->forEachLiveMember(source.pointMap(), [&](GeoIndex, GeoOffset offset) { plane[(std::size_t)offset] = 1; });
                }
            }
        }
        addStatic(std::move(plane), negate, remove, program);
    }

    return true;
}

std::string
trimmed(const std::string& s)
{
    const std::size_t first = s.find_first_not_of(" \t");
    if (first == std::string::npos) {
        return std::string();
    }
    const std::size_t last = s.find_last_not_of(" \t");

    return s.substr(first, last - first + 1);
}

gpu::GpuStatus
uploadWords(gpu::GpuRecordContext& context,
            std::span<const std::uint32_t> words,
            gpu::GpuBuffer*& out)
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

gpu::GpuKernelId
kernelId(ParticleGpuKernelEnum kernel)
{
    switch (kernel) {
    case eParticleGpuKernelForce:
        return gpu::GpuKernelId::particleforces_force;
    case eParticleGpuKernelWind:
        return gpu::GpuKernelId::particleforces_wind;
    case eParticleGpuKernelDrag:
        return gpu::GpuKernelId::particleforces_drag;
    case eParticleGpuKernelAxis:
        return gpu::GpuKernelId::particleforces_axis;
    case eParticleGpuKernelSpeedLimit:
        return gpu::GpuKernelId::particleforces_speed_limit;
    case eParticleGpuKernelKill:
        break;
    }

    return gpu::GpuKernelId::particleforces_kill;
}

#endif // NATRON_HAVE_GPU

} // anonymous namespace

namespace ParticleGpu {

bool
patternRunsOnGpu(std::string_view pattern,
                 std::string* reason)
{
    for (std::string_view token : geoSplitPattern(pattern)) {
        bool remove = false;
        bool negate = false;
        const std::string_view body = termBody(token, &remove, &negate);
        if (!body.empty() && std::isdigit((unsigned char)body.front())) {
            setError(reason, "point numbers in a group pattern change as particles die, so '" + std::string(token) + "' runs on the CPU");

            return false;
        }
    }

    return true;
}

#ifndef NATRON_HAVE_GPU

ParticleGpuStatusEnum
recordSelection(ParticleGpuState&,
                gpu::GpuRecordContext&,
                const ParticleGpuSelection&,
                const std::string&,
                ParticleGpuSelectionBuffers*,
                std::string* error)
{
    setError(error, "built without the GPU backend");

    return eParticleGpuFailed;
}

ParticleGpuStatusEnum
record(ParticleGpuState&,
       gpu::GpuRecordContext&,
       const ParticleGpuDispatch&,
       std::string* error)
{
    setError(error, "built without the GPU backend");

    return eParticleGpuFailed;
}

#else // NATRON_HAVE_GPU

ParticleGpuStatusEnum
recordSelection(ParticleGpuState& state,
                gpu::GpuRecordContext& context,
                const ParticleGpuSelection& selection,
                const std::string& scaleAttribute,
                ParticleGpuSelectionBuffers* out,
                std::string* error)
{
    const GeoDetail& source = state.source();
    const std::size_t n = (std::size_t)source.pointCount();
    *out = ParticleGpuSelectionBuffers();

    std::vector<std::uint32_t> scaleWords;
    std::vector<std::uint32_t> scaleDoubleWords;
    const std::string scaleName = trimmed(scaleAttribute);
    if (!scaleName.empty()) {
        const GeoAttribute* attribute = source.findAttribute(eGeoAttribClassPoint, scaleName);
        if (!attribute) {
            setError(error, "the point attribute '" + scaleName + "' does not exist");

            return eParticleGpuFailed;
        }
        if (!GeoAttribOps::requireNumeric(*attribute, error)) {
            return eParticleGpuFailed;
        }
        if (attribute->tupleSize() != 1) {
            setError(error, "the scale attribute '" + scaleName + "' must have one component");

            return eParticleGpuFailed;
        }
        const int column = state.column(scaleName, 0);
        if (column >= 0) {
            out->colScale = (std::uint32_t)column;
            out->scaleOptions = kScaleColumn | (state.columns()[(std::size_t)column].storage == eGeoStorageInt32 ? kScaleInt : 0u);
        } else {
            std::vector<double> values;
            GeoAttribOps::readAll(*attribute, values);
            scaleWords.resize(n);
            scaleDoubleWords.resize(2 * n);
            for (std::size_t i = 0; i < n && i < values.size(); ++i) {
                scaleWords[i] = floatBits((float)values[i]);
                std::uint64_t bits;
                std::memcpy(&bits, &values[i], sizeof(bits));
                scaleDoubleWords[2 * i] = (std::uint32_t)bits;
                scaleDoubleWords[2 * i + 1] = (std::uint32_t)(bits >> 32);
            }
            out->scaleOptions = kScaleStatic;
        }
    }

    Program program;
    if (!buildProgram(state, selection, &program, error)) {
        return eParticleGpuFailed;
    }
    out->tokens = (std::uint32_t)program.tokens.size();
    const std::size_t planeWords = (n + 31) / 32;
    std::vector<std::uint32_t> programWords(program.tokens.size() * kTokenWords + program.planes.size() * planeWords, 0u);
    for (std::size_t t = 0; t < program.tokens.size(); ++t) {
        Token token = program.tokens[t];
        if (token.kind == kTokenStatic) {
            const std::size_t at = program.tokens.size() * kTokenWords + token.plane * planeWords;
            const GeoElementMask& plane = program.planes[token.plane];
            for (std::size_t i = 0; i < plane.size(); ++i) {
                if (plane[i]) {
                    programWords[at + i / 32] |= 1u << (i % 32);
                }
            }
            token.plane = (std::uint32_t)at;
        }
        std::uint32_t* words = programWords.data() + t * kTokenWords;
        words[0] = token.kind;
        words[1] = token.flags;
        words[2] = token.column;
        words[3] = token.plane;
        words[4] = token.lo;
        words[5] = token.hi;
    }

    const std::uint64_t limit = context.maxScratchBytes();
    if (programWords.size() * 4u > limit || scaleDoubleWords.size() * 4u > limit) {
        setError(error, "the GPU's storage buffers are too small for the particles' group or scale");

        return eParticleGpuFailed;
    }
    gpu::GpuStatus st = uploadWords(context, programWords, out->program);
    if (st && out->program) {
        st = uploadWords(context, scaleWords, out->staticScales);
    }
    out->staticDoubles = out->staticScales;
    if (st && out->staticScales && !scaleDoubleWords.empty()) {
        st = uploadWords(context, scaleDoubleWords, out->staticDoubles);
    }
    if (!st || !out->program || !out->staticScales || !out->staticDoubles) {
        setError(error, std::string("the GPU has no room for the particles' group or scale") + (st.message.empty() ? std::string() : ": " + st.message));

        return st.aborted ? eParticleGpuAborted : eParticleGpuFailed;
    }

    return eParticleGpuDone;
}

ParticleGpuStatusEnum
record(ParticleGpuState& state,
       gpu::GpuRecordContext& context,
       const ParticleGpuDispatch& dispatch,
       std::string* error)
{
    ParticleGpuParams params;
    const int colP = state.column(GeoDetail::kPositionName);
    const int colV = state.column(kGeoParticleAttrVelocity);
    const int colForce = state.column(kGeoParticleAttrForce);
    const int colMass = state.column(kGeoParticleAttrMass);
    const int colDead = state.column(kGeoParticleAttrDead);
    if (colP < 0 || colV < 0 || colForce < 0 || state.originColumn() < 0) {
        setError(error, "the particles on the GPU lack P, v or force");

        return eParticleGpuFailed;
    }
    if (dispatch.kernel == eParticleGpuKernelKill && colDead < 0) {
        setError(error, "the particles on the GPU have no dead attribute to mark");

        return eParticleGpuFailed;
    }
    params.colP = (std::uint32_t)colP;
    params.colV = (std::uint32_t)colV;
    params.colForce = (std::uint32_t)colForce;
    params.colMass = (std::uint32_t)std::max(colMass, 0);
    params.colOrigin = (std::uint32_t)state.originColumn();
    params.colDead = (std::uint32_t)std::max(colDead, 0);
    std::copy(dispatch.values.begin(), dispatch.values.end(), params.values);
    std::copy(dispatch.flags.begin(), dispatch.flags.end(), params.flags);

    ParticleGpuSelectionBuffers selection;
    const ParticleGpuStatusEnum selected = recordSelection(state, context, dispatch.selection, dispatch.scaleAttribute, &selection, error);
    if (selected != eParticleGpuDone) {
        return selected;
    }
    params.options = (colMass >= 0 ? kHasMass : 0u) | selection.scaleOptions;
    params.colScale = selection.colScale;
    params.tokens = selection.tokens;

    const gpu::GpuKernelId kernel = kernelId(dispatch.kernel);
    gpu::GpuStatus st;
    for (std::size_t i = 0; st && i < state.chunkCount(); ++i) {
        const ParticleGpuChunk chunk = state.chunk(i);
        params.bound = chunk.bound;
        params.stride = chunk.capacity;
        const gpu::GpuBuffer* const buffers[] = { chunk.data, chunk.meta, selection.program, selection.staticScales };
        for (std::size_t first = 0; st && first < chunk.bound; first += kBand) {
            params.first = (std::uint32_t)first;
            const std::uint32_t band = (std::uint32_t)std::min<std::size_t>(kBand, chunk.bound - first);
            st = context.dispatch(kernel, std::span<const gpu::GpuBuffer* const>(buffers), std::as_bytes(std::span(&params, 1)), { band, 1u, 1u });
        }
    }
    if (st) {
        context.computeBarrier();
        st = context.chargeWork(std::uint64_t(state.liveBound()) * (4u + selection.tokens));
    }
    if (!st) {
        setError(error, std::string("the GPU particle forces could not be recorded") + (st.message.empty() ? std::string() : ": " + st.message));

        return st.aborted ? eParticleGpuAborted : eParticleGpuFailed;
    }

    return eParticleGpuDone;
}

#endif // NATRON_HAVE_GPU

} // namespace ParticleGpu

NATRON_NAMESPACE_EXIT
