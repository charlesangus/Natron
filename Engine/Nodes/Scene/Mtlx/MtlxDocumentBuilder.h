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

#ifndef Engine_Nodes_Scene_Mtlx_MtlxDocumentBuilder_h
#define Engine_Nodes_Scene_Mtlx_MtlxDocumentBuilder_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <MaterialXCore/Document.h>

#include "Engine/Nodes/Scene/UsdIncludes.h"

#ifdef emit
#define NATRON_MTLXDOCUMENTBUILDER_H_RESTORE_EMIT
#undef emit
#endif
#include <pxr/base/tf/token.h>
#include <pxr/imaging/hd/materialNetworkInterface.h>
#ifdef NATRON_MTLXDOCUMENTBUILDER_H_RESTORE_EMIT
#undef NATRON_MTLXDOCUMENTBUILDER_H_RESTORE_EMIT
#define emit
#endif

NATRON_NAMESPACE_ENTER

class MtlxLibrary;

/**
 * @brief The MaterialX document of one terminal of network: terminalNode, the nodes upstream of
 * its connectionNames gathered into one nodegraph, and a material node, named, typed and valued
 * exactly as hdMtlx's HdMtlxCreateMtlxDocumentFromHdMaterialNetworkInterface builds them, then
 * upgraded from the network's mtlx:version (1.38 when unset) and validated, warning on failure.
 * Instead of a copy of the library, the document refers to library's document as its data
 * library, so it holds only the network's own elements; a network authored before 1.38 gets its
 * own copy, because that upgrade rewrites every nodedef and nodegraph the document reaches. The
 * library document is only read.
 * Returns null when network is null.
 **/
MaterialX::DocumentPtr mtlxBuildTerminalDocument(PXR_NS::HdMaterialNetworkInterface* network,
                                                 const PXR_NS::TfToken& terminalNode,
                                                 const PXR_NS::TfTokenVector& connectionNames,
                                                 const MtlxLibrary& library);

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Scene_Mtlx_MtlxDocumentBuilder_h
