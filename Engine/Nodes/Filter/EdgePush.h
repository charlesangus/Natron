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

#ifndef Engine_Nodes_Filter_EdgePush_h
#define Engine_Nodes_Filter_EdgePush_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <list>
#include <optional>
#include <vector>

#include "Engine/EngineFwd.h"
#include "Engine/Nodes/Filter/EdgeFillKit.h"
#include "Engine/Nodes/Filter/EdgePushMath.h"
#include "Engine/Nodes/Image/StagedImageEffect.h"
#include "Engine/Nodes/Image/WholeFrame.h"

#define PLUGINID_NATRON_EDGEPUSH "EdgePush"
#define PLUGIN_MAJOR_NATRON_EDGEPUSH 1

#define kEdgePushInputMatte 2

// The name the fill's whole-extent results are counted under (RawNodeSupport::noteFrameComputed()).
#define kEdgePushFillCache "EdgePush.fill"

NATRON_NAMESPACE_ENTER

class RenderCancellation;

namespace EdgePushFill {
/**
 * @brief The seam blur's spread: a pixel at distance d from its seed averages over a box of
 * half-width spread * d. Mirrored in Kernels/edgepush.slang.
 **/
const float kSeamSpread = 0.25f;

/**
 * @brief The floats a pixel of each GPU ping-pong buffer holds: four for a colour and its
 * distance, then four for the low parts of its running totals. Each buffer must fit the device's
 * largest scratch buffer.
 **/
const int kGpuBufferFloats = 8;

/**
 * @brief The spread the node renders with, kSeamSpread unless setSeamSpread() changed it. For
 * tests only: 0 gives the exact nearest seed's colour, unblurred. The fill cache key includes the
 * spread, so a change takes effect on the next render.
 **/
float seamSpread();
void setSeamSpread(float spread);

/**
 * @brief The nearest seed of every pixel of a width x height extent, as the seed's index
 * y * width + x, or 0xFFFFFFFF with no seed anywhere. A seed is a pixel of positive weight that,
 * or one of whose eight neighbours within the extent, has less than full weight. The nearest is
 * exact by Euclidean distance, the lowest index when two are equally near. Rows are split between
 * nThreads threads; returns false if cancel was set, seeds unspecified.
 **/
bool nearestSeeds(const std::vector<float>& weights,
                  int width,
                  int height,
                  std::vector<uint32_t>* seeds,
                  int nThreads,
                  RenderCancellation& cancel) WARN_UNUSED_RETURN;

/**
 * @brief The colour the fill reads from a source pixel: colour divided by alpha with
 * sourcePremultiplied where alpha exceeds EdgePush::kAlphaEpsilon, colour otherwise.
 **/
float straightColour(float colour,
                     float alpha,
                     bool sourcePremultiplied);

/**
 * @brief Blurs each of planes[0] to planes[nChannels - 1] along its rows and then its columns by a
 * box whose half-width is spread times the pixel's distance, from distances, as fillFromSeeds()
 * does. Returns false if cancel was set, planes unspecified.
 **/
bool spreadPlanes(int nChannels,
                  const std::vector<float>& distances,
                  int width,
                  int height,
                  float spread,
                  std::vector<float>* planes,
                  int nThreads,
                  RenderCancellation& cancel) WARN_UNUSED_RETURN;

/**
 * @brief The fill of NChannels values from seeds (nearestSeeds()) over a width x height extent:
 * every pixel takes the values seedValues(seed, values) gives its seed, 0 with no seed, and each
 * of the planes, planes[0] to planes[NChannels - 1], is then blurred along its rows and then its
 * columns by a box whose half-width is spread times the pixel's distance to its seed. Each value is
 * computed by one thread in a fixed order, so the planes do not depend on nThreads, and each plane
 * is the same whatever the other channels. Returns false if cancel was set, planes unspecified.
 **/
template <int NChannels, typename SeedValues>
bool fillFromSeeds(const std::vector<uint32_t>& seeds,
                   int width,
                   int height,
                   const SeedValues& seedValues,
                   float spread,
                   std::vector<float>* planes,
                   int nThreads,
                   RenderCancellation& cancel) WARN_UNUSED_RETURN;

template <int NChannels, typename SeedValues>
bool
fillFromSeeds(const std::vector<uint32_t>& seeds,
              int width,
              int height,
              const SeedValues& seedValues,
              float spread,
              std::vector<float>* planes,
              int nThreads,
              RenderCancellation& cancel)
{
    static_assert(NChannels > 0);
    const std::size_t n = (std::size_t)width * height;

    for (int p = 0; p < NChannels; ++p) {
        planes[p].assign(n, 0.f);
    }
    std::vector<float> distances(n, 0.f);
    if (!EdgeFillKit::forEachRow(height, (std::size_t)width * NChannels, nThreads, cancel, [&](int y) {
            std::array<float, NChannels> values;
            const std::size_t end = (std::size_t)(y + 1) * width;
            for (std::size_t i = (std::size_t)y * width; i < end; ++i) {
                const uint32_t s = seeds[i];
                if (s == EdgePushMath::kNoSeed) {
                    continue;
                }
                const int64_t dx = (int64_t)(s % (uint32_t)width) - (int64_t)(i % (std::size_t)width);
                const int64_t dy = (int64_t)(s / (uint32_t)width) - y;
                distances[i] = std::sqrt((float)(dx * dx + dy * dy));
                seedValues(s, values.data());
                for (int p = 0; p < NChannels; ++p) {
                    planes[p][i] = values[p];
                }
            }
        })) {
        return false;
    }

    return spreadPlanes(NChannels, distances, width, height, spread, planes, nThreads, cancel);
} // fillFromSeeds

/**
 * @brief The red, green, blue and alpha planes of src over extent, one after the other, each
 * extent.width() x extent.height() floats from the bottom row, read past src as black, as the
 * pass scratch reads it; all zeros without src. Returns false if cancel was set.
 **/
bool readSourcePlanes(const ImagePtr& src,
                      const RectI& extent,
                      int nThreads,
                      RenderCancellation& cancel,
                      std::vector<float>* planes) WARN_UNUSED_RETURN;

/**
 * @brief The composite pass of a fill result laid out as compute() lays it out, the weights then
 * a red, green and blue fill over extent: w * straight + (1 - w) * fill, times the source's alpha
 * with premultiplyOutput, and the source's alpha. Without filled, or unless the four channels are
 * processed, the source passes through.
 **/
PassList compositePasses(const EdgeFillParams& fill,
                         const WholeFrameCache::Result& filled = WholeFrameCache::Result(),
                         const RectI& extent = RectI(0, 0, 0, 0));

/**
 * @brief compositePasses() followed by a gather whose halo makes the scratch, and the GPU's
 * domain, the whole fill extent.
 **/
PassList wholeExtentPasses();

/**
 * @brief The solid weights and the nearest-edge fill of the extent, the work every window of a frame
 * shares. source holds the red, green, blue and alpha planes of the source over extent, one after
 * the other, each extent.width() x extent.height() floats from the bottom row. result gets the
 * weights, then the filled red, green and blue, in the same layout.
 *
 * The rows of every step are split between nThreads threads, each value computed by one thread in
 * a fixed order, so the result does not depend on nThreads. Stops between steps and every few rows
 * once cancel is set, and returns false then, with result unspecified. Must be called on the
 * thread that built cancel.
 **/
bool compute(const EdgeFillParams& params,
             const double luma[3],
             const EdgeFillMatte* matte,
             const RectI& extent,
             const float* source,
             double erodeX,
             double erodeY,
             int nThreads,
             RenderCancellation& cancel,
             std::vector<float>* result,
             float seamSpread = kSeamSpread) WARN_UNUSED_RETURN;
} // namespace EdgePushFill

/**
 * @brief The knob values one EdgePush evaluation reads: the matte, premultiplication, threshold,
 * softness, erosion and extent of the fill, and its output.
 **/
struct EdgePushParams {
    EdgeFillParams fill;
};

inline constexpr InputSpec kEdgePushInputs[] = {
    InputSpec { .label = "Source" },
    InputSpec { .label = "Mask", .role = InputRole::Mask, .optional = true },
    kEdgeFillMatteInputSpec,
};

/**
 * @brief EdgePush: fills where a matte is clear with the colour of its nearest solid pixels.
 *
 * The source's straight colour is its colour, divided by its alpha where that exceeds
 * kAlphaEpsilon with sourcePremultiplied. EdgeFillKit gives each pixel a solid weight w from the
 * matte. The seeds are the solid pixels (w > 0) that are, or have among their eight neighbours, a
 * pixel of less than full weight: the boundary of the solid region. Every pixel of the whole fill
 * extent takes the straight colour of its nearest seed, found exactly, and the result is
 * blurred by a box whose half-width is a quarter of the pixel's distance to its seed, so the
 * colour reaches every pixel however far it is from the matte, and a seam where the nearest edges
 * of two colours meet is crisp close to the matte and softer the further out it lies. Nothing inside
 * the solid region feeds the fill.
 * The output colour is w * straight + (1 - w) * fill, straight, or with premultiplyOutput
 * multiplied by the source's alpha; the output alpha is always the source's. With nothing solid
 * the fill is black.
 *
 * The region of definition is the fill extent: the source's, or with Source RoD And Format, the
 * union of it and the project format, where past the source the colour and alpha are 0. Every
 * render reads and fills the whole extent, so a tile matches the whole frame. The node works on the
 * four channels of a pixel at once; with fewer of them processed, the processed channels are
 * passed through. Nothing is clamped.
 **/
struct EdgePushOp {
    using Params = EdgePushParams;

    static constexpr NodeSpec kNodeSpec = {
        .id = PLUGINID_NATRON_EDGEPUSH,
        .label = "EdgePush",
        .description = "Fill the area a matte leaves clear with the colour of the nearest solid pixels. This fills the transparent areas of a keyed plate with the colour of the nearest edge, so that later filtering and despill do not pull in black.\n"
                       "\n"
                       "The stages are: the Matte picks each pixel's matte value; Erode shrinks or grows it; Threshold and Softness turn it into a solid weight; the edge fill replaces the colour of the pixels that are not solid; the result is composited over the source by the solid weight; the edge mask is written to the Edge Mask Layer.\n"
                       "\n"
                       "The solid pixels are chosen by the Matte (default Source Alpha): the source's alpha (or its inverse), the luminance or alpha (or the inverse) of the optional Matte input, or none, which makes every pixel solid. A pixel whose matte value is at least the Threshold (default 1, the opaque core) is solid; Softness (default 0, a hard step) ramps from clear to solid across a range centred on the Threshold, and Erode (default 0) shrinks (or, negative, grows) the solid region first. The colour of the solid pixels is kept; every other pixel takes the colour of the nearest solid edge pixel, however far it is, and colours blend only where edges of different colour meet. A Matte option with no Matte connected has no solid pixels, and with no solid pixels the fill is black.\n"
                       "\n"
                       "Fill Extent sets the region filled, which is the output's region: Source RoD (default), or Source RoD And Format, which adds the project format; there the colour and alpha past the source are 0 before the fill. The whole region is read and filled once for each frame, whatever part of it is rendered.\n"
                       "\n"
                       "Source Premultiplied: check it when the input's colour is premultiplied by its alpha, as a keyer outputs it; the colour is then unpremultiplied before it is filled. Leave it unchecked for a straight (unpremultiplied) input.\n"
                       "\n"
                       "Edge Mask Layer: the layer to write the edge mask to, or None. The edge mask is the input's alpha times one minus the solid weight, the part of the alpha the fill replaces; it is 0 outside the input's region. The colour and alpha output do not depend on it.\n"
                       "\n"
                       "The output alpha is always the input's. The output colour is the filled colour, straight (unpremultiplied); with Premultiply Output it is multiplied by the input's alpha, which gives a premultiplied image whose soft edges carry the filled colour.\n"
                       "\n"
                       "The node needs the red, green, blue and alpha channels: with fewer of them processed, it passes the input through.\n"
                       "\n"
                       "Search tags: extend, edge extend, push-pull.",
        .grouping = PLUGIN_GROUP_FILTER,
        .majorVersion = PLUGIN_MAJOR_NATRON_EDGEPUSH,
        .minorVersion = 0,
        .icon = NATRON_IMAGES_PATH "NativeNodes/EdgePush.png",
        .inputs = kEdgePushInputs,
    };

    static constexpr ImagePipelineSpec kPipeline = {
        .stages = { Stage::MaskMix, Stage::PassThroughUnprocessed },
        .layers = LayerPolicy::color(true, true, true, true),
        .op = OpKind::Passes,
    };

    void createKnobs(KnobHolder* holder,
                     const KnobPagePtr& page);

    Params bake(const KnobReader& reader) const;

    /**
     * @brief Never: the fill extent sets the region of definition, which an identity would drop.
     **/
    bool isIdentity(const Params& params,
                    const PassContext& context) const;

    /**
     * @brief One point pass writing the output rows from the source and the whole extent's fill,
     * which renderOp() takes from the node's WholeFrameCache; without a fill the source passes
     * through. A gather whose halo exceeds any extent follows, so that the GPU reads the source over
     * the whole fill extent, where its recorder computes the weights, the nearest-edge fill and the
     * composite (Kernels/edgepush.slang). The GPU takes the colour planes and the edge mask's plane,
     * which it computes from the source's colour layer (EdgePush::opPassesSourceLayer()) with the
     * same weights; no erosion beyond EdgeFillKit::kGpuMaxErodeRadius, and no fill extent whose fill buffers, EdgePushFill::kGpuBufferFloats floats a pixel,
     * exceeds the device's largest scratch buffer or 32-bit indices; those render on the CPU.
     **/
    PassList passes(const Params& params,
                    const PassContext& context) const;

    /**
     * @brief The largest Filter weight: every render fills the whole extent, whatever its window.
     **/
    std::optional<GpuWeight> gpuWeight(const Params& params,
                                       const PassContext& context) const;

    /**
     * @brief Takes the knobs createKnobs() made from holder by name, for an op instance that
     * only bakes.
     **/
    void bindKnobs(const KnobHolder* holder);

    EdgeFillKnobs fillKnobs;

    // The node, whose app gives the GPU recorder the working luminance.
    const KnobHolder* holder = nullptr;
};

static_assert(PassesOp<EdgePushOp>);

class EdgePush
    : public ImageNode<EdgePushOp> {
public:
    static EffectInstance* BuildEffect(NodePtr node)
    {
        return new EdgePush(node);
    }

    explicit EdgePush(NodePtr node);

    virtual ~EdgePush();

    virtual void initializeKnobs() OVERRIDE FINAL;

    virtual void purgeCaches() OVERRIDE FINAL;

    /**
     * @brief The Edge Mask Layer's plane, when it names one.
     **/
    virtual void addProducedPlanes(double time,
                                   ViewIdx view,
                                   std::list<ImageLayerDesc>* planes) OVERRIDE FINAL;

    /**
     * @brief The source and the Matte are read over the whole output region, the fill extent.
     **/
    virtual void getRegionsOfInterest(double time,
                                      const RenderScale& scale,
                                      const RectD& outputRoD,
                                      const RectD& renderWindow,
                                      ViewIdx view,
                                      RoIMap* ret) OVERRIDE FINAL;

    /**
     * @brief The alpha at or below which unpremultiplying the source leaves its colour as it is.
     **/
    static constexpr float kAlphaEpsilon = 1e-6f;

protected:
    /**
     * @brief The Matte in its colour layer (EdgeFillKit::inputColourLayer()), as renderOp() reads
     * it whichever plane is rendered; every other input in plane.
     **/
    virtual bool opPassesInputLayer(int inputNb,
                                    const ImageLayerDesc& plane,
                                    double time,
                                    ViewIdx view,
                                    ImageLayerDesc* layer) const OVERRIDE FINAL WARN_UNUSED_RETURN;

    /**
     * @brief For the edge mask's plane, the source's colour layer, which the mask is computed from;
     * plane for every other. False, keeping the mask on the CPU, for a source colour layer of other
     * than four components.
     **/
    virtual bool opPassesSourceLayer(const ImageLayerDesc& plane,
                                     double time,
                                     ViewIdx view,
                                     ImageLayerDesc* layer) const OVERRIDE FINAL WARN_UNUSED_RETURN;

    /**
     * @brief The Matte over the whole fill extent, which the weights cover; every other input over
     * outputRect.
     **/
    virtual RectI opPassesInputRoI(int inputNb,
                                   double time,
                                   ViewIdx view,
                                   const RectI& outputRect,
                                   const RenderScale& scale) const OVERRIDE FINAL WARN_UNUSED_RETURN;

    virtual StatusEnum renderOp(const RenderActionArgs& args,
                                const StagePlan& plan) OVERRIDE FINAL WARN_UNUSED_RETURN;

    /**
     * @brief With Source RoD And Format, rod joined by the project format.
     **/
    virtual bool clipRegionOfDefinition(double time,
                                        const RenderScale& scale,
                                        ViewIdx view,
                                        const EffectInstancePtr& source,
                                        const RectI& srcRoD,
                                        RectI* rod) OVERRIDE FINAL;

private:
    // Bakes the params for renderOp(), which the ImageNode's own bake() is private to.
    EdgePushOp _baker;

    // The fill of the whole extent, so that the windows and tiles of one frame compute it once.
    WholeFrameCache _fill;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Filter_EdgePush_h
