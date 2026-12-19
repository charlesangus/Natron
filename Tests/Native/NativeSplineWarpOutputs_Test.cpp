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

#include "Global/Macros.h"

#include <algorithm>
#include <cmath>
#include <functional>
#include <list>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include <QString>

#include "BaseTest.h"
#include "NativeParity.h"
#include "RenderBothWays.h"
#include "SplineWarpTestCurves.h"

#include "Engine/AppInstance.h"
#include "Engine/Bezier.h"
#include "Engine/Curve.h"
#include "Engine/EffectInstance.h"
#include "Engine/Format.h"
#include "Engine/ImageLayerDesc.h"
#include "Engine/KnobChannelSelect.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Generator/Constant.h"
#include "Engine/Nodes/Image/EdgeModeKnob.h"
#include "Engine/Nodes/Image/ExtentKnobs.h"
#include "Engine/Nodes/Image/Resampler.h"
#include "Engine/Nodes/Transform/IDistort.h"
#include "Engine/Nodes/Transform/STMap.h"
#include "Engine/Nodes/Transform/SplineWarp/SplineWarp.h"
#include "Engine/Nodes/Transform/SplineWarp/SplineWarpContext.h"
#include "Engine/Project.h"
#include "Engine/RectI.h"
#include "Engine/RenderScale.h"
#include "Engine/ViewIdx.h"

NATRON_NAMESPACE_USING

using namespace SplineWarpTestCurves;

// SplineWarp's UV and vector layers: an STMap or an IDistort fed them over the same Source
// rebuilds the warp.

namespace {

const RectI kFrame(0, 0, kParitySourceWidth, kParitySourceHeight);

const RectI kWideExtent(-8, -8, kParitySourceWidth + 8, kParitySourceHeight + 8);

const char* const kFilters[] = { "impulse", "cubic" };

// SplineWarp sizes a cubic's footprint from its field's exact Jacobian, STMap and IDistort from
// the coordinates of neighbouring pixels, so the two filters differ slightly where the warp
// squeezes.
const double kCubicTolerance = 2e-3;

// Coordinates written as floats and read back agree to well under this.
const double kCoordTolerance = 1e-4;

ImageLayerDesc
uvLayer()
{
    return SplineWarp::defaultOutputDataLayer(SplineWarp::eDataPlaneUV);
}

ImageLayerDesc
vectorLayer()
{
    return SplineWarp::defaultOutputDataLayer(SplineWarp::eDataPlaneVector);
}

bool
setChannelSelect(const NodePtr& node,
                 const std::string& name,
                 const std::string& value)
{
    KnobChannelSelect* select = node ? dynamic_cast<KnobChannelSelect*>(node->getKnobByName(name).get()) : NULL;

    EXPECT_TRUE(select != NULL) << name;
    if (!select) {
        return false;
    }
    select->set(value);

    return true;
}

bool
renderLayer(const NodePtr& node,
            double time,
            unsigned mipmapLevel,
            const RectI& window,
            const ImageLayerDesc& layer,
            RenderedPlane* plane)
{
    std::list<ImageLayerDesc> layers;
    layers.push_back(layer);
    std::vector<RenderedPlane> planes;
    std::string error;
    const bool ok = renderNodePlanesDirect(node, time, ViewIdx(0), mipmapLevel, window, layers, &planes, &error);
    EXPECT_TRUE(ok) << node->getScriptName() << ": " << error;
    if (!ok || (planes.size() != 1) || (planes[0].channels.size() != (std::size_t)layer.getNumComponents())) {
        return false;
    }
    *plane = planes[0];

    return true;
}

bool
renderRGBA(const NodePtr& node,
           const RectI& window,
           RenderedPlane* plane,
           unsigned mipmapLevel = 0)
{
    return renderLayer(node, kTime, mipmapLevel, window, ImageLayerDesc::getRGBAComponents(), plane);
}

const float*
pixelAt(const RenderedPlane& plane,
        int x,
        int y)
{
    const std::size_t n = plane.channels.size();

    return &plane.pixels[((std::size_t)(y - plane.window.y1) * plane.window.width() + (x - plane.window.x1)) * n];
}

// Counts the pixels of window where rebuilt differs from warped by more than tolerance in a
// channel, skipping those keep() refuses, and reports the first.
std::size_t
countMismatches(const RenderedPlane& warped,
                const RenderedPlane& rebuilt,
                const RectI& window,
                double tolerance,
                const std::function<bool(int, int)>& keep,
                const std::string& what)
{
    std::size_t wrong = 0;

    for (int y = window.y1; y < window.y2; ++y) {
        for (int x = window.x1; x < window.x2; ++x) {
            if (!keep(x, y)) {
                continue;
            }
            const float* want = pixelAt(warped, x, y);
            const float* got = pixelAt(rebuilt, x, y);
            for (int c = 0; c < 4; ++c) {
                if (!(std::abs((double)want[c] - (double)got[c]) <= tolerance)) {
                    if (wrong == 0) {
                        ADD_FAILURE() << what << ": first mismatch at (" << x << ", " << y << ") channel " << c << ": " << got[c] << " expected " << want[c];
                    }
                    ++wrong;
                    break;
                }
            }
        }
    }

    return wrong;
}

// Whether the full-resolution pixel (x, y) samples the Source at least margin inside the format,
// by its vector.
bool
samplesInside(const RenderedPlane& vectors,
              int x,
              int y,
              double margin)
{
    const float* v = pixelAt(vectors, x, y);
    const double sx = x + 0.5 + v[0];
    const double sy = y + 0.5 + v[1];

    return (sx >= margin) && (sx <= kParitySourceWidth - margin) && (sy >= margin) && (sy <= kParitySourceHeight - margin);
}

double
maxAbsVector(const RenderedPlane& vectors)
{
    double most = 0.;

    for (float v : vectors.pixels) {
        most = std::max(most, (double)std::abs(v));
    }

    return most;
}

// A warp that scales and shifts the middle, pinned near a corner: its displacement and Jacobian
// change from pixel to pixel.
bool
addStretch(const NodePtr& node)
{
    SplineWarpContextPtr ctx = contextOf(node);
    if (!ctx) {
        return false;
    }
    BezierPtr from = makeQuad(ctx, 24., 18., 12.);
    BezierPtr to = makeQuad(ctx, 24., 18., 12., 3., -2., 1.4);
    BezierPtr pin = makeQuad(ctx, 4., 4., 6.);
    BezierPtr pinTo = makeQuad(ctx, 4., 4., 6.);

    return from && to && pin && pinTo && ctx->linkWithAlignment(from, to, 0., false) && ctx->linkWithAlignment(pin, pinTo, 0., false);
}

// Keys every dimension of a double knob at t0 and t1, interpolated linearly between them.
bool
animateLinearly(const NodePtr& node,
                const std::string& name,
                double t0,
                const std::vector<double>& v0,
                double t1,
                const std::vector<double>& v1)
{
    KnobDouble* knob = node ? dynamic_cast<KnobDouble*>(node->getKnobByName(name).get()) : NULL;
    EXPECT_TRUE(knob != NULL) << name;
    if (!knob || (v0.size() != v1.size())) {
        return false;
    }
    for (std::size_t d = 0; d < v0.size(); ++d) {
        knob->setValueAtTime(t0, v0[d], ViewSpec::all(), (int)d);
        knob->setValueAtTime(t1, v1[d], ViewSpec::all(), (int)d);
        KeyFrame key;
        knob->setInterpolationAtTime(eCurveChangeReasonInternal, ViewSpec::all(), (int)d, t0, eKeyframeTypeLinear, &key);
        knob->setInterpolationAtTime(eCurveChangeReasonInternal, ViewSpec::all(), (int)d, t1, eKeyframeTypeLinear, &key);
    }

    return true;
}

// The ways the rebuild tests shape the warp beyond its links.
enum VariantEnum {
    eVariantPlain,
    eVariantHalfAmount,
    eVariantInvert,
    eVariantHalfMap,
};

const VariantEnum kVariants[] = { eVariantPlain, eVariantHalfAmount, eVariantInvert, eVariantHalfMap };

const char*
variantName(VariantEnum variant)
{
    switch (variant) {
    case eVariantPlain:
        return "plain";
    case eVariantHalfAmount:
        return "amount 0.5";
    case eVariantInvert:
        return "invert";
    case eVariantHalfMap:
        return "map 0.5";
    }

    return "";
}

} // namespace

class NativeSplineWarpOutputsTest
    : public BaseTest {
protected:
    void SetUp() OVERRIDE
    {
        BaseTest::SetUp();
        ProjectPtr project = getApp()->getProject();

        project->reset(false, true);
        project->setAutoSetProjectFormatEnabled(true);
        project->setOrAddProjectFormat(Format(0, 0, kParitySourceWidth, kParitySourceHeight, "nativeSplineWarpOutputs64x48", 1.));
    }

    void TearDown() OVERRIDE
    {
        getApp()->getProject()->reset(false, true);
        BaseTest::TearDown();
    }

    NodePtr makeSource()
    {
        NodePtr source = createNodeAtMajor(getApp(), kTestPluginIDParitySource, -1);

        EXPECT_TRUE(source != nullptr);
        if (source) {
            setParitySourceOrigin(source, 0, 0);
        }

        return source;
    }

    // A Constant of value in every channel over kWideExtent.
    NodePtr makeConstant(double value)
    {
        NodePtr constant = createNode(QString::fromUtf8(PLUGINID_NATRON_CONSTANT), PLUGIN_MAJOR_NATRON_CONSTANT);

        EXPECT_TRUE(constant != nullptr);
        if (constant) {
            EXPECT_TRUE(setKnobValue(constant, kNativeGeneratorParamExtent, std::string(kNativeGeneratorExtentSize)));
            EXPECT_TRUE(setKnobValues(constant, kNativeGeneratorParamBottomLeft, { (double)kWideExtent.x1, (double)kWideExtent.y1 }));
            EXPECT_TRUE(setKnobValues(constant, kNativeGeneratorParamSize, { (double)kWideExtent.width(), (double)kWideExtent.height() }));
            EXPECT_TRUE(setKnobValues(constant, kConstantParamColor, { value, value, value, value }));
            setBlackOutside(constant, true);
        }

        return constant;
    }

    // A SplineWarp of source writing both data layers, with no link.
    NodePtr makeWarp(const NodePtr& source,
                     const std::string& filter,
                     int solver = 0)
    {
        NodePtr node = createNode(QString::fromUtf8(PLUGINID_NATRON_SPLINEWARP), PLUGIN_MAJOR_NATRON_SPLINEWARP);

        EXPECT_TRUE(node != nullptr);
        if (!node) {
            return node;
        }
        if (source) {
            connectNodes(source, node, kSplineWarpInputSource, true);
        }
        EXPECT_TRUE(setKnobValue(node, kResamplerParamFilterType, filter));
        EXPECT_TRUE(setKnobValues(node, kSplineWarpParamSolver, { (double)solver }));
        EXPECT_TRUE(setKnobValues(node, kSplineWarpParamOutputUV, { 1. }));
        EXPECT_TRUE(setKnobValues(node, kSplineWarpParamOutputVector, { 1. }));

        return node;
    }

    // A SplineWarp of source translating it by (dx, dy) everywhere: no format boundary pins it
    // and no crop clips it.
    NodePtr makeTranslateWarp(const NodePtr& source,
                              double dx,
                              double dy)
    {
        NodePtr node = makeWarp(source, "impulse");

        if (node) {
            EXPECT_TRUE(setKnobValues(node, kSplineWarpParamBoundaryBBox, { 0. }));
            EXPECT_TRUE(setKnobValues(node, kSplineWarpParamCropToFormat, { 0. }));
            EXPECT_TRUE(linkQuad(contextOf(node), 20., 15., 16., dx, dy) != nullptr);
        }

        return node;
    }

    NodePtr makeSTMap(const NodePtr& source,
                      const NodePtr& uv,
                      const std::string& filter)
    {
        NodePtr node = createNode(QString::fromUtf8(PLUGINID_NATRON_STMAP), PLUGIN_MAJOR_NATRON_STMAP);

        EXPECT_TRUE(node != nullptr);
        if (!node) {
            return node;
        }
        connectNodes(uv, node, kSTMapInputUV, true);
        connectNodes(source, node, kSTMapInputSource, true);
        EXPECT_TRUE(setChannelSelect(node, kSTMapParamChannelU, std::string(kSplineWarpOutputUVLayer) + ".U"));
        EXPECT_TRUE(setChannelSelect(node, kSTMapParamChannelV, std::string(kSplineWarpOutputUVLayer) + ".V"));
        EXPECT_TRUE(setKnobValue(node, kResamplerParamFilterType, filter));

        return node;
    }

    NodePtr makeIDistort(const NodePtr& source,
                         const NodePtr& uv,
                         const std::string& filter)
    {
        NodePtr node = createNode(QString::fromUtf8(PLUGINID_NATRON_IDISTORT), PLUGIN_MAJOR_NATRON_IDISTORT);

        EXPECT_TRUE(node != nullptr);
        if (!node) {
            return node;
        }
        connectNodes(source, node, kIDistortInputSource, true);
        connectNodes(uv, node, kIDistortInputUV, true);
        EXPECT_TRUE(setChannelSelect(node, kIDistortParamChannelU, std::string(kSplineWarpOutputVectorLayer) + ".X"));
        EXPECT_TRUE(setChannelSelect(node, kIDistortParamChannelV, std::string(kSplineWarpOutputVectorLayer) + ".Y"));
        EXPECT_TRUE(setKnobValue(node, kResamplerParamFilterType, filter));

        return node;
    }

    // A stretching SplineWarp of source shaped by variant.
    NodePtr makeVariantWarp(const NodePtr& source,
                            const std::string& filter,
                            int solver,
                            VariantEnum variant)
    {
        NodePtr node = makeWarp(source, filter, solver);

        if (!node) {
            return node;
        }
        EXPECT_TRUE(addStretch(node));
        switch (variant) {
        case eVariantPlain:
            break;
        case eVariantHalfAmount:
            EXPECT_TRUE(setKnobValues(node, kSplineWarpParamAmount, { 0.5 }));
            break;
        case eVariantInvert:
            EXPECT_TRUE(setKnobValues(node, kSplineWarpParamInvert, { 1. }));
            break;
        case eVariantHalfMap:
            connectNodes(makeConstant(0.5), node, kSplineWarpInputMap, true);
            break;
        }

        return node;
    }
};

// With no link every pixel samples its own centre: U and V are that centre across the format,
// A is 1 and the vectors are 0.
TEST_F(NativeSplineWarpOutputsTest, NoLinkWritesPixelCentresAndZeroVectors)
{
    NodePtr source = makeSource();
    NodePtr warp = makeWarp(source, "cubic");
    ASSERT_TRUE(source && warp);

    RenderedPlane uv, vectors;
    ASSERT_TRUE(renderLayer(warp, kTime, 0, kFrame, uvLayer(), &uv));
    ASSERT_TRUE(renderLayer(warp, kTime, 0, kFrame, vectorLayer(), &vectors));
    for (int y = kFrame.y1; y < kFrame.y2; ++y) {
        for (int x = kFrame.x1; x < kFrame.x2; ++x) {
            const float* p = pixelAt(uv, x, y);
            EXPECT_NEAR((x + 0.5) / kParitySourceWidth, p[0], 1e-6) << x << ", " << y;
            EXPECT_NEAR((y + 0.5) / kParitySourceHeight, p[1], 1e-6) << x << ", " << y;
            EXPECT_EQ(0.f, p[2]) << x << ", " << y;
            EXPECT_EQ(1.f, p[3]) << x << ", " << y;
            const float* v = pixelAt(vectors, x, y);
            EXPECT_NEAR(0., v[0], 1e-6) << x << ", " << y;
            EXPECT_NEAR(0., v[1], 1e-6) << x << ", " << y;
        }
    }
}

// A translation by (dx, dy) samples each pixel from (dx, dy) away: the vectors are (-dx, -dy) in
// full-resolution pixels at any scale, and U and V the sampled position across the format at
// the render scale.
TEST_F(NativeSplineWarpOutputsTest, TranslationGivesConstantVectorsAtAnyScale)
{
    const double dx = 3.;
    const double dy = -2.;
    NodePtr source = makeSource();
    NodePtr warp = makeTranslateWarp(source, dx, dy);
    ASSERT_TRUE(source && warp);

    for (unsigned mipmapLevel = 0; mipmapLevel < 2; ++mipmapLevel) {
        const double scale = 1. / (1 << mipmapLevel);
        const RectI window(0, 0, kParitySourceWidth >> mipmapLevel, kParitySourceHeight >> mipmapLevel);
        RenderedPlane uv, vectors;
        ASSERT_TRUE(renderLayer(warp, kTime, mipmapLevel, window, uvLayer(), &uv));
        ASSERT_TRUE(renderLayer(warp, kTime, mipmapLevel, window, vectorLayer(), &vectors));
        for (int y = window.y1; y < window.y2; ++y) {
            for (int x = window.x1; x < window.x2; ++x) {
                const float* v = pixelAt(vectors, x, y);
                EXPECT_NEAR(-dx, v[0], kCoordTolerance) << "mip " << mipmapLevel << " at " << x << ", " << y;
                EXPECT_NEAR(-dy, v[1], kCoordTolerance) << "mip " << mipmapLevel << " at " << x << ", " << y;
                const float* p = pixelAt(uv, x, y);
                EXPECT_NEAR((x + 0.5 - dx * scale) / window.width(), p[0], kCoordTolerance) << "mip " << mipmapLevel << " at " << x << ", " << y;
                EXPECT_NEAR((y + 0.5 - dy * scale) / window.height(), p[1], kCoordTolerance) << "mip " << mipmapLevel << " at " << x << ", " << y;
                EXPECT_EQ(1.f, p[3]) << "mip " << mipmapLevel << " at " << x << ", " << y << ": no crop";
            }
        }
    }
}

TEST_F(NativeSplineWarpOutputsTest, STMapOfTheUVLayerRebuildsTheWarp)
{
    NodePtr source = makeSource();
    ASSERT_TRUE(source != nullptr);

    for (int solver = 0; solver < 2; ++solver) {
        for (const char* filter : kFilters) {
            const bool impulse = std::string(filter) == "impulse";
            for (VariantEnum variant : kVariants) {
                const std::string what = std::string(filter) + ", solver " + std::to_string(solver) + ", " + variantName(variant);
                NodePtr warp = makeVariantWarp(source, filter, solver, variant);
                ASSERT_TRUE(warp != nullptr) << what;
                NodePtr stmap = makeSTMap(source, warp, filter);
                ASSERT_TRUE(stmap != nullptr) << what;

                RenderedPlane warped, rebuilt, vectors;
                ASSERT_TRUE(renderRGBA(warp, kFrame, &warped)) << what;
                ASSERT_TRUE(renderRGBA(stmap, kFrame, &rebuilt)) << what;
                ASSERT_TRUE(renderLayer(warp, kTime, 0, kFrame, vectorLayer(), &vectors)) << what;
                EXPECT_GT(maxAbsVector(vectors), 0.5) << what << ": the warp moved nothing";

                std::function<bool(int, int)> keep = [](int, int) { return true; };
                if (!impulse) {
                    // Away from the format's edges, where the filters' edge handling differs.
                    keep = [&vectors](int x, int y) {
                        return (x >= 2) && (x < kParitySourceWidth - 2) && (y >= 2) && (y < kParitySourceHeight - 2) && samplesInside(vectors, x, y, 3.);
                    };
                }
                EXPECT_EQ(0u, countMismatches(warped, rebuilt, kFrame, impulse ? 0. : kCubicTolerance, keep, what)) << what;
            }
        }
    }
}

TEST_F(NativeSplineWarpOutputsTest, IDistortOfTheVectorLayerRebuildsTheWarp)
{
    NodePtr source = makeSource();
    ASSERT_TRUE(source != nullptr);

    for (int solver = 0; solver < 2; ++solver) {
        for (const char* filter : kFilters) {
            const bool impulse = std::string(filter) == "impulse";
            for (VariantEnum variant : kVariants) {
                const std::string what = std::string(filter) + ", solver " + std::to_string(solver) + ", " + variantName(variant);
                NodePtr warp = makeVariantWarp(source, filter, solver, variant);
                ASSERT_TRUE(warp != nullptr) << what;
                NodePtr idistort = makeIDistort(source, warp, filter);
                ASSERT_TRUE(idistort != nullptr) << what;

                RenderedPlane warped, rebuilt, vectors;
                ASSERT_TRUE(renderRGBA(warp, kFrame, &warped)) << what;
                ASSERT_TRUE(renderRGBA(idistort, kFrame, &rebuilt)) << what;
                ASSERT_TRUE(renderLayer(warp, kTime, 0, kFrame, vectorLayer(), &vectors)) << what;
                EXPECT_GT(maxAbsVector(vectors), 0.5) << what << ": the warp moved nothing";

                // IDistort has no alpha to black out what the crop leaves outside the format.
                std::function<bool(int, int)> keep = [&vectors](int x, int y) { return samplesInside(vectors, x, y, 0.); };
                if (!impulse) {
                    keep = [&vectors](int x, int y) {
                        return (x >= 2) && (x < kParitySourceWidth - 2) && (y >= 2) && (y < kParitySourceHeight - 2) && samplesInside(vectors, x, y, 3.);
                    };
                }
                EXPECT_EQ(0u, countMismatches(warped, rebuilt, kFrame, impulse ? 0. : kCubicTolerance, keep, what)) << what;
            }
        }
    }
}

// The layers hold the same positions at every scale, so the rebuild holds at a reduced one too.
TEST_F(NativeSplineWarpOutputsTest, RebuildsHoldAtMipmapLevelOne)
{
    NodePtr source = makeSource();
    ASSERT_TRUE(source != nullptr);
    NodePtr warp = makeVariantWarp(source, "impulse", 0, eVariantPlain);
    ASSERT_TRUE(warp != nullptr);
    NodePtr stmap = makeSTMap(source, warp, "impulse");
    NodePtr idistort = makeIDistort(source, warp, "impulse");
    ASSERT_TRUE(stmap && idistort);

    const RectI window(0, 0, kParitySourceWidth / 2, kParitySourceHeight / 2);
    RenderedPlane warped, fromSTMap, fromIDistort, uv;
    ASSERT_TRUE(renderRGBA(warp, window, &warped, 1));
    ASSERT_TRUE(renderRGBA(stmap, window, &fromSTMap, 1));
    ASSERT_TRUE(renderRGBA(idistort, window, &fromIDistort, 1));
    ASSERT_TRUE(renderLayer(warp, kTime, 1, window, uvLayer(), &uv));

    const std::function<bool(int, int)> all = [](int, int) { return true; };
    EXPECT_EQ(0u, countMismatches(warped, fromSTMap, window, 0., all, "STMap at mip 1"));
    const std::function<bool(int, int)> inside = [&uv](int x, int y) { return pixelAt(uv, x, y)[3] == 1.f; };
    EXPECT_EQ(0u, countMismatches(warped, fromIDistort, window, 0., inside, "IDistort at mip 1"));
}

// Under the Black edge mode a pixel Crop To Format sends outside the format has A = 0, and keeps
// the coordinate it would have sampled; an STMap reading that alpha blacks it out as the warp does.
TEST_F(NativeSplineWarpOutputsTest, BlackCropPixelHasZeroAlpha)
{
    NodePtr source = makeSource();
    ASSERT_TRUE(source != nullptr);
    setParitySourceOrigin(source, -8, -8);
    setBlackOutside(source, true);
    NodePtr warp = makeWarp(source, "impulse");
    ASSERT_TRUE(warp != nullptr);
    ASSERT_TRUE(setKnobValues(warp, kEdgeModeParam, { (double)(int)EdgeModeChoice::Black }));
    ASSERT_TRUE(linkQuad(contextOf(warp), 20., 15., 16., 3., 0.) != nullptr);

    RenderedPlane uv, warped;
    ASSERT_TRUE(renderLayer(warp, kTime, 0, kFrame, uvLayer(), &uv));
    ASSERT_TRUE(renderRGBA(warp, kFrame, &warped));
    for (int y = 4; y < 36; y += 5) {
        // Pixel 1 samples the Source's pixel -2, outside the format.
        const float* p = pixelAt(uv, 1, y);
        EXPECT_EQ(0.f, p[3]) << "1, " << y;
        EXPECT_LT(p[0], 0.f) << "1, " << y;
        EXPECT_EQ(0.f, p[2]) << "1, " << y;
        const float* rgba = pixelAt(warped, 1, y);
        for (int c = 0; c < 4; ++c) {
            EXPECT_EQ(0.f, rgba[c]) << "1, " << y << " channel " << c;
        }
    }
    EXPECT_EQ(1.f, pixelAt(uv, 32, 24)[3]);

    NodePtr stmap = makeSTMap(source, warp, "impulse");
    ASSERT_TRUE(stmap != nullptr);
    RenderedPlane rebuilt;
    ASSERT_TRUE(renderRGBA(stmap, kFrame, &rebuilt));
    EXPECT_EQ(0u, countMismatches(warped, rebuilt, kFrame, 0., [](int, int) { return true; }, "Black crop"));
}

// Motion blur averages the coordinates over the shutter's sub-frames: the layers equal the mean
// of the layers rendered at each sub-frame without it.
TEST_F(NativeSplineWarpOutputsTest, MotionBlurAveragesTheCoordinates)
{
    const double dx = 6.;
    const double dy = -3.;
    NodePtr source = makeSource();
    NodePtr warp = makeTranslateWarp(source, dx, dy);
    ASSERT_TRUE(source && warp);
    ASSERT_TRUE(animateLinearly(warp, kSplineWarpParamAmount, kTime, { 0. }, kTime + 1., { 1. }));
    ASSERT_TRUE(setKnobValues(warp, kSplineWarpParamMotionBlur, { 3. }));
    ASSERT_TRUE(setKnobValues(warp, kSplineWarpParamShutter, { 1. }));
    ASSERT_TRUE(setKnobValue(warp, kResamplerParamShutterOffset, std::string("start")));

    SplineWarp* effect = dynamic_cast<SplineWarp*>(warp->getEffectInstance().get());
    ASSERT_TRUE(effect != NULL);
    const std::vector<double> times = effect->getRenderTimes(kTime, ViewIdx(0));
    ASSERT_GT(times.size(), 1u);

    RenderedPlane blurredUV, blurredVectors;
    ASSERT_TRUE(renderLayer(warp, kTime, 0, kFrame, uvLayer(), &blurredUV));
    ASSERT_TRUE(renderLayer(warp, kTime, 0, kFrame, vectorLayer(), &blurredVectors));

    ASSERT_TRUE(setKnobValues(warp, kSplineWarpParamMotionBlur, { 0. }));
    std::vector<double> meanUV(blurredUV.pixels.size(), 0.);
    std::vector<double> meanVectors(blurredVectors.pixels.size(), 0.);
    double meanAmount = 0.;
    for (double t : times) {
        RenderedPlane uv, vectors;
        ASSERT_TRUE(renderLayer(warp, t, 0, kFrame, uvLayer(), &uv));
        ASSERT_TRUE(renderLayer(warp, t, 0, kFrame, vectorLayer(), &vectors));
        ASSERT_EQ(meanUV.size(), uv.pixels.size());
        ASSERT_EQ(meanVectors.size(), vectors.pixels.size());
        for (std::size_t i = 0; i < meanUV.size(); ++i) {
            meanUV[i] += uv.pixels[i] / (double)times.size();
        }
        for (std::size_t i = 0; i < meanVectors.size(); ++i) {
            meanVectors[i] += vectors.pixels[i] / (double)times.size();
        }
        meanAmount += (t - kTime) / (double)times.size();
    }

    for (std::size_t i = 0; i < meanUV.size(); ++i) {
        ASSERT_NEAR(meanUV[i], blurredUV.pixels[i], 1e-5) << "UV value " << i;
    }
    for (std::size_t i = 0; i < meanVectors.size(); ++i) {
        ASSERT_NEAR(meanVectors[i], blurredVectors.pixels[i], 1e-5) << "vector value " << i;
    }
    const float* v = pixelAt(blurredVectors, 32, 24);
    EXPECT_NEAR(-dx * meanAmount, v[0], kCoordTolerance);
    EXPECT_NEAR(-dy * meanAmount, v[1], kCoordTolerance);
    EXPECT_GT(std::abs(v[0]), 1.) << "the shutter moved nothing";
}
