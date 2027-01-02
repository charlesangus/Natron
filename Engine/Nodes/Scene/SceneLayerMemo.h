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

#ifndef Engine_Nodes_Scene_SceneLayerMemo_h
#define Engine_Nodes_Scene_SceneLayerMemo_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "Engine/EngineFwd.h"
#include "Engine/SceneLoadSet.h"
#include "Engine/ScenePayload.h"

NATRON_NAMESPACE_ENTER

struct SceneLayerEdit;

/**
 * @brief The one layer a scene node owns, memoized. produce() re-uses the last layer while the key
 * and the upstream stack are unchanged, so an edit at the end of a chain re-authors one layer,
 * not one per node. Otherwise it authors a new layer: a layer already handed out is never
 * edited again, since consumers' stages may still hold it. A new layer whose content is the
 * previous one's is dropped for the previous one, so stages composing it see no swapped sublayer.
 *
 * Authoring is serialized per memo, so per node. Free of pxr types so NativeEffectBase can hold
 * one; implemented in SceneOps.cpp.
 **/
class SceneLayerMemo {
public:
    /**
     * @brief Everything the node's layer depends on besides the upstream stack: nodeDigest covers
     * the node's identity and knobs, the rest the project time settings animated knobs are
     * sampled over and the project scene units every layer authors.
     **/
    struct Key {
        // What the node's authoring reads of its upstream stack.
        enum UpstreamReadEnum {
            // Anything: the whole stack's hash keys the layer.
            eUpstreamReadWholeStack = 0,
            // Nothing: the layer is authored blind to upstream, which is not passed to the
            // author, and an upstream edit only re-stacks the memoized layer on the new stack.
            eUpstreamReadNothing,
            // Only the facts factsDigest hashes (matched prim paths, values read), which the node
            // gathers before emitting: the layer is re-authored when they change.
            eUpstreamReadFacts
        };

        U64 nodeDigest = 0;
        double firstFrame = 0.;
        double lastFrame = 0.;
        double framesPerSecond = 0.;
        UpstreamReadEnum upstreamRead = eUpstreamReadWholeStack;
        U64 factsDigest = 0;
        // Whether the layer samples anything over [firstFrame, lastFrame], animated knobs above
        // all; a node that does not leaves the range out of its key.
        bool readsFrameRange = true;
        SceneMetadata::UpAxisEnum upAxis = SceneMetadata::eUpAxisY;
        double metersPerUnit = 1.;
        // The project's shared materials root prim name, empty when off.
        std::string materialsScope;

        bool operator==(const Key& other) const
        {
            return (nodeDigest == other.nodeDigest) && (firstFrame == other.firstFrame) && (lastFrame == other.lastFrame) && (framesPerSecond == other.framesPerSecond) && (upstreamRead == other.upstreamRead) && (factsDigest == other.factsDigest) && (readsFrameRange == other.readsFrameRange) && (upAxis == other.upAxis) && (metersPerUnit == other.metersPerUnit)
                && (materialsScope == other.materialsScope);
        }

        bool operator!=(const Key& other) const
        {
            return !(*this == other);
        }
    };

    // Authors the node's edits into edit.layer. Returns false and sets the message on failure.
    typedef std::function<bool(const SceneLayerEdit& edit, std::string* errorMessage)> AuthorFunc;

    // True if key still describes what the node would author now.
    typedef std::function<bool(const Key& key)> KeyCheckFunc;

    SceneLayerMemo();

    ~SceneLayerMemo();

    /**
     * @brief Sets *output to upstream with the node's layer on top, authoring the layer through
     * author unless the memoized one was made for the same key and, as far as key.upstreamRead
     * says the node reads it, the same upstream. On failure
     * returns false with *errorMessage set and keeps the previous layer memoized. layerTag names
     * a newly authored layer, for debugging.
     *
     * The author reads the node's knobs as they are while it runs, so an edit landing meanwhile
     * may be in the layer while key predates it. When keyStillValid is set and says key no longer
     * holds after authoring, the layer is returned but not memoized, and the previous one stays.
     *
     * A layer is memoized per evaluation context (SceneEvaluationContext::current()), a few
     * contexts at once, the least recently used one forgotten first, so that a viewer's and a
     * render's evaluations do not evict each other. A context finding the layer another one has
     * for the same key and upstream takes it rather than authoring it again.
     **/
    bool produce(const Key& key,
                 const ScenePayload& upstream,
                 const std::string& layerTag,
                 const AuthorFunc& author,
                 ScenePayload* output,
                 std::string* errorMessage,
                 const KeyCheckFunc& keyStillValid = KeyCheckFunc());

    /**
     * @brief Forgets every context's memoized layer, so the next produce() authors a new one. For
     * a change the key does not see.
     **/
    void invalidate();

    // The node produce() records as the author of its layer, for SceneOps::authoringNodeOf().
    void setOwner(const NodePtr& owner);

    /**
     * @brief Whether the layers produce() authors form one lineage (SceneLayerEntry::lineage), for
     * a node edited often and a little at a time, such as an interactive transform.
     **/
    void setLineage(bool lineage);

    // How many layers produce() has authored.
    U64 getAuthorCount() const;

    // How many layers produce() and SceneOps::reparentRoots() have authored on the calling thread, with any memo.
    static U64 getLayersAuthoredOnThread();

private:
    struct Implementation;
    std::unique_ptr<Implementation> _imp;
};

/**
 * @brief The layers a re-parenting node owns, memoized one by one so that an edit re-authors only
 * the layers it touches: the structure layer (the destination prim and its ancestors), the
 * overrides layer (the destination's own opinions, its transform), and one wrapper plus one graft
 * layer per input. An unchanged input keeps its graft layer, so a stage synced to the result
 * recomposes only the roots of the input that changed. SceneOps::reparentRoots fills and reads it.
 *
 * What it read and grafted is kept per evaluation context (SceneEvaluationContext::current()),
 * a few contexts at once as SceneLayerMemo keeps them, so a viewer's and a render's evaluations
 * do not evict each other. An input's roots and links are read on the context's load set; a
 * context finding another's reads on the same load set, or its graft layer for the same links,
 * takes them rather than reading or authoring again.
 *
 * Free of pxr types so NativeEffectBase can hold one; implemented in SceneOps.cpp. MT-safe:
 * reparenting is serialized per memo.
 **/
class SceneGraftMemo {
public:
    SceneGraftMemo();

    ~SceneGraftMemo();

    // Forgets every memoized layer, so the next reparentRoots() authors them all again.
    void invalidate();

    // Forgets what the last graft for the evaluation context grafted, as if none had run for it.
    void forgetGrafts(U64 context);

    // How many graft layers reparentRoots() has authored with this memo.
    U64 getGraftLayerAuthorCount() const;

    // How many times reparentRoots() has composed an input to read its roots and links.
    U64 getInputReadCount() const;

    /**
     * @brief What a material graft found on its input's composed stage: where the first material
     * landed and the projection fields read on it. The same stack composed on the same load set,
     * grafted to the same paths (graftsKey), finds the same, so it is remembered per stack.
     **/
    struct FoundMaterial {
        std::string materialPath;
        std::string framePrimvar;
        std::string referencePrimvar;
        bool held = false;
        double holdFrame = 0.;
    };

    bool findMaterial(const ScenePayload& material,
                      const SceneLoadSetPtr& loadSet,
                      U64 graftsKey,
                      FoundMaterial* found) const;
    void rememberMaterial(const ScenePayload& material,
                          const SceneLoadSetPtr& loadSet,
                          U64 graftsKey,
                          const FoundMaterial& found);

    // How many times a graft has searched its input's stage for the material.
    U64 getMaterialSearchCount() const;

    /**
     * @brief What a light filter graft found on one input's composed stage: its root prims and,
     * depth first, the UsdLuxLightFilter prims under them, at their paths on that stage. The same
     * stack composed on the same load set finds the same, so it is remembered per stack.
     **/
    struct FoundLightFilters {
        std::vector<std::string> rootPaths;
        std::vector<std::string> filterPaths;
    };

    bool findLightFilters(const ScenePayload& input,
                          const SceneLoadSetPtr& loadSet,
                          FoundLightFilters* found) const;
    // inputCount: how many inputs the graft searches; the memo keeps a few searches for each.
    void rememberLightFilters(const ScenePayload& input,
                              const SceneLoadSetPtr& loadSet,
                              std::size_t inputCount,
                              const FoundLightFilters& found);

    // How many times a graft has searched an input's stage for light filters.
    U64 getLightFilterSearchCount() const;

    // SceneOps' view of the memoized layers; defined in SceneOps.cpp.
    struct State;
    State& getState();

private:
    std::unique_ptr<State> _state;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Scene_SceneLayerMemo_h
