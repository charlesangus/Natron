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

#ifndef Engine_Nodes_Transform_SplineWarp_SplineWarp_h
#define Engine_Nodes_Transform_SplineWarp_SplineWarp_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <list>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include "Engine/EngineFwd.h"
#include "Engine/Nodes/Filter/MapInput.h"
#include "Engine/Nodes/Image/FilterKnobs.h"
#include "Engine/Nodes/Image/Resampler.h"
#include "Engine/Nodes/Image/StagedImageEffect.h"
#include "Engine/Nodes/Transform/SplineWarp/SplineWarpCache.h"
#include "Engine/Nodes/Transform/SplineWarp/SplineWarpCookie.h"
#include "Engine/Nodes/Transform/SplineWarp/SplineWarpField.h"
#include "Engine/Nodes/Transform/SplineWarp/SplineWarpInteract.h"
#include "Engine/Nodes/Transform/SplineWarp/SplineWarpMesh.h"
#include "Engine/Nodes/Transform/SplineWarp/SplineWarpPanelHook.h"
#include "Engine/Nodes/Transform/SplineWarp/SplineWarpSampling.h"
#include "Engine/Nodes/Transform/SplineWarp/SplineWarpTps.h"
#include "Engine/VectorFollowKnobs.h"

#define PLUGINID_NATRON_SPLINEWARP "SplineWarp"
#define PLUGIN_MAJOR_NATRON_SPLINEWARP 1

#define kSplineWarpParamAmount "amount"
#define kSplineWarpParamInvert "invert"
#define kSplineWarpParamSolver "solver"
#define kSplineWarpParamSmoothness "smoothness"
#define kSplineWarpParamCurveResolution "curveResolution"
#define kSplineWarpParamBoundaryCurveResolution "boundaryCurveResolution"
#define kSplineWarpParamLayerAmount "layerAmount"
#define kSplineWarpParamLinkAmount "linkAmount"
#define kSplineWarpParamBoundaryBBox "boundaryBbox"
#define kSplineWarpParamFieldResolution "fieldResolution"
#define kSplineWarpParamPreviewResolution "previewResolution"
#define kSplineWarpParamBBox "bbox"
#define kSplineWarpParamMotionBlur "motionBlur"
#define kSplineWarpParamShutter "shutter"
#define kSplineWarpParamOutputMask "outputMask"
#define kSplineWarpParamCropToFormat "cropToFormat"
#define kSplineWarpParamOutputUV "outputUV"
#define kSplineWarpParamOutputUVLayer "outputUVLayer"
#define kSplineWarpParamOutputVector "outputVector"
#define kSplineWarpParamOutputVectorLayer "outputVectorLayer"

// The channel outputMask writes the warped cookie mask to by default.
#define kSplineWarpOutputMaskLayer "SplineWarpMask"
#define kSplineWarpOutputMaskChannel "A"

// The layers outputUV and outputVector write to by default: source UVs as U, V, B = 0 and A, and
// the backward displacement as X and Y.
#define kSplineWarpOutputUVLayer "SplineWarpUV"
#define kSplineWarpOutputVectorLayer "SplineWarpVector"

#define kSplineWarpSolverTps "tps"
#define kSplineWarpSolverMesh "mesh"
#define kSplineWarpBBoxSource "source"
#define kSplineWarpBBoxUnion "union"

// The most sub-frames a motion-blurred render solves and averages.
#define kSplineWarpMaxSubFrames 64

#define kSplineWarpInputSource 0
#define kSplineWarpInputMask 1
#define kSplineWarpInputVectors 2
#define kSplineWarpInputMap 3

NATRON_NAMESPACE_ENTER

inline constexpr InputSpec kSplineWarpInputs[] = {
    InputSpec { .label = "Source" },
    InputSpec { .label = "Mask", .role = InputRole::Mask, .optional = true },
    InputSpec { .label = kVectorFollowInputLabel, .role = InputRole::Aux, .optional = true },
    kMapInputSpec,
};

inline constexpr NodeSpec kSplineWarpNodeSpec = {
    .id = PLUGINID_NATRON_SPLINEWARP,
    .label = "SplineWarp",
    .description = "Warp an image with curves.\n"
                   "Each link pairs a source curve with a destination curve: what lies along the source curve is "
                   "moved onto the destination curve, and the rest of the image follows smoothly. Correspondences "
                   "pin points of the source curve to points of the destination curve. A link's amount moves its "
                   "destination toward its source, so at 0 the link holds its source curve in place.\n"
                   "With boundary curves, nothing outside every boundary's feather moves, and the warp eases out "
                   "between a boundary's curve and its feather.\n"
                   "Curves neither linked nor boundaries are ignored.\n"
                   "The optional Map scales the warp per pixel: where it is 0 the Source is left in place, where it "
                   "is 1 the warp applies whole.",
    .grouping = PLUGIN_GROUP_TRANSFORM,
    .majorVersion = PLUGIN_MAJOR_NATRON_SPLINEWARP,
    .minorVersion = 0,
    .icon = NATRON_IMAGES_PATH "NativeNodes/SplineWarp.png",
    .inputs = kSplineWarpInputs,
};

inline constexpr ImagePipelineSpec kSplineWarpPipeline = {
    .stages = { Stage::MaskMix, Stage::PassThroughUnprocessed, Stage::EdgeMode },
    .layers = LayerPolicy::all(),
    .op = OpKind::Custom,
};

/**
 * @brief Warps its Source by the curves of its SplineWarpContext: each output pixel samples the
 * Source where the solved map sends it, through a coordinate field cached per window. A transform
 * upstream of the Source is folded into the same resample.
 **/
class SplineWarp
    : public StagedImageEffect {
public:
    static EffectInstance* BuildEffect(NodePtr node)
    {
        return new SplineWarp(node);
    }

    explicit SplineWarp(NodePtr node);

    virtual ~SplineWarp();

    virtual const NodeSpec* nodeSpec() const OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual const ImagePipelineSpec& imagePipelineSpec() const OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual std::string getInputHint(int inputNb) const OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual bool isInputFirstOnSide(int inputNb) const OVERRIDE FINAL WARN_UNUSED_RETURN;

    virtual CurveContextKindEnum getCurveContextKind() const OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual RotoCurveContextPtr createGeometryCurveContext(const NodePtr& node) const OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual RotoCurvePanelHook* getCurvePanelHook() const OVERRIDE FINAL WARN_UNUSED_RETURN;

    /**
     * @brief The Source's region of definition; with the bbox knob at union, grown by where the
     * warp moves the Source's edges and by the destination curves.
     **/
    virtual StatusEnum getRegionOfDefinition(U64 hash,
                                             double time,
                                             const RenderScale& scale,
                                             ViewIdx view,
                                             RectD* rod) OVERRIDE FINAL WARN_UNUSED_RETURN;

    /**
     * @brief The Source, so a transform upstream of it is applied in this node's resample.
     **/
    virtual bool getInputsHoldingTransform(std::list<int>* inputs) const OVERRIDE FINAL WARN_UNUSED_RETURN;

    virtual bool getCanInverseWarp() const OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        return true;
    }

    virtual unsigned getInverseWarpGpuStep() const OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        return InverseWarpChain::eGpuStepSplineWarp;
    }

    /**
     * @brief Offers the field on the Source unless the Map is connected, or the output is masked,
     * mixed, limited to some channels, produces the outputMask layer, or averages motion-blur
     * sub-frames: a consumer sampling through the field alone would render none of those.
     **/
    virtual bool canOfferInverseWarp(double time,
                                     ViewIdx view,
                                     bool draftRender,
                                     int* inputNb) const OVERRIDE FINAL WARN_UNUSED_RETURN;

    /**
     * @brief The field over window followed by the crop to the Source's format, as the render
     * samples it.
     **/
    virtual InverseWarpMapConstPtr getInverseWarpMap(double time,
                                                     ViewIdx view,
                                                     const RenderScale& scale,
                                                     bool draftRender,
                                                     const RectD& window) OVERRIDE FINAL WARN_UNUSED_RETURN;

    /**
     * @brief The Source, unless the render averages motion-blur sub-frames, whose fields a chain
     * has no place for.
     **/
    virtual bool acceptsInverseWarpChain(int inputNb,
                                         double time,
                                         ViewIdx view) const OVERRIDE FINAL WARN_UNUSED_RETURN;

    virtual double getInverseWarpChainFilterSupport(int inputNb,
                                                    double time,
                                                    ViewIdx view) const OVERRIDE FINAL WARN_UNUSED_RETURN;

    /**
     * @brief The mode the field samples the Source under, so a chain through it samples the same.
     **/
    virtual std::optional<EdgeMode> getConcatenationEdgeMode(double time,
                                                             ViewIdx view) const OVERRIDE FINAL WARN_UNUSED_RETURN;

    /**
     * @brief The outputMask layer, while a curve is an active cookie cutter and outputMask names
     * a channel of a layer other than colour.
     **/
    virtual void addProducedPlanes(double time, ViewIdx view, std::list<ImageLayerDesc>* planes) OVERRIDE FINAL;

    /**
     * @brief Every channel of a data plane is written, whatever the node's channel selection.
     **/
    virtual void addProducedPlanesChannels(double time,
                                           ViewIdx view,
                                           const std::list<ImageLayerDesc>& outputPlanes,
                                           ProcessChannelsPerPlaneMap* processChannelsPerPlane) OVERRIDE FINAL;

    /**
     * @brief The outputMask layer, one channel, when addProducedPlanes() produces it.
     **/
    bool getOutputMaskLayer(double time, ViewIdx view, ImageLayerDesc* layer) const;

    enum DataPlaneEnum {
        eDataPlaneNone,
        // Source UVs normalised to the Source's format, for STMap.
        eDataPlaneUV,
        // The backward displacement in full-resolution pixels, for IDistort.
        eDataPlaneVector
    };

    /**
     * @brief The layer the data plane kind is written to, while its knob is on and its layer
     * selector names a layer other than colour that neither outputMask nor, for the vectors, the
     * UVs already write.
     **/
    bool getOutputDataLayer(DataPlaneEnum kind, double time, ViewIdx view, ImageLayerDesc* layer) const;

    // Which data plane plane is, eDataPlaneNone for the warped Source and the outputMask plane.
    DataPlaneEnum getDataPlaneKind(const ImageLayerDesc& plane, double time, ViewIdx view) const;

    bool isDataPlane(const ImageLayerDesc& plane, double time, ViewIdx view) const
    {
        return getDataPlaneKind(plane, time, view) != eDataPlaneNone;
    }

    // Whether either data plane is produced at time.
    bool hasDataPlane(double time, ViewIdx view) const;

    // Whether Output UV or Output Vector is on at time, whatever its layer selector resolves to.
    bool isDataOutputOn(double time, ViewIdx view) const;

    // The default layer of kind, with its channels.
    static ImageLayerDesc defaultOutputDataLayer(DataPlaneEnum kind);

    /**
     * @brief The times a render at time averages: with motion blur, the centres of motionBlur's
     * stratified sub-frames over the shutter; otherwise, or when the warp is the same at every
     * sub-frame, the one time whose warp it renders.
     **/
    std::vector<double> getRenderTimes(double time, ViewIdx view);
    const SplineWarpInteractPtr& getInteract() const
    {
        return _ui;
    }

    virtual bool hasOverlay() const OVERRIDE FINAL
    {
        return true;
    }

    virtual void getPluginShortcuts(std::list<PluginActionShortcut>* shortcuts) OVERRIDE FINAL;
    virtual void refreshExtraStateAfterTimeChanged(bool isPlayback, double time) OVERRIDE FINAL;
    virtual void drawOverlay(double time, const RenderScale& renderScale, ViewIdx view) OVERRIDE FINAL;
    virtual bool onOverlayPressPicksDrawnItem(double time, const QPointF& pos) OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual bool onOverlayPenDown(double time, const RenderScale& renderScale, ViewIdx view, const QPointF& viewportPos, const QPointF& pos, double pressure, double timestamp, PenType pen) OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual bool onOverlayPenMotion(double time, const RenderScale& renderScale, ViewIdx view, const QPointF& viewportPos, const QPointF& pos, double pressure, double timestamp) OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual bool onOverlayPenUp(double time, const RenderScale& renderScale, ViewIdx view, const QPointF& viewportPos, const QPointF& pos, double pressure, double timestamp) OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual bool onOverlayPenDoubleClicked(double time, const RenderScale& renderScale, ViewIdx view, const QPointF& viewportPos, const QPointF& pos) OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual bool onOverlayKeyDown(double time, const RenderScale& renderScale, ViewIdx view, Key key, KeyboardModifiers modifiers) OVERRIDE FINAL;
    virtual bool onOverlayKeyUp(double time, const RenderScale& renderScale, ViewIdx view, Key key, KeyboardModifiers modifiers) OVERRIDE FINAL;
    virtual bool onOverlayFocusLost(double time, const RenderScale& renderScale, ViewIdx view) OVERRIDE FINAL;
    virtual void onInteractViewportSelectionCleared() OVERRIDE FINAL;
    virtual void onInteractViewportSelectionUpdated(const ViewportSelection& selection, bool onRelease) OVERRIDE FINAL;

    // Draft renders are cached apart from full-quality ones.
    virtual bool supportsRenderQuality() const OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        return true;
    }

    // The field steps of the cached coordinate fields, for tests.
    std::vector<double> getCachedFieldResolutions() const;

    // The Source's format in canonical coordinates, null without a Source.
    RectD getSourceFormat(double time, ViewIdx view) const;

    /**
     * @brief The transform handle shows while a select tool is active and the selection is one
     * curve, or one layer and curves inside it.
     **/
    virtual bool shouldDrawHostOverlay() const OVERRIDE FINAL WARN_UNUSED_RETURN;

private:
    // The knob values a render reads, at one time and view.
    struct Settings {
        double amount = 1.;
        bool invert = false;
        bool mesh = false;
        double smoothness = 0.;
        double curveResolution = 4.;
        double boundaryCurveResolution = 4.;
        // The Source's format in canonical coordinates, held still when not null.
        RectD boundaryFormat;
        double fieldResolution = 8.;
        Resampler::FilterSpec filter;
        bool clamp = false;
        EdgeMode edgeMode = EdgeMode::Stretch;
        bool bboxUnion = false;
        double motionBlur = 0.;
        double shutter = 0.5;
        Resampler::ShutterOffsetEnum shutterOffset = Resampler::eShutterOffsetStart;
        double shutterCustomOffset = 0.;
        bool warped = true;
        // The Source's format in canonical coordinates, which the Source is sampled inside; null
        // when cropToFormat is off.
        RectD cropFormat;
    };

    // The solved warp at one time: its samples, the map of the chosen solver, and whether it moves
    // nothing.
    struct Warp {
        std::shared_ptr<const SplineWarpSampleSet> samples;
        SplineWarpTpsConstPtr map;
        SplineWarpMeshConstPtr mesh;
        // The box whose corners the mesh pins.
        RectD meshBox;
        U64 hash = 0;
        bool identity = true;
    };

    // One time a render samples, with its warp.
    struct TimedWarp {
        double time = 0.;
        Warp warp;
    };

    struct CookieKey {
        U64 contextHash;
        double time;
        RectI window;
        double scaleX;
        double scaleY;
        bool invert;

        bool operator==(const CookieKey& o) const
        {
            return contextHash == o.contextHash && time == o.time && window == o.window && scaleX == o.scaleX && scaleY == o.scaleY && invert == o.invert;
        }
    };

    struct SampleKey {
        U64 contextHash;
        double time;
        double amount;
        bool invert;
        double spacing;
        double boundarySpacing;
        RectD boundaryFormat;

        bool operator==(const SampleKey& o) const
        {
            return contextHash == o.contextHash && time == o.time && amount == o.amount && invert == o.invert && spacing == o.spacing && boundarySpacing == o.boundarySpacing && boundaryFormat == o.boundaryFormat;
        }
    };

    virtual void initializeKnobs() OVERRIDE FINAL;
    virtual bool knobChanged(KnobI* k,
                             ValueChangedReasonEnum reason,
                             ViewSpec view,
                             double time,
                             bool originatedFromMainThread) OVERRIDE FINAL;
    virtual void onKnobsLoaded() OVERRIDE FINAL;

    /**
     * @brief The Source over the box holding the sources of the render window's pixels, grown by
     * the filter's support and clipped to the Source's region of definition. The mask keeps the
     * render window. With the Map connected, the Source is read over its whole region of
     * definition, clipped to the crop format, since the Map's gradient widens the filter
     * footprint without bound, and the Map over the render window grown by one pixel, for that
     * gradient.
     **/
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

    /**
     * @brief The frames StagedImageEffect::getFramesNeeded() lists, without the Vectors input,
     * which only the follow tools read.
     **/
    virtual FramesNeededMap getFramesNeeded(double time,
                                            ViewIdx view) OVERRIDE FINAL WARN_UNUSED_RETURN;

    virtual bool isOpIdentity(double time,
                              const RenderScale& scale,
                              const RectI& roi,
                              ViewIdx view) OVERRIDE FINAL WARN_UNUSED_RETURN;

    virtual StatusEnum renderOp(const RenderActionArgs& args,
                                const StagePlan& plan) OVERRIDE FINAL WARN_UNUSED_RETURN;

    /**
     * @brief A Filter whose weight grows with the farthest a link moves its curve, at the
     * rendered scale.
     **/
    virtual GpuWeight gpuWeight(double time,
                                ViewIdx view,
                                unsigned int mipmapLevel) const OVERRIDE FINAL WARN_UNUSED_RETURN;

    /**
     * @brief Accepts what the stages accept in float, unless the Map's channel resolves to a
     * layer of more than four channels, or the Source comes through concatenated nodes the GPU
     * chain cannot map, under a mask, mix or channel limit, or, past a matrix, with motion blur.
     **/
    virtual bool canRenderOpOnGpu(const GpuQuery& query) const OVERRIDE FINAL WARN_UNUSED_RETURN;

    /**
     * @brief Builds the field over args.outputRect on the CPU, uploads it and samples the Source
     * through it with splinewarp.slang, the Map's view bound for the kernel to scale the field by.
     * Fails, so the region renders on the CPU, for a field larger than a dispatch can bind.
     **/
    virtual StatusEnum renderOpGpu(const GpuRenderArgs& args) OVERRIDE FINAL WARN_UNUSED_RETURN;

    // The outputMask plane is made from the cookie cutters alone, only the follow tools read the
    // Vectors input, and the Map is read only while its channel resolves.
    virtual bool readsGpuInput(int inputNb,
                               const ImageLayerDesc& plane,
                               double time,
                               ViewIdx view) const OVERRIDE FINAL WARN_UNUSED_RETURN;

    virtual bool getOpGpuInputLayer(int inputNb,
                                    const ImageLayerDesc& plane,
                                    double time,
                                    ViewIdx view,
                                    ImageLayerDesc* layer) const OVERRIDE FINAL WARN_UNUSED_RETURN;

    /**
     * @brief For the Source, the region getRegionsOfInterest() names, in the Source's pixels;
     * for the Map, outputRect grown by one pixel, for its gradient.
     **/
    virtual RectI getOpGpuInputRoI(int inputNb,
                                   double time,
                                   ViewIdx view,
                                   const RectI& outputRect,
                                   const RenderScale& scale) const OVERRIDE FINAL WARN_UNUSED_RETURN;

    // In draft, the field step is 100 / Preview Resolution times as coarse, the curves are sampled
    // the square root of that as coarsely, and the filter is impulse.
    void readSettings(double time, ViewIdx view, Settings* settings, bool draft = false) const;
    // Only the knobs the warp is solved from, which a sub-frame reads at its own time.
    void readWarpSettings(double time, ViewIdx view, Settings* settings) const;

    // Whether the render this thread is in is a draft one.
    bool isDraftRender() const;

    // Samples and solves the warp; false when the node has no SplineWarp curve context.
    // The pairs sampled from the curves at time, cached by the curves' hash and the settings
    // sampling reads. Null without a curve context.
    std::shared_ptr<const SplineWarpSampleSet> sampleWarp(double time, const Settings& settings);

    bool computeWarp(double time, ViewIdx view, const Settings& settings, Warp* warp);

    // The field the render samples at full displacement for any mix above 0, the identity at 0,
    // with the warp solved once and, where it can be, one field over the warped region in place of
    // a few pixels' field per point.
    virtual OverlayPointMap::PreparedLegConstPtr prepareOverlayMap(double time,
                                                                   ViewIdx view,
                                                                   int inputNb) OVERRIDE FINAL WARN_UNUSED_RETURN;

    virtual OverlayPointMap::Kind overlayMapKind(double time,
                                                 ViewIdx view) OVERRIDE FINAL WARN_UNUSED_RETURN;

    /**
     * @brief The cookie mask at time over the cookie cutters' pixels at the scale, inside the
     * Source's format when cropping; null without an active cookie cutter.
     **/
    SplineWarpCookieMaskConstPtr computeCookieMask(double time, const Settings& settings, const RenderScale& scale, double par);
    // Whether the outputMask channel names a plane this render is asked for.
    bool isOutputMaskPlane(const ImageLayerDesc& plane, double time, ViewIdx view) const;
    // Enables outputMask while some curve is a cookie cutter.
    void updateCookieKnobsEnabled();

    // Refreshes the metadata when the layer the Output Mask produces at the current frame
    // appears, goes or is renamed.
    void refreshOutputMaskLayer();

    // Adds the outputMask channel's layer to the project's layers, so the knob, which lists them,
    // can show a layer no input carries.
    void registerOutputMaskLayer();

    // Adds a data selector's default layer to the project's layers while it is selected, as
    // registerOutputMaskLayer() does.
    void registerOutputDataLayers();
    // Enables each data layer selector while its knob is on.
    void updateDataKnobsEnabled();

    // The Source's region of definition at full scale, null without a Source or when it fails.
    RectD getSourceBounds(double time, ViewIdx view);

    // The rect the UV data plane spans from 0 to 1, in pixels at scale: the domain an STMap over
    // the Source maps the UVs back into, the Source's format or, without one, its region of
    // definition. Null without a Source.
    RectI getUVDomain(double time, ViewIdx view, const RenderScale& scale);

    /**
     * @brief The warps a render at time averages, as getRenderTimes() gives their times. False
     * when the node has no SplineWarp curve context.
     **/
    bool computeShutterWarps(double time, ViewIdx view, const Settings& settings, std::vector<TimedWarp>* warps);

    // Grows *extra by where the warp moves the edges of rod and by its destination curves, for
    // the union bbox.
    void growUnionRoD(const Warp& warp, const Settings& settings, const RectD& rod, RectD* extra, bool* any);

    // The field over window, from the sub-frame cache when the render averages several.
    SplineWarpFieldConstPtr computeField(const Warp& warp, const Settings& settings, const RectI& window, double scaleX, double scaleY, bool subFrame,
                                         const SplineWarpAbortProbe& aborted = SplineWarpAbortProbe());

    double getOutputPixelAspectRatio(double time, ViewIdx view) const;

    // Whether the knobs ask for motion-blur sub-frames, whether or not the warp moves through them.
    bool hasMotionBlur(double time, ViewIdx view) const;

    void updateFilterVisibility(double time, ViewIdx view);

    // Point moves only apply under a selected tool action, so a new node needs one as much as a
    // loaded one.
    void selectDefaultTool();

    void updateSmoothnessVisibility();

    // Loads layerAmount and linkAmount from the selected layers and links, and enables each when
    // the selection is one it edits.
    void syncAmountKnobs();
    // Writes knob, layerAmount when layer and linkAmount otherwise, to the selected targets.
    void writeAmountKnob(const KnobDoublePtr& knob, bool layer);
    // Shows the selected layers' or linked curves' transform on the Transform page.
    void syncTransformKnobs();
    // Writes the Transform page to the selected layers and the sources of linked selected items.
    void writeTransformKnobs();
    // Keys a transform-handle drag when auto-key is on.
    void autoKeyTransformKnob(KnobI* knob, double time);

    KnobDoubleWPtr _amount;
    KnobBoolWPtr _invert;
    KnobChoiceWPtr _solver;
    KnobDoubleWPtr _smoothness;
    KnobDoubleWPtr _curveResolution;
    KnobDoubleWPtr _fieldResolution;
    KnobIntWPtr _previewResolution;
    KnobChoiceWPtr _filter;
    KnobBoolWPtr _clamp;
    Resampler::FilterKnobs _filterKnobs;
    KnobChoiceWPtr _bbox;
    KnobDoubleWPtr _motionBlur;
    KnobDoubleWPtr _shutter;
    KnobChoiceWPtr _shutterOffset;
    KnobDoubleWPtr _shutterCustomOffset;
    KnobDoubleWPtr _layerAmount;
    KnobDoubleWPtr _linkAmount;
    KnobBoolWPtr _boundaryBBox;
    KnobDoubleWPtr _boundaryCurveResolution;
    KnobChannelSelectWPtr _outputMask;
    // The layer refreshOutputMaskLayer() last saw produced, empty for none. Main thread only.
    std::string _outputMaskLayer;
    KnobBoolWPtr _cropToFormat;
    KnobBoolWPtr _outputUV;
    KnobLayerSelectWPtr _outputUVLayer;
    KnobBoolWPtr _outputVector;
    KnobLayerSelectWPtr _outputVectorLayer;
    MapInput _map;
    // While syncAmountKnobs() sets the amount knobs, which must not write back.
    bool _syncingAmounts;
    // While syncTransformKnobs() or autoKeyTransformKnob() set the transform knobs.
    bool _syncingTransform;

    SplineWarpInteractPtr _ui;
    std::unique_ptr<SplineWarpPanelHook> _panelHook;
    std::unique_ptr<VectorFollowControls> _vectorFollow;
    // Whether a drag of the interact turned the viewer's draft render on.
    bool _draftDrag;

    SplineWarpLruCache<SampleKey, SplineWarpSampleSet> _samples;
    SplineWarpTpsCache _maps;
    SplineWarpTpsCache _forwardMaps;
    SplineWarpMeshCache _meshes;
    SplineWarpMeshCache _forwardMeshes;
    SplineWarpFieldCache _fields;
    SplineWarpFieldCache _subFrameFields;
    SplineWarpLruCache<CookieKey, SplineWarpCookieMask> _cookieMasks;
    // The overlay mapping's last field: an upstream edit or a change of another leg of the chain
    // prepares this leg again from the same warp, and building the field is most of that.
    std::mutex _overlayFieldMutex;
    U64 _overlayFieldHash = 0;
    SplineWarpFieldConstPtr _overlayField;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Transform_SplineWarp_SplineWarp_h
