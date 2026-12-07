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

#ifndef Engine_Nodes_Filter_EdgeFillKit_h
#define Engine_Nodes_Filter_EdgeFillKit_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <bitset>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <list>
#include <memory>
#include <utility>
#include <vector>

#include "Engine/EngineFwd.h"
#include "Engine/Nodes/Image/PassExecutor.h"
#include "Engine/Nodes/Image/WholeFrame.h"
#include "Engine/Nodes/NodeSpec.h"
#include "Engine/ParallelRenderArgs.h"
#include "Engine/RectI.h"

#define kEdgeFillParamMatte "matte"
#define kEdgeFillParamSourcePremultiplied "sourcePremultiplied"
#define kEdgeFillParamThreshold "threshold"
#define kEdgeFillParamSoftness "softness"
#define kEdgeFillParamErode "erode"
#define kEdgeFillParamFillExtent "fillExtent"
#define kEdgeFillParamEdgeMaskLayer "edgeMaskLayer"
#define kEdgeFillParamPremultiplyOutput "premultiplyOutput"

#define kEdgeFillDefaultEdgeMaskLayer "edge"
#define kEdgeFillDefaultEdgeMaskChannel "mask"

#define kEdgeFillMatteNone "none"
#define kEdgeFillMatteSourceAlpha "sourceAlpha"
#define kEdgeFillMatteSourceInvertedAlpha "sourceInvertedAlpha"
#define kEdgeFillMatteLuminance "matteLuminance"
#define kEdgeFillMatteInvertedLuminance "matteInvertedLuminance"
#define kEdgeFillMatteAlpha "matteAlpha"
#define kEdgeFillMatteInvertedAlpha "matteInvertedAlpha"

#define kEdgeFillExtentSourceRoD "sourceRoD"
#define kEdgeFillExtentSourceRoDAndFormat "sourceRoDAndFormat"

#define kEdgeFillInputMatteLabel "Matte"

namespace gpu {
class GpuBuffer;
class GpuRecordContext;
}

NATRON_NAMESPACE_ENTER

struct GpuImageView;

class KnobReader;
class RenderCancellation;

/**
 * @brief The Matte input every fill node carries. It is an Aux input, so the host's mask and mix
 * never blend it: the node reads it itself, through EdgeFillMatte.
 **/
inline constexpr InputSpec kEdgeFillMatteInputSpec = {
    .label = kEdgeFillInputMatteLabel,
    .role = InputRole::Aux,
    .optional = true,
};

/**
 * @brief Where the matte a fill node keeps its solid pixels from comes from. The values are the
 * indices of the `matte` choice.
 **/
enum EdgeFillMatteEnum {
    eEdgeFillMatteNone = 0,
    eEdgeFillMatteSourceAlpha,
    eEdgeFillMatteSourceInvertedAlpha,
    eEdgeFillMatteLuminance,
    eEdgeFillMatteInvertedLuminance,
    eEdgeFillMatteAlpha,
    eEdgeFillMatteInvertedAlpha,
};

/**
 * @brief The region a fill node fills, its region of definition. The values are the indices of
 * the `fillExtent` choice.
 **/
enum EdgeFillExtentEnum {
    eEdgeFillExtentSourceRoD = 0,
    eEdgeFillExtentSourceRoDAndFormat,
};

/**
 * @brief Whether matte is read from the Matte input rather than from the source.
 **/
bool edgeFillMatteReadsInput(EdgeFillMatteEnum matte) WARN_UNUSED_RETURN;

/**
 * @brief The knob values the kit's evaluation reads.
 *
 * A pixel's matte value is chosen by `matte`; its solid weight w ramps from 0 to 1 across
 * [threshold - softness / 2, threshold + softness / 2], a step at the threshold with a softness of
 * 0: w is 1 where the value is at least the threshold. With `matte` None every pixel is solid.
 * The values are first eroded by `erode` pixels (dilated when negative), so the solid region
 * shrinks or grows before the threshold applies.
 **/
struct EdgeFillParams {
    EdgeFillMatteEnum matte = eEdgeFillMatteSourceAlpha;
    // The source's colour is premultiplied by its alpha, and is unpremultiplied first.
    bool sourcePremultiplied = false;
    double threshold = 1.;
    double softness = 0.;
    // In canonical pixel units; the caller scales it to the render scale.
    double erode = 0.;
    EdgeFillExtentEnum fillExtent = eEdgeFillExtentSourceRoD;
    // The filled colour is multiplied by the source's alpha on output.
    bool premultiplyOutput = false;
};

/**
 * @brief The kit's knobs on a fill node.
 **/
struct EdgeFillKnobs {
    KnobChoiceWPtr matte;
    KnobBoolWPtr sourcePremultiplied;
    KnobDoubleWPtr threshold;
    KnobDoubleWPtr softness;
    KnobDoubleWPtr erode;
    KnobChoiceWPtr fillExtent;
    KnobLayerSelectWPtr edgeMaskLayer;
    KnobBoolWPtr premultiplyOutput;

    /**
     * @brief Creates the knobs from Matte to Erode on page, in panel order. Fill Extent follows,
     * from createFillExtentKnob(), after any knob of the node's own that belongs with the matte.
     **/
    void createMatteKnobs(KnobHolder* holder,
                          const KnobPagePtr& page);

    /**
     * @brief Creates Fill Extent. The knobs that follow it in the panel are the node's own, then
     * createOutputKnobs().
     **/
    void createFillExtentKnob(KnobHolder* holder,
                              const KnobPagePtr& page);

    /**
     * @brief Creates Edge Mask Layer then Premultiply Output, the last knobs of the panel, and
     * adds the default edge mask layer, edge.mask, to the holder's project.
     **/
    void createOutputKnobs(KnobHolder* holder,
                           const KnobPagePtr& page);

    /**
     * @brief The plane the edge mask is written to, for effect at time and view: the project's
     * layer or one the source input sourceInput carries that the Edge Mask Layer names. False for
     * None, for a colour layer, and for a layer nothing knows.
     **/
    bool resolveEdgeMaskLayer(EffectInstance& effect,
                              int sourceInput,
                              double time,
                              ViewIdx view,
                              ImageLayerDesc* layer) const WARN_UNUSED_RETURN;

    /**
     * @brief Whether plane is the layer resolveEdgeMaskLayer() names for effect at time and view.
     **/
    bool isEdgeMaskPlane(EffectInstance& effect,
                         int sourceInput,
                         double time,
                         ViewIdx view,
                         const ImageLayerDesc& plane) const WARN_UNUSED_RETURN;

    /**
     * @brief Takes the kit's knobs of holder by name, for a node that bakes its params outside
     * of its op.
     **/
    void bind(const KnobHolder* holder);

    /**
     * @brief The kit's params from reader, threshold and softness held to [0, 1]. A node without
     * Fill Extent reads Source RoD.
     **/
    EdgeFillParams read(const KnobReader& reader) const WARN_UNUSED_RETURN;
};

/**
 * @brief A Matte input's pixels over a window, interleaved, nComps floats a pixel. Pixels outside
 * bounds are 0. An empty view, as with no Matte connected, is an empty matte.
 **/
struct EdgeFillMatte {
    RectI bounds;
    int nComps = 0;
    std::vector<float> pixels;
    // Whether the input is connected: with it, a matte with no pixels over the window reads 0
    // everywhere, so that an inverted option reads 1; without it, and with no pixels, there is no
    // matte, and the options that read it give no solid pixel.
    bool connected = false;

    bool empty() const WARN_UNUSED_RETURN
    {
        return pixels.empty() || (nComps < 1);
    }

    /**
     * @brief The matte's pixels of image over window: its bounds cut to window. An image that is
     * not float or has more than four components gives an empty matte that is not connected; one
     * connected with no pixels in window, or none at all, gives an empty one that is.
     **/
    static std::shared_ptr<EdgeFillMatte> fromImage(const ImagePtr& image,
                                                    const RectI& window) WARN_UNUSED_RETURN;
};

namespace EdgeFillKit {
/**
 * @brief The solid weight of a matte value: 0 below threshold - softness / 2, 1 above
 * threshold + softness / 2, linear between; a step that gives 1 at the threshold when softness is
 * 0.
 **/
float solidWeight(float value,
                  double threshold,
                  double softness) WARN_UNUSED_RETURN;

/**
 * @brief The edge mask of n pixels: alpha * (1 - weight), the part of the source's alpha that is
 * not solid.
 **/
void edgeMaskRow(const float* alpha,
                 const float* weights,
                 int n,
                 float* mask);

/**
 * @brief The working space's luma weights of red, green and blue: the ones the native colour
 * nodes use, the project's when there is one.
 **/
void workingLuma(const AppInstancePtr& app,
                 double luma[3]);

/**
 * @brief The matte's luminance or alpha at pixel (x, y), 0 outside its bounds. The luminance is
 * the luma of red, green and blue from three components or more, the first component from fewer;
 * the alpha is the fourth component of four, the first of a single one, and 0 for two or three,
 * which carry none.
 **/
float matteValue(const EdgeFillMatte& matte,
                 bool luminance,
                 const double luma[3],
                 int x,
                 int y) WARN_UNUSED_RETURN;

/**
 * @brief The solid weights of n pixels of row y from x1, into weights. sourceAlpha is the
 * source's alpha over the same n pixels; it is the matte for the source options and is unused for
 * the others. matte may be null for the source options and `matte` None. A matte option with an
 * empty matte gives an empty matte whatever the inversion: 0 everywhere.
 **/
void weightsRow(const EdgeFillParams& params,
                const double luma[3],
                const float* sourceAlpha,
                const EdgeFillMatte* matte,
                int x1,
                int y,
                int n,
                float* weights);

/**
 * @brief The solid weights over window, rows of window.width() floats from the bottom row.
 * sourceAlpha is the source's alpha over window, laid out the same way.
 *
 * erodeX and erodeY are the erosion's radii in pixels: the matte values are replaced by the
 * minimum over a disc (an ellipse when they differ) of those radii before the threshold, the
 * maximum when either is negative. A fractional radius blends the whole radii around it. The disc
 * is clipped to window, so a pixel within the radius of window's edge sees only the window: pass a
 * window grown by ceil(radius) for the pixels that matter. Radii of 0 leave the values as they
 * are, exactly. No matte, and an empty matte, are not eroded: all solid, and none.
 **/
void computeWeights(const EdgeFillParams& params,
                    const double luma[3],
                    const RectI& window,
                    const float* sourceAlpha,
                    const EdgeFillMatte* matte,
                    std::vector<float>* weights,
                    double erodeX = 0.,
                    double erodeY = 0.);

/**
 * @brief computeWeights() with its rows split between nThreads threads, stopping once cancel is
 * set; false then, with weights unspecified. Each weight is computed by one thread in the same
 * order whatever nThreads, so the weights do not depend on it. Must be called on the thread that
 * built cancel.
 **/
bool computeWeights(const EdgeFillParams& params,
                    const double luma[3],
                    const RectI& window,
                    const float* sourceAlpha,
                    const EdgeFillMatte* matte,
                    std::vector<float>* weights,
                    double erodeX,
                    double erodeY,
                    int nThreads,
                    RenderCancellation& cancel) WARN_UNUSED_RETURN;

/**
 * @brief Runs row(r) for every r in [0, nRows), the rows split in bands between nThreads threads
 * of the global pool, each row run whole by one thread. Stops once cancel is set, between bands
 * and every few rows within one, and returns false then. Must be called on the thread that built
 * cancel.
 **/
bool forEachRow(int nRows,
                std::size_t pixelsPerRow,
                int nThreads,
                RenderCancellation& cancel,
                const std::function<void(int)>& row) WARN_UNUSED_RETURN;

/**
 * @brief The nearest seed of every pixel of a width x height extent, where isSeed holds a nonzero
 * byte for each seed, row by row from the bottom: the seed's index y * width + x, or 0xFFFFFFFF
 * with no seed anywhere. The nearest is exact by Euclidean distance, the lowest index when two
 * are equally near (EdgePushMath). Columns then rows are split between nThreads threads, so the
 * result does not depend on nThreads; returns false if cancel was set, seeds unspecified. Indices are
 * 32 bits, so an extent of 2^32 pixels or more fails the same way, at once and with seeds empty.
 **/
bool nearestSeeds(const std::vector<char>& isSeed,
                  int width,
                  int height,
                  std::vector<uint32_t>* seeds,
                  int nThreads,
                  RenderCancellation& cancel) WARN_UNUSED_RETURN;

/**
 * @brief The erode radii in pixels at scale, for a pixel aspect ratio of par.
 **/
void erodeRadii(const EdgeFillParams& params,
                const RenderScale& scale,
                double par,
                double* erodeX,
                double* erodeY);

/**
 * @brief A halo larger than any fill extent: a scratch or an input read grown by it, then clipped
 * to a region of definition, is the whole of that region.
 **/
inline constexpr int kWholeExtentHalo = 1 << 24;

/**
 * @brief The region of definition of a fill node with fillExtent: with Source RoD And Format, rod
 * (the source's, in pixels at scale) is joined by the project format of effect's app and true is
 * returned. False, rod unchanged, for Source RoD or an empty format.
 **/
bool joinFillExtent(EffectInstance& effect,
                    EdgeFillExtentEnum fillExtent,
                    const RenderScale& scale,
                    RectI* rod) WARN_UNUSED_RETURN;

/**
 * @brief The fill extent of effect in pixels at scale: its region of definition, which is the
 * fill extent of a fill node. False when the region cannot be had or is infinite.
 **/
bool fillExtentPixels(EffectInstance& effect,
                      double time,
                      ViewIdx view,
                      const RenderScale& scale,
                      RectI* extent) WARN_UNUSED_RETURN;

/**
 * @brief Widens the regions of interest ret holds for a fill node, which reads its source and,
 * with readsMatte, its Matte input matteInput over the whole fill extent, outputRoD, as well as
 * renderWindow. An infinite outputRoD cannot be read whole, so only the window is read then.
 **/
void wholeExtentRegionsOfInterest(EffectInstance& effect,
                                  int sourceInput,
                                  int matteInput,
                                  bool readsMatte,
                                  const RectD& outputRoD,
                                  const RectD& renderWindow,
                                  RoIMap* ret);

/**
 * @brief outputRect grown by kWholeExtentHalo: the pixels of an input read over the whole fill
 * extent, once clipped to its region.
 **/
RectI wholeExtentInputRoI(const RectI& outputRect) WARN_UNUSED_RETURN;

/**
 * @brief The source's colour layer, which the fill and the edge mask read whichever plane is
 * rendered. A render of the edge mask layer alone resolves the source in that layer, which holds
 * no colour; the colour layer the render's needed list carries for sourceInput is taken then, so
 * that the mask's weights are the colour's. Outside a render action, with no needed list, the
 * input's metadata colour layer is taken instead. False with no source connected or no colour
 * layer.
 **/
bool sourceColourLayer(EffectInstance& effect,
                       int sourceInput,
                       double time,
                       ViewIdx view,
                       ImageLayerDesc* layer) WARN_UNUSED_RETURN;

/**
 * @brief sourceColourLayer() for input inputNb through a const effect: the layer the GPU reads the
 * source and the Matte in, the same the CPU reads them in. During GPU placement, with no render
 * action on the thread, that is the input's metadata colour layer whichever plane is rendered.
 **/
bool inputColourLayer(const EffectInstance& effect,
                      int inputNb,
                      double time,
                      ViewIdx view,
                      ImageLayerDesc* layer) WARN_UNUSED_RETURN;

/**
 * @brief Input inputNb's image in its colour layer (sourceColourLayer()) over window, as a matte;
 * null with the input disconnected or holding no colour layer. For the Matte and other auxiliary
 * inputs, which a render of the edge mask layer would otherwise resolve in that layer, one they
 * lack, reading nothing; a fill shared between planes must not depend on the plane rendered first.
 **/
std::shared_ptr<const EdgeFillMatte> readColourMatte(EffectInstance& effect,
                                                     int inputNb,
                                                     double time,
                                                     const RenderScale& mappedScale,
                                                     ViewIdx view,
                                                     const RectI& window) WARN_UNUSED_RETURN;

/**
 * @brief Splits outputs, a render's output layers, into the planes of maskLayer, into masks, and
 * every other layer, into colour (cleared first). Mask entries with no image are dropped.
 **/
void splitEdgeMaskPlanes(const ImageLayerDesc& maskLayer,
                         const std::list<std::pair<ImageLayerDesc, ImagePtr>>& outputs,
                         std::list<std::pair<ImageLayerDesc, ImagePtr>>* colour,
                         std::list<ImagePtr>* masks);

/**
 * @brief Writes the edge mask, alpha * (1 - w), to every channel of dst over roi. weights holds
 * the solid weights over extent, extent.width() floats a row from the bottom row; alpha is the
 * alpha of src, read as four components mapped from its own. The mask is 0 outside valid, the
 * window the source and the fill extent share, and everywhere when weights or src is null. Fails
 * when dst, or a given src, is not float.
 **/
StatusEnum writeEdgeMaskPlane(const ImagePtr& dst,
                              const RectI& roi,
                              const RectI& valid,
                              const RectI& extent,
                              const float* weights,
                              const ImagePtr& src) WARN_UNUSED_RETURN;

/**
 * @brief writeEdgeMaskPlane() into each of dsts in turn, stopping at the first that fails and
 * returning its status.
 **/
StatusEnum writeEdgeMaskPlanes(const std::list<ImagePtr>& dsts,
                               const RectI& roi,
                               const RectI& valid,
                               const RectI& extent,
                               const float* weights,
                               const ImagePtr& src) WARN_UNUSED_RETURN;

/**
 * @brief Whether one of outputs, a render's colour layers, is a four-component image of which
 * processChannels processes every channel: only then does a fill change the colour.
 **/
bool processesFourChannels(const std::list<std::pair<ImageLayerDesc, ImagePtr>>& outputs,
                           const std::bitset<4>& processChannels) WARN_UNUSED_RETURN;

/**
 * @brief The alpha at or below which unpremultiplying the source leaves its colour as it is.
 **/
inline constexpr float kAlphaEpsilon = 1e-6f;

/**
 * @brief The colour a fill reads from a source pixel: colour divided by alpha with
 * sourcePremultiplied where alpha exceeds kAlphaEpsilon, colour otherwise.
 **/
inline float
straightColour(float colour,
               float alpha,
               bool sourcePremultiplied)
{
    return (sourcePremultiplied && (alpha > kAlphaEpsilon)) ? (colour / alpha) : colour;
}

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
 * @brief The composite pass of a fill result laid out as the fills lay it out, the weights then a
 * red, green and blue fill over extent: w * straight + (1 - w) * fill, times the source's alpha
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

#ifdef NATRON_HAVE_GPU
/**
 * @brief Whether view has a buffer and pixels, with rows long enough for its components.
 **/
bool gpuViewHasPixels(const GpuImageView& view) WARN_UNUSED_RETURN;

/**
 * @brief The float index of pixel (x, y) of view into out, or false when the view exceeds the
 * kernels' 32-bit indices.
 **/
bool gpuViewFloatIndex(const GpuImageView& view,
                       int x,
                       int y,
                       uint32_t* out) WARN_UNUSED_RETURN;

/**
 * @brief The largest erode radius, in pixels, the GPU records: ierodedilate.slang's ellipse
 * arithmetic is in 32-bit integers.
 **/
inline constexpr int kGpuMaxErodeRadius = 255;

/**
 * @brief Whether recordWeightsGpu() records the erosion of radii erodeX and erodeY.
 **/
bool canErodeOnGpu(double erodeX,
                   double erodeY) WARN_UNUSED_RETURN;

/**
 * @brief Records into ctx the GPU twin of computeWeights(): the solid weights over window into
 * weights, window.width() floats a row from the bottom row, from offset 0. weights holds at least
 * window.width() * window.height() floats.
 *
 * source is the source image, whose alpha is component alphaComp, none (0) when that is negative;
 * pixels outside source.bounds have an alpha of 0. matte is the Matte input's image; one with no
 * buffer, or no pixels, is an empty matte, which with matteConnected reads 0 everywhere and
 * otherwise gives no solid pixel. Its components are read as EdgeFillMatte's are, and its
 * pixels outside matte.bounds are 0. The erosion runs through ierodedilate.slang's kernels over
 * window, as computeWeights() clips it to the window.
 *
 * The weights match the CPU's exactly, the luminance and the ramp being computed in float in the
 * same order on both.
 * False, with nothing usable recorded, when a radius exceeds kGpuMaxErodeRadius, a buffer exceeds
 * the kernels' 32-bit indices, or the context refuses a scratch buffer or a dispatch.
 **/
bool recordWeightsGpu(gpu::GpuRecordContext& ctx,
                      const EdgeFillParams& params,
                      const double luma[3],
                      const RectI& window,
                      const GpuImageView& source,
                      int alphaComp,
                      const GpuImageView& matte,
                      const gpu::GpuBuffer& weights,
                      double erodeX,
                      double erodeY,
                      bool matteConnected = false) WARN_UNUSED_RETURN;

/**
 * @brief Records into ctx the edge mask, alpha * (1 - w), into every channel of dst over output:
 * w from weights as recordWeightsGpu() laid them out over window, the alpha component alphaComp of
 * source. Pixels of output outside valid, or outside window, get 0. output lies within dst.bounds.
 * A node renders its mask plane with this by mapping that plane to the source's colour layer in
 * StagedImageEffect::opPassesSourceLayer(), so source holds colour while dst is the mask plane.
 * False when a buffer exceeds the kernels' 32-bit indices or the context refuses a dispatch.
 **/
bool recordEdgeMaskGpu(gpu::GpuRecordContext& ctx,
                       const RectI& window,
                       const gpu::GpuBuffer& weights,
                       const GpuImageView& source,
                       int alphaComp,
                       const RectI& valid,
                       const GpuImageView& dst,
                       const RectI& output) WARN_UNUSED_RETURN;
#endif // NATRON_HAVE_GPU
} // namespace EdgeFillKit

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Filter_EdgeFillKit_h
