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

#ifndef Engine_Nodes_Scene_USDLightLink_h
#define Engine_Nodes_Scene_USDLightLink_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <memory>

#include "Engine/EngineFwd.h"
#include "Engine/Nodes/NativeEffectBase.h"

// Free of USD: NativeRegistryAll.inc includes every node header into translation units that keep
// Py_LIMITED_API, which USD's headers cannot be compiled under.

#define PLUGINID_NATRON_USDLIGHTLINK "USDLightLink"

#define kUSDLightLinkParamRuleCount "ruleCount"
// The stems of a rule row's knobs, which the row's number follows (enable1, light1...).
#define kUSDLightLinkRuleEnable "enable"
#define kUSDLightLinkRuleLight "light"
#define kUSDLightLinkRuleIncludes "includes"
#define kUSDLightLinkRuleExcludes "excludes"
#define kUSDLightLinkRuleType "type"
#define kUSDLightLinkRuleReversed "reversed"

#define kUSDLightLinkTypeLight "lightLink"
#define kUSDLightLinkTypeShadow "shadowLink"

#define kUSDLightLinkParamCollectionCount "collectionCount"
// The stems of a collection row's knobs.
#define kUSDLightLinkCollectionPrim "collectionPrim"
#define kUSDLightLinkCollectionName "collectionName"
#define kUSDLightLinkCollectionIncludes "collectionIncludes"
#define kUSDLightLinkCollectionExcludes "collectionExcludes"

NATRON_NAMESPACE_ENTER

/**
 * @brief Authors light links and shadow links: the lightLink and shadowLink collections of the
 * lights of its input scene, which say what each light lights and what casts shadows from it.
 *
 * A light is any prim with UsdLuxLightAPI, a mesh it is applied to included. A light inside a
 * native instance cannot be authored on and is never matched; its source outside the instance is.
 *
 * Collection rows come first, in a layer of their own that the rule rows' patterns see. Each
 * replaces the collection of its name on its prim, defining the prim when the input lacks it. Their
 * own patterns are matched on the input scene, so one collection row cannot name another's collection;
 * of two rows authoring the same collection the later one stands.
 *
 * Each rule row acts on one of the two links, and all rows are merged per light and link before
 * anything is authored, so each link is authored once, whole. A light-centric row says what the
 * lights it matches light; a prim-centric row (reversed) says which lights light the prims it
 * matches. For one link of one light:
 *  - It starts from what the input scene gives it. When any enabled light-centric row matches the light,
 *    wherever that row stands, it starts from an empty link instead, which includes the root, or does not
 *    when one of those rows has a non-blank Includes.
 *  - The rows then apply in order. A light-centric row adds its Includes and its Excludes. A prim both
 *    included and excluded this way is excluded, whichever row comes first.
 *  - A prim-centric row edits what the rows above it left. Where its Includes match the light, the
 *    prims become lit: they leave the excludes, and they are included when nothing above them is. With a
 *    non-blank Includes, every other light of the scene excludes the prims; so does every light its
 *    Excludes match, even one its Includes match too. Excluding a prim drops the includes below it.
 *  - Of the paths plain patterns name, the nearest at or above a prim decides, as in any collection, so
 *    a light-centric row can include a prim below one that is excluded. Plain are the patterns made of
 *    paths, wildcards and predicates alone, united or not. The members of any other pattern get no such
 *    exception: any exclude at or above them takes them out, and in Excludes such a pattern takes its
 *    members out whatever includes them.
 *
 * What a pattern naming prims stands for, in a rule row and in a collection row:
 *  - Each path, with or without wildcards and predicates, stands for the prims it matches and everything
 *    below them: "//{isa:Mesh}" brings the children of a mesh, whatever their type.
 *  - Each collection reference stands for exactly the members the collection has on the scene, in either
 *    of its modes and with any expansion rule: what is below a member only when it is a member itself.
 *  - The operators then combine those sets of prims. A union ("+" or a space) brings what either side
 *    holds. A difference takes whole subtrees out: "/World - /World/floor" and "/World// - /World/floor"
 *    leave out the floor and all below it, "/World - /World/hero/b*" keeps the hero without its
 *    children named b*, and "/World/hero - /World" is empty. A space binds tighter than the operators, so
 *    "/World - /World/hero /World/floor" takes out both. An intersection keeps what is in both:
 *    "/World & //{isa:Sphere}" is the spheres of /World and everything below them. A complement is every
 *    other prim: "~/World/hero" is the scene without the hero's subtree, the parents of the hero
 *    included. A complement, or a difference from "//", also holds the root, so prims that later nodes
 *    add at the top of the scene are members.
 * Prims such a pattern lacks are not excluded, and another row can still include them. Prims inside a native
 * instance follow the instance. The members are written out as paths in every evaluation, because a
 * link that included the collection itself would lose the members of one in expression mode, could not
 * exclude one, and would let the excludes of one collection cut into another. Later nodes that change
 * the collection therefore leave the link as it is. The members of a collection row's collection are
 * written out the same way, and its Excludes win over its Includes as in one light-centric row.
 *
 * A link no row changes is not authored. An input link in expression mode, or with a rule other than
 * expandPrims that paths cannot reproduce, is edited as an expression. A mode the input authors on a
 * link or a collection is overridden when it would make USD ignore what the node writes there.
 *
 * The rows' knobs can animate. Links cannot vary over time in USD, so an evaluation authors those of its
 * own frame.
 **/
class USDLightLink
    : public NativeEffectBase {
public:
    static constexpr InputSpec kInputs[] = {
        InputSpec { .label = "Scene", .kind = eDataKindScene, .optional = true },
    };

    static constexpr NodeSpec kNodeSpec = {
        .id = PLUGINID_NATRON_USDLIGHTLINK,
        .label = "USDLightLink",
        .description = "Choose which prims each light lights, and which cast shadows from it. Every rule names lights, and the "
                       "prims to include in or exclude from their light link or shadow link; a prim-centric rule names prims "
                       "instead, and the lights that light them. Collection rows author USD collections the rules can refer to "
                       "as %name.",
        .grouping = PLUGIN_GROUP_USD_LIGHTS,
        .majorVersion = 1,
        .minorVersion = 0,
        .icon = NATRON_IMAGES_PATH "NativeNodes/USDLightLink.png",
        .isWriter = false,
        .outputKind = eDataKindScene,
        .inputs = kInputs,
    };

    static EffectInstance* BuildEffect(NodePtr node)
    {
        return new USDLightLink(node);
    }

    explicit USDLightLink(NodePtr node);

    virtual ~USDLightLink();

private:
    virtual const NodeSpec* nodeSpec() const OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual void initializeKnobs() OVERRIDE FINAL;
    virtual void onKnobsAboutToBeLoaded(const Serialization::NodeSerializationPtr& serialization) OVERRIDE FINAL;
    virtual void onKnobsLoaded() OVERRIDE FINAL;
    virtual bool knobChanged(KnobI* k,
                             ValueChangedReasonEnum reason,
                             ViewSpec view,
                             double time,
                             bool originatedFromMainThread) OVERRIDE FINAL;
    virtual StatusEnum renderScene(const SceneRenderActionArgs& args,
                                   ScenePayload* outputScene,
                                   std::string* errorMessage) OVERRIDE FINAL WARN_UNUSED_RETURN;

    struct Implementation;
    std::unique_ptr<Implementation> _imp;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Scene_USDLightLink_h
