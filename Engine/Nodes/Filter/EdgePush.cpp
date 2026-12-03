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

#include "EdgePush.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <functional>
#include <memory>
#include <mutex>
#include <utility>
#include <vector>

#include "Engine/AppInstance.h"
#include "Engine/AppManager.h"
#include "Engine/Format.h"
#include "Engine/Image.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Filter/BloomKernels.h"
#include "Engine/Nodes/Filter/EdgeFillKit.h"
#include "Engine/Nodes/Image/ColorMath.h"
#include "Engine/Nodes/Image/WholeFrame.h"
#include "Engine/Nodes/KnobReader.h"
#include "Engine/Project.h"
#include "Engine/RectD.h"

NATRON_NAMESPACE_ENTER

namespace {
// The planes of a pixel the node works on: red, green, blue and alpha, in that order.
const int kNPlanes = 4;
const int kAlphaPlane = 3;

// Larger than any extent, so that the scratch, clipped to the region of definition, is all of it.
const int kWholeExtentHalo = 1 << 24;

// A level halves its axes until one pixel is left, which no int extent takes this many levels for.
const int kMaxLevels = 40;

// What the fill needs besides the params: the Matte input's pixels and the working luma.
struct FillInputs {
    std::shared_ptr<const EdgeFillMatte> matte;
    double luma[3];

    FillInputs()
    {
        const double* fallback = ColorMath::acesCgLumaWeights();

        for (int i = 0; i < 3; ++i) {
            luma[i] = fallback[i];
        }
    }
};

// One level of the pyramid: three colour planes, premultiplied by the weight, and the weight.
struct Level {
    int width = 0;
    int height = 0;
    std::vector<float> planes[kNPlanes];

    void resize(int w,
                int h)
    {
        width = w;
        height = h;
        for (std::vector<float>& plane : planes) {
            plane.assign((std::size_t)w * h, 0.f);
        }
    }
};

int
halved(int n)
{
    return (n > 1) ? ((n + 1) / 2) : 1;
}

// Samples 2j - 1 to 2j + 2 of a line of n, zero past its ends, under the [1 3 3 1] / 8 kernel; a
// line of one sample is kept as it is.
void
downLine(const float* in,
         std::ptrdiff_t inStride,
         int n,
         float* out,
         std::ptrdiff_t outStride)
{
    if (n <= 1) {
        out[0] = in[0];

        return;
    }
    const int m = halved(n);
    for (int j = 0; j < m; ++j) {
        float v = 0.f;
        for (int t = 0; t < 4; ++t) {
            const int k = 2 * j - 1 + t;
            if ((k >= 0) && (k < n)) {
                v += BloomKernels::kDown[t] * in[k * inStride];
            }
        }
        out[j * outStride] = v;
    }
}

void
downsample(const Level& in,
           Level* out)
{
    const int w = halved(in.width);
    const int h = halved(in.height);
    std::vector<float> rows((std::size_t)w * in.height);

    out->resize(w, h);
    for (int p = 0; p < kNPlanes; ++p) {
        const float* src = in.planes[p].data();
        for (int y = 0; y < in.height; ++y) {
            downLine(src + (std::size_t)y * in.width, 1, in.width, rows.data() + (std::size_t)y * w, 1);
        }
        float* dst = out->planes[p].data();
        for (int x = 0; x < w; ++x) {
            downLine(rows.data() + x, w, in.height, dst + x, w);
        }
    }
}

// The taps of each of the n samples of a line upsampled from a line of m by factor, their indices
// held to [0, m).
std::vector<BloomKernels::Taps>
upLineTaps(int n,
           int m)
{
    const int factor = (n > 1) ? 2 : 1;
    std::vector<BloomKernels::Taps> taps((std::size_t)n);

    for (int x = 0; x < n; ++x) {
        BloomKernels::Taps t = BloomKernels::upTaps(factor, x);
        if (t.n == 1) {
            t.i0 = std::min(std::max(t.i0, 0), m - 1);
        }
        taps[(std::size_t)x] = t;
    }

    return taps;
}

float
upSample(const BloomKernels::Taps& t,
         const float* in,
         std::ptrdiff_t stride,
         int m)
{
    if (t.n == 1) {
        return in[t.i0 * stride];
    }
    float v = 0.f;
    for (int k = 0; k < t.n; ++k) {
        const int i = std::min(std::max(t.i0 + k, 0), m - 1);
        v += t.w[k] * in[i * stride];
    }

    return v;
}

// coarse upsampled bicubically to width by height, the size of the level coarse was halved from.
void
upsample(const Level& coarse,
         int width,
         int height,
         Level* out)
{
    const std::vector<BloomKernels::Taps> tapsX = upLineTaps(width, coarse.width);
    const std::vector<BloomKernels::Taps> tapsY = upLineTaps(height, coarse.height);
    std::vector<float> rows((std::size_t)width * coarse.height);

    out->resize(width, height);
    for (int p = 0; p < kNPlanes; ++p) {
        const float* src = coarse.planes[p].data();
        for (int y = 0; y < coarse.height; ++y) {
            const float* line = src + (std::size_t)y * coarse.width;
            float* dst = rows.data() + (std::size_t)y * width;
            for (int x = 0; x < width; ++x) {
                dst[x] = upSample(tapsX[(std::size_t)x], line, 1, coarse.width);
            }
        }
        float* dst = out->planes[p].data();
        for (int y = 0; y < height; ++y) {
            const BloomKernels::Taps& t = tapsY[(std::size_t)y];
            for (int x = 0; x < width; ++x) {
                dst[(std::size_t)y * width + x] = upSample(t, rows.data() + x, width, coarse.height);
            }
        }
    }
}

bool
hasEmptyPixel(const Level& level)
{
    const std::vector<float>& w = level.planes[kAlphaPlane];

    return std::any_of(w.begin(), w.end(), [](float v) { return !(v > 0.f); });
}

// The colour planes of level divided by its weight, zero where that is not positive.
void
normalise(Level* level)
{
    std::vector<float>& w = level->planes[kAlphaPlane];

    for (std::size_t i = 0; i < w.size(); ++i) {
        const bool solid = (w[i] > 0.f);
        for (int p = 0; p < kAlphaPlane; ++p) {
            float& c = level->planes[p][i];
            c = solid ? (c / w[i]) : 0.f;
        }
        w[i] = solid ? 1.f : 0.f;
    }
}

// The push-pull fill of base, whose colour is premultiplied by its weight, in its colour planes.
// It runs on one thread in a fixed order, so the same base always gives the same fill.
void
pushPull(Level&& base,
         std::vector<float> fill[3])
{
    std::vector<Level> levels;

    levels.push_back(std::move(base));
    while (((int)levels.size() < kMaxLevels) && ((levels.back().width > 1) || (levels.back().height > 1)) && ((levels.size() == 1) || hasEmptyPixel(levels.back()))) {
        Level next;
        downsample(levels.back(), &next);
        levels.push_back(std::move(next));
    }

    Level merged = std::move(levels.back());
    normalise(&merged);
    for (std::size_t k = levels.size() - 1; k-- > 1;) {
        Level& level = levels[k];
        Level up;
        upsample(merged, level.width, level.height, &up);
        const std::vector<float>& w = level.planes[kAlphaPlane];
        for (std::size_t i = 0; i < w.size(); ++i) {
            const float t = 1.f - w[i];
            for (int p = 0; p < kNPlanes; ++p) {
                level.planes[p][i] += up.planes[p][i] * t;
            }
        }
        merged = std::move(level);
    }
    if (levels.size() > 1) {
        Level up;
        upsample(merged, levels[0].width, levels[0].height, &up);
        merged = std::move(up);
        normalise(&merged);
    }
    for (int p = 0; p < kAlphaPlane; ++p) {
        fill[p] = std::move(merged.planes[p]);
    }
} // pushPull

// The solid weights and the fill of the whole scratch, computed once by the first chunk to ask:
// both read the whole extent, which the output rows rewrite.
struct FillState {
    std::once_flag once;
    std::vector<float> weights;
    std::vector<float> fill[3];
};

float
straightColour(float colour,
               float alpha,
               bool sourcePremultiplied)
{
    return (sourcePremultiplied && (alpha > EdgePush::kAlphaEpsilon)) ? (colour / alpha) : colour;
}

void
computeFill(const PassScratch& scratch,
            const EdgeFillParams& fill,
            const FillInputs& inputs,
            double erodeX,
            double erodeY,
            FillState* state)
{
    const float* alpha = scratch.plane(0, kAlphaPlane);

    EdgeFillKit::computeWeights(fill, inputs.luma, scratch.rect, alpha, inputs.matte.get(), &state->weights, erodeX, erodeY);

    Level base;
    base.resize(scratch.width, scratch.height);
    const std::size_t n = state->weights.size();
    for (std::size_t i = 0; i < n; ++i) {
        const float w = state->weights[i];
        for (int p = 0; p < kAlphaPlane; ++p) {
            base.planes[p][i] = (w > 0.f) ? (straightColour(scratch.plane(0, p)[i], alpha[i], fill.sourcePremultiplied) * w) : 0.f;
        }
        base.planes[kAlphaPlane][i] = std::max(w, 0.f);
    }
    pushPull(std::move(base), state->fill);
}

// The output rows: w * straight + (1 - w) * fill, times the source's alpha with premultiplyOutput;
// the source's alpha is kept. A no-op unless the four channels are processed.
std::function<PassRowFn(const PassScratch&)>
fillWorker(const EdgeFillParams& fill,
           const FillInputs& inputs,
           double erodeX,
           double erodeY)
{
    std::shared_ptr<FillState> state = std::make_shared<FillState>();

    return [state, fill, inputs, erodeX, erodeY](const PassScratch& scratch) -> PassRowFn {
        if (scratch.nPlanes == kNPlanes) {
            std::call_once(state->once, [&]() { computeFill(scratch, fill, inputs, erodeX, erodeY, state.get()); });
        }

        return [&scratch, state, fill](int row) {
            if ((scratch.nPlanes != kNPlanes) || state->weights.empty()) {
                return;
            }
            const std::size_t offset = (std::size_t)row * scratch.width;
            const float* alpha = scratch.plane(0, kAlphaPlane) + offset;
            const float* weights = state->weights.data() + offset;

            for (int p = 0; p < kAlphaPlane; ++p) {
                float* colour = scratch.plane(0, p) + offset;
                const float* filled = state->fill[p].data() + offset;
                for (int i = 0; i < scratch.width; ++i) {
                    const float w = weights[i];
                    float v;
                    if (w >= 1.f) {
                        v = straightColour(colour[i], alpha[i], fill.sourcePremultiplied);
                    } else if (w > 0.f) {
                        v = w * straightColour(colour[i], alpha[i], fill.sourcePremultiplied) + (1.f - w) * filled[i];
                    } else {
                        v = filled[i];
                    }
                    colour[i] = fill.premultiplyOutput ? (v * alpha[i]) : v;
                }
            }
        };
    };
} // fillWorker

PassList
edgePushPasses(const EdgePushParams& params,
               const PassContext& context,
               const FillInputs& inputs = FillInputs())
{
    double erodeX = 0.;
    double erodeY = 0.;

    EdgeFillKit::erodeRadii(params.fill, context.scale, context.pixelAspectRatio, &erodeX, &erodeY);

    PassList list;
    // Past the source its colour and alpha are 0, and the scratch is the whole region of
    // definition, the fill extent.
    list.edgeMode = EdgeMode::Black;
    list.clipToRegion = true;
    list.scratchSlots = 1;
    list.resultSlot = 0;

    Pass pass = Pass::gather(kWholeExtentHalo, kWholeExtentHalo, false /*perPlane*/, fillWorker(params.fill, inputs, erodeX, erodeY));
    pass.growX = 0;
    pass.growY = 0;
    list.passes.push_back(std::move(pass));

    return list;
}
} // anonymous namespace

void
EdgePushOp::createKnobs(KnobHolder* holder,
                        const KnobPagePtr& page)
{
    fillKnobs.createMatteKnobs(holder, page);
    fillKnobs.createOutputKnobs(holder, page);
}

void
EdgePushOp::bindKnobs(const KnobHolder* holder)
{
    fillKnobs.bind(holder);
}

EdgePushOp::Params
EdgePushOp::bake(const KnobReader& reader) const
{
    Params params;

    params.fill = fillKnobs.read(reader);

    return params;
}

bool
EdgePushOp::isIdentity(const Params& /*params*/,
                       const PassContext& /*context*/) const
{
    return false;
}

PassList
EdgePushOp::passes(const Params& params,
                   const PassContext& context) const
{
    return edgePushPasses(params, context);
}

EdgePush::EdgePush(NodePtr node)
    : ImageNode<EdgePushOp>(node)
{
}

EdgePush::~EdgePush()
{
}

void
EdgePush::initializeKnobs()
{
    ImageNode<EdgePushOp>::initializeKnobs();
    _baker.bindKnobs(this);
}

void
EdgePush::getRegionsOfInterest(double time,
                               const RenderScale& scale,
                               const RectD& outputRoD,
                               const RectD& renderWindow,
                               ViewIdx view,
                               RoIMap* ret)
{
    ImageNode<EdgePushOp>::getRegionsOfInterest(time, scale, outputRoD, renderWindow, view, ret);

    // An infinite extent cannot be read whole; the render then fails, and reads only its window.
    RectD whole = (outputRoD.isInfinite() ? renderWindow : outputRoD);
    whole.merge(renderWindow);
    const int sourceInput = getSourceInput();
    EffectInstancePtr source = (sourceInput >= 0) ? getInput(sourceInput) : EffectInstancePtr();
    if (source) {
        RoIMap::iterator found = ret->find(source);
        if (found != ret->end()) {
            found->second = whole;
        }
    }

    const EdgePushParams params = _baker.bake(KnobReader(time, view));
    EffectInstancePtr matte = getInput(kEdgePushInputMatte);
    if (!edgeFillMatteReadsInput(params.fill.matte) || !matte) {
        return;
    }
    RoIMap::iterator found = ret->find(matte);
    if (found != ret->end()) {
        found->second.merge(whole);
    } else {
        ret->insert(std::make_pair(matte, whole));
    }
}

bool
EdgePush::clipRegionOfDefinition(double time,
                                 const RenderScale& scale,
                                 ViewIdx view,
                                 const EffectInstancePtr& /*source*/,
                                 const RectI& /*srcRoD*/,
                                 RectI* rod)
{
    const EdgePushParams params = _baker.bake(KnobReader(time, view));

    if (params.fill.fillExtent != eEdgeFillExtentSourceRoDAndFormat) {
        return false;
    }
    Format format;
    getApp()->getProject()->getProjectDefaultFormat(&format);
    const OfxPointD rs = scale.toOfxPointD();
    RectI formatPixels;
    formatPixels.x1 = (int)std::floor(format.x1 * rs.x);
    formatPixels.x2 = (int)std::ceil(format.x2 * rs.x);
    formatPixels.y1 = (int)std::floor(format.y1 * rs.y);
    formatPixels.y2 = (int)std::ceil(format.y2 * rs.y);
    if (formatPixels.isNull()) {
        return false;
    }
    rod->merge(formatPixels);

    return true;
}

StatusEnum
EdgePush::renderOp(const RenderActionArgs& args,
                   const StagePlan& plan)
{
    RectI extent;
    if (!wholeFramePixels(*this, plan.sourceInput, args.time, args.view, args.mappedScale, &extent) && wholeFrameSourceIsInfinite(*this, plan.sourceInput, args.time, args.view)) {
        return eStatusFailed;
    }

    const EdgePushParams params = _baker.bake(KnobReader(args.time, args.view));
    const PassContext context = getPassContext(args.time, args.view, args.mappedScale);
    FillInputs inputs;

    EdgeFillKit::workingLuma(getApp(), inputs.luma);
    if (edgeFillMatteReadsInput(params.fill.matte) && getInput(kEdgePushInputMatte)) {
        RectI scratch;
        if (!passScratchRect(*this, plan, edgePushPasses(params, context), args.roi, args.time, args.mappedScale, args.view, &scratch)) {
            return eStatusFailed;
        }
        ImageLayerDesc layer;
        if (resolveInputPlaneForRender(kEdgePushInputMatte, args.time, args.view, &layer, NULL)) {
            RectI roiPixel;
            const ImagePtr image = getImage(kEdgePushInputMatte, args.time, args.mappedScale, args.view, NULL, &layer, false /*mapToClipPrefs*/, false /*dontUpscale*/, eStorageModeRAM, NULL, &roiPixel);
            inputs.matte = EdgeFillMatte::fromImage(image, scratch);
        }
    }

    return runPassesCpu(*this, plan, args, edgePushPasses(params, context, inputs));
}

NATRON_NAMESPACE_EXIT
