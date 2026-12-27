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

#include <memory>
#include <set>
#include <string>
#include <vector>

#include "Engine/Nodes/Scene/Mtlx/MtlxBackend.h"
#include "Engine/Nodes/Scene/Mtlx/MtlxColour.h"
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
        BadGraph,
        UnknownColourSpace
    };

    Reason reason;
    std::string node;
    std::string nodeDef;
    std::string detail;
};

/**
 * @brief An input the backend only approximates, set away from its nodedef default or connected.
 * node and nodeDef are as in MtlxUntranslatable.
 **/
struct MtlxApproximation {
    std::string node;
    std::string nodeDef;
    std::string input;
};

/**
 * @brief Whether the backend translates every node of a nodedef, and when it does not, the first
 * nodedef that stops it.
 **/
struct MtlxSupport {
    bool supported = false;
    std::string reason;
};

/**
 * @brief A translated material. network is the backend's native network: node ids are the backend's
 * (MtlxNode::nodeDef holds the native id, category and type stay the MaterialX node's), inputs carry
 * native names and terminals the backend's terminal names. network is empty whenever anything in it
 * was untranslatable, since a material missing a node would render as something other than what was
 * authored; approximations are then empty too, as nothing of the material renders.
 **/
struct MtlxTranslation {
    MtlxNetwork network;
    std::vector<MtlxUntranslatable> untranslatable;
    std::vector<MtlxApproximation> approximations;
    // The material's own terminals, which shape the fallback it renders with when untranslatable.
    std::set<MtlxTerminal> authored;

    bool translated() const
    {
        return untranslatable.empty() && !network.terminals.empty();
    }
};

/**
 * @brief Turns a Hydra MaterialX network into a backend's native network, by inlining nodegraph
 * implementations until only atomic or directly mapped nodes are left and then mapping each node
 * through the backend's table. The network is first built into a per-terminal MaterialX document
 * that reads the shared library as its data library, and upgraded when it was authored against an
 * older MaterialX version. Each translation is independent, so translate() may run on several
 * threads at once.
 **/
class MtlxTranslator {
public:
    /**
     * @brief colour carries the project's OCIO config and working space for this translation. Colour
     * constants with a resolved colour space are converted into the working space, and image
     * colour spaces become the config's names. A space the config cannot resolve is an
     * UnknownColourSpace error naming it. With a null colour, values are left as authored. The
     * result depends on colour->cacheKey(), so a cache of translations keys on it.
     **/
    explicit MtlxTranslator(const MtlxBackend& backend, const MtlxLibrary& library = MtlxLibrary::standard(),
                            std::shared_ptr<const MtlxColour> colour = nullptr);

    MtlxTranslation translate(PXR_NS::HdMaterialNetworkInterface* network) const;

    /**
     * @brief Whether a node of nodeDef translates: it is mapped, or it is not rejected and its
     * nodegraph implementation reduces to nodedefs that translate. This follows the order the
     * translation itself decides in, without needing a material; reason is empty when supported.
     **/
    MtlxSupport supports(const MaterialX::NodeDefPtr& nodeDef) const;

    /**
     * @brief Translates network and replaces its contents with the result, or with the backend's
     * fallback when the material is untranslatable. Over an HdDataSourceMaterialNetworkInterface,
     * Finish() then gives the network to serve under the backend's context.
     **/
    MtlxTranslation translateInPlace(PXR_NS::HdMaterialNetworkInterface* network) const;

    /**
     * @brief The network translation renders with: its own, or the backend's fallback in the shape of
     * the authored terminals (MtlxBackend::fallbackFor).
     **/
    MtlxNetwork renderedNetwork(const MtlxTranslation& translation) const;

    /**
     * @brief The kinds of network's terminals, ignoring names that are no MaterialX terminal.
     **/
    static std::set<MtlxTerminal> authoredTerminals(const PXR_NS::HdMaterialNetworkInterface* network);

    /**
     * @brief Replaces every node and terminal of target with network. Node names are written as
     * given, so they must be valid single prim-name tokens.
     **/
    static void write(const MtlxNetwork& network, PXR_NS::HdMaterialNetworkInterface* target);

private:
    const MtlxBackend& _backend;
    const MtlxLibrary& _library;
    std::shared_ptr<const MtlxColour> _colour;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Scene_Mtlx_MtlxTranslator_h
