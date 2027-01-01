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

#ifndef Engine_Nodes_Filter_ZDefocus_h
#define Engine_Nodes_Filter_ZDefocus_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <algorithm>
#include <cstdint>
#include <functional>
#include <list>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "Engine/EngineFwd.h"
#include "Engine/Nodes/Filter/BokehKernel.h"
#include "Engine/Nodes/Filter/BokehKnobs.h"
#include "Engine/Nodes/Filter/DepthOfField.h"
#include "Engine/Nodes/Filter/FrontFilterKnobs.h"
#include "Engine/Nodes/Filter/LensAberration.h"
#include "Engine/Nodes/Filter/LensCreativeKnobs.h"
#include "Engine/Nodes/Filter/LensTable.h"
#include "Engine/Nodes/Filter/TracedLens.h"
#include "Engine/Nodes/Filter/ZDefocusEdgeSplit.h"
#include "Engine/Nodes/Image/PassExecutor.h"
#include "Engine/Nodes/Image/StagedImageEffect.h"
#include "Engine/Optics/ApertureKnobs.h"
#include "Engine/RectI.h"

#define PLUGINID_NATRON_ZDEFOCUS "ZDefocus"
#define PLUGIN_MAJOR_NATRON_ZDEFOCUS 1

#define kZDefocusParamDepth "depth"
#define kZDefocusParamDepthGain "depthGain"
#define kZDefocusParamDepthBias "depthBias"
#define kZDefocusParamDepthUnits "depthUnits"
#define kZDefocusParamDepthUnitsDistance "distance"
#define kZDefocusParamDepthUnitsInverseDistance "inverseDistance"
#define kZDefocusParamMode "mode"
#define kZDefocusParamModeManual "manual"
#define kZDefocusParamModeLens "lens"
#define kZDefocusParamFocalPlane "focalPlane"
#define kZDefocusParamFocusMethod "focusMethod"
#define kZDefocusParamFocusMethodFocalPlane "focalPlane"
#define kZDefocusParamFocusMethodFilmbackOffset "filmbackOffset"
#define kZDefocusParamFilmbackOffset "filmbackOffset"
#define kZDefocusParamDepthOfField "depthOfField"
#define kZDefocusParamSize "size"
#define kZDefocusParamMaxSize "maxSize"
#define kZDefocusParamSizeScale "sizeScale"
#define kZDefocusParamNearGain "nearGain"
#define kZDefocusParamFarGain "farGain"
#define kZDefocusParamFocalLength "focalLength"
#define kZDefocusParamFStop "fStop"
#define kZDefocusParamFilmFormat "filmFormat"
#define kZDefocusParamFilmBackWidth "filmBackWidth"
#define kZDefocusParamSceneUnit "sceneUnit"
#define kZDefocusParamSceneUnitMillimetres "millimetres"
#define kZDefocusParamSceneUnitCentimetres "centimetres"
#define kZDefocusParamSceneUnitMetres "metres"
#define kZDefocusParamSceneUnitInches "inches"
#define kZDefocusParamSceneUnitFeet "feet"
#define kZDefocusParamFocalPoint "focalPoint"
#define kZDefocusParamLayers "layers"
#define kZDefocusParamAutoLayerStep "autoLayerStep"
#define kZDefocusParamAutoLayerStepHybrid "hybrid"
#define kZDefocusParamAutoLayerStepAbsolute "absolute"
#define kZDefocusParamAutoLayerStepRelative "relative"
#define kZDefocusParamEdgeSplit "edgeSplit"
#define kZDefocusParamEdgeSplitOff "off"
#define kZDefocusParamEdgeSplitSnap "snap"
#define kZDefocusParamEdgeSplitUnmix "unmix"
#define kZDefocusParamFillBehind "fillBehind"
#define kZDefocusParamAspectRatio "aspectRatio"
#define kZDefocusParamKernelType "kernelType"
#define kZDefocusParamKernelTypeDisc "disc"
#define kZDefocusParamKernelTypeBlades "blades"
#define kZDefocusParamKernelTypeImage "image"
#define kZDefocusParamBlades "blades"
#define kZDefocusParamRotation "rotation"
#define kZDefocusParamRoundness "roundness"
#define kZDefocusParamKernelChannel "kernelChannel"
#define kZDefocusParamKernelPrecision "kernelPrecision"
#define kZDefocusParamKernelPrecisionAccurate "accurate"
#define kZDefocusParamKernelPrecisionFast "fast"
#define kZDefocusParamHighlightThreshold "highlightThreshold"
#define kZDefocusParamHighlightGain "highlightGain"
#define kZDefocusParamHighlightGamma "highlightGamma"
#define kZDefocusParamHighlightRolloff "highlightRolloff"
#define kZDefocusParamOutput "output"
#define kZDefocusParamOutputResult "result"
#define kZDefocusParamOutputFocalPlane "focalPlane"
#define kZDefocusParamOutputBlurRadius "blurRadius"
#define kZDefocusParamOutputSlices "slices"
#define kZDefocusParamOutputEdgeSplit "edgeSplit"
#define kZDefocusParamOutputDefocusError "defocusError"
#define kZDefocusParamLensModelProcedural kTracedLensModelProcedural
#define kZDefocusParamLensCharacter kTracedLensParamCharacter
#define kZDefocusParamLensColour kTracedLensParamColour
#define kZDefocusParamClampToLens kTracedLensParamClampToLens
#define kZDefocusParamLensQuality kTracedLensParamQuality
#define kZDefocusParamLensQualityHigh kTracedLensParamQualityHigh
#define kZDefocusParamLensQualityDraft kTracedLensParamQualityDraft

#define kZDefocusInputSource 0
#define kZDefocusInputMask 1
#define kZDefocusInputKernel 2
#define kZDefocusInputAperture 3
#define kZDefocusInputFrontFilter 4

NATRON_NAMESPACE_ENTER

struct DefocusKernelImage;
struct DefocusSideInputs;
struct ZDefocusOccupancy;

/**
 * @brief Whether a CPU render gathers a traced lens's kernels by FFT: where it is estimated to be
 * faster than the runs (Auto), or, for tests comparing the two, always or never.
 **/
enum class ZDefocusFftMode {
    Auto,
    Always,
    Never
};

/// Whether a render gathers one blurred slice's kernels of one lens group by FFT or from runs.
struct ZDefocusSliceChoice {
    int slice = 0;
    int group = 0;
    bool byFft = false;
};

/**
 * @brief For one cell kernel a GPU recording rounded into runs: the steps per octave and octaves
 * of the floor the device's Accurate rounding chose and the centre its runs got, against
 * BokehKernel::tracedChoice() of the CPU's kernel for the same cell and lensCellCentre() of the
 * CPU's runs. gpuRounded is false where the device wrote no choice, as Fast and exact rounding do.
 **/
struct ZDefocusRoundProbe {
    int slice = 0;
    int group = 0;
    int i = 0;
    int j = 0;
    bool gpuRounded = false;
    int gpuSteps = 0;
    int gpuOctaves = 0;
    int cpuSteps = 0;
    int cpuOctaves = 0;
    double gpuCentreX = 0.;
    double gpuCentreY = 0.;
    double cpuCentreX = 0.;
    double cpuCentreY = 0.;
};

/**
 * @brief What the FFT gather of one CPU render did: the slices and the cell kernels it gathered,
 * once per band that reads them, the distinct slice, group and cell those are, the milliseconds
 * that took summed over threads, the scratches it built, their bytes at the most, the most bytes
 * one block's transform needs, and the gather each used, blurred slice and group took, by slice
 * then group.
 **/
struct ZDefocusFftStats {
    std::size_t slices = 0;
    std::size_t cells = 0;
    std::size_t distinctCells = 0;
    double milliseconds = 0.;
    std::size_t scratches = 0;
    std::size_t bytes = 0;
    std::size_t blockBytes = 0;
    std::vector<ZDefocusSliceChoice> choices;
};

/// The Output knob's options, in its order.
enum class ZDefocusOutput {
    Result,
    FocalPlane,
    BlurRadius,
    Slices,
    EdgeSplit,
    DefocusError
};

/**
 * The Auto Layer Step knob's options, in its order: how far apart in blur radius Auto places the
 * slices, 1 px up to kAutoHybridKnee px then kAutoRelativeStep of the radius, 1 px everywhere, or
 * kAutoRelativeStep of the radius everywhere.
 **/
enum class ZDefocusAutoLayerStep {
    Hybrid,
    Absolute,
    Relative
};

struct ZDefocusParams {
    DepthOfFieldParams dof;
    /// The sampled depth becomes depth * depthGain + depthBias, before the depth units apply.
    double depthGain = 1.;
    double depthBias = 0.;
    /// The slices, 0 for as many as the blur's range needs at autoLayerStep's spacing.
    int layers = 0;
    ZDefocusAutoLayerStep autoLayerStep = ZDefocusAutoLayerStep::Hybrid;
    ZDefocusEdgeSplitMode edgeSplit = ZDefocusEdgeSplitMode::Unmix;
    bool fillBehind = true;
    double aspectRatio = 1.;
    BokehShapeParams shape;
    LensAberrationParams lens;
    TracedLensSettings traced;
    BokehHighlight highlight;
    ZDefocusOutput output = ZDefocusOutput::Result;
    /// Whether an Aperture is connected and the kernel is not an image: its map, read at render time, is the shape's mask.
    bool apertureMap = false;
    /// Whether a front filter reads the FrontFilter input: its image, read at render time, is the filter's.
    bool frontFilterImage = false;

    /// Whether the output runs the defocus's gather: Result, and Defocus Error, which reports on it.
    bool gathers() const
    {
        return (output == ZDefocusOutput::Result) || (output == ZDefocusOutput::DefocusError);
    }

    bool adjustsDepth() const
    {
        return (depthGain != 1.) || (depthBias != 0.);
    }

    float adjustedDepth(float raw) const
    {
        return adjustsDepth() ? (raw * (float)depthGain + (float)depthBias) : raw;
    }
};

/// The Blur Radius output of one depth: the signed diameter before Max Size, its size, and the
/// size after Max Size, all in canonical pixels and finite.
struct ZDefocusBlurRadius {
    float signedCoc = 0.f;
    float size = 0.f;
    float cappedSize = 0.f;
};

/**
 * @brief A per-pixel output's class of each raw depth, as a step function of the depth's bits, so
 * that the CPU and the GPU classify a depth with integer comparisons alone and agree at every
 * boundary however each rounds the depth model: invalid for a depth 0 or below, infinite or not a
 * number; otherwise first below starts.front(), and values[i] from starts[i] up to the next start.
 * starts holds positive finite floats' bit patterns, ascending.
 **/
struct ZDefocusDepthClasses {
    uint32_t invalid = 0;
    uint32_t first = 0;
    std::vector<uint32_t> starts;
    std::vector<uint32_t> values;

    uint32_t classOf(float depth) const WARN_UNUSED_RETURN;
};

/// The Blur Radius output's classes of a depth: the circle of confusion before Max Size.
enum class ZDefocusCocClass : uint32_t {
    InfiniteFront,
    Finite,
    InfiniteBehind
};

/**
 * @brief One depth slice at a render's scale: its signed circle of confusion in canonical pixels,
 * as DepthOfField::coc() gives it, and its kernel's radii in pixels.
 *
 * A capped slice stands for the depths whose circle of confusion is past Max Size: its coc and
 * radii are the cap's, but a traced lens draws its shape at the relative defocus of trueCoc, the
 * uncapped circle it stands for, scaled down by shapeScale to the cap.
 **/
struct ZDefocusSlice {
    double coc = 0.;
    double radiusX = 0.;
    double radiusY = 0.;
    bool capped = false;
    double trueCoc = 0.;
    double shapeScale = 1.;

    /// The circle of confusion a pixel is placed among the slices by and the lens shape is looked up at.
    double shapeCoc() const WARN_UNUSED_RETURN
    {
        return capped ? trueCoc : coc;
    }
};

/**
 * @brief A coarse mask over a width x height image cut into square tiles of side tile, columns x
 * rows of them, row by row from the bottom: which tiles hold, or need, anything.
 **/
struct ZDefocusTileMask {
    int tile = 32;
    int width = 0;
    int height = 0;
    int columns = 0;
    int rows = 0;
    std::vector<unsigned char> bits;

    /// Every tile of a width x height image set to value.
    void reset(int tileSide,
               int imageWidth,
               int imageHeight,
               unsigned char value)
    {
        tile = std::max(1, tileSide);
        width = std::max(0, imageWidth);
        height = std::max(0, imageHeight);
        columns = (width + tile - 1) / tile;
        rows = (height + tile - 1) / tile;
        bits.assign((std::size_t)columns * (std::size_t)rows, value);
    }

    bool at(int tx,
            int ty) const WARN_UNUSED_RETURN
    {
        return bits[(std::size_t)ty * (std::size_t)columns + (std::size_t)tx] != 0;
    }
};

/**
 * @brief The offsets from an output pixel to the source pixels a gather reads, x0 .. x1 and
 * y0 .. y1, both inclusive; empty when the gather reads nothing.
 **/
struct ZDefocusReach {
    int x0 = 0;
    int x1 = -1;
    int y0 = 0;
    int y1 = -1;

    bool empty() const WARN_UNUSED_RETURN
    {
        return (x0 > x1) || (y0 > y1);
    }
};

class ZDefocus
    : public StagedImageEffect {
public:
    static EffectInstance* BuildEffect(NodePtr node)
    {
        return new ZDefocus(node);
    }

    explicit ZDefocus(NodePtr node);

    virtual ~ZDefocus();

    virtual const NodeSpec* nodeSpec() const OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual const ImagePipelineSpec& imagePipelineSpec() const OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual std::string getInputHint(int inputNb) const OVERRIDE FINAL WARN_UNUSED_RETURN;

    /**
     * @brief The knobs at time and view; the lens's image width is the width of this effect's
     * output format in canonical pixels.
     **/
    ZDefocusParams getParams(double time, ViewIdx view) const WARN_UNUSED_RETURN;

    /// The settings the lens browser's bokeh preview renders with: a TracedLensPreview.
    std::shared_ptr<const Optics::LensPreviewSettings> lensPreview(const KnobReader& reader) const WARN_UNUSED_RETURN;

    /// The radii, in pixels at context's scale, of a kernel for circle of confusion coc.
    static void radii(const ZDefocusParams& params,
                      const PassContext& context,
                      double coc,
                      double* radiusX,
                      double* radiusY);

    /**
     * @brief radii() for a channel whose circle of confusion is scale times coc, clamped on its
     * own to params' Max Size; a scale of 1 is radii() exactly.
     **/
    static void radii(const ZDefocusParams& params,
                      const PassContext& context,
                      double coc,
                      double scale,
                      double* radiusX,
                      double* radiusY);

    /// How many capped slices a traced lens gets in front of and behind its in-focus one.
    static constexpr int kCappedSlicesFront = 4;
    static constexpr int kCappedSlicesBehind = 3;

    /// Auto's Hybrid step is 1 px of blur radius up to this radius, in canonical pixels.
    static constexpr double kAutoHybridKnee = 16.;
    /// The ratio less 1 between neighbouring slices' blur radii where Auto steps relatively.
    static constexpr double kAutoRelativeStep = 0.05;
    /// The most slices Auto places on one side of focus, which Absolute reaches past 256 px of radius.
    static constexpr int kMaxAutoSlicesPerSide = 256;

    /**
     * @brief How many slices Auto places on a side of focus whose largest blur radius is radius
     * canonical pixels: 0 for none, otherwise at least 1 and at most kMaxAutoSlicesPerSide.
     **/
    static int autoSliceCount(ZDefocusAutoLayerStep step,
                              double radius) WARN_UNUSED_RETURN;

    /**
     * @brief The unsigned circles of confusion of Auto's slices on a side of focus whose largest
     * is side, ascending and ending at side, for a kernel radiusPerCoc canonical pixels of radius
     * per unit of circle of confusion; the slice in focus is not among them. Past the step's knee
     * the slices sit at each whole pixel of radius up to it, then at a constant ratio up to side;
     * otherwise they are spaced evenly in radius.
     **/
    static std::vector<double> autoSideCocs(ZDefocusAutoLayerStep step,
                                            double side,
                                            double radiusPerCoc) WARN_UNUSED_RETURN;

    /**
     * @brief The slices, nearest first, at context's scale: one in focus and the others spread
     * evenly over the circles of confusion in front of it and behind it, in proportion to those
     * ranges, or with Layers at 0 placed by autoSideCocs() on each side that blurs. Empty when no slice blurs at this scale. A traced lens whose Max Size caps some
     * depths' circles adds kCappedSlicesFront and kCappedSlicesBehind capped slices past the
     * outermost one of each side, spread in relative defocus up to its extreme, so that capped
     * blurs keep the shape of their true defocus.
     **/
    static std::vector<ZDefocusSlice> slices(const ZDefocusParams& params,
                                             const PassContext& context) WARN_UNUSED_RETURN;

    /**
     * @brief The signed circle of confusion of a pixel at context's scale, before Max Size, which
     * places the pixel among the slices; or 0 when its kernel, at Max Size, would leave the pixel
     * unchanged.
     **/
    static float pixelCoc(const ZDefocusParams& params,
                          const PassContext& context,
                          const DepthOfField& dof,
                          float depth) WARN_UNUSED_RETURN;

    /**
     * @brief The step function of classify over raw depths: classify's value at every positive
     * finite float, found by bisecting the floats' bit patterns between its changes, which must be
     * monotonic in the depth; invalid is its value at depth 0.
     **/
    static ZDefocusDepthClasses depthClasses(const std::function<uint32_t(float)>& classify) WARN_UNUSED_RETURN;

    /// Each depth's ZDefocusCocClass under dof.
    static ZDefocusDepthClasses blurRadiusClasses(const DepthOfField& dof) WARN_UNUSED_RETURN;

    /// 1 for each depth whose bokeh Max Size limits under dof, else 0.
    static ZDefocusDepthClasses maxSizeClasses(const DepthOfField& dof) WARN_UNUSED_RETURN;

    /// Each depth's sliceOf() its pixelCoc() among slices at context's scale.
    static ZDefocusDepthClasses sliceClasses(const ZDefocusParams& params,
                                             const PassContext& context,
                                             const DepthOfField& dof,
                                             const std::vector<ZDefocusSlice>& slices) WARN_UNUSED_RETURN;

    /**
     * @brief The Blur Radius output of a depth, at full size whatever the render scale, infinite
     * where classes, from blurRadiusClasses(), puts the depth.
     **/
    static ZDefocusBlurRadius blurRadius(const DepthOfField& dof,
                                         const ZDefocusDepthClasses& classes,
                                         float depth) WARN_UNUSED_RETURN;

    /**
     * @brief The slice of slices, nearest first, a pixel's gather weighs most, from its
     * pixelCoc() placed among the slices' shapeCoc(); 0 when there are no slices.
     **/
    static int sliceOf(const std::vector<ZDefocusSlice>& slices,
                       float coc) WARN_UNUSED_RETURN;

    /// The slice of slices, nearest first, in focus: the first whose circle of confusion is not negative.
    static int focusSlice(const std::vector<ZDefocusSlice>& slices) WARN_UNUSED_RETURN;

    /**
     * @brief The Slices output's colour of slice k of slices: white for the slice in focus, else
     * one of eight hues by its distance from that slice, so that neighbours always differ.
     **/
    static void sliceColour(const std::vector<ZDefocusSlice>& slices,
                            int k,
                            float rgb[3]);

    /**
     * @brief The passes' halo in pixels at context's scale: the extent of the largest slice
     * kernel, none for an output other than Result. A traced lens's kernels are cut to
     * tracedCaps() of table, its lens's table, or null when it is not traced.
     **/
    static void halo(const ZDefocusParams& params,
                     const PassContext& context,
                     const std::vector<ZDefocusSlice>& slices,
                     const LensTrace::LensTable* table,
                     int* haloX,
                     int* haloY);

    /**
     * @brief The largest offsets of a traced lens's kernel for a slice of signed circle of
     * confusion coc and thin-lens radii radiusX and radiusY, whose radii at infinity are scaled by
     * infinityScale: where table's reach() puts all but
     * LensTable::kReachTail of the kernel's light. Without a table, the most any table's can be,
     * so that a region found before the lens is traced holds every kernel.
     **/
    static void tracedCaps(const ZDefocusParams& params,
                           const PassContext& context,
                           const LensTrace::LensTable* table,
                           double coc,
                           double radiusX,
                           double radiusY,
                           double infinityScale,
                           int* capX,
                           int* capY);

    /**
     * @brief The side, in full-resolution pixels, of the cells slice's kernels are drawn and
     * gathered over, which the CPU and the GPU share: for a traced lens, lensCellSizeFor() of the
     * lens's cell side and the larger of the slice's radii and, with table, its tracedCaps(); for
     * any other, the lens's cell side.
     **/
    static double sliceCellSize(const ZDefocusParams& params,
                                const PassContext& context,
                                const ZDefocusSlice& slice,
                                const LensTrace::LensTable* table = nullptr) WARN_UNUSED_RETURN;

    /**
     * @brief The runs of a traced lens's kernel for slice in cell (i, j) of lens and channel group
     * group, whose thin-lens radii are r: drawn at the slice's shapeCoc() and cut to its tracedCaps().
     * A capped slice is the true defocus's shape scaled to the cap.
     **/
    static BokehRunCache::Runs tracedSliceRuns(const ZDefocusParams& params,
                                               const PassContext& context,
                                               const LensTrace::LensTable& table,
                                               const LensAberration& lens,
                                               BokehRunCache& cache,
                                               const ZDefocusSlice& slice,
                                               const std::pair<double, double>& r,
                                               int group,
                                               int i,
                                               int j,
                                               const std::function<bool()>& cancelled = {}) WARN_UNUSED_RETURN;

    /// tracedSliceRuns()'s kernel before Kernel Precision rounds it: tracedKernelDense()'s.
    static BokehRunCache::Dense tracedSliceDense(const ZDefocusParams& params,
                                                 const PassContext& context,
                                                 const LensTrace::LensTable& table,
                                                 const LensAberration& lens,
                                                 BokehRunCache& cache,
                                                 const ZDefocusSlice& slice,
                                                 const std::pair<double, double>& r,
                                                 int group,
                                                 int i,
                                                 int j,
                                                 const std::function<bool()>& cancelled = {}) WARN_UNUSED_RETURN;

    /**
     * @brief Whether the GPU records the passes, before any stages' pass: an output other than
     * Result, or slices to gather, a traced lens's with its table. No halo is too wide: the
     * recording fails only on what the device's buffers cannot hold.
     **/
    static bool fitsGpu(const ZDefocusParams& params,
                        const PassContext& context,
                        const LensTrace::LensTable* table = nullptr) WARN_UNUSED_RETURN;

    /**
     * @brief Records the passes for params at context's scale on the GPU over io.domain, reading
     * the depth from io.layerInputs; with lens aberrations over format, every slice's kernel per
     * channel group and cell of io.output, from cache when there is one, and with a traced lens
     * table's kernels, blended across the cells as the CPU does. An Image kernel is shaped from
     * kernelImage. Fails, so that the CPU renders, without a GPU, for an Image kernel without
     * kernelImage, for a traced lens without its table, when a buffer exceeds the kernels' 32-bit
     * indices, or when the lens kernels' runs exceed the upload cap.
     **/
    static StatusEnum recordPassesGpu(const PassGpuIO& io,
                                      const ZDefocusParams& params,
                                      const PassContext& context,
                                      const ImageLayerDesc& depthLayer,
                                      int depthChannel,
                                      const RectI& format,
                                      const std::shared_ptr<BokehRunCache>& cache,
                                      const std::shared_ptr<const LensTrace::LensTable>& table = std::shared_ptr<const LensTrace::LensTable>(),
                                      const DefocusKernelImage* kernelImage = nullptr) WARN_UNUSED_RETURN;

    /**
     * @brief Near the most device bytes recordPassesGpu() allocates for params at context's scale
     * to produce output over domain, with format and table as it gets them: its work buffer and,
     * with a traced lens, its traced builds, batches and table, for only the slices with a cell
     * that output reads when occupancy, the probe's, covers output, on a device whose scratch
     * buffers hold at most maxScratchBytes. What its passes record for the strip planner; 0
     * without a GPU.
     **/
    static std::uint64_t gpuScratchBytes(const ZDefocusParams& params,
                                         const PassContext& context,
                                         const RectI& format,
                                         const LensTrace::LensTable* table,
                                         const RectI& output,
                                         const RectI& domain,
                                         std::uint64_t maxScratchBytes,
                                         const ZDefocusOccupancy* occupancy = nullptr) WARN_UNUSED_RETURN;

    /// What bokehGatherRow() of runs reads around each pixel.
    static ZDefocusReach runsReach(const std::vector<BokehRun>& runs) WARN_UNUSED_RETURN;

    /// What a kernel reading at most radiusX and radiusY pixels, or a traced one cut to caps of those, reads.
    static ZDefocusReach radiusReach(int radiusX,
                                     int radiusY) WARN_UNUSED_RETURN;

    /**
     * @brief Into needed, over occupied's image and tiles, the tiles where a gather reading reach
     * around each pixel, under edgeMode, reads any of occupied's tiles. A gather everywhere else
     * reads only zeros, and so gives exactly 0.
     **/
    static void neededTiles(const ZDefocusTileMask& occupied,
                            const ZDefocusReach& reach,
                            EdgeMode edgeMode,
                            ZDefocusTileMask* needed);

    /**
     * @brief Whether CPU renders skip the kernels and gathers of tiles neededTiles() leaves out,
     * on unless a test turns it off to compare with renders that gather everywhere.
     **/
    static bool tileSkipping() WARN_UNUSED_RETURN;
    static void setTileSkipping(bool skip);

    /**
     * @brief Whether GPU traced builds that skip tiles run the spot mesh's sums and splat over
     * the kernels drawn alone, on unless a test turns it off to compare with dispatches over every
     * kernel of the build.
     **/
    static bool gpuMeshLists() WARN_UNUSED_RETURN;
    static void setGpuMeshLists(bool listed);

    /**
     * @brief The FFT gather's mode, Auto unless NATRON_ZDEFOCUS_FFT is "always" or "never" or a
     * test sets it.
     **/
    static ZDefocusFftMode fftMode() WARN_UNUSED_RETURN;
    static void setFftMode(ZDefocusFftMode mode);

    /**
     * @brief Whether a traced kernel's gather of fftCost per pixel goes by FFT rather than over
     * its runs, which read about runs per pixel: in Auto, when fftCost is lower.
     **/
    static bool useFftGather(double runs,
                             double fftCost) WARN_UNUSED_RETURN;

    /**
     * @brief Whether a slice's kernels of one group, capped at capX x capY, gather by FFT rather
     * than over runs: in Auto, where useFftGather() finds it cheaper for the kernel of the cell at
     * the format's centre, which dense and runs build, so that every window of a frame chooses
     * alike. The GPU uses it only outside Auto or where the host builds the kernels. The FFT pays
     * per piece of a cell's blend that a band of the CPU gather holds, each piece padded by the
     * whole kernel; the runs pay for rounding the kernel as well as for reading it. The caps, then the dense kernel's rows and taps, bound the
     * runs, so the runs are only built where those leave it open.
     **/
    static bool tracedGathersByFft(const LensAberration& lens,
                                   int formatWidth,
                                   int formatHeight,
                                   int capX,
                                   int capY,
                                   const std::function<BokehRunCache::Dense()>& dense,
                                   const std::function<BokehRunCache::Runs()>& runs) WARN_UNUSED_RETURN;

    /**
     * @brief Whether the run gather of a traced kernel reads its exact weights rather than those
     * Kernel Precision rounds, on both devices; off unless a test compares it with the FFT gather.
     **/
    static bool exactTracedRuns() WARN_UNUSED_RETURN;
    static void setExactTracedRuns(bool exact);

    /**
     * @brief The bytes of host-built traced runs, those of aperture layers the device cannot
     * draw, a GPU frame's run table may hold before it leaves the frame to the CPU: UINT64_MAX,
     * the device's scratch, unless a test sets it.
     **/
    static std::uint64_t gpuRunTableBudget() WARN_UNUSED_RETURN;
    static void setGpuRunTableBudget(std::uint64_t bytes);

    /**
     * @brief The bytes of traced kernels, lookups and queries one GPU FFT build may hold, past
     * which a slice builds its kernels a few held rows at a time: UINT64_MAX, 256 MiB or a
     * quarter of the device's scratch when less, unless a test sets it. A build always holds
     * three rows.
     **/
    static std::uint64_t gpuFftBuildBudget() WARN_UNUSED_RETURN;
    static void setGpuFftBuildBudget(std::uint64_t bytes);

    /**
     * @brief The bytes a traced GPU gather's buffers ahead of its FFT and run builds may take
     * before its per-cell work starts, past which it records nothing, with "work-estimate": the
     * region runs again as shorter strips when the thinnest strip's buffers would fit, and falls
     * back to the CPU otherwise. UINT64_MAX, the device's scratch, unless a test sets it.
     **/
    static std::uint64_t gpuWorkEstimateBudget() WARN_UNUSED_RETURN;
    static void setGpuWorkEstimateBudget(std::uint64_t bytes);

    /**
     * @brief The widest and tallest piece, in taps, of a kernel one GPU transform convolves: 0,
     * as wide as the largest transform leaves room for, unless a test narrows it so that small
     * kernels split into pieces as kernels past the largest transform do.
     **/
    static int gpuFftKernelPiece() WARN_UNUSED_RETURN;
    static void setGpuFftKernelPiece(int taps);

    /**
     * @brief Whether a GPU frame estimates its host-built traced run table from a few kernels
     * before it builds them all, on unless a test turns it off to reach a table found too big
     * only while it is built.
     **/
    static bool gpuRunTableEstimates() WARN_UNUSED_RETURN;
    static void setGpuRunTableEstimates(bool on);

    /**
     * @brief Whether the GPU rounds traced kernels into runs in single precision even on a device
     * with shaderFloat64, as a device without it does; off unless a test reaches that variant.
     **/
    static bool gpuRoundSinglePrecision() WARN_UNUSED_RETURN;
    static void setGpuRoundSinglePrecision(bool single);

    /// What the last CPU render that gathered a traced lens did of the FFT gather.
    static ZDefocusFftStats lastFftStats() WARN_UNUSED_RETURN;

    /// Why the last GPU recording of a gather left the frame to the CPU, empty when it recorded.
    static std::string lastGpuFallback() WARN_UNUSED_RETURN;

    /// The cell kernels the last GPU recording of a gather gathers by FFT, 0 when it left the frame to the CPU.
    static std::uint64_t lastGpuFftCells() WARN_UNUSED_RETURN;

    /// The traced builds the last GPU recording of a gather made for its FFT cells, 0 when it left the frame to the CPU.
    static std::uint64_t lastGpuFftBuilds() WARN_UNUSED_RETURN;

    /// The kernel pieces, over every FFT cell, the last GPU recording of a gather convolved with, 0 when it left the frame to the CPU.
    static std::uint64_t lastGpuFftKernelPieces() WARN_UNUSED_RETURN;

    /// The blocks, over every FFT cell and piece, the last GPU recording of a gather convolved, and the batches it recorded them in, 0 when it left the frame to the CPU.
    static std::uint64_t lastGpuFftBlocks() WARN_UNUSED_RETURN;
    static std::uint64_t lastGpuFftBatches() WARN_UNUSED_RETURN;

    /// The run kernels the last GPU recording of a gather asked the host to build, cache hits included, whether or not it recorded.
    static std::uint64_t lastGpuHostKernels() WARN_UNUSED_RETURN;

    /// The probe kernels, one per blurred slice and group, the last GPU recording of a traced gather asked the host to build for its FFT-or-runs choice, whether or not it recorded.
    static std::uint64_t lastGpuProbeKernels() WARN_UNUSED_RETURN;

    /// The bytes the last GPU recording of a traced gather estimated its buffers ahead of the FFT and run builds at, and those of its thinnest strip, whether or not it recorded; 0 when it stopped before the estimate.
    static std::uint64_t lastGpuWorkEstimate() WARN_UNUSED_RETURN;
    static std::uint64_t lastGpuThinnestWorkEstimate() WARN_UNUSED_RETURN;

    /// The device scratch bytes the last GPU recording of a gather allocated, and those gpuScratchBytes() expected of it, whether or not it recorded.
    static std::uint64_t lastGpuScratchBytes() WARN_UNUSED_RETURN;
    static std::uint64_t lastGpuScratchEstimate() WARN_UNUSED_RETURN;

    /// The traced kernels the last GPU recording of a gather built and rounded into runs on the device, 0 when it left the frame to the CPU.
    static std::uint64_t lastGpuRoundedKernels() WARN_UNUSED_RETURN;

    /**
     * @brief The rounding variants the last GPU recording of a gather ran, comma separated in
     * the order fast_f64, fast_f32, accurate_f64, accurate_f32, exact_f64, exact_f32; empty when
     * it rounded nothing or left the frame to the CPU.
     **/
    static std::string lastGpuRoundVariant() WARN_UNUSED_RETURN;

    /**
     * @brief The gather the last GPU recording of a traced gather chose for each blurred slice and
     * group, by slice then group, empty when it left the frame to the CPU. Given the probe's
     * occupancy it chooses, as the CPU does, only for the slices a pixel uses; without it, for
     * every slice.
     **/
    static std::vector<ZDefocusSliceChoice> lastGpuSliceChoices() WARN_UNUSED_RETURN;

    /**
     * @brief With probes on, which only tests turn on, each GPU recording also reads back what its
     * device rounding chose for every run kernel and builds the CPU's choice for the same cells.
     * Turning them off drops what the last recording left.
     **/
    static void setGpuRoundProbes(bool on);

    /// The probes of the last GPU recording with probes on, by slice, group and build, once the device has run it; empty when it rounded nothing.
    static std::vector<ZDefocusRoundProbe> lastGpuRoundProbes() WARN_UNUSED_RETURN;

    /**
     * @brief With phase times on, as with NATRON_ZDEFOCUS_STATS set, each GPU recording of a
     * gather stamps the device's clock between its phases and reads the stamps once the device has
     * run the work. Turning them on or off drops what the last recording left.
     **/
    static void setGpuPhaseTimes(bool on);

    /// The device milliseconds by phase of the last timed GPU recording of a gather, then "total"; empty when its work did not all run or the device keeps no timestamps.
    static std::vector<std::pair<std::string, double>> lastGpuPhaseTimes() WARN_UNUSED_RETURN;

    /// The cell kernels every CPU render has gathered by FFT so far.
    static std::uint64_t fftCellsGathered() WARN_UNUSED_RETURN;

    /// Whether a render of params reads the Aperture, FrontFilter or, with kernelConnected, Kernel input.
    static bool readsSideInputs(const ZDefocusParams& params,
                                bool kernelConnected) WARN_UNUSED_RETURN;

    /// The slices with a cell the gathers of the last traced CPU render read, and those cells.
    static std::uint64_t lastOccupiedSlices() WARN_UNUSED_RETURN;
    static std::uint64_t lastOccupiedCells() WARN_UNUSED_RETURN;

    /// The slices with a traced cell the last GPU recording of a gather kept, and those cells, by FFT or runs; 0 when it left the frame to the CPU.
    static std::uint64_t lastGpuOccupiedSlices() WARN_UNUSED_RETURN;
    static std::uint64_t lastGpuOccupiedCells() WARN_UNUSED_RETURN;

    // While a side input, or with the traced lens Source, is connected: its probe reads the side inputs the params at
    // the task's time use on the CPU, before the render, and for a traced GPU recording which cells the region reads.
    // The lens model is not animatable, so the traced answers hold at every time.
    virtual bool offersRenderContinuation() const OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual bool supportsRenderContinuationOnGpu() const OVERRIDE FINAL WARN_UNUSED_RETURN;
    // The Aperture, FrontFilter and Kernel inputs, and with the traced lens Source.
    virtual bool renderContinuationReadsInput(int inputNb) const OVERRIDE FINAL WARN_UNUSED_RETURN;
    // No requests; the side inputs, read as the render reads them, and the traced occupancy as the state.
    virtual bool getRenderContinuation(const RenderContinuationArgs& args,
                                       RenderContinuation* continuation) OVERRIDE FINAL WARN_UNUSED_RETURN;

    virtual bool readsGpuInput(int inputNb,
                               const ImageLayerDesc& plane,
                               double time,
                               ViewIdx view) const OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual GpuWeight gpuWeight(double time,
                                ViewIdx view,
                                unsigned int mipmapLevel) const OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual bool getGpuExtraInputLayers(int inputNb,
                                        const ImageLayerDesc& plane,
                                        double time,
                                        ViewIdx view,
                                        std::vector<ImageLayerDesc>* layers) const OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual void addInputLayersNeeded(double time,
                                      ViewIdx view,
                                      const std::list<ImageLayerDesc>& producedPlanes,
                                      EffectInstance::ComponentsNeededMap* comps) OVERRIDE FINAL;

protected:
    virtual void getRegionsOfInterest(double time,
                                      const RenderScale& scale,
                                      const RectD& outputRoD,
                                      const RectD& renderWindow,
                                      ViewIdx view,
                                      RoIMap* ret) OVERRIDE FINAL;
    virtual bool getInputLayersRead(int inputNb,
                                    double time,
                                    ViewIdx view,
                                    std::list<ImageLayerDesc>* layers) OVERRIDE FINAL;

private:
    virtual void initializeKnobs() OVERRIDE FINAL;
    virtual void onEffectCreated(bool mayCreateFileDialog,
                                 const CreateNodeArgs& args) OVERRIDE FINAL;
    virtual void onKnobsLoaded() OVERRIDE FINAL;
    virtual void onInputChanged(int inputNo) OVERRIDE FINAL;
    virtual void onCurrentFrameMetadataChanged(const NodeMetadata& metadata) OVERRIDE FINAL;
    virtual bool knobChanged(KnobI* k,
                             ValueChangedReasonEnum reason,
                             ViewSpec view,
                             double time,
                             bool originatedFromMainThread) OVERRIDE FINAL;
    virtual bool isOpIdentity(double time,
                              const RenderScale& scale,
                              const RectI& roi,
                              ViewIdx view) OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual StatusEnum renderOp(const RenderActionArgs& args,
                                const StagePlan& plan) OVERRIDE FINAL WARN_UNUSED_RETURN;

    /**
     * @brief renderOp() with probedInputs, when not null, as the side inputs; with occupancy, only
     * up to the occupancy passes of a traced Result render, into occupancy, writing no output.
     **/
    StatusEnum renderResult(const RenderActionArgs& args,
                            const StagePlan& plan,
                            const std::shared_ptr<const DefocusSideInputs>& probedInputs,
                            ZDefocusOccupancy* occupancy) WARN_UNUSED_RETURN;

    /// Runs list over the scratch rendered runs over, filled from the source of args, into occupancy.
    StatusEnum runOccupancyPasses(const RenderActionArgs& args,
                                  const StagePlan& plan,
                                  const PassList& list,
                                  const PassList& rendered,
                                  ZDefocusOccupancy* occupancy) WARN_UNUSED_RETURN;

    /// The Filmback Offset knob's value when a lens of mode focuses by it, NaN otherwise.
    double filmbackOffsetMm(const KnobReader& reader,
                            DepthOfFieldMode mode) const WARN_UNUSED_RETURN;

    /// The occupancy of the traced Result render of args.roi, the probe's; null when it fails or is cancelled.
    std::shared_ptr<const ZDefocusOccupancy> probeOccupancy(const RenderContinuationArgs& args,
                                                            const std::shared_ptr<const DefocusSideInputs>& inputs);

    /// Whether the lens the render uses is the traced one.
    bool tracedLensChosen() const WARN_UNUSED_RETURN;
    /// Whether the probe reads Source for the occupancy a GPU recording of the traced Result uses.
    bool probesTracedOccupancy() const WARN_UNUSED_RETURN;
    /// Only the Result output is masked and mixed; the debug outputs always show their full value.
    virtual bool appliesMaskMix(double time,
                                ViewIdx view) const OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual PassList opPasses(double time,
                              ViewIdx view,
                              const RenderScale& scale) const OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual PassList opPassesAfterContinuation(double time,
                                               ViewIdx view,
                                               const RenderScale& scale,
                                               const std::shared_ptr<const void>& continuationState) const OVERRIDE FINAL WARN_UNUSED_RETURN;

    /// Where the frame sits for the traced lens's image stages.
    TracedStageGeometry stageGeometry(double time,
                                      ViewIdx view,
                                      const PassContext& context) const WARN_UNUSED_RETURN;

    bool isImageKernel(double time, ViewIdx view) const WARN_UNUSED_RETURN;
    /// Whether the Output gathers, Result or Defocus Error, and so reads the Kernel.
    bool gathersAt(double time, ViewIdx view) const WARN_UNUSED_RETURN;
    /**
     * @brief Whether params' output is Defocus Error with nothing to gather, no slice blurring or an
     * Image kernel unconnected, so that it is computed per pixel, as the other views are.
     **/
    bool defocusErrorPerPixel(const ZDefocusParams& params,
                              const PassContext& context) const WARN_UNUSED_RETURN;
    bool resolveKernelChannel(double time,
                              ViewIdx view,
                              ImageLayerDesc* layer,
                              int* channel) const WARN_UNUSED_RETURN;
    /// The layer and channel of the Source input the Depth knob selects there.
    bool resolveDepthChannel(double time,
                             ViewIdx view,
                             ImageLayerDesc* layer,
                             int* channel) const WARN_UNUSED_RETURN;

    /**
     * @brief The Kernel input's channel at scale over its region of definition, null when it is
     * missing, too large or black; *empty is set when that leaves a connected Kernel without a
     * kernel. Null, with *empty clear, when cancelled() returned true while it was read.
     **/
    StatusEnum readKernelImage(double time,
                               ViewIdx view,
                               const RenderScale& scale,
                               const std::function<bool()>& cancelled,
                               std::shared_ptr<const DefocusKernelImage>* image,
                               bool* empty);

    /// The kernel of every slice, those of image for an Image kernel, the single tap without one.
    void buildKernels(const ZDefocusParams& params,
                      const std::vector<ZDefocusSlice>& slices,
                      const DefocusKernelImage* image,
                      std::vector<std::shared_ptr<const BokehKernel>>* kernels);

    /**
     * @brief Reads into inputs what a render of params at scale takes from the side inputs, and
     * completes params with it; posts or takes back the lens error and the kernel warning as the
     * render does.
     **/
    StatusEnum readSideInputs(double time,
                              ViewIdx view,
                              const RenderScale& scale,
                              ZDefocusParams* params,
                              DefocusSideInputs* inputs);

    /// Sets the Focal Plane to the depth under the Focal Point, rendered on this thread.
    void sampleFocalPoint(double time);

    void setKernelWarning(const std::string& message);
    void refreshKernelWarning();
    /// As Defocus::refreshFocusWarning(), in the scene's unit.
    void refreshFocusWarning(double time,
                             ViewIdx view);

    /// Enables the lens knobs that apply under the Lens Model and Kernel Type.
    void refreshLensKnobs();
    // What the Lens Diagram draws at time; invalid without a traced lens.
    Optics::LensDiagramData lensDiagramData(double time) const WARN_UNUSED_RETURN;

    /// Film Back Width is editable only under the Custom Film Format.
    void refreshFilmFormat();

    /// Focal Plane and the Focal Point follow the Focus Method; Filmback Offset applies in Lens mode.
    void refreshFocusMethod();

    KnobChannelSelectWPtr _depth;
    KnobDoubleWPtr _depthGain;
    KnobDoubleWPtr _depthBias;
    KnobChoiceWPtr _depthUnits;
    KnobChoiceWPtr _mode;
    KnobDoubleWPtr _focalPlane;
    KnobChoiceWPtr _focusMethod;
    KnobDoubleWPtr _filmbackOffset;
    KnobDoubleWPtr _depthOfField;
    KnobDoubleWPtr _size;
    KnobDoubleWPtr _maxSize;
    KnobDoubleWPtr _sizeScale;
    KnobDoubleWPtr _nearGain;
    KnobDoubleWPtr _farGain;
    KnobDoubleWPtr _focalLength;
    KnobDoubleWPtr _fStop;
    KnobChoiceWPtr _filmFormat;
    KnobDoubleWPtr _filmBackWidth;
    KnobChoiceWPtr _sceneUnit;
    KnobDoubleWPtr _focalPoint;
    KnobIntWPtr _layers;
    KnobChoiceWPtr _autoLayerStep;
    KnobChoiceWPtr _edgeSplit;
    KnobBoolWPtr _fillBehind;
    KnobDoubleWPtr _aspectRatio;
    KnobChoiceWPtr _kernelType;
    KnobChoiceWPtr _kernelPrecision;
    KnobIntWPtr _blades;
    KnobDoubleWPtr _rotation;
    KnobDoubleWPtr _roundness;
    KnobChannelSelectWPtr _kernelChannel;
    KnobDoubleWPtr _highlightThreshold;
    KnobDoubleWPtr _highlightGain;
    KnobDoubleWPtr _highlightGamma;
    KnobDoubleWPtr _highlightRolloff;
    KnobChoiceWPtr _output;
    BokehKnobs _bokehKnobs;
    LensCreativeKnobs _creativeKnobs;
    FrontFilterKnobs _frontFilterKnobs;
    Optics::ApertureKnobs _apertureKnobs;
    TracedLensKnobs _tracedLensKnobs;
    TracedLensError _lensError;
    SideInputReadCaches _sideInputCaches;

    struct KernelCache;
    std::unique_ptr<KernelCache> _kernelCache;
    std::shared_ptr<BokehRunCache> _runCache;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Filter_ZDefocus_h
