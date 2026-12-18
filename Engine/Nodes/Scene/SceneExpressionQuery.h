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

#ifndef Engine_Nodes_Scene_SceneExpressionQuery_h
#define Engine_Nodes_Scene_SceneExpressionQuery_h

#include "Global/Macros.h"

#include <cstddef>
#include <functional>
#include <string>
#include <vector>

#include "Engine/EngineFwd.h"
#include "Engine/SceneLoadSet.h"

NATRON_NAMESPACE_ENTER

/**
 * @brief A value read from a scene, free of OpenUSD types so that the Python side converts it
 * without pxr: a scalar, a string, or a tuple or list of values. eTypeMissing is a read that found
 * nothing, which the caller replaces with its default.
 **/
struct SceneExpressionValue {
    enum TypeEnum {
        eTypeMissing,
        eTypeNone,
        eTypeBool,
        eTypeInt,
        // An unsigned 64-bit integer, in uintValue: past the range of intValue.
        eTypeUnsignedInt,
        eTypeDouble,
        eTypeString,
        eTypeTuple,
        eTypeList
    };

    TypeEnum type = eTypeMissing;
    bool boolValue = false;
    long long intValue = 0;
    unsigned long long uintValue = 0;
    double doubleValue = 0.;
    std::string stringValue;
    std::vector<SceneExpressionValue> items;

    static SceneExpressionValue missing();
    static SceneExpressionValue none();
    static SceneExpressionValue fromBool(bool value);
    static SceneExpressionValue fromInt(long long value);
    static SceneExpressionValue fromUnsignedInt(unsigned long long value);
    static SceneExpressionValue fromDouble(double value);
    static SceneExpressionValue fromString(const std::string& value);
    static SceneExpressionValue tupleOf(const std::vector<double>& values);
    static SceneExpressionValue listOfStrings(const std::vector<std::string>& values);

    bool operator==(const SceneExpressionValue& other) const;
    bool operator!=(const SceneExpressionValue& other) const
    {
        return !(*this == other);
    }
};

namespace SceneExpressionQuery {

enum KindEnum {
    // Scene: read from the payload, no stage borrowed.
    eKindUpAxis,
    eKindMetersPerUnit,
    eKindTimeCodesPerSecond,
    eKindDefaultPrim,
    // Scene: the path of the active render settings prim and of the camera it targets, None when none.
    eKindRenderSettings,
    eKindRenderCamera,

    // Prim.
    eKindExists,
    eKindClosestAncestor,
    eKindTypeName,
    eKindKind,
    eKindIsActive,
    eKindPurpose,
    eKindIsVisible,
    eKindInvisibleAncestors,
    eKindChildren,
    eKindLocalTransform,
    eKindWorldTransform,
    eKindRelativeTransform,
    eKindTranslate,
    eKindRotate,
    eKindScale,
    eKindBound,
    eKindBoundCenter,
    eKindBoundSize,
    eKindMaterial,
    eKindMetadata,
    eKindFieldOfView,
    eKindApertureAspectRatio,
    eKindFrustum,
    eKindProjectPoint,

    // Attribute or primvar, named by Request::name.
    eKindAttributeExists,
    eKindAttributeGet,
    eKindAttributeTypeName,
    eKindAttributeIsAuthored,
    eKindAttributeTimeSamples,
    eKindAttributeSource,

    // Relationship, named by Request::name.
    eKindRelationshipTargets
};

// A path a Scene's load() named, and whether the payloads below it load as well.
struct LoadPath {
    std::string path;
    bool descendants = true;

    bool operator<(const LoadPath& other) const;
    bool operator==(const LoadPath& other) const;
};

/**
 * @brief Adds paths to loadPaths, kept sorted and without duplicates. A path named twice keeps
 * descendants if either call asked for it.
 **/
void addLoadPaths(std::vector<LoadPath>* loadPaths,
                  const std::vector<std::string>& paths,
                  bool descendants);

/**
 * @brief The load set a query reads with: no payload for no loadPaths, else the payloads at each
 * path and on the way to it, and every one below it for a path loaded with descendants. Null,
 * every payload, only when "/" is loaded with descendants.
 **/
SceneLoadSetPtr makeLoadSet(const std::vector<LoadPath>& loadPaths);

struct Request {
    NodeWPtr node;
    int view = 0;
    std::vector<LoadPath> loadPaths;
    std::string path;
    KindEnum kind = eKindExists;
    // The attribute, primvar, relationship or metadata key, or the material binding purpose.
    std::string name;
    bool primvar = false;
    bool inherit = true;
    // "world", "local" or "relative"; relative reads in the space of relativeTo.
    std::string space = "world";
    std::string relativeTo;
    bool invert = false;
    std::string order = "XYZ";
    std::vector<std::string> purposes;
    // "horizontal" or "vertical".
    std::string axis = "horizontal";
    std::vector<double> point;
    double frame = 0.;
};

enum ErrorEnum {
    eErrorNone,
    // An argument the query refuses, as Python's ValueError.
    eErrorValue,
    // A value of a type with no Python form, as Python's TypeError.
    eErrorType,
    // The scene could not be read, as Python's RuntimeError.
    eErrorRuntime
};

struct Outcome {
    ErrorEnum error = eErrorNone;
    std::string message;
    SceneExpressionValue value;
};

// What a query of kind returns when the prim, attribute or camera it reads is missing.
SceneExpressionValue defaultValue(KindEnum kind);

/**
 * @brief Answers request on the calling thread: evaluates the node's scene at request.frame and
 * request.view under the one context id kept for queries, with the load set of
 * request.loadPaths, then reads the stage borrowed for it. The answer is served from a bounded
 * cache keyed on the payload, load set, view, path, query and time code when it is there, and a
 * thread asking for a key another thread is computing waits for that one. abortInfo, when set,
 * lets the evaluation, the stage borrow and the answer be aborted between them. Never call with
 * the Python GIL held. MT-safe.
 **/
Outcome run(const Request& request,
            const AbortableRenderInfoPtr& abortInfo = AbortableRenderInfoPtr());

/**
 * @brief Whether the calling thread must not wait for a query: the main thread while it evaluates
 * a knob expression or registers the reads of one (NonBlockingScope).
 **/
bool mayNotBlock();

/**
 * @brief For a thread on which mayNotBlock(): the outcome of request if a finished query has it,
 * true. Else starts the query on a worker unless one already runs for it, marks the evaluation
 * pending (PendingScope) and returns false. The worker clears the expression results reading the
 * node's scene when it ends, so the expressions run again and find the outcome. Main thread only.
 **/
bool findOrStart(const Request& request,
                 Outcome* outcome);

// How many queries findOrStart() started that have not reported back yet.
std::size_t getNumPending();

/**
 * @brief Processes events until no query findOrStart() started is pending or timeoutMs passed
 * (no limit when negative). False on timeout or off the main thread.
 **/
bool waitForPending(int timeoutMs);

/**
 * @brief Aborts the queries running on workers and forgets their outcomes, and empties the cache.
 * Called on a cache purge (SceneCaches). Does not wait.
 **/
void releaseAll();

/**
 * @brief releaseAll(), then waits up to timeoutMs for the workers to end, the Python lock
 * released, and lets go on this thread of the nodes they held. False if a worker still runs.
 * Called when a project closes. Main thread only.
 **/
bool releaseAllAndWait(int timeoutMs);

/**
 * @brief releaseAllAndWait(), after which findOrStart() starts no query and a worker still running
 * never reaches the application or lets go of its node. Called once, at exit. Main thread only.
 **/
bool shutDown(int timeoutMs);

/**
 * @brief Forgets node's part in the queries findOrStart() started: a query reading node's scene is
 * aborted, and so is one whose every reader was node, an expression of one of node's knobs.
 * Forgets the outcomes of node's scene too. Called when the node is deactivated or stops
 * processing. Does not wait. MT-safe.
 **/
void abortReading(const Node* node);

// How many queries findOrStart() started still run on a worker, aborted ones included. For tests.
std::size_t getNumRunning();

/**
 * @brief Called on the worker after each run of a query findOrStart() started, before the outcome
 * is reported, including the reruns of a query whose node's hash moved meanwhile. An empty
 * function removes it. For tests.
 **/
void setRunHookForTesting(const std::function<void()>& hook);

/**
 * @brief Makes mayNotBlock() true on the main thread for its life, for code that runs an
 * expression outside of a knob's evaluation of it.
 **/
class NonBlockingScope {
public:
    NonBlockingScope();
    ~NonBlockingScope();

    NonBlockingScope(const NonBlockingScope&) = delete;
    NonBlockingScope& operator=(const NonBlockingScope&) = delete;
};

/**
 * @brief Tells whether a query returned a placeholder while it was in scope, so that a knob does
 * not keep the result of an expression that read one. A placeholder read within a nested scope
 * marks the enclosing ones too.
 **/
class PendingScope {
public:
    // reader, when set, is the holder of the knob whose expression runs in the scope, so that its
    // deletion aborts the queries only it waits for; an unset reader keeps the enclosing one.
    explicit PendingScope(const KnobHolder* reader = nullptr);
    ~PendingScope();

    bool isPending() const;

    PendingScope(const PendingScope&) = delete;
    PendingScope& operator=(const PendingScope&) = delete;

private:
    const bool _outer;
    const KnobHolder* const _outerReader;
};

// How many stages queries have borrowed since the process started. For tests.
std::size_t getNumBorrows();

// How many outcomes the cache holds. For tests.
std::size_t getCacheSize();

} // namespace SceneExpressionQuery

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Scene_SceneExpressionQuery_h
