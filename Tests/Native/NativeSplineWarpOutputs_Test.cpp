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
#include <bitset>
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
#include "Engine/InverseWarpChain.h"
#include "Engine/KnobChannelSelect.h"
#include "Engine/KnobChannelSet.h"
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
#include "Engine/RectD.h"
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

// A cubic widens its footprint per source axis by max(1, the norm of that row of the Jacobian).
// STMap and IDistort take the central differences of neighbouring pixels' coordinates, the
// derivative of the positions they sample. SplineWarp takes its field's Jacobian: central
// differences between grid nodes a Field Resolution apart, interpolated bilinearly, which smooths
// the derivative over up to two cells and so can exceed 1 where the pixel's own does not, near a
// pin or a boundary. Where neither widens both read the same unwidened kernel at the same point;
// elsewhere the footprints differ and so do the results, so each is checked against the Source
// resampled at the position with its own Jacobian. The impulse rebuilds already prove the
// positions exact.
const double kCubicTolerance = 2e-3;

// Kernel scales up to this are 1 up to the float rounding of the layers and of the Jacobians.
const double kUnwidenedScale = 1. + 1e-4;

// Fewer widened pixels than this checked against their resampled Source, over all the cubic cases
// of a test, would leave the widened regime barely tested.
const std::size_t kMinWidenedChecked = 50;

// Fewer displaced pixels than this where the footprints agree, over all the cubic cases of a test,
// would leave the tight comparison testing little beyond the identity. Invert may squeeze across
// nearly all it moves, so the floor is not per case.
const std::size_t kMinUnwidenedMoved = 200;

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

// The Jacobian STMap and IDistort give the full-resolution pixel (x, y), whose four neighbours are
// in the frame: the central differences of the coordinates its vector layer holds, as
// (Jxx, Jxy, Jyx, Jyy).
void
differencedJacobian(const RenderedPlane& vectors,
                    int x,
                    int y,
                    double J[4])
{
    const auto coord = [&vectors](int px, int py, int axis) {
        return ((axis == 0) ? px : py) + 0.5 + (double)pixelAt(vectors, px, py)[axis];
    };

    for (int axis = 0; axis < 2; ++axis) {
        J[axis * 2] = (coord(x + 1, y, axis) - coord(x - 1, y, axis)) / 2.;
        J[axis * 2 + 1] = (coord(x, y + 1, axis) - coord(x, y - 1, axis)) / 2.;
    }
}

double
jacobianKernelScale(const double J[4])
{
    return std::max(Resampler::kernelScale(J[0], J[1]), Resampler::kernelScale(J[2], J[3]));
}

// The Jacobian SplineWarp gives each full-resolution pixel of kFrame, row by row, four doubles a
// pixel, from the map it offers a warp chain: the same field, so the same Jacobian its own render
// samples with. mapValue is a constant Map's value, which takes the Jacobian J to I + m (J - I).
bool
warpJacobians(const NodePtr& warp,
              double mapValue,
              std::vector<double>* jacobians)
{
    const InverseWarpMapConstPtr map = warp->getEffectInstance()->getInverseWarpMap(kTime, ViewIdx(0), RenderScale::identity, false, RectD(kFrame.x1, kFrame.y1, kFrame.x2, kFrame.y2));
    if (!map) {
        return false;
    }
    const int width = kFrame.width();
    const double identity[4] = { 1., 0., 0., 1. };
    std::vector<double> sx(width);
    std::vector<double> sy(width);
    std::vector<double> jacobian((std::size_t)width * 4);
    jacobians->assign((std::size_t)width * kFrame.height() * 4, 0.);
    for (int y = kFrame.y1; y < kFrame.y2; ++y) {
        for (int i = 0; i < width; ++i) {
            sx[i] = kFrame.x1 + i + 0.5;
            sy[i] = y + 0.5;
            std::copy(identity, identity + 4, &jacobian[(std::size_t)i * 4]);
        }
        map->mapRow((std::size_t)width, sx.data(), sy.data(), jacobian.data());
        for (int i = 0; i < width; ++i) {
            double* J = &(*jacobians)[((std::size_t)(y - kFrame.y1) * width + i) * 4];
            for (int m = 0; m < 4; ++m) {
                J[m] = identity[m] + mapValue * (jacobian[(std::size_t)i * 4 + m] - identity[m]);
            }
        }
    }

    return true;
}

// Whether value matches the frame's Source resampled by the cubic at (sx, sy) with the Jacobian
// J, to kCubicTolerance in every channel; the first channel off and its expected value otherwise.
bool
matchesResampledSource(const Resampler::SourceImage& image,
                       double sx,
                       double sy,
                       const double J[4],
                       const float* value,
                       int* channel,
                       float* expected)
{
    float want[4];

    Resampler::interpolateSuper(Resampler::FilterSpec(Resampler::eFilterCubic), false, sx, sy, J[0], J[1], J[2], J[3], image, EdgeMode::Black, want);
    for (int c = 0; c < 4; ++c) {
        if (!(std::abs((double)want[c] - (double)value[c]) <= kCubicTolerance)) {
            *channel = c;
            *expected = want[c];

            return false;
        }
    }

    return true;
}

// The pixels expectCubicRebuild() covered.
struct CubicRebuildCounts {
    // Displaced pixels where neither footprint widens.
    std::size_t unwidenedMoved = 0;
    // Pixels where a footprint widens, checked against the resampled Source.
    std::size_t widenedChecked = 0;
};

// Checks a cubic rebuild of warped away from the frame's edges, where the filters' edge handling
// differs. Where neither SplineWarp's Jacobian (warpJacobians, per pixel of kFrame) nor the
// differenced one widens the kernel, both filters read the same kernel at the same point and
// agree to kCubicTolerance. Elsewhere the footprints differ, so the warp is checked against the
// Source resampled with its own Jacobian and the rebuild with the differenced one, at the
// position the vectors hold, wherever the wider footprint stays inside the Source.
CubicRebuildCounts
expectCubicRebuild(const RenderedPlane& warped,
                   const RenderedPlane& rebuilt,
                   const RenderedPlane& vectors,
                   const std::vector<double>& warpJacobian,
                   const RenderedPlane& source,
                   const std::string& what)
{
    CubicRebuildCounts counts;
    std::size_t unwidenedWrong = 0;
    std::size_t warpWrong = 0;
    std::size_t rebuildWrong = 0;
    const Resampler::SourceImage image(source.pixels.data(), source.window, 4);

    for (int y = kFrame.y1 + 2; y < kFrame.y2 - 2; ++y) {
        for (int x = kFrame.x1 + 2; x < kFrame.x2 - 2; ++x) {
            if (!samplesInside(vectors, x, y, 3.)) {
                continue;
            }
            const float* v = pixelAt(vectors, x, y);
            const float* want = pixelAt(warped, x, y);
            const float* got = pixelAt(rebuilt, x, y);
            const double* Jw = &warpJacobian[((std::size_t)(y - kFrame.y1) * kFrame.width() + (x - kFrame.x1)) * 4];
            double Jd[4];
            differencedJacobian(vectors, x, y, Jd);
            const double scale = std::max(jacobianKernelScale(Jw), jacobianKernelScale(Jd));
            if (scale <= kUnwidenedScale) {
                if ((std::abs(v[0]) > 0.5) || (std::abs(v[1]) > 0.5)) {
                    ++counts.unwidenedMoved;
                }
                for (int c = 0; c < 4; ++c) {
                    if (!(std::abs((double)want[c] - (double)got[c]) <= kCubicTolerance)) {
                        if (unwidenedWrong == 0) {
                            ADD_FAILURE() << what << ": unwidened, first mismatch at (" << x << ", " << y << ") channel " << c << ": " << got[c] << " expected " << want[c];
                        }
                        ++unwidenedWrong;
                        break;
                    }
                }
                continue;
            }
            // Twice the larger scale, plus a pixel for the kernel's own reach, bounds either
            // footprint; past the Source's edge the filters' edge handling would decide.
            const int radius = (int)std::ceil(2. * scale) + 1;
            if (!samplesInside(vectors, x, y, radius)) {
                continue;
            }
            ++counts.widenedChecked;
            const double sx = x + 0.5 + v[0];
            const double sy = y + 0.5 + v[1];
            int channel = 0;
            float expected = 0.f;
            if (!matchesResampledSource(image, sx, sy, Jw, want, &channel, &expected)) {
                if (warpWrong == 0) {
                    ADD_FAILURE() << what << ": widened warp, first mismatch at (" << x << ", " << y << ") channel " << channel << ": " << want[channel] << " expected " << expected;
                }
                ++warpWrong;
            }
            if (!matchesResampledSource(image, sx, sy, Jd, got, &channel, &expected)) {
                if (rebuildWrong == 0) {
                    ADD_FAILURE() << what << ": widened rebuild, first mismatch at (" << x << ", " << y << ") channel " << channel << ": " << got[channel] << " expected " << expected;
                }
                ++rebuildWrong;
            }
        }
    }
    EXPECT_EQ(0u, unwidenedWrong) << what;
    EXPECT_EQ(0u, warpWrong) << what;
    EXPECT_EQ(0u, rebuildWrong) << what;

    return counts;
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

// The data layers are the warp's own planes, so a Channels row of alpha alone, whose bit is the
// one a single-channel layer takes, must not narrow them to their fourth channel on the CPU or
// the GPU: U, V and B are still written.
TEST_F(NativeSplineWarpOutputsTest, DataLayersKeepEveryChannelUnderAnAlphaOnlyChannelSet)
{
    NodePtr source = makeSource();
    NodePtr warp = makeWarp(source, "cubic");
    ASSERT_TRUE(source && warp);
    KnobChannelSetPtr channels = std::dynamic_pointer_cast<KnobChannelSet>(warp->getKnobByName(kNodeParamChannelSet));
    ASSERT_TRUE(channels != nullptr);
    const std::vector<std::string> alpha = { "A" };
    channels->setLayer(0, kNatronColorViewRGBA, &alpha);

    EffectInstancePtr effect = warp->getEffectInstance();
    const U64 hash = effect->getRenderHash();
    EffectInstance::ComponentsNeededMap comps;
    std::list<ImageLayerDesc> passThroughLayers;
    double passThroughTime = 0.;
    int passThroughView = 0;
    std::bitset<4> processChannels;
    EffectInstance::ProcessChannelsPerPlaneMap processChannelsPerPlane;
    int passThroughInput = -1;
    effect->getComponentsNeededAndProduced_public(hash, kTime, ViewIdx(0), &comps, &passThroughLayers, &passThroughTime, &passThroughView, &processChannels, &processChannelsPerPlane, &passThroughInput);
    EXPECT_EQ(std::bitset<4>(8), processChannels);

    std::bitset<4> all;
    all.set();
    const ImageLayerDesc dataLayers[2] = { uvLayer(), vectorLayer() };
    for (const ImageLayerDesc& layer : dataLayers) {
        bool produced = false;
        for (const ImageLayerDesc& plane : comps[-1]) {
            if (plane.getLayerID() == layer.getLayerID()) {
                produced = true;
                EXPECT_EQ(all, EffectInstance::processChannelsForPlane(processChannelsPerPlane, plane, processChannels)) << layer.getLayerID() << " on the CPU";
                EXPECT_EQ(all, effect->getProcessChannelsForPlane(hash, kTime, ViewIdx(0), plane)) << layer.getLayerID() << " on the GPU";
            }
        }
        EXPECT_TRUE(produced) << layer.getLayerID();
    }

    RenderedPlane uv;
    ASSERT_TRUE(renderLayer(warp, kTime, 0, kFrame, uvLayer(), &uv));
    for (int y = kFrame.y1; y < kFrame.y2; ++y) {
        for (int x = kFrame.x1; x < kFrame.x2; ++x) {
            const float* p = pixelAt(uv, x, y);
            EXPECT_NEAR((x + 0.5) / kParitySourceWidth, p[0], 1e-6) << x << ", " << y;
            EXPECT_NEAR((y + 0.5) / kParitySourceHeight, p[1], 1e-6) << x << ", " << y;
            EXPECT_EQ(0.f, p[2]) << x << ", " << y;
            EXPECT_EQ(1.f, p[3]) << x << ", " << y;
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
    RenderedPlane sourcePixels;
    ASSERT_TRUE(renderRGBA(source, kFrame, &sourcePixels));
    std::size_t unwidenedMoved = 0;
    std::size_t widenedChecked = 0;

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

                if (impulse) {
                    EXPECT_EQ(0u, countMismatches(warped, rebuilt, kFrame, 0., [](int, int) { return true; }, what)) << what;
                } else {
                    std::vector<double> warpJacobian;
                    ASSERT_TRUE(warpJacobians(warp, (variant == eVariantHalfMap) ? 0.5 : 1., &warpJacobian)) << what;
                    const CubicRebuildCounts counts = expectCubicRebuild(warped, rebuilt, vectors, warpJacobian, sourcePixels, what);
                    unwidenedMoved += counts.unwidenedMoved;
                    widenedChecked += counts.widenedChecked;
                }
            }
        }
    }
    EXPECT_GE(unwidenedMoved, kMinUnwidenedMoved) << "too few moved pixels where the footprints agree";
    EXPECT_GE(widenedChecked, kMinWidenedChecked) << "too few widened pixels checked against the resampled Source";
}

TEST_F(NativeSplineWarpOutputsTest, IDistortOfTheVectorLayerRebuildsTheWarp)
{
    NodePtr source = makeSource();
    ASSERT_TRUE(source != nullptr);
    RenderedPlane sourcePixels;
    ASSERT_TRUE(renderRGBA(source, kFrame, &sourcePixels));
    std::size_t unwidenedMoved = 0;
    std::size_t widenedChecked = 0;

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

                if (impulse) {
                    // IDistort has no alpha to black out what the crop leaves outside the format.
                    const std::function<bool(int, int)> keep = [&vectors](int x, int y) { return samplesInside(vectors, x, y, 0.); };
                    EXPECT_EQ(0u, countMismatches(warped, rebuilt, kFrame, 0., keep, what)) << what;
                } else {
                    std::vector<double> warpJacobian;
                    ASSERT_TRUE(warpJacobians(warp, (variant == eVariantHalfMap) ? 0.5 : 1., &warpJacobian)) << what;
                    const CubicRebuildCounts counts = expectCubicRebuild(warped, rebuilt, vectors, warpJacobian, sourcePixels, what);
                    unwidenedMoved += counts.unwidenedMoved;
                    widenedChecked += counts.widenedChecked;
                }
            }
        }
    }
    EXPECT_GE(unwidenedMoved, kMinUnwidenedMoved) << "too few moved pixels where the footprints agree";
    EXPECT_GE(widenedChecked, kMinWidenedChecked) << "too few widened pixels checked against the resampled Source";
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
// the coordinate it would have sampled, while the warp renders it black. The Source reaches past
// the format's left edge, so only the crop blacks those pixels.
TEST_F(NativeSplineWarpOutputsTest, BlackCropPixelHasZeroAlpha)
{
    NodePtr source = makeSource();
    ASSERT_TRUE(source != nullptr);
    setParitySourceOrigin(source, -8, -8);
    setBlackOutside(source, true);
    NodePtr warp = makeWarp(source, "impulse");
    ASSERT_TRUE(warp != nullptr);
    ASSERT_TRUE(setKnobValues(warp, kEdgeModeParam, { (double)(int)EdgeModeChoice::Black }));
    // With the format's boundary the warp would fade to nothing at the format's edge, where the
    // crop acts; without it the link translates every pixel.
    ASSERT_TRUE(setKnobValues(warp, kSplineWarpParamBoundaryBBox, { 0. }));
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

    // STMap's UV Alpha, on by default, reads the layer's A, so it blacks the cropped pixels as
    // the warp does. Its output also spans the UV input's format, past the warp's region of
    // definition, where the rendered layer is 0 throughout and STMap's handling of the UV input's
    // edge, not the crop, decides; a cropped pixel keeps a coordinate outside the format instead.
    NodePtr stmap = makeSTMap(source, warp, "impulse");
    ASSERT_TRUE(stmap != nullptr);
    RenderedPlane rebuilt;
    ASSERT_TRUE(renderRGBA(stmap, kFrame, &rebuilt));
    std::size_t opaque = 0;
    std::size_t cropped = 0;
    const std::function<bool(int, int)> keep = [&uv, &opaque, &cropped](int x, int y) {
        const float* p = pixelAt(uv, x, y);
        if (p[3] == 1.f) {
            ++opaque;

            return true;
        }
        if ((p[3] == 0.f) && ((p[0] < 0.f) || (p[0] > 1.f) || (p[1] < 0.f) || (p[1] > 1.f))) {
            ++cropped;

            return true;
        }

        return false;
    };
    EXPECT_EQ(0u, countMismatches(warped, rebuilt, kFrame, 0., keep, "Black crop"));
    EXPECT_GT(opaque, (std::size_t)kFrame.area() / 2);
    EXPECT_GT(cropped, 0u);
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

// The Black crop's A is 1 only for a coordinate inside the format's half-open pixel rect: a
// coordinate on its right or top edge has no pixel there, so the warp renders it black and STMap,
// reading A = 0, does too. A half-pixel translation puts the last column and row on those edges.
TEST_F(NativeSplineWarpOutputsTest, BlackCropAlphaExcludesTheFormatsUpperEdges)
{
    NodePtr source = makeSource();
    ASSERT_TRUE(source != nullptr);
    NodePtr warp = makeWarp(source, "impulse");
    ASSERT_TRUE(warp != nullptr);
    ASSERT_TRUE(setKnobValues(warp, kEdgeModeParam, { (double)(int)EdgeModeChoice::Black }));
    ASSERT_TRUE(setKnobValues(warp, kSplineWarpParamBoundaryBBox, { 0. }));
    ASSERT_TRUE(linkQuad(contextOf(warp), 20., 15., 16., -0.5, -0.5) != nullptr);

    RenderedPlane uv, warped;
    ASSERT_TRUE(renderLayer(warp, kTime, 0, kFrame, uvLayer(), &uv));
    ASSERT_TRUE(renderRGBA(warp, kFrame, &warped));
    std::size_t cropped = 0;
    for (int y = kFrame.y1; y < kFrame.y2; ++y) {
        for (int x = kFrame.x1; x < kFrame.x2; ++x) {
            const float* p = pixelAt(uv, x, y);
            const bool inside = (p[0] >= 0.f) && (p[0] < 1.f) && (p[1] >= 0.f) && (p[1] < 1.f);
            EXPECT_EQ(inside ? 1.f : 0.f, p[3]) << x << ", " << y << ": U " << p[0] << ", V " << p[1];
            if (p[3] == 0.f) {
                ++cropped;
            }
        }
    }
    const float* corner = pixelAt(uv, kFrame.x2 - 1, kFrame.y2 - 1);
    EXPECT_NEAR(1., corner[0], kCoordTolerance / kParitySourceWidth) << "the last column samples the format's right edge";
    EXPECT_NEAR(1., corner[1], kCoordTolerance / kParitySourceHeight) << "the last row samples the format's top edge";

    NodePtr stmap = makeSTMap(source, warp, "impulse");
    ASSERT_TRUE(stmap != nullptr);
    RenderedPlane rebuilt;
    ASSERT_TRUE(renderRGBA(stmap, kFrame, &rebuilt));
    EXPECT_EQ(0u, countMismatches(warped, rebuilt, kFrame, 0., [](int, int) { return true; }, "upper edges")) << cropped << " cropped pixels";
}

// With motion blur across the Black crop A follows the averaged coordinate, 0 or 1, never a
// fraction of the sub-frames inside the format, which STMap's UV Alpha would take as inside.
TEST_F(NativeSplineWarpOutputsTest, MotionBlurAlphaFollowsTheAveragedCoordinate)
{
    NodePtr source = makeSource();
    ASSERT_TRUE(source != nullptr);
    setParitySourceOrigin(source, -8, -8);
    setBlackOutside(source, true);
    NodePtr warp = makeWarp(source, "impulse");
    ASSERT_TRUE(warp != nullptr);
    ASSERT_TRUE(setKnobValues(warp, kEdgeModeParam, { (double)(int)EdgeModeChoice::Black }));
    ASSERT_TRUE(setKnobValues(warp, kSplineWarpParamBoundaryBBox, { 0. }));
    ASSERT_TRUE(linkQuad(contextOf(warp), 20., 15., 16., 6., 0.) != nullptr);
    ASSERT_TRUE(animateLinearly(warp, kSplineWarpParamAmount, kTime, { 0. }, kTime + 1., { 1. }));
    ASSERT_TRUE(setKnobValues(warp, kSplineWarpParamMotionBlur, { 3. }));
    ASSERT_TRUE(setKnobValues(warp, kSplineWarpParamShutter, { 1. }));
    ASSERT_TRUE(setKnobValue(warp, kResamplerParamShutterOffset, std::string("start")));

    SplineWarp* effect = dynamic_cast<SplineWarp*>(warp->getEffectInstance().get());
    ASSERT_TRUE(effect != NULL);
    const std::vector<double> times = effect->getRenderTimes(kTime, ViewIdx(0));
    ASSERT_GT(times.size(), 1u);

    RenderedPlane blurred;
    ASSERT_TRUE(renderLayer(warp, kTime, 0, kFrame, uvLayer(), &blurred));
    // Coordinates this close to the format's edge are left out: the float U may round onto it.
    const double edgeMargin = 1e-5;
    for (int y = kFrame.y1; y < kFrame.y2; ++y) {
        for (int x = kFrame.x1; x < kFrame.x2; ++x) {
            const float* p = pixelAt(blurred, x, y);
            EXPECT_TRUE((p[3] == 0.f) || (p[3] == 1.f)) << x << ", " << y << ": A " << p[3];
            if ((std::abs(p[0]) < edgeMargin) || (std::abs(p[0] - 1.f) < edgeMargin) || (std::abs(p[1]) < edgeMargin) || (std::abs(p[1] - 1.f) < edgeMargin)) {
                continue;
            }
            const bool inside = (p[0] >= 0.f) && (p[0] < 1.f) && (p[1] >= 0.f) && (p[1] < 1.f);
            EXPECT_EQ(inside ? 1.f : 0.f, p[3]) << x << ", " << y << ": U " << p[0] << ", V " << p[1];
        }
    }

    // Some pixels inside the format on average sample outside it at a sub-frame.
    ASSERT_TRUE(setKnobValues(warp, kSplineWarpParamMotionBlur, { 0. }));
    std::vector<bool> outsideAtASubFrame((std::size_t)kFrame.area(), false);
    for (double t : times) {
        RenderedPlane uv;
        ASSERT_TRUE(renderLayer(warp, t, 0, kFrame, uvLayer(), &uv));
        for (int y = kFrame.y1; y < kFrame.y2; ++y) {
            for (int x = kFrame.x1; x < kFrame.x2; ++x) {
                if (pixelAt(uv, x, y)[3] == 0.f) {
                    outsideAtASubFrame[(std::size_t)(y - kFrame.y1) * kFrame.width() + (x - kFrame.x1)] = true;
                }
            }
        }
    }
    std::size_t crossing = 0;
    for (int y = kFrame.y1; y < kFrame.y2; ++y) {
        for (int x = kFrame.x1; x < kFrame.x2; ++x) {
            if ((pixelAt(blurred, x, y)[3] == 1.f) && outsideAtASubFrame[(std::size_t)(y - kFrame.y1) * kFrame.width() + (x - kFrame.x1)]) {
                ++crossing;
            }
        }
    }
    EXPECT_GT(crossing, 0u) << "no pixel crosses the crop over the shutter";
}
