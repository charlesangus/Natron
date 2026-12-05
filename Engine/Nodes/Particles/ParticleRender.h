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

#ifndef Engine_Nodes_Particles_ParticleRender_h
#define Engine_Nodes_Particles_ParticleRender_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <cstddef>
#include <cstdint>
#include <list>
#include <string>
#include <vector>

#include "Engine/EngineFwd.h"
#include "Engine/Geo/GeoImageSampler.h"
#include "Engine/GeoDetail.h"
#include "Engine/Nodes/NativeEffectBase.h"
#include "Engine/RectI.h"

#define PLUGINID_NATRON_PARTICLERENDER "ParticleRender"

#define kParticleRenderParamShape "shape"
#define kParticleRenderParamBlend "blend"
#define kParticleRenderParamMotionBlurSamples "motionBlurSamples"
#define kParticleRenderParamShutterOpen "shutterOpen"
#define kParticleRenderParamShutterClose "shutterClose"

#define kParticleRenderAttrColour "Cd"
#define kParticleRenderAttrAlpha "Alpha"
#define kParticleRenderAttrAngle "angle"

NATRON_NAMESPACE_ENTER

enum ParticleRenderShapeEnum {
    eParticleRenderShapeDisc = 0,
    eParticleRenderShapeGaussian,
};

enum ParticleRenderBlendEnum {
    eParticleRenderBlendOver = 0,
    eParticleRenderBlendAdditive,
};

/**
 * @brief One particle as the splatter draws it. x, y and radius are in canonical coordinates
 * (full-scale pixels, x scaled by the pixel aspect ratio), vx and vy in canonical units per
 * second. colour is Cd, unpremultiplied; angle is in degrees, counter-clockwise.
 **/
struct ParticleRenderParticle {
    double x = 0.;
    double y = 0.;
    double vx = 0.;
    double vy = 0.;
    float radius = 1.f;
    float colour[3] = { 1.f, 1.f, 1.f };
    float alpha = 1.f;
    float angle = 0.f;
    std::int64_t id = 0;
};

struct ParticleRenderParams {
    ParticleRenderShapeEnum shape = eParticleRenderShapeDisc;
    ParticleRenderBlendEnum blend = eParticleRenderBlendOver;
    int motionBlurSamples = 1;
    // Frames relative to the rendered one.
    double shutterOpen = -0.25;
    double shutterClose = 0.25;
    double fps = 24.;
    double scaleX = 1.;
    double scaleY = 1.;
    double pixelAspect = 1.;
};

/**
 * @brief Pixels the splatter writes: bounds.width() * nComps floats per row, rows bottom to top
 * with no padding. nComps 4 is RGBA, 3 RGB, 1 alpha.
 **/
struct ParticleRenderTarget {
    float* pixels = nullptr;
    RectI bounds;
    int nComps = 4;
};

/**
 * @brief Particles binned to the square tiles that cover area: tile t, counted along rows from
 * the bottom-left, lists the particles indices[offsets[t]] to indices[offsets[t + 1]] whose
 * footprint over the whole shutter touches it, in drawing order: by id then index for over, by
 * index for additive. Particles touching no tile appear nowhere.
 **/
struct ParticleRenderBins {
    static constexpr int kTileSize = 64;

    RectI area;
    int tilesX = 0;
    int tilesY = 0;
    std::vector<std::size_t> offsets;
    std::vector<std::size_t> indices;

    RectI tileRect(int tile) const;
};

/**
 * @brief Bins particles to the tiles covering area, the pixels at the scale params give. Returns
 * false when cancelled.
 **/
bool particleRenderBin(const std::vector<ParticleRenderParticle>& particles,
                       const ParticleRenderParams& params,
                       const RectI& area,
                       ParticleRenderBins* bins,
                       RenderCancellation& cancel,
                       int maxThreads);

/**
 * @brief Draws particles into target over window, which is cleared first; nothing outside window
 * is touched. Each particle is a disc or gaussian of its radius, or sprite, a premultiplied
 * image of 1 (alpha), 3 or 4 channels, fitted to the square of side twice the radius and turned
 * by angle. Colour is Cd times Alpha, alpha Alpha, times the footprint or the sprite. Over
 * composites the particles in id order, the higher on top; additive sums them. With N motion
 * blur samples, each particle is drawn N times along v over the shutter, each at 1/N, before it
 * is composited. Returns false when cancelled.
 **/
bool particleRenderSplat(const std::vector<ParticleRenderParticle>& particles,
                         const GeoImageSampler* sprite,
                         const ParticleRenderParams& params,
                         const RectI& window,
                         const ParticleRenderTarget& target,
                         RenderCancellation& cancel,
                         int maxThreads);

/**
 * @brief The live points of detail as particles: P, pscale (1 when absent), Cd and Alpha (1
 * when absent), angle (0), v (0) and id (the point number when absent). Returns false with
 * *errorMessage set for an attribute that is not numeric.
 **/
bool particleRenderGather(const GeoDetail& detail,
                          std::vector<ParticleRenderParticle>* particles,
                          std::string* errorMessage);

/**
 * @brief Draws the particles on its Particles input into an image, as discs, gaussians or a
 * sprite image.
 **/
class ParticleRender
    : public NativeEffectBase {
public:
    static constexpr int kInputParticles = 0;
    static constexpr int kInputSprite = 1;
    static constexpr int kInputCamera = 2;

    static constexpr InputSpec kInputs[] = {
        InputSpec { .label = "Particles", .kind = eDataKindGeometry, .role = InputRole::Source, .optional = false },
        InputSpec { .label = "Sprite", .kind = eDataKindImage, .role = InputRole::Aux, .optional = true },
        InputSpec { .label = "Camera", .kind = eDataKindScene, .role = InputRole::Aux, .optional = true },
    };

    static constexpr NodeSpec kNodeSpec = {
        .id = PLUGINID_NATRON_PARTICLERENDER,
        .label = "ParticleRender",
        .description = "Draws particles into an image of the chosen format. Particles takes the particles, "
                       "with P in canonical image coordinates: each is a disc or a gaussian whose radius in "
                       "pixels is its pscale, coloured by Cd and Alpha, or, with a Sprite image connected, "
                       "that image fitted to the same size and turned by angle. Over composites them in id "
                       "order, Additive sums them. Motion blur draws each particle several times along v "
                       "over the shutter. The output is premultiplied. Camera is not used yet.",
        .grouping = PLUGIN_GROUP_3D "/Particles",
        .majorVersion = 1,
        .minorVersion = 0,
        .isWriter = false,
        .outputKind = eDataKindImage,
        .inputs = kInputs,
    };

    static EffectInstance* BuildEffect(NodePtr node)
    {
        return new ParticleRender(node);
    }

    explicit ParticleRender(NodePtr node);
    virtual ~ParticleRender();

    ParticleRenderParams readParams(double time,
                                    ViewIdx view) const WARN_UNUSED_RETURN;

    virtual bool isMultiPlanar() const OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        return true;
    }

    // No input is an image of this node's layers to hand on.
    virtual EffectInstance::PassThroughEnum isPassThroughForNonRenderedLayers() const OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        return EffectInstance::ePassThroughBlockNonRenderedLayers;
    }

    virtual bool supportsTiles() const OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        return true;
    }

    // The splat already runs its tiles in parallel; splitting the window across render calls
    // would bin every particle once per call.
    virtual RenderSafetyEnum renderThreadSafety() const OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        return eRenderSafetyFullySafe;
    }

    virtual void addSupportedBitDepth(std::list<ImageBitDepthEnum>* depths) const OVERRIDE FINAL;

    virtual StatusEnum getRegionOfDefinition(U64 hash,
                                             double time,
                                             const RenderScale& scale,
                                             ViewIdx view,
                                             RectD* rod) OVERRIDE FINAL WARN_UNUSED_RETURN;

    virtual FramesNeededMap getFramesNeeded(double time, ViewIdx view) OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual void getRegionsOfInterest(double time,
                                      const RenderScale& scale,
                                      const RectD& outputRoD,
                                      const RectD& renderWindow,
                                      ViewIdx view,
                                      RoIMap* ret) OVERRIDE FINAL;

    virtual void getComponentsNeededAndProduced(double time,
                                                ViewIdx view,
                                                EffectInstance::ComponentsNeededMap* comps,
                                                double* passThroughTime,
                                                int* passThroughView,
                                                int* passThroughInputNb) OVERRIDE FINAL;

private:
    virtual const NodeSpec* nodeSpec() const OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual void initializeKnobs() OVERRIDE FINAL;
    virtual void appendNodeContentHash(ContentHasher& h) const OVERRIDE FINAL;
    virtual StatusEnum getPreferredMetadataAt(double time,
                                              ViewIdx view,
                                              NodeMetadata& metadata) OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual StatusEnum render(const RenderActionArgs& args) OVERRIDE FINAL WARN_UNUSED_RETURN;

    bool getFormat(double time,
                   ViewIdx view,
                   int* width,
                   int* height,
                   double* par) const;

    double projectFps() const;

    bool fetchSprite(const RenderActionArgs& args,
                     GeoImageSampler* sprite,
                     bool* haveSprite);

    KnobChoiceWPtr _shape;
    KnobChoiceWPtr _blend;
    KnobIntWPtr _motionBlurSamples;
    KnobDoubleWPtr _shutterOpen;
    KnobDoubleWPtr _shutterClose;
    KnobIntWPtr _formatSize;
    KnobDoubleWPtr _formatPar;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Particles_ParticleRender_h
