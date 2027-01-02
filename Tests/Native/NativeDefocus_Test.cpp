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
#include <cstddef>
#include <functional>
#include <list>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include <QString>

#include "BaseTest.h"
#include "NativeGolden.h"
#include "NativeParity.h"
#include "RenderBothWays.h"

#include "Engine/AppInstance.h"
#include "Engine/EffectInstance.h"
#include "Engine/Format.h"
#include "Engine/ImageLayerDesc.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/NodeMetadata.h"
#include "Engine/Nodes/Filter/BokehKernel.h"
#include "Engine/Nodes/Filter/Defocus.h"
#include "Engine/Nodes/Filter/DepthOfField.h"
#include "Engine/Nodes/Filter/LensAberration.h"
#include "Engine/Nodes/Filter/LensCreativeKnobs.h"
#include "Engine/Nodes/Filter/LensStages.h"
#include "Engine/Nodes/Filter/LensTable.h"
#include "Engine/Nodes/Filter/LensTableCache.h"
#include "Engine/Nodes/Filter/TracedLens.h"
#include "Engine/Nodes/Generator/Constant.h"
#include "Engine/Nodes/Image/EdgeModeKnob.h"
#include "Engine/Nodes/Image/ExtentKnobs.h"
#include "Engine/Nodes/Merge/Merge.h"
#include "Engine/Optics/FilmFormats.h"
#include "Engine/Optics/Glass.h"
#include "Engine/Optics/LensDatabase.h"
#include "Engine/Optics/Paraxial.h"
#include "Engine/Optics/Prescription.h"
#include "Engine/Optics/Trace.h"
#include "Engine/Project.h"
#include "Engine/RectI.h"
#include "Engine/ViewIdx.h"

NATRON_NAMESPACE_USING

namespace {

const double kTime = 1.;

// The window every case renders: the project format, which is the parity source's.
const RectI kWindow(0, 0, kParitySourceWidth, kParitySourceHeight);

bool
renderRGBA(const NodePtr& node,
           const RectI& window,
           RenderedPlane* plane,
           double time = kTime)
{
    std::list<ImageLayerDesc> layers;
    std::vector<RenderedPlane> planes;
    std::string error;

    layers.push_back(ImageLayerDesc::getRGBAComponents());
    const bool ok = renderNodePlanesDirect(node, time, ViewIdx(0), 0, window, layers, &planes, &error);
    EXPECT_TRUE(ok) << error;
    if (!ok || (planes.size() != 1) || (planes[0].channels.size() != 4)) {
        return false;
    }
    *plane = planes[0];

    return true;
}

// Channel c of pixel (x, y) of an RGBA plane.
float
pixelAt(const RenderedPlane& plane,
        int x,
        int y,
        int c)
{
    const RectI& w = plane.window;

    return plane.pixels[((std::size_t)(y - w.y1) * w.width() + (x - w.x1)) * 4 + c];
}

std::size_t
countDiffering(const std::vector<float>& a,
               const std::vector<float>& b)
{
    std::size_t n = 0;

    for (std::size_t i = 0; i < std::min(a.size(), b.size()); ++i) {
        if (!((a[i] == b[i]) || (std::isnan(a[i]) && std::isnan(b[i])))) {
            ++n;
        }
    }

    return n + (std::max(a.size(), b.size()) - std::min(a.size(), b.size()));
}

QString
persistentMessage(const NodePtr& node)
{
    QString message;
    int type = 0;

    // getPersistentMessage appends to its out parameter.
    node->getPersistentMessage(&message, &type, false);

    return message;
}

// The largest difference in red between a's pixels around (ax, ay) and b's around (bx, by).
double
neighbourhoodDifference(const RenderedPlane& a,
                        int ax,
                        int ay,
                        const RenderedPlane& b,
                        int bx,
                        int by,
                        int radius)
{
    double most = 0.;

    for (int dy = -radius; dy <= radius; ++dy) {
        for (int dx = -radius; dx <= radius; ++dx) {
            const float va = pixelAt(a, ax + dx, ay + dy, 0);
            const float vb = pixelAt(b, bx + dx, by + dy, 0);
            EXPECT_TRUE(std::isfinite(va) && std::isfinite(vb));
            most = std::max(most, std::fabs((double)va - (double)vb));
        }
    }

    return most;
}

GoldenVariant
goldenVariant(const std::string& name,
              bool mask,
              const std::function<bool(const GoldenGraph&)>& apply)
{
    GoldenVariant v;

    v.name = name;
    v.mask = mask;
    v.apply = apply;

    return v;
}

} // namespace

class NativeDefocusTest
    : public BaseTest {
protected:
    void SetUp() OVERRIDE
    {
        BaseTest::SetUp();
        ProjectPtr project = getApp()->getProject();

        project->reset(false, true);
        project->setAutoSetProjectFormatEnabled(true);
        project->setOrAddProjectFormat(Format(0, 0, kParitySourceWidth, kParitySourceHeight, "nativeDefocus64x48", 1.));
        // Fails harmlessly when another test opened the database first, from the same archive.
        Optics::LensDatabase::setSharedArchivePath(NATRON_TESTS_FIXTURES_DIR "/../../Gui/Resources/Optics/lenses.zmx.gz");
    }

    // A project of format width x height, before any node is made, so that the lens sees it.
    void resetFormat(int width,
                     int height)
    {
        ProjectPtr project = getApp()->getProject();

        project->reset(false, true);
        project->setAutoSetProjectFormatEnabled(true);
        project->setOrAddProjectFormat(Format(0, 0, width, height, "nativeDefocusLens", 1.));
    }

    NodePtr makeParitySource()
    {
        NodePtr source = createNodeAtMajor(getApp(), kTestPluginIDParitySource, -1);

        EXPECT_TRUE(bool(source));
        if (source) {
            setParitySourceOrigin(source, 0, 0);
        }

        return source;
    }

    // A Constant of `color` over the canonical rectangle `extent`.
    NodePtr makeConstant(const RectI& extent,
                         const std::vector<double>& color)
    {
        NodePtr constant = createNode(QString::fromUtf8(PLUGINID_NATRON_CONSTANT), PLUGIN_MAJOR_NATRON_CONSTANT);

        EXPECT_TRUE(bool(constant));
        if (constant) {
            EXPECT_TRUE(setKnobValue(constant, kNativeGeneratorParamExtent, std::string(kNativeGeneratorExtentSize)));
            EXPECT_TRUE(setKnobValues(constant, kNativeGeneratorParamBottomLeft, { (double)extent.x1, (double)extent.y1 }));
            EXPECT_TRUE(setKnobValues(constant, kNativeGeneratorParamSize, { (double)extent.width(), (double)extent.height() }));
            EXPECT_TRUE(setKnobValues(constant, kConstantParamColor, color));
        }

        return constant;
    }

    // A black image of the project format with `box` of `color` over it.
    NodePtr makeBoxOverBlack(const RectI& box,
                             const std::vector<double>& color)
    {
        NodePtr black = makeConstant(kWindow, { 0., 0., 0., 0. });
        NodePtr inside = makeConstant(box, color);
        setBlackOutside(inside, true);
        NodePtr merge = createNode(QString::fromUtf8(PLUGINID_NATRON_NATIVE_MERGE), PLUGIN_MAJOR_NATRON_NATIVE_MERGE);

        EXPECT_TRUE(bool(black) && bool(inside) && bool(merge));
        if (!black || !inside || !merge) {
            return NodePtr();
        }
        EXPECT_TRUE(setKnobValue(merge, kNativeMergeParamOperation, std::string("over")));
        connectNodes(black, merge, 0, true);
        connectNodes(inside, merge, 1, true);

        return merge;
    }

    // A Defocus of `source` at `size`, its Kernel `kernel` when there is one.
    NodePtr makeDefocus(const NodePtr& source,
                        const NodePtr& kernel,
                        double size)
    {
        NodePtr defocus = createNode(QString::fromUtf8(PLUGINID_NATRON_DEFOCUS), PLUGIN_MAJOR_NATRON_DEFOCUS);

        EXPECT_TRUE(bool(defocus));
        if (!defocus) {
            return defocus;
        }
        if (source) {
            connectNodes(source, defocus, kDefocusInputSource, true);
        }
        if (kernel) {
            connectNodes(kernel, defocus, kDefocusInputKernel, true);
        }
        EXPECT_TRUE(setKnobValues(defocus, kDefocusParamSize, { size }));

        return defocus;
    }

    // A Defocus of `source` at `size` through the database lens `lens`, traced at Draft quality.
    NodePtr makeTracedDefocus(const NodePtr& source,
                              double size,
                              const std::string& lens)
    {
        NodePtr defocus = makeDefocus(source, NodePtr(), size);

        if (defocus) {
            EXPECT_TRUE(setKnobValue(defocus, "lensModel", std::string("database")));
            EXPECT_TRUE(setKnobValue(defocus, "lens", lens));
            EXPECT_TRUE(setKnobValue(defocus, kDefocusParamLensQuality, std::string(kDefocusParamLensQualityDraft)));
        }

        return defocus;
    }

    static DefocusParams paramsOf(const NodePtr& node)
    {
        const Defocus* effect = dynamic_cast<const Defocus*>(node->getEffectInstance().get());

        EXPECT_TRUE(effect != nullptr);

        return effect ? effect->getParams(kTime, ViewIdx(0)) : DefocusParams();
    }

    // The width in canonical pixels of the format node renders.
    static double formatWidthOf(const NodePtr& node)
    {
        NodeMetadataConstPtr metadata = node->getEffectInstance()->getRenderMetadata(kTime, ViewIdx(0));

        EXPECT_TRUE(bool(metadata));
        if (!metadata) {
            return 0.;
        }
        const double par = metadata->getPixelAspectRatio(-1);

        return (double)metadata->getOutputFormat().width() * ((par > 0.) ? par : 1.);
    }

    // The kernel a white pixel at (cx, cy) spreads into, compared with expected's weights.
    void expectPointSpreadsInto(const NodePtr& defocus,
                                int cx,
                                int cy,
                                const BokehKernel& expected)
    {
        RenderedPlane actual;
        ASSERT_TRUE(renderRGBA(defocus, kWindow, &actual));
        ASSERT_FALSE(expected.isIdentity());
        double worst = 0.;
        for (int y = kWindow.y1; y < kWindow.y2; ++y) {
            for (int x = kWindow.x1; x < kWindow.x2; ++x) {
                const double weight = expected.at(x - cx, y - cy);
                for (int c = 0; c < 4; ++c) {
                    worst = std::max(worst, std::fabs((double)pixelAt(actual, x, y, c) - weight));
                }
            }
        }
        EXPECT_LE(worst, 1e-6);
    }
};

// Below half a pixel of radius the node is an identity: the source bit for bit.
TEST_F(NativeDefocusTest, SizeZeroIsBitIdentical)
{
    NodePtr source = makeParitySource();
    ASSERT_TRUE(bool(source));
    RenderedPlane expected;
    ASSERT_TRUE(renderRGBA(source, kWindow, &expected));
    for (double size : { 0., 0.9 }) {
        NodePtr defocus = makeDefocus(source, NodePtr(), size);
        ASSERT_TRUE(bool(defocus));
        RenderedPlane actual;
        ASSERT_TRUE(renderRGBA(defocus, kWindow, &actual));
        EXPECT_EQ(0u, countDiffering(expected.pixels, actual.pixels)) << "size " << size;
    }
}

// A single white pixel spreads into the kernel's own shape and weights, for the disc and a
// rotated, part-rounded aperture.
TEST_F(NativeDefocusTest, PointSourceReproducesKernel)
{
    const int cx = 32;
    const int cy = 24;
    NodePtr point = makeBoxOverBlack(RectI(cx, cy, cx + 1, cy + 1), { 1., 1., 1., 1. });
    ASSERT_TRUE(bool(point));

    NodePtr disc = makeDefocus(point, NodePtr(), 15.);
    ASSERT_TRUE(bool(disc));
    expectPointSpreadsInto(disc, cx, cy, BokehKernel::shaped(BokehShapeParams(), 7.5, 7.5));

    NodePtr blades = makeDefocus(point, NodePtr(), 19.);
    ASSERT_TRUE(bool(blades));
    ASSERT_TRUE(setKnobValue(blades, kDefocusParamKernelType, std::string(kDefocusParamKernelTypeBlades)));
    ASSERT_TRUE(setKnobValues(blades, kDefocusParamBlades, { 5. }));
    ASSERT_TRUE(setKnobValues(blades, kDefocusParamRotation, { 20. }));
    ASSERT_TRUE(setKnobValues(blades, kDefocusParamRoundness, { 0.25 }));
    ASSERT_TRUE(setKnobValues(blades, kDefocusParamAspectRatio, { 1.5 }));
    BokehShapeParams shape;
    shape.shape = BokehShape::Blades;
    shape.blades = 5;
    shape.rotation = 20.;
    shape.roundness = 0.25;
    expectPointSpreadsInto(blades, cx, cy, BokehKernel::shaped(shape, 19. * 1.5 / 2., 19. / 2.));
}

// A constant input stays constant, with and without the highlight boost.
TEST_F(NativeDefocusTest, ConstantIsPreserved)
{
    const double color[4] = { 0.3, 0.6, 2.5, 1. };
    // Well beyond the window, so that no kernel reaches the black outside the input.
    NodePtr constant = makeConstant(RectI(-64, -64, 128, 112), { color[0], color[1], color[2], color[3] });
    NodePtr defocus = makeDefocus(constant, NodePtr(), 21.);
    ASSERT_TRUE(bool(constant) && bool(defocus));
    ASSERT_TRUE(setKnobValue(defocus, kDefocusParamKernelType, std::string(kDefocusParamKernelTypeBlades)));

    for (double gain : { 1., 8. }) {
        ASSERT_TRUE(setKnobValues(defocus, kDefocusParamHighlightGain, { gain }));
        ASSERT_TRUE(setKnobValues(defocus, kDefocusParamHighlightThreshold, { 0.5 }));
        RenderedPlane actual;
        ASSERT_TRUE(renderRGBA(defocus, kWindow, &actual));
        double worst = 0.;
        for (std::size_t i = 0; i < actual.pixels.size(); ++i) {
            worst = std::max(worst, std::fabs((double)actual.pixels[i] - color[i % 4]) / std::max(1., color[i % 4]));
        }
        // The boost's round trip through the gather is exact only up to float rounding.
        EXPECT_LE(worst, (gain == 1.) ? 1e-6 : 1e-5) << "gain " << gain;
    }
}

// A bright pixel spreads too thin to show without the boost, and blooms into a visible disc with
// it.
TEST_F(NativeDefocusTest, HighlightBoostGrowsDisc)
{
    const int cx = 32;
    const int cy = 24;
    NodePtr point = makeBoxOverBlack(RectI(cx, cy, cx + 1, cy + 1), { 20., 20., 20., 1. });
    NodePtr defocus = makeDefocus(point, NodePtr(), 16.);
    ASSERT_TRUE(bool(point) && bool(defocus));

    const auto countBright = [&](RenderedPlane* plane) {
        std::size_t n = 0;
        for (int y = kWindow.y1; y < kWindow.y2; ++y) {
            for (int x = kWindow.x1; x < kWindow.x2; ++x) {
                if (pixelAt(*plane, x, y, 0) > 0.5f) {
                    ++n;
                }
            }
        }

        return n;
    };
    RenderedPlane plain;
    ASSERT_TRUE(renderRGBA(defocus, kWindow, &plain));
    EXPECT_EQ(0u, countBright(&plain));

    ASSERT_TRUE(setKnobValues(defocus, kDefocusParamHighlightThreshold, { 1. }));
    ASSERT_TRUE(setKnobValues(defocus, kDefocusParamHighlightGain, { 10. }));
    RenderedPlane boosted;
    ASSERT_TRUE(renderRGBA(defocus, kWindow, &boosted));
    // About the disc of radius 8, 201 pixels.
    const std::size_t bright = countBright(&boosted);
    EXPECT_GE(bright, 150u);
    EXPECT_LE(bright, 260u);
    EXPECT_GT(pixelAt(boosted, cx, cy, 0), 0.5f);
    EXPECT_GT(pixelAt(boosted, cx + 6, cy, 0), 0.5f);
    EXPECT_GT(pixelAt(boosted, cx, cy - 6, 0), 0.5f);
    EXPECT_EQ(0.f, pixelAt(boosted, cx + 10, cy, 0));
}

// The Image kernel is the Kernel input's channel over its region of definition: a white square
// spreads a point into the square kernel fromImage() gives.
TEST_F(NativeDefocusTest, ImageKernelFromKernelInput)
{
    const int cx = 32;
    const int cy = 24;
    NodePtr point = makeBoxOverBlack(RectI(cx, cy, cx + 1, cy + 1), { 1., 1., 1., 1. });
    NodePtr square = makeConstant(RectI(5, 9, 13, 13), { 1., 1., 1., 1. });
    NodePtr defocus = makeDefocus(point, square, 12.);
    ASSERT_TRUE(bool(point) && bool(square) && bool(defocus));
    ASSERT_TRUE(setKnobValue(defocus, kDefocusParamKernelType, std::string(kDefocusParamKernelTypeImage)));

    const std::vector<float> values(8 * 4, 1.f);
    bool empty = true;
    const BokehKernel expected = BokehKernel::fromImage(values.data(), 8, 4, 6., 6., &empty);
    EXPECT_FALSE(empty);
    expectPointSpreadsInto(defocus, cx, cy, expected);
    EXPECT_TRUE(persistentMessage(defocus).isEmpty()) << persistentMessage(defocus).toStdString();
}

// An Image kernel whose channel is black leaves the image unchanged, with a warning.
TEST_F(NativeDefocusTest, BlackKernelImageIsIdentityWithWarning)
{
    NodePtr source = makeParitySource();
    NodePtr black = makeConstant(RectI(0, 0, 16, 16), { 1., 1., 1., 0. });
    NodePtr defocus = makeDefocus(source, black, 10.);
    ASSERT_TRUE(bool(source) && bool(black) && bool(defocus));
    ASSERT_TRUE(setKnobValue(defocus, kDefocusParamKernelType, std::string(kDefocusParamKernelTypeImage)));

    RenderedPlane expected, actual;
    ASSERT_TRUE(renderRGBA(source, kWindow, &expected));
    ASSERT_TRUE(renderRGBA(defocus, kWindow, &actual));
    EXPECT_EQ(0u, countDiffering(expected.pixels, actual.pixels));
    EXPECT_EQ(QString::fromUtf8(Defocus::kernelEmptyMessage().c_str()), persistentMessage(defocus));
}

// An Image kernel with no Kernel input leaves the image unchanged and warns; connecting one takes
// the warning back.
TEST_F(NativeDefocusTest, DisconnectedKernelIsIdentityWithWarning)
{
    NodePtr source = makeParitySource();
    ASSERT_TRUE(bool(source));
    NodePtr defocus = createNode(QString::fromUtf8(PLUGINID_NATRON_DEFOCUS), PLUGIN_MAJOR_NATRON_DEFOCUS);
    ASSERT_TRUE(bool(defocus));
    ASSERT_TRUE(setKnobValue(defocus, kDefocusParamKernelType, std::string(kDefocusParamKernelTypeImage)));
    connectNodes(source, defocus, kDefocusInputSource, true);

    RenderedPlane expected, actual;
    ASSERT_TRUE(renderRGBA(source, kWindow, &expected));
    ASSERT_TRUE(renderRGBA(defocus, kWindow, &actual));
    EXPECT_EQ(0u, countDiffering(expected.pixels, actual.pixels));
    EXPECT_EQ(QString::fromUtf8(Defocus::kernelNotConnectedMessage().c_str()), persistentMessage(defocus));

    NodePtr kernel = makeConstant(RectI(0, 0, 8, 8), { 1., 1., 1., 1. });
    ASSERT_TRUE(bool(kernel));
    connectNodes(kernel, defocus, kDefocusInputKernel, true);
    EXPECT_TRUE(persistentMessage(defocus).isEmpty()) << persistentMessage(defocus).toStdString();
}

// The Aperture input's map is the kernel's transmission: a white one changes nothing, a red one
// passes red alone, a black one blocks all the light, and the Rotation turns it.
TEST_F(NativeDefocusTest, ApertureMapShapesTheKernel)
{
    const int cx = 32;
    const int cy = 24;
    NodePtr point = makeBoxOverBlack(RectI(cx, cy, cx + 1, cy + 1), { 1., 1., 1., 1. });
    ASSERT_TRUE(bool(point));
    const BokehKernel disc = BokehKernel::shaped(BokehShapeParams(), 7.5, 7.5);

    // Nothing connected is the plain disc.
    NodePtr plain = makeDefocus(point, NodePtr(), 15.);
    ASSERT_TRUE(bool(plain));
    expectPointSpreadsInto(plain, cx, cy, disc);

    // A white map, fitted to contain the iris, passes all the light.
    NodePtr white = makeConstant(RectI(0, 0, 16, 16), { 1., 1., 1., 1. });
    NodePtr whiteDefocus = makeDefocus(point, NodePtr(), 15.);
    ASSERT_TRUE(bool(white) && bool(whiteDefocus));
    connectNodes(white, whiteDefocus, kDefocusInputAperture, true);
    expectPointSpreadsInto(whiteDefocus, cx, cy, disc);

    // A red-only map gives the red channel the disc and the others nothing.
    NodePtr red = makeConstant(RectI(0, 0, 16, 16), { 1., 0., 0., 1. });
    NodePtr redDefocus = makeDefocus(point, NodePtr(), 15.);
    ASSERT_TRUE(bool(red) && bool(redDefocus));
    connectNodes(red, redDefocus, kDefocusInputAperture, true);
    RenderedPlane redPlane;
    ASSERT_TRUE(renderRGBA(redDefocus, kWindow, &redPlane));
    double worstRed = 0.;
    double worstAlpha = 0.;
    double mostOther = 0.;
    for (int y = kWindow.y1; y < kWindow.y2; ++y) {
        for (int x = kWindow.x1; x < kWindow.x2; ++x) {
            worstRed = std::max(worstRed, std::fabs((double)pixelAt(redPlane, x, y, 0) - disc.at(x - cx, y - cy)));
            worstAlpha = std::max(worstAlpha, std::fabs((double)pixelAt(redPlane, x, y, 3) - disc.at(x - cx, y - cy)));
            mostOther = std::max(mostOther, std::max(std::fabs((double)pixelAt(redPlane, x, y, 1)), std::fabs((double)pixelAt(redPlane, x, y, 2))));
        }
    }
    // The red kernel is the open map's plain disc; alpha reads the mean, a textured kernel, which is
    // rounded to levels of 1/kTextureLevels of its peak.
    double peak = 0.;
    for (int dy = -9; dy <= 9; ++dy) {
        for (int dx = -9; dx <= 9; ++dx) {
            peak = std::max(peak, (double)disc.at(dx, dy));
        }
    }
    EXPECT_LE(worstRed, 1e-6);
    EXPECT_LE(worstAlpha, peak / BokehKernel::kTextureLevels);
    EXPECT_EQ(0., mostOther);
}

// A black map blocks all the light: the output is the source, with an error.
TEST_F(NativeDefocusTest, BlackApertureMapIsIdentityWithError)
{
    NodePtr source = makeParitySource();
    NodePtr black = makeConstant(RectI(0, 0, 16, 16), { 0., 0., 0., 1. });
    NodePtr defocus = makeDefocus(source, NodePtr(), 10.);
    ASSERT_TRUE(bool(source) && bool(black) && bool(defocus));
    connectNodes(black, defocus, kDefocusInputAperture, true);

    RenderedPlane expected, actual;
    ASSERT_TRUE(renderRGBA(source, kWindow, &expected));
    ASSERT_TRUE(renderRGBA(defocus, kWindow, &actual));
    EXPECT_EQ(0u, countDiffering(expected.pixels, actual.pixels));
    EXPECT_EQ(QString::fromUtf8(Defocus::apertureBlocksAllMessage().c_str()), persistentMessage(defocus));
}

// The Rotation turns the map with the blades: a wide slot at 90 degrees is the same slot on its side.
TEST_F(NativeDefocusTest, RotationTurnsTheApertureMap)
{
    const int cx = 32;
    const int cy = 24;
    NodePtr point = makeBoxOverBlack(RectI(cx, cy, cx + 1, cy + 1), { 1., 1., 1., 1. });
    NodePtr slot = makeConstant(RectI(0, 0, 16, 8), { 1., 1., 1., 1. });
    NodePtr upright = makeDefocus(point, NodePtr(), 20.);
    NodePtr turned = makeDefocus(point, NodePtr(), 20.);
    ASSERT_TRUE(bool(point) && bool(slot) && bool(upright) && bool(turned));
    connectNodes(slot, upright, kDefocusInputAperture, true);
    connectNodes(slot, turned, kDefocusInputAperture, true);
    ASSERT_TRUE(setKnobValues(turned, kDefocusParamRotation, { 90. }));

    RenderedPlane a, b;
    ASSERT_TRUE(renderRGBA(upright, kWindow, &a));
    ASSERT_TRUE(renderRGBA(turned, kWindow, &b));
    double transposed = 0.;
    double moved = 0.;
    for (int dy = -9; dy <= 9; ++dy) {
        for (int dx = -9; dx <= 9; ++dx) {
            const double v = pixelAt(a, cx + dx, cy + dy, 1);
            transposed = std::max(transposed, std::fabs((double)pixelAt(b, cx + dy, cy + dx, 1) - v));
            moved = std::max(moved, std::fabs((double)pixelAt(b, cx + dx, cy + dy, 1) - v));
        }
    }
    EXPECT_LE(transposed, 1e-5);
    EXPECT_GT(moved, 1e-3);
}

// A changed map is another kernel in the cache, an identical one the same.
TEST_F(NativeDefocusTest, ApertureMapIsPartOfTheCacheKey)
{
    const int n = 8;
    std::vector<float> pixels((std::size_t)n * n * 3);
    for (std::size_t i = 0; i < pixels.size(); ++i) {
        pixels[i] = 0.2f + 0.05f * (float)(i % 13);
    }
    const Optics::ApertureParams p;
    const std::shared_ptr<const BokehApertureMap> first = BokehApertureMap::make(p, pixels.data(), n, n, 3);
    const std::shared_ptr<const BokehApertureMap> same = BokehApertureMap::make(p, pixels.data(), n, n, 3);
    pixels[5] += 0.4f;
    const std::shared_ptr<const BokehApertureMap> changed = BokehApertureMap::make(p, pixels.data(), n, n, 3);
    ASSERT_TRUE(bool(first) && bool(same) && bool(changed));

    BokehRunCache cache;
    BokehShapeParams shape;
    shape.mask = first;
    const BokehRunCache::Runs a = cache.runs(shape, 7.5, 7.5);
    shape.mask = same;
    const BokehRunCache::Runs b = cache.runs(shape, 7.5, 7.5);
    shape.mask = changed;
    const BokehRunCache::Runs c = cache.runs(shape, 7.5, 7.5);
    EXPECT_EQ(a.get(), b.get());
    EXPECT_NE(a.get(), c.get());
}

// A pixel does not depend on the window it is rendered in: sub-windows match the full render.
TEST_F(NativeDefocusTest, RegionIndependence)
{
    NodePtr source = makeParitySource();
    NodePtr defocus = makeDefocus(source, NodePtr(), 13.);
    ASSERT_TRUE(bool(source) && bool(defocus));
    ASSERT_TRUE(setKnobValue(defocus, kDefocusParamKernelType, std::string(kDefocusParamKernelTypeBlades)));
    ASSERT_TRUE(setKnobValues(defocus, kDefocusParamHighlightGain, { 3. }));
    ASSERT_TRUE(setKnobValues(defocus, kDefocusParamHighlightThreshold, { 0.4 }));

    RenderedPlane full;
    ASSERT_TRUE(renderRGBA(defocus, kWindow, &full));
    const RectI windows[] = { RectI(10, 7, 37, 29), RectI(0, 0, 9, 48), RectI(50, 40, 64, 48), RectI(31, 23, 32, 24) };
    for (const RectI& window : windows) {
        RenderedPlane part;
        ASSERT_TRUE(renderRGBA(defocus, window, &part));
        std::size_t differing = 0;
        for (int y = window.y1; y < window.y2; ++y) {
            for (int x = window.x1; x < window.x2; ++x) {
                for (int c = 0; c < 4; ++c) {
                    if (pixelAt(part, x, y, c) != pixelAt(full, x, y, c)) {
                        ++differing;
                    }
                }
            }
        }
        EXPECT_EQ(0u, differing) << window.x1 << "," << window.y1 << " " << window.x2 << "," << window.y2;
    }
}

// The clip LensAberration gives pixel (x, y)'s cell for lens over the project format at scale 1.
BokehClip
lensClipAt(const LensAberrationParams& lens,
           int x,
           int y)
{
    const LensAberration aberration(lens, kWindow, 1., 1., 1.);

    return aberration.clip(aberration.cellColumn(x), aberration.cellRow(y));
}

// The centre cell's point spreads into the unclipped disc; a corner cell's into the disc clipped
// by a second aperture offset towards the frame's centre, squeezed with the kernel's aspect.
TEST_F(NativeDefocusTest, CatEyeClipsTowardsTheCentre)
{
    LensAberrationParams lens;
    lens.catEye = 1.;
    for (double aspect : { 1., 0.5 }) {
        // The centre, and a corner whose spread stays inside its cell.
        const int points[2][2] = { { 32, 24 }, { 6, 3 } };
        for (const auto& point : points) {
            NodePtr source = makeBoxOverBlack(RectI(point[0], point[1], point[0] + 1, point[1] + 1), { 1., 1., 1., 1. });
            NodePtr defocus = makeDefocus(source, NodePtr(), 7.);
            ASSERT_TRUE(bool(source) && bool(defocus));
            ASSERT_TRUE(setKnobValues(defocus, kBokehParamCatEye, { lens.catEye }));
            ASSERT_TRUE(setKnobValues(defocus, kDefocusParamAspectRatio, { aspect }));
            BokehShapeParams shape;
            shape.clip = lensClipAt(lens, point[0], point[1]);
            EXPECT_EQ(point[0] == 32, shape.clip == BokehClip());
            expectPointSpreadsInto(defocus, point[0], point[1], BokehKernel::gatherKernel(shape, 3.5 * aspect, 3.5));
        }
    }
}

// The tangential cat-eye clips a corner across the radius, not towards the centre.
TEST_F(NativeDefocusTest, CatEyeSwirls)
{
    LensAberrationParams lens;
    lens.catEye = 0.6;
    lens.catEyeOrientation = CatEyeOrientation::Tangential;
    NodePtr source = makeBoxOverBlack(RectI(6, 3, 7, 4), { 1., 1., 1., 1. });
    NodePtr defocus = makeDefocus(source, NodePtr(), 7.);
    ASSERT_TRUE(bool(source) && bool(defocus));
    ASSERT_TRUE(setKnobValues(defocus, kBokehParamCatEye, { lens.catEye }));
    ASSERT_TRUE(setKnobValue(defocus, kBokehParamCatEyeOrientation, std::string(kBokehParamCatEyeOrientationTangential)));
    BokehShapeParams shape;
    shape.clip = lensClipAt(lens, 6, 3);
    LensAberrationParams radial = lens;
    radial.catEyeOrientation = CatEyeOrientation::Radial;
    ASSERT_TRUE(shape.clip != lensClipAt(radial, 6, 3));
    expectPointSpreadsInto(defocus, 6, 3, BokehKernel::gatherKernel(shape, 3.5, 3.5));
}

// With Cat Eye Start the cut begins at that distance from the centre and grows to Cat Eye at the corners: a
// point of the left edge cells, 0.8 of the way out, stays a round disc under a start of 0.9, and a start of 0.5
// cuts it by a quarter of what no start does. Start 0 is the cat-eye without a start radius.
TEST_F(NativeDefocusTest, CatEyeStartLeavesTheInnerFieldRound)
{
    LensAberrationParams lens;
    lens.catEye = 1.;
    const BokehClip whole = lensClipAt(lens, 12, 24);
    ASSERT_TRUE(whole != BokehClip());

    lens.catEyeStart = 0.9;
    EXPECT_TRUE(lensClipAt(lens, 12, 24) == BokehClip());
    EXPECT_TRUE(lensClipAt(lens, 6, 3) != BokehClip()) << "the corner is past the start";

    lens.catEyeStart = 0.5;
    const BokehClip partial = lensClipAt(lens, 12, 24);
    EXPECT_NEAR(whole.offsetX * 0.6, partial.offsetX, 1e-12);

    NodePtr source = makeBoxOverBlack(RectI(12, 24, 13, 25), { 1., 1., 1., 1. });
    NodePtr defocus = makeDefocus(source, NodePtr(), 7.);
    ASSERT_TRUE(bool(source) && bool(defocus));
    ASSERT_TRUE(setKnobValues(defocus, kBokehParamCatEye, { 1. }));
    ASSERT_TRUE(setKnobValues(defocus, kBokehParamCatEyeStart, { 0. }));
    BokehShapeParams clipped;
    clipped.clip = whole;
    expectPointSpreadsInto(defocus, 12, 24, BokehKernel::gatherKernel(clipped, 3.5, 3.5));
    ASSERT_TRUE(setKnobValues(defocus, kBokehParamCatEyeStart, { 0.9 }));
    expectPointSpreadsInto(defocus, 12, 24, BokehKernel::gatherKernel(BokehShapeParams(), 3.5, 3.5));
}

// Chromatic aberration scales each colour channel's kernel on its own; the alpha keeps green's.
TEST_F(NativeDefocusTest, ChromaticAberrationScalesEachChannel)
{
    const int cx = 32;
    const int cy = 24;
    NodePtr source = makeBoxOverBlack(RectI(cx, cy, cx + 1, cy + 1), { 1., 1., 1., 1. });
    NodePtr defocus = makeDefocus(source, NodePtr(), 8.);
    ASSERT_TRUE(bool(source) && bool(defocus));
    ASSERT_TRUE(setKnobValues(defocus, kBokehParamChromaticAberration, { 0.5 }));
    // The default offsets: red grows by half, blue shrinks by half.
    const double radius[4] = { 6., 4., 2., 4. };
    RenderedPlane actual;
    ASSERT_TRUE(renderRGBA(defocus, kWindow, &actual));
    for (int c = 0; c < 4; ++c) {
        const BokehKernel expected = BokehKernel::gatherKernel(BokehShapeParams(), radius[c], radius[c]);
        double worst = 0.;
        for (int y = kWindow.y1; y < kWindow.y2; ++y) {
            for (int x = kWindow.x1; x < kWindow.x2; ++x) {
                worst = std::max(worst, std::fabs((double)pixelAt(actual, x, y, c) - expected.at(x - cx, y - cy)));
            }
        }
        EXPECT_LE(worst, 1e-6) << "channel " << c;
    }
}

// The cells are the format's, so that any window renders the full render's pixels.
TEST_F(NativeDefocusTest, LensRegionIndependence)
{
    NodePtr source = makeParitySource();
    NodePtr defocus = makeDefocus(source, NodePtr(), 13.);
    ASSERT_TRUE(bool(source) && bool(defocus));
    ASSERT_TRUE(setKnobValues(defocus, kBokehParamCatEye, { 0.8 }));
    ASSERT_TRUE(setKnobValues(defocus, kBokehParamChromaticAberration, { 0.3 }));
    ASSERT_TRUE(setKnobValues(defocus, kBokehParamSphericalAberration, { 0.5 }));

    RenderedPlane full;
    ASSERT_TRUE(renderRGBA(defocus, kWindow, &full));
    const RectI windows[] = { RectI(10, 7, 37, 29), RectI(0, 0, 9, 48), RectI(50, 40, 64, 48), RectI(15, 7, 17, 9) };
    for (const RectI& window : windows) {
        RenderedPlane part;
        ASSERT_TRUE(renderRGBA(defocus, window, &part));
        std::size_t differing = 0;
        for (int y = window.y1; y < window.y2; ++y) {
            for (int x = window.x1; x < window.x2; ++x) {
                for (int c = 0; c < 4; ++c) {
                    if (pixelAt(part, x, y, c) != pixelAt(full, x, y, c)) {
                        ++differing;
                    }
                }
            }
        }
        EXPECT_EQ(0u, differing) << window.x1 << "," << window.y1 << " " << window.x2 << "," << window.y2;
    }
}

// Regression fixtures: the parity source defocused by each kernel type and lens aberration, the
// Image kernel being another parity source.
TEST_F(NativeDefocusTest, Golden)
{
    GoldenNodeSpec spec;
    spec.name = "Defocus";
    spec.pluginID = PLUGINID_NATRON_DEFOCUS;
    spec.major = PLUGIN_MAJOR_NATRON_DEFOCUS;
    spec.maskInput = "Mask";
    spec.extraInputs.push_back("Kernel");

    const std::function<bool(const GoldenGraph&)> sized = [](const GoldenGraph& g) {
        return setKnobValues(g.node, kDefocusParamSize, { 9. });
    };
    std::vector<GoldenVariant> v;
    v.push_back(goldenVariant("default", false, sized));
    v.push_back(goldenVariant("blades", false, [sized](const GoldenGraph& g) {
        return sized(g) && setKnobValue(g.node, kDefocusParamKernelType, std::string(kDefocusParamKernelTypeBlades))
            && setKnobValues(g.node, kDefocusParamBlades, { 5. }) && setKnobValues(g.node, kDefocusParamRotation, { 30. })
            && setKnobValues(g.node, kDefocusParamRoundness, { 0.3 }) && setKnobValues(g.node, kDefocusParamAspectRatio, { 1.4 });
    }));
    v.push_back(goldenVariant("boost", false, [sized](const GoldenGraph& g) {
        return sized(g) && setKnobValues(g.node, kDefocusParamHighlightThreshold, { 0.5 }) && setKnobValues(g.node, kDefocusParamHighlightGain, { 6. });
    }));
    v.push_back(goldenVariant("image", false, [sized](const GoldenGraph& g) {
        return sized(g) && setKnobValue(g.node, kDefocusParamKernelType, std::string(kDefocusParamKernelTypeImage));
    }));
    v.push_back(goldenVariant("catEye", false, [sized](const GoldenGraph& g) {
        return sized(g) && setKnobValues(g.node, kBokehParamCatEye, { 1. });
    }));
    v.push_back(goldenVariant("swirl", false, [sized](const GoldenGraph& g) {
        return sized(g) && setKnobValues(g.node, kBokehParamCatEye, { 0.6 })
            && setKnobValue(g.node, kBokehParamCatEyeOrientation, std::string(kBokehParamCatEyeOrientationTangential));
    }));
    v.push_back(goldenVariant("chromaticAnamorphic", false, [sized](const GoldenGraph& g) {
        return sized(g) && setKnobValues(g.node, kBokehParamChromaticAberration, { 0.5 }) && setKnobValues(g.node, kDefocusParamAspectRatio, { 0.5 });
    }));
    v.push_back(goldenVariant("lensTextured", false, [sized](const GoldenGraph& g) {
        return sized(g) && setKnobValues(g.node, kBokehParamCatEye, { 0.8 }) && setKnobValues(g.node, kBokehParamChromaticAberration, { 0.3 })
            && setKnobValues(g.node, kBokehParamSphericalAberration, { 0.5 }) && setKnobValues(g.node, kDefocusParamHighlightThreshold, { 1. })
            && setKnobValues(g.node, kDefocusParamHighlightGain, { 4. });
    }));
    v.push_back(goldenVariant("maskmix", true, [sized](const GoldenGraph& g) {
        return sized(g) && setKnobValues(g.node, kOfxMixParamName, { 0.5 }) && setKnobValues(g.node, kOfxMaskInvertParamName, { 1. });
    }));
    runGoldenCases(getApp(), spec, v);
}

// Regression fixtures for traced lenses, on the parity source: the 50 mm Double-Gauss, the 100 mm
// Petzval traced per channel and the Double-Gauss with every image stage at 1, each at f/2 focused
// at 10 m with a point at infinity behind the focus. Only the colour output at render scale 1 is
// kept, plus the Double-Gauss at 0.5, since each case's planes go to the fixtures as they are.
TEST_F(NativeDefocusTest, GoldenTracedLens)
{
    GpuPlacementOffGuard cpuOnly;

    struct TracedCase {
        std::string name;
        std::string lens;
        double focalLength;
        bool colour;
        bool stages;
        bool halfScale;
    };
    const TracedCase cases[] = {
        { "dgauss50", "Classic Designs/dgauss50", 50., false, false, true },
        { "petzval100Colour", "Classic Designs/petzval100", 100., true, false, false },
        { "dgauss50Stages", "Classic Designs/dgauss50", 50., false, true, false },
    };

    for (const TracedCase& c : cases) {
        SCOPED_TRACE(c.name);
        resetFormat(kGoldenWidth, kGoldenHeight);
        NodePtr source = makeParitySource();
        ASSERT_TRUE(bool(source));
        setParitySourceNoise(source, true);
        NodePtr defocus = makeTracedDefocus(source, 9., c.lens);
        ASSERT_TRUE(bool(defocus));
        ASSERT_TRUE(setKnobValues(defocus, kDefocusParamFocalLength, { c.focalLength }));
        ASSERT_TRUE(setKnobValues(defocus, kDefocusParamFStop, { 2. }));
        ASSERT_TRUE(setKnobValues(defocus, kDefocusParamFilmBackWidth, { 32. }));
        ASSERT_TRUE(setKnobValues(defocus, kDefocusParamFocusDistance, { 10. }));
        ASSERT_TRUE(setKnobValues(defocus, kTracedLensParamColour, { c.colour ? 1. : 0. }));
        if (c.stages) {
            ASSERT_TRUE(setKnobValues(defocus, kTracedLensParamDistortion, { 1. }));
            ASSERT_TRUE(setKnobValues(defocus, kTracedLensParamBreathing, { 1., 1. }));
            ASSERT_TRUE(setKnobValues(defocus, kTracedLensParamLateralCA, { 1. }));
            ASSERT_TRUE(setKnobValues(defocus, kTracedLensParamVignetting, { 1. }));
            ASSERT_TRUE(setKnobValues(defocus, kTracedLensParamVignettingSpread, { 1. }));
        }

        checkGolden(defocus, "Defocus", "Defocus_traced_" + c.name + "_rgba_s1", 0);
        EXPECT_TRUE(persistentMessage(defocus).isEmpty()) << persistentMessage(defocus).toStdString();
        if (c.halfScale) {
            checkGolden(defocus, "Defocus", "Defocus_traced_" + c.name + "_rgba_s05", 1);
        }
    }
}

// A constant filling the window keeps its value up to the border under Stretch, and darkens there
// under Black, where the bokeh reaches past the image.
TEST_F(NativeDefocusTest, EdgeModeDecidesTheBorder)
{
    const double color[4] = { 0.3, 0.6, 0.9, 1. };
    NodePtr constant = makeConstant(kWindow, { color[0], color[1], color[2], color[3] });
    NodePtr defocus = makeDefocus(constant, NodePtr(), 9.);
    ASSERT_TRUE(bool(constant) && bool(defocus));

    ASSERT_TRUE(setKnobValue(defocus, kEdgeModeParam, std::string("stretch")));
    RenderedPlane stretched;
    ASSERT_TRUE(renderRGBA(defocus, kWindow, &stretched));
    double worst = 0.;
    for (std::size_t i = 0; i < stretched.pixels.size(); ++i) {
        worst = std::max(worst, std::fabs((double)stretched.pixels[i] - color[i % 4]));
    }
    EXPECT_LE(worst, 1e-5);

    ASSERT_TRUE(setKnobValue(defocus, kEdgeModeParam, std::string("black")));
    RenderedPlane black;
    ASSERT_TRUE(renderRGBA(defocus, kWindow, &black));
    EXPECT_LT(pixelAt(black, kWindow.x1, kWindow.y1, 3), 0.9f);
    EXPECT_NEAR(color[3], pixelAt(black, kWindow.x1 + kWindow.width() / 2, kWindow.y1 + kWindow.height() / 2, 3), 1e-5);
}

// Under Stretch a bokeh far larger than the image reads only the source and the window, adding
// the repeated edge analytically, and matches the same bokeh under Black over a source whose edge
// is laid out explicitly past every pixel the bokeh reaches.
TEST_F(NativeDefocusTest, StretchFarPastTheImageMatchesTheLaidOutEdge)
{
    const int pad = 300;
    const RectI padded(kWindow.x1 - pad, kWindow.y1 - pad, kWindow.x2 + pad, kWindow.y2 + pad);
    const RectI box(20, 14, 44, 34);
    const auto makeSource = [&](const RectI& left, const RectI& right) -> NodePtr {
        NodePtr base = makeConstant(left, { 0.2, 0.4, 0.6, 1. });
        NodePtr half = makeConstant(right, { 0.9, 0.1, 0.3, 1. });
        NodePtr inside = makeConstant(box, { 4., 2., 1., 1. });
        NodePtr under = createNode(QString::fromUtf8(PLUGINID_NATRON_NATIVE_MERGE), PLUGIN_MAJOR_NATRON_NATIVE_MERGE);
        NodePtr over = createNode(QString::fromUtf8(PLUGINID_NATRON_NATIVE_MERGE), PLUGIN_MAJOR_NATRON_NATIVE_MERGE);
        EXPECT_TRUE(bool(base) && bool(half) && bool(inside) && bool(under) && bool(over));
        if (!base || !half || !inside || !under || !over) {
            return NodePtr();
        }
        setBlackOutside(half, true);
        setBlackOutside(inside, true);
        EXPECT_TRUE(setKnobValue(under, kNativeMergeParamOperation, std::string("over")));
        EXPECT_TRUE(setKnobValue(over, kNativeMergeParamOperation, std::string("over")));
        connectNodes(base, under, 0, true);
        connectNodes(half, under, 1, true);
        connectNodes(under, over, 0, true);
        connectNodes(inside, over, 1, true);

        return over;
    };
    NodePtr source = makeSource(kWindow, RectI(32, kWindow.y1, kWindow.x2, kWindow.y2));
    NodePtr laidOut = makeSource(padded, RectI(32, padded.y1, padded.x2, padded.y2));
    ASSERT_TRUE(bool(source) && bool(laidOut));

    for (const char* type : { kDefocusParamKernelTypeDisc, kDefocusParamKernelTypeBlades }) {
        NodePtr stretched = makeDefocus(source, NodePtr(), 1000.);
        NodePtr reference = makeDefocus(laidOut, NodePtr(), 1000.);
        ASSERT_TRUE(bool(stretched) && bool(reference));
        for (const NodePtr& node : { stretched, reference }) {
            ASSERT_TRUE(setKnobValue(node, kDefocusParamKernelType, std::string(type)));
            ASSERT_TRUE(setKnobValues(node, kDefocusParamHighlightGain, { 2. }));
            ASSERT_TRUE(setKnobValues(node, kDefocusParamHighlightThreshold, { 1. }));
        }
        ASSERT_TRUE(setKnobValue(stretched, kEdgeModeParam, std::string("stretch")));
        ASSERT_TRUE(setKnobValue(reference, kEdgeModeParam, std::string("black")));

        RenderedPlane whole, part, expected;
        const RectI tile(5, 30, 27, 48);
        ASSERT_TRUE(renderRGBA(stretched, kWindow, &whole)) << type;
        ASSERT_TRUE(renderRGBA(stretched, tile, &part)) << type;
        ASSERT_TRUE(renderRGBA(reference, kWindow, &expected)) << type;
        for (int y = kWindow.y1; y < kWindow.y2; ++y) {
            for (int x = kWindow.x1; x < kWindow.x2; ++x) {
                for (int c = 0; c < 4; ++c) {
                    const float v = pixelAt(whole, x, y, c);
                    ASSERT_TRUE(std::isfinite(v)) << type;
                    ASSERT_NEAR(pixelAt(expected, x, y, c), v, 1e-5 * std::max(1.f, std::fabs(v))) << type << " at (" << x << "," << y << "," << c << ")";
                    if (tile.contains(x, y)) {
                        ASSERT_NEAR(v, pixelAt(part, x, y, c), 1e-5 * std::max(1.f, std::fabs(v))) << type << " tile at (" << x << "," << y << "," << c << ")";
                    }
                }
            }
        }
    }
}

// A Petzval lens's bokeh in front of the focus is not its bokeh behind it.
TEST_F(NativeDefocusTest, TracedFocusSideChangesTheKernel)
{
    const int cx = 32;
    const int cy = 24;
    NodePtr point = makeBoxOverBlack(RectI(cx, cy, cx + 1, cy + 1), { 1., 1., 1., 1. });
    ASSERT_TRUE(bool(point));
    NodePtr defocus = makeTracedDefocus(point, 12., "Classic Designs/petzval100");
    ASSERT_TRUE(bool(defocus));

    RenderedPlane behind;
    ASSERT_TRUE(renderRGBA(defocus, kWindow, &behind));
    EXPECT_TRUE(persistentMessage(defocus).isEmpty()) << persistentMessage(defocus).toStdString();
    EXPECT_LT(pixelAt(behind, cx, cy, 0), 0.5f) << "the point is defocused";

    ASSERT_TRUE(setKnobValue(defocus, kDefocusParamFocusSide, std::string(kDefocusParamFocusSideInFront)));
    RenderedPlane inFront;
    ASSERT_TRUE(renderRGBA(defocus, kWindow, &inFront));
    EXPECT_TRUE(persistentMessage(defocus).isEmpty()) << persistentMessage(defocus).toStdString();
    EXPECT_LT(pixelAt(inFront, cx, cy, 0), 0.5f) << "the point is defocused";
    EXPECT_GT(neighbourhoodDifference(behind, cx, cy, inFront, cx, cy, 7), 1e-3);
}

// A traced Double-Gauss at f/2 cuts a corner cell's bokeh into a cat-eye, so the bokeh of a point
// towards the corner differs from the centre's, where the procedural kernel draws both alike.
TEST_F(NativeDefocusTest, TracedCornerCellShowsTheCatEye)
{
    const int centreX = 32;
    const int centreY = 24;
    const int cornerX = 52;
    const int cornerY = 38;
    NodePtr centre = makeBoxOverBlack(RectI(centreX, centreY, centreX + 1, centreY + 1), { 1., 1., 1., 1. });
    ASSERT_TRUE(bool(centre));
    NodePtr points = createNode(QString::fromUtf8(PLUGINID_NATRON_NATIVE_MERGE), PLUGIN_MAJOR_NATRON_NATIVE_MERGE);
    NodePtr corner = makeConstant(RectI(cornerX, cornerY, cornerX + 1, cornerY + 1), { 1., 1., 1., 1. });
    ASSERT_TRUE(bool(points) && bool(corner));
    setBlackOutside(corner, true);
    ASSERT_TRUE(setKnobValue(points, kNativeMergeParamOperation, std::string("over")));
    connectNodes(centre, points, 0, true);
    connectNodes(corner, points, 1, true);
    NodePtr defocus = makeDefocus(points, NodePtr(), 8.);
    ASSERT_TRUE(bool(defocus));
    ASSERT_TRUE(setKnobValues(defocus, kDefocusParamFStop, { 2. }));
    ASSERT_TRUE(setKnobValues(defocus, kDefocusParamFilmBackWidth, { 32. }));
    ASSERT_TRUE(setKnobValues(defocus, kDefocusParamFocusDistance, { 10. }));
    ASSERT_TRUE(setKnobValue(defocus, kDefocusParamFocusSide, std::string(kDefocusParamFocusSideInFront)));
    ASSERT_TRUE(setKnobValues(defocus, kDefocusParamRelativeDefocus, { 32. }));

    RenderedPlane procedural;
    ASSERT_TRUE(renderRGBA(defocus, kWindow, &procedural));
    EXPECT_LT(pixelAt(procedural, centreX, centreY, 0), 0.5f) << "the points are defocused";
    EXPECT_LT(neighbourhoodDifference(procedural, centreX, centreY, procedural, cornerX, cornerY, 5), 1e-4);

    ASSERT_TRUE(setKnobValue(defocus, "lensModel", std::string("database")));
    ASSERT_TRUE(setKnobValue(defocus, "lens", std::string("Classic Designs/dgauss50")));
    ASSERT_TRUE(setKnobValue(defocus, kDefocusParamLensQuality, std::string(kDefocusParamLensQualityDraft)));
    RenderedPlane traced;
    ASSERT_TRUE(renderRGBA(defocus, kWindow, &traced));
    EXPECT_TRUE(persistentMessage(defocus).isEmpty()) << persistentMessage(defocus).toStdString();
    EXPECT_LT(pixelAt(traced, centreX, centreY, 0), 0.5f) << "the traced lens defocuses too";
    EXPECT_GT(neighbourhoodDifference(traced, centreX, centreY, traced, cornerX, cornerY, 5), 1e-3);
}

// Lens Clip Softness feathers the edge where a traced lens's rims cut a corner cell's bokeh, so it changes the
// corner's pixels; at its default 0 the cut stays hard.
TEST_F(NativeDefocusTest, TracedLensClipSoftnessChangesTheCutEdge)
{
    const int cornerX = 52;
    const int cornerY = 38;
    NodePtr corner = makeBoxOverBlack(RectI(cornerX, cornerY, cornerX + 1, cornerY + 1), { 1., 1., 1., 1. });
    NodePtr defocus = makeDefocus(corner, NodePtr(), 8.);
    ASSERT_TRUE(bool(corner) && bool(defocus));
    ASSERT_TRUE(setKnobValues(defocus, kDefocusParamFStop, { 2. }));
    ASSERT_TRUE(setKnobValues(defocus, kDefocusParamFilmBackWidth, { 32. }));
    ASSERT_TRUE(setKnobValues(defocus, kDefocusParamFocusDistance, { 10. }));
    ASSERT_TRUE(setKnobValue(defocus, kDefocusParamFocusSide, std::string(kDefocusParamFocusSideInFront)));
    ASSERT_TRUE(setKnobValues(defocus, kDefocusParamRelativeDefocus, { 32. }));
    ASSERT_TRUE(setKnobValue(defocus, "lensModel", std::string("database")));
    ASSERT_TRUE(setKnobValue(defocus, "lens", std::string("Classic Designs/dgauss50")));
    ASSERT_TRUE(setKnobValue(defocus, kDefocusParamLensQuality, std::string(kDefocusParamLensQualityDraft)));

    RenderedPlane hard;
    ASSERT_TRUE(renderRGBA(defocus, kWindow, &hard));
    EXPECT_TRUE(persistentMessage(defocus).isEmpty()) << persistentMessage(defocus).toStdString();
    ASSERT_TRUE(setKnobValues(defocus, "lensClipSoftness", { 0.3 }));
    RenderedPlane soft;
    ASSERT_TRUE(renderRGBA(defocus, kWindow, &soft));
    EXPECT_GT(neighbourhoodDifference(hard, cornerX, cornerY, soft, cornerX, cornerY, 6), 1e-4);
}

// A lens file that does not parse is a node error, and the image passes through unchanged.
TEST_F(NativeDefocusTest, BadLensFileIsIdentityWithError)
{
    NodePtr source = makeParitySource();
    NodePtr defocus = makeDefocus(source, NodePtr(), 6.);
    ASSERT_TRUE(bool(source) && bool(defocus));
    ASSERT_TRUE(setKnobValue(defocus, "lensModel", std::string("fromFile")));
    ASSERT_TRUE(setKnobValue(defocus, "lensFile", std::string(NATRON_TESTS_FIXTURES_DIR "/optics/bad-curvature.zmx")));

    RenderedPlane expected, actual;
    ASSERT_TRUE(renderRGBA(source, kWindow, &expected));
    ASSERT_TRUE(renderRGBA(defocus, kWindow, &actual));
    EXPECT_EQ(0u, countDiffering(expected.pixels, actual.pixels));
    const QString message = persistentMessage(defocus);
    EXPECT_TRUE(message.contains(QString::fromUtf8("bad-curvature.zmx"))) << message.toStdString();

    // The procedural lens takes the error back and defocuses again.
    ASSERT_TRUE(setKnobValue(defocus, "lensModel", std::string(kDefocusParamLensModelProcedural)));
    RenderedPlane procedural;
    ASSERT_TRUE(renderRGBA(defocus, kWindow, &procedural));
    EXPECT_LT(0u, countDiffering(expected.pixels, procedural.pixels));
    EXPECT_TRUE(persistentMessage(defocus).isEmpty()) << persistentMessage(defocus).toStdString();
}

// With Size From Lens off and the procedural lens, the Lens page, Focus Side and Relative Defocus
// change nothing.
TEST_F(NativeDefocusTest, LensPageIsInertWithSizeFromLensOff)
{
    NodePtr source = makeParitySource();
    NodePtr defocus = makeDefocus(source, NodePtr(), 10.);
    ASSERT_TRUE(bool(source) && bool(defocus));
    RenderedPlane before;
    ASSERT_TRUE(renderRGBA(defocus, kWindow, &before));

    ASSERT_TRUE(setKnobValues(defocus, kDefocusParamFocalLength, { 85. }));
    ASSERT_TRUE(setKnobValues(defocus, kDefocusParamFStop, { 1.4 }));
    ASSERT_TRUE(setKnobValues(defocus, kDefocusParamFilmBackWidth, { 24. }));
    ASSERT_TRUE(setKnobValues(defocus, kDefocusParamFocusDistance, { 2. }));
    ASSERT_TRUE(setKnobValues(defocus, kDefocusParamObjectDistance, { 30. }));
    ASSERT_TRUE(setKnobValue(defocus, kDefocusParamFocusSide, std::string(kDefocusParamFocusSideInFront)));
    ASSERT_TRUE(setKnobValues(defocus, kDefocusParamRelativeDefocus, { 3. }));
    RenderedPlane after;
    ASSERT_TRUE(renderRGBA(defocus, kWindow, &after));
    EXPECT_EQ(0u, countDiffering(before.pixels, after.pixels));
}

// Size From Lens blurs by the diameter DepthOfField's Lens mode gives the object, exactly as a
// plain Defocus of that size does. The format is wide enough for a 50 mm lens to blur visibly.
TEST_F(NativeDefocusTest, SizeFromLensMatchesDepthOfField)
{
    resetFormat(1920, 1080);
    NodePtr source = makeBoxOverBlack(RectI(20, 15, 40, 30), { 1., 0.5, 0.25, 1. });
    NodePtr defocus = makeDefocus(source, NodePtr(), 10.);
    ASSERT_TRUE(bool(source) && bool(defocus));
    ASSERT_TRUE(setKnobValues(defocus, kDefocusParamSizeFromLens, { 1. }));
    ASSERT_TRUE(setKnobValues(defocus, kDefocusParamFocalLength, { 50. }));
    ASSERT_TRUE(setKnobValues(defocus, kDefocusParamFStop, { 2.8 }));
    ASSERT_TRUE(setKnobValues(defocus, kDefocusParamFilmBackWidth, { 36. }));
    ASSERT_TRUE(setKnobValues(defocus, kDefocusParamFocusDistance, { 5. }));
    ASSERT_TRUE(setKnobValues(defocus, kDefocusParamObjectDistance, { 10. }));

    const double width = formatWidthOf(defocus);
    EXPECT_EQ(1920., width);
    const double coc = DepthOfField(lensDepthOfFieldParams(50., 2.8, 36., 5., width, 500.)).coc(10.);
    const DefocusParams params = paramsOf(defocus);
    EXPECT_EQ(std::abs(coc), params.size);
    EXPECT_GT(params.size, 1.) << "the object is visibly out of focus";
    EXPECT_FALSE(params.inFront);

    NodePtr plain = makeDefocus(source, NodePtr(), std::abs(coc));
    ASSERT_TRUE(bool(plain));
    RenderedPlane expected, actual, sharp;
    ASSERT_TRUE(renderRGBA(plain, kWindow, &expected));
    ASSERT_TRUE(renderRGBA(defocus, kWindow, &actual));
    ASSERT_TRUE(renderRGBA(source, kWindow, &sharp));
    EXPECT_EQ(0u, countDiffering(expected.pixels, actual.pixels));
    EXPECT_LT(0u, countDiffering(sharp.pixels, actual.pixels));
}

// An object at the focus distance is in focus: the source bit for bit.
TEST_F(NativeDefocusTest, SizeFromLensAtTheFocusIsIdentity)
{
    NodePtr source = makeParitySource();
    NodePtr defocus = makeDefocus(source, NodePtr(), 10.);
    ASSERT_TRUE(bool(source) && bool(defocus));
    ASSERT_TRUE(setKnobValues(defocus, kDefocusParamSizeFromLens, { 1. }));
    ASSERT_TRUE(setKnobValues(defocus, kDefocusParamFocusDistance, { 5. }));
    ASSERT_TRUE(setKnobValues(defocus, kDefocusParamObjectDistance, { 5. }));
    EXPECT_EQ(0., paramsOf(defocus).size);

    RenderedPlane expected, actual;
    ASSERT_TRUE(renderRGBA(source, kWindow, &expected));
    ASSERT_TRUE(renderRGBA(defocus, kWindow, &actual));
    EXPECT_EQ(0u, countDiffering(expected.pixels, actual.pixels));
}

// An object nearer than the focus takes the traced lens's In Front kernel: the bokeh of Focus Side
// In Front at the same relative defocus and a manual size of the lens kernel's whole extent, not
// Behind's.
TEST_F(NativeDefocusTest, SizeFromLensInFrontPicksTheInFrontKernel)
{
    resetFormat(1920, 1080);
    const int cx = 32;
    const int cy = 24;
    NodePtr point = makeBoxOverBlack(RectI(cx, cy, cx + 1, cy + 1), { 1., 1., 1., 1. });
    ASSERT_TRUE(bool(point));
    NodePtr fromLens = makeTracedDefocus(point, 10., "Classic Designs/petzval100");
    ASSERT_TRUE(bool(fromLens));
    ASSERT_TRUE(setKnobValues(fromLens, kDefocusParamSizeFromLens, { 1. }));
    ASSERT_TRUE(setKnobValues(fromLens, kDefocusParamFocusDistance, { 5. }));
    ASSERT_TRUE(setKnobValues(fromLens, kDefocusParamObjectDistance, { 2. }));
    const DefocusParams params = paramsOf(fromLens);
    EXPECT_TRUE(params.inFront);
    EXPECT_TRUE(params.traced.enabled);
    EXPECT_LT(Defocus::tracedDefocus(params), 0.);
    ASSERT_GT(params.size, 1.);
    ASSERT_GT(params.cocAtInfinity, 0.);

    RenderedPlane lens;
    ASSERT_TRUE(renderRGBA(fromLens, kWindow, &lens));
    EXPECT_TRUE(persistentMessage(fromLens).isEmpty()) << persistentMessage(fromLens).toStdString();
    EXPECT_LT(pixelAt(lens, cx, cy, 0), 0.5f) << "the point is defocused";

    std::string error;
    const Optics::GlassCatalogue& catalogue = Optics::GlassCatalogue::shared(&error);
    ASSERT_FALSE(catalogue.glasses().empty()) << error;
    Optics::Prescription prescription;
    ASSERT_TRUE(Optics::LensDatabase::shared().prescription("Classic Designs/petzval100", &prescription, &error)) << error;
    const std::shared_ptr<const LensTrace::LensTable> table = LensTrace::LensTableCache::global().get(prescription, catalogue, params.traced.table, &error);
    ASSERT_TRUE(table != nullptr) << error;
    const double wholeScale = tracedManualSizeScale(*table, params.traced, Defocus::tracedDefocus(params));
    ASSERT_GT(wholeScale, 0.);

    NodePtr plain = makeTracedDefocus(point, params.size / wholeScale, "Classic Designs/petzval100");
    ASSERT_TRUE(bool(plain));
    ASSERT_TRUE(setKnobValues(plain, kDefocusParamFocusDistance, { 5. }));
    ASSERT_TRUE(setKnobValues(plain, kDefocusParamRelativeDefocus, { params.size / params.cocAtInfinity }));
    const DefocusParams plainParams = paramsOf(plain);
    EXPECT_TRUE(plainParams.manualSize);
    EXPECT_EQ(LensTrace::LensTableCache::global().get(prescription, catalogue, plainParams.traced.table, &error), table) << "the same focus traces the same table";
    ASSERT_TRUE(setKnobValue(plain, kDefocusParamFocusSide, std::string(kDefocusParamFocusSideInFront)));
    RenderedPlane inFront;
    ASSERT_TRUE(renderRGBA(plain, kWindow, &inFront));
    // The relative defocus round-trips through a division, which may move it by an ulp.
    EXPECT_LT(neighbourhoodDifference(lens, cx, cy, inFront, cx, cy, 8), 1e-4);

    ASSERT_TRUE(setKnobValue(plain, kDefocusParamFocusSide, std::string(kDefocusParamFocusSideBehind)));
    RenderedPlane behind;
    ASSERT_TRUE(renderRGBA(plain, kWindow, &behind));
    EXPECT_GT(neighbourhoodDifference(lens, cx, cy, behind, cx, cy, 8), 1e-3);
}

// A traced Defocus whose size leaves nothing to defocus, so that only the image stages act.
TEST_F(NativeDefocusTest, TracedStagesAtZeroAreBitIdentical)
{
    const int cx = 32;
    const int cy = 24;
    NodePtr point = makeBoxOverBlack(RectI(cx, cy, cx + 1, cy + 1), { 1., 1., 1., 1. });
    ASSERT_TRUE(bool(point));
    NodePtr defocus = makeTracedDefocus(point, 12., "Classic Designs/petzval100");
    ASSERT_TRUE(bool(defocus));

    RenderedPlane before;
    ASSERT_TRUE(renderRGBA(defocus, kWindow, &before));
    ASSERT_TRUE(setKnobValues(defocus, kTracedLensParamDistortion, { 1. }));
    RenderedPlane warped;
    ASSERT_TRUE(renderRGBA(defocus, kWindow, &warped));
    EXPECT_GT(countDiffering(before.pixels, warped.pixels), (std::size_t)0) << "the distortion changes the image";
    ASSERT_TRUE(setKnobValues(defocus, kTracedLensParamDistortion, { 0. }));
    RenderedPlane after;
    ASSERT_TRUE(renderRGBA(defocus, kWindow, &after));
    EXPECT_EQ(countDiffering(before.pixels, after.pixels), (std::size_t)0);

    // With nothing to defocus either, the node is the source.
    ASSERT_TRUE(setKnobValues(defocus, kDefocusParamSize, { 0. }));
    RenderedPlane source;
    RenderedPlane none;
    ASSERT_TRUE(renderRGBA(point, kWindow, &source));
    ASSERT_TRUE(renderRGBA(defocus, kWindow, &none));
    EXPECT_EQ(countDiffering(source.pixels, none.pixels), (std::size_t)0);
}

// With Lens Distortion at 1, a point lands where the lens's radial map puts it.
TEST_F(NativeDefocusTest, TracedDistortionMovesPointsByTheRadialMap)
{
    const std::string lensName = "Classic Designs/petzval100";
    NodePtr probeSource = makeBoxOverBlack(RectI(1, 1, 2, 2), { 1., 1., 1., 1. });
    ASSERT_TRUE(bool(probeSource));
    NodePtr probe = makeTracedDefocus(probeSource, 0., lensName);
    ASSERT_TRUE(bool(probe));
    ASSERT_TRUE(setKnobValues(probe, kTracedLensParamDistortion, { 1. }));
    const DefocusParams params = paramsOf(probe);
    ASSERT_TRUE(params.traced.enabled);

    Optics::LensDatabase db(NATRON_TESTS_FIXTURES_DIR "/../../Gui/Resources/Optics/lenses.zmx.gz");
    Optics::GlassCatalogue catalogue;
    Optics::Prescription prescription;
    std::string error;
    ASSERT_TRUE(catalogue.load(NATRON_TESTS_FIXTURES_DIR "/../../Gui/Resources/Optics/glass.json", &error)) << error;
    ASSERT_TRUE(db.prescription(lensName, &prescription, &error)) << error;
    LensTrace::LensTableParams tableParams = params.traced.table;
    tableParams.spotMeshes = false;
    const std::shared_ptr<const LensTrace::LensTable> table = LensTrace::LensTable::build(prescription, catalogue, tableParams, &error);
    ASSERT_TRUE(bool(table)) << error;
    const LensTrace::LensStages stages(*table, params.traced.stages);
    ASSERT_TRUE(stages.warps());

    NodeMetadataConstPtr metadata = probe->getEffectInstance()->getRenderMetadata(kTime, ViewIdx(0));
    ASSERT_TRUE(bool(metadata));
    const TracedStageGeometry g(metadata->getOutputFormat(), metadata->getPixelAspectRatio(-1), RenderScale());

    const int dots[4][2] = { { 12, 10 }, { 52, 10 }, { 12, 38 }, { 52, 38 } };
    double largestMove = 0.;
    for (const auto& dot : dots) {
        const double px = dot[0] + 0.5;
        const double py = dot[1] + 0.5;
        // The output position whose source is the dot, by fixed point on the map.
        double qx = px;
        double qy = py;
        for (int i = 0; i < 40; ++i) {
            const double fx = (qx - g.centreX) * g.par / g.halfDiagonal;
            const double fy = (qy - g.centreY) / g.halfDiagonal;
            double ox, oy;
            stages.sourceOffset(1, fx, fy, &ox, &oy);
            qx -= (g.centreX + ox * g.halfDiagonal / g.par) - px;
            qy -= (g.centreY + oy * g.halfDiagonal) - py;
        }
        largestMove = std::max(largestMove, std::hypot(qx - px, qy - py));

        NodePtr point = makeBoxOverBlack(RectI(dot[0], dot[1], dot[0] + 1, dot[1] + 1), { 1., 1., 1., 1. });
        ASSERT_TRUE(bool(point));
        NodePtr defocus = makeTracedDefocus(point, 0., lensName);
        ASSERT_TRUE(bool(defocus));
        ASSERT_TRUE(setKnobValues(defocus, kTracedLensParamDistortion, { 1. }));
        RenderedPlane out;
        ASSERT_TRUE(renderRGBA(defocus, kWindow, &out));
        double sum = 0.;
        double mx = 0.;
        double my = 0.;
        for (int y = dot[1] - 6; y <= dot[1] + 6; ++y) {
            for (int x = dot[0] - 6; x <= dot[0] + 6; ++x) {
                const double v = pixelAt(out, x, y, 0);
                sum += v;
                mx += v * (x + 0.5);
                my += v * (y + 0.5);
            }
        }
        ASSERT_GT(sum, 0.5);
        EXPECT_NEAR(mx / sum, qx, 0.5);
        EXPECT_NEAR(my / sum, qy, 0.5);
    }
    EXPECT_GT(largestMove, 0.05) << "the grid moves, or the check proves nothing";
}

// The vignetting darkens the colour channels and leaves the alpha as it was.
TEST_F(NativeDefocusTest, TracedVignettingLeavesAlphaAlone)
{
    NodePtr flat = makeConstant(kWindow, { 1., 1., 1., 1. });
    ASSERT_TRUE(bool(flat));
    NodePtr defocus = makeTracedDefocus(flat, 0., "Classic Designs/petzval100");
    ASSERT_TRUE(bool(defocus));
    ASSERT_TRUE(setKnobValues(defocus, kTracedLensParamVignetting, { 1. }));

    RenderedPlane out;
    ASSERT_TRUE(renderRGBA(defocus, kWindow, &out));
    EXPECT_TRUE(persistentMessage(defocus).isEmpty()) << persistentMessage(defocus).toStdString();
    for (int y = kWindow.y1; y < kWindow.y2; ++y) {
        for (int x = kWindow.x1; x < kWindow.x2; ++x) {
            ASSERT_EQ(pixelAt(out, x, y, 3), 1.f);
        }
    }
    EXPECT_LT(pixelAt(out, kWindow.x2 - 1, kWindow.y2 - 1, 0), pixelAt(out, kWindow.x2 / 2, kWindow.y2 / 2, 0));
}

TEST_F(NativeDefocusTest, FilmFormatSetsTheFilmBackWidth)
{
    NodePtr source = makeParitySource();
    NodePtr node = makeDefocus(source, NodePtr(), 10.);
    ASSERT_TRUE(bool(node));
    KnobDoublePtr width = std::dynamic_pointer_cast<KnobDouble>(node->getKnobByName(kDefocusParamFilmBackWidth));
    ASSERT_TRUE(width != nullptr);
    EXPECT_DOUBLE_EQ(36., width->getValue());
    EXPECT_FALSE(width->isEnabled(0));

    const std::vector<Optics::FilmFormat>& formats = Optics::filmFormats();
    ASSERT_EQ(16u, formats.size());
    for (std::size_t i = 1; i < formats.size(); ++i) {
        ASSERT_TRUE(setKnobValue(node, kDefocusParamFilmFormat, formats[i].id));
        EXPECT_DOUBLE_EQ(formats[i].widthMm, width->getValue()) << formats[i].label;
        EXPECT_FALSE(width->isEnabled(0)) << formats[i].label;
    }

    ASSERT_TRUE(setKnobValue(node, kDefocusParamFilmFormat, formats[0].id));
    EXPECT_TRUE(width->isEnabled(0));
    ASSERT_TRUE(setKnobValues(node, kDefocusParamFilmBackWidth, { 30. }));
    EXPECT_DOUBLE_EQ(30., width->getValue());
}

// Loading a project restores the knobs after creation refreshed them, so the load refreshes them again.
TEST_F(NativeDefocusTest, LoadedSizeFromLensEnablesSizeScale)
{
    NodePtr source = makeParitySource();
    NodePtr node = makeDefocus(source, NodePtr(), 10.);
    ASSERT_TRUE(bool(node));
    KnobIPtr size = node->getKnobByName(kDefocusParamSize);
    KnobIPtr focusSide = node->getKnobByName(kDefocusParamFocusSide);
    KnobIPtr sizeScale = node->getKnobByName(kDefocusParamSizeScale);
    ASSERT_TRUE(size != nullptr);
    ASSERT_TRUE(focusSide != nullptr);
    ASSERT_TRUE(sizeScale != nullptr);
    ASSERT_TRUE(setKnobValues(node, kDefocusParamSizeFromLens, { 1. }));
    size->setAllDimensionsEnabled(true);
    focusSide->setAllDimensionsEnabled(true);
    sizeScale->setAllDimensionsEnabled(false);

    node->getEffectInstance()->onKnobsLoaded();
    EXPECT_FALSE(size->isEnabled(0));
    EXPECT_FALSE(focusSide->isEnabled(0));
    EXPECT_TRUE(sizeScale->isEnabled(0));
}

// The thin-lens offset that focuses 50 mm at 5 m sizes the blur as a Focus Distance of 5 m, and an
// offset of 0 focuses at infinity.
TEST_F(NativeDefocusTest, FilmbackOffsetMatchesTheFocusDistance)
{
    resetFormat(1920, 1080);
    NodePtr source = makeBoxOverBlack(RectI(20, 15, 40, 30), { 1., 0.5, 0.25, 1. });
    NodePtr defocus = makeDefocus(source, NodePtr(), 10.);
    ASSERT_TRUE(bool(source) && bool(defocus));
    ASSERT_TRUE(setKnobValues(defocus, kDefocusParamSizeFromLens, { 1. }));
    ASSERT_TRUE(setKnobValues(defocus, kDefocusParamFocalLength, { 50. }));
    ASSERT_TRUE(setKnobValues(defocus, kDefocusParamFStop, { 2.8 }));
    ASSERT_TRUE(setKnobValues(defocus, kDefocusParamFocusDistance, { 5. }));
    ASSERT_TRUE(setKnobValues(defocus, kDefocusParamObjectDistance, { 10. }));
    const DefocusParams expected = paramsOf(defocus);
    EXPECT_GT(expected.size, 1.);

    ASSERT_TRUE(setKnobValue(defocus, kDefocusParamFocusMethod, std::string(kDefocusParamFocusMethodFilmbackOffset)));
    ASSERT_TRUE(setKnobValues(defocus, kDefocusParamFilmbackOffset, { 50. * 50. / (5000. - 50.) }));
    const DefocusParams actual = paramsOf(defocus);
    EXPECT_NEAR(expected.size, actual.size, 1e-9 * expected.size);
    EXPECT_EQ(expected.inFront, actual.inFront);

    ASSERT_TRUE(setKnobValues(defocus, kDefocusParamFilmbackOffset, { 0. }));
    const DefocusParams infinity = paramsOf(defocus);
    EXPECT_TRUE(infinity.inFront) << "an object at 10 m is in front of the focus at infinity";
}

// Focus Distance follows the Focus Method, and Filmback Offset only applies by offset.
TEST_F(NativeDefocusTest, FocusMethodEnablesItsKnobs)
{
    NodePtr source = makeParitySource();
    NodePtr node = makeDefocus(source, NodePtr(), 10.);
    ASSERT_TRUE(bool(node));
    KnobDoublePtr focusDistance = std::dynamic_pointer_cast<KnobDouble>(node->getKnobByName(kDefocusParamFocusDistance));
    KnobDoublePtr offset = std::dynamic_pointer_cast<KnobDouble>(node->getKnobByName(kDefocusParamFilmbackOffset));
    ASSERT_TRUE(focusDistance != nullptr);
    ASSERT_TRUE(offset != nullptr);
    EXPECT_TRUE(focusDistance->isEnabled(0));
    EXPECT_FALSE(offset->isEnabled(0));

    ASSERT_TRUE(setKnobValue(node, kDefocusParamFocusMethod, std::string(kDefocusParamFocusMethodFilmbackOffset)));
    EXPECT_FALSE(focusDistance->isEnabled(0));
    EXPECT_TRUE(offset->isEnabled(0));

    ASSERT_TRUE(setKnobValue(node, kDefocusParamFocusMethod, std::string(kDefocusParamFocusMethodFocalPlane)));
    EXPECT_TRUE(focusDistance->isEnabled(0));
    EXPECT_FALSE(offset->isEnabled(0));
}

// With the traced Double-Gauss, the offset the lens's paraxial focusing gives for 5 m focuses at 5 m.
TEST_F(NativeDefocusTest, TracedFilmbackOffsetFocusesAtTheParaxialDistance)
{
    NodePtr source = makeParitySource();
    NodePtr defocus = makeTracedDefocus(source, 12., "Classic Designs/dgauss50");
    ASSERT_TRUE(bool(defocus));
    ASSERT_TRUE(setKnobValues(defocus, kDefocusParamFocalLength, { 50. }));

    Optics::Prescription lens;
    std::string error;
    ASSERT_TRUE(Optics::LensDatabase::shared().prescription("Classic Designs/dgauss50", &lens, &error)) << error;
    std::string catalogueError;
    const Optics::GlassCatalogue& catalogue = Optics::GlassCatalogue::shared(&catalogueError);
    ASSERT_FALSE(catalogue.glasses().empty()) << catalogueError;
    std::vector<double> greenIor;
    {
        const Optics::TraceSystem media(lens, catalogue, "Schott", 0., { 550. });
        for (std::size_t i = 0; i < lens.surfaces.size(); ++i) {
            greenIor.push_back(media.ior((int)i, 0));
        }
    }
    Optics::ParaxialFacts facts;
    ASSERT_TRUE(Optics::paraxialFacts(lens, &facts, &error, greenIor)) << error;
    const double scale = 50. / facts.effectiveFocalLength;
    double imageZ = 0.;
    ASSERT_TRUE(Optics::focusTo(lens, 5000. / scale, &imageZ, &error, greenIor)) << error;
    const double offset = (imageZ - facts.backFocusZ) * scale;
    EXPECT_GT(offset, 0.);

    ASSERT_TRUE(setKnobValue(defocus, kDefocusParamFocusMethod, std::string(kDefocusParamFocusMethodFilmbackOffset)));
    ASSERT_TRUE(setKnobValues(defocus, kDefocusParamFilmbackOffset, { offset }));
    const DefocusParams params = paramsOf(defocus);
    EXPECT_NEAR(5000., params.traced.table.focusDistanceMm, 50.);
}

// Through the traced Double-Gauss a negative offset racks past infinity: the table is built at the
// virtual focus, an object at infinity is blurred in front of it, and a nearer one more so.
TEST_F(NativeDefocusTest, TracedNegativeFilmbackOffsetBlursInfinity)
{
    NodePtr source = makeBoxOverBlack(RectI(32, 24, 33, 25), { 1., 1., 1., 1. });
    NodePtr defocus = makeTracedDefocus(source, 12., "Classic Designs/dgauss50");
    ASSERT_TRUE(bool(source) && bool(defocus));
    ASSERT_TRUE(setKnobValues(defocus, kDefocusParamSizeFromLens, { 1. }));
    ASSERT_TRUE(setKnobValues(defocus, kDefocusParamFocalLength, { 50. }));
    ASSERT_TRUE(setKnobValues(defocus, kDefocusParamFStop, { 2. }));
    ASSERT_TRUE(setKnobValues(defocus, kDefocusParamFilmBackWidth, { 32. }));
    ASSERT_TRUE(setKnobValue(defocus, kDefocusParamFocusMethod, std::string(kDefocusParamFocusMethodFilmbackOffset)));
    ASSERT_TRUE(setKnobValues(defocus, kDefocusParamFilmbackOffset, { -5. }));
    ASSERT_TRUE(setKnobValues(defocus, kDefocusParamObjectDistance, { 1e6 }));

    const DefocusParams infinity = paramsOf(defocus);
    EXPECT_EQ(-5., infinity.traced.table.filmbackOffsetMm);
    EXPECT_LT(infinity.cocAtInfinity, 0.);
    EXPECT_TRUE(infinity.inFront);
    EXPECT_GT(infinity.size, 1.) << "infinity is visibly out of focus";
    ASSERT_TRUE(setKnobValues(defocus, kDefocusParamObjectDistance, { 1. }));
    const DefocusParams nearer = paramsOf(defocus);
    EXPECT_TRUE(nearer.inFront);
    EXPECT_GT(nearer.size, infinity.size);

    ASSERT_TRUE(setKnobValues(defocus, kDefocusParamObjectDistance, { 1e6 }));
    RenderedPlane plane;
    ASSERT_TRUE(renderRGBA(defocus, kWindow, &plane));
    EXPECT_TRUE(persistentMessage(defocus).isEmpty()) << persistentMessage(defocus).toStdString();
    const float peak = pixelAt(plane, 32, 24, 1);
    EXPECT_GT(peak, 0.f);
    EXPECT_LT(peak, 0.5f) << "the point at infinity is spread";
    for (int y = kWindow.y1; y < kWindow.y2; ++y) {
        for (int x = kWindow.x1; x < kWindow.x2; ++x) {
            ASSERT_TRUE(std::isfinite(pixelAt(plane, x, y, 1))) << x << ", " << y;
        }
    }
}

// A manual size keeps its positive radius at infinity, so a negative offset leaves the traced table
// at a real focus that agrees with it rather than racking it past infinity. That focus is far, where
// the aberrations outgrow the defocus disc many times over, and the size bounds them on the axis.
TEST_F(NativeDefocusTest, TracedManualSizeIgnoresANegativeFilmbackOffset)
{
    NodePtr source = makeBoxOverBlack(RectI(32, 24, 33, 25), { 1., 1., 1., 1. });
    NodePtr defocus = makeTracedDefocus(source, 12., "Classic Designs/dgauss50");
    ASSERT_TRUE(bool(source) && bool(defocus));
    ASSERT_TRUE(setKnobValues(defocus, kDefocusParamSizeFromLens, { 0. }));
    ASSERT_TRUE(setKnobValues(defocus, kDefocusParamFocalLength, { 50. }));
    ASSERT_TRUE(setKnobValues(defocus, kDefocusParamFStop, { 2. }));
    ASSERT_TRUE(setKnobValue(defocus, kDefocusParamFocusMethod, std::string(kDefocusParamFocusMethodFilmbackOffset)));
    ASSERT_TRUE(setKnobValues(defocus, kDefocusParamFilmbackOffset, { -5. }));

    const DefocusParams params = paramsOf(defocus);
    EXPECT_TRUE(std::isnan(params.traced.table.filmbackOffsetMm));
    EXPECT_GT(params.traced.table.focusDistanceMm, 0.);
    EXPECT_GT(params.cocAtInfinity, 0.);
    EXPECT_TRUE(params.manualSize);

    RenderedPlane plane;
    ASSERT_TRUE(renderRGBA(defocus, kWindow, &plane));
    EXPECT_TRUE(persistentMessage(defocus).isEmpty()) << persistentMessage(defocus).toStdString();
    const float peak = pixelAt(plane, 32, 24, 1);
    EXPECT_GT(peak, 0.f);
    EXPECT_LT(peak, 1.f) << "the point is spread";

    std::string error;
    const Optics::GlassCatalogue& catalogue = Optics::GlassCatalogue::shared(&error);
    ASSERT_FALSE(catalogue.glasses().empty()) << error;
    Optics::Prescription lens;
    ASSERT_TRUE(Optics::LensDatabase::shared().prescription("Classic Designs/dgauss50", &lens, &error)) << error;
    const std::shared_ptr<const LensTrace::LensTable> table = LensTrace::LensTableCache::global().peek(lens, catalogue, params.traced.table);
    ASSERT_TRUE(table != nullptr) << "the render traced the table";
    DefocusParams scaled = params;
    Defocus::scaleToManualSize(&scaled, table.get());
    EXPECT_LT(scaled.tracedScale, 1.) << "the aberrations outgrow the disc";
    PassContext context;
    context.scale = RenderScale::fromMipmapLevel(0);
    context.pixelAspectRatio = 1.;
    int haloX = 0;
    int haloY = 0;
    Defocus::halo(scaled, context, table.get(), &haloX, &haloY);
    double rx = 0.;
    double ry = 0.;
    Defocus::radii(scaled, context, &rx, &ry);
    double infX = 0.;
    double infY = 0.;
    Defocus::radiiAtInfinity(scaled, context, &infX, &infY);
    const double u = Defocus::tracedDefocus(scaled);
    const double stop = tracedStopScale(*table, scaled.traced);
    const double ch = scaled.traced.character;
    // Size 12 is a whole on-axis radius of 6 pixels; the halo holds the kernels off the axis too.
    EXPECT_NEAR((1. - ch) * rx + ch * stop * table->axialReach(u, rx, infX), 6., 1e-6);
    EXPECT_NEAR((1. - ch) * ry + ch * stop * table->axialReach(u, ry, infY), 6., 1e-6);
    EXPECT_GE(haloX, 6);
    EXPECT_GE(haloY, 6);
    for (int y = kWindow.y1; y < kWindow.y2; ++y) {
        for (int x = kWindow.x1; x < kWindow.x2; ++x) {
            ASSERT_TRUE(std::isfinite(pixelAt(plane, x, y, 1))) << x << ", " << y;
        }
    }
}

namespace {

// The green channel over kWindow of defocus at time: every pixel finite, the sum returned.
double
renderedGreenSum(const NodePtr& defocus,
                 double time = kTime)
{
    RenderedPlane plane;
    EXPECT_TRUE(renderRGBA(defocus, kWindow, &plane, time));
    double sum = 0.;
    for (int y = kWindow.y1; y < kWindow.y2; ++y) {
        for (int x = kWindow.x1; x < kWindow.x2; ++x) {
            const float v = pixelAt(plane, x, y, 1);
            EXPECT_TRUE(std::isfinite(v)) << x << ", " << y;
            sum += v;
        }
    }

    return sum;
}

// Animates node's knob name from before at kTime to after a frame later, so that rendering the later
// frame changes the value with no knob change in between.
bool
animateKnob(const NodePtr& node,
            const char* name,
            double before,
            double after)
{
    KnobDoublePtr knob = std::dynamic_pointer_cast<KnobDouble>(node->getKnobByName(name));
    if (!knob) {
        return false;
    }
    knob->setValueAtTime(kTime, before, ViewSpec::all(), 0);
    knob->setValueAtTime(kTime + 1., after, ViewSpec::all(), 0);

    return true;
}

} // namespace

// A Focus Distance nearer than the traced Double-Gauss focuses renders at its closest focus, with a
// warning the next render takes back once the focus is in reach.
TEST_F(NativeDefocusTest, TracedFocusNearerThanTheLensReachesRendersAndWarns)
{
    NodePtr source = makeBoxOverBlack(RectI(28, 20, 36, 28), { 1., 1., 1., 1. });
    NodePtr defocus = makeTracedDefocus(source, 12., "Classic Designs/dgauss50");
    ASSERT_TRUE(bool(source) && bool(defocus));
    ASSERT_TRUE(setKnobValues(defocus, kDefocusParamSizeFromLens, { 1. }));
    ASSERT_TRUE(setKnobValues(defocus, kDefocusParamFocalLength, { 50. }));
    ASSERT_TRUE(setKnobValues(defocus, kDefocusParamFStop, { 2.8 }));
    ASSERT_TRUE(setKnobValues(defocus, kDefocusParamObjectDistance, { 1. }));
    ASSERT_TRUE(animateKnob(defocus, kDefocusParamFocusDistance, 0.03, 5.));

    const DefocusParams params = paramsOf(defocus);
    EXPECT_TRUE(std::isfinite(params.size));
    EXPECT_GT(params.size, 0.);
    EXPECT_GT(renderedGreenSum(defocus), 0.);
    const QString warning = persistentMessage(defocus);
    EXPECT_TRUE(warning.contains(QString::fromUtf8("cannot focus closer than"))) << warning.toStdString();

    EXPECT_GT(renderedGreenSum(defocus, kTime + 1.), 0.);
    EXPECT_TRUE(persistentMessage(defocus).isEmpty()) << persistentMessage(defocus).toStdString();
}

// A manual size racks the real focus, so an offset past the one the traced Double-Gauss reaches
// renders at the closest focus and warns.
TEST_F(NativeDefocusTest, TracedManualSizeOffsetNearerThanTheLensReachesWarns)
{
    NodePtr source = makeBoxOverBlack(RectI(28, 20, 36, 28), { 1., 1., 1., 1. });
    NodePtr defocus = makeTracedDefocus(source, 12., "Classic Designs/dgauss50");
    ASSERT_TRUE(bool(source) && bool(defocus));
    ASSERT_TRUE(setKnobValues(defocus, kDefocusParamSizeFromLens, { 0. }));
    ASSERT_TRUE(setKnobValues(defocus, kDefocusParamFocalLength, { 50. }));
    ASSERT_TRUE(setKnobValue(defocus, kDefocusParamFocusMethod, std::string(kDefocusParamFocusMethodFilmbackOffset)));
    ASSERT_TRUE(setKnobValues(defocus, kDefocusParamFilmbackOffset, { 500. }));

    EXPECT_GT(renderedGreenSum(defocus), 0.);
    const QString warning = persistentMessage(defocus);
    EXPECT_TRUE(warning.contains(QString::fromUtf8("cannot focus closer than"))) << warning.toStdString();
}

// A Filmback Offset that puts the sensor inside the traced Double-Gauss renders at the nearest offset
// where the table traces, warning until a render with a valid offset takes the warning back.
TEST_F(NativeDefocusTest, TracedFilmbackOffsetInsideTheLensRendersAndWarns)
{
    NodePtr source = makeBoxOverBlack(RectI(28, 20, 36, 28), { 1., 1., 1., 1. });
    NodePtr defocus = makeTracedDefocus(source, 12., "Classic Designs/dgauss50");
    ASSERT_TRUE(bool(source) && bool(defocus));
    ASSERT_TRUE(setKnobValues(defocus, kDefocusParamSizeFromLens, { 1. }));
    ASSERT_TRUE(setKnobValues(defocus, kDefocusParamFocalLength, { 50. }));
    ASSERT_TRUE(setKnobValues(defocus, kDefocusParamFStop, { 2.8 }));
    ASSERT_TRUE(setKnobValue(defocus, kDefocusParamFocusMethod, std::string(kDefocusParamFocusMethodFilmbackOffset)));
    ASSERT_TRUE(animateKnob(defocus, kDefocusParamFilmbackOffset, -200., -1.));

    EXPECT_GT(renderedGreenSum(defocus), 0.);
    const QString warning = persistentMessage(defocus);
    EXPECT_TRUE(warning.contains(QString::fromUtf8("sensor inside the lens"))) << warning.toStdString();

    // The render traced the limit, which the node's own depth of field now holds the offset at.
    const DefocusParams held = paramsOf(defocus);
    Optics::Prescription lens;
    std::string error;
    ASSERT_TRUE(Optics::LensDatabase::shared().prescription("Classic Designs/dgauss50", &lens, &error)) << error;
    LensTrace::LensSensorLimit limit;
    std::string catalogueError;
    const Optics::GlassCatalogue& catalogue = Optics::GlassCatalogue::shared(&catalogueError);
    ASSERT_TRUE(LensTrace::LensTableCache::global().knownSensorLimit(lens, catalogue, held.traced.table, &limit));
    EXPECT_GT(limit.limitMm, -200.);
    EXPECT_LT(limit.limitMm, 0.);
    LensTrace::LensFocusClamp atLimit;
    atLimit.sensorInside = true;
    atLimit.filmbackOffsetMm = limit.limitMm;
    EXPECT_TRUE(warning.contains(QString::fromUtf8(tracedFocusWarning(atLimit, 1000., "m").c_str()))) << warning.toStdString();

    EXPECT_GT(renderedGreenSum(defocus, kTime + 1.), 0.);
    EXPECT_TRUE(persistentMessage(defocus).isEmpty()) << persistentMessage(defocus).toStdString();
}

// A manual size builds the table by the focus a Filmback Offset gives, so an offset that puts the
// sensor inside the traced Double-Gauss renders at the nearest valid offset and warns as the lens's
// size does, until a render with a valid offset takes the warning back.
TEST_F(NativeDefocusTest, TracedManualSizeOffsetInsideTheLensRendersAndWarns)
{
    NodePtr source = makeBoxOverBlack(RectI(28, 20, 36, 28), { 1., 1., 1., 1. });
    NodePtr defocus = makeTracedDefocus(source, 12., "Classic Designs/dgauss50");
    ASSERT_TRUE(bool(source) && bool(defocus));
    ASSERT_TRUE(setKnobValues(defocus, kDefocusParamSizeFromLens, { 0. }));
    ASSERT_TRUE(setKnobValues(defocus, kDefocusParamFocalLength, { 50. }));
    ASSERT_TRUE(setKnobValue(defocus, kDefocusParamFocusMethod, std::string(kDefocusParamFocusMethodFilmbackOffset)));
    ASSERT_TRUE(animateKnob(defocus, kDefocusParamFilmbackOffset, -200., -1.));

    EXPECT_GT(renderedGreenSum(defocus), 0.);
    const QString warning = persistentMessage(defocus);
    EXPECT_TRUE(warning.contains(QString::fromUtf8("sensor inside the lens"))) << warning.toStdString();

    const DefocusParams held = paramsOf(defocus);
    ASSERT_TRUE(std::isfinite(held.sensorHeldOffsetMm));
    EXPECT_GT(held.sensorHeldOffsetMm, -200.);
    LensTrace::LensFocusClamp atHold;
    atHold.sensorInside = true;
    atHold.filmbackOffsetMm = held.sensorHeldOffsetMm;
    EXPECT_TRUE(warning.contains(QString::fromUtf8(tracedFocusWarning(atHold, 1000., "m").c_str()))) << warning.toStdString();

    EXPECT_GT(renderedGreenSum(defocus, kTime + 1.), 0.);
    EXPECT_TRUE(persistentMessage(defocus).isEmpty()) << persistentMessage(defocus).toStdString();
}

// A front group at the end of its travel is named whichever other clamp the warning leads with.
TEST(TracedFocusWarning, NamesTheFrontGroupBesideAnotherClamp)
{
    const std::string group = "front anamorphic group cannot travel far enough";
    LensTrace::LensFocusClamp closest;
    closest.nearFocus = true;
    closest.frontGroupLimit = true;
    closest.focusDistanceMm = 70.;
    const std::string closestWarning = tracedFocusWarning(closest, 1000., "m");
    EXPECT_NE(closestWarning.find("cannot focus closer than 0.07 m"), std::string::npos) << closestWarning;
    EXPECT_NE(closestWarning.find(group), std::string::npos) << closestWarning;

    LensTrace::LensFocusClamp inside;
    inside.sensorInside = true;
    inside.frontGroupLimit = true;
    inside.filmbackOffsetMm = -12.5;
    const std::string insideWarning = tracedFocusWarning(inside, 1000., "m");
    EXPECT_NE(insideWarning.find("sensor inside the lens"), std::string::npos) << insideWarning;
    EXPECT_NE(insideWarning.find(group), std::string::npos) << insideWarning;

    inside.frontGroupLimit = false;
    EXPECT_EQ(tracedFocusWarning(inside, 1000., "m").find(group), std::string::npos);
}

TEST(BokehHighlightShape, DefaultsMatchTheLinearBoostBitForBit)
{
    BokehHighlight h;
    h.threshold = 0.7f;
    h.gain = 5.f;
    for (int i = 0; i < 1000; ++i) {
        const float v = (float)i * 0.013f;
        const float linear = (v > h.threshold) ? h.threshold + (v - h.threshold) * h.gain : v;
        const float inverse = (v > h.threshold) ? h.threshold + (v - h.threshold) / h.gain : v;
        EXPECT_EQ(linear, h.boost(v));
        EXPECT_EQ(inverse, h.unboost(v));
    }
    EXPECT_FALSE(BokehHighlight().isActive());
}

TEST(BokehHighlightShape, NeverDarkensAndLeavesValuesAtTheRolloffAlone)
{
    unsigned state = 12345u;
    const auto next = [&state]() {
        state = state * 1664525u + 1013904223u;

        return (float)(state >> 8) / (float)(1u << 24);
    };
    const float gammas[] = { 0.5f, 1.f, 2.f, 3.f };
    for (float gamma : gammas) {
        for (float rolloff : { 0.f, 8.f }) {
            BokehHighlight h;
            h.threshold = 1.f;
            h.gain = 4.f;
            h.gamma = gamma;
            h.rolloff = rolloff;
            for (int i = 0; i < 10000; ++i) {
                const float v = next() * 12.f;
                const float boosted = h.boost(v);
                EXPECT_GE(boosted, v) << "gamma " << gamma << " rolloff " << rolloff << " v " << v;
                if (rolloff > 0.f && v >= rolloff) {
                    EXPECT_EQ(v, boosted);
                }
            }
        }
    }
}

TEST(BokehHighlightShape, GammaTwoBoostsJustAboveTheThresholdLess)
{
    BokehHighlight linear;
    linear.threshold = 1.f;
    linear.gain = 4.f;
    BokehHighlight squared = linear;
    squared.gamma = 2.f;
    const float v = 1.1f;
    EXPECT_LT(squared.boost(v), linear.boost(v));
    EXPECT_GE(squared.boost(v), v);
}

TEST(BokehHighlightShape, UnboostInvertsTheShapedBoost)
{
    BokehHighlight h;
    h.threshold = 1.f;
    h.gain = 4.f;
    h.gamma = 2.f;
    h.rolloff = 8.f;
    for (float v = 1.05f; v < 7.9f; v += 0.37f) {
        EXPECT_NEAR(v, h.unboost(h.boost(v)), 1e-3f) << v;
    }
}

TEST(BokehHighlightShape, RolloffStaysFiniteWhenTheShapedBoostOverflows)
{
    BokehHighlight h;
    h.threshold = 1.f;
    h.gamma = 10.f;
    h.rolloff = 1e6f;
    for (float v : { 2.f, 1e3f, 1e5f, 9.9e5f }) {
        const float boosted = h.boost(v);
        EXPECT_TRUE(std::isfinite(boosted)) << v;
        EXPECT_GE(boosted, v) << v;
        EXPECT_LT(boosted, h.rolloff) << v;
    }
    h.rolloff = 3e38f;
    const float boosted = h.boost(1e30f);
    EXPECT_TRUE(std::isfinite(boosted));
    EXPECT_GE(boosted, 1e30f);
}

TEST(BokehHighlightShape, ShapedBoostIsMonotoneAndInvertible)
{
    const float gammas[] = { 0.1f, 0.5f, 2.f, 10.f };
    const float gains[] = { 1.f, 4.f, 1000.f };
    const float rolloffs[] = { 0.f, 1.5f, 8.f, 100.f };
    for (float gamma : gammas) {
        for (float gain : gains) {
            for (float rolloff : rolloffs) {
                BokehHighlight h;
                h.threshold = 1.f;
                h.gain = gain;
                h.gamma = gamma;
                h.rolloff = rolloff;
                const float top = (rolloff > 0.f) ? 1.2f * rolloff : 4.f;
                float previous = h.boost(0.f);
                for (int i = 1; i <= 2000; ++i) {
                    const float v = top * (float)i / 2000.f;
                    const float b = h.boost(v);
                    EXPECT_GE(b, previous - 1e-6f * std::fabs(previous)) << gamma << " " << gain << " " << rolloff << " " << v;
                    if (rolloff > 0.f && v < rolloff) {
                        EXPECT_LT(b, rolloff) << gamma << " " << gain << " " << rolloff << " " << v;
                    }
                    EXPECT_NEAR(v, h.unboost(b), 1e-3f * std::max(1.f, v)) << gamma << " " << gain << " " << rolloff << " " << v;
                    previous = b;
                }
            }
        }
    }
}

TEST_F(NativeDefocusTest, CreativeKnobsDefaultToNeutralTerms)
{
    NodePtr point = makeBoxOverBlack(RectI(32, 24, 33, 25), { 1., 1., 1., 1. });
    ASSERT_TRUE(bool(point));
    NodePtr defocus = makeTracedDefocus(point, 12., "Classic Designs/dgauss50");
    ASSERT_TRUE(bool(defocus));

    DefocusParams params = paramsOf(defocus);
    EXPECT_TRUE(params.traced.table.terms.neutral());
    EXPECT_FALSE(params.traced.flipInternals);
    EXPECT_FALSE(params.traced.table.colour);

    ASSERT_TRUE(setKnobValues(defocus, kLensCreativeCaRedBlue, { 0.03 }));
    ASSERT_TRUE(setKnobValues(defocus, kLensCreativeLobes, { 0.02 }));
    ASSERT_TRUE(setKnobValues(defocus, kLensCreativeFlipInternals, { 1. }));
    params = paramsOf(defocus);
    EXPECT_EQ(0.03, params.traced.table.terms.caRedBlue);
    EXPECT_EQ(0.02, params.traced.table.terms.lobes);
    EXPECT_TRUE(params.traced.flipInternals);
    EXPECT_TRUE(params.traced.table.colour) << "a colour offset traces each channel";
}

TEST_F(NativeDefocusTest, CreativeTermChangesTheTracedOutput)
{
    const int cx = 32;
    const int cy = 24;
    NodePtr point = makeBoxOverBlack(RectI(cx, cy, cx + 1, cy + 1), { 1., 1., 1., 1. });
    ASSERT_TRUE(bool(point));
    NodePtr defocus = makeTracedDefocus(point, 12., "Classic Designs/dgauss50");
    ASSERT_TRUE(bool(defocus));

    RenderedPlane neutral;
    ASSERT_TRUE(renderRGBA(defocus, kWindow, &neutral));
    EXPECT_TRUE(persistentMessage(defocus).isEmpty()) << persistentMessage(defocus).toStdString();
    EXPECT_LT(pixelAt(neutral, cx, cy, 0), 0.5f) << "the point is defocused";

    ASSERT_TRUE(setKnobValues(defocus, kLensCreativeImpression, { 0.05 }));
    RenderedPlane creative;
    ASSERT_TRUE(renderRGBA(defocus, kWindow, &creative));
    EXPECT_TRUE(persistentMessage(defocus).isEmpty()) << persistentMessage(defocus).toStdString();
    EXPECT_GT(neighbourhoodDifference(neutral, cx, cy, creative, cx, cy, 7), 1e-3);

    ASSERT_TRUE(setKnobValues(defocus, kLensCreativeImpression, { 0. }));
    RenderedPlane back;
    ASSERT_TRUE(renderRGBA(defocus, kWindow, &back));
    EXPECT_LT(neighbourhoodDifference(neutral, cx, cy, back, cx, cy, 7), 1e-6) << "zero impression is neutral again";
}
