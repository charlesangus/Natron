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
#include <atomic>
#include <chrono>
#include <cmath>
#include <future>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include <QCoreApplication>
#include <QString>
#include <QThread>

#include "Engine/AppManager.h"
#include "Engine/EffectInstance.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Filter/BokehKnobs.h"
#include "Engine/Nodes/Filter/LensTableCache.h"
#include "Engine/Nodes/KnobReader.h"
#include "Engine/Nodes/NativeEffectBase.h"
#include "Engine/Optics/Glass.h"
#include "Engine/Optics/Prescription.h"

NATRON_NAMESPACE_ENTER

namespace {
const int kLensQualityDraft = 1;
const double kFarthestFocusMm = 1e6;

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
    return std::isfinite(coc) && (coc > 0.);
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
    qualityKnob->setHintToolTip(EffectInstance::tr("Traced lenses: how finely the lens is traced across defocus and the field."));
    {
        std::vector<ChoiceOption> options;
        options.push_back(ChoiceOption(kTracedLensParamQualityHigh, EffectInstance::tr("High").toStdString(), EffectInstance::tr("The finest bokeh, for final renders.").toStdString()));
        options.push_back(ChoiceOption(kTracedLensParamQualityDraft, EffectInstance::tr("Draft").toStdString(),
                                       EffectInstance::tr("Coarser bokeh that traces faster and takes less memory, for interactive work.").toStdString()));
        qualityKnob->populateChoices(options);
    }
    qualityKnob->setDefaultValue(0);
    qualityKnob->setAnimationEnabled(false);
    page->addKnob(qualityKnob);
    _quality = qualityKnob;
} // TracedLensKnobs::create

bool
TracedLensKnobs::traced(const KnobReader& reader) const
{
    return _lensKnobs.model(reader) != kTracedLensModelProcedural;
}

void
TracedLensKnobs::read(const KnobReader& reader,
                      TracedLensSettings* settings) const
{
    LensTrace::LensTableParams& table = settings->table;

    settings->enabled = true;
    settings->character = clampedKnob(reader.value(_character), 0., 1., 1.);
    settings->clampToLens = reader.value(_clampToLens);
    table.colour = reader.value(_colour);
    table.glassVendor = _lensKnobs.glassVendor(reader);
    table.abbeOffset = _lensKnobs.abbeOffset(reader);
    table.useAspheric = _lensKnobs.useAspheric(reader);
    table.quality = (reader.value(_quality) == kLensQualityDraft) ? LensTrace::LensTableQuality::Draft : LensTrace::LensTableQuality::High;
}

void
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
                              "useAspheric" }) {
        enable(name, traced);
    }
    // The traced lens has its own cat-eye, colour fringes and spherical aberration.
    for (const char* name : { kBokehParamCatEye, kBokehParamCatEyeOrientation, kBokehParamChromaticAberration, kBokehParamChromaticOffset,
                              kBokehParamSphericalAberration }) {
        enable(name, !traced);
    }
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
                     const std::string& message)
{
    if (!node) {
        return;
    }
    const std::lock_guard<std::mutex> lock(_mutex);
    if (message.empty() && _error.empty()) {
        return;
    }
    QString current;
    int type = 0;
    node->getPersistentMessage(&current, &type, false);
    if (!message.empty()) {
        if (current != QString::fromUtf8(message.c_str())) {
            node->setPersistentMessage(eMessageTypeError, message);
        }
        _error = message;

        return;
    }
    // Only our own error is taken back: anything posted since has replaced it.
    if (!_error.empty() && (current == QString::fromUtf8(_error.c_str()))) {
        node->clearPersistentMessage(false);
    }
    _error.clear();
}

double
tracedFocusDistanceMm(double focusMm)
{
    return (std::isfinite(focusMm) && (focusMm > 0.)) ? std::min(focusMm, kFarthestFocusMm) : kFarthestFocusMm;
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
        *capX = BokehKernel::tracedExtent(radiusX, maxRadius);
        *capY = BokehKernel::tracedExtent(radiusY, maxRadius);

        return;
    }
    const double stopScale = tracedStopScale(*table, settings);
    // Past a radius cap a mesh still scales with u.
    const double a = std::abs(u);
    *capX = BokehKernel::tracedExtent(radiusX, stopScale * table->reach(std::max(std::abs(radiusX), a * infX), infX));
    *capY = BokehKernel::tracedExtent(radiusY, stopScale * table->reach(std::max(std::abs(radiusY), a * infY), infY));
}

BokehRunCache::Runs
tracedKernelRuns(const LensTrace::LensTable& table,
                 const TracedLensSettings& settings,
                 const LensAberration& lens,
                 const BokehShapeParams& shape,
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
                 int j)
{
    const double stopScale = tracedStopScale(table, settings);
    double px = 0.;
    double py = 0.;
    lens.cellPosition(i, j, &px, &py);

    BokehRunCache::TracedKey key;
    key.table = table.serial();
    key.channel = table.params().colour ? std::clamp(group, 0, 2) : 1;
    key.u = u;
    key.rho = std::min(1., std::hypot(px, py));
    key.stopScale = stopScale;
    BokehTracedParams& traced = key.traced;
    traced.character = settings.character;
    traced.fieldX = px;
    traced.fieldY = py;
    traced.beyondFocus = u > 0.;
    traced.radiusAtInfinityX = stopScale * infX;
    traced.radiusAtInfinityY = stopScale * infY;
    traced.maxHaloX = capX;
    traced.maxHaloY = capY;

    return cache.tracedRuns(shape, radiusX, radiusY, key, [&table, &shape, &key, radiusX, radiusY]() {
        // Some tens of kilobytes of mesh, too much for a pool thread's stack.
        std::unique_ptr<LensTrace::KernelLookup> lookup(new LensTrace::KernelLookup());
        table.lookup(key.u, key.rho, key.channel, lookup.get());
        for (double& a : lookup->a) {
            a *= key.stopScale;
        }
        lookup->shift *= key.stopScale;

        return BokehKernel::fromTraced(*lookup, radiusX, radiusY, shape, key.traced).runs();
    });
} // tracedKernelRuns

NATRON_NAMESPACE_EXIT
