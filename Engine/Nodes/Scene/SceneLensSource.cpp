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

#include "SceneLensSource.h"

#include <charconv>
#include <system_error>

#include "Engine/ContentHasher.h"
#include "Engine/EffectInstance.h"
#include "Engine/KnobTypes.h"
#include "Engine/Nodes/Scene/HydraRenderImpl.h"
#include "Engine/Nodes/Scene/SceneLens.h"
#include "Engine/Nodes/Scene/SceneNodeAuthoring.h"
#include "Engine/Nodes/Scene/SceneOps.h"
#include "Engine/Nodes/Scene/SceneQueryPool.h"
#include "Engine/Nodes/Scene/UsdIncludes.h"
#include "Engine/ScenePayload.h"

NATRON_NAMESPACE_ENTER

namespace SceneLensSource {
namespace {
    // The lists of a menu refresh's result.
    enum MenuList {
        eMenuListCameras = 0,
        eMenuListLensIds,
        eMenuListLensLabels,
        // One entry, the model type, when the lens resolved to a model.
        eMenuListModel,
        // Both dimensions of every parameter, in LensModelParams::Param order.
        eMenuListParams,
        eMenuListCount
    };

    // A long playback over many lenses would otherwise grow the cache without bound.
    const std::size_t kCacheMaxEntries = 256;

    void
    passThrough(const std::string& message,
                Resolved* resolved)
    {
        resolved->status = Resolved::eStatusPassThrough;
        resolved->message = message;
    }

    void
    fail(const std::string& message,
         Resolved* resolved)
    {
        resolved->status = Resolved::eStatusError;
        resolved->message = message;
    }

    // The camera's aperture placed over format the way HydraRender conforms it to the format's aspect.
    LensModels::Frame
    conformedAperture(const PXR_NS::UsdGeomCamera& camera,
                      PXR_NS::UsdTimeCode time,
                      const LensModels::Frame& format,
                      int fitMode)
    {
        float horizontal = 0.f;
        float vertical = 0.f;
        camera.GetHorizontalApertureAttr().Get(&horizontal, time);
        camera.GetVerticalApertureAttr().Get(&vertical, time);
        const double width = (format.x2 - format.x1) * format.par;
        const double height = format.y2 - format.y1;
        if ((horizontal <= 0.f) || (vertical <= 0.f) || (width <= 0.) || (height <= 0.) || (format.par <= 0.)) {
            return format;
        }
        const double apertureAspect = (double)horizontal / (double)vertical;
        bool matchHorizontally = (fitMode == (int)HydraRender::eFitModeHorizontal);
        if (fitMode == (int)HydraRender::eFitModeFill) {
            matchHorizontally = apertureAspect <= width / height;
        } else if (fitMode == (int)HydraRender::eFitModeExpand) {
            matchHorizontally = apertureAspect >= width / height;
        }
        LensModels::Frame frame = format;
        if (matchHorizontally) {
            const double centre = 0.5 * (format.y1 + format.y2);
            const double half = 0.5 * width / apertureAspect;
            frame.y1 = centre - half;
            frame.y2 = centre + half;
        } else {
            const double centre = 0.5 * (format.x1 + format.x2);
            const double half = 0.5 * height * apertureAspect / format.par;
            frame.x1 = centre - half;
            frame.x2 = centre + half;
        }

        return frame;
    } // conformedAperture
} // namespace

void
resolveOnStage(const PXR_NS::UsdStageRefPtr& stage,
               const std::string& cameraPath,
               const std::string& lensId,
               PXR_NS::UsdTimeCode time,
               const LensModels::Frame& format,
               int fitMode,
               Resolved* resolved)
{
    *resolved = Resolved();
    std::string path = cameraPath;
    if (path.empty()) {
        const std::vector<PXR_NS::SdfPath> cameras = HydraRender::cameraPaths(stage);
        if (cameras.empty()) {
            passThrough("There is no camera to read a lens from.", resolved);

            return;
        }
        path = cameras.front().GetString();
    }
    if (!PXR_NS::SdfPath::IsValidPathString(path) || !PXR_NS::SdfPath(path).IsAbsoluteRootOrPrimPath()) {
        passThrough("\"" + path + "\" is not a valid camera path.", resolved);

        return;
    }
    const PXR_NS::SdfPath camera(path);
    const PXR_NS::UsdPrim prim = stage->GetPrimAtPath(camera);
    if (!prim || !prim.IsA<PXR_NS::UsdGeomCamera>()) {
        passThrough("There is no camera at " + path + ".", resolved);

        return;
    }

    const SceneLens::LensChoice choice = SceneLens::choiceFromId(lensId);
    SceneLens::LensSample sample;
    std::string warning;
    std::string error;
    if (!SceneLens::resolve(stage, camera, choice, time, &sample, &warning, &error)) {
        fail(error.empty() ? std::string("The lens could not be read.") : error, resolved);

        return;
    }
    if (!sample.active && sample.hasMap()) {
        resolved->status = Resolved::eStatusMaps;
        resolved->maps = SceneLensMaps::makeRequest(sample, 0., LiveTextureSourceList());
        resolved->frame = (fitMode < 0) ? format : conformedAperture(PXR_NS::UsdGeomCamera(prim), time, format, fitMode);
        resolved->message = warning;

        return;
    }
    if (!sample.active) {
        if (!warning.empty()) {
            passThrough(warning, resolved);
        } else if (choice.kind == SceneLens::LensChoice::eKindNone) {
            passThrough("The Lens is None.", resolved);
        } else if (!sample.lens.IsEmpty()) {
            passThrough("The lens " + sample.lens.GetString() + " has no model.", resolved);
        } else {
            passThrough("The camera " + path + " has no lens.", resolved);
        }

        return;
    }

    const PXR_NS::UsdGeomCamera geomCamera(prim);
    const LensModels::Frame frame = (fitMode < 0) ? format : conformedAperture(geomCamera, time, format, fitMode);
    SceneLens::ParamValues params;
    if (!SceneLens::buildModel(sample, geomCamera, time, frame, &resolved->model, &error, &params)) {
        fail(error.empty() ? std::string("The lens could not be read.") : error, resolved);

        return;
    }
    resolved->status = Resolved::eStatusModel;
    resolved->type = sample.model;
    resolved->params = params;
    resolved->message = warning;
} // resolveOnStage

namespace {
    std::string
    formatDouble(double value)
    {
        char buffer[64];
        const std::to_chars_result r = std::to_chars(buffer, buffer + sizeof(buffer), value);

        return (r.ec == std::errc()) ? std::string(buffer, r.ptr) : std::string("0");
    }

    bool
    parseDouble(const std::string& text,
                double* value)
    {
        const std::from_chars_result r = std::from_chars(text.data(), text.data() + text.size(), *value);

        return (r.ec == std::errc()) && (r.ptr == text.data() + text.size());
    }
} // namespace

std::string
defaultLensId()
{
    return kSceneLensChoiceDefault;
}

std::string
noneLensId()
{
    return kSceneLensChoiceNone;
}

void
applyLensMenu(const KnobChoicePtr& lens,
              const std::vector<std::string>& ids,
              const std::vector<std::string>& labels,
              const std::string& missingHint)
{
    if (!lens) {
        return;
    }
    const std::string chosen = lens->getActiveEntry().id;
    std::vector<ChoiceOption> options;
    bool listed = false;
    for (std::size_t i = 0; i < ids.size(); ++i) {
        options.push_back(ChoiceOption(ids[i], (i < labels.size()) ? labels[i] : ids[i], ""));
        listed = listed || (ids[i] == chosen);
    }
    if (options.empty()) {
        options.push_back(ChoiceOption(defaultLensId(), "Default", ""));
        options.push_back(ChoiceOption(noneLensId(), "None", ""));
        listed = (chosen == defaultLensId()) || (chosen == noneLensId());
    }
    // A lens the camera lacks is kept, for a lens that arrives upstream later.
    if (!chosen.empty() && !listed) {
        options.push_back(ChoiceOption(chosen, EffectInstance::tr("%1 (missing)").arg(QString::fromStdString(chosen)).toStdString(), missingHint));
    }
    const std::vector<ChoiceOption> current = lens->getEntries_mt_safe();
    bool same = current.size() == options.size();
    for (std::size_t i = 0; same && (i < options.size()); ++i) {
        same = (current[i].id == options[i].id) && (current[i].label == options[i].label);
    }
    if (!same) {
        lens->populateChoices(options);
    }
} // applyLensMenu

bool
Cache::find(U64 key,
            Resolved* resolved) const
{
    std::lock_guard<std::mutex> lock(_lock);
    const std::map<U64, Resolved>::const_iterator found = _entries.find(key);
    if (found == _entries.end()) {
        return false;
    }
    *resolved = found->second;

    return true;
}

void
Cache::insert(U64 key,
              const Resolved& resolved)
{
    std::lock_guard<std::mutex> lock(_lock);
    if (_entries.size() >= kCacheMaxEntries) {
        _entries.clear();
    }
    _entries[key] = resolved;
}

Resolved
resolveInput(const EffectInstancePtr& sceneInput,
             double time,
             ViewIdx view,
             double framesPerSecond,
             const std::string& cameraPath,
             const std::string& lensId,
             const LensModels::Frame& frame,
             Cache* cache,
             const std::function<bool()>& aborted)
{
    Resolved resolved;
    if (!sceneInput) {
        passThrough("Model Source is Scene, but the Scene input is not connected.", &resolved);

        return resolved;
    }
    ScenePayload scene;
    std::string error;
    const EffectInstance::RenderRoIRetCode code = sceneInput->evaluateScene(EffectInstance::EvaluateSceneArgs(time, view), &scene, &error);
    if (code != EffectInstance::eRenderRoIRetCodeOk) {
        // An aborted render posts nothing: the render that replaces it resolves again.
        fail((code == EffectInstance::eRenderRoIRetCodeAborted) ? std::string()
                                                                : (error.empty() ? std::string("The Scene input failed to evaluate.") : error),
             &resolved);
        resolved.aborted = (code == EffectInstance::eRenderRoIRetCodeAborted);

        return resolved;
    }

    resolved = resolveScene(scene, time, framesPerSecond, cameraPath, lensId, frame, -1, cache, aborted);
    if (resolved.status == Resolved::eStatusMaps) {
        resolved.maps.frame = time;
        resolved.maps.liveTextures = SceneOps::getLiveTextures(scene);
    }

    return resolved;
} // resolveInput

Resolved
resolveScene(const ScenePayload& scene,
             double time,
             double framesPerSecond,
             const std::string& cameraPath,
             const std::string& lensId,
             const LensModels::Frame& frame,
             int fitMode,
             Cache* cache,
             const std::function<bool()>& aborted)
{
    Resolved resolved;
    if (scene.isEmpty()) {
        passThrough("There is no scene to read a lens from.", &resolved);

        return resolved;
    }
    const SceneLoadSetPtr& baseLoadSet = SceneEvaluationContext::current().loadSet;
    const SceneLoadSetPtr loadSet = cameraPath.empty() ? baseLoadSet : SceneLoadSet::withPaths(baseLoadSet, std::vector<std::string>(1, cameraPath));
    const double timeCode = SceneOps::frameToTimeCode(scene, time, framesPerSecond);

    ContentHasher hasher;
    hasher.appendU64(scene.getContentHash());
    hasher.appendU64(loadSet ? loadSet->getHash() : 0);
    hasher.appendString(cameraPath);
    hasher.appendString(lensId);
    hasher.appendDouble(timeCode);
    hasher.appendDouble(frame.x1);
    hasher.appendDouble(frame.y1);
    hasher.appendDouble(frame.x2);
    hasher.appendDouble(frame.y2);
    hasher.appendDouble(frame.par);
    hasher.appendI64(fitMode);
    const U64 key = hasher.finalize();
    if (cache && cache->find(key, &resolved)) {
        return resolved;
    }

    std::string error;
    SceneQueryPool::Lease lease = SceneQueryPool::instance().borrow(scene, loadSet, &error, aborted);
    if (lease.wasAborted()) {
        fail(std::string(), &resolved);
        resolved.aborted = true;

        return resolved;
    }
    const PXR_NS::UsdStageRefPtr stage = lease.getStage();
    if (!stage) {
        fail(error.empty() ? std::string("USD could not compose the camera's scene.") : error, &resolved);

        return resolved;
    }
    resolveOnStage(stage, cameraPath, lensId, PXR_NS::UsdTimeCode(timeCode), frame, fitMode, &resolved);
    if (cache) {
        cache->insert(key, resolved);
    }

    return resolved;
} // resolveScene

SceneEvaluationContext
menuContext(const SceneEvaluationContext& viewerContext,
            const std::string& cameraPath)
{
    return SceneNodeAuthoring::getCameraMenuContext(viewerContext, cameraPath);
}

SceneMenuRefresh::WorkFunc
menuWork(const EffectInstanceWPtr& input,
         double time,
         double framesPerSecond,
         const SceneEvaluationContext& context,
         const std::string& cameraPath,
         const std::string& lensId,
         const LensModels::Frame& frame)
{
    return [input, time, framesPerSecond, context, cameraPath, lensId, frame](const SceneMenuJob& job,
                                                                              SceneMenuJob::Result* result) {
        result->lists.resize(eMenuListCount);
        // The camera menu lists what the whole stage holds.
        if (context.reach) {
            context.reach->add(std::vector<std::string>(1, std::string("/")));
        }
        ScenePayload scene;
        SceneQueryPool::Lease lease;
        PXR_NS::UsdStageRefPtr stage;
        if (SceneNodeAuthoring::borrowMenuScene(input, time, context, job, &scene, &lease)) {
            stage = lease.getStage();
        }
        std::string path = cameraPath;
        if (stage) {
            for (const PXR_NS::SdfPath& camera : HydraRender::cameraPaths(stage)) {
                result->lists[eMenuListCameras].push_back(camera.GetString());
            }
            if (path.empty() && !result->lists[eMenuListCameras].empty()) {
                path = result->lists[eMenuListCameras].front();
            }
            result->unsearched = SceneNodeAuthoring::countMenuUnsearched(stage, context);
        }
        const bool validPath = PXR_NS::SdfPath::IsValidPathString(path) && PXR_NS::SdfPath(path).IsAbsoluteRootOrPrimPath();
        for (const SceneLens::MenuEntry& entry : SceneLens::menuEntries(stage, validPath ? PXR_NS::SdfPath(path) : PXR_NS::SdfPath())) {
            result->lists[eMenuListLensIds].push_back(entry.id);
            result->lists[eMenuListLensLabels].push_back(entry.label);
        }
        if (!stage) {
            return;
        }
        Resolved resolved;
        resolveOnStage(stage, path, lensId, PXR_NS::UsdTimeCode(SceneOps::frameToTimeCode(scene, time, framesPerSecond)), frame, -1, &resolved);
        if (resolved.status != Resolved::eStatusModel) {
            return;
        }
        result->lists[eMenuListModel].push_back(std::to_string((int)resolved.type));
        for (const std::array<double, 2>& values : resolved.params) {
            result->lists[eMenuListParams].push_back(formatDouble(values[0]));
            result->lists[eMenuListParams].push_back(formatDouble(values[1]));
        }
    };
} // menuWork

MenuFound
readMenuResult(const SceneMenuJob::Result& result)
{
    MenuFound found;
    if (result.lists.size() < eMenuListCount) {
        return found;
    }
    found.cameras = result.lists[eMenuListCameras];
    found.lensIds = result.lists[eMenuListLensIds];
    found.lensLabels = result.lists[eMenuListLensLabels];
    const std::vector<std::string>& model = result.lists[eMenuListModel];
    const std::vector<std::string>& params = result.lists[eMenuListParams];
    if ((model.size() != 1) || (params.size() != 2 * found.params.size())) {
        return found;
    }
    double type = 0.;
    if (!parseDouble(model[0], &type)) {
        return found;
    }
    for (std::size_t i = 0; i < found.params.size(); ++i) {
        if (!parseDouble(params[2 * i], &found.params[i][0]) || !parseDouble(params[2 * i + 1], &found.params[i][1])) {
            return found;
        }
    }
    found.type = (LensModels::ModelType)(int)type;
    found.resolved = true;

    return found;
} // readMenuResult
} // namespace SceneLensSource

NATRON_NAMESPACE_EXIT
