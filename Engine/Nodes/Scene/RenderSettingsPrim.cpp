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

#include "RenderSettingsPrim.h"

#include <algorithm>
#include <cmath>
#include <set>

#include <pxr/imaging/hd/tokens.h>
#include <pxr/usd/usdRender/product.h>
#include <pxr/usd/usdRender/var.h>

#include "Engine/Nodes/Scene/CyclesAovs.h"
#include "Engine/Nodes/Scene/DelegateSupport.h"
#include "Engine/Nodes/Scene/MoonRayAovs.h"
#include "Engine/Nodes/Scene/RenderDelegates.h"
#include "Engine/Nodes/Scene/RenderSettingsKnobs.h"

PXR_NAMESPACE_USING_DIRECTIVE

NATRON_NAMESPACE_ENTER

namespace {
bool
startsWithNamespace(const std::string& name,
                    const std::string& ns)
{
    return (name.size() > ns.size() + 1) && (name.compare(0, ns.size(), ns) == 0) && (name[ns.size()] == ':');
}

// The keys the delegate declares and the curated groups bind, and the Hydra keys it reads without
// declaring them, with the type each is sent as.
std::map<std::string, VtValue>
knownKeys(const std::string& rendererId)
{
    std::map<std::string, VtValue> keys;

    // Storm's skydome and Natron Utility's misses read it from the delegate's settings, though neither
    // declares such a setting.
    if (RenderDelegates::isStorm(rendererId) || (rendererId == kRenderDelegateUtilityId)) {
        keys[HdRenderSettingsTokens->domeLightCameraVisibility.GetString()] = VtValue(true);
    }
    if (const RenderSettingsKnobs::Curated* curated = RenderSettingsKnobs::curatedFor(rendererId)) {
        for (const RenderSettingsKnobs::CuratedSetting& c : curated->settings) {
            keys[c.key] = c.defaultValue;
        }
    }
    for (const RenderSettingsKnobs::Descriptor& d : RenderSettingsKnobs::descriptors(rendererId)) {
        keys[d.key] = d.defaultValue;
    }

    return keys;
}

// The attributes that name a key Natron sets itself or keeps off, in each of the renderer's namespaces.
std::set<std::string>
reservedAttributes(const std::string& rendererId)
{
    std::set<std::string> attributes;
    const RenderSettingsKnobs::Curated* curated = RenderSettingsKnobs::curatedFor(rendererId);

    if (!curated) {
        return attributes;
    }
    std::vector<std::string> keys = curated->excludedKeys;
    for (const std::pair<std::string, std::string>& disabled : curated->disabledKeys) {
        keys.push_back(disabled.first);
    }
    for (const RenderSettingsKnobs::CuratedSetting& s : curated->settings) {
        // A locked menu or follower still sends the value Natron picked for it, so only the rest are kept off.
        if (!s.disabledReason.empty() && s.follows.empty() && s.choices.empty()) {
            keys.push_back(s.key);
        }
    }
    const std::vector<std::string> spaces = RenderSettingsPrim::namespaces(rendererId);
    for (const std::string& key : keys) {
        for (const std::string& ns : spaces) {
            attributes.insert(startsWithNamespace(key, ns) ? key : ns + ":" + key);
        }
    }

    return attributes;
}
} // anon namespace

namespace RenderSettingsPrim {
std::vector<std::string>
namespaces(const std::string& rendererId)
{
    std::vector<std::string> out = RenderSettingsKnobs::declaredNamespaces(rendererId);

    if (!out.empty()) {
        return out;
    }
    if (CyclesAovs::isCycles(rendererId)) {
        out.push_back("cycles");
    } else if (MoonRayAovs::isMoonRay(rendererId)) {
        out.push_back("moonray");
    } else if (RenderDelegates::isStorm(rendererId)) {
        out.push_back("storm");
    } else {
        out.push_back(RenderSettingsKnobs::scriptPrefix(rendererId));
    }

    return out;
}

std::string
attributeName(const std::string& rendererId,
              const std::string& key)
{
    const std::vector<std::string> spaces = namespaces(rendererId);

    for (const std::string& ns : spaces) {
        if (startsWithNamespace(key, ns)) {
            return key;
        }
    }

    return spaces.front() + ":" + key;
}

std::string
keyFromAttribute(const std::string& rendererId,
                 const std::string& attributeName)
{
    for (const std::string& ns : namespaces(rendererId)) {
        if (!startsWithNamespace(attributeName, ns)) {
            continue;
        }
        const std::map<std::string, VtValue> keys = knownKeys(rendererId);
        const std::string bare = attributeName.substr(ns.size() + 1);
        if (!keys.count(attributeName) && keys.count(bare)) {
            return bare;
        }

        return attributeName;
    }

    return std::string();
}

Values
settings(const UsdPrim& prim,
         const std::string& rendererId,
         UsdTimeCode time)
{
    Values out;

    if (!prim) {
        return out;
    }
    TfTokenVector spaces;
    for (const std::string& ns : namespaces(rendererId)) {
        spaces.push_back(TfToken(ns));
    }
    const std::map<std::string, VtValue> keys = knownKeys(rendererId);
    const std::set<std::string> reserved = reservedAttributes(rendererId);
    // UsdRenderComputeNamespacedSettings reads default values only, so each attribute, including
    // one with time samples alone, is read again at time.
    std::map<std::string, VtValue> found;
    for (const std::pair<const std::string, VtValue>& entry : UsdRenderComputeNamespacedSettings(prim, spaces)) {
        found[entry.first] = entry.second;
    }
    for (const UsdAttribute& attribute : prim.GetAuthoredAttributes()) {
        VtValue atTime;
        if (!keyFromAttribute(rendererId, attribute.GetName().GetString()).empty() && attribute.Get(&atTime, time) && !atTime.IsEmpty()) {
            found[attribute.GetName().GetString()] = atTime;
        }
    }
    for (const std::pair<const std::string, VtValue>& entry : found) {
        const std::string key = keyFromAttribute(rendererId, entry.first);
        if (key.empty() || reserved.count(entry.first)) {
            continue;
        }
        VtValue value = entry.second;
        std::map<std::string, VtValue>::const_iterator declared = keys.find(key);
        if ((declared != keys.end()) && !declared->second.IsEmpty() && (value.GetType() != declared->second.GetType())) {
            const VtValue cast = VtValue::CastToTypeOf(value, declared->second);
            if (!cast.IsEmpty()) {
                value = cast;
            }
        }
        out[key] = value;
    }

    return out;
}

UsdRenderSettings
activePrim(const UsdStageRefPtr& stage,
           const std::string& overridePath,
           std::string* errorMessage)
{
    if (!stage) {
        return UsdRenderSettings();
    }
    std::string path = overridePath;
    std::string from = "The chosen settings prim";
    if (path.empty()) {
        if (!stage->HasAuthoredMetadata(UsdRenderTokens->renderSettingsPrimPath) || !stage->GetMetadata(UsdRenderTokens->renderSettingsPrimPath, &path) || path.empty()) {
            return UsdRenderSettings();
        }
        from = "The stage's renderSettingsPrimPath";
    }
    UsdRenderSettings settings;
    if (SdfPath::IsValidPathString(path)) {
        settings = UsdRenderSettings(stage->GetPrimAtPath(SdfPath(path)));
    }
    if (!settings || !settings.GetPrim().IsA<UsdRenderSettings>()) {
        if (errorMessage) {
            *errorMessage = from + " " + path + " is not a RenderSettings prim of the scene.";
        }

        return UsdRenderSettings();
    }

    return settings;
}

StandardAttributes
standardAttributes(const UsdRenderSettings& settings)
{
    StandardAttributes out;

    if (!settings) {
        return out;
    }
    SdfPathVector targets;
    if (settings.GetCameraRel().GetForwardedTargets(&targets) && !targets.empty()) {
        out.camera = targets.front();
    }
    (void)settings.GetResolutionAttr().Get(&out.resolution);
    (void)settings.GetPixelAspectRatioAttr().Get(&out.pixelAspectRatio);
    (void)settings.GetAspectRatioConformPolicyAttr().Get(&out.aspectRatioConformPolicy);
    (void)settings.GetDataWindowNDCAttr().Get(&out.dataWindowNDC);
    (void)settings.GetDisableMotionBlurAttr().Get(&out.disableMotionBlur);
    (void)settings.GetDisableDepthOfFieldAttr().Get(&out.disableDepthOfField);

    // A product's authored values override the settings prim's, as UsdRenderComputeSpec does;
    // aovRequests refuses products that disagree, so the first one with vars speaks for all.
    const UsdStagePtr stage = settings.GetPrim().GetStage();
    SdfPathVector productPaths;
    (void)settings.GetProductsRel().GetForwardedTargets(&productPaths);
    for (const SdfPath& path : productPaths) {
        const UsdRenderProduct product(stage->GetPrimAtPath(path));
        SdfPathVector vars;
        if (!product || !product.GetOrderedVarsRel().GetForwardedTargets(&vars) || vars.empty()) {
            continue;
        }
        // An authored but empty camera relationship keeps the settings prim's camera, as in
        // UsdRenderComputeSpec: only a target overrides it.
        SdfPathVector cameras;
        if (product.GetCameraRel().GetForwardedTargets(&cameras) && !cameras.empty()) {
            out.camera = cameras.front();
        }
        const auto overrideWith = [](const UsdAttribute& attribute, auto* value) {
            if (attribute.HasAuthoredValue()) {
                (void)attribute.Get(value);
            }
        };
        overrideWith(product.GetResolutionAttr(), &out.resolution);
        overrideWith(product.GetPixelAspectRatioAttr(), &out.pixelAspectRatio);
        overrideWith(product.GetAspectRatioConformPolicyAttr(), &out.aspectRatioConformPolicy);
        overrideWith(product.GetDataWindowNDCAttr(), &out.dataWindowNDC);
        overrideWith(product.GetDisableMotionBlurAttr(), &out.disableMotionBlur);
        overrideWith(product.GetDisableDepthOfFieldAttr(), &out.disableDepthOfField);
        break;
    }

    return out;
}

bool
rendererFor(const UsdPrim& prim,
            std::string* rendererId,
            std::string* errorMessage)
{
    rendererId->clear();
    const UsdAttribute attribute = prim ? prim.GetAttribute(TfToken(kRenderSettingsPrimRendererAttribute)) : UsdAttribute();
    TfToken id;
    if (!attribute || !attribute.HasAuthoredValue() || !attribute.Get(&id) || id.IsEmpty()) {
        return true;
    }
    RenderDelegates::Delegate delegate;
    if (!RenderDelegates::find(id.GetString(), &delegate)) {
        *errorMessage = "The render settings prim " + prim.GetPath().GetString() + " names the renderer " + id.GetString() + " in " kRenderSettingsPrimRendererAttribute ", which is not installed: no Hydra render delegate of "
                                                                                                                             "that name is on the plug-in path.";

        return false;
    }
    *rendererId = id.GetString();

    return true;
}

VtDictionary
outputSettings(const AovRequest& request)
{
    static const std::string driverPrefix = "driver:parameters:aov:";
    VtDictionary out;

    for (const std::pair<const std::string, VtValue>& entry : request.settings) {
        if (!startsWithNamespace(entry.first, "natron")) {
            out[entry.first] = entry.second;
        }
    }
    for (const std::pair<const std::string, VtValue>& entry : request.settings) {
        if ((entry.first.compare(0, driverPrefix.size(), driverPrefix) == 0) && (entry.first.size() > driverPrefix.size())) {
            const std::string key = "parameters:" + entry.first.substr(driverPrefix.size());
            if (!out.count(key)) {
                out[key] = entry.second;
            }
        }
    }
    out["sourceName"] = VtValue(request.sourceName);
    out["sourceType"] = VtValue(request.sourceType);
    if (!request.dataType.IsEmpty()) {
        out["dataType"] = VtValue(request.dataType);
    }

    return out;
}

bool
isForAnotherDelegate(const std::string& aovName,
                     const std::string& rendererId)
{
    const std::string::size_type colon = aovName.find(':');

    if ((colon == std::string::npos) || (colon == 0)) {
        return false;
    }
    const std::string ns = aovName.substr(0, colon);
    if ((ns == "primvars") || (ns == "lpe")) {
        return false;
    }
    for (const std::string& own : namespaces(rendererId)) {
        if (ns == own) {
            return false;
        }
    }
    std::set<std::string> others = { "cycles", "moonray", "storm" };
    for (const RenderDelegates::Delegate& d : RenderDelegates::list()) {
        others.insert(RenderSettingsKnobs::scriptPrefix(d.id));
    }

    return others.count(ns) > 0;
}

std::string
withoutOwnNamespace(const std::string& aovName,
                    const std::string& rendererId)
{
    const std::string::size_type colon = aovName.find(':');

    if ((colon == std::string::npos) || (colon == 0) || (colon + 1 == aovName.size())) {
        return aovName;
    }
    const std::vector<std::string> own = namespaces(rendererId);
    if (std::find(own.begin(), own.end(), aovName.substr(0, colon)) == own.end()) {
        return aovName;
    }

    return aovName.substr(colon + 1);
}

std::string
delegateAovName(const std::string& aovName,
                const std::string& rendererId)
{
    const std::string bare = withoutOwnNamespace(aovName, rendererId);

    if (bare == aovName) {
        return aovName;
    }
    const std::vector<std::string> available = DelegateSupport::availableAovs(rendererId);
    if ((std::find(available.begin(), available.end(), aovName) == available.end()) && (std::find(available.begin(), available.end(), bare) != available.end())) {
        return bare;
    }

    return aovName;
}

bool
aovRequests(const UsdRenderSettings& prim,
            const std::string& rendererId,
            UsdTimeCode time,
            AovRequests* out,
            std::string* error)
{
    out->requests.clear();
    out->rejected.clear();
    out->warning.clear();
    if (!prim) {
        return true;
    }
    TfTokenVector spaces;
    for (const std::string& ns : namespaces(rendererId)) {
        spaces.push_back(TfToken(ns));
    }
    for (const char* ns : { "driver", "parameters", "natron" }) {
        spaces.push_back(TfToken(ns));
    }
    const UsdRenderSpec spec = UsdRenderComputeSpec(prim, spaces);
    const UsdRenderSpec::Product* first = nullptr;
    for (const UsdRenderSpec::Product& product : spec.products) {
        if (product.renderVarIndices.empty()) {
            continue;
        }
        if (!first) {
            first = &product;
        } else if ((product.cameraPath != first->cameraPath) || (product.resolution != first->resolution)) {
            *error = "The render products " + first->renderProductPath.GetString() + " and " + product.renderProductPath.GetString() + " of " + prim.GetPath().GetString() + " differ in camera or resolution, which one render cannot give both. Give them the same camera and resolution, or split them across settings prims.";

            return false;
        } else {
            std::vector<std::string> differ;
            if (product.pixelAspectRatio != first->pixelAspectRatio) {
                differ.push_back("pixel aspect ratio");
            }
            if (product.aspectRatioConformPolicy != first->aspectRatioConformPolicy) {
                differ.push_back("aspect ratio conform policy");
            }
            if (product.dataWindowNDC != first->dataWindowNDC) {
                differ.push_back("data window");
            }
            if (product.disableMotionBlur != first->disableMotionBlur) {
                differ.push_back("motion blur");
            }
            if (product.disableDepthOfField != first->disableDepthOfField) {
                differ.push_back("depth of field");
            }
            if (!differ.empty()) {
                std::string what;
                for (std::size_t i = 0; i < differ.size(); ++i) {
                    what += (i == 0) ? "" : (i + 1 == differ.size()) ? " and "
                                                                     : ", ";
                    what += differ[i];
                }
                const std::string warning = "The render product " + product.renderProductPath.GetString() + " differs from " + first->renderProductPath.GetString() + " in " + what + ": the render takes " + first->renderProductPath.GetString() + "'s.";
                out->warning = out->warning.empty() ? warning : out->warning + "\n" + warning;
            }
        }
    }
    std::set<SdfPath> seen;
    std::set<TfToken> names;
    for (const UsdRenderSpec::Product& product : spec.products) {
        for (std::size_t index : product.renderVarIndices) {
            if (index >= spec.renderVars.size()) {
                continue;
            }
            const UsdRenderSpec::RenderVar& var = spec.renderVars[index];
            if (!seen.insert(var.renderVarPath).second) {
                continue;
            }
            const UsdRenderVar schema(prim.GetPrim().GetStage()->GetPrimAtPath(var.renderVarPath));
            std::string name;
            if (var.sourceName.empty()) {
                out->rejected.push_back({ var.renderVarPath, "it has no sourceName" });
                continue;
            } else if (var.sourceType == UsdRenderTokens->intrinsic) {
                out->rejected.push_back({ var.renderVarPath, "its sourceType is intrinsic, which no Hydra delegate renders" });
                continue;
            } else if (var.sourceType == UsdRenderTokens->primvar) {
                name = startsWithNamespace(var.sourceName, "primvars") ? var.sourceName : "primvars:" + var.sourceName;
            } else if (var.sourceType == UsdRenderTokens->lpe) {
                name = startsWithNamespace(var.sourceName, "lpe") ? var.sourceName : "lpe:" + var.sourceName;
            } else {
                name = var.sourceName;
            }
            if (isForAnotherDelegate(name, rendererId)) {
                continue;
            }
            AovRequest request;
            request.path = var.renderVarPath;
            request.name = TfToken(name);
            request.sourceName = var.sourceName;
            request.sourceType = var.sourceType;
            if (!names.insert(request.name).second) {
                out->rejected.push_back({ var.renderVarPath, "another RenderVar already asks for the AOV " + name });
                continue;
            }
            if (schema && schema.GetDataTypeAttr().HasAuthoredValue()) {
                request.dataType = var.dataType;
            }
            request.settings = var.namespacedSettings;
            // UsdRenderComputeSpec reads default values only.
            if (schema) {
                for (const UsdAttribute& attribute : schema.GetPrim().GetAuthoredAttributes()) {
                    const std::string attributeName = attribute.GetName().GetString();
                    bool inSpace = false;
                    for (const TfToken& ns : spaces) {
                        inSpace = inSpace || startsWithNamespace(attributeName, ns.GetString());
                    }
                    VtValue atTime;
                    if (inSpace && attribute.Get(&atTime, time) && !atTime.IsEmpty()) {
                        request.settings[attributeName] = atTime;
                    }
                }
            }
            VtDictionary::const_iterator layer = request.settings.find(kRenderVarLayerAttribute);
            if ((layer != request.settings.end()) && layer->second.IsHolding<std::string>()) {
                request.layer = layer->second.UncheckedGet<std::string>();
            } else if ((layer != request.settings.end()) && layer->second.IsHolding<TfToken>()) {
                request.layer = layer->second.UncheckedGet<TfToken>().GetString();
            }
            out->requests.push_back(request);
        }
    }

    return true;
}

SdfPathVector
domeLights(const UsdStageRefPtr& stage)
{
    SdfPathVector domes;

    if (!stage) {
        return domes;
    }
    static const TfToken domeLight1("DomeLight_1");
    for (const UsdPrim& prim : stage->Traverse()) {
        if (prim.IsA<UsdLuxDomeLight>() || (prim.GetTypeName() == domeLight1)) {
            domes.push_back(prim.GetPath());
        }
    }

    return domes;
}

bool
domeLightCameraVisibility(const UsdStageRefPtr& stage,
                          const SdfPathVector& domes,
                          UsdTimeCode time)
{
    if (!stage) {
        return true;
    }
    static const TfToken attributeName(kLightVisibleInPrimaryRayAttribute);
    for (const SdfPath& path : domes) {
        const UsdPrim prim = stage->GetPrimAtPath(path);
        const UsdAttribute attribute = prim ? prim.GetAttribute(attributeName) : UsdAttribute();
        bool visible = true;
        if (attribute && attribute.Get(&visible, time) && !visible) {
            return false;
        }
    }

    return true;
}

Values
transparentBackground(const std::string& rendererId)
{
    Values out;
    const auto add = [&out, &rendererId](const std::string& key,
                                         bool value) {
        out[keyFromAttribute(rendererId, attributeName(rendererId, key))] = VtValue(value);
    };

    if (CyclesAovs::isCycles(rendererId)) {
        add("cycles:background:transparent", true);
    } else if (RenderDelegates::isStorm(rendererId) || (rendererId == kRenderDelegateUtilityId)) {
        add(HdRenderSettingsTokens->domeLightCameraVisibility.GetString(), false);
    }

    return out;
}

bool
dataWindowPixels(const GfVec4f& ndc,
                 const GfVec2i& resolution,
                 PixelRect* rect,
                 std::string* errorMessage)
{
    if ((resolution[0] <= 0) || (resolution[1] <= 0) || !(ndc[2] > ndc[0]) || !(ndc[3] > ndc[1])) {
        if (errorMessage) {
            *errorMessage = "Data Window is empty: (" + std::to_string(ndc[0]) + ", " + std::to_string(ndc[1]) + ", " + std::to_string(ndc[2]) + ", " + std::to_string(ndc[3]) + ") at " + std::to_string(resolution[0]) + " x " + std::to_string(resolution[1]);
        }

        return false;
    }
    // An edge a float's rounding leaves a hair off a whole pixel (0.1f of 100) is on it.
    const double snap = 1e-4;
    const auto lower = [snap](double v) { return (int)std::floor(v + snap); };
    const auto upper = [snap](double v) { return (int)std::ceil(v - snap); };

    rect->xmin = lower((double)ndc[0] * resolution[0]);
    rect->ymin = lower((double)ndc[1] * resolution[1]);
    rect->xmax = upper((double)ndc[2] * resolution[0]);
    rect->ymax = upper((double)ndc[3] * resolution[1]);

    return true;
}

GfFrustum
narrowFrustum(const GfFrustum& full,
              const GfVec2i& resolution,
              const PixelRect& rect)
{
    GfFrustum out = full;
    const GfRange2d window = full.GetWindow();
    const GfVec2d lo = window.GetMin();
    const GfVec2d size = window.GetSize();
    const double w = resolution[0];
    const double h = resolution[1];

    out.SetWindow(GfRange2d(GfVec2d(lo[0] + size[0] * (rect.xmin / w), lo[1] + size[1] * (rect.ymin / h)),
                            GfVec2d(lo[0] + size[0] * (rect.xmax / w), lo[1] + size[1] * (rect.ymax / h))));

    return out;
}

bool
narrowToDataWindow(const GfFrustum& full,
                   const GfVec4f& ndc,
                   const GfVec2i& resolution,
                   PixelRect* rect,
                   GfFrustum* narrowed,
                   std::string* errorMessage)
{
    if (!dataWindowPixels(ndc, resolution, rect, errorMessage)) {
        return false;
    }
    *narrowed = narrowFrustum(full, resolution, *rect);

    return true;
}

void
addDomeLightCameraVisibility(const UsdStageRefPtr& stage,
                             const SdfPathVector& domes,
                             UsdTimeCode time,
                             Values* settings)
{
    (*settings)[HdRenderSettingsTokens->domeLightCameraVisibility.GetString()] = VtValue(domeLightCameraVisibility(stage, domes, time));
}
} // namespace RenderSettingsPrim

NATRON_NAMESPACE_EXIT
