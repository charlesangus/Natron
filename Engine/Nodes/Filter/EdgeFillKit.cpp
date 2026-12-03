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
#include <cmath>
#include <cstddef>
#include <cstring>
#include <list>
#include <string>

#include "Engine/AppInstance.h"
#include "Engine/AppManager.h"
#include "Engine/ChoiceOption.h"
#include "Engine/EffectInstance.h"
#include "Engine/Image.h"
#include "Engine/ImageLayerDesc.h"
#include "Engine/KnobLayerSelect.h"
#include "Engine/Nodes/Filter/IErodeDilate.h"
#include "Engine/Nodes/Image/ColorMath.h"
#include "Engine/Nodes/Image/PassExecutor.h"
#include "Engine/Nodes/KnobReader.h"
#include "Engine/Nodes/NativeEffectBase.h"
#include "Engine/Project.h"
#include "Engine/ProjectColorManagement.h"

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
    premultKnob->setHintToolTip(EffectInstance::tr("Check it when the input's colour is premultiplied by its alpha, as a keyer outputs it: the colour is divided by the alpha before it is filled. Leave it unchecked for a straight (unpremultiplied) input, whose colour is filled as it is."));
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
    erodeKnob->setHintToolTip(EffectInstance::tr("Shrinks the solid region by this many pixels before the Threshold applies, so that the colour is taken from further inside the matte, away from contaminated edge pixels. A negative value grows it. Fractional values blend between whole pixels, and the size follows the render scale. 0 leaves the matte as it is."));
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
    maskKnob->setDefaultValue(maskKnob->encode(std::string(), std::vector<std::string>()));
    maskKnob->setHintToolTip(EffectInstance::tr("The layer the edge mask is written to, or None for no mask. The mask is the source's alpha times one minus the solid weight: the part of the alpha the fill replaces, 0 where the source is fully solid and outside the source's region. Choosing \"New layer...\" creates a project layer. The colour and alpha output are the same either way."));
    page->addKnob(maskKnob);
    edgeMaskLayer = maskKnob;

    KnobBoolPtr outKnob = AppManager::createKnob<KnobBool>(holder, EffectInstance::tr("Premultiply Output"));
    outKnob->setName(kEdgeFillParamPremultiplyOutput);
    outKnob->setHintToolTip(EffectInstance::tr("Multiply the filled colour by the input's alpha: a premultiplied image whose soft edges carry the filled colour. Unchecked, the output colour is the filled colour, straight. The output alpha is the input's either way."));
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
    params.fillExtent = (reader.value(fillExtent) == (int)eEdgeFillExtentSourceRoDAndFormat) ? eEdgeFillExtentSourceRoDAndFormat : eEdgeFillExtentSourceRoD;
    params.premultiplyOutput = reader.value(premultiplyOutput);

    return params;
}

std::shared_ptr<EdgeFillMatte>
EdgeFillMatte::fromImage(const ImagePtr& image,
                         const RectI& window)
{
    std::shared_ptr<EdgeFillMatte> result = std::make_shared<EdgeFillMatte>();

    if (!image || !PassExec::isFloatImage(image)) {
        return result;
    }
    RectI valid;
    if (!PassExec::intersectRects(image->getBounds(), window, &valid)) {
        return result;
    }
    const int nComps = (int)image->getComponentsCount();
    if ((nComps < 1) || (nComps > 4)) {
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
    if (softness <= 0.) {
        return (value >= (float)threshold) ? 1.f : 0.f;
    }
    const double lo = threshold - softness * 0.5;
    const double t = ((double)value - lo) / softness;

    if (!(t > 0.)) {
        return 0.f;
    }

    return (t >= 1.) ? 1.f : (float)t;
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

namespace {
    // The Matte's luminance or alpha at a pixel: the luma of red, green and blue from three
    // components, the first component from fewer; the alpha is the fourth component of four, the
    // first of a single one, and 0 for two or three, which carry none.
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

            return (float)(luma[0] * px[0] + luma[1] * px[1] + luma[2] * px[2]);
        }
        if (matte.nComps == 4) {
            return px[3];
        }

        return (matte.nComps == 1) ? px[0] : 0.f;
    }
} // anonymous namespace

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

        return !edgeFillMatteReadsInput(params.matte) || (matte && !matte->empty());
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
} // namespace EdgeFillKit

NATRON_NAMESPACE_EXIT
