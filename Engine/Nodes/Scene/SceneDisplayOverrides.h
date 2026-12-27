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

#ifndef NATRON_ENGINE_SCENEDISPLAYOVERRIDES_H
#define NATRON_ENGINE_SCENEDISPLAYOVERRIDES_H

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <map>
#include <string>

#include "Engine/Nodes/Scene/UsdIncludes.h"

#ifdef emit
#define NATRON_SCENEDISPLAYOVERRIDES_RESTORE_EMIT
#undef emit
#endif
#include <pxr/imaging/hd/dataSource.h>
#include <pxr/imaging/hd/dataSourceLocator.h>
#include <pxr/usd/sdf/path.h>
#ifdef NATRON_SCENEDISPLAYOVERRIDES_RESTORE_EMIT
#undef NATRON_SCENEDISPLAYOVERRIDES_RESTORE_EMIT
#define emit
#endif

NATRON_NAMESPACE_ENTER

/**
 * @brief How the viewer shows one gprim in colours of its own, for display alone: a displayColor
 * primvar, and a material served beside the scene that shades with it in place of whatever the
 * gprim and its geomSubsets bind. The material is UsdPreviewSurface reading displayColor rather
 * than a renderer's fallback surface, which Cycles' does not read. Nothing reaches any layer.
 *
 * With checkerPrimvar set the gprim shows a checker over the texture coordinates that primvar
 * holds instead, from a second private material, and its displayColor is left as it is. The
 * material reads a private copy of the primvar, so that one material serves every gprim whatever
 * its texture coordinates are called.
 */
struct SceneDisplayOverride {
    PXR_NS::VtVec3fArray displayColor;
    PXR_NS::TfToken interpolation;
    PXR_NS::TfToken checkerPrimvar;

    bool operator==(const SceneDisplayOverride& other) const
    {
        return (checkerPrimvar == other.checkerPrimvar) && (interpolation == other.interpolation) && (displayColor == other.displayColor);
    }

    bool isChecker() const
    {
        return !checkerPrimvar.IsEmpty();
    }

    // The gprim's data with its displayColor primvar, or the checker's copy of its texture
    // coordinates, and its whole materialBindings replaced.
    PXR_NS::HdContainerDataSourceHandle applyTo(const PXR_NS::TfToken& primType,
                                                const PXR_NS::HdContainerDataSourceHandle& primData) const;

    // A geomSubset of the gprim, its data with its whole materialBindings replaced by the private material's.
    PXR_NS::HdContainerDataSourceHandle bindSubset(const PXR_NS::HdContainerDataSourceHandle& subsetData) const;

    // Where the private materials live, a root no stage path can take.
    static const PXR_NS::SdfPath& getRootPath();
    static const PXR_NS::SdfPath& getMaterialPath();
    // The private material prim's data.
    static const PXR_NS::HdContainerDataSourceHandle& getMaterialData();
    static const PXR_NS::SdfPath& getCheckerMaterialPath();
    // The checker material prim's data, reading the image file @p texture, which may hold <UDIM>;
    // an even grey when it is empty or cannot be read.
    static PXR_NS::HdContainerDataSourceHandle getCheckerMaterialData(const std::string& texture, double opacity);

    static const PXR_NS::HdDataSourceLocator& getDisplayColorLocator();
    static const PXR_NS::HdDataSourceLocatorSet& getDisplayColorLocators();
    // The checker's copy of the texture coordinates.
    static const PXR_NS::HdDataSourceLocator& getCheckerPrimvarLocator();
    static const PXR_NS::HdDataSourceLocatorSet& getBindingLocators();
    // All of the above.
    static const PXR_NS::HdDataSourceLocatorSet& getGprimLocators();

    // Whether a prim of this type takes an override. Volumes and instancers do not.
    static bool takesOverride(const PXR_NS::TfToken& primType);
};

// By gprim path, sorted so the notices a change sends go out in path order. A struct rather than
// an alias so Gui headers can forward-declare it and stay free of pxr includes.
struct SceneDisplayOverrides : std::map<PXR_NS::SdfPath, SceneDisplayOverride> {
    // The image the checker material reads.
    std::string checkerTexture;
    // How far the checker shows over a flat mid-grey, from 0 to 1.
    double checkerOpacity = 1.;

    // Whether any override shows the checker. Walks them all.
    bool hasChecker() const;
};

NATRON_NAMESPACE_EXIT

#endif // NATRON_ENGINE_SCENEDISPLAYOVERRIDES_H
