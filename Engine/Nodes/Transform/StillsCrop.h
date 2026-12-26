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

#ifndef Engine_Nodes_Transform_StillsCrop_h
#define Engine_Nodes_Transform_StillsCrop_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <atomic>
#include <list>

#include "Engine/EngineFwd.h"
#include "Engine/Format.h"
#include "Engine/Nodes/Image/FilterKnobs.h"
#include "Engine/Nodes/Image/ResampleExecutor.h"
#include "Engine/Nodes/Image/Resampler.h"
#include "Engine/Nodes/Image/StagedImageEffect.h"
#include "Engine/Nodes/Image/TransformMath.h"
#include "Engine/Nodes/Transform/StillsCropGeometry.h"
#include "Engine/RectD.h"
#include "Engine/RectI.h"
#include "Engine/ViewIdx.h"

#define PLUGINID_NATRON_STILLSCROP "StillsCrop"
#define PLUGIN_MAJOR_NATRON_STILLSCROP 1

#define kStillsCropParamRotation "rotation"
#define kStillsCropParamAspect "aspect"
#define kStillsCropParamCustomAspect "customAspect"
#define kStillsCropParamOrientation "orientation"
#define kStillsCropParamSwapOrientation "swapOrientation"
#define kStillsCropParamMarginLeft "marginLeft"
#define kStillsCropParamMarginRight "marginRight"
#define kStillsCropParamMarginTop "marginTop"
#define kStillsCropParamMarginBottom "marginBottom"
#define kStillsCropParamAutoCrop "autoCrop"
#define kStillsCropParamResetCrop "resetCrop"
#define kStillsCropParamGuides "guides"
#define kStillsCropParamGuidesFlip "guidesFlip"
#define kStillsCropParamGridHorizontal "gridHorizontal"
#define kStillsCropParamGridVertical "gridVertical"
#define kStillsCropParamGridSubdivisions "gridSubdivisions"
#define kStillsCropParamSetsProjectFormat "setsProjectFormat"
#define kStillsCropParamShowContext "showContext"

#define kStillsCropUIParamToolbar "toolbar"
#define kStillsCropUIParamCropTool "cropTool"
#define kStillsCropUIParamCropToolLabel "Crop Tool"
#define kStillsCropUIParamCropToolAction "crop"
#define kStillsCropUIParamCropToolActionLabel "Crop"
#define kStillsCropUIParamStraightenTool "straightenTool"
#define kStillsCropUIParamStraightenToolLabel "Straighten Tool"
#define kStillsCropUIParamStraightenToolAction "straighten"
#define kStillsCropUIParamStraightenToolActionLabel "Straighten"

NATRON_NAMESPACE_ENTER

class StillsCrop;

/**
 * @brief The knob values one StillsCrop evaluation reads.
 **/
struct StillsCropParams {
    double time = 0.;
    ViewIdx view;
    StillsCropGeometry::Params geometry;
    Resampler::FilterSpec filter;
    bool clamp = false;
    /// The viewer shows the whole straightened picture around the crop: see StillsCrop::contextShown().
    bool context = false;
};

inline constexpr InputSpec kStillsCropInputs[] = {
    InputSpec { .label = "Source" },
};

/**
 * @brief The Resample op of StillsCrop, in the matrix form: the rotation and the crop depend on
 * the source format, so transform() asks the node.
 **/
struct StillsCropOp {
    using Params = StillsCropParams;

    static constexpr bool kResamplesOnGpu = true;

    static constexpr NodeSpec kNodeSpec = {
        .id = PLUGINID_NATRON_STILLSCROP,
        .label = "StillsCrop",
        .description = "Crop a photograph: straighten it by a rotation, frame it with margins and an aspect ratio "
                       "(free, the original's, 1:1, 4:5, 3:2, 16:9 or a custom one) in landscape or portrait, and "
                       "automatically crop away the corners the rotation leaves empty. The output format is exactly "
                       "the crop. Composition guides are drawn in the viewer.\n"
                       "A port of darktable's crop module, with the straightening and automatic cropping of its "
                       "clipping module and its composition guides.",
        .grouping = PLUGIN_GROUP_TRANSFORM,
        .majorVersion = PLUGIN_MAJOR_NATRON_STILLSCROP,
        .minorVersion = 0,
        .icon = NATRON_IMAGES_PATH "NativeNodes/StillsCrop.png",
        .inputs = kStillsCropInputs,
    };

    static constexpr ImagePipelineSpec kPipeline = {
        .stages = { Stage::EdgeMode },
        .layers = LayerPolicy::all(),
        .op = OpKind::Resample,
        .edgeModeDefaultsToBlack = true,
    };

    Params bake(const KnobReader& reader) const;

    bool isIdentity(const Params& params,
                    const PassContext& context) const;

    ResampleSettings settings(const Params& params,
                              const PassContext& context) const;

    bool transform(const Params& params,
                   const PassContext& context,
                   double amount,
                   bool invert,
                   TransformMath::Mat3* matrix) const;

    /**
     * @brief Never: the output is cropped to its own format, which no matrix carries.
     **/
    bool canConcatenate() const;

    const StillsCrop* node = nullptr;
    KnobDoubleWPtr rotation;
    KnobChoiceWPtr aspect;
    KnobDoubleWPtr customAspect;
    KnobChoiceWPtr orientation;
    KnobDoubleWPtr marginLeft;
    KnobDoubleWPtr marginRight;
    KnobDoubleWPtr marginTop;
    KnobDoubleWPtr marginBottom;
    KnobBoolWPtr autoCrop;
    KnobChoiceWPtr filter;
    KnobBoolWPtr clamp;
    Resampler::FilterKnobs filterKnobs;
};

static_assert(GpuResampleOp<StillsCropOp>);

/**
 * @brief StillsCrop: darktable's crop and clipping modules for stills. The source is rotated about
 * its centre through Resampler and cut to the crop box StillsCropGeometry computes; the output
 * format is that box with its bottom-left at (0, 0). With setsProjectFormat on, the project format
 * follows the output format.
 **/
class StillsCrop
    : public ImageNode<StillsCropOp> {
public:
    static EffectInstance* BuildEffect(NodePtr node)
    {
        return new StillsCrop(node);
    }

    explicit StillsCrop(NodePtr node);

    virtual ~StillsCrop();

    virtual bool supportsMultipleClipPARs() const OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        return true;
    }

    virtual bool supportsRenderQuality() const OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        return true;
    }

    virtual StatusEnum getRegionOfDefinition(U64 hash,
                                             double time,
                                             const RenderScale& scale,
                                             ViewIdx view,
                                             RectD* rod) OVERRIDE FINAL WARN_UNUSED_RETURN;

    /**
     * @brief The source format and pixel aspect ratio at (time, view): the source's output format,
     * or the project's without a source.
     **/
    void getSourceFormat(double time, ViewIdx view, RectI* format, double* par) const;

    /**
     * @brief The geometry knobs at (time, view).
     **/
    StillsCropGeometry::Params getGeometryParams(double time, ViewIdx view) const WARN_UNUSED_RETURN;

    /**
     * @brief The crop at (time, view), from the knobs and the source format.
     **/
    StillsCropGeometry::Result getGeometry(double time, ViewIdx view) const WARN_UNUSED_RETURN;

    /**
     * @brief Whether viewers show the whole straightened picture around the crop: while the
     * settings panel is shown with showContext on. Any thread.
     **/
    bool showsContextInViewers() const
    {
        return _contextReads.load();
    }

    /**
     * @brief Whether the node outputs the whole straightened picture, in the frame's coordinates
     * and the source format, in place of the crop, under the render context the calling thread
     * answers for: only showsContextInViewers() under RenderContextName::viewerDisplay(), which
     * only an interactive viewer sets, so renders, Writes, exports, readback and thumbnails always
     * get the crop. Any thread.
     **/
    bool contextShown() const WARN_UNUSED_RETURN;

    virtual RenderContextReadSet getExtraContextReads() const OVERRIDE FINAL;

    /**
     * @brief Sets orientation to the opposite of the resolved one at time, as one undo step.
     **/
    void swapOrientation(double time, ViewIdx view);

    /**
     * @brief Sets the margins and the rotation to 0 at time, as one undo step.
     **/
    void resetCrop(double time);

    /**
     * @brief With setsProjectFormat on and a source connected, sets the project format to the
     * output format at the current frame when that differs from the one last set. Off the main
     * thread the call is queued to it.
     **/
    void syncProjectFormat();

    virtual void getPluginShortcuts(std::list<PluginActionShortcut>* shortcuts) OVERRIDE FINAL;

    virtual bool hasOverlayDrawList() const OVERRIDE FINAL
    {
        return true;
    }

    virtual void buildOverlay(double time,
                              const RenderScale& renderScale,
                              ViewIdx view,
                              OverlayDrawList* list) OVERRIDE FINAL;

    virtual void onOverlayPenDownModifiers(KeyboardModifiers modifiers) OVERRIDE FINAL;

    virtual bool onOverlayPenDown(double time,
                                  const RenderScale& renderScale,
                                  ViewIdx view,
                                  const QPointF& viewportPos,
                                  const QPointF& pos,
                                  double pressure,
                                  double timestamp,
                                  PenType pen) OVERRIDE FINAL WARN_UNUSED_RETURN;

    virtual bool onOverlayPenMotion(double time,
                                    const RenderScale& renderScale,
                                    ViewIdx view,
                                    const QPointF& viewportPos,
                                    const QPointF& pos,
                                    double pressure,
                                    double timestamp) OVERRIDE FINAL WARN_UNUSED_RETURN;

    virtual bool onOverlayPenUp(double time,
                                const RenderScale& renderScale,
                                ViewIdx view,
                                const QPointF& viewportPos,
                                const QPointF& pos,
                                double pressure,
                                double timestamp) OVERRIDE FINAL WARN_UNUSED_RETURN;

    virtual bool onOverlayKeyDown(double time,
                                  const RenderScale& renderScale,
                                  ViewIdx view,
                                  Key key,
                                  KeyboardModifiers modifiers) OVERRIDE FINAL WARN_UNUSED_RETURN;

    virtual bool onOverlayKeyUp(double time,
                                const RenderScale& renderScale,
                                ViewIdx view,
                                Key key,
                                KeyboardModifiers modifiers) OVERRIDE FINAL WARN_UNUSED_RETURN;

    virtual bool onOverlayFocusLost(double time,
                                    const RenderScale& renderScale,
                                    ViewIdx view) OVERRIDE FINAL WARN_UNUSED_RETURN;

    /// The coordinates the overlay is drawn and the pen read in.
    enum OverlaySpaceEnum {
        /// The viewer shows the source or something upstream of this node.
        eOverlaySpaceSource = 0,
        /// The viewer shows this node or one downstream of it, and the output is the crop.
        eOverlaySpaceOutput,
        /// The same, and the viewer shows the straightened picture: showsContextInViewers().
        eOverlaySpaceFrame
    };

protected:
    virtual StatusEnum getPreferredMetadataAt(double time,
                                              ViewIdx view,
                                              NodeMetadata& metadata) OVERRIDE FINAL WARN_UNUSED_RETURN;

    virtual bool knobChanged(KnobI* k,
                             ValueChangedReasonEnum reason,
                             ViewSpec view,
                             double time,
                             bool originatedFromMainThread) OVERRIDE FINAL;

    virtual void onKnobsLoaded() OVERRIDE FINAL;

    virtual void onInputChanged(int inputNo) OVERRIDE FINAL;

    virtual void onNodeHashChanged(U64 hash) OVERRIDE FINAL;

    virtual void onSettingsPanelVisibilityChanged(bool visible) OVERRIDE FINAL;

private:
    virtual void initializeKnobs() OVERRIDE FINAL;

    void refreshVisibility();

    /// syncProjectFormat() on the main thread, once control is back in the event loop, however many
    /// times this is called until then. Any thread.
    void queueProjectFormatSync();

    /// Opens one undo step for the knob edits up to endUndoStep(); answers whether it did.
    bool beginUndoStep();

    void endUndoStep(bool opened);

    void createToolbarKnobs();

    /// Recomputes showsContextInViewers() from the panel, showContext and whether the node is
    /// active, and redraws the viewers on a change.
    void refreshContextView(bool nodeActive);
    void refreshContextView();

    OverlaySpaceEnum overlaySpace(double time, ViewIdx view) const;

    /// Canonical units per screen pixel in the viewer the overlay is drawn in.
    bool overlayPixelScale(double* scale) const;

    bool straightenToolActive() const;

    void setMargins(const StillsCropGeometry::Box& box, const StillsCropGeometry::Box& frame, double time);

    enum DragEnum {
        eDragNone = 0,
        eDragResize,
        eDragMove,
        eDragRotate,
        eDragStraighten
    };

    /// One viewer gesture, with the geometry it started from.
    struct OverlayDrag {
        DragEnum type = eDragNone;
        // The side a resize moves on each axis: -1 the low one, 1 the high one, 0 neither.
        int sideX = 0;
        int sideY = 0;
        OverlaySpaceEnum space = eOverlaySpaceOutput;
        double time = 0.;
        ViewIdx view;
        StillsCropGeometry::Result geometry;
        StillsCropGeometry::Params params;
        double startX = 0.;
        double startY = 0.;
        double lastX = 0.;
        double lastY = 0.;
        double rotation = 0.;
    };

    OverlayDrag _drag;
    bool _shiftHeld = false;
    bool _controlHeld = false;
    KnobGroupWPtr _cropTool;
    KnobGroupWPtr _straightenTool;
    KnobButtonWPtr _swapOrientation;
    KnobButtonWPtr _resetCrop;
    KnobChoiceWPtr _guides;
    KnobChoiceWPtr _guidesFlip;
    KnobIntWPtr _gridHorizontal;
    KnobIntWPtr _gridVertical;
    KnobIntWPtr _gridSubdivisions;
    KnobBoolWPtr _setsProjectFormat;
    KnobBoolWPtr _showContext;
    bool _panelVisible = false;
    std::atomic<bool> _contextReads { false };
    // The id given to addViewerDisplayReader(), kept so that a rename cannot leave it registered.
    std::string _displayReaderId;
    Format _lastSetFormat;
    bool _hasLastSetFormat = false;
    std::atomic<bool> _projectFormatSyncQueued { false };
    bool _projectConnected = false;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Transform_StillsCrop_h
