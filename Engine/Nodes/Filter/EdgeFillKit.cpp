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

#include "EdgeFillKit.h"

#include <algorithm>
#include <bitset>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <functional>
#include <list>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "Engine/AppInstance.h"
#include "Engine/AppManager.h"
#include "Engine/ChoiceOption.h"
#include "Engine/EffectInstance.h"
#include "Engine/Format.h"
#include "Engine/Image.h"
#include "Engine/ImageLayerDesc.h"
#include "Engine/KnobLayerSelect.h"
#include "Engine/NodeMetadata.h"
#include "Engine/Nodes/Filter/EdgePushMath.h"
#include "Engine/Nodes/Filter/IErodeDilate.h"
#include "Engine/Nodes/Image/ColorMath.h"
#include "Engine/Nodes/Image/PassExecutor.h"
#include "Engine/Nodes/KnobReader.h"
#include "Engine/Nodes/NativeEffectBase.h"
#include "Engine/Project.h"
#include "Engine/ProjectColorManagement.h"
#include "Engine/RectD.h"

#ifdef NATRON_HAVE_GPU
#include <initializer_list>
#include <span>

#include "Engine/Gpu/GpuBlur.h"
#include "Engine/Gpu/GpuRecord.h"
#include "Engine/Nodes/Image/GpuRender.h"
#endif

NATRON_NAMESPACE_ENTER

bool
edgeFillMatteReadsInput(EdgeFillMatteEnum matte)
{
    return (matte == eEdgeFillMatteLuminance) || (matte == eEdgeFillMatteInvertedLuminance) || (matte == eEdgeFillMatteAlpha) || (matte == eEdgeFillMatteInvertedAlpha);
}

void
EdgeFillKnobs::createMatteKnobs(KnobHolder* holder,
                                const KnobPagePtr& page)
{
    KnobChoicePtr matteKnob = AppManager::createKnob<KnobChoice>(holder, EffectInstance::tr("Matte"));
    matteKnob->setName(kEdgeFillParamMatte);
    matteKnob->setHintToolTip(EffectInstance::tr("Which pixels are solid: their colour is kept and filled outwards. The colour of the others is replaced."));
    {
        std::vector<ChoiceOption> options;
        options.push_back(ChoiceOption(kEdgeFillMatteNone, EffectInstance::tr("None").toStdString(), EffectInstance::tr("Every pixel is solid: the colour passes through.").toStdString()));
        options.push_back(ChoiceOption(kEdgeFillMatteSourceAlpha, EffectInstance::tr("Source Alpha").toStdString(), EffectInstance::tr("The source's alpha.").toStdString()));
        options.push_back(ChoiceOption(kEdgeFillMatteSourceInvertedAlpha, EffectInstance::tr("Source Inverted Alpha").toStdString(), EffectInstance::tr("One minus the source's alpha.").toStdString()));
        options.push_back(ChoiceOption(kEdgeFillMatteLuminance, EffectInstance::tr("Matte Luminance").toStdString(), EffectInstance::tr("The luminance of the Matte input, by the working space's luma weights. With no Matte connected, nothing is solid.").toStdString()));
        options.push_back(ChoiceOption(kEdgeFillMatteInvertedLuminance, EffectInstance::tr("Matte Inverted Luminance").toStdString(), EffectInstance::tr("One minus the luminance of the Matte input. With no Matte connected, nothing is solid.").toStdString()));
        options.push_back(ChoiceOption(kEdgeFillMatteAlpha, EffectInstance::tr("Matte Alpha").toStdString(), EffectInstance::tr("The alpha of the Matte input. With no Matte connected, nothing is solid.").toStdString()));
        options.push_back(ChoiceOption(kEdgeFillMatteInvertedAlpha, EffectInstance::tr("Matte Inverted Alpha").toStdString(), EffectInstance::tr("One minus the alpha of the Matte input. With no Matte connected, nothing is solid.").toStdString()));
        matteKnob->populateChoices(options);
    }
    matteKnob->setDefaultValue((int)eEdgeFillMatteSourceAlpha);
    page->addKnob(matteKnob);
    matte = matteKnob;

    KnobBoolPtr premultKnob = AppManager::createKnob<KnobBool>(holder, EffectInstance::tr("Source Premultiplied"));
    premultKnob->setName(kEdgeFillParamSourcePremultiplied);
    premultKnob->setHintToolTip(EffectInstance::tr("Check it when the input's colour is premultiplied by its alpha, as a keyer outputs it: the colour is divided by the alpha before the node uses it. Leave it unchecked for a straight (unpremultiplied) input, whose colour is used as it is."));
    premultKnob->setDefaultValue(false);
    page->addKnob(premultKnob);
    sourcePremultiplied = premultKnob;

    KnobDoublePtr thresholdKnob = AppManager::createKnob<KnobDouble>(holder, EffectInstance::tr("Threshold"));
    thresholdKnob->setName(kEdgeFillParamThreshold);
    thresholdKnob->setHintToolTip(EffectInstance::tr("The matte value at or above which a pixel is solid, with a Softness of 0. 1 keeps only the opaque core, whose colour the background contaminates least; lower it to start at the matte's edge."));
    thresholdKnob->setMinimum(0.);
    thresholdKnob->setMaximum(1.);
    thresholdKnob->setDisplayMinimum(0.);
    thresholdKnob->setDisplayMaximum(1.);
    thresholdKnob->setIncrement(0.01);
    thresholdKnob->setDefaultValue(1.);
    page->addKnob(thresholdKnob);
    threshold = thresholdKnob;

    KnobDoublePtr softnessKnob = AppManager::createKnob<KnobDouble>(holder, EffectInstance::tr("Softness"));
    softnessKnob->setName(kEdgeFillParamSoftness);
    softnessKnob->setHintToolTip(EffectInstance::tr("The width of the ramp from clear to solid, centred on the Threshold: a pixel's solidity rises from 0 to 1 across [Threshold - Softness / 2, Threshold + Softness / 2]. 0 is a step."));
    softnessKnob->setMinimum(0.);
    softnessKnob->setMaximum(1.);
    softnessKnob->setDisplayMinimum(0.);
    softnessKnob->setDisplayMaximum(1.);
    softnessKnob->setIncrement(0.01);
    softnessKnob->setDefaultValue(0.);
    page->addKnob(softnessKnob);
    softness = softnessKnob;

    KnobDoublePtr erodeKnob = AppManager::createKnob<KnobDouble>(holder, EffectInstance::tr("Erode"));
    erodeKnob->setName(kEdgeFillParamErode);
    erodeKnob->setValueRole(eValueRoleSize);
    erodeKnob->setHintToolTip(EffectInstance::tr("Shrinks the solid region by this many pixels before the Threshold applies, so that the solid edge lies further inside the matte, away from contaminated edge pixels. A negative value grows it. Fractional values blend between whole pixels, and the size follows the render scale. The erosion stops at the edge of the region the node works on, so a solid region that touches it is not shrunk from that side. 0 leaves the matte as it is."));
    erodeKnob->setSpatial(true);
    erodeKnob->setMinimum(-1000.);
    erodeKnob->setMaximum(1000.);
    erodeKnob->setDisplayMinimum(-50.);
    erodeKnob->setDisplayMaximum(50.);
    erodeKnob->setIncrement(0.1);
    erodeKnob->setDecimals(1);
    erodeKnob->setDefaultValue(0.);
    page->addKnob(erodeKnob);
    erode = erodeKnob;
}

void
EdgeFillKnobs::createFillExtentKnob(KnobHolder* holder,
                                    const KnobPagePtr& page)
{
    KnobChoicePtr extentKnob = AppManager::createKnob<KnobChoice>(holder, EffectInstance::tr("Fill Extent"));
    extentKnob->setName(kEdgeFillParamFillExtent);
    extentKnob->setHintToolTip(EffectInstance::tr("The region the fill covers, which is the output's region. The whole region is read and filled at once, so a larger one costs more."));
    {
        std::vector<ChoiceOption> options;
        options.push_back(ChoiceOption(kEdgeFillExtentSourceRoD, EffectInstance::tr("Source RoD").toStdString(), EffectInstance::tr("The source's region of definition.").toStdString()));
        options.push_back(ChoiceOption(kEdgeFillExtentSourceRoDAndFormat, EffectInstance::tr("Source RoD And Format").toStdString(), EffectInstance::tr("The source's region of definition together with the project format: the pixels of the format past the source are filled too.").toStdString()));
        extentKnob->populateChoices(options);
    }
    extentKnob->setDefaultValue((int)eEdgeFillExtentSourceRoD);
    page->addKnob(extentKnob);
    fillExtent = extentKnob;
}

void
EdgeFillKnobs::createOutputKnobs(KnobHolder* holder,
                                 const KnobPagePtr& page)
{
    KnobLayerSelectPtr maskKnob = AppManager::createKnob<KnobLayerSelect>(holder, EffectInstance::tr("Edge Mask Layer"));
    maskKnob->setName(kEdgeFillParamEdgeMaskLayer);
    maskKnob->setWithChannelButtons(false);
    maskKnob->setAllowNone(true);
    maskKnob->setAnimationEnabled(false);
    maskKnob->setIsMetadataSlave(true);
    maskKnob->setDefaultValue(maskKnob->encode(kEdgeFillDefaultEdgeMaskLayer, std::vector<std::string>()));
    maskKnob->setHintToolTip(EffectInstance::tr("The layer the edge mask is written to, or None for no mask. The default, edge.mask, is the layer EdgeDetail reads its mask from by default, so EdgeDetail downstream restores the edge detail with no setup. The mask is the source's alpha times one minus the solid weight: the part of the alpha the fill replaces, 0 where the source is fully solid and outside the source's region. Choosing \"New layer...\" creates a project layer. The colour and alpha output are the same either way."));
    page->addKnob(maskKnob);
    edgeMaskLayer = maskKnob;

    // The default only resolves to a plane once the project knows the layer: without it a fresh
    // node would write no mask until the user created edge.mask by hand.
    AppInstancePtr app = holder->getApp();
    ProjectPtr project = app ? app->getProject() : ProjectPtr();
    if (project) {
        std::string error;
        project->addLayer(ImageLayerDesc(kEdgeFillDefaultEdgeMaskLayer, std::vector<std::string>(1, kEdgeFillDefaultEdgeMaskChannel)), LayerRegistryEntry::eOriginPlugin, &error);
    }

    KnobBoolPtr outKnob = AppManager::createKnob<KnobBool>(holder, EffectInstance::tr("Premultiply Output"));
    outKnob->setName(kEdgeFillParamPremultiplyOutput);
    outKnob->setHintToolTip(EffectInstance::tr("Multiply the output colour by the input's alpha: a premultiplied image whose soft edges carry the node's colour. Unchecked, the output colour is straight. The output alpha is the input's either way."));
    outKnob->setDefaultValue(false);
    page->addKnob(outKnob);
    premultiplyOutput = outKnob;
}

void
EdgeFillKnobs::bind(const KnobHolder* holder)
{
    matte = holder->getKnobByNameAndType<KnobChoice>(kEdgeFillParamMatte);
    sourcePremultiplied = holder->getKnobByNameAndType<KnobBool>(kEdgeFillParamSourcePremultiplied);
    threshold = holder->getKnobByNameAndType<KnobDouble>(kEdgeFillParamThreshold);
    softness = holder->getKnobByNameAndType<KnobDouble>(kEdgeFillParamSoftness);
    erode = holder->getKnobByNameAndType<KnobDouble>(kEdgeFillParamErode);
    fillExtent = holder->getKnobByNameAndType<KnobChoice>(kEdgeFillParamFillExtent);
    edgeMaskLayer = holder->getKnobByNameAndType<KnobLayerSelect>(kEdgeFillParamEdgeMaskLayer);
    premultiplyOutput = holder->getKnobByNameAndType<KnobBool>(kEdgeFillParamPremultiplyOutput);
}

bool
EdgeFillKnobs::isEdgeMaskPlane(EffectInstance& effect,
                               int sourceInput,
                               double time,
                               ViewIdx view,
                               const ImageLayerDesc& plane) const
{
    ImageLayerDesc maskLayer;

    return !plane.isColorLayer() && resolveEdgeMaskLayer(effect, sourceInput, time, view, &maskLayer) && (maskLayer.getLayerID() == plane.getLayerID());
}

bool
EdgeFillKnobs::resolveEdgeMaskLayer(EffectInstance& effect,
                                    int sourceInput,
                                    double time,
                                    ViewIdx view,
                                    ImageLayerDesc* layer) const
{
    const KnobLayerSelectPtr knob = edgeMaskLayer.lock();
    const std::string layerID = knob ? knob->getLayer() : std::string();

    if (layerID.empty() || ImageLayerDesc::isColorViewID(layerID) || ImageLayerDesc::isColorLayer(layerID)) {
        return false;
    }
    AppInstancePtr app = effect.getApp();
    ProjectPtr project = app ? app->getProject() : ProjectPtr();
    ImageLayerDesc found;
    if (project && project->findLayer(layerID, &found)) {
        if (found.getNumComponents() < 1) {
            return false;
        }
        *layer = found;

        return true;
    }
    if (sourceInput < 0) {
        return false;
    }
    std::list<ImageLayerDesc> present;
    effect.getPresentLayers(time, view, sourceInput, &present);
    for (const ImageLayerDesc& candidate : present) {
        if ((candidate.getLayerID() == layerID) && (candidate.getNumComponents() > 0)) {
            *layer = candidate;

            return true;
        }
    }

    return false;
}

EdgeFillParams
EdgeFillKnobs::read(const KnobReader& reader) const
{
    EdgeFillParams params;
    const int m = reader.value(matte);

    params.matte = ((m >= (int)eEdgeFillMatteNone) && (m <= (int)eEdgeFillMatteInvertedAlpha)) ? (EdgeFillMatteEnum)m : eEdgeFillMatteSourceAlpha;
    params.sourcePremultiplied = reader.value(sourcePremultiplied);
    params.threshold = std::min(std::max((double)reader.value(threshold), 0.), 1.);
    params.softness = std::min(std::max((double)reader.value(softness), 0.), 1.);
    params.erode = reader.value(erode);
    params.fillExtent = (reader.valueOr(fillExtent, (int)eEdgeFillExtentSourceRoD) == (int)eEdgeFillExtentSourceRoDAndFormat) ? eEdgeFillExtentSourceRoDAndFormat : eEdgeFillExtentSourceRoD;
    params.premultiplyOutput = reader.value(premultiplyOutput);

    return params;
}

std::shared_ptr<EdgeFillMatte>
EdgeFillMatte::fromImage(const ImagePtr& image,
                         const RectI& window)
{
    std::shared_ptr<EdgeFillMatte> result = std::make_shared<EdgeFillMatte>();

    if (image && !PassExec::isFloatImage(image)) {
        return result;
    }
    // From here the input is connected: where it has no pixels it reads 0.
    result->connected = true;
    RectI valid;
    if (!image || !PassExec::intersectRects(image->getBounds(), window, &valid)) {
        return result;
    }
    const int nComps = (int)image->getComponentsCount();
    if ((nComps < 1) || (nComps > 4)) {
        result->connected = false;

        return result;
    }
    const std::size_t rowFloats = (std::size_t)valid.width() * (std::size_t)nComps;

    result->bounds = valid;
    result->nComps = nComps;
    result->pixels.assign(rowFloats * (std::size_t)valid.height(), 0.f);
    Image::ReadAccess access(image.get());
    for (int y = valid.y1; y < valid.y2; ++y) {
        const float* row = (const float*)access.pixelAt(valid.x1, y);
        if (row) {
            std::memcpy(result->pixels.data() + (std::size_t)(y - valid.y1) * rowFloats, row, rowFloats * sizeof(float));
        }
    }

    return result;
}

namespace EdgeFillKit {
float
solidWeight(float value,
            double threshold,
            double softness)
{
    // Every operation in float, in the order of edgeFillSolidWeight() in Kernels/edgefillkit.slang, so
    // that a value lands on the same side of 0 and 1 on the device.
    const float softnessF = (float)softness;

    if (!(softnessF > 0.f)) {
        return (value >= (float)threshold) ? 1.f : 0.f;
    }
    const float lo = (float)(threshold - softness * 0.5);
    const float hi = (float)(threshold + softness * 0.5);

    // The ends are compared first, so that a value at or beyond one gives exactly 0 or 1 whatever
    // the rounding of the ramp between them, and the ramp stays below 1 so that a weight of 1 means
    // exactly value >= hi.
    if (!(value > lo)) {
        return 0.f;
    }
    if (value >= hi) {
        return 1.f;
    }
    const float d = value - lo;
    const float t = d / softnessF;

    return std::min(t, 0x1.fffffep-1f);
}

void
edgeMaskRow(const float* alpha,
            const float* weights,
            int n,
            float* mask)
{
    for (int i = 0; i < n; ++i) {
        mask[i] = alpha[i] * (1.f - weights[i]);
    }
}

void
workingLuma(const AppInstancePtr& app,
            double luma[3])
{
    const double* fallback = ColorMath::acesCgLumaWeights();

    for (int i = 0; i < 3; ++i) {
        luma[i] = fallback[i];
    }
    ProjectPtr project = app ? app->getProject() : ProjectPtr();
    ProjectColorManagementPtr cm = project ? project->getColorManagement() : ProjectColorManagementPtr();
    if (cm) {
        cm->getWorkingLuma(luma);
    }
}

float
matteValue(const EdgeFillMatte& matte,
           bool luminance,
           const double luma[3],
           int x,
           int y)
{
    if ((x < matte.bounds.x1) || (x >= matte.bounds.x2) || (y < matte.bounds.y1) || (y >= matte.bounds.y2)) {
        return 0.f;
    }
    const float* px = matte.pixels.data() + ((std::size_t)(y - matte.bounds.y1) * (std::size_t)matte.bounds.width() + (std::size_t)(x - matte.bounds.x1)) * (std::size_t)matte.nComps;

    if (luminance) {
        if (matte.nComps < 3) {
            return px[0];
        }

        // Float products summed left to right, as edgeFillMattePixelValue() in
        // Kernels/edgefillkit.slang does.
        const float r = (float)luma[0] * px[0];
        const float g = (float)luma[1] * px[1];
        const float b = (float)luma[2] * px[2];
        const float sum = r + g;

        return sum + b;
    }
    if (matte.nComps == 4) {
        return px[3];
    }

    return (matte.nComps == 1) ? px[0] : 0.f;
}

namespace {
    // The matte value of each of n pixels of row y from x1, inverted where the option inverts, for
    // the options that read the source's alpha or a non-empty Matte.
    void
    matteValuesRow(const EdgeFillParams& params,
                   const double luma[3],
                   const float* sourceAlpha,
                   const EdgeFillMatte* matte,
                   int x1,
                   int y,
                   int n,
                   float* values)
    {
        const bool invert = (params.matte == eEdgeFillMatteSourceInvertedAlpha) || (params.matte == eEdgeFillMatteInvertedLuminance) || (params.matte == eEdgeFillMatteInvertedAlpha);

        if ((params.matte == eEdgeFillMatteSourceAlpha) || (params.matte == eEdgeFillMatteSourceInvertedAlpha)) {
            for (int i = 0; i < n; ++i) {
                values[i] = invert ? (1.f - sourceAlpha[i]) : sourceAlpha[i];
            }
            return;
        }
        const bool luminance = (params.matte == eEdgeFillMatteLuminance) || (params.matte == eEdgeFillMatteInvertedLuminance);
        for (int i = 0; i < n; ++i) {
            const float v = matteValue(*matte, luminance, luma, x1 + i, y);
            values[i] = invert ? (1.f - v) : v;
        }
    }

    bool
    hasMatteValues(const EdgeFillParams& params,
                   const EdgeFillMatte* matte)
    {
        if (params.matte == eEdgeFillMatteNone) {
            return false;
        }

        return !edgeFillMatteReadsInput(params.matte) || (matte && (matte->connected || !matte->empty()));
    }
} // anonymous namespace

void
weightsRow(const EdgeFillParams& params,
           const double luma[3],
           const float* sourceAlpha,
           const EdgeFillMatte* matte,
           int x1,
           int y,
           int n,
           float* weights)
{
    if (params.matte == eEdgeFillMatteNone) {
        std::fill(weights, weights + n, 1.f);
        return;
    }
    if (!hasMatteValues(params, matte)) {
        std::fill(weights, weights + n, 0.f);
        return;
    }
    matteValuesRow(params, luma, sourceAlpha, matte, x1, y, n, weights);
    for (int i = 0; i < n; ++i) {
        weights[i] = solidWeight(weights[i], params.threshold, params.softness);
    }
}

bool
forEachRow(int nRows,
           std::size_t pixelsPerRow,
           int nThreads,
           RenderCancellation& cancel,
           const std::function<void(int)>& row)
{
    PassExec::forEachLineChunk(nRows, pixelsPerRow, nThreads, cancel, [&](int first, int end) {
        for (int r = first; r < end; ++r) {
            if ((((r - first) % PassExec::kAbortCheckLines) == 0) && cancel.check()) {
                return;
            }
            row(r);
        }
    });

    return !cancel.check();
}

bool
nearestSeeds(const std::vector<char>& isSeed,
             int width,
             int height,
             std::vector<uint32_t>* seeds,
             int nThreads,
             RenderCancellation& cancel)
{
    const std::size_t n = (std::size_t)width * height;

    seeds->clear();
    if ((uint64_t)n > (uint64_t)UINT32_MAX) {
        return false;
    }
    std::vector<int> columnY(n);

    seeds->assign(n, EdgePushMath::kNoSeed);
    if (!forEachRow(width, (std::size_t)height * 10, nThreads, cancel, [&](int x) {
            std::vector<int> nearest(height);
            std::vector<char> flags(height);
            EdgePushMath::nearestInColumn(height, [&](int y) { return isSeed[(std::size_t)y * width + x] != 0; }, nearest.data(), flags.data());
            for (int y = 0; y < height; ++y) {
                columnY[(std::size_t)y * width + x] = nearest[y];
            }
        })) {
        return false;
    }

    return forEachRow(height, (std::size_t)width * 4, nThreads, cancel, [&](int y) {
        std::vector<int> stackX(width);
        std::vector<int> stackStart(width);
        EdgePushMath::nearestInRow(width, y, columnY.data() + (std::size_t)y * width, stackX.data(), stackStart.data(), seeds->data() + (std::size_t)y * width);
    });
}

void
computeWeights(const EdgeFillParams& params,
               const double luma[3],
               const RectI& window,
               const float* sourceAlpha,
               const EdgeFillMatte* matte,
               std::vector<float>* weights,
               double erodeX,
               double erodeY)
{
    RenderCancellation never([]() { return false; });

    const bool done = computeWeights(params, luma, window, sourceAlpha, matte, weights, erodeX, erodeY, 1, never);

    Q_UNUSED(done);
}

bool
computeWeights(const EdgeFillParams& params,
               const double luma[3],
               const RectI& window,
               const float* sourceAlpha,
               const EdgeFillMatte* matte,
               std::vector<float>* weights,
               double erodeX,
               double erodeY,
               int nThreads,
               RenderCancellation& cancel)
{
    const int width = window.width();
    const int height = window.height();

    weights->assign((std::size_t)std::max(width, 0) * (std::size_t)std::max(height, 0), 0.f);
    if ((width <= 0) || (height <= 0)) {
        return !cancel.check();
    }
    const bool erode = ((erodeX != 0.) || (erodeY != 0.)) && hasMatteValues(params, matte);
    float* w = weights->data();

    if (!forEachRow(height, (std::size_t)width, nThreads, cancel, [&](int row) {
            const std::size_t offset = (std::size_t)row * (std::size_t)width;
            const float* alphaRow = sourceAlpha ? sourceAlpha + offset : nullptr;
            if (erode) {
                matteValuesRow(params, luma, alphaRow, matte, window.x1, window.y1 + row, width, w + offset);
            } else {
                weightsRow(params, luma, alphaRow, matte, window.x1, window.y1 + row, width, w + offset);
            }
        })) {
        return false;
    }
    if (!erode) {
        return true;
    }

    // IErodeDilateKernels::filterPlane() split by rows: the tables of every row, then each
    // filtered row from them, with the same calls in the same order per row.
    const std::size_t pixels = weights->size();
    const bool takeMax = (erodeX < 0.) || (erodeY < 0.);
    const std::vector<float> radiusX((std::size_t)width, (float)std::fabs(erodeX));
    const std::vector<float> radiusY((std::size_t)width, (float)std::fabs(erodeY));
    const int levels = IErodeDilateKernels::levelCount((int)std::ceil(std::max(0.f, radiusX[0])));
    std::vector<float> tables((std::size_t)std::max(0, levels - 1) * pixels);
    std::vector<float> filtered(pixels);

    if (!forEachRow(height, (std::size_t)width * (std::size_t)std::max(1, levels), nThreads, cancel, [&](int row) {
            const std::size_t offset = (std::size_t)row * (std::size_t)width;
            IErodeDilateKernels::buildRowTable(w + offset, width, levels, takeMax, tables.data() + offset, pixels);
        })) {
        return false;
    }
    if (!forEachRow(height, (std::size_t)width, nThreads, cancel, [&](int row) {
            const std::size_t offset = (std::size_t)row * (std::size_t)width;
            IErodeDilateKernels::filterRow(w, tables.data(), width, height, row, 0, width, radiusX.data(), radiusY.data(), true /*disc*/, takeMax, filtered.data() + offset);
        })) {
        return false;
    }

    return forEachRow(height, (std::size_t)width, nThreads, cancel, [&](int row) {
        const std::size_t offset = (std::size_t)row * (std::size_t)width;
        for (int i = 0; i < width; ++i) {
            w[offset + i] = solidWeight(filtered[offset + i], params.threshold, params.softness);
        }
    });
} // computeWeights

void
erodeRadii(const EdgeFillParams& params,
           const RenderScale& scale,
           double par,
           double* erodeX,
           double* erodeY)
{
    const OfxPointD rs = scale.toOfxPointD();

    *erodeX = rs.x * (params.erode / par);
    *erodeY = rs.y * params.erode;
}

bool
joinFillExtent(EffectInstance& effect,
               EdgeFillExtentEnum fillExtent,
               const RenderScale& scale,
               RectI* rod)
{
    if (fillExtent != eEdgeFillExtentSourceRoDAndFormat) {
        return false;
    }
    const AppInstancePtr app = effect.getApp();
    if (!app || !app->getProject()) {
        return false;
    }
    Format format;
    app->getProject()->getProjectDefaultFormat(&format);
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

bool
fillExtentPixels(EffectInstance& effect,
                 double time,
                 ViewIdx view,
                 const RenderScale& scale,
                 RectI* extent)
{
    RectD rod;
    bool isProjectFormat = false;

    if ((effect.getRegionOfDefinition_public(effect.getRenderHash(), time, scale, view, &rod, &isProjectFormat) == eStatusFailed) || rod.isInfinite()) {
        return false;
    }
    const NodeMetadataConstPtr metadata = effect.getRenderMetadata(time, view);
    *extent = rod.toPixelEnclosing(scale, metadata ? metadata->getPixelAspectRatio(-1) : 1.);

    return true;
}

void
wholeExtentRegionsOfInterest(EffectInstance& effect,
                             int sourceInput,
                             int matteInput,
                             bool readsMatte,
                             const RectD& outputRoD,
                             const RectD& renderWindow,
                             RoIMap* ret)
{
    // An infinite extent cannot be read whole; the render then fails, and reads only its window.
    RectD whole = (outputRoD.isInfinite() ? renderWindow : outputRoD);
    whole.merge(renderWindow);
    const EffectInstancePtr source = (sourceInput >= 0) ? effect.getInput(sourceInput) : EffectInstancePtr();
    if (source) {
        RoIMap::iterator found = ret->find(source);
        if (found != ret->end()) {
            found->second = whole;
        }
    }

    const EffectInstancePtr matte = (matteInput >= 0) ? effect.getInput(matteInput) : EffectInstancePtr();
    if (!readsMatte || !matte) {
        return;
    }
    RoIMap::iterator found = ret->find(matte);
    if (found != ret->end()) {
        found->second.merge(whole);
    } else {
        ret->insert(std::make_pair(matte, whole));
    }
}

RectI
wholeExtentInputRoI(const RectI& outputRect)
{
    return RectI(outputRect.x1 - kWholeExtentHalo, outputRect.y1 - kWholeExtentHalo, outputRect.x2 + kWholeExtentHalo, outputRect.y2 + kWholeExtentHalo);
}

bool
sourceColourLayer(EffectInstance& effect,
                  int sourceInput,
                  double time,
                  ViewIdx view,
                  ImageLayerDesc* layer)
{
    if ((sourceInput < 0) || !effect.getInput(sourceInput)) {
        return false;
    }
    if (effect.resolveInputPlaneForRender(sourceInput, time, view, layer, NULL) && layer->isColorLayer()) {
        return true;
    }
    EffectInstance::ComponentsNeededMapPtr needed;
    if (!effect.getThreadLocalNeededComponents(&needed)) {
        // Outside a render action the resolve above names the layer knob's selection, the edge
        // mask layer say; a render plans the input's metadata colour layer beside it.
        ImageLayerDesc metadataLayer;
        ImageLayerDesc pairedLayer;
        const NodeMetadataConstPtr metadata = effect.getRenderMetadata(time, view);
        if (metadata) {
            EffectInstance::getLayersFromMetadata(*metadata, sourceInput, &metadataLayer, &pairedLayer);
        }
        if ((metadataLayer.getNumComponents() < 1) || !metadataLayer.isColorLayer()) {
            return false;
        }
        *layer = metadataLayer;

        return true;
    }
    if (!needed) {
        return false;
    }
    const EffectInstance::ComponentsNeededMap::const_iterator found = needed->find(sourceInput);
    if (found == needed->end()) {
        return false;
    }
    for (const ImageLayerDesc& candidate : found->second) {
        if (candidate.isColorLayer() && (candidate.getNumComponents() > 0)) {
            *layer = candidate;

            return true;
        }
    }

    return false;
}

bool
inputColourLayer(const EffectInstance& effect,
                 int inputNb,
                 double time,
                 ViewIdx view,
                 ImageLayerDesc* layer)
{
    // Resolving only reads knobs, the inputs' layers and the thread's render state.
    return sourceColourLayer(const_cast<EffectInstance&>(effect), inputNb, time, view, layer);
}

std::shared_ptr<const EdgeFillMatte>
readColourMatte(EffectInstance& effect,
                int inputNb,
                double time,
                const RenderScale& mappedScale,
                ViewIdx view,
                const RectI& window)
{
    ImageLayerDesc layer;
    if (!sourceColourLayer(effect, inputNb, time, view, &layer)) {
        return std::shared_ptr<const EdgeFillMatte>();
    }
    RectI roiPixel;
    const ImagePtr image = effect.getImage(inputNb, time, mappedScale, view, NULL, &layer, false /*mapToClipPrefs*/, false /*dontUpscale*/, eStorageModeRAM, NULL, &roiPixel);

    return EdgeFillMatte::fromImage(image, window);
}

void
splitEdgeMaskPlanes(const ImageLayerDesc& maskLayer,
                    const std::list<std::pair<ImageLayerDesc, ImagePtr>>& outputs,
                    std::list<std::pair<ImageLayerDesc, ImagePtr>>* colour,
                    std::list<ImagePtr>* masks)
{
    colour->clear();
    for (const std::pair<ImageLayerDesc, ImagePtr>& output : outputs) {
        if (output.first.getLayerID() == maskLayer.getLayerID()) {
            if (output.second) {
                masks->push_back(output.second);
            }
        } else {
            colour->push_back(output);
        }
    }
}

StatusEnum
writeEdgeMaskPlane(const ImagePtr& dst,
                   const RectI& roi,
                   const RectI& valid,
                   const RectI& extent,
                   const float* weights,
                   const ImagePtr& src)
{
    // The four components a source row is read as: red, green, blue and alpha.
    const int kSourceComps = 4;
    const int kSourceAlpha = 3;

    if (!PassExec::isFloatImage(dst) || !PassExec::isFloatImage(src)) {
        return eStatusFailed;
    }
    RectI area;
    if (!PassExec::intersectRects(roi, dst->getBounds(), &area) || PassExec::isEmptyRect(area)) {
        return eStatusOK;
    }
    const int nComps = (int)dst->getComponentsCount();
    const bool hasFill = weights && src && !PassExec::isEmptyRect(valid);
    const std::size_t width = (std::size_t)(area.x2 - area.x1);
    const std::size_t extentWidth = (std::size_t)extent.width();
    std::unique_ptr<Image::ReadAccess> srcAccess;
    RectI srcBounds;
    int srcNComps = 0;
    if (hasFill) {
        srcAccess.reset(new Image::ReadAccess(src.get()));
        srcBounds = src->getBounds();
        srcNComps = (int)src->getComponentsCount();
    }
    std::vector<float> srcRow(hasFill ? width * kSourceComps : 0);
    std::vector<float> alpha(hasFill ? width : 0);
    std::vector<float> mask(hasFill ? width : 0);
    Image::WriteAccess access(dst.get());

    for (int y = area.y1; y < area.y2; ++y) {
        float* row = (float*)access.pixelAt(area.x1, y);
        if (!row) {
            continue;
        }
        std::fill(row, row + width * (std::size_t)nComps, 0.f);
        const int x1 = std::max(area.x1, valid.x1);
        const int x2 = std::min(area.x2, valid.x2);
        if (!hasFill || (y < valid.y1) || (y >= valid.y2) || (x1 >= x2)) {
            continue;
        }
        const int n = x2 - x1;
        PassExec::readSourceRow(src.get(), srcAccess.get(), srcBounds, srcNComps, x1, y, n, kSourceComps, srcRow.data());
        for (int i = 0; i < n; ++i) {
            alpha[i] = srcRow[(std::size_t)i * kSourceComps + kSourceAlpha];
        }
        const float* rowWeights = weights + (std::size_t)(y - extent.y1) * extentWidth + (std::size_t)(x1 - extent.x1);
        edgeMaskRow(alpha.data(), rowWeights, n, mask.data());
        float* out = row + (std::size_t)(x1 - area.x1) * nComps;
        for (int i = 0; i < n; ++i) {
            for (int c = 0; c < nComps; ++c) {
                out[(std::size_t)i * nComps + c] = mask[i];
            }
        }
    }

    return eStatusOK;
} // writeEdgeMaskPlane

StatusEnum
writeEdgeMaskPlanes(const std::list<ImagePtr>& dsts,
                    const RectI& roi,
                    const RectI& valid,
                    const RectI& extent,
                    const float* weights,
                    const ImagePtr& src)
{
    for (const ImagePtr& dst : dsts) {
        const StatusEnum status = writeEdgeMaskPlane(dst, roi, valid, extent, weights, src);
        if (status != eStatusOK) {
            return status;
        }
    }

    return eStatusOK;
}

bool
processesFourChannels(const std::list<std::pair<ImageLayerDesc, ImagePtr>>& outputs,
                      const std::bitset<4>& processChannels)
{
    const int kNPlanes = 4;
    for (const std::pair<ImageLayerDesc, ImagePtr>& output : outputs) {
        if (output.second && ((int)output.second->getComponentsCount() == kNPlanes) && ((int)PassExec::processedBitsForImage(output.first, kNPlanes, processChannels).count() == kNPlanes)) {
            return true;
        }
    }

    return false;
}

bool
readSourcePlanes(const ImagePtr& src,
                 const RectI& extent,
                 int nThreads,
                 RenderCancellation& cancel,
                 std::vector<float>* planes)
{
    const int kNPlanes = 4;
    const int width = extent.width();
    const std::size_t n = (std::size_t)width * (std::size_t)extent.height();

    planes->assign(n * kNPlanes, 0.f);
    if (!src) {
        return true;
    }
    const Image::ReadAccess access(src.get());
    const RectI bounds = src->getBounds();
    const int srcNComps = (int)src->getComponentsCount();
    float* out = planes->data();

    return forEachRow(extent.height(), (std::size_t)width * kNPlanes, nThreads, cancel, [&](int r) {
        std::vector<float> row((std::size_t)width * kNPlanes);
        PassExec::readSourceRow(src.get(), &access, bounds, srcNComps, extent.x1, extent.y1 + r, width, kNPlanes, row.data());
        const std::size_t first = (std::size_t)r * width;
        for (int i = 0; i < width; ++i) {
            for (int p = 0; p < kNPlanes; ++p) {
                out[(std::size_t)p * n + first + i] = row[(std::size_t)i * kNPlanes + p];
            }
        }
    });
}

namespace {
    // The output rows: w * straight + (1 - w) * fill, times the source's alpha with premultiplyOutput;
    // the source's alpha is kept. Without filled, or unless the four channels are processed, the
    // source passes through.
    std::function<PassRowFn(const PassScratch&)>
    fillWorker(const EdgeFillParams& fill,
               const WholeFrameCache::Result& filled,
               const RectI& extent)
    {
        return [fill, filled, extent](const PassScratch& scratch) -> PassRowFn {
            return [&scratch, fill, filled, extent](int row) {
                const int kNPlanes = 4;
                const int kAlphaPlane = 3;
                if ((scratch.nPlanes != kNPlanes) || !filled || filled->empty()) {
                    return;
                }
                const int y = scratch.rect.y1 + row;
                const int x1 = std::max(scratch.rect.x1, extent.x1);
                const int x2 = std::min(scratch.rect.x2, extent.x2);
                if ((y < extent.y1) || (y >= extent.y2) || (x1 >= x2)) {
                    return;
                }
                const std::size_t extentPixels = (std::size_t)extent.width() * (std::size_t)extent.height();
                const std::size_t offset = (std::size_t)row * scratch.width + (std::size_t)(x1 - scratch.rect.x1);
                const std::size_t at = (std::size_t)(y - extent.y1) * extent.width() + (std::size_t)(x1 - extent.x1);
                const int n = x2 - x1;
                const float* alpha = scratch.plane(0, kAlphaPlane) + offset;
                const float* weights = filled->data() + at;

                for (int p = 0; p < kAlphaPlane; ++p) {
                    float* colour = scratch.plane(0, p) + offset;
                    const float* fillRow = filled->data() + (std::size_t)(p + 1) * extentPixels + at;
                    for (int i = 0; i < n; ++i) {
                        const float w = weights[i];
                        float v;
                        if (w >= 1.f) {
                            v = straightColour(colour[i], alpha[i], fill.sourcePremultiplied);
                        } else if (w > 0.f) {
                            v = w * straightColour(colour[i], alpha[i], fill.sourcePremultiplied) + (1.f - w) * fillRow[i];
                        } else {
                            v = fillRow[i];
                        }
                        colour[i] = fill.premultiplyOutput ? (v * alpha[i]) : v;
                    }
                }
            };
        };
    } // fillWorker
} // anonymous namespace

PassList
compositePasses(const EdgeFillParams& fill,
                const WholeFrameCache::Result& filled,
                const RectI& extent)
{
    PassList list;
    // Past the source its colour and alpha are 0, and the scratch is the window within the region
    // of definition, the fill extent.
    list.edgeMode = EdgeMode::Black;
    list.clipToRegion = true;
    list.scratchSlots = 1;
    list.resultSlot = 0;
    list.passes.push_back(Pass::point(false /*perPlane*/, fillWorker(fill, filled, extent)));

    return list;
}

PassList
wholeExtentPasses()
{
    PassList list = compositePasses(EdgeFillParams());
    Pass halo = Pass::gather(kWholeExtentHalo, kWholeExtentHalo, false /*perPlane*/, std::function<PassRowFn(const PassScratch&)>());

    halo.growX = 0;
    halo.growY = 0;
    list.passes.push_back(std::move(halo));

    return list;
}

#ifdef NATRON_HAVE_GPU
bool
gpuViewHasPixels(const GpuImageView& view)
{
    return view.buffer && !PassExec::isEmptyRect(view.bounds) && (view.nComps >= 1) && (view.rowStrideFloats >= view.bounds.width() * view.nComps);
}

bool
gpuViewFloatIndex(const GpuImageView& view,
                  int x,
                  int y,
                  uint32_t* out)
{
    const uint64_t base = view.byteOffset / sizeof(float);
    const uint64_t index = base + (uint64_t)(y - view.bounds.y1) * (uint64_t)view.rowStrideFloats + (uint64_t)(x - view.bounds.x1) * (uint64_t)view.nComps;
    const uint64_t end = base + (uint64_t)view.bounds.height() * (uint64_t)view.rowStrideFloats;

    if ((index > UINT32_MAX) || (end > UINT32_MAX)) {
        return false;
    }
    *out = (uint32_t)index;

    return true;
}

namespace {
    // Mirror kFlagRamp and kFlagMatteRead in Kernels/edgefillkit_stages.slang.
    const uint32_t kGpuFlagRamp = 1;
    const uint32_t kGpuFlagMatteRead = 2;

    // Mirror kDisc and kTakeMax in Kernels/ierodedilate.slang.
    const uint32_t kGpuErodeDisc = 1;
    const uint32_t kGpuErodeTakeMax = 2;

    // Mirrors EdgeFillKitParams in Kernels/edgefillkit_stages.slang, which has no padding between
    // members.
    struct EdgeFillKitGpuParams {
        int32_t winX1;
        int32_t winY1;
        uint32_t winWidth;
        uint32_t winHeight;
        uint32_t matte;
        uint32_t flags;
        int32_t srcX1;
        int32_t srcY1;
        int32_t srcX2;
        int32_t srcY2;
        uint32_t srcOffset;
        uint32_t srcStride;
        uint32_t srcChannels;
        int32_t alphaComp;
        int32_t outX1;
        int32_t outY1;
        uint32_t outWidth;
        uint32_t outHeight;
        uint32_t dstOffset;
        uint32_t dstStride;
        uint32_t dstChannels;
        int32_t validX1;
        int32_t validY1;
        int32_t validX2;
        int32_t validY2;
    };
    static_assert(sizeof(EdgeFillKitGpuParams) == 100);
    static_assert(offsetof(EdgeFillKitGpuParams, srcX1) == 24);
    static_assert(offsetof(EdgeFillKitGpuParams, outX1) == 56);

    // Mirrors EdgeFillKitConstants in Kernels/edgefillkit_stages.slang.
    struct EdgeFillKitGpuConstants {
        float threshold;
        float lo;
        float hi;
        float softness;
        float lumaR;
        float lumaG;
        float lumaB;
        int32_t matX1;
        int32_t matY1;
        int32_t matX2;
        int32_t matY2;
        uint32_t matOffset;
        uint32_t matStride;
        uint32_t matChannels;
    };
    static_assert(sizeof(EdgeFillKitGpuConstants) == 56);

    // Mirrors MorphParams in Kernels/ierodedilate.slang, as IErodeDilate.cpp's
    // IErodeDilateGpuParams does.
    struct ErodeGpuParams {
        int32_t domX1;
        int32_t domY1;
        uint32_t domWidth;
        uint32_t domHeight;
        uint32_t channels;
        uint32_t comp;
        uint32_t level;
        uint32_t flags;
        int32_t srcX1;
        int32_t srcY1;
        int32_t srcX2;
        int32_t srcY2;
        uint32_t srcOffset;
        uint32_t srcStride;
        int32_t outX1;
        int32_t outY1;
        uint32_t outWidth;
        uint32_t outHeight;
        uint32_t dstOffset;
        uint32_t dstStride;
        uint32_t edgeMode;
    };
    static_assert(sizeof(ErodeGpuParams) == 84);

    // Mirrors MorphConstants in Kernels/ierodedilate.slang.
    struct ErodeGpuConstants {
        uint32_t mapFlags;
        uint32_t mapChannel;
        uint32_t mapChannels;
        uint32_t mapOffset;
        uint32_t mapStride;
        int32_t mapX1;
        int32_t mapY1;
        int32_t mapX2;
        int32_t mapY2;
        float exponent;
        uint32_t remapPad;
        float outside;
        float blackRx;
        float whiteRx;
        float blackRy;
        float whiteRy;
    };
    static_assert(sizeof(ErodeGpuConstants) == 64);

    // The source's fields of p; no alpha when source has no pixels or no component alphaComp.
    bool
    setGpuSource(const GpuImageView& source,
                 int alphaComp,
                 EdgeFillKitGpuParams* p)
    {
        p->alphaComp = -1;
        if (!gpuViewHasPixels(source) || (alphaComp < 0) || (alphaComp >= source.nComps)) {
            return true;
        }
        if (!gpuViewFloatIndex(source, source.bounds.x1, source.bounds.y1, &p->srcOffset)) {
            return false;
        }
        p->srcX1 = source.bounds.x1;
        p->srcY1 = source.bounds.y1;
        p->srcX2 = source.bounds.x2;
        p->srcY2 = source.bounds.y2;
        p->srcStride = (uint32_t)source.rowStrideFloats;
        p->srcChannels = (uint32_t)source.nComps;
        p->alphaComp = alphaComp;

        return true;
    }

    // Every kernel of Kernels/edgefillkit_stages.slang binds these, in this order.
    struct EdgeFillKitGpuBuffers {
        const gpu::GpuBuffer* source = nullptr;
        const gpu::GpuBuffer* matte = nullptr;
        const gpu::GpuBuffer* constants = nullptr;
        const gpu::GpuBuffer* weights = nullptr;
        const gpu::GpuBuffer* out = nullptr;
    };

    bool
    dispatchKit(gpu::GpuRecordContext& ctx,
                gpu::GpuKernelId kernel,
                const EdgeFillKitGpuBuffers& b,
                const EdgeFillKitGpuParams& p,
                uint32_t width,
                uint32_t height)
    {
        if (!width || !height) {
            return true;
        }

        return (bool)ctx.dispatch(kernel, { b.source, b.matte, b.constants, b.weights, b.out }, p, { width, height, 1 });
    }

    // Records the erosion of the matte values in values over window into weights, through
    // ierodedilate.slang's kernels as IErodeDilate records one stage of one component: the radii
    // are the same at every pixel, so the Map is left unread and its value outside, 1, picks them.
    bool
    recordErodeGpu(gpu::GpuRecordContext& ctx,
                   const RectI& window,
                   const gpu::GpuBuffer& values,
                   const gpu::GpuBuffer& weights,
                   double erodeX,
                   double erodeY)
    {
        const uint64_t width = (uint64_t)window.width();
        const uint64_t height = (uint64_t)window.height();
        const float rx = (float)std::fabs(erodeX);
        const float ry = (float)std::fabs(erodeY);
        const int levels = IErodeDilateKernels::levelCount((int)std::ceil(rx));
        const uint64_t workFloats = (uint64_t)std::max(1, levels) * width * height;

        if (workFloats > UINT32_MAX) {
            return false;
        }
        ErodeGpuConstants k {};
        k.exponent = 1.f;
        k.outside = 1.f;
        k.blackRx = rx;
        k.whiteRx = rx;
        k.blackRy = ry;
        k.whiteRy = ry;

        gpu::GpuBuffer* constants = nullptr;
        gpu::GpuBuffer* work = nullptr;
        if (!ctx.scratch(sizeof(k), constants) || !constants || !ctx.scratch(workFloats * sizeof(float), work) || !work) {
            return false;
        }
        if (!ctx.updateBuffer(*constants, 0, std::as_bytes(std::span<const ErodeGpuConstants>(&k, 1)))) {
            return false;
        }

        ErodeGpuParams p {};
        p.domX1 = window.x1;
        p.domY1 = window.y1;
        p.domWidth = (uint32_t)width;
        p.domHeight = (uint32_t)height;
        p.channels = 1;
        p.flags = kGpuErodeDisc | (((erodeX < 0.) || (erodeY < 0.)) ? kGpuErodeTakeMax : 0u);
        p.srcX1 = window.x1;
        p.srcY1 = window.y1;
        p.srcX2 = window.x2;
        p.srcY2 = window.y2;
        p.srcStride = (uint32_t)width;
        p.outX1 = window.x1;
        p.outY1 = window.y1;
        p.outWidth = (uint32_t)width;
        p.outHeight = (uint32_t)height;
        p.dstStride = (uint32_t)width;
        p.edgeMode = gpu::gpuEdgeMode(EdgeMode::Black);

        const std::initializer_list<const gpu::GpuBuffer*> buffers = { &values, constants, constants, work, &weights };
        if (!ctx.dispatch(gpu::GpuKernelId::ierodedilate_load, buffers, p, { p.domWidth, p.domHeight, 1 })) {
            return false;
        }
        ctx.computeBarrier();
        for (int level = 1; level < levels; ++level) {
            p.level = (uint32_t)level;
            if (!ctx.dispatch(gpu::GpuKernelId::ierodedilate_level, buffers, p, { p.domWidth, p.domHeight, 1 })) {
                return false;
            }
            ctx.computeBarrier();
        }

        return (bool)ctx.dispatch(gpu::GpuKernelId::ierodedilate_filter, buffers, p, { p.outWidth, p.outHeight, 1 });
    } // recordErodeGpu
} // anonymous namespace

bool
canErodeOnGpu(double erodeX,
              double erodeY)
{
    return std::ceil(std::max(std::fabs(erodeX), std::fabs(erodeY))) <= (double)kGpuMaxErodeRadius;
}

bool
recordWeightsGpu(gpu::GpuRecordContext& ctx,
                 const EdgeFillParams& params,
                 const double luma[3],
                 const RectI& window,
                 const GpuImageView& source,
                 int alphaComp,
                 const GpuImageView& matte,
                 const gpu::GpuBuffer& weights,
                 double erodeX,
                 double erodeY,
                 bool matteConnected)
{
    const int width = window.width();
    const int height = window.height();

    if ((width <= 0) || (height <= 0)) {
        return true;
    }
    const uint64_t pixels = (uint64_t)width * (uint64_t)height;
    if (pixels > UINT32_MAX) {
        return false;
    }
    // As EdgeFillMatte::fromImage(): more than four components is an empty matte, and a connected
    // Matte with no pixels reads 0 everywhere.
    const bool matteRead = edgeFillMatteReadsInput(params.matte) && gpuViewHasPixels(matte) && (matte.nComps <= 4);
    const bool matteZero = edgeFillMatteReadsInput(params.matte) && matteConnected && !gpuViewHasPixels(matte);
    const bool hasValues = (params.matte != eEdgeFillMatteNone) && (!edgeFillMatteReadsInput(params.matte) || matteRead || matteZero);
    const bool erode = ((erodeX != 0.) || (erodeY != 0.)) && hasValues;
    if (erode && !canErodeOnGpu(erodeX, erodeY)) {
        return false;
    }

    EdgeFillKitGpuConstants k {};
    k.threshold = (float)params.threshold;
    k.lo = (float)(params.threshold - params.softness * 0.5);
    k.hi = (float)(params.threshold + params.softness * 0.5);
    k.softness = (float)params.softness;
    k.lumaR = (float)luma[0];
    k.lumaG = (float)luma[1];
    k.lumaB = (float)luma[2];

    EdgeFillKitGpuParams p {};
    p.winX1 = window.x1;
    p.winY1 = window.y1;
    p.winWidth = (uint32_t)width;
    p.winHeight = (uint32_t)height;
    p.matte = (uint32_t)params.matte;
    p.flags = (erode ? 0u : kGpuFlagRamp) | ((matteRead || matteZero) ? kGpuFlagMatteRead : 0u);
    if (!setGpuSource(source, alphaComp, &p)) {
        return false;
    }
    if (matteRead) {
        if (!gpuViewFloatIndex(matte, matte.bounds.x1, matte.bounds.y1, &k.matOffset)) {
            return false;
        }
        k.matX1 = matte.bounds.x1;
        k.matY1 = matte.bounds.y1;
        k.matX2 = matte.bounds.x2;
        k.matY2 = matte.bounds.y2;
        k.matStride = (uint32_t)matte.rowStrideFloats;
        k.matChannels = (uint32_t)matte.nComps;
    }

    gpu::GpuBuffer* constants = nullptr;
    gpu::GpuBuffer* values = nullptr;
    if (!ctx.scratch(sizeof(k), constants) || !constants) {
        return false;
    }
    if (erode && (!ctx.scratch(pixels * sizeof(float), values) || !values)) {
        return false;
    }
    if (!ctx.updateBuffer(*constants, 0, std::as_bytes(std::span<const EdgeFillKitGpuConstants>(&k, 1)))) {
        return false;
    }

    EdgeFillKitGpuBuffers b;
    b.source = (p.alphaComp >= 0) ? source.buffer : constants;
    b.matte = matteRead ? matte.buffer : constants;
    b.constants = constants;
    b.weights = erode ? values : &weights;
    b.out = constants;
    if (!dispatchKit(ctx, gpu::GpuKernelId::edgefillkit_weight, b, p, p.winWidth, p.winHeight)) {
        return false;
    }
    if (!erode) {
        return true;
    }
    ctx.computeBarrier();
    if (!recordErodeGpu(ctx, window, *values, weights, erodeX, erodeY)) {
        return false;
    }
    ctx.computeBarrier();
    b.weights = &weights;

    return dispatchKit(ctx, gpu::GpuKernelId::edgefillkit_ramp, b, p, p.winWidth, p.winHeight);
} // recordWeightsGpu

bool
recordEdgeMaskGpu(gpu::GpuRecordContext& ctx,
                  const RectI& window,
                  const gpu::GpuBuffer& weights,
                  const GpuImageView& source,
                  int alphaComp,
                  const RectI& valid,
                  const GpuImageView& dst,
                  const RectI& output)
{
    if (PassExec::isEmptyRect(output)) {
        return true;
    }
    if (!dst.buffer || (dst.nComps < 1)) {
        return false;
    }
    EdgeFillKitGpuParams p {};
    p.winX1 = window.x1;
    p.winY1 = window.y1;
    p.winWidth = (uint32_t)std::max(0, window.width());
    p.winHeight = (uint32_t)std::max(0, window.height());
    if (!setGpuSource(source, alphaComp, &p)) {
        return false;
    }
    p.validX1 = std::max(valid.x1, window.x1);
    p.validY1 = std::max(valid.y1, window.y1);
    p.validX2 = std::min(valid.x2, window.x2);
    p.validY2 = std::min(valid.y2, window.y2);
    p.outX1 = output.x1;
    p.outY1 = output.y1;
    p.outWidth = (uint32_t)output.width();
    p.outHeight = (uint32_t)output.height();
    p.dstStride = (uint32_t)dst.rowStrideFloats;
    p.dstChannels = (uint32_t)dst.nComps;
    if (!gpuViewFloatIndex(dst, output.x1, output.y1, &p.dstOffset)) {
        return false;
    }

    EdgeFillKitGpuBuffers b;
    b.source = (p.alphaComp >= 0) ? source.buffer : &weights;
    b.matte = &weights;
    b.constants = &weights;
    b.weights = &weights;
    b.out = dst.buffer;

    return dispatchKit(ctx, gpu::GpuKernelId::edgefillkit_mask, b, p, p.outWidth, p.outHeight);
}
#endif // NATRON_HAVE_GPU
} // namespace EdgeFillKit

NATRON_NAMESPACE_EXIT
