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

#ifndef Engine_Nodes_Geometry_GeoNodeHandles_h
#define Engine_Nodes_Geometry_GeoNodeHandles_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <array>
#include <vector>

#include "Engine/EngineFwd.h"
#include "Engine/Geo/GeoOpUtils.h"

NATRON_NAMESPACE_ENTER

/**
 * @brief Handles a geometry node offers in the 3D view on its own knobs: a frame in world space,
 * and for each part of the handle the knob dimensions a drag of it writes.
 *
 * Parts are numbered as the view's gizmo numbers its handles, kind * 3 + axis with the kinds
 * translate, rotate, scale and plane, then kUniformScalePart for the centre box. A plane part
 * moves along the translate parts of the two other axes, so it has no bindings of its own and is
 * offered when both of those are. A pivot move drags the translate and plane parts and writes
 * pivot, keeping the geometry where it is.
 **/
struct GeoNodeHandle {
    typedef std::array<double, 3> Vec3;

    static constexpr int kNumParts = 13;
    static constexpr int kPlaneFirstPart = 9;
    static constexpr int kUniformScalePart = 12;

    /**
     * @brief A knob dimension a part writes, with its value when the handle was read. A translate
     * or rotate part adds factor times the drag's amount; a scale part multiplies by the drag's
     * factor raised to factor.
     **/
    struct Binding {
        KnobDoubleWPtr knob;
        int dimension = 0;
        double factor = 1.;
        double value = 0.;
    };

    Vec3 origin { 0., 0., 0. };
    // Per axis: the world direction and length of one unit of translate, the axis the ring turns
    // about, and the direction the box stretches along.
    std::array<Vec3, 3> axes {};
    std::array<Vec3, 3> rotateAxes {};
    std::array<Vec3, 3> scaleAxes {};
    std::array<std::vector<Binding>, kNumParts> bindings;

    // The pivot knob's dimensions and the frame's linear part (row-major 3x3), for pivot moves;
    // no pivot moves without them.
    bool hasPivot = false;
    std::array<Binding, 3> pivot;
    std::array<double, 9> linear { 1., 0., 0., 0., 1., 0., 0., 0., 1. };

    // Lines drawn with the handle in world space, such as a projection's extent.
    std::vector<std::vector<Vec3>> outline;

    // Set when the rotate parts are one binding each on dimensions 0, 1 and 2 of a rotate knob in
    // rotateOrder (the parts' axis order), so a ring may turn about any axis and write all three.
    bool anyAxisRotate = false;
    GeoRotateOrderEnum rotateOrder = eGeoRotateOrderXYZ;
    // Set once rings turn about rotateAxes as given rather than each about its own angle's axis.
    bool turnsAboutAxes = false;
    // The translate parts' bindings along the world's axes, which a pivot move offsets; when
    // empty, bindings[0..2] are those.
    std::array<std::vector<Binding>, 3> pivotTranslate;
};

// The axes a handle's translate and rotate parts go along.
enum GeoHandleSpaceEnum {
    eGeoHandleSpaceWorld = 0,
    // The axes the handle's boxes stretch along: those of the transform's rotation.
    eGeoHandleSpaceLocal,
};

// What a drag writes into one knob dimension.
struct GeoHandleKnobValue {
    KnobDoublePtr knob;
    int dimension = 0;
    double value = 0.;
};

/** @brief Whether @p part is shown: it has bindings, or for a plane both its translate parts do. */
bool geoHandleOffersPart(const GeoNodeHandle& handle, int part);

/** @brief Whether @p part moves the pivot in pivot-move mode: translate and plane parts, with a pivot. */
bool geoHandleOffersPivotPart(const GeoNodeHandle& handle, int part);

/**
 * @brief Whether a knob dimension @p part writes is driven by an expression, so dragging it would
 * write nothing that shows: such a part is drawn greyed and can't be picked.
 **/
bool geoHandlePartReadOnly(const GeoNodeHandle& handle, int part, bool pivotMode);

/**
 * @brief The knob values a drag of @p part by @p change (and for a plane @p second) gives, from
 * the values the handle was read with. False when the part writes nothing.
 **/
bool computeGeoHandleValues(const GeoNodeHandle& handle,
                            int part,
                            bool pivotMode,
                            double change,
                            double second,
                            std::vector<GeoHandleKnobValue>* values);

/**
 * @brief Whether geoHandleWorldValues() can write a turn: the rings turn about their axes as
 * given and each writes one angle.
 **/
bool geoHandleTurnsFreely(const GeoNodeHandle& handle);

/**
 * @brief The knob values that move what @p handle places by @p delta, a rigid change in world
 * space, from the values the handle was read with: the translate parts carry the frame's origin
 * where @p delta takes it, and the rotate parts take @p delta's turn when geoHandleTurnsFreely(),
 * the turn being left out otherwise. With @p pivotMode, the pivot moves by @p delta's translation
 * and nothing turns. False when nothing is written.
 **/
bool geoHandleWorldValues(const GeoNodeHandle& handle,
                          bool pivotMode,
                          const GeoMatrix4& delta,
                          std::vector<GeoHandleKnobValue>* values);

/**
 * @brief @p handle with its frame moved to @p origin, as a pivot move there would put it: the
 * pivot moves and the translate takes up the move, so the geometry stays put. @p values gets the
 * knob values of that move, which @p recentred reads as its starting values. False, writing
 * nothing to @p recentred, for a handle without a pivot.
 **/
bool geoHandleRecentre(const GeoNodeHandle& handle,
                       const GeoNodeHandle::Vec3& origin,
                       GeoNodeHandle* recentred,
                       std::vector<GeoHandleKnobValue>* values);

/**
 * @brief Whether geoHandleInSpace() can put @p handle in another space: its translate parts are
 * all offered, and its rings can turn about any axis.
 **/
bool geoHandleHasSpace(const GeoNodeHandle& handle);

/**
 * @brief @p handle with its arrows and rings along the axes of @p space; boxes keep stretching
 * along the transform's own axes. An arrow writes each translate dimension so that a unit of it
 * moves the frame one unit along its axis, and a ring turns the transform about its axis through
 * the origin, writing the three angles that give that turn. @p handle itself when
 * geoHandleHasSpace() is false.
 **/
GeoNodeHandle geoHandleInSpace(const GeoNodeHandle& handle, GeoHandleSpaceEnum space);

/**
 * @brief @p handle with its arrows and rings along @p axes, orthonormal and right-handed, as
 * geoHandleInSpace() puts them along a space's axes; boxes keep stretching along the transform's
 * own axes, the only ones its scale can stretch along. @p handle itself when geoHandleHasSpace()
 * is false.
 **/
GeoNodeHandle geoHandleInFrame(const GeoNodeHandle& handle, const std::array<GeoNodeHandle::Vec3, 3>& axes);

/**
 * @brief The angles (degrees, indexed by axis) that geoComposeTransform() turns into the rotation
 * part of @p rotation in @p order: of the equivalent angles, those closest to @p hint.
 **/
std::array<double, 3> geoDecomposeRotation(const GeoMatrix4& rotation,
                                           GeoRotateOrderEnum order,
                                           const std::array<double, 3>& hint);

/**
 * @brief The knobs of a translate, rotate, scale and pivot transform, composed as
 * geoComposeTransform() does with the scale multiplied by uniformScale. uniformScale and pivot
 * may be null, for a transform without them.
 **/
struct GeoTransformHandleKnobs {
    KnobDoublePtr translate;
    KnobDoublePtr rotate;
    KnobDoublePtr scale;
    KnobDoublePtr uniformScale;
    KnobDoublePtr pivot;
};

/**
 * @brief The handle on a transform's knobs at @p time: its frame sits at the pivot carried by the
 * transform, arrows along the world axes, rings about the axes each rotation turns about once the
 * rotations after it in @p order are applied, and boxes along the scaled axes. When @p inverted,
 * the geometry is placed by the inverse of the transform: the frame sits at the pivot, an arrow
 * goes where a unit of that translate moves the geometry, and a box stretching by a factor
 * divides the scale by it. Inverted transforms have no pivot moves.
 **/
GeoNodeHandle makeGeoTransformHandle(const GeoTransformHandleKnobs& knobs,
                                     double time,
                                     GeoRotateOrderEnum order,
                                     bool inverted);

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Geometry_GeoNodeHandles_h
