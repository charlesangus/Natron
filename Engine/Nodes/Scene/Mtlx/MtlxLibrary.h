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

#ifndef Engine_Nodes_Scene_Mtlx_MtlxLibrary_h
#define Engine_Nodes_Scene_Mtlx_MtlxLibrary_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <string>
#include <vector>

#include <MaterialXCore/Definition.h>
#include <MaterialXCore/Document.h>
#include <MaterialXCore/Node.h>

NATRON_NAMESPACE_ENTER

/**
 * @brief The MaterialX nodedefs and their implementations, loaded from every directory on USD's
 * MaterialX search path (PXR_MTLX_PLUGIN_SEARCH_PATHS, PXR_MTLX_STDLIB_SEARCH_PATHS, then the
 * standard libraries USD was built with) plus any extra directories given. The document is
 * read-only once built and may be read from several threads; it is the data library of every
 * per-material document the translator builds, so nothing may add to or edit it.
 **/
class MtlxLibrary {
public:
    /**
     * @brief The process-wide library on USD's search path alone, loaded on first use.
     **/
    static const MtlxLibrary& standard();

    explicit MtlxLibrary(const std::vector<std::string>& extraSearchPaths);

    MtlxLibrary(const MtlxLibrary&) = delete;
    MtlxLibrary& operator=(const MtlxLibrary&) = delete;

    const MaterialX::DocumentPtr& document() const
    {
        return _document;
    }

    MaterialX::NodeDefPtr nodeDef(const std::string& name) const;

    /**
     * @brief The nodegraph implementing nodeDef in nodeDef's own document, or null when it has none.
     * A nodegraph is preferred over per-language implementations of the same nodedef, since only
     * the graph can be expressed in another renderer's nodes.
     **/
    static MaterialX::NodeGraphPtr graphImplementation(const MaterialX::NodeDefPtr& nodeDef);

    /**
     * @brief Whether nodeDef has any implementation in its document, nodegraph or per-language.
     **/
    static bool hasImplementation(const MaterialX::NodeDefPtr& nodeDef);

private:
    MaterialX::DocumentPtr _document;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Scene_Mtlx_MtlxLibrary_h
