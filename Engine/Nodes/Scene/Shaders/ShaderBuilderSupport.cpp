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

#include "Engine/Nodes/Scene/UsdIncludes.h"

#include "ShaderBuilderSupport.h"

#include <utility>

#include "Engine/ContentHasher.h"
#include "Engine/Node.h"
#include "Engine/NodeMetadata.h"
#include "Engine/Nodes/Network/NetworkBuilder.h"
#include "Engine/Nodes/Scene/LiveTextureStore.h"
#include "Engine/Nodes/Scene/SceneNodeAuthoring.h"

NATRON_NAMESPACE_ENTER

NATRON_NAMESPACE_ANONYMOUS_ENTER

const char* const kLiveTextureLayer = "rgba";

NATRON_NAMESPACE_ANONYMOUS_EXIT

namespace ShaderBuilderSupport {
void
gatherInputTextures(const NetworkBuilder& builder,
                    ShaderAuthoring::InputTextures* textures,
                    ContentHasher* facts)
{
    const int inputs = builder.getNInputs();

    for (int i = 0; i < inputs; ++i) {
        const DataKindEnum kind = builder.getInputDataKind(i);
        if ((kind != eDataKindImage) && (kind != eDataKindPolymorphic)) {
            continue;
        }
        LiveTextureSource source;
        const NodePtr input = builder.getGroupInputNode(i);
        const EffectInstancePtr upstream = input ? builder.getInput(i) : EffectInstancePtr();
        if (upstream && upstream->producesGeometryData()) {
            continue;
        }
        const bool connected = input && SceneNodeAuthoring::getLiveTextureSource(builder, i, kLiveTextureLayer, &source);
        facts->appendBool(connected);
        if (connected) {
            SceneNodeAuthoring::appendLiveTextureSource(source, facts);
            (*textures)[input.get()] = source;
        }
    }
}

void
addNetworkFrameVarying(const NetworkBuilder& builder,
                       NodeMetadata& metadata)
{
    if (builder.getNode()->hasAnimatedKnob()) {
        metadata.setIsFrameVarying(true);

        return;
    }
    for (const NodePtr& node : builder.getNestedResultUpstreamNodes()) {
        if (node->hasAnimatedKnob()) {
            metadata.setIsFrameVarying(true);

            return;
        }
    }
}

void
appendLiveTextureWarnings(const ShaderAuthoring::InputTextures& textures,
                          double time,
                          std::vector<std::string>* warnings)
{
    for (const std::pair<const Node* const, LiveTextureSource>& texture : textures) {
        const std::string failure = SceneNodeAuthoring::getLiveTextureFailure(texture.second, time);
        if (!failure.empty()) {
            warnings->push_back("The live texture " + texture.second.getUri(time) + " shows magenta, the missing-texture colour: " + failure + ".");
        }
    }
}

void
showWarnings(NetworkBuilder& builder,
             const std::vector<std::string>& warnings)
{
    if (warnings.empty()) {
        builder.clearPersistentMessage(false);

        return;
    }
    std::string message;
    for (const std::string& warning : warnings) {
        message += (message.empty() ? std::string() : std::string("\n")) + warning;
    }
    builder.setPersistentMessage(eMessageTypeWarning, message);
}

void
showWarningsWithLiveTextures(NetworkBuilder& builder,
                             const std::vector<std::string>& warnings,
                             const ShaderAuthoring::InputTextures& textures,
                             double time)
{
    SceneNodeAuthoring::showLiveTextureWarnings(builder, [&]() {
        std::vector<std::string> lines = warnings;
        appendLiveTextureWarnings(textures, time, &lines);

        return lines;
    });
}
} // namespace ShaderBuilderSupport

NATRON_NAMESPACE_EXIT
