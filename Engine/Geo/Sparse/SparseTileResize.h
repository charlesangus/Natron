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

#ifndef Engine_Geo_Sparse_SparseTileResize_h
#define Engine_Geo_Sparse_SparseTileResize_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <cstddef>
#include <string>
#include <vector>

#include "Engine/Geo/Sparse/SparseTileField.h"

NATRON_NAMESPACE_ENTER

/**
 * @brief Every Bounds control of the solver. Lengths (size, padding, falloff, blendwidth) are in
 * world units; rates multiply speed in world units per second to give a world length.
 **/
struct SparseTileResizeSettings {
    /** @brief Clips the active set to the box of @c size around @c center; Dense mode needs it. */
    bool limitMaximumSize = false;
    SparseTileVec3d size { 0., 0., 0. };
    SparseTileVec3d center { 0., 0., 0. };

    /** @brief Fixed padding around reference voxels, used when expandByVelocity is off; also scales the blend band. */
    double padding = 0.;

    /** @brief Scalar fields whose voxels above @c referenceThreshold seed the active set. */
    std::vector<std::string> referenceFields;
    float referenceThreshold = 0.f;

    /** @brief Scalar fields whose tiles holding any non-background voxel stay active, unpadded. */
    std::vector<std::string> extraFields;

    /** @brief Seed from whole tiles rather than from the tight extent of the voxels above threshold. */
    bool resizeInFullTiles = false;

    bool extrapolateVelocityIntoNewTiles = false;

    /**
     * @brief Minimum blending rate (1 / length) of the extrapolated velocity toward the background.
     * At distance d from the previous region the weight is
     * min(1 - d / band, exp(-falloff * d)), with band = blendwidth * padding, and 0 for d >= band.
     **/
    double falloff = 0.;

    /** @brief Multiplier of the effective padding giving the blend band width. */
    double blendwidth = 0.;

    /**
     * @brief Replaces fixed padding with minPadding growing by expansionRate * speed along the
     * velocity direction and by tangentialRate * speed perpendicular to it, each clamped to
     * [min(minPadding, maxPadding), maxPadding]. maxPadding also clamps padding, which sets the
     * blend band, so padding above maxPadding acts as maxPadding. The side opposite the motion only gets minPadding.
     **/
    bool expandByVelocity = false;
    double minPadding = 0.;
    double maxPadding = 0.;
    double expansionRate = 0.;
    double tangentialRate = 0.;

    /** @brief Every tile inside the maximum size box is active. */
    bool dense = false;
};

struct SparseTileResizeResult {
    std::size_t tilesAdded = 0;
    std::size_t tilesRemoved = 0;
    std::size_t velocityVoxelsExtrapolated = 0;
};

/**
 * @brief The sorted tile coordinates the settings select for @p field as it stands. Throws
 * std::invalid_argument for an unknown field name, a negative or non-finite length or rate, Dense
 * mode without a maximum size. A maximum size box or padded region reaching past
 * [kSparseTileCoordMin, kSparseTileCoordMax] is clipped to it.
 **/
std::vector<SparseTileCoord> sparseTileResizeActiveSet(const SparseTileField& field,
                                                       const SparseTileResizeSettings& settings);

/**
 * @brief Re-activates @p field's tiles per @p settings. Entering tiles take every field's
 * background; with extrapolateVelocityIntoNewTiles their velocity is instead extended layer by
 * layer from the voxels that stayed active, then blended to the velocity background within blendwidth * padding. The result
 * does not depend on the thread count.
 **/
SparseTileResizeResult sparseTileResize(SparseTileField& field,
                                        const SparseTileResizeSettings& settings);

/**
 * @brief The sorted union of the boxes [seed + lo, seed + hi] over @p seeds, clipped to
 * [kSparseTileCoordMin, kSparseTileCoordMax], dilated one axis at a time.
 **/
std::vector<SparseTileCoord> sparseTileDilate(const std::vector<SparseTileCoord>& seeds,
                                              const int lo[3],
                                              const int hi[3]);

/** @brief The same set as sparseTileDilate, built by uniting one box per seed. */
std::vector<SparseTileCoord> sparseTileDilateByBoxes(const std::vector<SparseTileCoord>& seeds,
                                                     const int lo[3],
                                                     const int hi[3]);

NATRON_NAMESPACE_EXIT

#endif // Engine_Geo_Sparse_SparseTileResize_h
