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

#ifndef Engine_Nodes_Scene_SceneComposedCopy_h
#define Engine_Nodes_Scene_SceneComposedCopy_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <functional>
#include <utility>
#include <vector>

#include "Engine/Nodes/Scene/UsdIncludes.h"

NATRON_NAMESPACE_ENTER

/**
 * @brief Authoring what a composed stage resolves for its prims as plain specs of a layer, with
 * no composition arcs left: the copy SceneLook bakes looks with and SceneComponent captures
 * geometry with.
 **/
namespace ComposedCopy {
/**
 * @brief Calls aborted every few hundred polls, and stays true once it returned true. aborted
 * must outlive the poll.
 **/
class AbortPoll {
public:
    explicit AbortPoll(const std::function<bool()>& aborted)
        : _aborted(aborted)
    {
    }

    bool operator()();

private:
    const std::function<bool()>& _aborted;
    unsigned _count = 0;
    bool _hit = false;
};

/**
 * @brief value with every relative asset path in it made absolute against anchor, the layer that
 * authored it. value itself when anchor is null or value holds no asset path.
 **/
PXR_NS::VtValue anchorAssets(const PXR_NS::VtValue& value,
                             const PXR_NS::SdfLayerHandle& anchor);

/**
 * @brief Copies composed prims and properties into a layer, moving the paths they hold by the
 * moves it is given.
 **/
class Copier {
public:
    explicit Copier(const PXR_NS::SdfLayerHandle& layer)
        : _layer(layer)
    {
    }

    /**
     * @brief Every path under from is copied, and every copied path value naming it is written,
     * under to instead. The longest matching from wins for paths; membership expressions apply
     * the moves in the order they were added, so no move's from may lie under an earlier move's
     * to.
     **/
    void addMove(const PXR_NS::SdfPath& from,
                 const PXR_NS::SdfPath& to)
    {
        _moves.emplace_back(from, to);
    }

    PXR_NS::SdfPath remap(const PXR_NS::SdfPath& path) const;
    PXR_NS::SdfPathVector remap(const PXR_NS::SdfPathVector& paths) const;
    // A path expression with the moves applied; any other value unchanged.
    PXR_NS::VtValue remapExpression(const PXR_NS::VtValue& value) const;

    // Prepends to spec's apiSchemas the schemas it does not already prepend.
    static void addApiSchemas(const PXR_NS::SdfPrimSpecHandle& spec,
                              const PXR_NS::TfTokenVector& schemas);

    /**
     * @brief Authors on spec the metadata object holds that the copy does not author itself or
     * that composition has already resolved, without Natron's own custom data.
     **/
    void copyMetadata(const PXR_NS::UsdObject& object,
                      const PXR_NS::SdfSpecHandle& spec) const;

    /**
     * @brief Authors property on primSpec, unless the layer already holds it there: metadata,
     * default and time samples with their asset paths anchored, connections and targets moved.
     * False, with failedPath() set, when USD refuses the spec.
     **/
    bool copyProperty(const PXR_NS::UsdProperty& property,
                      const PXR_NS::SdfPrimSpecHandle& primSpec);

    /**
     * @brief Authors prim at path as a def spec with its type, applied API schemas, metadata and
     * every authored property; not its children. False, with failedPath() set, when USD refuses
     * a spec.
     **/
    bool copyPrim(const PXR_NS::UsdPrim& prim,
                  const PXR_NS::SdfPath& path);

    // The spec the last failed copy could not author.
    const PXR_NS::SdfPath& failedPath() const
    {
        return _failedPath;
    }

    const PXR_NS::SdfLayerHandle& layer() const
    {
        return _layer;
    }

private:
    bool copyAttribute(const PXR_NS::UsdAttribute& attribute,
                       const PXR_NS::SdfPrimSpecHandle& primSpec);
    bool copyRelationship(const PXR_NS::UsdRelationship& relationship,
                          const PXR_NS::SdfPrimSpecHandle& primSpec);

    PXR_NS::SdfLayerHandle _layer;
    std::vector<std::pair<PXR_NS::SdfPath, PXR_NS::SdfPath>> _moves;
    PXR_NS::SdfPath _failedPath;
};
} // namespace ComposedCopy

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Scene_SceneComposedCopy_h
