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

#include "DeepColorMatrix.h"

#include <cfloat>
#include <memory>
#include <string>
#include <vector>

#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Deep/DeepColorMatrixOp.h"

NATRON_NAMESPACE_ENTER

DeepColorMatrix::DeepColorMatrix(NodePtr node)
    : DeepColorOpBase(node)
    , _matrix()
    , _invert()
{
}

DeepColorMatrix::~DeepColorMatrix()
{
}

void
DeepColorMatrix::initializeColorOpKnobs(const KnobPagePtr& page)
{
    KnobDoublePtr matrix = createKnob<KnobDouble>(tr("Matrix"), 9);

    matrix->setName(kDeepColorMatrixParamMatrix);
    matrix->setHintToolTip(tr("Output red is the first row multiplied by the input R, G and B, output green the second "
                              "row and output blue the third."));
    const char* const channelNames[3] = { "r", "g", "b" };
    const DeepColorMatrixOp::Matrix identity = DeepColorMatrixOp::identity();
    for (int r = 0; r < 3; ++r) {
        for (int c = 0; c < 3; ++c) {
            const int dim = (r * 3) + c;
            matrix->setDefaultValue(identity[dim], dim);
            matrix->setMinimum(-DBL_MAX, dim);
            matrix->setMaximum(DBL_MAX, dim);
            matrix->setDimensionName(dim, std::string(channelNames[r]) + channelNames[c]);
        }
    }
    matrix->setMatrixDisplay(3, 3, std::vector<std::string> { "R", "G", "B" }, std::vector<std::string> { "R", "G", "B" });
    page->addKnob(matrix);
    _matrix = matrix;

    KnobBoolPtr invert = createKnob<KnobBool>(tr("Invert"));
    invert->setName(kDeepColorMatrixParamInvert);
    invert->setDefaultValue(false);
    invert->setHintToolTip(tr("Use the inverse of the matrix. A matrix that has no inverse passes the Source through "
                              "unchanged and reports an error."));
    page->addKnob(invert);
    _invert = invert;
}

DeepColorOpPtr
DeepColorMatrix::makeColorOp(double time,
                             ViewIdx /*view*/) const
{
    DeepColorMatrixOp::Matrix matrix = DeepColorMatrixOp::identity();
    KnobDoublePtr matrixKnob = _matrix.lock();

    if (matrixKnob) {
        for (int i = 0; i < 9; ++i) {
            matrix[i] = matrixKnob->getValueAtTime(time, i);
        }
    }
    if (!readBoolKnob(_invert, time, false)) {
        return DeepColorOpPtr(new DeepColorMatrixOp(matrix));
    }

    DeepColorMatrixOp::Matrix inverse;
    if (!DeepColorMatrixOp::invert(matrix, &inverse)) {
        // makeColorOp is const; the message goes through the node, which the base cleared at the
        // start of this render.
        NodePtr node = getNode();
        if (node) {
            node->setPersistentMessage(eMessageTypeError, tr("The matrix has no inverse: the Source passes through unchanged.").toStdString());
        }

        return DeepColorOpPtr(new DeepColorMatrixOp(DeepColorMatrixOp::identity()));
    }

    return DeepColorOpPtr(new DeepColorMatrixOp(inverse));
}

NATRON_NAMESPACE_EXIT
