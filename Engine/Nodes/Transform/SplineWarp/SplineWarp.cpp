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

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "SplineWarp.h"

#include <algorithm>
#include <atomic>
#include <bitset>
#include <cassert>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <limits>
#include <list>
#include <memory>
#include <mutex>
#include <span>
#include <unordered_map>
#include <vector>

#include "Engine/AppInstance.h"
#include "Engine/AppManager.h"
#include "Engine/Bezier.h"
#include "Engine/ContentHasher.h"
#include "Engine/Image.h"
#include "Engine/ImageLayerDesc.h"
#include "Engine/InverseWarpChain.h"
#include "Engine/KnobChannelSelect.h"
#include "Engine/KnobChannelSet.h"
#include "Engine/KnobLayerSelect.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/NodeMetadata.h"
#include "Engine/Nodes/Image/PassExecutor.h"
#include "Engine/Nodes/Image/PixelKernel.h"
#include "Engine/Nodes/Image/ResampleExecutor.h"
#include "Engine/Nodes/Image/StagePlan.h"
#include "Engine/Nodes/Image/TransformMath.h"
#include "Engine/Nodes/KnobReader.h"
#include "Engine/Nodes/Transform/SplineWarp/SplineWarpContext.h"
#include "Engine/Nodes/Transform/SplineWarp/SplineWarpGpu.h"
#include "Engine/Nodes/Transform/WarpGpu.h"
#include "Engine/ParallelRenderArgs.h"
#include "Engine/Project.h"
#include "Engine/RectD.h"
#include "Engine/RectI.h"
#include "Engine/RotoLayer.h"
#include "Engine/TimeLine.h"
#include "Engine/Transform.h"
#include "Engine/VectorFollowBake.h"

#ifdef NATRON_HAVE_GPU
#include "Engine/Gpu/GpuRecord.h"
#include "Engine/Gpu/GpuWrap.h"
#endif

NATRON_NAMESPACE_ENTER

using TransformMath::Mat3;

namespace {

// Points per edge of the Source's region of definition sent through the forward map for the
// union bbox.
const int kRoDEdgeSamples = 32;

// Entries of the per-time caches: every sub-frame of one render, and a few renders more.
const std::size_t kTimeCacheSize = kSplineWarpMaxSubFrames + 4;

// Where a coordinate lands outside every image, so it reads black.
const float kOutsideCoord = -1e9f;

void
mergePoint(RectD* r,
           bool* any,
           double x,
           double y)
{
    if (!*any) {
        r->set(x, y, x, y);
        *any = true;
    } else {
        r->merge(x, y, x, y);
    }
}

// Scales the displacement of the pixels x1 to x1 + n - 1 of row y by the Map value m:
// s' = c + m (s - c), with c the pixel centre, and, by the product rule, J' = I + m (J - I) +
// (s - c) (grad m)^T, the gradient from central differences, which reads one pixel past the row.
// A pixel at m = 1 with no gradient keeps its floats untouched, so a white Map is bit-exact with no
// Map; one at m = 0 lands exactly on its centre, which the left-in-place copy recognises. A chained
// row's doubles are scaled without rounding to float, as the chain maps them.
template <typename T>
void
scaleRowByMap(const MapPlane& map,
              int x1,
              int y,
              int n,
              T* sx,
              T* sy,
              T* jacobian)
{
    const double cy = (double)y + 0.5;

    for (int i = 0; i < n; ++i) {
        const int x = x1 + i;
        const float m = map.at(x, y);
        const double gx = 0.5 * ((double)map.at(x + 1, y) - (double)map.at(x - 1, y));
        const double gy = 0.5 * ((double)map.at(x, y + 1) - (double)map.at(x, y - 1));
        if ((m == 1.f) && (gx == 0.) && (gy == 0.)) {
            continue;
        }
        const double cx = (double)x + 0.5;
        const double dx = (double)sx[i] - cx;
        const double dy = (double)sy[i] - cy;
        if (m == 0.f) {
            sx[i] = (T)cx;
            sy[i] = (T)cy;
        } else {
            sx[i] = (T)(cx + (double)m * dx);
            sy[i] = (T)(cy + (double)m * dy);
        }
        if (jacobian) {
            T* J = &jacobian[(std::size_t)i * 4];
            J[0] = (T)(1. + (double)m * ((double)J[0] - 1.) + dx * gx);
            J[1] = (T)((double)m * (double)J[1] + dx * gy);
            J[2] = (T)((double)m * (double)J[2] + dy * gx);
            J[3] = (T)(1. + (double)m * ((double)J[3] - 1.) + dy * gy);
        }
    }
}

// An overlay point's source through the field, its displacement scaled by the Map value at the
// point as scaleRowByMap() scales a pixel's.
void
scaleOverlaySourceByMap(const MapOverlaySampler& map,
                        const Point& p,
                        Point* source)
{
    const double m = map.value(p);

    source->x = p.x + m * (source->x - p.x);
    source->y = p.y + m * (source->y - p.y);
}

// Sends Source positions outside the format outside every image under EdgeMode::Black, or onto the
// format's edge pixels under Stretch, as the cropped Source a resample reads would.
void
cropRowToFormat(const RectI& format,
                EdgeMode edgeMode,
                int n,
                float* sx,
                float* sy)
{
    for (int i = 0; i < n; ++i) {
        if ((sx[i] >= format.x1) && (sx[i] <= format.x2) && (sy[i] >= format.y1) && (sy[i] <= format.y2)) {
            continue;
        }
        if ((edgeMode == EdgeMode::Black) || format.isNull()) {
            sx[i] = kOutsideCoord;
            sy[i] = kOutsideCoord;
        } else {
            sx[i] = std::min(std::max(sx[i], (float)format.x1 + 0.5f), (float)format.x2 - 0.5f);
            sy[i] = std::min(std::max(sy[i], (float)format.y1 + 0.5f), (float)format.y2 - 0.5f);
        }
    }
}

#ifdef NATRON_HAVE_GPU
// A scratch buffer of the context holding bytes (a multiple of 4), null when none can be bound.
gpu::GpuBuffer*
uploadScratch(gpu::GpuRecordContext& ctx,
              const void* data,
              std::size_t bytes)
{
    if ((bytes == 0) || (bytes > ctx.maxScratchBytes())) {
        return nullptr;
    }
    gpu::GpuBuffer* buffer = nullptr;
    if (!ctx.scratch(bytes, buffer) || !buffer) {
        return nullptr;
    }
    // GpuRecordContext::updateBuffer() writes at most 64 KiB at a time.
    const std::size_t chunk = 65536;
    const std::byte* p = static_cast<const std::byte*>(data);
    for (std::size_t offset = 0; offset < bytes; offset += chunk) {
        if (!ctx.updateBuffer(*buffer, offset, std::span<const std::byte>(p + offset, std::min(chunk, bytes - offset)))) {
            return nullptr;
        }
    }

    return buffer;
}

gpu::GpuWrapView
toGpuWrapView(const GpuImageView& view)
{
    gpu::GpuWrapView out;
    out.buffer = view.buffer;
    out.offsetFloats = view.byteOffset / sizeof(float);
    out.bounds = gpu::GpuWrapRect { view.bounds.x1, view.bounds.y1, view.bounds.x2, view.bounds.y2 };
    out.strideFloats = (uint32_t)view.rowStrideFloats;
    out.nComps = (uint32_t)view.nComps;

    return out;
}
#endif // ifdef NATRON_HAVE_GPU

} // anonymous namespace

SplineWarp::SplineWarp(NodePtr node)
    : StagedImageEffect(node)
    , _syncingAmounts(false)
    , _syncingTransform(false)
    // Built here, as RotoPaint's is: Node::load() ends the knob bracket with endChanges(), which
    // already calls knobChanged() and so forwards to the interact.
    , _ui(SplineWarpInteract::create(this))
    , _panelHook(new SplineWarpPanelHook(_ui))
    , _draftDrag(false)
    , _samples(kTimeCacheSize)
    , _maps(kTimeCacheSize)
    , _forwardMaps(kTimeCacheSize)
    , _meshes(kTimeCacheSize)
    , _forwardMeshes(kTimeCacheSize)
    , _subFrameFields(kSplineWarpMaxSubFrames)
    , _cookieMasks(kTimeCacheSize)
{
}

SplineWarp::~SplineWarp()
{
}

const NodeSpec*
SplineWarp::nodeSpec() const
{
    return &kSplineWarpNodeSpec;
}

const ImagePipelineSpec&
SplineWarp::imagePipelineSpec() const
{
    return staticImagePipelineSpec<kSplineWarpPipeline, kSplineWarpNodeSpec>();
}

std::string
SplineWarp::getInputHint(int inputNb) const
{
    if (inputNb == kSplineWarpInputSource) {
        return tr("The image to warp.").toStdString();
    }
    if (inputNb == kSplineWarpInputVectors) {
        return tr(kVectorFollowInputHint).toStdString();
    }
    if (inputNb == kSplineWarpInputMap) {
        return tr("How much of the warp each output pixel gets: none where the Map is black, all of it where it "
                  "is white. Read at the output pixel. With no Map connected, the whole warp applies.")
            .toStdString();
    }

    return EffectInstance::getInputHint(inputNb);
}

bool
SplineWarp::isInputFirstOnSide(int inputNb) const
{
    return inputNb == kSplineWarpInputVectors;
}

EffectInstance::CurveContextKindEnum
SplineWarp::getCurveContextKind() const
{
    return eCurveContextKindGeometry;
}

RotoCurveContextPtr
SplineWarp::createGeometryCurveContext(const NodePtr& node) const
{
    return SplineWarpContext::create(node);
}

RotoCurvePanelHook*
SplineWarp::getCurvePanelHook() const
{
    return _panelHook.get();
}

static SplineWarpContextPtr splineWarpContext(const SplineWarp& effect);

namespace {
// The layer of an outputMask value: false for None, a malformed value or a colour channel, which
// is the warped Source's own.
bool
outputMaskLayerOf(const std::string& value,
                  ImageLayerDesc* layer)
{
    const std::string::size_type dot = value.rfind('.');
    if ((dot == std::string::npos) || (dot == 0) || (dot + 1 >= value.size())) {
        return false;
    }
    const std::string layerID = value.substr(0, dot);
    if (ImageLayerDesc::isColorLayer(layerID)) {
        return false;
    }
    *layer = ImageLayerDesc(layerID, std::vector<std::string>(1, value.substr(dot + 1)));

    return true;
}
} // anonymous namespace

void
SplineWarp::initializeKnobs()
{
    const KnobPagePtr page = createKnob<KnobPage>(tr("Warp"));

    KnobDoublePtr amount = createKnob<KnobDouble>(tr("Amount"));
    amount->setName(kSplineWarpParamAmount);
    amount->setHintToolTip(tr("How far every link moves its destination toward its source before the solve, on top of "
                              "each link's own amount: at 0 nothing moves, at 1 each source curve lands on its "
                              "destination curve."));
    amount->setDefaultValue(1.);
    amount->setMinimum(0.);
    amount->setMaximum(1.);
    amount->setDisplayMinimum(0.);
    amount->setDisplayMaximum(1.);
    page->addKnob(amount);
    _amount = amount;

    KnobBoolPtr invert = createKnob<KnobBool>(tr("Invert"));
    invert->setName(kSplineWarpParamInvert);
    invert->setHintToolTip(tr("Swap the source and destination of every link, so the warp goes the other way."));
    invert->setDefaultValue(false);
    page->addKnob(invert);
    _invert = invert;

    KnobDoublePtr layerAmount = createKnob<KnobDouble>(tr("Layer Amount"));
    layerAmount->setName(kSplineWarpParamLayerAmount);
    layerAmount->setHintToolTip(tr("How far the links whose destination curves are in the selected layers move, on top of "
                                   "Amount and each link's own amount; nested layers multiply. Enabled when only layers "
                                   "and the curves inside them are selected, and edits every selected layer."));
    layerAmount->setDefaultValue(1.);
    layerAmount->setMinimum(0.);
    layerAmount->setMaximum(1.);
    layerAmount->setDisplayMinimum(0.);
    layerAmount->setDisplayMaximum(1.);
    // The amount lives on the layers; the knob only shows and edits the selected ones.
    layerAmount->setIsPersistent(false);
    layerAmount->setEvaluateOnChange(false);
    layerAmount->setAllDimensionsEnabled(false);
    page->addKnob(layerAmount);
    _layerAmount = layerAmount;

    KnobDoublePtr linkAmount = createKnob<KnobDouble>(tr("Link Amount"));
    linkAmount->setName(kSplineWarpParamLinkAmount);
    linkAmount->setHintToolTip(tr("How far the links of the selected curves move their destinations toward their sources, "
                                  "on top of Amount and the layers' amounts. Enabled when every selected curve is "
                                  "linked."));
    linkAmount->setDefaultValue(1.);
    linkAmount->setMinimum(0.);
    linkAmount->setMaximum(1.);
    linkAmount->setDisplayMinimum(0.);
    linkAmount->setDisplayMaximum(1.);
    linkAmount->setIsPersistent(false);
    linkAmount->setEvaluateOnChange(false);
    linkAmount->setAllDimensionsEnabled(false);
    page->addKnob(linkAmount);
    _linkAmount = linkAmount;

    KnobBoolPtr boundaryBBox = createKnob<KnobBool>(tr("Boundary Bbox"));
    boundaryBBox->setName(kSplineWarpParamBoundaryBBox);
    boundaryBBox->setHintToolTip(tr("Hold the edges of the Source's format still, without masking anything, so the warp "
                                    "eases out toward them instead of moving the whole image."));
    boundaryBBox->setDefaultValue(true);
    boundaryBBox->setAnimationEnabled(false);
    page->addKnob(boundaryBBox);
    _boundaryBBox = boundaryBBox;

    KnobBoolPtr cropToFormat = createKnob<KnobBool>(tr("Crop To Format"));
    cropToFormat->setName(kSplineWarpParamCropToFormat);
    cropToFormat->setHintToolTip(tr("Sample the Source only inside its format, and keep the output inside it. Off, the "
                                    "warp can pull in the Source's pixels outside the format, and the whole of the "
                                    "Source's region of definition is warped, which costs more."));
    cropToFormat->setDefaultValue(true);
    cropToFormat->setAnimationEnabled(false);
    page->addKnob(cropToFormat);
    _cropToFormat = cropToFormat;

    KnobChannelSelectPtr outputMask = createKnob<KnobChannelSelect>(tr("Output Mask"));
    outputMask->setName(kSplineWarpParamOutputMask);
    outputMask->setAnimationEnabled(false);
    outputMask->setDefaultValue(outputMask->encode(std::string(kSplineWarpOutputMaskLayer) + "." + kSplineWarpOutputMaskChannel));
    outputMask->setHintToolTip(tr("The channel the mask of the cookie cutter curves is written to, warped as the Source "
                                  "is. A channel of a layer other than the colour layer, or None; the layer is added to "
                                  "the output whether or not the Source has it. Enabled while some curve is a cookie "
                                  "cutter."));
    outputMask->setAllDimensionsEnabled(false);
    // The channel names the layer this node produces, which the downstream layer menus list.
    outputMask->setIsMetadataSlave(true);
    page->addKnob(outputMask);
    _outputMask = outputMask;
    // The mask is written to a layer of the output, not read from an input.
    getNode()->declareLayerKnob(outputMask, -1, LayerKnobSpec::eRoleTarget);

    KnobBoolPtr outputUV = createKnob<KnobBool>(tr("Output UV"));
    outputUV->setName(kSplineWarpParamOutputUV);
    outputUV->setHintToolTip(tr("Also write where each output pixel samples the Source from, as coordinates "
                                "normalised to the Source's format, to the Output UV Layer: U and V from 0 to 1 "
                                "across the format, origin at the bottom left, then B = 0 and A. A is 0 where Crop To "
                                "Format sends the pixel outside the format under the Black edge mode, and 1 elsewhere. "
                                "Feeding that layer to an STMap's UV input over the same Source rebuilds this warp. "
                                "Amount, Invert, the boundaries, the Map and Crop To Format shape it; the mask and mix "
                                "do not, and motion blur averages it over the shutter."));
    outputUV->setDefaultValue(false);
    outputUV->setAnimationEnabled(false);
    outputUV->setIsMetadataSlave(true);
    page->addKnob(outputUV);
    _outputUV = outputUV;

    KnobLayerSelectPtr outputUVLayer = createKnob<KnobLayerSelect>(tr("Output UV Layer"));
    outputUVLayer->setName(kSplineWarpParamOutputUVLayer);
    outputUVLayer->setWithChannelButtons(false);
    outputUVLayer->setAnimationEnabled(false);
    outputUVLayer->setIsMetadataSlave(true);
    outputUVLayer->setDefaultValue(outputUVLayer->encode(kSplineWarpOutputUVLayer, std::vector<std::string>()));
    outputUVLayer->setHintToolTip(tr("The layer Output UV writes to, SplineWarpUV by default: U, V, B and A go to its "
                                     "first four channels. A layer other than the colour layer; it is added to the "
                                     "output whether or not the Source has it. Choosing \"New layer...\" creates a "
                                     "project layer. Enabled while Output UV is on."));
    page->addKnob(outputUVLayer);
    _outputUVLayer = outputUVLayer;
    getNode()->declareLayerKnob(outputUVLayer, -1, LayerKnobSpec::eRoleTarget);

    KnobBoolPtr outputVector = createKnob<KnobBool>(tr("Output Vector"));
    outputVector->setName(kSplineWarpParamOutputVector);
    outputVector->setHintToolTip(tr("Also write, to the Output Vector Layer, how far each output pixel samples the "
                                    "Source from its own centre, in full-resolution pixels: X then Y. Feeding that "
                                    "layer to an IDistort's UV input over the same Source rebuilds this warp; IDistort "
                                    "has no alpha to black out what Crop To Format leaves outside the format. Amount, "
                                    "Invert, the boundaries, the Map and Crop To Format shape it; the mask and mix do "
                                    "not, and motion blur averages it over the shutter."));
    outputVector->setDefaultValue(false);
    outputVector->setAnimationEnabled(false);
    outputVector->setIsMetadataSlave(true);
    page->addKnob(outputVector);
    _outputVector = outputVector;

    KnobLayerSelectPtr outputVectorLayer = createKnob<KnobLayerSelect>(tr("Output Vector Layer"));
    outputVectorLayer->setName(kSplineWarpParamOutputVectorLayer);
    outputVectorLayer->setWithChannelButtons(false);
    outputVectorLayer->setAnimationEnabled(false);
    outputVectorLayer->setIsMetadataSlave(true);
    outputVectorLayer->setDefaultValue(outputVectorLayer->encode(kSplineWarpOutputVectorLayer, std::vector<std::string>()));
    outputVectorLayer->setHintToolTip(tr("The layer Output Vector writes to, SplineWarpVector by default: X and Y go to "
                                         "its first two channels and any further channel gets 0. A layer other than the "
                                         "colour layer, and other than Output UV's; it is added to the output whether or "
                                         "not the Source has it. Choosing \"New layer...\" creates a project layer. "
                                         "Enabled while Output Vector is on."));
    page->addKnob(outputVectorLayer);
    _outputVectorLayer = outputVectorLayer;
    getNode()->declareLayerKnob(outputVectorLayer, -1, LayerKnobSpec::eRoleTarget);

    KnobGroupPtr mapGroup = createKnob<KnobGroup>(tr("Map"));
    mapGroup->setName("map");
    mapGroup->setHintToolTip(tr("How the Map input scales the warp per pixel.").toStdString());
    mapGroup->setDefaultValue(false);
    page->addKnob(mapGroup);
    _map.createKnobs(this, page, kMapWarpKnobHints, mapGroup);
    _map.declareLayerKnob(getNode(), kSplineWarpInputMap);

    const KnobPagePtr transformPage = createKnob<KnobPage>(tr("Transform"));

    if (RotoCurveContextPtr context = getNode()->getCurveContext()) {
        context->createTransformKnobs(transformPage);
        const RotoCurveContext::TransformKnobs knobs = context->getTransformKnobs();
        getNode()->addTransformInteract(knobs.translate, knobs.scale, knobs.scaleUniform, knobs.rotate, knobs.skewX, knobs.skewY,
                                        knobs.skewOrder, knobs.center, KnobBoolPtr() /*invert*/);
    }

    const KnobPagePtr renderPage = createKnob<KnobPage>(tr("Render"));

    KnobChoicePtr solver = createKnob<KnobChoice>(tr("Solver"));
    solver->setName(kSplineWarpParamSolver);
    solver->setHintToolTip(tr("How the warp between the curves is computed."));
    {
        std::vector<ChoiceOption> options;
        options.push_back(ChoiceOption(kSplineWarpSolverTps, tr("Thin Plate Spline").toStdString(),
                                       tr("A thin-plate spline through the curve samples: the smoothest map that moves "
                                          "each sample where it is asked to.")
                                           .toStdString()));
        options.push_back(ChoiceOption(kSplineWarpSolverMesh, tr("Mesh").toStdString(),
                                       tr("A triangle mesh through the curve samples, its edges along the curves: "
                                          "each triangle moves on its own, so the warp stays local to the curves "
                                          "and eases out to the edges of the image.")
                                           .toStdString()));
        solver->populateChoices(options);
    }
    solver->setDefaultValue(0);
    solver->setAnimationEnabled(false);
    renderPage->addKnob(solver);
    _solver = solver;

    KnobDoublePtr smoothness = createKnob<KnobDouble>(tr("Smoothness"));
    smoothness->setName(kSplineWarpParamSmoothness);
    smoothness->setHintToolTip(tr("How much the solve may stray from the curves to keep the warp smooth. At 0 every "
                                  "curve sample lands exactly where it is asked to; higher values relax the fit, which "
                                  "tames folds where curves pull against each other."));
    smoothness->setDefaultValue(0.);
    smoothness->setMinimum(0.);
    smoothness->setDisplayMinimum(0.);
    smoothness->setDisplayMaximum(1.);
    renderPage->addKnob(smoothness);
    _smoothness = smoothness;

    KnobDoublePtr curveResolution = createKnob<KnobDouble>(tr("Curve Resolution"));
    curveResolution->setName(kSplineWarpParamCurveResolution);
    curveResolution->setHintToolTip(tr("The distance, in full-resolution pixels, between consecutive samples along the "
                                       "curves. Smaller values follow the curves more closely and cost more to solve; "
                                       "the number of samples is capped."));
    curveResolution->setDefaultValue(4.);
    curveResolution->setMinimum(0.5);
    curveResolution->setDisplayMinimum(1.);
    curveResolution->setDisplayMaximum(32.);
    curveResolution->setAnimationEnabled(false);
    renderPage->addKnob(curveResolution);
    _curveResolution = curveResolution;

    KnobDoublePtr boundaryCurveResolution = createKnob<KnobDouble>(tr("Boundary Curve Resolution"));
    boundaryCurveResolution->setName(kSplineWarpParamBoundaryCurveResolution);
    boundaryCurveResolution->setHintToolTip(tr("The distance, in full-resolution pixels, between consecutive samples "
                                               "along the boundaries' feathers and the format's edges."));
    boundaryCurveResolution->setDefaultValue(4.);
    boundaryCurveResolution->setMinimum(0.5);
    boundaryCurveResolution->setDisplayMinimum(1.);
    boundaryCurveResolution->setDisplayMaximum(32.);
    boundaryCurveResolution->setAnimationEnabled(false);
    renderPage->addKnob(boundaryCurveResolution);
    _boundaryCurveResolution = boundaryCurveResolution;

    KnobDoublePtr fieldResolution = createKnob<KnobDouble>(tr("Field Resolution"));
    fieldResolution->setName(kSplineWarpParamFieldResolution);
    fieldResolution->setHintToolTip(tr("The spacing, in full-resolution pixels, of the grid the warp is evaluated on; "
                                       "pixels between grid points are interpolated. Smaller values are more accurate "
                                       "and slower."));
    fieldResolution->setDefaultValue(8.);
    fieldResolution->setMinimum(1.);
    fieldResolution->setDisplayMinimum(1.);
    fieldResolution->setDisplayMaximum(64.);
    fieldResolution->setAnimationEnabled(false);
    renderPage->addKnob(fieldResolution);
    _fieldResolution = fieldResolution;

    KnobIntPtr previewResolution = createKnob<KnobInt>(tr("Preview Resolution"));
    previewResolution->setName(kSplineWarpParamPreviewResolution);
    previewResolution->setHintToolTip(tr("The quality, in percent, of the warp while a drag renders in draft: the field "
                                         "step is Field Resolution × 100 / Preview Resolution, and the curves are sampled "
                                         "more coarsely with it. At 100 the draft warp is solved and evaluated as finely as "
                                         "the full render."));
    previewResolution->setDefaultValue(25);
    previewResolution->setMinimum(1);
    previewResolution->setMaximum(100);
    previewResolution->setDisplayMinimum(1);
    previewResolution->setDisplayMaximum(100);
    previewResolution->setAnimationEnabled(false);
    renderPage->addKnob(previewResolution);
    _previewResolution = previewResolution;

    KnobChoicePtr filter = createKnob<KnobChoice>(tr(kResamplerParamFilterTypeLabel));
    filter->setName(kResamplerParamFilterType);
    filter->setHintToolTip(tr(kResamplerParamFilterTypeHint));
    {
        const std::vector<Resampler::ChoiceOption>& filters = Resampler::filterOptions();
        std::vector<ChoiceOption> options;
        for (std::size_t i = 0; i < filters.size(); ++i) {
            options.push_back(ChoiceOption(filters[i].id, filters[i].label, filters[i].hint));
        }
        filter->populateChoices(options);
    }
    filter->setDefaultValue((int)Resampler::eFilterCubic);
    filter->setAddNewLine(false);
    filter->setSpacingBetweenItems(1);
    renderPage->addKnob(filter);
    _filter = filter;

    KnobBoolPtr clamp = createKnob<KnobBool>(tr(kResamplerParamFilterClampLabel));
    clamp->setName(kResamplerParamFilterClamp);
    clamp->setHintToolTip(tr(kResamplerParamFilterClampHint));
    clamp->setDefaultValue(false);
    clamp->setAddNewLine(false);
    clamp->setSpacingBetweenItems(1);
    renderPage->addKnob(clamp);
    _clamp = clamp;

    _filterKnobs.create(this, renderPage, filter, clamp);

    KnobChoicePtr bbox = createKnob<KnobChoice>(tr("Bbox"));
    bbox->setName(kSplineWarpParamBBox);
    bbox->setHintToolTip(tr("The region of definition of the output."));
    {
        std::vector<ChoiceOption> options;
        options.push_back(ChoiceOption(kSplineWarpBBoxSource, tr("Source").toStdString(),
                                       tr("The Source's region of definition.").toStdString()));
        options.push_back(ChoiceOption(kSplineWarpBBoxUnion, tr("Union").toStdString(),
                                       tr("The Source's region of definition, grown to hold where the warp moves its "
                                          "edges and the destination curves.")
                                           .toStdString()));
        bbox->populateChoices(options);
    }
    bbox->setDefaultValue(0);
    bbox->setAnimationEnabled(false);
    renderPage->addKnob(bbox);
    _bbox = bbox;

    KnobDoublePtr motionBlur = createKnob<KnobDouble>(tr("Motion Blur"));
    motionBlur->setName(kSplineWarpParamMotionBlur);
    motionBlur->setHintToolTip(tr("Quality of motion blur rendering. 0 disables motion blur, 1 is a good value. Increasing this slows down "
                                  "rendering. The warp is solved at the larger of 13 and 40 × Motion Blur / 3 times spread evenly over the "
                                  "shutter, at most %1, and the results are averaged.")
                                   .arg(kSplineWarpMaxSubFrames));
    motionBlur->setMinimum(0.);
    motionBlur->setMaximum(100.);
    motionBlur->setDisplayMinimum(0.);
    motionBlur->setDisplayMaximum(4.);
    motionBlur->setIncrement(0.01);
    motionBlur->setDefaultValue(0.);
    renderPage->addKnob(motionBlur);
    _motionBlur = motionBlur;

    KnobDoublePtr shutter = createKnob<KnobDouble>(tr("Shutter"));
    shutter->setName(kSplineWarpParamShutter);
    shutter->setHintToolTip(tr("Controls how long (in frames) the shutter should remain open."));
    shutter->setMinimum(0.);
    shutter->setMaximum(2.);
    shutter->setDisplayMinimum(0.);
    shutter->setDisplayMaximum(2.);
    shutter->setIncrement(0.01);
    shutter->setDefaultValue(0.5);
    renderPage->addKnob(shutter);
    _shutter = shutter;

    KnobChoicePtr shutterOffset = createKnob<KnobChoice>(tr(kResamplerParamShutterOffsetLabel));
    shutterOffset->setName(kResamplerParamShutterOffset);
    shutterOffset->setHintToolTip(tr(kResamplerParamShutterOffsetHint));
    {
        const std::vector<Resampler::ChoiceOption>& offsets = Resampler::shutterOffsetOptions();
        std::vector<ChoiceOption> options;
        for (std::size_t i = 0; i < offsets.size(); ++i) {
            options.push_back(ChoiceOption(offsets[i].id, offsets[i].label, offsets[i].hint));
        }
        shutterOffset->populateChoices(options);
    }
    shutterOffset->setDefaultValue((int)Resampler::eShutterOffsetStart);
    renderPage->addKnob(shutterOffset);
    _shutterOffset = shutterOffset;

    KnobDoublePtr shutterCustomOffset = createKnob<KnobDouble>(tr(kResamplerParamShutterCustomOffsetLabel));
    shutterCustomOffset->setName(kResamplerParamShutterCustomOffset);
    shutterCustomOffset->setHintToolTip(tr(kResamplerParamShutterCustomOffsetHint));
    shutterCustomOffset->setMinimum(-1.);
    shutterCustomOffset->setMaximum(1.);
    shutterCustomOffset->setDisplayMinimum(-1.);
    shutterCustomOffset->setDisplayMaximum(1.);
    shutterCustomOffset->setIncrement(0.1);
    shutterCustomOffset->setDefaultValue(0.);
    renderPage->addKnob(shutterCustomOffset);
    _shutterCustomOffset = shutterCustomOffset;

    addStageKnobs(page);

    // The node's curve context exists by now (Node::createRotoContextConditionnally()).
    _ui->connectToCurveContext();
    _ui->createViewerButtonKnobs(page);
    _ui->createDisplayKnobs(page);
    _vectorFollow.reset(new VectorFollowControls(this, _ui.get(), kSplineWarpInputVectors));
    _vectorFollow->createKnobs(page, page);
    _vectorFollow->setSelectedPointsProvider([this]() {
        std::list<VectorFollowPointsPtr> points;
        SplineWarpLinkPtr link;
        int index = -1;
        SplineWarpContextPtr context = splineWarpContext(*this);
        if (context && _ui->getSelectedCorrespondence(&link, &index)) {
            if (VectorFollowPointsPtr correspondence = context->makeCorrespondenceFollowPoints(link, index)) {
                points.push_back(correspondence);
            }
        }

        return points;
    });
    _panelHook->setVectorFollowControls(_vectorFollow.get());
    _ui->createToolbar();
    _ui->createRightClickMenuKnobs(page);
    selectDefaultTool();

    RotoCurveContextPtr curveContext = getNode()->getCurveContext();
    if (curveContext) {
        QObject::connect(curveContext.get(), &RotoCurveContext::selectionChanged, this, [this](int) {
            syncAmountKnobs();
            if (SplineWarpContextPtr context = splineWarpContext(*this)) {
                context->refreshSelectedTransformTies();
            }
            syncTransformKnobs();
        });
        // Linking and unlinking change which selections linkAmount edits.
        // So does setting cookie cutters, which enable the Output Mask knob.
        QObject::connect(curveContext.get(), &RotoCurveContext::itemPanelColumnsChanged, this, [this](const RotoItemPtr&) {
            syncAmountKnobs();
            syncTransformKnobs();
            updateCookieKnobsEnabled();
            refreshOutputMaskLayer();
        });
    }

    updateFilterVisibility(getApp()->getTimeLine()->currentFrame(), ViewIdx(0));
    updateSmoothnessVisibility();
    updateCookieKnobsEnabled();
    registerOutputMaskLayer();
    updateDataKnobsEnabled();
    registerOutputDataLayers();
} // SplineWarp::initializeKnobs

void
SplineWarp::selectDefaultTool()
{
    KnobButtonPtr defaultAction = _ui->selectAllAction.lock();
    _ui->setCurrentTool(defaultAction);
    _ui->onRoleChangedInternal(_ui->selectToolGroup.lock());
    _ui->onToolChangedInternal(defaultAction);
}

void
SplineWarp::updateFilterVisibility(double time,
                                   ViewIdx view)
{
    _filterKnobs.updateVisibility(time, view);
}

void
SplineWarp::updateSmoothnessVisibility()
{
    KnobChoicePtr solver = _solver.lock();
    KnobDoublePtr smoothness = _smoothness.lock();

    if (!solver || !smoothness) {
        return;
    }
    smoothness->setSecret(solver->getValue() == 1);
}

static SplineWarpContextPtr
splineWarpContext(const SplineWarp& effect)
{
    NodePtr node = effect.getNode();

    return node ? std::dynamic_pointer_cast<SplineWarpContext>(node->getCurveContext()) : SplineWarpContextPtr();
}

void
SplineWarp::updateCookieKnobsEnabled()
{
    SplineWarpContextPtr context = splineWarpContext(*this);
    const bool any = context && !context->getCookieCutters().empty();
    KnobChannelSelectPtr outputMask = _outputMask.lock();
    if (outputMask) {
        outputMask->setAllDimensionsEnabled(any);
    }
}

void
SplineWarp::refreshOutputMaskLayer()
{
    ImageLayerDesc layer;
    const std::string produced = getOutputMaskLayer(getApp()->getTimeLine()->currentFrame(), ViewIdx(0), &layer) ? layer.getLayerID() : std::string();

    if (produced == _outputMaskLayer) {
        return;
    }
    _outputMaskLayer = produced;
    // A role change only rehashes and renders; the layer menus downstream follow the metadata.
    refreshMetadataSideEffects();
}

void
SplineWarp::registerOutputMaskLayer()
{
    KnobChannelSelectPtr outputMask = _outputMask.lock();
    AppInstancePtr app = getApp();
    ProjectPtr project = app ? app->getProject() : ProjectPtr();
    ImageLayerDesc layer;

    if (!outputMask || !project || !outputMaskLayerOf(outputMask->get(), &layer)) {
        return;
    }
    std::string error;
    project->addLayer(layer, LayerRegistryEntry::eOriginPlugin, &error);
}

void
SplineWarp::registerOutputDataLayers()
{
    AppInstancePtr app = getApp();
    ProjectPtr project = app ? app->getProject() : ProjectPtr();

    if (!project) {
        return;
    }
    const std::pair<KnobLayerSelectPtr, DataPlaneEnum> selectors[] = {
        std::make_pair(_outputUVLayer.lock(), eDataPlaneUV),
        std::make_pair(_outputVectorLayer.lock(), eDataPlaneVector),
    };
    for (const std::pair<KnobLayerSelectPtr, DataPlaneEnum>& selector : selectors) {
        const ImageLayerDesc layer = defaultOutputDataLayer(selector.second);
        if (!selector.first || (selector.first->getLayer() != layer.getLayerID())) {
            continue;
        }
        std::string error;
        project->addLayer(layer, LayerRegistryEntry::eOriginPlugin, &error);
    }
}

void
SplineWarp::updateDataKnobsEnabled()
{
    const std::pair<KnobBoolPtr, KnobLayerSelectPtr> pairs[] = {
        std::make_pair(_outputUV.lock(), _outputUVLayer.lock()),
        std::make_pair(_outputVector.lock(), _outputVectorLayer.lock()),
    };
    for (const std::pair<KnobBoolPtr, KnobLayerSelectPtr>& pair : pairs) {
        if (pair.first && pair.second) {
            pair.second->setAllDimensionsEnabled(pair.first->getValue());
        }
    }
}

namespace {
struct AmountTargets {
    std::list<RotoLayerPtr> layers;
    // Some layers are selected, and every selected curve is inside one of them.
    bool onlyLayers = false;
    std::vector<SplineWarpLinkPtr> links;
    // Some curves are selected, and every one is linked.
    bool allLinked = false;
};

AmountTargets
amountTargets(const SplineWarpContext& context)
{
    AmountTargets targets;
    const std::list<RotoItemPtr> selected = context.getSelectedItems();
    std::list<BezierPtr> curves;

    for (std::list<RotoItemPtr>::const_iterator it = selected.begin(); it != selected.end(); ++it) {
        if (RotoLayerPtr layer = std::dynamic_pointer_cast<RotoLayer>(*it)) {
            targets.layers.push_back(layer);
        } else if (BezierPtr curve = std::dynamic_pointer_cast<Bezier>(*it)) {
            curves.push_back(curve);
        }
    }
    bool curvesInLayers = true;
    bool allLinked = !curves.empty();
    for (std::list<BezierPtr>::const_iterator it = curves.begin(); it != curves.end(); ++it) {
        bool inside = false;
        for (RotoLayerPtr layer = (*it)->getParentLayer(); layer && !inside; layer = layer->getParentLayer()) {
            inside = std::find(targets.layers.begin(), targets.layers.end(), layer) != targets.layers.end();
        }
        curvesInLayers = curvesInLayers && inside;
        SplineWarpLinkPtr link = context.getLink(*it);
        if (!link) {
            allLinked = false;
        } else if (std::find(targets.links.begin(), targets.links.end(), link) == targets.links.end()) {
            targets.links.push_back(link);
        }
    }
    targets.onlyLayers = !targets.layers.empty() && curvesInLayers;
    targets.allLinked = allLinked;

    return targets;
}

void
loadAmountKnob(const KnobDoublePtr& knob,
               bool enabled,
               const SplineWarpAnimatedValue& value)
{
    knob->setAllDimensionsEnabled(enabled);
    knob->removeAnimation(ViewSpec::all(), 0);
    knob->setValue(value.getStaticValue(), ViewSpec::all(), 0, true);
    if (value.isAnimated()) {
        knob->cloneCurve(ViewSpec::all(), 0, value.getCurve());
    }
}
} // anonymous namespace

void
SplineWarp::syncAmountKnobs()
{
    KnobDoublePtr layerAmount = _layerAmount.lock();
    KnobDoublePtr linkAmount = _linkAmount.lock();
    SplineWarpContextPtr context = splineWarpContext(*this);

    if (!layerAmount || !linkAmount || !context) {
        return;
    }
    const AmountTargets targets = amountTargets(*context);
    _syncingAmounts = true;
    loadAmountKnob(layerAmount, targets.onlyLayers, targets.onlyLayers ? context->getLayerAmountValue(targets.layers.front()) : SplineWarpAnimatedValue(1.));
    loadAmountKnob(linkAmount, targets.allLinked, targets.allLinked ? targets.links.front()->getAmountValue() : SplineWarpAnimatedValue(1.));
    _syncingAmounts = false;
}

void
SplineWarp::writeAmountKnob(const KnobDoublePtr& knob,
                            bool layer)
{
    SplineWarpContextPtr context = splineWarpContext(*this);

    if (!context) {
        return;
    }
    const AmountTargets targets = amountTargets(*context);
    const std::shared_ptr<Curve> curve = knob->getCurve(ViewIdx(0), 0);
    const Curve keys = curve ? Curve(*curve) : Curve();
    const double value = knob->getValue(0, ViewIdx(0));
    if (layer && targets.onlyLayers) {
        context->assignLayerAmounts(targets.layers, value, keys);
    } else if (!layer && targets.allLinked) {
        context->assignLinkAmounts(targets.links, value, keys);
    }
}

namespace {
// The Transform page's value knobs, in SplineWarpTransform's order.
std::list<KnobIPtr>
transformValueKnobs(const RotoCurveContext::TransformKnobs& knobs)
{
    std::list<KnobIPtr> ret;
    const KnobIPtr all[] = { knobs.translate, knobs.rotate, knobs.scale, knobs.scaleUniform, knobs.skewX, knobs.skewY, knobs.skewOrder, knobs.center, knobs.extraMatrix };

    for (const KnobIPtr& knob : all) {
        if (knob) {
            ret.push_back(knob);
        }
    }

    return ret;
}

struct TransformTargets {
    // The selected layers, whose own transforms the Transform page edits besides the tied curves.
    std::list<RotoItemPtr> layers;
    // The selected curves whose knobs are tied to the page.
    std::list<RotoItemPtr> tied;
    // A selected item takes its transform through a link. The page then edits nothing: that
    // transform is the link target's, and a write would move every item linked to it.
    bool linked = false;
};

TransformTargets
transformTargets(const SplineWarpContext& context)
{
    TransformTargets targets;
    const std::list<RotoItemPtr> selected = context.getSelectedItems();
    std::list<RotoLayerPtr> layers;

    for (std::list<RotoItemPtr>::const_iterator it = selected.begin(); it != selected.end(); ++it) {
        if (RotoLayerPtr layer = std::dynamic_pointer_cast<RotoLayer>(*it)) {
            layers.push_back(layer);
        }
    }
    for (std::list<RotoItemPtr>::const_iterator it = selected.begin(); it != selected.end(); ++it) {
        bool insideLayer = false;
        for (RotoLayerPtr layer = (*it)->getParentLayer(); layer && !insideLayer; layer = layer->getParentLayer()) {
            insideLayer = std::find(layers.begin(), layers.end(), layer) != layers.end();
        }
        if (insideLayer) {
            continue;
        }
        if (context.getTransformLink(*it)) {
            targets.linked = true;
        } else if (std::dynamic_pointer_cast<RotoLayer>(*it)) {
            targets.layers.push_back(*it);
        } else {
            targets.tied.push_back(*it);
        }
    }

    return targets;
}

// The one selected layer the Transform page edits, null when the page edits a tied curve or nothing.
RotoItemPtr
editedLayer(const TransformTargets& targets)
{
    if (targets.linked || !targets.tied.empty() || (targets.layers.size() != 1)) {
        return RotoItemPtr();
    }

    return targets.layers.front();
}
} // anonymous namespace

void
SplineWarp::syncTransformKnobs()
{
    SplineWarpContextPtr context = splineWarpContext(*this);

    if (!context) {
        return;
    }
    const std::list<KnobIPtr> knobs = transformValueKnobs(context->getTransformKnobs());
    // With a tied curve the page already shows it, and a write would reach it.
    const RotoItemPtr layer = editedLayer(transformTargets(*context));
    if (knobs.empty() || !layer) {
        return;
    }
    _syncingTransform = true;
    context->getOwnTransform(layer).writeKnobs(knobs);
    for (std::list<KnobIPtr>::const_iterator it = knobs.begin(); it != knobs.end(); ++it) {
        (*it)->setAllDimensionsEnabled(true);
    }
    _syncingTransform = false;
}

void
SplineWarp::writeTransformKnobs()
{
    SplineWarpContextPtr context = splineWarpContext(*this);

    if (!context) {
        return;
    }
    // The page edits one transform only; the curve context forwards the edit to a tied curve's own knobs.
    const RotoItemPtr layer = editedLayer(transformTargets(*context));
    if (!layer) {
        return;
    }
    const std::list<KnobIPtr> pageKnobs = transformValueKnobs(context->getTransformKnobs());
    SplineWarpTransform transform;
    transform.readKnobs(pageKnobs);
    context->setOwnTransform(layer, transform);
}

void
SplineWarp::autoKeyTransformKnob(KnobI* knob,
                                 double time)
{
    SplineWarpContextPtr context = splineWarpContext(*this);
    Knob<double>* isDouble = dynamic_cast<Knob<double>*>(knob);

    if (!context || !isDouble || !context->isAutoKeyingEnabled()) {
        return;
    }
    _syncingTransform = true;
    for (int d = 0; d < knob->getDimension(); ++d) {
        if (!knob->isAnimated(d, ViewIdx(0))) {
            isDouble->setValueAtTime(time, isDouble->getValue(d, ViewIdx(0)), ViewSpec::all(), d);
        }
    }
    _syncingTransform = false;
}

bool
SplineWarp::shouldDrawHostOverlay() const
{
    SplineWarpContextPtr context = splineWarpContext(*this);

    if (!context || (_ui->getSelectedTool() > eRotoToolSelectFeatherPoints)) {
        return false;
    }
    const std::list<RotoItemPtr> selected = context->getSelectedItems();
    RotoLayerPtr layer;
    int layers = 0, curves = 0;
    for (std::list<RotoItemPtr>::const_iterator it = selected.begin(); it != selected.end(); ++it) {
        if (RotoLayerPtr isLayer = std::dynamic_pointer_cast<RotoLayer>(*it)) {
            layer = isLayer;
            ++layers;
        } else {
            ++curves;
        }
    }
    // The handle of a linked item would edit its link target's transform, shared with every item
    // linked to it.
    if ((layers == 0) && (curves == 1) && context->getTransformLink(selected.front())) {
        return false;
    }
    if ((layers == 1) && context->getTransformLink(layer)) {
        return false;
    }
    if (layers == 0) {
        return curves == 1;
    }
    if (layers > 1) {
        return false;
    }
    for (std::list<RotoItemPtr>::const_iterator it = selected.begin(); it != selected.end(); ++it) {
        if (*it == layer) {
            continue;
        }
        bool inside = false;
        for (RotoLayerPtr parent = (*it)->getParentLayer(); parent && !inside; parent = parent->getParentLayer()) {
            inside = parent == layer;
        }
        if (!inside) {
            return false;
        }
    }

    return true;
}

void
SplineWarp::onKnobsLoaded()
{
    updateFilterVisibility(getApp()->getTimeLine()->currentFrame(), ViewIdx(0));
    updateSmoothnessVisibility();
    syncAmountKnobs();
    syncTransformKnobs();
    updateCookieKnobsEnabled();
    registerOutputMaskLayer();
    updateDataKnobsEnabled();
    registerOutputDataLayers();
    selectDefaultTool();
    if (_vectorFollow) {
        _vectorFollow->onKnobsLoaded();
    }
}

bool
SplineWarp::knobChanged(KnobI* k,
                        ValueChangedReasonEnum reason,
                        ViewSpec view,
                        double time,
                        bool /*originatedFromMainThread*/)
{
    KnobChannelSelectPtr outputMask = _outputMask.lock();
    if (outputMask && (k == outputMask.get())) {
        registerOutputMaskLayer();
    }
    KnobBoolPtr outputUV = _outputUV.lock();
    KnobBoolPtr outputVector = _outputVector.lock();
    if ((outputUV && (k == outputUV.get())) || (outputVector && (k == outputVector.get()))) {
        updateDataKnobsEnabled();
    }
    KnobLayerSelectPtr outputUVLayer = _outputUVLayer.lock();
    KnobLayerSelectPtr outputVectorLayer = _outputVectorLayer.lock();
    if ((outputUVLayer && (k == outputUVLayer.get())) || (outputVectorLayer && (k == outputVectorLayer.get()))) {
        registerOutputDataLayers();
    }

    KnobChoicePtr filter = _filter.lock();
    if (filter && (k == filter.get())) {
        updateFilterVisibility(time, (view.isAll() || view.isCurrent()) ? ViewIdx(0) : ViewIdx(view));

        return true;
    }
    KnobChoicePtr solver = _solver.lock();
    if (solver && (k == solver.get())) {
        updateSmoothnessVisibility();

        return true;
    }
    KnobDoublePtr layerAmount = _layerAmount.lock();
    KnobDoublePtr linkAmount = _linkAmount.lock();
    if ((layerAmount && (k == layerAmount.get())) || (linkAmount && (k == linkAmount.get()))) {
        if (!_syncingAmounts) {
            writeAmountKnob(layerAmount && (k == layerAmount.get()) ? layerAmount : linkAmount, layerAmount && (k == layerAmount.get()));
        }

        return true;
    }

    RotoCurveContextPtr curveContext = getNode()->getCurveContext();
    if (k && curveContext && curveContext->isTransformKnob(k)) {
        if (!curveContext->onTransformButtonPressed(k) && !_syncingTransform) {
            // Only the transform handle edits with this reason.
            if (reason == eValueChangedReasonNatronGuiEdited) {
                autoKeyTransformKnob(k, time);
            }
            writeTransformKnobs();
        }

        return true;
    }

    if (_vectorFollow && k && _vectorFollow->onKnobChanged(k)) {
        return true;
    }

    bool ret = false;
    if (k && _ui->onKnobChanged(k, time, &ret)) {
        return ret;
    }

    return false;
}

void
SplineWarp::getPluginShortcuts(std::list<PluginActionShortcut>* shortcuts)
{
    RotoCurveInteract::getViewerButtonShortcuts(shortcuts);
    SplineWarpInteract::getToolbarShortcuts(shortcuts);
    RotoCurveInteract::getRightClickMenuShortcuts(shortcuts);
    VectorFollowControls::getShortcuts(shortcuts);
}

void
SplineWarp::refreshExtraStateAfterTimeChanged(bool isPlayback,
                                              double time)
{
    StagedImageEffect::refreshExtraStateAfterTimeChanged(isPlayback, time);
    _ui->refreshAfterTimeChanged(time);
}

void
SplineWarp::drawOverlay(double time,
                        const RenderScale& /*renderScale*/,
                        ViewIdx /*view*/)
{
    _ui->drawCurvesOverlay(time);
    _ui->drawOverlay(time);
}

bool
SplineWarp::onOverlayPressPicksDrawnItem(double time,
                                         const QPointF& pos)
{
    return _ui->pressPicksDrawnItem(time, pos);
}

bool
SplineWarp::onOverlayPenDown(double time,
                             const RenderScale& /*renderScale*/,
                             ViewIdx /*view*/,
                             const QPointF& /*viewportPos*/,
                             const QPointF& pos,
                             double pressure,
                             double timestamp,
                             PenType pen)
{
    return _ui->onOverlayPenDown(time, pos, pressure, timestamp, pen);
}

bool
SplineWarp::onOverlayPenMotion(double time,
                               const RenderScale& /*renderScale*/,
                               ViewIdx /*view*/,
                               const QPointF& /*viewportPos*/,
                               const QPointF& pos,
                               double pressure,
                               double timestamp)
{
    // A drag renders in draft until the pen is up.
    if (!_draftDrag && (_ui->state != eEventStateNone)) {
        AppInstancePtr app = getApp();
        if (app && !app->isDraftRenderEnabled()) {
            app->setDraftRenderEnabled(true);
            _draftDrag = true;
        }
    }

    return _ui->onOverlayPenMotion(time, pos, pressure, timestamp);
}

bool
SplineWarp::onOverlayPenUp(double /*time*/,
                           const RenderScale& /*renderScale*/,
                           ViewIdx /*view*/,
                           const QPointF& /*viewportPos*/,
                           const QPointF& /*pos*/,
                           double /*pressure*/,
                           double /*timestamp*/)
{
    if (_draftDrag) {
        _draftDrag = false;
        getApp()->setDraftRenderEnabled(false);
        // The full-quality render supersedes the draft one, even with nothing left to change.
        _ui->evaluateOnPenUp = true;
    }

    return _ui->onOverlayPenUp();
}

bool
SplineWarp::onOverlayPenDoubleClicked(double /*time*/,
                                      const RenderScale& /*renderScale*/,
                                      ViewIdx /*view*/,
                                      const QPointF& /*viewportPos*/,
                                      const QPointF& pos)
{
    return _ui->onOverlayPenDoubleClicked(pos);
}

bool
SplineWarp::onOverlayKeyDown(double /*time*/,
                             const RenderScale& /*renderScale*/,
                             ViewIdx /*view*/,
                             Key key,
                             KeyboardModifiers /*modifiers*/)
{
    return _ui->onKeyDown(key);
}

bool
SplineWarp::onOverlayKeyUp(double /*time*/,
                           const RenderScale& /*renderScale*/,
                           ViewIdx /*view*/,
                           Key key,
                           KeyboardModifiers /*modifiers*/)
{
    return _ui->onOverlayKeyUp(key);
}

bool
SplineWarp::onOverlayFocusLost(double /*time*/,
                               const RenderScale& /*renderScale*/,
                               ViewIdx /*view*/)
{
    if (_draftDrag) {
        _draftDrag = false;
        getApp()->setDraftRenderEnabled(false);
        incrHashAndEvaluate(true, false);
    }

    return _ui->onOverlayFocusLost();
}

void
SplineWarp::onInteractViewportSelectionCleared()
{
    _ui->onViewportSelectionCleared();
}

void
SplineWarp::onInteractViewportSelectionUpdated(const ViewportSelection& selection,
                                               bool onRelease)
{
    _ui->onViewportSelectionUpdated(selection, onRelease);
}

std::vector<double>
SplineWarp::getCachedFieldResolutions() const
{
    return _fields.getResolutions();
}

bool
SplineWarp::isDraftRender() const
{
    ParallelRenderArgsPtr args = getFrameArgs();

    return args && args->draftMode;
}

void
SplineWarp::readSettings(double time,
                         ViewIdx view,
                         Settings* settings,
                         bool draft) const
{
    readWarpSettings(time, view, settings);
    KnobChoicePtr solver = _solver.lock();
    if (solver) {
        settings->mesh = solver->getValueAtTime(time, 0, view) == 1;
    }
    KnobDoublePtr curveResolution = _curveResolution.lock();
    if (curveResolution) {
        settings->curveResolution = std::max(0.5, curveResolution->getValueAtTime(time, 0, view));
    }
    KnobDoublePtr boundaryCurveResolution = _boundaryCurveResolution.lock();
    if (boundaryCurveResolution) {
        settings->boundaryCurveResolution = std::max(0.5, boundaryCurveResolution->getValueAtTime(time, 0, view));
    }
    KnobBoolPtr boundaryBBox = _boundaryBBox.lock();
    if (boundaryBBox && boundaryBBox->getValueAtTime(time, 0, view)) {
        settings->boundaryFormat = getSourceFormat(time, view);
    }
    KnobBoolPtr cropToFormat = _cropToFormat.lock();
    if (cropToFormat && cropToFormat->getValueAtTime(time, 0, view)) {
        settings->cropFormat = getSourceFormat(time, view);
    }
    KnobDoublePtr fieldResolution = _fieldResolution.lock();
    if (fieldResolution) {
        settings->fieldResolution = std::max(1., fieldResolution->getValueAtTime(time, 0, view));
    }
    settings->filter = _filterKnobs.read(time, view);
    KnobBoolPtr clamp = _clamp.lock();
    if (clamp) {
        settings->clamp = clamp->getValueAtTime(time, 0, view);
    }
    settings->edgeMode = resolvedEdgeMode(time, view);
    KnobChoicePtr bbox = _bbox.lock();
    if (bbox) {
        settings->bboxUnion = bbox->getValueAtTime(time, 0, view) == 1;
    }
    KnobDoublePtr motionBlur = _motionBlur.lock();
    if (motionBlur) {
        settings->motionBlur = std::max(0., motionBlur->getValueAtTime(time, 0, view));
    }
    KnobDoublePtr shutter = _shutter.lock();
    if (shutter) {
        settings->shutter = std::max(0., shutter->getValueAtTime(time, 0, view));
    }
    KnobChoicePtr shutterOffset = _shutterOffset.lock();
    if (shutterOffset) {
        const int value = shutterOffset->getValueAtTime(time, 0, view);
        if ((value >= (int)Resampler::eShutterOffsetCentered) && (value <= (int)Resampler::eShutterOffsetCustom)) {
            settings->shutterOffset = (Resampler::ShutterOffsetEnum)value;
        }
    }
    KnobDoublePtr shutterCustomOffset = _shutterCustomOffset.lock();
    if (shutterCustomOffset) {
        settings->shutterCustomOffset = shutterCustomOffset->getValueAtTime(time, 0, view);
    }
    settings->warped = !_ui || _ui->isOutputWarped();
    if (draft) {
        int preview = 25;
        KnobIntPtr previewResolution = _previewResolution.lock();
        if (previewResolution) {
            preview = std::min(100, std::max(1, previewResolution->getValueAtTime(time, 0, view)));
        }
        const double fieldScale = 100. / preview;
        // Curve sample counts grow with length, field points with area.
        const double curveScale = std::sqrt(fieldScale);
        settings->curveResolution *= curveScale;
        settings->boundaryCurveResolution *= curveScale;
        settings->fieldResolution *= fieldScale;
        settings->filter = Resampler::eFilterImpulse;
    }
} // SplineWarp::readSettings

void
SplineWarp::readWarpSettings(double time,
                             ViewIdx view,
                             Settings* settings) const
{
    KnobDoublePtr amount = _amount.lock();
    if (amount) {
        settings->amount = std::max(0., std::min(1., amount->getValueAtTime(time, 0, view)));
    }
    KnobBoolPtr invert = _invert.lock();
    if (invert) {
        settings->invert = invert->getValueAtTime(time, 0, view);
    }
    KnobDoublePtr smoothness = _smoothness.lock();
    if (smoothness) {
        settings->smoothness = std::max(0., smoothness->getValueAtTime(time, 0, view));
    }
}

RectD
SplineWarp::getSourceFormat(double time,
                            ViewIdx view) const
{
    RectD format;
    EffectInstancePtr source = getInput(kSplineWarpInputSource);
    const NodeMetadataConstPtr metadata = source ? source->getRenderMetadata(time, view) : NodeMetadataConstPtr();

    if (metadata) {
        const RectI pixels = metadata->getOutputFormat();
        const double par = metadata->getPixelAspectRatio(-1);
        if (!pixels.isNull() && (par > 0.)) {
            format.set(pixels.x1 * par, pixels.y1, pixels.x2 * par, pixels.y2);
        }
    }

    return format;
}

SplineWarpCookieMaskConstPtr
SplineWarp::computeCookieMask(double time,
                              const Settings& settings,
                              const RenderScale& scale,
                              double par)
{
    SplineWarpContextPtr context = splineWarpContext(*this);
    if (!context) {
        return SplineWarpCookieMaskConstPtr();
    }
    const std::list<BezierPtr> curves = getSplineWarpCookieCurves(*context, time, settings.invert);
    if (curves.empty()) {
        return SplineWarpCookieMaskConstPtr();
    }
    const OfxPointD s = scale.toOfxPointD();
    const double scaleX = s.x / par;
    const double scaleY = s.y;
    RectI window = splineWarpCookieBounds(curves, time, scaleX, scaleY);
    if (!settings.cropFormat.isNull()) {
        window = window.intersect(settings.cropFormat.toPixelEnclosing(scale, par));
    }
    CookieKey key;
    key.contextHash = context->getContentHash();
    key.time = time;
    key.window = window;
    key.scaleX = scaleX;
    key.scaleY = scaleY;
    key.invert = settings.invert;

    RenderCancellation cancel(this);
    const SplineWarpAbortProbe abortProbe = [&cancel]() {
        return cancel.check();
    };
    for (;;) {
        try {
            return _cookieMasks.get(key, [&]() {
                SplineWarpCookieMask mask = renderSplineWarpCookieMask(curves, time, window, scaleX, scaleY, &cancel);
                if (cancel.check()) {
                    throw SplineWarpBuildAborted();
                }

                return mask; }, abortProbe);
        } catch (const SplineWarpBuildAborted&) {
            // The build waited on may have been given up by another render's abort, which is no
            // reason for this one to stop; the next try builds the mask afresh.
            if (cancel.check()) {
                return SplineWarpCookieMaskConstPtr();
            }
        }
    }
}

bool
SplineWarp::getOutputMaskLayer(double time,
                               ViewIdx /*view*/,
                               ImageLayerDesc* layer) const
{
    KnobChannelSelectPtr outputMask = _outputMask.lock();
    SplineWarpContextPtr context = splineWarpContext(*this);
    if (!outputMask || outputMask->isNone() || !context || !context->hasActiveCookieCutter(time)) {
        return false;
    }

    return outputMaskLayerOf(outputMask->get(), layer);
}

bool
SplineWarp::isOutputMaskPlane(const ImageLayerDesc& plane,
                              double time,
                              ViewIdx view) const
{
    ImageLayerDesc layer;

    return getOutputMaskLayer(time, view, &layer) && (plane.getLayerID() == layer.getLayerID());
}

ImageLayerDesc
SplineWarp::defaultOutputDataLayer(DataPlaneEnum kind)
{
    if (kind == eDataPlaneVector) {
        const char* channels[] = { "X", "Y" };

        return ImageLayerDesc(kSplineWarpOutputVectorLayer, channels, 2);
    }
    const char* channels[] = { "U", "V", "B", "A" };

    return ImageLayerDesc(kSplineWarpOutputUVLayer, channels, 4);
}

bool
SplineWarp::getOutputDataLayer(DataPlaneEnum kind,
                               double time,
                               ViewIdx view,
                               ImageLayerDesc* layer) const
{
    if (kind == eDataPlaneNone) {
        return false;
    }
    KnobBoolPtr enabled = (kind == eDataPlaneUV) ? _outputUV.lock() : _outputVector.lock();
    KnobLayerSelectPtr selector = (kind == eDataPlaneUV) ? _outputUVLayer.lock() : _outputVectorLayer.lock();
    NodePtr node = getNode();
    if (!enabled || !selector || !node || !enabled->getValueAtTime(time, 0, view)) {
        return false;
    }
    std::list<ImageLayerDesc> registered;
    node->listLayersForKnob(selector, time, view, &registered);
    ResolvedLayer resolved;
    ImageLayerDesc desc;
    if (selector->resolve(registered, &resolved)) {
        desc = resolved.desc;
    } else if (selector->getLayer() == defaultOutputDataLayer(kind).getLayerID()) {
        // Not registered yet, as in a project being loaded.
        desc = defaultOutputDataLayer(kind);
    } else {
        return false;
    }
    if ((desc.getNumComponents() == 0) || desc.isColorLayer()) {
        return false;
    }
    // One plane can hold one output: outputMask's comes first, then the UVs.
    ImageLayerDesc taken;
    if (getOutputMaskLayer(time, view, &taken) && (taken.getLayerID() == desc.getLayerID())) {
        return false;
    }
    if ((kind == eDataPlaneVector) && getOutputDataLayer(eDataPlaneUV, time, view, &taken) && (taken.getLayerID() == desc.getLayerID())) {
        return false;
    }
    *layer = desc;

    return true;
}

SplineWarp::DataPlaneEnum
SplineWarp::getDataPlaneKind(const ImageLayerDesc& plane,
                             double time,
                             ViewIdx view) const
{
    ImageLayerDesc layer;

    if (getOutputDataLayer(eDataPlaneUV, time, view, &layer) && (layer.getLayerID() == plane.getLayerID())) {
        return eDataPlaneUV;
    }
    if (getOutputDataLayer(eDataPlaneVector, time, view, &layer) && (layer.getLayerID() == plane.getLayerID())) {
        return eDataPlaneVector;
    }

    return eDataPlaneNone;
}

bool
SplineWarp::hasDataPlane(double time,
                         ViewIdx view) const
{
    ImageLayerDesc layer;

    return getOutputDataLayer(eDataPlaneUV, time, view, &layer) || getOutputDataLayer(eDataPlaneVector, time, view, &layer);
}

bool
SplineWarp::isDataOutputOn(double time,
                           ViewIdx view) const
{
    KnobBoolPtr outputUV = _outputUV.lock();
    KnobBoolPtr outputVector = _outputVector.lock();

    return (outputUV && outputUV->getValueAtTime(time, 0, view)) || (outputVector && outputVector->getValueAtTime(time, 0, view));
}

void
SplineWarp::addProducedPlanes(double time,
                              ViewIdx view,
                              std::list<ImageLayerDesc>* planes)
{
    ImageLayerDesc layer;

    if (getOutputMaskLayer(time, view, &layer)) {
        planes->push_back(layer);
    }
    if (getOutputDataLayer(eDataPlaneUV, time, view, &layer)) {
        planes->push_back(layer);
    }
    if (getOutputDataLayer(eDataPlaneVector, time, view, &layer)) {
        planes->push_back(layer);
    }
}

void
SplineWarp::addProducedPlanesChannels(double time,
                                      ViewIdx view,
                                      const std::list<ImageLayerDesc>& outputPlanes,
                                      ProcessChannelsPerPlaneMap* processChannelsPerPlane)
{
    for (const ImageLayerDesc& plane : outputPlanes) {
        if (isDataPlane(plane, time, view)) {
            (*processChannelsPerPlane)[plane].set();
        }
    }
}

RectD
SplineWarp::getSourceBounds(double time,
                            ViewIdx view)
{
    EffectInstancePtr input = getInput(kSplineWarpInputSource);
    RectD rod;

    if (!input) {
        return rod;
    }
    bool isProjectFormat = false;
    if (input->getRegionOfDefinition_public(input->getRenderHash(), time, RenderScale::identity, view, &rod, &isProjectFormat) == eStatusFailed) {
        return RectD();
    }

    return rod;
}

RectI
SplineWarp::getUVDomain(double time,
                        ViewIdx view,
                        const RenderScale& scale)
{
    RectI domain;
    EffectInstancePtr source = getInput(kSplineWarpInputSource);
    const NodeMetadataConstPtr sourceMetadata = source ? source->getRenderMetadata(time, view) : NodeMetadataConstPtr();
    const RectI format = sourceMetadata ? sourceMetadata->getOutputFormat() : RectI();
    const OfxPointD s = scale.toOfxPointD();

    if (!format.isNull()) {
        domain.x1 = (int)std::floor(format.x1 * s.x);
        domain.y1 = (int)std::floor(format.y1 * s.y);
        domain.x2 = (int)std::ceil(format.x2 * s.x);
        domain.y2 = (int)std::ceil(format.y2 * s.y);
    } else if (sourceMetadata) {
        const RectD rod = getSourceBounds(time, view);
        if (!rod.isNull()) {
            domain = rod.toPixelEnclosing(scale, sourceMetadata->getPixelAspectRatio(-1));
        }
    }

    return domain;
}

std::shared_ptr<const SplineWarpSampleSet>
SplineWarp::sampleWarp(double time,
                       const Settings& settings)
{
    SplineWarpContextPtr context = splineWarpContext(*this);
    if (!context) {
        return std::shared_ptr<const SplineWarpSampleSet>();
    }
    SampleKey key;
    key.contextHash = context->getContentHash();
    key.time = time;
    key.amount = settings.amount;
    key.invert = settings.invert;
    key.spacing = settings.curveResolution;
    key.boundarySpacing = settings.boundaryCurveResolution;
    key.boundaryFormat = settings.boundaryFormat;
    SplineWarpSamplingSettings sampling;
    sampling.time = time;
    sampling.globalAmount = settings.amount;
    sampling.invert = settings.invert;
    sampling.spacing = settings.curveResolution;
    sampling.boundarySpacing = settings.boundaryCurveResolution;

    return _samples.get(key, [&]() {
        std::vector<SplineWarpPinnedOutline> format;
        if (!settings.boundaryFormat.isNull()) {
            const RectD& f = settings.boundaryFormat;
            format.push_back(splineWarpRectangleOutline(f.x1, f.y1, f.x2, f.y2));
        }

        return sampleSplineWarp(*context, sampling, format);
    });
}

bool
SplineWarp::computeWarp(double time,
                        ViewIdx view,
                        const Settings& settings,
                        Warp* warp)
{
    *warp = Warp();
    if ((settings.amount == 0.) || !settings.warped) {
        return (bool)splineWarpContext(*this);
    }
    warp->samples = sampleWarp(time, settings);
    if (!warp->samples) {
        return false;
    }
    const SplineWarpSampleSet& samples = *warp->samples;

    // Boundary pairs never move, so only a link pair can, and a boundary holding none of them
    // keeps everything still.
    bool moves = false;
    if (!samples.hasBoundaries() || samples.linkSamplesInsideBoundaries) {
        for (int i = 0; i < samples.linkPairCount && !moves; ++i) {
            const SplineWarpSamplePair& pair = samples.pairs[i];
            moves = (pair.destination.x != pair.source.x) || (pair.destination.y != pair.source.y);
        }
    }
    if (!moves) {
        return true;
    }

    ContentHasher h;
    h.appendU64(samples.hash);
    h.appendBool(settings.mesh);
    if (settings.mesh) {
        warp->meshBox = SplineWarpMesh::paddedBox(samples.pairs, getSourceBounds(time, view));
        warp->mesh = _meshes.get(samples.hash, samples.pairs, samples.polylines, warp->meshBox);
        warp->identity = !warp->mesh || warp->mesh->isIdentity();
        h.appendDouble(warp->meshBox.x1);
        h.appendDouble(warp->meshBox.y1);
        h.appendDouble(warp->meshBox.x2);
        h.appendDouble(warp->meshBox.y2);
    } else {
        warp->map = _maps.get(samples.hash, settings.smoothness, samples.pairs);
        warp->identity = !warp->map || warp->map->isIdentity();
        h.appendDouble(settings.smoothness);
    }
    warp->hash = h.finalize();

    return true;
} // SplineWarp::computeWarp

bool
SplineWarp::computeShutterWarps(double time,
                                ViewIdx view,
                                const Settings& settings,
                                std::vector<TimedWarp>* warps)
{
    warps->clear();
    if ((settings.motionBlur == 0.) || (settings.shutter == 0.)) {
        TimedWarp single;
        single.time = time;
        const bool ok = computeWarp(time, view, settings, &single.warp);
        warps->push_back(single);

        return ok;
    }

    double tStart, tEnd;
    Resampler::shutterRange(time, settings.shutter, settings.shutterOffset, settings.shutterCustomOffset, &tStart, &tEnd);
    const int count = std::min(kSplineWarpMaxSubFrames, Resampler::motionBlurMinSamples(settings.motionBlur));
    warps->resize(count);
    bool same = true;
    for (int i = 0; i < count; ++i) {
        TimedWarp& sub = (*warps)[i];
        sub.time = tStart + (i + 0.5) * (tEnd - tStart) / count;
        Settings at = settings;
        readWarpSettings(sub.time, view, &at);
        if (!computeWarp(sub.time, view, at, &sub.warp)) {
            warps->clear();
            warps->push_back(TimedWarp());
            warps->back().time = time;

            return false;
        }
        const Warp& first = (*warps)[0].warp;
        same = same && (sub.warp.identity == first.identity) && (sub.warp.hash == first.hash);
    }
    // A warp that holds still through the shutter renders once.
    if (same) {
        warps->resize(1);
    }

    return true;
} // SplineWarp::computeShutterWarps

std::vector<double>
SplineWarp::getRenderTimes(double time,
                           ViewIdx view)
{
    Settings settings;
    readSettings(time, view, &settings);
    std::vector<TimedWarp> warps;
    computeShutterWarps(time, view, settings, &warps);
    std::vector<double> times;
    for (std::size_t i = 0; i < warps.size(); ++i) {
        times.push_back(warps[i].time);
    }

    return times;
}

OverlayPointMap::PreparedLegConstPtr
SplineWarp::prepareOverlayMap(double time,
                              ViewIdx view,
                              int inputNb)
{
    if ((inputNb != kSplineWarpInputSource) || !getInput(kSplineWarpInputSource) || (getMixValue(time, view) == 0.)) {
        return OverlayPointMap::identityLeg();
    }
    Settings settings;
    readSettings(time, view, &settings);
    Warp warp;
    if (!computeWarp(time, view, settings, &warp) || warp.identity || !warp.samples || (!warp.mesh && !warp.map)) {
        return OverlayPointMap::identityLeg();
    }
    const double scaleX = 1. / getOutputPixelAspectRatio(time, view);
    const double fieldResolution = settings.fieldResolution;
    const RectD bounds = warp.mesh ? warp.meshBox : getSourceBounds(time, view);
    OverlayPointMap::InvertOptions options;
    if (!bounds.isNull()) {
        options.seedRegion = bounds;
        options.seedStep = std::max(bounds.width(), bounds.height()) / 16.;
    }
    // One field over the region the points mostly fall in, solved once; a point takes its source
    // from it when it holds the few pixels around the point, else from a tile solved there. The
    // grid sits on the same lattice whatever the window, so both give the same source.
    SplineWarpFieldConstPtr field;
    const double margin = std::ceil(std::max(fieldResolution, 1.)) + 2.;
    const double wx1 = std::floor(bounds.x1 * scaleX) - margin;
    const double wy1 = std::floor(bounds.y1) - margin;
    const double wx2 = std::ceil(bounds.x2 * scaleX) + margin;
    const double wy2 = std::ceil(bounds.y2) + margin;
    const double step = std::max(fieldResolution, 1.);
    const double gridPoints = ((wx2 - wx1) / step + 2.) * ((wy2 - wy1) / step + 2.);
    // Past this many grid points the solve costs more than the points it would serve, and an
    // unbounded region has no grid at all, so those points solve their few pixels each.
    const double kMaxGridPoints = 4e6;
    if (!bounds.isNull() && std::isfinite(gridPoints) && (gridPoints <= kMaxGridPoints) && (std::fabs(wx1) < 1e9) && (std::fabs(wx2) < 1e9) && (std::fabs(wy1) < 1e9) && (std::fabs(wy2) < 1e9)) {
        // Built apart from the render's field cache, so an overlay never evicts a render's fields.
        const RectI window((int)wx1, (int)wy1, (int)wx2, (int)wy2);
        ContentHasher h;
        h.appendU64(warp.hash);
        h.appendI64(window.x1);
        h.appendI64(window.y1);
        h.appendI64(window.x2);
        h.appendI64(window.y2);
        h.appendDouble(scaleX);
        h.appendDouble(fieldResolution);
        const U64 fieldHash = h.finalize();
        {
            std::lock_guard<std::mutex> lock(_overlayFieldMutex);
            if (_overlayField && (_overlayFieldHash == fieldHash)) {
                field = _overlayField;
            }
        }
        if (!field) {
            field = warp.mesh ? std::make_shared<const SplineWarpField>(*warp.mesh, warp.samples->boundaries, window, scaleX, 1., fieldResolution)
                              : std::make_shared<const SplineWarpField>(*warp.map, warp.samples->boundaries, window, scaleX, 1., fieldResolution);
            std::lock_guard<std::mutex> lock(_overlayFieldMutex);
            _overlayFieldHash = fieldHash;
            _overlayField = field;
        }
    }

    const bool mapConnected = (bool)getInput(kSplineWarpInputMap);
    MapOverlaySampler mapSampler;
    if (mapConnected) {
        mapSampler = _map.overlaySampler(shared_from_this(), kSplineWarpInputMap, time, view);
        if (mapSampler.status() == OverlayPointMap::eUnmappable) {
            return OverlayPointMap::resultLeg(OverlayPointMap::eUnmappable, true);
        }
    }
    const bool mapPending = (mapSampler.status() == OverlayPointMap::ePending);

    static std::atomic<unsigned long long> s_legIds(0);
    const unsigned long long legId = ++s_legIds;
    // A point outside the field solves a tile around it, shared by every thread mapping through
    // this leg: a numeric inverse's difference stencil straddles tile edges and the curves of
    // many shapes cross the same tiles, so a tile per thread is rebuilt over and over.
    struct TileCache {
        std::mutex mutex;
        std::unordered_map<std::uint64_t, SplineWarpFieldConstPtr> tiles;
    };
    const std::shared_ptr<TileCache> tiles = std::make_shared<TileCache>();

    return OverlayPointMap::makePreparedLeg([warp, field, scaleX, fieldResolution, options, legId, tiles, mapConnected, mapSampler, mapPending](OverlayPointMap::Direction direction,
                                                                                                                                                const Point& in,
                                                                                                                                                Point* out) {
        // Weak, so a thread that last mapped through a leg keeps none of its fields alive.
        struct Tile {
            unsigned long long leg = 0;
            int x = 0;
            int y = 0;
            std::weak_ptr<const SplineWarpField> field;
        };
        static thread_local Tile tile;
        const int kTileSize = 16;
        // Bounds the memory of curves drawn far outside the field.
        const std::size_t kMaxTiles = 1024;
        const OverlayPointMap::PointFn toSource = [&](const Point& p, Point* source) {
            const double px = p.x * scaleX;
            if (!(std::fabs(px) < 1e9) || !(std::fabs(p.y) < 1e9)) {
                return OverlayPointMap::eUnmappable;
            }
            const int x = (int)std::floor(px);
            const int y = (int)std::floor(p.y);
            const RectI window(x - 1, y - 1, x + 2, y + 2);
            if (field && field->getWindow().contains(window)) {
                *source = field->getSource(p.x, p.y);
            } else {
                const int tx = (int)std::floor((double)x / kTileSize);
                const int ty = (int)std::floor((double)y / kTileSize);
                SplineWarpFieldConstPtr current;
                if ((tile.leg == legId) && (tile.x == tx) && (tile.y == ty)) {
                    current = tile.field.lock();
                }
                if (!current) {
                    const std::uint64_t key = ((std::uint64_t)(std::uint32_t)tx << 32) | (std::uint64_t)(std::uint32_t)ty;
                    SplineWarpFieldConstPtr found;
                    {
                        std::lock_guard<std::mutex> lock(tiles->mutex);
                        const auto it = tiles->tiles.find(key);
                        if (it != tiles->tiles.end()) {
                            found = it->second;
                        }
                    }
                    if (!found) {
                        const RectI tileWindow(tx * kTileSize - 1, ty * kTileSize - 1, (tx + 1) * kTileSize + 2, (ty + 1) * kTileSize + 2);
                        found = warp.mesh ? std::make_shared<const SplineWarpField>(*warp.mesh, warp.samples->boundaries, tileWindow, scaleX, 1., fieldResolution)
                                          : std::make_shared<const SplineWarpField>(*warp.map, warp.samples->boundaries, tileWindow, scaleX, 1., fieldResolution);
                        std::lock_guard<std::mutex> lock(tiles->mutex);
                        if (tiles->tiles.size() >= kMaxTiles) {
                            tiles->tiles.clear();
                        }
                        tiles->tiles.emplace(key, found);
                    }
                    tile.field = found;
                    tile.leg = legId;
                    tile.x = tx;
                    tile.y = ty;
                    current = found;
                }
                *source = current->getSource(p.x, p.y);
            }
            if (mapConnected) {
                scaleOverlaySourceByMap(mapSampler, p, source);
            }

            return OverlayPointMap::eMapped;
        };
        const OverlayPointMap::Result result = (direction == OverlayPointMap::eDirectionInverse) ? toSource(in, out)
                                                                                                 : OverlayPointMap::invertNumerically(toSource, in, *out, out, options);

        return mapPending ? OverlayPointMap::ePending : result;
    },
                                            !mapPending, field ? "field" : "per_point");
} // SplineWarp::prepareOverlayMap

OverlayPointMap::Kind
SplineWarp::overlayMapKind(double time,
                           ViewIdx view)
{
    if (!getInput(kSplineWarpInputSource) || (getMixValue(time, view) == 0.)) {
        return OverlayPointMap::eKindNone;
    }
    Settings settings;
    readSettings(time, view, &settings);
    Warp warp;
    if (!computeWarp(time, view, settings, &warp) || warp.identity) {
        return OverlayPointMap::eKindNone;
    }

    return OverlayPointMap::eKindNonLinear;
}

SplineWarpFieldConstPtr
SplineWarp::computeField(const Warp& warp,
                         const Settings& settings,
                         const RectI& window,
                         double scaleX,
                         double scaleY,
                         bool subFrame,
                         const SplineWarpAbortProbe& aborted)
{
    if (warp.identity || (!warp.samples) || (!warp.mesh && !warp.map)) {
        return SplineWarpFieldConstPtr();
    }
    // Sub-frames have a cache of their own, so they never evict the unblurred fields.
    SplineWarpFieldCache& cache = subFrame ? _subFrameFields : _fields;
    for (;;) {
        try {
            if (warp.mesh) {
                return cache.get(warp.hash, *warp.mesh, warp.samples->boundaries, window, scaleX, scaleY, settings.fieldResolution, aborted);
            }

            return cache.get(warp.hash, *warp.map, warp.samples->boundaries, window, scaleX, scaleY, settings.fieldResolution, aborted);
        } catch (const SplineWarpBuildAborted&) {
            // The build this call waited on may belong to another render, whose abort is no
            // reason to give up here; the failed build has left the cache, so the next try
            // builds afresh.
            if (aborted && aborted()) {
                return SplineWarpFieldConstPtr();
            }
        }
    }
}

double
SplineWarp::getOutputPixelAspectRatio(double time,
                                      ViewIdx view) const
{
    NodeMetadataConstPtr metadata = getRenderMetadata(time, view);
    const double par = metadata ? metadata->getPixelAspectRatio(-1) : 1.;

    return (par > 0.) ? par : 1.;
}

bool
SplineWarp::getInputsHoldingTransform(std::list<int>* inputs) const
{
    if (!inputs) {
        return false;
    }
    inputs->push_back(kSplineWarpInputSource);

    return true;
}

namespace {

// cropRowToFormat() for a chain, where no source is NaN.
void
cropPointsToFormat(const RectI& format,
                   EdgeMode edgeMode,
                   std::size_t n,
                   double* sx,
                   double* sy)
{
    for (std::size_t i = 0; i < n; ++i) {
        if (std::isnan(sx[i]) || std::isnan(sy[i])) {
            continue;
        }
        if ((sx[i] >= format.x1) && (sx[i] <= format.x2) && (sy[i] >= format.y1) && (sy[i] <= format.y2)) {
            continue;
        }
        if ((edgeMode == EdgeMode::Black) || format.isNull()) {
            sx[i] = std::numeric_limits<double>::quiet_NaN();
            sy[i] = std::numeric_limits<double>::quiet_NaN();
        } else {
            sx[i] = std::min(std::max(sx[i], format.x1 + 0.5), format.x2 - 0.5);
            sy[i] = std::min(std::max(sy[i], format.y1 + 0.5), format.y2 - 0.5);
        }
    }
}

class SplineWarpInverseMap
    : public InverseWarpMap {
public:
    // A null field leaves every point in place; a null format does not crop. With windowed, a
    // point outside window, the output's region of definition in pixels at scale, has no source
    // under a black edge and is clamped half a pixel inside it otherwise, as an unchained consumer
    // reads the output's edge pixel there.
    SplineWarpInverseMap(const RenderScale& scale,
                         double par,
                         const SplineWarpFieldConstPtr& field,
                         const RectI& format,
                         bool crop,
                         EdgeMode edgeMode,
                         const RectI& window,
                         bool windowed)
        : InverseWarpMap(scale, par)
        , _field(field)
        , _format(format)
        , _crop(crop)
        , _edgeMode(edgeMode)
        , _window(window)
        , _windowed(windowed)
    {
    }

    virtual void mapRow(std::size_t n,
                        double* sx,
                        double* sy,
                        double* J) const OVERRIDE FINAL
    {
        if (_windowed) {
            cropPointsToFormat(_window, _edgeMode, n, sx, sy);
        }
        if (_field) {
            _field->mapPoints(n, sx, sy, J);
        }
        if (_crop) {
            cropPointsToFormat(_format, _edgeMode, n, sx, sy);
        }
    }

    // The block warpchain.slang's warpChainSplineWarp() reads; its table offsets count from the
    // block's first word.
    virtual uint32_t packGpu(std::vector<uint32_t>* words) const OVERRIDE FINAL
    {
        const bool mapped = _field && !_field->isIdentity();
        std::vector<uint32_t> tables;
        SplineWarpFieldGpuLayout layout;
        if (mapped) {
            _field->getGpuTables(&tables, &layout);
            if (tables.empty()) {
                return 0;
            }
        }
        static constexpr uint32_t kFieldOn = 1;
        static constexpr std::size_t kHeaderWords = 27;
        uint32_t flags = 0;
        if (mapped) {
            flags |= kFieldOn;
        }
        if (_crop) {
            flags |= InverseWarpChain::kGpuCropFlag;
        }
        if (_edgeMode == EdgeMode::Black) {
            flags |= InverseWarpChain::kGpuEdgeBlackFlag;
        }
        const std::size_t start = words->size();
        words->push_back(flags);
        words->push_back((uint32_t)_format.x1);
        words->push_back((uint32_t)_format.y1);
        words->push_back((uint32_t)_format.x2);
        words->push_back((uint32_t)_format.y2);
        words->push_back((uint32_t)(kHeaderWords + layout.nodes));
        words->push_back(layout.nx);
        words->push_back(layout.ny);
        words->push_back((uint32_t)layout.i0);
        words->push_back((uint32_t)layout.j0);
        InverseWarp::pushGpuDouble(words, layout.step);
        InverseWarp::pushGpuDouble(words, layout.scaleX);
        InverseWarp::pushGpuDouble(words, layout.scaleY);
        words->push_back((layout.featherStride > 0) ? (uint32_t)(kHeaderWords + layout.feathers) : 0u);
        words->push_back(layout.featherStride);
        words->push_back((uint32_t)layout.window.x1);
        words->push_back((uint32_t)layout.window.y1);
        words->push_back((uint32_t)layout.window.width());
        words->push_back((uint32_t)layout.window.height());
        words->push_back(_windowed ? (InverseWarpChain::kGpuCropFlag | ((_edgeMode == EdgeMode::Black) ? InverseWarpChain::kGpuEdgeBlackFlag : 0u)) : 0u);
        words->push_back((uint32_t)_window.x1);
        words->push_back((uint32_t)_window.y1);
        words->push_back((uint32_t)_window.x2);
        words->push_back((uint32_t)_window.y2);
        assert(words->size() - start == kHeaderWords);
        Q_UNUSED(start);
        words->insert(words->end(), tables.begin(), tables.end());

        return InverseWarpChain::kGpuTagSplineWarp;
    }

private:
    SplineWarpFieldConstPtr _field;
    RectI _format;
    bool _crop;
    EdgeMode _edgeMode;
    RectI _window;
    bool _windowed;
};

} // anonymous namespace

bool
SplineWarp::hasMotionBlur(double time,
                          ViewIdx view) const
{
    KnobDoublePtr motionBlur = _motionBlur.lock();
    KnobDoublePtr shutter = _shutter.lock();

    return motionBlur && shutter && (motionBlur->getValueAtTime(time, 0, view) > 0.) && (shutter->getValueAtTime(time, 0, view) > 0.);
}

bool
SplineWarp::canOfferInverseWarp(double time,
                                ViewIdx view,
                                bool /*draftRender*/,
                                int* inputNb) const
{
    if (!getInput(kSplineWarpInputSource) || getInput(kSplineWarpInputMap) || isMaskApplied() || (getMixValue(time, view) != 1.) || hasMotionBlur(time, view)) {
        return false;
    }
    KnobChannelSetPtr channels = std::dynamic_pointer_cast<KnobChannelSet>(getKnobByName(kNodeParamChannelSet));
    if (channels) {
        bool all = false;
        for (const ResolvedLayer& layer : channels->resolve(std::list<ImageLayerDesc>(1, ImageLayerDesc::getRGBAComponents()))) {
            if (layer.desc.isColorLayer()) {
                all = layer.channels.all();
                break;
            }
        }
        if (!all) {
            return false;
        }
    }
    ImageLayerDesc maskLayer;
    if (getOutputMaskLayer(time, view, &maskLayer) || isDataOutputOn(time, view)) {
        return false;
    }
    if (inputNb) {
        *inputNb = kSplineWarpInputSource;
    }

    return true;
}

InverseWarpMapConstPtr
SplineWarp::getInverseWarpMap(double time,
                              ViewIdx view,
                              const RenderScale& scale,
                              bool draftRender,
                              const RectD& window)
{
    Settings settings;
    readSettings(time, view, &settings, draftRender);
    Warp warp;
    computeWarp(time, view, settings, &warp);
    const double par = getOutputPixelAspectRatio(time, view);
    const OfxPointD s = scale.toOfxPointD();
    SplineWarpFieldConstPtr field;
    if (!window.isNull()) {
        // The consumer taking the chain renders in place of this node, so the field is built
        // here, inside its render, and stops on its abort as a field built by renderOp() does.
        const SplineWarpAbortProbe abortProbe = [this]() {
            return aborted();
        };
        field = computeField(warp, settings, PassExec::toPixelEnclosing(window, scale, par), s.x / par, s.y, false, abortProbe);
        // An aborted render gives no map, so nothing upstream of it is built or fetched for a
        // result that is thrown away.
        if (aborted()) {
            return InverseWarpMapConstPtr();
        }
    }
    if (field && field->isIdentity()) {
        field.reset();
    }
    const bool crop = !settings.cropFormat.isNull();
    const RectI format = crop ? settings.cropFormat.toPixelEnclosing(scale, par) : RectI();
    RectD rod;
    bool isProjectFormat = false;
    const bool windowed = (getRegionOfDefinition_public(getRenderHash(), time, scale, view, &rod, &isProjectFormat) != eStatusFailed) && !rod.isInfinite();
    const RectI outputWindow = (windowed && !rod.isNull()) ? rod.toPixelEnclosing(scale, par) : RectI();

    return std::make_shared<const SplineWarpInverseMap>(scale, par, field, format, crop, settings.edgeMode, outputWindow, windowed);
}

bool
SplineWarp::acceptsInverseWarpChain(int inputNb,
                                    double time,
                                    ViewIdx view) const
{
    return (inputNb == kSplineWarpInputSource) && !hasMotionBlur(time, view);
}

double
SplineWarp::getInverseWarpChainFilterSupport(int /*inputNb*/,
                                             double time,
                                             ViewIdx view) const
{
    return Resampler::filterRoIExpansion(_filterKnobs.read(time, view)) + 0.5;
}

std::optional<EdgeMode>
SplineWarp::getConcatenationEdgeMode(double time,
                                     ViewIdx view) const
{
    return resolvedEdgeMode(time, view);
}

StatusEnum
SplineWarp::getRegionOfDefinition(U64 /*hash*/,
                                  double time,
                                  const RenderScale& scale,
                                  ViewIdx view,
                                  RectD* rod)
{
    *rod = RectD();
    EffectInstancePtr input = getInput(kSplineWarpInputSource);
    if (!input) {
        return eStatusOK;
    }
    const RenderScale inputScale = input->supportsRenderScale() ? scale : RenderScale::identity;
    bool isProjectFormat = false;
    const StatusEnum status = input->getRegionOfDefinition_public(input->getRenderHash(), time, inputScale, view, rod, &isProjectFormat);
    if (status == eStatusFailed) {
        *rod = RectD();

        return status;
    }

    Settings settings;
    readSettings(time, view, &settings);
    if (!settings.cropFormat.isNull()) {
        *rod = rod->intersect(settings.cropFormat);
    }
    if (!settings.bboxUnion || rod->isNull()) {
        return status;
    }
    std::vector<TimedWarp> warps;
    if (!computeShutterWarps(time, view, settings, &warps)) {
        return status;
    }
    RectD extra;
    bool any = false;
    for (std::size_t i = 0; i < warps.size(); ++i) {
        if (!warps[i].warp.identity) {
            Settings at = settings;
            readWarpSettings(warps[i].time, view, &at);
            growUnionRoD(warps[i].warp, at, *rod, &extra, &any);
        }
    }
    if (any) {
        rod->merge(extra);
        if (!settings.cropFormat.isNull()) {
            *rod = rod->intersect(settings.cropFormat);
        }
    }

    return status;
} // SplineWarp::getRegionOfDefinition

void
SplineWarp::growUnionRoD(const Warp& warp,
                         const Settings& settings,
                         const RectD& rod,
                         RectD* extra,
                         bool* any)
{
    const SplineWarpSampleSet& samples = *warp.samples;

    // Nothing outside every boundary's feather moves.
    std::vector<RectD> feathers;
    for (std::size_t b = 0; b < samples.boundaries.size(); ++b) {
        RectD bounds;
        bool any = false;
        const std::vector<Point>& feather = samples.boundaries[b].feather;
        for (std::size_t i = 0; i < feather.size(); ++i) {
            mergePoint(&bounds, &any, feather[i].x, feather[i].y);
        }
        if (any) {
            feathers.push_back(bounds);
        }
    }
    const auto canMove = [&](double x, double y) {
        if (!samples.hasBoundaries()) {
            return true;
        }
        for (std::size_t b = 0; b < feathers.size(); ++b) {
            if ((x >= feathers[b].x1) && (x <= feathers[b].x2) && (y >= feathers[b].y1) && (y <= feathers[b].y2)) {
                return true;
            }
        }

        return false;
    };

    for (int i = 0; i < samples.linkPairCount; ++i) {
        const Point& p = samples.pairs[i].destination;
        if (canMove(p.x, p.y)) {
            mergePoint(extra, any, p.x, p.y);
        }
    }
    if (!rod.isInfinite()) {
        // The forward map sends Source positions to where the warp shows them.
        std::vector<SplineWarpSamplePair> swapped(samples.pairs.size());
        for (std::size_t i = 0; i < samples.pairs.size(); ++i) {
            swapped[i].destination = samples.pairs[i].source;
            swapped[i].source = samples.pairs[i].destination;
        }
        std::function<Point(double, double)> forward;
        if (settings.mesh) {
            SplineWarpMeshConstPtr mesh = _forwardMeshes.get(samples.hash, swapped, samples.polylines, warp.meshBox);
            if (mesh && !mesh->isIdentity()) {
                forward = [mesh](double x, double y) {
                    return mesh->evaluate(x, y);
                };
            }
        } else {
            SplineWarpTpsConstPtr map = _forwardMaps.get(samples.hash, settings.smoothness, swapped);
            if (map && !map->isIdentity()) {
                forward = [map](double x, double y) {
                    return map->evaluate(x, y);
                };
            }
        }
        if (forward) {
            const RectD& edges = rod;
            for (int k = 0; k <= kRoDEdgeSamples; ++k) {
                const double t = (double)k / kRoDEdgeSamples;
                const double x = edges.x1 + t * (edges.x2 - edges.x1);
                const double y = edges.y1 + t * (edges.y2 - edges.y1);
                const Point points[4] = { { x, edges.y1 }, { x, edges.y2 }, { edges.x1, y }, { edges.x2, y } };
                for (int e = 0; e < 4; ++e) {
                    if (!canMove(points[e].x, points[e].y)) {
                        continue;
                    }
                    const Point q = forward(points[e].x, points[e].y);
                    mergePoint(extra, any, q.x, q.y);
                }
            }
        }
    }
} // SplineWarp::growUnionRoD

void
SplineWarp::getRegionsOfInterest(double time,
                                 const RenderScale& scale,
                                 const RectD& outputRoD,
                                 const RectD& renderWindow,
                                 ViewIdx view,
                                 RoIMap* ret)
{
    StagedImageEffect::getRegionsOfInterest(time, scale, outputRoD, renderWindow, view, ret);

    EffectInstancePtr source = getInput(kSplineWarpInputSource);
    const EffectInstancePtr map = getInput(kSplineWarpInputMap);
    const EffectInstancePtr vectors = getInput(kSplineWarpInputVectors);
    if (vectors && (vectors != source) && (vectors != getInput(kSplineWarpInputMask)) && (vectors != map)) {
        ret->erase(vectors);
    }
    const double par = getOutputPixelAspectRatio(time, view);
    // Set after the Source's region, which replaces whatever the Map shares it with.
    const auto addMapRegion = [&]() {
        if (!map) {
            return;
        }
        RectI pixels = PassExec::toPixelEnclosing(renderWindow, scale, par);
        pixels.x1 -= 1;
        pixels.y1 -= 1;
        pixels.x2 += 1;
        pixels.y2 += 1;
        const RectD grown = PassExec::toCanonical(pixels, scale, par);
        RoIMap::iterator found = ret->find(map);
        if (found == ret->end()) {
            ret->insert(std::make_pair(map, grown));
        } else {
            found->second.merge(grown);
        }
    };
    if (!source) {
        addMapRegion();

        return;
    }
    Settings settings;
    readSettings(time, view, &settings, isDraftRender());
    const OfxPointD s = scale.toOfxPointD();

    const RenderScale inputScale = source->supportsRenderScale() ? scale : RenderScale::identity;
    RectD sourceRoD;
    bool isProjectFormat = false;
    const bool hasSourceRoD = (source->getRegionOfDefinition_public(source->getRenderHash(), time, inputScale, view, &sourceRoD, &isProjectFormat) != eStatusFailed) && !sourceRoD.isNull();

    RectD region = renderWindow;
    std::vector<TimedWarp> warps;
    const SplineWarpAbortProbe abortProbe = [this]() {
        return aborted();
    };
    if (map && hasSourceRoD) {
        region = sourceRoD;
    } else if (computeShutterWarps(time, view, settings, &warps)) {
        const RectI window = PassExec::toPixelEnclosing(renderWindow, scale, par);
        const bool subFrames = warps.size() > 1;
        for (std::size_t i = 0; i < warps.size(); ++i) {
            if (warps[i].warp.identity) {
                continue;
            }
            SplineWarpFieldConstPtr field = computeField(warps[i].warp, settings, window, s.x / par, s.y, subFrames, abortProbe);
            if (aborted()) {
                return;
            }
            if (field && !field->isIdentity()) {
                double scaleX = 1.;
                double scaleY = 1.;
                field->getLargestKernelScales(&scaleX, &scaleY);
                const double growX = Resampler::filterRoIExpansion(settings.filter, scaleX) * par / s.x;
                const double growY = Resampler::filterRoIExpansion(settings.filter, scaleY) / s.y;
                const RectD bounds = field->getSourceBounds();
                region.merge(bounds.x1 - growX, bounds.y1 - growY, bounds.x2 + growX, bounds.y2 + growY);
            }
        }
    }

    if (hasSourceRoD) {
        region.clipIfOverlaps(sourceRoD);
    }
    if (!settings.cropFormat.isNull()) {
        region.clipIfOverlaps(settings.cropFormat);
    }
    (*ret)[source] = region;
    addMapRegion();
} // SplineWarp::getRegionsOfInterest

bool
SplineWarp::getInputLayersRead(int inputNb,
                               double time,
                               ViewIdx view,
                               std::list<ImageLayerDesc>* layers)
{
    if (inputNb == kSplineWarpInputMap) {
        return _map.getInputLayersRead(this, kSplineWarpInputMap, time, view, layers);
    }

    return false;
}

FramesNeededMap
SplineWarp::getFramesNeeded(double time,
                            ViewIdx view)
{
    FramesNeededMap ret = StagedImageEffect::getFramesNeeded(time, view);
    ret.erase(kSplineWarpInputVectors);

    return ret;
}

bool
SplineWarp::isOpIdentity(double time,
                         const RenderScale& /*scale*/,
                         const RectI& /*roi*/,
                         ViewIdx view)
{
    if (!getInput(kSplineWarpInputSource)) {
        return true;
    }
    // A draft identity is cached under the drag's hash, which the full render after it changes.
    Settings settings;
    readSettings(time, view, &settings, isDraftRender());
    ImageLayerDesc maskLayer;
    if (getOutputMaskLayer(time, view, &maskLayer) || isDataOutputOn(time, view)) {
        return false;
    }
    if (!settings.cropFormat.isNull() && !settings.cropFormat.contains(getSourceBounds(time, view))) {
        return false;
    }
    std::vector<TimedWarp> warps;
    if (!computeShutterWarps(time, view, settings, &warps)) {
        return true;
    }
    for (std::size_t i = 0; i < warps.size(); ++i) {
        if (!warps[i].warp.identity) {
            return false;
        }
    }

    return true;
}

StatusEnum
SplineWarp::renderOp(const RenderActionArgs& args,
                     const StagePlan& plan)
{
    const float mix = (float)plan.mix;
    const bool maskInvert = plan.maskInvert;
    const bool passThrough = plan.stages.has(Stage::PassThroughUnprocessed);
    const int sourceInput = plan.sourceInput;
    Settings settings;
    readSettings(args.time, args.view, &settings, args.draftMode);
    const bool impulse = settings.filter.filter == Resampler::eFilterImpulse;
    const OfxPointD s = args.mappedScale.toOfxPointD();
    const double par = getOutputPixelAspectRatio(args.time, args.view);
    const bool crop = !settings.cropFormat.isNull();
    const RectI formatPixels = crop ? settings.cropFormat.toPixelEnclosing(args.mappedScale, par) : RectI();

    const RectI& roi = args.roi;
    const int width = roi.width();
    if ((width <= 0) || (roi.height() <= 0)) {
        return eStatusOK;
    }

    // One field per time the render averages; a null one leaves every pixel in place.
    std::vector<TimedWarp> warps;
    computeShutterWarps(args.time, args.view, settings, &warps);
    if (aborted()) {
        return eStatusOK;
    }
    const bool subFrames = warps.size() > 1;
    const SplineWarpAbortProbe abortProbe = [this]() {
        return aborted();
    };
    std::vector<SplineWarpFieldConstPtr> fields;
    for (std::size_t i = 0; i < warps.size(); ++i) {
        SplineWarpFieldConstPtr field = computeField(warps[i].warp, settings, roi, s.x / par, s.y, subFrames, abortProbe);
        if (aborted()) {
            return eStatusOK;
        }
        fields.push_back(field ? field : std::make_shared<const SplineWarpField>());
    }
    const InverseWarpChainConstPtr chain = (sourceInput >= 0) ? getPreparedWarpChain(sourceInput, args.time, args.view, args.mappedScale, PassExec::toCanonical(roi, args.mappedScale, par)) : InverseWarpChainConstPtr();
    if (chain && chain->hasError()) {
        return eStatusFailed;
    }

    // Every image is fetched before any is locked: fetching renders upstream, which may write
    // into a cached image this render would otherwise already hold a read lock on.
    const bool doMask = plan.applyMask;
    ImagePtr mask;
    const int maskChannel = plan.maskChannel;
    if (doMask) {
        if (maskChannel >= 0) {
            RectI maskRoI;
            mask = getImage(plan.maskInput, args.time, args.mappedScale, args.view, NULL, &plan.maskLayer, false /*mapToClipPrefs*/, false /*dontUpscale*/, eStorageModeRAM, NULL, &maskRoI);
        }
        if (mask && (maskChannel >= (int)mask->getComponentsCount())) {
            mask.reset();
        }
    }
    if (!PassExec::isFloatImage(mask)) {
        return eStatusFailed;
    }
    // Copied out over the window grown by one pixel, for the gradient.
    const bool mapped = (bool)getInput(kSplineWarpInputMap);
    MapPlane mapPlane;
    if (mapped) {
        const MapInputParams mapParams = _map.bake(KnobReader(args.time, args.view));
        const RectI mapWindow(roi.x1 - 1, roi.y1 - 1, roi.x2 + 1, roi.y2 + 1);
        const StatusEnum status = _map.read(this, kSplineWarpInputMap, mapParams, args.time, args.view, args.mappedScale, mapWindow, &mapPlane);
        if (status != eStatusOK) {
            return status;
        }
    }

    struct Plane {
        ImagePtr dst;
        ImagePtr src;
        int nComps = 0;
        int srcNComps = 0;
        std::bitset<4> channels;
        RectI srcBounds;
        Transform::Matrix3x3Ptr inputTransform;
        bool concatenated = false;
        // The fetched image is the chain's source, which every warped coordinate maps into.
        bool chained = false;
        // The outputMask plane, which warps the cookie mask instead of the Source.
        bool maskPlane = false;
        // A data plane writes the warp's source coordinates instead of sampling the Source.
        DataPlaneEnum dataKind = eDataPlaneNone;
        Mat3 inverse;
        std::shared_ptr<Image::ReadAccess> srcAccess;
        std::shared_ptr<Image::WriteAccess> dstAccess;
        std::vector<float> converted;
        Resampler::SourceImage source;
    };
    std::vector<std::unique_ptr<Plane>> planes;
    for (std::list<std::pair<ImageLayerDesc, ImagePtr>>::const_iterator it = args.outputLayers.begin(); it != args.outputLayers.end(); ++it) {
        std::unique_ptr<Plane> plane(new Plane());
        plane->dst = it->second;
        plane->dataKind = plane->dst ? getDataPlaneKind(it->first, args.time, args.view) : eDataPlaneNone;
        if (plane->dst && isOutputMaskPlane(it->first, args.time, args.view)) {
            plane->maskPlane = true;
            plane->nComps = (int)plane->dst->getComponentsCount();
            plane->channels.set();
            if (!PassExec::isFloatImage(plane->dst)) {
                return eStatusFailed;
            }
        } else if (plane->dataKind != eDataPlaneNone) {
            plane->nComps = (int)plane->dst->getComponentsCount();
            plane->channels.set();
            if (!PassExec::isFloatImage(plane->dst)) {
                return eStatusFailed;
            }
        } else if (plane->dst) {
            plane->nComps = (int)plane->dst->getComponentsCount();
            plane->channels = PassExec::processedBitsForImage(it->first, plane->nComps, args.processChannels);
            ImageLayerDesc sourceLayer;
            if ((sourceInput >= 0) && getInput(sourceInput) && resolveInputPlaneForRender(sourceInput, args.time, args.view, &sourceLayer, NULL)) {
                // Mapped to the clip's components, which is the layout the output plane is rendered in.
                RectI srcRoI;
                plane->src = getImage(sourceInput, args.time, args.mappedScale, args.view, NULL, &sourceLayer, true /*mapToClipPrefs*/, false /*dontUpscale*/, eStorageModeRAM, NULL, &srcRoI, &plane->inputTransform);
            }
            if (!PassExec::isFloatImage(plane->dst) || !PassExec::isFloatImage(plane->src)) {
                return eStatusFailed;
            }
            // The fetched image is upstream of a concatenated transform, which maps its pixels to
            // this input's.
            if (plane->src && plane->inputTransform) {
                plane->concatenated = TransformMath::fromEngineMatrix(*plane->inputTransform).inverse(&plane->inverse);
                if (!plane->concatenated) {
                    plane->src.reset();
                }
            } else if (plane->src && chain) {
                plane->chained = true;
            }
        }
        planes.push_back(std::move(plane));
    }

    bool anyMaskPlane = false;
    bool anyUVPlane = false;
    for (std::size_t p = 0; p < planes.size(); ++p) {
        anyMaskPlane = anyMaskPlane || planes[p]->maskPlane;
        anyUVPlane = anyUVPlane || (planes[p]->dataKind == eDataPlaneUV);
    }
    const RectI uvDomain = anyUVPlane ? getUVDomain(args.time, args.view, args.mappedScale) : RectI();
    SplineWarpCookieMaskConstPtr cookie;
    if (anyMaskPlane) {
        cookie = computeCookieMask(args.time, settings, args.mappedScale, par);
    }
    if (aborted()) {
        return eStatusOK;
    }

    // Images are locked and their bounds read here, on the calling thread; the band threads only
    // read through these.
    PassExec::MaskInput maskSource;
    maskSource.image = mask;
    maskSource.edgeMode = plan.maskEdgeMode;
    maskSource.lock();
    for (std::size_t p = 0; p < planes.size(); ++p) {
        Plane& plane = *planes[p];
        if (!plane.dst) {
            continue;
        }
        const int nComps = plane.nComps;
        if (plane.maskPlane) {
            if (cookie && (nComps == 1)) {
                plane.source = Resampler::SourceImage(cookie->data(), cookie->bounds, 1);
            } else if (cookie) {
                const RectI& bounds = cookie->bounds;
                plane.converted.assign((std::size_t)bounds.width() * bounds.height() * nComps, 0.f);
                for (std::size_t i = 0; i < cookie->pixels.size(); ++i) {
                    std::fill(&plane.converted[i * nComps], &plane.converted[i * nComps] + nComps, cookie->pixels[i]);
                }
                plane.source = Resampler::SourceImage(plane.converted.empty() ? (const float*)0 : &plane.converted[0], bounds, nComps);
            } else {
                plane.source = Resampler::SourceImage((const float*)0, RectI(), nComps);
            }
        } else if (plane.src) {
            plane.srcBounds = plane.src->getBounds();
            const int srcNComps = (int)plane.src->getComponentsCount();
            plane.srcNComps = srcNComps;
            plane.srcAccess = std::make_shared<Image::ReadAccess>(plane.src.get());
            // A concatenated image is in upstream pixels, which the sampling crops by coordinate.
            RectI readBounds = (crop && !plane.concatenated && !plane.chained) ? plane.srcBounds.intersect(formatPixels) : plane.srcBounds;
            if (plane.chained) {
                readBounds = readBounds.intersect(chain->getSourcePixels(plane.src->getPixelAspectRatio()));
            }
            if (readBounds.isNull()) {
                plane.source = Resampler::SourceImage((const float*)0, RectI(), nComps);
            } else if (srcNComps == nComps) {
                plane.source = Resampler::SourceImage((const float*)plane.srcAccess->pixelAt(readBounds.x1, readBounds.y1), readBounds, nComps);
                plane.source.rowStride = (std::size_t)plane.srcBounds.width() * nComps;
            } else {
                const int readWidth = readBounds.width();
                plane.converted.assign((std::size_t)readWidth * readBounds.height() * nComps, 0.f);
                for (int y = readBounds.y1; y < readBounds.y2; ++y) {
                    if ((((y - readBounds.y1) % PassExec::kAbortCheckLines) == 0) && aborted()) {
                        return eStatusOK;
                    }
                    float* row = &plane.converted[(std::size_t)(y - readBounds.y1) * readWidth * nComps];
                    PassExec::readSourceRow(plane.src.get(), plane.srcAccess.get(), plane.srcBounds, srcNComps, readBounds.x1, y, readWidth, nComps, row);
                }
                plane.source = Resampler::SourceImage(plane.converted.empty() ? (const float*)0 : &plane.converted[0], readBounds, nComps);
            }
        } else {
            plane.source = Resampler::SourceImage((const float*)0, RectI(), nComps);
        }
        plane.dstAccess = std::make_shared<Image::WriteAccess>(plane.dst.get());
    }

    const int nThreads = appPTR->getNCPUsAvailableForEffect();
    std::vector<RectI> bandRects;
    makeStageRowBands(roi, nThreads, &bandRects);
    std::vector<std::pair<std::size_t, RectI>> bands;
    for (std::size_t p = 0; p < planes.size(); ++p) {
        if (!planes[p]->dst) {
            continue;
        }
        for (std::size_t b = 0; b < bandRects.size(); ++b) {
            bands.push_back(std::make_pair(p, bandRects[b]));
        }
    }

    RenderCancellation cancel(this);
    // A data plane's band: each pixel's source through the field, the Map and the crop, averaged
    // over the sub-frames, unmasked and unmixed. Under the Black crop A is 1 only where the
    // averaged coordinate lies in the format's half-open pixel rect, where an impulse resample of
    // the cropped Source reads a pixel: a consumer gating on A > 0 then never reads a coordinate
    // the crop blacks out, which a fractional average over the sub-frames would let through.
    const auto renderDataBand = [&](const Plane& plane, const RectI& band) {
        const int nComps = plane.nComps;
        const bool uv = plane.dataKind == eDataPlaneUV;
        const bool blackCrop = crop && ((settings.edgeMode == EdgeMode::Black) || formatPixels.isNull());
        const double domainWidth = uvDomain.width();
        const double domainHeight = uvDomain.height();
        const double count = (double)fields.size();
        std::vector<float> sx(width);
        std::vector<float> sy(width);
        // Per pixel, the sums of the source coordinates.
        std::vector<double> sums((std::size_t)width * 2);
        for (int y = band.y1; y < band.y2; ++y) {
            if ((((y - band.y1) % PassExec::kAbortCheckLines) == 0) && cancel.check()) {
                return;
            }
            float* dstPix = (float*)plane.dstAccess->pixelAt(roi.x1, y);
            if (!dstPix) {
                continue;
            }
            std::fill(sums.begin(), sums.end(), 0.);
            for (std::size_t f = 0; f < fields.size(); ++f) {
                fields[f]->getRow(y, roi.x1, roi.x2, sx.data(), sy.data(), (float*)NULL);
                if (mapped) {
                    scaleRowByMap(mapPlane, roi.x1, y, width, sx.data(), sy.data(), (float*)NULL);
                }
                for (int i = 0; i < width; ++i) {
                    double px = sx[i];
                    double py = sy[i];
                    if (crop && !blackCrop && !((px >= formatPixels.x1) && (px <= formatPixels.x2) && (py >= formatPixels.y1) && (py <= formatPixels.y2))) {
                        px = std::min(std::max(px, formatPixels.x1 + 0.5), formatPixels.x2 - 0.5);
                        py = std::min(std::max(py, formatPixels.y1 + 0.5), formatPixels.y2 - 0.5);
                    }
                    sums[(std::size_t)i * 2] += px;
                    sums[(std::size_t)i * 2 + 1] += py;
                }
            }
            for (int i = 0; i < width; ++i, dstPix += nComps) {
                const double px = sums[(std::size_t)i * 2] / count;
                const double py = sums[(std::size_t)i * 2 + 1] / count;
                double values[4] = { 0., 0., 0., 0. };
                if (uv) {
                    values[0] = (domainWidth > 0.) ? (px - uvDomain.x1) / domainWidth : 0.;
                    values[1] = (domainHeight > 0.) ? (py - uvDomain.y1) / domainHeight : 0.;
                    const bool inside = (px >= formatPixels.x1) && (px < formatPixels.x2) && (py >= formatPixels.y1) && (py < formatPixels.y2);
                    values[3] = (blackCrop && !inside) ? 0. : 1.;
                } else {
                    values[0] = (px - (roi.x1 + i + 0.5)) / s.x;
                    values[1] = (py - (y + 0.5)) / s.y;
                }
                for (int c = 0; c < nComps; ++c) {
                    dstPix[c] = (float)((c < 4) ? values[c] : 0.);
                }
            }
        }
    };
    const std::function<void(int)> renderBand = [&](int bandIndex) {
        const Plane& plane = *planes[bands[bandIndex].first];
        const RectI& band = bands[bandIndex].second;
        if (plane.dataKind != eDataPlaneNone) {
            renderDataBand(plane, band);

            return;
        }
        const int nComps = plane.nComps;
        const bool hasSource = plane.source.isValid();
        const std::size_t rowSize = (std::size_t)width * nComps;
        const bool direct = stageFinishIsCopy(doMask, mix, false, nComps, plane.channels);
        std::vector<float> warpedRow(direct ? 0 : rowSize);
        std::vector<float> referenceRow(direct ? 0 : rowSize);
        std::vector<float> maskRow(doMask ? width : 0);
        std::vector<float> subFrameRow(subFrames ? rowSize : 0);
        std::vector<float> sx(width);
        std::vector<float> sy(width);
        std::vector<float> jacobian(impulse ? 0 : (std::size_t)width * 4);
        float* const jac = impulse ? NULL : jacobian.data();
        Resampler::ChainRowScratch chainRow;
        chainRow.resize(plane.chained ? (std::size_t)width : 0, !impulse);
        // Row y's pixel centres through the field and the Map when given, the crop, then the chain,
        // sampled into row.
        const auto sampleRowThroughChain = [&](const SplineWarpField* field, int y, float* row) {
            chainRow.loadPixelCentres((std::size_t)width, roi.x1, y);
            if (field) {
                field->mapPoints((std::size_t)width, chainRow.x.data(), chainRow.y.data(), chainRow.jacobianData());
                if (mapped) {
                    scaleRowByMap(mapPlane, roi.x1, y, width, chainRow.x.data(), chainRow.y.data(), chainRow.jacobianData());
                }
                if (crop) {
                    cropPointsToFormat(formatPixels, settings.edgeMode, (std::size_t)width, chainRow.x.data(), chainRow.y.data());
                }
            }
            Resampler::sampleRowThroughChain(*chain, (std::size_t)width, &chainRow, plane.source, settings.filter, settings.clamp, settings.edgeMode, row, nComps);
        };
        const auto sampleField = [&](const SplineWarpField& field, int y, float* row) {
            if (plane.chained) {
                sampleRowThroughChain(&field, y, row);

                return;
            }
            field.getRow(y, roi.x1, roi.x2, sx.data(), sy.data(), jac);
            if (mapped) {
                scaleRowByMap(mapPlane, roi.x1, y, width, sx.data(), sy.data(), jac);
            }
            if (plane.concatenated) {
                if (crop) {
                    cropRowToFormat(formatPixels, settings.edgeMode, width, sx.data(), sy.data());
                }
                InverseWarp::mapRowThroughMatrix(plane.inverse.m, (std::size_t)width, sx.data(), sy.data(), jac);
            }
            Resampler::resampleRowFromCoords(plane.source, sx.data(), sy.data(), jac, width, settings.filter, settings.clamp, settings.edgeMode,
                                             Resampler::eWrapNone, Resampler::eWrapNone, row, nComps);
            if (plane.concatenated) {
                return;
            }
            // A pixel the warp leaves in place is the Source pixel itself, which a filter would
            // soften with its neighbours.
            const float cy = (float)(y + 0.5);
            for (int i = 0; i < width; ++i) {
                if ((sx[i] != (float)(roi.x1 + i + 0.5)) || (sy[i] != cy)) {
                    continue;
                }
                float* dst = &row[(std::size_t)i * nComps];
                const float* pix = plane.source.pixel(roi.x1 + i, y);
                if (pix) {
                    std::copy(pix, pix + nComps, dst);
                } else {
                    std::fill(dst, dst + nComps, 0.f);
                }
            }
        };
        for (int y = band.y1; y < band.y2; ++y) {
            if ((((y - band.y1) % PassExec::kAbortCheckLines) == 0) && cancel.check()) {
                return;
            }
            float* dstPix = (float*)plane.dstAccess->pixelAt(roi.x1, y);
            if (!dstPix) {
                continue;
            }
            float* const outRow = direct ? dstPix : warpedRow.data();
            if (!hasSource) {
                std::fill(outRow, outRow + rowSize, 0.f);
            } else {
                sampleField(*fields[0], y, outRow);
                if (subFrames) {
                    // Summed in sub-frame order then divided, as splinewarp.slang does.
                    for (std::size_t f = 1; f < fields.size(); ++f) {
                        sampleField(*fields[f], y, subFrameRow.data());
                        for (std::size_t k = 0; k < rowSize; ++k) {
                            outRow[k] += subFrameRow[k];
                        }
                    }
                    const float count = (float)fields.size();
                    for (std::size_t k = 0; k < rowSize; ++k) {
                        outRow[k] /= count;
                    }
                }
            }
            if (direct) {
                continue;
            }
            if (plane.chained) {
                // The reference is this node's immediate input: the chain's source through the
                // chain alone.
                sampleRowThroughChain(NULL, y, &referenceRow[0]);
            } else if (plane.concatenated) {
                // The reference is this node's immediate input: the fetched image through the
                // concatenated transform alone, read past its region under this node's edge mode,
                // which concatenation guarantees the transform resolves to as well.
                for (int i = 0; i < width; ++i) {
                    sx[i] = (float)(roi.x1 + i + 0.5);
                    sy[i] = (float)(y + 0.5);
                    if (jac) {
                        float* J = &jac[(std::size_t)i * 4];
                        J[0] = 1.f;
                        J[1] = 0.f;
                        J[2] = 0.f;
                        J[3] = 1.f;
                    }
                }
                InverseWarp::mapRowThroughMatrix(plane.inverse.m, (std::size_t)width, sx.data(), sy.data(), jac);
                Resampler::resampleRowFromCoords(plane.source, sx.data(), sy.data(), jac, width, settings.filter, settings.clamp, settings.edgeMode,
                                                 Resampler::eWrapNone, Resampler::eWrapNone, &referenceRow[0], nComps);
            } else {
                PassExec::readSourceRow(plane.src.get(), plane.srcAccess.get(), plane.srcBounds, plane.src ? plane.srcNComps : nComps, roi.x1, y, width, nComps,
                                        settings.edgeMode, &referenceRow[0]);
            }
            if (doMask) {
                PassExec::readChannelRow(mask.get(), maskSource.access.get(), maskSource.bounds, maskSource.nComps, maskChannel, roi.x1, y, width, maskSource.edgeMode, &maskRow[0]);
            }
            for (int i = 0; i < width; ++i, dstPix += nComps) {
                const float* srcPix = &referenceRow[(std::size_t)i * nComps];
                const float* outPix = &warpedRow[(std::size_t)i * nComps];
                float alpha = mix;
                if (doMask) {
                    const float maskScale = maskInvert ? (1.f - maskRow[i]) : maskRow[i];
                    alpha = maskScale * mix;
                }
                for (int c = 0; c < nComps; ++c) {
                    if ((c >= 4) || !plane.channels[pixelKernelChannelBit(nComps, c)]) {
                        if (passThrough) {
                            dstPix[c] = srcPix[c];
                        }
                        continue;
                    }
                    float v = outPix[c];
                    if (alpha == 0.f) {
                        v = srcPix[c];
                    } else if (alpha != 1.f) {
                        v = v * alpha + (1.f - alpha) * srcPix[c];
                    }
                    dstPix[c] = v;
                }
            }
        }
    };
    parallelForCancellable((int)bands.size(), nThreads, cancel, renderBand);

    return eStatusOK;
} // SplineWarp::renderOp

GpuWeight
SplineWarp::gpuWeight(double time,
                      ViewIdx view,
                      unsigned int mipmapLevel) const
{
    // Sampling only reads knobs and the curves, and the render reuses the cached samples.
    SplineWarp* self = const_cast<SplineWarp*>(this);
    Settings settings;
    readSettings(time, view, &settings);
    double reach = 0.;
    const std::shared_ptr<const SplineWarpSampleSet> sampled = (settings.amount != 0.) ? self->sampleWarp(time, settings) : std::shared_ptr<const SplineWarpSampleSet>();
    if (sampled) {
        const SplineWarpSampleSet& samples = *sampled;
        for (int i = 0; i < samples.linkPairCount; ++i) {
            const SplineWarpSamplePair& pair = samples.pairs[i];
            reach = std::max(reach, std::hypot(pair.destination.x - pair.source.x, pair.destination.y - pair.source.y));
        }
    }

    return gpuSizeScaledWeight(std::ldexp(reach, -(int)mipmapLevel));
}

bool
SplineWarp::canRenderOpOnGpu(const GpuQuery& query) const
{
#ifdef NATRON_HAVE_GPU
    const bool dataPlane = isDataPlane(query.plane, query.time, query.view);
    // A data plane reads no Source and is neither divided, masked nor mixed, so only the plane's
    // own shape and the Map limit it.
    StagePlan plan;
    if (dataPlane) {
        if ((query.bitDepth != eImageBitDepthFloat) || (query.nComps < 1) || (query.nComps > 4)) {
            return false;
        }
    } else {
        plan = resolveGpuPlan(query);
        if ((query.bitDepth != eImageBitDepthFloat) || !canRunStagesGpu(plan, query)) {
            return false;
        }
    }
    ImageLayerDesc mapLayer;
    int mapChannel = -1;
    if (!resolveWarpGpuMapChannel(*this, _map, kSplineWarpInputMap, query.time, query.view, &mapLayer, &mapChannel)) {
        return false;
    }
    if (dataPlane || !query.hasConcatenatedInput) {
        return true;
    }
    // The finishing stages would blend against the Source upstream of the concatenated nodes,
    // where renderOp() blends against this node's immediate input.
    if (plan.applyMask || (plan.mix != 1.) || (query.mix != 1.) || !plan.processChannels.all()) {
        return false;
    }
    if (!query.concatenatedStepsWithin(InverseWarpChain::eGpuStepMatrix | InverseWarpChain::eGpuStepSplineWarp | InverseWarpChain::eGpuStepLens)) {
        return false;
    }
    if (!(query.concatenatedStepsOf(kSplineWarpInputSource) & ~(unsigned)InverseWarpChain::eGpuStepMatrix)) {
        return true;
    }
    // Motion blur's fields each map through the chain; only a matrix chain is taken with them.
    return !hasMotionBlur(query.time, query.view);
#else
    Q_UNUSED(query);

    return false;
#endif
}

bool
SplineWarp::getOpGpuInputLayer(int inputNb,
                               const ImageLayerDesc& plane,
                               double time,
                               ViewIdx view,
                               ImageLayerDesc* layer) const
{
    if (inputNb == kSplineWarpInputMap) {
        int channel = -1;
        if (resolveWarpGpuMapChannel(*this, _map, kSplineWarpInputMap, time, view, layer, &channel) && (layer->getNumComponents() > 0)) {
            return true;
        }
    }
    stageGpuInputLayer(*this, inputNb, plane, time, view, layer);

    return true;
}

bool
SplineWarp::readsGpuInput(int inputNb,
                          const ImageLayerDesc& plane,
                          double time,
                          ViewIdx view) const
{
    if (inputNb == kSplineWarpInputVectors) {
        return false;
    }
    if (inputNb == kSplineWarpInputMap) {
        ImageLayerDesc layer;
        int channel = -1;

        return resolveWarpGpuMapChannel(*this, _map, kSplineWarpInputMap, time, view, &layer, &channel) && (channel >= 0);
    }
    // A data plane is neither sampled from the Source nor masked.
    if (isDataPlane(plane, time, view)) {
        return false;
    }

    return (inputNb != kSplineWarpInputSource) || !isOutputMaskPlane(plane, time, view);
}

RectI
SplineWarp::getOpGpuInputRoI(int inputNb,
                             double time,
                             ViewIdx view,
                             const RectI& outputRect,
                             const RenderScale& scale) const
{
    if (inputNb == kSplineWarpInputSource) {
        return resampleGpuSourceRoI(*this, inputNb, time, view, outputRect, scale);
    }
    if (inputNb == kSplineWarpInputMap) {
        return RectI(outputRect.x1 - 1, outputRect.y1 - 1, outputRect.x2 + 1, outputRect.y2 + 1);
    }

    return StagedImageEffect::getOpGpuInputRoI(inputNb, time, view, outputRect, scale);
}

StatusEnum
SplineWarp::renderOpGpu(const GpuRenderArgs& args)
{
#ifdef NATRON_HAVE_GPU
    const GpuQuery& query = args.query;
    const RectI& rect = args.outputRect;
    if (!canRenderOpOnGpu(query) || rect.isNull()) {
        return eStatusFailed;
    }
    Settings settings;
    readSettings(query.time, query.view, &settings, query.draftMode);
    const OfxPointD s = query.mappedScale.toOfxPointD();
    const double par = getOutputPixelAspectRatio(query.time, query.view);

    SplineWarpGpuParams params;
    const Resampler::FilterSpec spec(settings.filter);
    params.filter = (uint32_t)spec.filter;
    params.lobes = spec.lobes;
    params.bicubicB = (float)spec.B;
    params.bicubicC = (float)spec.C;
    params.flags = ((settings.clamp && Resampler::filterHonoursClamp(settings.filter.filter)) ? kSplineWarpGpuClamp : 0u) | ((settings.edgeMode == EdgeMode::Black) ? kSplineWarpGpuEdgeBlack : 0u)
        | ((settings.filter.filter != Resampler::eFilterImpulse) ? kSplineWarpGpuJacobian : 0u);

    gpu::GpuRecordContext& ctx = args.context;
    const bool maskPlane = isOutputMaskPlane(query.plane, query.time, query.view);
    const DataPlaneEnum dataKind = getDataPlaneKind(query.plane, query.time, query.view);
    const bool dataPlane = dataKind != eDataPlaneNone;
    const bool crop = !settings.cropFormat.isNull();
    const RectI formatPixels = crop ? settings.cropFormat.toPixelEnclosing(query.mappedScale, par) : RectI();
    if (dataPlane) {
        const bool uv = dataKind == eDataPlaneUV;
        const RectI uvDomain = uv ? getUVDomain(query.time, query.view, query.mappedScale) : RectI();
        const bool blackCrop = crop && ((settings.edgeMode == EdgeMode::Black) || formatPixels.isNull());
        // The coordinates are written whatever the filter, which only a sample would apply.
        params.flags &= ~kSplineWarpGpuJacobian;
        setSplineWarpGpuData(uv, uvDomain, crop, formatPixels, blackCrop, s.x, s.y, &params);
    }
    SplineWarpCookieMaskConstPtr cookie;
    if (maskPlane) {
        cookie = computeCookieMask(query.time, settings, query.mappedScale, par);
        if (!cookie && aborted()) {
            // The region task reads a failed recording as the abort, not an error, once the render's abort info is set.
            return eStatusFailed;
        }
    }
    GpuImageView cookieView;
    if (cookie && cookie->data()) {
        cookieView.buffer = uploadScratch(ctx, cookie->data(), cookie->pixels.size() * sizeof(float));
        if (!cookieView.buffer) {
            return eStatusFailed;
        }
        cookieView.bounds = cookie->bounds;
        cookieView.rowStrideFloats = cookie->bounds.width();
        cookieView.nComps = 1;
    }

    // The Source cropped to its region of definition, as the CPU fetches it, is blended under the
    // mask and mix; the image sampled is that Source inside the format when cropping, or, for the
    // outputMask plane, the cookie mask.
    StagePlan plan = resolveGpuPlan(query);
    // The output reaches past the Source, where the blend reads it as the CPU does.
    plan.blendSourceFollowsEdgeMode = true;
    if (dataPlane) {
        // Every channel is written as computed: no Source to divide by or blend with, no mask, no mix.
        plan.sourceInput = -1;
        plan.applyMask = false;
        plan.mix = 1.;
        plan.processChannels.set();
    }
    GpuRenderArgs cropped = args;
    const int sourceInput = plan.sourceInput;
    // The cookie mask plane and the data planes never read the Source.
    const GpuInputChain* chain = (maskPlane || dataPlane) ? nullptr : args.chainOf(sourceInput);
    if (!maskPlane && !dataPlane && !chain && query.concatenatedStepsOf(sourceInput)) {
        return eStatusFailed;
    }
    GpuImageView sampleView;
    if (maskPlane) {
        if (query.nComps != 1) {
            return eStatusFailed;
        }
        sampleView = cookieView;
    } else if ((sourceInput >= 0) && (sourceInput < (int)cropped.inputs.size())) {
        if (!stageGpuInputView(*this, args, sourceInput, &cropped.inputs[sourceInput])) {
            return eStatusFailed;
        }
        const GpuImageView& source = cropped.inputs[sourceInput];
        if (source.buffer) {
            // A chained Source is in upstream pixels, which the kernel crops by coordinate.
            sampleView = (crop && !chain) ? PassExec::cropGpuView(source, source.bounds.intersect(formatPixels)) : source;
        }
    }
    if (sampleView.buffer && !sampleView.bounds.isNull()) {
        params.flags |= kSplineWarpGpuSample;
        setSplineWarpGpuSample(sampleView.byteOffset / sizeof(float), sampleView.rowStrideFloats, sampleView.bounds, sampleView.nComps, &params);
    } else {
        sampleView = GpuImageView();
    }

    GpuImageView fieldView;
    GpuImageView chainView;
    if ((params.flags & kSplineWarpGpuSample) || dataPlane) {
        std::vector<TimedWarp> warps;
        computeShutterWarps(query.time, query.view, settings, &warps);
        const bool subFrames = warps.size() > 1;
        if (chain) {
            std::vector<uint32_t> chainWords(kSplineWarpGpuChainCropWords, 0u);
            if (crop) {
                chainWords[0] = InverseWarpChain::kGpuCropFlag | ((settings.edgeMode == EdgeMode::Black) ? InverseWarpChain::kGpuEdgeBlackFlag : 0u);
                chainWords[1] = (uint32_t)formatPixels.x1;
                chainWords[2] = (uint32_t)formatPixels.y1;
                chainWords[3] = (uint32_t)formatPixels.x2;
                chainWords[4] = (uint32_t)formatPixels.y2;
            }
            if (!stageGpuChainView(args, sourceInput, std::move(chainWords), &chainView) || !chainView.buffer) {
                return eStatusFailed;
            }
            params.flags |= kSplineWarpGpuChain;
        }
        std::vector<uint32_t> words;
        SplineWarpFieldGpuLayout layout;
        SplineWarpFieldConstPtr field;
        if (!subFrames) {
            field = computeField(warps[0].warp, settings, rect, s.x / par, s.y, false);
            if (field) {
                field->getGpuTables(&words, &layout);
            }
        } else {
            // The sub-frame table, then each field's tables, at offsets the table gives.
            const std::size_t count = warps.size();
            words.assign(count * kSplineWarpGpuSubFrameWords, 0u);
            std::vector<uint32_t> tables;
            for (std::size_t i = 0; i < count; ++i) {
                SplineWarpFieldConstPtr subField = computeField(warps[i].warp, settings, rect, s.x / par, s.y, true);
                SplineWarpFieldGpuLayout subLayout;
                tables.clear();
                if (subField) {
                    subField->getGpuTables(&tables, &subLayout);
                }
                if (words.size() > (std::size_t)INT32_MAX) {
                    return eStatusFailed;
                }
                const uint32_t base = (uint32_t)words.size();
                setSplineWarpGpuSubFrame(tables.empty() ? nullptr : &subLayout, tables.empty() ? RectI() : subField->getWindow(), base,
                                         &words[i * kSplineWarpGpuSubFrameWords]);
                words.insert(words.end(), tables.begin(), tables.end());
            }
            params.subFrames = (uint32_t)count;
        }
        if (!words.empty()) {
            // A field no dispatch can bind, from a fine field resolution over a large window,
            // renders on the CPU.
            gpu::GpuBuffer* buffer = (words.size() > (std::size_t)INT32_MAX) ? nullptr : uploadScratch(ctx, words.data(), words.size() * sizeof(uint32_t));
            if (!buffer) {
                return eStatusFailed;
            }
            fieldView.buffer = buffer;
            fieldView.bounds = RectI(0, 0, (int)words.size(), 1);
            fieldView.rowStrideFloats = (int)words.size();
            fieldView.nComps = 1;
            if (!subFrames) {
                setSplineWarpGpuField(layout, field->getWindow(), &params);
            }
        }
    }

    // The Map's view, read one pixel past the output for its gradient, as MapInput::read() reads it.
    GpuImageView mapView;
    if (getInput(kSplineWarpInputMap)) {
        ImageLayerDesc mapLayer;
        int mapChannel = -1;
        if (!resolveWarpGpuMapChannel(*this, _map, kSplineWarpInputMap, query.time, query.view, &mapLayer, &mapChannel)
            || !stageGpuInputView(*this, args, kSplineWarpInputMap, &mapView)) {
            return eStatusFailed;
        }
        const MapInputParams mapParams = _map.bake(KnobReader(query.time, query.view));
        params.flags |= kSplineWarpGpuMapConnected | (mapParams.invert ? kSplineWarpGpuMapInvert : 0u) | (mapParams.smooth ? kSplineWarpGpuMapSmooth : 0u)
            | ((stageInputEdgeMode(*this, kSplineWarpInputMap, query.time, query.view) == EdgeMode::Black) ? kSplineWarpGpuMapEdgeBlack : 0u);
        params.mapExponent = mapParams.exponent;
        const int component = (mapView.buffer && (mapChannel >= 0) && (mapChannel < mapLayer.getNumComponents())) ? stageGpuMaskViewComponent(mapLayer, mapChannel, mapView.nComps) : -1;
        if ((component >= 0) && (component < mapView.nComps)) {
            setSplineWarpGpuMap(mapView.byteOffset / sizeof(float), mapView.rowStrideFloats, mapView.bounds, mapView.nComps, component, &params);
        } else {
            mapView = GpuImageView();
        }
    }

    PixelKernelGpu op;
    op.kernel = (int)(chainView.buffer ? gpu::GpuKernelId::splinewarp_chain : gpu::GpuKernelId::splinewarp);
    op.setParams(params);

    const GpuImageView inputs[4] = { fieldView, sampleView, mapView, chainView };

    return recordStagesGpuKernelInputs(plan, cropped, op, std::span<const GpuImageView>(inputs, 4));
#else
    Q_UNUSED(args);

    return eStatusFailed;
#endif
} // SplineWarp::renderOpGpu

NATRON_NAMESPACE_EXIT
