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

#ifndef NATRON_TESTS_SCENE_PARITYGOLDENTESTUTILS_H
#define NATRON_TESTS_SCENE_PARITYGOLDENTESTUTILS_H

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <iostream>
#include <string>

#include <gtest/gtest.h>

#include "Engine/ImageLayerDesc.h"
#include "Tests/Native/NativeGolden.h"

namespace ParityGoldenTestUtils {
/*
 * How far a render may be from its golden: a pixel differs when a channel is off by more than
 * channel, up to the fraction differing of them may, and the mean difference stays under mean.
 */
struct Tolerance {
    float channel;
    double differing;
    double mean;
};

// Records rgba as the f32 golden case of group when NATRON_GOLDEN_RECORD_DIR is set, otherwise
// compares it to the recorded one within tolerance.
inline void
matchParityGolden(const NATRON_NAMESPACE::RenderedPlane& rgba,
                  const char* group,
                  const char* goldenCase,
                  const Tolerance& tolerance)
{
    NATRON_NAMESPACE_USING

    const ImageLayerDesc layer = ImageLayerDesc::getRGBAComponents();
    const std::string recordDir = goldenRecordDir();
    std::string error;
    if (!recordDir.empty()) {
        ParityF32Image image;
        image.width = rgba.window.width();
        image.height = rgba.window.height();
        image.nComps = (int)rgba.channels.size();
        image.pixels = rgba.pixels;
        const std::string path = parityReferencePath(recordDir, group, goldenCase, 0, layer);
        EXPECT_TRUE(writeParityF32(path, image, &error)) << "cannot record: " << error;
        std::cout << "[ golden ] recorded " << path << std::endl;

        return;
    }
    const std::string refDir = goldenReferenceDir();
    const std::string path = parityReferencePath(refDir, group, goldenCase, 0, layer);
    ParityF32Image reference;
    if (!readParityF32(path, &reference, &error)) {
        ADD_FAILURE() << "no golden reference " << path << " (" << error << "). Record it in the published build image "
                      << "by running this test with NATRON_GOLDEN_RECORD_DIR=" << refDir << " and commit the file.";

        return;
    }
    ASSERT_EQ(rgba.window.width(), reference.width) << path;
    ASSERT_EQ(rgba.window.height(), reference.height) << path;
    ASSERT_EQ((int)rgba.channels.size(), reference.nComps) << path;
    ASSERT_EQ(rgba.pixels.size(), reference.pixels.size()) << path;

    const int nComps = reference.nComps;
    const std::size_t pixels = reference.pixels.size() / (std::size_t)nComps;
    std::size_t differing = 0;
    double sum = 0.;
    float worst = 0.f;
    for (std::size_t p = 0; p < pixels; ++p) {
        bool differs = false;
        for (int k = 0; k < nComps; ++k) {
            const float d = std::fabs(rgba.pixels[p * nComps + k] - reference.pixels[p * nComps + k]);
            sum += d;
            differs = differs || !(d <= tolerance.channel);
            worst = std::max(worst, d);
        }
        differing += differs ? 1 : 0;
    }
    const double mean = sum / (double)reference.pixels.size();
    EXPECT_LE((double)differing, tolerance.differing * (double)pixels) << differing << " of " << pixels << " pixels differ from " << path << "; worst " << worst;
    EXPECT_LE(mean, tolerance.mean) << "mean difference from " << path << "; worst " << worst;
} // matchParityGolden
} // namespace ParityGoldenTestUtils

#endif // NATRON_TESTS_SCENE_PARITYGOLDENTESTUTILS_H
