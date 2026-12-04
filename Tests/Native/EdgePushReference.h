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

#ifndef Tests_Native_EdgePushReference_h
#define Tests_Native_EdgePushReference_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <functional>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include "NativeParity.h"

#include "Engine/EffectInstance.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Generator/CheckerBoard.h"
#include "Engine/Nodes/Generator/Radial.h"
#include "Engine/Nodes/Generator/Rectangle.h"
#include "Engine/Nodes/Image/ExtentKnobs.h"
#include "Engine/Nodes/Merge/Merge.h"
#include "Engine/RectI.h"
#include "Engine/RenderScale.h"
#include "Engine/ViewIdx.h"

// A miniature of the GUI scene that pushes a source's colours out of a Radial matte read as its alpha,
// and a brute-force EdgePush to judge the node against.
namespace EdgePushReference {

NATRON_NAMESPACE_USING

const int kWidth = 96;
const int kHeight = 64;

using CreateNodeFn = std::function<NodePtr(const char* pluginID, int major)>;
using ConnectFn = std::function<void(const NodePtr& from, const NodePtr& to, int input)>;

struct Scene {
    NodePtr source;
    NodePtr matte;
    std::vector<NodePtr> nodes;
};

inline void
makeShape(const NodePtr& node,
          const RectI& box,
          double softness)
{
    EXPECT_TRUE(setKnobValue(node, kNativeGeneratorParamExtent, std::string(kNativeGeneratorExtentSize)));
    EXPECT_TRUE(setKnobValues(node, kNativeGeneratorParamBottomLeft, { (double)box.x1, (double)box.y1 }));
    EXPECT_TRUE(setKnobValues(node, kNativeGeneratorParamSize, { (double)box.width(), (double)box.height() }));
    EXPECT_TRUE(setKnobValues(node, "color0", { 0., 0., 0., 0. }));
    EXPECT_TRUE(setKnobValues(node, "color1", { 1., 1., 1., 1. }));
    EXPECT_TRUE(setKnobValues(node, "softness", { softness }));
}

// The source: a four-colour CheckerBoard of 8-pixel squares, keyed with a Merge "in" into a soft
// Rectangle over the middle three quarters of the format. The matte: a hard Radial over the middle
// of the Rectangle. Alpha is 1 inside the Radial and 0 outside it.
inline Scene
makeMatteAlphaScene(const CreateNodeFn& create,
                    const ConnectFn& connect)
{
    Scene scene;
    NodePtr checker = create(PLUGINID_NATRON_CHECKERBOARD, PLUGIN_MAJOR_NATRON_CHECKERBOARD);
    NodePtr window = create(PLUGINID_NATRON_RECTANGLE, PLUGIN_MAJOR_NATRON_RECTANGLE);
    NodePtr keyed = create(PLUGINID_NATRON_NATIVE_MERGE, PLUGIN_MAJOR_NATRON_NATIVE_MERGE);
    scene.matte = create(PLUGINID_NATRON_RADIAL, PLUGIN_MAJOR_NATRON_RADIAL);
    if (!checker || !window || !keyed || !scene.matte) {
        ADD_FAILURE() << "could not create the scene's nodes";

        return Scene();
    }
    EXPECT_TRUE(setKnobValues(checker, kCheckerBoardParamBoxSize, { 8., 8. }));
    const double colours[4][4] = { { 0.9, 0.1, 0.1, 1. }, { 0.1, 0.8, 0.2, 1. }, { 0.1, 0.2, 0.9, 1. }, { 0.95, 0.85, 0.1, 1. } };
    const char* names[4] = { kCheckerBoardParamColor0, kCheckerBoardParamColor1, kCheckerBoardParamColor2, kCheckerBoardParamColor3 };
    for (int i = 0; i < 4; ++i) {
        EXPECT_TRUE(setKnobValues(checker, names[i], std::vector<double>(colours[i], colours[i] + 4)));
    }
    EXPECT_TRUE(setKnobValues(checker, kCheckerBoardParamLineWidth, { 0. }));
    EXPECT_TRUE(setKnobValues(checker, kCheckerBoardParamCenterLineWidth, { 0. }));

    makeShape(window, RectI(kWidth / 8, kHeight / 8, kWidth - kWidth / 8, kHeight - kHeight / 8), 6.);
    EXPECT_TRUE(setKnobValue(keyed, kNativeMergeParamOperation, std::string("in")));
    connect(window, keyed, 0);
    connect(checker, keyed, 1);
    makeShape(scene.matte, RectI(kWidth * 3 / 10, kHeight * 3 / 10, kWidth * 7 / 10, kHeight * 7 / 10), 0.);
    scene.source = keyed;
    scene.nodes = { checker, window, keyed, scene.matte };

    return scene;
}

// The seam blur of EdgePush reaches kSeamSpread times a pixel's distance to its seed.
const float kSeamSpread = 0.25f;

// What EdgePush gives for pixels of extent whose colours are RGBA floats, interleaved, bottom row
// first: `source` and `matte`, a matte read as its alpha with Threshold 1 and no Softness or Erode.
//
// A pixel is solid when the matte's alpha is at least 1; a seed is a solid pixel with one of its
// eight neighbours in the extent not solid. A pixel not solid takes the source's colour at its
// nearest seed, the lower index on a tie; a solid pixel keeps its own. `expected` is that image;
// `checkable` is 1 where the node's result must equal it: solid pixels, and the pixels whose whole
// neighbourhood within reach of the seam blur takes one seed colour, so that the blur changes
// nothing.
inline void
brute(const RectI& extent,
      const std::vector<float>& source,
      const std::vector<float>& matte,
      std::vector<float>* expected,
      std::vector<char>* checkable)
{
    const int w = extent.width();
    const int h = extent.height();
    const std::size_t n = (std::size_t)w * h;
    std::vector<char> solid(n);
    for (std::size_t i = 0; i < n; ++i) {
        solid[i] = matte[i * 4 + 3] >= 1.f;
    }
    std::vector<int> seeds;
    for (int y = 0; y < h; ++y) {
        for (int x = 0; x < w; ++x) {
            if (!solid[(std::size_t)y * w + x]) {
                continue;
            }
            bool edge = false;
            for (int j = std::max(y - 1, 0); j <= std::min(y + 1, h - 1); ++j) {
                for (int i = std::max(x - 1, 0); i <= std::min(x + 1, w - 1); ++i) {
                    edge = edge || !solid[(std::size_t)j * w + i];
                }
            }
            if (edge) {
                seeds.push_back(y * w + x);
            }
        }
    }

    std::vector<float> fill(n * 3, 0.f);
    std::vector<float> distance(n, 0.f);
    for (int y = 0; y < h; ++y) {
        for (int x = 0; x < w; ++x) {
            long best = -1;
            int bestSeed = -1;
            for (int s : seeds) {
                const long dx = s % w - x;
                const long dy = s / w - y;
                const long d = dx * dx + dy * dy;
                if ((best < 0) || (d < best)) {
                    best = d;
                    bestSeed = s;
                }
            }
            const std::size_t i = (std::size_t)y * w + x;
            if (bestSeed >= 0) {
                distance[i] = std::sqrt((float)best);
                for (int c = 0; c < 3; ++c) {
                    fill[i * 3 + c] = source[(std::size_t)bestSeed * 4 + c];
                }
            }
        }
    }

    expected->assign(n * 4, 0.f);
    checkable->assign(n, 0);
    for (int y = 0; y < h; ++y) {
        for (int x = 0; x < w; ++x) {
            const std::size_t i = (std::size_t)y * w + x;
            for (int c = 0; c < 4; ++c) {
                (*expected)[i * 4 + c] = ((c == 3) || solid[i]) ? source[i * 4 + c] : fill[i * 3 + c];
            }
            if (solid[i]) {
                (*checkable)[i] = 1;
                continue;
            }
            const int r = (int)std::ceil(kSeamSpread * distance[i]) + 2;
            bool uniform = true;
            for (int j = std::max(y - r, 0); uniform && (j <= std::min(y + r, h - 1)); ++j) {
                for (int k = std::max(x - r, 0); uniform && (k <= std::min(x + r, w - 1)); ++k) {
                    const std::size_t o = (std::size_t)j * w + k;
                    for (int c = 0; c < 3; ++c) {
                        uniform = uniform && (std::fabs(fill[o * 3 + c] - fill[i * 3 + c]) < 1e-6f);
                    }
                }
            }
            (*checkable)[i] = uniform;
        }
    }
}

// The pixels the node outputs: its region of definition. Pixels of the format outside it are 0, which
// the reference does not model, so every render and the reference cover exactly this rectangle, and the
// source must have the same one.
inline RectI
nodeExtent(const NodePtr& node,
           const NodePtr& source,
           double time)
{
    const auto pixelRoD = [time](const NodePtr& n) {
        EffectInstancePtr effect = n->getEffectInstance();
        RectD rod;
        const StatusEnum stat = effect->getRegionOfDefinition(effect->getRenderHash(), time, RenderScale::identity, ViewIdx(0), &rod);
        EXPECT_NE(eStatusFailed, stat);

        return rod.toPixelEnclosing(0, 1.);
    };
    const RectI extent = pixelRoD(node);
    EXPECT_EQ(pixelRoD(source), extent);

    return extent;
}

struct Comparison {
    std::size_t compared = 0;
    std::size_t mismatches = 0;
    std::vector<std::string> firstMismatches;
};

// Compares `actual` with `expected` at the pixels `checkable` selects, to within 1e-4.
inline Comparison
compare(const RectI& extent,
        const std::vector<float>& expected,
        const std::vector<char>& checkable,
        const std::vector<float>& actual)
{
    Comparison result;
    for (std::size_t i = 0; i < checkable.size(); ++i) {
        if (!checkable[i]) {
            continue;
        }
        ++result.compared;
        for (int c = 0; c < 4; ++c) {
            if (std::fabs(expected[i * 4 + c] - actual[i * 4 + c]) > 1e-4f) {
                if (++result.mismatches <= 8) {
                    result.firstMismatches.push_back("pixel (" + std::to_string(extent.x1 + (int)(i % extent.width())) + "," + std::to_string(extent.y1 + (int)(i / extent.width())) + ") channel " + std::to_string(c) + ": expected " + std::to_string(expected[i * 4 + c]) + ", got " + std::to_string(actual[i * 4 + c]));
                }
                break;
            }
        }
    }

    return result;
}

} // namespace EdgePushReference

#endif // Tests_Native_EdgePushReference_h
