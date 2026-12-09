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

#ifndef Engine_Nodes_Scene_USDComponentGeometryVariants_h
#define Engine_Nodes_Scene_USDComponentGeometryVariants_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <atomic>
#include <memory>
#include <string>

#include "Engine/EngineFwd.h"
#include "Engine/Nodes/NativeEffectBase.h"
#include "Engine/Nodes/Scene/SceneLayerMemo.h"
#include "Engine/Nodes/Scene/SceneNodeKnobs.h"

// Free of USD: NativeRegistryAll.inc includes every node header into translation units that keep
// Py_LIMITED_API, which USD's headers cannot be compiled under.

#define PLUGINID_NATRON_USDCOMPONENTGEOMETRYVARIANTS "USDComponentGeometryVariants"

#define kUSDComponentGeometryVariantsParamVariantSet "variantSet"
#define kUSDComponentGeometryVariantsParamPrefix "prefix"
#define kUSDComponentGeometryVariantsParamWorkingVariant "workingVariant"

#define kUSDComponentGeometryVariantsInputCount 64

NATRON_NAMESPACE_ENTER

/**
 * @brief Gathers the geometry of its scene inputs, each the output of a USDComponentGeometry
 * node, as the variants of one variant set of the component's geometry: input N's geometry
 * becomes the variant named by its node's Variant Name, with Prefix in front, of the set on
 * /ASSET. Whatever layers the input stacked over its geometry, such as a material, goes into
 * its variant. The layer starts a stack of its own and is tagged as the component's geometry.
 *
 * Working Variant picks the variant the viewer shows. Its selection is authored in a layer
 * flagged as context (SceneLayerEntry::context) over the variants, which composes in the
 * viewer and which a USDComponentOutput and an export that strips breaks leave out, so the
 * published files never carry it.
 **/
class USDComponentGeometryVariants
    : public NativeEffectBase {
public:
    static constexpr InputSpec kInputs[] = {
        InputSpec { .label = "", .kind = eDataKindScene, .role = InputRole::Variadic, .optional = true, .count = kUSDComponentGeometryVariantsInputCount, .firstNumber = 0 },
    };

    static constexpr NodeSpec kNodeSpec = {
        .id = PLUGINID_NATRON_USDCOMPONENTGEOMETRYVARIANTS,
        .label = "USDComponentGeometryVariants",
        .description = "Gather the geometry of several USDComponentGeometry nodes as the variants of one variant set of "
                       "a USD component. The viewer shows the Working Variant; the published component holds them all.",
        .grouping = PLUGIN_GROUP_USD_COMPOSITION,
        .majorVersion = 1,
        .minorVersion = 0,
        .icon = NATRON_IMAGES_PATH "NativeNodes/USDComponentGeometryVariants.png",
        .isWriter = false,
        .outputKind = eDataKindScene,
        .inputs = kInputs,
    };

    static EffectInstance* BuildEffect(NodePtr node)
    {
        return new USDComponentGeometryVariants(node);
    }

    explicit USDComponentGeometryVariants(NodePtr node);

    virtual ~USDComponentGeometryVariants();

    /**
     * @brief Starts, on a worker, listing the variant names of the connected inputs, and
     * returns at once. The Working Variant menu keeps its entries until applyVariantMenu() fills
     * it with the job's result, which the job queues to the main thread when it ends; a later
     * refresh supersedes it. Main thread only; the node calls it itself, queued, whenever its
     * inputs, its knobs or anything upstream changes.
     **/
    std::shared_ptr<SceneMenuJob> refreshVariantMenu();

    /**
     * @brief Fills the menu from job, unless a later refresh superseded it or it is not done.
     * Returns whether it did. Main thread.
     **/
    bool applyVariantMenu(const std::shared_ptr<SceneMenuJob>& job);

private:
    virtual const NodeSpec* nodeSpec() const OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual void quitBackgroundWork(bool blocking) OVERRIDE FINAL;
    virtual void initializeKnobs() OVERRIDE FINAL;
    virtual void onKnobsLoaded() OVERRIDE FINAL;
    virtual void onInputChanged(int inputNo) OVERRIDE FINAL;
    virtual void onNodeHashChanged(U64 hash) OVERRIDE FINAL;
    virtual StatusEnum renderScene(const SceneRenderActionArgs& args,
                                   ScenePayload* outputScene,
                                   std::string* errorMessage) OVERRIDE FINAL WARN_UNUSED_RETURN;

    void scheduleMenuRefresh();

    KnobStringWPtr _variantSet;
    KnobStringWPtr _prefix;
    KnobChoiceWPtr _workingVariant;
    // The layer holding the Working Variant's selection, kept apart from the one the node's own
    // memo holds so that a change of selection re-authors only it.
    SceneLayerMemo _selectionMemo;
    std::atomic<bool> _menuRefreshPending;
    SceneMenuRefresh _menuRefresh;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Scene_USDComponentGeometryVariants_h
