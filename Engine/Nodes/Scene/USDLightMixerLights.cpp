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

#include "USDLightMixerLights.h"

#include <set>

#include <pxr/usd/usdLux/meshLightAPI.h>

#include "Engine/Nodes/Scene/SceneOps.h"

NATRON_NAMESPACE_ENTER

namespace USDLightMixerLights {
namespace {
    // Inactive lights keep their rows, so the walk cannot require active (nor loaded, which an inactive prim never is).
    PXR_NS::Usd_PrimFlagsPredicate
    listPredicate()
    {
        return PXR_NS::UsdTraverseInstanceProxies(PXR_NS::Usd_PrimFlagsPredicate(PXR_NS::UsdPrimIsDefined && !PXR_NS::UsdPrimIsAbstract));
    }

    template <typename T>
    void
    readInto(const PXR_NS::UsdAttribute& attribute,
             PXR_NS::UsdTimeCode time,
             T* value)
    {
        T read;
        if (attribute && attribute.Get(&read, time)) {
            *value = read;
        }
    }

    void
    readNumber(const PXR_NS::UsdAttribute& attribute,
               PXR_NS::UsdTimeCode time,
               double* value)
    {
        float read = 0.f;
        if (attribute && attribute.Get(&read, time)) {
            *value = read;
        }
    }
} // anonymous namespace

bool
isLight(const PXR_NS::UsdPrim& prim)
{
    return prim && prim.HasAPI<PXR_NS::UsdLuxLightAPI>();
}

LightMixerValues
readValues(const PXR_NS::UsdPrim& prim,
           PXR_NS::UsdTimeCode time)
{
    LightMixerValues values;

    if (!prim) {
        return values;
    }
    values.active = prim.IsActive();
    const PXR_NS::UsdGeomImageable imageable(prim);
    if (imageable) {
        PXR_NS::TfToken visibility;
        readInto(imageable.GetVisibilityAttr(), time, &visibility);
        if (!visibility.IsEmpty()) {
            values.visibility = visibility.GetString();
        }
    }
    const PXR_NS::UsdLuxLightAPI light(prim);
    readNumber(light.GetIntensityAttr(), time, &values.intensity);
    readNumber(light.GetExposureAttr(), time, &values.exposure);
    PXR_NS::GfVec3f color(1.f, 1.f, 1.f);
    readInto(light.GetColorAttr(), time, &color);
    for (int i = 0; i < 3; ++i) {
        values.color[i] = color[i];
    }
    readInto(light.GetEnableColorTemperatureAttr(), time, &values.enableColorTemperature);
    readNumber(light.GetColorTemperatureAttr(), time, &values.colorTemperature);
    readNumber(light.GetDiffuseAttr(), time, &values.diffuse);
    readNumber(light.GetSpecularAttr(), time, &values.specular);
    readInto(light.GetNormalizeAttr(), time, &values.normalize);

    return values;
}

bool
selectLights(const PXR_NS::UsdStageRefPtr& stage,
             const std::string& pattern,
             std::vector<PXR_NS::SdfPath>* paths,
             std::string* errorMessage,
             std::vector<std::string>* warnings)
{
    paths->clear();
    if (!stage) {
        return true;
    }
    std::vector<PXR_NS::SdfPath> matches;
    if (!SceneOps::selectPrimsWithPredicate(stage, pattern, &matches, errorMessage, listPredicate(), warnings)) {
        return false;
    }
    for (const PXR_NS::SdfPath& path : matches) {
        if (isLight(stage->GetPrimAtPath(path))) {
            paths->push_back(path);
        }
    }

    return true;
}

bool
selectGroupMembers(const PXR_NS::UsdStageRefPtr& stage,
                   const std::string& includes,
                   const std::string& excludes,
                   std::vector<PXR_NS::SdfPath>* members,
                   std::string* errorMessage,
                   std::vector<std::string>* warnings)
{
    members->clear();
    std::vector<PXR_NS::SdfPath> included;
    std::vector<PXR_NS::SdfPath> excluded;
    if (!selectLights(stage, includes, &included, errorMessage, warnings) || !selectLights(stage, excludes, &excluded, errorMessage, warnings)) {
        return false;
    }
    const std::set<PXR_NS::SdfPath> left(excluded.begin(), excluded.end());
    for (const PXR_NS::SdfPath& path : included) {
        if (!left.count(path)) {
            members->push_back(path);
        }
    }

    return true;
}

bool
isOnStage(const PXR_NS::UsdStageRefPtr& stage,
          const PXR_NS::SdfPath& path)
{
    if (!stage) {
        return false;
    }
    const PXR_NS::UsdPrim prim = stage->GetPrimAtPath(path);
    if (prim) {
        return isLight(prim);
    }
    for (PXR_NS::SdfPath parent = path.GetParentPath(); !parent.IsEmpty() && (parent != PXR_NS::SdfPath::AbsoluteRootPath()); parent = parent.GetParentPath()) {
        const PXR_NS::UsdPrim above = stage->GetPrimAtPath(parent);
        if (above) {
            return above.HasAuthoredPayloads() && !above.IsLoaded();
        }
    }

    return false;
}

bool
collectLights(const PXR_NS::UsdStageRefPtr& stage,
              const std::string& pattern,
              PXR_NS::UsdTimeCode time,
              std::vector<LightMixerRow>* rows,
              std::string* errorMessage)
{
    rows->clear();
    std::vector<PXR_NS::SdfPath> paths;
    if (!selectLights(stage, pattern, &paths, errorMessage)) {
        return false;
    }
    rows->reserve(paths.size());
    for (const PXR_NS::SdfPath& path : paths) {
        const PXR_NS::UsdPrim prim = stage->GetPrimAtPath(path);
        LightMixerRow row;
        row.path = path.GetString();
        row.typeName = prim.GetTypeName().GetString();
        if (prim.HasAPI<PXR_NS::UsdLuxMeshLightAPI>()) {
            row.typeName = row.typeName.empty() ? std::string("MeshLight") : row.typeName + " (MeshLight)";
        }
        row.instanceProxy = prim.IsInstanceProxy();
        row.values = readValues(prim, time);
        rows->push_back(row);
    }

    return true;
}
} // namespace USDLightMixerLights

NATRON_NAMESPACE_EXIT
