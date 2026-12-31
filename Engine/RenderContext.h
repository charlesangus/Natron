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

#ifndef NATRON_ENGINE_RENDERCONTEXT_H
#define NATRON_ENGINE_RENDERCONTEXT_H

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <cstdint>
#include <map>
#include <memory>
#include <string>
#include <utility>
#include <variant>
#include <vector>

#include "Engine/EngineFwd.h"
#include "Global/GlobalDefines.h"

NATRON_NAMESPACE_ENTER

/**
 * @brief A variable name in a render context. Names in different namespaces never collide:
 * the loop namespace ("loop"), a named loop's ("loops.<name>"), the option labels of a Choice
 * variable ("choiceLabels", see RFV::overlayDeclaredVariables()), the UDIM tile ("udim") and plain
 * variables (empty namespace) keep `loop.t`, `loops.a.t`, `choiceLabels.t`, `udim.tile` and `t`
 * apart.
 **/
struct RenderContextName {
    std::string ns;
    std::string name;

    RenderContextName() = default;
    RenderContextName(const std::string& ns_,
                      const std::string& name_)
        : ns(ns_)
        , name(name_)
    {
    }

    static RenderContextName plain(const std::string& name);
    static RenderContextName loop(const std::string& name);
    static RenderContextName loops(const std::string& loopName,
                                   const std::string& name);
    // Set by a loop's end on its own output, never seen by the loop body.
    static RenderContextName loopFold(const std::string& name);
    static RenderContextName choiceLabels(const std::string& name);
    /**
     * @brief The UDIM tile a node renders for, an int64 tile number from 1001 (u = (tile - 1001) % 10,
     * v = (tile - 1001) / 10). Unset outside a render for a tile. Expressions read it as udim.tile.
     **/
    static RenderContextName udimTile();
    // Set on a node's restricted context to the stamps of the files it reads at paths the context
    // changes (see restrictContextToNode()), so that a file edited there re-keys the node.
    static RenderContextName fileStamps();
    // Set on a node's restricted context to the keys the nearest context-setting nodes upstream
    // give their inputs (see restrictContextToNode()), so that a file a path reads under one of
    // their settings re-keys every node below them.
    static RenderContextName overriddenFileStamps();
    // A variable each value of which stands for a state only one render step reads, such as the
    // result a solver substep starts from; see renderContextHasOneUseVariables().
    static RenderContextName oneUse(const std::string& owner,
                                    const std::string& name);
    /**
     * @brief Set by an interactive viewer on the context it requests its inputs under, and by no
     * render of an output, export or readback, so a node reading it may show the viewer something
     * its output does not hold. Its value is getViewerDisplayState(), so what was rendered for
     * the viewer is asked for again only while the same readers show the same thing.
     **/
    static RenderContextName viewerDisplay();
    /**
     * @brief Set by a viewer on the context it renders its Viewer Process under: "input", the full
     * name of the node the process stands in for, "inputHash", that node's hash under its own
     * context, and "gain", the viewer gain when it applies before the process. See ViewerProcess.
     **/
    static RenderContextName viewerProcess(const std::string& name);

    /** @brief Whether oneUse() made this name. */
    bool isOneUse() const;

    bool operator<(const RenderContextName& other) const
    {
        return (ns < other.ns) || ((ns == other.ns) && (name < other.name));
    }

    bool operator==(const RenderContextName& other) const
    {
        return (ns == other.ns) && (name == other.name);
    }

    bool operator!=(const RenderContextName& other) const
    {
        return !(*this == other);
    }
};

class RenderContext;
typedef std::shared_ptr<const RenderContext> RenderContextPtr;

/**
 * @brief A variable whose value depends on the time it is read at: the variable knob that gives
 * it, evaluated at the reading expression's time and view under the context captured, the one
 * the knob's value reads (see PyRFV::getVariable()). The knob is held weakly: a binding outliving
 * it reads as an unset variable. identity stands for the value at every time: it mixes the
 * knob's owning node and name, its content hash, the variable name and the captured context's
 * hash, so it is the same at every frame and moves on any edit of the knob's curve or expression.
 * Hashes and compares by identity alone.
 **/
struct RenderContextBinding {
    KnobIWPtr knob;
    RenderContextPtr captured;
    U64 identity = 0;

    static RenderContextBinding create(const KnobIPtr& knob,
                                       const std::string& name,
                                       const RenderContextPtr& captured);
};

typedef std::variant<bool,
                     std::int64_t,
                     double,
                     std::string,
                     std::vector<double>,
                     std::vector<std::int64_t>,
                     std::vector<std::string>,
                     RenderContextBinding>
    RenderContextValue;

/**
 * @brief Equality as the context hash sees it: doubles compare by their bits, so -0 and 0 differ
 * and a NaN equals the same NaN, and bindings by their identity.
 **/
bool renderContextValuesEqual(const RenderContextValue& a,
                              const RenderContextValue& b);

/**
 * @brief The context variables something reads, or all of them.
 **/
class RenderContextReadSet {
public:
    RenderContextReadSet() = default;

    static RenderContextReadSet all();

    void add(const RenderContextName& name);
    void merge(const RenderContextReadSet& other);
    void setReadsAll();

    bool readsAll() const
    {
        return _readsAll;
    }

    bool empty() const
    {
        return !_readsAll && _names.empty();
    }

    bool contains(const RenderContextName& name) const;

    /**
     * @brief Sorted and unique. Empty when readsAll().
     **/
    const std::vector<RenderContextName>& names() const
    {
        return _names;
    }

    bool operator==(const RenderContextReadSet& other) const
    {
        return (_readsAll == other._readsAll) && (_names == other._names);
    }

    bool operator!=(const RenderContextReadSet& other) const
    {
        return !(*this == other);
    }

private:
    bool _readsAll = false;
    std::vector<RenderContextName> _names;
};

typedef std::shared_ptr<const RenderContextReadSet> RenderContextReadSetConstPtr;

/**
 * @brief Something attached to a knob whose value depends on context variables. A source whose
 * reads change after it was added must call invalidateRenderContextReads().
 **/
class ContextReadSource {
public:
    virtual ~ContextReadSource() { }

    virtual void appendContextReads(RenderContextReadSet* reads) const = 0;
};

typedef std::shared_ptr<ContextReadSource> ContextReadSourcePtr;

/**
 * @brief Moves whenever any read-set may differ: on adding, removing or editing a read source,
 * and on every node hash mark, which connections and expression edits raise.
 * Memoized read-sets are only valid for the generation read before computing them. MT-safe.
 **/
U64 getRenderContextReadsGeneration();

/**
 * @brief Whether a non-empty context was ever built in this process. Until one is, every node
 * renders under the empty context, so callers may skip looking up the one they render under.
 **/
bool renderContextsInUse();
void invalidateRenderContextReads();

/**
 * @brief An immutable map from namespaced variable names to values, shared by pointer. Its hash
 * depends only on the entries, never on the order they were set in, and is 0 only for the empty
 * context, so a node that reads no variable keeps context key 0.
 **/
class RenderContext
    : public std::enable_shared_from_this<RenderContext> {
public:
    typedef std::pair<RenderContextName, RenderContextValue> Entry;

    class Builder {
    public:
        Builder() = default;

        /**
         * @brief Starts from base's entries.
         **/
        explicit Builder(const RenderContextPtr& base);

        Builder& set(const RenderContextName& name,
                     const RenderContextValue& value);
        Builder& erase(const RenderContextName& name);

        RenderContextPtr build() const;

    private:
        std::map<RenderContextName, RenderContextValue> _entries;
    };

    static RenderContextPtr empty();

    /**
     * @brief This context with other's entries set over it: other wins on a shared name.
     **/
    RenderContextPtr overlay(const RenderContextPtr& other) const;

    /**
     * @brief Only the entries reads names; all of them if reads reads all.
     **/
    RenderContextPtr restrictTo(const RenderContextReadSet& reads) const;

    /**
     * @brief Null if name is not set.
     **/
    const RenderContextValue* find(const RenderContextName& name) const;

    bool isEmpty() const
    {
        return _entries.empty();
    }

    std::size_t size() const
    {
        return _entries.size();
    }

    /**
     * @brief Sorted by name.
     **/
    const std::vector<Entry>& entries() const
    {
        return _entries;
    }

    U64 hash() const
    {
        return _hash;
    }

    bool operator==(const RenderContext& other) const;

    bool operator!=(const RenderContext& other) const
    {
        return !(*this == other);
    }

private:
    explicit RenderContext(std::vector<Entry>&& sortedEntries);

    static RenderContextPtr create(std::vector<Entry>&& sortedEntries);

    std::vector<Entry> _entries;
    U64 _hash;
};

/**
 * @brief The bindings a context holds, its captured contexts' included, taken before something is
 * derived under the context and asked about once the result is ready. A binding's identity is
 * fixed when the context is built, but its value is read from the knob live, so a result stored
 * under a key carrying a binding is only good if the knob still has the content the identity
 * stands for and was not edited during the derive. Takes nothing and checks nothing for a context
 * without bindings.
 **/
class RenderContextBindingsSnapshot {
public:
    explicit RenderContextBindingsSnapshot(const RenderContextPtr& context);

    bool empty() const
    {
        return _bound.empty();
    }

    /**
     * @brief Whether every binding's knob, still alive, has the content its identity stands for.
     **/
    bool identitiesCurrent() const;

    /**
     * @brief Whether no node owning a bound knob was marked since construction.
     **/
    bool marksUnmoved() const;

    /**
     * @brief identitiesCurrent(), no knob content write in flight, then marksUnmoved(): any
     * write the derive may have read has finished and raised its marks by the last check.
     **/
    bool isCurrent() const;

private:
    struct Bound {
        const RenderContextBinding* binding;
        std::string name;
        NodePtr node;
        U64 marks;
    };

    void collect(const RenderContextPtr& context);

    RenderContextPtr _context;
    std::vector<Bound> _bound;
};

/**
 * @brief hash with a context key folded in. Context key 0 returns hash unchanged, so a node that
 * renders under no context keeps the hash it has without contexts.
 **/
U64 mixRenderContextKey(U64 hash,
                        U64 contextKey);

/**
 * @brief The nodes that read RenderContextName::viewerDisplay(), by an id naming each in its
 * project: while none does, viewers request their inputs under no context of their own. The
 * caller then marks the hash of every viewer. MT-safe.
 **/
void addViewerDisplayReader(const std::string& id);
void removeViewerDisplayReader(const std::string& id);
bool viewerDisplayHasReaders();

/**
 * @brief A hash of the ids of the readers, 0 while there are none. It names which nodes show
 * the viewer something else, and is the same in every session for the same readers, so the
 * images keyed by it in the disk cache never stand for another set of readers.
 **/
U64 getViewerDisplayState();

/**
 * @brief context with RenderContextName::viewerDisplay() set to getViewerDisplayState().
 **/
RenderContextPtr withViewerDisplay(const RenderContextPtr& context);

/**
 * @brief Whether context sets a loop variable (loop.*, loops.<name>.* or a loop fold's): an output
 * rendered under one is a single iteration or fold step, which the image cache would only fill.
 **/
bool renderContextHasLoopVariables(const RenderContextPtr& context);

/**
 * @brief Whether context sets a RenderContextName::oneUse() variable: an output rendered under
 * one is never asked for again, which the geometry cache would only fill.
 **/
bool renderContextHasOneUseVariables(const RenderContextPtr& context);

NATRON_NAMESPACE_EXIT

#endif // NATRON_ENGINE_RENDERCONTEXT_H
