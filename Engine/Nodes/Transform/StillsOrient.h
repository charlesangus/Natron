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

#ifndef Engine_Nodes_Transform_StillsOrient_h
#define Engine_Nodes_Transform_StillsOrient_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <list>

#include "Engine/EngineFwd.h"
#include "Engine/Nodes/Image/ResampleExecutor.h"
#include "Engine/Nodes/Image/StagedImageEffect.h"
#include "Engine/Nodes/Image/TransformMath.h"
#include "Engine/RectD.h"
#include "Engine/RectI.h"
#include "Engine/RenderScale.h"
#include "Engine/ViewIdx.h"

#define PLUGINID_NATRON_STILLSORIENT "StillsOrient"
#define PLUGIN_MAJOR_NATRON_STILLSORIENT 1

#define kStillsOrientParamMode "mode"
#define kStillsOrientParamRotation "rotation"
#define kStillsOrientParamFlipHorizontal "flipHorizontal"
#define kStillsOrientParamFlipVertical "flipVertical"

NATRON_NAMESPACE_ENTER

class StillsOrient;

namespace StillsOrientMath {
/**
 * @brief One of the eight ways to turn and mirror a picture, as the 2x2 matrix that maps the
 * source's pixel axes to the output's in Natron's y-up pixel space: u' = xx u + xy v and
 * v' = yx u + yy v, before the offset that puts the result back on the format's origin. Every
 * entry is -1, 0 or 1.
 **/
struct Orientation {
    int xx = 1;
    int xy = 0;
    int yx = 0;
    int yy = 1;

    bool operator==(const Orientation& o) const
    {
        return xx == o.xx && xy == o.xy && yx == o.yx && yy == o.yy;
    }

    bool isIdentity() const
    {
        return *this == Orientation();
    }

    /**
     * @brief Whether width and height trade places: a quarter or three-quarter turn.
     **/
    bool swapsAxes() const
    {
        return xx == 0;
    }
};

/**
 * @brief The orientation that shows a picture upright from its EXIF Orientation value (1 to 8):
 * the horizontal mirror the value names, then its clockwise turn. Any other value is the identity.
 **/
Orientation fromExif(int exifOrientation);

/**
 * @brief A clockwise turn of quarterTurns quarters (taken modulo 4), then a mirror of the turned
 * picture left to right when flipHorizontal and top to bottom when flipVertical.
 **/
Orientation fromManual(int quarterTurns,
                       bool flipHorizontal,
                       bool flipVertical);

/**
 * @brief The output format: format with its width and height swapped by a quarter turn, at the
 * same bottom-left corner.
 **/
RectI orientedFormat(const RectI& format,
                     const Orientation& orientation);

/**
 * @brief The output pixel aspect ratio: inverted by a quarter turn, since the pixels turn with the
 * picture.
 **/
double orientedPixelAspectRatio(double par,
                                const Orientation& orientation);

/**
 * @brief The canonical matrix that takes a point of the source to the output, for a source of the
 * given pixel format and pixel aspect ratio. It maps pixel centres onto pixel centres.
 **/
TransformMath::Mat3 sourceToOutput(const Orientation& orientation,
                                   const RectI& format,
                                   double par);
} // namespace StillsOrientMath

enum StillsOrientModeEnum {
    eStillsOrientModeAuto = 0,
    eStillsOrientModeManual,
};

/**
 * @brief The knob values and the source facts one StillsOrient evaluation reads.
 **/
struct StillsOrientParams {
    double time = 0.;
    ViewIdx view;
    StillsOrientMath::Orientation orientation;
    RectI format;
    double par = 1.;
};

inline constexpr InputSpec kStillsOrientInputs[] = {
    InputSpec { .label = "Source" },
};

/**
 * @brief The Resample op of StillsOrient, in the matrix form, sampled with the impulse filter so
 * every output pixel is one source pixel.
 **/
struct StillsOrientOp {
    using Params = StillsOrientParams;

    static constexpr bool kResamplesOnGpu = true;

    static constexpr NodeSpec kNodeSpec = {
        .id = PLUGINID_NATRON_STILLSORIENT,
        .label = "StillsOrient",
        .description = "Turn a photograph upright: quarter turns and mirrors that move whole pixels, with no "
                       "resampling. Auto reads the camera's EXIF orientation from the image metadata; Manual "
                       "turns by 0, 90, 180 or 270 degrees clockwise and flips. A quarter turn swaps the output "
                       "format's width and height.",
        .grouping = PLUGIN_GROUP_TRANSFORM,
        .majorVersion = PLUGIN_MAJOR_NATRON_STILLSORIENT,
        .minorVersion = 0,
        .icon = NATRON_IMAGES_PATH "NativeNodes/StillsOrient.png",
        .inputs = kStillsOrientInputs,
    };

    static constexpr ImagePipelineSpec kPipeline = {
        .layers = LayerPolicy::all(),
        .op = OpKind::Resample,
    };

    void createKnobs(KnobHolder* holder,
                     const KnobPagePtr& page);

    Params bake(const KnobReader& reader,
                const ImageMetadata& source) const;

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
     * @brief Never: a downstream filter would blur the exact pixel move.
     **/
    bool canConcatenate() const;

    /**
     * @brief The orientation the knobs give at (time, view) for a source with these metadata.
     **/
    StillsOrientMath::Orientation orientationFor(const KnobReader& reader,
                                                 const ImageMetadata& source) const;

    const StillsOrient* node = nullptr;
    KnobChoiceWPtr mode;
    KnobChoiceWPtr rotation;
    KnobBoolWPtr flipHorizontal;
    KnobBoolWPtr flipVertical;
};

static_assert(GpuResampleOp<StillsOrientOp>);

/**
 * @brief StillsOrient: turns and mirrors a still by whole pixels, from its EXIF orientation or by
 * hand. The output format is the source's, swapped by a quarter turn, and the EXIF orientation it
 * passes on is 1, so a file written from it is not turned a second time.
 **/
class StillsOrient
    : public ImageNode<StillsOrientOp> {
public:
    static EffectInstance* BuildEffect(NodePtr node)
    {
        return new StillsOrient(node);
    }

    explicit StillsOrient(NodePtr node);

    virtual ~StillsOrient();

    virtual bool supportsMultipleClipPARs() const OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        return true;
    }

    virtual void addAcceptedComponents(int inputNb,
                                       std::list<ImageLayerDesc>* comps) OVERRIDE FINAL;

    /**
     * @brief None: a transform concatenated into the source would be resampled by this node's
     * impulse filter instead of its own.
     **/
    virtual bool getInputsHoldingTransform(std::list<int>* inputs) const OVERRIDE FINAL WARN_UNUSED_RETURN;

    virtual StatusEnum getRegionOfDefinition(U64 hash,
                                             double time,
                                             const RenderScale& scale,
                                             ViewIdx view,
                                             RectD* rod) OVERRIDE FINAL WARN_UNUSED_RETURN;

    /**
     * @brief The source's pixel format and pixel aspect ratio at (time, view), or the project's
     * without a source.
     **/
    void getSourceFormat(double time,
                         ViewIdx view,
                         RectI* format,
                         double* par) const;

    /**
     * @brief The orientation applied at (time, view).
     **/
    StillsOrientMath::Orientation getOrientation(double time,
                                                 ViewIdx view) const;

protected:
    virtual StatusEnum getPreferredMetadataAt(double time,
                                              ViewIdx view,
                                              NodeMetadata& metadata) OVERRIDE FINAL WARN_UNUSED_RETURN;

    virtual ImageMetadata deriveOutputMetadata(double time,
                                               ViewIdx view) OVERRIDE FINAL WARN_UNUSED_RETURN;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Transform_StillsOrient_h
