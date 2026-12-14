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

#include "MtlxLibrary.h"

#include <exception>
#include <set>

#include <MaterialXFormat/File.h>
#include <MaterialXFormat/Util.h>
#include <MaterialXFormat/XmlIo.h>

#include "Engine/Nodes/Scene/UsdIncludes.h"

#ifdef emit
#define NATRON_MTLXLIBRARY_RESTORE_EMIT
#undef emit
#endif
#include <pxr/base/tf/diagnostic.h>
#include <pxr/imaging/hdMtlx/hdMtlx.h>
#ifdef NATRON_MTLXLIBRARY_RESTORE_EMIT
#undef NATRON_MTLXLIBRARY_RESTORE_EMIT
#define emit
#endif

PXR_NAMESPACE_USING_DIRECTIVE

namespace mx = MaterialX;

NATRON_NAMESPACE_ENTER

const MtlxLibrary&
MtlxLibrary::standard()
{
    static const MtlxLibrary library(std::vector<std::string> {});
    return library;
}

MtlxLibrary::MtlxLibrary(const std::vector<std::string>& extraSearchPaths)
    : _document(mx::createDocument())
{
    mx::FileSearchPath searchPath = HdMtlxSearchPaths();
    for (const std::string& path : extraSearchPaths) {
        searchPath.append(mx::FilePath(path));
    }
    mx::FileSearchPath scanned = searchPath;
    scanned.append(mx::getEnvironmentPath());

    // Loaded file by file rather than through mx::loadLibraries so one malformed plug-in library
    // costs only its own nodedefs instead of every library after it.
    std::set<std::string> loaded;
    for (const mx::FilePath& root : scanned) {
        for (const mx::FilePath& dir : root.getSubDirectories()) {
            for (const mx::FilePath& name : dir.getFilesInDirectory(mx::MTLX_EXTENSION)) {
                const mx::FilePath file = dir / name;
                if (!loaded.insert(file.asString()).second) {
                    continue;
                }
                try {
                    mx::loadLibrary(file, _document, searchPath);
                } catch (const std::exception& e) {
                    TF_WARN("Cannot load MaterialX library '%s': %s", file.asString().c_str(), e.what());
                }
            }
        }
    }

    // MaterialX builds a document's nodedef, implementation and port lookup tables on the first
    // lookup. Every per-material document reads this one as its data library from several sync
    // threads, so the tables are built here, once, before it is shared; nothing writes to the
    // document afterwards, which would discard them.
    (void)_document->getMatchingNodeDefs(std::string());
}

mx::NodeDefPtr
MtlxLibrary::nodeDef(const std::string& name) const
{
    return _document->getNodeDef(name);
}

static std::vector<mx::InterfaceElementPtr>
implementationsOf(const mx::NodeDefPtr& nodeDef)
{
    const mx::ConstDocumentPtr document = nodeDef->getDocument();
    std::vector<mx::InterfaceElementPtr> found = document->getMatchingImplementations(nodeDef->getQualifiedName(nodeDef->getName()));
    if (nodeDef->getQualifiedName(nodeDef->getName()) != nodeDef->getName()) {
        for (const mx::InterfaceElementPtr& impl : document->getMatchingImplementations(nodeDef->getName())) {
            found.push_back(impl);
        }
    }
    return found;
}

mx::NodeGraphPtr
MtlxLibrary::graphImplementation(const mx::NodeDefPtr& nodeDef)
{
    if (!nodeDef) {
        return mx::NodeGraphPtr();
    }
    const mx::DocumentPtr document = nodeDef->getDocument();
    for (const mx::InterfaceElementPtr& impl : implementationsOf(nodeDef)) {
        if (mx::NodeGraphPtr graph = impl->asA<mx::NodeGraph>()) {
            return graph;
        }
        if (mx::ImplementationPtr implementation = impl->asA<mx::Implementation>()) {
            if (implementation->hasNodeGraph()) {
                if (mx::NodeGraphPtr graph = document->getNodeGraph(implementation->getNodeGraph())) {
                    return graph;
                }
            }
        }
    }
    return mx::NodeGraphPtr();
}

bool
MtlxLibrary::hasImplementation(const mx::NodeDefPtr& nodeDef)
{
    return nodeDef && !implementationsOf(nodeDef).empty();
}

NATRON_NAMESPACE_EXIT
