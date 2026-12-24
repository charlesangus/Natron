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

#ifndef Engine_Nodes_Loop_LoopEndCooks_h
#define Engine_Nodes_Loop_LoopEndCooks_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <atomic>
#include <list>
#include <set>
#include <vector>

#include <QtCore/QMutex>

#include "Engine/EngineFwd.h"
#include "Global/GlobalDefines.h"

NATRON_NAMESPACE_ENTER

/** @brief The begin and end nodes of one kind of loop that pairs its ends by walking the graph. */
struct LoopEndKind {
    bool (*isBegin)(const NodePtr& node);
    bool (*isEnd)(const NodePtr& node);
};

/**
 * @brief The begins of kind found walking up from from. It counts the loops it enters: an end
 * met going up opens a nested loop, whose own begins close it, so only a begin met at depth 0
 * pairs. A nested end's first input is its body; its other inputs are outside its loop and are
 * walked at the depth outside it.
 **/
void collectLoopPairedBegins(const LoopEndKind& kind,
                             const NodePtr& from,
                             std::set<Node*>* found);

/** @brief The ends of kind found walking down from begin, counting nested loops the same way. */
void collectLoopPairedEnds(const LoopEndKind& kind,
                           const NodePtr& begin,
                           std::set<Node*>* found);

/** @brief The one end of kind begin opens a loop of, or null for none or several. */
NodePtr loopPairedEnd(const LoopEndKind& kind,
                      const NodePtr& begin) WARN_UNUSED_RETURN;

/**
 * @brief The begins of kind found walking up from an end's first input that pair with that end
 * alone, by script name, kept until the graph changes (LoopEnd::getGraphGeneration()). MT-safe.
 **/
class LoopEndPairing {
public:
    explicit LoopEndPairing(const LoopEndKind& kind);

    std::vector<NodePtr> getBegins(const NodePtr& end) const WARN_UNUSED_RETURN;

private:
    const LoopEndKind _kind;
    mutable QMutex _mutex;
    mutable U64 _generation = 0;
    mutable bool _valid = false;
    mutable std::vector<NodeWPtr> _begins;
};

/**
 * @brief The viewer cooks of a loop end, or of another effect whose cooks run for seconds such as
 * an AI node, and the hash each started under. An edit keeps the oldest viewer render running,
 * and a loop can cook for minutes, so a cook is aborted once the hash moves or an edit of the
 * effect or of what it reads is held back by the render it cooks in. A drag is the exception: it
 * keeps its oldest render, as it keeps any render. MT-safe.
 **/
class LoopEndCooks {
public:
    enum StaleWhenEnum {
        // A cook is stale once the hash moves or an edit is held back by its render.
        eStaleWhenHashMovesOrEdited,
        // Only a held-back edit makes a cook stale, that of every render started before the edit,
        // even one reaching the end after it. For a node whose hash also moves without an edit, as
        // when its upstream scene settles mid-render. A render starts once it holds the nodes it
        // reads (AbortableRenderInfo::markStarted()), not when it is requested: a viewer render
        // takes its sequence before it waits out the dequeue of an edit, and then reads the
        // edited values.
        eStaleWhenEdited,
    };

    explicit LoopEndCooks(EffectInstance* end,
                          StaleWhenEnum staleWhen = eStaleWhenHashMovesOrEdited);

    LoopEndCooks(const LoopEndCooks&) = delete;
    LoopEndCooks& operator=(const LoopEndCooks&) = delete;

private:
    struct RunningCook {
        U64 startHash = 0;
        AbortableRenderInfoPtr abortInfo;
    };

public:
    /** @brief Registers the cook running on this thread, when it is an abortable viewer cook. */
    class Scope {
    public:
        explicit Scope(LoopEndCooks* cooks);
        ~Scope();

        Scope(const Scope&) = delete;
        Scope& operator=(const Scope&) = delete;

        /**
         * @brief Aborts the cook and returns true when it is stale. onHashChanged() only hears of
         * an edit once something rehashes the node, and abortStaleAfterEdit() only of the cooks
         * registered by then, so this rehashes a dirty node and compares: call it right after
         * registering, too.
         **/
        bool editedSinceStart() const WARN_UNUSED_RETURN;

    private:
        LoopEndCooks* _cooks;
        RunningCook _cook;
        std::list<RunningCook>::iterator _entry;
        bool _registered = false;
    };

    /** @brief Aborts the cooks started under another hash, unless only edits make cooks stale. */
    void onHashChanged(U64 hash);

    /** @brief For an edit held back by the renders reading the end: aborts every cook started before it. */
    void abortStaleAfterEdit();

private:
    bool abortIfEditedSince(const RunningCook& cook) const WARN_UNUSED_RETURN;
    bool startedBeforeEdit(const RunningCook& cook) const WARN_UNUSED_RETURN;
    void abortRunning(const U64* keepHash);

    EffectInstance* const _end;
    const StaleWhenEnum _staleWhen;
    QMutex _mutex;
    std::list<RunningCook> _running;
    // See noteEditAtLatestRenderSequence().
    std::atomic<U64> _editedAtRenderSequence { 0 };
    // For eStaleWhenEdited, the latest started render sequence when an edit was last heard of.
    std::atomic<U64> _editedAtStartedSequence { 0 };
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Loop_LoopEndCooks_h
