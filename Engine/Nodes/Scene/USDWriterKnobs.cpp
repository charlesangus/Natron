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

#include "USDWriterKnobs.h"

#include <cmath>
#include <vector>

#include <QCoreApplication>

#include "Engine/AppInstance.h"
#include "Engine/AppManager.h"
#include "Engine/ChoiceOption.h"
#include "Engine/KnobTypes.h"
#include "Engine/Nodes/Scene/USDWrite.h"

NATRON_NAMESPACE_ENTER

namespace UsdWriterKnobs {
namespace {
    // USDWrite's context, so that the strings keep the translations they had there.
    QString
    tr(const char* text)
    {
        return QCoreApplication::translate("USDWrite", text);
    }

    void
    setSecretAndDisabled(const KnobIPtr& knob,
                         bool secret)
    {
        if (!knob) {
            return;
        }
        knob->setSecret(secret);
        knob->setAllDimensionsEnabled(!secret);
    }

    bool
    isManual(const KnobChoicePtr& frameRange)
    {
        return frameRange && (frameRange->getValue() == USDWrite::eFrameRangeManual);
    }
} // anonymous namespace

KnobChoicePtr
createPathMode(KnobHolder* holder,
               const KnobPagePtr& page,
               const std::string& name,
               const QString& toolTip)
{
    KnobChoicePtr pathMode = AppManager::createKnob<KnobChoice>(holder, tr("Asset Paths"));
    pathMode->setName(name);
    pathMode->setHintToolTip(toolTip);
    std::vector<ChoiceOption> options;
    options.push_back(ChoiceOption("relative", tr("Relative").toStdString(),
                                   tr("Relative to the written file's directory, so the files can move together. A path "
                                      "that cannot be made relative is written absolute.")
                                       .toStdString()));
    options.push_back(ChoiceOption("absolute", tr("Absolute").toStdString(),
                                   tr("Absolute, so the written file can move on its own.").toStdString()));
    pathMode->populateChoices(options);
    pathMode->setDefaultValue(USDWrite::ePathModeRelative);
    pathMode->setAnimationEnabled(false);
    page->addKnob(pathMode);

    return pathMode;
}

KnobBoolPtr
createExportLiveTextures(KnobHolder* holder,
                         const KnobPagePtr& page,
                         const std::string& name,
                         const QString& toolTip)
{
    KnobBoolPtr exportLiveTextures = AppManager::createKnob<KnobBool>(holder, tr("Export Live Textures"));
    exportLiveTextures->setName(name);
    exportLiveTextures->setHintToolTip(toolTip);
    exportLiveTextures->setDefaultValue(true);
    exportLiveTextures->setAnimationEnabled(false);
    page->addKnob(exportLiveTextures);

    return exportLiveTextures;
}

FrameRangeKnobs
createFrameRange(KnobHolder* holder,
                 const KnobPagePtr& page,
                 const FrameRangeSpec& spec)
{
    FrameRangeKnobs knobs;

    KnobChoicePtr frameRange = AppManager::createKnob<KnobChoice>(holder, tr("Frame Range"));
    frameRange->setName(spec.frameRangeName);
    frameRange->setHintToolTip(spec.frameRangeToolTip);
    {
        std::vector<ChoiceOption> options;
        options.push_back(ChoiceOption("project", tr("Project").toStdString(),
                                       tr("The project's frame range.").toStdString()));
        options.push_back(ChoiceOption("manual", tr("Manual").toStdString(),
                                       tr("First Frame to Last Frame.").toStdString()));
        frameRange->populateChoices(options);
    }
    frameRange->setDefaultValue(USDWrite::eFrameRangeProject);
    frameRange->setAnimationEnabled(false);
    page->addKnob(frameRange);
    knobs.frameRange = frameRange;

    KnobIntPtr firstFrame = AppManager::createKnob<KnobInt>(holder, tr("First Frame"));
    firstFrame->setName(spec.firstFrameName);
    firstFrame->setHintToolTip(spec.firstFrameToolTip);
    firstFrame->setDefaultValue(0);
    firstFrame->setAnimationEnabled(false);
    firstFrame->disableSlider();
    firstFrame->setAddNewLine(false);
    page->addKnob(firstFrame);
    knobs.firstFrame = firstFrame;

    KnobIntPtr lastFrame = AppManager::createKnob<KnobInt>(holder, tr("Last Frame"));
    lastFrame->setName(spec.lastFrameName);
    lastFrame->setHintToolTip(spec.lastFrameToolTip);
    lastFrame->setDefaultValue(0);
    lastFrame->setAnimationEnabled(false);
    lastFrame->disableSlider();
    page->addKnob(lastFrame);
    knobs.lastFrame = lastFrame;

    refresh(knobs);

    return knobs;
} // createFrameRange

void
refresh(const FrameRangeKnobs& knobs)
{
    const bool manual = isManual(knobs.frameRange.lock());

    setSecretAndDisabled(knobs.firstFrame.lock(), !manual);
    setSecretAndDisabled(knobs.lastFrame.lock(), !manual);
}

bool
onKnobChanged(const FrameRangeKnobs& knobs,
              const KnobI* k,
              const AppInstancePtr& app)
{
    KnobChoicePtr frameRange = knobs.frameRange.lock();
    if (!frameRange || (k != frameRange.get())) {
        return false;
    }
    KnobIntPtr firstFrame = knobs.firstFrame.lock();
    KnobIntPtr lastFrame = knobs.lastFrame.lock();
    // Switching to Manual starts from the project's range rather than from 0 to 0.
    if (isManual(frameRange) && app && firstFrame && lastFrame && (firstFrame->getValue() == 0) && (lastFrame->getValue() == 0)) {
        double first = 0.;
        double last = 0.;
        app->getFrameRange(&first, &last);
        firstFrame->setValue((int)std::floor(first));
        lastFrame->setValue((int)std::floor(last));
    }
    refresh(knobs);

    return true;
}

void
getFrameRange(const FrameRangeKnobs& knobs,
              const AppInstancePtr& app,
              double* first,
              double* last)
{
    KnobChoicePtr frameRange = knobs.frameRange.lock();
    KnobIntPtr firstFrame = knobs.firstFrame.lock();
    KnobIntPtr lastFrame = knobs.lastFrame.lock();

    if (isManual(frameRange) && firstFrame && lastFrame) {
        *first = firstFrame->getValue();
        *last = lastFrame->getValue();
    } else if (app) {
        app->getFrameRange(first, last);
    }
}

bool
dependsOnProjectFrameRange(const FrameRangeKnobs& knobs)
{
    return !isManual(knobs.frameRange.lock());
}
} // namespace UsdWriterKnobs

NATRON_NAMESPACE_EXIT
