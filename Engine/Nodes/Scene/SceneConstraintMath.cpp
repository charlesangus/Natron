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

#include "SceneConstraintMath.h"

#include <cmath>

NATRON_NAMESPACE_ENTER

namespace SceneConstraintMath {
namespace {
    const double kEpsilon = 1e-9;

    PXR_NS::GfMatrix4d translation(const PXR_NS::GfVec3d& v)
    {
        return PXR_NS::GfMatrix4d(1.).SetTranslate(v);
    }
}

bool
decompose(const PXR_NS::GfMatrix4d& matrix,
          Components* out)
{
    *out = Components();
    out->translate = matrix.ExtractTranslation();

    // M = r * s * r^T * u * t: u is the rotation and r * s * r^T the stretch.
    PXR_NS::GfMatrix4d r, u, p;
    PXR_NS::GfVec3d s, t;

    if (!matrix.Factor(&r, &s, &u, &t, &p)) {
        return false;
    }
    const PXR_NS::GfMatrix4d stretch = r * PXR_NS::GfMatrix4d(1.).SetScale(s) * r.GetTranspose();

    out->rotate = u;
    out->scale = PXR_NS::GfVec3d(stretch[0][0], stretch[1][1], stretch[2][2]);
    for (int axis = 0; axis < 3; ++axis) {
        if (std::fabs(out->scale[axis]) < kEpsilon) {
            // Dividing by it would blow up; the stretch is then kept as pure scale.
            return true;
        }
    }
    // stretch = scale * shear, so each row of the stretch is divided by its diagonal.
    for (int row = 0; row < 3; ++row) {
        for (int column = 0; column < 3; ++column) {
            out->shear[row][column] = stretch[row][column] / out->scale[row];
        }
    }

    return true;
}

PXR_NS::GfMatrix4d
compose(const Components& components)
{
    return PXR_NS::GfMatrix4d(1.).SetScale(components.scale) * components.shear * components.rotate * translation(components.translate);
}

PXR_NS::GfVec3d
axisVector(AxisEnum axis)
{
    switch (axis) {
    case eAxisPositiveX:
        return PXR_NS::GfVec3d(1., 0., 0.);
    case eAxisNegativeX:
        return PXR_NS::GfVec3d(-1., 0., 0.);
    case eAxisPositiveY:
        return PXR_NS::GfVec3d(0., 1., 0.);
    case eAxisNegativeY:
        return PXR_NS::GfVec3d(0., -1., 0.);
    case eAxisPositiveZ:
        return PXR_NS::GfVec3d(0., 0., 1.);
    case eAxisNegativeZ:
        return PXR_NS::GfVec3d(0., 0., -1.);
    }

    return PXR_NS::GfVec3d(0., 0., -1.);
}

bool
axesParallel(AxisEnum a,
             AxisEnum b)
{
    return std::fabs(PXR_NS::GfDot(axisVector(a), axisVector(b))) > 0.5;
}

PXR_NS::GfMatrix4d
maintainOffset(const PXR_NS::GfMatrix4d& sourceWorld,
               const PXR_NS::GfMatrix4d& targetWorld,
               const PXR_NS::GfVec3d& targetOffset)
{
    const PXR_NS::GfMatrix4d target = translation(targetOffset) * targetWorld;

    if (std::fabs(target.GetDeterminant()) < kEpsilon) {
        return PXR_NS::GfMatrix4d(1.);
    }

    return sourceWorld * target.GetInverse();
}

PXR_NS::GfMatrix4d
parentWorld(const PXR_NS::GfMatrix4d& sourceWorld,
            const PXR_NS::GfMatrix4d& targetWorld,
            const ParentComponents& components,
            const PXR_NS::GfMatrix4d& offset,
            const PXR_NS::GfVec3d& targetOffset)
{
    const PXR_NS::GfMatrix4d constrained = offset * translation(targetOffset) * targetWorld;

    if (components.position && components.rotation && components.scale && components.shear) {
        return constrained;
    }
    Components result, own;

    decompose(constrained, &result);
    decompose(sourceWorld, &own);
    if (!components.position) {
        result.translate = own.translate;
    }
    if (!components.rotation) {
        result.rotate = own.rotate;
    }
    if (!components.scale) {
        result.scale = own.scale;
    }
    if (!components.shear) {
        result.shear = own.shear;
    }

    return compose(result);
}

PXR_NS::GfMatrix4d
aimWorld(const PXR_NS::GfMatrix4d& sourceWorld,
         const PXR_NS::GfVec3d& targetPoint,
         AxisEnum lookAtAxis,
         AxisEnum lookUpAxis,
         const PXR_NS::GfVec3d& upVector,
         double twistDegrees,
         const PXR_NS::GfMatrix4d& previousRotation,
         bool* degenerate,
         PXR_NS::GfMatrix4d* rotationOut)
{
    Components own;

    decompose(sourceWorld, &own);

    PXR_NS::GfMatrix4d rotation = previousRotation;
    PXR_NS::GfVec3d look = targetPoint - own.translate;
    bool bad = look.GetLength() < kEpsilon;

    PXR_NS::GfVec3d up(0.);
    if (!bad) {
        look.Normalize();
        // The part of the up vector perpendicular to the look direction.
        up = upVector - look * PXR_NS::GfDot(upVector, look);
        bad = upVector.GetLength() < kEpsilon || up.GetLength() < 1e-6 * upVector.GetLength();
    }
    *degenerate = bad;
    if (!bad) {
        up.Normalize();
        const PXR_NS::GfVec3d side = PXR_NS::GfCross(look, up);
        const PXR_NS::GfVec3d localAt = axisVector(lookAtAxis);
        const PXR_NS::GfVec3d localUp = axisVector(lookUpAxis);
        const PXR_NS::GfVec3d localSide = PXR_NS::GfCross(localAt, localUp);
        const PXR_NS::GfVec3d local[3] = { localAt, localUp, localSide };
        const PXR_NS::GfVec3d world[3] = { look, up, side };

        // Row vectors: local frame * R = world frame, so R = local^T * world.
        rotation = PXR_NS::GfMatrix4d(1.);
        for (int row = 0; row < 3; ++row) {
            for (int column = 0; column < 3; ++column) {
                double sum = 0.;
                for (int k = 0; k < 3; ++k) {
                    sum += local[k][row] * world[k][column];
                }
                rotation[row][column] = sum;
            }
        }
        if (twistDegrees != 0.) {
            rotation = rotation * PXR_NS::GfMatrix4d(1.).SetRotate(PXR_NS::GfRotation(look, twistDegrees));
        }
    }
    if (rotationOut) {
        *rotationOut = rotation;
    }
    own.rotate = rotation;

    return compose(own);
}
} // namespace SceneConstraintMath

NATRON_NAMESPACE_EXIT
