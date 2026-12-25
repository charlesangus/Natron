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

#ifndef Engine_Nodes_Scene_USDLightFilter_h
#define Engine_Nodes_Scene_USDLightFilter_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <map>
#include <mutex>
#include <string>
#include <vector>

#include "Engine/EngineFwd.h"
#include "Engine/Nodes/NativeEffectBase.h"
#include "Engine/Nodes/Scene/PrimSelector.h"
#include "Engine/Nodes/Scene/SceneNodeKnobs.h"

// Free of USD: NativeRegistryAll.inc includes every node header into translation units that keep
// Py_LIMITED_API, which USD's headers cannot be compiled under.

#define PLUGINID_NATRON_USDLIGHTFILTER "USDLightFilter"

#define kUSDLightFilterParamType "type"

#define kUSDLightFilterParamIncludes "includes"
#define kUSDLightFilterParamExcludes "excludes"

#define kUSDLightFilterGroupTransform "transformGroup"

#define kUSDLightFilterTypeLightFilterID "lightFilter"

NATRON_NAMESPACE_ENTER

struct SceneLayerEdit;

/**
 * @brief Authors a light filter prim as a scene source. The Type picks what is authored; the
 * generic Light Filter is a UsdLuxLightFilter, which has no inputs of its own. Each other type is
 * a MoonRay light filter class of moonray_lightfilters.json, authored as a UsdLuxLightFilter with
 * moonray:class and a moonray:<attribute> for each of the class's knobs.
 **/
class USDLightFilter
    : public NativeEffectBase {
public:
    static constexpr NodeSpec kNodeSpec = {
        .id = PLUGINID_NATRON_USDLIGHTFILTER,
        .label = "USDLightFilter",
        .description = "Create a scene holding one light filter prim. The generic Light Filter type authors a UsdLuxLightFilter, "
                       "which has no parameters of its own and so changes no render until a renderer reads a type of filter it knows. "
                       "The other types are MoonRay's light filters, with every parameter of each: the prim is still a "
                       "UsdLuxLightFilter, naming its MoonRay class in moonray:class.",
        .grouping = PLUGIN_GROUP_USD_LIGHTS,
        .majorVersion = 1,
        .minorVersion = 0,
        .icon = NATRON_IMAGES_PATH "NativeNodes/USDLightFilter.png",
        .isWriter = false,
        .outputKind = eDataKindScene,
        .primPathKnob = kSceneParamPrimPath,
    };

    static EffectInstance* BuildEffect(NodePtr node)
    {
        return new USDLightFilter(node);
    }

    explicit USDLightFilter(NodePtr node);

    virtual ~USDLightFilter();

    /**
     * @brief The warning lines naming the bundled renderers that leave out light filters, and when
     * filterLinks the ones that leave out their Includes and Excludes.
     **/
    static std::vector<std::string> describeIgnoringRenderers(bool filterLinks);

    /**
     * @brief The script name of the knob that sets attribute of the MoonRay light filter class
     * className, which is also the Type's id of that class. Empty when the class has no such
     * attribute or the attribute has no knob (node_xform, which the Transform group drives).
     **/
    static std::string getMoonRayKnobName(const std::string& className,
                                          const std::string& attribute);

private:
    virtual const NodeSpec* nodeSpec() const OVERRIDE FINAL WARN_UNUSED_RETURN;

    virtual void initializeKnobs() OVERRIDE FINAL;
    virtual void onScriptNameChanged(const std::string& fullyQualifiedName) OVERRIDE FINAL;

    virtual bool knobChanged(KnobI* k,
                             ValueChangedReasonEnum reason,
                             ViewSpec view,
                             double time,
                             bool originatedFromMainThread) OVERRIDE FINAL;

    virtual void onKnobsLoaded() OVERRIDE FINAL;

    void createMoonRayKnobs(const KnobPagePtr& page);

    void refreshKnobVisibility();

    virtual StatusEnum renderScene(const SceneRenderActionArgs& args,
                                   ScenePayload* outputScene,
                                   std::string* errorMessage) OVERRIDE FINAL WARN_UNUSED_RETURN;

    bool authorLayer(const SceneLayerEdit& edit,
                     std::string* errorMessage) const;

    KnobStringWPtr _primPath;
    KnobChoiceWPtr _type;
    SceneTransformKnobs _transform;
    PrimSelector _includes;
    PrimSelector _excludes;

    // The MoonRay knobs by script name; a knob several classes share appears once.
    std::map<std::string, KnobIWPtr> _moonRayKnobs;
    std::map<std::string, PrimSelector> _moonRaySelectors;
    // The knob groups of the manifest's groups, by group name.
    std::map<std::string, KnobGroupWPtr> _moonRayGroups;

    mutable std::mutex _warningLock;
    mutable std::string _warning;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Scene_USDLightFilter_h
