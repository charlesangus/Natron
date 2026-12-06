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

#include "ParticleCurlNoise.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <span>
#include <vector>

#include <QtCore/QString>

#include "Engine/AppManager.h"
#include "Engine/Geo/GeoParticles.h"
#include "Engine/GeoDetail.h"
#include "Engine/KnobTypes.h"
#include "Engine/Nodes/Generator/NoiseCore.h"
#include "Engine/Nodes/Geometry/GeoAttribNoise.h"
#include "Engine/Nodes/Geometry/GeoAttribOpsCommon.h"

#ifdef NATRON_HAVE_GPU
#include "Engine/Gpu/GpuBuffer.h"
#include "Engine/Gpu/GpuKernelRegistry.h"
#include "Engine/Gpu/GpuRecord.h"
#endif

NATRON_NAMESPACE_ENTER

namespace {
// Where the field is sampled before it is applied; removed before the node returns.
const char kFieldAttribute[] = "__particleCurlNoiseField";
} // anonymous namespace

bool
ParticleCurlNoise::apply(GeoDetailBuilder& builder,
                         const ParticleForceCommonParams& common,
                         const ParticleCurlNoiseParams& params,
                         ParticleForceResult* result,
                         std::string* error)
{
    if (!common.enable) {
        return true;
    }
    if (!ParticleForceCommon::preparePoints(builder, error)) {
        return false;
    }
    if (builder.detail().findAttribute(eGeoAttribClassPoint, kFieldAttribute)) {
        builder.removeAttribute(eGeoAttribClassPoint, kFieldAttribute);
    }

    GeoAttribNoiseParams noise;
    noise.group = common.group;
    noise.attributeClass = eGeoAttribClassPoint;
    noise.attributes = kFieldAttribute;
    noise.size = 3;
    noise.noiseType = eGeoAttribNoiseCurl;
    noise.operation = eGeoAttribNoiseSet;
    noise.amplitude = 1.;
    noise.frequency = params.planar ? params.pixelFrequency : params.frequency;
    const double amplitude = params.planar ? params.pixelAmplitude : params.amplitude;
    noise.offset = params.offset;
    noise.animationSpeed = params.animationSpeed;
    noise.time = params.time;
    noise.fractal = eGeoAttribNoiseFractalFBm;
    noise.octaves = params.octaves;
    noise.lacunarity = params.lacunarity;
    noise.roughness = params.roughness;
    noise.seed = params.seed;
    if (!geoAttribNoise(builder, noise, error)) {
        return false;
    }

    const GeoAttribute* field = builder.detail().findAttribute(eGeoAttribClassPoint, kFieldAttribute);
    bool ok = true;
    if (field) {
        const bool force = params.mode == eParticleCurlNoiseModeForce;
        if (force) {
            ok = particleForceApply(builder, common, eParticleForceWritesForce, [&](const ParticleForcePoint& point, float* out) {
                const double k = point.scale * amplitude;
                for (int c = 0; c < 3; ++c) {
                    out[c] += (float)(k * (double)field->get<float>((std::size_t)point.offset, c));
                } }, result, error);
        } else {
            ok = particleForceApply(builder, common, eParticleForceWritesVelocity, [&](const ParticleForcePoint& point, float* v) {
                const double w = std::clamp(point.scale * params.blend, 0., 1.);
                for (int c = 0; c < 3; ++c) {
                    const double target = amplitude * (double)field->get<float>((std::size_t)point.offset, c);
                    v[c] = (float)((double)v[c] + (target - (double)v[c]) * w);
                } }, result, error);
        }
    }
    builder.removeAttribute(eGeoAttribClassPoint, kFieldAttribute);

    return ok;
} // ParticleCurlNoise::apply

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

// particlecurlnoise.slang's CurlNoiseParams.
struct CurlNoiseGpuParams {
    NoiseCore::NoiseParams noise;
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
    std::uint32_t tokens = 0;
    float w = 0.f;
};
static_assert(sizeof(CurlNoiseGpuParams) == 104);

constexpr std::uint32_t kHasMass = 1u;
constexpr std::uint32_t kVelocity = 16u;

// particlecurlnoise.slang's kConst* word indices.
enum {
    eConstFrequency = 0,
    eConstOffset = 6,
    eConstStep = 12,
    eConstTwoSteps = 14,
    eConstAmplitude = 16,
    eConstBlend = 18,
    eConstWords = 20,
};

// GeoAttribNoise's finite-difference step of the curl.
constexpr double kCurlStep = 0.01;

constexpr std::size_t kUpdateBytes = 65536u;
// The most threads one dispatch of a 64-wide kernel reaches with 65535 workgroups.
constexpr std::size_t kBand = 65535u * 64u;
// The charge per particle: eighteen fractal noise samples.
constexpr std::uint64_t kCurlWork = 64u;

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

#endif // NATRON_HAVE_GPU

} // anonymous namespace

#ifndef NATRON_HAVE_GPU

ParticleGpuStatusEnum
ParticleCurlNoise::recordGpu(ParticleGpuState&,
                             gpu::GpuRecordContext&,
                             const ParticleForceCommonParams&,
                             const ParticleCurlNoiseParams&,
                             std::string* error)
{
    setGpuError(error, "built without the GPU backend");

    return eParticleGpuFailed;
}

#else // NATRON_HAVE_GPU

ParticleGpuStatusEnum
ParticleCurlNoise::recordGpu(ParticleGpuState& state,
                             gpu::GpuRecordContext& context,
                             const ParticleForceCommonParams& common,
                             const ParticleCurlNoiseParams& params,
                             std::string* error)
{
    if (!common.enable) {
        return eParticleGpuDone;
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

    const std::array<double, 3>& frequency = params.planar ? params.pixelFrequency : params.frequency;
    std::vector<std::uint32_t> constants(eConstWords, 0u);
    for (std::size_t c = 0; c < 3; ++c) {
        putDouble(constants, eConstFrequency + 2 * c, frequency[c]);
        putDouble(constants, eConstOffset + 2 * c, params.offset[c]);
    }
    putDouble(constants, eConstStep, kCurlStep);
    putDouble(constants, eConstTwoSteps, 2. * kCurlStep);
    putDouble(constants, eConstAmplitude, params.planar ? params.pixelAmplitude : params.amplitude);
    putDouble(constants, eConstBlend, params.blend);

    CurlNoiseGpuParams p;
    p.noise = NoiseCore::defaultNoiseParams();
    p.noise.type = NoiseCore::kNoiseTypePerlin;
    p.noise.fractal = NoiseCore::kNoiseFractalFBm;
    p.noise.octaves = std::clamp(params.octaves, 1, NoiseCore::kNoiseMaxOctaves);
    p.noise.lacunarity = (float)params.lacunarity;
    p.noise.gain = (float)params.roughness;
    p.noise.seed = (std::uint32_t)params.seed;
    p.options = (colMass >= 0 ? kHasMass : 0u) | selected.scaleOptions | (params.mode == eParticleCurlNoiseModeVelocity ? kVelocity : 0u);
    p.colP = (std::uint32_t)colP;
    p.colV = (std::uint32_t)colV;
    p.colForce = (std::uint32_t)colForce;
    p.colMass = (std::uint32_t)std::max(colMass, 0);
    p.colScale = selected.colScale;
    p.colOrigin = (std::uint32_t)state.originColumn();
    p.tokens = selected.tokens;
    p.w = (float)(params.time * params.animationSpeed);

    gpu::GpuBuffer* constantBuffer = nullptr;
    gpu::GpuStatus st = uploadWords(context, constants, constantBuffer);
    if (st && !constantBuffer) {
        setGpuError(error, "the GPU has no room for the curl noise's parameters");

        return eParticleGpuFailed;
    }
    for (std::size_t i = 0; st && i < state.chunkCount(); ++i) {
        const ParticleGpuChunk chunk = state.chunk(i);
        const gpu::GpuBuffer* const buffers[] = { chunk.data, chunk.meta, selected.program, selected.staticDoubles, constantBuffer };
        CurlNoiseGpuParams cp = p;
        cp.bound = chunk.bound;
        cp.stride = chunk.capacity;
        for (std::size_t first = 0; st && first < chunk.bound; first += kBand) {
            cp.first = (std::uint32_t)first;
            const std::uint32_t threads = (std::uint32_t)std::min<std::size_t>(kBand, chunk.bound - first);
            st = context.dispatch(gpu::GpuKernelId::particlecurlnoise_curl, std::span<const gpu::GpuBuffer* const>(buffers), std::as_bytes(std::span(&cp, 1)), { threads, 1u, 1u });
        }
    }
    if (st) {
        context.computeBarrier();
        st = context.chargeWork(std::uint64_t(state.liveBound()) * (kCurlWork * (std::uint64_t)p.noise.octaves + selected.tokens));
    }
    if (!st) {
        setGpuError(error, std::string("the GPU curl noise could not be recorded") + (st.message.empty() ? std::string() : ": " + st.message));

        return st.aborted ? eParticleGpuAborted : eParticleGpuFailed;
    }

    return eParticleGpuDone;
} // ParticleCurlNoise::recordGpu

#endif // NATRON_HAVE_GPU

bool
ParticleCurlNoise::gpuFormRuns(double time,
                               ViewSpec view,
                               std::string* reason) const
{
    return commonGpuFormRuns(time, view, reason);
}

ParticleGpuStatusEnum
ParticleCurlNoise::recordGpuForm(ParticleGpuState& state,
                                 gpu::GpuRecordContext& context,
                                 double time,
                                 ViewSpec view,
                                 bool /*byPassCache*/,
                                 std::string* error) const
{
    return recordGpu(state, context, readCommonParams(time, view), readParams(time, view), error);
}

ParticleCurlNoise::ParticleCurlNoise(NodePtr node)
    : ParticleForceNode(node)
{
}

ParticleCurlNoise::~ParticleCurlNoise()
{
}

const NodeSpec*
ParticleCurlNoise::nodeSpec() const
{
    return staticNodeSpec<kNodeSpec>();
}

void
ParticleCurlNoise::initializeKnobs()
{
    using namespace GeoAttribOps;

    KnobPagePtr page = createKnob<KnobPage>(tr("Controls").toStdString());

    addCommonKnobs(page, tr("the noise"));

    const ParticleCurlNoiseParams defaults;
    {
        std::vector<ChoiceOption> options;
        options.push_back(ChoiceOption("force", tr("Force").toStdString(),
                                       tr("Adds Amplitude times the field to the particles' force: they speed up along it, "
                                          "heavier ones more slowly, and keep their momentum.")
                                           .toStdString()));
        options.push_back(ChoiceOption("velocity", tr("Velocity").toStdString(),
                                       tr("Moves the particles' velocity toward Amplitude times the field by Blend each "
                                          "substep: they follow the field closely whatever their mass.")
                                           .toStdString()));
        _mode = geoOpsAddChoiceKnob(this, page, tr("Mode"), kParticleCurlNoiseParamMode,
                                    tr("How the field moves the particles."), options, (int)defaults.mode);
    }
    _amplitude = geoOpsAddDoubleKnob(this, page, tr("Amplitude"), kParticleCurlNoiseParamAmplitude,
                                     tr("Multiplies the field in a solver whose Space is 3D: a force in Force mode, a "
                                        "velocity in scene units per second in Velocity mode. The field's own strength "
                                        "grows with Frequency."),
                                     1, defaults.amplitude, 0., 10.);
    _pixelAmplitude = geoOpsAddDoubleKnob(this, page, tr("Pixel Amplitude"), kParticleCurlNoiseParamPixelAmplitude,
                                          tr("Multiplies the field in a solver whose Space is 2D: a force in Force mode, a "
                                             "velocity in pixels per second in Velocity mode. The field's own strength "
                                             "grows with Pixel Frequency."),
                                          1, defaults.pixelAmplitude, 0., 100000.);
    _blend = geoOpsAddDoubleKnob(this, page, tr("Blend"), kParticleCurlNoiseParamBlend,
                                 tr("In Velocity mode, how far the velocity moves toward the field each substep: 1 sets "
                                    "it to the field, 0 leaves it. Multiplied by Scale Attribute and clamped to 0 to 1. "
                                    "The result depends on the number of substeps."),
                                 1, defaults.blend, 0., 1.);
    KnobDoublePtr frequency = geoOpsAddDoubleKnob(this, page, tr("Frequency"), kParticleCurlNoiseParamFrequency,
                                                  tr("How many eddies per scene unit along each axis, in a solver whose "
                                                     "Space is 3D. Higher values give smaller, faster-changing swirls."),
                                                  3, 1., 0., 10.);
    for (int d = 0; d < 3; ++d) {
        frequency->setDefaultValue(defaults.frequency[(std::size_t)d], d);
    }
    _frequency = frequency;
    KnobDoublePtr pixelFrequency = geoOpsAddDoubleKnob(this, page, tr("Pixel Frequency"), kParticleCurlNoiseParamPixelFrequency,
                                                       tr("How many eddies per pixel along each axis, in a solver whose Space "
                                                          "is 2D. Higher values give smaller, faster-changing swirls."),
                                                       3, 0.01, 0., 0.1);
    for (int d = 0; d < 3; ++d) {
        pixelFrequency->setDefaultValue(defaults.pixelFrequency[(std::size_t)d], d);
    }
    _pixelFrequency = pixelFrequency;
    _offset = geoOpsAddDoubleKnob(this, page, tr("Offset"), kParticleCurlNoiseParamOffset,
                                  tr("Moves the field, in noise units, to pick another part of it."),
                                  3, 0., -10., 10.);
    _animationSpeed = geoOpsAddDoubleKnob(this, page, tr("Animation Speed"), kParticleCurlNoiseParamAnimationSpeed,
                                          tr("How fast the field changes over time, in noise units per second. The field is "
                                             "sampled at each substep's time, so it changes smoothly between frames. 0 "
                                             "freezes it."),
                                          1, defaults.animationSpeed, 0., 5.);
    _octaves = geoOpsAddIntKnob(this, page, tr("Octaves"), kParticleCurlNoiseParamOctaves,
                                tr("How many layers of finer noise are added to the field. 1 gives the smoothest field."),
                                defaults.octaves, 1, 8, 8);
    _lacunarity = geoOpsAddDoubleKnob(this, page, tr("Lacunarity"), kParticleCurlNoiseParamLacunarity,
                                      tr("How much finer each octave is than the one before."),
                                      1, defaults.lacunarity, 1., 4.);
    _roughness = geoOpsAddDoubleKnob(this, page, tr("Roughness"), kParticleCurlNoiseParamRoughness,
                                     tr("How strong each octave is against the one before: higher values give a rougher "
                                        "field."),
                                     1, defaults.roughness, 0., 1.);
    _seed = geoOpsAddIntKnob(this, page, tr("Seed"), kParticleCurlNoiseParamSeed,
                             tr("Picks another field of the same character."),
                             defaults.seed, 0, 2147483647, 100);

    updateVisibility();
}

void
ParticleCurlNoise::updateVisibility()
{
    const KnobChoicePtr mode = _mode.lock();
    const KnobDoublePtr blend = _blend.lock();
    if (!mode || !blend) {
        return;
    }
    blend->setSecret(mode->getValue() != (int)eParticleCurlNoiseModeVelocity);
}

void
ParticleCurlNoise::onKnobsLoaded()
{
    updateVisibility();
}

bool
ParticleCurlNoise::knobChanged(KnobI* k,
                               ValueChangedReasonEnum /*reason*/,
                               ViewSpec /*view*/,
                               double /*time*/,
                               bool /*originatedFromMainThread*/)
{
    const KnobChoicePtr mode = _mode.lock();
    if (mode && (k == mode.get())) {
        updateVisibility();

        return true;
    }

    return false;
}

ParticleCurlNoiseParams
ParticleCurlNoise::readParams(double time,
                              ViewSpec view) const
{
    using GeoAttribOps::valueAt;

    ParticleCurlNoiseParams p;
    const int mode = valueAt<KnobChoice, int>(_mode, (int)p.mode, time, view);
    p.mode = mode == (int)eParticleCurlNoiseModeVelocity ? eParticleCurlNoiseModeVelocity : eParticleCurlNoiseModeForce;
    p.amplitude = valueAt<KnobDouble, double>(_amplitude, p.amplitude, time, view);
    p.pixelAmplitude = valueAt<KnobDouble, double>(_pixelAmplitude, p.pixelAmplitude, time, view);
    p.blend = valueAt<KnobDouble, double>(_blend, p.blend, time, view);
    for (int d = 0; d < 3; ++d) {
        const std::size_t k = (std::size_t)d;
        p.frequency[k] = valueAt<KnobDouble, double>(_frequency, p.frequency[k], time, view, d);
        p.pixelFrequency[k] = valueAt<KnobDouble, double>(_pixelFrequency, p.pixelFrequency[k], time, view, d);
        p.offset[k] = valueAt<KnobDouble, double>(_offset, p.offset[k], time, view, d);
    }
    p.animationSpeed = valueAt<KnobDouble, double>(_animationSpeed, p.animationSpeed, time, view);
    p.octaves = valueAt<KnobInt, int>(_octaves, p.octaves, time, view);
    p.lacunarity = valueAt<KnobDouble, double>(_lacunarity, p.lacunarity, time, view);
    p.roughness = valueAt<KnobDouble, double>(_roughness, p.roughness, time, view);
    p.seed = valueAt<KnobInt, int>(_seed, p.seed, time, view);
    // Inside a solver body the time is the substep's own, fractional time.
    const double fps = framesPerSecond();
    p.time = fps > 0. ? time / fps : time;
    p.planar = solverPlanar();

    return p;
}

StatusEnum
ParticleCurlNoise::renderGeometry(const GeoRenderActionArgs& args,
                                  GeoDetailConstPtr* outputDetail,
                                  std::string* errorMessage)
{
    const ParticleForceCommonParams common = readCommonParams(args.time, args.view);
    const ParticleCurlNoiseParams p = readParams(args.time, args.view);

    return renderForce(args, [&](GeoDetailBuilder& builder, ParticleForceResult* result, std::string* error) { return apply(builder, common, p, result, error); }, outputDetail, errorMessage);
}

NATRON_NAMESPACE_EXIT
