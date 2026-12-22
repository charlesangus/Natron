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

#ifndef Engine_Nodes_Scene_SceneConstraintMath_h
#define Engine_Nodes_Scene_SceneConstraintMath_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include "Engine/Nodes/Scene/UsdIncludes.h"

NATRON_NAMESPACE_ENTER

/**
 * @brief Matrix maths of the constraint node. Matrices follow USD's row-vector convention:
 * world = local * parent, and a point is transformed as p * M.
 **/
namespace SceneConstraintMath {
/**
 * @brief A matrix split as M = scale * shear * rotate * translate. @p shear has a unit diagonal
 * and holds only the off-diagonal stretch, so the scale is exactly the stretch's diagonal.
 **/
struct Components {
    PXR_NS::GfVec3d translate = PXR_NS::GfVec3d(0.);
    PXR_NS::GfMatrix4d rotate = PXR_NS::GfMatrix4d(1.);
    PXR_NS::GfVec3d scale = PXR_NS::GfVec3d(1.);
    PXR_NS::GfMatrix4d shear = PXR_NS::GfMatrix4d(1.);
};

/**
 * @brief Which parts of the constrained result replace those of the source's own world matrix.
 **/
struct ParentComponents {
    bool position = true;
    bool rotation = true;
    bool scale = true;
    bool shear = true;
};

/// A signed local axis.
enum AxisEnum {
    eAxisPositiveX,
    eAxisNegativeX,
    eAxisPositiveY,
    eAxisNegativeY,
    eAxisPositiveZ,
    eAxisNegativeZ
};

/**
 * @brief Splits @p matrix. A singular matrix, which has no rotation, keeps only its translate and
 * returns false with the rest identity. Singularity is judged relative to the matrix's own scale.
 **/
bool decompose(const PXR_NS::GfMatrix4d& matrix, Components* out);

PXR_NS::GfMatrix4d compose(const Components& components);

PXR_NS::GfVec3d axisVector(AxisEnum axis);

/// Whether @p a and @p b lie on one line, which leaves the aim's roll undefined.
bool axesParallel(AxisEnum a, AxisEnum b);

/**
 * @brief The offset that makes the constrained result reproduce @p sourceWorld at the reference
 * frame: parentWorld() with this offset, the same @p targetOffset and @p targetWorld returns
 * @p sourceWorld. Returns the identity when the target is singular.
 **/
PXR_NS::GfMatrix4d maintainOffset(const PXR_NS::GfMatrix4d& sourceWorld,
                                  const PXR_NS::GfMatrix4d& targetWorld,
                                  const PXR_NS::GfVec3d& targetOffset);

/**
 * @brief The constrained world matrix offset * translate(targetOffset) * targetWorld, where
 * @p targetOffset is in the target's object space. The parts @p components turns off are taken
 * from @p sourceWorld; both matrices are decomposed once and recomposed. When either cannot be
 * split (a singular target or source), @p sourceWorld is returned unchanged and *unsplittable,
 * when given, is set.
 **/
PXR_NS::GfMatrix4d parentWorld(const PXR_NS::GfMatrix4d& sourceWorld,
                               const PXR_NS::GfMatrix4d& targetWorld,
                               const ParentComponents& components,
                               const PXR_NS::GfMatrix4d& offset,
                               const PXR_NS::GfVec3d& targetOffset,
                               bool* unsplittable = nullptr);

/**
 * @brief @p sourceWorld with its rotation replaced so that @p lookAtAxis points at
 * @p targetPoint (world space) and @p lookUpAxis is as close as possible to @p upVector,
 * followed by @p twistDegrees about the look direction. Translate, scale and shear are the
 * source's; a mirrored source keeps its handedness by mirroring the local axis that is neither
 * @p lookAtAxis nor @p lookUpAxis. When the target is at the source's position or @p upVector is zero or parallel to the
 * look direction, *degenerate is set and @p previousRotation is used. *rotationOut, when given,
 * receives the rotation used. @p lookAtAxis and @p lookUpAxis must not be parallel.
 **/
PXR_NS::GfMatrix4d aimWorld(const PXR_NS::GfMatrix4d& sourceWorld,
                            const PXR_NS::GfVec3d& targetPoint,
                            AxisEnum lookAtAxis,
                            AxisEnum lookUpAxis,
                            const PXR_NS::GfVec3d& upVector,
                            double twistDegrees,
                            const PXR_NS::GfMatrix4d& previousRotation,
                            bool* degenerate,
                            PXR_NS::GfMatrix4d* rotationOut = nullptr);

/**
 * @brief The @p previousRotation with which a degenerate aimWorld() returns @p sourceWorld
 * unchanged: the source's own rotation, for frames before any defined aim.
 **/
PXR_NS::GfMatrix4d aimSeedRotation(const PXR_NS::GfMatrix4d& sourceWorld,
                                   AxisEnum lookAtAxis,
                                   AxisEnum lookUpAxis);
} // namespace SceneConstraintMath

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Scene_SceneConstraintMath_h
