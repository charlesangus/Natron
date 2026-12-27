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

#include "EditModeStroke.h"

#include <cmath>
#include <vector>

#include <QtCore/qnamespace.h>

NATRON_NAMESPACE_ENTER

namespace {

bool
mapsAxesToDimensions(EditModeKindEnum kind)
{
    return (kind == eEditModeKindTranslate) || (kind == eEditModeKindSkew) || (kind == eEditModeKindGenericSpatial2D);
}

double
incrementOf(const EditModeValueStrokeSpec& spec,
            int dimension)
{
    if ((dimension < (int)spec.increments.size()) && (spec.increments[dimension] > 0.)) {
        return spec.increments[dimension];
    }

    return 1.;
}

} // namespace

EditModeAxisLock::EditModeAxisLock()
    : _axis(eAxisFree)
    , _travelX(0.0)
    , _travelY(0.0)
{
}

void
EditModeAxisLock::setEngaged(bool engaged,
                             double* totalDx,
                             double* totalDy)
{
    if (!engaged) {
        _axis = eAxisFree;

        return;
    }
    if (_axis != eAxisFree) {
        return;
    }
    if ((_travelX == 0.0) && (_travelY == 0.0)) {
        _axis = eAxisUndecided;
    } else if (std::fabs(_travelX) >= std::fabs(_travelY)) {
        _axis = eAxisX;
        *totalDy = 0.0;
        _travelY = 0.0;
    } else {
        _axis = eAxisY;
        *totalDx = 0.0;
        _travelX = 0.0;
    }
}

void
EditModeAxisLock::filterMove(double* dx,
                             double* dy)
{
    if ((_axis == eAxisUndecided) && ((*dx != 0.0) || (*dy != 0.0))) {
        _axis = (std::fabs(*dx) >= std::fabs(*dy)) ? eAxisX : eAxisY;
    }
    if (_axis == eAxisX) {
        *dy = 0.0;
    } else if (_axis == eAxisY) {
        *dx = 0.0;
    }
    _travelX += *dx;
    _travelY += *dy;
}

void
EditModeAxisLock::restart()
{
    _travelX = 0.0;
    _travelY = 0.0;
    if (_axis != eAxisFree) {
        _axis = eAxisUndecided;
    }
}

bool
editModeStrokeUsesBothAxes(const EditModeValueStrokeSpec& spec,
                           int dimensionCount)
{
    const bool lockedToOne = (spec.lockDimension >= 0) && (spec.lockDimension < dimensionCount);

    return mapsAxesToDimensions(spec.kind) && (dimensionCount > 1) && !lockedToOne;
}

EditModeValueStroke::EditModeValueStroke()
    : _start()
    , _dx(0.0)
    , _dy(0.0)
    , _axisLock()
{
}

void
EditModeValueStroke::begin(const std::vector<double>& start)
{
    _start = start;
    _dx = 0.0;
    _dy = 0.0;
    _axisLock.restart();
}

void
EditModeValueStroke::addMove(double dx,
                             double dy,
                             double gearFactor)
{
    _axisLock.filterMove(&dx, &dy);
    _dx += dx * gearFactor;
    _dy += dy * gearFactor;
}

void
EditModeValueStroke::setAxisLock(bool engaged)
{
    _axisLock.setEngaged(engaged, &_dx, &_dy);
}

std::vector<double>
EditModeValueStroke::evaluate(const EditModeValueStrokeSpec& spec,
                              const EditModeValueRates& rates) const
{
    std::vector<double> values = _start;
    const int nDims = (int)values.size();

    if ((spec.kind == eEditModeKindColor) || (spec.kind == eEditModeKindIneligible)) {
        return values;
    }

    const int lock = ((spec.lockDimension >= 0) && (spec.lockDimension < nDims)) ? spec.lockDimension : kEditModeLockAll;
    const double up = -_dy;
    const double either = _dx + up;
    const bool axes = mapsAxesToDimensions(spec.kind) && (nDims > 1);

    for (int d = 0; d < nDims; ++d) {
        if ((lock != kEditModeLockAll) && (d != lock)) {
            continue;
        }

        double travel = either;
        if (axes && (d == 0)) {
            travel = _dx;
        } else if (axes && (d == 1)) {
            travel = up;
        }

        const double start = _start[d];
        if (spec.kind == eEditModeKindScale) {
            const double scaled = start * std::pow(1. + rates.scaleFractionPerPixel, travel);
            values[d] = spec.isInt ? std::round(scaled) : scaled;
            continue;
        }

        double delta = 0.;
        switch (spec.kind) {
        case eEditModeKindTranslate:
        case eEditModeKindGenericSpatial2D:
            delta = travel * rates.translateUnitsPerPixel;
            break;
        case eEditModeKindRotate:
            delta = travel * rates.rotateDegreesPerPixel;
            if (spec.clockwisePositive != spec.turnClockwise) {
                delta = -delta;
            }
            break;
        default:
            delta = travel * incrementOf(spec, d);
            break;
        }
        values[d] = start + (spec.isInt ? std::trunc(delta) : delta);
    }

    return values;
}

EditModeValueKeyAction
classifyEditModeValueKey(int key,
                         bool inGroup,
                         int dimensionCount)
{
    EditModeValueKeyAction result;

    if (key == Qt::Key_A) {
        result.action = eEditModeValueKeyLockAll;

        return result;
    }

    int lock = -1;
    if (inGroup) {
        switch (key) {
        case Qt::Key_Q:
            result.member = eEditModeGroupMemberTranslate;
            break;
        case Qt::Key_W:
            result.member = eEditModeGroupMemberRotate;
            break;
        case Qt::Key_E:
            result.member = eEditModeGroupMemberScale;
            break;
        case Qt::Key_R:
            result.member = eEditModeGroupMemberSkew;
            break;
        case Qt::Key_T:
            result.member = eEditModeGroupMemberCenter;
            break;
        case Qt::Key_1:
            lock = 0;
            break;
        case Qt::Key_2:
            lock = 1;
            break;
        default:
            return result;
        }
        if (lock < 0) {
            result.action = eEditModeValueKeySwitchMember;

            return result;
        }
    } else {
        switch (key) {
        case Qt::Key_Q:
            lock = 0;
            break;
        case Qt::Key_W:
            lock = 1;
            break;
        case Qt::Key_E:
            lock = 2;
            break;
        case Qt::Key_R:
            lock = 3;
            break;
        default:
            return result;
        }
    }

    if (lock < dimensionCount) {
        result.action = eEditModeValueKeyLockDimension;
        result.dimension = lock;
    }

    return result;
}

NATRON_NAMESPACE_EXIT
