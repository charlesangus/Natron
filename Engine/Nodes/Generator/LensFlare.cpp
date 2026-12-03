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

#include "LensFlare.h"

#include <cfloat>
#include <climits>
#include <string>
#include <vector>

#include "Engine/AppManager.h"
#include "Engine/ChoiceOption.h"
#include "Engine/EffectInstance.h"
#include "Engine/KnobTypes.h"
#include "Engine/Nodes/Image/PixelKernel.h"

#ifdef NATRON_HAVE_GPU
#include "Engine/Gpu/GpuRecord.h"
#endif

NATRON_NAMESPACE_ENTER

namespace {
std::string
tr(const char* text)
{
    return EffectInstance::tr(text).toStdString();
}

KnobPagePtr
addPage(KnobHolder* holder,
        const char* label)
{
    return AppManager::createKnob<KnobPage>(holder, tr(label));
}

KnobDoublePtr
addDouble(KnobHolder* holder,
          const KnobPagePtr& page,
          const char* name,
          const char* label,
          const char* hint,
          double minimum,
          double displayMaximum,
          double defaultValue,
          int dimensions = 1)
{
    KnobDoublePtr knob = AppManager::createKnob<KnobDouble>(holder, tr(label), dimensions);

    knob->setName(name);
    knob->setHintToolTip(tr(hint));
    for (int d = 0; d < dimensions; ++d) {
        knob->setMinimum(minimum, d);
        knob->setMaximum(DBL_MAX, d);
        knob->setDisplayMinimum(minimum, d);
        knob->setDisplayMaximum(displayMaximum, d);
        knob->setDefaultValue(defaultValue, d);
    }
    page->addKnob(knob);

    return knob;
}

KnobIntPtr
addInt(KnobHolder* holder,
       const KnobPagePtr& page,
       const char* name,
       const char* label,
       const char* hint,
       int minimum,
       int displayMaximum,
       int defaultValue)
{
    KnobIntPtr knob = AppManager::createKnob<KnobInt>(holder, tr(label));

    knob->setName(name);
    knob->setHintToolTip(tr(hint));
    knob->setMinimum(minimum);
    knob->setMaximum(INT_MAX);
    knob->setDisplayMinimum(minimum);
    knob->setDisplayMaximum(displayMaximum);
    knob->setDefaultValue(defaultValue);
    page->addKnob(knob);

    return knob;
}

KnobBoolPtr
addBool(KnobHolder* holder,
        const KnobPagePtr& page,
        const char* name,
        const char* label,
        const char* hint,
        bool defaultValue)
{
    KnobBoolPtr knob = AppManager::createKnob<KnobBool>(holder, tr(label));

    knob->setName(name);
    knob->setHintToolTip(tr(hint));
    knob->setDefaultValue(defaultValue);
    page->addKnob(knob);

    return knob;
}

KnobChoicePtr
addChoice(KnobHolder* holder,
          const KnobPagePtr& page,
          const char* name,
          const char* label,
          const char* hint,
          const std::vector<ChoiceOption>& options,
          int defaultIndex)
{
    KnobChoicePtr knob = AppManager::createKnob<KnobChoice>(holder, tr(label));

    knob->setName(name);
    knob->setHintToolTip(tr(hint));
    knob->populateChoices(options);
    knob->setDefaultValue(defaultIndex);
    page->addKnob(knob);

    return knob;
}
} // anonymous namespace

void
LensFlareOp::createKnobs(KnobHolder* holder,
                         const KnobPagePtr& /*page*/)
{
    const KnobPagePtr lensPage = addPage(holder, "Lens");
    Optics::LensKnobOptions lensOptions;

    lensOptions.defaultLens = kLensFlareDefaultLens;
    lensKnobs = Optics::LensKnobs::create(holder, lensPage, lensOptions);
    {
        KnobDoublePtr knob = addDouble(holder, lensPage, kLensFlareParamSensorSize, "Sensor Size",
                                       "The sensor's width and height in millimetres.", 0.1, 100., 36., 2);
        knob->setDefaultValue(24., 1);
        sensorSize = knob;
    }
    fStop = addDouble(holder, lensPage, kLensFlareParamFStop, "F Stop",
                      "The lens's f-number: the ratio of its focal length to the aperture's diameter.", 0.1, 32., 2.8);

    const KnobPagePtr tracePage = addPage(holder, "Raytracing");
    wavelengths = addInt(holder, tracePage, kLensFlareParamWavelengths, "Wavelengths",
                         "How many wavelengths are traced through the lens for each light.", 1, 16, 5);
    subWavelengths = addInt(holder, tracePage, kLensFlareParamSubWavelengths, "Sub Wavelengths",
                            "How many extra wavelengths are traced around each wavelength.", 1, 8, 1);
    minDivisions = addInt(holder, tracePage, kLensFlareParamMinDivisions, "Min Divisions",
                          "The fewest divisions of the entrance pupil's grid a ghost is traced with.", 1, 64, 16);
    maxDivisions = addInt(holder, tracePage, kLensFlareParamMaxDivisions, "Max Divisions",
                          "The most divisions of the entrance pupil's grid a ghost is traced with.", 1, 256, 64);
    minArea = addDouble(holder, tracePage, kLensFlareParamMinArea, "Min Area",
                        "The smallest area a traced triangle brightens by: a collapsing triangle's area is floored here.", 0., 1., 0.01);
    minSliver = addDouble(holder, tracePage, kLensFlareParamMinSliver, "Min Sliver",
                          "Triangles thinner than this fade out, which hides slivers.", 0., 1., 0.1);
    cullPercentage = addDouble(holder, tracePage, kLensFlareParamCullPercentage, "Cull Percentage",
                               "Ghosts whose brightness is below this percentage of the brightest are skipped.", 0., 100., 0.5);
    {
        std::vector<ChoiceOption> options;
        options.push_back(ChoiceOption(kLensFlareSupersamplingNone, tr("None"), tr("Renders at the output's resolution.")));
        options.push_back(ChoiceOption(kLensFlareSupersampling2x, tr("2x"), tr("Renders at twice the output's resolution in each direction and averages down.")));
        supersampling = addChoice(holder, tracePage, kLensFlareParamSupersampling, "Supersampling",
                                  "Renders larger and averages down, which smooths the ghosts' edges.", options, 0);
    }
    isolateGhost = addBool(holder, tracePage, kLensFlareParamIsolateGhost, "Isolate Ghost",
                           "Renders only the ghost the Ghost knob names.", false);
    ghost = addInt(holder, tracePage, kLensFlareParamGhost, "Ghost",
                   "The number of the ghost Isolate Ghost renders.", 0, 100, 0);
    wireframe = addBool(holder, tracePage, kLensFlareParamWireframe, "Wireframe",
                        "Draws the traced triangles' edges.", false);

    const KnobPagePtr ghostPage = addPage(holder, "Ghost");
    ghostAperture = Optics::ApertureKnobs::create(holder, ghostPage, kLensFlareGhostAperturePrefix, "Ghost Aperture");
    if (KnobIPtr blades = holder->getKnobByName(std::string(kLensFlareGhostAperturePrefix) + "Blades")) {
        if (KnobInt* bladeKnob = dynamic_cast<KnobInt*>(blades.get())) {
            bladeKnob->setDefaultValue(kLensFlareDefaultGhostBlades);
        }
    }
    ghostDistance = addDouble(holder, ghostPage, kLensFlareParamGhostDistance, "Ghost Distance",
                              "How far from the lens the ghost aperture sits, in multiples of the lens's length.", 0., 10., 2.);
    ghostVignette = addDouble(holder, ghostPage, kLensFlareParamGhostVignette, "Ghost Vignette",
                              "How much the ghost aperture's edge darkens the rays that reach it.", 0., 1., 0.1);
    {
        std::vector<ChoiceOption> options;
        for (const char* size : { "256", "512", "1024", "2048", "4096" }) {
            options.push_back(ChoiceOption(size, size, ""));
        }
        ghostResolution = addChoice(holder, ghostPage, kLensFlareParamGhostResolution, "Ghost Resolution",
                                    "The resolution in pixels of the ghost aperture's image.", options, 2);
    }
} // LensFlareOp::createKnobs

LensFlareOp::Params
LensFlareOp::bake(const KnobReader& reader) const
{
    Params params;

    params.sensorWidth = reader.valueOr(sensorSize, 36., 0);
    params.sensorHeight = reader.valueOr(sensorSize, 24., 1);
    params.fStop = reader.valueOr(fStop, 2.8);
    params.wavelengths = reader.valueOr(wavelengths, 5);
    params.subWavelengths = reader.valueOr(subWavelengths, 1);
    params.minDivisions = reader.valueOr(minDivisions, 16);
    params.maxDivisions = reader.valueOr(maxDivisions, 64);
    params.minArea = reader.valueOr(minArea, 0.01);
    params.minSliver = reader.valueOr(minSliver, 0.1);
    params.cullPercentage = reader.valueOr(cullPercentage, 0.5);
    params.supersample = reader.valueOr(supersampling, 0) == 1;
    params.isolateGhost = reader.valueOr(isolateGhost, false);
    params.ghost = reader.valueOr(ghost, 0);
    params.wireframe = reader.valueOr(wireframe, false);
    params.ghostDistance = reader.valueOr(ghostDistance, 2.);
    params.ghostVignette = reader.valueOr(ghostVignette, 0.1);
    params.ghostResolution = 256 << reader.valueOr(ghostResolution, 2);

    return params;
}

bool
LensFlareOp::isIdentity(const Params& /*params*/) const
{
    return false;
}

void
LensFlareOp::row(const Params& /*params*/,
                 const RowIO& io) const
{
    const GeneratorRowChannels channels(io);
    const float black[4] = { 0.f, 0.f, 0.f, 0.f };
    float* dst = io.dst;

    for (int x = 0; x < io.width; ++x, dst += io.nComps) {
        channels.write(black, dst);
    }
}

GpuOpRef
LensFlareOp::gpu(const Params& /*params*/) const
{
    return GpuOpRef::none();
}

bool
LensFlareOp::knobChanged(KnobI* k) const
{
    return lensKnobs.knobChanged(k);
}

NATRON_NAMESPACE_EXIT
