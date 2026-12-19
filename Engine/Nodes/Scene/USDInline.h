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

#ifndef Engine_Nodes_Scene_USDInline_h
#define Engine_Nodes_Scene_USDInline_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <deque>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

#include "Engine/EngineFwd.h"
#include "Engine/Nodes/NativeEffectBase.h"

// Free of USD, like every node header.

#define PLUGINID_NATRON_USDINLINE "USDInline"

#define kUSDInlineParamUsdSource "usdSource"

NATRON_NAMESPACE_ENTER

/**
 * @brief Adds a layer of usda text typed into the node over its input scene, as the strongest
 * layer at this node. Relative asset paths in the text resolve against the project directory. Text
 * USD cannot parse fails the node with USD's message and the line it names.
 **/
class USDInline
    : public NativeEffectBase {
public:
    static constexpr InputSpec kInputs[] = {
        InputSpec { .label = "Scene", .kind = eDataKindScene, .optional = true },
    };

    static constexpr NodeSpec kNodeSpec = {
        .id = PLUGINID_NATRON_USDINLINE,
        .label = "USDInline",
        .description = "Add a layer of usda text over the input scene: a quick prim, an override, an experiment "
                       "with composition arcs, or a snippet pasted from elsewhere.",
        .grouping = PLUGIN_GROUP_USD_COMPOSITION,
        .majorVersion = 1,
        .minorVersion = 0,
        .icon = NATRON_IMAGES_PATH "NativeNodes/USDInline.png",
        .isWriter = false,
        .outputKind = eDataKindScene,
        .inputs = kInputs,
    };

    static EffectInstance* BuildEffect(NodePtr node)
    {
        return new USDInline(node);
    }

    explicit USDInline(NodePtr node);

    virtual ~USDInline();

    /**
     * @brief The directory relative asset paths in the text are made absolute against: the
     * project's [Project] path variable, or the working directory when it is empty.
     **/
    std::string getAnchorDirectory() const;

private:
    virtual const NodeSpec* nodeSpec() const OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual void initializeKnobs() OVERRIDE FINAL;
    virtual StatusEnum renderScene(const SceneRenderActionArgs& args,
                                   ScenePayload* outputScene,
                                   std::string* errorMessage) OVERRIDE FINAL WARN_UNUSED_RETURN;

    KnobStringWPtr _usdSource;
    // The warnings of the latest parses by facts digest, newest first, for a memoized layer
    // re-emitted without parsing.
    std::mutex _warningsMutex;
    std::deque<std::pair<U64, std::vector<std::string>>> _warnings;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Scene_USDInline_h
