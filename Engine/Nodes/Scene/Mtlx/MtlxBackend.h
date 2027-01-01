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

#ifndef Engine_Nodes_Scene_Mtlx_MtlxBackend_h
#define Engine_Nodes_Scene_Mtlx_MtlxBackend_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <functional>
#include <map>
#include <set>
#include <string>
#include <vector>

#include "Engine/Nodes/Scene/Mtlx/MtlxNetwork.h"

#ifdef emit
#define NATRON_MTLXBACKEND_RESTORE_EMIT
#undef emit
#endif
#include <pxr/base/gf/vec3f.h>
#include <pxr/base/vt/value.h>
#ifdef NATRON_MTLXBACKEND_RESTORE_EMIT
#undef NATRON_MTLXBACKEND_RESTORE_EMIT
#define emit
#endif

NATRON_NAMESPACE_ENTER

/**
 * @brief hint made into a single prim-name token (anything but letters, digits and '_' becomes '_',
 * and a leading digit gets a '_' in front), then suffixed _2, _3, ... until it is not in used. The
 * result is added to used.
 **/
std::string mtlxUniqueName(const std::string& hint, std::set<std::string>& used);

/**
 * @brief The frame the translation running on this thread was asked for, which an expand hook reads
 * through current() for the frame and time nodes. Reading it marks the scope as time dependent, so
 * the caller knows the result goes stale when the frame changes. Scopes nest; outside any, current()
 * is 1 and marks nothing.
 **/
class MtlxFrameScope {
public:
    explicit MtlxFrameScope(double frame);
    ~MtlxFrameScope();
    MtlxFrameScope(const MtlxFrameScope&) = delete;
    MtlxFrameScope& operator=(const MtlxFrameScope&) = delete;

    bool timeDependent() const
    {
        return _timeDependent;
    }

    static double current();

private:
    MtlxFrameScope* _previous;
    double _frame;
    bool _timeDependent = false;
};

/**
 * @brief The node an expand hook replaces, and where it puts the native nodes that replace it.
 *
 * source() is the MaterialX node: its nodedef, its inputs by their MaterialX names with every
 * unconnected input carrying a value, and its connections already pointing at the native nodes
 * upstream. The hook adds native nodes with addNode() and says, with setOutput(), which native
 * output stands for each MaterialX output that downstream nodes or terminals read.
 **/
class MtlxExpansion {
public:
    MtlxExpansion(std::string name, MtlxNode source, MtlxNetwork& network, std::set<std::string>& usedNames,
                  std::map<std::string, MtlxConnection>* shared = nullptr);

    const std::string& name() const
    {
        return _name;
    }

    const MtlxNode& source() const
    {
        return _source;
    }

    /**
     * @brief Adds node and returns its name, which is name() itself for the first node added with an
     * empty suffix and otherwise name()_suffix, made unique in the network.
     **/
    std::string addNode(const std::string& suffix, MtlxNode node);

    void setOutput(const std::string& output, const MtlxConnection& connection);

    /**
     * @brief Says that one MaterialX output is several native connections, in order, such as the
     * three-wide part of a color4 and then its fourth component. A downstream expansion reading the
     * output gets the first in its source connections and the rest in MtlxNode::trailing; a node
     * mapped without expand, and a terminal, take one connection, so reading a split output there
     * is untranslatable. ports must not be empty.
     **/
    void setSplitOutput(const std::string& output, const std::vector<MtlxConnection>& ports);

    /**
     * @brief A native node already in the network, such as one an input connection points at. Null
     * when there is none by that name. Hooks that scale or fold an upstream value read it and add a
     * modified copy; they never change the original, which other nodes may share.
     **/
    const MtlxNode* nativeNode(const std::string& name) const;

    /**
     * @brief The connection an earlier expansion of the same material stored under key with share(),
     * or null. Expansions that compute the same value from the same inputs use it to build the
     * native nodes for that value once. Always null for an expansion made without a shared store.
     **/
    const MtlxConnection* shared(const std::string& key) const;

    void share(const std::string& key, const MtlxConnection& connection);

    const std::map<std::string, MtlxConnection>& outputs() const
    {
        return _outputs;
    }

    /**
     * @brief For each split output, the connections after the first.
     **/
    const std::map<std::string, std::vector<MtlxConnection>>& trailingOutputs() const
    {
        return _trailing;
    }

    /**
     * @brief Records why the node cannot be expanded and returns false, for `return e.fail(...)`.
     **/
    bool fail(std::string detail);

    const std::string& error() const
    {
        return _error;
    }

    /**
     * @brief Notes that the native form only approximates this MaterialX input as it is authored, for
     * an input whose approximation depends on what drives it.
     **/
    void approximate(const std::string& input)
    {
        _approximated.insert(input);
    }

    const std::set<std::string>& approximated() const
    {
        return _approximated;
    }

private:
    std::set<std::string> _approximated;
    std::string _name;
    MtlxNode _source;
    MtlxNetwork& _network;
    std::set<std::string>& _usedNames;
    std::map<std::string, MtlxConnection>* _shared;
    bool _ownNameUsed = false;
    std::map<std::string, MtlxConnection> _outputs;
    std::map<std::string, std::vector<MtlxConnection>> _trailing;
    std::string _error;
};

/**
 * @brief Returns false (after MtlxExpansion::fail) when the node, as authored, has no native form.
 **/
using MtlxExpandFn = std::function<bool(MtlxExpansion&)>;

/**
 * @brief How one MaterialX input reaches the native node.
 *
 * A value is swizzled first, then scaled. swizzle picks components by x/y/z/w or r/g/b/a and fills
 * with 0 or 1, and its length sets the result's size (float, vector2, vector3, vector4). scale
 * multiplies a float or every component of a vector. A connected input can take neither: the native
 * network would need a node to do it, so such a node maps through expand instead.
 *
 * approximate marks an input the native node only approximates. Set away from its nodedef default,
 * or connected, it gives the material an approximation note.
 *
 * assetAsString turns an asset path value into a string holding its resolved path, or its authored
 * path when it has none, for a native attribute that takes a file name as a plain string. A string
 * value is left as it is, and the input keeps its type, so a file's colour space still resolves.
 **/
struct MtlxInputMapping {
    std::string name;
    bool drop = false;
    float scale = 1.f;
    std::string swizzle;
    std::string type;
    bool approximate = false;
    bool assetAsString = false;
};

/**
 * @brief How one nodedef becomes native nodes.
 *
 * Without expand, the node becomes one node of id target under the same name. Its inputs keep their
 * MaterialX names unless inputs renames them, its outputs likewise through outputs, and constants
 * adds fixed native parameters. With expand, the hook builds the native nodes instead and target,
 * outputs, constants and the renames are not used; inputs still flags approximate ones.
 *
 * direct keeps the node whole even when MaterialX implements it as a nodegraph, so a renderer's own
 * surface shader can stand in for the graph. A node mapped without direct is part of the atomic set:
 * the translator inlines nodegraphs until every node is in it.
 *
 * readers, when not empty, lists the only nodedefs whose nodes may read this node's outputs, for a
 * node whose native form exists only as part of its reader's. Read by any other node, or by a
 * terminal, the node makes the material untranslatable with readerError as the reason. When
 * readerInput is not empty, a reader may read it only through that input.
 *
 * condition, when not empty, states what else the node needs to translate, which its expansion
 * checks and the translator does not, so that the condition can be listed beside the readers.
 **/
struct MtlxNodeMapping {
    std::string target;
    bool direct = false;
    std::set<std::string> readers;
    std::string readerError;
    std::string readerInput;
    std::string condition;
    std::map<std::string, MtlxInputMapping> inputs;
    std::map<std::string, std::string> outputs;
    std::map<std::string, MtlxParameter> constants;
    MtlxExpandFn expand;
};

enum class MtlxTerminal {
    Surface,
    Displacement,
    Volume
};

/**
 * @brief The terminal a Hydra material terminal name (surface, displacement, volume) stands for, false
 * for any other name.
 **/
bool mtlxTerminalKind(const std::string& name, MtlxTerminal* kind);

/**
 * @brief What a renderer can take from a MaterialX network, as a table of nodedef mappings.
 *
 * Nodedef names are qualified (namespace:name) when the nodedef sits in a namespace. A rejected
 * category fails the material before inlining: some nodegraphs (blur's) reduce to a pass-through,
 * which would otherwise translate silently into the wrong look.
 *
 * The material's surface, displacement and volume terminals are renamed to the backend's terminal
 * names; a terminal the backend leaves unnamed makes the material untranslatable. fallback() is the
 * whole native network an untranslatable material renders with, flat fallbackColour() unlit, in
 * the backend's own nodes.
 *
 * The lookups are virtual so a backend can answer from something other than the table, but a
 * backend that only fills the table needs no subclass.
 **/
class MtlxBackend {
public:
    explicit MtlxBackend(std::string context);
    virtual ~MtlxBackend() = default;

    static PXR_NS::GfVec3f fallbackColour()
    {
        return PXR_NS::GfVec3f(1.f, 0.f, 1.f);
    }

    /**
     * @brief The Hydra material render context the translated network is served under.
     **/
    const std::string& context() const
    {
        return _context;
    }

    void map(const std::string& nodeDef, MtlxNodeMapping mapping);
    void reject(const std::string& category);
    void setTerminal(MtlxTerminal terminal, const std::string& name);
    void setFallback(MtlxNetwork network);

    /**
     * @brief Makes the translated network drop every native node no terminal reaches. For a backend
     * whose expansions add nodes for outputs that nothing reads.
     **/
    void setPrunesUnusedNodes(bool prune)
    {
        _prunesUnusedNodes = prune;
    }

    bool prunesUnusedNodes() const
    {
        return _prunesUnusedNodes;
    }

    /**
     * @brief Makes a translated network that has terminal also carry the material config key set
     * to value, unless the material already sets that key.
     **/
    void setTerminalConfig(MtlxTerminal terminal, const std::string& key, const PXR_NS::VtValue& value);

    /**
     * @brief The config the backend adds for a network that has terminal.
     **/
    virtual std::map<std::string, PXR_NS::VtValue> terminalConfig(MtlxTerminal terminal) const;

    virtual const MtlxNodeMapping* mapping(const std::string& nodeDef) const;

    virtual bool isAtomic(const std::string& nodeDef) const;

    virtual bool mapsDirectly(const std::string& nodeDef) const;

    virtual bool rejectsCategory(const std::string& category) const;

    /**
     * @brief The backend's name for terminal, empty when the renderer cannot take it.
     **/
    virtual std::string terminal(MtlxTerminal terminal) const;

    virtual MtlxNetwork fallback() const;

    /**
     * @brief fallback() cut down to the shape of a material whose terminals are authored: its surface
     * terminal, plus each other terminal of an authored kind, with the nodes those reach. A renderer
     * may need a terminal the material relies on (a volume prim's volume shader), while one the
     * material never had would change how the fallback renders on its geometry.
     **/
    MtlxNetwork fallbackFor(const std::set<MtlxTerminal>& authored) const;

private:
    std::string _context;
    std::map<std::string, MtlxNodeMapping> _mappings;
    std::set<std::string> _rejected;
    std::map<MtlxTerminal, std::string> _terminals;
    std::map<MtlxTerminal, std::map<std::string, PXR_NS::VtValue>> _terminalConfig;
    MtlxNetwork _fallback;
    bool _prunesUnusedNodes = false;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Scene_Mtlx_MtlxBackend_h
