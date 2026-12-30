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

#include "SceneLayerEmitter.h"

#include <map>
#include <vector>

#include "Engine/AppInstance.h"
#include "Engine/ContentHasher.h"
#include "Engine/EffectInstance.h"
#include "Engine/Knob.h"
#include "Engine/Node.h"
#include "Engine/Project.h"
#include "Engine/ScenePayload.h"

NATRON_NAMESPACE_ENTER

namespace {
bool
computeKey(const EffectInstance& effect,
           const SceneLayerReads& reads,
           SceneLayerMemo::Key* key,
           std::string* errorMessage)
{
    NodePtr node = effect.getNode();
    AppInstancePtr app = effect.getApp();

    if (!node || node->isBeingDestroyed() || !app || !app->getProject()) {
        if (errorMessage) {
            *errorMessage = "The node is being destroyed";
        }

        return false;
    }

    // The node's content hash would serve, but it also folds in the inputs' hashes, so an edit
    // upstream would re-author every layer below it instead of only where the stack changed.
    ContentHasher h;
    h.appendString(effect.getPluginID());
    h.appendI64(effect.getMajorVersion());
    h.appendI64(effect.getMinorVersion());
    bool hasExpression = false;
    h.appendU64(node->getKnobsContentDigest(&hasExpression));
    // The knobs the content hash leaves to a namespace author the layer all the same.
    const std::map<std::string, U64> namespaces = node->getKnobsNamespaceDigests();
    h.appendU64(namespaces.size());
    for (std::map<std::string, U64>::const_iterator it = namespaces.begin(); it != namespaces.end(); ++it) {
        h.appendString(it->first);
        h.appendU64(it->second);
    }
    effect.appendNodeContentHash(h);
    // Same reason as Node::computeContentHash(): an expression resolves names relative to the
    // node, so the same expression under another name can author something else.
    h.appendBool(hasExpression);
    if (hasExpression) {
        h.appendString(node->getFullyQualifiedName());
    }

    key->nodeDigest = h.finalize();
    app->getProject()->getFrameRange(&key->firstFrame, &key->lastFrame);
    key->framesPerSecond = app->getProject()->getProjectFrameRate();
    key->upAxis = app->getProject()->isProjectUpAxisZ() ? SceneMetadata::eUpAxisZ : SceneMetadata::eUpAxisY;
    key->metersPerUnit = app->getProject()->getProjectMetersPerUnit();
    key->materialsScope = app->getProject()->getProjectMaterialsScope();
    key->upstreamRead = reads.upstream;
    key->factsDigest = reads.factsDigest;
    key->readsFrameRange = reads.frameRange;

    return true;
} // computeKey

// appendNodeContentHash() folds in the stored hashes of the effect's extra hash sources, which an
// edit of one leaves stale until a hash read refreshes them: a key taken meanwhile still names the
// state before the edit, though the knobs an author reads already hold the state after it.
bool
extraHashSourcesUpToDate(const EffectInstance& effect)
{
    std::vector<NodePtr> sources;
    effect.appendExtraHashSources(&sources);
    for (const NodePtr& source : sources) {
        U64 hash = 0;
        if (source && !source->getHashValueIfUpToDate(&hash)) {
            return false;
        }
    }

    return true;
}

// A write is in flight only from its store through its hash marks. Past this the layer is shown
// unmemoized rather than holding the memo's lock longer.
const U64 kWriteSettleLimitMicroseconds = 20000;
} // anon namespace

bool
SceneLayerEmitter::getKey(const EffectInstance& effect,
                          const SceneLayerReads& reads,
                          SceneLayerMemo::Key* key,
                          std::string* errorMessage)
{
    const NodePtr node = effect.getNode();
    if (node && !node->isBeingDestroyed()) {
        // Refreshes the extra hash sources' stored hashes along with the node's.
        (void)node->getContentHash();
    }

    return computeKey(effect, reads, key, errorMessage);
}

bool
SceneLayerEmitter::emitLayer(const EffectInstance& effect,
                             const ScenePayload& upstream,
                             const SceneLayerReads& reads,
                             const SceneLayerMemo::AuthorFunc& author,
                             ScenePayload* output,
                             std::string* errorMessage)
{
    SceneLayerMemo::Key key;

    if (!getKey(effect, reads, &key, errorMessage)) {
        return false;
    }

    // Values read before an edit that landed ahead of key would be memoized under the edit's key.
    // The fields reads sets are the caller's own and need not match the pre-read key's.
    bool valuesPredateKey = false;
    if (reads.valuesRead) {
        SceneLayerMemo::Key readUnder = reads.valuesReadUnder;
        readUnder.upstreamRead = key.upstreamRead;
        readUnder.factsDigest = key.factsDigest;
        readUnder.readsFrameRange = key.readsFrameRange;
        valuesPredateKey = (readUnder != key);
    }
    const EffectInstance* keyed = &effect;
    const SceneLayerMemo::KeyCheckFunc keyStillValid = [keyed, reads, valuesPredateKey](const SceneLayerMemo::Key& authoredUnder) {
        SceneLayerMemo::Key now;

        if (valuesPredateKey) {
            return false;
        }
        // A write whose value the author read may not have marked any hash yet, so the key below
        // would still name the state before it. Once none is in flight, every such write has
        // marked, and the recomputed key differs if it reached this layer. Waiting only for writes
        // in flight, rather than for none to have begun, keeps reuse while knobs elsewhere change.
        if (!KnobContentWrite::awaitNoneInFlight(kWriteSettleLimitMicroseconds)) {
            return false;
        }
        // Checked rather than refreshed: this runs under the memo's lock, and a refresh runs the
        // hash-change handlers of every node it recomputes.
        return extraHashSourcesUpToDate(*keyed) && computeKey(*keyed, reads, &now, 0) && (now == authoredUnder);
    };

    _memo.setOwner(effect.getNode());
    _memo.setLineage(reads.lineage);

    return _memo.produce(key, upstream, effect.getScriptName_mt_safe(), author, output, errorMessage, keyStillValid);
}

void
SceneLayerEmitter::invalidate()
{
    _memo.invalidate();
}

U64
SceneLayerEmitter::getAuthorCount() const
{
    return _memo.getAuthorCount();
}

NATRON_NAMESPACE_EXIT
