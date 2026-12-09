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

#include "ParticleNoise.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <iterator>
#include <span>
#include <vector>

#include <QtCore/QString>

#include "Engine/ChoiceOption.h"
#include "Engine/Geo/GeoParticles.h"
#include "Engine/GeoDetail.h"
#include "Engine/KnobTypes.h"
#include "Engine/Nodes/Geometry/GeoAttribNoise.h"
#include "Engine/Nodes/Geometry/GeoAttribOpsCommon.h"

#ifdef NATRON_HAVE_GPU
#include "Engine/Gpu/GpuBuffer.h"
#include "Engine/Gpu/GpuKernelRegistry.h"
#include "Engine/Gpu/GpuRecord.h"
#endif

NATRON_NAMESPACE_ENTER

namespace {
struct Option {
    const char* id;
    const char* label;
    const char* hint;
};

const char kCpuOnly[] = " CPU only: choosing it runs the whole particle solver on the CPU.";

std::vector<ChoiceOption>
choiceOptions(const Option* options,
              std::size_t count,
              std::size_t firstCpuOnly)
{
    std::vector<ChoiceOption> out;
    for (std::size_t i = 0; i < count; ++i) {
        QString hint = ParticleNoise::tr(options[i].hint);
        if (i >= firstCpuOnly) {
            hint += ParticleNoise::tr(kCpuOnly);
        }
        out.push_back(ChoiceOption(options[i].id, ParticleNoise::tr(options[i].label).toStdString(), hint.toStdString()));
    }

    return out;
}

template <std::size_t N>
std::vector<ChoiceOption>
choiceOptions(const Option (&options)[N],
              std::size_t firstCpuOnly = N)
{
    return choiceOptions(options, N, firstCpuOnly);
}

bool
isRankedOutput(int output)
{
    return output >= NoiseCore::kNoiseCellularRanked;
}

constexpr double kMaxWarpAmount = 1e9;
constexpr double kMaxSmoothness = 1e6;

float
boundedParam(double v,
             double fallback,
             double limit)
{
    if (v != v) {
        v = fallback;
    }

    return (float)(std::max)(-limit, (std::min)(limit, v));
}
} // anonymous namespace

ParticleNoiseFieldParams
ParticleNoise::fieldParams(const ParticleNoiseParams& params)
{
    ParticleNoiseFieldParams f;
    NoiseCore::NoiseParams& n = f.noise;
    n.type = params.type;
    n.seed = (std::uint32_t)params.seed;
    n.fractal = params.fractal;
    n.octaves = std::clamp(params.octaves, 1, NoiseCore::kNoiseMaxOctaves);
    n.lacunarity = boundedParam(params.lacunarity, 2., NoiseCore::kNoiseMaxFrequency);
    n.gain = boundedParam(params.gain, 0.5, NoiseCore::kNoiseMaxAmplitude);
    n.weightedStrength = std::clamp(boundedParam(params.weightedStrength, 0., 1.), 0.f, 1.f);
    n.cellularMetric = params.metric;
    n.cellularOutput = params.output;
    n.jitter = std::clamp(boundedParam(params.jitter, 1., 1.), 0.f, 1.f);
    n.smoothness = std::clamp(boundedParam(params.smoothness, 0.1, kMaxSmoothness), 0.f, (float)kMaxSmoothness);
    n.warpType = params.warpType;
    n.warpAmount = boundedParam(params.warpAmount, 0., kMaxWarpAmount);
    n.warpFrequency = boundedParam(params.warpFrequency, 1., NoiseCore::kNoiseMaxFrequency);
    f.ranks.index0 = params.rank0;
    f.ranks.index1 = params.rank1;
    f.field = params.field;
    f.planar = params.planar;
    f.frequency = params.planar ? params.pixelFrequency : params.frequency;
    f.offset = params.offset;
    f.w = (float)(params.time * params.animationSpeed);

    return f;
}

bool
ParticleNoise::apply(GeoDetailBuilder& builder,
                     const ParticleForceCommonParams& common,
                     const ParticleNoiseParams& params,
                     ParticleForceResult* result,
                     std::string* error)
{
    if (!common.enable) {
        return true;
    }
    const ParticleNoiseFieldParams field = fieldParams(params);
    const double amplitude = params.planar ? params.pixelAmplitude : params.amplitude;

    if (params.mode == eParticleNoiseModeForce) {
        return particleForceApply(builder, common, eParticleForceWritesForce, [&](const ParticleForcePoint& point, float* out) {
            const std::array<float, 3> f = particleNoiseField(field, point.position);
            const double k = point.scale * amplitude;
            for (std::size_t c = 0; c < 3; ++c) {
                out[c] += (float)(k * (double)f[c]);
            } }, result, error);
    }

    return particleForceApply(builder, common, eParticleForceWritesVelocity, [&](const ParticleForcePoint& point, float* v) {
        const std::array<float, 3> f = particleNoiseField(field, point.position);
        const double w = std::clamp(point.scale * params.blend, 0., 1.);
        for (std::size_t c = 0; c < 3; ++c) {
            const double target = amplitude * (double)f[c];
            v[c] = (float)((double)v[c] + (target - (double)v[c]) * w);
        } }, result, error);
} // ParticleNoise::apply

bool
ParticleNoise::gpuSupports(const ParticleNoiseParams& params,
                           std::string* reason)
{
    return particleNoiseGpuSupported(fieldParams(params).noise, reason);
}

namespace {

void
setGpuError(std::string* error,
            const std::string& what)
{
    if (error) {
        *error = what;
    }
}

#ifdef NATRON_HAVE_GPU

// particlenoise.slang's NoiseFieldBlock.
struct NoiseFieldGpuBlock {
    NoiseCore::NoiseParams noise;
    std::uint32_t bound = 0;
    std::uint32_t stride = 0;
    std::uint32_t options = 0;
    std::uint32_t colP = 0;
    std::uint32_t colV = 0;
    std::uint32_t colForce = 0;
    std::uint32_t colMass = 0;
    std::uint32_t colScale = 0;
    std::uint32_t colOrigin = 0;
    std::uint32_t tokens = 0;
    std::uint32_t samples = 0;
    std::uint32_t axes = 3;
    std::uint32_t field = 0;
    float w = 0.f;
};
static_assert(sizeof(NoiseFieldGpuBlock) == 112);
static_assert(sizeof(NoiseFieldGpuBlock) % sizeof(std::uint32_t) == 0);

// particlenoise.slang's kStreamStride and kField* values.
static_assert(kGeoAttribNoiseStreamStride == 1013u);
static_assert(eParticleNoiseFieldCurl == 0 && eParticleNoiseFieldVector == 1);

constexpr std::uint32_t kHasMass = 1u;
constexpr std::uint32_t kVelocity = 16u;

// particlenoise.slang's kConst* word indices.
enum {
    eConstFrequency = 0,
    eConstOffset = 6,
    eConstStep = 12,
    eConstTwoSteps = 14,
    eConstNormaliser = 16,
    eConstAmplitude = 18,
    eConstBlend = 20,
    eConstWords = 22,
};

constexpr std::size_t kUpdateBytes = 65536u;
// The most threads one dispatch of a 64-wide kernel reaches with 65535 workgroups.
constexpr std::size_t kBand = 65535u * 64u;
// The charge per particle and basis evaluation of the 3D curl's eighteen samples.
constexpr std::uint64_t kCurlWork = 64u;
constexpr std::uint64_t kCurlSamples = 18u;
// The warp adds four basis evaluations to every sample.
constexpr std::uint64_t kWarpBases = 4u;

void
putDouble(std::vector<std::uint32_t>& words,
          std::size_t at,
          double value)
{
    std::uint64_t bits;
    std::memcpy(&bits, &value, sizeof(bits));
    words[at] = (std::uint32_t)bits;
    words[at + 1] = (std::uint32_t)(bits >> 32);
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

// The noise samples particleNoiseField() takes per point; 0 when the field is 0 everywhere.
std::uint32_t
sampleCount(const ParticleNoiseFieldParams& field)
{
    if (field.field == eParticleNoiseFieldVector) {
        return field.planar ? 2u : 3u;
    }
    if (!(particleNoiseFieldNormaliser(field) > 0.)) {
        return 0u;
    }
    if (field.planar) {
        return 4u;
    }

    return field.field == eParticleNoiseFieldGradient ? 6u : 18u;
}

#endif // NATRON_HAVE_GPU

} // anonymous namespace

#ifndef NATRON_HAVE_GPU

ParticleGpuStatusEnum
ParticleNoise::recordGpu(ParticleGpuState&,
                         gpu::GpuRecordContext&,
                         const ParticleForceCommonParams&,
                         const ParticleNoiseParams&,
                         std::string* error)
{
    setGpuError(error, "built without the GPU backend");

    return eParticleGpuFailed;
}

#else // NATRON_HAVE_GPU

ParticleGpuStatusEnum
ParticleNoise::recordGpu(ParticleGpuState& state,
                         gpu::GpuRecordContext& context,
                         const ParticleForceCommonParams& common,
                         const ParticleNoiseParams& params,
                         std::string* error)
{
    if (!common.enable) {
        return eParticleGpuDone;
    }
    std::string unsupported;
    if (!gpuSupports(params, &unsupported)) {
        setGpuError(error, unsupported);

        return eParticleGpuFailed;
    }
    const int colP = state.column(GeoDetail::kPositionName);
    const int colV = state.column(kGeoParticleAttrVelocity);
    const int colForce = state.column(kGeoParticleAttrForce);
    const int colMass = state.column(kGeoParticleAttrMass);
    if (colP < 0 || colV < 0 || colForce < 0 || state.originColumn() < 0) {
        setGpuError(error, "the particles on the GPU lack P, v or force");

        return eParticleGpuFailed;
    }

    ParticleGpuSelection selection;
    selection.group = common.group;
    ParticleGpuSelectionBuffers selected;
    const ParticleGpuStatusEnum selectedStatus = ParticleGpu::recordSelection(state, context, selection, common.scaleAttribute, &selected, error);
    if (selectedStatus != eParticleGpuDone) {
        return selectedStatus;
    }

    const ParticleNoiseFieldParams field = fieldParams(params);
    std::vector<std::uint32_t> constants(eConstWords, 0u);
    for (std::size_t c = 0; c < 3; ++c) {
        putDouble(constants, eConstFrequency + 2 * c, field.frequency[c]);
        putDouble(constants, eConstOffset + 2 * c, field.offset[c]);
    }
    putDouble(constants, eConstStep, kGeoAttribNoiseCurlStep);
    putDouble(constants, eConstTwoSteps, 2. * kGeoAttribNoiseCurlStep);
    putDouble(constants, eConstNormaliser, particleNoiseFieldNormaliser(field));
    putDouble(constants, eConstAmplitude, params.planar ? params.pixelAmplitude : params.amplitude);
    putDouble(constants, eConstBlend, params.blend);

    NoiseFieldGpuBlock block;
    block.noise = field.noise;
    block.options = (colMass >= 0 ? kHasMass : 0u) | selected.scaleOptions | (params.mode == eParticleNoiseModeVelocity ? kVelocity : 0u);
    block.colP = (std::uint32_t)colP;
    block.colV = (std::uint32_t)colV;
    block.colForce = (std::uint32_t)colForce;
    block.colMass = (std::uint32_t)std::max(colMass, 0);
    block.colScale = selected.colScale;
    block.colOrigin = (std::uint32_t)state.originColumn();
    block.tokens = selected.tokens;
    block.samples = sampleCount(field);
    block.axes = field.planar ? 2u : 3u;
    block.field = (std::uint32_t)field.field;
    block.w = field.w;

    gpu::GpuBuffer* constantBuffer = nullptr;
    gpu::GpuStatus st = uploadWords(context, constants, constantBuffer);
    if (st && !constantBuffer) {
        setGpuError(error, "the GPU has no room for the noise's parameters");

        return eParticleGpuFailed;
    }
    for (std::size_t i = 0; st && i < state.chunkCount(); ++i) {
        const ParticleGpuChunk chunk = state.chunk(i);
        NoiseFieldGpuBlock chunkBlock = block;
        chunkBlock.bound = chunk.bound;
        chunkBlock.stride = chunk.capacity;
        std::uint32_t words[sizeof(NoiseFieldGpuBlock) / sizeof(std::uint32_t)];
        std::memcpy(words, &chunkBlock, sizeof(chunkBlock));
        gpu::GpuBuffer* blockBuffer = nullptr;
        st = uploadWords(context, std::span<const std::uint32_t>(words, std::size(words)), blockBuffer);
        if (st && !blockBuffer) {
            setGpuError(error, "the GPU has no room for the noise's parameters");

            return eParticleGpuFailed;
        }
        const gpu::GpuBuffer* const buffers[] = { chunk.data, chunk.meta, selected.program, selected.staticDoubles, constantBuffer, blockBuffer };
        for (std::size_t first = 0; st && first < chunk.bound; first += kBand) {
            const std::uint32_t pushed = (std::uint32_t)first;
            const std::uint32_t threads = (std::uint32_t)std::min<std::size_t>(kBand, chunk.bound - first);
            st = context.dispatch(gpu::GpuKernelId::particlenoise_field, std::span<const gpu::GpuBuffer* const>(buffers), std::as_bytes(std::span(&pushed, 1)), { threads, 1u, 1u });
        }
    }
    if (st) {
        context.computeBarrier();
        const std::uint64_t octaves = field.noise.fractal == NoiseCore::kNoiseFractalNone ? 1u : (std::uint64_t)field.noise.octaves;
        const std::uint64_t bases = octaves + (field.noise.warpType == NoiseCore::kNoiseWarpNone ? 0u : kWarpBases);
        const std::uint64_t perParticle = (kCurlWork * block.samples + kCurlSamples - 1u) / kCurlSamples * bases;
        st = context.chargeWork(std::uint64_t(state.liveBound()) * (perParticle + selected.tokens));
    }
    if (!st) {
        setGpuError(error, std::string("the GPU noise could not be recorded") + (st.message.empty() ? std::string() : ": " + st.message));

        return st.aborted ? eParticleGpuAborted : eParticleGpuFailed;
    }

    return eParticleGpuDone;
} // ParticleNoise::recordGpu

#endif // NATRON_HAVE_GPU

bool
ParticleNoise::gpuFormRuns(double time,
                           ViewSpec view,
                           std::string* reason) const
{
    if (!readCommonParams(time, view).enable) {
        return true;
    }

    return commonGpuFormRuns(time, view, reason) && gpuSupports(readParams(time, view), reason);
}

ParticleGpuStatusEnum
ParticleNoise::recordGpuForm(ParticleGpuState& state,
                             gpu::GpuRecordContext& context,
                             double time,
                             ViewSpec view,
                             bool /*byPassCache*/,
                             std::string* error) const
{
    return recordGpu(state, context, readCommonParams(time, view), readParams(time, view), error);
}

ParticleNoise::ParticleNoise(NodePtr node)
    : ParticleForceNode(node)
{
}

ParticleNoise::~ParticleNoise()
{
}

const NodeSpec*
ParticleNoise::nodeSpec() const
{
    return staticNodeSpec<kNodeSpec>();
}

void
ParticleNoise::initializeKnobs()
{
    using namespace GeoAttribOps;

    static const Option kModes[] = {
        { "force", "Force", "Adds Amplitude times the field to the particles' force: they speed up along it, heavier ones "
                            "more slowly, and keep their momentum." },
        { "velocity", "Velocity", "Moves the particles' velocity toward Amplitude times the field by Blend each substep: "
                                  "they follow the field closely whatever their mass." },
    };
    static const Option kFields[] = {
        { "curl", "Curl", "The curl of three noise channels: a field without sources or sinks, so the particles swirl "
                          "without bunching up or thinning out. In a 2D solver it is the curl of one channel in the plane." },
        { "vector", "Vector", "Three independent noise channels, one per axis: the particles drift in a random direction "
                              "that changes from place to place." },
        { "gradient", "Gradient", "The gradient of one noise channel: the particles head toward higher noise values and "
                                  "gather on its peaks." },
    };
    static const Option kTypes[] = {
        { "perlin", "Perlin", "Gradient noise on a square lattice." },
        { "simplex", "Simplex", "Gradient noise on a simplex lattice (OpenSimplex2S): fewer axis-aligned artefacts than "
                                "Perlin, at about twice the cost." },
        { "value", "Value", "Random values at the lattice points, smoothly interpolated." },
        { "cellular", "Cellular", "Voronoi noise: distances to jittered feature points, or the value of the nearest one. "
                                  "See Metric and Output." },
        { "white", "White", "A random value per cell, without interpolation." },
        { "cubic", "Cubic", "Random values at the lattice points through a Catmull-Rom spline: smoother than Value." },
    };
    static const Option kFractals[] = {
        { "none", "None", "A single octave." },
        { "fbm", "fBm", "Fractional Brownian motion: octaves of rising frequency and falling amplitude, summed." },
        { "turbulence", "Turbulence", "fBm over the absolute value of each octave (billow)." },
        { "ridged", "Ridged", "Ridged multifractal: sharp ridges where each octave crosses zero." },
        { "hybrid", "Hybrid", "Hybrid multifractal: higher octaves add detail only where the lower ones are high." },
    };
    static const Option kMetrics[] = {
        { "euclidean", "Euclidean", "Straight-line distance." },
        { "manhattan", "Manhattan", "Sum of the distances along each axis." },
        { "chebyshev", "Chebyshev", "Largest distance along any axis." },
        { "natural", "Natural", "Manhattan distance plus squared Euclidean distance." },
    };
    static const Option kOutputs[] = {
        { "f1", "F1", "Distance to the nearest feature point." },
        { "f2", "F2", "Distance to the second nearest feature point." },
        { "f2MinusF1", "F2 - F1", "Difference of the two: dark along the cell edges." },
        { "cellValue", "Cell Value", "A random value per cell: flat Voronoi cells." },
        { "distanceToEdge", "Distance to Edge", "Distance to the nearest cell edge: exact for Euclidean, (F2 - F1) / 2 "
                                                "for Manhattan and Chebyshev." },
        { "smoothF1", "Smooth F1", "F1 with a smooth minimum over the feature points, of width Smoothness." },
        { "ranked", "F[Rank 1]", "Distance to the feature point of rank Rank 1, 0 being the nearest." },
        { "rankedAdd", "F[Rank 0] + F[Rank 1]", "Sum of the distances of ranks Rank 0 and Rank 1." },
        { "rankedSub", "F[Rank 1] - F[Rank 0]", "Difference of the distances of ranks Rank 1 and Rank 0." },
        { "rankedMul", "F[Rank 0] * F[Rank 1]", "Product of the distances of ranks Rank 0 and Rank 1." },
        { "rankedDiv", "F[Rank 0] / F[Rank 1]", "Ratio of the distances of ranks Rank 0 and Rank 1." },
    };
    static const Option kWarps[] = {
        { "none", "None", "No domain warp." },
        { "perlin", "Perlin", "Displace the sample point by Perlin noise." },
        { "simplex", "Simplex", "Displace the sample point by simplex noise." },
    };

    KnobPagePtr page = createKnob<KnobPage>(tr("Controls").toStdString());

    addCommonKnobs(page, tr("the noise"));

    const ParticleNoiseParams defaults;
    _mode = geoOpsAddChoiceKnob(this, page, tr("Mode"), kParticleNoiseParamMode,
                                tr("How the field moves the particles."), choiceOptions(kModes), (int)defaults.mode);
    _blend = geoOpsAddDoubleKnob(this, page, tr("Blend"), kParticleNoiseParamBlend,
                                 tr("In Velocity mode, how far the velocity moves toward the field each substep: 1 sets "
                                    "it to the field, 0 leaves it. Multiplied by Scale Attribute and clamped to 0 to 1. "
                                    "The result depends on the number of substeps."),
                                 1, defaults.blend, 0., 1.);
    _field = geoOpsAddChoiceKnob(this, page, tr("Field"), kParticleNoiseParamField,
                                 tr("How the noise is read as a direction. Curl and Gradient are divided by the largest "
                                    "Frequency, of x and y only in a 2D solver, so Amplitude means the same for every "
                                    "Field."),
                                 choiceOptions(kFields), (int)defaults.field);
    _amplitude = geoOpsAddDoubleKnob(this, page, tr("Amplitude"), kParticleNoiseParamAmplitude,
                                     tr("Multiplies the field in a solver whose Space is 3D: a force in Force mode, a "
                                        "velocity in scene units per second in Velocity mode."),
                                     1, defaults.amplitude, 0., 10.);
    _pixelAmplitude = geoOpsAddDoubleKnob(this, page, tr("Pixel Amplitude"), kParticleNoiseParamPixelAmplitude,
                                          tr("Multiplies the field in a solver whose Space is 2D: a force in Force mode, a "
                                             "velocity in pixels per second in Velocity mode."),
                                          1, defaults.pixelAmplitude, 0., 100000.);
    KnobDoublePtr frequency = geoOpsAddDoubleKnob(this, page, tr("Frequency"), kParticleNoiseParamFrequency,
                                                  tr("Noise cells per scene unit along each axis, in a solver whose Space "
                                                     "is 3D. Higher values give smaller, faster-changing features. A "
                                                     "negative value mirrors the pattern."),
                                                  3, 1., 0., 10.);
    for (int d = 0; d < 3; ++d) {
        frequency->setDefaultValue(defaults.frequency[(std::size_t)d], d);
    }
    _frequency = frequency;
    KnobDoublePtr pixelFrequency = geoOpsAddDoubleKnob(this, page, tr("Pixel Frequency"), kParticleNoiseParamPixelFrequency,
                                                       tr("Noise cells per pixel along each axis, in a solver whose Space is "
                                                          "2D. Higher values give smaller, faster-changing features. A "
                                                          "negative value mirrors the pattern."),
                                                       3, 0.01, 0., 0.1);
    for (int d = 0; d < 3; ++d) {
        pixelFrequency->setDefaultValue(defaults.pixelFrequency[(std::size_t)d], d);
    }
    _pixelFrequency = pixelFrequency;
    _offset = geoOpsAddDoubleKnob(this, page, tr("Offset"), kParticleNoiseParamOffset,
                                  tr("Moves the field, in noise cells, to pick another part of it."),
                                  3, 0., -10., 10.);
    _animationSpeed = geoOpsAddDoubleKnob(this, page, tr("Animation Speed"), kParticleNoiseParamAnimationSpeed,
                                          tr("How fast the field changes over time, in noise cells per second. The field "
                                             "is sampled at each substep's time, so it changes smoothly between frames. 0 "
                                             "freezes it."),
                                          1, defaults.animationSpeed, 0., 5.);

    _type = geoOpsAddChoiceKnob(this, page, tr("Type"), kParticleNoiseParamType,
                                tr("The basis noise. Curl and Gradient differentiate it, so smooth bases (Perlin, "
                                   "Simplex, Value, Cubic) give smooth fields; White and Cellular give spikes or zeros "
                                   "at their cell edges."),
                                choiceOptions(kTypes, (std::size_t)NoiseCore::kNoiseTypeCubic), defaults.type);
    _fractal = geoOpsAddChoiceKnob(this, page, tr("Fractal"), kParticleNoiseParamFractal,
                                   tr("How octaves of the basis noise are combined."), choiceOptions(kFractals), defaults.fractal);
    _octaves = geoOpsAddIntKnob(this, page, tr("Octaves"), kParticleNoiseParamOctaves,
                                tr("Number of octaves the fractal sums, at most 16."),
                                defaults.octaves, 1, NoiseCore::kNoiseMaxOctaves, NoiseCore::kNoiseMaxOctaves);
    _lacunarity = geoOpsAddDoubleKnob(this, page, tr("Lacunarity"), kParticleNoiseParamLacunarity,
                                      tr("Frequency ratio between one octave and the next."),
                                      1, defaults.lacunarity, 1., 4.);
    _gain = geoOpsAddDoubleKnob(this, page, tr("Gain"), kParticleNoiseParamGain,
                                tr("Amplitude ratio between one octave and the next."),
                                1, defaults.gain, 0., 1.);
    _weightedStrength = geoOpsAddDoubleKnob(this, page, tr("Weighted Strength"), kParticleNoiseParamWeightedStrength,
                                            tr("fBm, Turbulence and Ridged: how much a low value of one octave damps the "
                                               "next, from 0 to 1."),
                                            1, defaults.weightedStrength, 0., 1.);

    _metric = geoOpsAddChoiceKnob(this, page, tr("Metric"), kParticleNoiseParamMetric,
                                  tr("Cellular only: the distance between a point and a feature point."),
                                  choiceOptions(kMetrics, (std::size_t)NoiseCore::kNoiseMetricNatural), defaults.metric);
    _output = geoOpsAddChoiceKnob(this, page, tr("Output"), kParticleNoiseParamOutput,
                                  tr("Cellular only: what the noise value is made of."),
                                  choiceOptions(kOutputs, (std::size_t)NoiseCore::kNoiseCellularRanked), defaults.output);
    _rank0 = geoOpsAddIntKnob(this, page, tr("Rank 0"), kParticleNoiseParamRank0,
                              tr("Ranked cellular outputs only: the rank of the first feature distance, 0 being the "
                                 "nearest. The lower of Rank 0 and Rank 1 is always read as Rank 0."),
                              defaults.rank0, 0, NoiseCore::kNoiseMaxRank, NoiseCore::kNoiseMaxRank);
    _rank1 = geoOpsAddIntKnob(this, page, tr("Rank 1"), kParticleNoiseParamRank1,
                              tr("Ranked cellular outputs only: the rank of the second feature distance, 0 being the "
                                 "nearest. The higher of Rank 0 and Rank 1 is always read as Rank 1."),
                              defaults.rank1, 0, NoiseCore::kNoiseMaxRank, NoiseCore::kNoiseMaxRank);
    _jitter = geoOpsAddDoubleKnob(this, page, tr("Jitter"), kParticleNoiseParamJitter,
                                  tr("Cellular only: how far feature points stray from their cell centres, from 0 (a "
                                     "regular grid) to 1."),
                                  1, defaults.jitter, 0., 1.);
    _smoothness = geoOpsAddDoubleKnob(this, page, tr("Smoothness"), kParticleNoiseParamSmoothness,
                                      tr("Cellular Smooth F1 only: width of the smooth minimum, in noise cells."),
                                      1, defaults.smoothness, 0., 1.);

    _warpType = geoOpsAddChoiceKnob(this, page, tr("Warp Type"), kParticleNoiseParamWarpType,
                                    tr("Domain warp: displace each sample point by another noise field first."),
                                    choiceOptions(kWarps), defaults.warpType);
    _warpAmount = geoOpsAddDoubleKnob(this, page, tr("Warp Amount"), kParticleNoiseParamWarpAmount,
                                      tr("Largest displacement of the warp, in noise cells."),
                                      1, defaults.warpAmount, 0., 2.);
    _warpFrequency = geoOpsAddDoubleKnob(this, page, tr("Warp Frequency"), kParticleNoiseParamWarpFrequency,
                                         tr("Frequency of the warp field relative to the noise."),
                                         1, defaults.warpFrequency, 0., 4.);

    _seed = geoOpsAddIntKnob(this, page, tr("Seed"), kParticleNoiseParamSeed,
                             tr("Random seed: each value gives a different field of the same character."),
                             defaults.seed, 0, 2147483647, 100);

    updateVisibility();
}

void
ParticleNoise::updateVisibility()
{
    const KnobChoicePtr mode = _mode.lock();
    const KnobChoicePtr type = _type.lock();
    const KnobChoicePtr fractal = _fractal.lock();
    const KnobChoicePtr output = _output.lock();
    const KnobChoicePtr warpType = _warpType.lock();
    if (!mode || !type || !fractal || !output || !warpType) {
        return;
    }
    const bool velocity = mode->getValue() == (int)eParticleNoiseModeVelocity;
    const bool cellular = type->getValue() == NoiseCore::kNoiseTypeCellular;
    const bool fractalOn = fractal->getValue() != NoiseCore::kNoiseFractalNone;
    const bool ranked = cellular && isRankedOutput(output->getValue());
    const bool smooth = cellular && (output->getValue() == NoiseCore::kNoiseCellularSmoothF1);
    const bool warp = warpType->getValue() != NoiseCore::kNoiseWarpNone;

    const auto show = [](const KnobIPtr& knob, bool visible) {
        if (knob) {
            knob->setSecret(!visible);
        }
    };
    show(_blend.lock(), velocity);
    show(_octaves.lock(), fractalOn);
    show(_lacunarity.lock(), fractalOn);
    show(_gain.lock(), fractalOn);
    show(_weightedStrength.lock(), fractalOn && fractal->getValue() != NoiseCore::kNoiseFractalHybrid);
    show(_metric.lock(), cellular);
    show(output, cellular);
    show(_rank0.lock(), ranked);
    show(_rank1.lock(), ranked);
    show(_jitter.lock(), cellular);
    show(_smoothness.lock(), smooth);
    show(_warpAmount.lock(), warp);
    show(_warpFrequency.lock(), warp);
}

void
ParticleNoise::onKnobsLoaded()
{
    updateVisibility();
}

bool
ParticleNoise::knobChanged(KnobI* k,
                           ValueChangedReasonEnum /*reason*/,
                           ViewSpec /*view*/,
                           double /*time*/,
                           bool /*originatedFromMainThread*/)
{
    for (const KnobChoicePtr& knob : { _mode.lock(), _type.lock(), _fractal.lock(), _output.lock(), _warpType.lock() }) {
        if (knob && (k == knob.get())) {
            updateVisibility();

            return true;
        }
    }

    return false;
}

ParticleNoiseParams
ParticleNoise::readParams(double time,
                          ViewSpec view) const
{
    using GeoAttribOps::valueAt;

    ParticleNoiseParams p;
    const int mode = valueAt<KnobChoice, int>(_mode, (int)p.mode, time, view);
    p.mode = mode == (int)eParticleNoiseModeVelocity ? eParticleNoiseModeVelocity : eParticleNoiseModeForce;
    p.blend = valueAt<KnobDouble, double>(_blend, p.blend, time, view);
    const int field = valueAt<KnobChoice, int>(_field, (int)p.field, time, view);
    p.field = field == (int)eParticleNoiseFieldVector ? eParticleNoiseFieldVector
        : field == (int)eParticleNoiseFieldGradient   ? eParticleNoiseFieldGradient
                                                      : eParticleNoiseFieldCurl;
    p.amplitude = valueAt<KnobDouble, double>(_amplitude, p.amplitude, time, view);
    p.pixelAmplitude = valueAt<KnobDouble, double>(_pixelAmplitude, p.pixelAmplitude, time, view);
    for (int d = 0; d < 3; ++d) {
        const std::size_t k = (std::size_t)d;
        p.frequency[k] = valueAt<KnobDouble, double>(_frequency, p.frequency[k], time, view, d);
        p.pixelFrequency[k] = valueAt<KnobDouble, double>(_pixelFrequency, p.pixelFrequency[k], time, view, d);
        p.offset[k] = valueAt<KnobDouble, double>(_offset, p.offset[k], time, view, d);
    }
    p.animationSpeed = valueAt<KnobDouble, double>(_animationSpeed, p.animationSpeed, time, view);
    p.type = valueAt<KnobChoice, int>(_type, p.type, time, view);
    p.fractal = valueAt<KnobChoice, int>(_fractal, p.fractal, time, view);
    p.octaves = valueAt<KnobInt, int>(_octaves, p.octaves, time, view);
    p.lacunarity = valueAt<KnobDouble, double>(_lacunarity, p.lacunarity, time, view);
    p.gain = valueAt<KnobDouble, double>(_gain, p.gain, time, view);
    p.weightedStrength = valueAt<KnobDouble, double>(_weightedStrength, p.weightedStrength, time, view);
    p.metric = valueAt<KnobChoice, int>(_metric, p.metric, time, view);
    p.output = valueAt<KnobChoice, int>(_output, p.output, time, view);
    p.rank0 = valueAt<KnobInt, int>(_rank0, p.rank0, time, view);
    p.rank1 = valueAt<KnobInt, int>(_rank1, p.rank1, time, view);
    p.jitter = valueAt<KnobDouble, double>(_jitter, p.jitter, time, view);
    p.smoothness = valueAt<KnobDouble, double>(_smoothness, p.smoothness, time, view);
    p.warpType = valueAt<KnobChoice, int>(_warpType, p.warpType, time, view);
    p.warpAmount = valueAt<KnobDouble, double>(_warpAmount, p.warpAmount, time, view);
    p.warpFrequency = valueAt<KnobDouble, double>(_warpFrequency, p.warpFrequency, time, view);
    p.seed = valueAt<KnobInt, int>(_seed, p.seed, time, view);
    // Inside a solver body the time is the substep's own, fractional time.
    const double fps = framesPerSecond();
    p.time = fps > 0. ? time / fps : time;
    p.planar = solverPlanar();

    return p;
}

StatusEnum
ParticleNoise::renderGeometry(const GeoRenderActionArgs& args,
                              GeoDetailConstPtr* outputDetail,
                              std::string* errorMessage)
{
    const ParticleForceCommonParams common = readCommonParams(args.time, args.view);
    const ParticleNoiseParams p = readParams(args.time, args.view);

    return renderForce(args, [&](GeoDetailBuilder& builder, ParticleForceResult* result, std::string* error) { return apply(builder, common, p, result, error); }, outputDetail, errorMessage);
}

NATRON_NAMESPACE_EXIT
