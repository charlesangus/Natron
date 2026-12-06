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

#ifndef Engine_Nodes_Deep_DeepColorMatrixOp_h
#define Engine_Nodes_Deep_DeepColorMatrixOp_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <array>
#include <cmath>

#include "Engine/Nodes/Deep/DeepColorOpBase.h"
#include "Engine/Nodes/NonTrappingMath.h"

NATRON_NAMESPACE_ENTER

/**
 * @brief A DeepColorOp multiplying each sample's colour, as a column of R, G and B, by a 3x3
 * matrix: output channel i is row i of the matrix dotted with the input colour.
 *
 * The matrix helpers go through the non-trapping arithmetic, knob values being unbounded.
 **/
class DeepColorMatrixOp
    : public DeepColorOp {
public:
    // Row-major: element (row, column) is at row * 3 + column.
    typedef std::array<double, 9> Matrix;

    explicit DeepColorMatrixOp(const Matrix& matrix)
        : _matrix(matrix)
        , _identity(isIdentity(matrix))
    {
    }

    virtual double perChannel(double value,
                              int /*colorIndex*/,
                              double /*perSampleData*/) const OVERRIDE FINAL
    {
        // Unreachable: mapsSampleColor() routes every sample through mapSampleColor().
        return value;
    }

    virtual bool mapsSampleColor() const OVERRIDE FINAL
    {
        return true;
    }

    virtual void mapSampleColor(const double color[3],
                                double out[3]) const OVERRIDE FINAL
    {
        apply(_matrix, color, out);
    }

    virtual bool passesThrough() const OVERRIDE FINAL
    {
        return _identity;
    }

    static Matrix identity()
    {
        return Matrix { 1., 0., 0., 0., 1., 0., 0., 0., 1. };
    }

    static bool isIdentity(const Matrix& m)
    {
        return m == identity();
    }

    static void apply(const Matrix& m,
                      const double in[3],
                      double out[3])
    {
        for (int r = 0; r < 3; ++r) {
            out[r] = sumOrInfinity(sumOrInfinity(productOrInfinity(m[r * 3], in[0]), productOrInfinity(m[r * 3 + 1], in[1])), productOrInfinity(m[r * 3 + 2], in[2]));
        }
    }

    /**
     * @brief a times b.
     **/
    static Matrix multiply(const Matrix& a,
                           const Matrix& b)
    {
        Matrix m;

        for (int r = 0; r < 3; ++r) {
            for (int c = 0; c < 3; ++c) {
                m[r * 3 + c] = sumOrInfinity(sumOrInfinity(productOrInfinity(a[r * 3], b[c]), productOrInfinity(a[r * 3 + 1], b[3 + c])), productOrInfinity(a[r * 3 + 2], b[6 + c]));
            }
        }

        return m;
    }

    /**
     * @brief Sets *inverse to the inverse of m and returns true, or returns false, leaving
     * *inverse alone, when m is singular or its inverse is not finite.
     **/
    static bool invert(const Matrix& m,
                       Matrix* inverse)
    {
        auto crossTerm = [&m](int r0, int c0, int r1, int c1) {
            return differenceOrInfinity(productOrInfinity(m[r0 * 3 + c0], m[r1 * 3 + c1]), productOrInfinity(m[r0 * 3 + c1], m[r1 * 3 + c0]));
        };
        Matrix adjugate;
        adjugate[0] = crossTerm(1, 1, 2, 2);
        adjugate[1] = crossTerm(0, 2, 2, 1);
        adjugate[2] = crossTerm(0, 1, 1, 2);
        adjugate[3] = crossTerm(1, 2, 2, 0);
        adjugate[4] = crossTerm(0, 0, 2, 2);
        adjugate[5] = crossTerm(0, 2, 1, 0);
        adjugate[6] = crossTerm(1, 0, 2, 1);
        adjugate[7] = crossTerm(0, 1, 2, 0);
        adjugate[8] = crossTerm(0, 0, 1, 1);
        const double det = sumOrInfinity(sumOrInfinity(productOrInfinity(m[0], adjugate[0]), productOrInfinity(m[1], adjugate[3])), productOrInfinity(m[2], adjugate[6]));

        if (!std::isfinite(det) || (det == 0.)) {
            return false;
        }
        Matrix result;
        for (int i = 0; i < 9; ++i) {
            result[i] = quotientOrInfinity(adjugate[i], det);
            if (!std::isfinite(result[i])) {
                return false;
            }
        }
        *inverse = result;

        return true;
    }

private:
    Matrix _matrix;
    bool _identity;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Deep_DeepColorMatrixOp_h
