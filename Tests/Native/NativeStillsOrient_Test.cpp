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

#include <optional>
#include <string>

#include <gtest/gtest.h>

#include <QString>

#include "BaseTest.h"
#include "NativeParity.h"
#include "RawTestSource.h"

#include "Engine/AppInstance.h"
#include "Engine/EffectInstance.h"
#include "Engine/Format.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/NodeMetadata.h"
#include "Engine/Nodes/IO/RawMetadata.h"
#include "Engine/Nodes/Metadata/ImageMetadata.h"
#include "Engine/Nodes/Transform/StillsOrient.h"
#include "Engine/Project.h"
#include "Engine/RectD.h"
#include "Engine/RectI.h"
#include "Engine/RenderScale.h"
#include "Engine/ViewIdx.h"

NATRON_NAMESPACE_USING

namespace {

const double kTime = 1.;
const int kWidth = 5;
const int kHeight = 3;

// Every pixel and channel of the source has a value of its own, so any misplaced pixel shows.
float
pattern(int x,
        int y,
        int c)
{
    return (float)(1 + x + 10 * y + 100 * c);
}

StillsOrientMath::Orientation
orientation(int xx,
            int xy,
            int yx,
            int yy)
{
    StillsOrientMath::Orientation o;
    o.xx = xx;
    o.xy = xy;
    o.yx = yx;
    o.yy = yy;

    return o;
}

struct SourcePixel {
    int x;
    int y;
};

using SourceOf = SourcePixel (*)(int x, int y);

// For each EXIF value, the source pixel that output pixel (x, y) shows, in Natron's y-up pixel
// coordinates on a kWidth x kHeight source.
struct ExifCase {
    int exif;
    SourceOf sourceOf;
    bool swapsAxes;
};

const ExifCase kExifCases[] = {
    { 1, [](int x, int y) { return SourcePixel { x, y }; }, false },
    { 2, [](int x, int y) { return SourcePixel { kWidth - 1 - x, y }; }, false },
    { 3, [](int x, int y) { return SourcePixel { kWidth - 1 - x, kHeight - 1 - y }; }, false },
    { 4, [](int x, int y) { return SourcePixel { x, kHeight - 1 - y }; }, false },
    { 5, [](int x, int y) { return SourcePixel { kWidth - 1 - y, kHeight - 1 - x }; }, true },
    { 6, [](int x, int y) { return SourcePixel { kWidth - 1 - y, x }; }, true },
    { 7, [](int x, int y) { return SourcePixel { y, x }; }, true },
    { 8, [](int x, int y) { return SourcePixel { y, kHeight - 1 - x }; }, true },
};

ImageMetadata
exifOrientation(int value)
{
    ImageMetadata metadata;
    metadata.setInt(kExifMetadataOrientation, value);

    return metadata;
}

} // namespace

TEST(StillsOrientMath, ExifValuesMapToTheirTurnsAndMirrors)
{
    using namespace StillsOrientMath;

    EXPECT_TRUE(fromExif(1).isIdentity());
    // 6: the camera was turned a quarter clockwise, so the picture turns 90 degrees clockwise.
    EXPECT_EQ(orientation(0, 1, -1, 0), fromExif(6));
    EXPECT_EQ(orientation(-1, 0, 0, -1), fromExif(3));
    EXPECT_EQ(orientation(0, -1, 1, 0), fromExif(8));
    EXPECT_EQ(orientation(-1, 0, 0, 1), fromExif(2));
    EXPECT_EQ(orientation(1, 0, 0, -1), fromExif(4));
    EXPECT_EQ(orientation(0, -1, -1, 0), fromExif(5));
    EXPECT_EQ(orientation(0, 1, 1, 0), fromExif(7));
    EXPECT_TRUE(fromExif(0).isIdentity());
    EXPECT_TRUE(fromExif(9).isIdentity());
}

TEST(StillsOrientMath, ManualTurnsMatchTheirExifValues)
{
    using namespace StillsOrientMath;

    EXPECT_TRUE(fromManual(0, false, false).isIdentity());
    EXPECT_EQ(fromExif(6), fromManual(1, false, false));
    EXPECT_EQ(fromExif(3), fromManual(2, false, false));
    EXPECT_EQ(fromExif(8), fromManual(3, false, false));
    EXPECT_EQ(fromExif(2), fromManual(0, true, false));
    EXPECT_EQ(fromExif(4), fromManual(0, false, true));
    EXPECT_EQ(fromExif(3), fromManual(0, true, true));
    EXPECT_EQ(fromExif(5), fromManual(1, true, false));
}

TEST(StillsOrientMath, QuarterTurnsSwapTheFormat)
{
    using namespace StillsOrientMath;

    EXPECT_EQ(RectI(0, 0, 48, 64), orientedFormat(RectI(0, 0, 64, 48), fromExif(6)));
    EXPECT_EQ(RectI(0, 0, 48, 64), orientedFormat(RectI(0, 0, 64, 48), fromExif(8)));
    EXPECT_EQ(RectI(0, 0, 64, 48), orientedFormat(RectI(0, 0, 64, 48), fromExif(3)));
    EXPECT_DOUBLE_EQ(0.5, orientedPixelAspectRatio(2., fromExif(6)));
    EXPECT_DOUBLE_EQ(2., orientedPixelAspectRatio(2., fromExif(2)));
}

class NativeStillsOrientTest
    : public BaseTest {
protected:
    virtual void SetUp() OVERRIDE
    {
        registerRawTestSourceOnce();
        BaseTest::SetUp();
    }

    void resetProject(int width,
                      int height)
    {
        ProjectPtr project = getApp()->getProject();
        project->reset(false, true);
        project->setOrAddProjectFormat(Format(0, 0, width, height, "nativeStillsOrient", 1.));
    }

    // A kWidth x kHeight source of pattern carrying metadata, under a StillsOrient.
    NodePtr createChain(const ImageMetadata& metadata)
    {
        resetProject(kWidth, kHeight);
        NodePtr source = createNode(QString::fromUtf8(kImageTestSourceID));
        NodePtr node = createNode(QString::fromUtf8(PLUGINID_NATRON_STILLSORIENT), PLUGIN_MAJOR_NATRON_STILLSORIENT);
        EXPECT_TRUE(source != nullptr && node != nullptr);
        if (!source || !node) {
            return NodePtr();
        }
        dynamic_cast<RawTestSource*>(source->getEffectInstance().get())->setRaw(RectI(0, 0, kWidth, kHeight), 4, pattern, metadata);
        connectNodes(source, node, 0, true);

        return node;
    }

    static StillsOrient* effectOf(const NodePtr& node)
    {
        return node ? dynamic_cast<StillsOrient*>(node->getEffectInstance().get()) : NULL;
    }

    static RectI outputFormat(const NodePtr& node)
    {
        return node->getEffectInstance()->getTimeInvariantMetadata()->getOutputFormat();
    }

    static RectI pixelRegionOfDefinition(const NodePtr& node)
    {
        EffectInstancePtr effect = node->getEffectInstance();
        RectD rod;
        bool isProjectFormat = false;
        const StatusEnum stat = effect->getRegionOfDefinition_public(effect->getRenderHash(), kTime, RenderScale::fromMipmapLevel(0), ViewIdx(0), &rod, &isProjectFormat);
        EXPECT_NE(eStatusFailed, stat);

        return rod.toPixelEnclosing(0, 1.);
    }

    static RenderedPlane render(const NodePtr& node,
                                const RectI& window)
    {
        RenderedPlane plane;
        std::string error;

        EXPECT_TRUE(renderRawTestPlane(node, window, &plane, &error)) << error;

        return plane;
    }

    // Every pixel of the output is exactly the source pixel sourceOf names.
    static void expectRemap(const NodePtr& node,
                            const RectI& format,
                            SourceOf sourceOf)
    {
        const RenderedPlane plane = render(node, format);
        ASSERT_EQ(4u, plane.channels.size());
        for (int y = format.y1; y < format.y2; ++y) {
            for (int x = format.x1; x < format.x2; ++x) {
                const SourcePixel s = sourceOf(x, y);
                for (int c = 0; c < 4; ++c) {
                    ASSERT_EQ(pattern(s.x, s.y, c), rawTestPlaneValue(plane, x, y, c)) << x << "," << y << " channel " << c;
                }
            }
        }
    }
};

TEST_F(NativeStillsOrientTest, KnobsHaveTheirLabelsAndDefaults)
{
    NodePtr node = createChain(ImageMetadata());
    ASSERT_TRUE(bool(node));

    const struct {
        const char* name;
        const char* label;
    } labels[] = {
        { kStillsOrientParamMode, "Mode" },
        { kStillsOrientParamRotation, "Rotation" },
        { kStillsOrientParamFlipHorizontal, "Flip Horizontal" },
        { kStillsOrientParamFlipVertical, "Flip Vertical" },
    };
    for (const auto& l : labels) {
        KnobIPtr knob = node->getKnobByName(l.name);
        ASSERT_TRUE(knob != nullptr) << l.name;
        EXPECT_EQ(std::string(l.label), knob->getLabel()) << l.name;
    }
    KnobChoicePtr mode = std::dynamic_pointer_cast<KnobChoice>(node->getKnobByName(kStillsOrientParamMode));
    ASSERT_TRUE(mode != nullptr);
    EXPECT_EQ("auto", mode->getActiveEntry().id);
    EXPECT_TRUE(node->getKnobByName(kUnPremultByKnobName) == nullptr);
}

TEST_F(NativeStillsOrientTest, NoOrientationLeavesTheSourceAlone)
{
    NodePtr node = createChain(ImageMetadata());
    ASSERT_TRUE(bool(node));

    EXPECT_EQ(RectI(0, 0, kWidth, kHeight), outputFormat(node));
    expectRemap(node, RectI(0, 0, kWidth, kHeight), kExifCases[0].sourceOf);
}

class NativeStillsOrientExifTest
    : public NativeStillsOrientTest,
      public ::testing::WithParamInterface<ExifCase> {
};

TEST_P(NativeStillsOrientExifTest, AutoRemapsEveryPixelExactly)
{
    const ExifCase& c = GetParam();
    NodePtr node = createChain(exifOrientation(c.exif));
    ASSERT_TRUE(bool(node));
    StillsOrient* effect = effectOf(node);
    ASSERT_TRUE(effect != NULL);

    const RectI format = c.swapsAxes ? RectI(0, 0, kHeight, kWidth) : RectI(0, 0, kWidth, kHeight);
    EXPECT_EQ(StillsOrientMath::fromExif(c.exif), effect->getOrientation(kTime, ViewIdx(0)));
    EXPECT_EQ(format, outputFormat(node));
    EXPECT_EQ(format, pixelRegionOfDefinition(node));
    expectRemap(node, format, c.sourceOf);
    // The pixels now stand upright, so a writer must not turn them again.
    EXPECT_EQ(std::optional<int>(1), effect->getOutputMetadata(kTime, ViewIdx(0)).getInt(kExifMetadataOrientation));
}

INSTANTIATE_TEST_CASE_P(AllExifValues, NativeStillsOrientExifTest, ::testing::ValuesIn(kExifCases));

TEST_F(NativeStillsOrientTest, ManualIgnoresTheMetadata)
{
    NodePtr node = createChain(exifOrientation(6));
    ASSERT_TRUE(bool(node));
    ASSERT_TRUE(setKnobValue(node, kStillsOrientParamMode, std::string("manual")));

    EXPECT_EQ(RectI(0, 0, kWidth, kHeight), outputFormat(node));
    expectRemap(node, RectI(0, 0, kWidth, kHeight), kExifCases[0].sourceOf);

    ASSERT_TRUE(setKnobValue(node, kStillsOrientParamRotation, std::string("180")));
    expectRemap(node, RectI(0, 0, kWidth, kHeight), kExifCases[2].sourceOf);
}

TEST_F(NativeStillsOrientTest, ManualQuarterTurnSwapsTheFormat)
{
    NodePtr node = createChain(ImageMetadata());
    ASSERT_TRUE(bool(node));
    ASSERT_TRUE(setKnobValue(node, kStillsOrientParamMode, std::string("manual")));
    ASSERT_TRUE(setKnobValue(node, kStillsOrientParamRotation, std::string("90")));

    const RectI format(0, 0, kHeight, kWidth);
    EXPECT_EQ(format, outputFormat(node));
    EXPECT_EQ(format, pixelRegionOfDefinition(node));
    expectRemap(node, format, kExifCases[5].sourceOf);

    ASSERT_TRUE(setKnobValues(node, kStillsOrientParamFlipHorizontal, { 1. }));
    expectRemap(node, format, kExifCases[4].sourceOf);
}
