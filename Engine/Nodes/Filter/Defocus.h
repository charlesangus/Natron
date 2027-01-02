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

#ifndef Engine_Nodes_Filter_Defocus_h
#define Engine_Nodes_Filter_Defocus_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <functional>
#include <limits>
#include <list>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "Engine/EngineFwd.h"
#include "Engine/Nodes/Filter/BokehKernel.h"
#include "Engine/Nodes/Filter/BokehKnobs.h"
#include "Engine/Nodes/Filter/FrontFilterKnobs.h"
#include "Engine/Nodes/Filter/LensAberration.h"
#include "Engine/Nodes/Filter/LensCreativeKnobs.h"
#include "Engine/Nodes/Filter/LensTable.h"
#include "Engine/Nodes/Filter/TracedLens.h"
#include "Engine/Nodes/Image/PassExecutor.h"
#include "Engine/Nodes/Image/StagedImageEffect.h"
#include "Engine/Optics/ApertureKnobs.h"
#include "Engine/RectI.h"

#define PLUGINID_NATRON_DEFOCUS "Defocus"
#define PLUGIN_MAJOR_NATRON_DEFOCUS 1

#define kDefocusParamSize "size"
#define kDefocusParamAspectRatio "aspectRatio"
#define kDefocusParamKernelType "kernelType"
#define kDefocusParamKernelTypeDisc "disc"
#define kDefocusParamKernelTypeBlades "blades"
#define kDefocusParamKernelTypeImage "image"
#define kDefocusParamBlades "blades"
#define kDefocusParamRotation "rotation"
#define kDefocusParamRoundness "roundness"
#define kDefocusParamKernelChannel "kernelChannel"
#define kDefocusParamHighlightThreshold "highlightThreshold"
#define kDefocusParamHighlightGain "highlightGain"
#define kDefocusParamHighlightGamma "highlightGamma"
#define kDefocusParamHighlightRolloff "highlightRolloff"
#define kDefocusParamFocusSide "focusSide"
#define kDefocusParamFocusSideBehind "behind"
#define kDefocusParamFocusSideInFront "inFront"
#define kDefocusParamRelativeDefocus "relativeDefocus"
#define kDefocusParamSizeFromLens "sizeFromLens"
#define kDefocusParamSizeScale "sizeScale"
#define kDefocusParamFocalLength "focalLength"
#define kDefocusParamFStop "fStop"
#define kDefocusParamFilmFormat "filmFormat"
#define kDefocusParamFilmBackWidth "filmBackWidth"
#define kDefocusParamFocusMethod "focusMethod"
#define kDefocusParamFocusMethodFocalPlane "focalPlane"
#define kDefocusParamFocusMethodFilmbackOffset "filmbackOffset"
#define kDefocusParamFilmbackOffset "filmbackOffset"
#define kDefocusParamFocusDistance "focusDistance"
#define kDefocusParamObjectDistance "objectDistance"
#define kDefocusParamLensModelProcedural kTracedLensModelProcedural
#define kDefocusParamLensQuality kTracedLensParamQuality
#define kDefocusParamLensQualityDraft kTracedLensParamQualityDraft

// Input indices.
#define kDefocusInputSource 0
#define kDefocusInputMask 1
#define kDefocusInputKernel 2
#define kDefocusInputAperture 3
#define kDefocusInputFrontFilter 4

NATRON_NAMESPACE_ENTER

struct DefocusParams {
    // The bokeh's diameter in pixels, and its width over its height.
    double size = 0.;
    double aspectRatio = 1.;
    BokehShapeParams shape;
    BokehHighlight highlight;
    LensAberrationParams lens;
    // A traced lens's kernels differ in front of the focus and behind it.
    bool inFront = false;
    // The diameter a point at infinity blurs to, which a traced lens's defocus is relative to; <= 0
    // when unknown.
    double cocAtInfinity = 0.;
    // Whether size is the Manual Size rather than the lens's: with a traced lens, the size of the
    // whole on-axis kernel, aberrations included.
    bool manualSize = false;
    // The factor a traced kernel's radii, at infinity too, are drawn at so that a manual size
    // bounds its on-axis kernel's whole extent (tracedManualSizeScale()); 1 until
    // scaleToManualSize() has a table.
    double tracedScale = 1.;
    TracedLensSettings traced;
    // With a manual size, the table is built by the focus a Filmback Offset gives, so the build
    // cannot see an offset that puts the sensor inside the lens: the offset it is held at then,
    // else NaN.
    double sensorHeldOffsetMm = std::numeric_limits<double>::quiet_NaN();
    /// Whether an Aperture is connected and the kernel is not an image: its map, read at render time, is the shape's mask.
    bool apertureMap = false;
    /// Whether a front filter reads the FrontFilter input: its image, read at render time, is the filter's.
    bool frontFilterImage = false;
};

/// An Image kernel's channel, width x height floats.
struct DefocusKernelImage {
    std::vector<float> values;
    int width = 0;
    int height = 0;
};

/**
 * @brief What a render of Defocus or ZDefocus takes from its Aperture, FrontFilter and Kernel
 * inputs, read on the CPU: by the render itself, and by the probe of its render continuation,
 * which hands it to the GPU path.
 **/
struct DefocusSideInputs {
    // The Aperture map, null without one.
    std::shared_ptr<const BokehApertureMap> mask;
    // The front filter's image, when the params read one.
    BokehFrontFilter frontFilter;
    // The Image kernel's channel; null when it is missing, empty, too large or black.
    std::shared_ptr<const DefocusKernelImage> kernelImage;
    // Whether the Image kernel posts the empty warning.
    bool kernelEmpty = false;
    // The traced lens's table under the params the inputs complete; null without a traced lens.
    std::shared_ptr<const LensTrace::LensTable> table;
    // The traced lens's image stages under the same params; null without a table.
    std::shared_ptr<const LensTrace::LensStages> stages;
    // The scale the inputs were read at.
    RenderScale scale;
    // The aperture or the front filter blocks all light, or the lens cannot be traced: the image is passed through.
    bool passThrough = false;
    // The render was aborted while the inputs were read, and what they hold is incomplete.
    bool cancelled = false;
    // The params at the probe's time and view read no side input, so the probe read nothing: the render takes the
    // path it takes with the side inputs disconnected.
    bool noneNeeded = false;
};

class Defocus
    : public StagedImageEffect {
public:
    static EffectInstance* BuildEffect(NodePtr node)
    {
        return new Defocus(node);
    }

    explicit Defocus(NodePtr node);

    virtual ~Defocus();

    virtual const NodeSpec* nodeSpec() const OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual const ImagePipelineSpec& imagePipelineSpec() const OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual std::string getInputHint(int inputNb) const OVERRIDE FINAL WARN_UNUSED_RETURN;

    DefocusParams getParams(double time, ViewIdx view) const WARN_UNUSED_RETURN;

    /// The settings the lens browser's bokeh preview renders with: a TracedLensPreview.
    std::shared_ptr<const Optics::LensPreviewSettings> lensPreview(const KnobReader& reader) const WARN_UNUSED_RETURN;

    /**
     * @brief The kernel's radii in pixels at context's scale: size and its aspect ratio halved,
     * horizontally divided by the pixel aspect ratio.
     **/
    static void radii(const DefocusParams& params,
                      const PassContext& context,
                      double* radiusX,
                      double* radiusY);

    /// The radii of a channel whose circle of confusion chromatic aberration scales by scale; a
    /// traced kernel's at params' tracedScale.
    static void radii(const DefocusParams& params,
                      const PassContext& context,
                      double scale,
                      double* radiusX,
                      double* radiusY);

    /// A traced lens's defocus relative to a point at infinity's, negative in front of the focus.
    static double tracedDefocus(const DefocusParams& params) WARN_UNUSED_RETURN;

    /**
     * @brief Sets params' tracedScale from table for a traced kernel of manual size, so that the
     * kernel keeps its optics' shape and its on-axis kernel's whole extent is the size; leaves any
     * other params, and any without a table, alone.
     **/
    static void scaleToManualSize(DefocusParams* params,
                                  const LensTrace::LensTable* table);

    /// The traced kernel's radii at infinity in pixels at context's scale, tracedScale included.
    static void radiiAtInfinity(const DefocusParams& params,
                                const PassContext& context,
                                double* radiusX,
                                double* radiusY);

    /// Whether params' kernel at channel scale scale is an identity, judged at its whole size.
    static bool sharp(const DefocusParams& params,
                      const PassContext& context,
                      double scale) WARN_UNUSED_RETURN;

    /**
     * @brief The halo of params' kernels at context's scale: the extent of the largest channel's
     * radii under the lens aberrations or, with a traced lens, where table puts its kernels' light,
     * the extent of the largest radius without a table. 0 for an identity radius.
     **/
    static void halo(const DefocusParams& params,
                     const PassContext& context,
                     const LensTrace::LensTable* table,
                     int* haloX,
                     int* haloY);

    /**
     * @brief The passes for params at context's scale gathering with kernel over window, the
     * render window; kernel's halo must not exceed halo()'s. With no kernel, the passes have no
     * work and only carry halo() and the growth, as the region actions need. No pass at all for an
     * identity radius.
     **/
    static PassList passes(const DefocusParams& params,
                           const PassContext& context,
                           const std::shared_ptr<const BokehKernel>& kernel,
                           const RectI& window,
                           const LensTrace::LensTable* table = nullptr) WARN_UNUSED_RETURN;

    /**
     * @brief The passes for params at context's scale over window with the lens aberrations of
     * lens: per channel group and cell (i, j) of lens's grid, the runs kernel() gives, built a row
     * of cells at a time, within halo() for table. kernel() may wait on another thread's build
     * until its cancelled answers true, when it gives null.
     **/
    static PassList lensPasses(const DefocusParams& params,
                               const PassContext& context,
                               const LensAberration& lens,
                               const std::function<BokehRunCache::Runs(int group, int i, int j, const std::function<bool()>& cancelled)>& kernel,
                               const RectI& window,
                               const LensTrace::LensTable* table = nullptr) WARN_UNUSED_RETURN;

    /**
     * @brief Whether the GPU records passes(), before any stages' pass: a kernel, a traced lens's
     * with its table, whose halo, that of the largest channel's radii under the lens
     * aberrations or where table puts its kernels' light, is within the GPU kernels' cap.
     **/
    static bool fitsGpu(const DefocusParams& params,
                        const PassList& passes,
                        const LensTrace::LensTable* table = nullptr) WARN_UNUSED_RETURN;

    /**
     * @brief Records passes() for params at context's scale on the GPU over io.domain; with lens
     * aberrations over format, each group's kernel per cell of io.output, from cache when there is
     * one, and with a traced lens table's kernels, blended across the cells as the CPU does. An
     * Image kernel is shaped from kernelImage. Fails, so that the CPU renders, without a GPU, for an
     * Image kernel without kernelImage, for a traced lens without its table, when a buffer exceeds
     * the kernels' 32-bit indices, or when the lens kernels' runs exceed the upload cap.
     **/
    static StatusEnum recordPassesGpu(const PassGpuIO& io,
                                      const DefocusParams& params,
                                      const PassContext& context,
                                      const RectI& format,
                                      const std::shared_ptr<BokehRunCache>& cache,
                                      const std::shared_ptr<const LensTrace::LensTable>& table = std::shared_ptr<const LensTrace::LensTable>(),
                                      const DefocusKernelImage* kernelImage = nullptr) WARN_UNUSED_RETURN;

    /**
     * @brief Completes params with what inputs read: the Aperture map as the shape's mask, whose
     * mean light tints the traced lens's stages, and, when params read a front filter image, that
     * image in the filter or, under Pupil Phase, in the table's phase term.
     **/
    static void applySideInputs(const DefocusSideInputs& inputs,
                                bool frontFilterImage,
                                BokehShapeParams* shape,
                                TracedLensSettings* traced);

    /// Whether a render of params reads the Aperture, FrontFilter or, with kernelConnected, Kernel input.
    static bool readsSideInputs(const DefocusParams& params,
                                bool kernelConnected) WARN_UNUSED_RETURN;

    /**
     * @brief The texts of the warnings an Image kernel posts while the Kernel input is
     * disconnected, and while its channel is empty or black.
     **/
    static std::string kernelNotConnectedMessage() WARN_UNUSED_RETURN;
    static std::string kernelEmptyMessage() WARN_UNUSED_RETURN;
    /// The error an Aperture map that passes no light in any channel posts.
    static std::string apertureBlocksAllMessage() WARN_UNUSED_RETURN;
    /// The error a front filter image that passes no light in any channel posts.
    static std::string frontFilterBlocksAllMessage() WARN_UNUSED_RETURN;

    // The Kernel, Aperture and FrontFilter inputs are never read on the GPU.
    virtual bool readsGpuInput(int inputNb,
                               const ImageLayerDesc& plane,
                               double time,
                               ViewIdx view) const OVERRIDE FINAL WARN_UNUSED_RETURN;

    virtual GpuWeight gpuWeight(double time,
                                ViewIdx view,
                                unsigned int mipmapLevel) const OVERRIDE FINAL WARN_UNUSED_RETURN;

    // While a side input is connected: its probe reads those the params at the task's time use on the CPU, before the
    // render.
    virtual bool offersRenderContinuation() const OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual bool supportsRenderContinuationOnGpu() const OVERRIDE FINAL WARN_UNUSED_RETURN;
    // The Aperture, FrontFilter and Kernel inputs only.
    virtual bool renderContinuationReadsInput(int inputNb) const OVERRIDE FINAL WARN_UNUSED_RETURN;
    // No requests; the side inputs, read as the render reads them, as the state.
    virtual bool getRenderContinuation(const RenderContinuationArgs& args,
                                       RenderContinuation* continuation) OVERRIDE FINAL WARN_UNUSED_RETURN;

protected:
    // The Kernel input over its whole region of definition.
    virtual void getRegionsOfInterest(double time,
                                      const RenderScale& scale,
                                      const RectD& outputRoD,
                                      const RectD& renderWindow,
                                      ViewIdx view,
                                      RoIMap* ret) OVERRIDE FINAL;

    // The layer the Kernel Channel resolves in, while the kernel type is Image.
    virtual bool getInputLayersRead(int inputNb,
                                    double time,
                                    ViewIdx view,
                                    std::list<ImageLayerDesc>* layers) OVERRIDE FINAL;

private:
    /// Reads the traced lens knobs into settings, with the table's geometry for an image of imageWidth x imageHeight, its pixels pixelAspect wide,
    /// and the field coverage when given. The lens's reach, as TracedLensKnobs::focusReach() gives it for the table, goes to reach; false when
    /// the lens cannot be read, the focus then the thin lens's.
    bool readTracedLens(const KnobReader& reader,
                        double imageWidth,
                        double imageHeight,
                        double pixelAspect,
                        const double* coverage,
                        TracedLensSettings* settings,
                        LensTrace::LensFocusReach* reach = nullptr) const;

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

    // An identity below half a pixel of radius, and for an Image kernel with no Kernel input.
    virtual bool isOpIdentity(double time,
                              const RenderScale& scale,
                              const RectI& roi,
                              ViewIdx view) OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual StatusEnum renderOp(const RenderActionArgs& args,
                                const StagePlan& plan) OVERRIDE FINAL WARN_UNUSED_RETURN;
    // The passes without CPU work; with a GPU recorder when fitsGpu().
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

    // Whether the Kernel Channel resolves in the connected Kernel input.
    bool resolveKernelChannel(double time,
                              ViewIdx view,
                              ImageLayerDesc* layer,
                              int* channel) const WARN_UNUSED_RETURN;

    /**
     * @brief The kernel of params at context's scale: the analytic shape, or that of image for an
     * Image kernel, the single tap without one.
     **/
    std::shared_ptr<const BokehKernel> buildKernel(const DefocusParams& params,
                                                   const PassContext& context,
                                                   const DefocusKernelImage* image);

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

    /**
     * @brief Reads into inputs what a render of params at scale takes from the side inputs, and
     * completes params with it; posts or takes back the lens error and the kernel warning as the
     * render does.
     **/
    StatusEnum readSideInputs(double time,
                              ViewIdx view,
                              const RenderScale& scale,
                              DefocusParams* params,
                              DefocusSideInputs* inputs);

    // Posts message, or takes back either warning of ours when it is empty.
    void setKernelWarning(const std::string& message);
    // Posts the warning while the kernel type is Image and the Kernel input is disconnected.
    void refreshKernelWarning();
    // Within a render, posts the traced focus warning for time's focus, or takes it back, as far as is
    // known without tracing: every render asks whether it is an identity, which skips renderOp() and
    // its side inputs.
    void refreshFocusWarning(double time,
                             ViewIdx view);
    void refreshLensKnobs();
    // What the Lens Diagram draws at time; invalid without a traced lens.
    Optics::LensDiagramData lensDiagramData(double time) const WARN_UNUSED_RETURN;
    // Film Back Width is editable only under the Custom Film Format.
    void refreshFilmFormat();
    // With Size From Lens the size and its side come from the Lens page.
    void refreshSizeKnobs();
    // The Focus Distance follows the Focus Method.
    void refreshFocusMethod();

    KnobDoubleWPtr _size;
    KnobDoubleWPtr _aspectRatio;
    KnobChoiceWPtr _kernelType;
    KnobIntWPtr _blades;
    KnobDoubleWPtr _rotation;
    KnobDoubleWPtr _roundness;
    KnobChannelSelectWPtr _kernelChannel;
    KnobDoubleWPtr _highlightThreshold;
    KnobDoubleWPtr _highlightGain;
    KnobDoubleWPtr _highlightGamma;
    KnobDoubleWPtr _highlightRolloff;
    KnobChoiceWPtr _focusSide;
    KnobDoubleWPtr _relativeDefocus;
    KnobBoolWPtr _sizeFromLens;
    KnobDoubleWPtr _sizeScale;
    KnobDoubleWPtr _focalLength;
    KnobDoubleWPtr _fStop;
    KnobChoiceWPtr _filmFormat;
    KnobDoubleWPtr _filmBackWidth;
    KnobChoiceWPtr _focusMethod;
    KnobDoubleWPtr _filmbackOffset;
    KnobDoubleWPtr _focusDistance;
    KnobDoubleWPtr _objectDistance;
    TracedLensKnobs _tracedLensKnobs;
    TracedLensError _lensError;
    SideInputReadCaches _sideInputCaches;

    BokehKnobs _bokehKnobs;
    LensCreativeKnobs _creativeKnobs;
    FrontFilterKnobs _frontFilterKnobs;
    Optics::ApertureKnobs _apertureKnobs;

    struct ShapeCache;
    std::unique_ptr<ShapeCache> _shapeCache;
    std::shared_ptr<BokehRunCache> _runCache;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Filter_Defocus_h
