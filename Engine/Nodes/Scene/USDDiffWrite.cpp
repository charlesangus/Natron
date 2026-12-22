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

#include "USDDiffWrite.h"

#include <algorithm>
#include <cmath>
#include <mutex>
#include <string>
#include <vector>

#include <QDir>
#include <QFileInfo>
#include <QString>
#include <QStringList>

#include "Engine/AppInstance.h"
#include "Engine/ChoiceOption.h"
#include "Engine/KnobFile.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Scene/SceneOps.h"
#include "Engine/Nodes/Scene/ScenePayloadImpl.h"
#include "Engine/Nodes/Scene/SceneQueryPool.h"
#include "Engine/Nodes/Scene/USDWrite.h"
#include "Engine/Nodes/Scene/USDWriteExportPlan.h"
#include "Engine/Nodes/Scene/USDWriteFiles.h"
#include "Engine/Nodes/Scene/UsdIncludes.h"
#include "Engine/Project.h"
#include "Engine/SceneLoadSet.h"
#include "Engine/ScenePayload.h"

NATRON_NAMESPACE_ENTER

namespace {
std::mutex primHookMutex;
std::function<void()> primHookStorage;

std::function<void()>
primHook()
{
    std::lock_guard<std::mutex> lock(primHookMutex);

    return primHookStorage;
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

// The file of each layer stage composes, as UsdExportLayout::comparisonPath() gives it.
QStringList
filesReadBy(const PXR_NS::UsdStageRefPtr& stage)
{
    QStringList files;
    for (const PXR_NS::SdfLayerHandle& layer : stage->GetUsedLayers()) {
        if (!layer || layer->IsAnonymous() || layer->GetRealPath().empty()) {
            continue;
        }
        files.push_back(UsdExportLayout::comparisonPath(QDir::cleanPath(QString::fromStdString(layer->GetRealPath()))));
    }

    return files;
}
} // anonymous namespace

USDDiffWrite::USDDiffWrite(NodePtr node)
    : NativeEffectBase(node)
    , _writeCount(0)
{
}

USDDiffWrite::~USDDiffWrite()
{
}

void
USDDiffWrite::setPrimHookForTests(const std::function<void()>& hook)
{
    std::lock_guard<std::mutex> lock(primHookMutex);
    primHookStorage = hook;
}

const NodeSpec*
USDDiffWrite::nodeSpec() const
{
    return staticNodeSpec<kNodeSpec>();
}

void
USDDiffWrite::initializeKnobs()
{
    KnobPagePtr page = createKnob<KnobPage>(tr("Controls"));

    KnobOutputFilePtr filename = createKnob<KnobOutputFile>(tr("File"));
    filename->setName(kUSDDiffWriteParamFile);
    filename->turnOffSequences();
    filename->setHintToolTip(tr("The USD file to write the difference to: .usda for text, .usdc for binary, .usd for "
                                "binary under the name every USD application opens. An existing file is overwritten, "
                                "unless the Base or Layer scene reads it."));
    page->addKnob(filename);
    _filename = filename;

    KnobChoicePtr pathMode = createKnob<KnobChoice>(tr("Asset Paths"));
    pathMode->setName(kUSDDiffWriteParamPathMode);
    pathMode->setHintToolTip(tr("How the file refers to other files: the textures and other assets the difference names."));
    {
        std::vector<ChoiceOption> options;
        options.push_back(ChoiceOption("relative", tr("Relative").toStdString(),
                                       tr("Relative to the written file's directory, so the files can move together. A path "
                                          "that cannot be made relative is written absolute.")
                                           .toStdString()));
        options.push_back(ChoiceOption("absolute", tr("Absolute").toStdString(),
                                       tr("Absolute, so the written file can move on its own.").toStdString()));
        pathMode->populateChoices(options);
    }
    pathMode->setDefaultValue(USDWrite::ePathModeRelative);
    pathMode->setAnimationEnabled(false);
    page->addKnob(pathMode);
    _pathMode = pathMode;

    KnobBoolPtr exportLiveTextures = createKnob<KnobBool>(tr("Export Live Textures"));
    exportLiveTextures->setName(kUSDDiffWriteParamExportLiveTextures);
    exportLiveTextures->setHintToolTip(tr("Renders the images a USDPreviewSurface's image inputs feed the Layer scene, where the "
                                          "difference names them, to OpenEXR files in <file name>_textures beside the file, one "
                                          "per frame for an image that changes over time, and points the materials at them. "
                                          "Off, the file names the images as only this Natron session can read them."));
    exportLiveTextures->setDefaultValue(true);
    exportLiveTextures->setAnimationEnabled(false);
    page->addKnob(exportLiveTextures);
    _exportLiveTextures = exportLiveTextures;

    KnobChoicePtr frameRange = createKnob<KnobChoice>(tr("Frame Range"));
    frameRange->setName(kUSDDiffWriteParamFrameRange);
    frameRange->setHintToolTip(tr("The frames over which Base and Layer are compared and whose time samples the "
                                  "difference holds."));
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
    _frameRange = frameRange;

    KnobIntPtr firstFrame = createKnob<KnobInt>(tr("First Frame"));
    firstFrame->setName(kUSDDiffWriteParamFirstFrame);
    firstFrame->setHintToolTip(tr("The first frame to compare and write, when the frame range is Manual."));
    firstFrame->setDefaultValue(0);
    firstFrame->setAnimationEnabled(false);
    firstFrame->disableSlider();
    firstFrame->setAddNewLine(false);
    page->addKnob(firstFrame);
    _firstFrame = firstFrame;

    KnobIntPtr lastFrame = createKnob<KnobInt>(tr("Last Frame"));
    lastFrame->setName(kUSDDiffWriteParamLastFrame);
    lastFrame->setHintToolTip(tr("The last frame to compare and write, when the frame range is Manual."));
    lastFrame->setDefaultValue(0);
    lastFrame->setAnimationEnabled(false);
    lastFrame->disableSlider();
    page->addKnob(lastFrame);
    _lastFrame = lastFrame;

    refreshFrameRangeKnobs();
} // USDDiffWrite::initializeKnobs

void
USDDiffWrite::onKnobsLoaded()
{
    refreshFrameRangeKnobs();
}

void
USDDiffWrite::refreshFrameRangeKnobs()
{
    KnobChoicePtr frameRange = _frameRange.lock();
    const bool manual = frameRange && (frameRange->getValue() == USDWrite::eFrameRangeManual);

    setSecretAndDisabled(_firstFrame.lock(), !manual);
    setSecretAndDisabled(_lastFrame.lock(), !manual);
}

bool
USDDiffWrite::knobChanged(KnobI* k,
                          ValueChangedReasonEnum reason,
                          ViewSpec /*view*/,
                          double /*time*/,
                          bool /*originatedFromMainThread*/)
{
    if (reason == eValueChangedReasonTimeChanged) {
        return false;
    }
    KnobChoicePtr frameRange = _frameRange.lock();
    if (!frameRange || (k != frameRange.get())) {
        return false;
    }
    KnobIntPtr firstFrame = _firstFrame.lock();
    KnobIntPtr lastFrame = _lastFrame.lock();
    // Switching to Manual starts from the project's range rather than from 0 to 0.
    if ((frameRange->getValue() == USDWrite::eFrameRangeManual) && firstFrame && lastFrame && (firstFrame->getValue() == 0) && (lastFrame->getValue() == 0)) {
        double first = 0.;
        double last = 0.;
        getApp()->getFrameRange(&first, &last);
        firstFrame->setValue((int)std::floor(first));
        lastFrame->setValue((int)std::floor(last));
    }
    refreshFrameRangeKnobs();

    return true;
}

void
USDDiffWrite::getFrameRange(double* first,
                            double* last)
{
    KnobChoicePtr frameRange = _frameRange.lock();
    KnobIntPtr firstFrame = _firstFrame.lock();
    KnobIntPtr lastFrame = _lastFrame.lock();

    if (frameRange && (frameRange->getValue() == USDWrite::eFrameRangeManual) && firstFrame && lastFrame) {
        *first = firstFrame->getValue();
        *last = lastFrame->getValue();
    } else {
        getApp()->getFrameRange(first, last);
    }
}

bool
USDDiffWrite::dependsOnProjectFrameRange() const
{
    KnobChoicePtr frameRange = _frameRange.lock();

    return !frameRange || (frameRange->getValue() != USDWrite::eFrameRangeManual);
}

StatusEnum
USDDiffWrite::renderScene(const SceneRenderActionArgs& args,
                          ScenePayload* outputScene,
                          std::string* /*errorMessage*/)
{
    *outputScene = args.getInputScene(1);

    return eStatusOK;
}

StatusEnum
USDDiffWrite::writeFrameRange(int firstFrame,
                              int lastFrame,
                              ViewIdx view)
{
    const auto fail = [this](const QString& message) {
        setPersistentMessage(eMessageTypeError, message.toStdString());

        return eStatusFailed;
    };

    std::string usdError;
    if (!SceneOps::checkUsdRuntime(&usdError)) {
        return fail(QString::fromStdString(usdError));
    }
    if (firstFrame > lastFrame) {
        return fail(tr("The frame range is empty: the first frame, %1, is after the last, %2.").arg(firstFrame).arg(lastFrame));
    }

    KnobOutputFilePtr filename = _filename.lock();
    const QString pattern = filename ? filename->generateFileNameAtTime(firstFrame, view) : QString();
    if (pattern.isEmpty()) {
        return fail(tr("No file to write: set File."));
    }
    const QFileInfo outputInfo(QDir::current().absoluteFilePath(pattern));
    const QString outputPath = QDir::cleanPath(outputInfo.absoluteFilePath());
    const QString extension = outputInfo.suffix().toLower();
    if ((extension != QString::fromUtf8("usd")) && (extension != QString::fromUtf8("usda")) && (extension != QString::fromUtf8("usdc"))) {
        return fail(tr("%1 is not a USD file name: it must end in .usd, .usda or .usdc.").arg(outputPath));
    }

    ScenePayload scenes[2];
    const char* const inputNames[2] = { "Base", "Layer" };
    for (int i = 0; i < 2; ++i) {
        const EffectInstancePtr input = getInput(i);
        if (!input) {
            return fail(tr("Nothing to compare: connect the %1 input.").arg(QString::fromUtf8(inputNames[i])));
        }
        std::string sceneError;
        const RenderRoIRetCode evaluated = input->evaluateScene(EvaluateSceneArgs(firstFrame, view), &scenes[i], &sceneError);
        if (evaluated == eRenderRoIRetCodeAborted) {
            return eStatusOK;
        }
        if (evaluated != eRenderRoIRetCodeOk) {
            return fail(sceneError.empty() ? tr("The %1 scene could not be evaluated.").arg(QString::fromUtf8(inputNames[i])) : QString::fromStdString(sceneError));
        }
    }
    const ScenePayload& baseScene = scenes[0];
    const ScenePayload& layerScene = scenes[1];

    AppInstancePtr app = getApp();
    const double fps = (app && app->getProject()) ? app->getProject()->getProjectFrameRate() : 24.;
    SceneOps::SceneDiffTimes times;
    times.hasRange = true;
    times.firstTimeCode = SceneOps::frameToTimeCode(layerScene, firstFrame, fps);
    times.lastTimeCode = SceneOps::frameToTimeCode(layerScene, lastFrame, fps);

    const std::function<void()> hook = primHook();
    const std::function<bool()> abortedNow = [this, &hook]() {
        if (hook) {
            hook();
        }

        return aborted();
    };

    const PXR_NS::SdfLayerRefPtr delta = PXR_NS::SdfLayer::CreateAnonymous("natron-diff-write");
    SceneOps::SceneStageDiff diff;
    std::vector<std::string> deltaWarnings;
    {
        // Every payload: the file must hold the whole difference, whatever the viewers load.
        std::string borrowError;
        SceneQueryPool::Lease baseLease = SceneQueryPool::instance().borrow(baseScene, SceneLoadSet::everything(), &borrowError);
        SceneQueryPool::Lease layerLease = SceneQueryPool::instance().borrow(layerScene, SceneLoadSet::everything(), &borrowError);
        const PXR_NS::UsdStageRefPtr baseStage = baseLease.getStage();
        const PXR_NS::UsdStageRefPtr layerStage = layerLease.getStage();
        if (!baseStage || !layerStage) {
            return fail(borrowError.empty() ? tr("USD could not compose the Base and Layer scenes.") : QString::fromStdString(borrowError));
        }
        const QString outputKey = UsdExportLayout::comparisonPath(outputPath);
        if (filesReadBy(baseStage).contains(outputKey) || filesReadBy(layerStage).contains(outputKey)) {
            return fail(tr("%1 is read by the Base or Layer scene it would be overwritten with: write to another file.").arg(outputPath));
        }
        if (!delta) {
            return fail(tr("USD could not create the layer to write."));
        }
        if (!SceneOps::diffStages(baseStage, layerStage, times, abortedNow, &diff)) {
            if (aborted()) {
                return eStatusOK;
            }

            return fail(tr("The Base and Layer scenes could not be compared."));
        }
        if (!SceneOps::authorDelta(baseStage, layerStage, diff, times, delta, &deltaWarnings, abortedNow)) {
            if (aborted()) {
                return eStatusOK;
            }

            return fail(tr("The difference between the Base and Layer scenes could not be written."));
        }
    }
    // Layer's rate, so that the samples keep their times when the file is sublayered over Base.
    delta->SetTimeCodesPerSecond(layerScene.getMetadata().timeCodesPerSecond);
    delta->SetFramesPerSecond(fps);
    delta->SetStartTimeCode(times.firstTimeCode);
    delta->SetEndTimeCode(times.lastTimeCode);

    ExportSettings settings;
    settings.outputPath = outputInfo.filePath();
    KnobChoicePtr pathModeKnob = _pathMode.lock();
    KnobBoolPtr exportLiveTexturesKnob = _exportLiveTextures.lock();
    settings.pathMode = (pathModeKnob && (pathModeKnob->getValue() == (int)USDWrite::ePathModeAbsolute)) ? USDWrite::ePathModeAbsolute : USDWrite::ePathModeRelative;
    settings.exportLiveTextures = exportLiveTexturesKnob && exportLiveTexturesKnob->getValue();
    settings.firstFrame = firstFrame;
    settings.lastFrame = lastFrame;
    settings.view = view;
    settings.fps = fps;

    UsdExport::ExportReport report;
    if (!UsdExport::writeLayer(delta, SceneOps::getLiveTextures(layerScene), settings, &report)) {
        return fail(report.error);
    }

    QStringList warnings;
    if (diff.empty()) {
        warnings.push_back(tr("Base and Layer are the same: the file holds no prims."));
    }
    for (const std::string& warning : deltaWarnings) {
        warnings.push_back(QString::fromStdString(warning));
    }
    warnings.append(report.warnings);
    clearPersistentMessage(false);
    if (!warnings.isEmpty()) {
        setPersistentMessage(eMessageTypeWarning, warnings.join(QString::fromUtf8("\n")).toStdString());
    }
    ++_writeCount;

    return eStatusOK;
} // USDDiffWrite::writeFrameRange

NATRON_NAMESPACE_EXIT
