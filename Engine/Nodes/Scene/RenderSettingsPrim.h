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

#ifndef Engine_Nodes_Scene_RenderSettingsPrim_h
#define Engine_Nodes_Scene_RenderSettingsPrim_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <map>
#include <string>
#include <vector>

#include "Engine/Nodes/Scene/UsdIncludes.h"

// The attribute of a UsdRenderSettings prim naming the Hydra renderer plug-in (e.g.
// "HdCyclesPlugin") that renders it by default. No delegate's namespace is "natron", so it is
// never sent to a delegate.
#define kRenderSettingsPrimRendererAttribute "natron:renderer"

// The attribute of a RenderVar naming the Natron layer its AOV renders to.
#define kRenderVarLayerAttribute "natron:layer"

// The light attribute saying whether camera rays see the light. Un-namespaced: usdImaging hands a
// light data source the prim attribute of the name a delegate asks for, mapping only UsdLux's own
// inputs to their "inputs:" names, and Cycles asks for visibleInPrimaryRay.
#define kLightVisibleInPrimaryRayAttribute "visibleInPrimaryRay"

NATRON_NAMESPACE_ENTER

/**
 * @brief Reads a UsdRenderSettings prim for a Hydra render delegate: the delegate's settings
 * are the prim's attributes in the delegate's namespaces, which the host sends through
 * SetRenderSetting, as neither Cycles' nor MoonRay's delegate reads render settings prims.
 *
 * A delegate setting key that starts with one of the renderer's namespaces and a colon
 * ("cycles:samples") is its attribute name; any other key ("debug") is prefixed with the first
 * namespace ("moonray:debug").
 **/
namespace RenderSettingsPrim {
typedef std::map<std::string, PXR_NS::VtValue> Values;

/**
 * @brief The namespaces of the renderer's attributes: what its delegate returns from
 * GetRenderSettingsNamespaces(), or, when that is empty, "cycles", "moonray" or "storm" for
 * those delegates and RenderSettingsKnobs::scriptPrefix() for any other.
 **/
std::vector<std::string> namespaces(const std::string& rendererId);

std::string attributeName(const std::string& rendererId,
                          const std::string& key);

/**
 * @brief The delegate key the attribute holds: the name itself, or the name without its
 * namespace when the delegate declares (or curates) the key that way, or when it is a Hydra key
 * the delegate reads undeclared ("storm:domeLightCameraVisibility" holds
 * "domeLightCameraVisibility"). Empty when the attribute is in none of the renderer's namespaces.
 **/
std::string keyFromAttribute(const std::string& rendererId,
                             const std::string& attributeName);

/**
 * @brief The renderer's settings prim authors, by delegate key, valued at time: the attributes
 * UsdRenderComputeNamespacedSettings() finds in the renderer's namespaces. A value whose type
 * differs from the type the delegate declares is cast to it when it can be. Keys the renderer's
 * curated group excludes or disables are left out: Natron sets those itself or keeps them off.
 **/
Values settings(const PXR_NS::UsdPrim& prim,
                const std::string& rendererId,
                PXR_NS::UsdTimeCode time);

/**
 * @brief The stage's active render settings prim: the one at overridePath when it is not empty,
 * else the one the stage's renderSettingsPrimPath metadata names. Invalid when neither names one,
 * with *errorMessage set when a path names no UsdRenderSettings prim.
 **/
PXR_NS::UsdRenderSettings activePrim(const PXR_NS::UsdStageRefPtr& stage,
                                     const std::string& overridePath,
                                     std::string* errorMessage);

// The UsdRenderSettingsBase attributes a render takes from the prim.
struct StandardAttributes {
    // Empty when the camera relationship has no target.
    PXR_NS::SdfPath camera;
    PXR_NS::GfVec2i resolution = PXR_NS::GfVec2i(2048, 1080);
    float pixelAspectRatio = 1.f;
    PXR_NS::TfToken aspectRatioConformPolicy;
    PXR_NS::GfVec4f dataWindowNDC = PXR_NS::GfVec4f(0.f, 0.f, 1.f, 1.f);
    bool disableMotionBlur = false;
    bool disableDepthOfField = false;
};

// The prim's values, the schema's fallbacks for those it does not author. The first product
// with RenderVars overrides each value it authors.
StandardAttributes standardAttributes(const PXR_NS::UsdRenderSettings& settings);

// A whole-pixel rectangle in Natron's bottom-up pixels; xmax and ymax are one past the last pixel.
struct PixelRect {
    int xmin = 0;
    int ymin = 0;
    int xmax = 0;
    int ymax = 0;

    int width() const { return xmax - xmin; }
    int height() const { return ymax - ymin; }
};

/**
 * @brief The smallest whole-pixel rectangle enclosing the data window ndc (xmin, ymin, xmax, ymax;
 * origin lower-left, y up, 0 to 1 spanning the resolution) in the conformed frame. Values outside
 * 0 to 1 give a rectangle reaching past the resolution. False with *errorMessage ("Data Window is
 * empty" naming the values) when the window or the resolution has no area.
 **/
bool dataWindowPixels(const PXR_NS::GfVec4f& ndc,
                      const PXR_NS::GfVec2i& resolution,
                      PixelRect* rect,
                      std::string* errorMessage) WARN_UNUSED_RETURN;

/**
 * @brief The frustum whose window covers only the pixels of rect of a full frame of resolution
 * rendered with full, so that its pixels line up with the full render. Works for orthographic and
 * perspective frustums: the window lies on the near plane and is narrowed linearly.
 **/
PXR_NS::GfFrustum narrowFrustum(const PXR_NS::GfFrustum& full,
                                const PXR_NS::GfVec2i& resolution,
                                const PixelRect& rect);

/**
 * @brief dataWindowPixels() and narrowFrustum() together: the rectangle to render and its
 * frustum. False with *errorMessage set when the data window is empty.
 **/
bool narrowToDataWindow(const PXR_NS::GfFrustum& full,
                        const PXR_NS::GfVec4f& ndc,
                        const PXR_NS::GfVec2i& resolution,
                        PixelRect* rect,
                        PXR_NS::GfFrustum* narrowed,
                        std::string* errorMessage) WARN_UNUSED_RETURN;

/**
 * @brief The renderer the prim's natron:renderer attribute names. True with *rendererId empty when
 * it authors none; false with *errorMessage naming the id when no Hydra renderer plug-in has it.
 **/
bool rendererFor(const PXR_NS::UsdPrim& prim,
                 std::string* rendererId,
                 std::string* errorMessage);

// One RenderVar of the prim's products, as the renderer is asked for it.
struct AovRequest {
    PXR_NS::SdfPath path;
    // The AOV name the delegate is given: the raw sourceName, "primvars:<name>" or "lpe:<expr>".
    PXR_NS::TfToken name;
    std::string sourceName;
    PXR_NS::TfToken sourceType;
    // Empty when the var authors none: the schema's fallback (color3f) says nothing of the AOV.
    PXR_NS::TfToken dataType;
    // The var's natron:layer, empty when it authors none.
    std::string layer;
    // The var's attributes in the renderer's namespaces, "driver", "parameters" and "natron", at the time asked for.
    PXR_NS::VtDictionary settings;
};

// A var no request is made of, and why.
struct RejectedVar {
    PXR_NS::SdfPath path;
    std::string reason;
};

struct AovRequests {
    std::vector<AovRequest> requests;
    std::vector<RejectedVar> rejected;
    // Names the products that differ from the first one with vars in what the render takes from that one only.
    std::string warning;
};

/**
 * @brief The RenderVars of every RenderProduct of the settings prim (UsdRenderComputeSpec), each
 * once however many products order it, in the order the products first name them. A var with the
 * intrinsic sourceType, or no sourceName, is rejected. A var whose sourceName is in the namespace
 * of a delegate other than rendererId ("moonray:..." for Cycles) is left out without a word: the
 * checklist authors vars for every delegate. False with *error set when two products differ in
 * camera or resolution, which one render cannot give both. Products that differ in pixel aspect
 * ratio, aspect ratio conform policy, data window, motion blur or depth of field render with the
 * first one's, and out->warning says so.
 **/
bool aovRequests(const PXR_NS::UsdRenderSettings& prim,
                 const std::string& rendererId,
                 PXR_NS::UsdTimeCode time,
                 AovRequests* out,
                 std::string* error) WARN_UNUSED_RETURN;

/**
 * @brief The aovSettings of the request's AOV descriptor: its "driver:parameters:aov:" and
 * "parameters:" attributes and those in the renderer's namespaces as they are, each
 * "driver:parameters:aov:<name>" also as "parameters:<name>" when the var authors no such
 * attribute (the key a delegate such as MoonRay's reads), and its sourceName, sourceType and
 * authored dataType. The "natron:" attributes are Natron's own and are left out.
 **/
PXR_NS::VtDictionary outputSettings(const AovRequest& request);

/**
 * @brief Whether the AOV name is in the namespace of a Hydra delegate other than rendererId's.
 * "primvars:" and "lpe:" names, and names in no namespace, go to every delegate.
 **/
bool isForAnotherDelegate(const std::string& aovName,
                          const std::string& rendererId) WARN_UNUSED_RETURN;

// The AOV name after rendererId's own namespace ("ao" of "cycles:ao" for Cycles), else aovName.
std::string withoutOwnNamespace(const std::string& aovName,
                                const std::string& rendererId) WARN_UNUSED_RETURN;

/**
 * @brief The name rendererId's delegate knows the AOV aovName by: the name after rendererId's own
 * namespace when the delegate lists that name and not aovName (a checklist tick of Cycles' normal
 * is authored as cycles:normal, which Cycles calls normal), else aovName.
 **/
std::string delegateAovName(const std::string& aovName,
                            const std::string& rendererId) WARN_UNUSED_RETURN;

/**
 * @brief The paths of the stage's active dome lights (DomeLight and DomeLight_1), outside
 * instance prototypes. It visits every prim, so a caller keeps the result until the stage is edited.
 **/
PXR_NS::SdfPathVector domeLights(const PXR_NS::UsdStageRefPtr& stage);

/**
 * @brief The domeLightCameraVisibility render setting the domes call for: false when any of them
 * authors kLightVisibleInPrimaryRayAttribute false at time, else true. A dome's own attribute
 * hides it from no delegate: Storm draws its sky by this setting, and UsdImagingGLEngine writes the
 * setting into each dome's light data source as cameraVisibility.
 **/
bool domeLightCameraVisibility(const PXR_NS::UsdStageRefPtr& stage,
                               const PXR_NS::SdfPathVector& domes,
                               PXR_NS::UsdTimeCode time);

/**
 * @brief The renderer's settings, by delegate key, that hide the domes and the world background from
 * the camera, so that the background renders with zero alpha while the domes still light the scene.
 * Empty for a renderer with no such setting.
 **/
Values transparentBackground(const std::string& rendererId);

/**
 * @brief Sets domeLightCameraVisibility in *settings to domeLightCameraVisibility(). Always set,
 * true included, so that an engine kept across edits shows a dome again once none hides it.
 **/
void addDomeLightCameraVisibility(const PXR_NS::UsdStageRefPtr& stage,
                                  const PXR_NS::SdfPathVector& domes,
                                  PXR_NS::UsdTimeCode time,
                                  Values* settings);
} // namespace RenderSettingsPrim

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Scene_RenderSettingsPrim_h
