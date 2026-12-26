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

#ifndef Engine_Nodes_Filter_EdgeDetail_h
#define Engine_Nodes_Filter_EdgeDetail_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <list>
#include <optional>
#include <vector>

#include "Engine/EngineFwd.h"
#include "Engine/Nodes/Image/StagedImageEffect.h"
#include "Engine/ViewIdx.h"

#define PLUGINID_NATRON_EDGEDETAIL "EdgeDetail"
#define PLUGIN_MAJOR_NATRON_EDGEDETAIL 1

#define kEdgeDetailInputSource 0
#define kEdgeDetailInputOriginal 1
#define kEdgeDetailInputMask 2

#define kEdgeDetailInputOriginalLabel "Original"
#define kEdgeDetailInputMaskLabel "Mask"

#define kEdgeDetailParamAmount "amount"
#define kEdgeDetailParamSize "size"
#define kEdgeDetailParamMaskSource "maskSource"
#define kEdgeDetailParamMaskLayer "maskLayer"
#define kEdgeDetailParamOriginalPremultiplied "originalPremultiplied"

#define kEdgeDetailMaskSourceSourceLayer "sourceLayer"
#define kEdgeDetailMaskSourceMaskAlpha "maskAlpha"
#define kEdgeDetailMaskSourceMaskLuminance "maskLuminance"

#define kEdgeDetailDefaultMaskLayer "edge.mask"

NATRON_NAMESPACE_ENTER

/**
 * @brief Where the mask the detail is restored under comes from, in the order of the Mask Source
 * choice.
 **/
enum class EdgeDetailMaskSource : int {
    SourceLayer = 0,
    MaskAlpha = 1,
    MaskLuminance = 2
};

struct EdgeDetailParams {
    double amount = 1.;
    double size = 2.;
    EdgeDetailMaskSource maskSource = EdgeDetailMaskSource::SourceLayer;
    bool sourcePremultiplied = false;
    bool originalPremultiplied = false;
    bool premultiplyOutput = false;
    // isIdentity() looks at the inputs and the Source's layers, which its context does not name.
    double time = 0.;
    ViewIdx view = ViewIdx(0);
};

/**
 * @brief The Gaussian the detail is measured against, in pixels at the render scale.
 **/
struct EdgeDetailGeometry {
    double sigmaX = 0.;
    double sigmaY = 0.;
    int radiusX = 0;
    int radiusY = 0;
};

inline constexpr InputSpec kEdgeDetailInputs[] = {
    InputSpec { .label = "Source" },
    InputSpec { .label = kEdgeDetailInputOriginalLabel, .role = InputRole::Aux, .optional = true },
    InputSpec { .label = kEdgeDetailInputMaskLabel, .role = InputRole::Aux, .optional = true },
};

struct EdgeDetailOp {
    using Params = EdgeDetailParams;

    static constexpr NodeSpec kNodeSpec = {
        .id = PLUGINID_NATRON_EDGEDETAIL,
        .label = "EdgeDetail",
        .description = "Restore the fine detail an edge extension smoothed away: the high frequencies of the Original, the image before the edge was extended, are added back to the Source under a mask.\n"
                       "\n"
                       "Each colour channel of the output is Source + Amount x (Original - Gaussian(Original, Size)) x mask, in straight (unpremultiplied) colour. Where the Original's region does not reach, no detail is added.\n"
                       "\n"
                       "Amount (default 1) scales the detail; 0 leaves the Source unchanged. Size (default 2) is the size of the Gaussian, in pixels, as the Blur node's FIR Gaussian takes it: a larger Size restores coarser detail. It follows the render scale.\n"
                       "\n"
                       "Mask Source chooses the mask: Source Layer (default) reads the Mask Layer channel of the Source, edge.mask by default, the layer an edge extension node writes its edge mask to by default, so that an edge extension node with its defaults, wired into the Source with the image before it wired into the Original, has its detail restored with no setup; Mask Alpha and Mask Luminance read the alpha or the luminance of the Mask input. With the Mask Layer missing from the Source, or the Mask input disconnected when it is chosen, the Source passes through.\n"
                       "\n"
                       "Source Premultiplied and Original Premultiplied: check them when that input's colour is premultiplied by its alpha; it is then unpremultiplied first. The output alpha is always the Source's. The output colour is straight; with Premultiply Output it is multiplied by the Source's alpha.\n"
                       "\n"
                       "Without the Original connected, the Source passes through. The node needs the red, green, blue and alpha channels: with fewer of them processed, it passes the Source through.\n"
                       "\n"
                       "Search tags: extend, edge extend, detail, grain, high pass, restore.",
        .grouping = PLUGIN_GROUP_FILTER,
        .majorVersion = PLUGIN_MAJOR_NATRON_EDGEDETAIL,
        .minorVersion = 0,
        .icon = NATRON_IMAGES_PATH "NativeNodes/EdgeDetail.png",
        .inputs = kEdgeDetailInputs,
    };

    static constexpr ImagePipelineSpec kPipeline = {
        .stages = { Stage::PassThroughUnprocessed },
        .layers = LayerPolicy::color(true, true, true, true),
        .op = OpKind::Passes,
    };

    void createKnobs(KnobHolder* holder,
                     const KnobPagePtr& page);

    Params bake(const KnobReader& reader) const;

    /**
     * @brief With Amount 0, without the Original, without the mask the Mask Source chooses (the
     * Mask input disconnected, or the Mask Layer missing from the Source).
     **/
    bool isIdentity(const Params& params,
                    const PassContext& context) const;

    /**
     * @brief The composite of renderOp()'s detail with the source; without the detail, the source
     * passes through. On the GPU the recorder computes the Original's straight plate over the
     * detail domain, its FIR Gaussian (GpuBlur's separable blur), then the composite with the
     * mask (Kernels/edgedetail.slang). The GPU takes the colour planes only, and no Gaussian
     * wider than gpu::kGpuBlurMaxRadius.
     **/
    PassList passes(const Params& params,
                    const PassContext& context) const;

    std::optional<GpuWeight> gpuWeight(const Params& params,
                                       const PassContext& context) const;

    /**
     * @brief Size along y, and Size over the pixel aspect ratio along x, at context's scale.
     **/
    static EdgeDetailGeometry geometry(const Params& params,
                                       const PassContext& context) WARN_UNUSED_RETURN;

    KnobDoubleWPtr amount;
    KnobDoubleWPtr size;
    KnobChoiceWPtr maskSource;
    KnobChannelSelectWPtr maskLayer;
    KnobBoolWPtr sourcePremultiplied;
    KnobBoolWPtr originalPremultiplied;
    KnobBoolWPtr premultiplyOutput;

    // The node, whose inputs and layers isIdentity() reads.
    const KnobHolder* holder = nullptr;
};

static_assert(PassesOp<EdgeDetailOp>);

class EdgeDetail
    : public ImageNode<EdgeDetailOp> {
public:
    static EffectInstance* BuildEffect(NodePtr node)
    {
        return new EdgeDetail(node);
    }

    explicit EdgeDetail(NodePtr node);

    virtual ~EdgeDetail();

    virtual void initializeKnobs() OVERRIDE FINAL;

    /**
     * @brief The Original over the window grown by the Gaussian's radius, and the Mask over the
     * window when the Mask Source reads it.
     **/
    virtual void getRegionsOfInterest(double time,
                                      const RenderScale& scale,
                                      const RectD& outputRoD,
                                      const RectD& renderWindow,
                                      ViewIdx view,
                                      RoIMap* ret) OVERRIDE FINAL;

    /**
     * @brief The Mask Layer's layer of the Source, when the Mask Source reads it.
     **/
    virtual void addInputLayersNeeded(double time,
                                      ViewIdx view,
                                      const std::list<ImageLayerDesc>& producedPlanes,
                                      EffectInstance::ComponentsNeededMap* comps) OVERRIDE FINAL;

    /**
     * @brief The Source's layer holding the Mask Layer channel, and that channel's index in it.
     * False with the Source disconnected, the Mask Layer None, or no such layer on the Source.
     **/
    bool resolveMaskLayer(double time,
                          ViewIdx view,
                          ImageLayerDesc* layer,
                          int* channel) const WARN_UNUSED_RETURN;

    /**
     * @brief Whether params restore nothing: isIdentity()'s cases.
     **/
    bool restoresNothing(const EdgeDetailParams& params) const WARN_UNUSED_RETURN;

    /**
     * @brief The Source in the Mask Layer's layer too, when the Mask Source reads it.
     **/
    virtual bool getGpuExtraInputLayers(int inputNb,
                                        const ImageLayerDesc& plane,
                                        double time,
                                        ViewIdx view,
                                        std::vector<ImageLayerDesc>* layers) const OVERRIDE FINAL WARN_UNUSED_RETURN;

    /**
     * @brief Every input but the Mask, which only the Mask Alpha and Mask Luminance sources read.
     **/
    virtual bool readsGpuInput(int inputNb,
                               const ImageLayerDesc& plane,
                               double time,
                               ViewIdx view) const OVERRIDE FINAL WARN_UNUSED_RETURN;

protected:
    /**
     * @brief The Mask in the layer renderOp() reads it in; every other input in plane, as
     * renderOp() maps the Original to the clip's components.
     **/
    virtual bool opPassesInputLayer(int inputNb,
                                    const ImageLayerDesc& plane,
                                    double time,
                                    ViewIdx view,
                                    ImageLayerDesc* layer) const OVERRIDE FINAL WARN_UNUSED_RETURN;

    /**
     * @brief The Original over outputRect grown by the Gaussian's radius; every other input over
     * outputRect.
     **/
    virtual RectI opPassesInputRoI(int inputNb,
                                   double time,
                                   ViewIdx view,
                                   const RectI& outputRect,
                                   const RenderScale& scale) const OVERRIDE FINAL WARN_UNUSED_RETURN;

    virtual StatusEnum renderOp(const RenderActionArgs& args,
                                const StagePlan& plan) OVERRIDE FINAL WARN_UNUSED_RETURN;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Filter_EdgeDetail_h
