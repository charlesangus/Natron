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

#ifndef Engine_Nodes_Particles_ParticleEmitImage_h
#define Engine_Nodes_Particles_ParticleEmitImage_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <array>
#include <functional>
#include <string>

#include "Engine/EngineFwd.h"
#include "Engine/Geo/GeoImageSampler.h"
#include "Engine/Geo/GeoParticleBirth.h"
#include "Engine/GeoDetail.h"
#include "Engine/Nodes/NativeEffectBase.h"
#include "Engine/Nodes/Particles/ParticleGpuForm.h"

#define PLUGINID_NATRON_PARTICLEEMITIMAGE "ParticleEmitImage"

#define kParticleEmitImageParamEmitFrom "emitFrom"
#define kParticleEmitImageParamThreshold "threshold"
#define kParticleEmitImageParamBirthRate "birthRate"
#define kParticleEmitImageParamImpulseCount "impulseCount"
#define kParticleEmitImageParamSeed "seed"
#define kParticleEmitImageParamLife "life"
#define kParticleEmitImageParamLifeVariance "lifeVariance"
#define kParticleEmitImageParamInitialVelocity "initialVelocity"
#define kParticleEmitImageParamVelocityVariance "velocityVariance"
#define kParticleEmitImageParamVelocityLayer "velocityLayer"
#define kParticleEmitImageParamVelocityScale "velocityScale"
#define kParticleEmitImageParamWriteAlpha "writeAlpha"

NATRON_NAMESPACE_ENTER

enum ParticleEmitImageEmitFromEnum {
    eParticleEmitImageEmitFromAlpha = 0,
    eParticleEmitImageEmitFromLuminance,
};

struct ParticleEmitImageParams {
    ParticleEmitImageEmitFromEnum emitFrom = eParticleEmitImageEmitFromAlpha;
    // Pixels whose value is at or below it give no birth.
    double threshold = 0.;
    // Particles per second.
    double birthRate = 1000.;
    // Particles born at once on the first substep of every frame.
    int impulseCount = 0;
    int seed = 0;
    // Seconds.
    double life = 100.;
    double lifeVariance = 0.;
    // Canonical units per second.
    std::array<double, 3> initialVelocity { 0., 300., 0. };
    std::array<double, 3> velocityVariance { 0., 0., 0. };
    // The layer ID, empty for none.
    std::string velocityLayer;
    double velocityScale = 1.;
    bool writeAlpha = true;
};

struct ParticleEmitImageResult {
    GeoIndex born = 0;
    // Why nothing could be born, when no pixel is above the threshold.
    std::string info;
};

/**
 * @brief Appends to particles the particles born over one substep from rgba, an RGBA image
 * (channels 4), or an empty one (no pixels) when the substep gives birth to none. Births are counted as by ParticleEmit (see GeoParticleBirth) and placed at random
 * over the pixels whose alpha or luminance is above the threshold, as many as that value in
 * proportion: twice the value, twice the particles. Each particle lands anywhere in its pixel,
 * with P in canonical coordinates (x scaled by the pixel aspect ratio) and z = 0, Cd the RGB of
 * the pixel unpremultiplied (divided by its alpha where that is above 0, as is where it is 0) and,
 * with writeAlpha, Alpha its alpha. v is the initial velocity with its variance, plus, when
 * vectors is given, the first two channels of the pixel in vectors, taken as pixels per frame,
 * times fps and velocityScale; its z is 0 with step.planar. The particles already there get Cd 1 and Alpha 1
 * when this adds them, and the neutral values GeoParticleBirth gives otherwise.
 *
 * Returns false with *errorMessage set for a particle attribute of the wrong type, an image
 * that is not RGBA, an empty image when particles are to be born, vectors of another size than
 * rgba, or when aborted returns true.
 **/
bool particleEmitImageBirth(GeoDetailBuilder& particles,
                            const GeoImageSampler& rgba,
                            const GeoImageSampler* vectors,
                            const ParticleEmitImageParams& params,
                            const GeoParticleBirthStep& step,
                            double fps,
                            ParticleEmitImageResult* result,
                            std::string* errorMessage,
                            const std::function<bool()>& aborted = std::function<bool()>());

/**
 * @brief Gives birth to particles from the pixels of its Image input, for use between a
 * ParticleLoopBegin and a ParticleLoopEnd set to 2D.
 **/
class ParticleEmitImage
    : public NativeEffectBase,
      public ParticleGpuEmitter {
public:
    static constexpr InputSpec kInputs[] = {
        InputSpec { .label = "Particles", .kind = eDataKindGeometry },
        InputSpec { .label = "Image", .kind = eDataKindImage },
    };

    static constexpr NodeSpec kNodeSpec = {
        .id = PLUGINID_NATRON_PARTICLEEMITIMAGE,
        .label = "ParticleEmitImage",
        .description = "Gives birth to particles from an image inside a particle solver. Particles takes the "
                       "particles, usually from a ParticleLoopBegin set to Prev Frame; Image is the image "
                       "they are born from, rendered at each substep. Particles are born where the image's "
                       "alpha or luminance is above Threshold, more where it is higher, at their pixel's "
                       "place in canonical coordinates with z 0, and take Cd, and optionally Alpha, from "
                       "the pixel. A vector layer of the image, such as forward motion, can add to their "
                       "velocity. Ids, Birth Rate and Life work as on ParticleEmit. Set the ParticleLoopEnd's "
                       "Space to 2D to keep them on the image.",
        .grouping = PLUGIN_GROUP_3D "/Particles",
        .majorVersion = 1,
        .minorVersion = 0,
        .icon = NATRON_ICONS_PATH "natron/particle-emit-image.svg",
        .isWriter = false,
        .outputKind = eDataKindGeometry,
        .inputs = kInputs,
    };

    static EffectInstance* BuildEffect(NodePtr node)
    {
        return new ParticleEmitImage(node);
    }

    explicit ParticleEmitImage(NodePtr node);
    virtual ~ParticleEmitImage();

    ParticleEmitImageParams readParams(double time,
                                       ViewIdx view) const WARN_UNUSED_RETURN;

    virtual bool gpuEmit(GeoDetailBuilder& particles,
                         const ParticleGpuEmitArgs& args,
                         std::string* error) OVERRIDE FINAL WARN_UNUSED_RETURN;

private:
    virtual const NodeSpec* nodeSpec() const OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual void initializeKnobs() OVERRIDE FINAL;
    virtual RenderContextReadSet getExtraContextReads() const OVERRIDE FINAL;
    virtual void appendNodeContentHash(ContentHasher& h) const OVERRIDE FINAL;
    virtual void onScriptNameChanged(const std::string& fullyQualifiedName) OVERRIDE FINAL;
    virtual StatusEnum getPreferredMetadataAt(double time,
                                              ViewIdx view,
                                              NodeMetadata& metadata) OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual StatusEnum renderGeometry(const GeoRenderActionArgs& args,
                                      GeoDetailConstPtr* outputDetail,
                                      std::string* errorMessage) OVERRIDE FINAL WARN_UNUSED_RETURN;

    bool fetchImages(double time,
                     ViewIdx view,
                     const std::string& velocityLayer,
                     const AbortableRenderInfoPtr& abortInfo,
                     GeoImageSampler* rgba,
                     GeoImageSampler* vectors,
                     bool* haveVectors,
                     std::string* errorMessage);

    KnobChoiceWPtr _emitFrom;
    KnobDoubleWPtr _threshold;
    KnobDoubleWPtr _birthRate;
    KnobIntWPtr _impulseCount;
    KnobIntWPtr _seed;
    KnobDoubleWPtr _life;
    KnobDoubleWPtr _lifeVariance;
    KnobDoubleWPtr _initialVelocity;
    KnobDoubleWPtr _velocityVariance;
    KnobLayerSelectWPtr _velocityLayer;
    KnobDoubleWPtr _velocityScale;
    KnobBoolWPtr _writeAlpha;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Particles_ParticleEmitImage_h
