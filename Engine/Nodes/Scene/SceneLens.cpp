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

#include "SceneLens.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <set>
#include <utility>

#include <pxr/base/gf/vec2i.h>

#include "Engine/Nodes/Scene/LiveTextureStore.h"

NATRON_NAMESPACE_ENTER

namespace SceneLens {
namespace {
    const double kAspectTolerance = 0.001;

    const PXR_NS::TfToken&
    lensTypeToken()
    {
        static const PXR_NS::TfToken token(kSceneLensTypeName);

        return token;
    }

    bool
    isDangling(const PXR_NS::UsdStagePtr& stage,
               const PXR_NS::SdfPath& target)
    {
        return !isLens(stage->GetPrimAtPath(target));
    }

    bool
    readNumber(const PXR_NS::VtValue& value,
               double* out)
    {
        if (value.IsHolding<float>()) {
            *out = value.UncheckedGet<float>();
        } else if (value.IsHolding<double>()) {
            *out = value.UncheckedGet<double>();
        } else {
            return false;
        }

        return std::isfinite(*out);
    }

    bool
    readPair(const PXR_NS::VtValue& value,
             std::array<double, 2>* out)
    {
        std::array<double, 2> pair;
        if (value.IsHolding<PXR_NS::GfVec2f>()) {
            const PXR_NS::GfVec2f& v = value.UncheckedGet<PXR_NS::GfVec2f>();
            pair = { v[0], v[1] };
        } else if (value.IsHolding<PXR_NS::GfVec2d>()) {
            const PXR_NS::GfVec2d& v = value.UncheckedGet<PXR_NS::GfVec2d>();
            pair = { v[0], v[1] };
        } else {
            return false;
        }
        if (!std::isfinite(pair[0]) || !std::isfinite(pair[1])) {
            return false;
        }
        *out = pair;

        return true;
    }

    void
    readParams(const PXR_NS::UsdPrim& lens,
               PXR_NS::UsdTimeCode time,
               LensSample* sample)
    {
        for (const LensModelParams::ParamDef& def : LensModelParams::paramDefs()) {
            std::array<double, 2>& value = sample->params[def.param];
            value = { def.defaultValue[0], def.defaultValue[1] };
            const PXR_NS::UsdAttribute attribute = lens.GetAttribute(PXR_NS::TfToken(std::string(kSceneLensAttrParametersPrefix) + def.name));
            PXR_NS::VtValue authored;
            if (!attribute || !attribute.Get(&authored, time)) {
                continue;
            }
            if (def.dimensions == 2) {
                readPair(authored, &value);
            } else {
                double number = 0.;
                if (readNumber(authored, &number)) {
                    value = { number, number };
                }
            }
        }
    }

    // The map's path at time, as LensSample holds it; empty when unauthored.
    std::string
    readMapPath(const PXR_NS::UsdAttribute& attribute,
                PXR_NS::UsdTimeCode time)
    {
        PXR_NS::SdfAssetPath asset;
        if (!attribute || !attribute.Get(&asset, time)) {
            return std::string();
        }
        const std::string& authored = asset.GetAssetPath();
        static const std::string liveScheme(kLiveTextureScheme "://");
        // The resolver only resolves a natron:// URI whose image is already rendered.
        if (authored.empty() || (authored.compare(0, liveScheme.size(), liveScheme) == 0)) {
            return authored;
        }

        return asset.GetResolvedPath().empty() ? authored : asset.GetResolvedPath();
    }

    bool
    readMaps(const PXR_NS::UsdPrim& lens,
             PXR_NS::UsdTimeCode time,
             LensSample* sample,
             std::string* error)
    {
        sample->undistortMap = readMapPath(lens.GetAttribute(PXR_NS::TfToken(kSceneLensAttrUndistortMap)), time);
        sample->redistortMap = readMapPath(lens.GetAttribute(PXR_NS::TfToken(kSceneLensAttrRedistortMap)), time);
        if (!sample->hasMap()) {
            return true;
        }
        PXR_NS::TfToken type;
        const PXR_NS::UsdAttribute typeAttribute = lens.GetAttribute(PXR_NS::TfToken(kSceneLensAttrMapType));
        if (typeAttribute) {
            typeAttribute.Get(&type, time);
        }
        if (!type.IsEmpty() && !mapTypeFromToken(type.GetString(), &sample->mapType)) {
            *error = "The lens " + lens.GetPath().GetString() + " has an unknown map type, \"" + type.GetString() + "\".";

            return false;
        }
        float scale = 1.f;
        const PXR_NS::UsdAttribute scaleAttribute = lens.GetAttribute(PXR_NS::TfToken(kSceneLensAttrIDistortScale));
        if (scaleAttribute && scaleAttribute.Get(&scale, time)) {
            if (!std::isfinite(scale)) {
                *error = "The lens " + lens.GetPath().GetString() + " has an IDistort scale that is not finite.";

                return false;
            }
            sample->idistortScale = scale;
        }

        return true;
    }

    // The aperture's width over height at time; 0 when either is not positive.
    double
    apertureAspect(const PXR_NS::UsdGeomCamera& camera,
                   PXR_NS::UsdTimeCode time)
    {
        float horizontal = 0.f;
        float vertical = 0.f;
        camera.GetHorizontalApertureAttr().Get(&horizontal, time);
        camera.GetVerticalApertureAttr().Get(&vertical, time);

        return (horizontal > 0.f && vertical > 0.f) ? double(horizontal) / double(vertical) : 0.;
    }

    double
    referenceAspect(const LensSample& sample)
    {
        return (sample.referenceWidth > 0 && sample.referenceHeight > 0 && sample.pixelAspectRatio > 0.)
            ? sample.referenceWidth * sample.pixelAspectRatio / sample.referenceHeight
            : 0.;
    }

    bool
    aspectsDiffer(double reference,
                  double aperture)
    {
        return reference > 0. && aperture > 0. && std::abs(reference / aperture - 1.) > kAspectTolerance;
    }

    // The lens that choice selects, or an invalid prim with *warning set when it is gone.
    PXR_NS::UsdPrim
    chooseLens(const PXR_NS::UsdPrim& camera,
               const LensChoice& choice,
               std::string* warning)
    {
        const std::string cameraPath = camera.GetPath().GetString();
        if (choice.kind == LensChoice::eKindNone) {
            return PXR_NS::UsdPrim();
        }
        if (choice.kind == LensChoice::eKindDefault) {
            const PXR_NS::UsdRelationship lenses = camera.GetRelationship(PXR_NS::TfToken(kSceneLensRelationship));
            PXR_NS::SdfPathVector targets;
            // Skipping a dangling first target would silently apply a lens the camera does not put first.
            if (lenses && lenses.HasAuthoredTargets() && lenses.GetTargets(&targets) && !targets.empty()
                && isDangling(camera.GetStage(), targets.front())) {
                *warning = "The first lens of " + cameraPath + ", " + targets.front().GetString() + ", is not a " kSceneLensTypeName " prim on the stage: no lens distortion is applied.";

                return PXR_NS::UsdPrim();
            }
            const std::vector<PXR_NS::UsdPrim> found = candidates(camera);

            return found.empty() ? PXR_NS::UsdPrim() : found.front();
        }
        for (const PXR_NS::UsdPrim& lens : candidates(camera)) {
            if (lens.GetName().GetString() == choice.name) {
                return lens;
            }
        }
        *warning = "The lens " + choice.name + " of " + cameraPath + " is gone: no lens distortion is applied.";

        return PXR_NS::UsdPrim();
    }
} // namespace

const char*
mapTypeToken(MapType type)
{
    switch (type) {
    case eMapTypeSTMap:
        return kSceneLensMapTypeSTMap;
    case eMapTypeIDistort:
        return kSceneLensMapTypeIDistort;
    }

    return nullptr;
}

bool
mapTypeFromToken(const std::string& token,
                 MapType* type)
{
    if (token == kSceneLensMapTypeSTMap) {
        *type = eMapTypeSTMap;
    } else if (token == kSceneLensMapTypeIDistort) {
        *type = eMapTypeIDistort;
    } else {
        return false;
    }

    return true;
}

LensChoice
choiceFromId(const std::string& id)
{
    LensChoice choice;
    if (id == kSceneLensChoiceDefault) {
        choice.kind = LensChoice::eKindDefault;
    } else if (id == kSceneLensChoiceNone) {
        choice.kind = LensChoice::eKindNone;
    } else {
        choice.kind = LensChoice::eKindNamed;
        choice.name = id;
    }

    return choice;
}

std::string
choiceId(const LensChoice& choice)
{
    switch (choice.kind) {
    case LensChoice::eKindNone:
        return kSceneLensChoiceNone;
    case LensChoice::eKindNamed:
        return choice.name;
    case LensChoice::eKindDefault:
    default:
        return kSceneLensChoiceDefault;
    }
}

bool
isLens(const PXR_NS::UsdPrim& prim)
{
    if (!prim) {
        return false;
    }
    const PXR_NS::TfType type = PXR_NS::UsdSchemaRegistry::GetTypeFromSchemaTypeName(lensTypeToken());

    return type.IsUnknown() ? prim.GetTypeName() == lensTypeToken() : prim.IsA(type);
}

std::vector<PXR_NS::UsdPrim>
candidates(const PXR_NS::UsdPrim& camera)
{
    std::vector<PXR_NS::UsdPrim> found;
    if (!camera) {
        return found;
    }
    const PXR_NS::UsdRelationship lenses = camera.GetRelationship(PXR_NS::TfToken(kSceneLensRelationship));
    if (lenses && lenses.HasAuthoredTargets()) {
        PXR_NS::SdfPathVector targets;
        lenses.GetTargets(&targets);
        const PXR_NS::UsdStagePtr stage = camera.GetStage();
        for (const PXR_NS::SdfPath& target : targets) {
            const PXR_NS::UsdPrim prim = stage->GetPrimAtPath(target);
            if (isLens(prim)) {
                found.push_back(prim);
            }
        }

        return found;
    }
    for (const PXR_NS::UsdPrim& child : camera.GetChildren()) {
        if (isLens(child)) {
            found.push_back(child);
        }
    }

    return found;
}

std::vector<PXR_NS::SdfPath>
appendBaseTargets(const PXR_NS::UsdPrim& camera)
{
    PXR_NS::SdfPathVector targets;
    if (!camera) {
        return targets;
    }
    const PXR_NS::UsdRelationship lenses = camera.GetRelationship(PXR_NS::TfToken(kSceneLensRelationship));
    if (lenses && lenses.HasAuthoredTargets()) {
        lenses.GetTargets(&targets);

        return targets;
    }
    for (const PXR_NS::UsdPrim& lens : candidates(camera)) {
        targets.push_back(lens.GetPath());
    }

    return targets;
}

std::vector<MenuEntry>
menuEntries(const PXR_NS::UsdStageRefPtr& stage,
            const PXR_NS::SdfPath& camera)
{
    std::vector<MenuEntry> entries;
    MenuEntry entry;
    entry.choice.kind = LensChoice::eKindDefault;
    entry.id = kSceneLensChoiceDefault;
    entry.label = "Default";
    entries.push_back(entry);
    entry.choice.kind = LensChoice::eKindNone;
    entry.id = kSceneLensChoiceNone;
    entry.label = "None";
    entries.push_back(entry);
    if (!stage || camera.IsEmpty() || !camera.IsAbsoluteRootOrPrimPath()) {
        return entries;
    }
    std::set<std::string> names;
    for (const PXR_NS::UsdPrim& lens : candidates(stage->GetPrimAtPath(camera))) {
        const std::string name = lens.GetName().GetString();
        if (!names.insert(name).second) {
            continue;
        }
        entry.choice.kind = LensChoice::eKindNamed;
        entry.choice.name = name;
        entry.id = name;
        entry.label = name;
        entries.push_back(entry);
    }

    return entries;
}

bool
resolve(const PXR_NS::UsdStageRefPtr& stage,
        const PXR_NS::SdfPath& camera,
        const LensChoice& choice,
        PXR_NS::UsdTimeCode time,
        LensSample* sample,
        std::string* warning,
        std::string* error)
{
    *sample = LensSample();
    warning->clear();
    error->clear();
    const PXR_NS::UsdPrim cameraPrim = (stage && !camera.IsEmpty() && camera.IsAbsoluteRootOrPrimPath()) ? stage->GetPrimAtPath(camera) : PXR_NS::UsdPrim();
    const PXR_NS::UsdGeomCamera geomCamera(cameraPrim);
    if (!cameraPrim || !cameraPrim.IsA<PXR_NS::UsdGeomCamera>()) {
        *error = "There is no camera at " + camera.GetString() + " to read a lens from.";

        return false;
    }

    const PXR_NS::UsdPrim lens = chooseLens(cameraPrim, choice, warning);
    if (!lens) {
        return true;
    }
    sample->lens = lens.GetPath();

    PXR_NS::TfToken model;
    const PXR_NS::UsdAttribute modelAttribute = lens.GetAttribute(PXR_NS::TfToken(kSceneLensAttrModel));
    if (modelAttribute) {
        modelAttribute.Get(&model, time);
    }
    const bool hasModel = !model.IsEmpty() && (model.GetString() != kSceneLensModelNone);
    if (hasModel && !LensModelParams::modelFromToken(model.GetString(), &sample->model)) {
        *error = "The lens " + lens.GetPath().GetString() + " has an unknown model, \"" + model.GetString() + "\".";
        *sample = LensSample();

        return false;
    }
    if (!readMaps(lens, time, sample, error)) {
        *sample = LensSample();

        return false;
    }
    if (!hasModel && !sample->hasMap()) {
        return true;
    }
    if (hasModel) {
        readParams(lens, time, sample);
    }

    bool useCameraIntrinsics = false;
    const PXR_NS::UsdAttribute intrinsics = lens.GetAttribute(PXR_NS::TfToken(kSceneLensAttrUseCameraIntrinsics));
    if (intrinsics && intrinsics.Get(&useCameraIntrinsics, time)) {
        sample->useCameraIntrinsics = useCameraIntrinsics;
    }
    PXR_NS::GfVec2i referenceSize(0, 0);
    const PXR_NS::UsdAttribute size = lens.GetAttribute(PXR_NS::TfToken(kSceneLensAttrReferenceSize));
    if (size && size.Get(&referenceSize, time)) {
        sample->referenceWidth = referenceSize[0];
        sample->referenceHeight = referenceSize[1];
    }
    float pixelAspectRatio = 1.f;
    const PXR_NS::UsdAttribute par = lens.GetAttribute(PXR_NS::TfToken(kSceneLensAttrPixelAspectRatio));
    if (par && par.Get(&pixelAspectRatio, time) && std::isfinite(pixelAspectRatio) && pixelAspectRatio > 0.f) {
        sample->pixelAspectRatio = pixelAspectRatio;
    }
    sample->active = hasModel;

    const double reference = referenceAspect(*sample);
    const double aperture = apertureAspect(geomCamera, time);
    if (aspectsDiffer(reference, aperture)) {
        *warning = "The reference size of the lens " + lens.GetPath().GetString() + " has an aspect ratio of " + std::to_string(reference)
            + ", but the aperture of " + camera.GetString() + " has " + std::to_string(aperture) + ": the lens fits the aperture horizontally.";
    }

    return true;
} // resolve

bool
modelParams(const LensSample& sample,
            const PXR_NS::UsdGeomCamera& camera,
            PXR_NS::UsdTimeCode time,
            const LensModels::Frame& frame,
            ParamValues* out,
            std::string* error)
{
    if (!sample.active) {
        *error = "There is no lens to build a model from.";

        return false;
    }
    ParamValues& params = *out;
    params = sample.params;
    const bool is3DE = (LensModelParams::k3DE & LensModelParams::modelBit(sample.model)) != 0;
    if (sample.useCameraIntrinsics && is3DE) {
        if (!camera) {
            *error = "The lens " + sample.lens.GetString() + " takes its intrinsics from a camera, but there is none.";

            return false;
        }
        float focalLength = 0.f;
        float horizontalAperture = 0.f;
        float verticalAperture = 0.f;
        float horizontalApertureOffset = 0.f;
        float verticalApertureOffset = 0.f;
        float focusDistance = 0.f;
        camera.GetFocalLengthAttr().Get(&focalLength, time);
        camera.GetHorizontalApertureAttr().Get(&horizontalAperture, time);
        camera.GetVerticalApertureAttr().Get(&verticalAperture, time);
        camera.GetHorizontalApertureOffsetAttr().Get(&horizontalApertureOffset, time);
        camera.GetVerticalApertureOffsetAttr().Get(&verticalApertureOffset, time);
        camera.GetFocusDistanceAttr().Get(&focusDistance, time);

        // Lens and filmback attributes are in tenths of a scene unit, focusDistance in scene units.
        const double metersPerUnit = PXR_NS::UsdGeomGetStageMetersPerUnit(camera.GetPrim().GetStage());
        const double tenthsToCm = 10. * metersPerUnit;
        const double unitsToCm = 100. * metersPerUnit;
        const double filmbackWidth = horizontalAperture * tenthsToCm;
        double filmbackHeight = verticalAperture * tenthsToCm;
        const double reference = referenceAspect(sample);
        if (aspectsDiffer(reference, apertureAspect(camera, time))) {
            filmbackHeight = filmbackWidth / reference;
        }
        const auto set = [&](LensModelParams::Param param, double value) {
            params[param] = { value, value };
        };
        set(LensModelParams::eParam3DEFocalLength, focalLength * tenthsToCm);
        set(LensModelParams::eParam3DEFilmbackWidth, filmbackWidth);
        set(LensModelParams::eParam3DEFilmbackHeight, filmbackHeight);
        // The aperture offset moves the film window off the lens axis, so the lens centre sits at
        // minus the offset from the window's centre.
        set(LensModelParams::eParam3DELensCenterOffsetX, -horizontalApertureOffset * tenthsToCm);
        set(LensModelParams::eParam3DELensCenterOffsetY, -verticalApertureOffset * tenthsToCm);
        set(LensModelParams::eParam3DEFocusDistance, focusDistance * unitsToCm);
    }

    if ((sample.model == LensModels::eModelPanoTools) && (sample.referenceWidth > 0) && (sample.referenceHeight > 0)) {
        const double referencePar = (sample.pixelAspectRatio > 0.) ? sample.pixelAspectRatio : 1.;
        const double framePar = (frame.par > 0.) ? frame.par : 1.;
        const double scaleX = (frame.x2 - frame.x1) / sample.referenceWidth;
        const double scaleY = scaleX * framePar / referencePar;
        // d shifts x and g shears x along y; e shifts y and t shears y along x.
        for (int d = 0; d < 2; ++d) {
            params[LensModelParams::eParamPanoToolsD][d] *= scaleX;
            params[LensModelParams::eParamPanoToolsG][d] *= scaleX;
            params[LensModelParams::eParamPanoToolsE][d] *= scaleY;
            params[LensModelParams::eParamPanoToolsT][d] *= scaleY;
        }
    }

    return true;
} // modelParams

bool
buildModel(const LensSample& sample,
           const PXR_NS::UsdGeomCamera& camera,
           PXR_NS::UsdTimeCode time,
           const LensModels::Frame& frame,
           LensModels::Model* model,
           std::string* error,
           ParamValues* paramsOut)
{
    ParamValues params;
    if (!modelParams(sample, camera, time, frame, &params, error)) {
        return false;
    }
    if (paramsOut) {
        *paramsOut = params;
    }
    *model = LensModelParams::buildModel(sample.model, frame, [&params](LensModelParams::Param param, int dimension) {
        return params[param][(dimension == 1) ? 1 : 0];
    });
    if (!model->valid) {
        *error = "The lens " + sample.lens.GetString() + " gives no valid " + LensModelParams::modelToken(sample.model) + " model: its parameters make a singular or non-finite mapping.";

        return false;
    }

    return true;
} // buildModel

bool
undistortedBounds(const LensModels::Model& model,
                  const LensModels::Frame& format,
                  Bounds* bounds,
                  std::string* error)
{
    const double width = format.x2 - format.x1;
    const double height = format.y2 - format.y1;
    if (!model.valid || !(width > 0.) || !(height > 0.) || !std::isfinite(width) || !std::isfinite(height)) {
        *error = "The format or the lens model is not valid.";

        return false;
    }
    Bounds box { 0., 0., 0., 0. };
    bool any = false;
    bool failed = false;
    const auto add = [&](double x, double y) {
        LensModels::Sample s;
        if (!model.map(LensModels::eDirectionUndistort, x, y, &s) || !std::isfinite(s.x) || !std::isfinite(s.y)) {
            failed = true;

            return;
        }
        if (!any) {
            box = { s.x, s.y, s.x, s.y };
            any = true;
        } else {
            box.x1 = std::min(box.x1, s.x);
            box.y1 = std::min(box.y1, s.y);
            box.x2 = std::max(box.x2, s.x);
            box.y2 = std::max(box.y2, s.y);
        }
    };
    const int columns = (int)std::ceil(width);
    const int rows = (int)std::ceil(height);
    for (int i = 0; i <= columns && !failed; ++i) {
        const double x = (i == columns) ? format.x2 : format.x1 + i;
        add(x, format.y1);
        add(x, format.y2);
    }
    for (int j = 1; j < rows && !failed; ++j) {
        const double y = format.y1 + j;
        add(format.x1, y);
        add(format.x2, y);
    }
    if (failed || !any) {
        *error = "The lens has no finite undistorted position for part of the format's edge.";

        return false;
    }
    *bounds = box;

    return true;
}
bool
authorLens(const PXR_NS::UsdStageRefPtr& stage,
           const PXR_NS::SdfPath& camera,
           const std::string& name,
           const LensValues& values,
           AddMode mode,
           std::string* error)
{
    if (!stage || !PXR_NS::UsdGeomCamera(stage->GetPrimAtPath(camera))) {
        *error = "The lens needs a camera on the stage.";

        return false;
    }
    PXR_NS::SdfPathVector existing;
    if (mode == eAddModeAppend) {
        existing = appendBaseTargets(stage->GetPrimAtPath(camera));
    }

    return authorLensOver(stage, camera, name, values, mode, existing, error);
}

bool
authorLensOver(const PXR_NS::UsdStageRefPtr& stage,
               const PXR_NS::SdfPath& camera,
               const std::string& name,
               const LensValues& values,
               AddMode mode,
               const std::vector<PXR_NS::SdfPath>& existingTargets,
               std::string* error)
{
    const char* const modelToken = values.hasModel ? LensModelParams::modelToken(values.model) : kSceneLensModelNone;
    const auto usesParam = [&values](LensModelParams::Param param) {
        return values.hasModel && LensModelParams::paramUsedBy(param, values.model);
    };
    const bool hasMap = !values.undistortMap.paths.empty() || !values.redistortMap.paths.empty();
    if (!stage || !camera.IsAbsolutePath() || !camera.IsPrimPath()) {
        *error = "The lens needs a camera path on a stage.";

        return false;
    }
    if (!PXR_NS::SdfPath::IsValidIdentifier(name)) {
        *error = "\"" + name + "\" is not a valid lens name.";

        return false;
    }
    if (!modelToken) {
        *error = "The lens model is not valid.";

        return false;
    }
    if (values.referenceWidth < 0 || values.referenceHeight < 0 || !std::isfinite(values.pixelAspectRatio) || values.pixelAspectRatio <= 0.) {
        *error = "The lens's reference size or pixel aspect ratio is not valid.";

        return false;
    }
    if (hasMap && (!mapTypeToken(values.mapType) || !std::isfinite(values.idistortScale))) {
        *error = "The lens's map type or IDistort scale is not valid.";

        return false;
    }
    for (const std::pair<const char*, const MapKeys*>& map : { std::make_pair(kSceneLensAttrUndistortMap, &values.undistortMap), std::make_pair(kSceneLensAttrRedistortMap, &values.redistortMap) }) {
        const MapKeys& keys = *map.second;
        if (!keys.times.empty() && keys.times.size() != keys.paths.size()) {
            *error = std::string("The keys of ") + map.first + " have " + std::to_string(keys.times.size()) + " times for " + std::to_string(keys.paths.size()) + " paths.";

            return false;
        }
        for (const std::string& path : keys.paths) {
            if (path.empty()) {
                *error = std::string("A path of ") + map.first + " is empty.";

                return false;
            }
        }
        for (double time : keys.times) {
            if (!std::isfinite(time)) {
                *error = std::string("A key time of ") + map.first + " is not finite.";

                return false;
            }
        }
    }
    for (const LensModelParams::ParamDef& def : LensModelParams::paramDefs()) {
        if (!usesParam(def.param)) {
            continue;
        }
        const ParamKeys& keys = values.params[def.param];
        if (!keys.times.empty() && keys.times.size() != keys.values.size()) {
            *error = std::string("The keys of ") + def.name + " have " + std::to_string(keys.times.size()) + " times for " + std::to_string(keys.values.size()) + " values.";

            return false;
        }
        for (const std::array<double, 2>& value : keys.values) {
            if (!std::isfinite(value[0]) || (def.dimensions == 2 && !std::isfinite(value[1]))) {
                *error = std::string("A value of ") + def.name + " is not finite.";

                return false;
            }
        }
        for (double time : keys.times) {
            if (!std::isfinite(time)) {
                *error = std::string("A key time of ") + def.name + " is not finite.";

                return false;
            }
        }
    }

    const PXR_NS::SdfPath lensPath = camera.AppendChild(PXR_NS::TfToken(name));
    const PXR_NS::UsdPrim existing = stage->GetPrimAtPath(lensPath);
    if (existing && !isLens(existing) && !existing.GetTypeName().IsEmpty()) {
        *error = lensPath.GetString() + " is not a " + kSceneLensTypeName + ".";

        return false;
    }
    const PXR_NS::UsdPrim cameraPrim = stage->OverridePrim(camera);
    if (!cameraPrim) {
        *error = "Could not author over " + camera.GetString() + ".";

        return false;
    }
    // DefinePrim would turn a camera that is only an over here into a typeless def, so the lens
    // is overridden and then given its specifier and type, leaving the camera as authored.
    const PXR_NS::UsdPrim lens = stage->OverridePrim(lensPath);
    if (!lens || !lens.SetSpecifier(PXR_NS::SdfSpecifierDef) || !lens.SetTypeName(lensTypeToken())) {
        *error = "Could not define " + lensPath.GetString() + ".";

        return false;
    }

    for (const LensModelParams::ParamDef& def : LensModelParams::paramDefs()) {
        const PXR_NS::TfToken attributeName(std::string(kSceneLensAttrParametersPrefix) + def.name);
        const PXR_NS::SdfValueTypeName type = def.dimensions == 2 ? PXR_NS::SdfValueTypeNames->Float2 : PXR_NS::SdfValueTypeNames->Float;
        PXR_NS::UsdAttribute attribute = lens.GetAttribute(attributeName);
        if (attribute) {
            attribute.Clear();
        }
        const ParamKeys& keys = values.params[def.param];
        if (!usesParam(def.param) || keys.values.empty()) {
            continue;
        }
        if (!attribute) {
            attribute = lens.CreateAttribute(attributeName, type, false);
        }
        const auto toValue = [&def](const std::array<double, 2>& value) {
            return def.dimensions == 2 ? PXR_NS::VtValue(PXR_NS::GfVec2f((float)value[0], (float)value[1])) : PXR_NS::VtValue((float)value[0]);
        };
        if (keys.times.empty()) {
            attribute.Set(toValue(keys.values[0]));
        } else {
            for (size_t i = 0; i < keys.times.size(); ++i) {
                attribute.Set(toValue(keys.values[i]), PXR_NS::UsdTimeCode(keys.times[i]));
            }
        }
    }

    const auto setUniform = [&lens](const char* attributeName, const PXR_NS::SdfValueTypeName& type, const PXR_NS::VtValue& value) {
        PXR_NS::UsdAttribute attribute = lens.CreateAttribute(PXR_NS::TfToken(attributeName), type, false, PXR_NS::SdfVariabilityUniform);

        return attribute && attribute.Set(value);
    };
    if (!setUniform(kSceneLensAttrModel, PXR_NS::SdfValueTypeNames->Token, PXR_NS::VtValue(PXR_NS::TfToken(modelToken)))
        || !setUniform(kSceneLensAttrUseCameraIntrinsics, PXR_NS::SdfValueTypeNames->Bool, PXR_NS::VtValue(values.useCameraIntrinsics))
        || !setUniform(kSceneLensAttrReferenceSize, PXR_NS::SdfValueTypeNames->Int2, PXR_NS::VtValue(PXR_NS::GfVec2i(values.referenceWidth, values.referenceHeight)))
        || !setUniform(kSceneLensAttrPixelAspectRatio, PXR_NS::SdfValueTypeNames->Float, PXR_NS::VtValue((float)values.pixelAspectRatio))) {
        *error = "Could not write the attributes of " + lensPath.GetString() + ".";

        return false;
    }

    for (const char* name : { kSceneLensAttrMapType, kSceneLensAttrIDistortScale, kSceneLensAttrUndistortMap, kSceneLensAttrRedistortMap }) {
        PXR_NS::UsdAttribute attribute = lens.GetAttribute(PXR_NS::TfToken(name));
        if (attribute) {
            attribute.Clear();
        }
    }
    bool mapsWritten = true;
    for (const std::pair<const char*, const MapKeys*>& map : { std::make_pair(kSceneLensAttrUndistortMap, &values.undistortMap), std::make_pair(kSceneLensAttrRedistortMap, &values.redistortMap) }) {
        const MapKeys& keys = *map.second;
        if (keys.paths.empty()) {
            continue;
        }
        const PXR_NS::UsdAttribute attribute = lens.CreateAttribute(PXR_NS::TfToken(map.first), PXR_NS::SdfValueTypeNames->Asset, false);
        if (!attribute) {
            mapsWritten = false;
            continue;
        }
        if (keys.times.empty()) {
            mapsWritten = attribute.Set(PXR_NS::SdfAssetPath(keys.paths[0])) && mapsWritten;
        } else {
            for (std::size_t i = 0; i < keys.times.size(); ++i) {
                mapsWritten = attribute.Set(PXR_NS::SdfAssetPath(keys.paths[i]), PXR_NS::UsdTimeCode(keys.times[i])) && mapsWritten;
            }
        }
    }
    if (hasMap) {
        mapsWritten = setUniform(kSceneLensAttrMapType, PXR_NS::SdfValueTypeNames->Token, PXR_NS::VtValue(PXR_NS::TfToken(mapTypeToken(values.mapType)))) && mapsWritten;
        mapsWritten = setUniform(kSceneLensAttrIDistortScale, PXR_NS::SdfValueTypeNames->Float, PXR_NS::VtValue((float)values.idistortScale)) && mapsWritten;
    }
    if (!mapsWritten) {
        *error = "Could not write the maps of " + lensPath.GetString() + ".";

        return false;
    }

    const PXR_NS::UsdRelationship lenses = cameraPrim.CreateRelationship(PXR_NS::TfToken(kSceneLensRelationship), true);
    PXR_NS::SdfPathVector targets;
    if (mode == eAddModeAppend) {
        targets = existingTargets;
    }
    if (std::find(targets.begin(), targets.end(), lensPath) == targets.end()) {
        targets.push_back(lensPath);
    }
    if (!lenses || !lenses.SetTargets(targets)) {
        *error = "Could not write " + std::string(kSceneLensRelationship) + " of " + camera.GetString() + ".";

        return false;
    }

    return true;
}
} // namespace SceneLens

NATRON_NAMESPACE_EXIT
