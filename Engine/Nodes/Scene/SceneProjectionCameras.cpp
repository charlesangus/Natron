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

#include "SceneProjectionCameras.h"

#include <set>
#include <string>
#include <vector>

#include <pxr/usd/usd/primRange.h>

#include "Engine/ContentHasher.h"
#include "Engine/Nodes/Scene/LiveTextureStore.h"
#include "Engine/Nodes/Scene/SceneLens.h"
#include "Engine/Nodes/Scene/SceneLensMapBake.h"
#include "Engine/Nodes/Scene/SceneLensMaps.h"
#include "Engine/Nodes/Scene/SceneLensSource.h"
#include "Engine/Nodes/Scene/USDProject3D.h"

NATRON_NAMESPACE_ENTER

namespace SceneProjectionCameras {
bool
transformMightVary(const PXR_NS::UsdPrim& prim)
{
    for (PXR_NS::UsdPrim p = prim; p && !p.IsPseudoRoot(); p = p.GetParent()) {
        const PXR_NS::UsdGeomXformable xformable(p);
        if (xformable && xformable.TransformMightBeTimeVarying()) {
            return true;
        }
    }

    return false;
}

namespace {
    bool
    attributeMightVary(const PXR_NS::UsdAttribute& attribute)
    {
        return attribute && attribute.ValueMightBeTimeVarying();
    }

    // Clip space x and y from -1..1 to 0..1 of the frame, w kept: (0, 0) at its bottom left.
    const PXR_NS::GfMatrix4d kClipToFrame(0.5, 0., 0., 0.,
                                          0., 0.5, 0., 0.,
                                          0., 0., 1., 0.,
                                          0.5, 0.5, 0., 1.);

    struct Projection {
        PXR_NS::SdfPath shader;
        // Empty for one value, authored as the default.
        std::vector<PXR_NS::UsdTimeCode> times;
        std::vector<PXR_NS::GfMatrix4d> worldToProjector;
        std::vector<PXR_NS::GfVec4f> origin;
        // The lens's undistort maps, empty without a lens; lensTimes empty for one map, authored as
        // the default.
        std::vector<PXR_NS::UsdTimeCode> lensTimes;
        std::vector<SceneLensMapBake::Request> lensMaps;
        std::vector<std::string> lensMapUris;
    };

    template <typename T>
    T
    getValue(const PXR_NS::UsdPrim& prim,
             const char* name,
             const T& fallback)
    {
        T value = fallback;
        const PXR_NS::UsdAttribute attribute = prim.GetAttribute(PXR_NS::TfToken(name));
        if (!attribute || !attribute.Get(&value)) {
            return fallback;
        }

        return value;
    }

    bool
    setProjection(const PXR_NS::SdfLayerRefPtr& layer,
                  const Projection& projection)
    {
        const PXR_NS::SdfPath material = projection.shader.GetParentPath();
        std::vector<std::vector<ShaderValue>> samples;
        for (std::size_t i = 0; i < projection.worldToProjector.size(); ++i) {
            samples.push_back(projectorValues(projection.worldToProjector[i], projection.origin[i]));
        }
        if (samples.empty()) {
            return false;
        }
        for (std::size_t v = 0; v < samples.front().size(); ++v) {
            const ShaderValue& value = samples.front()[v];
            const PXR_NS::SdfPrimSpecHandle owner = PXR_NS::SdfCreatePrimInLayer(layer, material.AppendChild(value.shader));
            const PXR_NS::SdfAttributeSpecHandle attribute = owner ? PXR_NS::SdfAttributeSpec::New(owner, "inputs:" + value.input.GetString(), value.type) : PXR_NS::SdfAttributeSpecHandle();
            if (!attribute) {
                return false;
            }
            if (projection.times.empty()) {
                if (!attribute->SetDefaultValue(value.value)) {
                    return false;
                }
                continue;
            }
            for (std::size_t i = 0; i < projection.times.size(); ++i) {
                layer->SetTimeSample(attribute->GetPath(), projection.times[i].GetValue(), samples[i][v].value);
            }
        }
        if (projection.lensMaps.empty()) {
            return true;
        }
        std::vector<PXR_NS::SdfAttributeSpecHandle> files;
        for (const PXR_NS::TfToken& name : lensMapTextures()) {
            const PXR_NS::SdfPrimSpecHandle texture = PXR_NS::SdfCreatePrimInLayer(layer, material.AppendChild(name));
            const PXR_NS::SdfAttributeSpecHandle file = texture ? PXR_NS::SdfAttributeSpec::New(texture, "inputs:file", PXR_NS::SdfValueTypeNames->Asset) : PXR_NS::SdfAttributeSpecHandle();
            if (!file) {
                return false;
            }
            files.push_back(file);
        }
        std::vector<std::vector<ShaderValue>> lensSamples;
        for (const SceneLensMapBake::Request& request : projection.lensMaps) {
            double scale[2];
            double translation[2];
            request.getUvTransform(scale, translation);
            lensSamples.push_back(lensMapValues(PXR_NS::GfVec4f((float)scale[0], (float)scale[1], (float)translation[0], (float)translation[1]), true));
        }
        std::vector<PXR_NS::SdfAttributeSpecHandle> lensInputs;
        for (const ShaderValue& value : lensSamples.front()) {
            const PXR_NS::SdfPrimSpecHandle owner = PXR_NS::SdfCreatePrimInLayer(layer, material.AppendChild(value.shader));
            const PXR_NS::SdfAttributeSpecHandle attribute = owner ? PXR_NS::SdfAttributeSpec::New(owner, "inputs:" + value.input.GetString(), value.type) : PXR_NS::SdfAttributeSpecHandle();
            if (!attribute) {
                return false;
            }
            lensInputs.push_back(attribute);
        }
        for (std::size_t i = 0; i < projection.lensMaps.size(); ++i) {
            const PXR_NS::VtValue uri(PXR_NS::SdfAssetPath(projection.lensMapUris[i]));
            for (const PXR_NS::SdfAttributeSpecHandle& file : files) {
                if (projection.lensTimes.empty()) {
                    if (!file->SetDefaultValue(uri)) {
                        return false;
                    }
                } else {
                    layer->SetTimeSample(file->GetPath(), projection.lensTimes[i].GetValue(), uri);
                }
            }
            for (std::size_t v = 0; v < lensInputs.size(); ++v) {
                if (projection.lensTimes.empty()) {
                    if (!lensInputs[v]->SetDefaultValue(lensSamples[i][v].value)) {
                        return false;
                    }
                } else {
                    layer->SetTimeSample(lensInputs[v]->GetPath(), projection.lensTimes[i].GetValue(), lensSamples[i][v].value);
                }
            }
        }

        return true;
    }

    /*
     * The coverage of the lens map of the projection shader prim, as USDProject3D finds it: with
     * crop off, the plate's texture at every time its plateTransform is authored at.
     */
    SceneLensMapBake::Coverage
    getLensCoverage(const PXR_NS::UsdPrim& prim)
    {
        SceneLensMapBake::Coverage coverage;
        const PXR_NS::UsdShadeShader shader(prim);
        const PXR_NS::UsdShadeInput cropInput = shader ? shader.GetInput(PXR_NS::TfToken("crop")) : PXR_NS::UsdShadeInput();
        int crop = 1;
        if (!cropInput || !cropInput.Get(&crop) || crop) {
            return coverage;
        }
        const PXR_NS::UsdShadeInput window = shader.GetInput(PXR_NS::TfToken(kUSDProject3DInputPlateTransform));
        if (!window) {
            return coverage;
        }
        std::vector<double> times;
        window.GetAttr().GetTimeSamples(&times);
        const auto add = [&coverage](const PXR_NS::GfVec4f& transform) {
            const double scale[2] = { transform[0], transform[1] };
            const double translation[2] = { transform[2], transform[3] };
            coverage.unite(SceneLensMapBake::makeCoverage(false, scale, translation));
        };
        PXR_NS::GfVec4f transform;
        if (times.empty()) {
            if (window.Get(&transform)) {
                add(transform);
            }
        }
        for (double time : times) {
            if (window.Get(&transform, PXR_NS::UsdTimeCode(time))) {
                add(transform);
            }
        }

        return coverage;
    }

    /**
     * @brief The undistort maps of the lens the shader prim's kUSDProject3DAttrLens names on camera,
     * read at times (one map when it does not vary); none when the lens is None or passes the
     * image through, or the plate's format is not recorded. frames holds the frames of times, empty
     * for the default time. False, with *error set, when the lens cannot be resolved, its map
     * cannot be made, or maps it has in place of a model are not loaded, those being in *pending,
     * where pendingKeys, the load keys of what it holds, keeps each load once.
     **/
    bool
    resolveLensMaps(const PXR_NS::UsdStageRefPtr& stage,
                    const PXR_NS::UsdPrim& prim,
                    const std::string& camera,
                    int fitMode,
                    const std::vector<PXR_NS::UsdTimeCode>& times,
                    const PXR_NS::VtDoubleArray& frames,
                    const LiveTextureSourceList& liveTextures,
                    Projection* projection,
                    std::vector<SceneLensMaps::Request>* pending,
                    std::set<std::string>* pendingKeys,
                    std::string* error)
    {
        const auto fail = [projection]() {
            projection->lensMaps.clear();
            projection->lensMapUris.clear();

            return false;
        };
        const PXR_NS::TfToken lensId = getValue<PXR_NS::TfToken>(prim, kUSDProject3DAttrLens, PXR_NS::TfToken());
        const PXR_NS::GfVec4i bounds = getValue<PXR_NS::GfVec4i>(prim, kUSDProject3DAttrLensFormat, PXR_NS::GfVec4i(0));
        const double par = getValue<double>(prim, kUSDProject3DAttrLensPixelAspect, 1.);
        const RectI format(bounds[0], bounds[1], bounds[2], bounds[3]);
        if (lensId.IsEmpty() || (lensId.GetString() == SceneLensSource::noneLensId()) || format.isNull() || !(par > 0.)) {
            return true;
        }
        const LensModels::Frame frame = { (double)format.x1, (double)format.y1, (double)format.x2, (double)format.y2, par };
        const SceneLensMapBake::Coverage coverage = getLensCoverage(prim);
        std::vector<SceneLensMaps::Request> missing;
        std::set<std::string> missingKeys;
        std::string previousKey;
        LensModels::Frame previousFrame = frame;
        bool varies = false;
        for (std::size_t i = 0; i < times.size(); ++i) {
            SceneLensSource::Resolved resolved;
            SceneLensSource::resolveOnStage(stage, camera, lensId.GetString(), times[i], frame, fitMode, &resolved);
            if (resolved.status == SceneLensSource::Resolved::eStatusError) {
                *error = resolved.message;

                return fail();
            }
            SceneLensMapBake::Request request;
            if (resolved.status == SceneLensSource::Resolved::eStatusMaps) {
                resolved.maps.frame = (i < frames.size()) ? frames[i] : 0.;
                const std::string key = SceneLensMaps::getLoadKey(resolved.maps);
                if (!projection->lensMaps.empty() && (key == previousKey) && (resolved.frame == previousFrame)) {
                    const SceneLensMapBake::Request same = projection->lensMaps.back();
                    const std::string sameUri = projection->lensMapUris.back();
                    projection->lensMaps.push_back(same);
                    projection->lensMapUris.push_back(sameUri);
                    continue;
                }
                if (missingKeys.count(key)) {
                    continue;
                }
                resolved.maps.liveTextures = liveTextures;
                const SceneLensMapBake::MapLookup lookup = SceneLensMapBake::findMapRequest(resolved.maps, resolved.frame, frame, &request, error);
                if (lookup == SceneLensMapBake::eMapLookupFailed) {
                    return fail();
                }
                if (lookup == SceneLensMapBake::eMapLookupNotLoaded) {
                    // Every frame's map is asked for at once, so that one round of loads is enough.
                    missing.push_back(resolved.maps);
                    missingKeys.insert(key);
                    continue;
                }
                previousKey = key;
                previousFrame = resolved.frame;
                request.coverage = coverage;
            } else if (resolved.status != SceneLensSource::Resolved::eStatusModel) {
                // A lens's model and whether the camera has one never animate, but a map can end.
                if (!projection->lensMaps.empty() || !missing.empty()) {
                    *error = "The lens has no map at some of the frames.";

                    return fail();
                }
                break;
            } else if (!SceneLensMapBake::makeRequest(resolved.model, format, par, coverage, &request, error)) {
                return fail();
            }
            const std::string uri = SceneLensMapBake::getUri(request);
            varies = varies || (!projection->lensMapUris.empty() && (uri != projection->lensMapUris.front()));
            projection->lensMaps.push_back(request);
            projection->lensMapUris.push_back(uri);
        }
        if (!missing.empty()) {
            if (pending) {
                for (const SceneLensMaps::Request& maps : missing) {
                    if (pendingKeys->insert(SceneLensMaps::getLoadKey(maps)).second) {
                        pending->push_back(maps);
                    }
                }
            }
            *error = "The lens's map has not been loaded yet.";

            return fail();
        }
        if (projection->lensMaps.empty()) {
            return true;
        }
        if (varies) {
            projection->lensTimes = times;
        } else {
            projection->lensMaps.resize(1);
            projection->lensMapUris.resize(1);
        }

        return true;
    }

} // anonymous namespace

std::string
cyclesProjectorDot(int component)
{
    return std::string("CyclesProjectorDot") + "XYZW"[component & 3];
}

std::string
cyclesProjectorOffset(int component)
{
    return std::string("CyclesProjectorOffset") + "XYZW"[component & 3];
}

std::string
cyclesFrameColumn(int column)
{
    return "CyclesFrameColumn" + std::to_string(column);
}

std::string
moonRayProjectorDot(int component)
{
    return std::string("MoonRayProjectorDot") + "XYZW"[component & 3];
}

std::string
moonRayProjectorOffset(int component)
{
    return std::string("MoonRayProjectorOffset") + "XYZW"[component & 3];
}

std::string
moonRayFrameReader(int part)
{
    return "MoonRayFramePart" + std::to_string(part);
}

std::vector<ShaderValue>
projectorValues(const PXR_NS::GfMatrix4d& worldToProjector,
                const PXR_NS::GfVec4f& origin)
{
    const PXR_NS::TfToken surface(kUSDProject3DShaderName);
    std::vector<ShaderValue> values = {
        { surface, PXR_NS::TfToken(kUSDProject3DInputWorldToProjector), PXR_NS::SdfValueTypeNames->Matrix4d, PXR_NS::VtValue(worldToProjector) },
        { surface, PXR_NS::TfToken(kUSDProject3DInputProjectorOrigin), PXR_NS::SdfValueTypeNames->Float4, PXR_NS::VtValue(origin) },
    };
    // Row vectors: component k of p * worldToProjector is p's dot with column k plus row 3's k.
    for (int k = 0; k < 4; ++k) {
        const PXR_NS::GfVec3f column((float)worldToProjector[0][k], (float)worldToProjector[1][k], (float)worldToProjector[2][k]);
        values.push_back({ PXR_NS::TfToken(cyclesProjectorDot(k)), PXR_NS::TfToken("vector2"), PXR_NS::SdfValueTypeNames->Vector3f, PXR_NS::VtValue(column) });
        values.push_back({ PXR_NS::TfToken(cyclesProjectorOffset(k)), PXR_NS::TfToken("value2"), PXR_NS::SdfValueTypeNames->Float, PXR_NS::VtValue((float)worldToProjector[3][k]) });
        values.push_back({ PXR_NS::TfToken(moonRayProjectorDot(k)), PXR_NS::TfToken("op2"), PXR_NS::SdfValueTypeNames->Color3f, PXR_NS::VtValue(column) });
        values.push_back({ PXR_NS::TfToken(moonRayProjectorOffset(k)), PXR_NS::TfToken("op2"), PXR_NS::SdfValueTypeNames->Color3f, PXR_NS::VtValue(PXR_NS::GfVec3f((float)worldToProjector[3][k])) });
    }
    // origin.xyz - P * origin.w, toward the camera's position or along its view when orthographic.
    const PXR_NS::TfToken toward(kSceneProjectionCyclesToward);
    values.push_back({ toward, PXR_NS::TfToken("vector2"), PXR_NS::SdfValueTypeNames->Vector3f, PXR_NS::VtValue(PXR_NS::GfVec3f(-origin[3])) });
    values.push_back({ toward, PXR_NS::TfToken("vector3"), PXR_NS::SdfValueTypeNames->Vector3f, PXR_NS::VtValue(PXR_NS::GfVec3f(origin[0], origin[1], origin[2])) });
    const PXR_NS::TfToken moonRayToward(kSceneProjectionMoonRayToward);
    values.push_back({ moonRayToward, PXR_NS::TfToken("op1_factor"), PXR_NS::SdfValueTypeNames->Float, PXR_NS::VtValue(-origin[3]) });
    values.push_back({ moonRayToward, PXR_NS::TfToken("op2"), PXR_NS::SdfValueTypeNames->Color3f, PXR_NS::VtValue(PXR_NS::GfVec3f(origin[0], origin[1], origin[2])) });

    return values;
}

std::vector<ShaderValue>
plateValues(const PXR_NS::GfVec4f& plateTransform)
{
    const PXR_NS::TfToken window(kSceneProjectionCyclesPlateTransform);

    return {
        { PXR_NS::TfToken(kUSDProject3DShaderName), PXR_NS::TfToken(kUSDProject3DInputPlateTransform), PXR_NS::SdfValueTypeNames->Float4, PXR_NS::VtValue(plateTransform) },
        { window, PXR_NS::TfToken("vector2"), PXR_NS::SdfValueTypeNames->Vector3f, PXR_NS::VtValue(PXR_NS::GfVec3f(plateTransform[0], plateTransform[1], 0.f)) },
        { window, PXR_NS::TfToken("vector3"), PXR_NS::SdfValueTypeNames->Vector3f, PXR_NS::VtValue(PXR_NS::GfVec3f(plateTransform[2], plateTransform[3], 0.f)) },
        { PXR_NS::TfToken(kSceneProjectionMoonRayPlateScale), PXR_NS::TfToken("op2"), PXR_NS::SdfValueTypeNames->Color3f, PXR_NS::VtValue(PXR_NS::GfVec3f(plateTransform[0], plateTransform[1], 0.f)) },
        { PXR_NS::TfToken(kSceneProjectionMoonRayPlateOffset), PXR_NS::TfToken("op2"), PXR_NS::SdfValueTypeNames->Color3f, PXR_NS::VtValue(PXR_NS::GfVec3f(plateTransform[2], plateTransform[3], 0.f)) },
    };
}

std::vector<ShaderValue>
lensMapValues(const PXR_NS::GfVec4f& lensMapTransform,
              bool enabled)
{
    const float f = enabled ? 1.f : 0.f;
    const PXR_NS::TfToken surface(kUSDProject3DShaderName);
    const PXR_NS::TfToken window(kSceneProjectionCyclesLensMapTransform);
    const PXR_NS::TfToken valid(kSceneProjectionCyclesLensMapValid);
    const PXR_NS::GfVec3f scale(lensMapTransform[0], lensMapTransform[1], 0.f);
    const PXR_NS::GfVec3f offset(lensMapTransform[2], lensMapTransform[3], 0.f);

    return {
        { surface, PXR_NS::TfToken(kUSDProject3DInputLensMapTransform), PXR_NS::SdfValueTypeNames->Float4, PXR_NS::VtValue(lensMapTransform) },
        { surface, PXR_NS::TfToken(kUSDProject3DInputHasLensMap), PXR_NS::SdfValueTypeNames->Int, PXR_NS::VtValue(enabled ? 1 : 0) },
        { window, PXR_NS::TfToken("vector2"), PXR_NS::SdfValueTypeNames->Vector3f, PXR_NS::VtValue(scale) },
        { window, PXR_NS::TfToken("vector3"), PXR_NS::SdfValueTypeNames->Vector3f, PXR_NS::VtValue(offset) },
        { PXR_NS::TfToken(kSceneProjectionCyclesLensMapSelect), PXR_NS::TfToken("vector2"), PXR_NS::SdfValueTypeNames->Vector3f, PXR_NS::VtValue(PXR_NS::GfVec3f(f, f, 0.f)) },
        { valid, PXR_NS::TfToken("value2"), PXR_NS::SdfValueTypeNames->Float, PXR_NS::VtValue(f) },
        { valid, PXR_NS::TfToken("value3"), PXR_NS::SdfValueTypeNames->Float, PXR_NS::VtValue(1.f - f) },
        { PXR_NS::TfToken(kSceneProjectionMoonRayLensMapScale), PXR_NS::TfToken("op2"), PXR_NS::SdfValueTypeNames->Color3f, PXR_NS::VtValue(scale) },
        { PXR_NS::TfToken(kSceneProjectionMoonRayLensMapOffset), PXR_NS::TfToken("op2"), PXR_NS::SdfValueTypeNames->Color3f, PXR_NS::VtValue(offset) },
        { PXR_NS::TfToken(kSceneProjectionMoonRayLensMapSelect), PXR_NS::TfToken("op2"), PXR_NS::SdfValueTypeNames->Color3f, PXR_NS::VtValue(PXR_NS::GfVec3f(f, f, 0.f)) },
        { PXR_NS::TfToken(kSceneProjectionMoonRayLensMapUse), PXR_NS::TfToken("op2"), PXR_NS::SdfValueTypeNames->Color3f, PXR_NS::VtValue(PXR_NS::GfVec3f(f)) },
        { PXR_NS::TfToken(kSceneProjectionMoonRayLensMapValid), PXR_NS::TfToken("op2"), PXR_NS::SdfValueTypeNames->Color3f, PXR_NS::VtValue(PXR_NS::GfVec3f(1.f - f)) },
    };
}

std::vector<PXR_NS::TfToken>
lensMapTextures()
{
    return { PXR_NS::TfToken(kUSDProject3DLensMapTextureName), PXR_NS::TfToken(kSceneProjectionCyclesLensMapTexture), PXR_NS::TfToken(kSceneProjectionMoonRayLensMapTexture) };
}

std::string
frameColumnPrimvar(const std::string& framePrimvar,
                   int column)
{
    return framePrimvar + "Column" + std::to_string(column);
}

PXR_NS::VtVec4fArray
frameColumn(const PXR_NS::GfMatrix4d& frame,
            int column)
{
    PXR_NS::GfVec4f value((float)frame[0][column], (float)frame[1][column], (float)frame[2][column], (float)frame[3][column]);
    if (column < 3) {
        value[column] -= 1.f;
    }

    return PXR_NS::VtVec4fArray(1, value);
}

std::string
moonRayFramePrimvar(const std::string& framePrimvar,
                    int part)
{
    return framePrimvar + "MoonRay" + std::to_string(part);
}

std::string
cyclesReferencePresentPrimvar(const std::string& referencePrimvar)
{
    // Not under the reference points' own prefix, which names the per-vertex primvars only.
    const std::string prefix("natronReferencePoints");
    const std::string hold = (referencePrimvar.compare(0, prefix.size(), prefix) == 0) ? referencePrimvar.substr(prefix.size()) : referencePrimvar;

    return "natronReferencePresent" + hold;
}

PXR_NS::GfVec3f
moonRayFramePart(const PXR_NS::GfMatrix4d& frame,
                 int part)
{
    if (part >= 3) {
        return PXR_NS::GfVec3f((float)frame[3][0], (float)frame[3][1], (float)frame[3][2]);
    }
    PXR_NS::GfVec3f value((float)frame[0][part], (float)frame[1][part], (float)frame[2][part]);
    value[part] -= 1.f;

    return value;
}

bool
cameraMightVary(const PXR_NS::UsdGeomCamera& camera)
{
    return transformMightVary(camera.GetPrim())
        || attributeMightVary(camera.GetProjectionAttr())
        || attributeMightVary(camera.GetFocalLengthAttr())
        || attributeMightVary(camera.GetHorizontalApertureAttr())
        || attributeMightVary(camera.GetVerticalApertureAttr())
        || attributeMightVary(camera.GetHorizontalApertureOffsetAttr())
        || attributeMightVary(camera.GetVerticalApertureOffsetAttr())
        || attributeMightVary(camera.GetClippingRangeAttr());
}

bool
computeProjector(const PXR_NS::UsdStageRefPtr& stage,
                 const PXR_NS::SdfPath& cameraPath,
                 PXR_NS::UsdTimeCode time,
                 double aspect,
                 HydraRender::FitModeEnum fit,
                 PXR_NS::GfMatrix4d* worldToProjector,
                 PXR_NS::GfVec4f* origin,
                 std::string* errorMessage,
                 PXR_NS::GfMatrix4d* cameraToWorld)
{
    PXR_NS::GfFrustum frustum;
    if (!HydraRender::cameraFrustum(stage, cameraPath, time, aspect, fit, &frustum, errorMessage)) {
        return false;
    }
    if (cameraToWorld) {
        *cameraToWorld = frustum.ComputeViewInverse();
    }
    *worldToProjector = frustum.ComputeViewMatrix() * frustum.ComputeProjectionMatrix() * kClipToFrame;
    if (frustum.GetProjectionType() == PXR_NS::GfFrustum::Orthographic) {
        const PXR_NS::GfVec3d back = -frustum.ComputeViewDirection();
        *origin = PXR_NS::GfVec4f((float)back[0], (float)back[1], (float)back[2], 0.f);
    } else {
        const PXR_NS::GfVec3d position = frustum.GetPosition();
        *origin = PXR_NS::GfVec4f((float)position[0], (float)position[1], (float)position[2], 1.f);
    }

    return true;
}

U64
resolve(const PXR_NS::UsdStageRefPtr& stage,
        const PXR_NS::SdfLayerRefPtr& layer,
        std::vector<Unresolved>* unresolved,
        LiveTextureSourceList* lensMaps,
        U64 skipIfDigest,
        const LiveTextureSourceList& liveTextures,
        std::vector<SceneLensMaps::Request>* pendingLensMaps)
{
    if (!stage || !layer) {
        return 0;
    }
    const PXR_NS::TfToken cameraName(kUSDProject3DAttrCamera);
    const double timeCodesPerSecond = stage->GetTimeCodesPerSecond();
    std::vector<Projection> projections;
    std::set<std::string> pendingLensKeys;
    for (const PXR_NS::UsdPrim& prim : stage->Traverse()) {
        const PXR_NS::UsdAttribute cameraAttribute = prim.GetAttribute(cameraName);
        std::string camera;
        if (!cameraAttribute || !cameraAttribute.Get(&camera) || camera.empty()) {
            continue;
        }
        const PXR_NS::SdfPath cameraPath = PXR_NS::SdfPath::IsValidPathString(camera) ? PXR_NS::SdfPath(camera) : PXR_NS::SdfPath();
        const PXR_NS::UsdGeomCamera usdCamera = cameraPath.IsAbsolutePath() ? PXR_NS::UsdGeomCamera(stage->GetPrimAtPath(cameraPath)) : PXR_NS::UsdGeomCamera();
        if (!usdCamera) {
            if (unresolved) {
                unresolved->push_back(Unresolved { prim.GetPath(), camera, std::string() });
            }
            continue;
        }
        const double aspect = getValue<double>(prim, kUSDProject3DAttrCameraAspect, 1.);
        const int fitValue = getValue<int>(prim, kUSDProject3DAttrCameraFit, (int)HydraRender::eFitModeFill);
        const HydraRender::FitModeEnum fit = (fitValue == (int)HydraRender::eFitModeHorizontal) ? HydraRender::eFitModeHorizontal : (fitValue == (int)HydraRender::eFitModeVertical) ? HydraRender::eFitModeVertical
                                                                                                                                                                                     : HydraRender::eFitModeFill;
        const PXR_NS::VtDoubleArray frames = getValue<PXR_NS::VtDoubleArray>(prim, kUSDProject3DAttrCameraFrames, PXR_NS::VtDoubleArray());
        const double framesPerSecond = getValue<double>(prim, kUSDProject3DAttrCameraFramesPerSecond, 0.);
        const auto toTime = [timeCodesPerSecond, framesPerSecond](double frame) {
            return PXR_NS::UsdTimeCode((framesPerSecond > 0.) ? frame * timeCodesPerSecond / framesPerSecond : frame);
        };

        Projection projection;
        projection.shader = prim.GetPath();
        std::vector<PXR_NS::UsdTimeCode> readTimes;
        if (frames.empty()) {
            readTimes.push_back(PXR_NS::UsdTimeCode::Default());
        } else if ((frames.size() == 1) || !cameraMightVary(usdCamera)) {
            readTimes.push_back(toTime(frames[0]));
        } else {
            for (double frame : frames) {
                projection.times.push_back(toTime(frame));
            }
            readTimes = projection.times;
        }
        bool ok = true;
        for (const PXR_NS::UsdTimeCode& time : readTimes) {
            PXR_NS::GfMatrix4d matrix;
            PXR_NS::GfVec4f origin;
            std::string error;
            if (!computeProjector(stage, cameraPath, time, aspect, fit, &matrix, &origin, &error)) {
                ok = false;
                break;
            }
            projection.worldToProjector.push_back(matrix);
            projection.origin.push_back(origin);
        }
        if (!ok) {
            if (unresolved) {
                unresolved->push_back(Unresolved { prim.GetPath(), camera, std::string() });
            }
            continue;
        }
        std::vector<PXR_NS::UsdTimeCode> lensTimes;
        if (frames.empty()) {
            lensTimes.push_back(PXR_NS::UsdTimeCode::Default());
        } else {
            for (double frame : frames) {
                lensTimes.push_back(toTime(frame));
            }
        }
        std::string lensError;
        if (!resolveLensMaps(stage, prim, cameraPath.GetString(), fitValue, lensTimes, frames, liveTextures, &projection, pendingLensMaps, &pendingLensKeys, &lensError)) {
            if (unresolved) {
                unresolved->push_back(Unresolved { prim.GetPath(), camera, lensError.empty() ? std::string("The lens could not be resolved.") : lensError });
            }
            continue;
        }
        if (lensMaps && !projection.lensMaps.empty()) {
            const std::vector<double> lensFrames = projection.lensTimes.empty() ? std::vector<double>() : std::vector<double>(frames.begin(), frames.end());
            lensMaps->push_back(SceneLensMapBake::makeSource(lensFrames, projection.lensMaps));
        }
        projections.push_back(std::move(projection));
    }
    if (projections.empty()) {
        return 0;
    }
    ContentHasher hasher;
    hasher.appendDouble(timeCodesPerSecond);
    for (const Projection& projection : projections) {
        hasher.appendString(projection.shader.GetString());
        hasher.appendU64(projection.times.size());
        for (const PXR_NS::UsdTimeCode& time : projection.times) {
            hasher.appendDouble(time.GetValue());
        }
        hasher.appendU64(projection.worldToProjector.size());
        for (std::size_t i = 0; i < projection.worldToProjector.size(); ++i) {
            hasher.appendBytes(projection.worldToProjector[i].GetArray(), 16 * sizeof(double));
            hasher.appendBytes(projection.origin[i].GetArray(), 4 * sizeof(float));
        }
        hasher.appendU64(projection.lensTimes.size());
        for (const PXR_NS::UsdTimeCode& time : projection.lensTimes) {
            hasher.appendDouble(time.GetValue());
        }
        hasher.appendU64(projection.lensMapUris.size());
        for (const std::string& uri : projection.lensMapUris) {
            hasher.appendString(uri);
        }
    }
    const U64 digest = hasher.finalize();
    if (digest == skipIfDigest) {
        return digest;
    }
    // The samples are in the stage's time codes, which the layer's own rate keeps unscaled.
    layer->SetTimeCodesPerSecond(timeCodesPerSecond);
    for (const Projection& projection : projections) {
        setProjection(layer, projection);
    }

    return digest;
} // resolve
} // namespace SceneProjectionCameras

NATRON_NAMESPACE_EXIT
