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

#include "Global/Macros.h"

#include <cstdlib>
#include <fstream>
#include <iostream>
#include <map>
#include <set>
#include <sstream>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include <MaterialXCore/Document.h>
#include <MaterialXCore/Util.h>
#include <MaterialXFormat/File.h>
#include <MaterialXFormat/Util.h>

namespace mx = MaterialX;

namespace {
struct Library {
    mx::DocumentPtr doc;
    std::string searchPath;
    // Nodedef name to the nodegraph implementing it, and to the targets of its per-language
    // implementations.
    std::map<std::string, mx::NodeGraphPtr> graphs;
    std::map<std::string, std::set<std::string>> targets;
};

mx::FileSearchPath
librarySearchPath()
{
    mx::FileSearchPath path;
    for (const char* var : { "PXR_MTLX_STDLIB_SEARCH_PATHS", "MATERIALX_SEARCH_PATH" }) {
        const char* value = std::getenv(var);
        if (value && *value) {
            path.append(mx::FileSearchPath(value));
        }
    }
#ifdef NATRON_MTLX_SPIKE_USD_PREFIX
    path.append(mx::FilePath(NATRON_MTLX_SPIKE_USD_PREFIX));
    // USD ships the MaterialX libraries under its plugin resources, not at the prefix root.
    path.append(mx::FilePath(NATRON_MTLX_SPIKE_USD_PREFIX) / "lib" / "usd" / "usdMtlx" / "resources");
#endif
    path.append(mx::getDefaultDataSearchPath());

    return path;
}

const Library&
library()
{
    static const Library lib = []() {
        Library l;
        l.doc = mx::createDocument();
        const mx::FileSearchPath search = librarySearchPath();
        l.searchPath = search.asString();
        for (const mx::FilePath& root : search) {
            if ((root / "libraries").exists()) {
                l.searchPath += std::string("\n  root with libraries: ") + root.asString();
            }
        }
        mx::loadLibraries({ mx::FilePath("libraries") }, search, l.doc);
        // A nodedef can carry both a nodegraph and per-language implementations; the nodegraph is
        // what a translator into renderer-native nodes would inline.
        for (const mx::NodeGraphPtr& graph : l.doc->getNodeGraphs()) {
            const std::string nodeDef = graph->getAttribute("nodedef");
            if (!nodeDef.empty()) {
                l.graphs[nodeDef] = graph;
            }
        }
        for (const mx::ImplementationPtr& impl : l.doc->getImplementations()) {
            const std::string nodeDef = impl->getAttribute("nodedef");
            if (!nodeDef.empty()) {
                const std::string target = impl->getAttribute("target");
                l.targets[nodeDef].insert(target.empty() ? std::string("<any>") : target);
            }
        }

        return l;
    }();

    return lib;
}

struct Expansion {
    std::set<std::string> atomic;
    std::set<std::string> unresolved;
    std::set<std::string> inlined;
};

void
expand(const Library& lib,
       const mx::NodeDefPtr& nodeDef,
       Expansion* out,
       int depth)
{
    ASSERT_LT(depth, 64) << nodeDef->getName();
    const auto graph = lib.graphs.find(nodeDef->getName());
    if (graph == lib.graphs.end()) {
        out->atomic.insert(nodeDef->getName());

        return;
    }
    if (!out->inlined.insert(nodeDef->getName()).second) {
        return;
    }
    for (const mx::NodePtr& node : graph->second->getNodes()) {
        const mx::NodeDefPtr inner = node->getNodeDef();
        if (inner == nullptr) {
            out->unresolved.insert(node->getCategory() + ":" + node->getType() + " in " + graph->second->getName());
            continue;
        }
        expand(lib, inner, out, depth + 1);
    }
}

std::string
describe(const Library& lib,
         const std::string& nodeDefName)
{
    const mx::NodeDefPtr nd = lib.doc->getNodeDef(nodeDefName);
    std::ostringstream os;
    os << nodeDefName;
    if (nd != nullptr) {
        os << " [node=" << nd->getNodeString() << " group=" << nd->getNodeGroup() << "]";
    }
    const auto t = lib.targets.find(nodeDefName);
    os << " targets=";
    if (t == lib.targets.end()) {
        os << "none";
    } else {
        bool first = true;
        for (const std::string& target : t->second) {
            os << (first ? "" : ",") << target;
            first = false;
        }
    }

    return os.str();
}

void
checkExample(const char* name)
{
    const Library& lib = library();
    const mx::NodeDefPtr nd = lib.doc->getNodeDef(name);
    ASSERT_TRUE(nd != nullptr) << name << " not in the libraries found on " << lib.searchPath;
    Expansion e;
    expand(lib, nd, &e, 0);
    std::cout << "== " << name << ": " << e.inlined.size() << " nodegraphs inlined, " << e.atomic.size() << " atomic nodedefs, " << e.unresolved.size() << " unresolved nodes\n";
    for (const std::string& a : e.atomic) {
        std::cout << "   atomic " << describe(lib, a) << "\n";
        EXPECT_TRUE(lib.graphs.find(a) == lib.graphs.end()) << a << " is still nodegraph-implemented";
    }
    for (const std::string& u : e.unresolved) {
        std::cout << "   unresolved " << u << "\n";
    }
    EXPECT_FALSE(e.atomic.empty());
}
} // anon namespace

TEST(MtlxInlineSpike, LoadsLibraries)
{
    const Library& lib = library();
    std::cout << "MaterialX " << mx::getVersionString() << ", search path " << lib.searchPath << "\n";
    ASSERT_FALSE(lib.doc->getNodeDefs().empty()) << "no nodedefs loaded from " << lib.searchPath;
}

TEST(MtlxInlineSpike, ExpandsStandardSurface)
{
    checkExample("ND_standard_surface_surfaceshader");
}

TEST(MtlxInlineSpike, ExpandsUsdPreviewSurface)
{
    checkExample("ND_UsdPreviewSurface_surfaceshader");
}

TEST(MtlxInlineSpike, ExpandsCheckerboard)
{
    checkExample("ND_checkerboard_color3");
}

TEST(MtlxInlineSpike, ExpandsOpenPbr)
{
    checkExample("ND_open_pbr_surface_surfaceshader");
}

TEST(MtlxInlineSpike, ListsAtomicSet)
{
    const Library& lib = library();
    std::map<std::string, std::vector<std::string>> byGroup;
    std::set<std::string> reachedAtomic;
    std::set<std::string> unresolved;
    std::size_t graphImplemented = 0;
    std::size_t noImplementation = 0;
    for (const mx::NodeDefPtr& nd : lib.doc->getNodeDefs()) {
        if (lib.graphs.count(nd->getName())) {
            ++graphImplemented;
            Expansion e;
            expand(lib, nd, &e, 0);
            reachedAtomic.insert(e.atomic.begin(), e.atomic.end());
            unresolved.insert(e.unresolved.begin(), e.unresolved.end());
            continue;
        }
        if (!lib.targets.count(nd->getName())) {
            ++noImplementation;
        }
        const std::string group = nd->getNodeGroup().empty() ? std::string("<none>") : nd->getNodeGroup();
        byGroup[group].push_back(describe(lib, nd->getName()));
    }
    std::ostringstream report;
    std::size_t atomicCount = 0;
    report << "MaterialX " << mx::getVersionString() << "\n";
    report << "nodedefs " << lib.doc->getNodeDefs().size() << ", nodegraph-implemented " << graphImplemented << ", atomic " << (lib.doc->getNodeDefs().size() - graphImplemented) << " (of which without any implementation " << noImplementation << "), atomic reached by inlining " << reachedAtomic.size() << "\n";
    std::map<std::string, std::size_t> categories;
    for (const std::pair<const std::string, std::vector<std::string>>& g : byGroup) {
        report << "\n[" << g.first << "] " << g.second.size() << "\n";
        for (const std::string& line : g.second) {
            report << "  " << line << "\n";
        }
        atomicCount += g.second.size();
    }
    for (const std::pair<const std::string, std::vector<std::string>>& g : byGroup) {
        for (const std::string& line : g.second) {
            const std::size_t open = line.find("[node=");
            const std::size_t end = line.find(' ', open + 6);
            if ((open != std::string::npos) && (end != std::string::npos)) {
                ++categories[line.substr(open + 6, end - open - 6)];
            }
        }
    }
    report << "\natomic node categories " << categories.size() << "\n";
    for (const std::pair<const std::string, std::size_t>& c : categories) {
        report << "  " << c.first << " " << c.second << "\n";
    }
    report << "\nunresolved nodes inside nodegraphs " << unresolved.size() << "\n";
    for (const std::string& u : unresolved) {
        report << "  " << u << "\n";
    }
    std::cout << report.str();
    const char* outPath = std::getenv("MTLX_SPIKE_ATOMIC_OUT");
    if (outPath && *outPath) {
        std::ofstream out(outPath);
        out << report.str();
        EXPECT_TRUE(out.good()) << outPath;
    }
    EXPECT_GT(atomicCount, 0u);
    for (const std::string& a : reachedAtomic) {
        EXPECT_TRUE(lib.graphs.find(a) == lib.graphs.end()) << a;
    }
}
