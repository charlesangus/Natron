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

#include "TracedLens.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <future>
#include <limits>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include <QCoreApplication>
#include <QString>
#include <QThread>

#include "Engine/AppManager.h"
#include "Engine/EffectInstance.h"
#include "Engine/Image.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Filter/BokehKnobs.h"
#include "Engine/Nodes/Filter/LensTableCache.h"
#include "Engine/Nodes/Image/Resampler.h"
#include "Engine/Nodes/KnobReader.h"
#include "Engine/Nodes/NativeEffectBase.h"
#include "Engine/Optics/Glass.h"
#include "Engine/Optics/LensDiagramBuilder.h"
#include "Engine/Optics/Paraxial.h"
#include "Engine/Optics/Prescription.h"
#include "Engine/Optics/Trace.h"

NATRON_NAMESPACE_ENTER

namespace {
const int kLensQualityDraft = 1;
const int kVignettingModeAbsolute = 1;
const int kAnamorphicPlateSqueezed = 1;
const int kAnamorphicPlateDesqueezed = 2;

double
clampedKnob(double value,
            double lo,
            double hi,
            double fallback)
{
    return std::isfinite(value) ? std::min(hi, std::max(lo, value)) : fallback;
}

bool
knownCoc(double coc)
{
    return std::isfinite(coc) && (coc != 0.);
}
} // anonymous namespace

void
TracedLensKnobs::create(KnobHolder* holder,
                        const KnobPagePtr& page,
                        const Optics::ApertureKnobs& aperture)
{
    Optics::LensKnobOptions lensOptions;
    lensOptions.leadingModels.push_back({ kTracedLensModelProcedural, EffectInstance::tr("Procedural").toStdString(),
                                          EffectInstance::tr("The bokeh is the Kernel Type's shape, changed only by the Lens Aberrations below.").toStdString() });
    lensOptions.defaultModel = kTracedLensModelProcedural;
    _lensKnobs = Optics::LensKnobs::create(holder, page, lensOptions);
    _lensKnobs.setApertureKnobs(aperture);

    KnobDoublePtr characterKnob = AppManager::createKnob<KnobDouble>(holder, EffectInstance::tr("Lens Character"));
    characterKnob->setName(kTracedLensParamCharacter);
    characterKnob->setHintToolTip(EffectInstance::tr("Traced lenses: how much of the lens shows in the bokeh, its outline, cut and brightness across the field. "
                                                     "0 is an ideal lens with the same iris, 1 the traced lens."));
    characterKnob->setMinimum(0.);
    characterKnob->setMaximum(1.);
    characterKnob->setDisplayMinimum(0.);
    characterKnob->setDisplayMaximum(1.);
    characterKnob->setDefaultValue(1.);
    page->addKnob(characterKnob);
    _character = characterKnob;

    KnobDoublePtr softnessKnob = AppManager::createKnob<KnobDouble>(holder, EffectInstance::tr("Lens Clip Softness"));
    softnessKnob->setName(kTracedLensParamClipSoftness);
    softnessKnob->setHintToolTip(EffectInstance::tr("Traced lenses: feathers the edge where the lens's rims cut the bokeh over this fraction of the "
                                                    "bokeh's radius. 0 cuts it hard."));
    softnessKnob->setMinimum(0.);
    softnessKnob->setMaximum(1.);
    softnessKnob->setDisplayMinimum(0.);
    softnessKnob->setDisplayMaximum(1.);
    softnessKnob->setDefaultValue(0.);
    page->addKnob(softnessKnob);
    _clipSoftness = softnessKnob;

    KnobBoolPtr colourKnob = AppManager::createKnob<KnobBool>(holder, EffectInstance::tr("Lens Colour"));
    colourKnob->setName(kTracedLensParamColour);
    colourKnob->setHintToolTip(EffectInstance::tr("Traced lenses: traces red, green and blue light separately, so the bokeh shows the lens's colour fringes. "
                                                  "Off traces green light for every channel, which is faster."));
    colourKnob->setDefaultValue(false);
    colourKnob->setAnimationEnabled(false);
    colourKnob->setAddNewLine(false);
    page->addKnob(colourKnob);
    _colour = colourKnob;

    KnobBoolPtr clampKnob = AppManager::createKnob<KnobBool>(holder, EffectInstance::tr("Clamp To Lens"));
    clampKnob->setName(kTracedLensParamClampToLens);
    clampKnob->setHintToolTip(EffectInstance::tr("Traced lenses, with an F-Stop wider than the lens opens to: on, the blur shrinks to the lens's widest stop; "
                                                 "off, the blur keeps the F-Stop's size and only its shape is the widest stop's."));
    clampKnob->setDefaultValue(false);
    clampKnob->setAnimationEnabled(false);
    page->addKnob(clampKnob);
    _clampToLens = clampKnob;

    KnobChoicePtr qualityKnob = AppManager::createKnob<KnobChoice>(holder, EffectInstance::tr("Lens Quality"));
    qualityKnob->setName(kTracedLensParamQuality);
    qualityKnob->setHintToolTip(EffectInstance::tr("Traced lenses: how finely the lens is traced across defocus and the field. High also uses a finer field grid, 16 pixel cells rather than 32, for smoother variation across the frame."));
    {
        std::vector<ChoiceOption> options;
        options.push_back(ChoiceOption(kTracedLensParamQualityHigh, EffectInstance::tr("High").toStdString(), EffectInstance::tr("The finest bokeh, for final renders.").toStdString()));
        options.push_back(ChoiceOption(kTracedLensParamQualityDraft, EffectInstance::tr("Draft").toStdString(),
                                       EffectInstance::tr("Coarser bokeh and field grid that trace faster and take less memory, for interactive work.").toStdString()));
        qualityKnob->populateChoices(options);
    }
    qualityKnob->setDefaultValue(0);
    qualityKnob->setAnimationEnabled(false);
    page->addKnob(qualityKnob);
    _quality = qualityKnob;

    KnobChoicePtr plateKnob = AppManager::createKnob<KnobChoice>(holder, EffectInstance::tr("Anamorphic Plate"));
    plateKnob->setName(kTracedLensParamAnamorphicPlate);
    plateKnob->setHintToolTip(EffectInstance::tr("Traced anamorphic lenses: whether the plate is still squeezed or already desqueezed. "
                                                 "Auto takes a pixel aspect other than 1 for a squeezed plate and a pixel aspect of 1 for a desqueezed one; "
                                                 "set it by hand when a plate was only partly desqueezed."));
    {
        std::vector<ChoiceOption> options;
        options.push_back(ChoiceOption(kTracedLensParamAnamorphicPlateAuto, EffectInstance::tr("Auto").toStdString(),
                                       EffectInstance::tr("A pixel aspect other than 1 is a squeezed plate, a pixel aspect of 1 a desqueezed one.").toStdString()));
        options.push_back(ChoiceOption(kTracedLensParamAnamorphicPlateSqueezed, EffectInstance::tr("Squeezed").toStdString(),
                                       EffectInstance::tr("The kernels stay in sensor space, and the format's pixel aspect stretches them.").toStdString()));
        options.push_back(ChoiceOption(kTracedLensParamAnamorphicPlateDesqueezed, EffectInstance::tr("Desqueezed").toStdString(),
                                       EffectInstance::tr("The field positions the kernels are traced at are shortened along x by the lens's squeeze.").toStdString()));
        plateKnob->populateChoices(options);
    }
    plateKnob->setDefaultValue(0);
    plateKnob->setAnimationEnabled(false);
    plateKnob->setSecret(true);
    page->addKnob(plateKnob);
    _plate = plateKnob;

    KnobDoublePtr distortionKnob = AppManager::createKnob<KnobDouble>(holder, EffectInstance::tr("Lens Distortion"));
    distortionKnob->setName(kTracedLensParamDistortion);
    distortionKnob->setHintToolTip(EffectInstance::tr("Traced lenses: how much of the lens's geometric distortion the image takes, after the defocus. "
                                                      "0 leaves the image alone, 1 is the real lens."));
    distortionKnob->setMinimum(0.);
    distortionKnob->setMaximum(1.);
    distortionKnob->setDisplayMinimum(0.);
    distortionKnob->setDisplayMaximum(1.);
    distortionKnob->setDefaultValue(0.);
    page->addKnob(distortionKnob);
    _distortion = distortionKnob;

    KnobDoublePtr breathingKnob = AppManager::createKnob<KnobDouble>(holder, EffectInstance::tr("Lens Breathing"), 2);
    breathingKnob->setName(kTracedLensParamBreathing);
    breathingKnob->setHintToolTip(EffectInstance::tr("Traced lenses: how much the image grows or shrinks as the lens focuses, across and up. "
                                                     "0 leaves the image alone, 1 is the real lens, and a negative value does the opposite."));
    breathingKnob->setDimensionName(0, "x");
    breathingKnob->setDimensionName(1, "y");
    for (int d = 0; d < 2; ++d) {
        breathingKnob->setMinimum(-1., d);
        breathingKnob->setMaximum(2., d);
        breathingKnob->setDisplayMinimum(-1., d);
        breathingKnob->setDisplayMaximum(2., d);
        breathingKnob->setDefaultValue(0., d);
    }
    page->addKnob(breathingKnob);
    _breathing = breathingKnob;

    KnobDoublePtr lateralKnob = AppManager::createKnob<KnobDouble>(holder, EffectInstance::tr("Lens Lateral CA"));
    lateralKnob->setName(kTracedLensParamLateralCA);
    lateralKnob->setHintToolTip(EffectInstance::tr("Traced lenses: how much of the lens's lateral colour the image takes, the red and blue "
                                                   "channels scaled differently from the green towards the corners. 0 is none, 1 the real lens."));
    lateralKnob->setMinimum(0.);
    lateralKnob->setMaximum(1.);
    lateralKnob->setDisplayMinimum(0.);
    lateralKnob->setDisplayMaximum(1.);
    lateralKnob->setDefaultValue(0.);
    page->addKnob(lateralKnob);
    _lateralCA = lateralKnob;

    KnobDoublePtr vignettingKnob = AppManager::createKnob<KnobDouble>(holder, EffectInstance::tr("Lens Vignetting"));
    vignettingKnob->setName(kTracedLensParamVignetting);
    vignettingKnob->setHintToolTip(EffectInstance::tr("Traced lenses: how much of the lens's falloff towards the corners darkens the colour, not the alpha. "
                                                      "0 is none, 1 the real lens."));
    vignettingKnob->setMinimum(0.);
    vignettingKnob->setMaximum(1.);
    vignettingKnob->setDisplayMinimum(0.);
    vignettingKnob->setDisplayMaximum(1.);
    vignettingKnob->setDefaultValue(0.);
    page->addKnob(vignettingKnob);
    _vignetting = vignettingKnob;

    KnobDoublePtr spreadKnob = AppManager::createKnob<KnobDouble>(holder, EffectInstance::tr("Lens Vignetting Spread"));
    spreadKnob->setName(kTracedLensParamVignettingSpread);
    spreadKnob->setHintToolTip(EffectInstance::tr("Traced lenses: pulls the vignetting's falloff in towards the centre, the corners as dark as before."));
    spreadKnob->setMinimum(0.);
    spreadKnob->setMaximum(4.);
    spreadKnob->setDisplayMinimum(0.);
    spreadKnob->setDisplayMaximum(4.);
    spreadKnob->setDefaultValue(0.);
    page->addKnob(spreadKnob);
    _vignettingSpread = spreadKnob;

    KnobChoicePtr modeKnob = AppManager::createKnob<KnobChoice>(holder, EffectInstance::tr("Lens Vignetting Mode"));
    modeKnob->setName(kTracedLensParamVignettingMode);
    modeKnob->setHintToolTip(EffectInstance::tr("Traced lenses: what the vignetting's falloff measures."));
    {
        std::vector<ChoiceOption> options;
        options.push_back(ChoiceOption(kTracedLensParamVignettingModeRelative, EffectInstance::tr("Relative").toStdString(),
                                       EffectInstance::tr("The physical falloff, with the frame's centre keeping the source's exposure.").toStdString()));
        options.push_back(ChoiceOption(kTracedLensParamVignettingModeAbsolute, EffectInstance::tr("Absolute").toStdString(),
                                       EffectInstance::tr("The whole light loss, including what the iris and the other rims mask and what stopping down takes away.").toStdString()));
        modeKnob->populateChoices(options);
    }
    modeKnob->setDefaultValue(0);
    modeKnob->setAnimationEnabled(false);
    page->addKnob(modeKnob);
    _vignettingMode = modeKnob;
} // TracedLensKnobs::create

bool
TracedLensKnobs::traced(const KnobReader& reader) const
{
    return _lensKnobs.model(reader) != kTracedLensModelProcedural;
}

void
TracedLensKnobs::read(const KnobReader& reader,
                      TracedLensSettings* settings,
                      double pixelAspect) const
{
    LensTrace::LensTableParams& table = settings->table;

    settings->enabled = true;
    settings->character = clampedKnob(reader.value(_character), 0., 1., 1.);
    settings->clipSoftness = clampedKnob(reader.value(_clipSoftness), 0., 1., 0.);
    settings->clampToLens = reader.value(_clampToLens);
    table.colour = reader.value(_colour);
    table.glassVendor = _lensKnobs.glassVendor(reader);
    table.abbeOffset = _lensKnobs.abbeOffset(reader);
    table.useAspheric = _lensKnobs.useAspheric(reader);
    LensTrace::LensStageAmounts& stages = settings->stages;
    stages.distortion = clampedKnob(reader.value(_distortion), 0., 1., 0.);
    stages.breathingX = clampedKnob(reader.value(_breathing, 0), -1., 2., 0.);
    stages.breathingY = clampedKnob(reader.value(_breathing, 1), -1., 2., 0.);
    stages.lateralCA = clampedKnob(reader.value(_lateralCA), 0., 1., 0.);
    stages.vignetting = clampedKnob(reader.value(_vignetting), 0., 1., 0.);
    stages.vignettingSpread = clampedKnob(reader.value(_vignettingSpread), 0., 4., 0.);
    stages.vignettingMode = (reader.value(_vignettingMode) == kVignettingModeAbsolute) ? LensTrace::LensVignettingMode::Absolute : LensTrace::LensVignettingMode::Relative;
    table.quality = (reader.value(_quality) == kLensQualityDraft) ? LensTrace::LensTableQuality::Draft : LensTrace::LensTableQuality::High;
    const int plate = reader.value(_plate);
    if (plate == kAnamorphicPlateSqueezed) {
        settings->plate = TracedLensSettings::Plate::Squeezed;
    } else if (plate == kAnamorphicPlateDesqueezed) {
        settings->plate = TracedLensSettings::Plate::Desqueezed;
    } else {
        settings->plate = TracedLensSettings::Plate::Auto;
    }
    const bool unitAspect = !std::isfinite(pixelAspect) || (std::fabs(pixelAspect - 1.) < 1e-9);
    settings->desqueezed = (settings->plate == TracedLensSettings::Plate::Desqueezed) || ((settings->plate == TracedLensSettings::Plate::Auto) && unitAspect);
    stages.desqueezed = settings->desqueezed;
}

bool
TracedLensKnobs::refresh(KnobHolder* holder,
                         bool imageKernel) const
{
    KnobChoicePtr model = _lensKnobs.lensModelKnob();
    const bool traced = !imageKernel && model && (model->getEntry(model->getValue()).id != kTracedLensModelProcedural);
    const auto enable = [holder](const std::string& name, bool enabled) {
        KnobIPtr knob = holder->getKnobByName(name);
        if (knob) {
            knob->setAllDimensionsEnabled(enabled);
        }
    };

    for (const char* name : { "lensModel", "lens", "lensBrowse", "lensFile" }) {
        enable(name, !imageKernel);
    }
    for (const char* name : { kTracedLensParamCharacter, kTracedLensParamColour, kTracedLensParamClampToLens, kTracedLensParamQuality, "glassVendor", "abbeOffset",
                              "useAspheric", kTracedLensParamDistortion, kTracedLensParamBreathing, kTracedLensParamLateralCA, kTracedLensParamVignetting,
                              kTracedLensParamVignettingSpread, kTracedLensParamVignettingMode, kTracedLensParamClipSoftness }) {
        enable(name, traced);
    }
    // The traced lens has its own cat-eye, colour fringes and spherical aberration.
    KnobIPtr plate = holder->getKnobByName(kTracedLensParamAnamorphicPlate);
    if (plate) {
        bool anamorphic = false;
        if (traced) {
            Optics::Prescription prescription;
            std::string error;
            anamorphic = _lensKnobs.resolve(KnobReader(model->getCurrentTime(), model->getCurrentView()), &prescription, &error) && LensTrace::LensTable::anamorphic(prescription);
        }
        plate->setSecret(!anamorphic);
    }
    for (const char* name : { kBokehParamCatEye, kBokehParamCatEyeStart, kBokehParamCatEyeOrientation, kBokehParamChromaticAberration, kBokehParamChromaticOffset,
                              kBokehParamSphericalAberration }) {
        enable(name, !traced);
    }

    return traced;
}

bool
TracedLensKnobs::knobChanged(KnobI* k) const
{
    return _lensKnobs.knobChanged(k);
}

std::shared_ptr<const LensTrace::LensTable>
TracedLensKnobs::planningTable(const EffectInstance* effect,
                               double time,
                               ViewIdx view,
                               const LensTrace::LensTableParams& table) const
{
    Optics::Prescription prescription;
    std::string error;
    if (!_lensKnobs.resolve(KnobReader(time, view), &prescription, &error)) {
        return std::shared_ptr<const LensTrace::LensTable>();
    }
    const Optics::GlassCatalogue& catalogue = Optics::GlassCatalogue::shared();
    if (catalogue.glasses().empty()) {
        return std::shared_ptr<const LensTrace::LensTable>();
    }
    std::shared_ptr<const LensTrace::LensTable> traced = LensTrace::LensTableCache::global().peek(prescription, catalogue, table);
    // A user interface's thread asks for regions outside renders, and must neither trace nor wait.
    const bool userInterfaceThread = (QThread::currentThread() == qApp->thread()) && !appPTR->isBackground();
    if (traced || !effect->isRenderingTLS() || userInterfaceThread) {
        return traced;
    }
    bool cancelled = false;

    return this->table(effect, time, view, table, &error, &cancelled);
}

bool
TracedLensKnobs::focusReach(const EffectInstance* effect,
                            const KnobReader& reader,
                            const LensTrace::LensTableParams& table,
                            LensTrace::LensFocusReach* reach) const
{
    Optics::Prescription design;
    std::string error;
    if (!_lensKnobs.resolve(reader, &design, &error)) {
        return false;
    }
    std::string catalogueError;
    const Optics::GlassCatalogue& catalogue = Optics::GlassCatalogue::shared(&catalogueError);
    if (catalogue.glasses().empty()) {
        return false;
    }
    if (!LensTrace::LensTable::focusReach(design, catalogue, table, reach, &error)) {
        return false;
    }
    if (std::isnan(table.filmbackOffsetMm) || !(table.filmbackOffsetMm < 0.)) {
        return true;
    }
    LensTrace::LensTableCache& cache = LensTrace::LensTableCache::global();
    LensTrace::LensSensorLimit limit;
    if (cache.knownSensorLimit(design, catalogue, table, &limit)) {
        reach->sensorLimitMm = limit.limitMm;

        return true;
    }
    // The limit is a trace of its own, which a user interface's thread must neither run nor wait on.
    const bool userInterfaceThread = (QThread::currentThread() == qApp->thread()) && !appPTR->isBackground();
    if (effect && effect->isRenderingTLS() && !userInterfaceThread) {
        RenderCancellation cancel(effect);
        if (cache.sensorLimit(design, catalogue, table, &limit, &error, [&cancel]() { return cancel.check(); })) {
            reach->sensorLimitMm = limit.limitMm;
        }
    }

    return true;
}

bool
TracedLensKnobs::knownFocusClamp(const KnobReader& reader,
                                 const LensTrace::LensTableParams& table,
                                 LensTrace::LensFocusClamp* clamp) const
{
    Optics::Prescription design;
    std::string error;
    if (!_lensKnobs.resolve(reader, &design, &error)) {
        return false;
    }
    std::string catalogueError;
    const Optics::GlassCatalogue& catalogue = Optics::GlassCatalogue::shared(&catalogueError);
    if (catalogue.glasses().empty()) {
        return false;
    }
    LensTrace::LensTableCache& cache = LensTrace::LensTableCache::global();
    const std::shared_ptr<const LensTrace::LensTable> traced = cache.peek(design, catalogue, table);
    if (traced) {
        *clamp = traced->focusClamp();

        return true;
    }
    LensTrace::LensFocusReach reach;
    if (!LensTrace::LensTable::focusReach(design, catalogue, table, &reach, &error)) {
        return false;
    }
    const LensTrace::LensTableParams focused = LensTrace::focusedParams(table);
    if (std::isnan(focused.filmbackOffsetMm)) {
        if ((focused.focusDistanceMm > 0.) && (focused.focusDistanceMm < reach.closestFocusMm)) {
            return false;
        }
    } else {
        const double offset = focused.filmbackOffsetMm;
        if (offset > reach.largestOffsetMm) {
            return false;
        }
        LensTrace::LensSensorLimit limit;
        if (cache.knownSensorLimit(design, catalogue, table, &limit)) {
            if (offset < limit.limitMm) {
                return false;
            }
        } else if (offset < std::max(0., reach.smallestOffsetMm)) {
            // Below zero only the traced limit tells; at or above it the build's inside bound is the
            // paraxial one, moved by no more than the best focus for infinity sits in front of it.
            return false;
        }
    }
    bool frontLimited = false;
    if (!LensTrace::LensTable::frontGroupLimited(design, catalogue, table, &frontLimited, &error) || frontLimited) {
        return false;
    }
    *clamp = LensTrace::LensFocusClamp();

    return true;
}

void
TracedLensKnobs::createDiagram(KnobHolder* holder,
                               const KnobPagePtr& page,
                               const std::function<Optics::LensDiagramData(double time)>& provider) const
{
    KnobLensDiagramPtr diagram = AppManager::createKnob<KnobLensDiagram>(holder, EffectInstance::tr("Lens Diagram"));
    diagram->setName(kTracedLensParamDiagram);
    diagram->setDataProvider(provider);
    page->addKnob(diagram);
}

void
TracedLensKnobs::releaseDiagram(KnobHolder* holder) const
{
    KnobLensDiagramPtr diagram = std::dynamic_pointer_cast<KnobLensDiagram>(holder->getKnobByName(kTracedLensParamDiagram));
    if (diagram) {
        diagram->setDataProvider(KnobLensDiagram::DataProvider());
    }
}

void
TracedLensKnobs::refreshDiagram(KnobHolder* holder,
                                bool traced) const
{
    KnobLensDiagramPtr diagram = std::dynamic_pointer_cast<KnobLensDiagram>(holder->getKnobByName(kTracedLensParamDiagram));
    if (!diagram) {
        return;
    }
    diagram->setSecret(!traced);
    diagram->requestRefresh();
}

void
TracedLensKnobs::requestDiagramRefresh(KnobHolder* holder) const
{
    KnobLensDiagramPtr diagram = std::dynamic_pointer_cast<KnobLensDiagram>(holder->getKnobByName(kTracedLensParamDiagram));
    if (diagram) {
        diagram->requestRefresh();
    }
}

bool
TracedLensKnobs::affectsDiagram(const KnobI* k,
                                std::initializer_list<const char*> inputs)
{
    if (!k) {
        return false;
    }
    const std::string name = k->getName();
    if (name == kBokehParamLensCoverage) {
        return true;
    }
    for (const char* input : inputs) {
        if (name == input) {
            return true;
        }
    }

    return false;
}

Optics::LensDiagramData
TracedLensKnobs::diagramData(const KnobReader& reader,
                             const LensTrace::LensTableParams& table,
                             double coverage) const
{
    Optics::Prescription prescription;
    std::string error;
    if (!_lensKnobs.resolve(reader, &prescription, &error)) {
        return Optics::LensDiagramData();
    }
    const Optics::GlassCatalogue& catalogue = Optics::GlassCatalogue::shared();
    if (catalogue.glasses().empty()) {
        return Optics::LensDiagramData();
    }
    // The diagram is drawn on the user interface's thread, so it takes the sensor's limit only once a
    // render has traced it, and until then holds the sensor at the paraxial bound.
    LensTrace::LensTableParams focused = table;
    focused.fieldCoverage = coverage;
    LensTrace::LensSensorLimit limit;
    const bool known = LensTrace::LensTableCache::global().knownSensorLimit(prescription, catalogue, focused, &limit);
    focused.sensorLimitMm = known ? limit.limitMm : -std::numeric_limits<double>::infinity();
    LensTrace::LensTable::LensFocus focus;
    if (!LensTrace::LensTable::focus(prescription, catalogue, focused, &focus, &error)) {
        return Optics::LensDiagramData();
    }
    Optics::LensDiagramRequest request;
    request.glassVendor = table.glassVendor;
    request.abbeOffset = table.abbeOffset;
    request.wavelengthNm = table.wavelengthNm[1];
    request.fieldRadiusMm = table.fieldRadiusMm;
    request.coverage = coverage;
    request.terms = table.terms;
    request.anamorphic = LensTrace::LensTable::anamorphic(prescription);

    return Optics::buildLensDiagramData(focus.lens, focus.sensorZ, catalogue, request);
}

std::shared_ptr<const LensTrace::LensTable>
TracedLensKnobs::table(const EffectInstance* effect,
                       double time,
                       ViewIdx view,
                       const LensTrace::LensTableParams& table,
                       std::string* error,
                       bool* cancelled) const
{
    *cancelled = false;
    Optics::Prescription prescription;
    if (!_lensKnobs.resolve(KnobReader(time, view), &prescription, error)) {
        return std::shared_ptr<const LensTrace::LensTable>();
    }
    std::string catalogueError;
    const Optics::GlassCatalogue& catalogue = Optics::GlassCatalogue::shared(&catalogueError);
    if (catalogue.glasses().empty()) {
        *error = catalogueError.empty() ? std::string("No glass catalogue") : catalogueError;

        return std::shared_ptr<const LensTrace::LensTable>();
    }

    // The table's own threads only poll a flag: an abort is asked of the effect on this thread.
    std::shared_ptr<std::atomic<bool>> stop = std::make_shared<std::atomic<bool>>(false);
    std::future<std::pair<std::shared_ptr<const LensTrace::LensTable>, std::string>> build = std::async(std::launch::async, [prescription, &catalogue, table, stop]() {
        std::string buildError;
        std::shared_ptr<const LensTrace::LensTable> built = LensTrace::LensTableCache::global().get(prescription, catalogue, table, &buildError, [stop]() { return stop->load(); });

        return std::make_pair(built, buildError);
    });
    RenderCancellation cancel(effect);
    while (build.wait_for(std::chrono::milliseconds(10)) != std::future_status::ready) {
        if (!stop->load() && cancel.check()) {
            stop->store(true);
        }
    }
    std::pair<std::shared_ptr<const LensTrace::LensTable>, std::string> result = build.get();
    if (stop->load() || cancel.check()) {
        *cancelled = true;

        return std::shared_ptr<const LensTrace::LensTable>();
    }
    if (!result.first) {
        *error = result.second.empty() ? std::string("The lens cannot be traced") : result.second;
    }

    return result.first;
} // TracedLensKnobs::table

void
TracedLensError::set(const NodePtr& node,
                     const std::string& message,
                     MessageTypeEnum type)
{
    if (!node) {
        return;
    }
    const std::lock_guard<std::mutex> lock(_mutex);
    if (message.empty() && _error.empty()) {
        return;
    }
    QString current;
    int currentType = 0;
    node->getPersistentMessage(&current, &currentType, false);
    if (!message.empty()) {
        if ((current != QString::fromUtf8(message.c_str())) || (currentType != (int)type)) {
            node->setPersistentMessage(type, message);
        }
        _error = message;
        _type = type;

        return;
    }
    // Only our own error is taken back: anything posted since has replaced it.
    if (!_error.empty() && (current == QString::fromUtf8(_error.c_str()))) {
        node->clearPersistentMessage(false);
    }
    _error.clear();
}

void
TracedLensError::clearWarning(const NodePtr& node)
{
    bool warning = false;
    {
        const std::lock_guard<std::mutex> lock(_mutex);
        warning = !_error.empty() && (_type == eMessageTypeWarning);
    }
    if (warning) {
        set(node, std::string());
    }
}

void
TracedLensError::setWarning(const NodePtr& node,
                            const std::string& message)
{
    {
        const std::lock_guard<std::mutex> lock(_mutex);
        if (!_error.empty() && (_type != eMessageTypeWarning)) {
            return;
        }
    }
    set(node, message, eMessageTypeWarning);
}

double
tracedFocusDistanceMm(double focusMm)
{
    return (std::isfinite(focusMm) && (focusMm > 0.)) ? std::min(focusMm, LensTrace::kFarthestFocusMm) : LensTrace::kFarthestFocusMm;
}

namespace {

std::string
shortNumber(double value)
{
    QString text = QString::number(value, 'f', 3);
    while (text.endsWith(QLatin1Char('0'))) {
        text.chop(1);
    }
    if (text.endsWith(QLatin1Char('.'))) {
        text.chop(1);
    }

    return text.toStdString();
}

} // anon namespace

std::string
tracedFocusWarning(const LensTrace::LensFocusClamp& clamp,
                   double millimetresPerUnit,
                   const std::string& unitName)
{
    if (!clamp.clamped()) {
        return std::string();
    }
    const std::string offset = shortNumber(clamp.filmbackOffsetMm) + " mm";
    const double unit = (millimetresPerUnit > 0.) ? millimetresPerUnit : 1.;
    const std::string distance = shortNumber(clamp.focusDistanceMm / unit) + (unitName.empty() ? std::string() : " " + unitName);
    if (!clamp.sensorInside && !clamp.nearFocus) {
        if (!std::isnan(clamp.filmbackOffsetMm)) {
            return "The front anamorphic group cannot travel far enough to focus at an offset of " + offset + "; rendering with the group at the end of its travel.";
        }

        return "The front anamorphic group cannot travel far enough to focus at " + distance + "; rendering at " + distance + " with the group at the end of its travel.";
    }
    std::string warning;
    if (clamp.sensorInside) {
        warning = "The Filmback Offset puts the sensor inside the lens; rendering at an offset of " + offset + ".";
    } else if (!std::isnan(clamp.filmbackOffsetMm)) {
        warning = "The lens cannot focus closer than " + distance + "; rendering at an offset of " + offset + ".";
    } else {
        warning = "The lens cannot focus closer than " + distance + "; rendering at " + distance + ".";
    }
    if (clamp.frontGroupLimit) {
        warning += " The front anamorphic group cannot travel far enough to focus there either, so it renders at the end of its travel.";
    }

    return warning;
}

double
tracedReachableOffsetMm(const LensTrace::LensFocusReach& reach,
                        double offsetMm)
{
    if (std::isnan(offsetMm) || (offsetMm == 0.)) {
        return offsetMm;
    }
    const double limit = std::isnan(reach.sensorLimitMm) ? reach.smallestOffsetMm : std::max(reach.smallestOffsetMm, reach.sensorLimitMm);

    return std::min(std::max(offsetMm, limit), reach.largestOffsetMm);
}

double
tracedReachableFocusMm(const LensTrace::LensFocusReach& reach,
                       double focusMm)
{
    return ((focusMm > 0.) && (focusMm < reach.closestFocusMm)) ? reach.closestFocusMm : focusMm;
}

double
tracedFieldRadiusMm(double filmBackWidthMm,
                    double imageWidth,
                    double imageHeight)
{
    const double diagonal = (imageWidth > 0.) ? std::hypot(1., imageHeight / imageWidth) : 1.;

    return filmBackWidthMm / 2. * diagonal;
}

double
tracedRelativeDefocus(double cocAtInfinity,
                      double coc)
{
    return knownCoc(cocAtInfinity) ? (coc / cocAtInfinity) : std::copysign(4., coc);
}

void
tracedRadiiAtInfinity(double cocAtInfinity,
                      double aspectRatio,
                      const PassContext& context,
                      double* radiusX,
                      double* radiusY)
{
    *radiusX = 0.;
    *radiusY = 0.;
    if (!knownCoc(cocAtInfinity)) {
        return;
    }
    const OfxPointD rs = context.scale.toOfxPointD();
    const double par = (context.pixelAspectRatio > 0.) ? context.pixelAspectRatio : 1.;
    *radiusX = rs.x * cocAtInfinity * aspectRatio / 2. / par;
    *radiusY = rs.y * cocAtInfinity / 2.;
}

double
tracedDesqueeze(const LensTrace::LensTable& table,
                const TracedLensSettings& settings)
{
    const double squeeze = table.squeeze();

    return (settings.desqueezed && std::isfinite(squeeze) && (squeeze > 0.)) ? squeeze : 1.;
}

void
tracedLookupField(const LensTrace::LensTable& table,
                  double coverage,
                  double px,
                  double py,
                  double* x,
                  double* y)
{
    if (table.fieldGrid()) {
        *x = coverage * px;
        *y = coverage * py;

        return;
    }
    const double r = std::hypot(px, py);
    const double rho = std::min(std::max(1., coverage), coverage * r);
    *x = (r > 0.) ? rho * px / r : 0.;
    *y = (r > 0.) ? rho * py / r : 0.;
}

void
tracedChiefSlope(const LensTrace::LensTable& table,
                 double coverage,
                 double px,
                 double py,
                 double* slopeX,
                 double* slopeY)
{
    double x = 0.;
    double y = 0.;
    tracedLookupField(table, coverage, px, py, &x, &y);
    table.chiefSlope(x, y, slopeX, slopeY);
}

double
tracedStopScale(const LensTrace::LensTable& table,
                const TracedLensSettings& settings)
{
    const double requested = table.params().fNumber;
    const double effective = table.effectiveFNumber();
    if (!settings.clampToLens && std::isfinite(effective) && std::isfinite(requested) && (requested > 0.) && (effective > requested)) {
        return effective / requested;
    }

    return 1.;
}

double
tracedManualSizeScale(const LensTrace::LensTable& table,
                      const TracedLensSettings& settings,
                      double u)
{
    const double disc = std::fabs(u);
    if (!std::isfinite(disc) || !(disc > 0.)) {
        return 1.;
    }
    const double ch = std::isfinite(settings.character) ? std::clamp(settings.character, 0., 1.) : 1.;
    const double lens = tracedStopScale(table, settings) * table.axialReach(u, disc, 1.);
    const double extent = (1. - ch) * disc + ch * lens;

    return (std::isfinite(extent) && (extent > 0.)) ? disc / extent : 1.;
}

void
tracedKernelCaps(const LensTrace::LensTable* table,
                 const TracedLensSettings& settings,
                 double u,
                 double radiusX,
                 double radiusY,
                 double infX,
                 double infY,
                 double maxRadius,
                 int* capX,
                 int* capY)
{
    if (!table) {
        // Whatever the character, a lens's reach could be as wide as maxRadius.
        *capX = BokehKernel::tracedExtent(radiusX, maxRadius, 1.);
        *capY = BokehKernel::tracedExtent(radiusY, maxRadius, 1.);

        return;
    }
    const double stopScale = tracedStopScale(*table, settings);
    *capX = BokehKernel::tracedExtent(radiusX, stopScale * table->reach(u, radiusX, infX), settings.character);
    *capY = BokehKernel::tracedExtent(radiusY, stopScale * table->reach(u, radiusY, infY), settings.character);
}

namespace {

// What a traced kernel of a cell and group is keyed and looked up by, shared by its runs and its
// dense weights.
struct TracedRequest {
    BokehShapeParams shape;
    BokehRunCache::TracedKey key;
    LensTrace::LobeLookup lobes;
    double coverage = 1.;
};

TracedRequest
tracedRequest(const LensTrace::LensTable& table,
              const TracedLensSettings& settings,
              const LensAberration& lens,
              const BokehShapeParams& mapShape,
              double u,
              double infX,
              double infY,
              int capX,
              int capY,
              int group,
              int i,
              int j)
{
    TracedRequest request;
    const double stopScale = tracedStopScale(table, settings);
    const double desqueeze = tracedDesqueeze(table, settings);
    double px = 0.;
    double py = 0.;
    lens.cellPosition(i, j, &px, &py);
    const double frameRadius = std::hypot(px, py);
    px /= desqueeze;

    request.shape = mapShape;
    request.shape.maskChannel = std::clamp(group, 0, 3);
    request.shape.frontFilter = BokehFrontFilter();

    BokehRunCache::TracedKey& key = request.key;
    key.table = table.serial();
    key.channel = (table.params().colour && (group < 3)) ? std::max(0, group) : 1;
    key.u = u;
    request.coverage = lens.coverage();
    const double coverage = request.coverage;
    key.rho = std::min(std::max(1., coverage), coverage * std::hypot(px, py));
    key.stopScale = stopScale;
    const Optics::PupilTerms& terms = table.params().terms;
    if (terms.lobes != 0.) {
        key.lobeAngle = terms.lobeAngle;
        key.lobesFaceCenter = terms.lobesFaceCenter;
        key.lobeFrameRadius = terms.lobesFaceCenter ? frameRadius : 0.;
    }
    if (terms.phase.active() && table.params().phaseSlopes) {
        key.phaseStrength = terms.phase.strength;
        key.phaseSize = terms.phase.size;
        key.phaseHash = terms.phase.hash;
        key.phaseWidth = terms.phase.width;
        key.phaseHeight = terms.phase.height;
    }
    BokehTracedParams& traced = key.traced;
    traced.character = settings.character;
    traced.clipSoftness = settings.clipSoftness;
    traced.fieldX = px;
    traced.fieldY = py;
    // The thin-lens radius is u times the radius at infinity, which a virtual focus makes negative.
    traced.beyondFocus = (infX < 0.) ? (u < 0.) : (u > 0.);
    traced.radiusAtInfinityX = stopScale * infX;
    traced.radiusAtInfinityY = stopScale * infY;
    traced.maxHaloX = capX;
    traced.maxHaloY = capY;
    traced.flipInternals = settings.flipInternals;
    traced.fastRounding = settings.fastKernels;
    traced.frontFilter = settings.frontFilter;
    if (traced.frontFilter.active()) {
        tracedChiefSlope(table, coverage, px, py, &traced.chiefSlopeX, &traced.chiefSlopeY);
    }

    // The flip turns the kernel half around after the lookup; the lobes are placed so that they
    // end at their angle on the sensor.
    request.lobes.frameRadius = frameRadius;
    request.lobes.halfTurn = settings.flipInternals;

    return request;
} // tracedRequest

// The table's lookup for request, scaled to its stop. Some tens of kilobytes of mesh, too much
// for a pool thread's stack.
std::unique_ptr<LensTrace::KernelLookup>
tracedLookup(const LensTrace::LensTable& table,
             const TracedRequest& request)
{
    const BokehRunCache::TracedKey& key = request.key;
    std::unique_ptr<LensTrace::KernelLookup> lookup(new LensTrace::KernelLookup());
    if (table.fieldGrid()) {
        table.lookup(key.u, request.coverage * key.traced.fieldX, request.coverage * key.traced.fieldY, key.channel, lookup.get(), request.lobes);
    } else {
        table.lookupAtAngle(key.u, key.rho, key.channel, std::atan2(key.traced.fieldY, key.traced.fieldX), lookup.get(), request.lobes);
    }
    for (double& a : lookup->a) {
        a *= key.stopScale;
    }
    lookup->shiftX *= key.stopScale;
    lookup->shiftY *= key.stopScale;

    return lookup;
}

} // anonymous namespace

BokehRunCache::Runs
tracedKernelRuns(const LensTrace::LensTable& table,
                 const TracedLensSettings& settings,
                 const LensAberration& lens,
                 const BokehShapeParams& mapShape,
                 BokehRunCache& cache,
                 double u,
                 double radiusX,
                 double radiusY,
                 double infX,
                 double infY,
                 int capX,
                 int capY,
                 int group,
                 int i,
                 int j,
                 const std::function<bool()>& cancelled)
{
    const TracedRequest request = tracedRequest(table, settings, lens, mapShape, u, infX, infY, capX, capY, group, i, j);
    const auto build = [&table, &request, radiusX, radiusY]() {
        return BokehKernel::fromTraced(*tracedLookup(table, request), radiusX, radiusY, request.shape, request.key.traced).runs();
    };

    return cache.tracedRuns(request.shape, radiusX, radiusY, request.key, build, cancelled);
} // tracedKernelRuns

BokehRunCache::Dense
tracedKernelDense(const LensTrace::LensTable& table,
                  const TracedLensSettings& settings,
                  const LensAberration& lens,
                  const BokehShapeParams& mapShape,
                  BokehRunCache& cache,
                  double u,
                  double radiusX,
                  double radiusY,
                  double infX,
                  double infY,
                  int capX,
                  int capY,
                  int group,
                  int i,
                  int j,
                  const std::function<bool()>& cancelled)
{
    const TracedRequest request = tracedRequest(table, settings, lens, mapShape, u, infX, infY, capX, capY, group, i, j);
    const auto build = [&table, &request, radiusX, radiusY, capX, capY]() {
        const BokehKernel kernel = BokehKernel::fromTracedExact(*tracedLookup(table, request), radiusX, radiusY, request.shape, request.key.traced);
        BokehDenseKernel dense;
        dense.haloX = kernel.haloX();
        dense.haloY = kernel.haloY();
        dense.weights = kernel.weights();
        dense.centre = lensCellCentre(kernel.runs(), capX, capY);

        return dense;
    };

    return cache.tracedDense(request.shape, radiusX, radiusY, request.key, build, cancelled);
} // tracedKernelDense

BokehTracedChoice
tracedKernelChoice(const LensTrace::LensTable& table,
                   const TracedLensSettings& settings,
                   const LensAberration& lens,
                   const BokehShapeParams& mapShape,
                   double u,
                   double radiusX,
                   double radiusY,
                   double infX,
                   double infY,
                   int capX,
                   int capY,
                   int group,
                   int i,
                   int j)
{
    const TracedRequest request = tracedRequest(table, settings, lens, mapShape, u, infX, infY, capX, capY, group, i, j);

    return BokehKernel::fromTracedExact(*tracedLookup(table, request), radiusX, radiusY, request.shape, request.key.traced).tracedChoice();
}

namespace {

TracedGpuQuery
requestGpuQuery(const TracedRequest& request)
{
    const BokehRunCache::TracedKey& key = request.key;
    const BokehTracedParams& traced = key.traced;
    TracedGpuQuery q;
    q.shape = request.shape;
    q.traced = traced;
    const double angle = std::atan2(traced.fieldY, traced.fieldX);
    q.query[0] = (float)key.u;
    q.query[1] = (float)key.rho;
    q.query[2] = (float)std::cos(angle);
    q.query[3] = (float)std::sin(angle);
    q.query[4] = (float)(request.coverage * traced.fieldX);
    q.query[5] = (float)(request.coverage * traced.fieldY);
    q.query[6] = (float)key.channel;
    q.query[7] = (float)key.stopScale;
    q.query[8] = (float)request.lobes.frameRadius;
    q.query[9] = request.lobes.halfTurn ? 1.f : 0.f;
    q.query[10] = (float)traced.fieldX;
    q.query[11] = (float)traced.fieldY;
    q.query[12] = (float)traced.chiefSlopeX;
    q.query[13] = (float)traced.chiefSlopeY;

    return q;
} // requestGpuQuery

uint64_t
requestMeshSamplesBound(const LensTrace::LensTable& table,
                        const TracedRequest& request,
                        double radiusX,
                        double radiusY)
{
    const BokehTracedParams& traced = request.key.traced;
    const double ch = std::isfinite(traced.character) ? std::clamp(traced.character, 0., 1.) : 1.;
    const double ix = std::isfinite(traced.radiusAtInfinityX) ? traced.radiusAtInfinityX : 0.;
    const double iy = std::isfinite(traced.radiusAtInfinityY) ? traced.radiusAtInfinityY : 0.;
    if (!(ch > 0.) || !(ix != 0.) || !(iy != 0.) || !std::isfinite(radiusX) || !std::isfinite(radiusY)) {
        return 0;
    }
    const std::unique_ptr<LensTrace::KernelLookup> lookup = tracedLookup(table, request);
    if (!lookup->useMesh) {
        return 0;
    }
    const int n = std::clamp(lookup->meshSize, 2, LensTrace::TracedKernel::kMeshMax);
    const double step = 2. / (n - 1);
    double c = 1.;
    double s = 0.;
    const double field = std::hypot(std::isfinite(traced.fieldX) ? traced.fieldX : 0., std::isfinite(traced.fieldY) ? traced.fieldY : 0.);
    if (field > 1e-9) {
        c = traced.fieldX / field;
        s = traced.fieldY / field;
    }
    const double o = traced.beyondFocus ? -1. : 1.;
    const double rx = std::abs(radiusX);
    const double ry = std::abs(radiusY);
    std::vector<double> vx((std::size_t)n * n);
    std::vector<double> vy((std::size_t)n * n);
    for (int b = 0; b < n; ++b) {
        for (int a = 0; a < n; ++a) {
            const std::size_t v = (std::size_t)b * n + a;
            const double mx = lookup->mesh[2 * v];
            const double my = lookup->mesh[2 * v + 1];
            const double sx = -1. + a * step;
            const double sy = -1. + b * step;
            vx[v] = (1. - ch) * rx * o * (c * sx - s * sy) + ch * ix * (c * mx - s * my);
            vy[v] = (1. - ch) * ry * o * (s * sx + c * sy) + ch * iy * (s * mx + c * my);
        }
    }
    // The device scales the vertices down past its largest radius, which only shortens the edges,
    // and counts in float: the slack covers its rounding.
    uint64_t samples = 0;
    for (int b = 0; b + 1 < n; ++b) {
        for (int a = 0; a + 1 < n; ++a) {
            const std::size_t corners[4] = { (std::size_t)b * n + a, (std::size_t)b * n + a + 1, (std::size_t)(b + 1) * n + a, (std::size_t)(b + 1) * n + a + 1 };
            double edge = 0.;
            for (int p = 0; p < 4; ++p) {
                for (int q = p + 1; q < 4; ++q) {
                    edge = std::max(edge, std::hypot(vx[corners[p]] - vx[corners[q]], vy[corners[p]] - vy[corners[q]]));
                }
            }
            if (std::isfinite(edge)) {
                const double m = std::min(1024., std::max(1., std::ceil(edge / 0.5 * (1. + 1e-4) + 1e-3)));
                samples += (uint64_t)m * (uint64_t)m;
            }
        }
    }

    return samples;
} // requestMeshSamplesBound

} // anonymous namespace

TracedGpuQuery
tracedGpuQuery(const LensTrace::LensTable& table,
               const TracedLensSettings& settings,
               const LensAberration& lens,
               const BokehShapeParams& mapShape,
               double u,
               double infX,
               double infY,
               int capX,
               int capY,
               int group,
               int i,
               int j)
{
    return requestGpuQuery(tracedRequest(table, settings, lens, mapShape, u, infX, infY, capX, capY, group, i, j));
}

uint64_t
tracedMeshSamplesBound(const LensTrace::LensTable& table,
                       const TracedLensSettings& settings,
                       const LensAberration& lens,
                       const BokehShapeParams& mapShape,
                       double u,
                       double radiusX,
                       double radiusY,
                       double infX,
                       double infY,
                       int capX,
                       int capY,
                       int group,
                       int i,
                       int j)
{
    return requestMeshSamplesBound(table, tracedRequest(table, settings, lens, mapShape, u, infX, infY, capX, capY, group, i, j), radiusX, radiusY);
}

TracedGpuQuery
tracedGpuQueryAndMeshBound(const LensTrace::LensTable& table,
                           const TracedLensSettings& settings,
                           const LensAberration& lens,
                           const BokehShapeParams& mapShape,
                           double u,
                           double radiusX,
                           double radiusY,
                           double infX,
                           double infY,
                           int capX,
                           int capY,
                           int group,
                           int i,
                           int j,
                           uint64_t* meshSamples)
{
    const TracedRequest request = tracedRequest(table, settings, lens, mapShape, u, infX, infY, capX, capY, group, i, j);
    if (meshSamples) {
        *meshSamples = requestMeshSamplesBound(table, request, radiusX, radiusY);
    }

    return requestGpuQuery(request);
}

namespace {

// The farthest, in field radii, the stages read an output pixel's colour from: a bound on every
// table's maps, so that the pass's halo holds its reads whether or not the table is traced yet.
const double kMaxStageDisplacement = 0.5;

bool
warpsRequested(const LensTrace::LensStageAmounts& a)
{
    return (a.distortion != 0.) || (a.breathingX != 0.) || (a.breathingY != 0.) || (a.lateralCA != 0.);
}

Resampler::FilterSpec
stageFilter()
{
    return Resampler::FilterSpec(Resampler::eFilterCubic);
}

/// What the stages' pass reads: the stages, where the frame is, and the window it writes.
struct StagePassState {
    std::shared_ptr<const LensTrace::LensStages> stages;
    double maxDisplacement = 0.;
    TracedStageGeometry geometry;
    Resampler::FilterSpec filter;
    EdgeMode edgeMode = EdgeMode::Black;
    RectI window;
    int sourceSlot = 0;
    int resultSlot = 0;
};

std::function<PassRowFn(const PassScratch&)>
stagePassWorker(const std::shared_ptr<const StagePassState>& state)
{
    return [state](const PassScratch& scratch) -> PassRowFn {
        const StagePassState* s = state.get();
        const PassScratch* buffers = &scratch;
        std::shared_ptr<std::vector<float>> coords = std::make_shared<std::vector<float>>(3 * (std::size_t)std::max(1, scratch.width));

        return [s, buffers, coords](int line) {
            const int height = buffers->height;
            const int width = buffers->width;
            const int p = line / height;
            const int y = line % height;
            const RectI& rect = buffers->rect;
            const int gy = rect.y1 + y;
            const int x1 = std::clamp(s->window.x1 - rect.x1, 0, width);
            const int x2 = std::clamp(s->window.x2 - rect.x1, x1, width);
            if ((gy < s->window.y1) || (gy >= s->window.y2) || (x1 == x2)) {
                return;
            }
            const LensTrace::LensStages& stages = *s->stages;
            const TracedStageGeometry& g = s->geometry;
            const int bit = buffers->channelBits[p];
            const bool colour = (bit >= 0) && (bit <= 2);
            const int channel = colour ? bit : 1;
            const int n = x2 - x1;
            float* const sx = coords->data();
            float* const sy = sx + width;
            float* const rho = sy + width;
            const std::size_t row = (std::size_t)y * width;
            const float* const src = buffers->plane(s->sourceSlot, p) + row;
            float* const dst = buffers->plane(s->resultSlot, p) + row;
            const double fy = ((gy + 0.5) / g.scaleY - g.centreY) / g.halfDiagonal;
            for (int i = 0; i < n; ++i) {
                const double fx = (((rect.x1 + x1 + i) + 0.5) / g.scaleX - g.centreX) * g.par / g.halfDiagonal;
                rho[i] = (float)stages.fieldRadius(fx, fy);
                double ox = fx;
                double oy = fy;
                if (stages.warps()) {
                    stages.sourceOffset(channel, fx, fy, &ox, &oy);
                    double dx = ox - fx;
                    double dy = oy - fy;
                    const double d = std::hypot(dx, dy);
                    if (d > s->maxDisplacement) {
                        dx *= s->maxDisplacement / d;
                        dy *= s->maxDisplacement / d;
                    }
                    ox = fx + dx;
                    oy = fy + dy;
                }
                sx[i] = (float)((g.centreX + ox * g.halfDiagonal / g.par) * g.scaleX);
                sy[i] = (float)((g.centreY + oy * g.halfDiagonal) * g.scaleY);
            }
            if (stages.warps()) {
                const Resampler::SourceImage image(buffers->plane(s->sourceSlot, p), rect, 1);
                Resampler::resampleRowFromCoords(image, sx, sy, nullptr, n, s->filter, false, s->edgeMode, Resampler::eWrapNone, Resampler::eWrapNone, dst + x1, 1);
            } else {
                std::copy(src + x1, src + x2, dst + x1);
            }
            if (colour && stages.vignettes() && !stages.shadingKnots().empty()) {
                for (int i = 0; i < n; ++i) {
                    const double fx = (((rect.x1 + x1 + i) + 0.5) / g.scaleX - g.centreX) * g.par / g.halfDiagonal;
                    dst[x1 + i] *= (float)stages.illuminationAt(fx, fy, bit);
                }
            } else if (colour && stages.vignettes()) {
                for (int i = 0; i < n; ++i) {
                    dst[x1 + i] *= (float)stages.illumination(rho[i], bit);
                }
            }
        };
    };
}

} // anonymous namespace

TracedStageGeometry::TracedStageGeometry(const RectI& format,
                                         double pixelAspectRatio,
                                         const RenderScale& scale)
{
    par = (std::isfinite(pixelAspectRatio) && (pixelAspectRatio > 0.)) ? pixelAspectRatio : 1.;
    const OfxPointD rs = scale.toOfxPointD();
    scaleX = (std::isfinite(rs.x) && (rs.x > 0.)) ? rs.x : 1.;
    scaleY = (std::isfinite(rs.y) && (rs.y > 0.)) ? rs.y : 1.;
    centreX = ((double)format.x1 + (double)format.x2) / 2.;
    centreY = ((double)format.y1 + (double)format.y2) / 2.;
    const double half = std::hypot(std::max(0, format.x2 - format.x1) * par / 2., std::max(0, format.y2 - format.y1) / 2.);
    halfDiagonal = (half > 0.) ? half : 1.;
}

bool
tracedStagesRequested(const TracedLensSettings& settings)
{
    const LensTrace::LensStageAmounts& a = settings.stages;

    return settings.enabled && (warpsRequested(a) || (a.vignetting != 0.));
}

std::shared_ptr<const LensTrace::LensStages>
tracedStages(const LensTrace::LensTable& table,
             const TracedLensSettings& settings)
{
    if (!tracedStagesRequested(settings)) {
        return std::shared_ptr<const LensTrace::LensStages>();
    }

    return std::make_shared<const LensTrace::LensStages>(table, settings.stages);
}

double
tracedStageMaxDisplacement(const LensTrace::LensStages* stages)
{
    return stages ? std::min(stages->maxDisplacement(), kMaxStageDisplacement) : kMaxStageDisplacement;
}

void
tracedStageHalo(const TracedLensSettings& settings,
                const LensTrace::LensStages* stages,
                const TracedStageGeometry& geometry,
                int* haloX,
                int* haloY)
{
    *haloX = 0;
    *haloY = 0;
    const bool warps = stages ? stages->warps() : warpsRequested(settings.stages);
    if (!tracedStagesRequested(settings) || !warps) {
        return;
    }
    const double d = tracedStageMaxDisplacement(stages);
    const int reach = (int)std::ceil(stageFilter().radius()) + 1;
    *haloX = (int)std::ceil(d * geometry.halfDiagonal / geometry.par * geometry.scaleX) + reach;
    *haloY = (int)std::ceil(d * geometry.halfDiagonal * geometry.scaleY) + reach;
}

void
appendTracedStagePass(PassList* list,
                      const TracedLensSettings& settings,
                      const std::shared_ptr<const LensTrace::LensStages>& stages,
                      const TracedStageGeometry& geometry,
                      const RectI& window)
{
    if (!tracedStagesRequested(settings) || (stages && stages->isIdentity())) {
        return;
    }
    int haloX = 0;
    int haloY = 0;
    tracedStageHalo(settings, stages.get(), geometry, &haloX, &haloY);

    if (haloX > 0 || haloY > 0) {
        // The stages read what the defocus computed past the window, which Stretch's reach would not hold.
        list->stretchReachX = -1;
        list->stretchReachY = -1;
    }
    std::shared_ptr<StagePassState> state;
    if (stages) {
        state = std::make_shared<StagePassState>();
        state->stages = stages;
        state->maxDisplacement = tracedStageMaxDisplacement(stages.get());
        state->geometry = geometry;
        state->filter = stageFilter();
        state->edgeMode = list->edgeMode;
        state->window = window;
        state->sourceSlot = list->resultSlot;
    }
    const int slot = list->scratchSlots++;
    if (state) {
        state->resultSlot = slot;
    }
    list->resultSlot = slot;

    Pass pass = Pass::gather(haloX, haloY, true, state ? stagePassWorker(state) : std::function<PassRowFn(const PassScratch&)>());
    pass.slot = slot;
    // The cubic filter's taps.
    pass.tapsPerSample = 16;
    list->passes.push_back(pass);
}

PassList
tracedStagesOnlyPasses(const TracedLensSettings& settings,
                       const std::shared_ptr<const LensTrace::LensStages>& stages,
                       const TracedStageGeometry& geometry,
                       const RectI& window,
                       EdgeMode edgeMode)
{
    PassList list;

    list.edgeMode = edgeMode;
    // One gather of the source, whose reads past the scratch repeat its edge rows and columns.
    list.stretchReachX = 0;
    list.stretchReachY = 0;
    appendTracedStagePass(&list, settings, stages, geometry, window);

    return list.passes.empty() ? PassList() : list;
}

bool
tracedPreviewKernels(const Optics::Prescription& lens,
                     const TracedLensPreview& preview,
                     const std::vector<double>& rhos,
                     double radius,
                     int maxHalo,
                     const std::function<bool()>& cancelled,
                     std::vector<std::array<BokehKernel, 3>>* kernels,
                     std::string* error)
{
    kernels->clear();
    error->clear();
    std::string catalogueError;
    const Optics::GlassCatalogue& catalogue = Optics::GlassCatalogue::shared(&catalogueError);
    if (catalogue.glasses().empty()) {
        *error = catalogueError.empty() ? std::string("No glass catalogue") : catalogueError;

        return false;
    }
    LensTrace::LensTableParams params = preview.settings.table;
    params.quality = LensTrace::LensTableQuality::Draft;
    std::string buildError;
    std::shared_ptr<const LensTrace::LensTable> table = LensTrace::LensTableCache::global().get(lens, catalogue, params, &buildError, cancelled);
    if (!table) {
        if (!(cancelled && cancelled())) {
            *error = buildError.empty() ? std::string("The lens cannot be traced") : buildError;
        }

        return false;
    }

    const double stopScale = tracedStopScale(*table, preview.settings);
    const double aspect = (std::isfinite(preview.aspectRatio) && (preview.aspectRatio > 0.)) ? preview.aspectRatio : 1.;
    const double desqueeze = tracedDesqueeze(*table, preview.settings);
    const double radiusX = radius * aspect;
    const double radiusY = radius;
    const bool colour = table->params().colour;
    // Some tens of kilobytes of mesh, too much for a pool thread's stack.
    std::unique_ptr<LensTrace::KernelLookup> lookup(new LensTrace::KernelLookup());
    for (double rho : rhos) {
        if (cancelled && cancelled()) {
            kernels->clear();

            return false;
        }
        const double field = std::clamp(rho, 0., 1.);
        BokehTracedParams traced;
        traced.character = preview.settings.character;
        traced.clipSoftness = preview.settings.clipSoftness;
        traced.fieldX = field * preview.cornerX / desqueeze;
        traced.fieldY = field * preview.cornerY;
        // Infinity is on the near side of a virtual focus, whose meshes are in its negative radius.
        traced.beyondFocus = !(table->thinLensRadiusAtInfinityMm() < 0.);
        const double side = traced.beyondFocus ? 1. : -1.;
        traced.radiusAtInfinityX = side * stopScale * radiusX;
        traced.radiusAtInfinityY = side * stopScale * radiusY;
        traced.maxHaloX = maxHalo;
        traced.maxHaloY = maxHalo;
        traced.flipInternals = preview.settings.flipInternals;
        LensTrace::LobeLookup lobes;
        lobes.frameRadius = field;
        lobes.halfTurn = traced.flipInternals;
        std::array<BokehKernel, 3> rgb;
        for (int channel = 0; channel < 3; ++channel) {
            if (!colour && (channel != 1)) {
                continue;
            }
            if (table->fieldGrid()) {
                table->lookup(1., traced.fieldX, traced.fieldY, channel, lookup.get(), lobes);
            } else {
                table->lookupAtAngle(1., field, channel, std::atan2(traced.fieldY, traced.fieldX), lookup.get(), lobes);
            }
            for (double& a : lookup->a) {
                a *= stopScale;
            }
            lookup->shiftX *= stopScale;
            lookup->shiftY *= stopScale;
            rgb[channel] = BokehKernel::fromTraced(*lookup, radiusX, radiusY, preview.iris, traced);
        }
        if (!colour) {
            rgb[0] = rgb[1];
            rgb[2] = rgb[1];
        }
        kernels->push_back(rgb);
    }

    return true;
} // tracedPreviewKernels

namespace {

// The levels a side input is read at: the coarsest whose longer side keeps kSize pixels, into key's
// level the render's when it is no coarser, so that the image the render already asked for serves.
bool
sideInputLevels(EffectInstance& effect,
                int inputNb,
                double time,
                ViewIdx view,
                unsigned int renderLevel,
                RectD* rod,
                unsigned int* bakeLevel,
                SideInputReadKey* key)
{
    EffectInstancePtr input = effect.getInput(inputNb);
    if (!input) {
        return false;
    }
    const U64 hash = input->getRenderHash();
    bool isProjectFormat = false;
    if ((input->getRegionOfDefinition_public(hash, time, RenderScale::identity, view, rod, &isProjectFormat) != eStatusOK) || rod->isNull()) {
        return false;
    }
    const NodeMetadataConstPtr metadata = effect.getRenderMetadata(time, view);
    const double ratio = metadata ? metadata->getPixelAspectRatio(inputNb) : 1.;
    const double par = (ratio > 0.) ? ratio : 1.;
    unsigned int level = 0;
    // Past 30, the shift that scales a level overflows.
    while (level < 30) {
        const RectI next = rod->toPixelEnclosing(level + 1, par);
        if (std::max(next.width(), next.height()) < BokehApertureMap::kSize) {
            break;
        }
        ++level;
    }
    *bakeLevel = level;
    key->hash = hash;
    key->time = time;
    key->view = (int)view;
    key->level = std::min(renderLevel, level);

    return true;
}

// Input inputNb over rod fetched at fetchLevel and box-averaged down to bakeLevel: width x height
// texels of channels (1 or 3) floats, rows from the bottom. Empty when the input has no image, or when
// cancelled() returned true between two rows.
StatusEnum
readSideInputPixels(EffectInstance& effect,
                    int inputNb,
                    double time,
                    ViewIdx view,
                    const RectD& rod,
                    unsigned int bakeLevel,
                    unsigned int fetchLevel,
                    const std::function<bool()>& cancelled,
                    std::vector<float>* pixels,
                    int* width,
                    int* height,
                    int* channels)
{
    pixels->clear();
    *width = 0;
    *height = 0;
    *channels = 0;
    RectI frame;
    ImagePtr image = effect.getImage(inputNb, time, RenderScale::fromMipmapLevel(fetchLevel), view, &rod, NULL, true /*mapToClipPrefs*/, false /*dontUpscale*/, eStorageModeRAM, NULL, &frame);
    if (!image || (frame.width() <= 0) || (frame.height() <= 0)) {
        return eStatusOK;
    }
    if (!PassExec::isFloatImage(image)) {
        return eStatusFailed;
    }

    const int nComps = (int)image->getComponentsCount();
    const int nChannels = (nComps >= 3) ? 3 : 1;
    const int factor = 1 << (bakeLevel - fetchLevel);
    const int srcWidth = frame.width();
    const int srcHeight = frame.height();
    const int outWidth = (srcWidth + factor - 1) / factor;
    const int outHeight = (srcHeight + factor - 1) / factor;
    const std::size_t row = (std::size_t)outWidth * nChannels;
    std::vector<double> sum(row * (std::size_t)outHeight, 0.);
    std::vector<float> line((std::size_t)srcWidth, 0.f);
    const RectI bounds = image->getBounds();
    Image::ReadAccess access(image.get());
    for (int y = 0; y < srcHeight; ++y) {
        if (cancelled && cancelled()) {
            return eStatusOK;
        }
        double* out = sum.data() + (std::size_t)(y / factor) * row;
        for (int c = 0; c < nChannels; ++c) {
            PassExec::readChannelRow(image.get(), &access, bounds, nComps, c, frame.x1, frame.y1 + y, srcWidth, 0.f, line.data());
            for (int x = 0; x < srcWidth; ++x) {
                out[(std::size_t)(x / factor) * nChannels + c] += line[(std::size_t)x];
            }
        }
    }
    pixels->resize(sum.size());
    for (int j = 0; j < outHeight; ++j) {
        const int rows = std::min(factor, srcHeight - j * factor);
        for (int i = 0; i < outWidth; ++i) {
            const int cols = std::min(factor, srcWidth - i * factor);
            const double norm = 1. / ((double)rows * (double)cols);
            for (int c = 0; c < nChannels; ++c) {
                const std::size_t k = (std::size_t)j * row + (std::size_t)i * nChannels + c;
                (*pixels)[k] = (float)(sum[k] * norm);
            }
        }
    }
    *width = outWidth;
    *height = outHeight;
    *channels = nChannels;

    return eStatusOK;
} // readSideInputPixels

// The front filter image of width x height texels of channels floats, as readFrontFilterImage() gives it.
FrontFilterImageRead
frontFilterOfPixels(const std::vector<float>& pixels,
                    int width,
                    int height,
                    int channels)
{
    std::vector<float> sum((std::size_t)width * (std::size_t)height, 0.f);
    for (std::size_t k = 0; k < sum.size(); ++k) {
        for (int c = 0; c < channels; ++c) {
            sum[k] += pixels[k * (std::size_t)channels + (std::size_t)c];
        }
    }
    const float norm = 1.f / (float)channels;

    // The longer side takes kSize texels and the shorter the texels of the same grid that fall on
    // the image, at least one: the filter reads it as clear past them, and a phase as its edge.
    const int size = BokehApertureMap::kSize;
    const double longer = (double)std::max(width, height);
    // Taken from the near end alone, so that the texels sit symmetrically about the centre, as the
    // filter's reading of them assumes.
    const auto span = [size, longer](int extent, int* first) {
        int i = 0;
        while ((i < size / 2) && (((i + 0.5) / size - 0.5) * longer + 0.5 * extent < 0.)) {
            ++i;
        }
        *first = std::min(i, (size - 1) / 2);

        return size - 2 * *first;
    };
    int firstI = 0;
    int firstJ = 0;
    const int planeWidth = span(width, &firstI);
    const int planeHeight = span(height, &firstJ);
    std::vector<float> plane((std::size_t)planeWidth * planeHeight, 1.f);
    double total = 0.;
    for (int jj = 0; jj < planeHeight; ++jj) {
        const int j = firstJ + jj;
        const double py = std::min(std::max(((j + 0.5) / size - 0.5) * longer + 0.5 * height, 0.), height - 0.5);
        for (int ii = 0; ii < planeWidth; ++ii) {
            const int i = firstI + ii;
            const double px = std::min(std::max(((i + 0.5) / size - 0.5) * longer + 0.5 * width, 0.), width - 0.5);
            const double fx = std::max(0., px - 0.5);
            const double fy = std::max(0., py - 0.5);
            const int x0 = std::min((int)fx, width - 1);
            const int y0 = std::min((int)fy, height - 1);
            const int x1 = std::min(x0 + 1, width - 1);
            const int y1 = std::min(y0 + 1, height - 1);
            const double tx = fx - x0;
            const double ty = fy - y0;
            const auto at = [&](int x, int y) { return (double)sum[(std::size_t)y * width + x] * norm; };
            const double v = (1. - ty) * ((1. - tx) * at(x0, y0) + tx * at(x1, y0)) + ty * ((1. - tx) * at(x0, y1) + tx * at(x1, y1));
            const float t = std::isfinite(v) ? (float)std::min(1., std::max(0., v)) : 0.f;
            plane[(std::size_t)jj * planeWidth + ii] = t;
            total += t;
        }
    }
    FrontFilterImageRead read;
    read.blocksAll = !(total > 0.);
    read.image = std::make_shared<const std::vector<float>>(std::move(plane));
    read.width = planeWidth;
    read.height = planeHeight;
    read.hash = BokehRunCache::imageHash(read.image->data(), planeWidth, planeHeight);

    return read;
} // frontFilterOfPixels

} // anonymous namespace

bool
sideInputRegionAtLevel(EffectInstance& effect,
                       int inputNb,
                       double time,
                       ViewIdx view,
                       unsigned int renderLevel,
                       RectD* rod)
{
    RectD region;
    unsigned int bakeLevel = 0;
    SideInputReadKey key;
    if (!sideInputLevels(effect, inputNb, time, view, renderLevel, &region, &bakeLevel, &key) || (key.level != renderLevel)) {
        return false;
    }
    *rod = region;

    return true;
}

void
setSideInputRegions(EffectInstance& effect,
                    const std::vector<std::pair<int, RectD>>& regions,
                    RoIMap* ret)
{
    std::vector<EffectInstancePtr> others;
    for (int i = 0; i < effect.getNInputs(); ++i) {
        const bool side = std::any_of(regions.begin(), regions.end(), [i](const std::pair<int, RectD>& r) {
            return r.first == i;
        });
        EffectInstancePtr input = side ? EffectInstancePtr() : effect.getInput(i);
        if (input) {
            others.push_back(input);
        }
    }
    for (const std::pair<int, RectD>& r : regions) {
        EffectInstancePtr input = effect.getInput(r.first);
        if (input && (std::find(others.begin(), others.end(), input) == others.end())) {
            ret->erase(input);
        }
    }
    for (const std::pair<int, RectD>& r : regions) {
        EffectInstancePtr input = effect.getInput(r.first);
        if (!input || r.second.isNull()) {
            continue;
        }
        RoIMap::iterator at = ret->find(input);
        if (at != ret->end()) {
            at->second.merge(r.second);
        } else {
            ret->insert(std::make_pair(input, r.second));
        }
    }
}

StatusEnum
readApertureMap(EffectInstance& effect,
                int inputNb,
                double time,
                ViewIdx view,
                unsigned int renderLevel,
                const Optics::ApertureParams& p,
                SideInputReadCache<std::shared_ptr<const BokehApertureMap>>* cache,
                std::shared_ptr<const BokehApertureMap>* map,
                const std::function<bool()>& cancelled)
{
    map->reset();
    RectD rod;
    unsigned int bakeLevel = 0;
    SideInputReadKey key;
    if (!sideInputLevels(effect, inputNb, time, view, renderLevel, &rod, &bakeLevel, &key)) {
        return eStatusOK;
    }
    key.a = p.imageFit;
    key.b = p.imageRotation;
    if (cache && cache->find(key, map)) {
        return eStatusOK;
    }
    std::vector<float> pixels;
    int width = 0;
    int height = 0;
    int channels = 0;
    const StatusEnum status = readSideInputPixels(effect, inputNb, time, view, rod, bakeLevel, key.level, cancelled, &pixels, &width, &height, &channels);
    if ((status != eStatusOK) || pixels.empty()) {
        return status;
    }
    *map = BokehApertureMap::make(p, pixels.data(), width, height, channels, appPTR->getNCPUsAvailableForEffect());
    if (*map && cache) {
        cache->store(key, *map);
    }

    return eStatusOK;
}

StatusEnum
readFrontFilterImage(EffectInstance& effect,
                     int inputNb,
                     double time,
                     ViewIdx view,
                     unsigned int renderLevel,
                     SideInputReadCache<FrontFilterImageRead>* cache,
                     BokehFrontFilter* filter,
                     bool* blocksAll,
                     const std::function<bool()>& cancelled)
{
    *blocksAll = false;
    filter->image.reset();
    filter->imageWidth = 0;
    filter->imageHeight = 0;
    filter->imageHash = 0;
    RectD rod;
    unsigned int bakeLevel = 0;
    SideInputReadKey key;
    if (!sideInputLevels(effect, inputNb, time, view, renderLevel, &rod, &bakeLevel, &key)) {
        return eStatusOK;
    }
    FrontFilterImageRead read;
    if (!cache || !cache->find(key, &read)) {
        std::vector<float> pixels;
        int width = 0;
        int height = 0;
        int channels = 0;
        const StatusEnum status = readSideInputPixels(effect, inputNb, time, view, rod, bakeLevel, key.level, cancelled, &pixels, &width, &height, &channels);
        if ((status != eStatusOK) || pixels.empty()) {
            return status;
        }
        read = frontFilterOfPixels(pixels, width, height, channels);
        if (cache) {
            cache->store(key, read);
        }
    }
    *blocksAll = read.blocksAll;
    filter->image = read.image;
    filter->imageWidth = read.width;
    filter->imageHeight = read.height;
    filter->imageHash = read.hash;

    return eStatusOK;
}

bool
readImageChannel(const ImagePtr& image,
                 int channel,
                 const RectI& frame,
                 std::vector<float>* values,
                 const std::function<bool()>& cancelled)
{
    values->clear();
    if (!image || (frame.width() <= 0) || (frame.height() <= 0)) {
        return true;
    }
    const int width = frame.width();
    const int height = frame.height();
    const int nComps = (int)image->getComponentsCount();
    const RectI bounds = image->getBounds();
    values->assign((std::size_t)width * (std::size_t)height, 0.f);
    Image::ReadAccess access(image.get());
    for (int y = 0; y < height; ++y) {
        if (cancelled && cancelled()) {
            values->clear();

            return false;
        }
        PassExec::readChannelRow(image.get(), &access, bounds, nComps, channel, frame.x1, frame.y1 + y, width, 0.f, values->data() + (std::size_t)y * width);
    }

    return true;
}

NATRON_NAMESPACE_EXIT
