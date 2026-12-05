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
#include "Engine/Nodes/Filter/EdgePush.h"
#include "Engine/Nodes/Generator/CheckerBoard.h"
#include "Engine/Nodes/Generator/Radial.h"
#include "Engine/Nodes/Generator/Rectangle.h"
#include "Engine/Nodes/Image/ExtentKnobs.h"
#include "Engine/Nodes/Merge/Merge.h"
#include "Engine/RectI.h"
#include "Engine/RenderScale.h"
#include "Engine/ViewIdx.h"

// A miniature of the GUI scene that pushes a source's colours out of a Radial matte read as its alpha,
// and a brute-force EdgePush without the seam blur to judge the node against.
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

// Renders EdgePush with no seam blur for as long as it lives, so that a pixel outside the matte has
// exactly the colour of its nearest seed.
class NoSeamBlur {
public:
    NoSeamBlur()
        : _previous(EdgePushFill::seamSpread())
    {
        EdgePushFill::setSeamSpread(0.f);
    }

    ~NoSeamBlur()
    {
        EdgePushFill::setSeamSpread(_previous);
    }

private:
    float _previous;
};

// The nearest seed of every pixel of w x h by brute force over every seed, the lowest index when
// equally near, or -1 with no seed. A seed is a solid pixel with one of its eight neighbours in the
// extent not solid.
inline std::vector<int>
bruteNearestSeeds(int w,
                  int h,
                  const std::vector<char>& solid)
{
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
    std::vector<int> nearest((std::size_t)w * h, -1);
    for (int y = 0; y < h; ++y) {
        for (int x = 0; x < w; ++x) {
            long best = -1;
            for (int s : seeds) {
                const long dx = s % w - x;
                const long dy = s / w - y;
                const long d = dx * dx + dy * dy;
                if ((best < 0) || (d < best)) {
                    best = d;
                    nearest[(std::size_t)y * w + x] = s;
                }
            }
        }
    }

    return nearest;
}

// What EdgePush gives, with NoSeamBlur, for pixels of extent whose colours are RGBA floats,
// interleaved, bottom row first: `source`, and `solid`, 1 where the pixel is solid. A solid pixel
// keeps its colour; any other takes the source's colour at its nearest seed, black with none. The
// alpha is the source's.
inline void
bruteFromSolid(const RectI& extent,
               const std::vector<float>& source,
               const std::vector<char>& solid,
               std::vector<float>* expected)
{
    const int w = extent.width();
    const int h = extent.height();
    const std::size_t n = (std::size_t)w * h;
    const std::vector<int> nearest = bruteNearestSeeds(w, h, solid);

    expected->assign(n * 4, 0.f);
    for (std::size_t i = 0; i < n; ++i) {
        for (int c = 0; c < 4; ++c) {
            float v = 0.f;
            if ((c == 3) || solid[i]) {
                v = source[i * 4 + c];
            } else if (nearest[i] >= 0) {
                v = source[(std::size_t)nearest[i] * 4 + c];
            }
            (*expected)[i * 4 + c] = v;
        }
    }
}

// bruteFromSolid() for a matte read as its alpha with Threshold 1 and no Softness or Erode.
inline void
brute(const RectI& extent,
      const std::vector<float>& source,
      const std::vector<float>& matte,
      std::vector<float>* expected)
{
    std::vector<char> solid((std::size_t)extent.area());
    for (std::size_t i = 0; i < solid.size(); ++i) {
        solid[i] = matte[i * 4 + 3] >= 1.f;
    }
    bruteFromSolid(extent, source, solid, expected);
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

// Compares `actual` with `expected` at every pixel, to within 1e-4.
inline Comparison
compare(const RectI& extent,
        const std::vector<float>& expected,
        const std::vector<float>& actual)
{
    Comparison result;
    for (std::size_t i = 0; i < expected.size() / 4; ++i) {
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
