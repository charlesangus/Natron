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

#ifndef Engine_Nodes_Scene_SceneLayerEmitter_h
#define Engine_Nodes_Scene_SceneLayerEmitter_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <string>

#include "Engine/EngineFwd.h"
#include "Engine/Nodes/Scene/SceneLayerMemo.h"

NATRON_NAMESPACE_ENTER

/**
 * @brief How a node's layer key covers upstream and time: by default the whole upstream stack
 * and the project frame range.
 **/
struct SceneLayerReads {
    SceneLayerMemo::Key::UpstreamReadEnum upstream = SceneLayerMemo::Key::eUpstreamReadWholeStack;
    // For eUpstreamReadFacts: a hash of every upstream fact the author reads.
    U64 factsDigest = 0;
    bool frameRange = true;
    // For an author handed values read before emitLayer(): getKey() taken before those reads. A knob
    // or project edit after it leaves the layer unmemoized.
    bool valuesRead = false;
    SceneLayerMemo::Key valuesReadUnder;
    // The node's layers form a lineage (SceneLayerMemo::setLineage()).
    bool lineage = false;
};

/**
 * @brief The layer a scene node puts on top of its upstream stack, memoized on the node's own
 * state: its plug-in, knobs and appendNodeContentHash(), the project frame range, rate and scene
 * units, and what SceneLayerReads says it reads upstream. One per node, owned by its effect.
 **/
class SceneLayerEmitter {
public:
    /**
     * @brief Sets *output to upstream with effect's layer on top. The layer is authored through
     * author only when the key has changed since the last one; otherwise the same layer is
     * re-emitted. author must read only what the key covers, and author everything from scratch
     * into the empty layer it is handed.
     **/
    bool emitLayer(const EffectInstance& effect,
                   const ScenePayload& upstream,
                   const SceneLayerReads& reads,
                   const SceneLayerMemo::AuthorFunc& author,
                   ScenePayload* output,
                   std::string* errorMessage) WARN_UNUSED_RETURN;

    /**
     * @brief The key emitLayer() memoizes effect's layer on. Returns false with *errorMessage set,
     * when given, while the node is being destroyed.
     **/
    static bool getKey(const EffectInstance& effect,
                       const SceneLayerReads& reads,
                       SceneLayerMemo::Key* key,
                       std::string* errorMessage) WARN_UNUSED_RETURN;

    // Makes the next emitLayer() author a new layer.
    void invalidate();

    // How many layers emitLayer() has authored.
    U64 getAuthorCount() const WARN_UNUSED_RETURN;

private:
    SceneLayerMemo _memo;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Scene_SceneLayerEmitter_h
