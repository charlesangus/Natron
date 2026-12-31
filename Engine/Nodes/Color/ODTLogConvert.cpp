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

#include "ODTLogConvert.h"

#include <algorithm>
#include <cstdint>
#include <string>
#include <vector>

#include "Engine/AppManager.h"
#include "Engine/ChoiceOption.h"
#include "Engine/KnobTypes.h"
#ifdef NATRON_HAVE_GPU
#include "Engine/Gpu/GpuRecord.h"
#endif

NATRON_NAMESPACE_ENTER

namespace {

#ifdef NATRON_HAVE_GPU
// The parameter block of LogConvertOp in odtconvertnodes.slang.
struct ODTLogConvertGpuParams {
    uint32_t curve;
    uint32_t decode;
};

static_assert(sizeof(ODTLogConvertGpuParams) == 8, "must match LogConvertOp in odtconvertnodes.slang");
#endif

CameraColour::Curve
curveAt(int index)
{
    if ((index < 0) || (index >= CameraColour::kCurveCount)) {
        return CameraColour::Curve::ACEScc;
    }

    return static_cast<CameraColour::Curve>(index);
}

} // anonymous namespace

void
ODTLogConvertOp::createKnobs(KnobHolder* holder,
                             const KnobPagePtr& page)
{
    KnobChoicePtr curveKnob = AppManager::createKnob<KnobChoice>(holder, EffectInstance::tr("Curve").toStdString());

    curveKnob->setName(kODTLogConvertParamCurve);
    curveKnob->setHintToolTip(EffectInstance::tr("The camera log curve to encode with, or to decode with Invert.").toStdString());
    {
        std::vector<ChoiceOption> options;
        for (int c = 0; c < CameraColour::kCurveCount; ++c) {
            const CameraColour::CurveInfo& info = CameraColour::curveInfo(static_cast<CameraColour::Curve>(c));
            options.push_back(ChoiceOption(info.id, info.label, info.source));
        }
        curveKnob->populateChoices(options);
    }
    curveKnob->setDefaultValue(static_cast<int>(CameraColour::Curve::ACEScc));
    curveKnob->setAnimationEnabled(false);
    curveKnob->setAddNewLine(false);
    page->addKnob(curveKnob);
    curve = curveKnob;

    KnobBoolPtr invertKnob = AppManager::createKnob<KnobBool>(holder, EffectInstance::tr("Invert").toStdString());
    invertKnob->setName(kODTLogConvertParamInvert);
    invertKnob->setHintToolTip(EffectInstance::tr("Off encodes linear to log; on decodes log to linear.").toStdString());
    invertKnob->setDefaultValue(false);
    invertKnob->setAnimationEnabled(false);
    page->addKnob(invertKnob);
    invert = invertKnob;
}

ODTLogConvertOp::Params
ODTLogConvertOp::bake(const KnobReader& reader) const
{
    Params p;

    p.curve = curveAt(reader.value(curve));
    p.decode = reader.value(invert);
    p.fn = p.decode ? CameraColour::decoder(p.curve) : CameraColour::encoder(p.curve);

    return p;
}

bool
ODTLogConvertOp::isIdentity(const Params& /*params*/) const
{
    return false;
}

void
ODTLogConvertOp::row(const Params& params,
                     const RowIO& io) const
{
    const int nComps = io.nComps;
    // addAcceptedComponents() admits RGB and RGBA only; a narrower pixel has no colour to convert.
    if (nComps < 3) {
        std::copy(io.src[0], io.src[0] + io.width * nComps, io.dst);

        return;
    }
    bool process[3] = { false, false, false };

    for (int c = 0; c < 3; ++c) {
        process[c] = io.channels[pixelKernelChannelBit(nComps, c)];
    }
    const CameraColour::CurveFn fn = params.fn;
    const float* src = io.src[0];
    float* dst = io.dst;
    for (int x = 0; x < io.width; ++x, src += nComps, dst += nComps) {
        for (int c = 0; c < 3; ++c) {
            if (process[c]) {
                dst[c] = fn(src[c]);
            }
        }
    }
}

GpuOpRef
ODTLogConvertOp::gpu(const Params& params) const
{
#ifdef NATRON_HAVE_GPU
    ODTLogConvertGpuParams p = {};
    p.curve = static_cast<uint32_t>(params.curve);
    p.decode = params.decode ? 1u : 0u;

    return GpuOpRef::compiled((int)gpu::GpuKernelId::odtlogconvert_wrapped, p);
#else
    Q_UNUSED(params);

    return GpuOpRef::none();
#endif
}

ODTLogConvert::ODTLogConvert(NodePtr node)
    : ImageNode<ODTLogConvertOp>(node)
{
}

ODTLogConvert::~ODTLogConvert()
{
}

ODTLogConvertOp::Params
ODTLogConvert::bakeLogConvert(double time,
                              ViewIdx view) const
{
    return bakeParams(op(), time, view);
}

void
ODTLogConvert::logConvertRow(const ODTLogConvertOp::Params& params,
                             const RowIO& io) const
{
    op().row(params, io);
}

void
ODTLogConvert::addAcceptedComponents(int inputNb,
                                     std::list<ImageLayerDesc>* comps)
{
    if (isInputMask(inputNb)) {
        StagedImageEffect::addAcceptedComponents(inputNb, comps);

        return;
    }
    comps->push_back(ImageLayerDesc::getRGBAComponents());
    comps->push_back(ImageLayerDesc::getRGBComponents());
}

NATRON_NAMESPACE_EXIT
