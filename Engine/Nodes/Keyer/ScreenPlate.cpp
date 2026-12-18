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

#include "ScreenPlate.h"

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
#include "Engine/AppManager.h"
#include "Engine/ChoiceOption.h"
#include "Engine/GpuWeight.h"
#include "Engine/Image.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/NodeMetadata.h"
#include "Engine/Nodes/Filter/BlurKernels.h"
#include "Engine/Nodes/Filter/ErodeDilate.h"
#include "Engine/Nodes/Image/PassExecutor.h"
#include "Engine/Nodes/Image/PixelKernel.h"
#include "Engine/Nodes/Image/StagePlan.h"
#include "Engine/Nodes/Keyer/ColorDifferenceMath.h"
#include "Engine/Nodes/KnobReader.h"
#include "Engine/Nodes/NativeEffectBase.h"
#include "Engine/RectD.h"
#include "Engine/RenderScale.h"

#ifdef NATRON_HAVE_GPU
#include <array>
#include <cstdint>
#include <span>

#include "Engine/Gpu/GpuMorphology.h"
#include "Engine/Gpu/GpuRecord.h"
#endif

NATRON_NAMESPACE_ENTER

namespace {
constexpr InputSpec kScreenPlateInputs[] = {
    InputSpec { .label = "Source" },
    InputSpec { .label = "Inside Mask", .role = InputRole::Aux, .optional = true },
    InputSpec { .label = "Mask", .role = InputRole::Mask, .optional = true },
};

constexpr NodeSpec kScreenPlateNodeSpec = {
    .id = PLUGINID_NATRON_SCREENPLATE,
    .label = "ScreenPlate",
    .description = "Builds a clean plate of a blue or green screen from the footage itself, in the scene-linear working space.\n"
                   "The foreground is keyed out and the holes it leaves are filled with the surrounding screen colour, so "
                   "only the shades and hues of the screen remain. Connect the output to the Screen input of "
                   "ColorDifferenceKeyer.\n"
                   "Work from the top control down: lower Darks on the screen channel (blue for a blue screen, green for a "
                   "green screen) until the keyer's matte changes in the screen area, then back off a step, and use the other "
                   "Darks and Lights channels to remove discoloured edges. Erode removes foreground edge colour that remains, "
                   "and Patch Black fills black areas left in the plate.",
    .grouping = PLUGIN_GROUP_KEYER,
    .majorVersion = PLUGIN_MAJOR_NATRON_SCREENPLATE,
    .minorVersion = 0,
    .icon = NATRON_IMAGES_PATH "NativeNodes/ScreenPlate.png",
    .inputs = kScreenPlateInputs,
};

constexpr ImagePipelineSpec kScreenPlatePipeline = {
    .stages = { Stage::MaskMix, Stage::PassThroughUnprocessed },
    .layers = LayerPolicy::color(true, true, true, true),
    .op = OpKind::Custom,
};

enum ScreenTypeEnum {
    eScreenTypeBlue = 0,
    eScreenTypeGreen
};

// How much of the Darks and Lights grade the matte sees; the rest is the ungraded source.
const float kGradeMix = 0.326f;

const int kRowsPerBand = 16;

// The box blurs keep running sums, which leave residues of the order of 1e-16 where every input
// was 0; a blurred alpha at most this small is taken as 0, or the residues' ratio would be read
// as a colour. A real quadratic tail stays above it for widths up to several thousand pixels.
const float kResidueAlpha = 1e-12f;

// The value at x of a step edge blurred by a triangle of width s.
double
blurredStep(double s,
            double x)
{
    if (s <= 0.) {
        return (x >= 0.) ? 1. : 0.;
    }
    if (x <= -s) {
        return 0.;
    }
    if (x >= s) {
        return 1.;
    }
    const double xOverS = x / s;

    return 0.5 + xOverS * (1. + ((x < 0.) ? 0.5 : -0.5) * xOverS);
}

// The pass sizes at one render scale, in pixels.
struct PassSizes {
    bool expand;
    // The erode's triangle width, and the blurred step values it remaps to 0 and 1.
    float erodeWidth;
    double erodeLow;
    double erodeHigh;
    // The quadratic box that spreads the screen colour by Size.
    float fillWidth;
    int dilateHalfWidth;
    BlurKernels::Filter patchFilter;
    // Sigma for the Gaussian, the box width for the box.
    float patchSize;
    // The quadratic box that spreads the screen colour into what the fill left black.
    float spreadWidth;
};

PassSizes
passSizes(const ScreenPlateSettings& s,
          double scale)
{
    PassSizes p;
    const double erode = std::max(0., s.erode);
    const double size = std::max(0., s.size);
    const double patch = std::max(0., s.patchBlack);

    p.expand = (size > 0.);
    p.erodeWidth = (float)(2. * erode * scale);
    // The thresholds depend on erode over the triangle width only, so they hold at any scale.
    p.erodeLow = blurredStep(2. * erode, erode - 0.5);
    p.erodeHigh = blurredStep(2. * erode, erode + 0.5);
    p.fillWidth = (float)(size * scale);
    if (s.filter) {
        p.dilateHalfWidth = (int)std::floor((size / 5.) * patch * 2. * scale);
        p.patchFilter = BlurKernels::eFilterGaussian;
        p.patchSize = (float)((size / 5.) * patch * 4. * scale / 2.4);
    } else {
        p.dilateHalfWidth = (int)std::floor((size / 5.) * scale);
        p.patchFilter = BlurKernels::eFilterBox;
        p.patchSize = (float)((size / 5.) * 2. * scale);
    }
    p.spreadWidth = (float)(size * 3. * patch * scale);
    if (!p.expand) {
        p.dilateHalfWidth = 0;
    }

    return p;
}

struct PassFilters {
    BlurKernels::LineFilter erode;
    BlurKernels::LineFilter fill;
    BlurKernels::LineFilter patch;
    BlurKernels::LineFilter spread;

    explicit PassFilters(const PassSizes& p)
        : erode(BlurKernels::LineFilter::forFilter(BlurKernels::eFilterTriangle, p.erodeWidth, 0, EdgeMode::Black))
        , fill()
        , patch()
        , spread()
    {
        if (p.expand) {
            fill = BlurKernels::LineFilter::forFilter(BlurKernels::eFilterQuadratic, p.fillWidth, 0, EdgeMode::Black);
            patch = BlurKernels::LineFilter::forFilter(p.patchFilter, p.patchSize, 0, EdgeMode::Black);
            spread = BlurKernels::LineFilter::forFilter(BlurKernels::eFilterQuadratic, p.spreadWidth, 0, EdgeMode::Black);
        }
    }
};

// The box family's halo for a box of width pixels run iterations times.
int
boxHalo(const BlurKernels::LineFilter& filter,
        float width,
        int iterations)
{
    if (filter.isIdentity()) {
        return 0;
    }

    return iterations * ((int)std::floor((width - 1.) / 2.) + 1);
}

// A Gaussian's halo is its own support, or the recursion's reach past it when that is further:
// cutting the line short of the reach would change the window's pixels.
int
gaussianHalo(const BlurKernels::LineFilter& filter,
             float sigma)
{
    if (filter.isIdentity()) {
        return 0;
    }
    const int grow = std::max(3, (int)std::ceil(1.5 * 2.4 * sigma));

    return std::max(grow, filter.recursiveReach());
}

int
reachOf(const PassSizes& p,
        const PassFilters& f)
{
    int reach = boxHalo(f.erode, p.erodeWidth, 2);

    if (!p.expand) {
        return reach;
    }
    reach += boxHalo(f.fill, p.fillWidth, 3);
    reach += p.dilateHalfWidth;
    reach += (p.patchFilter == BlurKernels::eFilterGaussian) ? gaussianHalo(f.patch, p.patchSize) : boxHalo(f.patch, p.patchSize, 1);
    reach += boxHalo(f.spread, p.spreadWidth, 3);

    return reach;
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
            AbortPollHook::reached(kScreenPlateAbortPollLoop);
            if (_cancel.check()) {
                return;
            }
            const int first = i * chunk;
            body(first, std::min(count, first + chunk));
        });

        return !_cancel.check();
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

// A maximum over a square of 2 halfWidth + 1 pixels, rows then columns.
bool
dilatePlane(Chunks& chunks,
            float* plane,
            int width,
            int height,
            int halfWidth)
{
    if (halfWidth <= 0) {
        return true;
    }
    const bool rows = chunks.run(height, kRowsPerBand, [&](int y0, int y1) {
        ErodeDilateKernels::LineScratch scratch;
        for (int y = y0; y < y1; ++y) {
            ErodeDilateKernels::filterLine(plane + (std::size_t)y * width, width, 1, halfWidth, true, scratch);
        }
    });
    if (!rows) {
        return false;
    }

    return chunks.run(width, ErodeDilateKernels::kColumnBlock, [&](int x0, int x1) {
        ErodeDilateKernels::LineScratch scratch;
        ErodeDilateKernels::filterColumns(plane + x0, height, width, x1 - x0, halfWidth, true, scratch);
    });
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

float
clampUnit(float v)
{
    return (v > 0.f) ? ((v < 1.f) ? v : 1.f) : 0.f;
}

KnobColorPtr
makeColorKnob(KnobHolder* holder,
              const KnobPagePtr& page,
              const char* name,
              const std::string& label,
              const std::string& hint,
              double defaultValue,
              double minimum,
              double displayMinimum,
              double displayMaximum)
{
    KnobColorPtr knob = AppManager::createKnob<KnobColor>(holder, label, 3);

    knob->setName(name);
    knob->setHintToolTip(hint);
    for (int i = 0; i < 3; ++i) {
        knob->setDefaultValue(defaultValue, i);
        knob->setMinimum(minimum, i);
        knob->setMaximum(DBL_MAX, i);
        knob->setDisplayMinimum(displayMinimum, i);
        knob->setDisplayMaximum(displayMaximum, i);
    }
    page->addKnob(knob);

    return knob;
}

KnobDoublePtr
makeDoubleKnob(KnobHolder* holder,
               const KnobPagePtr& page,
               const char* name,
               const std::string& label,
               const std::string& hint,
               double defaultValue,
               double minimum,
               double displayMaximum)
{
    KnobDoublePtr knob = AppManager::createKnob<KnobDouble>(holder, label);

    knob->setName(name);
    knob->setHintToolTip(hint);
    knob->setDefaultValue(defaultValue);
    knob->setMinimum(minimum);
    knob->setMaximum(DBL_MAX);
    knob->setDisplayMinimum(0.);
    knob->setDisplayMaximum(displayMaximum);
    knob->setIncrement(0.01);
    knob->setDecimals(4);
    page->addKnob(knob);

    return knob;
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

double
readDouble(const KnobDoubleWPtr& weak,
           double time,
           ViewIdx view,
           double defaultValue)
{
    KnobDoublePtr knob = weak.lock();

    return knob ? knob->getValueAtTime(time, 0, view) : defaultValue;
}

void
readColor(const KnobColorWPtr& weak,
          double time,
          ViewIdx view,
          double out[3])
{
    KnobColorPtr knob = weak.lock();

    if (!knob) {
        return;
    }
    for (int i = 0; i < 3; ++i) {
        out[i] = knob->getValueAtTime(time, i, view);
    }
}
} // anonymous namespace

ScreenPlate::ScreenPlate(NodePtr node)
    : StagedImageEffect(node)
{
}

ScreenPlate::~ScreenPlate()
{
}

int
ScreenPlate::reach(const ScreenPlateSettings& settings,
                   double scale)
{
    const PassSizes sizes = passSizes(settings, scale);

    return reachOf(sizes, PassFilters(sizes));
}

const NodeSpec*
ScreenPlate::nodeSpec() const
{
    return staticNodeSpec<kScreenPlateNodeSpec>();
}

const ImagePipelineSpec&
ScreenPlate::imagePipelineSpec() const
{
    return staticImagePipelineSpec<kScreenPlatePipeline, kScreenPlateNodeSpec>();
}

std::string
ScreenPlate::getInputHint(int inputNb) const
{
    switch (inputNb) {
    case kScreenPlateInputSource:
        return tr("The screen footage, preferably denoised.").toStdString();
    case kScreenPlateInputInsideMask:
        return tr("Areas that are definitely foreground, read from the alpha and excluded from the plate. Feed the keyer the same inside mask.").toStdString();
    case kScreenPlateInputMask:
        return tr("Limits the plate: outside the mask the output is the Source.").toStdString();
    }

    return EffectInstance::getInputHint(inputNb);
}

void
ScreenPlate::addAcceptedComponents(int inputNb,
                                   std::list<ImageLayerDesc>* comps)
{
    if (isInputMask(inputNb)) {
        StagedImageEffect::addAcceptedComponents(inputNb, comps);

        return;
    }
    comps->push_back(ImageLayerDesc::getRGBAComponents());
    comps->push_back(ImageLayerDesc::getRGBComponents());
    if (inputNb == kScreenPlateInputInsideMask) {
        comps->push_back(ImageLayerDesc::getAlphaComponents());
    }
}

void
ScreenPlate::initializeKnobs()
{
    KnobPagePtr page = createControlsPage();

    std::vector<ChoiceOption> types;
    types.push_back(ChoiceOption("blue", "Blue", tr("Build a plate of a blue screen.").toStdString()));
    types.push_back(ChoiceOption("green", "Green", tr("Build a plate of a green screen.").toStdString()));
    {
        KnobChoicePtr knob = AppManager::createKnob<KnobChoice>(this, tr("Screen Type").toStdString());
        knob->setName(kScreenPlateParamScreenType);
        knob->setHintToolTip(tr("The screen in the footage. Use the same screen type in the keyer.").toStdString());
        knob->populateChoices(types);
        knob->setDefaultValue((int)eScreenTypeBlue);
        knob->setAnimationEnabled(false);
        page->addKnob(knob);
        _screenType = knob;
    }

    _size = makeDoubleKnob(this, page, kScreenPlateParamSize, tr("Size").toStdString(),
                           tr("How far, in pixels, the screen colour is expanded into the keyed-out foreground. 0 expands nothing: the foreground is left black.").toStdString(),
                           10., 0., 100.);

    const std::string gradeHint = tr("Adjust to get the best separation between black and the screen colour: only shades of the screen colour and black should remain.\n"
                                     "On a blue screen start by lowering the blue of Darks, on a green screen the green.\n"
                                     "A light discoloured area calls for more of that channel in Lights, a dark one for more of it in Darks.")
                                      .toStdString();
    _darks = makeColorKnob(this, page, kScreenPlateParamDarks, tr("Darks").toStdString(), gradeHint, 0., -DBL_MAX, -1., 1.);
    _lights = makeColorKnob(this, page, kScreenPlateParamLights, tr("Lights").toStdString(), gradeHint, 1., -DBL_MAX, 0., 2.);

    _erode = makeDoubleKnob(this, page, kScreenPlateParamErode, tr("Erode").toStdString(),
                            tr("Shrinks the screen area, in pixels. Increase it while traces of the foreground's edge colour remain in the plate.").toStdString(),
                            0., 0., 5.);
    _patchBlack = makeDoubleKnob(this, page, kScreenPlateParamPatchBlack, tr("Patch Black").toStdString(),
                                 tr("Fills the black areas Size leaves in the plate with screen colour. Set it once Darks and Lights are set.").toStdString(),
                                 0., 0., 5.);
    {
        KnobBoolPtr knob = AppManager::createKnob<KnobBool>(this, tr("Filter").toStdString());
        knob->setName(kScreenPlateParamFilter);
        knob->setHintToolTip(tr("Blends the patched areas into the plate with a Gaussian scaled by Patch Black. Off, a small box blur scaled by Size blends them, whatever Patch Black.").toStdString());
        knob->setDefaultValue(true);
        page->addKnob(knob);
        _filter = knob;
    }
    _level = makeDoubleKnob(this, page, kScreenPlateParamLevel, tr("Level").toStdString(),
                            tr("Multiplies the output, colour and alpha. Lowering it can remove noise from the key.").toStdString(),
                            1., -DBL_MAX, 1.);

    addStageKnobs(page);
}

StatusEnum
ScreenPlate::getPreferredMetadataAt(double /*time*/,
                                    ViewIdx /*view*/,
                                    NodeMetadata& metadata)
{
    metadata.setNComps(-1, 4);

    return eStatusOK;
}

StatusEnum
ScreenPlate::getRegionOfDefinition(U64 /*hash*/,
                                   double time,
                                   const RenderScale& scale,
                                   ViewIdx view,
                                   RectD* rod)
{
    // The union of the non-optional inputs, which is the source alone.
    EffectInstancePtr input = getInput(kScreenPlateInputSource);

    if (!input) {
        return eStatusReplyDefault;
    }
    const RenderScale inputScale = input->supportsRenderScale() ? scale : RenderScale::identity;
    bool isProjectFormat = false;

    return (input->getRegionOfDefinition_public(input->getRenderHash(), time, inputScale, view, rod, &isProjectFormat) == eStatusFailed) ? eStatusFailed : eStatusOK;
}

void
ScreenPlate::getRegionsOfInterest(double time,
                                  const RenderScale& scale,
                                  const RectD& outputRoD,
                                  const RectD& renderWindow,
                                  ViewIdx view,
                                  RoIMap* ret)
{
    StagedImageEffect::getRegionsOfInterest(time, scale, outputRoD, renderWindow, view, ret);

    ScreenPlateSettings settings;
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
    const int inputs[] = { kScreenPlateInputSource, kScreenPlateInputInsideMask };
    for (int inputNb : inputs) {
        EffectInstancePtr input = getInput(inputNb);
        if (input) {
            (*ret)[input] = grown;
        }
    }
}

GpuWeight
ScreenPlate::gpuWeight(double time,
                       ViewIdx view,
                       unsigned int mipmapLevel) const
{
    ScreenPlateSettings settings;
    readSettings(time, view, &settings);

    return gpuSizeScaledWeight(reach(settings, RenderScale::fromMipmapLevel(mipmapLevel).toOfxPointD().x));
}

bool
ScreenPlate::isOpIdentity(double /*time*/,
                          const RenderScale& /*scale*/,
                          const RectI& /*roi*/,
                          ViewIdx /*view*/)
{
    return false;
}

bool
ScreenPlate::resolveInputLayer(int inputNb,
                               double time,
                               ViewIdx view,
                               ImageLayerDesc* layer) const
{
    if (!getInput(inputNb)) {
        return false;
    }
    // Resolving only reads the node's selectors and its inputs' layers.
    ScreenPlate* self = const_cast<ScreenPlate*>(this);

    return self->resolveInputPlaneForRender(inputNb, time, view, layer, NULL);
}

void
ScreenPlate::readSettings(double time,
                          ViewIdx view,
                          ScreenPlateSettings* s) const
{
    s->screenType = readChoice(_screenType, time, view, (int)eScreenTypeBlue, (int)eScreenTypeGreen);
    s->size = readDouble(_size, time, view, 10.);
    readColor(_darks, time, view, s->darks);
    readColor(_lights, time, view, s->lights);
    s->erode = readDouble(_erode, time, view, 0.);
    s->patchBlack = readDouble(_patchBlack, time, view, 0.);
    KnobBoolPtr filter = _filter.lock();
    s->filter = filter ? filter->getValueAtTime(time, 0, view) : true;
    s->level = readDouble(_level, time, view, 1.);
}

StatusEnum
ScreenPlate::renderOp(const RenderActionArgs& args,
                      const StagePlan& plan)
{
    ScreenPlateSettings settings;
    readSettings(args.time, args.view, &settings);
    const PassSizes sizes = passSizes(settings, args.mappedScale.toOfxPointD().x);
    const PassFilters filters(sizes);
    const int r = reachOf(sizes, filters);
    const RectI& window = args.roi;
    const RectI buffer(window.x1 - r, window.y1 - r, window.x2 + r, window.y2 + r);
    const int width = buffer.width();
    const int height = buffer.height();
    const std::size_t count = (std::size_t)width * height;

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
    ImagePtr inside;
    if (!fetch(kScreenPlateInputSource, true, &source) || !fetch(kScreenPlateInputInsideMask, false, &inside)) {
        return eStatusFailed;
    }
    LockedImage sourceLocked;
    LockedImage insideLocked;
    lockImage(source, &sourceLocked);
    lockImage(inside, &insideLocked);

    RenderCancellation cancel(this);
    Chunks chunks(appPTR->getNCPUsAvailableForEffect(), cancel);
    const int channel = (settings.screenType == (int)eScreenTypeGreen) ? eColorDifferenceChannelGreen : eColorDifferenceChannelBlue;
    float darks[3];
    float lights[3];
    for (int c = 0; c < 3; ++c) {
        darks[c] = knobValueAsFloat(settings.darks[c]);
        lights[c] = knobValueAsFloat(settings.lights[c]);
    }

    // Plane-major buffers over buffer: the source colour, which the spread reuses once the colour
    // is premultiplied; the screen matte; the premultiplied colour, then the filled colour with
    // the filled-screen flag as its fourth plane; the patch matte; and the spread's alpha.
    std::vector<float> sourceColor(count * 3);
    std::vector<float> matte(count);
    std::vector<float> filled(count * 4);
    std::vector<float> patch(count);
    float* const srcPlane[3] = { &sourceColor[0], &sourceColor[count], &sourceColor[2 * count] };
    float* const fillPlane[4] = { &filled[0], &filled[count], &filled[2 * count], &filled[3 * count] };

    // The colour-difference key of the graded source against itself is 0 wherever the screen
    // channel leads, 1 elsewhere: the matte is the screen.
    bool ok = chunks.run(height, kRowsPerBand, [&](int y0, int y1) {
        std::vector<float> row((std::size_t)width * 4);
        std::vector<float> maskRow(inside ? (std::size_t)width * 4 : 0);
        for (int j = y0; j < y1; ++j) {
            const int y = buffer.y1 + j;
            const std::size_t line = (std::size_t)j * width;
            readRgbaRow(sourceLocked, buffer.x1, y, width, &row[0]);
            if (inside) {
                readRgbaRow(insideLocked, buffer.x1, y, width, &maskRow[0]);
            }
            for (int i = 0; i < width; ++i) {
                const float* px = &row[(std::size_t)i * 4];
                float graded[3];
                for (int c = 0; c < 3; ++c) {
                    const float grade = std::max(0.f, px[c] * lights[c] + darks[c]);
                    graded[c] = std::max(0.f, (1.f - kGradeMix) * px[c] + kGradeMix * grade);
                    srcPlane[c][line + i] = px[c];
                }
                float key = clampUnit(colorDifferenceAlphaFloat(graded, graded, channel, 1.f, 1.f));
                if (inside) {
                    key = std::max(key, clampUnit(maskRow[(std::size_t)i * 4 + 3]));
                }
                matte[line + i] = 1.f - key;
            }
        }
    });
    if (!ok) {
        return eStatusOK;
    }

    std::vector<float*> matteOnly(1, &matte[0]);
    if (!blurPlanes(chunks, filters.erode, matteOnly, width, height)) {
        return eStatusOK;
    }
    const float erodeLow = (float)sizes.erodeLow;
    const float erodeHigh = (float)sizes.erodeHigh;
    ok = chunks.run(height, kRowsPerBand, [&](int y0, int y1) {
        for (std::size_t k = (std::size_t)y0 * width; k < (std::size_t)y1 * width; ++k) {
            const float v = matte[k];
            const float e = (v < erodeLow) ? 0.f : ((v > erodeHigh) ? 1.f : (float)((v - sizes.erodeLow) / (sizes.erodeHigh - sizes.erodeLow)));
            matte[k] = e;
            for (int c = 0; c < 3; ++c) {
                fillPlane[c][k] = srcPlane[c][k] * e;
            }
            fillPlane[3][k] = e;
        }
    });
    if (!ok) {
        return eStatusOK;
    }

    if (!blurPlanes(chunks, filters.fill, std::vector<float*>(fillPlane, fillPlane + 4), width, height)) {
        return eStatusOK;
    }
    // Unpremultiplied, the fill is the screen colour wherever it reached; the screen channel says
    // where that is, and the patch matte is the rest.
    ok = chunks.run(height, kRowsPerBand, [&](int y0, int y1) {
        for (std::size_t k = (std::size_t)y0 * width; k < (std::size_t)y1 * width; ++k) {
            const float a = fillPlane[3][k];
            if (std::fabs(a) > kResidueAlpha) {
                for (int c = 0; c < 3; ++c) {
                    fillPlane[c][k] /= a;
                }
            } else {
                for (int c = 0; c < 3; ++c) {
                    fillPlane[c][k] = 0.f;
                }
            }
            const float reached = (fillPlane[channel][k] > 0.f) ? 1.f : 0.f;
            fillPlane[3][k] = reached;
            patch[k] = 1.f - reached;
        }
    });
    if (!ok) {
        return eStatusOK;
    }

    if (!dilatePlane(chunks, &patch[0], width, height, sizes.dilateHalfWidth)) {
        return eStatusOK;
    }
    std::vector<float*> patchOnly(1, &patch[0]);
    if (!blurPlanes(chunks, filters.patch, patchOnly, width, height)) {
        return eStatusOK;
    }

    // The spread colour: the filled colour, with the filled-screen flag as alpha, blurred and
    // unpremultiplied. Unblurred it is the filled colour itself.
    const bool spreads = !filters.spread.isIdentity();
    std::vector<float> spreadAlpha;
    if (spreads) {
        spreadAlpha.assign(fillPlane[3], fillPlane[3] + count);
        for (int c = 0; c < 3; ++c) {
            std::copy(fillPlane[c], fillPlane[c] + count, srcPlane[c]);
        }
        std::vector<float*> spreadPlanes(srcPlane, srcPlane + 3);
        spreadPlanes.push_back(&spreadAlpha[0]);
        if (!blurPlanes(chunks, filters.spread, spreadPlanes, width, height)) {
            return eStatusOK;
        }
        ok = chunks.run(height, kRowsPerBand, [&](int y0, int y1) {
            for (std::size_t k = (std::size_t)y0 * width; k < (std::size_t)y1 * width; ++k) {
                const float a = spreadAlpha[k];
                if (std::fabs(a) > kResidueAlpha) {
                    for (int c = 0; c < 3; ++c) {
                        srcPlane[c][k] /= a;
                    }
                }
            }
        });
        if (!ok) {
            return eStatusOK;
        }
    }

    const float level = knobValueAsFloat(settings.level);
    const auto row = [&](const RowIO& io) {
        const int nComps = io.nComps;

        // getPreferredMetadataAt() makes the output RGBA; another plane passes through.
        if (nComps != 4) {
            std::copy(io.src[0], io.src[0] + (std::size_t)io.width * nComps, io.dst);

            return;
        }
        const int j = io.y - buffer.y1;
        for (int i = 0; i < io.width; ++i) {
            float* dst = io.dst + (std::size_t)i * 4;
            const int x = io.x0 + i - buffer.x1;
            if ((j < 0) || (j >= height) || (x < 0) || (x >= width)) {
                std::fill(dst, dst + 4, 0.f);
                continue;
            }
            const std::size_t k = (std::size_t)j * width + x;
            const float reached = fillPlane[3][k];
            const float p = patch[k];
            const float alpha = p + reached * (1.f - p);
            for (int c = 0; c < 3; ++c) {
                const float fillColor = fillPlane[c][k];
                float spread;
                if (spreads) {
                    spread = srcPlane[c][k];
                } else {
                    spread = (reached != 0.f) ? fillColor / reached : fillColor;
                }
                float v = spread * p + fillColor * (1.f - p);
                if (alpha != 0.f) {
                    v /= alpha;
                }
                dst[c] = v * level;
            }
            dst[3] = matte[k] * level;
        }
    };

    return runStagesCpu(*this, plan, args, StageRowFn(row));
} // ScreenPlate::renderOp

#ifdef NATRON_HAVE_GPU
namespace {
// Mirrors ScreenPlateParams in Engine/Gpu/Kernels/screenplate.slang.
struct ScreenPlateGpuParams {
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
    uint32_t insideOffset;
    uint32_t insideStride;
    int32_t insideX1;
    int32_t insideY1;
    int32_t insideX2;
    int32_t insideY2;
    float darks[3];
    float lights[3];
    float erodeLow;
    float erodeHigh;
    float level;
};
static_assert(sizeof(ScreenPlateGpuParams) == 116, "ScreenPlateGpuParams must match ScreenPlateParams");
static_assert(offsetof(ScreenPlateGpuParams, flags) == 28, "ScreenPlateGpuParams must match ScreenPlateParams");
static_assert(offsetof(ScreenPlateGpuParams, sourceOffset) == 32, "ScreenPlateGpuParams must match ScreenPlateParams");
static_assert(offsetof(ScreenPlateGpuParams, insideOffset) == 56, "ScreenPlateGpuParams must match ScreenPlateParams");
static_assert(offsetof(ScreenPlateGpuParams, darks) == 80, "ScreenPlateGpuParams must match ScreenPlateParams");
static_assert(offsetof(ScreenPlateGpuParams, lights) == 92, "ScreenPlateGpuParams must match ScreenPlateParams");
static_assert(offsetof(ScreenPlateGpuParams, erodeLow) == 104, "ScreenPlateGpuParams must match ScreenPlateParams");
static_assert(offsetof(ScreenPlateGpuParams, level) == 112, "ScreenPlateGpuParams must match ScreenPlateParams");

constexpr uint32_t kGpuFlagGreen = 1u;
constexpr uint32_t kGpuFlagSpreads = 2u;
constexpr uint32_t kGpuSourceCompsShift = 8u;
constexpr uint32_t kGpuInsideCompsShift = 16u;

// The bindings of every screenplate entry, in the kernel's declaration order.
enum ScreenPlateGpuBinding {
    eBindingSource = 0,
    eBindingInside,
    eBindingMatteIn,
    eBindingMatteOut,
    eBindingColorIn,
    eBindingColorOut,
    eBindingPatch,
    eBindingSpread,
    eBindingResult,
    eBindingCount
};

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
    if (!v.buffer || PassExec::isEmptyRect(v.bounds)) {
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
} // anonymous namespace
#endif // NATRON_HAVE_GPU

bool
ScreenPlate::canRenderOpOnGpu(const GpuQuery& query) const
{
#ifdef NATRON_HAVE_GPU
    if ((query.bitDepth != eImageBitDepthFloat) || (query.nComps != 4) || !canRunStagesGpu(resolveGpuPlan(query), query)) {
        return false;
    }
    ImageLayerDesc layer;
    if (resolveInputLayer(kScreenPlateInputInsideMask, query.time, query.view, &layer) && ((layer.getNumComponents() < 1) || (layer.getNumComponents() > 4))) {
        return false;
    }
    ScreenPlateSettings settings;
    readSettings(query.time, query.view, &settings);
    const PassSizes sizes = passSizes(settings, query.mappedScale.toOfxPointD().x);

    // The morphology kernel's window is bounded; a wider dilate renders on the CPU.
    return sizes.dilateHalfWidth <= (int)gpu::kGpuMorphMaxRadius;
#else
    Q_UNUSED(query);

    return false;
#endif
}

bool
ScreenPlate::getOpGpuInputLayer(int inputNb,
                                const ImageLayerDesc& plane,
                                double time,
                                ViewIdx view,
                                ImageLayerDesc* layer) const
{
    if (inputNb != kScreenPlateInputInsideMask) {
        stageGpuInputLayer(*this, inputNb, plane, time, view, layer);

        return true;
    }
    // renderOp() reads the Inside Mask in the layer it resolves to, whatever plane it renders.
    *layer = plane;
    ImageLayerDesc resolved;
    if (resolveInputLayer(inputNb, time, view, &resolved) && (resolved.getNumComponents() > 0)) {
        *layer = resolved;
    }

    return true;
}

RectI
ScreenPlate::getOpGpuInputRoI(int inputNb,
                              double time,
                              ViewIdx view,
                              const RectI& outputRect,
                              const RenderScale& scale) const
{
    if ((inputNb != kScreenPlateInputSource) && (inputNb != kScreenPlateInputInsideMask)) {
        return outputRect;
    }
    ScreenPlateSettings settings;
    readSettings(time, view, &settings);
    const int r = reach(settings, scale.toOfxPointD().x);

    return RectI(outputRect.x1 - r, outputRect.y1 - r, outputRect.x2 + r, outputRect.y2 + r);
}

StatusEnum
ScreenPlate::renderOpGpu(const GpuRenderArgs& args)
{
#ifdef NATRON_HAVE_GPU
    using namespace PassExec;

    const GpuQuery& query = args.query;
    const RectI& rect = args.outputRect;
    if (!canRenderOpOnGpu(query) || isEmptyRect(rect) || !isUsableGpuView(args.output, 4) || !args.output.bounds.contains(rect)) {
        return eStatusFailed;
    }
    const StagePlan plan = resolveGpuPlan(query);

    ScreenPlateSettings settings;
    readSettings(query.time, query.view, &settings);
    const PassSizes sizes = passSizes(settings, query.mappedScale.toOfxPointD().x);
    const PassFilters filters(sizes);
    const int r = reachOf(sizes, filters);
    const RectI buffer(rect.x1 - r, rect.y1 - r, rect.x2 + r, rect.y2 + r);

    GpuRenderArgs cropped = args;
    const int sourceInput = plan.sourceInput;
    if ((sourceInput >= 0) && (sourceInput < (int)cropped.inputs.size())) {
        // Cropped to the Source's region of definition, outside which renderOp() reads zero.
        if (!stageGpuInputView(*this, args, sourceInput, &cropped.inputs[sourceInput])) {
            return eStatusFailed;
        }
    }
    GpuImageView source;
    GpuImageView inside;
    ImageLayerDesc layer;
    if (resolveInputLayer(kScreenPlateInputSource, query.time, query.view, &layer) && !stageGpuInputView(*this, args, kScreenPlateInputSource, &source)) {
        return eStatusFailed;
    }
    if (resolveInputLayer(kScreenPlateInputInsideMask, query.time, query.view, &layer) && !stageGpuInputView(*this, args, kScreenPlateInputInsideMask, &inside)) {
        return eStatusFailed;
    }

    ScreenPlateGpuParams params = ScreenPlateGpuParams();
    uint32_t sourceComps = 0;
    uint32_t insideComps = 0;
    if (!packGpuView(source, &params.sourceOffset, &params.sourceStride, &params.sourceX1, &params.sourceY1, &params.sourceX2, &params.sourceY2, &sourceComps)
        || !packGpuView(inside, &params.insideOffset, &params.insideStride, &params.insideX1, &params.insideY1, &params.insideX2, &params.insideY2, &insideComps)) {
        return eStatusFailed;
    }
    const bool spreads = !filters.spread.isIdentity();
    params.bufX1 = buffer.x1;
    params.bufY1 = buffer.y1;
    params.bufWidth = (uint32_t)buffer.width();
    params.flags = ((settings.screenType == (int)eScreenTypeGreen) ? kGpuFlagGreen : 0u) | (spreads ? kGpuFlagSpreads : 0u) | (sourceComps << kGpuSourceCompsShift)
        | (insideComps << kGpuInsideCompsShift);
    for (int c = 0; c < 3; ++c) {
        params.darks[c] = knobValueAsFloat(settings.darks[c]);
        params.lights[c] = knobValueAsFloat(settings.lights[c]);
    }
    params.erodeLow = (float)sizes.erodeLow;
    params.erodeHigh = (float)sizes.erodeHigh;
    params.level = knobValueAsFloat(settings.level);

    gpu::GpuRecordContext& ctx = args.context;
    const uint64_t maxFloats = std::min<uint64_t>(UINT32_MAX, ctx.maxScratchBytes() / sizeof(float));
    const uint64_t count = (uint64_t)buffer.width() * (uint64_t)buffer.height();
    const uint64_t resultFloats = (uint64_t)rect.width() * (uint64_t)rect.height() * 4;
    if ((count * 4 > maxFloats) || (resultFloats > maxFloats)) {
        return eStatusFailed;
    }
    const auto scratch = [&](uint64_t floats, gpu::GpuBuffer** out) -> bool {
        return ctx.scratch(std::max<uint64_t>(floats, 1) * sizeof(float), *out) && *out;
    };
    // Two single-plane and two four-plane buffers over buffer, a patch plane, the result over
    // rect, and a stand-in for the bindings a dispatch does not read.
    gpu::GpuBuffer* matte[2] = { nullptr, nullptr };
    gpu::GpuBuffer* color[2] = { nullptr, nullptr };
    gpu::GpuBuffer* patch = nullptr;
    gpu::GpuBuffer* result = nullptr;
    gpu::GpuBuffer* standIn = nullptr;
    if (!scratch(count, &matte[0]) || !scratch(count, &matte[1]) || !scratch(count * 4, &color[0]) || !scratch(count * 4, &color[1]) || !scratch(count, &patch)
        || !scratch(resultFloats, &result) || !scratch(4, &standIn)) {
        return eStatusFailed;
    }

    // Each pass ends in a barrier and is charged on its own, so a stop falls between passes.
    const auto charge = [&](uint64_t work) -> bool {
        ctx.computeBarrier();

        return (bool)ctx.chargeWork(work);
    };
    const auto runPoint = [&](gpu::GpuKernelId kernel, const RectI& over, const std::array<const gpu::GpuBuffer*, eBindingCount>& bound, uint64_t workPerPixel) -> bool {
        ScreenPlateGpuParams p = params;
        p.originX = over.x1;
        p.originY = over.y1;
        p.width = (uint32_t)over.width();
        p.height = (uint32_t)over.height();
        std::array<const gpu::GpuBuffer*, eBindingCount> buffers = bound;
        buffers[eBindingSource] = source.buffer ? source.buffer : standIn;
        buffers[eBindingInside] = inside.buffer ? inside.buffer : standIn;
        for (const gpu::GpuBuffer*& b : buffers) {
            if (!b) {
                b = standIn;
            }
        }
        if (!ctx.dispatch(kernel, std::span<const gpu::GpuBuffer* const>(buffers.data(), buffers.size()), std::as_bytes(std::span<const ScreenPlateGpuParams>(&p, 1)), { p.width, p.height, 1u })) {
            return false;
        }

        return charge((uint64_t)over.width() * (uint64_t)over.height() * workPerPixel);
    };

    gpu::GpuBuffer* window = nullptr;
    const gpu::GpuBlurRect bufferRect = toGpuBlurRect(buffer);
    if (!gpu::recordFilterWindow(ctx, bufferRect, bufferRect, 0, 0, window)) {
        return eStatusFailed;
    }
    const auto plane = [&](const gpu::GpuBuffer* b, int comps) -> gpu::GpuBlurImage {
        gpu::GpuBlurImage image;
        image.buffer = b;
        image.offsetFloats = 0;
        image.bounds = bufferRect;
        image.strideFloats = (uint32_t)(buffer.width() * comps);

        return image;
    };
    // The CPU's blurPlanes() over the whole buffer: every row, then every column, black past the
    // buffer's edges.
    const auto blur = [&](const BlurKernels::LineFilter& filter, const gpu::GpuBuffer* from, const gpu::GpuBuffer* to, int comps) -> bool {
        gpu::GpuLineBlur b;
        b.src = plane(from, comps);
        b.srcValid = bufferRect;
        b.srcEdgeMode = EdgeMode::Black;
        b.dst = plane(to, comps);
        b.output = bufferRect;
        b.domain = bufferRect;
        b.window = window;
        b.channels = (uint32_t)comps;
        b.filterX = BlurKernels::toGpuLineFilter(filter);
        b.filterY = b.filterX;
        if (!gpu::recordLineBlur(ctx, b)) {
            return false;
        }

        return charge(count * (uint64_t)comps * 2);
    };

    std::array<const gpu::GpuBuffer*, eBindingCount> bound = {};
    bound[eBindingMatteOut] = matte[0];
    if (!runPoint(gpu::GpuKernelId::screenplate_key, buffer, bound, 8)) {
        return eStatusFailed;
    }
    int screenMatte = 0;
    if (!filters.erode.isIdentity()) {
        if (!blur(filters.erode, matte[0], matte[1], 1)) {
            return eStatusFailed;
        }
        screenMatte = 1;
    }
    const int eroded = 1 - screenMatte;
    bound = {};
    bound[eBindingMatteIn] = matte[screenMatte];
    bound[eBindingMatteOut] = matte[eroded];
    bound[eBindingColorOut] = color[0];
    if (!runPoint(gpu::GpuKernelId::screenplate_remap, buffer, bound, 8)) {
        return eStatusFailed;
    }
    int premultiplied = 0;
    if (!filters.fill.isIdentity()) {
        if (!blur(filters.fill, color[0], color[1], 4)) {
            return eStatusFailed;
        }
        premultiplied = 1;
    }
    const int fill = 1 - premultiplied;
    bound = {};
    bound[eBindingColorIn] = color[premultiplied];
    bound[eBindingColorOut] = color[fill];
    bound[eBindingPatch] = patch;
    if (!runPoint(gpu::GpuKernelId::screenplate_unpremult, buffer, bound, 8)) {
        return eStatusFailed;
    }

    // The patch matte moves between patch and the screen matte's plane, which the erode left free.
    gpu::GpuBuffer* patchAt = patch;
    gpu::GpuBuffer* patchSpare = matte[screenMatte];
    if (sizes.dilateHalfWidth > 0) {
        gpu::GpuMorphPass passes[2];
        passes[0].half = (uint32_t)sizes.dilateHalfWidth;
        passes[0].vertical = false;
        passes[0].takeMax = true;
        passes[1] = passes[0];
        passes[1].vertical = true;
        gpu::GpuMorphology morph;
        morph.src = plane(patchAt, 1);
        morph.edgeMode = EdgeMode::Black;
        morph.dst = plane(patchSpare, 1);
        morph.output = bufferRect;
        morph.rod = bufferRect;
        morph.passes = std::span<const gpu::GpuMorphPass>(passes, 2);
        morph.channels = 1;
        if (!gpu::recordMorphology(ctx, morph) || !charge(count * 2 * ((uint64_t)sizes.dilateHalfWidth * 2 + 1))) {
            return eStatusFailed;
        }
        std::swap(patchAt, patchSpare);
    }
    if (!filters.patch.isIdentity()) {
        if (!blur(filters.patch, patchAt, patchSpare, 1)) {
            return eStatusFailed;
        }
        std::swap(patchAt, patchSpare);
    }
    // The spread blurs the filled colour into the four-plane buffer the fill blur read from.
    if (spreads && !blur(filters.spread, color[fill], color[premultiplied], 4)) {
        return eStatusFailed;
    }

    bound = {};
    bound[eBindingMatteIn] = matte[eroded];
    bound[eBindingColorIn] = color[fill];
    bound[eBindingPatch] = patchAt;
    bound[eBindingSpread] = spreads ? color[premultiplied] : nullptr;
    bound[eBindingResult] = result;
    if (!runPoint(gpu::GpuKernelId::screenplate_final, rect, bound, 16)) {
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
} // ScreenPlate::renderOpGpu

NATRON_NAMESPACE_EXIT
