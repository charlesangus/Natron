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

#include "LensDistortion.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <fstream>
#include <limits>
#include <memory>
#include <sstream>
#include <utility>
#include <vector>

#include <QMetaObject>

#include "Engine/AppInstance.h"
#include "Engine/AppManager.h"
#include "Engine/ChoiceOption.h"
#include "Engine/Image.h"
#include "Engine/KnobFile.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/NodeMetadata.h"
#include "Engine/Nodes/Image/PassExecutor.h"
#include "Engine/Nodes/Image/PixelKernel.h"
#include "Engine/Nodes/Image/StagePlan.h"
#include "Engine/Nodes/KnobReader.h"
#include "Engine/Nodes/Transform/LensModelParams.h"
#include "Engine/Nodes/Transform/LensModels3DE.h"
#include "Engine/Nodes/Transform/LensModelsGpu.h"
#include "Engine/Nodes/Transform/WarpGpu.h"
#include "Engine/TimeLine.h"

#ifdef NATRON_HAVE_GPU
#include "Engine/Gpu/GpuRecord.h"
#endif

NATRON_NAMESPACE_ENTER

using namespace LensModelParams;

namespace {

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
inputRegion(const EffectInstancePtr& input,
            double time,
            ViewIdx view,
            const RenderScale& scale,
            RectD* rod)
{
    if (!input) {
        return false;
    }
    const RenderScale inputScale = input->supportsRenderScale() ? scale : RenderScale::identity;
    bool isProjectFormat = false;

    return input->getRegionOfDefinition_public(input->getRenderHash(), time, inputScale, view, rod, &isProjectFormat) != eStatusFailed;
}

ExtentPolicy
lensDistortionExtentPolicy()
{
    ExtentPolicy policy;

    policy.defaultExtent = ExtentKnobs::eExtentDefault;
    policy.reformatToggle = false;
    policy.overlayFollowsExtent = true;
    policy.recenterOnSource = true;
    policy.frameRange = false;

    return policy;
}

// Points along the edges of rect, 11 per edge, mapped by model in direction; the bounding box of
// those the model maps. False when it maps none. complete is false when some point has no image:
// a solved direction fails where the Source is pushed past any finite bound, so the box of the
// remaining points falls short of where the Source lands.
bool
mappedBoundingBox(const LensModels::Model& model,
                  LensModels::Direction direction,
                  const RectD& rect,
                  RectD* box,
                  bool* complete)
{
    const int steps = 10;
    bool any = false;
    *complete = true;
    const auto add = [&](double x, double y) {
        LensModels::Sample s;
        if (!model.map(direction, x, y, &s) || !std::isfinite(s.x) || !std::isfinite(s.y)) {
            *complete = false;

            return;
        }
        if (!any) {
            *box = RectD(s.x, s.y, s.x, s.y);
            any = true;
        } else {
            box->x1 = std::min(box->x1, s.x);
            box->y1 = std::min(box->y1, s.y);
            box->x2 = std::max(box->x2, s.x);
            box->y2 = std::max(box->y2, s.y);
        }
    };
    for (int i = 0; i <= steps; ++i) {
        const double x = rect.x1 + (rect.x2 - rect.x1) * i / steps;
        add(x, rect.y1);
        add(x, rect.y2);
    }
    for (int i = 1; i < steps; ++i) {
        const double y = rect.y1 + (rect.y2 - rect.y1) * i / steps;
        add(rect.x1, y);
        add(rect.x2, y);
    }

    return any;
}
} // namespace

LensDistortion::LensDistortion(NodePtr node)
    : StagedImageEffect(node)
    , _extentKnobs(this, lensDistortionExtentPolicy())
    , _sceneRefreshPending(false)
{
    _sceneRefresh.setRerun([this]() { return refreshScene(); });
}

LensDistortion::~LensDistortion()
{
}

const NodeSpec*
LensDistortion::nodeSpec() const
{
    return staticNodeSpec<kLensDistortionNodeSpec>();
}

const ImagePipelineSpec&
LensDistortion::imagePipelineSpec() const
{
    return staticImagePipelineSpec<kLensDistortionPipeline, kLensDistortionNodeSpec>();
}

std::string
LensDistortion::getInputHint(int inputNb) const
{
    switch (inputNb) {
    case kLensDistortionInputSource:
        return tr("The image to distort or undistort. Its format is the default reference format.").toStdString();
    case kLensDistortionInputMask:
        return tr("The mask limiting where the distortion applies.").toStdString();
    case kLensDistortionInputScene:
        return tr("The scene whose camera lens gives the model when Model Source is Scene.").toStdString();
    default:
        break;
    }

    return std::string();
}

void
LensDistortion::initializeKnobs()
{
    KnobPagePtr page = createControlsPage();

    _extentKnobs.createKnobs(page);

    KnobDoublePtr overscan = createKnob<KnobDouble>(tr("Overscan"));
    overscan->setName(kLensDistortionParamOverscan);
    overscan->setHintToolTip(tr("How much larger than the reference format the output format is, in percent of its width and "
                                "height, split evenly between opposite sides. The lens model stays defined over the reference "
                                "format; the overscan holds what distortion moves outside of it."));
    overscan->setDefaultValue(0.);
    overscan->setMinimum(0.);
    overscan->setDisplayMinimum(0.);
    overscan->setDisplayMaximum(50.);
    overscan->setAnimationEnabled(false);
    overscan->setIsMetadataSlave(true);
    page->addKnob(overscan);
    _overscan = overscan;

    KnobChoicePtr modelSource = createKnob<KnobChoice>(tr("Model Source"));
    modelSource->setName(kLensDistortionParamModelSource);
    modelSource->setHintToolTip(tr("Where the model and its parameters come from."));
    {
        std::vector<ChoiceOption> options;
        options.push_back(ChoiceOption(kLensDistortionModelSourceKnobs, "Knobs", tr("The Model knob and the parameters below.").toStdString()));
        options.push_back(ChoiceOption(kLensDistortionModelSourceScene, "Scene", tr("The lens Lens picks on the camera Camera Path names in the Scene input, read at each frame over the reference format. The model knobs then show its values and cannot be edited.").toStdString()));
        modelSource->populateChoices(options);
    }
    modelSource->setDefaultValue(0);
    modelSource->setAnimationEnabled(false);
    page->addKnob(modelSource);
    _modelSource = modelSource;

    _camera.create(this, page, kLensDistortionParamCamera, kLensDistortionParamCameraPath,
                   tr("The cameras of the Scene input: picking one sets Camera Path to it."),
                   tr("The path of the camera whose lens gives the model when Model Source is Scene. Empty, the "
                      "first camera of the Scene input is used."));

    KnobChoicePtr lens = createKnob<KnobChoice>(tr("Lens"));
    lens->setName(kLensDistortionParamLens);
    lens->setHintToolTip(tr("The lens of the camera that gives the model when Model Source is Scene. Default is the "
                            "camera's first lens; None distorts nothing and passes the Source through."));
    lens->setMatchesExactID(true);
    lens->setAnimationEnabled(false);
    {
        std::vector<ChoiceOption> options;
        options.push_back(ChoiceOption(SceneLensSource::defaultLensId(), "Default", ""));
        options.push_back(ChoiceOption(SceneLensSource::noneLensId(), "None", ""));
        lens->populateChoices(options);
    }
    lens->setDefaultValue(0);
    page->addKnob(lens);
    _lens = lens;

    KnobChoicePtr model = createKnob<KnobChoice>(tr("Model"));
    model->setName(kLensDistortionParamModel);
    model->setHintToolTip(tr("Choice of the distortion model, i.e. the function that goes from distorted to undistorted image "
                             "coordinates."));
    {
        std::vector<ChoiceOption> options;
        for (const LensModelParams::ModelOption& option : LensModelParams::modelOptions()) {
            options.push_back(ChoiceOption(option.id, option.label, tr(option.hint).toStdString()));
        }
        model->populateChoices(options);
    }
    model->setDefaultValue((int)LensModels::eModelNuke);
    model->setAnimationEnabled(false);
    page->addKnob(model);
    _model = model;

    KnobChoicePtr direction = createKnob<KnobChoice>(tr("Direction"));
    direction->setName(kLensDistortionParamDirection);
    direction->setHintToolTip(tr("Should the output correspond to applying or to removing distortion."));
    {
        std::vector<ChoiceOption> options;
        options.push_back(ChoiceOption(kLensDistortionDirectionDistort, "Distort", tr("The output corresponds to applying distortion.").toStdString()));
        options.push_back(ChoiceOption(kLensDistortionDirectionUndistort, "Undistort", tr("The output corresponds to removing distortion.").toStdString()));
        direction->populateChoices(options);
    }
    direction->setDefaultValue((int)LensModels::eDirectionDistort);
    direction->setAnimationEnabled(false);
    page->addKnob(direction);
    _direction = direction;

    KnobChoicePtr outputMode = createKnob<KnobChoice>(tr("Output Mode"));
    outputMode->setName(kLensDistortionParamOutputMode);
    outputMode->setHintToolTip(tr("Choice of the output, which may be either a distorted/undistorted image, or a "
                                  "distortion/undistortion STMap."));
    {
        std::vector<ChoiceOption> options;
        options.push_back(ChoiceOption(kLensDistortionOutputImage, "Image", tr("The output is the distorted/undistorted Source.").toStdString()));
        options.push_back(ChoiceOption(kLensDistortionOutputSTMap, "STMap", tr("The output is a distortion/undistortion STMap: red and green hold the normalized position in the Source format each pixel reads, alpha is 1 where the model has a solution inside the Source format and 0 elsewhere, so that STMap, with UV Alpha checked, gives black there as the Image output does. It is recommended to insert a FrameHold node at the Source input so that the STMap is computed only once if the parameters are not animated.").toStdString()));
        outputMode->populateChoices(options);
    }
    outputMode->setDefaultValue(0);
    outputMode->setAnimationEnabled(false);
    outputMode->setIsMetadataSlave(true);
    page->addKnob(outputMode);
    _outputMode = outputMode;

    for (const LensModelParams::ParamDef& def : LensModelParams::paramDefs()) {
        if (def.param == eParamPFC3) {
            KnobFilePtr pfFile = createKnob<KnobFile>(tr("File"));
            pfFile->setName(kLensDistortionParamPFFile);
            pfFile->setHintToolTip(tr("The location of the PFBarrel .pfb file to use. Choosing a file sets C3, C5, Center and "
                                      "Squeeze from it, keyframed when the file holds more than one key."));
            pfFile->setAnimationEnabled(false);
            page->addKnob(pfFile);
            _pfFile = pfFile;
        }
        KnobDoublePtr knob = createKnob<KnobDouble>(tr(def.label), def.dimensions);
        knob->setName(def.name);
        knob->setHintToolTip(tr(def.hint));
        for (int d = 0; d < def.dimensions; ++d) {
            knob->setDefaultValue(def.defaultValue[d], d);
            knob->setDisplayMinimum(def.displayMin, d);
            knob->setDisplayMaximum(def.displayMax, d);
        }
        if (def.param == eParamPFSqueeze) {
            knob->setMinimum(0.);
        }
        page->addKnob(knob);
        _params[def.param] = knob;
    }

    KnobChoicePtr filter = createKnob<KnobChoice>(tr(kResamplerParamFilterTypeLabel));
    filter->setName(kResamplerParamFilterType);
    filter->setHintToolTip(tr(kResamplerParamFilterTypeHint));
    {
        const std::vector<Resampler::ChoiceOption>& filters = Resampler::filterOptions();
        std::vector<ChoiceOption> options;
        for (std::size_t i = 0; i < filters.size(); ++i) {
            options.push_back(ChoiceOption(filters[i].id, filters[i].label, filters[i].hint));
        }
        filter->populateChoices(options);
    }
    filter->setDefaultValue((int)Resampler::eFilterCubic);
    filter->setAddNewLine(false);
    filter->setSpacingBetweenItems(1);
    page->addKnob(filter);
    _filter = filter;

    KnobBoolPtr clamp = createKnob<KnobBool>(tr(kResamplerParamFilterClampLabel));
    clamp->setName(kResamplerParamFilterClamp);
    clamp->setHintToolTip(tr(kResamplerParamFilterClampHint));
    clamp->setDefaultValue(false);
    clamp->setAddNewLine(false);
    clamp->setSpacingBetweenItems(1);
    page->addKnob(clamp);
    _clamp = clamp;

    _filterKnobs.create(this, page, filter, clamp);

    KnobBoolPtr cropToFormat = createKnob<KnobBool>(tr("Crop To Format"));
    cropToFormat->setName(kLensDistortionParamCropToFormat);
    cropToFormat->setHintToolTip(tr("If the source is inside its format and the distortion extends it outside of the output "
                                    "format, crop it there to avoid unnecessary calculations. To avoid unwanted crops, only the "
                                    "borders that were inside of the format in the Source are cropped."));
    cropToFormat->setDefaultValue(true);
    cropToFormat->setAddNewLine(false);
    cropToFormat->setSpacingBetweenItems(1);
    page->addKnob(cropToFormat);
    _cropToFormat = cropToFormat;

    KnobBoolPtr useRoD = createKnob<KnobBool>(tr("Use Source ROD"));
    useRoD->setName(kLensDistortionParamUseRoD);
    useRoD->setHintToolTip(tr("Use the region of definition of the Source as the Source format: the default reference format, "
                              "and the box STMap output normalizes against."));
    useRoD->setDefaultValue(false);
    useRoD->setAnimationEnabled(false);
    useRoD->setIsMetadataSlave(true);
    page->addKnob(useRoD);
    _useRoD = useRoD;

    addStageKnobs(page);
    _extentKnobs.finishKnobs();
    updateModelVisibility();
    _filterKnobs.updateVisibility(getApp()->getTimeLine()->currentFrame(), ViewIdx(0));
} // LensDistortion::initializeKnobs

void
LensDistortion::updateModelVisibility()
{
    KnobChoicePtr model = _model.lock();
    const int type = model ? model->getValue() : 0;
    const unsigned bit = 1u << (unsigned)std::max(0, type);
    const bool fromScene = modelFromScene(getCurrentTime(), ViewIdx(0));

    for (int i = 0; i < eParamCount; ++i) {
        const KnobDoublePtr knob = _params[i].lock();
        setSecretAndDisabled(knob, !(LensModelParams::paramModels(i) & bit));
        if (knob && fromScene) {
            knob->setAllDimensionsEnabled(false);
        }
    }
    const KnobFilePtr pfFile = _pfFile.lock();
    setSecretAndDisabled(pfFile, !(LensModelParams::kPFBarrel & bit));
    if (pfFile && fromScene) {
        pfFile->setAllDimensionsEnabled(false);
    }
    if (model) {
        model->setAllDimensionsEnabled(!fromScene);
    }
}

void
LensDistortion::onKnobsLoaded()
{
    _extentKnobs.updateVisibility();
    updateModelVisibility();
    _filterKnobs.updateVisibility(getApp()->getTimeLine()->currentFrame(), ViewIdx(0));
    scheduleSceneRefresh();
}

void
LensDistortion::onInputChanged(int inputNo)
{
    StagedImageEffect::onInputChanged(inputNo);
    if (inputNo == kLensDistortionInputScene) {
        scheduleSceneRefresh();
    }
}

void
LensDistortion::onNodeHashChanged(U64 hash)
{
    StagedImageEffect::onNodeHashChanged(hash);
    scheduleSceneRefresh();
}

void
LensDistortion::quitBackgroundWork(bool blocking)
{
    _sceneRefresh.quit(blocking);
}

void
LensDistortion::refreshExtraStateAfterTimeChanged(bool isPlayback,
                                                  double time)
{
    StagedImageEffect::refreshExtraStateAfterTimeChanged(isPlayback, time);
    // Writing knobs during playback would only slow it down; the knobs catch up when it stops.
    if (!isPlayback && modelFromScene(time, ViewIdx(0)) && getInput(kLensDistortionInputScene)) {
        scheduleSceneRefresh();
    }
}

void
LensDistortion::scheduleSceneRefresh()
{
    if (_sceneRefreshPending.exchange(true)) {
        return;
    }
    // The hooks that call this fire mid-recompute of a hash, before the upstream scene settled.
    QMetaObject::invokeMethod(this, [this]() {
        _sceneRefreshPending = false;
        refreshScene(); }, Qt::QueuedConnection);
}

std::shared_ptr<SceneMenuJob>
LensDistortion::refreshScene()
{
    bool noViewer = false;
    const SceneEvaluationContext viewerContext = _sceneRefresh.getContext(this, &noViewer);
    const EffectInstancePtr input = getInput(kLensDistortionInputScene);
    const double time = getCurrentTime();
    const std::string cameraPath = _camera.getPath();
    SceneEvaluationContext context = viewerContext;
    if (input) {
        context = SceneLensSource::menuContext(viewerContext, cameraPath);
        if (!context.hasSameLoadSet(viewerContext)) {
            context.id = _sceneRefresh.getMappedContextId();
        }
        context.reach = std::make_shared<SceneLoadReach>();
    }
    Geometry geometry;
    getGeometry(time, ViewIdx(0), false, &geometry);
    const LensModels::Frame frame = { geometry.reference.x1, geometry.reference.y1, geometry.reference.x2, geometry.reference.y2, geometry.par };
    const KnobChoicePtr lens = _lens.lock();
    std::string lensId = lens ? lens->getActiveEntry().id : std::string();
    if (lensId.empty()) {
        lensId = SceneLensSource::defaultLensId();
    }
    const AppInstancePtr app = getApp();
    const double framesPerSecond = app ? app->getProjectFrameRate() : 0.;
    const SceneMenuRefresh::WorkFunc work = SceneLensSource::menuWork(EffectInstanceWPtr(input), time, framesPerSecond, context, cameraPath, lensId, frame);

    return _sceneRefresh.start(this, context, noViewer, work, [this](const std::shared_ptr<SceneMenuJob>& job) { applyScene(job); });
}

bool
LensDistortion::applyScene(const std::shared_ptr<SceneMenuJob>& job)
{
    if (!_sceneRefresh.take(job)) {
        return false;
    }
    const SceneMenuJob::Result result = job->getResult();
    const SceneLensSource::MenuFound found = SceneLensSource::readMenuResult(result);
    _camera.refreshMenu(found.cameras, false, result.unsearched, job->hasNoViewer());

    KnobChoicePtr lens = _lens.lock();
    if (lens) {
        const std::string chosen = lens->getActiveEntry().id;
        std::vector<ChoiceOption> options;
        bool listed = false;
        for (std::size_t i = 0; i < found.lensIds.size(); ++i) {
            const std::string label = (i < found.lensLabels.size()) ? found.lensLabels[i] : found.lensIds[i];
            options.push_back(ChoiceOption(found.lensIds[i], label, ""));
            listed = listed || (found.lensIds[i] == chosen);
        }
        if (options.empty()) {
            options.push_back(ChoiceOption(SceneLensSource::defaultLensId(), "Default", ""));
            options.push_back(ChoiceOption(SceneLensSource::noneLensId(), "None", ""));
            listed = (chosen == SceneLensSource::defaultLensId()) || (chosen == SceneLensSource::noneLensId());
        }
        // A lens the camera lacks is kept, for a lens that arrives upstream later.
        if (!chosen.empty() && !listed) {
            options.push_back(ChoiceOption(chosen,
                                           tr("%1 (missing)").arg(QString::fromStdString(chosen)).toStdString(),
                                           tr("The camera has no lens of this name: the Source passes through until it has one.").toStdString()));
        }
        // Repopulating an unchanged menu would move the node's hash and come back here.
        const std::vector<ChoiceOption> current = lens->getEntries_mt_safe();
        bool same = current.size() == options.size();
        for (std::size_t i = 0; same && (i < options.size()); ++i) {
            same = (current[i].id == options[i].id) && (current[i].label == options[i].label);
        }
        if (!same) {
            lens->populateChoices(options);
        }
    }

    if (found.resolved && modelFromScene(getCurrentTime(), ViewIdx(0))) {
        showSceneValues(found);
    }

    return true;
} // LensDistortion::applyScene

void
LensDistortion::showSceneValues(const SceneLensSource::MenuFound& found)
{
    KnobChoicePtr model = _model.lock();
    std::vector<KnobIPtr> knobs;
    if (model) {
        knobs.push_back(model);
    }
    for (int i = 0; i < eParamCount; ++i) {
        if (KnobDoublePtr knob = _params[i].lock()) {
            knobs.push_back(knob);
        }
    }
    // The render reads the scene, not these knobs, so writing them must not start one.
    std::vector<bool> evaluates;
    for (const KnobIPtr& knob : knobs) {
        evaluates.push_back(knob->getEvaluateOnChange());
        knob->setEvaluateOnChange(false);
    }
    beginChanges();
    if (model && (model->getValue() != (int)found.type)) {
        model->setValue((int)found.type, ViewSpec::all(), 0, true);
    }
    for (const LensModelParams::ParamDef& def : LensModelParams::paramDefs()) {
        KnobDoublePtr knob = _params[def.param].lock();
        if (!knob) {
            continue;
        }
        for (int d = 0; d < std::min(def.dimensions, knob->getDimension()); ++d) {
            // Keys stay as the user set them; only an unkeyed knob shows the scene's value.
            if (knob->isAnimated(d) || !knob->getExpression(d).empty()) {
                continue;
            }
            const double value = found.params[def.param][d];
            if (knob->getValue(d) != value) {
                knob->setValue(value, ViewSpec::all(), d, true);
            }
        }
    }
    endChanges();
    for (std::size_t i = 0; i < knobs.size(); ++i) {
        knobs[i]->setEvaluateOnChange(evaluates[i]);
    }
} // LensDistortion::showSceneValues

bool
LensDistortion::knobChanged(KnobI* k,
                            ValueChangedReasonEnum reason,
                            ViewSpec view,
                            double time,
                            bool /*originatedFromMainThread*/)
{
    if (_extentKnobs.onKnobChanged(k, reason, time)) {
        return true;
    }
    if (reason != eValueChangedReasonTimeChanged) {
        bool menuStale = false;
        if (_camera.knobChanged(k, reason, &menuStale)) {
            if (menuStale) {
                scheduleSceneRefresh();
            }

            return true;
        }
        KnobChoicePtr modelSource = _modelSource.lock();
        KnobChoicePtr lens = _lens.lock();
        if ((modelSource && (k == modelSource.get())) || (lens && (k == lens.get()))) {
            updateModelVisibility();
            scheduleSceneRefresh();

            return true;
        }
    }
    KnobChoicePtr model = _model.lock();
    if (model && (k == model.get())) {
        updateModelVisibility();

        return true;
    }
    KnobChoicePtr filter = _filter.lock();
    if (filter && (k == filter.get())) {
        _filterKnobs.updateVisibility(time, (view.isAll() || view.isCurrent()) ? ViewIdx(0) : ViewIdx(view));

        return true;
    }
    KnobFilePtr pfFile = _pfFile.lock();
    if (pfFile && (k == pfFile.get())) {
        // Only a user's choice of file loads it, so that loading a project keeps the keys it saved.
        if (reason == eValueChangedReasonUserEdited) {
            loadPFBarrelFile();
        }

        return true;
    }

    return false;
}

bool
LensDistortion::loadPFBarrelFile()
{
    KnobFilePtr pfFile = _pfFile.lock();
    if (!pfFile) {
        return false;
    }
    const std::string path = pfFile->getFileName(0, ViewIdx(0));
    if (path.empty()) {
        return false;
    }
    std::ifstream stream(path.c_str());
    if (!stream) {
        message(eMessageTypeError, tr("Error reading file \"%1\": cannot open it.").arg(QString::fromStdString(path)).toStdString());

        return false;
    }
    std::stringstream text;
    text << stream.rdbuf();
    LensModels::PFBarrelFile file;
    std::string error;
    if (!LensModels::parsePFBarrelFile(text.str(), &file, &error)) {
        message(eMessageTypeError, tr("Error reading file \"%1\": %2").arg(QString::fromStdString(path)).arg(QString::fromStdString(error)).toStdString());

        return false;
    }

    KnobDoublePtr c3 = _params[eParamPFC3].lock();
    KnobDoublePtr c5 = _params[eParamPFC5].lock();
    KnobDoublePtr center = _params[eParamPFP].lock();
    KnobDoublePtr squeeze = _params[eParamPFSqueeze].lock();
    if (!c3 || !c5 || !center || !squeeze) {
        return false;
    }
    beginChanges();
    static_cast<KnobI*>(c3.get())->removeAnimation(ViewSpec::all(), 0);
    static_cast<KnobI*>(c5.get())->removeAnimation(ViewSpec::all(), 0);
    static_cast<KnobI*>(center.get())->removeAnimation(ViewSpec::all(), 0);
    static_cast<KnobI*>(center.get())->removeAnimation(ViewSpec::all(), 1);
    static_cast<KnobI*>(squeeze.get())->removeAnimation(ViewSpec::all(), 0);
    // Squeeze is file-global; coefficients and center may be keyed.
    squeeze->setValue(file.squeeze);
    if (file.keys.size() == 1) {
        const LensModels::PFBarrelKey& key = file.keys[0];
        c3->setValue(key.c3);
        c5->setValue(key.c5);
        center->setValue(key.centerX, ViewSpec::all(), 0);
        center->setValue(key.centerY, ViewSpec::all(), 1);
    } else {
        // A low-order file holds no C5; parsePFBarrelFile() gives 0 for it.
        for (const LensModels::PFBarrelKey& key : file.keys) {
            c3->setValueAtTime(key.frame, key.c3, ViewSpec::all(), 0);
            c5->setValueAtTime(key.frame, key.c5, ViewSpec::all(), 0);
            center->setValueAtTime(key.frame, key.centerX, ViewSpec::all(), 0);
            center->setValueAtTime(key.frame, key.centerY, ViewSpec::all(), 1);
        }
    }
    endChanges();

    return true;
} // LensDistortion::loadPFBarrelFile

void
LensDistortion::readSettings(double time,
                             ViewIdx view,
                             Settings* settings) const
{
    KnobChoicePtr direction = _direction.lock();
    if (direction) {
        settings->direction = (direction->getValueAtTime(time, 0, view) == 1) ? LensModels::eDirectionUndistort : LensModels::eDirectionDistort;
    }
    KnobChoicePtr outputMode = _outputMode.lock();
    if (outputMode) {
        settings->stmap = (outputMode->getValueAtTime(time, 0, view) == 1);
    }
    settings->filter = _filterKnobs.read(time, view);
    KnobBoolPtr clamp = _clamp.lock();
    if (clamp) {
        settings->clamp = clamp->getValueAtTime(time, 0, view);
    }
    settings->edgeMode = resolvedEdgeMode(time, view);
}

double
LensDistortion::paramValue(ModelParam param,
                           double time,
                           ViewIdx view,
                           int dimension) const
{
    KnobDoublePtr knob = _params[param].lock();
    if (!knob) {
        for (const LensModelParams::ParamDef& def : LensModelParams::paramDefs()) {
            if (def.param == param) {
                return def.defaultValue[dimension];
            }
        }

        return 0.;
    }

    return knob->getValueAtTime(time, dimension, view);
}

void
LensDistortion::getGeometry(double time,
                            ViewIdx view,
                            bool derivingMetadata,
                            Geometry* geometry)
{
    *geometry = Geometry();

    EffectInstancePtr source = getInput(kLensDistortionInputSource);
    KnobBoolPtr useRoDKnob = _useRoD.lock();
    const bool useRoD = useRoDKnob && useRoDKnob->getValueAtTime(time, 0, view);
    NodeMetadataConstPtr sourceMetadata;
    if (source) {
        sourceMetadata = derivingMetadata ? getInputMetadataAt(kLensDistortionInputSource, time, view) : source->getRenderMetadata(time, view);
    }
    if (sourceMetadata) {
        geometry->sourcePar = sourceMetadata->getPixelAspectRatio(-1);
        if (geometry->sourcePar <= 0.) {
            geometry->sourcePar = 1.;
        }
        const RectI format = sourceMetadata->getOutputFormat();
        RectD rod;
        if (!useRoD && !format.isNull()) {
            geometry->sourceFormat = RectD(format.x1, format.y1, format.x2, format.y2);
        } else if (inputRegion(source, time, view, RenderScale::identity, &rod) && !rod.isNull()) {
            geometry->sourceFormat = RectD(rod.x1 / geometry->sourcePar, rod.y1, rod.x2 / geometry->sourcePar, rod.y2);
        }
    }

    // The reference format in canonical coordinates, or directly in lens pixels for the Source format.
    RectD canonical;
    double par = 1.;
    bool inPixels = false;
    switch (_extentKnobs.getExtent()) {
    case ExtentKnobs::eExtentFormat: {
        KnobIntPtr formatSize = _extentKnobs.getFormatSizeKnob();
        KnobDoublePtr formatPar = _extentKnobs.getFormatParKnob();
        par = formatPar ? formatPar->getValueAtTime(time, 0, view) : 1.;
        geometry->reference = RectD(0., 0., formatSize ? formatSize->getValue(0) : 0, formatSize ? formatSize->getValue(1) : 0);
        inPixels = true;
        break;
    }
    case ExtentKnobs::eExtentSize: {
        KnobDoublePtr size = _extentKnobs.getSizeKnob();
        KnobDoublePtr bottomLeft = _extentKnobs.getBottomLeftKnob();
        if (source) {
            par = geometry->sourcePar;
        } else {
            _extentKnobs.getProjectExtentRect(&par);
        }
        if (size && bottomLeft) {
            canonical.x1 = bottomLeft->getValueAtTime(time, 0, view);
            canonical.y1 = bottomLeft->getValueAtTime(time, 1, view);
            canonical.x2 = canonical.x1 + size->getValueAtTime(time, 0, view);
            canonical.y2 = canonical.y1 + size->getValueAtTime(time, 1, view);
        }
        break;
    }
    case ExtentKnobs::eExtentProject:
        canonical = _extentKnobs.getProjectExtentRect(&par);
        break;
    case ExtentKnobs::eExtentDefault:
        if (!geometry->sourceFormat.isNull()) {
            geometry->reference = geometry->sourceFormat;
            par = geometry->sourcePar;
            inPixels = true;
        } else {
            canonical = _extentKnobs.getProjectExtentRect(&par);
        }
        break;
    }
    if (!(par > 0.)) {
        par = 1.;
    }
    geometry->par = par;
    if (!inPixels) {
        geometry->reference = RectD(canonical.x1 / par, canonical.y1, canonical.x2 / par, canonical.y2);
    }

    KnobDoublePtr overscanKnob = _overscan.lock();
    const double overscan = overscanKnob ? std::max(0., overscanKnob->getValueAtTime(time, 0, view)) : 0.;
    const RectD& reference = geometry->reference;
    const int padX = (int)std::floor(reference.width() * overscan / 200. + 0.5);
    const int padY = (int)std::floor(reference.height() * overscan / 200. + 0.5);
    geometry->output = RectI((int)std::floor(reference.x1 + 0.5) - padX,
                             (int)std::floor(reference.y1 + 0.5) - padY,
                             (int)std::floor(reference.x2 + 0.5) + padX,
                             (int)std::floor(reference.y2 + 0.5) + padY);
} // LensDistortion::getGeometry

LensModels::Model
LensDistortion::buildModel(double time,
                           ViewIdx view,
                           const Geometry& geometry) const
{
    const LensModels::Frame frame = { geometry.reference.x1, geometry.reference.y1, geometry.reference.x2, geometry.reference.y2, geometry.par };
    KnobChoicePtr modelKnob = _model.lock();
    const int type = modelKnob ? modelKnob->getValueAtTime(time, 0, view) : 0;

    return LensModelParams::buildModel((LensModels::ModelType)type, frame, [&](ModelParam param, int dimension) {
        return paramValue(param, time, view, dimension);
    });
}

LensModels::Model
LensDistortion::modelAt(double time,
                        ViewIdx view)
{
    Geometry geometry;
    getGeometry(time, view, false, &geometry);

    return buildModel(time, view, geometry);
}

bool
LensDistortion::modelFromScene(double time,
                               ViewIdx view) const
{
    KnobChoicePtr modelSource = _modelSource.lock();

    return modelSource && (modelSource->getValueAtTime(time, 0, view) == 1);
}

SceneLensSource::Resolved
LensDistortion::sceneModel(double time,
                           ViewIdx view,
                           const Geometry& geometry)
{
    const LensModels::Frame frame = { geometry.reference.x1, geometry.reference.y1, geometry.reference.x2, geometry.reference.y2, geometry.par };
    KnobChoicePtr lens = _lens.lock();
    std::string lensId = lens ? lens->getActiveEntry().id : std::string();
    if (lensId.empty()) {
        lensId = SceneLensSource::defaultLensId();
    }
    const AppInstancePtr app = getApp();
    const double framesPerSecond = app ? app->getProjectFrameRate() : 0.;
    const SceneLensSource::Resolved resolved = SceneLensSource::resolveInput(getInput(kLensDistortionInputScene), time, view, framesPerSecond,
                                                                             _camera.getPath(), lensId, frame, &_sceneCache);
    switch (resolved.status) {
    case SceneLensSource::Resolved::eStatusModel:
        postSceneMessage(eMessageTypeWarning, resolved.message);
        break;
    case SceneLensSource::Resolved::eStatusPassThrough:
        postSceneMessage(eMessageTypeWarning, resolved.message);
        break;
    case SceneLensSource::Resolved::eStatusError:
        // An aborted evaluation has no message: the render replacing it posts its own.
        if (!resolved.message.empty()) {
            postSceneMessage(eMessageTypeError, resolved.message);
        }
        break;
    }

    return resolved;
}

bool
LensDistortion::renderModel(double time,
                            ViewIdx view,
                            const Geometry& geometry,
                            LensModels::Model* model)
{
    if (!modelFromScene(time, view)) {
        postSceneMessage(eMessageTypeWarning, std::string());
        *model = buildModel(time, view, geometry);

        return true;
    }
    const SceneLensSource::Resolved resolved = sceneModel(time, view, geometry);
    *model = (resolved.status == SceneLensSource::Resolved::eStatusModel) ? resolved.model : LensModels::Model();

    return resolved.status != SceneLensSource::Resolved::eStatusError;
}

void
LensDistortion::postSceneMessage(MessageTypeEnum type,
                                 const std::string& message)
{
    // Held through the node update too: concurrent frames would otherwise post in another order
    // than they recorded, leaving shown a message the record no longer names.
    std::lock_guard<std::mutex> lock(_sceneMessageLock);
    if (message == _postedSceneMessage) {
        return;
    }
    std::string posted;
    posted.swap(_postedSceneMessage);
    _postedSceneMessage = message;
    NodePtr node = getNode();
    // Only the message posted here is withdrawn; another one stays the user's to read.
    if (!posted.empty() && node) {
        QString current;
        int currentType = 0;
        node->getPersistentMessage(&current, &currentType, false);
        if (current == QString::fromUtf8(posted.c_str())) {
            node->clearPersistentMessage(false);
        }
    }
    if (!message.empty()) {
        setPersistentMessage(type, message);
    }
}

Route
LensDistortion::route(double time,
                      ViewIdx view)
{
    if (!getInput(kLensDistortionInputSource)) {
        return Route::black();
    }
    if (modelFromScene(time, view)) {
        Geometry geometry;
        getGeometry(time, view, false, &geometry);
        if (sceneModel(time, view, geometry).status == SceneLensSource::Resolved::eStatusPassThrough) {
            return Route::input(kLensDistortionInputSource, time);
        }
    }

    return Route::none();
}

FramesNeededMap
LensDistortion::getFramesNeeded(double time,
                                ViewIdx view)
{
    FramesNeededMap frames = StagedImageEffect::getFramesNeeded(time, view);

    frames.erase(kLensDistortionInputScene);

    return frames;
}

void
LensDistortion::addInputLayersNeeded(double time,
                                     ViewIdx view,
                                     const std::list<ImageLayerDesc>& producedPlanes,
                                     EffectInstance::ComponentsNeededMap* comps)
{
    StagedImageEffect::addInputLayersNeeded(time, view, producedPlanes, comps);
    comps->erase(kLensDistortionInputScene);
}

StatusEnum
LensDistortion::getPreferredMetadataAt(double time,
                                       ViewIdx view,
                                       NodeMetadata& metadata)
{
    Geometry geometry;
    getGeometry(time, view, true, &geometry);
    if (!geometry.output.isNull()) {
        metadata.setOutputFormat(geometry.output);
    }
    metadata.setPixelAspectRatio(-1, geometry.par);

    KnobChoicePtr outputMode = _outputMode.lock();
    if (outputMode && (outputMode->getValueAtTime(time, 0, view) == 1)) {
        metadata.setNComps(-1, 4);
    } else if (getInput(kLensDistortionInputSource)) {
        metadata.setNComps(-1, metadata.getNComps(kLensDistortionInputSource));
    }
    metadata.setEdgeMode(resolvedEdgeMode(time, view));

    return eStatusOK;
}

StatusEnum
LensDistortion::getRegionOfDefinition(U64 /*hash*/,
                                      double time,
                                      const RenderScale& scale,
                                      ViewIdx view,
                                      RectD* rod)
{
    EffectInstancePtr source = getInput(kLensDistortionInputSource);
    if (!source) {
        rod->clear();

        return eStatusOK;
    }

    Geometry geometry;
    getGeometry(time, view, false, &geometry);
    Settings settings;
    readSettings(time, view, &settings);
    const double par = geometry.par;
    const RectD outputFormat(geometry.output.x1 * par, geometry.output.y1, geometry.output.x2 * par, geometry.output.y2);

    RectD sourceRoD;
    const bool hasSourceRoD = inputRegion(source, time, view, scale, &sourceRoD) && !sourceRoD.isNull();

    if (settings.stmap) {
        // Every output pixel holds a coordinate, or alpha 0.
        *rod = outputFormat;
    } else if (!hasSourceRoD) {
        rod->clear();
    } else {
        // Where the edges of the Source land, in lens pixels; a scene lens that cannot be used
        // maps nothing, which leaves the output format.
        LensModels::Model model;
        if (!renderModel(time, view, geometry, &model)) {
            model = LensModels::Model();
        }
        const RectD sourceLens(sourceRoD.x1 / par, sourceRoD.y1, sourceRoD.x2 / par, sourceRoD.y2);
        const RectD outputLens(geometry.output.x1, geometry.output.y1, geometry.output.x2, geometry.output.y2);
        RectD box;
        bool complete = true;
        if (!mappedBoundingBox(model, settings.direction, sourceLens, &box, &complete)) {
            box = outputLens;
        } else if (!complete) {
            // Part of the Source edge has no image, so the Source reaches past the output format.
            box.merge(outputLens);
        }
        const double margin = (settings.edgeMode == EdgeMode::Black ? 1. : 0.) + 2.;
        *rod = RectD((box.x1 - margin) * par, box.y1 - margin, (box.x2 + margin) * par, box.y2 + margin);

        KnobBoolPtr cropToFormat = _cropToFormat.lock();
        if (cropToFormat && cropToFormat->getValueAtTime(time, 0, view) && !geometry.sourceFormat.isNull()) {
            // Only the sides where the Source stayed inside its format are cropped.
            const double sourcePar = geometry.sourcePar;
            const RectD sourceFormat(geometry.sourceFormat.x1 * sourcePar, geometry.sourceFormat.y1, geometry.sourceFormat.x2 * sourcePar, geometry.sourceFormat.y2);
            if (sourceRoD.x1 >= sourceFormat.x1) {
                rod->x1 = std::max(rod->x1, outputFormat.x1);
            }
            if (sourceRoD.y1 >= sourceFormat.y1) {
                rod->y1 = std::max(rod->y1, outputFormat.y1);
            }
            if (sourceRoD.x2 <= sourceFormat.x2) {
                rod->x2 = std::min(rod->x2, outputFormat.x2);
            }
            if (sourceRoD.y2 <= sourceFormat.y2) {
                rod->y2 = std::min(rod->y2, outputFormat.y2);
            }
            if ((rod->x2 <= rod->x1) || (rod->y2 <= rod->y1)) {
                rod->clear();
            }
        }
    }

    // Under a mask or a partial mix the Source shows through outside the distorted region.
    if (hasSourceRoD && (isMaskApplied() || (getMixValue(time, view) != 1.))) {
        if (rod->isNull()) {
            *rod = sourceRoD;
        } else {
            rod->merge(sourceRoD);
        }
    }

    return eStatusOK;
} // LensDistortion::getRegionOfDefinition

void
LensDistortion::getRegionsOfInterest(double time,
                                     const RenderScale& scale,
                                     const RectD& outputRoD,
                                     const RectD& renderWindow,
                                     ViewIdx view,
                                     RoIMap* ret)
{
    StagedImageEffect::getRegionsOfInterest(time, scale, outputRoD, renderWindow, view, ret);
    EffectInstancePtr scene = getInput(kLensDistortionInputScene);
    if (scene) {
        ret->erase(scene);
    }

    Settings settings;
    readSettings(time, view, &settings);
    EffectInstancePtr source = getInput(kLensDistortionInputSource);
    if (!source || settings.stmap) {
        return;
    }
    // The Source is read wherever the model sends a pixel, and at the window for the blend.
    RectD sourceRoI = renderWindow;
    RectD sourceRoD;
    if (inputRegion(source, time, view, scale, &sourceRoD) && !sourceRoD.isNull()) {
        sourceRoI.merge(sourceRoD);
    }
    (*ret)[source] = sourceRoI;
}

bool
LensDistortion::isOpIdentity(double /*time*/,
                             const RenderScale& /*scale*/,
                             const RectI& /*roi*/,
                             ViewIdx /*view*/)
{
    return false;
}

StatusEnum
LensDistortion::renderOp(const RenderActionArgs& args,
                         const StagePlan& plan)
{
    Settings settings;
    readSettings(args.time, args.view, &settings);
    if (args.draftMode) {
        settings.filter = Resampler::eFilterImpulse;
    }
    const bool jacobians = (settings.filter.filter != Resampler::eFilterImpulse);

    Geometry geometry;
    getGeometry(args.time, args.view, false, &geometry);
    // Built here, on the calling thread; the band threads only read it.
    LensModels::Model model;
    if (!renderModel(args.time, args.view, geometry, &model)) {
        return eStatusFailed;
    }
    // Each output pixel reads the Source where the opposite direction sends it.
    const LensModels::Direction inverse = (settings.direction == LensModels::eDirectionDistort) ? LensModels::eDirectionUndistort : LensModels::eDirectionDistort;

    const double scaleX = args.mappedScale.toOfxPointD().x;
    const double scaleY = args.mappedScale.toOfxPointD().y;
    // Lens pixels to Source pixels along x: both are canonical x over a pixel aspect ratio.
    const double toSourceX = geometry.par / geometry.sourcePar;
    const RectD sourceFormat = geometry.sourceFormat;
    const bool stmap = settings.stmap;

    for (std::list<std::pair<ImageLayerDesc, ImagePtr>>::const_iterator it = args.outputLayers.begin(); it != args.outputLayers.end(); ++it) {
        if (!it->second) {
            continue;
        }
        const int nComps = (int)it->second->getComponentsCount();

        ImagePtr src;
        ImageLayerDesc sourceLayer;
        if (!stmap && model.valid && resolveInputPlaneForRender(kLensDistortionInputSource, args.time, args.view, &sourceLayer, NULL)) {
            RectI sourceRoI;
            // Mapped to the clip's components, which is the layout the output plane is rendered in.
            src = getImage(kLensDistortionInputSource, args.time, args.mappedScale, args.view, NULL, &sourceLayer, true /*mapToClipPrefs*/, false /*dontUpscale*/, eStorageModeRAM, NULL, &sourceRoI);
        }
        if (src && !PassExec::isFloatImage(src)) {
            return eStatusFailed;
        }

        // The whole Source in the output plane's layout, locked here, on the calling thread.
        RectI srcBounds;
        std::shared_ptr<Image::ReadAccess> srcAccess;
        std::vector<float> converted;
        Resampler::SourceImage source((const float*)0, RectI(), nComps);
        if (src) {
            srcBounds = src->getBounds();
            const int srcNComps = (int)src->getComponentsCount();
            srcAccess = std::make_shared<Image::ReadAccess>(src.get());
            if (srcBounds.isNull()) {
                src.reset();
            } else if (srcNComps == nComps) {
                source = Resampler::SourceImage((const float*)srcAccess->pixelAt(srcBounds.x1, srcBounds.y1), srcBounds, nComps);
            } else {
                const int width = srcBounds.width();
                converted.resize((std::size_t)width * srcBounds.height() * nComps);
                for (int y = srcBounds.y1; y < srcBounds.y2; ++y) {
                    if ((((y - srcBounds.y1) % PassExec::kAbortCheckLines) == 0) && aborted()) {
                        return eStatusOK;
                    }
                    PassExec::readSourceRow(src.get(), srcAccess.get(), srcBounds, srcNComps, srcBounds.x1, y, width, nComps, &converted[(std::size_t)(y - srcBounds.y1) * width * nComps]);
                }
                source = Resampler::SourceImage(&converted[0], srcBounds, nComps);
            }
        }
        const bool sampled = (bool)src;

        const auto row = [&](const RowIO& io) {
            std::vector<float> out((std::size_t)io.width * io.nComps, 0.f);
            if (stmap && model.valid && !sourceFormat.isNull()) {
                // (u, v, 0, valid), the first io.nComps of them; a single channel is alpha. Valid
                // is where Image output samples the Source, so that STMap, honouring the map's
                // alpha, renders black where Image output does.
                const double y = (io.y + 0.5) / scaleY;
                for (int i = 0; i < io.width; ++i) {
                    LensModels::Sample s;
                    const double x = (io.x0 + i + 0.5) / scaleX;
                    if (!model.map(inverse, x, y, &s) || !std::isfinite(s.x) || !std::isfinite(s.y)) {
                        continue;
                    }
                    const double u = (productOrInfinity(s.x, toSourceX) - sourceFormat.x1) / sourceFormat.width();
                    const double v = (s.y - sourceFormat.y1) / sourceFormat.height();
                    const bool inside = (u >= 0.) && (u < 1.) && (v >= 0.) && (v < 1.);
                    const float values[4] = {
                        knobValueAsFloat(u),
                        knobValueAsFloat(v),
                        0.f,
                        inside ? 1.f : 0.f,
                    };
                    float* pixel = &out[(std::size_t)i * io.nComps];
                    if (io.nComps == 1) {
                        pixel[0] = values[3];
                    } else {
                        for (int c = 0; c < io.nComps; ++c) {
                            pixel[c] = values[c];
                        }
                    }
                }
            } else if (sampled) {
                // Source pixel coordinates at the render scale, NaN where the model has no
                // solution, which the resampler reads as black.
                const float nan = std::numeric_limits<float>::quiet_NaN();
                std::vector<float> sx(io.width);
                std::vector<float> sy(io.width);
                std::vector<float> jacobian;
                if (jacobians) {
                    jacobian.resize((std::size_t)4 * io.width);
                }
                const double y = (io.y + 0.5) / scaleY;
                for (int i = 0; i < io.width; ++i) {
                    LensModels::Sample s;
                    const double x = (io.x0 + i + 0.5) / scaleX;
                    if (!model.map(inverse, x, y, &s) || !std::isfinite(s.x) || !std::isfinite(s.y)) {
                        sx[i] = nan;
                        sy[i] = nan;
                        if (jacobians) {
                            std::fill(&jacobian[(std::size_t)4 * i], &jacobian[(std::size_t)4 * i + 4], 0.f);
                        }
                        continue;
                    }
                    sx[i] = knobValueAsFloat(productOrInfinity(productOrInfinity(s.x, toSourceX), scaleX));
                    sy[i] = knobValueAsFloat(productOrInfinity(s.y, scaleY));
                    if (jacobians) {
                        // d(source at scale) / d(output at scale), from the model's full-resolution one.
                        float* J = &jacobian[(std::size_t)4 * i];
                        J[0] = knobValueAsFloat(productOrInfinity(s.J[0], toSourceX));
                        J[1] = knobValueAsFloat(quotientOrInfinity(productOrInfinity(productOrInfinity(s.J[1], toSourceX), scaleX), scaleY));
                        J[2] = knobValueAsFloat(quotientOrInfinity(productOrInfinity(s.J[2], scaleY), scaleX));
                        J[3] = knobValueAsFloat(s.J[3]);
                    }
                }
                Resampler::resampleRowFromCoords(source, &sx[0], &sy[0], jacobians ? &jacobian[0] : 0, io.width,
                                                 settings.filter, settings.clamp, settings.edgeMode, Resampler::eWrapNone, Resampler::eWrapNone,
                                                 &out[0], io.nComps);
            }
            for (int c = 0; c < io.nComps; ++c) {
                if (!io.channels[pixelKernelChannelBit(io.nComps, c)]) {
                    continue;
                }
                for (int i = 0; i < io.width; ++i) {
                    io.dst[(std::size_t)i * io.nComps + c] = out[(std::size_t)i * io.nComps + c];
                }
            }
        };

        EffectInstance::RenderActionArgs planeArgs = args;
        planeArgs.outputLayers.clear();
        planeArgs.outputLayers.push_back(*it);
        const StatusEnum status = runStagesCpu(*this, plan, planeArgs, StageRowFn(row));
        if (status != eStatusOK) {
            return status;
        }
    }

    return eStatusOK;
} // LensDistortion::renderOp

namespace {
// The parameter block of Engine/Gpu/Kernels/lensdistortion.slang, word for word: the settings, then
// the packed model. A double is carried as a float pair, hi and lo, whose sum the kernel computes
// with.
struct LensDistortionGpuParams {
    uint32_t filter = 0;
    uint32_t flags = 0;
    uint32_t direction = 0;
    uint32_t reserved = 0;
    float scaleX[2] = { 1.f, 0.f };
    float scaleY[2] = { 1.f, 0.f };
    float toSourceX[2] = { 1.f, 0.f };
    float sourceX1[2] = { 0.f, 0.f };
    float sourceY1[2] = { 0.f, 0.f };
    float sourceWidth[2] = { 1.f, 0.f };
    float sourceHeight[2] = { 1.f, 0.f };
    uint32_t pad[2] = { 0, 0 };
    LensModelGpu model;
    int32_t lobes = 4;
    float bicubicB = 1.f / 3.f;
    float bicubicC = 1.f / 3.f;
};

// lensdistortion.slang's kLensDistortionModelBase and kLensDistortionLobesWord.
static_assert(offsetof(LensDistortionGpuParams, model) == 20 * 4, "lensdistortion.slang reads the model from word 20");
static_assert(offsetof(LensDistortionGpuParams, lobes) == 120 * 4, "lensdistortion.slang reads lobes, B and C from word 120");
static_assert(sizeof(LensDistortionGpuParams) == 123 * 4, "lensdistortion.slang reads 123 words");

const uint32_t kLensDistortionGpuClamp = 1;
const uint32_t kLensDistortionGpuJacobian = 4;
const uint32_t kLensDistortionGpuSample = 8;
const uint32_t kLensDistortionGpuSTMap = 16;
} // namespace

bool
LensDistortion::canRenderOpOnGpu(const GpuQuery& query) const
{
#ifdef NATRON_HAVE_GPU
    return (query.bitDepth == eImageBitDepthFloat) && canRunStagesGpu(resolveGpuPlan(query), query);
#else
    Q_UNUSED(query);

    return false;
#endif
}

bool
LensDistortion::getOpGpuInputLayer(int inputNb,
                                   const ImageLayerDesc& plane,
                                   double time,
                                   ViewIdx view,
                                   ImageLayerDesc* layer) const
{
    stageGpuInputLayer(*this, inputNb, plane, time, view, layer);

    return true;
}

RectI
LensDistortion::getOpGpuInputRoI(int inputNb,
                                 double time,
                                 ViewIdx view,
                                 const RectI& outputRect,
                                 const RenderScale& scale) const
{
    if (inputNb == kLensDistortionInputSource) {
        Settings settings;
        readSettings(time, view, &settings);
        // As getRegionsOfInterest: the whole Source when it is sampled, the window for the blend.
        if (!settings.stmap) {
            return warpGpuInputRoI(*this, inputNb, kLensDistortionInputSource, -1, time, view, outputRect, scale);
        }
    }

    return StagedImageEffect::getOpGpuInputRoI(inputNb, time, view, outputRect, scale);
}

bool
LensDistortion::readsGpuInput(int inputNb,
                              const ImageLayerDesc& /*plane*/,
                              double /*time*/,
                              ViewIdx /*view*/) const
{
    return inputNb != kLensDistortionInputScene;
}

StatusEnum
LensDistortion::renderOpGpu(const GpuRenderArgs& args)
{
#ifdef NATRON_HAVE_GPU
    const GpuQuery& query = args.query;
    if (!canRenderOpOnGpu(query)) {
        return eStatusFailed;
    }
    Settings settings;
    readSettings(query.time, query.view, &settings);
    if (query.draftMode) {
        settings.filter = Resampler::eFilterImpulse;
    }
    Geometry geometry;
    getGeometry(query.time, query.view, false, &geometry);
    LensModels::Model model;
    if (!renderModel(query.time, query.view, geometry, &model)) {
        return eStatusFailed;
    }

    LensDistortionGpuParams params;
    const Resampler::FilterSpec spec(settings.filter);
    params.filter = (uint32_t)spec.filter;
    params.lobes = spec.lobes;
    params.bicubicB = (float)spec.B;
    params.bicubicC = (float)spec.C;
    params.flags = ((settings.clamp && Resampler::filterHonoursClamp(settings.filter.filter)) ? kLensDistortionGpuClamp : 0u) | (settings.edgeMode == EdgeMode::Black ? kWarpGpuEdgeBlack : 0u) | ((settings.filter.filter != Resampler::eFilterImpulse) ? kLensDistortionGpuJacobian : 0u);
    if (model.valid) {
        if (!settings.stmap) {
            params.flags |= kLensDistortionGpuSample;
        } else if (!geometry.sourceFormat.isNull()) {
            params.flags |= kLensDistortionGpuSTMap;
        }
    }
    // Each output pixel reads the Source where the opposite direction sends it.
    params.direction = (uint32_t)((settings.direction == LensModels::eDirectionDistort) ? LensModels::eDirectionUndistort : LensModels::eDirectionDistort);
    setLensModelGpuDouble(query.mappedScale.toOfxPointD().x, params.scaleX);
    setLensModelGpuDouble(query.mappedScale.toOfxPointD().y, params.scaleY);
    setLensModelGpuDouble(geometry.par / geometry.sourcePar, params.toSourceX);
    if (!geometry.sourceFormat.isNull()) {
        setLensModelGpuDouble(geometry.sourceFormat.x1, params.sourceX1);
        setLensModelGpuDouble(geometry.sourceFormat.y1, params.sourceY1);
        setLensModelGpuDouble(geometry.sourceFormat.width(), params.sourceWidth);
        setLensModelGpuDouble(geometry.sourceFormat.height(), params.sourceHeight);
    }
    params.model = packLensModelGpu(model);

    // The Source cropped to its region of definition, as the CPU fetches it, is both sampled and
    // blended under the mask and mix.
    const StagePlan plan = resolveGpuPlan(query);
    GpuRenderArgs cropped = args;
    const int sourceInput = plan.sourceInput;
    const bool sourceStaged = (sourceInput >= 0) && (sourceInput < (int)cropped.inputs.size());
    if (sourceStaged && !stageGpuInputView(*this, args, sourceInput, &cropped.inputs[sourceInput])) {
        return eStatusFailed;
    }
    if (!sourceStaged || !cropped.inputs[sourceInput].buffer) {
        params.flags &= ~kLensDistortionGpuSample;
    }

    PixelKernelGpu op;
    op.kernel = (int)gpu::GpuKernelId::lensdistortion;
    op.setParams(params);

    return recordStagesGpuKernelInputs(plan, cropped, op, std::span<const GpuImageView>());
#else
    Q_UNUSED(args);

    return eStatusFailed;
#endif
} // LensDistortion::renderOpGpu

NATRON_NAMESPACE_EXIT
