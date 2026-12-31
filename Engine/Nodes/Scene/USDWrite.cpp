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

#include "USDWrite.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <functional>
#include <string>
#include <vector>

#include <QDir>
#include <QFileInfo>
#include <QMetaObject>
#include <QString>
#include <QStringList>
#include <QThread>
#include <QTimer>
#include <QtConcurrentRun>

#include "Engine/AbortableRenderInfo.h"
#include "Engine/AppInstance.h"
#include "Engine/AppManager.h"
#include "Engine/ChoiceOption.h"
#include "Engine/KnobExportPreview.h"
#include "Engine/KnobFile.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Scene/BakeCommon.h"
#include "Engine/Nodes/Scene/SceneOps.h"
#include "Engine/Nodes/Scene/ScenePayloadImpl.h"
#include "Engine/Nodes/Scene/USDWriteExportPlan.h"
#include "Engine/Nodes/Scene/USDWriteFiles.h"
#include "Engine/Nodes/Scene/UsdIncludes.h"
#include "Engine/ParallelRenderArgs.h"
#include "Engine/Project.h"
#include "Engine/TLSHolder.h"
#include "Engine/ThreadPool.h"
#include "Engine/TimeLine.h"

NATRON_NAMESPACE_ENTER

namespace {
// Long enough to fold a slider drag into one check, short enough to read as immediate.
const int kExportCheckDelayMs = 150;
// How often the open settings panel reads the node's hash.
const int kPanelPollMs = 500;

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

/**
 * @brief Gives an evaluateScene() run outside a render the abort info its nodes poll between
 * steps, through the frame args and, on a pool thread, the thread itself.
 **/
class AbortableSceneEvaluation {
public:
    AbortableSceneEvaluation(const NodePtr& node,
                             double time,
                             ViewIdx view,
                             const AbortableRenderInfoPtr& abortInfo)
        : _thread(dynamic_cast<AbortableThread*>(QThread::currentThread()))
        , _args(time,
                view,
                true /*isRenderUserInteraction*/,
                false /*isSequential*/,
                abortInfo,
                node,
                0 /*textureIndex*/,
                node->getApp() ? node->getApp()->getTimeLine().get() : 0,
                NodePtr(),
                false /*isAnalysis*/,
                false /*draftMode*/,
                RenderStatsPtr())
    {
        if (_thread) {
            _thread->setAbortInfo(true /*isRenderUserInteraction*/, abortInfo, node->getEffectInstance());
        }
    }

    ~AbortableSceneEvaluation()
    {
        if (_thread) {
            _thread->clearAbortInfo();
        }
    }

private:
    AbortableThread* _thread;
    ParallelRenderArgsSetter _args;
};
} // anonymous namespace

USDWrite::USDWrite(NodePtr node)
    : NativeEffectBase(node)
    , _writeCount(0)
    , _checkGeneration(0)
    , _checkRequestPending(false)
    , _panelPollTimer(0)
    , _quitCount(0)
    , _checkRunning(false)
    , _checkRerun(false)
{
    if (node) {
        QObject::connect(node.get(), &Node::activated, this, [this]() {
            scheduleExportCheck();
        });
    }
}

USDWrite::~USDWrite()
{
    quitBackgroundWork(true);
}

void
USDWrite::onSettingsPanelOpened()
{
    scheduleExportCheck();
    if (!_panelPollTimer) {
        _panelPollTimer = new QTimer(this);
        _panelPollTimer->setInterval(kPanelPollMs);
        QObject::connect(_panelPollTimer, &QTimer::timeout, this, [this]() {
            NodePtr node = getNode();
            if (!node || !node->isActivated() || !node->isSettingsPanelVisible()) {
                _panelPollTimer->stop();

                return;
            }
            // A changed hash calls onNodeHashChanged(), which schedules the check.
            (void)node->getHashValue();
        });
    }
    _panelPollTimer->start();
}

AbortableRenderInfoPtr
USDWrite::startAbortableEvaluation(U64 quits)
{
    AbortableRenderInfoPtr abortInfo = AbortableRenderInfo::create(true, 0);
    std::lock_guard<std::mutex> l(_evaluationsMutex);
    // quitBackgroundWork() counts before it takes the lock, so a quit either sees this
    // evaluation or is counted here.
    if (_quitCount.load() != quits) {
        abortInfo->setAborted();
    }
    _evaluations.erase(std::remove_if(_evaluations.begin(), _evaluations.end(), [](const AbortableRenderInfoWPtr& evaluation) {
                           return evaluation.expired();
                       }),
                       _evaluations.end());
    _evaluations.push_back(abortInfo);

    return abortInfo;
}

const NodeSpec*
USDWrite::nodeSpec() const
{
    return staticNodeSpec<kNodeSpec>();
}

void
USDWrite::initializeKnobs()
{
    KnobPagePtr page = createKnob<KnobPage>(tr("Controls"));

    KnobOutputFilePtr filename = createKnob<KnobOutputFile>(tr("File"));
    filename->setName(kUSDWriteParamFile);
    filename->turnOffSequences();
    filename->setHintToolTip(tr("The USD file to write: .usda for text, .usdc for binary, .usd for binary under the name "
                                "every USD application opens. An existing file is overwritten."));
    page->addKnob(filename);
    _filename = filename;

    KnobChoicePtr exportMode = createKnob<KnobChoice>(tr("Export Mode"));
    exportMode->setName(kUSDWriteParamExportMode);
    exportMode->setHintToolTip(tr("What goes into the file."));
    {
        std::vector<ChoiceOption> options;
        options.push_back(ChoiceOption("layered", tr("Layered").toStdString(),
                                       tr("Flattens what the nodes of this project authored into the file, and keeps the USD "
                                          "files the scene reads (USDRead's) as sublayers, so they are referred to rather "
                                          "than copied. Each file keeps its strength: what was authored below one goes to "
                                          "a file of its own beside the written one (name_layer1.usda, ...), sublayered "
                                          "below it, and so does what a node places under one of its prims, as USDXformPrim "
                                          "does its inputs, which the written file references. Files of those names that the write does not produce, left by an earlier write, are "
                                          "removed. The layer regions a USDConfigureLayer names a Save Path for go to those files, "
                                          "which the file of the region around them sublayers in their place.")
                                           .toStdString()));
        options.push_back(ChoiceOption("flattenLayers", tr("Flatten Layers").toStdString(),
                                       tr("Flattens the whole layer stack, the files the scene reads included, into the file, "
                                          "with no sublayers and no files beside it, but keeps its references, payloads, "
                                          "variants and list edits as they are authored, where Flattened bakes them in. A "
                                          "reference to a file on disk stays a reference to it; the scenes nodes reference "
                                          "from other branches, as USDReference and USDXformPrim do, are copied into the "
                                          "file under /_references and referenced there. Save Paths are ignored. Sidecar "
                                          "files a layered write to the same name left beside it are removed, with a "
                                          "warning naming them, unless the scene reads them.")
                                           .toStdString()));
        options.push_back(ChoiceOption("flattened", tr("Flattened").toStdString(),
                                       tr("Bakes the whole composed scene, the files it reads included, into the file, which "
                                          "then stands on its own. Sidecar files a layered write to the same name left beside it "
                                          "(name_layer1.usda, ...) are removed, with a warning naming them, unless the scene reads them.")
                                           .toStdString()));
        exportMode->populateChoices(options);
    }
    exportMode->setDefaultValue(eExportModeLayered);
    exportMode->setAnimationEnabled(false);
    page->addKnob(exportMode);
    _exportMode = exportMode;

    KnobBoolPtr stripLayersAboveBreaks = createKnob<KnobBool>(tr("Strip Layers Above Breaks"));
    stripLayersAboveBreaks->setName(kUSDWriteParamStripLayersAboveBreaks);
    stripLayersAboveBreaks->setHintToolTip(tr("Leaves out of the file the context layers above a USDLayerBreak, and the files they "
                                              "read, in either export mode, so the file holds only the edits made after the break. "
                                              "Prims those edits change but only the context defines are written as overs. Off, "
                                              "the whole scene is written as if there were no break."));
    stripLayersAboveBreaks->setDefaultValue(true);
    stripLayersAboveBreaks->setAnimationEnabled(false);
    page->addKnob(stripLayersAboveBreaks);
    _stripLayersAboveBreaks = stripLayersAboveBreaks;

    KnobChoicePtr saveCollisions = createKnob<KnobChoice>(tr("Save Collisions"));
    saveCollisions->setName(kUSDWriteParamSaveCollisions);
    saveCollisions->setHintToolTip(tr("What a Layered write does when two layer regions name the same Save Path. A Save "
                                      "Path naming this node's File, or a file the scene reads, is an error either way."));
    {
        std::vector<ChoiceOption> options;
        options.push_back(ChoiceOption("error", tr("Error").toStdString(),
                                       tr("Writes nothing and fails, naming the two USDConfigureLayer nodes.").toStdString()));
        options.push_back(ChoiceOption("merge", tr("Merge Into One File").toStdString(),
                                       tr("Writes the regions into the one file, in their order in the layer stack, where "
                                          "the strongest of them sits. Where their metadata differs, the stronger region's "
                                          "wins.")
                                           .toStdString()));
        saveCollisions->populateChoices(options);
    }
    saveCollisions->setDefaultValue(eSaveCollisionsError);
    saveCollisions->setAnimationEnabled(false);
    page->addKnob(saveCollisions);
    _saveCollisions = saveCollisions;

    KnobChoicePtr pathMode = createKnob<KnobChoice>(tr("Asset Paths"));
    pathMode->setName(kUSDWriteParamPathMode);
    pathMode->setHintToolTip(tr("How the file refers to other files: the sublayers it reads in Layered mode, and the "
                                "textures and other assets of the scene."));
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
    pathMode->setDefaultValue(ePathModeRelative);
    pathMode->setAnimationEnabled(false);
    page->addKnob(pathMode);
    _pathMode = pathMode;

    KnobBoolPtr exportLiveTextures = createKnob<KnobBool>(tr("Export Live Textures"));
    exportLiveTextures->setName(kUSDWriteParamExportLiveTextures);
    exportLiveTextures->setHintToolTip(tr("Renders the images a USDPreviewSurface's image inputs feed the scene to OpenEXR files in "
                                          "<file name>_textures beside the file (scene.usda_textures for scene.usda), one per frame for an "
                                          "image that changes over time and one per UDIM tile, and points the materials at them. Off, the file names the images as only this "
                                          "Natron session can read them."));
    exportLiveTextures->setDefaultValue(true);
    exportLiveTextures->setAnimationEnabled(false);
    page->addKnob(exportLiveTextures);
    _exportLiveTextures = exportLiveTextures;

    KnobBoolPtr bakeToTexture = createKnob<KnobBool>(tr("Bake To Texture"));
    bakeToTexture->setName(kUSDWriteParamBakeToTexture);
    bakeToTexture->setHintToolTip(tr("How a USDProject3D projection onto a mesh with UVs of its own (primvars:st) is written for "
                                     "renderers other than Storm. On, the projection is baked, as it shows live, into UDIM "
                                     "OpenEXR files at Bake Texture Path, which the mesh reads through its own UVs, left as "
                                     "they are; faces behind the projecting camera take the projection's Outside colour. Off, "
                                     "the mesh's UVs are replaced by the projection's, which read the image directly and "
                                     "write no file. A mesh without UVs is given the projection's either way."));
    bakeToTexture->setDefaultValue(false);
    bakeToTexture->setAnimationEnabled(false);
    page->addKnob(bakeToTexture);
    _bakeToTexture = bakeToTexture;

    KnobOutputFilePtr bakeTexturePath = createKnob<KnobOutputFile>(tr("Bake Texture Path"));
    bakeTexturePath->setName(kUSDWriteParamBakeTexturePath);
    bakeTexturePath->setHintToolTip(tr("The OpenEXR files Bake To Texture writes, one per group of Bake Grouping and UDIM tile "
                                       "its UVs cover. A relative path is relative to File's folder. <UDIM> stands for the tile "
                                       "number, <file> for File, its extension included, and <group> for the group's mesh or "
                                       "material, its prim path with '/' and other characters a file name cannot hold made '_': "
                                       "for scene.usda and /World/Box, scene.usda_textures/World_Box/proj.1001.exr, so that "
                                       "scene.usda and scene.usdc beside it keep their textures apart, as live textures do. Groups whose paths "
                                       "give the same name add _2, _3 and so on in path order, and a path without <group> bakes "
                                       "more than one group into folders named so, inserted before the file name. When a "
                                       "projection changes over the frame range, a file is baked per frame: a frame token such as "
                                       "#### places its number, and without one it goes before .exr (proj.1001.0001.exr). The "
                                       "exported scene refers to the files as Asset Paths says. Missing folders are created and "
                                       "existing files are overwritten."));
    bakeTexturePath->setDefaultValue("<file>_textures/<group>/proj.<UDIM>.exr");
    bakeTexturePath->setAnimationEnabled(false);
    page->addKnob(bakeTexturePath);
    _bakeTexturePath = bakeTexturePath;

    KnobChoicePtr bakeGrouping = createKnob<KnobChoice>(tr("Bake Grouping"));
    bakeGrouping->setName(kUSDWriteParamBakeGrouping);
    bakeGrouping->setHintToolTip(tr("Which meshes Bake To Texture bakes into one UDIM texture set, named by <group> in Bake "
                                    "Texture Path."));
    {
        std::vector<ChoiceOption> options;
        options.push_back(ChoiceOption("perMesh", tr("Per Mesh").toStdString(),
                                       tr("Each mesh bakes its own set, so meshes laid out over the same tiles do not overwrite "
                                          "each other. <group> is the mesh's path, and meshes sharing a material are each given "
                                          "a material of their own, <material>_<mesh>_bakedTexture, reading their set.")
                                           .toStdString()));
        options.push_back(ChoiceOption("perMaterial", tr("Per Material").toStdString(),
                                       tr("The meshes bound to one material bake into one set, which the material reads. <group> "
                                          "is the material's path. Where meshes of a set overlap in UV, the later mesh in the "
                                          "scene wins.")
                                           .toStdString()));
        bakeGrouping->populateChoices(options);
    }
    bakeGrouping->setDefaultValue((int)eBakeGroupingPerMesh);
    bakeGrouping->setAnimationEnabled(false);
    page->addKnob(bakeGrouping);
    _bakeGrouping = bakeGrouping;

    KnobIntPtr bakeResolution = createKnob<KnobInt>(tr("Bake Resolution"));
    bakeResolution->setName(kUSDWriteParamBakeResolution);
    bakeResolution->setHintToolTip(tr("The width and height, in texels, of each UDIM tile Bake To Texture writes."));
    bakeResolution->setDefaultValue(1024);
    bakeResolution->setMinimum(1);
    bakeResolution->setDisplayMinimum(1);
    bakeResolution->setDisplayMaximum(8192);
    bakeResolution->setAnimationEnabled(false);
    page->addKnob(bakeResolution);
    _bakeResolution = bakeResolution;

    KnobChoicePtr frameRange = createKnob<KnobChoice>(tr("Frame Range"));
    frameRange->setName(kUSDWriteParamFrameRange);
    frameRange->setHintToolTip(tr("The frames whose time samples are written. Samples outside it are dropped, with samples "
                                  "added at its ends so the animation over it is unchanged."));
    {
        std::vector<ChoiceOption> options;
        options.push_back(ChoiceOption("project", tr("Project").toStdString(),
                                       tr("The project's frame range.").toStdString()));
        options.push_back(ChoiceOption("manual", tr("Manual").toStdString(),
                                       tr("First Frame to Last Frame.").toStdString()));
        frameRange->populateChoices(options);
    }
    frameRange->setDefaultValue(eFrameRangeProject);
    frameRange->setAnimationEnabled(false);
    page->addKnob(frameRange);
    _frameRange = frameRange;

    KnobIntPtr firstFrame = createKnob<KnobInt>(tr("First Frame"));
    firstFrame->setName(kUSDWriteParamFirstFrame);
    firstFrame->setHintToolTip(tr("The first frame to write, when the frame range is Manual."));
    firstFrame->setDefaultValue(0);
    firstFrame->setAnimationEnabled(false);
    firstFrame->disableSlider();
    firstFrame->setAddNewLine(false);
    page->addKnob(firstFrame);
    _firstFrame = firstFrame;

    KnobIntPtr lastFrame = createKnob<KnobInt>(tr("Last Frame"));
    lastFrame->setName(kUSDWriteParamLastFrame);
    lastFrame->setHintToolTip(tr("The last frame to write, when the frame range is Manual."));
    lastFrame->setDefaultValue(0);
    lastFrame->setAnimationEnabled(false);
    lastFrame->disableSlider();
    page->addKnob(lastFrame);
    _lastFrame = lastFrame;

    KnobPagePtr previewPage = createKnob<KnobPage>(tr("Preview"));
    KnobExportPreviewPtr preview = createKnob<KnobExportPreview>(tr("Preview"));
    preview->setName(kUSDWriteParamPreview);
    preview->setHintToolTip(tr("The prims the export writes, by file and by the nodes that author them, refreshed while "
                               "this page shows. Greyed prims are only in the layers the export leaves out; File(s) "
                               "filters the tree to one written file. Why the export would fail heads the tree."));
    preview->setJobFactory([this]() {
        return makeExportPreviewJob();
    });
    previewPage->addKnob(preview);
    _preview = preview;

    refreshFrameRangeKnobs();
    refreshBakeKnobs();
} // USDWrite::initializeKnobs

void
USDWrite::onKnobsLoaded()
{
    refreshFrameRangeKnobs();
    refreshBakeKnobs();
    scheduleExportCheck();
}

void
USDWrite::refreshBakeKnobs()
{
    KnobBoolPtr bakeToTexture = _bakeToTexture.lock();
    const bool baking = bakeToTexture && bakeToTexture->getValue();

    for (const KnobIPtr& knob : { KnobIPtr(_bakeTexturePath.lock()), KnobIPtr(_bakeGrouping.lock()), KnobIPtr(_bakeResolution.lock()) }) {
        if (knob) {
            knob->setAllDimensionsEnabled(baking);
        }
    }
}

void
USDWrite::refreshFrameRangeKnobs()
{
    KnobChoicePtr frameRange = _frameRange.lock();
    const bool manual = frameRange && (frameRange->getValue() == eFrameRangeManual);

    setSecretAndDisabled(_firstFrame.lock(), !manual);
    setSecretAndDisabled(_lastFrame.lock(), !manual);
}

bool
USDWrite::knobChanged(KnobI* k,
                      ValueChangedReasonEnum reason,
                      ViewSpec /*view*/,
                      double /*time*/,
                      bool /*originatedFromMainThread*/)
{
    if (reason == eValueChangedReasonTimeChanged) {
        return false;
    }
    KnobBoolPtr bakeToTexture = _bakeToTexture.lock();
    KnobChoicePtr frameRange = _frameRange.lock();
    const KnobIPtr planned[] = { _filename.lock(), _exportMode.lock(), _pathMode.lock(), _stripLayersAboveBreaks.lock(), _saveCollisions.lock(), frameRange, _firstFrame.lock(), _lastFrame.lock(),
                                 bakeToTexture, _bakeTexturePath.lock(), _bakeGrouping.lock(), _bakeResolution.lock() };
    const bool readByPlan = std::any_of(std::begin(planned), std::end(planned), [k](const KnobIPtr& knob) {
        return knob && (knob.get() == k);
    });
    if (readByPlan) {
        scheduleExportCheck();
    }
    if (bakeToTexture && (k == bakeToTexture.get())) {
        refreshBakeKnobs();

        return true;
    }
    if (!frameRange || (k != frameRange.get())) {
        return readByPlan;
    }
    KnobIntPtr firstFrame = _firstFrame.lock();
    KnobIntPtr lastFrame = _lastFrame.lock();
    // Switching to Manual starts from the project's range rather than from 0 to 0.
    if ((frameRange->getValue() == eFrameRangeManual) && firstFrame && lastFrame && (firstFrame->getValue() == 0) && (lastFrame->getValue() == 0)) {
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
USDWrite::getFrameRange(double* first,
                        double* last)
{
    KnobChoicePtr frameRange = _frameRange.lock();
    KnobIntPtr firstFrame = _firstFrame.lock();
    KnobIntPtr lastFrame = _lastFrame.lock();

    if (frameRange && (frameRange->getValue() == eFrameRangeManual) && firstFrame && lastFrame) {
        *first = firstFrame->getValue();
        *last = lastFrame->getValue();
    } else {
        getApp()->getFrameRange(first, last);
    }
}

bool
USDWrite::dependsOnProjectFrameRange() const
{
    KnobChoicePtr frameRange = _frameRange.lock();

    return !frameRange || (frameRange->getValue() != eFrameRangeManual);
}

StatusEnum
USDWrite::renderScene(const SceneRenderActionArgs& args,
                      ScenePayload* outputScene,
                      std::string* /*errorMessage*/)
{
    *outputScene = args.getInputScene(0);

    return eStatusOK;
}

void
USDWrite::onInputChanged(int inputNo)
{
    NativeEffectBase::onInputChanged(inputNo);
    scheduleExportCheck();
}

void
USDWrite::onNodeHashChanged(U64 hash)
{
    NativeEffectBase::onNodeHashChanged(hash);
    scheduleExportCheck();
}

void
USDWrite::quitBackgroundWork(bool blocking)
{
    ++_checkGeneration;
    ++_quitCount;
    {
        std::lock_guard<std::mutex> l(_evaluationsMutex);
        for (const AbortableRenderInfoWPtr& evaluation : _evaluations) {
            const AbortableRenderInfoPtr abortInfo = evaluation.lock();
            if (abortInfo) {
                abortInfo->setAborted();
            }
        }
        _evaluations.clear();
    }
    KnobExportPreviewPtr preview = _preview.lock();
    if (preview) {
        preview->quitPreviews(blocking);
    }
    if (blocking) {
        _checkFuture.waitForFinished();
    }
}

QString
USDWrite::getExportSettings(int firstFrame,
                            int lastFrame,
                            ViewIdx view,
                            ExportSettings* settings) const
{
    KnobOutputFilePtr filename = _filename.lock();
    const QString pattern = filename ? filename->generateFileNameAtTime(firstFrame, view) : QString();
    if (pattern.isEmpty()) {
        return tr("No file to write: set File.");
    }
    const QFileInfo outputInfo(QDir::current().absoluteFilePath(pattern));
    const QString outputPath = QDir::cleanPath(outputInfo.absoluteFilePath());
    const QString extension = outputInfo.suffix().toLower();
    if ((extension != QString::fromUtf8("usd")) && (extension != QString::fromUtf8("usda")) && (extension != QString::fromUtf8("usdc"))) {
        return tr("%1 is not a USD file name: it must end in .usd, .usda or .usdc.").arg(outputPath);
    }

    KnobChoicePtr exportModeKnob = _exportMode.lock();
    KnobChoicePtr pathModeKnob = _pathMode.lock();
    KnobChoicePtr saveCollisionsKnob = _saveCollisions.lock();
    KnobBoolPtr stripLayersAboveBreaksKnob = _stripLayersAboveBreaks.lock();
    KnobBoolPtr exportLiveTexturesKnob = _exportLiveTextures.lock();
    const int exportModeValue = exportModeKnob ? exportModeKnob->getValue() : (int)eExportModeLayered;
    settings->exportMode = eExportModeLayered;
    if (exportModeValue == (int)eExportModeFlattened) {
        settings->exportMode = eExportModeFlattened;
    } else if (exportModeValue == (int)eExportModeFlattenLayers) {
        settings->exportMode = eExportModeFlattenLayers;
    }
    AppInstancePtr app = getApp();
    settings->outputPath = outputInfo.filePath();
    settings->pathMode = (pathModeKnob && (pathModeKnob->getValue() == (int)ePathModeAbsolute)) ? ePathModeAbsolute : ePathModeRelative;
    settings->stripLayerBreaks = stripLayersAboveBreaksKnob && stripLayersAboveBreaksKnob->getValue();
    settings->exportLiveTextures = exportLiveTexturesKnob && exportLiveTexturesKnob->getValue();
    settings->saveCollisions = (saveCollisionsKnob && (saveCollisionsKnob->getValue() == (int)eSaveCollisionsMerge)) ? eSaveCollisionsMerge : eSaveCollisionsError;
    settings->firstFrame = firstFrame;
    settings->lastFrame = lastFrame;
    settings->view = view;
    settings->fps = (app && app->getProject()) ? app->getProject()->getProjectFrameRate() : 24.;
    if (app && app->getProject()) {
        settings->views = app->getProject()->getProjectViewNames();
        app->getProject()->getEnvironmentVariables(settings->env);
    }

    KnobBoolPtr bakeToTextureKnob = _bakeToTexture.lock();
    KnobOutputFilePtr bakeTexturePathKnob = _bakeTexturePath.lock();
    KnobIntPtr bakeResolutionKnob = _bakeResolution.lock();
    KnobChoicePtr bakeGroupingKnob = _bakeGrouping.lock();
    TextureBakeSettings& textureBake = settings->textureBake;
    textureBake = TextureBakeSettings();
    textureBake.enabled = bakeToTextureKnob && bakeToTextureKnob->getValue();
    textureBake.perMaterial = bakeGroupingKnob && (bakeGroupingKnob->getValue() == (int)eBakeGroupingPerMaterial);
    textureBake.resolution = bakeResolutionKnob ? bakeResolutionKnob->getValue() : 1024;
    if (textureBake.enabled) {
        const QString outputDir = outputInfo.absolutePath();
        const auto bakePathAt = [&](int frame) {
            QString path = bakeTexturePathKnob ? bakeTexturePathKnob->generateFileNameAtTime(frame, view) : QString();
            path.replace(QString::fromUtf8("<file>"), outputPath);

            return path.isEmpty() ? QString() : QDir::cleanPath(QDir(outputDir).absoluteFilePath(path));
        };
        const QString bakePath = bakePathAt(firstFrame);
        if (bakePath.isEmpty()) {
            return tr("No file to bake the projections into: set Bake Texture Path, or turn off Bake To Texture.");
        }
        if (!bakePath.contains(QString::fromUtf8("<UDIM>"))) {
            return tr("%1 holds no <UDIM> token, which stands for the tile number, as in <file>_textures/<group>/proj.<UDIM>.exr.").arg(bakePath);
        }
        if (QFileInfo(bakePath).suffix().toLower() != QString::fromUtf8("exr")) {
            return tr("%1 is not an OpenEXR file name: it must end in .exr.").arg(bakePath);
        }
        if (textureBake.resolution <= 0) {
            return tr("Bake Resolution must be at least 1.");
        }
        const bool framed = (bakePathAt(firstFrame + 1) != bakePath);
        textureBake.path = bakePath.toStdString();
        for (int frame = firstFrame; frame <= lastFrame; ++frame) {
            QString path = bakePathAt(frame);
            if (!framed) {
                path.chop(4);
                path += QString::fromUtf8(".%1.exr").arg(frame, 4, 10, QLatin1Char('0'));
            }
            textureBake.framePaths.push_back(path.toStdString());
        }
    }

    return QString();
} // USDWrite::getExportSettings

bool
USDWrite::getPlannedExportSettings(ExportSettings* settings,
                                   QString* error)
{
    KnobOutputFilePtr filename = _filename.lock();
    if (!filename || filename->getValue().empty()) {
        return false;
    }
    double first = 1.;
    double last = 1.;
    getFrameRange(&first, &last);
    const int firstFrame = (int)std::floor(first);
    const int lastFrame = std::max(firstFrame, (int)std::floor(last));
    *error = getExportSettings(firstFrame, lastFrame, ViewIdx(0), settings);

    return true;
}

KnobExportPreview::Job
USDWrite::makeExportPreviewJob()
{
    std::shared_ptr<ExportPreviewResult> early = std::make_shared<ExportPreviewResult>();
    NodePtr node = getNode();
    ExportSettings settings;
    QString settingsError;
    if (!node || !node->isActivated()) {
        early->message = tr("The node is not in the graph.");
    } else if (!getPlannedExportSettings(&settings, &settingsError)) {
        early->message = tr("Set File to preview the export.");
    } else if (!settingsError.isEmpty()) {
        early->message = settingsError;
    }
    if (!early->message.isEmpty()) {
        return [early](const std::atomic<bool>&) {
            return ExportPreviewResultPtr(early);
        };
    }

    const U64 quits = _quitCount.load();
    // quitBackgroundWork() waits for the job, so the node outlives it.
    return [this, settings, quits](const std::atomic<bool>& cancel) {
        std::shared_ptr<ExportPreviewResult> result = std::make_shared<ExportPreviewResult>();
        // A quit waiting on a job that had not started runs it on the waiting thread, whose
        // thread-local state is not the job's to clean.
        if (cancel.load()) {
            result->preview.cancelled = true;

            return ExportPreviewResultPtr(result);
        }
        {
            const AbortableSceneEvaluation abortable(getNode(), settings.firstFrame, settings.view, startAbortableEvaluation(quits));
            ScenePayload scene;
            std::string sceneError;
            const RenderRoIRetCode evaluated = evaluateScene(EvaluateSceneArgs(settings.firstFrame, settings.view), &scene, &sceneError);
            if (cancel.load() || (evaluated == eRenderRoIRetCodeAborted)) {
                result->preview.cancelled = true;
            } else if (evaluated != eRenderRoIRetCodeOk) {
                result->message = sceneError.empty() ? tr("The input scene could not be evaluated.") : QString::fromStdString(sceneError);
            } else {
                const ExportPlan plan = planExport(scene, settings);
                for (const ExportPlanFile& file : plan.files) {
                    result->files.push_back(file.path);
                }
                result->errors = plan.errors;
                result->preview = describeExport(scene, plan, &cancel);
            }
        }
        appPTR->getAppTLS()->cleanupTLSForThread();

        return ExportPreviewResultPtr(result);
    };
} // USDWrite::makeExportPreviewJob

void
USDWrite::scheduleExportCheck()
{
    if (_checkRequestPending.exchange(true)) {
        return;
    }
    // The hooks that call this fire from any thread, some mid-recompute of a hash.
    QMetaObject::invokeMethod(this, [this]() {
        _checkRequestPending = false;
        const U64 generation = ++_checkGeneration;
        // A drag or a burst of upstream edits asks many times: only the last request plans.
        QTimer::singleShot(kExportCheckDelayMs, this, [this, generation]() {
            if (generation == _checkGeneration.load()) {
                launchExportCheck();
                KnobExportPreviewPtr preview = _preview.lock();
                if (preview) {
                    preview->notifyStale();
                }
            }
        }); }, Qt::QueuedConnection);
}

void
USDWrite::launchExportCheck()
{
    if (_checkRunning) {
        _checkRerun = true;

        return;
    }
    NodePtr node = getNode();
    if (!node || !node->isActivated()) {
        return;
    }
    ExportSettings settings;
    QString settingsError;
    // A File not set yet is no error until a render asks for one.
    if (!getPlannedExportSettings(&settings, &settingsError)) {
        applyExportCheck(_checkGeneration.load(), QStringList());

        return;
    }
    if (!settingsError.isEmpty()) {
        applyExportCheck(_checkGeneration.load(), QStringList(settingsError));

        return;
    }
    const U64 generation = _checkGeneration.load();
    const U64 quits = _quitCount.load();
    _checkRunning = true;
    _checkFuture = QtConcurrent::run([this, generation, quits, settings]() {
        runExportCheck(generation, quits, settings);
    });
}

bool
USDWrite::isExportCheckSuperseded(U64 generation) const
{
    return generation != _checkGeneration.load();
}

void
USDWrite::runExportCheck(U64 generation,
                         U64 quits,
                         const ExportSettings& settings)
{
    QStringList errors;
    bool aborted = false;
    // A quit waiting on a check that had not started runs it on the waiting thread, whose
    // thread-local state is not the check's to clean.
    if (!isExportCheckSuperseded(generation)) {
        {
            const AbortableSceneEvaluation abortable(getNode(), settings.firstFrame, settings.view, startAbortableEvaluation(quits));
            ScenePayload scene;
            std::string sceneError;
            const RenderRoIRetCode evaluated = evaluateScene(EvaluateSceneArgs(settings.firstFrame, settings.view), &scene, &sceneError);
            aborted = (evaluated == eRenderRoIRetCodeAborted);
            // An input that fails to evaluate shows its own error; the plan has nothing to add.
            if ((evaluated == eRenderRoIRetCodeOk) && !isExportCheckSuperseded(generation)) {
                const ExportPlan plan = planExport(scene, settings);
                for (const ExportPlanError& error : plan.errors) {
                    errors.push_back(error.message);
                }
            }
        }
        appPTR->getAppTLS()->cleanupTLSForThread();
    }
    QMetaObject::invokeMethod(this, [this, generation, errors, aborted]() {
        _checkRunning = false;
        if (_checkRerun) {
            _checkRerun = false;
            launchExportCheck();

            return;
        }
        // An aborted check knows nothing new, so the errors shown stay.
        if (!aborted) {
            applyExportCheck(generation, errors);
        } }, Qt::QueuedConnection);
}

void
USDWrite::applyExportCheck(U64 generation,
                           const QStringList& errors)
{
    NodePtr node = getNode();
    if (isExportCheckSuperseded(generation) || !node || !node->isActivated()) {
        return;
    }
    QString shown;
    int type = 0;
    if (node->hasPersistentMessage()) {
        node->getPersistentMessage(&shown, &type, false);
    }
    const QString message = errors.join(QString::fromUtf8("\n"));
    if (!errors.isEmpty()) {
        _checkErrors = errors;
        if ((type != (int)eMessageTypeError) || (shown != message)) {
            setPersistentMessage(eMessageTypeError, message.toStdString());
        }

        return;
    }
    // A render that failed on the same errors posted only the first, and any other message, a
    // write's warning or another failure, is not the check's to clear.
    const bool ours = (type == (int)eMessageTypeError) && !_checkErrors.isEmpty() && ((shown == _checkErrors.join(QString::fromUtf8("\n"))) || _checkErrors.contains(shown));
    _checkErrors.clear();
    if (ours) {
        clearPersistentMessage(false);
    }
} // USDWrite::applyExportCheck

StatusEnum
USDWrite::writeFrameRange(int firstFrame,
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

    ExportSettings settings;
    const QString settingsError = getExportSettings(firstFrame, lastFrame, view, &settings);
    if (!settingsError.isEmpty()) {
        return fail(settingsError);
    }
    const QString outputDir = QFileInfo(settings.outputPath).absolutePath();
    if (!QDir().mkpath(outputDir)) {
        return fail(tr("Cannot create the directory %1.").arg(outputDir));
    }

    ScenePayload scene;
    std::string sceneError;
    if (evaluateScene(EvaluateSceneArgs(firstFrame, view), &scene, &sceneError) != eRenderRoIRetCodeOk) {
        if (aborted()) {
            return eStatusFailed;
        }

        return fail(sceneError.empty() ? tr("The input scene could not be evaluated.") : QString::fromStdString(sceneError));
    }

    bool userInteraction = false;
    AbortableRenderInfoPtr abortInfo;
    EffectInstancePtr treeRoot;
    ignore_result(getAbortState(&userInteraction, &abortInfo, &treeRoot));
    const std::function<bool()> abortPoll = BakeCommon::makeAbortPoll(this, abortInfo);
    UsdExport::ExportReport report;
    // The scene holds each geometry layer at the first frame only; the samples hold the range.
    if (!UsdExport::sampleSessionLayers(scene, &settings, &report, abortPoll) || !UsdExport::writeScene(scene, settings, &report, abortPoll)) {
        return report.aborted ? eStatusFailed : fail(report.error);
    }

    clearPersistentMessage(false);
    if (!report.warnings.isEmpty()) {
        setPersistentMessage(eMessageTypeWarning, report.warnings.join(QString::fromUtf8("\n")).toStdString());
    }
    ++_writeCount;

    return eStatusOK;
} // USDWrite::writeFrameRange

NATRON_NAMESPACE_EXIT
