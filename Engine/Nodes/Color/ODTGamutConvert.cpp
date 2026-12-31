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

#include "ODTGamutConvert.h"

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
// The parameter block of ColorMatrixOp in colourutil.slang, which has no padding between members.
struct ODTGamutConvertGpuParams {
    float m[4][4];
    uint32_t flags;
};

static_assert(sizeof(ODTGamutConvertGpuParams) == 68, "must match ColorMatrixOp in colourutil.slang");

// ColorMatrixOp's three-by-three flag: alpha is neither read nor written.
constexpr uint32_t kColorMatrixGpuThreeByThree = 4;
#endif

// Where each menu gamut's primaries and white come from, in CameraColour::Gamut order.
const char* const kGamutSources[CameraColour::kMenuGamutCount] = {
    "CIE 1931 XYZ. The other gamut's white is kept: no chromatic adaptation applies.",
    "CIE 1931 XYZ, with the other gamut's white adapted to D65. With Chromatic Adaptation None it is the same as XYZ.",
    "ACES 2065-1 (SMPTE ST 2065-1): the AP0 primaries and the ACES white.",
    "ACEScg (ACES S-2014-004): the AP1 primaries and the ACES white.",
    "P3D65 (SMPTE EG 432-1): the P3 primaries and the D65 white.",
    "Rec.2020 (ITU-R BT.2020): D65 white.",
    "Rec.709 (ITU-R BT.709): D65 white.",
    "ARRI Wide Gamut 3, from ARRI's ALEXA Log C documentation: D65 white.",
    "ARRI Wide Gamut 4, from ARRI's LogC4 specification (2022): D65 white.",
    "REDWideGamutRGB, from RED's white paper on REDWideGamutRGB and Log3G10: D65 white.",
    "Sony S-Gamut3, from Sony's technical summary for S-Gamut3.Cine/S-Log3 and S-Gamut3/S-Log3: D65 white.",
    "Sony S-Gamut3.Cine, from Sony's technical summary for S-Gamut3.Cine/S-Log3 and S-Gamut3/S-Log3: D65 white.",
    "Panasonic V-Gamut, from Panasonic's V-Log/V-Gamut reference manual: D65 white.",
    "Fujifilm F-Gamut C, from Fujifilm's F-Log2 C data sheet: D65 white.",
    "Blackmagic Wide Gamut, from Blackmagic's Generation 5 Color Science technical reference: D65 white.",
    "FilmLight E-Gamut, from FilmLight's Baselight colour space definitions: D65 white.",
    "FilmLight E-Gamut2, from FilmLight's Baselight colour space definitions: D65 white.",
    "DaVinci Wide Gamut, from Blackmagic's DaVinci Resolve Wide Gamut Intermediate document: D65 white.",
    "Canon Cinema Gamut, from Canon's Cinema Gamut documentation: D65 white.",
    "DJI D-Gamut, from DJI's D-Log and D-Gamut white paper (2017): D65 white.",
    "GoPro Protune Native, as in the HPD OpenColorIO ACES 1.0.3 config: D65 white.",
    "Adobe RGB (1998): D65 white.",
    "P3D60: the P3 primaries and the D60 white of the ACES cinema outputs.",
    "P3DCI (SMPTE RP 431-2): the P3 primaries and the DCI white.",
};

const char* const kAdaptationHints[CameraColour::kAdaptationCount] = {
    "The CAT02 von Kries transform, as the full gamut conversion upstream computes it.",
    "The Bradford von Kries transform.",
    "No adaptation of its own: each side goes through D65 XYZ with fixed matrices, gamuts whose white is not D65 "
    "being carried to it by CAT02, as the simple gamut conversion upstream does. XYZ D65 is then the same as XYZ.",
};

KnobChoicePtr
addGamutKnob(KnobHolder* holder,
             const KnobPagePtr& page,
             const char* name,
             const std::string& label,
             const std::string& hint)
{
    KnobChoicePtr knob = AppManager::createKnob<KnobChoice>(holder, label);

    knob->setName(name);
    knob->setHintToolTip(hint);
    std::vector<ChoiceOption> options;
    for (int g = 0; g < CameraColour::kMenuGamutCount; ++g) {
        const CameraColour::GamutInfo& info = CameraColour::gamutInfo(static_cast<CameraColour::Gamut>(g));
        options.push_back(ChoiceOption(info.id, info.label, EffectInstance::tr(kGamutSources[g]).toStdString()));
    }
    knob->populateChoices(options);
    knob->setDefaultValue(static_cast<int>(CameraColour::Gamut::XYZ));
    knob->setAnimationEnabled(false);
    page->addKnob(knob);

    return knob;
}

CameraColour::Gamut
gamutAt(int index)
{
    if ((index < 0) || (index >= CameraColour::kMenuGamutCount)) {
        return CameraColour::Gamut::XYZ;
    }

    return static_cast<CameraColour::Gamut>(index);
}

CameraColour::Adaptation
adaptationAt(int index)
{
    if ((index < 0) || (index >= CameraColour::kAdaptationCount)) {
        return CameraColour::Adaptation::CAT02;
    }

    return static_cast<CameraColour::Adaptation>(index);
}

bool
isIdentityMatrix(const CameraColour::Mat3f& m)
{
    for (int r = 0; r < 3; ++r) {
        for (int c = 0; c < 3; ++c) {
            if (m[r][c] != ((r == c) ? 1.f : 0.f)) {
                return false;
            }
        }
    }

    return true;
}

} // anonymous namespace

void
ODTGamutConvertOp::createKnobs(KnobHolder* holder,
                               const KnobPagePtr& page)
{
    KnobChoicePtr inKnob = addGamutKnob(holder, page, kODTGamutConvertParamInGamut, EffectInstance::tr("In Gamut").toStdString(), EffectInstance::tr("The gamut the input's RGB channels are in.").toStdString());
    inKnob->setAddNewLine(false);
    inGamut = inKnob;
    outGamut = addGamutKnob(holder, page, kODTGamutConvertParamOutGamut, EffectInstance::tr("Out Gamut").toStdString(), EffectInstance::tr("The gamut the output's RGB channels are converted to.").toStdString());

    KnobBoolPtr invertKnob = AppManager::createKnob<KnobBool>(holder, EffectInstance::tr("Invert").toStdString());
    invertKnob->setName(kODTGamutConvertParamInvert);
    invertKnob->setHintToolTip(EffectInstance::tr("Apply the inverse of the In Gamut to Out Gamut matrix, converting from Out Gamut to In Gamut. "
                                                  "When In Gamut equals Out Gamut the node passes the input through either way.")
                                   .toStdString());
    invertKnob->setDefaultValue(false);
    invertKnob->setAnimationEnabled(false);
    page->addKnob(invertKnob);
    invert = invertKnob;

    KnobChoicePtr adaptationKnob = AppManager::createKnob<KnobChoice>(holder, EffectInstance::tr("Chromatic Adaptation").toStdString());
    adaptationKnob->setName(kODTGamutConvertParamChromaticAdaptation);
    adaptationKnob->setHintToolTip(EffectInstance::tr("How the white of In Gamut is carried to the white of Out Gamut when they differ.").toStdString());
    {
        std::vector<ChoiceOption> options;
        for (int a = 0; a < CameraColour::kAdaptationCount; ++a) {
            const CameraColour::AdaptationInfo& info = CameraColour::adaptationInfo(static_cast<CameraColour::Adaptation>(a));
            options.push_back(ChoiceOption(info.id, info.label, EffectInstance::tr(kAdaptationHints[a]).toStdString()));
        }
        adaptationKnob->populateChoices(options);
    }
    adaptationKnob->setDefaultValue(static_cast<int>(CameraColour::Adaptation::CAT02));
    adaptationKnob->setAnimationEnabled(false);
    page->addKnob(adaptationKnob);
    chromaticAdaptation = adaptationKnob;
}

ODTGamutConvertOp::Params
ODTGamutConvertOp::bake(const KnobReader& reader) const
{
    Params p;

    p.in = gamutAt(reader.value(inGamut));
    p.out = gamutAt(reader.value(outGamut));
    p.invert = reader.value(invert);
    p.adaptation = adaptationAt(reader.value(chromaticAdaptation));
    p.matrix = CameraColour::toFloat(CameraColour::gamutConvertMatrix(p.in, p.out, p.adaptation, p.invert));

    return p;
}

bool
ODTGamutConvertOp::isIdentity(const Params& params) const
{
    return (params.in == params.out) || isIdentityMatrix(params.matrix);
}

void
ODTGamutConvertOp::row(const Params& params,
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
    const float* src = io.src[0];
    float* dst = io.dst;
    for (int x = 0; x < io.width; ++x, src += nComps, dst += nComps) {
        float v[3] = { src[0], src[1], src[2] };
        CameraColour::applyMatrix(params.matrix, v);
        for (int c = 0; c < 3; ++c) {
            if (process[c]) {
                dst[c] = v[c];
            }
        }
    }
}

GpuOpRef
ODTGamutConvertOp::gpu(const Params& params) const
{
#ifdef NATRON_HAVE_GPU
    ODTGamutConvertGpuParams p = {};
    for (int r = 0; r < 3; ++r) {
        for (int c = 0; c < 3; ++c) {
            p.m[r][c] = params.matrix[r][c];
        }
    }
    p.m[3][3] = 1.f;
    p.flags = kColorMatrixGpuThreeByThree;

    return GpuOpRef::compiled((int)gpu::GpuKernelId::colormatrix_wrapped, p);
#else
    Q_UNUSED(params);

    return GpuOpRef::none();
#endif
}

ODTGamutConvert::ODTGamutConvert(NodePtr node)
    : ImageNode<ODTGamutConvertOp>(node)
{
}

ODTGamutConvert::~ODTGamutConvert()
{
}

ODTGamutConvertOp::Params
ODTGamutConvert::bakeGamutConvert(double time,
                                  ViewIdx view) const
{
    return bakeParams(op(), time, view);
}

void
ODTGamutConvert::gamutConvertRow(const ODTGamutConvertOp::Params& params,
                                 const RowIO& io) const
{
    op().row(params, io);
}

void
ODTGamutConvert::addAcceptedComponents(int inputNb,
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
