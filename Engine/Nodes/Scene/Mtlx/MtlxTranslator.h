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

#ifndef Engine_Nodes_Scene_Mtlx_MtlxTranslator_h
#define Engine_Nodes_Scene_Mtlx_MtlxTranslator_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <string>
#include <vector>

#include "Engine/Nodes/Scene/Mtlx/MtlxBackend.h"
#include "Engine/Nodes/Scene/Mtlx/MtlxLibrary.h"
#include "Engine/Nodes/Scene/Mtlx/MtlxNetwork.h"

#ifdef emit
#define NATRON_MTLXTRANSLATOR_RESTORE_EMIT
#undef emit
#endif
#include <pxr/imaging/hd/materialNetworkInterface.h>
#ifdef NATRON_MTLXTRANSLATOR_RESTORE_EMIT
#undef NATRON_MTLXTRANSLATOR_RESTORE_EMIT
#define emit
#endif

NATRON_NAMESPACE_ENTER

/**
 * @brief Why a node of a material could not be translated. node is the Hydra node name as authored
 * in the material network, even when the failure is deep inside a nodegraph it was inlined into;
 * nodeDef is the nodedef that failed, which for an inlined node is the inner one.
 **/
struct MtlxUntranslatable {
    enum class Reason {
        UnknownNodeDef,
        NoImplementation,
        NotSupported,
        Rejected,
        BadGraph
    };

    Reason reason;
    std::string node;
    std::string nodeDef;
    std::string detail;
};

/**
 * @brief A translated material. network is empty whenever anything in it was untranslatable, since a
 * material missing a node would render as something other than what was authored.
 **/
struct MtlxTranslation {
    MtlxNetwork network;
    std::vector<MtlxUntranslatable> untranslatable;

    bool translated() const
    {
        return untranslatable.empty() && !network.terminals.empty();
    }
};

/**
 * @brief Turns a Hydra MaterialX network into a network of nodes a backend can take, by inlining
 * nodegraph implementations until only atomic or directly mapped nodes are left. The network is
 * first normalised by hdMtlx into a MaterialX document, which upgrades networks authored against
 * older MaterialX versions. Each translation is independent, so translate() may run on several
 * threads at once.
 **/
class MtlxTranslator {
public:
    explicit MtlxTranslator(const MtlxBackend& backend, const MtlxLibrary& library = MtlxLibrary::standard());

    MtlxTranslation translate(PXR_NS::HdMaterialNetworkInterface* network) const;

private:
    const MtlxBackend& _backend;
    const MtlxLibrary& _library;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Scene_Mtlx_MtlxTranslator_h
