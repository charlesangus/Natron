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

#include "ScreenKeyer.h"

#include <algorithm>
#include <cfloat>
#include <cmath>
#include <cstddef>
#include <functional>
#include <list>
#include <memory>
#include <string>
#include <vector>

#include "Engine/AbortPollHook.h"
#include "Engine/AppInstance.h"
#include "Engine/AppManager.h"
#include "Engine/ChoiceOption.h"
#include "Engine/Image.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/NodeMetadata.h"
#include "Engine/Nodes/Filter/BlurKernels.h"
#include "Engine/Nodes/Filter/ErodeDilate.h"
#include "Engine/Nodes/Filter/Median.h"
#include "Engine/Nodes/Image/ColorMath.h"
#include "Engine/Nodes/Image/PassExecutor.h"
#include "Engine/Nodes/Image/PixelKernel.h"
#include "Engine/Nodes/Image/StagePlan.h"
#include "Engine/Nodes/Keyer/KeyerFinish.h"
#include "Engine/Nodes/Keyer/ScreenKeyerMath.h"
#include "Engine/Nodes/KnobReader.h"
#include "Engine/Nodes/NativeEffectBase.h"
#include "Engine/Project.h"
#include "Engine/ProjectColorManagement.h"
#include "Engine/RectD.h"
#include "Engine/RenderScale.h"

#ifdef NATRON_HAVE_GPU
#include <array>
#include <cstdint>
#include <span>

#include "Engine/Gpu/GpuBlur.h"
#include "Engine/Gpu/GpuMorphology.h"
#include "Engine/Gpu/GpuRecord.h"
#endif

NATRON_NAMESPACE_ENTER

namespace {
constexpr InputSpec kScreenKeyerInputs[] = {
    InputSpec { .label = "Source" },
    InputSpec { .label = "Screen", .role = InputRole::Aux, .optional = true },
    InputSpec { .label = "Inside Mask", .role = InputRole::Aux, .optional = true },
    InputSpec { .label = "Outside Mask", .role = InputRole::Aux, .optional = true },
    InputSpec { .label = "Mask", .role = InputRole::Mask, .optional = true },
};

constexpr NodeSpec kScreenKeyerNodeSpec = {
    .id = PLUGINID_NATRON_SCREENKEYER,
    .label = "ScreenKeyer",
    .description = "Screen-colour keyer working in the scene-linear working space.\n"
                   "The amount of screen colour in each pixel, from its saturation on the screen's primary channel, gives "
                   "the screen matte and removes the screen colour from the foreground. Clip points, screen replace, tonal "
                   "tuning and inside and outside masks refine the key.\n"
                   "Connect a clean plate of the screen to the Screen input for an unevenly lit screen.",
    .grouping = PLUGIN_GROUP_KEYER,
    .majorVersion = PLUGIN_MAJOR_NATRON_SCREENKEYER,
    .minorVersion = 0,
    .icon = NATRON_IMAGES_PATH "NativeNodes/ScreenKeyer.png",
    .inputs = kScreenKeyerInputs,
};

constexpr ImagePipelineSpec kScreenKeyerPipeline = {
    .stages = { Stage::MaskMix, Stage::PassThroughUnprocessed },
    .layers = LayerPolicy::color(true, true, true, true),
    .op = OpKind::Custom,
};

enum ViewEnum {
    eViewSource = 0,
    eViewSourceAlpha,
    eViewScreenMatte,
    eViewInsideMask,
    eViewOutsideMask,
    eViewCombinedMatte,
    eViewStatus,
    eViewIntermediateResult,
    eViewFinalResult
};
} // anonymous namespace

struct ScreenKeyerSettings {
    ViewEnum view;
    bool unpremultiplyResult;
    float screenColor[3];
    float screenGain;
    float screenBalance;
    // Per-channel scales from screenKeyerBiasScale(); the despill's is the alpha bias's when they
    // are ganged.
    float alphaScale[3];
    float despillScale[3];
    bool despillUsesAlphaBias;
    float clipBlack;
    float clipWhite;
    KeyerReplaceMode screenReplace;
    // Already normalised by keyerSoftReplaceColor() for the soft mode.
    float screenReplaceColor[3];
    float midtonesAt;
    float shadowGain;
    float midtonesGain;
    float highlightsGain;
    KeyerMaskComponent insideComponent;
    KeyerSourceAlphaMode sourceAlpha;
    KeyerReplaceMode insideReplace;
    // Already normalised by keyerSoftReplaceColor() for the soft mode.
    float insideReplaceColor[3];
    KeyerMaskComponent outsideComponent;
    bool sourceHasAlpha;
    float luma[3];
    // The spatial sizes in pixels at render scale 1.
    double screenPreblur;
    double clipRollback;
    double screenDilate;
    double screenSoftness;
    double screenDespotBlack;
    double screenDespotWhite;

    ScreenKeyerSettings()
        : view(eViewFinalResult)
        , unpremultiplyResult(false)
        , screenGain(1.f)
        , screenBalance(0.5f)
        , despillUsesAlphaBias(true)
        , clipBlack(0.f)
        , clipWhite(1.f)
        , screenReplace(eKeyerReplaceSoftColor)
        , midtonesAt(0.5f)
        , shadowGain(1.f)
        , midtonesGain(1.f)
        , highlightsGain(1.f)
        , insideComponent(eKeyerMaskNone)
        , sourceAlpha(eKeyerSourceAlphaIgnore)
        , insideReplace(eKeyerReplaceSoftColor)
        , outsideComponent(eKeyerMaskNone)
        , sourceHasAlpha(false)
        , screenPreblur(0.)
        , clipRollback(0.)
        , screenDilate(0.)
        , screenSoftness(0.)
        , screenDespotBlack(0.)
        , screenDespotWhite(0.)
    {
        const double* w = ColorMath::acesCgLumaWeights();
        for (int i = 0; i < 3; ++i) {
            screenColor[i] = 0.f;
            alphaScale[i] = 1.f;
            despillScale[i] = 1.f;
            screenReplaceColor[i] = 1.f;
            insideReplaceColor[i] = 1.f;
            luma[i] = (float)w[i];
        }
    }
};

namespace {
float
clampUnit(float v)
{
    return (v > 0.f) ? ((v < 1.f) ? v : 1.f) : 0.f;
}

// The Source's alpha acts as a mask, so it is read in [0, 1] as the mask inputs are, and a Source
// without alpha reads 0.
float
sourceAlphaOf(const ScreenKeyerSettings& s,
              const float fg[4])
{
    return s.sourceHasAlpha ? clampUnit(fg[3]) : 0.f;
}

float
insideWithSourceAlpha(const ScreenKeyerSettings& s,
                      const float fg[4],
                      float insideMask)
{
    return keyerInsideWithSourceAlpha(s.sourceAlpha, insideMask, sourceAlphaOf(s, fg));
}

// The clipped screen matte combined with the masks and the Source's alpha. Normal reads a Source
// without alpha as 1.
KeyerCombined
combineMasks(const ScreenKeyerSettings& s,
             const float fg[4],
             float clipped,
             float insideMask,
             float outsideMask)
{
    const float sourceAlpha = sourceAlphaOf(s, fg);
    const float normalAlpha = s.sourceHasAlpha ? sourceAlpha : 1.f;
    const float inside = keyerInsideWithSourceAlpha(s.sourceAlpha, insideMask, sourceAlpha);

    return keyerCombineMasks(clipped, inside, outsideMask, s.sourceAlpha, normalAlpha);
}

// The screen matte after the clip: spatialMatte when the spatial steps ran, else this pixel's own
// matte, clipped. The same arithmetic as keyPixel's, so the views agree with Final Result.
float
clippedScreenMatte(const ScreenKeyerSettings& s,
                   const float fg[4],
                   const float screen[3],
                   const float* spatialMatte)
{
    if (spatialMatte) {
        return *spatialMatte;
    }
    const float amount = screenKeyerScreenAmountFloat(fg, screen, s.alphaScale, s.screenBalance);
    const float tonal = screenKeyerTonalGainFloat(fg, s.luma, s.midtonesAt, s.shadowGain, s.midtonesGain, s.highlightsGain);
    const float gain = s.screenGain * tonal;

    return keyerClipMatte(screenKeyerMatteFloat(amount, gain), s.clipBlack, s.clipWhite);
}

// Whether the view reads the screen matte, and so needs the spatial steps and their reach.
bool
viewUsesScreenMatte(ViewEnum view)
{
    switch (view) {
    case eViewSource:
    case eViewSourceAlpha:
    case eViewInsideMask:
    case eViewOutsideMask:
        return false;
    default:
        return true;
    }
}

// fg is the Source's RGBA and screen RGB; out receives RGBA. The masks are already in [0, 1].
// spatialMatte is the screen matte after the clip and the spatial steps, or NULL to clip this
// pixel's own matte.
void
keyPixel(const ScreenKeyerSettings& s,
         const float fg[4],
         const float screen[3],
         const float* spatialMatte,
         float insideMask,
         float outsideMask,
         float out[4])
{
    const float fgLuma = keyerLuma(fg[0], fg[1], fg[2], s.luma);
    const float amount = screenKeyerScreenAmountFloat(fg, screen, s.alphaScale, s.screenBalance);
    const float tonal = screenKeyerTonalGainFloat(fg, s.luma, s.midtonesAt, s.shadowGain, s.midtonesGain, s.highlightsGain);
    const float gain = s.screenGain * tonal;
    const float matte = screenKeyerMatteFloat(amount, gain);
    const float despillAmount = s.despillUsesAlphaBias ? amount : screenKeyerScreenAmountFloat(fg, screen, s.despillScale, s.screenBalance);

    float color[3];
    for (int c = 0; c < 3; ++c) {
        color[c] = screenKeyerDespillFloat(fg[c], screen[c], despillAmount);
    }

    // The despilled colour is in step with the matte held to [0, 1]: a matte below 0 comes from a
    // pixel the despill already took to nothing, so the clip raises or lowers from the held value.
    // At the default clip points the clip equals the hold, and the colour is untouched. The
    // spatial steps' matte is measured against the same hold, since the despill reads the
    // unblurred Source.
    const float clipped = spatialMatte ? *spatialMatte : keyerClipMatte(matte, s.clipBlack, s.clipWhite);
    const float held = clampUnit(matte);
    if (clipped > held) {
        const float diff = clipped - held;
        for (int c = 0; c < 3; ++c) {
            color[c] = color[c] + keyerReplaceAdd(s.screenReplace, fg[c], s.screenReplaceColor[c], fgLuma, diff);
        }
    } else if (clipped < held) {
        const float scale = clipped / held;
        for (int c = 0; c < 3; ++c) {
            color[c] = color[c] * scale;
        }
    }

    const KeyerCombined combined = combineMasks(s, fg, clipped, insideMask, outsideMask);
    for (int c = 0; c < 3; ++c) {
        const float replaced = color[c] + keyerReplaceAdd(s.insideReplace, fg[c], s.insideReplaceColor[c], fgLuma, combined.insideDiff);
        out[c] = replaced * combined.colorScale;
    }
    out[3] = combined.alpha;

    if (s.unpremultiplyResult && Image::unPremultDivisorIsUsable(combined.alpha)) {
        for (int c = 0; c < 3; ++c) {
            out[c] = Image::unPremultiplyValue(out[c], combined.alpha);
        }
    }
}

// keyPixel() for Final Result, else the view: the Source, the Source RGB with the screen matte as
// alpha, or a matte written to all four channels.
void
viewPixel(const ScreenKeyerSettings& s,
          const float fg[4],
          const float screen[3],
          const float* spatialMatte,
          float insideMask,
          float outsideMask,
          float out[4])
{
    float value = 0.f;

    switch (s.view) {
    case eViewSource: {
        std::copy(fg, fg + 3, out);
        out[3] = s.sourceHasAlpha ? fg[3] : 1.f;

        return;
    }
    case eViewIntermediateResult: {
        std::copy(fg, fg + 3, out);
        out[3] = clippedScreenMatte(s, fg, screen, spatialMatte);

        return;
    }
    case eViewSourceAlpha: {
        value = sourceAlphaOf(s, fg);
        break;
    }
    case eViewScreenMatte: {
        value = clippedScreenMatte(s, fg, screen, spatialMatte);
        break;
    }
    case eViewInsideMask: {
        value = insideWithSourceAlpha(s, fg, insideMask);
        break;
    }
    case eViewOutsideMask: {
        value = outsideMask;
        break;
    }
    case eViewCombinedMatte: {
        value = combineMasks(s, fg, clippedScreenMatte(s, fg, screen, spatialMatte), insideMask, outsideMask).alpha;
        break;
    }
    case eViewStatus: {
        value = keyerStatusGrey(combineMasks(s, fg, clippedScreenMatte(s, fg, screen, spatialMatte), insideMask, outsideMask).alpha);
        break;
    }
    case eViewFinalResult:
    default: {
        keyPixel(s, fg, screen, spatialMatte, insideMask, outsideMask, out);

        return;
    }
    }
    std::fill(out, out + 4, value);
}

// An image locked for reading by the render's calling thread. Image::getBounds() takes the
// image's lock, which a band thread must never ask for: behind a writer waiting on an image this
// render holds for reading, it blocks forever. The bounds are read once, here, instead.
struct LockedImage {
    const Image* image;
    std::shared_ptr<Image::ReadAccess> access;
    RectI bounds;

    LockedImage()
        : image(NULL)
        , access()
        , bounds()
    {
    }
};

// Fills row (r, g, b, a per pixel, width pixels from x0) from row y of the image, zero where the
// image has no pixel. An image without alpha reads alpha 0.
void
readRgbaRow(const LockedImage& locked,
            int x0,
            int y,
            int width,
            float* row)
{
    std::fill(row, row + (std::size_t)width * 4, 0.f);
    if (!locked.image) {
        return;
    }
    const int nComps = (int)locked.image->getComponentsCount();
    const RectI& bounds = locked.bounds;
    if ((y < bounds.y1) || (y >= bounds.y2)) {
        return;
    }
    const int start = std::max(x0, bounds.x1);
    const int end = std::min(x0 + width, bounds.x2);
    if (start >= end) {
        return;
    }
    const float* srcPix = (const float*)locked.access->pixelAt(start, y);
    float* dstPix = row + (std::size_t)(start - x0) * 4;
    for (int x = start; x < end; ++x, srcPix += nComps, dstPix += 4) {
        if (nComps >= 4) {
            dstPix[0] = srcPix[0];
            dstPix[1] = srcPix[1];
            dstPix[2] = srcPix[2];
            dstPix[3] = srcPix[3];
        } else if (nComps == 1) {
            dstPix[3] = srcPix[0];
        } else {
            dstPix[0] = srcPix[0];
            dstPix[1] = srcPix[1];
            dstPix[2] = (nComps > 2) ? srcPix[2] : 0.f;
        }
    }
}

bool
isFloatImage(const ImagePtr& image)
{
    return !image || (image->getBitDepth() == eImageBitDepthFloat);
}

void
lockImage(const ImagePtr& image,
          LockedImage* locked)
{
    if (image) {
        locked->image = image.get();
        locked->bounds = image->getBounds();
        locked->access = std::make_shared<Image::ReadAccess>(image.get());
    }
}

const int kRowsPerBand = 16;

// The sizes of the spatial steps at one render scale, in pixels.
struct StepSizes {
    // The Gaussian sigmas of the preblur and the softness, a Blur size over 2.4.
    double preblurSigma;
    double softnessSigma;
    // A fractional radius r takes floor(r) and blends towards floor(r) + 1 by the fraction.
    int rollbackWhole;
    float rollbackFraction;
    int despotBlackRadius;
    int despotWhiteRadius;
    int dilateWhole;
    float dilateFraction;
    bool dilateGrows;
};

void
splitRadius(double r,
            int* whole,
            float* fraction)
{
    const double w = std::floor(r);

    *whole = (int)w;
    *fraction = (float)(r - w);
}

StepSizes
stepSizes(const ScreenKeyerSettings& s,
          double scale)
{
    StepSizes p;

    p.preblurSigma = std::max(0., s.screenPreblur) * scale / 2.4;
    p.softnessSigma = std::max(0., s.screenSoftness) * scale / 2.4;
    splitRadius(std::max(0., s.clipRollback) * scale, &p.rollbackWhole, &p.rollbackFraction);
    p.despotBlackRadius = (int)std::floor(std::max(0., s.screenDespotBlack) * scale);
    p.despotWhiteRadius = (int)std::floor(std::max(0., s.screenDespotWhite) * scale);
    splitRadius(std::fabs(s.screenDilate) * scale, &p.dilateWhole, &p.dilateFraction);
    p.dilateGrows = (s.screenDilate > 0.);

    return p;
}

int
splitReach(int whole,
           float fraction)
{
    return whole + ((fraction > 0.f) ? 1 : 0);
}

int
reachOf(const StepSizes& p)
{
    return BlurKernels::LineFilter::firGaussianRadius(p.preblurSigma)
        + splitReach(p.rollbackWhole, p.rollbackFraction)
        + p.despotBlackRadius
        + p.despotWhiteRadius
        + splitReach(p.dilateWhole, p.dilateFraction)
        + BlurKernels::LineFilter::firGaussianRadius(p.softnessSigma);
}

// Runs body over [0, count) in chunks of chunk, on the effect's threads, until the render is
// aborted. Every chunk is one unit of the abort poll.
class Chunks {
public:
    Chunks(int threads,
           RenderCancellation& cancel)
        : _threads(threads)
        , _cancel(cancel)
    {
    }

    // False once the render is aborted.
    bool run(int count,
             int chunk,
             const std::function<void(int, int)>& body)
    {
        const int chunks = (count + chunk - 1) / chunk;

        parallelForCancellable(chunks, _threads, _cancel, [&](int i) {
            AbortPollHook::reached(kScreenKeyerAbortPollLoop);
            if (_cancel.check()) {
                return;
            }
            const int first = i * chunk;
            body(first, std::min(count, first + chunk));
        });

        return !_cancel.check();
    }

    // Runs body(k) over every pixel of a width by height plane, a band of rows at a time.
    bool eachPixel(int width,
                   int height,
                   const std::function<void(std::size_t)>& body)
    {
        return run(height, kRowsPerBand, [&](int y0, int y1) {
            for (std::size_t k = (std::size_t)y0 * width; k < (std::size_t)y1 * width; ++k) {
                body(k);
            }
        });
    }

private:
    int _threads;
    RenderCancellation& _cancel;
};

// Filters every plane of width by height in place, rows then columns. Whole lines only: the
// buffer is the window grown by the reach, so the cut lines end outside every window pixel's
// support.
bool
blurPlanes(Chunks& chunks,
           const BlurKernels::LineFilter& filter,
           const std::vector<float*>& planes,
           int width,
           int height)
{
    if (filter.isIdentity() || planes.empty()) {
        return true;
    }
    const int nPlanes = (int)planes.size();
    const int rowBands = (height + kRowsPerBand - 1) / kRowsPerBand;
    const bool rows = chunks.run(rowBands * nPlanes, 1, [&](int i, int /*end*/) {
        float* plane = planes[i / rowBands];
        const int y0 = (i % rowBands) * kRowsPerBand;
        const int y1 = std::min(height, y0 + kRowsPerBand);
        BlurKernels::LineScratch scratch;
        for (int y = y0; y < y1; ++y) {
            filter.apply(plane + (std::size_t)y * width, width, 1, scratch);
        }
    });
    if (!rows) {
        return false;
    }
    const int block = BlurKernels::LineFilter::kColumnBlock;
    const int columnBlocks = (width + block - 1) / block;

    return chunks.run(columnBlocks * nPlanes, 1, [&](int i, int /*end*/) {
        float* plane = planes[i / columnBlocks];
        const int x0 = (i % columnBlocks) * block;
        const int x1 = std::min(width, x0 + block);
        BlurKernels::LineScratch scratch;
        filter.applyColumns(plane + x0, height, width, x1 - x0, scratch);
    });
}

// The maximum (takeMax) or minimum over a square of 2 halfWidth + 1 pixels, rows then columns.
bool
extremumPlane(Chunks& chunks,
              float* plane,
              int width,
              int height,
              int halfWidth,
              bool takeMax)
{
    if (halfWidth <= 0) {
        return true;
    }
    const bool rows = chunks.run(height, kRowsPerBand, [&](int y0, int y1) {
        ErodeDilateKernels::LineScratch scratch;
        for (int y = y0; y < y1; ++y) {
            ErodeDilateKernels::filterLine(plane + (std::size_t)y * width, width, 1, halfWidth, takeMax, scratch);
        }
    });
    if (!rows) {
        return false;
    }

    return chunks.run(width, ErodeDilateKernels::kColumnBlock, [&](int x0, int x1) {
        ErodeDilateKernels::LineScratch scratch;
        ErodeDilateKernels::filterColumns(plane + x0, height, width, x1 - x0, halfWidth, takeMax, scratch);
    });
}

// out receives the median of in over the square of 2 radius + 1 pixels around each pixel, the
// window clamped to the plane, with Median's sample rule.
bool
medianPlane(Chunks& chunks,
            const float* in,
            float* out,
            int width,
            int height,
            int radius)
{
    const int side = 2 * radius + 1;
    const std::size_t count = (std::size_t)side * side;

    return chunks.run(height, kRowsPerBand, [&](int y0, int y1) {
        std::vector<float> window(count);
        float* const mid = &window[0] + count / 2;
        for (int row = y0; row < y1; ++row) {
            for (int x = 0; x < width; ++x) {
                std::size_t k = 0;
                for (int dy = -radius; dy <= radius; ++dy) {
                    const int y = std::min(std::max(row + dy, 0), height - 1);
                    const float* src = in + (std::size_t)y * width;
                    for (int dx = -radius; dx <= radius; ++dx) {
                        window[k++] = Median::windowSample(src[std::min(std::max(x + dx, 0), width - 1)]);
                    }
                }
                std::nth_element(&window[0], mid, &window[0] + count);
                out[(std::size_t)row * width + x] = *mid;
            }
        }
    });
}

// Fills row (RGBA, width pixels from x0) from the image at the pixel of clampTo nearest to each
// of row y's pixels, so that the region's edge pixels repeat beyond it. Zero when clampTo is
// empty. span is scratch.
void
readClampedRow(const LockedImage& locked,
               const RectI& clampTo,
               int x0,
               int y,
               int width,
               std::vector<float>& span,
               float* row)
{
    if (clampTo.isNull()) {
        std::fill(row, row + (std::size_t)width * 4, 0.f);

        return;
    }
    const auto clampX = [&](int x) {
        return std::min(std::max(x, clampTo.x1), clampTo.x2 - 1);
    };
    const int lo = clampX(x0);
    const int hi = clampX(x0 + width - 1);
    span.resize((std::size_t)(hi - lo + 1) * 4);
    readRgbaRow(locked, lo, std::min(std::max(y, clampTo.y1), clampTo.y2 - 1), hi - lo + 1, &span[0]);
    for (int i = 0; i < width; ++i) {
        const float* src = &span[(std::size_t)(clampX(x0 + i) - lo) * 4];
        std::copy(src, src + 4, row + (std::size_t)i * 4);
    }
}

void
placeKnob(const KnobPagePtr& page,
          const KnobGroupPtr& group,
          const KnobIPtr& knob)
{
    if (group) {
        group->addKnob(knob);
    } else {
        page->addKnob(knob);
    }
}

KnobGroupPtr
makeGroup(KnobHolder* holder,
          const KnobPagePtr& page,
          const char* name,
          const std::string& label)
{
    KnobGroupPtr group = AppManager::createKnob<KnobGroup>(holder, label);

    group->setName(name);
    group->setDefaultValue(false);
    page->addKnob(group);

    return group;
}

KnobColorPtr
makeColorKnob(KnobHolder* holder,
              const KnobPagePtr& page,
              const KnobGroupPtr& group,
              const char* name,
              const std::string& label,
              const std::string& hint,
              const double defaults[3])
{
    KnobColorPtr knob = AppManager::createKnob<KnobColor>(holder, label, 3);

    knob->setName(name);
    knob->setHintToolTip(hint);
    for (int i = 0; i < 3; ++i) {
        knob->setDefaultValue(defaults[i], i);
        knob->setMinimum(-DBL_MAX, i);
        knob->setMaximum(DBL_MAX, i);
        knob->setDisplayMinimum(0., i);
        knob->setDisplayMaximum(1., i);
    }
    placeKnob(page, group, knob);

    return knob;
}

KnobDoublePtr
makeDoubleKnob(KnobHolder* holder,
               const KnobPagePtr& page,
               const KnobGroupPtr& group,
               const char* name,
               const std::string& label,
               const std::string& hint,
               double defaultValue,
               double minimum,
               double displayMinimum,
               double displayMaximum)
{
    KnobDoublePtr knob = AppManager::createKnob<KnobDouble>(holder, label);

    knob->setName(name);
    knob->setHintToolTip(hint);
    knob->setDefaultValue(defaultValue);
    knob->setMinimum(minimum);
    knob->setMaximum(DBL_MAX);
    knob->setDisplayMinimum(displayMinimum);
    knob->setDisplayMaximum(displayMaximum);
    knob->setIncrement(0.01);
    knob->setDecimals(4);
    placeKnob(page, group, knob);

    return knob;
}

KnobBoolPtr
makeBoolKnob(KnobHolder* holder,
             const KnobPagePtr& page,
             const KnobGroupPtr& group,
             const char* name,
             const std::string& label,
             const std::string& hint,
             bool defaultValue)
{
    KnobBoolPtr knob = AppManager::createKnob<KnobBool>(holder, label);

    knob->setName(name);
    knob->setHintToolTip(hint);
    knob->setDefaultValue(defaultValue);
    placeKnob(page, group, knob);

    return knob;
}

KnobChoicePtr
makeChoiceKnob(KnobHolder* holder,
               const KnobPagePtr& page,
               const KnobGroupPtr& group,
               const char* name,
               const std::string& label,
               const std::string& hint,
               const std::vector<ChoiceOption>& options,
               int defaultValue)
{
    KnobChoicePtr knob = AppManager::createKnob<KnobChoice>(holder, label);

    knob->setName(name);
    knob->setHintToolTip(hint);
    knob->populateChoices(options);
    knob->setDefaultValue(defaultValue);
    knob->setAnimationEnabled(false);
    placeKnob(page, group, knob);

    return knob;
}

std::vector<ChoiceOption>
maskComponentOptions()
{
    std::vector<ChoiceOption> options;
    options.push_back(ChoiceOption("none", "None", EffectInstance::tr("The mask input is ignored, even when connected.").toStdString()));
    options.push_back(ChoiceOption("luminance", "Luminance", EffectInstance::tr("The mask is the input's luminance.").toStdString()));
    options.push_back(ChoiceOption("invertedLuminance", "Inverted Luminance", EffectInstance::tr("The mask is one minus the input's luminance.").toStdString()));
    options.push_back(ChoiceOption("alpha", "Alpha", EffectInstance::tr("The mask is the input's alpha, 0 for an input without alpha.").toStdString()));
    options.push_back(ChoiceOption("invertedAlpha", "Inverted Alpha", EffectInstance::tr("The mask is one minus the input's alpha, 1 for an input without alpha.").toStdString()));

    return options;
}

// where names what raised the matte, such as "the clip points".
std::vector<ChoiceOption>
replaceOptions(const QString& where)
{
    std::vector<ChoiceOption> options;
    options.push_back(ChoiceOption("none", "None", EffectInstance::tr("No colour is added where %1 raised the matte.").arg(where).toStdString()));
    options.push_back(ChoiceOption("source", "Source", EffectInstance::tr("The Source colour is added where %1 raised the matte.").arg(where).toStdString()));
    options.push_back(ChoiceOption("hardColor", "Hard Color", EffectInstance::tr("The replace colour is added where %1 raised the matte.").arg(where).toStdString()));
    options.push_back(ChoiceOption("softColor", "Soft Color", EffectInstance::tr("The replace colour, matched to the Source's luminance, is added where %1 raised the matte.").arg(where).toStdString()));

    return options;
}

int
readChoice(const KnobChoiceWPtr& weak,
           double time,
           ViewIdx view,
           int defaultValue,
           int maxValue)
{
    KnobChoicePtr knob = weak.lock();
    const int value = knob ? knob->getValueAtTime(time, 0, view) : defaultValue;

    return ((value < 0) || (value > maxValue)) ? defaultValue : value;
}

float
readFloat(const KnobDoubleWPtr& weak,
          double time,
          ViewIdx view,
          double defaultValue)
{
    KnobDoublePtr knob = weak.lock();

    return knobValueAsFloat(knob ? knob->getValueAtTime(time, 0, view) : defaultValue);
}

// The knob's value, 0 when it is gone.
double
readDouble(const KnobDoubleWPtr& weak,
           double time,
           ViewIdx view)
{
    KnobDoublePtr knob = weak.lock();

    return knob ? knob->getValueAtTime(time, 0, view) : 0.;
}

bool
readBool(const KnobBoolWPtr& weak,
         double time,
         ViewIdx view,
         bool defaultValue)
{
    KnobBoolPtr knob = weak.lock();

    return knob ? knob->getValueAtTime(time, 0, view) : defaultValue;
}

void
readColor(const KnobColorWPtr& weak,
          double time,
          ViewIdx view,
          float out[3])
{
    KnobColorPtr knob = weak.lock();

    if (!knob) {
        return;
    }
    for (int i = 0; i < 3; ++i) {
        out[i] = knobValueAsFloat(knob->getValueAtTime(time, i, view));
    }
}

// out receives color as it is, or normalised by keyerSoftReplaceColor() for Soft Color.
void
replaceColorFor(KeyerReplaceMode mode,
                const float color[3],
                const float luma[3],
                float out[3])
{
    if (mode == eKeyerReplaceSoftColor) {
        keyerSoftReplaceColor(color, luma, out);

        return;
    }
    for (int i = 0; i < 3; ++i) {
        out[i] = color[i];
    }
}

void
setKnobEnabled(const KnobIPtr& knob,
               bool enabled)
{
    if (knob) {
        knob->setAllDimensionsEnabled(enabled);
    }
}

bool
usesReplaceColor(int mode)
{
    return (mode == (int)eKeyerReplaceHardColor) || (mode == (int)eKeyerReplaceSoftColor);
}
} // anonymous namespace

ScreenKeyer::ScreenKeyer(NodePtr node)
    : StagedImageEffect(node)
{
}

ScreenKeyer::~ScreenKeyer()
{
}

int
ScreenKeyer::reach(const ScreenKeyerSettings& settings,
                   double scale)
{
    return viewUsesScreenMatte(settings.view) ? reachOf(stepSizes(settings, scale)) : 0;
}

const NodeSpec*
ScreenKeyer::nodeSpec() const
{
    return staticNodeSpec<kScreenKeyerNodeSpec>();
}

const ImagePipelineSpec&
ScreenKeyer::imagePipelineSpec() const
{
    return staticImagePipelineSpec<kScreenKeyerPipeline, kScreenKeyerNodeSpec>();
}

std::string
ScreenKeyer::getInputHint(int inputNb) const
{
    switch (inputNb) {
    case kScreenKeyerInputSource:
        return tr("The foreground image to key.").toStdString();
    case kScreenKeyerInputScreen:
        return tr("The screen colour per pixel, such as a clean plate. When connected it replaces Screen Color.").toStdString();
    case kScreenKeyerInputInsideMask:
        return tr("Areas that are definitely foreground: the matte is raised to at least this mask, read through Inside Component.").toStdString();
    case kScreenKeyerInputOutsideMask:
        return tr("Areas that are definitely background: the matte is held at or below one minus this mask, read through Outside Component. It wins over the inside mask.").toStdString();
    case kScreenKeyerInputMask:
        return tr("Limits the key: outside the mask the output is the Source.").toStdString();
    }

    return EffectInstance::getInputHint(inputNb);
}

void
ScreenKeyer::addAcceptedComponents(int inputNb,
                                   std::list<ImageLayerDesc>* comps)
{
    if (isInputMask(inputNb)) {
        StagedImageEffect::addAcceptedComponents(inputNb, comps);

        return;
    }
    comps->push_back(ImageLayerDesc::getRGBAComponents());
    comps->push_back(ImageLayerDesc::getRGBComponents());
    if ((inputNb == kScreenKeyerInputInsideMask) || (inputNb == kScreenKeyerInputOutsideMask)) {
        comps->push_back(ImageLayerDesc::getAlphaComponents());
    }
}

void
ScreenKeyer::initializeKnobs()
{
    KnobPagePtr page = createControlsPage();
    const KnobGroupPtr top;

    std::vector<ChoiceOption> views;
    views.push_back(ChoiceOption("source", "Source", tr("The Source as it is, opaque when it has no alpha.").toStdString()));
    views.push_back(ChoiceOption("sourceAlpha", "Source Alpha", tr("The Source's alpha as the key reads it, in [0, 1], and 0 for a Source without alpha.").toStdString()));
    views.push_back(ChoiceOption("screenMatte", "Screen Matte", tr("The matte from the screen colour after the clip points and the spatial steps, before the masks.").toStdString()));
    views.push_back(ChoiceOption("insideMask", "Inside Mask", tr("The inside mask as it is read, raised by the Source's alpha when Source Alpha is Add To Inside Mask.").toStdString()));
    views.push_back(ChoiceOption("outsideMask", "Outside Mask", tr("The outside mask as it is read.").toStdString()));
    views.push_back(ChoiceOption("combinedMatte", "Combined Matte", tr("The screen matte combined with the masks and the Source's alpha.").toStdString()));
    views.push_back(ChoiceOption("status", "Status", tr("Black where the combined matte is 0, white where it is 1, grey between, so that small flaws show.").toStdString()));
    views.push_back(ChoiceOption("intermediateResult", "Intermediate Result", tr("The Source's colour, not despilled or premultiplied, with the screen matte as alpha. Key it again with Source Alpha set to Add To Inside Mask to keep this key.").toStdString()));
    views.push_back(ChoiceOption("finalResult", "Final Result", tr("The despilled foreground with the combined matte as alpha.").toStdString()));
    _view = makeChoiceKnob(this, page, top, kScreenKeyerParamView, tr("View").toStdString(),
                           tr("What the node outputs. The matte views write the matte to all four channels, so it reads as luminance. The host mask and mix apply to every view.").toStdString(), views, (int)eViewFinalResult);

    _unpremultiplyResult = makeBoolKnob(this, page, top, kScreenKeyerParamUnpremultiplyResult, tr("Unpremultiply Result").toStdString(),
                                        tr("On, the Final Result's colour is divided by its alpha, giving an unpremultiplied foreground. Off, the colour stays premultiplied by the matte. The other views are not premultiplied, so it applies to Final Result only.").toStdString(), false);

    const double black[3] = { 0., 0., 0. };
    _screenColor = makeColorKnob(this, page, top, kScreenKeyerParamScreenColor, tr("Screen Color").toStdString(),
                                 tr("The colour of the screen to key. Its largest channel is the screen's primary. A grey or black colour keys nothing. A connected Screen input replaces it.").toStdString(), black);
    _screenGain = makeDoubleKnob(this, page, top, kScreenKeyerParamScreenGain, tr("Screen Gain").toStdString(),
                                 tr("How much of the screen colour is removed to make the screen matte. Higher values key more.").toStdString(), 1., -DBL_MAX, 0., 2.);
    _screenBalance = makeDoubleKnob(this, page, top, kScreenKeyerParamScreenBalance, tr("Screen Balance").toStdString(),
                                    tr("How the two non-primary channels are mixed before they are compared with the primary: 1 takes the smaller, 0 the larger, 0.5 their average. Blue screens often key best near 0.95, green screens near 0.5.").toStdString(), 0.5, -DBL_MAX, 0., 1.);

    const double grey[3] = { 0.5, 0.5, 0.5 };
    _alphaBias = makeColorKnob(this, page, top, kScreenKeyerParamAlphaBias, tr("Alpha Bias").toStdString(),
                               tr("A colour treated as neutral when the matte is pulled: the Source and the screen are divided by it. Any grey changes nothing; pick a foreground colour that keys too transparent.").toStdString(), grey);
    _despillBias = makeColorKnob(this, page, top, kScreenKeyerParamDespillBias, tr("Despill Bias").toStdString(),
                                 tr("A colour treated as neutral when the screen colour is removed from the foreground. Any grey changes nothing; pick a skin or hair colour to keep its tone.").toStdString(), grey);
    _useAlphaBiasForDespill = makeBoolKnob(this, page, top, kScreenKeyerParamUseAlphaBiasForDespill, tr("Use Alpha Bias For Despill").toStdString(),
                                           tr("The despill uses Alpha Bias, and Despill Bias is ignored.").toStdString(), true);
    _screenPreblur = makeDoubleKnob(this, page, top, kScreenKeyerParamScreenPreblur, tr("Screen Preblur").toStdString(),
                                    tr("Blurs the Source, in pixels, before the matte is pulled from it, which calms grain and compression noise. The despilled colour is not blurred.").toStdString(), 0., 0., 0., 10.);

    KnobGroupPtr screenMatte = makeGroup(this, page, kScreenKeyerParamScreenMatteGroup, tr("Screen Matte").toStdString());
    _clipBlack = makeDoubleKnob(this, page, screenMatte, kScreenKeyerParamClipBlack, tr("Clip Black").toStdString(),
                                tr("Screen matte values at or below this become 0.").toStdString(), 0., -DBL_MAX, 0., 1.);
    _clipWhite = makeDoubleKnob(this, page, screenMatte, kScreenKeyerParamClipWhite, tr("Clip White").toStdString(),
                                tr("Screen matte values at or above this become 1.").toStdString(), 1., -DBL_MAX, 0., 1.);
    _clipRollback = makeDoubleKnob(this, page, screenMatte, kScreenKeyerParamClipRollback, tr("Clip Rollback").toStdString(),
                                   tr("Brings back, within this many pixels of the clipped edge, the detail the clip points removed.").toStdString(), 0., 0., 0., 10.);
    _screenDilate = makeDoubleKnob(this, page, screenMatte, kScreenKeyerParamScreenDilate, tr("Screen Dilate").toStdString(),
                                   tr("Grows the screen matte by this many pixels, or shrinks it for negative values.").toStdString(), 0., -DBL_MAX, -10., 10.);
    _screenSoftness = makeDoubleKnob(this, page, screenMatte, kScreenKeyerParamScreenSoftness, tr("Screen Softness").toStdString(),
                                     tr("Blurs the screen matte by this many pixels.").toStdString(), 0., 0., 0., 10.);
    _screenDespotBlack = makeDoubleKnob(this, page, screenMatte, kScreenKeyerParamScreenDespotBlack, tr("Screen Despot Black").toStdString(),
                                        tr("Removes isolated dark specks up to this many pixels across from the screen matte.").toStdString(), 0., 0., 0., 10.);
    _screenDespotWhite = makeDoubleKnob(this, page, screenMatte, kScreenKeyerParamScreenDespotWhite, tr("Screen Despot White").toStdString(),
                                        tr("Removes isolated light specks up to this many pixels across from the screen matte.").toStdString(), 0., 0., 0., 10.);
    _screenReplace = makeChoiceKnob(this, page, screenMatte, kScreenKeyerParamScreenReplace, tr("Screen Replace").toStdString(),
                                    tr("The colour filled in where the clip points raised the matte.").toStdString(), replaceOptions(tr("the clip points")), (int)eKeyerReplaceSoftColor);
    _screenReplaceColor = makeColorKnob(this, page, screenMatte, kScreenKeyerParamScreenReplaceColor, tr("Screen Replace Color").toStdString(),
                                        tr("The colour Hard Color and Soft Color fill in where the clip points raised the matte.").toStdString(), grey);

    KnobGroupPtr tuning = makeGroup(this, page, kScreenKeyerParamTuningGroup, tr("Tuning").toStdString());
    _midtonesAt = makeDoubleKnob(this, page, tuning, kScreenKeyerParamMidtonesAt, tr("Midtones At").toStdString(),
                                 tr("The Source luminance that counts as midtone. Shadows lie below it and highlights from twice it up.").toStdString(), 0.5, -DBL_MAX, 0., 1.);
    _shadowGain = makeDoubleKnob(this, page, tuning, kScreenKeyerParamShadowGain, tr("Shadow Gain").toStdString(),
                                 tr("Multiplies Screen Gain in the Source's shadows. Higher values key more there.").toStdString(), 1., -DBL_MAX, 0., 2.);
    _midtonesGain = makeDoubleKnob(this, page, tuning, kScreenKeyerParamMidtonesGain, tr("Midtones Gain").toStdString(),
                                   tr("Multiplies Screen Gain in the Source's midtones. Higher values key more there.").toStdString(), 1., -DBL_MAX, 0., 2.);
    _highlightsGain = makeDoubleKnob(this, page, tuning, kScreenKeyerParamHighlightsGain, tr("Highlights Gain").toStdString(),
                                     tr("Multiplies Screen Gain in the Source's highlights. Higher values key more there.").toStdString(), 1., -DBL_MAX, 0., 2.);

    KnobGroupPtr insideMask = makeGroup(this, page, kScreenKeyerParamInsideMaskGroup, tr("Inside Mask").toStdString());
    _insideComponent = makeChoiceKnob(this, page, insideMask, kScreenKeyerParamInsideComponent, tr("Inside Component").toStdString(),
                                      tr("What the Inside Mask input is read from. None ignores the input even when it is connected.").toStdString(), maskComponentOptions(), (int)eKeyerMaskNone);

    std::vector<ChoiceOption> alphas;
    alphas.push_back(ChoiceOption("ignore", "Ignore", tr("The Source's alpha is not used.").toStdString()));
    alphas.push_back(ChoiceOption("addToInsideMask", "Add To Inside Mask", tr("The Source's alpha raises the inside mask, so an earlier key's matte is kept. An RGB Source adds nothing.").toStdString()));
    alphas.push_back(ChoiceOption("normal", "Normal", tr("The matte and colour are multiplied by the Source's alpha. An RGB Source counts as alpha 1.").toStdString()));
    _sourceAlpha = makeChoiceKnob(this, page, insideMask, kScreenKeyerParamSourceAlpha, tr("Source Alpha").toStdString(),
                                  tr("How the Source's alpha, read in [0, 1], shapes the matte.").toStdString(), alphas, (int)eKeyerSourceAlphaIgnore);
    _insideReplace = makeChoiceKnob(this, page, insideMask, kScreenKeyerParamInsideReplace, tr("Inside Replace").toStdString(),
                                    tr("The colour filled in where the inside mask raised the matte.").toStdString(), replaceOptions(tr("the inside mask")), (int)eKeyerReplaceSoftColor);
    _insideReplaceColor = makeColorKnob(this, page, insideMask, kScreenKeyerParamInsideReplaceColor, tr("Inside Replace Color").toStdString(),
                                        tr("The colour Hard Color and Soft Color fill in where the inside mask raised the matte.").toStdString(), grey);

    _outsideComponent = makeChoiceKnob(this, page, top, kScreenKeyerParamOutsideComponent, tr("Outside Component").toStdString(),
                                       tr("What the Outside Mask input is read from. None ignores the input even when it is connected.").toStdString(), maskComponentOptions(), (int)eKeyerMaskNone);

    addStageKnobs(page);
    updateEnabledKnobs();
} // ScreenKeyer::initializeKnobs

void
ScreenKeyer::updateEnabledKnobs()
{
    KnobChoicePtr view = _view.lock();
    KnobBoolPtr useAlphaBias = _useAlphaBiasForDespill.lock();
    KnobChoicePtr screenReplace = _screenReplace.lock();
    KnobChoicePtr insideComponent = _insideComponent.lock();
    KnobChoicePtr sourceAlpha = _sourceAlpha.lock();
    KnobChoicePtr insideReplace = _insideReplace.lock();

    // Only Final Result's colour is premultiplied by a matte; the other views have nothing to divide.
    setKnobEnabled(_unpremultiplyResult.lock(), !view || (view->getValue() == (int)eViewFinalResult));
    setKnobEnabled(_despillBias.lock(), !(useAlphaBias && useAlphaBias->getValue()));
    setKnobEnabled(_screenReplaceColor.lock(), usesReplaceColor(screenReplace ? screenReplace->getValue() : (int)eKeyerReplaceSoftColor));
    const bool inside = (insideComponent && (insideComponent->getValue() != (int)eKeyerMaskNone)) || (sourceAlpha && (sourceAlpha->getValue() == (int)eKeyerSourceAlphaAddToInside));
    setKnobEnabled(insideReplace, inside);
    setKnobEnabled(_insideReplaceColor.lock(), inside && usesReplaceColor(insideReplace ? insideReplace->getValue() : (int)eKeyerReplaceSoftColor));
}

bool
ScreenKeyer::knobChanged(KnobI* k,
                         ValueChangedReasonEnum /*reason*/,
                         ViewSpec /*view*/,
                         double /*time*/,
                         bool /*originatedFromMainThread*/)
{
    if (!k) {
        return false;
    }
    const KnobIPtr controlling[] = { _view.lock(), _useAlphaBiasForDespill.lock(), _screenReplace.lock(), _insideComponent.lock(), _sourceAlpha.lock(), _insideReplace.lock() };
    for (const KnobIPtr& knob : controlling) {
        if (knob && (k == knob.get())) {
            updateEnabledKnobs();

            return true;
        }
    }

    return false;
}

void
ScreenKeyer::onKnobsLoaded()
{
    updateEnabledKnobs();
}

StatusEnum
ScreenKeyer::getPreferredMetadataAt(double /*time*/,
                                    ViewIdx /*view*/,
                                    NodeMetadata& metadata)
{
    metadata.setNComps(-1, 4);

    return eStatusOK;
}

StatusEnum
ScreenKeyer::getRegionOfDefinition(U64 /*hash*/,
                                   double time,
                                   const RenderScale& scale,
                                   ViewIdx view,
                                   RectD* rod)
{
    // The union of the non-optional inputs, which is the source alone.
    EffectInstancePtr input = getInput(kScreenKeyerInputSource);

    if (!input) {
        return eStatusReplyDefault;
    }
    const RenderScale inputScale = input->supportsRenderScale() ? scale : RenderScale::identity;
    bool isProjectFormat = false;

    return (input->getRegionOfDefinition_public(input->getRenderHash(), time, inputScale, view, rod, &isProjectFormat) == eStatusFailed) ? eStatusFailed : eStatusOK;
}

void
ScreenKeyer::getRegionsOfInterest(double time,
                                  const RenderScale& scale,
                                  const RectD& outputRoD,
                                  const RectD& renderWindow,
                                  ViewIdx view,
                                  RoIMap* ret)
{
    StagedImageEffect::getRegionsOfInterest(time, scale, outputRoD, renderWindow, view, ret);

    ScreenKeyerSettings settings;
    readSettings(time, view, &settings);
    const int r = reach(settings, scale.toOfxPointD().x);
    if (r <= 0) {
        return;
    }
    const NodeMetadataConstPtr metadata = getRenderMetadata(time, view);
    const double par = metadata ? metadata->getPixelAspectRatio(-1) : 1.;
    RectI pixels = PassExec::toPixelEnclosing(renderWindow, scale, par);
    pixels.x1 -= r;
    pixels.y1 -= r;
    pixels.x2 += r;
    pixels.y2 += r;
    const RectD grown = PassExec::toCanonical(pixels, scale, par);
    // The masks are read at the window only: they shape the matte after the spatial steps.
    const int inputs[] = { kScreenKeyerInputSource, kScreenKeyerInputScreen };
    for (int inputNb : inputs) {
        EffectInstancePtr input = getInput(inputNb);
        if (input) {
            (*ret)[input] = grown;
        }
    }
}

bool
ScreenKeyer::isOpIdentity(double /*time*/,
                          const RenderScale& /*scale*/,
                          const RectI& /*roi*/,
                          ViewIdx /*view*/)
{
    return false;
}

bool
ScreenKeyer::resolveInputLayer(int inputNb,
                               double time,
                               ViewIdx view,
                               ImageLayerDesc* layer) const
{
    if (!getInput(inputNb)) {
        return false;
    }
    // Resolving only reads the node's selectors and its inputs' layers.
    ScreenKeyer* self = const_cast<ScreenKeyer*>(this);

    return self->resolveInputPlaneForRender(inputNb, time, view, layer, NULL);
}

bool
ScreenKeyer::sourceHasAlpha(double time,
                            ViewIdx view) const
{
    ImageLayerDesc layer;

    if (!resolveInputLayer(kScreenKeyerInputSource, time, view, &layer)) {
        return false;
    }
    const int nComps = layer.getNumComponents();

    return (nComps >= 4) || (nComps == 1);
}

void
ScreenKeyer::readSettings(double time,
                          ViewIdx view,
                          ScreenKeyerSettings* s) const
{
    s->view = (ViewEnum)readChoice(_view, time, view, (int)eViewFinalResult, (int)eViewFinalResult);
    s->unpremultiplyResult = readBool(_unpremultiplyResult, time, view, false);
    readColor(_screenColor, time, view, s->screenColor);
    s->screenGain = readFloat(_screenGain, time, view, 1.);
    s->screenBalance = readFloat(_screenBalance, time, view, 0.5);

    float alphaBias[3] = { 0.5f, 0.5f, 0.5f };
    float despillBias[3] = { 0.5f, 0.5f, 0.5f };
    readColor(_alphaBias, time, view, alphaBias);
    readColor(_despillBias, time, view, despillBias);
    s->despillUsesAlphaBias = readBool(_useAlphaBiasForDespill, time, view, true);
    screenKeyerBiasScale(alphaBias, s->alphaScale);
    screenKeyerBiasScale(s->despillUsesAlphaBias ? alphaBias : despillBias, s->despillScale);

    s->clipBlack = readFloat(_clipBlack, time, view, 0.);
    s->clipWhite = readFloat(_clipWhite, time, view, 1.);
    s->screenReplace = (KeyerReplaceMode)readChoice(_screenReplace, time, view, (int)eKeyerReplaceSoftColor, (int)eKeyerReplaceSoftColor);
    s->midtonesAt = readFloat(_midtonesAt, time, view, 0.5);
    s->shadowGain = readFloat(_shadowGain, time, view, 1.);
    s->midtonesGain = readFloat(_midtonesGain, time, view, 1.);
    s->highlightsGain = readFloat(_highlightsGain, time, view, 1.);
    s->insideComponent = (KeyerMaskComponent)readChoice(_insideComponent, time, view, (int)eKeyerMaskNone, (int)eKeyerMaskInvertedAlpha);
    s->sourceAlpha = (KeyerSourceAlphaMode)readChoice(_sourceAlpha, time, view, (int)eKeyerSourceAlphaIgnore, (int)eKeyerSourceAlphaNormal);
    s->insideReplace = (KeyerReplaceMode)readChoice(_insideReplace, time, view, (int)eKeyerReplaceSoftColor, (int)eKeyerReplaceSoftColor);
    s->outsideComponent = (KeyerMaskComponent)readChoice(_outsideComponent, time, view, (int)eKeyerMaskNone, (int)eKeyerMaskInvertedAlpha);
    s->sourceHasAlpha = sourceHasAlpha(time, view);
    s->screenPreblur = readDouble(_screenPreblur, time, view);
    s->clipRollback = readDouble(_clipRollback, time, view);
    s->screenDilate = readDouble(_screenDilate, time, view);
    s->screenSoftness = readDouble(_screenSoftness, time, view);
    s->screenDespotBlack = readDouble(_screenDespotBlack, time, view);
    s->screenDespotWhite = readDouble(_screenDespotWhite, time, view);

    double luma[3];
    const double* fallback = ColorMath::acesCgLumaWeights();
    for (int i = 0; i < 3; ++i) {
        luma[i] = fallback[i];
    }
    AppInstancePtr app = getApp();
    ProjectPtr project = app ? app->getProject() : ProjectPtr();
    ProjectColorManagementPtr cm = project ? project->getColorManagement() : ProjectColorManagementPtr();
    if (cm) {
        cm->getWorkingLuma(luma);
    }
    for (int i = 0; i < 3; ++i) {
        s->luma[i] = (float)luma[i];
    }

    float screenReplaceColor[3] = { 0.5f, 0.5f, 0.5f };
    float insideReplaceColor[3] = { 0.5f, 0.5f, 0.5f };
    readColor(_screenReplaceColor, time, view, screenReplaceColor);
    readColor(_insideReplaceColor, time, view, insideReplaceColor);
    replaceColorFor(s->screenReplace, screenReplaceColor, s->luma, s->screenReplaceColor);
    replaceColorFor(s->insideReplace, insideReplaceColor, s->luma, s->insideReplaceColor);
} // ScreenKeyer::readSettings

bool
ScreenKeyer::computeSpatialMatte(const RenderActionArgs& args,
                                 const ScreenKeyerSettings& settings,
                                 int r,
                                 RectI* bufferOut,
                                 std::vector<float>* matteOut,
                                 StatusEnum* status)
{
    *status = eStatusOK;
    const StepSizes sizes = stepSizes(settings, args.mappedScale.toOfxPointD().x);
    const RectI& window = args.roi;
    const RectI buffer(window.x1 - r, window.y1 - r, window.x2 + r, window.y2 + r);
    const int width = buffer.width();
    const int height = buffer.height();
    const std::size_t count = (std::size_t)width * height;
    *bufferOut = buffer;

    // Fetched and locked on the calling thread; the band threads only read through them.
    const auto fetch = [&](int inputNb, bool mapToClipPrefs, ImagePtr* image) -> bool {
        ImageLayerDesc layer;
        if (resolveInputLayer(inputNb, args.time, args.view, &layer)) {
            RectI roi;
            *image = getImage(inputNb, args.time, args.mappedScale, args.view, NULL, &layer, mapToClipPrefs, false /*dontUpscale*/, eStorageModeRAM, NULL, &roi);
        }

        return isFloatImage(*image);
    };
    ImagePtr source;
    ImagePtr screen;
    if (!fetch(kScreenKeyerInputSource, true, &source) || !fetch(kScreenKeyerInputScreen, false, &screen)) {
        *status = eStatusFailed;

        return false;
    }
    LockedImage sourceLocked;
    LockedImage screenLocked;
    lockImage(source, &sourceLocked);
    lockImage(screen, &screenLocked);
    const bool hasScreen = bool(getInput(kScreenKeyerInputScreen));

    // The matte is pulled at the Source pixel nearest each buffer pixel, so that past the
    // Source's region the steps see its edge rather than a black, and so opaque, frame. The
    // region, not the fetched image's bounds, is the clamp, which keeps it the same for every
    // render window.
    RectI region;
    RectD rod;
    if (getRegionOfDefinition(getRenderHash(), args.time, args.mappedScale, args.view, &rod) == eStatusOK) {
        const NodeMetadataConstPtr metadata = getRenderMetadata(args.time, args.view);
        const double par = metadata ? metadata->getPixelAspectRatio(-1) : 1.;
        region = PassExec::toPixelEnclosing(rod, args.mappedScale, par).intersect(sourceLocked.bounds);
    }

    RenderCancellation cancel(this);
    Chunks chunks(appPTR->getNCPUsAvailableForEffect(), cancel);

    // Only the matte is pulled from the blurred colour; the despill reads the unblurred Source.
    const BlurKernels::LineFilter preblur = BlurKernels::LineFilter::firGaussian(sizes.preblurSigma, 0, EdgeMode::Black);
    const bool preblurs = (BlurKernels::LineFilter::firGaussianRadius(sizes.preblurSigma) > 0);
    std::vector<float> key(preblurs ? count * 3 : 0);
    float* const keyPlane[3] = { preblurs ? &key[0] : NULL, preblurs ? &key[count] : NULL, preblurs ? &key[2 * count] : NULL };
    if (preblurs) {
        const bool read = chunks.run(height, kRowsPerBand, [&](int y0, int y1) {
            std::vector<float> row((std::size_t)width * 4);
            std::vector<float> span;
            for (int j = y0; j < y1; ++j) {
                readClampedRow(sourceLocked, region, buffer.x1, buffer.y1 + j, width, span, &row[0]);
                const std::size_t line = (std::size_t)j * width;
                for (int i = 0; i < width; ++i) {
                    for (int c = 0; c < 3; ++c) {
                        keyPlane[c][line + i] = row[(std::size_t)i * 4 + c];
                    }
                }
            }
        });
        if (!read || !blurPlanes(chunks, preblur, std::vector<float*>(keyPlane, keyPlane + 3), width, height)) {
            return false;
        }
    }

    // Matte and clip. Rollback also needs the unclipped matte held to [0, 1], and which side of
    // the clip points each pixel fell on: 0 at or below Clip Black, 1 at or above Clip White,
    // 0.5 between.
    const bool rollsBack = (splitReach(sizes.rollbackWhole, sizes.rollbackFraction) > 0);
    std::vector<float>& matte = *matteOut;
    matte.assign(count, 0.f);
    std::vector<float> held(rollsBack ? count : 0);
    std::vector<float> side(rollsBack ? count : 0);
    bool ok = chunks.run(height, kRowsPerBand, [&](int y0, int y1) {
        std::vector<float> row(preblurs ? 0 : (std::size_t)width * 4);
        std::vector<float> screenRow(hasScreen ? (std::size_t)width * 4 : 0);
        std::vector<float> span;
        for (int j = y0; j < y1; ++j) {
            const int y = buffer.y1 + j;
            const std::size_t line = (std::size_t)j * width;
            if (!preblurs) {
                readClampedRow(sourceLocked, region, buffer.x1, y, width, span, &row[0]);
            }
            if (hasScreen) {
                readClampedRow(screenLocked, region, buffer.x1, y, width, span, &screenRow[0]);
            }
            for (int i = 0; i < width; ++i) {
                const std::size_t k = line + i;
                float blurred[3];
                const float* fg = blurred;
                if (preblurs) {
                    for (int c = 0; c < 3; ++c) {
                        blurred[c] = keyPlane[c][k];
                    }
                } else {
                    fg = &row[(std::size_t)i * 4];
                }
                const float* screenPix = hasScreen ? &screenRow[(std::size_t)i * 4] : settings.screenColor;
                const float amount = screenKeyerScreenAmountFloat(fg, screenPix, settings.alphaScale, settings.screenBalance);
                const float tonal = screenKeyerTonalGainFloat(fg, settings.luma, settings.midtonesAt, settings.shadowGain, settings.midtonesGain, settings.highlightsGain);
                const float m = screenKeyerMatteFloat(amount, settings.screenGain * tonal);
                matte[k] = keyerClipMatte(m, settings.clipBlack, settings.clipWhite);
                if (rollsBack) {
                    held[k] = clampUnit(m);
                    side[k] = (m <= settings.clipBlack) ? 0.f : ((m >= settings.clipWhite) ? 1.f : 0.5f);
                }
            }
        }
    });
    if (!ok) {
        return false;
    }
    key.clear();
    key.shrink_to_fit();

    // Rollback: a pixel within the radius of a pixel on another side of the clip points is near
    // the clipped edge, and takes back its unclipped value. The fraction of the radius blends
    // towards the band one pixel wider.
    if (rollsBack) {
        std::vector<float> lowest(side);
        std::vector<float>& highest = side;
        std::vector<float> weight(count);
        if (!extremumPlane(chunks, &highest[0], width, height, sizes.rollbackWhole, true) || !extremumPlane(chunks, &lowest[0], width, height, sizes.rollbackWhole, false) || !chunks.eachPixel(width, height, [&](std::size_t k) {
                weight[k] = (highest[k] > lowest[k]) ? 1.f : 0.f;
            })) {
            return false;
        }
        if (sizes.rollbackFraction > 0.f) {
            if (!extremumPlane(chunks, &highest[0], width, height, 1, true) || !extremumPlane(chunks, &lowest[0], width, height, 1, false)) {
                return false;
            }
        }
        const float fraction = sizes.rollbackFraction;
        ok = chunks.eachPixel(width, height, [&](std::size_t k) {
            float w = weight[k];
            if (fraction > 0.f) {
                const float wider = (highest[k] > lowest[k]) ? 1.f : 0.f;
                w += (wider - w) * fraction;
            }
            matte[k] += (held[k] - matte[k]) * w;
        });
        if (!ok) {
            return false;
        }
    }

    // Despot: the median over the radius, taken only where it raises the matte for black specks
    // and only where it lowers it for white ones, so each removes one kind of speck.
    std::vector<float> scratch;
    const int despotRadius[2] = { sizes.despotBlackRadius, sizes.despotWhiteRadius };
    for (int pass = 0; pass < 2; ++pass) {
        if (despotRadius[pass] <= 0) {
            continue;
        }
        scratch.resize(count);
        const bool raises = (pass == 0);
        if (!medianPlane(chunks, &matte[0], &scratch[0], width, height, despotRadius[pass]) || !chunks.eachPixel(width, height, [&](std::size_t k) {
                matte[k] = raises ? std::max(matte[k], scratch[k]) : std::min(matte[k], scratch[k]);
            })) {
            return false;
        }
    }

    // Dilate: a maximum (grow) or minimum (shrink) over a square of the whole radius, blended by
    // the fraction towards one pixel more, so that a hard edge moves by the dilate in sub-pixel
    // steps.
    if (splitReach(sizes.dilateWhole, sizes.dilateFraction) > 0) {
        if (!extremumPlane(chunks, &matte[0], width, height, sizes.dilateWhole, sizes.dilateGrows)) {
            return false;
        }
        if (sizes.dilateFraction > 0.f) {
            scratch.assign(matte.begin(), matte.end());
            const float fraction = sizes.dilateFraction;
            if (!extremumPlane(chunks, &scratch[0], width, height, 1, sizes.dilateGrows) || !chunks.eachPixel(width, height, [&](std::size_t k) {
                    matte[k] += (scratch[k] - matte[k]) * fraction;
                })) {
                return false;
            }
        }
    }

    const BlurKernels::LineFilter softness = BlurKernels::LineFilter::firGaussian(sizes.softnessSigma, 0, EdgeMode::Black);
    if ((BlurKernels::LineFilter::firGaussianRadius(sizes.softnessSigma) > 0) && !blurPlanes(chunks, softness, std::vector<float*>(1, &matte[0]), width, height)) {
        return false;
    }

    return true;
} // ScreenKeyer::computeSpatialMatte

StatusEnum
ScreenKeyer::renderOp(const RenderActionArgs& args,
                      const StagePlan& plan)
{
    ScreenKeyerSettings settings;
    readSettings(args.time, args.view, &settings);
    const int r = reach(settings, args.mappedScale.toOfxPointD().x);
    RectI buffer;
    std::vector<float> spatial;
    if (r > 0) {
        StatusEnum status = eStatusOK;
        if (!computeSpatialMatte(args, settings, r, &buffer, &spatial, &status)) {
            return status;
        }
    }

    // The further inputs are fetched before runStagesCpu() fetches the rest, and locked here, on
    // the calling thread; the band threads only read through them.
    const auto fetch = [&](int inputNb, ImagePtr* image) -> bool {
        ImageLayerDesc layer;
        if (resolveInputLayer(inputNb, args.time, args.view, &layer)) {
            RectI roi;
            *image = getImage(inputNb, args.time, args.mappedScale, args.view, NULL, &layer, false /*mapToClipPrefs*/, false /*dontUpscale*/, eStorageModeRAM, NULL, &roi);
        }

        return isFloatImage(*image);
    };
    ImagePtr screen;
    ImagePtr inside;
    ImagePtr outside;
    if (!fetch(kScreenKeyerInputScreen, &screen)) {
        return eStatusFailed;
    }
    if ((settings.insideComponent != eKeyerMaskNone) && !fetch(kScreenKeyerInputInsideMask, &inside)) {
        return eStatusFailed;
    }
    if ((settings.outsideComponent != eKeyerMaskNone) && !fetch(kScreenKeyerInputOutsideMask, &outside)) {
        return eStatusFailed;
    }
    LockedImage screenLocked;
    LockedImage insideLocked;
    LockedImage outsideLocked;
    lockImage(screen, &screenLocked);
    lockImage(inside, &insideLocked);
    lockImage(outside, &outsideLocked);
    const bool hasScreen = bool(getInput(kScreenKeyerInputScreen));

    const auto row = [&](const RowIO& io) {
        const int nComps = io.nComps;

        // getPreferredMetadataAt() makes the output RGBA; another plane passes through.
        if (nComps != 4) {
            std::copy(io.src[0], io.src[0] + (std::size_t)io.width * nComps, io.dst);

            return;
        }
        const std::size_t n = (std::size_t)io.width * 4;
        std::vector<float> screenRow(hasScreen ? n : 0);
        std::vector<float> insideRow(inside ? n : 0);
        std::vector<float> outsideRow(outside ? n : 0);
        if (hasScreen) {
            readRgbaRow(screenLocked, io.x0, io.y, io.width, &screenRow[0]);
        }
        if (inside) {
            readRgbaRow(insideLocked, io.x0, io.y, io.width, &insideRow[0]);
        }
        if (outside) {
            readRgbaRow(outsideLocked, io.x0, io.y, io.width, &outsideRow[0]);
        }
        const int j = io.y - buffer.y1;
        const bool spatialRow = !spatial.empty() && (j >= 0) && (j < buffer.height());
        for (int i = 0; i < io.width; ++i) {
            const std::size_t p = (std::size_t)i * 4;
            const float* fg = io.src[0] + p;
            const float* screenPix = hasScreen ? &screenRow[p] : settings.screenColor;
            float insideMask = 0.f;
            float outsideMask = 0.f;
            if (inside) {
                const float* m = &insideRow[p];
                insideMask = clampUnit(keyerMaskValue(settings.insideComponent, m[0], m[1], m[2], m[3], settings.luma));
            }
            if (outside) {
                const float* m = &outsideRow[p];
                outsideMask = clampUnit(keyerMaskValue(settings.outsideComponent, m[0], m[1], m[2], m[3], settings.luma));
            }
            const int x = io.x0 + i;
            const float* spatialMatte = (spatialRow && (x >= buffer.x1) && (x < buffer.x2)) ? &spatial[(std::size_t)j * buffer.width() + (x - buffer.x1)] : NULL;
            viewPixel(settings, fg, screenPix, spatialMatte, insideMask, outsideMask, io.dst + p);
        }
    };

    return runStagesCpu(*this, plan, args, StageRowFn(row));
} // ScreenKeyer::renderOp

#ifdef NATRON_HAVE_GPU
namespace {
// Mirrors ScreenKeyerParams in Engine/Gpu/Kernels/screenkeyer.slang.
struct ScreenKeyerGpuParams {
    int32_t originX;
    int32_t originY;
    uint32_t width;
    uint32_t height;
    int32_t bufX1;
    int32_t bufY1;
    uint32_t bufWidth;
    uint32_t flags;
    uint32_t sourceOffset;
    uint32_t sourceStride;
    int32_t sourceX1;
    int32_t sourceY1;
    int32_t sourceX2;
    int32_t sourceY2;
    uint32_t screenOffset;
    uint32_t screenStride;
    int32_t screenX1;
    int32_t screenY1;
    int32_t screenX2;
    int32_t screenY2;
    uint32_t insideOffset;
    uint32_t insideStride;
    int32_t insideX1;
    int32_t insideY1;
    int32_t insideX2;
    int32_t insideY2;
    uint32_t outsideOffset;
    uint32_t outsideStride;
    int32_t outsideX1;
    int32_t outsideY1;
    int32_t outsideX2;
    int32_t outsideY2;
};
static_assert(sizeof(ScreenKeyerGpuParams) == 128, "ScreenKeyerGpuParams must match ScreenKeyerParams");
static_assert(offsetof(ScreenKeyerGpuParams, flags) == 28, "ScreenKeyerGpuParams must match ScreenKeyerParams");
static_assert(offsetof(ScreenKeyerGpuParams, sourceOffset) == 32, "ScreenKeyerGpuParams must match ScreenKeyerParams");
static_assert(offsetof(ScreenKeyerGpuParams, screenOffset) == 56, "ScreenKeyerGpuParams must match ScreenKeyerParams");
static_assert(offsetof(ScreenKeyerGpuParams, insideOffset) == 80, "ScreenKeyerGpuParams must match ScreenKeyerParams");
static_assert(offsetof(ScreenKeyerGpuParams, outsideOffset) == 104, "ScreenKeyerGpuParams must match ScreenKeyerParams");

// Mirrors SkSettings in Engine/Gpu/Kernels/screenkeyer.slang, which the kernel reads from a
// storage buffer: the settings do not fit in the push constants beside the views.
struct ScreenKeyerGpuSettings {
    float screenColor[3];
    float screenGain;
    float screenBalance;
    float alphaScale[3];
    float despillScale[3];
    float clipBlack;
    float clipWhite;
    float screenReplaceColor[3];
    float midtonesAt;
    float shadowGain;
    float midtonesGain;
    float highlightsGain;
    float insideReplaceColor[3];
    float luma[3];
    float rollbackFraction;
    float dilateFraction;
    uint32_t view;
    uint32_t screenReplace;
    uint32_t insideComponent;
    uint32_t sourceAlpha;
    uint32_t insideReplace;
    uint32_t outsideComponent;
    int32_t regionX1;
    int32_t regionY1;
    int32_t regionX2;
    int32_t regionY2;
};
static_assert(sizeof(ScreenKeyerGpuSettings) == 152, "ScreenKeyerGpuSettings must match SkSettings");
static_assert(offsetof(ScreenKeyerGpuSettings, clipBlack) == 44, "ScreenKeyerGpuSettings must match SkSettings");
static_assert(offsetof(ScreenKeyerGpuSettings, luma) == 92, "ScreenKeyerGpuSettings must match SkSettings");
static_assert(offsetof(ScreenKeyerGpuSettings, view) == 112, "ScreenKeyerGpuSettings must match SkSettings");
static_assert(offsetof(ScreenKeyerGpuSettings, regionX1) == 136, "ScreenKeyerGpuSettings must match SkSettings");

// Mirrors MedianParams in Engine/Gpu/Kernels/median.slang.
struct ScreenKeyerMedianGpuParams {
    int32_t srcX1;
    int32_t srcY1;
    int32_t srcX2;
    int32_t srcY2;
    uint32_t srcOffset;
    uint32_t srcStride;
    int32_t domX1;
    int32_t domY1;
    int32_t domX2;
    int32_t domY2;
    int32_t outX1;
    int32_t outY1;
    int32_t outX2;
    int32_t outY2;
    uint32_t dstOffset;
    uint32_t dstStride;
    uint32_t channels;
    int32_t radius;
    float threshold;
    uint32_t padding0;
};
static_assert(sizeof(ScreenKeyerMedianGpuParams) == 80, "ScreenKeyerMedianGpuParams must match MedianParams");
static_assert(offsetof(ScreenKeyerMedianGpuParams, domX1) == 24, "ScreenKeyerMedianGpuParams must match MedianParams");
static_assert(offsetof(ScreenKeyerMedianGpuParams, outX1) == 40, "ScreenKeyerMedianGpuParams must match MedianParams");
static_assert(offsetof(ScreenKeyerMedianGpuParams, channels) == 64, "ScreenKeyerMedianGpuParams must match MedianParams");

// The largest radius median_direct takes; median_tiled takes the rest.
constexpr int kMedianGpuDirectMaxRadius = 2;

constexpr uint32_t kGpuFlagPreblurs = 1u;
constexpr uint32_t kGpuFlagRollsBack = 2u;
constexpr uint32_t kGpuFlagSpatial = 4u;
constexpr uint32_t kGpuFlagRaises = 8u;
constexpr uint32_t kGpuFlagFraction = 16u;
constexpr uint32_t kGpuFlagHasScreen = 32u;
constexpr uint32_t kGpuFlagHasInside = 64u;
constexpr uint32_t kGpuFlagHasOutside = 128u;
constexpr uint32_t kGpuFlagUnpremultiply = 256u;
constexpr uint32_t kGpuFlagDespillUsesAlphaBias = 512u;
constexpr uint32_t kGpuFlagSourceHasAlpha = 1024u;
constexpr uint32_t kGpuSourceCompsShift = 16u;
constexpr uint32_t kGpuScreenCompsShift = 20u;
constexpr uint32_t kGpuInsideCompsShift = 24u;
constexpr uint32_t kGpuOutsideCompsShift = 28u;

// The bindings of every screenkeyer entry, in the kernel's declaration order.
enum ScreenKeyerGpuBinding {
    eBindingSettings = 0,
    eBindingSource,
    eBindingScreen,
    eBindingInside,
    eBindingOutside,
    eBindingKey,
    eBindingMatteIn,
    eBindingMatteOut,
    eBindingHeld,
    eBindingPlaneA,
    eBindingPlaneB,
    eBindingPlaneC,
    eBindingPlaneD,
    eBindingResult,
    eBindingCount
};

bool
hasGpuPixels(const GpuImageView& v)
{
    return v.buffer && !PassExec::isEmptyRect(v.bounds);
}

// A view as the kernel reads it: its first pixel's float index, row stride, rect and component
// count. A view without pixels packs as empty, which the kernel reads as zero. False when the view
// does not fit the kernel's 32-bit indices.
bool
packGpuView(const GpuImageView& v,
            uint32_t* offset,
            uint32_t* stride,
            int32_t* x1,
            int32_t* y1,
            int32_t* x2,
            int32_t* y2,
            uint32_t* comps)
{
    *offset = 0;
    *stride = 0;
    *x1 = *y1 = *x2 = *y2 = 0;
    *comps = 0;
    if (!hasGpuPixels(v)) {
        return true;
    }
    const uint64_t base = v.byteOffset / sizeof(float);
    if ((v.nComps < 1) || (v.nComps > 4) || (base + (uint64_t)v.bounds.height() * (uint64_t)v.rowStrideFloats > UINT32_MAX)) {
        return false;
    }
    *offset = (uint32_t)base;
    *stride = (uint32_t)v.rowStrideFloats;
    *x1 = v.bounds.x1;
    *y1 = v.bounds.y1;
    *x2 = v.bounds.x2;
    *y2 = v.bounds.y2;
    *comps = (uint32_t)v.nComps;

    return true;
}

// Whether the GPU primitives take every spatial step at sizes.
bool
gpuTakesSteps(const StepSizes& sizes)
{
    return (BlurKernels::LineFilter::firGaussianRadius(sizes.preblurSigma) <= (int)gpu::kGpuBlurMaxRadius)
        && (BlurKernels::LineFilter::firGaussianRadius(sizes.softnessSigma) <= (int)gpu::kGpuBlurMaxRadius)
        && (sizes.rollbackWhole <= (int)gpu::kGpuMorphMaxRadius)
        && (sizes.dilateWhole <= (int)gpu::kGpuMorphMaxRadius)
        && (sizes.despotBlackRadius <= Median::kMedianGpuMaxRadius)
        && (sizes.despotWhiteRadius <= Median::kMedianGpuMaxRadius);
}
} // anonymous namespace
#endif // NATRON_HAVE_GPU

bool
ScreenKeyer::canRenderOpOnGpu(const GpuQuery& query) const
{
#ifdef NATRON_HAVE_GPU
    if ((query.bitDepth != eImageBitDepthFloat) || (query.nComps != 4) || !canRunStagesGpu(resolveGpuPlan(query), query)) {
        return false;
    }
    const int further[] = { kScreenKeyerInputScreen, kScreenKeyerInputInsideMask, kScreenKeyerInputOutsideMask };
    for (int inputNb : further) {
        ImageLayerDesc layer;
        if (resolveInputLayer(inputNb, query.time, query.view, &layer) && ((layer.getNumComponents() < 1) || (layer.getNumComponents() > 4))) {
            return false;
        }
    }
    ScreenKeyerSettings settings;
    readSettings(query.time, query.view, &settings);
    const double scale = query.mappedScale.toOfxPointD().x;

    // The blur, morphology and median kernels have bounded windows; wider steps render on the CPU.
    return (reach(settings, scale) <= 0) || gpuTakesSteps(stepSizes(settings, scale));
#else
    Q_UNUSED(query);

    return false;
#endif
}

bool
ScreenKeyer::getOpGpuInputLayer(int inputNb,
                                const ImageLayerDesc& plane,
                                double time,
                                ViewIdx view,
                                ImageLayerDesc* layer) const
{
    if ((inputNb != kScreenKeyerInputScreen) && (inputNb != kScreenKeyerInputInsideMask) && (inputNb != kScreenKeyerInputOutsideMask)) {
        stageGpuInputLayer(*this, inputNb, plane, time, view, layer);

        return true;
    }
    // renderOp() reads these in the layer they resolve to, whatever plane it renders.
    *layer = plane;
    ImageLayerDesc resolved;
    if (resolveInputLayer(inputNb, time, view, &resolved) && (resolved.getNumComponents() > 0)) {
        *layer = resolved;
    }

    return true;
}

RectI
ScreenKeyer::getOpGpuInputRoI(int inputNb,
                              double time,
                              ViewIdx view,
                              const RectI& outputRect,
                              const RenderScale& scale) const
{
    if ((inputNb != kScreenKeyerInputSource) && (inputNb != kScreenKeyerInputScreen)) {
        return outputRect;
    }
    ScreenKeyerSettings settings;
    readSettings(time, view, &settings);
    const int r = reach(settings, scale.toOfxPointD().x);

    return RectI(outputRect.x1 - r, outputRect.y1 - r, outputRect.x2 + r, outputRect.y2 + r);
}

StatusEnum
ScreenKeyer::renderOpGpu(const GpuRenderArgs& args)
{
#ifdef NATRON_HAVE_GPU
    using namespace PassExec;

    const GpuQuery& query = args.query;
    const RectI& rect = args.outputRect;
    if (!canRenderOpOnGpu(query) || isEmptyRect(rect) || !isUsableGpuView(args.output, 4) || !args.output.bounds.contains(rect)) {
        return eStatusFailed;
    }
    const StagePlan plan = resolveGpuPlan(query);

    ScreenKeyerSettings settings;
    readSettings(query.time, query.view, &settings);
    const double scale = query.mappedScale.toOfxPointD().x;
    const StepSizes sizes = stepSizes(settings, scale);
    const int r = reach(settings, scale);
    const RectI buffer(rect.x1 - r, rect.y1 - r, rect.x2 + r, rect.y2 + r);

    GpuRenderArgs cropped = args;
    const int sourceInput = plan.sourceInput;
    if ((sourceInput >= 0) && (sourceInput < (int)cropped.inputs.size())) {
        // Cropped to the Source's region of definition, outside which renderOp() reads zero.
        if (!stageGpuInputView(*this, args, sourceInput, &cropped.inputs[sourceInput])) {
            return eStatusFailed;
        }
    }

    // As renderOp() fetches them: the Source, the Screen whenever it resolves, a mask only when its
    // component reads it. A connected Screen without pixels is a black screen, while a mask without
    // an image reads 0 whatever its component.
    const auto stage = [&](int inputNb, GpuImageView* view) -> bool {
        ImageLayerDesc layer;

        return !resolveInputLayer(inputNb, query.time, query.view, &layer) || stageGpuInputView(*this, args, inputNb, view);
    };
    GpuImageView source;
    GpuImageView screen;
    GpuImageView inside;
    GpuImageView outside;
    if (!stage(kScreenKeyerInputSource, &source) || !stage(kScreenKeyerInputScreen, &screen)) {
        return eStatusFailed;
    }
    if ((settings.insideComponent != eKeyerMaskNone) && !stage(kScreenKeyerInputInsideMask, &inside)) {
        return eStatusFailed;
    }
    if ((settings.outsideComponent != eKeyerMaskNone) && !stage(kScreenKeyerInputOutsideMask, &outside)) {
        return eStatusFailed;
    }

    ScreenKeyerGpuParams params = ScreenKeyerGpuParams();
    uint32_t sourceComps = 0;
    uint32_t screenComps = 0;
    uint32_t insideComps = 0;
    uint32_t outsideComps = 0;
    if (!packGpuView(source, &params.sourceOffset, &params.sourceStride, &params.sourceX1, &params.sourceY1, &params.sourceX2, &params.sourceY2, &sourceComps)
        || !packGpuView(screen, &params.screenOffset, &params.screenStride, &params.screenX1, &params.screenY1, &params.screenX2, &params.screenY2, &screenComps)
        || !packGpuView(inside, &params.insideOffset, &params.insideStride, &params.insideX1, &params.insideY1, &params.insideX2, &params.insideY2, &insideComps)
        || !packGpuView(outside, &params.outsideOffset, &params.outsideStride, &params.outsideX1, &params.outsideY1, &params.outsideX2, &params.outsideY2, &outsideComps)) {
        return eStatusFailed;
    }
    params.bufX1 = buffer.x1;
    params.bufY1 = buffer.y1;
    params.bufWidth = (uint32_t)buffer.width();
    params.flags = (getInput(kScreenKeyerInputScreen) ? kGpuFlagHasScreen : 0u) | (hasGpuPixels(inside) ? kGpuFlagHasInside : 0u) | (hasGpuPixels(outside) ? kGpuFlagHasOutside : 0u)
        | (settings.unpremultiplyResult ? kGpuFlagUnpremultiply : 0u) | (settings.despillUsesAlphaBias ? kGpuFlagDespillUsesAlphaBias : 0u)
        | (settings.sourceHasAlpha ? kGpuFlagSourceHasAlpha : 0u) | ((r > 0) ? kGpuFlagSpatial : 0u) | (sourceComps << kGpuSourceCompsShift)
        | (screenComps << kGpuScreenCompsShift) | (insideComps << kGpuInsideCompsShift) | (outsideComps << kGpuOutsideCompsShift);

    // The matte is pulled at the Source pixel nearest each buffer pixel, within the region
    // computeSpatialMatte() clamps to.
    RectI region;
    RectD rod;
    if (hasGpuPixels(source) && (getRegionOfDefinition(getRenderHash(), query.time, query.mappedScale, query.view, &rod) == eStatusOK)) {
        const NodeMetadataConstPtr metadata = getRenderMetadata(query.time, query.view);
        const double par = metadata ? metadata->getPixelAspectRatio(-1) : 1.;
        region = toPixelEnclosing(rod, query.mappedScale, par).intersect(source.bounds);
    }

    ScreenKeyerGpuSettings gpuSettings = ScreenKeyerGpuSettings();
    for (int c = 0; c < 3; ++c) {
        gpuSettings.screenColor[c] = settings.screenColor[c];
        gpuSettings.alphaScale[c] = settings.alphaScale[c];
        gpuSettings.despillScale[c] = settings.despillScale[c];
        gpuSettings.screenReplaceColor[c] = settings.screenReplaceColor[c];
        gpuSettings.insideReplaceColor[c] = settings.insideReplaceColor[c];
        gpuSettings.luma[c] = settings.luma[c];
    }
    gpuSettings.screenGain = settings.screenGain;
    gpuSettings.screenBalance = settings.screenBalance;
    gpuSettings.clipBlack = settings.clipBlack;
    gpuSettings.clipWhite = settings.clipWhite;
    gpuSettings.midtonesAt = settings.midtonesAt;
    gpuSettings.shadowGain = settings.shadowGain;
    gpuSettings.midtonesGain = settings.midtonesGain;
    gpuSettings.highlightsGain = settings.highlightsGain;
    gpuSettings.rollbackFraction = sizes.rollbackFraction;
    gpuSettings.dilateFraction = sizes.dilateFraction;
    gpuSettings.view = (uint32_t)settings.view;
    gpuSettings.screenReplace = (uint32_t)settings.screenReplace;
    gpuSettings.insideComponent = (uint32_t)settings.insideComponent;
    gpuSettings.sourceAlpha = (uint32_t)settings.sourceAlpha;
    gpuSettings.insideReplace = (uint32_t)settings.insideReplace;
    gpuSettings.outsideComponent = (uint32_t)settings.outsideComponent;
    if (!region.isNull()) {
        gpuSettings.regionX1 = region.x1;
        gpuSettings.regionY1 = region.y1;
        gpuSettings.regionX2 = region.x2;
        gpuSettings.regionY2 = region.y2;
    }

    gpu::GpuRecordContext& ctx = args.context;
    const uint64_t maxFloats = std::min<uint64_t>(UINT32_MAX, ctx.maxScratchBytes() / sizeof(float));
    const uint64_t count = (r > 0) ? (uint64_t)buffer.width() * (uint64_t)buffer.height() : 0;
    const uint64_t resultFloats = (uint64_t)rect.width() * (uint64_t)rect.height() * 4;
    const bool preblurs = (r > 0) && (BlurKernels::LineFilter::firGaussianRadius(sizes.preblurSigma) > 0);
    if ((count * (preblurs ? 3 : 1) > maxFloats) || (resultFloats > maxFloats)) {
        return eStatusFailed;
    }
    const auto scratch = [&](uint64_t floats, gpu::GpuBuffer** out) -> bool {
        return ctx.scratch(std::max<uint64_t>(floats, 1) * sizeof(float), *out) && *out;
    };
    gpu::GpuBuffer* settingsBuffer = nullptr;
    gpu::GpuBuffer* result = nullptr;
    gpu::GpuBuffer* standIn = nullptr;
    if (!ctx.scratch(sizeof(ScreenKeyerGpuSettings), settingsBuffer) || !settingsBuffer
        || !ctx.updateBuffer(*settingsBuffer, 0, std::as_bytes(std::span<const ScreenKeyerGpuSettings>(&gpuSettings, 1))) || !scratch(resultFloats, &result)
        || !scratch(4, &standIn)) {
        return eStatusFailed;
    }

    // Each pass ends in a barrier and is charged on its own, so a stop falls between passes.
    const auto charge = [&](uint64_t work) -> bool {
        ctx.computeBarrier();

        return (bool)ctx.chargeWork(work);
    };
    const auto runPoint = [&](gpu::GpuKernelId kernel, const RectI& over, uint32_t flags, const std::array<const gpu::GpuBuffer*, eBindingCount>& bound, uint64_t workPerPixel) -> bool {
        ScreenKeyerGpuParams p = params;
        p.originX = over.x1;
        p.originY = over.y1;
        p.width = (uint32_t)over.width();
        p.height = (uint32_t)over.height();
        p.flags |= flags;
        std::array<const gpu::GpuBuffer*, eBindingCount> buffers = bound;
        buffers[eBindingSettings] = settingsBuffer;
        buffers[eBindingSource] = source.buffer;
        buffers[eBindingScreen] = screen.buffer;
        buffers[eBindingInside] = inside.buffer;
        buffers[eBindingOutside] = outside.buffer;
        for (const gpu::GpuBuffer*& b : buffers) {
            if (!b) {
                b = standIn;
            }
        }
        if (!ctx.dispatch(kernel, std::span<const gpu::GpuBuffer* const>(buffers.data(), buffers.size()), std::as_bytes(std::span<const ScreenKeyerGpuParams>(&p, 1)), { p.width, p.height, 1u })) {
            return false;
        }

        return charge((uint64_t)over.width() * (uint64_t)over.height() * workPerPixel);
    };

    std::array<const gpu::GpuBuffer*, eBindingCount> bound = {};
    gpu::GpuBuffer* matteAt = nullptr;
    if (r > 0) {
        const gpu::GpuBlurRect bufferRect = toGpuBlurRect(buffer);
        const auto plane = [&](const gpu::GpuBuffer* b, int comps) -> gpu::GpuBlurImage {
            gpu::GpuBlurImage image;
            image.buffer = b;
            image.offsetFloats = 0;
            image.bounds = bufferRect;
            image.strideFloats = (uint32_t)(buffer.width() * comps);

            return image;
        };
        // blurPlanes() with LineFilter::firGaussian(sigma, 0, EdgeMode::Black): every row, then
        // every column of the buffer, black past its edges.
        const auto blur = [&](double sigma, const gpu::GpuBuffer* from, const gpu::GpuBuffer* to, int comps) -> bool {
            const std::vector<float> weights = BlurKernels::LineFilter::firGaussianWeights(sigma);
            gpu::GpuSeparableBlur b;
            b.src = plane(from, comps);
            b.srcValid = bufferRect;
            b.edgeMode = EdgeMode::Black;
            b.dst = plane(to, comps);
            b.output = bufferRect;
            b.domain = bufferRect;
            b.channels = (uint32_t)comps;
            b.weightsX = weights;
            b.weightsY = weights;
            if (!gpu::recordSeparableBlur(ctx, b)) {
                return false;
            }

            return charge(count * (uint64_t)comps * 2 * (uint64_t)(weights.size() * 2 - 1));
        };
        // extremumPlane(): the maximum or minimum over a square of 2 half + 1 pixels, rows then
        // columns, each line's window cut at the buffer's edges.
        const auto extremum = [&](const gpu::GpuBuffer* from, const gpu::GpuBuffer* to, int half, bool takeMax) -> bool {
            gpu::GpuMorphPass passes[2];
            passes[0].half = (uint32_t)half;
            passes[0].vertical = false;
            passes[0].takeMax = takeMax;
            passes[1] = passes[0];
            passes[1].vertical = true;
            gpu::GpuMorphology morph;
            morph.src = plane(from, 1);
            morph.edgeMode = EdgeMode::Black;
            morph.dst = plane(to, 1);
            morph.output = bufferRect;
            morph.rod = bufferRect;
            morph.passes = std::span<const gpu::GpuMorphPass>(passes, 2);
            morph.channels = 1;

            return gpu::recordMorphology(ctx, morph) && charge(count * 2 * ((uint64_t)half * 2 + 1));
        };
        // medianPlane(): the window clamped to the buffer, with Median's sample rule.
        const auto median = [&](const gpu::GpuBuffer* from, const gpu::GpuBuffer* to, int radius) -> bool {
            ScreenKeyerMedianGpuParams p = ScreenKeyerMedianGpuParams();
            p.srcX1 = p.domX1 = p.outX1 = buffer.x1;
            p.srcY1 = p.domY1 = p.outY1 = buffer.y1;
            p.srcX2 = p.domX2 = p.outX2 = buffer.x2;
            p.srcY2 = p.domY2 = p.outY2 = buffer.y2;
            p.srcStride = p.dstStride = (uint32_t)buffer.width();
            p.channels = 1;
            p.radius = radius;
            const gpu::GpuKernelId kernel = (radius <= kMedianGpuDirectMaxRadius) ? gpu::GpuKernelId::median_direct : gpu::GpuKernelId::median_tiled;
            const std::array<const gpu::GpuBuffer*, 2> buffers = { from, to };
            if (!ctx.dispatch(kernel, std::span<const gpu::GpuBuffer* const>(buffers.data(), buffers.size()), std::as_bytes(std::span<const ScreenKeyerMedianGpuParams>(&p, 1)),
                              { (uint32_t)buffer.width(), (uint32_t)buffer.height(), 1u })) {
                return false;
            }
            const uint64_t side = (uint64_t)radius * 2 + 1;

            return charge(count * side * side);
        };

        const bool rollsBack = (splitReach(sizes.rollbackWhole, sizes.rollbackFraction) > 0);
        const bool despots = (sizes.despotBlackRadius > 0) || (sizes.despotWhiteRadius > 0);
        const bool dilates = (splitReach(sizes.dilateWhole, sizes.dilateFraction) > 0);
        // Two matte planes the passes alternate between, the held matte and four planes for the
        // rollback's extremes, the medians and the dilate, allocated as the steps need them.
        gpu::GpuBuffer* matte[2] = { nullptr, nullptr };
        gpu::GpuBuffer* held = nullptr;
        gpu::GpuBuffer* planes[4] = { nullptr, nullptr, nullptr, nullptr };
        if (!scratch(count, &matte[0]) || !scratch(count, &matte[1])) {
            return eStatusFailed;
        }
        if ((rollsBack || despots || dilates) && !scratch(count, &planes[0])) {
            return eStatusFailed;
        }
        if (rollsBack && (!scratch(count, &held) || !scratch(count, &planes[1]) || !scratch(count, &planes[2]) || !scratch(count, &planes[3]))) {
            return eStatusFailed;
        }
        const auto other = [&](const gpu::GpuBuffer* b) -> gpu::GpuBuffer* {
            return (b == matte[0]) ? matte[1] : matte[0];
        };

        // Only the matte is pulled from the blurred colour; the finish reads the unblurred Source.
        gpu::GpuBuffer* key = nullptr;
        if (preblurs) {
            gpu::GpuBuffer* keyBlurred = nullptr;
            if (!scratch(count * 3, &key) || !scratch(count * 3, &keyBlurred)) {
                return eStatusFailed;
            }
            bound = {};
            bound[eBindingKey] = key;
            if (!runPoint(gpu::GpuKernelId::screenkeyer_key, buffer, 0u, bound, 4) || !blur(sizes.preblurSigma, key, keyBlurred, 3)) {
                return eStatusFailed;
            }
            key = keyBlurred;
        }

        bound = {};
        bound[eBindingKey] = key;
        bound[eBindingMatteOut] = matte[0];
        bound[eBindingHeld] = held;
        bound[eBindingPlaneA] = rollsBack ? planes[0] : nullptr;
        if (!runPoint(gpu::GpuKernelId::screenkeyer_matte, buffer, (preblurs ? kGpuFlagPreblurs : 0u) | (rollsBack ? kGpuFlagRollsBack : 0u), bound, 16)) {
            return eStatusFailed;
        }
        matteAt = matte[0];

        if (rollsBack) {
            // The side plane is planes[0]; its extremes over the whole radius go to planes[1] and
            // planes[2], and over one pixel more to whichever two planes are free.
            gpu::GpuBuffer* side = planes[0];
            gpu::GpuBuffer* highest = side;
            gpu::GpuBuffer* lowest = side;
            if (sizes.rollbackWhole > 0) {
                highest = planes[1];
                lowest = planes[2];
                if (!extremum(side, highest, sizes.rollbackWhole, true) || !extremum(side, lowest, sizes.rollbackWhole, false)) {
                    return eStatusFailed;
                }
            }
            const bool fraction = (sizes.rollbackFraction > 0.f);
            gpu::GpuBuffer* wideHighest = nullptr;
            gpu::GpuBuffer* wideLowest = nullptr;
            if (fraction) {
                wideHighest = planes[3];
                wideLowest = (sizes.rollbackWhole > 0) ? side : planes[1];
                if (!extremum(highest, wideHighest, 1, true) || !extremum(lowest, wideLowest, 1, false)) {
                    return eStatusFailed;
                }
            }
            bound = {};
            bound[eBindingMatteIn] = matteAt;
            bound[eBindingMatteOut] = other(matteAt);
            bound[eBindingHeld] = held;
            bound[eBindingPlaneA] = highest;
            bound[eBindingPlaneB] = lowest;
            bound[eBindingPlaneC] = wideHighest;
            bound[eBindingPlaneD] = wideLowest;
            if (!runPoint(gpu::GpuKernelId::screenkeyer_rollback, buffer, fraction ? kGpuFlagFraction : 0u, bound, 8)) {
                return eStatusFailed;
            }
            matteAt = other(matteAt);
        }

        // Black specks first, as computeSpatialMatte() takes them.
        const int despotRadius[2] = { sizes.despotBlackRadius, sizes.despotWhiteRadius };
        for (int pass = 0; pass < 2; ++pass) {
            if (despotRadius[pass] <= 0) {
                continue;
            }
            if (!median(matteAt, planes[0], despotRadius[pass])) {
                return eStatusFailed;
            }
            bound = {};
            bound[eBindingMatteIn] = matteAt;
            bound[eBindingMatteOut] = other(matteAt);
            bound[eBindingPlaneA] = planes[0];
            if (!runPoint(gpu::GpuKernelId::screenkeyer_despot, buffer, (pass == 0) ? kGpuFlagRaises : 0u, bound, 4)) {
                return eStatusFailed;
            }
            matteAt = other(matteAt);
        }

        if (dilates) {
            gpu::GpuBuffer* whole = matteAt;
            if (sizes.dilateWhole > 0) {
                whole = other(matteAt);
                if (!extremum(matteAt, whole, sizes.dilateWhole, sizes.dilateGrows)) {
                    return eStatusFailed;
                }
            }
            matteAt = whole;
            if (sizes.dilateFraction > 0.f) {
                if (!extremum(whole, planes[0], 1, sizes.dilateGrows)) {
                    return eStatusFailed;
                }
                bound = {};
                bound[eBindingMatteOut] = other(whole);
                bound[eBindingPlaneA] = whole;
                bound[eBindingPlaneB] = planes[0];
                if (!runPoint(gpu::GpuKernelId::screenkeyer_dilate, buffer, 0u, bound, 4)) {
                    return eStatusFailed;
                }
                matteAt = other(whole);
            }
        }

        if (BlurKernels::LineFilter::firGaussianRadius(sizes.softnessSigma) > 0) {
            if (!blur(sizes.softnessSigma, matteAt, other(matteAt), 1)) {
                return eStatusFailed;
            }
            matteAt = other(matteAt);
        }
    }

    bound = {};
    bound[eBindingMatteIn] = matteAt;
    bound[eBindingResult] = result;
    if (!runPoint(gpu::GpuKernelId::screenkeyer_finish, rect, 0u, bound, 32)) {
        return eStatusFailed;
    }

    GpuImageView filtered;
    filtered.buffer = result;
    filtered.byteOffset = 0;
    filtered.bounds = rect;
    filtered.rowStrideFloats = rect.width() * 4;
    filtered.nComps = 4;

    return recordStagesGpuFinish(plan, cropped, filtered);
#else
    Q_UNUSED(args);

    return eStatusFailed;
#endif
} // ScreenKeyer::renderOpGpu

NATRON_NAMESPACE_EXIT
