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

#include <algorithm>
#include <any>
#include <array>
#include <atomic>
#include <cfloat>
#include <chrono>
#include <climits>
#include <cmath>
#include <condition_variable>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <limits>
#include <list>
#include <map>
#include <memory>
#include <mutex>
#include <numbers>
#include <random>
#include <set>
#include <sstream>
#include <stdexcept>
#include <string>
#include <utility>
#include <variant>
#include <vector>

#include <QtCore/QTimer>

#include "Engine/AppInstance.h"
#include "Engine/AppManager.h"
#include "Engine/ChoiceOption.h"
#include "Engine/ContentHasher.h"
#include "Engine/EffectInstance.h"
#include "Engine/Image.h"
#include "Engine/ImageLayerDesc.h"
#include "Engine/Knob.h"
#include "Engine/KnobFile.h"
#include "Engine/KnobTypes.h"
#include "Engine/MemoryInfo.h"
#include "Engine/Node.h"
#include "Engine/NodeMetadata.h"
#include "Engine/Nodes/Generator/LensFlareDiagram.h"
#include "Engine/Nodes/Generator/LensFlareGhostImage.h"
#include "Engine/Nodes/Generator/LensFlareGhosts.h"
#include "Engine/Nodes/Generator/LensFlareRaster.h"
#include "Engine/Nodes/Generator/LensFlareStarburst.h"
#include "Engine/Nodes/Image/GpuRender.h"
#include "Engine/Nodes/Image/PassExecutor.h"
#include "Engine/Nodes/Image/PixelKernel.h"
#include "Engine/Nodes/Image/StagePlan.h"
#include "Engine/Nodes/Image/WholeFrame.h"
#include "Engine/Nodes/KnobReader.h"
#include "Engine/Nodes/NativeEffectBase.h"
#include "Engine/Optics/Aperture.h"
#include "Engine/Optics/Coating.h"
#include "Engine/Optics/Glass.h"
#include "Engine/Optics/Paraxial.h"
#include "Engine/Optics/Spectral.h"
#include "Engine/Optics/Trace.h"
#include "Engine/PoolParallelFor.h"
#include "Engine/Project.h"
#include "Engine/ProjectColorManagement.h"
#include "Engine/RenderScale.h"
#include "Engine/Settings.h"
#include "Engine/UndoCommand.h"
#include "Engine/UndoRecorder.h"
#include "Serialization/KnobSerialization.h"
#include "Serialization/NodeSerialization.h"

#ifdef NATRON_HAVE_GPU
#include "Engine/Gpu/GpuAperture.h"
#include "Engine/Gpu/GpuBuffer.h"
#include "Engine/Gpu/GpuDevice.h"
#include "Engine/Gpu/GpuLensFlare.h"
#include "Engine/Gpu/GpuRecord.h"
#include "Engine/Gpu/GpuRuntime.h"
#include "Engine/GpuContext.h"
#endif

NATRON_NAMESPACE_ENTER

/**
 * @brief A light's knob values as they were, to bring the light back as it was after it is
 * deleted: values, animation and expressions, keyed by the suffix of each knob's name.
 **/
struct LensFlareLightSnapshot {
    struct Value {
        std::string suffix;
        KnobIPtr values;
        std::vector<std::string> expressions;
        std::vector<bool> expressionsHaveRet;
    };

    int number = 0;
    std::vector<Value> values;
};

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

constexpr double kStarburstIntensityDefault = 5000.;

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
std::string
formatNumber(double value)
{
    std::ostringstream out;

    out << value;

    return out.str();
}

// The surfaces a coating can be drawn for: generateCoatings leaves the stop and any surface with
// the same medium on both sides without one, whatever the ranges.
std::vector<bool>
coatableSurfaces(const Optics::Prescription& lens)
{
    const std::vector<Optics::Coating> probe = Optics::generateCoatings(lens, 0, { 500., 500. }, { 2., 2. });
    std::vector<bool> out(probe.size());

    for (std::size_t i = 0; i < probe.size(); ++i) {
        out[i] = probe[i].present();
    }

    return out;
}

std::vector<std::pair<const char*, KnobIPtr>>
valueKnobsOf(const LensFlareOp::LightKnobs& light)
{
    return {
        { kLensFlareLightEnabledSuffix, light.enabled.lock() },
        { kLensFlareLightPositionSuffix, light.position.lock() },
        { kLensFlareLightIntensitySuffix, light.intensity.lock() },
        { kLensFlareLightIlluminantSuffix, light.illuminant.lock() },
        { kLensFlareLightTintSuffix, light.tint.lock() },
    };
}

// The positive numbers text lists, separated by white space, in increasing order and once each.
std::vector<int>
parseLightList(const std::string& text)
{
    std::set<int> numbers;
    std::istringstream in(text);
    std::string word;

    while (in >> word) {
        char* end = NULL;
        const long number = std::strtol(word.c_str(), &end, 10);
        if (end && (*end == '\0') && (number > 0) && (number <= INT_MAX)) {
            numbers.insert((int)number);
        }
    }

    return std::vector<int>(numbers.begin(), numbers.end());
}

NodePtr
nodeOf(KnobHolder* holder)
{
    EffectInstance* effect = dynamic_cast<EffectInstance*>(holder);

    return effect ? effect->getNode() : NodePtr();
}
} // anonymous namespace

/**
 * @brief Undoes an Add Light or a Remove Light press: the lights it deleted come back with the
 * values they had, the lights it created go.
 **/
class LensFlareLightsCommand
    : public UndoCommand {
public:
    LensFlareLightsCommand(const EffectInstancePtr& effect,
                           LensFlareOp* op,
                           const std::vector<LensFlareLightSnapshot>& removed,
                           const std::vector<LensFlareLightSnapshot>& added,
                           const std::string& text)
        : UndoCommand(text)
        , _effect(effect)
        , _op(op)
        , _removed(removed)
        , _added(added)
    {
    }

    virtual void redo() OVERRIDE FINAL
    {
        apply(_removed, _added);
    }

    virtual void undo() OVERRIDE FINAL
    {
        apply(_added, _removed);
    }

private:
    void apply(const std::vector<LensFlareLightSnapshot>& gone,
               const std::vector<LensFlareLightSnapshot>& back)
    {
        // The op lives inside the effect.
        EffectInstancePtr effect = _effect.lock();
        if (!effect) {
            return;
        }
        for (const LensFlareLightSnapshot& snapshot : gone) {
            _op->deleteLight(snapshot.number);
        }
        for (const LensFlareLightSnapshot& snapshot : back) {
            _op->restoreLight(snapshot);
        }
        _op->writeLightList();
        _op->lightsChanged();
    }

    EffectInstanceWPtr _effect;
    LensFlareOp* _op;
    std::vector<LensFlareLightSnapshot> _removed;
    std::vector<LensFlareLightSnapshot> _added;
};

void
LensFlareOp::createKnobs(KnobHolder* holder,
                         const KnobPagePtr& page)
{
    effectHolder = holder;
    lightPage = page;
    {
        std::vector<ChoiceOption> options;
        options.push_back(ChoiceOption(kLensFlareOutputComp, tr("Comp"), tr("The ghosts plus the starbursts.")));
        options.push_back(ChoiceOption(kLensFlareOutputFlare, tr("Flare"), tr("The ghosts alone.")));
        options.push_back(ChoiceOption(kLensFlareOutputStarburst, tr("Starburst"), tr("The starbursts alone.")));
        options.push_back(ChoiceOption(kLensFlareOutputGhost, tr("Ghost"), tr("The diffracted ghost aperture image every ghost is shaped by, at Ghost Resolution, centred in the format.")));
        options.push_back(ChoiceOption(kLensFlareOutputGhostAperture, tr("Ghost Aperture"), tr("The ghost aperture's mask at Ghost Resolution, centred in the format.")));
        options.push_back(ChoiceOption(kLensFlareOutputStarburstAperture, tr("Starburst Aperture"), tr("The starburst aperture's mask at Starburst Resolution, centred in the format, without the light's parallax.")));
        options.push_back(ChoiceOption(kLensFlareOutputDiagram, tr("Diagram"), tr("A cross-section of the lens with the rays of the ghost the Ghost knob names, at Diagram Size from the origin.")));
        output = addChoice(holder, page, kLensFlareParamOutput, "Output",
                           "What RGBA shows. The flare, starburst, ghost, ghostAperture and starburstAperture layers carry the same images whatever this shows, each rendered only when something reads it, but every layer shares the region of definition this sets: an aperture square or the diagram crops the others, and the format crops an image larger than it.", options, eLensFlareOutputComp);
    }
    lightSize = addDouble(holder, page, kLensFlareParamLightSize, "Light Size",
                          "The angular radius of every light in degrees, which blurs each ghost by the image of the light's disc: a ghost that focuses a point light to a thin line, as an anamorphic lens's streaks do, gains the height a real light's size gives it. 0 draws point lights. A USD light with a shape uses the angle its shape spans instead.", 0., 10., 0.);
    {
        KnobButtonPtr button = AppManager::createKnob<KnobButton>(holder, tr("Add Light"));
        button->setName(kLensFlareParamAddLight);
        button->setHintToolTip(tr("Adds a light, numbered one past the highest."));
        button->setEvaluateOnChange(false);
        page->addKnob(button);
        addLightButton = button;
    }
    {
        KnobStringPtr list = AppManager::createKnob<KnobString>(holder, tr("Lights"));
        list->setName(kLensFlareParamLights);
        list->setHintToolTip(tr("The numbers of the lights, separated by spaces. Add Light and the Remove Light buttons keep it up to date; "
                                "a project is loaded with the lights it lists."));
        list->setAnimationEnabled(false);
        list->setSecretByDefault(true);
        list->setDefaultValue("1");
        page->addKnob(list);
        lightList = list;
    }
    createLight(1);

    const KnobPagePtr lensPage = addPage(holder, "Lens");
    Optics::LensKnobOptions lensOptions;

    lensOptions.defaultLens = kLensFlareDefaultLens;
    lensKnobs = Optics::LensKnobs::create(holder, lensPage, lensOptions);
    lensKnobs.setPreviewSettings([holder](const KnobReader& reader) -> std::any {
        if (LensFlare* flare = dynamic_cast<LensFlare*>(holder)) {
            return std::any(flare->previewSettings(reader.time(), reader.view()));
        }

        return std::any();
    });
    {
        KnobDoublePtr knob = addDouble(holder, lensPage, kLensFlareParamSensorSize, "Sensor Size",
                                       "The sensor's width and height in millimetres. Only the width is used: the film's height follows the format's aspect ratio, "
                                       "so the image is never stretched.",
                                       0.1, 100., 36., 2);
        knob->setDefaultValue(24., 1);
        sensorSize = knob;
    }
    fStop = addDouble(holder, lensPage, kLensFlareParamFStop, "F Stop",
                      "The lens's f-number: the ratio of its focal length to the aperture's diameter.", 0.1, 32., 2.8);

    coatingSeed = addInt(holder, lensPage, kLensFlareParamCoatingSeed, "Coating Seed",
                         "Seeds the coatings: the same seed and ranges give the same coatings for a lens.", 0, 1000, 0);
    {
        KnobButtonPtr button = AppManager::createKnob<KnobButton>(holder, tr("Randomize Coatings"));
        button->setName(kLensFlareParamRandomizeCoatings);
        button->setHintToolTip(tr("Picks a new Coating Seed, which fills the coatings again."));
        button->setEvaluateOnChange(false);
        lensPage->addKnob(button);
        randomizeCoatings = button;
    }
    {
        KnobDoublePtr knob = addDouble(holder, lensPage, kLensFlareParamCoatingWavelengthRange, "Coating Wavelength Range",
                                       "The range in nanometres the wavelengths the coatings are designed for are drawn from.", 1., 1000., 390., 2);
        knob->setDefaultValue(730., 1);
        coatingWavelengthRange = knob;
    }
    {
        KnobDoublePtr knob = addDouble(holder, lensPage, kLensFlareParamCoatingIorRange, "Coating Ior Range",
                                       "The range the coatings' refractive indices are drawn from.", 1., 3., 1.38, 2);
        knob->setDefaultValue(2.2, 1);
        coatingIorRange = knob;
    }
    {
        KnobCoatingsPtr table = AppManager::createKnob<KnobCoatings>(holder, tr("Coatings"));
        table->setName(kLensFlareParamCoatings);
        table->setHintToolTip(tr("The anti-reflection coating of each surface that has one: the wavelength in nanometres it is a quarter wave thick for and its "
                                 "refractive index. Edits are kept until the lens, the seed or a range changes."));
        lensPage->addKnob(table);
        coatingTable = table;
    }
    {
        KnobStringPtr source = AppManager::createKnob<KnobString>(holder, tr("Coating Source"));
        source->setName(kLensFlareParamCoatingSource);
        source->setHintToolTip(tr("The lens, seed and ranges the coatings were last filled for."));
        source->setAnimationEnabled(false);
        source->setSecretByDefault(true);
        source->setEvaluateOnChange(false);
        lensPage->addKnob(source);
        coatingSource = source;
    }

    const KnobPagePtr tracePage = addPage(holder, "Raytracing");
    wavelengths = addInt(holder, tracePage, kLensFlareParamWavelengths, "Wavelengths",
                         "How many wavelengths are traced through the lens for each light.", 1, 16, 5);
    subWavelengths = addInt(holder, tracePage, kLensFlareParamSubWavelengths, "Sub Wavelengths",
                            "How many samples are interpolated between neighbouring traced wavelengths, which smooths the colour fringes; it costs rasterising only.", 1, 8, 1);
    minDivisions = addInt(holder, tracePage, kLensFlareParamMinDivisions, "Min Divisions",
                          "The fewest divisions of the entrance pupil's grid a ghost is traced with.", 1, 64, 16);
    maxDivisions = addInt(holder, tracePage, kLensFlareParamMaxDivisions, "Max Divisions",
                          "The most divisions of the entrance pupil's grid a ghost is traced with.", 1, 256, 64);
    minArea = addDouble(holder, tracePage, kLensFlareParamMinArea, "Min Area",
                        "The smallest area a traced triangle brightens by: a collapsing triangle's area is floored here. It applies to triangles on a fold of the ghost and to triangles wider than a pixel; a thinner triangle that is not on a fold is widened to a pixel, or to the image of the light's disc, with its light kept.", 0., 1., 0.01);
    minSliver = addDouble(holder, tracePage, kLensFlareParamMinSliver, "Min Sliver",
                          "Triangles thinner than this fade out, which hides slivers. It applies to triangles on a fold of the ghost and to triangles wider than a pixel; a thinner triangle that is not on a fold is widened instead.", 0., 1., 0.1);
    cullPercentage = addDouble(holder, tracePage, kLensFlareParamCullPercentage, "Cull Percentage",
                               "The fraction of the ghosts, dimmest first, that are skipped: 0.5 culls the dimmest half of the ghosts that are not black.", 0., 1., 0.5);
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
    diagramDivisions = addInt(holder, tracePage, kLensFlareParamDiagramDivisions, "Diagram Divisions",
                              "The Diagram output traces 2 x this + 1 rays of the ghost, evenly spaced across the front surface's height.", 1, 32, kLensFlareDefaultDiagramDivisions);
    {
        KnobIntPtr knob = AppManager::createKnob<KnobInt>(holder, tr("Diagram Size"), 2);
        knob->setName(kLensFlareParamDiagramSize);
        knob->setHintToolTip(tr("The width and height in pixels of the Diagram output."));
        const int defaults[2] = { kLensFlareDefaultDiagramWidth, kLensFlareDefaultDiagramHeight };
        for (int d = 0; d < 2; ++d) {
            knob->setMinimum(1, d);
            knob->setMaximum(INT_MAX, d);
            knob->setDisplayMinimum(1, d);
            knob->setDisplayMaximum(8192, d);
            knob->setDefaultValue(defaults[d], d);
        }
        tracePage->addKnob(knob);
        diagramSize = knob;
    }

    const KnobPagePtr ghostPage = addPage(holder, "Ghost");
    Optics::ApertureKnobOptions apertureOptions;

    apertureOptions.bladesDisplayMaximum = kLensFlareDefaultGhostBlades;
    ghostAperture = Optics::ApertureKnobs::create(holder, ghostPage, kLensFlareGhostAperturePrefix, "Ghost Aperture", apertureOptions);
    if (KnobIPtr blades = holder->getKnobByName(std::string(kLensFlareGhostAperturePrefix) + "Blades")) {
        if (KnobInt* bladeKnob = dynamic_cast<KnobInt*>(blades.get())) {
            bladeKnob->setDefaultValue(kLensFlareDefaultGhostBlades);
        }
    }
    ghostDistance = addDouble(holder, ghostPage, kLensFlareParamGhostDistance, "Ghost Distance",
                              "The distance in metres the ghost aperture's image is diffracted over: larger distances ring more at its edge.", 0., 10., 2.);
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

    const KnobPagePtr starburstPage = addPage(holder, "Starburst");
    starburstAperture = Optics::ApertureKnobs::create(holder, starburstPage, kLensFlareStarburstAperturePrefix, "Starburst Aperture");
    starburstScaleWithFStop = addBool(holder, starburstPage, kLensFlareParamStarburstScaleWithFStop, "Starburst Scale With F Stop",
                                      "Sizes the starburst by the lens's F Stop. Off sizes it as if the lens were at f/2.8.", false);
    starburstScale = addDouble(holder, starburstPage, kLensFlareParamStarburstScale, "Starburst Scale",
                               "Multiplies the starburst's size.", 0.01, 10., 1.);
    starburstIntensity = addDouble(holder, starburstPage, kLensFlareParamStarburstIntensity, "Starburst Intensity",
                                   "Multiplies the starburst's brightness; 0 turns the starburst off. The default of 5000 makes the spikes of a light at the default Intensity show clearly, because the starburst spreads the light's whole intensity over the diffraction pattern and nearly all of it falls in the pixel under the light.", 0., 20000., kStarburstIntensityDefault);
    starburstBlur = addDouble(holder, starburstPage, kLensFlareParamStarburstBlur, "Starburst Blur",
                              "Blurs the starburst: the radius in pixels of the disc each sample is jittered in.", 0., 20., 0.);
    starburstRotation = addDouble(holder, starburstPage, kLensFlareParamStarburstRotation, "Starburst Rotation",
                                  "Smears the starburst by turning each sample by a random angle of up to this many degrees either way.", 0., 180., 0.);
    if (KnobDoublePtr rotation = starburstRotation.lock()) {
        rotation->setMaximum(180.);
    }
    starburstRotationWeight = addDouble(holder, starburstPage, kLensFlareParamStarburstRotationWeight, "Starburst Rotation Weight",
                                        "Multiplies the angles Starburst Rotation turns the samples by.", 0., 2., 1.);
    if (KnobDoublePtr rotationWeight = starburstRotationWeight.lock()) {
        rotationWeight->setMaximum(2.);
    }
    starburstVignetting = addDouble(holder, starburstPage, kLensFlareParamStarburstVignetting, "Starburst Vignetting",
                                    "How softly the starburst fades out where it reaches the edge of its texture: 0 cuts it off, 1 fades the outer quarter of its radius.", 0., 1., 1.);
    {
        std::vector<ChoiceOption> options;
        for (const char* size : { "256", "512", "1024", "2048", "4096" }) {
            options.push_back(ChoiceOption(size, size, ""));
        }
        starburstResolution = addChoice(holder, starburstPage, kLensFlareParamStarburstResolution, "Starburst Resolution",
                                        "The resolution in pixels of the starburst aperture's mask, and of the diffraction pattern computed from it; a higher one reaches farther out.", options, kLensFlareDefaultStarburstResolutionIndex);
    }
    starburstSamples = addInt(holder, starburstPage, kLensFlareParamStarburstSamples, "Starburst Samples",
                              "Every pixel of the starburst averages 2 to the power of this many samples, their wavelengths spread evenly over the visible band; more is smoother and slower.", 0, kLensFlareMaxStarburstSamples, kLensFlareDefaultStarburstSamples);
    if (KnobIntPtr samples = starburstSamples.lock()) {
        samples->setMaximum(kLensFlareMaxStarburstSamples);
    }
    refillCoatings(true);
} // LensFlareOp::createKnobs

LensFlareOp::Params
LensFlareOp::bake(const KnobReader& reader) const
{
    Params params;

    params.sensorWidth = reader.valueOr(sensorSize, 36., 0);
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
    params.diagramDivisions = std::max(1, reader.valueOr(diagramDivisions, kLensFlareDefaultDiagramDivisions));
    params.diagramWidth = std::max(1, reader.valueOr(diagramSize, kLensFlareDefaultDiagramWidth, 0));
    params.diagramHeight = std::max(1, reader.valueOr(diagramSize, kLensFlareDefaultDiagramHeight, 1));
    params.output = (LensFlareOutputEnum)std::clamp(reader.valueOr(output, (int)eLensFlareOutputComp), (int)eLensFlareOutputComp, (int)eLensFlareOutputDiagram);
    params.lightSize = std::max(0., reader.valueOr(lightSize, 0.));
    params.ghostDistance = reader.valueOr(ghostDistance, 2.);
    params.ghostVignette = reader.valueOr(ghostVignette, 0.1);
    params.ghostResolution = 256 << std::clamp(reader.valueOr(ghostResolution, 2), 0, 4);
    params.starburstScaleWithFStop = reader.valueOr(starburstScaleWithFStop, false);
    params.starburstScale = reader.valueOr(starburstScale, 1.);
    params.starburstIntensity = reader.valueOr(starburstIntensity, kStarburstIntensityDefault);
    params.starburstBlur = reader.valueOr(starburstBlur, 0.);
    params.starburstRotation = reader.valueOr(starburstRotation, 0.);
    params.starburstRotationWeight = reader.valueOr(starburstRotationWeight, 1.);
    params.starburstVignetting = reader.valueOr(starburstVignetting, 1.);
    params.starburstResolution = 256 << std::clamp(reader.valueOr(starburstResolution, kLensFlareDefaultStarburstResolutionIndex), 0, 4);
    params.starburstSamples = std::clamp(reader.valueOr(starburstSamples, kLensFlareDefaultStarburstSamples), 0, kLensFlareMaxStarburstSamples);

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
    // The produced layers are RGB planes beside the RGBA colour plane, and one task renders them all.
    return GpuOpRef::custom((unsigned char)(GpuOpRef::componentsBit(3) | GpuOpRef::componentsBit(4)));
}

bool
LensFlareOp::knobChanged(KnobI* k,
                         ValueChangedReasonEnum reason)
{
    if (!k) {
        return false;
    }
    if (usdLights && usdLights->knobChanged(k, reason)) {
        return true;
    }
    if (k == addLightButton.lock().get()) {
        addLight();

        return true;
    }
    if (k == lightList.lock().get()) {
        reconcileLights();

        return true;
    }
    for (const LightKnobs& light : lights()) {
        if (k == light.remove.lock().get()) {
            removeLight(light.number);

            return true;
        }
    }

    if (k == randomizeCoatings.lock().get()) {
        randomizeCoatingSeed();

        return true;
    }
    const bool lensHandled = lensKnobs.knobChanged(k);
    if (isCoatingTrigger(k)) {
        refillCoatings();

        return true;
    }

    return lensHandled;
}

bool
LensFlareOp::isCoatingTrigger(KnobI* k) const
{
    if (effectHolder && effectHolder->getApp() && effectHolder->getApp()->getProject()->isLoadingProject()) {
        return false;
    }

    return k == coatingSeed.lock().get() || k == coatingWavelengthRange.lock().get() || k == coatingIorRange.lock().get() || k == lensKnobs.lensModelKnob().get() || k == lensKnobs.lensKnob().get() || k == lensKnobs.lensFileKnob().get();
}

std::string
LensFlareOp::coatingSourceText() const
{
    KnobIntPtr seed = coatingSeed.lock();
    KnobDoublePtr wavelengthRange = coatingWavelengthRange.lock();
    KnobDoublePtr iorRange = coatingIorRange.lock();
    KnobChoicePtr model = lensKnobs.lensModelKnob();
    KnobStringPtr lens = lensKnobs.lensKnob();
    KnobFilePtr file = lensKnobs.lensFileKnob();
    if (!seed || !wavelengthRange || !iorRange || !model || !lens || !file) {
        return std::string();
    }
    std::ostringstream out;

    out.precision(17);
    out << model->getValue() << '|' << lens->getValue() << '|' << file->getValue() << '|' << seed->getValue() << '|'
        << wavelengthRange->getValue(0) << '|' << wavelengthRange->getValue(1) << '|'
        << iorRange->getValue(0) << '|' << iorRange->getValue(1);

    return out.str();
}

void
LensFlareOp::refillCoatings(bool asDefault)
{
    KnobCoatingsPtr table = coatingTable.lock();
    KnobStringPtr source = coatingSource.lock();
    if (!table || !source) {
        return;
    }
    const std::string text = coatingSourceText();
    if (!asDefault && text == source->getValue()) {
        return;
    }
    std::list<std::vector<std::string>> rows;
    Optics::Prescription lens;
    std::string error;
    const KnobReader reader(table->getCurrentTime(), ViewIdx(0));
    if (lensKnobs.resolve(reader, &lens, &error)) {
        const std::vector<Optics::Coating> generated = Optics::generateCoatings(lens,
                                                                                (uint64_t)(uint32_t)coatingSeed.lock()->getValue(),
                                                                                { coatingWavelengthRange.lock()->getValue(0), coatingWavelengthRange.lock()->getValue(1) },
                                                                                { coatingIorRange.lock()->getValue(0), coatingIorRange.lock()->getValue(1) });
        const std::vector<bool> coatable = coatableSurfaces(lens);
        for (std::size_t i = 0; i < generated.size(); ++i) {
            if (!coatable[i]) {
                continue;
            }
            std::vector<std::string> row(KnobCoatings::eColumnCount);
            row[KnobCoatings::eColumnSurface] = std::to_string(i + 1);
            row[KnobCoatings::eColumnWavelength] = formatNumber(generated[i].wavelengthNm);
            row[KnobCoatings::eColumnIor] = formatNumber(generated[i].ior);
            rows.push_back(row);
        }
    }
    if (asDefault) {
        table->setDefaultValue(table->encodeToKnobTableFormat(rows));
        source->setDefaultValue(text);

        return;
    }
    table->setTable(rows);
    source->setValue(text);
}

void
LensFlareOp::randomizeCoatingSeed()
{
    KnobIntPtr seed = coatingSeed.lock();
    if (!seed) {
        return;
    }
    std::random_device device;
    int value = (int)(device() & 0x7fffffffu);
    if (value == seed->getValue()) {
        value = value == INT_MAX ? 0 : value + 1;
    }
    seed->setValue(value);
    refillCoatings();
}

std::vector<Optics::Coating>
LensFlareOp::coatings(std::size_t surfaceCount) const
{
    std::vector<Optics::Coating> out(surfaceCount);
    KnobCoatingsPtr table = coatingTable.lock();
    if (!table) {
        return out;
    }
    std::list<std::vector<std::string>> rows;

    table->getTable(&rows);
    for (const std::vector<std::string>& row : rows) {
        if (row.size() < (std::size_t)KnobCoatings::eColumnCount) {
            continue;
        }
        char* end = nullptr;
        const long surface = std::strtol(row[KnobCoatings::eColumnSurface].c_str(), &end, 10);
        if (end == row[KnobCoatings::eColumnSurface].c_str() || surface < 1 || (std::size_t)surface > surfaceCount) {
            continue;
        }
        const double wavelength = std::strtod(row[KnobCoatings::eColumnWavelength].c_str(), &end);
        const bool wavelengthOk = end != row[KnobCoatings::eColumnWavelength].c_str();
        const double ior = std::strtod(row[KnobCoatings::eColumnIor].c_str(), &end);
        const bool iorOk = end != row[KnobCoatings::eColumnIor].c_str();
        if (wavelengthOk && iorOk) {
            out[surface - 1].wavelengthNm = wavelength;
            out[surface - 1].ior = ior;
        }
    }

    return out;
}

std::string
LensFlareOp::savedLightList(const Serialization::NodeSerialization& serialization) const
{
    KnobStringPtr list = lightList.lock();
    if (!list) {
        return std::string();
    }
    // A list equal to the default is not saved.
    std::string text = list->getDefaultValue(0);
    for (const Serialization::KnobSerialization& saved : serialization.knobs) {
        if (saved.name != kLensFlareParamLights) {
            continue;
        }
        const Serialization::KnobSerialization knob = completeKnobSerializationForKnob(*list, saved);
        if (!knob.dimensions.empty() && knob.dimensions[0].value) {
            if (const std::string* value = std::get_if<std::string>(&*knob.dimensions[0].value)) {
                text = *value;
            }
        }
        break;
    }

    return text;
}

bool
LensFlareOp::syncLights(const std::vector<int>& wanted)
{
    bool changed = false;

    for (int number : lightNumbers()) {
        if (std::find(wanted.begin(), wanted.end(), number) == wanted.end()) {
            changed = deleteLight(number) || changed;
        }
    }
    for (int number : wanted) {
        changed = createLight(number) || changed;
    }

    return changed;
}

void
LensFlareOp::onKnobsAboutToBeLoaded(KnobHolder* knobHolder,
                                    const Serialization::NodeSerialization& serialization)
{
    effectHolder = knobHolder;
    if (!lightList.lock()) {
        return;
    }
    syncLights(parseLightList(savedLightList(serialization)));
}

void
LensFlareOp::onPresetAboutToBeApplied(KnobHolder* knobHolder,
                                      const Serialization::NodeSerialization& serialization)
{
    effectHolder = knobHolder;
    if (!lightList.lock()) {
        return;
    }
    if (syncLights(parseLightList(savedLightList(serialization)))) {
        lightsChanged();
    }
}

void
LensFlareOp::reconcileLights()
{
    KnobStringPtr list = lightList.lock();
    if (!list) {
        return;
    }
    const bool changed = syncLights(parseLightList(list->getValue()));
    writeLightList();
    if (changed) {
        lightsChanged();
    }
}

std::string
LensFlareOp::lightKnobName(int number,
                           const char* suffix)
{
    return std::string(kLensFlareParamLightPrefix) + std::to_string(number) + suffix;
}

std::vector<LensFlareOp::LightKnobs>
LensFlareOp::lights() const
{
    std::lock_guard<std::mutex> lock(lightsMutex);

    return lightGroups;
}

std::vector<int>
LensFlareOp::lightNumbers() const
{
    std::lock_guard<std::mutex> lock(lightsMutex);
    std::vector<int> numbers;

    numbers.reserve(lightGroups.size());
    for (const LightKnobs& light : lightGroups) {
        numbers.push_back(light.number);
    }

    return numbers;
}

int
LensFlareOp::addLight()
{
    const std::vector<int> numbers = lightNumbers();
    const int number = numbers.empty() ? 1 : (numbers.back() + 1);

    if (!createLight(number)) {
        return 0;
    }
    writeLightList();
    lightsChanged();
    recordLightsEdit(std::vector<LensFlareLightSnapshot>(), std::vector<LensFlareLightSnapshot>(1, captureLight(number)), tr("Add Light"));

    return number;
}

bool
LensFlareOp::removeLight(int number)
{
    const LensFlareLightSnapshot snapshot = captureLight(number);

    if (!deleteLight(number)) {
        return false;
    }
    writeLightList();
    lightsChanged();
    recordLightsEdit(std::vector<LensFlareLightSnapshot>(1, snapshot), std::vector<LensFlareLightSnapshot>(), tr("Remove Light"));

    return true;
}

bool
LensFlareOp::createLight(int number)
{
    KnobPagePtr page = lightPage.lock();
    if (!effectHolder || !page || (number <= 0)) {
        return false;
    }
    std::set<KnobI*> before;
    {
        std::lock_guard<std::mutex> lock(lightsMutex);
        for (const LightKnobs& light : lightGroups) {
            if (light.number == number) {
                return false;
            }
            if (light.number < number) {
                before.insert(light.group.lock().get());
            }
        }
    }

    // Groups stay in increasing number on the page, whatever order they are created in.
    const std::vector<KnobIPtr> children = page->getChildren();
    const KnobIPtr addButton = addLightButton.lock();
    const KnobIPtr list = lightList.lock();
    int at = (int)children.size();
    int last = -1;
    for (int i = 0; i < (int)children.size(); ++i) {
        if ((children[i] == addButton) || (children[i] == list) || before.count(children[i].get())) {
            last = i;
        }
    }
    if (last >= 0) {
        at = last + 1;
    }

    const std::string prefix = tr("Light") + " " + std::to_string(number) + " ";
    LightKnobs light;
    light.number = number;

    KnobGroupPtr group = AppManager::createKnob<KnobGroup>(effectHolder, tr("Light") + " " + std::to_string(number));
    group->setName(lightKnobName(number, ""));
    group->setHintToolTip(tr("A light the lens forms ghosts of."));
    group->setDefaultValue(true);
    page->insertKnob(at, group);
    light.group = group;

    {
        KnobBoolPtr knob = AppManager::createKnob<KnobBool>(effectHolder, prefix + tr("Enabled"));
        knob->setName(lightKnobName(number, kLensFlareLightEnabledSuffix));
        knob->setHintToolTip(tr("Whether the light forms ghosts."));
        knob->setDefaultValue(true);
        group->addKnob(knob);
        light.enabled = knob;
    }
    {
        KnobDoublePtr knob = AppManager::createKnob<KnobDouble>(effectHolder, prefix + tr("Position"), 2);
        knob->setName(lightKnobName(number, kLensFlareLightPositionSuffix));
        knob->setHintToolTip(tr("Where the light is, in pixels of the format. It may be outside the format."));
        knob->setSpatial(true);
        knob->disableSlider();
        knob->setDefaultValuesAreNormalized(true);
        for (int d = 0; d < 2; ++d) {
            knob->setMinimum(-DBL_MAX, d);
            knob->setMaximum(DBL_MAX, d);
            knob->setDisplayMinimum(-10000., d);
            knob->setDisplayMaximum(10000., d);
            knob->setIncrement(1., d);
            knob->setDefaultValue(0.5, d);
        }
        group->addKnob(knob);
        knob->setHasHostOverlayHandle(true);
        light.position = knob;
    }
    {
        KnobDoublePtr knob = AppManager::createKnob<KnobDouble>(effectHolder, prefix + tr("Intensity"));
        knob->setName(lightKnobName(number, kLensFlareLightIntensitySuffix));
        knob->setHintToolTip(tr("How bright the light is."));
        knob->setMinimum(0.);
        knob->setMaximum(DBL_MAX);
        knob->setDisplayMinimum(0.);
        knob->setDisplayMaximum(10.);
        knob->setDefaultValue(1.);
        group->addKnob(knob);
        light.intensity = knob;
    }
    {
        const std::vector<std::string> names = Optics::illuminantNames();
        std::vector<ChoiceOption> options;
        int defaultIndex = 0;
        for (std::size_t i = 0; i < names.size(); ++i) {
            options.push_back(ChoiceOption(names[i], "", ""));
            if (names[i] == kLensFlareDefaultIlluminant) {
                defaultIndex = (int)i;
            }
        }
        KnobChoicePtr knob = AppManager::createKnob<KnobChoice>(effectHolder, prefix + tr("Illuminant"));
        knob->setName(lightKnobName(number, kLensFlareLightIlluminantSuffix));
        knob->setHintToolTip(tr("The CIE illuminant whose spectrum the light emits."));
        knob->populateChoices(options);
        knob->setDefaultValue(defaultIndex);
        group->addKnob(knob);
        light.illuminant = knob;
    }
    {
        KnobColorPtr knob = AppManager::createKnob<KnobColor>(effectHolder, prefix + tr("Tint"), 3);
        knob->setName(lightKnobName(number, kLensFlareLightTintSuffix));
        knob->setHintToolTip(tr("A colour the light's emission is multiplied by."));
        for (int d = 0; d < 3; ++d) {
            knob->setDisplayMinimum(0., d);
            knob->setDisplayMaximum(1., d);
            knob->setDefaultValue(1., d);
        }
        group->addKnob(knob);
        light.tint = knob;
    }
    {
        KnobButtonPtr knob = AppManager::createKnob<KnobButton>(effectHolder, tr("Remove Light") + " " + std::to_string(number));
        knob->setName(std::string(kLensFlareParamRemoveLightPrefix) + std::to_string(number));
        knob->setHintToolTip(tr("Deletes this light."));
        knob->setEvaluateOnChange(false);
        group->addKnob(knob);
        light.remove = knob;
    }

    std::lock_guard<std::mutex> lock(lightsMutex);
    std::vector<LightKnobs>::iterator it = lightGroups.begin();
    while ((it != lightGroups.end()) && (it->number < number)) {
        ++it;
    }
    lightGroups.insert(it, light);

    return true;
} // LensFlareOp::createLight

bool
LensFlareOp::deleteLight(int number)
{
    LightKnobs light;
    {
        std::lock_guard<std::mutex> lock(lightsMutex);
        std::vector<LightKnobs>::iterator it = lightGroups.begin();
        while ((it != lightGroups.end()) && (it->number != number)) {
            ++it;
        }
        if (it == lightGroups.end()) {
            return false;
        }
        light = *it;
        lightGroups.erase(it);
    }
    KnobGroupPtr group = light.group.lock();
    if (!effectHolder || !group) {
        return true;
    }
    // Children first and without their widgets: deleting a group deletes its children's widgets,
    // and the press of the light's own Remove Light button lands here from its widget.
    // lightsChanged() rebuilds the panel once the press has returned.
    const std::vector<KnobIPtr> children = group->getChildren();
    for (const KnobIPtr& child : children) {
        effectHolder->deleteKnob(child.get(), false);
    }
    effectHolder->deleteKnob(group.get(), false);

    return true;
}

LensFlareLightSnapshot
LensFlareOp::captureLight(int number) const
{
    LensFlareLightSnapshot snapshot;
    snapshot.number = number;
    for (const LightKnobs& light : lights()) {
        if (light.number != number) {
            continue;
        }
        for (const std::pair<const char*, KnobIPtr>& entry : valueKnobsOf(light)) {
            const KnobIPtr& knob = entry.second;
            if (!knob) {
                continue;
            }
            LensFlareLightSnapshot::Value value;
            value.suffix = entry.first;
            Serialization::KnobSerialization serialization;
            knob->toSerialization(&serialization);
            value.values = createDetachedKnobFromSerialization(completeKnobSerializationForKnob(*knob, serialization));
            for (int d = 0; d < knob->getDimension(); ++d) {
                value.expressions.push_back(knob->getExpression(d));
                value.expressionsHaveRet.push_back(knob->isExpressionUsingRetVariable(d));
            }
            snapshot.values.push_back(value);
        }
        break;
    }

    return snapshot;
}

void
LensFlareOp::restoreLight(const LensFlareLightSnapshot& snapshot)
{
    createLight(snapshot.number);
    for (const LightKnobs& light : lights()) {
        if (light.number != snapshot.number) {
            continue;
        }
        const std::vector<std::pair<const char*, KnobIPtr>> knobs = valueKnobsOf(light);
        for (const LensFlareLightSnapshot::Value& value : snapshot.values) {
            for (const std::pair<const char*, KnobIPtr>& entry : knobs) {
                const KnobIPtr& knob = entry.second;
                if (!knob || (value.suffix != entry.first)) {
                    continue;
                }
                knob->beginChanges();
                if (value.values) {
                    knob->clone(value.values);
                }
                for (int d = 0; d < knob->getDimension(); ++d) {
                    knob->clearExpression(d, true);
                    if ((d < (int)value.expressions.size()) && !value.expressions[d].empty()) {
                        try {
                            knob->setExpression(d, value.expressions[d], value.expressionsHaveRet[d], false);
                        } catch (...) {
                            // The expression was valid when the light was removed; what it names may since be gone.
                        }
                    }
                }
                knob->endChanges();
            }
        }
        break;
    }
}

void
LensFlareOp::recordLightsEdit(const std::vector<LensFlareLightSnapshot>& removed,
                              const std::vector<LensFlareLightSnapshot>& added,
                              const std::string& text)
{
    NodePtr node = nodeOf(effectHolder);
    AppInstancePtr app = effectHolder ? effectHolder->getApp() : AppInstancePtr();
    const UndoRecorderPtr recorder = app ? app->getRecordingUndoRecorder() : UndoRecorderPtr();
    if (!recorder || !node) {
        return;
    }
    UndoTouched touched;
    touched.nodes.push_back(node);
    recorder->record(std::make_shared<LensFlareLightsCommand>(node->getEffectInstance(), this, removed, added, text), touched);
}

void
LensFlareOp::writeLightList()
{
    KnobStringPtr list = lightList.lock();
    if (!list) {
        return;
    }
    std::string text;
    for (int number : lightNumbers()) {
        if (!text.empty()) {
            text += ' ';
        }
        text += std::to_string(number);
    }
    if (list->getValue() != text) {
        list->setValue(text);
    }
}

void
LensFlareOp::lightsChanged()
{
    NodePtr node = nodeOf(effectHolder);
    if (node && node->isNodeCreated()) {
        try {
            node->declarePythonFields();
        } catch (const std::logic_error&) {
            // The node is not in Python yet: creating it declares every knob.
        }
    }
    // Deferred, because the press of a Remove Light button lands here from inside its own
    // widget, which the rebuild destroys.
    if (effectHolder && !panelRefreshPending) {
        panelRefreshPending = true;
        KnobHolder* knobHolder = effectHolder;
        QTimer::singleShot(0, knobHolder, [this, knobHolder]() {
            panelRefreshPending = false;
            knobHolder->recreateKnobs(true);
        });
    }
}

/**
 * @brief One light's ghosts traced through the lens: the meshes and the wavelengths they were
 * traced at.
 **/
struct LensFlareTrace {
    std::vector<LensFlareGhosts::GhostMesh> meshes;
    std::vector<double> wavelengthsNm;
};

/**
 * @brief The most recently used light traces, keyed by everything a trace depends on, within a
 * byte budget. A key being traced is traced once: other renders asking for it wait for that trace,
 * each still answering its own abort, and trace it themselves when the tracing render was aborted.
 **/
class LensFlareTraceCache {
public:
    typedef std::vector<std::uint64_t> Key;
    typedef std::shared_ptr<const LensFlareTrace> TracePtr;

    LensFlareTraceCache() = default;

    // Null once aborted returns true. Eviction keeps at least the keep most recently used traces,
    // whatever the budget, so a render never evicts a light it is drawing.
    TracePtr get(const Key& key,
                 const std::function<TracePtr()>& trace,
                 const std::function<bool()>& aborted,
                 std::size_t keep)
    {
        std::uint64_t epoch = 0;
        {
            std::unique_lock<std::mutex> lock(_mutex);
            epoch = _epoch;
            for (;;) {
                for (std::list<Entry>::iterator it = _entries.begin(); it != _entries.end(); ++it) {
                    if (it->key == key) {
                        _entries.splice(_entries.begin(), _entries, it);

                        return _entries.front().trace;
                    }
                }
                if (std::find(_tracing.begin(), _tracing.end(), key) == _tracing.end()) {
                    _tracing.push_back(key);
                    break;
                }
                if (aborted()) {
                    return TracePtr();
                }
                // A timed wait, so that an abort of this render is seen while another traces.
                _changed.wait_for(lock, std::chrono::milliseconds(10));
            }
        }

        TracePtr result;
        try {
            result = trace();
        } catch (...) {
            finish(key, TracePtr(), keep, epoch);
            throw;
        }
        finish(key, result, keep, epoch);

        return result;
    }

    void clear()
    {
        std::lock_guard<std::mutex> lock(_mutex);

        _entries.clear();
        _bytes = 0;
        ++_epoch;
    }

    static std::size_t byteBudget()
    {
        const SettingsPtr settings = appPTR ? appPTR->getCurrentSettings() : SettingsPtr();

        return settings ? (std::size_t)(settings->getRamMaximumPercent() * (double)getSystemTotalRAM() / 4.) : 0;
    }

    static std::size_t bytesOf(const Key& key,
                               const LensFlareTrace& trace)
    {
        std::size_t bytes = sizeof(Entry) + sizeof(LensFlareTrace) + key.capacity() * sizeof(std::uint64_t) + trace.wavelengthsNm.capacity() * sizeof(double);

        for (const LensFlareGhosts::GhostMesh& mesh : trace.meshes) {
            bytes += sizeof(mesh) + mesh.indices.capacity() * sizeof(int) + mesh.orientations.capacity() * sizeof(std::uint32_t);
            for (const LensFlareGhosts::GhostWavelengthMesh& w : mesh.wavelengths) {
                bytes += sizeof(w) + (w.position.capacity() + w.stop.capacity()) * sizeof(LensFlareGhosts::Vec2)
                    + (w.intensity.capacity() + w.reflectance.capacity() + w.rrel.capacity()) * sizeof(float);
            }
        }

        return bytes;
    }

private:
    struct Entry {
        Key key;
        TracePtr trace;
        std::size_t bytes = 0;
    };

    void finish(const Key& key,
                const TracePtr& trace,
                std::size_t keep,
                std::uint64_t epoch)
    {
        const std::size_t budget = trace ? byteBudget() : 0;
        {
            std::lock_guard<std::mutex> lock(_mutex);
            std::vector<Key>::iterator found = std::find(_tracing.begin(), _tracing.end(), key);
            if (found != _tracing.end()) {
                _tracing.erase(found);
            }
            if (trace && (epoch == _epoch)) {
                const std::size_t bytes = bytesOf(key, *trace);
                _entries.push_front(Entry { key, trace, bytes });
                _bytes += bytes;
                const std::size_t minimum = std::max<std::size_t>(keep, 1);
                while ((_bytes > budget) && (_entries.size() > minimum)) {
                    _bytes -= _entries.back().bytes;
                    _entries.pop_back();
                }
            }
        }
        _changed.notify_all();
    }

    std::mutex _mutex;
    std::condition_variable _changed;
    std::list<Entry> _entries;
    std::size_t _bytes = 0;
    std::uint64_t _epoch = 0;
    std::vector<Key> _tracing;
};

namespace {
std::atomic<std::uint64_t> lensFlareTraces(0);
std::atomic<std::uint64_t> lensFlareGhostRasters(0);
std::atomic<std::uint64_t> lensFlareDraws(0);
std::atomic<std::uint64_t> lensFlarePreprocesses(0);
std::atomic<std::uint64_t> lensFlareGpuTraces(0);

void
appendKey(std::vector<std::uint64_t>* key,
          double value)
{
    std::uint64_t bits = 0;

    std::memcpy(&bits, &value, sizeof(bits));
    key->push_back(bits);
}

void
appendKey(std::vector<std::uint64_t>* key,
          const std::string& value)
{
    key->push_back((std::uint64_t)std::hash<std::string>()(value));
    key->push_back((std::uint64_t)value.size());
}

void
appendLensKey(std::vector<std::uint64_t>* key,
              const Optics::Prescription& lens)
{
    key->push_back((std::uint64_t)lens.surfaces.size());
    for (const Optics::Surface& surface : lens.surfaces) {
        key->push_back((std::uint64_t)surface.type);
        appendKey(key, surface.curvature);
        appendKey(key, surface.spacing);
        appendKey(key, surface.semiDiameter);
        appendKey(key, surface.conic);
        key->push_back((std::uint64_t)surface.coefficients.size());
        for (double c : surface.coefficients) {
            appendKey(key, c);
        }
        appendKey(key, surface.nd);
        appendKey(key, surface.vd);
    }
    key->push_back(lens.imageDistance ? 1u : 0u);
    appendKey(key, lens.imageDistance ? *lens.imageDistance : 0.);
    appendKey(key, lens.fNumber);
}

struct LightValues {
    double x = 0.;
    double y = 0.;
    double intensity = 0.;
    std::string illuminant;
    Optics::Rgb tint { 1., 1., 1. };
    // Set for a light whose direction is known apart from where it lands, as a USD light's is.
    bool hasDirection = false;
    Optics::Vec3 direction { 0., 0., 1. };
    Optics::SpectralWhite white = Optics::SpectralWhite::Physical;
    // The angular radius in radians.
    double size = 0.;
};

float
finitePositive(float value)
{
    return (std::isfinite(value) && (value > 0.f)) ? value : 0.f;
}

std::string
lensErrorMessage(const std::string& error)
{
    return tr("The lens cannot be traced: ") + error;
}

std::string
infiniteApertureMessage(const char* input)
{
    return tr("The ") + tr(input) + tr(" input has an infinite size; an image must have a finite size.");
}

// Whether a render reads aperture input index: an aperture's image only shapes it at a non-zero
// Image Strength, and the starburst's only while Starburst Intensity is above 0.
bool
apertureInputUsed(const LensFlareOp& flare,
                  const KnobReader& reader,
                  int index)
{
    if (index == kLensFlareInputStarburstAperture) {
        return (reader.valueOr(flare.starburstIntensity, kStarburstIntensityDefault) > 0.) && (flare.starburstAperture.params(reader).imageStrength > 0.);
    }

    return flare.ghostAperture.params(reader).imageStrength > 0.;
}

// The key that stands for an aperture input's image in cache keys: a changed input, time, view or
// scale re-keys the ghost image and the starburst textures made from it.
std::uint64_t
apertureImageKey(const EffectInstance& input,
                 double time,
                 ViewIdx view,
                 const RenderScale& scale)
{
    std::vector<std::uint64_t> inputKey;
    inputKey.push_back(input.getRenderHash());
    appendKey(&inputKey, time);
    inputKey.push_back((std::uint64_t)(int)view);
    appendKey(&inputKey, scale.toOfxPointD().x);
    appendKey(&inputKey, scale.toOfxPointD().y);
    std::uint64_t h = 14695981039346656037ull;
    for (const std::uint64_t v : inputKey) {
        h = (h ^ v) * 1099511628211ull;
    }

    return h | 1;
}

std::string
settingsErrorMessage(const LensFlareOp::Params& params)
{
    if ((params.minDivisions > LensFlareGhosts::kMaxDivisions) || (params.maxDivisions > LensFlareGhosts::kMaxDivisions)) {
        return tr("Min Divisions and Max Divisions cannot be above ") + std::to_string(LensFlareGhosts::kMaxDivisions) + tr(": the triangles of a finer grid cannot be indexed.");
    }
    if ((std::int64_t)(std::max(params.wavelengths, 1) - 1) * std::max(params.subWavelengths, 1) + 1 > (std::int64_t)INT_MAX) {
        return tr("Wavelengths and Sub Wavelengths give more samples than can be counted.");
    }

    return std::string();
}

// Params::lightSize in radians, the angular radius LightValues::size holds.
double
lightSizeRadians(const LensFlareOp::Params& params)
{
    return params.lightSize * std::numbers::pi / 180.;
}

// The enabled lights of the knobs that give off light, each of angular radius size.
std::vector<LightValues>
knobLights(const LensFlareOp& flare,
           const KnobReader& reader,
           double size)
{
    std::vector<LightValues> lights;

    for (const LensFlareOp::LightKnobs& knobs : flare.lights()) {
        if (!reader.valueOr(knobs.enabled, false)) {
            continue;
        }
        LightValues light;
        light.intensity = reader.valueOr(knobs.intensity, 0.);
        if (!(light.intensity > 0.)) {
            continue;
        }
        light.x = reader.valueOr(knobs.position, 0., 0);
        light.y = reader.valueOr(knobs.position, 0., 1);
        if (KnobChoicePtr illuminant = knobs.illuminant.lock()) {
            light.illuminant = illuminant->getEntry(reader.value(illuminant)).id;
        }
        for (int c = 0; c < 3; ++c) {
            light.tint[c] = reader.valueOr(knobs.tint, 1., c);
        }
        light.size = size;
        lights.push_back(light);
    }

    return lights;
}

void
appendUsdLights(const LensFlareUsdLights::Result& usd,
                double fallbackSize,
                std::vector<LightValues>* lights)
{
    for (const LensFlareUsdLights::Light& source : usd.lights) {
        LightValues light;
        light.intensity = source.intensity;
        light.x = source.x;
        light.y = source.y;
        // A USD light's colour is its tint, over an illuminant that renders white.
        light.illuminant = "D65";
        light.white = Optics::SpectralWhite::WorkingSpace;
        light.tint = { source.tint[0], source.tint[1], source.tint[2] };
        light.hasDirection = true;
        light.direction = Optics::Vec3 { source.direction[0], source.direction[1], source.direction[2] };
        light.size = source.angularRadius > 0. ? source.angularRadius : fallbackSize;
        lights->push_back(light);
    }
}

// Everything a light's trace depends on but its direction.
LensFlareTraceCache::Key
traceBaseKey(const Optics::Prescription& lens,
             const std::string& vendor,
             double abbeOffset,
             bool useAspheric,
             const std::vector<Optics::Coating>& coatings,
             const LensFlareOp::Params& params,
             int isolateGhost)
{
    LensFlareTraceCache::Key key;

    appendLensKey(&key, lens);
    appendKey(&key, vendor);
    appendKey(&key, abbeOffset);
    key.push_back(useAspheric ? 1u : 0u);
    for (const Optics::Coating& coating : coatings) {
        appendKey(&key, coating.wavelengthNm);
        appendKey(&key, coating.ior);
    }
    appendKey(&key, params.sensorWidth);
    appendKey(&key, params.fStop);
    key.push_back((std::uint64_t)params.wavelengths);
    key.push_back((std::uint64_t)params.minDivisions);
    key.push_back((std::uint64_t)params.maxDivisions);
    appendKey(&key, params.minArea);
    appendKey(&key, params.minSliver);
    appendKey(&key, params.cullPercentage);
    key.push_back((std::uint64_t)(std::int64_t)isolateGhost);

    return key;
}

LensFlareTraceCache::Key
directionKey(const LensFlareTraceCache::Key& base,
             const Optics::Vec3& direction,
             const LensFlareGhosts::PreprocessSettings& preprocess)
{
    LensFlareTraceCache::Key key = base;

    appendKey(&key, direction.x);
    appendKey(&key, direction.y);
    appendKey(&key, direction.z);
    key.push_back(preprocess.measureSourceJacobian ? 1u : 0u);

    return key;
}

LensFlareGhosts::FilmFormat
filmOf(const NodeMetadataConstPtr& metadata,
       double* par)
{
    *par = metadata ? metadata->getPixelAspectRatio(-1) : 1.;
    const RectI format = metadata ? metadata->getOutputFormat() : RectI();
    LensFlareGhosts::FilmFormat film;
    film.x1 = format.x1 * *par;
    film.y1 = format.y1;
    film.x2 = format.x2 * *par;
    film.y2 = format.y2;

    return film;
}

LensFlareGhosts::PreprocessSettings
preprocessSettingsOf(const LensFlareOp::Params& params,
                     int isolateGhost)
{
    LensFlareGhosts::PreprocessSettings preprocess;

    preprocess.fStop = params.fStop;
    preprocess.cullPercentage = params.cullPercentage;
    preprocess.minDivisions = params.minDivisions;
    preprocess.maxDivisions = params.maxDivisions;
    preprocess.isolateGhost = isolateGhost;

    return preprocess;
}

LensFlareGhosts::TriangleSettings
triangleSettingsOf(const LensFlareOp::Params& params)
{
    LensFlareGhosts::TriangleSettings triangles;

    triangles.minArea = params.minArea;
    triangles.minSliver = params.minSliver;

    return triangles;
}

LensFlareStarburst::Sampler
starburstSamplerOf(const LensFlareOp::Params& params)
{
    LensFlareStarburst::Sampler sampler;

    sampler.sampleBits = params.starburstSamples;
    sampler.scale = params.starburstScale;
    sampler.blur = params.starburstBlur;
    sampler.rotation = params.starburstRotation;
    sampler.rotationWeight = params.starburstRotationWeight;
    sampler.vignetting = params.starburstVignetting;
    sampler.fNumber = params.starburstScaleWithFStop ? params.fStop : LensFlareStarburst::kDefaultFNumber;

    return sampler;
}

// Whether the starburst is drawn at all over a film of that size.
bool
starburstDrawn(const LensFlareOp::Params& params,
               const LensFlareGhosts::FilmFormat& film,
               double renderScale,
               double par)
{
    return (params.starburstIntensity > 0.) && (film.x2 - film.x1 > 0.) && (film.y2 - film.y1 > 0.) && (params.sensorWidth > 0.) && (renderScale > 0.) && (par > 0.);
}

// A light's direction: its own, or where it lands on the film.
Optics::Vec3
lightDirectionOf(const LightValues& light,
                 const LensFlareGhosts::FilmFormat& film,
                 double sensorWidth,
                 double effectiveFocalLength,
                 double focalLengthX)
{
    return light.hasDirection ? light.direction : LensFlareGhosts::lightDirection(light.x, light.y, film, sensorWidth, effectiveFocalLength, focalLengthX);
}

#ifdef NATRON_HAVE_GPU
void clearGpuFlareCaches();
#endif
} // namespace

/**
 * @brief The preprocessed grids of the most recently used light keys, which a GPU render traces on
 * the device. Safe to call from several threads.
 **/
class LensFlareGridCache {
public:
    typedef LensFlareTraceCache::Key Key;
    typedef std::shared_ptr<const std::vector<LensFlareGhosts::GhostGrid>> GridsPtr;

    GridsPtr find(const Key& key)
    {
        std::lock_guard<std::mutex> lock(_mutex);

        for (std::list<Entry>::iterator it = _entries.begin(); it != _entries.end(); ++it) {
            if (it->key == key) {
                _entries.splice(_entries.begin(), _entries, it);

                return _entries.front().grids;
            }
        }

        return GridsPtr();
    }

    void insert(const Key& key,
                const GridsPtr& grids)
    {
        std::lock_guard<std::mutex> lock(_mutex);

        _entries.remove_if([&key](const Entry& e) { return e.key == key; });
        _entries.push_front(Entry { key, grids });
        while (_entries.size() > kCapacity) {
            _entries.pop_back();
        }
    }

    void clear()
    {
        std::lock_guard<std::mutex> lock(_mutex);

        _entries.clear();
    }

private:
    // Enough for every light of a busy flare and a few frames of moving lights.
    static constexpr std::size_t kCapacity = 32;

    struct Entry {
        Key key;
        GridsPtr grids;
    };

    std::mutex _mutex;
    std::list<Entry> _entries;
};

LensFlare::LensFlare(NodePtr node)
    : Base(node)
    , _traceCache(new LensFlareTraceCache())
    , _gridCache(new LensFlareGridCache())
    , _usdLights(new LensFlareUsdLights(this, kLensFlareInputScene, kLensFlareInputDepth))
    , _renderErrorMutex()
    , _renderError()
{
    op().usdLights = _usdLights.get();
}

LensFlare::~LensFlare()
{
}

std::uint64_t
LensFlare::traceCount()
{
    return lensFlareTraces.load();
}

std::uint64_t
LensFlare::ghostRasterCount()
{
    return lensFlareGhostRasters.load();
}

std::uint64_t
LensFlare::drawCount()
{
    return lensFlareDraws.load();
}

std::uint64_t
LensFlare::preprocessCount()
{
    return lensFlarePreprocesses.load();
}

std::uint64_t
LensFlare::gpuTraceCount()
{
    return lensFlareGpuTraces.load();
}

const ImageLayerDesc&
LensFlare::outputLayer(LensFlareOutputEnum output)
{
    static const std::vector<std::string> rgb { "R", "G", "B" };
    static const ImageLayerDesc flare(kLensFlareLayerFlare, rgb);
    static const ImageLayerDesc starburst(kLensFlareLayerStarburst, rgb);
    static const ImageLayerDesc ghost(kLensFlareLayerGhost, rgb);
    static const ImageLayerDesc ghostAperture(kLensFlareLayerGhostAperture, rgb);
    static const ImageLayerDesc starburstAperture(kLensFlareLayerStarburstAperture, rgb);
    static const ImageLayerDesc none;

    switch (output) {
    case eLensFlareOutputFlare:
        return flare;
    case eLensFlareOutputStarburst:
        return starburst;
    case eLensFlareOutputGhost:
        return ghost;
    case eLensFlareOutputGhostAperture:
        return ghostAperture;
    case eLensFlareOutputStarburstAperture:
        return starburstAperture;
    case eLensFlareOutputComp:
    case eLensFlareOutputDiagram:
        break;
    }

    return none;
}

namespace {

constexpr LensFlareOutputEnum kLayerOutputs[] = {
    eLensFlareOutputFlare,
    eLensFlareOutputStarburst,
    eLensFlareOutputGhost,
    eLensFlareOutputGhostAperture,
    eLensFlareOutputStarburstAperture,
};

// The output a plane carries: its own for one of the produced layers, else the Output choice's.
LensFlareOutputEnum
planeOutput(const ImageLayerDesc& plane,
            LensFlareOutputEnum chosen)
{
    for (const LensFlareOutputEnum output : kLayerOutputs) {
        if (plane.getLayerID() == LensFlare::outputLayer(output).getLayerID()) {
            return output;
        }
    }

    return chosen;
}

bool
isProducedLayer(const ImageLayerDesc& plane)
{
    return planeOutput(plane, eLensFlareOutputComp) != eLensFlareOutputComp;
}

} // namespace

void
LensFlare::addProducedPlanes(double /*time*/,
                             ViewIdx /*view*/,
                             std::list<ImageLayerDesc>* planes)
{
    for (const LensFlareOutputEnum output : kLayerOutputs) {
        planes->push_back(outputLayer(output));
    }
}

void
LensFlare::addProducedPlanesChannels(double /*time*/,
                                     ViewIdx /*view*/,
                                     const std::list<ImageLayerDesc>& outputPlanes,
                                     ProcessChannelsPerPlaneMap* processChannelsPerPlane)
{
    // A layer the selection does not name would otherwise take the selection's channels, so a
    // one-channel selection such as depth would leave the layer's RGB unwritten.
    for (const ImageLayerDesc& plane : outputPlanes) {
        if (isProducedLayer(plane) && (processChannelsPerPlane->find(plane) == processChannelsPerPlane->end())) {
            (*processChannelsPerPlane)[plane].set();
        }
    }
}

void
LensFlare::addInputLayersNeeded(double time,
                                ViewIdx view,
                                const std::list<ImageLayerDesc>& producedPlanes,
                                EffectInstance::ComponentsNeededMap* comps)
{
    Base::addInputLayersNeeded(time, view, producedPlanes, comps);
    // The aperture inputs are read as images whatever plane is rendered, never as a produced layer.
    for (EffectInstance::ComponentsNeededMap::iterator it = comps->begin(); it != comps->end(); ++it) {
        if (it->first >= 0) {
            it->second.remove_if(isProducedLayer);
        }
    }
    comps->erase(kLensFlareInputScene);
    comps->erase(kLensFlareInputDepth);
    ImageLayerDesc depthLayer;
    int depthChannel = -1;
    if (depthUsed(time, view, &depthLayer, &depthChannel)) {
        (*comps)[kLensFlareInputDepth].push_back(depthLayer);
    }
}

RectI
LensFlare::centredImageRect(double time,
                            ViewIdx view,
                            int size) const
{
    const RectD format = generator().getRegionOfDefinition(time, view);
    const double par = generator().getPixelAspectRatio(time, view);
    const double centreX = 0.5 * (format.x1 + format.x2) / (par > 0. ? par : 1.);
    const double centreY = 0.5 * (format.y1 + format.y2);
    const int x1 = (int)std::floor(centreX - 0.5 * size);
    const int y1 = (int)std::floor(centreY - 0.5 * size);

    return RectI(x1, y1, x1 + size, y1 + size);
}

RectD
LensFlare::outputRegion(double time,
                        ViewIdx view,
                        const LensFlareOp::Params& params) const
{
    const double par = generator().getPixelAspectRatio(time, view);

    switch (params.output) {
    case eLensFlareOutputGhost:
    case eLensFlareOutputGhostAperture:
        return centredImageRect(time, view, params.ghostResolution).toCanonical_noClipping(0, par);
    case eLensFlareOutputStarburstAperture:
        return centredImageRect(time, view, params.starburstResolution).toCanonical_noClipping(0, par);
    case eLensFlareOutputDiagram:
        return RectI(0, 0, params.diagramWidth, params.diagramHeight).toCanonical_noClipping(0, par);
    case eLensFlareOutputComp:
    case eLensFlareOutputFlare:
    case eLensFlareOutputStarburst:
        break;
    }

    return RectD();
}

StatusEnum
LensFlare::getRegionOfDefinition(U64 hash,
                                 double time,
                                 const RenderScale& scale,
                                 ViewIdx view,
                                 RectD* rod)
{
    const StatusEnum status = Base::getRegionOfDefinition(hash, time, scale, view, rod);

    if (status != eStatusOK) {
        return status;
    }
    const RectD region = outputRegion(time, view, bakeParams(op(), time, view));
    if (!region.isNull()) {
        *rod = region;
    }

    return eStatusOK;
}

void
LensFlare::appendNodeContentHash(ContentHasher& h) const
{
    Base::appendNodeContentHash(h);
    // The ghosts' colours are in the working space of the project's colour config.
    const AppInstancePtr app = getApp();
    const ProjectPtr project = app ? app->getProject() : ProjectPtr();
    const ProjectColorManagementPtr cm = project ? project->getColorManagement() : ProjectColorManagementPtr();
    h.appendString(cm ? cm->getConfigSource() : std::string());
}

void
LensFlare::purgeCaches()
{
    Base::purgeCaches();
    _traceCache->clear();
    _gridCache->clear();
#ifdef NATRON_HAVE_GPU
    clearGpuFlareCaches();
#endif
    LensFlareGhostImage::sharedCache().clear();
    LensFlareStarburst::sharedCache().clear();
}

void
LensFlare::initializeKnobs()
{
    Base::initializeKnobs();
    _usdLights->createKnobs(op().sensorSize.lock());
}

void
LensFlare::quitBackgroundWork(bool blocking)
{
    _usdLights->quitBackgroundWork(blocking);
    Base::quitBackgroundWork(blocking);
}

FramesNeededMap
LensFlare::getFramesNeeded(double time,
                           ViewIdx view)
{
    FramesNeededMap frames = Base::getFramesNeeded(time, view);

    // The scene is evaluated whole, at the render's time, rather than pulled as frames.
    frames.erase(kLensFlareInputScene);
    ImageLayerDesc depthLayer;
    int depthChannel = -1;
    if (!depthUsed(time, view, &depthLayer, &depthChannel)) {
        frames.erase(kLensFlareInputDepth);
    }

    return frames;
}

void
LensFlare::onInputChanged(int inputNo)
{
    Base::onInputChanged(inputNo);
    _usdLights->onInputChanged(inputNo);
}

void
LensFlare::onNodeHashChanged(U64 hash)
{
    Base::onNodeHashChanged(hash);
    _usdLights->onNodeHashChanged();
}

RectD
LensFlare::filmFormat(double time,
                      ViewIdx view)
{
    const NodeMetadataConstPtr metadata = getRenderMetadata(time, view);
    const double par = metadata ? metadata->getPixelAspectRatio(-1) : 1.;
    const RectI format = metadata ? metadata->getOutputFormat() : RectI();

    return RectD(format.x1 * par, format.y1, format.x2 * par, format.y2);
}

LensFlareUsdLights::OutcomeEnum
LensFlare::usdLightsAt(double time,
                       ViewIdx view,
                       LensFlareUsdLights::Result* result,
                       std::string* errorMessage)
{
    *result = LensFlareUsdLights::Result();
    errorMessage->clear();
    if (!_usdLights->isActive()) {
        return LensFlareUsdLights::eOutcomeOk;
    }

    return _usdLights->lightsAt(getRenderHash(), time, view, filmFormat(time, view), result, errorMessage);
}

double
LensFlare::depthPixelAspectRatio(double time,
                                 ViewIdx view)
{
    const NodeMetadataConstPtr metadata = getRenderMetadata(time, view);
    const double par = metadata ? metadata->getPixelAspectRatio(kLensFlareInputDepth) : 1.;

    return (par > 0.) ? par : 1.;
}

LensFlareUsdLights::OutcomeEnum
LensFlare::occludedUsdLights(const RenderActionArgs& args,
                             LensFlareUsdLights::Result* result,
                             std::string* errorMessage)
{
    const LensFlareUsdLights::OutcomeEnum status = usdLightsAt(args.time, args.view, result, errorMessage);
    if (status != LensFlareUsdLights::eOutcomeOk) {
        return status;
    }
    ImageLayerDesc depthLayer;
    int depthChannel = -1;
    RectD region;
    if (result->lights.empty() || !depthUsed(args.time, args.view, &depthLayer, &depthChannel) || !LensFlareUsdLights::depthRegion(result->lights, depthPixelAspectRatio(args.time, args.view), args.mappedScale.toMipmapLevel(), &region)) {
        return status;
    }
    RectI depthRoi;
    // The layer is read as it is stored, not in the clip's colour layout.
    const ImagePtr depth = getImage(kLensFlareInputDepth, args.time, args.mappedScale, args.view, &region, &depthLayer, false /*mapToClipPrefs*/, false /*dontUpscale*/, eStorageModeRAM, NULL, &depthRoi);
    if (aborted()) {
        return LensFlareUsdLights::eOutcomeAborted;
    }
    const int depthComps = depth ? (int)depth->getComponentsCount() : 0;
    if (!depth || !PassExec::isFloatImage(depth) || (depthChannel >= depthComps)) {
        return status;
    }
    const RectI bounds = depth->getBounds();
    const double pixelHeight = (double)(1u << depth->getMipmapLevel());
    const double pixelWidth = pixelHeight * ((depth->getPixelAspectRatio() > 0.) ? depth->getPixelAspectRatio() : 1.);
    Image::ReadAccess access(depth.get());
    // Outside the depth image nothing hides the light.
    const LensFlareUsdLights::DepthSampler depthAt = [&](double x,
                                                         double y) -> float {
        float value = std::numeric_limits<float>::infinity();
        PassExec::readChannelRow(depth.get(), &access, bounds, depthComps, depthChannel, (int)std::floor(x / pixelWidth), (int)std::floor(y / pixelHeight), 1, value, &value);

        return value;
    };
    const double tolerance = _usdLights->occlusionTolerance(args.time, args.view);
    std::vector<LensFlareUsdLights::Light> visible;
    for (LensFlareUsdLights::Light& light : result->lights) {
        light.intensity *= LensFlareUsdLights::visibleFraction(light, depthAt, tolerance);
        if (light.intensity > 0.) {
            visible.push_back(std::move(light));
        }
    }
    result->lights.swap(visible);

    return status;
} // LensFlare::occludedUsdLights

bool
LensFlare::depthUsed(double time,
                     ViewIdx view,
                     ImageLayerDesc* layer,
                     int* channel)
{
    return _usdLights->isActive() && _usdLights->depthChannel(time, view, layer, channel);
}

void
LensFlare::getRegionsOfInterest(double time,
                                const RenderScale& scale,
                                const RectD& outputRoD,
                                const RectD& renderWindow,
                                ViewIdx view,
                                RoIMap* ret)
{
    Base::getRegionsOfInterest(time, scale, outputRoD, renderWindow, view, ret);
    // Scene is no image, and the depth is read only where the USD lights' samples land.
    for (const int index : { kLensFlareInputScene, kLensFlareInputDepth }) {
        if (const EffectInstancePtr input = getInput(index)) {
            ret->erase(input);
        }
    }

    const KnobReader reader(time, view);
    for (const int index : { kLensFlareInputGhostAperture, kLensFlareInputStarburstAperture }) {
        EffectInstancePtr input = getInput(index);
        if (!input || !apertureInputUsed(op(), reader, index) || wholeFrameSourceIsInfinite(*this, index, time, view)) {
            continue;
        }
        // An aperture image is the whole input, whatever the window.
        RectD rod;
        bool isProjectFormat = false;
        if (input->getRegionOfDefinition_public(input->getRenderHash(), time, scale, view, &rod, &isProjectFormat) != eStatusOK) {
            continue;
        }
        RoIMap::iterator found = ret->find(input);
        if (found != ret->end()) {
            found->second.merge(rod);
        } else {
            ret->insert(std::make_pair(input, rod));
        }
    }

    const EffectInstancePtr depth = getInput(kLensFlareInputDepth);
    ImageLayerDesc depthLayer;
    int depthChannel = -1;
    if (!depth || !depthUsed(time, view, &depthLayer, &depthChannel)) {
        return;
    }
    LensFlareUsdLights::Result usd;
    std::string error;
    RectD bounds;
    if ((usdLightsAt(time, view, &usd, &error) != LensFlareUsdLights::eOutcomeOk) || !LensFlareUsdLights::depthRegion(usd.lights, depthPixelAspectRatio(time, view), scale.toMipmapLevel(), &bounds)) {
        return;
    }
    RoIMap::iterator found = ret->find(depth);
    if (found != ret->end()) {
        found->second.merge(bounds);
    } else {
        ret->insert(std::make_pair(depth, bounds));
    }
}

void
LensFlare::setRenderError(const std::string& message)
{
    const NodePtr node = getNode();

    if (!node) {
        return;
    }
    std::lock_guard<std::mutex> lock(_renderErrorMutex);
    QString current;
    int type = 0;
    node->getPersistentMessage(&current, &type, false);
    if (!message.empty()) {
        if (current != QString::fromUtf8(message.c_str())) {
            node->setPersistentMessage(eMessageTypeError, message);
        }
        _renderError = message;

        return;
    }
    // Only our own error is taken back: anything posted since has replaced it.
    if (!_renderError.empty() && (current == QString::fromUtf8(_renderError.c_str()))) {
        node->clearPersistentMessage(false);
    }
    _renderError.clear();
}

StatusEnum
LensFlare::renderOp(const RenderActionArgs& args,
                    const StagePlan& plan)
{
    RenderCancellation cancel(this);
    const std::function<bool()> aborted = [&cancel]() {
        return cancel.check();
    };
    const RectI& roi = args.roi;
    const int width = std::max(0, roi.x2 - roi.x1);
    const int height = std::max(0, roi.y2 - roi.y1);
    const std::size_t count = (std::size_t)width * height * 3;
    const LensFlareOutputEnum chosen = bakeParams(op(), args.time, args.view).output;

    std::vector<LensFlareOutputEnum> outputs;
    bool wanted[eLensFlareOutputDiagram + 1] = {};
    for (const std::pair<ImageLayerDesc, ImagePtr>& plane : args.outputLayers) {
        const LensFlareOutputEnum output = planeOutput(plane.first, chosen);
        outputs.push_back(output);
        wanted[output] = true;
    }
    std::vector<float> storage[eLensFlareOutputDiagram + 1];
    const auto buffer = [&](LensFlareOutputEnum output) -> float* {
        storage[output].assign(count, 0.f);

        return storage[output].data();
    };
    Buffers buffers;
    if (wanted[eLensFlareOutputComp] || wanted[eLensFlareOutputFlare]) {
        buffers.ghosts = buffer(eLensFlareOutputFlare);
    }
    if (wanted[eLensFlareOutputComp] || wanted[eLensFlareOutputStarburst]) {
        buffers.starbursts = buffer(eLensFlareOutputStarburst);
    }
    if (wanted[eLensFlareOutputGhost]) {
        buffers.ghostImage = buffer(eLensFlareOutputGhost);
    }
    if (wanted[eLensFlareOutputGhostAperture]) {
        buffers.ghostAperture = buffer(eLensFlareOutputGhostAperture);
    }
    if (wanted[eLensFlareOutputStarburstAperture]) {
        buffers.starburstAperture = buffer(eLensFlareOutputStarburstAperture);
    }
    if (wanted[eLensFlareOutputDiagram]) {
        buffers.diagram = buffer(eLensFlareOutputDiagram);
    }

    if (!drawFlare(args, aborted, buffers) || aborted()) {
        return eStatusFailed;
    }

    std::size_t index = 0;
    for (const std::pair<ImageLayerDesc, ImagePtr>& plane : args.outputLayers) {
        const LensFlareOutputEnum output = outputs[index++];
        const float* first = (output == eLensFlareOutputComp) ? storage[eLensFlareOutputFlare].data() : storage[output].data();
        const float* second = (output == eLensFlareOutputComp) ? storage[eLensFlareOutputStarburst].data() : nullptr;
        const auto row = [first, second, &roi, width](const RowIO& io) {
            const GeneratorRowChannels channels(io);
            const std::size_t offset = ((std::size_t)(io.y - roi.y1) * width + (io.x0 - roi.x1)) * 3;
            const float* a = first + offset;
            const float* b = second ? second + offset : nullptr;
            float* dst = io.dst;
            for (int x = 0; x < io.width; ++x, dst += io.nComps, a += 3) {
                float rgba[4] = { a[0], a[1], a[2], 0.f };
                if (b) {
                    for (int c = 0; c < 3; ++c) {
                        rgba[c] += b[c];
                    }
                    b += 3;
                }
                for (int c = 0; c < 3; ++c) {
                    rgba[c] = finitePositive(rgba[c]);
                }
                channels.write(rgba, dst);
            }
        };
        // runStagesCpu writes one row function into every output plane, so each plane gets a pass of its own.
        RenderActionArgs single = args;
        single.outputLayers.assign(1, plane);
        single.processChannels = processChannelsForPlane(args.processChannelsPerPlane, plane.first, single.processChannels);
        StagePlan planePlan = plan;
        planePlan.processChannels = single.processChannels;
        const StatusEnum status = runStagesCpu(*this, planePlan, single, StageRowFn(row));
        if (status != eStatusOK) {
            return status;
        }
    }

    return eStatusOK;
}

namespace {

// The image pixel row and column a pixel of a window at renderScale shows, in pixels at render
// scale 1: the nearest, so the image's own pixels are shown as they are at scale 1.
int
fullScalePixel(int pixel,
               double renderScale)
{
    return (int)std::floor(((double)pixel + 0.5) / renderScale);
}

// Writes, as grey, the image whose rows rowOf gives, laid over rect, into rgb over roi.
void
drawCentred(const RectI& rect,
            const RectI& roi,
            double renderScale,
            const std::function<const float*(int)>& rowOf,
            float* rgb)
{
    const int width = std::max(0, roi.x2 - roi.x1);
    const int size = rect.x2 - rect.x1;

    for (int py = roi.y1; py < roi.y2; ++py) {
        const int v = fullScalePixel(py, renderScale) - rect.y1;
        if ((v < 0) || (v >= rect.y2 - rect.y1)) {
            continue;
        }
        const float* src = rowOf(v);
        float* dst = rgb + (std::size_t)(py - roi.y1) * width * 3;
        for (int px = roi.x1; px < roi.x2; ++px, dst += 3) {
            const int u = fullScalePixel(px, renderScale) - rect.x1;
            if ((u >= 0) && (u < size)) {
                dst[0] = dst[1] = dst[2] = src[u];
            }
        }
    }
}

// Rasterises the rows of the aperture's square mask over rect that roi shows, and writes them as
// grey into rgb. Settings the aperture rejects leave rgb black. False once aborted returns true.
bool
drawApertureCentred(const Optics::ApertureParams& params,
                    const std::function<bool(Optics::ApertureImage*)>& loadImage,
                    const RectI& rect,
                    const RectI& roi,
                    double renderScale,
                    int nThreads,
                    const std::function<bool()>& aborted,
                    float* rgb)
{
    const int size = rect.x2 - rect.x1;
    int first = INT_MAX;
    int last = -1;

    for (int py = roi.y1; py < roi.y2; ++py) {
        const int v = fullScalePixel(py, renderScale) - rect.y1;
        if ((v >= 0) && (v < size)) {
            first = std::min(first, v);
            last = std::max(last, v);
        }
    }
    if ((last < first) || (size < 1)) {
        return true;
    }
    Optics::ApertureImage image;
    if (loadImage && !loadImage(&image)) {
        return false;
    }
    Optics::ApertureFrame frame;
    frame.width = size;
    frame.height = size;
    const std::vector<uint32_t> tables = Optics::buildApertureTables(params, frame, image.empty() ? 0 : image.width, image.empty() ? 0 : image.height);
    const int count = last - first + 1;
    std::vector<float> rows((std::size_t)count * size, 0.f);
    std::atomic<bool> valid(true);
    parallelForOnGlobalPool(count, nThreads, [&](int r) {
        if (aborted()) {
            return;
        }
        if (!Optics::rasteriseApertureRows(tables, image, first + r, first + r + 1, rows.data() + (std::size_t)r * size, (std::size_t)size)) {
            valid = false;
        }
    });
    if (aborted()) {
        return false;
    }
    if (valid) {
        const float* pixels = rows.data();
        drawCentred(rect, roi, renderScale, [pixels, first, size](int v) { return pixels + (std::size_t)(v - first) * size; }, rgb);
    }

    return true;
}

struct FlareLightsJob {
    const Optics::Prescription& lens;
    const std::string& vendor;
    double abbeOffset;
    bool useAspheric;
    const std::vector<Optics::Coating>& coatings;
    const LensFlareOp::Params& params;
    const LensFlareTraceCache::Key& baseKey;
    double effectiveFocalLength;
    const LensFlareGhosts::FilmFormat& film;
    double par;
    const LensFlareRaster::GhostImage& ghostImage;
    const LensFlareRaster::RasterSettings& raster;
    const Optics::Matrix3& xyzToWorking;
    const LensFlareGhosts::PreprocessSettings& preprocess;
    const LensFlareGhosts::TriangleSettings& triangles;
    const LensFlareStarburst::Settings& starburst;
    const LensFlareStarburst::ImageLoader& loadStarburst;
    LensFlareTraceCache& traceCache;
    // Off for work that is not a node's render, which the trace counters do not count.
    bool counted;
    int nThreads;
};

// A null ghosts or starbursts buffer is left undrawn rather than being an error.
bool
drawFlareLights(const FlareLightsJob& job,
                const std::vector<LightValues>& lights,
                const std::function<bool()>& aborted,
                float* ghosts,
                float* starbursts)
{
    const LensFlareOp::Params& params = job.params;
    const LensFlareGhosts::FilmFormat& film = job.film;
    const LensFlareRaster::RasterSettings& raster = job.raster;
    const double par = job.par;
    const int nThreads = job.nThreads;
    LensFlareStarburst::Settings starburstSettings = job.starburst;

    const LensFlareStarburst::Sampler starburstSampler = starburstSamplerOf(params);
    const double formatWidth = film.x2 - film.x1;
    const double formatHeight = film.y2 - film.y1;
    const bool starburstOn = starburstDrawn(params, film, raster.renderScale, par);
    // The traces' share of the RAM budget. Each light with aperture parallax has a texture of its
    // own, so the cache keeps every texture of this render whatever the budget.
    LensFlareStarburst::sharedCache().setByteBudget(LensFlareTraceCache::byteBudget());
    const double focalLengthX = LensFlareGhosts::focalLengthX(job.lens, job.effectiveFocalLength);

    for (const LightValues& light : lights) {
        const Optics::Vec3 direction = lightDirectionOf(light, film, params.sensorWidth, job.effectiveFocalLength, focalLengthX);
        LensFlareGhosts::PreprocessSettings preprocess = job.preprocess;
        preprocess.measureSourceJacobian = light.size > 0.;
        const LensFlareTraceCache::Key key = directionKey(job.baseKey, direction, preprocess);

        const std::function<LensFlareTraceCache::TracePtr()> trace = [&]() -> LensFlareTraceCache::TracePtr {
            const Optics::GlassCatalogue& catalogue = Optics::GlassCatalogue::shared();
            Optics::TraceSystem single(job.lens, catalogue, job.vendor, job.abbeOffset, { LensFlareGhosts::kPreprocessWavelengthNm });
            single.setUseAspheric(job.useAspheric);
            single.setCoatings(job.coatings);
            std::vector<LensFlareGhosts::GhostGrid> grids;
            if (!LensFlareGhosts::preprocessGhosts(single, 0, direction, preprocess, nThreads, aborted, &grids)) {
                return LensFlareTraceCache::TracePtr();
            }
            if (job.counted) {
                ++lensFlarePreprocesses;
            }
            Optics::TraceSystem spectral(job.lens, catalogue, job.vendor, job.abbeOffset, Optics::sampleWavelengths(params.wavelengths));
            spectral.setUseAspheric(job.useAspheric);
            spectral.setCoatings(job.coatings);
            std::shared_ptr<LensFlareTrace> traced = std::make_shared<LensFlareTrace>();
            if (!LensFlareGhosts::traceGhostMeshes(spectral, grids, direction, job.triangles, nThreads, aborted, &traced->meshes)) {
                return LensFlareTraceCache::TracePtr();
            }
            traced->wavelengthsNm = spectral.wavelengths();
            if (job.counted) {
                ++lensFlareTraces;
            }

            return traced;
        };
        if (ghosts) {
            const LensFlareTraceCache::TracePtr traced = job.traceCache.get(key, trace, aborted, lights.size());
            if (!traced) {
                return false;
            }
            std::vector<Optics::Rgb> colours;
            if (LensFlareRaster::sampleColours(traced->wavelengthsNm, params.subWavelengths, light.illuminant, job.xyzToWorking, light.white, light.tint, light.intensity, &colours)) {
                if (job.counted) {
                    ++lensFlareGhostRasters;
                }
                LensFlareRaster::RasterSettings sized = raster;
                sized.lightSize = light.size;
                if (!LensFlareRaster::rasteriseGhosts(traced->meshes, job.ghostImage, colours, sized, nThreads, aborted, ghosts)) {
                    return false;
                }
            }
        }

        if (!starbursts || !starburstOn) {
            continue;
        }
        starburstSettings.lightX = 2. * (light.x - film.x1) / formatWidth - 1.;
        starburstSettings.lightY = 2. * (light.y - film.y1) / formatHeight - 1.;
        const std::shared_ptr<const LensFlareStarburst::Texture> starburst = LensFlareStarburst::sharedCache().get(starburstSettings, nThreads, aborted, job.loadStarburst, lights.size());
        if (aborted()) {
            return false;
        }
        std::vector<Optics::Rgb> table;
        if (!starburst || !LensFlareStarburst::spectrumTable(light.illuminant, job.xyzToWorking, light.white, light.tint, light.intensity * params.starburstIntensity, &table)) {
            continue;
        }
        LensFlareStarburst::Layout layout;
        layout.window = raster.window;
        layout.lightX = raster.renderScale * light.x / par;
        layout.lightY = raster.renderScale * light.y;
        layout.mmPerPixelY = params.sensorWidth / (raster.renderScale * formatWidth);
        layout.mmPerPixelX = layout.mmPerPixelY * par;
        layout.renderScale = raster.renderScale;
        if (!LensFlareStarburst::rasteriseStarburst(*starburst, table, starburstSampler, layout, nThreads, aborted, starbursts)) {
            return false;
        }
    }

    return true;
} // drawFlareLights

} // namespace

bool
LensFlare::drawFlare(const RenderActionArgs& args,
                     const std::function<bool()>& aborted,
                     const Buffers& buffers)
{
    ++lensFlareDraws;
    const LensFlareOp& flare = op();
    const KnobReader reader(args.time, args.view);
    LensFlareOp::Params params = bakeParams(flare, reader);

    std::vector<LightValues> lights = knobLights(flare, reader, lightSizeRadians(params));

    Optics::Prescription lens;
    std::string error;
    if (!flare.lensKnobs.resolve(reader, &lens, &error)) {
        setRenderError(lensErrorMessage(error));

        return true;
    }
    Optics::ParaxialFacts facts;
    if (!Optics::paraxialFacts(lens, &facts, &error)) {
        setRenderError(lensErrorMessage(error));

        return true;
    }
    const std::string settingsError = settingsErrorMessage(params);
    if (!settingsError.empty()) {
        setRenderError(settingsError);

        return true;
    }
    const Optics::ApertureParams aperture = flare.ghostAperture.params(reader);
    const Optics::ApertureParams starburstApertureParams = flare.starburstAperture.params(reader);
    const EffectInstancePtr apertureInput = apertureInputUsed(flare, reader, kLensFlareInputGhostAperture) ? getInput(kLensFlareInputGhostAperture) : EffectInstancePtr();
    if (apertureInput && wholeFrameSourceIsInfinite(*this, kLensFlareInputGhostAperture, args.time, args.view)) {
        setRenderError(infiniteApertureMessage("Ghost Aperture"));

        return true;
    }
    const EffectInstancePtr starburstInput = apertureInputUsed(flare, reader, kLensFlareInputStarburstAperture) ? getInput(kLensFlareInputStarburstAperture) : EffectInstancePtr();
    if (starburstInput && wholeFrameSourceIsInfinite(*this, kLensFlareInputStarburstAperture, args.time, args.view)) {
        setRenderError(infiniteApertureMessage("Starburst Aperture"));

        return true;
    }

    LensFlareUsdLights::Result usd;
    switch (occludedUsdLights(args, &usd, &error)) {
    case LensFlareUsdLights::eOutcomeOk:
        break;
    case LensFlareUsdLights::eOutcomeFailed:
        setRenderError(error);

        return true;
    case LensFlareUsdLights::eOutcomeAborted:
        return false;
    }
    if (_usdLights->isActive()) {
        params.sensorWidth = usd.sensorWidthMm;
    }
    appendUsdLights(usd, lightSizeRadians(params), &lights);

    setRenderError(std::string());

    const int nThreads = appPTR->getNCPUsAvailableForEffect();
    const std::string vendor = flare.lensKnobs.glassVendor(reader);
    const double abbeOffset = flare.lensKnobs.abbeOffset(reader);
    const bool useAspheric = flare.lensKnobs.useAspheric(reader);
    const std::vector<Optics::Coating> coatings = flare.coatings(lens.surfaces.size());
    const int isolateGhost = params.isolateGhost ? params.ghost : -1;

    const LensFlareTraceCache::Key baseKey = traceBaseKey(lens, vendor, abbeOffset, useAspheric, coatings, params, isolateGhost);

    const NodeMetadataConstPtr metadata = getRenderMetadata(args.time, args.view);
    double par = 1.;
    const LensFlareGhosts::FilmFormat film = filmOf(metadata, &par);

    LensFlareGhostImage::Settings ghostSettings;
    ghostSettings.aperture = aperture;
    ghostSettings.resolution = params.ghostResolution;
    ghostSettings.distance = params.ghostDistance;
    ghostSettings.vignette = params.ghostVignette;
    std::vector<float> apertureLayer;
    // Makes the loader that reads input index's image into layer, and the key that stands for the
    // image in cache keys.
    const auto prepareImage = [&](int index,
                                  const EffectInstancePtr& input,
                                  std::vector<float>* layer,
                                  std::uint64_t* imageKey) -> std::function<bool(Optics::ApertureImage*)> {
        if (!input) {
            return std::function<bool(Optics::ApertureImage*)>();
        }
        *imageKey = apertureImageKey(*input, args.time, args.view, args.mappedScale);

        return [&, index, layer](Optics::ApertureImage* out) -> bool {
            RectI imageRoi;
            const ImagePtr image = getImage(index, args.time, args.mappedScale, args.view, NULL, NULL, true /*mapToClipPrefs*/, false /*dontUpscale*/, eStorageModeRAM, NULL, &imageRoi);
            if (aborted()) {
                return false;
            }
            if (!image || !PassExec::isFloatImage(image) || (image->getComponentsCount() == 0)) {
                return true;
            }
            const RectI bounds = image->getBounds();
            const int imageWidth = std::max(0, bounds.x2 - bounds.x1);
            const int imageHeight = std::max(0, bounds.y2 - bounds.y1);
            if ((imageWidth == 0) || (imageHeight == 0)) {
                return true;
            }
            layer->resize((std::size_t)imageWidth * imageHeight);
            Image::ReadAccess access(image.get());
            for (int y = 0; y < imageHeight; ++y) {
                PassExec::readChannelRow(image.get(), &access, bounds, (int)image->getComponentsCount(), 0, bounds.x1, bounds.y1 + y, imageWidth, 0.f, &(*layer)[(std::size_t)y * imageWidth]);
            }
            out->pixels = layer->data();
            out->width = imageWidth;
            out->height = imageHeight;

            return true;
        };
    };
    const LensFlareGhostImage::ImageLoader loadAperture = prepareImage(kLensFlareInputGhostAperture, apertureInput, &apertureLayer, &ghostSettings.imageKey);
    std::shared_ptr<const std::vector<float>> ghostPixels;
    if ((buffers.ghosts && !lights.empty()) || buffers.ghostImage) {
        ghostPixels = LensFlareGhostImage::sharedCache().get(ghostSettings, nThreads, aborted, loadAperture);
        if (aborted()) {
            return false;
        }
    }
    const double renderScale = args.mappedScale.toOfxPointD().x;
    if (buffers.ghostImage && ghostPixels && ((int)ghostPixels->size() == params.ghostResolution * params.ghostResolution)) {
        const float* pixels = ghostPixels->data();
        const int size = params.ghostResolution;
        drawCentred(centredImageRect(args.time, args.view, size), args.roi, renderScale, [pixels, size](int row) { return pixels + (std::size_t)row * size; }, buffers.ghostImage);
    }
    if (buffers.ghostAperture && !drawApertureCentred(aperture, loadAperture, centredImageRect(args.time, args.view, params.ghostResolution), args.roi, renderScale, nThreads, aborted, buffers.ghostAperture)) {
        return false;
    }
    // Settings the aperture rejects leave the ghosts unshaped rather than black.
    LensFlareRaster::GhostImage ghostImage;
    if (ghostPixels && ((int)ghostPixels->size() == params.ghostResolution * params.ghostResolution)) {
        ghostImage.pixels = ghostPixels->data();
        ghostImage.width = params.ghostResolution;
        ghostImage.height = params.ghostResolution;
    }

    LensFlareRaster::RasterSettings raster;
    raster.format = film;
    raster.sensorWidthMm = params.sensorWidth;
    raster.pixelAspectRatio = par;
    raster.renderScale = args.mappedScale.toOfxPointD().x;
    raster.window.x1 = args.roi.x1;
    raster.window.y1 = args.roi.y1;
    raster.window.x2 = args.roi.x2;
    raster.window.y2 = args.roi.y2;
    LensFlareGhostImage::applyStopScale(raster, params.fStop);
    raster.subWavelengths = params.subWavelengths;
    raster.supersample = params.supersample;
    raster.wireframe = params.wireframe;
    raster.isolateGhost = isolateGhost;

    const AppInstancePtr app = getApp();
    const ProjectPtr project = app ? app->getProject() : ProjectPtr();
    const ProjectColorManagementPtr cm = project ? project->getColorManagement() : ProjectColorManagementPtr();
    const Optics::Matrix3 xyzToWorking = Optics::xyzToWorkingSpace(cm ? cm->getConfig() : OCIO_NAMESPACE::ConstConfigRcPtr());

    const LensFlareGhosts::PreprocessSettings preprocess = preprocessSettingsOf(params, isolateGhost);
    const LensFlareGhosts::TriangleSettings triangles = triangleSettingsOf(params);

    LensFlareStarburst::Settings starburstSettings;
    starburstSettings.aperture = starburstApertureParams;
    starburstSettings.resolution = params.starburstResolution;
    std::vector<float> starburstLayer;
    const LensFlareStarburst::ImageLoader loadStarburst = prepareImage(kLensFlareInputStarburstAperture, starburstInput, &starburstLayer, &starburstSettings.imageKey);
    if (buffers.starburstAperture && !drawApertureCentred(starburstApertureParams, loadStarburst, centredImageRect(args.time, args.view, params.starburstResolution), args.roi, renderScale, nThreads, aborted, buffers.starburstAperture)) {
        return false;
    }
    if (buffers.diagram) {
        LensFlareDiagram::Settings diagram;
        diagram.width = params.diagramWidth;
        diagram.height = params.diagramHeight;
        diagram.ghost = params.ghost;
        diagram.divisions = params.diagramDivisions;
        diagram.xyzToWorking = xyzToWorking;
        // The diagram is a y-z section, so the first light's direction is taken without its x component: a light
        // with its own direction keeps its elevation, a film-placed one is moved to the film's centre column.
        const double centreX = 0.5 * (film.x1 + film.x2);
        const double lightY = lights.empty() ? 0.5 * (film.y1 + film.y2) : lights.front().y;
        diagram.direction = LensFlareGhosts::lightDirection(centreX, lightY, film, params.sensorWidth, facts.effectiveFocalLength);
        if (!lights.empty() && lights.front().hasDirection) {
            const Optics::Vec3& own = lights.front().direction;
            const double norm = std::hypot(own.y, own.z);
            if ((own.z > 0.) && (norm > 0.)) {
                diagram.direction = Optics::Vec3 { 0., own.y / norm, own.z / norm };
            }
        }
        Optics::TraceSystem system(lens, Optics::GlassCatalogue::shared(), vendor, abbeOffset, Optics::sampleWavelengths(params.wavelengths));
        system.setUseAspheric(useAspheric);
        system.setCoatings(coatings);
        if (!LensFlareDiagram::drawDiagram(system, diagram, raster.window, renderScale, nThreads, aborted, buffers.diagram)) {
            return false;
        }
    }
    if ((!buffers.ghosts && !buffers.starbursts) || lights.empty()) {
        return true;
    }
    const FlareLightsJob job {
        lens,
        vendor,
        abbeOffset,
        useAspheric,
        coatings,
        params,
        baseKey,
        facts.effectiveFocalLength,
        film,
        par,
        ghostImage,
        raster,
        xyzToWorking,
        preprocess,
        triangles,
        starburstSettings,
        loadStarburst,
        *_traceCache,
        true,
        nThreads,
    };

    return drawFlareLights(job, lights, aborted, buffers.ghosts, buffers.starbursts);
} // LensFlare::drawFlare

namespace {
constexpr double kPreviewLightU = 0.72;
constexpr double kPreviewLightV = 0.68;
constexpr int kPreviewWavelengths = 3;
constexpr int kPreviewMaxDivisions = 32;

LensFlarePreviewSettings::Light
defaultPreviewLight()
{
    LensFlarePreviewSettings::Light light;

    light.u = kPreviewLightU;
    light.v = kPreviewLightV;
    light.intensity = 1.;
    light.illuminant = kLensFlareDefaultIlluminant;

    return light;
}

LensFlareTraceCache&
previewTraceCache()
{
    static LensFlareTraceCache cache;

    return cache;
}
} // namespace

std::shared_ptr<const LensFlarePreviewSettings>
LensFlare::previewSettings(double time,
                           ViewIdx view)
{
    const LensFlareOp& flare = op();
    const KnobReader reader(time, view);
    std::shared_ptr<LensFlarePreviewSettings> settings = std::make_shared<LensFlarePreviewSettings>();

    settings->params = bakeParams(flare, reader);
    const RectD film = filmFormat(time, view);
    const double filmWidth = film.x2 - film.x1;
    const double filmHeight = film.y2 - film.y1;
    if ((filmWidth > 0.) && (filmHeight > 0.)) {
        for (const LightValues& light : knobLights(flare, reader, lightSizeRadians(settings->params))) {
            LensFlarePreviewSettings::Light placed;
            placed.u = (light.x - film.x1) / filmWidth;
            placed.v = (light.y - film.y1) / filmHeight;
            placed.intensity = light.intensity;
            placed.illuminant = light.illuminant;
            placed.tint = light.tint;
            settings->lights.push_back(placed);
        }
    }
    if (settings->lights.empty()) {
        settings->lights.push_back(defaultPreviewLight());
    }
    settings->coatingSeed = (std::uint64_t)(std::uint32_t)reader.valueOr(flare.coatingSeed, 0);
    const KnobDoublePtr wavelengthRange = flare.coatingWavelengthRange.lock();
    const KnobDoublePtr iorRange = flare.coatingIorRange.lock();
    if (wavelengthRange) {
        settings->coatingWavelengthNm = { reader.value(wavelengthRange, 0), reader.value(wavelengthRange, 1) };
    }
    if (iorRange) {
        settings->coatingIor = { reader.value(iorRange, 0), reader.value(iorRange, 1) };
    }
    settings->ghostAperture = flare.ghostAperture.params(reader);
    settings->starburstAperture = flare.starburstAperture.params(reader);
    const AppInstancePtr app = getApp();
    const ProjectPtr project = app ? app->getProject() : ProjectPtr();
    const ProjectColorManagementPtr cm = project ? project->getColorManagement() : ProjectColorManagementPtr();
    settings->xyzToWorking = Optics::xyzToWorkingSpace(cm ? cm->getConfig() : OCIO_NAMESPACE::ConstConfigRcPtr());

    return settings;
}

namespace {

// The flare a plane shows, and whether it draws ghosts or starbursts.
bool
drawsGhosts(LensFlareOutputEnum output)
{
    return (output == eLensFlareOutputComp) || (output == eLensFlareOutputFlare);
}

bool
drawsStarbursts(LensFlareOutputEnum output)
{
    return (output == eLensFlareOutputComp) || (output == eLensFlareOutputStarburst);
}

// The pixels of aperture input index the CPU reads at scale: its whole region of definition.
// Empty when the input is not connected or its region cannot be had.
RectI
aperturePixels(const EffectInstance& effect,
               int index,
               double time,
               ViewIdx view,
               const RenderScale& scale)
{
    const EffectInstancePtr input = effect.getInput(index);
    RectD rod;
    bool isProjectFormat = false;
    if (!input || (input->getRegionOfDefinition_public(input->getRenderHash(), time, scale, view, &rod, &isProjectFormat) != eStatusOK) || rod.isNull()) {
        return RectI();
    }
    const NodeMetadataConstPtr metadata = effect.getRenderMetadata(time, view);

    return PassExec::toPixelEnclosing(rod, scale, metadata ? metadata->getPixelAspectRatio(index) : 1.);
}

#ifdef NATRON_HAVE_GPU
gpu::GpuRuntime*
gpuRuntime()
{
    GpuContext* context = appPTR ? appPTR->getGpuContext() : nullptr;

    return (context && context->isAvailable()) ? context->runtime() : nullptr;
}

// One light's ghosts traced on the device, with the wavelengths they were traced at.
struct GpuFlareGhosts {
    gpu::GpuLensFlareTrace trace;
    gpu::GpuLensFlareTriangles triangles;
    std::vector<double> wavelengthsNm;
    // Set when the preprocess kept no ghost, which leaves the light without ghosts.
    bool empty = false;
};

// Recent device work of every LensFlare on one runtime. Traces are keyed by the CPU trace cache's
// key and the sub-wavelengths their triangles carry; images and textures as the CPU caches key them.
struct GpuFlareCaches {
    const void* runtime = nullptr;
    gpu::GpuLensFlareCache<GpuFlareGhosts> ghosts { 32 };
    gpu::GpuLensFlareGhostImageCache ghostImages { 2 };
    gpu::GpuLensFlareStarburstCache starbursts { 32 };
};

struct GpuFlareRegistry {
    std::mutex mutex;
    std::list<std::shared_ptr<GpuFlareCaches>> entries;

    // Returns the entries pred picks rather than destroying them here, so their device memory is
    // freed outside the lock.
    template <typename Pred>
    std::list<std::shared_ptr<GpuFlareCaches>> take(Pred pred)
    {
        std::list<std::shared_ptr<GpuFlareCaches>> taken;
        std::lock_guard<std::mutex> lock(mutex);
        for (auto it = entries.begin(); it != entries.end();) {
            const auto next = std::next(it);
            if (pred(**it)) {
                taken.splice(taken.end(), entries, it);
            }
            it = next;
        }

        return taken;
    }
};

GpuFlareRegistry&
gpuFlareRegistry()
{
    static GpuFlareRegistry* registry = new GpuFlareRegistry;
    static std::once_flag registered;
    std::call_once(registered, []() {
        GpuContext::addLossReleaser([]() {
            (void)gpuFlareRegistry().take([](const GpuFlareCaches&) { return true; });
        });
        GpuContext::addTeardownWaiter([](const gpu::GpuRuntime& runtime) {
            const void* const gone = &runtime;
            (void)gpuFlareRegistry().take([gone](const GpuFlareCaches& caches) { return caches.runtime == gone; });

            return true;
        });
    });

    return *registry;
}

std::shared_ptr<GpuFlareCaches>
gpuFlareCaches(const gpu::GpuRuntime& runtime)
{
    GpuFlareRegistry& registry = gpuFlareRegistry();
    std::lock_guard<std::mutex> lock(registry.mutex);

    for (const std::shared_ptr<GpuFlareCaches>& caches : registry.entries) {
        if (caches->runtime == &runtime) {
            return caches;
        }
    }
    std::shared_ptr<GpuFlareCaches> caches = std::make_shared<GpuFlareCaches>();
    caches->runtime = &runtime;
    registry.entries.push_back(caches);

    return caches;
}

void
clearGpuFlareCaches()
{
    (void)gpuFlareRegistry().take([](const GpuFlareCaches&) { return true; });
}

// A starburst texture made from the Starburst Aperture input's image, which renderOpGpu() records
// in the region, after the input it reads.
struct GpuFlareStarburstBuild {
    std::vector<uint32_t> tables;
    uint32_t size = 0;
    double opening = 1.;
};

struct GpuFlareLight {
    // Null when the light draws no ghosts.
    std::shared_ptr<const GpuFlareGhosts> ghosts;
    std::vector<std::array<double, 3>> colours;
    // Null when the light draws no starburst or draws one starburstBuild makes.
    std::shared_ptr<const gpu::GpuLensFlareStarburstTexture> starburst;
    std::shared_ptr<const GpuFlareStarburstBuild> starburstBuild;
    std::vector<std::array<double, 3>> spectrum;
    double lightX = 0.;
    double lightY = 0.;
    // LightValues::size.
    double size = 0.;
};

// What prepareOpGpu() hands renderOpGpu(): everything but the window the region draws.
struct GpuFlarePrepared {
    LensFlareOutputEnum output = eLensFlareOutputComp;
    double renderScale = 1.;
    // Where the Ghost, Ghost Aperture or Starburst Aperture output's image sits, at render scale 1.
    RectI centred;
    // The aperture mask an aperture output shows, made in the region from these tables and, when
    // maskInput is not -1, that input's pixels maskPixels. Empty tables leave the output black.
    std::vector<uint32_t> maskTables;
    int maskInput = -1;
    RectI maskPixels;
    std::vector<GpuFlareLight> lights;
    std::shared_ptr<const gpu::GpuBuffer> ghostImage;
    uint32_t ghostImageSize = 0;
    // Set when renderOpGpu() makes the ghost image from the Ghost Aperture input's image, from
    // these tables and settings, in place of ghostImage.
    std::vector<uint32_t> ghostImageTables;
    gpu::GpuLensFlareGhostImageSettings ghostImageSettings;
    // The pixels of each aperture input the images are made from, empty for one that makes none.
    RectI ghostAperture;
    RectI starburstAperture;
    gpu::GpuLensFlareRasterSettings raster;
    gpu::GpuLensFlareStarburstSettings starburst;
};

template <typename T>
std::shared_ptr<T>
findPending(const std::vector<std::pair<std::vector<std::uint64_t>, std::shared_ptr<T>>>& pending,
            const std::vector<std::uint64_t>& key)
{
    for (const std::pair<std::vector<std::uint64_t>, std::shared_ptr<T>>& entry : pending) {
        if (entry.first == key) {
            return entry.second;
        }
    }

    return std::shared_ptr<T>();
}

typedef std::function<gpu::GpuRecordContext*()> GpuFlareRecorder;
typedef std::function<StatusEnum()> GpuFlareRecordFailure;
typedef std::vector<std::pair<const GpuFlareStarburstBuild*, std::shared_ptr<gpu::GpuLensFlareStarburstTexture>>> GpuFlareBuiltTextures;

void
setGpuFlareSettings(const LensFlareOp::Params& params,
                    const LensFlareGhosts::FilmFormat& film,
                    double par,
                    double renderScale,
                    int isolateGhost,
                    GpuFlarePrepared* result)
{
    const double formatWidth = film.x2 - film.x1;
    LensFlareRaster::RasterSettings raster;

    LensFlareGhostImage::applyStopScale(raster, params.fStop);
    result->renderScale = renderScale;
    result->raster.format = film;
    result->raster.sensorWidthMm = params.sensorWidth;
    result->raster.pixelAspectRatio = par;
    result->raster.renderScale = renderScale;
    result->raster.stopScale = raster.stopScale;
    result->raster.subWavelengths = params.subWavelengths;
    result->raster.supersample = params.supersample;
    result->raster.wireframe = params.wireframe;
    result->raster.isolateGhost = isolateGhost;
    const LensFlareStarburst::Sampler sampler = starburstSamplerOf(params);
    result->starburst.sampleBits = sampler.sampleBits;
    result->starburst.scale = sampler.scale;
    result->starburst.blur = sampler.blur;
    result->starburst.rotation = sampler.rotation;
    result->starburst.rotationWeight = sampler.rotationWeight;
    result->starburst.vignetting = sampler.vignetting;
    result->starburst.fNumber = sampler.fNumber;
    result->starburst.renderScale = renderScale;
    if (formatWidth > 0.) {
        result->starburst.mmPerPixelY = params.sensorWidth / (renderScale * formatWidth);
        result->starburst.mmPerPixelX = result->starburst.mmPerPixelY * par;
    }
}

struct GpuFlareLightsJob {
    const Optics::Prescription& lens;
    const std::string& vendor;
    double abbeOffset;
    bool useAspheric;
    const std::vector<Optics::Coating>& coatings;
    const LensFlareOp::Params& params;
    const LensFlareTraceCache::Key& baseKey;
    double effectiveFocalLength;
    const LensFlareGhosts::FilmFormat& film;
    double par;
    double renderScale;
    const Optics::Matrix3& xyzToWorking;
    const LensFlareGhosts::PreprocessSettings& preprocess;
    const LensFlareGhosts::TriangleSettings& triangles;
    const LensFlareStarburst::Settings& starburst;
    bool ghostsWanted;
    bool starburstOn;
    // Null fits the grids again for every light.
    LensFlareGridCache* gridCache;
    // Null records every trace and texture again.
    GpuFlareCaches* caches;
    // Off for work that is not a node's render, which the trace counters do not count.
    bool counted;
    int nThreads;
};

// Kept apart from the caches until the device work is done, so no other render reuses an unfinished trace.
struct GpuFlarePending {
    std::vector<std::pair<std::vector<std::uint64_t>, std::shared_ptr<GpuFlareGhosts>>> ghosts;
    std::vector<std::pair<std::vector<std::uint64_t>, std::shared_ptr<gpu::GpuLensFlareStarburstTexture>>> starbursts;
    std::vector<std::pair<std::vector<std::uint64_t>, std::shared_ptr<GpuFlareStarburstBuild>>> starburstBuilds;
};

StatusEnum
recordGpuFlareLights(const GpuFlareLightsJob& job,
                     const std::vector<LightValues>& lights,
                     const GpuFlareRecorder& recorderFor,
                     const GpuFlareRecordFailure& recordFailed,
                     const std::function<bool()>& aborted,
                     GpuFlarePending* pending,
                     GpuFlarePrepared* result)
{
    const LensFlareOp::Params& params = job.params;
    const LensFlareGhosts::FilmFormat& film = job.film;
    const double formatWidth = film.x2 - film.x1;
    const double formatHeight = film.y2 - film.y1;
    const int starburstSize = params.starburstResolution;
    const bool starburstSizeValid = (starburstSize >= 2) && ((starburstSize & (starburstSize - 1)) == 0);
    LensFlareStarburst::Settings starburstSettings = job.starburst;
    std::string error;
    const double focalLengthX = LensFlareGhosts::focalLengthX(job.lens, job.effectiveFocalLength);

    for (const LightValues& light : lights) {
        GpuFlareLight drawn;
        const Optics::Vec3 direction = lightDirectionOf(light, film, params.sensorWidth, job.effectiveFocalLength, focalLengthX);
        LensFlareGhosts::PreprocessSettings preprocess = job.preprocess;
        preprocess.measureSourceJacobian = light.size > 0.;
        const LensFlareTraceCache::Key key = directionKey(job.baseKey, direction, preprocess);
        if (job.ghostsWanted) {
            LensFlareTraceCache::Key deviceKey = key;
            deviceKey.push_back((std::uint64_t)params.subWavelengths);
            std::shared_ptr<const GpuFlareGhosts> ghosts = job.caches ? job.caches->ghosts.find(deviceKey) : std::shared_ptr<const GpuFlareGhosts>();
            if (!ghosts) {
                ghosts = findPending(pending->ghosts, deviceKey);
            }
            if (!ghosts) {
                LensFlareGridCache::GridsPtr grids = job.gridCache ? job.gridCache->find(key) : LensFlareGridCache::GridsPtr();
                const Optics::GlassCatalogue& catalogue = Optics::GlassCatalogue::shared();
                if (!grids) {
                    Optics::TraceSystem single(job.lens, catalogue, job.vendor, job.abbeOffset, { LensFlareGhosts::kPreprocessWavelengthNm });
                    single.setUseAspheric(job.useAspheric);
                    single.setCoatings(job.coatings);
                    std::shared_ptr<std::vector<LensFlareGhosts::GhostGrid>> fitted = std::make_shared<std::vector<LensFlareGhosts::GhostGrid>>();
                    if (!LensFlareGhosts::preprocessGhosts(single, 0, direction, preprocess, job.nThreads, aborted, fitted.get())) {
                        return eStatusFailed;
                    }
                    if (job.counted) {
                        ++lensFlarePreprocesses;
                    }
                    grids = fitted;
                    if (job.gridCache) {
                        job.gridCache->insert(key, grids);
                    }
                }
                Optics::TraceSystem spectral(job.lens, catalogue, job.vendor, job.abbeOffset, Optics::sampleWavelengths(params.wavelengths));
                spectral.setUseAspheric(job.useAspheric);
                spectral.setCoatings(job.coatings);
                std::shared_ptr<GpuFlareGhosts> traced = std::make_shared<GpuFlareGhosts>();
                traced->wavelengthsNm = spectral.wavelengths();
                traced->empty = grids->empty();
                if (!traced->empty) {
                    gpu::GpuLensFlareLensDesc desc;
                    if (!gpu::describeLensFlareLens(spectral, desc, &error)) {
                        return eStatusFailed;
                    }
                    gpu::GpuRecordContext* context = recorderFor();
                    if (!context) {
                        return eStatusFailed;
                    }
                    std::shared_ptr<gpu::GpuLensFlareLens> deviceLens = std::make_shared<gpu::GpuLensFlareLens>();
                    // A stopped submit leaves the work running, which must not touch freed buffers.
                    context->hold(deviceLens);
                    context->hold(traced);
                    if (!gpu::recordLensFlareLens(*context, desc, *deviceLens) || !gpu::recordLensFlareTrace(*context, *deviceLens, *grids, direction, traced->trace)) {
                        return recordFailed();
                    }
                    context->computeBarrier();
                    const uint32_t samples = gpu::lensFlareSampleCount((uint32_t)traced->wavelengthsNm.size(), params.subWavelengths);
                    if (!gpu::recordLensFlareTriangles(*context, traced->trace, job.triangles, samples, traced->triangles)) {
                        return recordFailed();
                    }
                }
                pending->ghosts.emplace_back(deviceKey, traced);
                ghosts = traced;
            }
            std::vector<Optics::Rgb> colours;
            if (!ghosts->empty && LensFlareRaster::sampleColours(ghosts->wavelengthsNm, params.subWavelengths, light.illuminant, job.xyzToWorking, light.white, light.tint, light.intensity, &colours)) {
                drawn.ghosts = ghosts;
                drawn.colours.assign(colours.begin(), colours.end());
                drawn.size = light.size;
            }
        }

        if (job.starburstOn && starburstSizeValid) {
            starburstSettings.lightX = 2. * (light.x - film.x1) / formatWidth - 1.;
            starburstSettings.lightY = 2. * (light.y - film.y1) / formatHeight - 1.;
            const std::vector<std::uint64_t> textureKey = LensFlareStarburst::cacheKey(starburstSettings);
            Optics::ApertureFrame frame;
            frame.width = starburstSize;
            frame.height = starburstSize;
            if (LensFlareStarburst::parallaxApplies(starburstSettings.aperture)) {
                frame.lightX = starburstSettings.lightX;
                frame.lightY = starburstSettings.lightY;
            }
            std::shared_ptr<const gpu::GpuLensFlareStarburstTexture> texture;
            std::shared_ptr<const GpuFlareStarburstBuild> build;
            const bool fromInput = !result->starburstAperture.isNull();
            if (fromInput) {
                // The input's image is made in the region, so the texture is too, and is never cached.
                build = findPending(pending->starburstBuilds, textureKey);
                if (!build) {
                    std::shared_ptr<GpuFlareStarburstBuild> made = std::make_shared<GpuFlareStarburstBuild>();
                    made->tables = Optics::buildApertureTables(starburstSettings.aperture, frame, result->starburstAperture.width(), result->starburstAperture.height());
                    made->size = (uint32_t)starburstSize;
                    made->opening = LensFlareStarburst::apertureOpening(starburstSettings.aperture);
                    // The CPU draws no starburst for settings the aperture rejects.
                    if (Optics::apertureTablesValid(made->tables.data(), made->tables.size())) {
                        pending->starburstBuilds.emplace_back(textureKey, made);
                        build = made;
                    }
                }
            } else {
                texture = job.caches ? job.caches->starbursts.find(textureKey) : std::shared_ptr<const gpu::GpuLensFlareStarburstTexture>();
                if (!texture) {
                    texture = findPending(pending->starbursts, textureKey);
                }
            }
            if (!fromInput && !texture) {
                const std::vector<uint32_t> tables = Optics::buildApertureTables(starburstSettings.aperture, frame, 0, 0);
                // The CPU draws no starburst for settings the aperture rejects.
                if (Optics::apertureTablesValid(tables.data(), tables.size())) {
                    gpu::GpuRecordContext* context = recorderFor();
                    if (!context) {
                        return eStatusFailed;
                    }
                    std::shared_ptr<gpu::GpuLensFlareStarburstTexture> made = std::make_shared<gpu::GpuLensFlareStarburstTexture>();
                    context->hold(made);
                    if (!gpu::recordLensFlareStarburstTexture(*context, tables, nullptr, (uint32_t)starburstSize, LensFlareStarburst::apertureOpening(starburstSettings.aperture), *made)) {
                        return recordFailed();
                    }
                    pending->starbursts.emplace_back(textureKey, made);
                    texture = made;
                }
            }
            std::vector<Optics::Rgb> spectrum;
            if ((texture || build) && LensFlareStarburst::spectrumTable(light.illuminant, job.xyzToWorking, light.white, light.tint, light.intensity * params.starburstIntensity, &spectrum)) {
                drawn.starburst = texture;
                drawn.starburstBuild = build;
                drawn.spectrum.assign(spectrum.begin(), spectrum.end());
                drawn.lightX = job.renderScale * light.x / job.par;
                drawn.lightY = job.renderScale * light.y;
            }
        }
        if (drawn.ghosts || drawn.starburst || drawn.starburstBuild) {
            result->lights.push_back(std::move(drawn));
        }
    }

    return eStatusOK;
} // recordGpuFlareLights

std::shared_ptr<gpu::GpuBuffer>
recordGpuGhostImage(const std::vector<uint32_t>& tables,
                    const LensFlareOp::Params& params,
                    const GpuFlareRecorder& recorderFor,
                    const GpuFlareRecordFailure& recordFailed,
                    StatusEnum* failure)
{
    gpu::GpuRecordContext* context = recorderFor();
    if (!context) {
        *failure = eStatusFailed;

        return std::shared_ptr<gpu::GpuBuffer>();
    }
    std::shared_ptr<gpu::GpuBuffer> made = std::make_shared<gpu::GpuBuffer>();
    const VkDeviceSize bytes = (VkDeviceSize)params.ghostResolution * params.ghostResolution * sizeof(float);
    if (!gpu::GpuBuffer::createDeviceLocal(context->device(), bytes, gpu::kGpuBufferDefaultUsage, *made)) {
        *failure = eStatusOutOfMemory;

        return std::shared_ptr<gpu::GpuBuffer>();
    }
    context->hold(made);
    gpu::GpuLensFlareGhostImageSettings imageSettings;
    imageSettings.resolution = (uint32_t)params.ghostResolution;
    imageSettings.distance = params.ghostDistance;
    imageSettings.vignette = params.ghostVignette;
    imageSettings.wavelengthMetres = LensFlareGhostImage::kWavelengthMetres;
    imageSettings.windowMetres = LensFlareGhostImage::kWindowMetres;
    if (!gpu::recordLensFlareGhostImage(*context, tables, nullptr, imageSettings, *made)) {
        *failure = recordFailed();

        return std::shared_ptr<gpu::GpuBuffer>();
    }

    return made;
}

// builtTextures replace the starburst textures of the lights' starburstBuilds, which an input-made
// starburst has instead of a cached texture.
StatusEnum
recordGpuFlareComp(gpu::GpuRecordContext& context,
                   const GpuFlarePrepared& flare,
                   const RectI& rect,
                   const gpu::GpuBuffer* ghostImage,
                   const GpuFlareBuiltTextures& builtTextures,
                   gpu::GpuBuffer** image)
{
    const uint32_t width = (uint32_t)rect.width();
    const uint32_t height = (uint32_t)rect.height();
    std::vector<gpu::GpuLensFlareRasterLight> ghostLights;
    for (const GpuFlareLight& light : flare.lights) {
        if (light.ghosts) {
            gpu::GpuLensFlareRasterLight drawn;
            drawn.trace = &light.ghosts->trace;
            drawn.triangles = &light.ghosts->triangles;
            drawn.colours = light.colours;
            drawn.lightSize = light.size;
            ghostLights.push_back(std::move(drawn));
        }
    }
    *image = nullptr;
    if (!ghostLights.empty()) {
        if (!context.isRaster()) {
            return eStatusFailed;
        }
        gpu::GpuLensFlareRasterSettings settings = flare.raster;
        settings.windowX1 = rect.x1;
        settings.windowY1 = rect.y1;
        settings.windowX2 = rect.x2;
        settings.windowY2 = rect.y2;
        std::shared_ptr<gpu::GpuLensFlareRaster> raster = std::make_shared<gpu::GpuLensFlareRaster>();
        context.hold(raster);
        if (!gpu::recordLensFlareRasterLights(context, ghostLights, ghostImage, ghostImage ? flare.ghostImageSize : 0, ghostImage ? flare.ghostImageSize : 0, settings, *raster)) {
            return context.ranOutOfMemory() ? eStatusOutOfMemory : eStatusFailed;
        }
        *image = &raster->image;
    } else {
        gpu::GpuBuffer* black = nullptr;
        const VkDeviceSize bytes = (VkDeviceSize)width * height * 4 * sizeof(float);
        if (!context.scratch(bytes, black) || !black || !context.fillBuffer(*black, bytes, 0)) {
            return context.ranOutOfMemory() ? eStatusOutOfMemory : eStatusFailed;
        }
        *image = black;
    }

    gpu::GpuLensFlareStarburstSettings starburst = flare.starburst;
    starburst.windowX1 = rect.x1;
    starburst.windowY1 = rect.y1;
    starburst.windowX2 = rect.x2;
    starburst.windowY2 = rect.y2;
    for (const GpuFlareLight& light : flare.lights) {
        const gpu::GpuLensFlareStarburstTexture* texture = light.starburst.get();
        for (const auto& entry : builtTextures) {
            if (entry.first == light.starburstBuild.get()) {
                texture = entry.second.get();
            }
        }
        if (!texture) {
            continue;
        }
        starburst.lightX = light.lightX;
        starburst.lightY = light.lightY;
        context.computeBarrier();
        if (!gpu::recordLensFlareStarburst(context, *texture, light.spectrum, starburst, **image)) {
            return context.ranOutOfMemory() ? eStatusOutOfMemory : eStatusFailed;
        }
    }

    return eStatusOK;
} // recordGpuFlareComp

struct PreviewGpuUsers {
    std::mutex mutex;
    std::condition_variable ended;
    int running = 0;
};

PreviewGpuUsers&
previewGpuUsers()
{
    // Never destroyed, since the runtime's teardown may run after static destruction began.
    static PreviewGpuUsers* users = new PreviewGpuUsers;

    return *users;
}

const std::chrono::seconds kPreviewTeardownWait(2);
const uint64_t kGpuSubmitTimeoutNs = 30'000'000'000ull;

// Waits for previews on every runtime, since a preview counts itself in before it knows its runtime.
bool
waitForPreviews(const gpu::GpuRuntime&)
{
    PreviewGpuUsers& users = previewGpuUsers();
    std::unique_lock<std::mutex> lock(users.mutex);

    return users.ended.wait_for(lock, kPreviewTeardownWait, [&]() { return users.running == 0; });
}

// Counts a preview in before it touches the runtime and takes its hold, which teardown refuses once it began: a
// preview counted in after the teardown waiter looked finds no hold, and one counted in before is waited for.
class PreviewGpuLease {
public:
    explicit PreviewGpuLease(GpuContext& context)
    {
        static std::once_flag registered;
        std::call_once(registered, []() { GpuContext::addTeardownWaiter(waitForPreviews); });
        PreviewGpuUsers& users = previewGpuUsers();
        {
            std::lock_guard<std::mutex> lock(users.mutex);
            ++users.running;
        }
        _hold = context.holdRuntime();
    }

    ~PreviewGpuLease()
    {
        _hold.reset();
        PreviewGpuUsers& users = previewGpuUsers();
        {
            std::lock_guard<std::mutex> lock(users.mutex);
            --users.running;
        }
        users.ended.notify_all();
    }

    bool granted() const
    {
        return (bool)_hold;
    }

    void releaseHold()
    {
        _hold.reset();
    }

    void retakeHold(GpuContext& context)
    {
        _hold = context.holdRuntime();
    }

    PreviewGpuLease(const PreviewGpuLease&) = delete;
    PreviewGpuLease& operator=(const PreviewGpuLease&) = delete;

private:
    std::shared_ptr<void> _hold;
};

enum class PreviewGpuOutcome {
    Drawn,
    Aborted,
    Unavailable,
};

// Unavailable rather than failed, since the caller then draws the preview on the CPU.
PreviewGpuOutcome
renderPreviewGpu(const GpuFlareLightsJob& job,
                 const std::vector<LightValues>& lights,
                 const Optics::ApertureParams& ghostAperture,
                 int width,
                 int height,
                 const std::function<bool()>& aborted,
                 std::vector<float>* rgb)
{
    GpuContext* const gpuContext = appPTR ? appPTR->getGpuContext() : nullptr;
    // A preview does not wait for a GPU that is still starting, since the CPU draws it meanwhile.
    if (!gpuContext || gpuContext->isInitializing()) {
        return PreviewGpuOutcome::Unavailable;
    }
    PreviewGpuLease lease(*gpuContext);
    if (!lease.granted()) {
        return PreviewGpuOutcome::Unavailable;
    }
    // Recovery refuses to recreate the runtime while any hold is alive, this one included.
    lease.releaseHold();
    if (!gpuContext->recoverIfLost() || !gpuContext->isAvailable()) {
        return PreviewGpuOutcome::Unavailable;
    }
    lease.retakeHold(*gpuContext);
    gpu::GpuRuntime* const runtime = lease.granted() ? gpuContext->runtime() : nullptr;
    if (!runtime || runtime->isLost() || !runtime->device().rasterFloatBlend()) {
        return PreviewGpuOutcome::Unavailable;
    }
    const auto failed = [&aborted]() {
        return aborted() ? PreviewGpuOutcome::Aborted : PreviewGpuOutcome::Unavailable;
    };

    std::shared_ptr<GpuFlarePrepared> flare = std::make_shared<GpuFlarePrepared>();
    const int isolateGhost = job.params.isolateGhost ? job.params.ghost : -1;
    setGpuFlareSettings(job.params, job.film, job.par, job.renderScale, isolateGhost, flare.get());

    std::unique_ptr<gpu::GpuRecordContext> recorder;
    const auto recorderFor = [&]() -> gpu::GpuRecordContext* {
        if (!recorder) {
            if (!runtime->newRecordContext(recorder) || !recorder) {
                recorder.reset();

                return nullptr;
            }
            recorder->setAbortCheck(aborted);
        }

        return recorder.get();
    };
    const auto recordFailed = []() -> StatusEnum {
        return eStatusFailed;
    };
    GpuFlarePending pending;
    if (recordGpuFlareLights(job, lights, recorderFor, recordFailed, aborted, &pending, flare.get()) != eStatusOK) {
        return failed();
    }
    bool anyGhosts = false;
    for (const GpuFlareLight& light : flare->lights) {
        anyGhosts = anyGhosts || light.ghosts;
    }
    if (anyGhosts && (job.params.ghostResolution > 0)) {
        Optics::ApertureFrame frame;
        frame.width = job.params.ghostResolution;
        frame.height = job.params.ghostResolution;
        const std::vector<uint32_t> tables = Optics::buildApertureTables(ghostAperture, frame, 0, 0);
        // Settings the aperture rejects leave the ghosts unshaped rather than black, as on the CPU.
        if (Optics::apertureTablesValid(tables.data(), tables.size())) {
            StatusEnum failure = eStatusFailed;
            const std::shared_ptr<gpu::GpuBuffer> made = recordGpuGhostImage(tables, job.params, recorderFor, recordFailed, &failure);
            if (!made) {
                return failed();
            }
            flare->ghostImage = made;
            flare->ghostImageSize = (uint32_t)job.params.ghostResolution;
        }
    }
    if (recorder && !recorder->submitAndWait(kGpuSubmitTimeoutNs, aborted)) {
        return failed();
    }

    std::unique_ptr<gpu::GpuRecordContext> raster;
    if (!runtime->newRasterRecordContext(raster) || !raster) {
        return failed();
    }
    raster->setAbortCheck(aborted);
    // A stopped submit leaves the work running, which must not touch freed buffers.
    raster->hold(flare);
    gpu::GpuBuffer* image = nullptr;
    if ((recordGpuFlareComp(*raster, *flare, RectI(0, 0, width, height), flare->ghostImage.get(), GpuFlareBuiltTextures(), &image) != eStatusOK) || !image) {
        return failed();
    }
    if (!raster->submitAndWait(kGpuSubmitTimeoutNs, aborted)) {
        return failed();
    }
    std::vector<float> rgba((std::size_t)width * height * 4);
    gpu::StreamOptions options;
    options.family = raster->handoffFamily();
    gpu::TimelineValue downloaded;
    if (!runtime->download(*image, 0, gpu::HostRange { rgba.data(), (VkDeviceSize)(rgba.size() * sizeof(float)) }, downloaded, options) || !runtime->wait(downloaded)) {
        return failed();
    }
    rgb->resize((std::size_t)width * height * 3);
    for (std::size_t i = 0, n = (std::size_t)width * height; i < n; ++i) {
        for (std::size_t c = 0; c < 3; ++c) {
            (*rgb)[3 * i + c] = rgba[4 * i + c];
        }
    }

    return PreviewGpuOutcome::Drawn;
} // renderPreviewGpu
#endif // NATRON_HAVE_GPU

} // namespace

bool
LensFlare::renderPreview(const Optics::Prescription& lens,
                         const Optics::LensPreviewContext& context,
                         int width,
                         int height,
                         const std::function<bool()>& aborted,
                         std::vector<float>* rgb,
                         std::vector<std::pair<double, double>>* lightPixels)
{
    if (lightPixels) {
        lightPixels->clear();
    }
    if ((width < 1) || (height < 1) || !rgb) {
        return false;
    }
    std::shared_ptr<const LensFlarePreviewSettings> given;
    if (const std::shared_ptr<const LensFlarePreviewSettings>* held = std::any_cast<std::shared_ptr<const LensFlarePreviewSettings>>(&context.nodeSettings)) {
        given = *held;
    }
    LensFlarePreviewSettings settings;
    if (given) {
        settings = *given;
    } else {
        LensFlareOp defaults;
        const KnobReader reader(0., ViewIdx(0));
        settings.params = defaults.bake(reader);
        settings.lights.push_back(defaultPreviewLight());
        settings.ghostAperture.blades = kLensFlareDefaultGhostBlades;
        settings.xyzToWorking = Optics::xyzToWorkingSpace(OCIO_NAMESPACE::ConstConfigRcPtr());
    }
    LensFlareOp::Params params = settings.params;
    params.wavelengths = kPreviewWavelengths;
    params.maxDivisions = kPreviewMaxDivisions;
    params.minDivisions = std::min(params.minDivisions, params.maxDivisions);
    params.supersample = false;
    params.isolateGhost = false;
    params.wireframe = false;
    params.sensorWidth = std::max(params.sensorWidth, 0.1);
    if (!settingsErrorMessage(params).empty()) {
        return false;
    }
    Optics::ParaxialFacts facts;
    std::string error;
    if (!Optics::paraxialFacts(lens, &facts, &error)) {
        return false;
    }

    const int nThreads = appPTR ? appPTR->getNCPUsAvailableForEffect() : 1;
    const std::vector<Optics::Coating> coatings = Optics::generateCoatings(lens, settings.coatingSeed, settings.coatingWavelengthNm, settings.coatingIor);
    const int isolateGhost = -1;
    const LensFlareTraceCache::Key baseKey = traceBaseKey(lens, context.glassVendor, context.abbeOffset, context.useAspheric, coatings, params, isolateGhost);

    LensFlareGhosts::FilmFormat film;
    film.x1 = 0.;
    film.y1 = 0.;
    film.x2 = width;
    film.y2 = height;
    const double par = 1.;
    const double renderScale = 1.;
    std::vector<LightValues> lights;
    for (const LensFlarePreviewSettings::Light& placed : settings.lights) {
        if (!(placed.intensity > 0.)) {
            continue;
        }
        LightValues light;
        light.x = film.x1 + placed.u * width;
        light.y = film.y1 + placed.v * height;
        light.intensity = placed.intensity;
        light.illuminant = placed.illuminant;
        light.tint = placed.tint;
        light.size = lightSizeRadians(settings.params);
        lights.push_back(light);
        if (lightPixels) {
            lightPixels->emplace_back(light.x, light.y);
        }
    }
    rgb->assign((std::size_t)width * height * 3, 0.f);
    if (lights.empty()) {
        return true;
    }

    const LensFlareGhosts::PreprocessSettings preprocess = preprocessSettingsOf(params, isolateGhost);
    const LensFlareGhosts::TriangleSettings triangles = triangleSettingsOf(params);
    LensFlareStarburst::Settings starburstSettings;
    starburstSettings.aperture = settings.starburstAperture;
    starburstSettings.resolution = params.starburstResolution;

#ifdef NATRON_HAVE_GPU
    const GpuFlareLightsJob gpuJob {
        lens,
        context.glassVendor,
        context.abbeOffset,
        context.useAspheric,
        coatings,
        params,
        baseKey,
        facts.effectiveFocalLength,
        film,
        par,
        renderScale,
        settings.xyzToWorking,
        preprocess,
        triangles,
        starburstSettings,
        true,
        starburstDrawn(params, film, renderScale, par),
        nullptr,
        nullptr,
        false,
        nThreads,
    };
    switch (renderPreviewGpu(gpuJob, lights, settings.ghostAperture, width, height, aborted, rgb)) {
    case PreviewGpuOutcome::Drawn:
        return true;
    case PreviewGpuOutcome::Aborted:
        return false;
    case PreviewGpuOutcome::Unavailable:
        break;
    }
#endif // NATRON_HAVE_GPU

    LensFlareGhostImage::Settings ghostSettings;
    ghostSettings.aperture = settings.ghostAperture;
    ghostSettings.resolution = params.ghostResolution;
    ghostSettings.distance = params.ghostDistance;
    ghostSettings.vignette = params.ghostVignette;
    const std::shared_ptr<const std::vector<float>> ghostPixels = LensFlareGhostImage::sharedCache().get(ghostSettings, nThreads, aborted, LensFlareGhostImage::ImageLoader());
    if (aborted()) {
        return false;
    }
    LensFlareRaster::GhostImage ghostImage;
    if (ghostPixels && ((int)ghostPixels->size() == params.ghostResolution * params.ghostResolution)) {
        ghostImage.pixels = ghostPixels->data();
        ghostImage.width = params.ghostResolution;
        ghostImage.height = params.ghostResolution;
    }

    LensFlareRaster::RasterSettings raster;
    raster.format = film;
    raster.sensorWidthMm = params.sensorWidth;
    raster.pixelAspectRatio = par;
    raster.renderScale = renderScale;
    raster.window.x1 = 0;
    raster.window.y1 = 0;
    raster.window.x2 = width;
    raster.window.y2 = height;
    LensFlareGhostImage::applyStopScale(raster, params.fStop);
    raster.subWavelengths = params.subWavelengths;
    raster.supersample = params.supersample;
    raster.wireframe = params.wireframe;
    raster.isolateGhost = isolateGhost;

    const LensFlareStarburst::ImageLoader loadStarburst;
    const FlareLightsJob job {
        lens,
        context.glassVendor,
        context.abbeOffset,
        context.useAspheric,
        coatings,
        params,
        baseKey,
        facts.effectiveFocalLength,
        film,
        par,
        ghostImage,
        raster,
        settings.xyzToWorking,
        preprocess,
        triangles,
        starburstSettings,
        loadStarburst,
        previewTraceCache(),
        false,
        nThreads,
    };
    std::vector<float> ghosts((std::size_t)width * height * 3, 0.f);
    std::vector<float> starbursts((std::size_t)width * height * 3, 0.f);
    if (!drawFlareLights(job, lights, aborted, ghosts.data(), starbursts.data())) {
        return false;
    }
    for (std::size_t i = 0; i < rgb->size(); ++i) {
        (*rgb)[i] = ghosts[i] + starbursts[i];
    }

    return !aborted();
} // LensFlare::renderPreview

bool
LensFlare::canRenderOpOnGpu(const GpuQuery& query) const
{
#ifdef NATRON_HAVE_GPU
    // The produced layers are RGB planes; the colour plane is RGBA.
    if ((query.bitDepth != eImageBitDepthFloat) || query.hasMask || ((query.nComps != 3) && (query.nComps != 4))) {
        return false;
    }
    // The Depth input hides USD lights by reading pixels the device render does not read.
    if (getInput(kLensFlareInputDepth)) {
        return false;
    }
    // An infinite aperture image is an error only the CPU render reports.
    const KnobReader reader(query.time, query.view);
    for (const int index : { kLensFlareInputGhostAperture, kLensFlareInputStarburstAperture }) {
        if (getInput(index) && apertureInputUsed(op(), reader, index) && wholeFrameSourceIsInfinite(*this, index, query.time, query.view)) {
            return false;
        }
    }
    const LensFlareOutputEnum output = planeOutput(query.plane, bakeParams(op(), query.time, query.view).output);
    if (output == eLensFlareOutputDiagram) {
        return false;
    }
    if (drawsGhosts(output)) {
        gpu::GpuRuntime* runtime = gpuRuntime();
        if (!runtime || !runtime->device().rasterFloatBlend()) {
            return false;
        }
    }

    return true;
#else
    (void)query;

    return false;
#endif
}

bool
LensFlare::readsGpuInput(int inputNb,
                         const ImageLayerDesc& plane,
                         double time,
                         ViewIdx view) const
{
    if ((inputNb == kLensFlareInputScene) || (inputNb == kLensFlareInputDepth)) {
        return false;
    }
    if ((inputNb != kLensFlareInputGhostAperture) && (inputNb != kLensFlareInputStarburstAperture)) {
        return Base::readsGpuInput(inputNb, plane, time, view);
    }

    return getInput(inputNb) && apertureInputUsed(op(), KnobReader(time, view), inputNb) && !wholeFrameSourceIsInfinite(*this, inputNb, time, view);
}

bool
LensFlare::getOpGpuInputLayer(int inputNb,
                              const ImageLayerDesc& /*plane*/,
                              double time,
                              ViewIdx view,
                              ImageLayerDesc* layer) const
{
    if ((inputNb != kLensFlareInputGhostAperture) && (inputNb != kLensFlareInputStarburstAperture)) {
        return false;
    }
    const NodeMetadataConstPtr metadata = getRenderMetadata(time, view);
    if (!metadata) {
        return false;
    }
    ImageLayerDesc paired;
    EffectInstance::getLayersFromMetadata(*metadata, inputNb, layer, &paired);

    return layer->getNumComponents() > 0;
}

RectI
LensFlare::getOpGpuInputRoI(int inputNb,
                            double time,
                            ViewIdx view,
                            const RectI& outputRect,
                            const RenderScale& scale) const
{
    if ((inputNb != kLensFlareInputGhostAperture) && (inputNb != kLensFlareInputStarburstAperture)) {
        return Base::getOpGpuInputRoI(inputNb, time, view, outputRect, scale);
    }
    const RectI pixels = aperturePixels(*this, inputNb, time, view, scale);

    return pixels.isNull() ? outputRect : pixels;
}

bool
LensFlare::opGpuRecordsDraws(const GpuQuery& query) const
{
    return drawsGhosts(planeOutput(query.plane, bakeParams(op(), query.time, query.view).output));
}

StatusEnum
LensFlare::prepareOpGpu(const GpuPrepareArgs& args,
                        std::shared_ptr<const void>* prepared)
{
#ifdef NATRON_HAVE_GPU
    gpu::GpuRuntime* runtime = gpuRuntime();
    if (!runtime || !args.newComputeContext) {
        return eStatusFailed;
    }
    const std::function<bool()> aborted = [&args]() {
        return args.aborted && args.aborted();
    };
    const double time = args.query.time;
    const ViewIdx view = args.query.view;
    const LensFlareOp& flare = op();
    const KnobReader reader(time, view);
    LensFlareOp::Params params = bakeParams(flare, reader);
    const LensFlareOutputEnum output = planeOutput(args.query.plane, params.output);
    const bool ghostsWanted = drawsGhosts(output);
    const bool starburstsWanted = drawsStarbursts(output);
    if (output == eLensFlareOutputDiagram) {
        return eStatusFailed;
    }

    // Every error drawFlare() reports fails here, so that the CPU render reports it.
    std::vector<LightValues> lights = knobLights(flare, reader, lightSizeRadians(params));
    Optics::Prescription lens;
    std::string error;
    if (!flare.lensKnobs.resolve(reader, &lens, &error)) {
        return eStatusFailed;
    }
    Optics::ParaxialFacts facts;
    if (!Optics::paraxialFacts(lens, &facts, &error) || !settingsErrorMessage(params).empty()) {
        return eStatusFailed;
    }
    LensFlareUsdLights::Result usd;
    if (usdLightsAt(time, view, &usd, &error) != LensFlareUsdLights::eOutcomeOk) {
        return eStatusFailed;
    }
    if (_usdLights->isActive()) {
        params.sensorWidth = usd.sensorWidthMm;
    }
    appendUsdLights(usd, lightSizeRadians(params), &lights);

    const int nThreads = appPTR->getNCPUsAvailableForEffect();
    const std::string vendor = flare.lensKnobs.glassVendor(reader);
    const double abbeOffset = flare.lensKnobs.abbeOffset(reader);
    const bool useAspheric = flare.lensKnobs.useAspheric(reader);
    const std::vector<Optics::Coating> coatings = flare.coatings(lens.surfaces.size());
    const int isolateGhost = params.isolateGhost ? params.ghost : -1;
    const LensFlareTraceCache::Key baseKey = traceBaseKey(lens, vendor, abbeOffset, useAspheric, coatings, params, isolateGhost);
    const NodeMetadataConstPtr metadata = getRenderMetadata(time, view);
    double par = 1.;
    const LensFlareGhosts::FilmFormat film = filmOf(metadata, &par);
    const double renderScale = args.query.mappedScale.toOfxPointD().x;

    const AppInstancePtr app = getApp();
    const ProjectPtr project = app ? app->getProject() : ProjectPtr();
    const ProjectColorManagementPtr cm = project ? project->getColorManagement() : ProjectColorManagementPtr();
    const Optics::Matrix3 xyzToWorking = Optics::xyzToWorkingSpace(cm ? cm->getConfig() : OCIO_NAMESPACE::ConstConfigRcPtr());

    std::shared_ptr<GpuFlarePrepared> result = std::make_shared<GpuFlarePrepared>();
    result->output = output;
    setGpuFlareSettings(params, film, par, renderScale, isolateGhost, result.get());
    const bool starburstOn = starburstsWanted && starburstDrawn(params, film, renderScale, par);
    const LensFlareGhosts::PreprocessSettings preprocess = preprocessSettingsOf(params, isolateGhost);
    const LensFlareGhosts::TriangleSettings triangles = triangleSettingsOf(params);
    LensFlareStarburst::Settings starburstSettings;
    starburstSettings.aperture = flare.starburstAperture.params(reader);
    starburstSettings.resolution = params.starburstResolution;
    if (const EffectInstancePtr input = apertureInputUsed(flare, reader, kLensFlareInputStarburstAperture) ? getInput(kLensFlareInputStarburstAperture) : EffectInstancePtr()) {
        starburstSettings.imageKey = apertureImageKey(*input, time, view, args.query.mappedScale);
        result->starburstAperture = aperturePixels(*this, kLensFlareInputStarburstAperture, time, view, args.query.mappedScale);
    }

    const std::shared_ptr<GpuFlareCaches> caches = gpuFlareCaches(*runtime);
    std::unique_ptr<gpu::GpuRecordContext> recorder;
    const auto recorderFor = [&]() -> gpu::GpuRecordContext* {
        if (!recorder) {
            recorder = args.newComputeContext();
        }

        return recorder.get();
    };
    const auto recordFailed = [&]() -> StatusEnum {
        return (recorder && recorder->ranOutOfMemory()) ? eStatusOutOfMemory : eStatusFailed;
    };
    std::vector<std::pair<std::vector<std::uint64_t>, std::shared_ptr<gpu::GpuBuffer>>> newGhostImages;

    GpuFlarePending pending;
    const GpuFlareLightsJob lightsJob {
        lens,
        vendor,
        abbeOffset,
        useAspheric,
        coatings,
        params,
        baseKey,
        facts.effectiveFocalLength,
        film,
        par,
        renderScale,
        xyzToWorking,
        preprocess,
        triangles,
        starburstSettings,
        ghostsWanted,
        starburstOn,
        _gridCache.get(),
        caches.get(),
        true,
        nThreads,
    };
    const StatusEnum lightsStatus = recordGpuFlareLights(lightsJob, lights, recorderFor, recordFailed, aborted, &pending, result.get());
    if (lightsStatus != eStatusOK) {
        return lightsStatus;
    }

    if ((output == eLensFlareOutputGhostAperture) || (output == eLensFlareOutputStarburstAperture)) {
        const bool ghost = (output == eLensFlareOutputGhostAperture);
        const int size = ghost ? params.ghostResolution : params.starburstResolution;
        const int input = ghost ? kLensFlareInputGhostAperture : kLensFlareInputStarburstAperture;
        result->centred = centredImageRect(time, view, size);
        RectI pixels;
        if (apertureInputUsed(flare, reader, input) && getInput(input)) {
            pixels = aperturePixels(*this, input, time, view, args.query.mappedScale);
        }
        Optics::ApertureFrame frame;
        frame.width = size;
        frame.height = size;
        std::vector<uint32_t> tables = Optics::buildApertureTables(ghost ? flare.ghostAperture.params(reader) : starburstSettings.aperture, frame, pixels.width(), pixels.height());
        // Settings the aperture rejects leave the output black, as on the CPU.
        if ((size >= 1) && Optics::apertureTablesValid(tables.data(), tables.size())) {
            result->maskTables = std::move(tables);
            result->maskInput = pixels.isNull() ? -1 : input;
            result->maskPixels = pixels;
        }
    }

    bool anyGhosts = false;
    for (const GpuFlareLight& light : result->lights) {
        anyGhosts = anyGhosts || light.ghosts;
    }
    if (output == eLensFlareOutputGhost) {
        result->centred = centredImageRect(time, view, params.ghostResolution);
    }
    // The Ghost output shows the ghost image whether or not a light draws ghosts.
    if (anyGhosts || (output == eLensFlareOutputGhost)) {
        LensFlareGhostImage::Settings ghostSettings;
        ghostSettings.aperture = flare.ghostAperture.params(reader);
        ghostSettings.resolution = params.ghostResolution;
        ghostSettings.distance = params.ghostDistance;
        ghostSettings.vignette = params.ghostVignette;
        RectI aperture;
        if (const EffectInstancePtr input = apertureInputUsed(flare, reader, kLensFlareInputGhostAperture) ? getInput(kLensFlareInputGhostAperture) : EffectInstancePtr()) {
            ghostSettings.imageKey = apertureImageKey(*input, time, view, args.query.mappedScale);
            aperture = aperturePixels(*this, kLensFlareInputGhostAperture, time, view, args.query.mappedScale);
        }
        Optics::ApertureFrame frame;
        frame.width = params.ghostResolution;
        frame.height = params.ghostResolution;
        const std::vector<std::uint64_t> imageKey = LensFlareGhostImage::cacheKey(ghostSettings);
        std::shared_ptr<const gpu::GpuBuffer> image = aperture.isNull() ? caches->ghostImages.find(imageKey) : std::shared_ptr<const gpu::GpuBuffer>();
        if (!aperture.isNull() && (params.ghostResolution > 0)) {
            // The input's image is made in the region, so the ghost image is too, and is never cached.
            std::vector<uint32_t> tables = Optics::buildApertureTables(ghostSettings.aperture, frame, aperture.width(), aperture.height());
            if (Optics::apertureTablesValid(tables.data(), tables.size())) {
                result->ghostImageTables = std::move(tables);
                result->ghostImageSettings.resolution = (uint32_t)params.ghostResolution;
                result->ghostImageSettings.distance = params.ghostDistance;
                result->ghostImageSettings.vignette = params.ghostVignette;
                result->ghostImageSettings.wavelengthMetres = LensFlareGhostImage::kWavelengthMetres;
                result->ghostImageSettings.windowMetres = LensFlareGhostImage::kWindowMetres;
                result->ghostAperture = aperture;
            }
        } else if (!image && (params.ghostResolution > 0)) {
            const std::vector<uint32_t> tables = Optics::buildApertureTables(ghostSettings.aperture, frame, 0, 0);
            // Settings the aperture rejects leave the ghosts unshaped rather than black, as on the CPU.
            if (Optics::apertureTablesValid(tables.data(), tables.size())) {
                StatusEnum failure = eStatusFailed;
                const std::shared_ptr<gpu::GpuBuffer> made = recordGpuGhostImage(tables, params, recorderFor, recordFailed, &failure);
                if (!made) {
                    return failure;
                }
                newGhostImages.emplace_back(imageKey, made);
                image = made;
            }
        }
        result->ghostImage = image;
        result->ghostImageSize = (image || !result->ghostAperture.isNull()) ? (uint32_t)params.ghostResolution : 0;
    }

    // The caches take only work that is done, since a later region reads it without waiting.
    if (recorder && !recorder->submitAndWait(kGpuSubmitTimeoutNs, aborted)) {
        return recordFailed();
    }
    for (const std::pair<std::vector<std::uint64_t>, std::shared_ptr<GpuFlareGhosts>>& entry : pending.ghosts) {
        caches->ghosts.insert(entry.first, entry.second);
        if (!entry.second->empty) {
            ++lensFlareGpuTraces;
        }
    }
    for (const std::pair<std::vector<std::uint64_t>, std::shared_ptr<gpu::GpuLensFlareStarburstTexture>>& entry : pending.starbursts) {
        caches->starbursts.insert(entry.first, entry.second);
    }
    for (const std::pair<std::vector<std::uint64_t>, std::shared_ptr<gpu::GpuBuffer>>& entry : newGhostImages) {
        caches->ghostImages.insert(entry.first, entry.second);
    }

    setRenderError(std::string());
    *prepared = result;

    return eStatusOK;
#else
    (void)args;
    (void)prepared;

    return eStatusFailed;
#endif // ifdef NATRON_HAVE_GPU
} // LensFlare::prepareOpGpu

StatusEnum
LensFlare::renderOpGpu(const GpuRenderArgs& args)
{
#ifdef NATRON_HAVE_GPU
    const std::shared_ptr<const GpuFlarePrepared> flare = std::static_pointer_cast<const GpuFlarePrepared>(args.prepared);
    const GpuImageView& output = args.output;
    const RectI& rect = args.outputRect;
    if (!flare || !output.buffer || ((output.nComps != 3) && (output.nComps != 4)) || !output.bounds.contains(rect) || ((output.byteOffset % sizeof(float)) != 0) || (output.rowStrideFloats < output.bounds.width() * output.nComps)) {
        return eStatusFailed;
    }
    if ((rect.width() <= 0) || (rect.height() <= 0)) {
        return eStatusOK;
    }
    const std::uint64_t base = output.byteOffset / sizeof(float);
    if (base + (std::uint64_t)output.bounds.height() * (std::uint64_t)output.rowStrideFloats > UINT32_MAX) {
        return eStatusFailed;
    }
    const uint32_t offset = (uint32_t)(base + (std::uint64_t)(rect.y1 - output.bounds.y1) * output.rowStrideFloats + (std::uint64_t)(rect.x1 - output.bounds.x1) * output.nComps);
    const uint32_t width = (uint32_t)rect.width();
    const uint32_t height = (uint32_t)rect.height();
    gpu::GpuRecordContext& context = args.context;
    context.hold(std::const_pointer_cast<void>(args.prepared));
    const auto recordFailed = [&context]() -> StatusEnum {
        return context.ranOutOfMemory() ? eStatusOutOfMemory : eStatusFailed;
    };
    const auto deviceBuffer = [&context](VkDeviceSize bytes) -> std::shared_ptr<gpu::GpuBuffer> {
        std::shared_ptr<gpu::GpuBuffer> made = std::make_shared<gpu::GpuBuffer>();
        if (!gpu::GpuBuffer::createDeviceLocal(context.device(), bytes, gpu::kGpuBufferDefaultUsage, *made)) {
            return std::shared_ptr<gpu::GpuBuffer>();
        }
        context.hold(made);

        return made;
    };
    // Channel 0 of the pixels of aperture input inputNb, packed as the CPU reads them.
    const auto packAperture = [&](int inputNb,
                                  const RectI& pixels) -> std::shared_ptr<gpu::GpuBuffer> {
        const GpuImageView* view = args.inputAt(inputNb, args.query.time);
        if (!view || !view->buffer || (view->nComps < 1) || !view->bounds.contains(pixels) || ((view->byteOffset % sizeof(float)) != 0)) {
            return std::shared_ptr<gpu::GpuBuffer>();
        }
        const std::uint64_t first = view->byteOffset / sizeof(float) + (std::uint64_t)(pixels.y1 - view->bounds.y1) * view->rowStrideFloats + (std::uint64_t)(pixels.x1 - view->bounds.x1) * view->nComps;
        if (first > UINT32_MAX) {
            return std::shared_ptr<gpu::GpuBuffer>();
        }
        std::shared_ptr<gpu::GpuBuffer> packed = deviceBuffer((VkDeviceSize)pixels.width() * pixels.height() * sizeof(float));
        if (!packed || !gpu::recordLensFlareApertureImage(context, *view->buffer, (uint32_t)first, (uint32_t)view->rowStrideFloats, (uint32_t)view->nComps, (uint32_t)pixels.width(), (uint32_t)pixels.height(), *packed)) {
            return std::shared_ptr<gpu::GpuBuffer>();
        }

        return packed;
    };

    // The images made from aperture inputs are rebuilt for every strip: work recorded in a region
    // is not known to be done when a later strip or region would read it from a cache.
    std::shared_ptr<gpu::GpuBuffer> ghostAperture;
    if (!flare->ghostAperture.isNull() && !flare->ghostImageTables.empty()) {
        ghostAperture = packAperture(kLensFlareInputGhostAperture, flare->ghostAperture);
        if (!ghostAperture) {
            return recordFailed();
        }
    }
    std::shared_ptr<gpu::GpuBuffer> starburstAperture;
    for (const GpuFlareLight& light : flare->lights) {
        if (light.starburstBuild && !starburstAperture) {
            starburstAperture = packAperture(kLensFlareInputStarburstAperture, flare->starburstAperture);
            if (!starburstAperture) {
                return recordFailed();
            }
        }
    }
    const gpu::GpuBuffer* ghostImage = flare->ghostImage.get();
    GpuFlareBuiltTextures starburstTextures;
    if (ghostAperture || starburstAperture) {
        context.computeBarrier();
        if (ghostAperture) {
            std::shared_ptr<gpu::GpuBuffer> made = deviceBuffer((VkDeviceSize)flare->ghostImageSize * flare->ghostImageSize * sizeof(float));
            if (!made || !gpu::recordLensFlareGhostImage(context, flare->ghostImageTables, ghostAperture.get(), flare->ghostImageSettings, *made)) {
                return recordFailed();
            }
            ghostImage = made.get();
        }
        for (const GpuFlareLight& light : flare->lights) {
            const GpuFlareStarburstBuild* build = light.starburstBuild.get();
            if (!build || std::any_of(starburstTextures.begin(), starburstTextures.end(), [build](const auto& entry) { return entry.first == build; })) {
                continue;
            }
            std::shared_ptr<gpu::GpuLensFlareStarburstTexture> made = std::make_shared<gpu::GpuLensFlareStarburstTexture>();
            context.hold(made);
            if (!gpu::recordLensFlareStarburstTexture(context, build->tables, starburstAperture.get(), build->size, build->opening, *made)) {
                return recordFailed();
            }
            starburstTextures.emplace_back(build, made);
        }
        // The raster's fragment stage reads the ghost image, which a compute barrier does not order.
        context.workBarrier();
    }

    // The Ghost and aperture outputs show one image, centred, in place of the flare.
    const auto writeOutput = [&](const gpu::GpuBuffer& image) -> StatusEnum {
        context.computeBarrier();
        uint32_t channels = 0;
        for (int c = 0; c < 3; ++c) {
            if (args.query.processChannels[c]) {
                channels |= 1u << c;
            }
        }

        return gpu::recordLensFlareOutput(context, image, width, height, *output.buffer, offset, (uint32_t)output.rowStrideFloats, channels, (uint32_t)output.nComps) ? eStatusOK : recordFailed();
    };
    const auto writeCentred = [&](const gpu::GpuBuffer* source,
                                  uint32_t size) -> StatusEnum {
        gpu::GpuBuffer* image = nullptr;
        const VkDeviceSize bytes = (VkDeviceSize)width * height * 4 * sizeof(float);
        if (!context.scratch(bytes, image) || !image) {
            return recordFailed();
        }
        if (source && (size > 0)) {
            if (!gpu::recordLensFlareCentred(context, *source, size, flare->centred.x1, flare->centred.y1, flare->renderScale, rect.x1, rect.y1, width, height, *image)) {
                return recordFailed();
            }
        } else if (!context.fillBuffer(*image, bytes, 0)) {
            return recordFailed();
        }

        return writeOutput(*image);
    };
    if (flare->output == eLensFlareOutputGhost) {
        return writeCentred(ghostImage, flare->ghostImageSize);
    }
    if ((flare->output == eLensFlareOutputGhostAperture) || (flare->output == eLensFlareOutputStarburstAperture)) {
        if (flare->maskTables.empty()) {
            return writeCentred(nullptr, 0);
        }
        std::shared_ptr<gpu::GpuBuffer> maskInput;
        if (flare->maskInput >= 0) {
            maskInput = packAperture(flare->maskInput, flare->maskPixels);
            if (!maskInput) {
                return recordFailed();
            }
            context.computeBarrier();
        }
        const uint32_t size = (uint32_t)flare->centred.width();
        std::shared_ptr<gpu::GpuBuffer> mask = deviceBuffer((VkDeviceSize)size * size * sizeof(float));
        if (!mask || !gpu::recordAperture(context, flare->maskTables, maskInput.get(), gpu::GpuApertureView { mask.get(), 0, size })) {
            return recordFailed();
        }
        context.computeBarrier();

        return writeCentred(mask.get(), size);
    }

    gpu::GpuBuffer* image = nullptr;
    const StatusEnum drawn = recordGpuFlareComp(context, *flare, rect, ghostImage, starburstTextures, &image);
    if (drawn != eStatusOK) {
        return drawn;
    }

    return writeOutput(*image);
#else
    (void)args;

    return eStatusFailed;
#endif // ifdef NATRON_HAVE_GPU
} // LensFlare::renderOpGpu

NATRON_NAMESPACE_EXIT
