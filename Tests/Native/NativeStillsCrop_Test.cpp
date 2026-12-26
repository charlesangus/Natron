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
#include <list>
#include <memory>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include <ofxNatron.h>

#include <QCoreApplication>
#include <QString>
#include <QTemporaryDir>

#include "BaseTest.h"
#include "NativeMetadataTestEffect.h"
#include "NativeParity.h"
#include "RawTestSource.h"

#include "Engine/AppInstance.h"
#include "Engine/ChoiceOption.h"
#include "Engine/EffectInstance.h"
#include "Engine/Format.h"
#include "Engine/ImageLayerDesc.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/NodeColorSampler.h"
#include "Engine/NodeMetadata.h"
#include "Engine/Nodes/Image/EdgeModeKnob.h"
#include "Engine/Nodes/Image/Resampler.h"
#include "Engine/Nodes/Transform/Reformat.h"
#include "Engine/Nodes/Transform/StillsCrop.h"
#include "Engine/ParallelRenderArgs.h"
#include "Engine/Project.h"
#include "Engine/RectD.h"
#include "Engine/RectI.h"
#include "Engine/RenderContext.h"
#include "Engine/RenderScale.h"
#include "Engine/ViewIdx.h"

NATRON_NAMESPACE_USING

namespace {

const double kTime = 1.;

float
pattern(int x,
        int y,
        int c)
{
    if (c == 3) {
        return 1.f;
    }

    return (float)(0.2 + 0.1 * c + 0.3 * std::sin(x * 0.21 + c) * std::cos(y * 0.17));
}

std::string
activeChoice(const NodePtr& node,
             const std::string& name)
{
    KnobChoicePtr knob = std::dynamic_pointer_cast<KnobChoice>(node->getKnobByName(name));

    return knob ? knob->getActiveEntry().id : std::string();
}

RectI
outputFormat(const NodePtr& node)
{
    return node->getEffectInstance()->getTimeInvariantMetadata()->getOutputFormat();
}

RectI
pixelRegionOfDefinition(const NodePtr& node,
                        unsigned mipmapLevel)
{
    EffectInstancePtr effect = node->getEffectInstance();
    RectD rod;
    bool isProjectFormat = false;
    const StatusEnum stat = effect->getRegionOfDefinition_public(effect->getRenderHash(), kTime, RenderScale::fromMipmapLevel(mipmapLevel), ViewIdx(0), &rod, &isProjectFormat);
    EXPECT_NE(eStatusFailed, stat);

    return rod.toPixelEnclosing(mipmapLevel, 1.);
}

RectI
projectFormat(const AppInstancePtr& app)
{
    Format f;
    app->getProject()->getProjectDefaultFormat(&f);

    return RectI(f.x1, f.y1, f.x2, f.y2);
}

std::list<Format>
additionalFormats(const AppInstancePtr& app)
{
    std::list<Format> formats;
    app->getProject()->getAdditionalFormats(&formats);

    return formats;
}

bool
hasFormat(const AppInstancePtr& app,
          int width,
          int height)
{
    const std::list<Format> formats = additionalFormats(app);

    return std::find(formats.begin(), formats.end(), Format(0, 0, width, height, "", 1.)) != formats.end();
}

} // namespace

class NativeStillsCropTest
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
        project->setAutoSetProjectFormatEnabled(true);
        project->setOrAddProjectFormat(Format(0, 0, width, height, "nativeStillsCrop", 1.));
    }

    NodePtr makeNode()
    {
        NodePtr node = createNode(QString::fromUtf8(PLUGINID_NATRON_STILLSCROP), PLUGIN_MAJOR_NATRON_STILLSCROP);
        EXPECT_TRUE(bool(node));

        return node;
    }

    // A source of width x height pixels of pattern, under a StillsCrop.
    NodePtr createChain(int width,
                        int height)
    {
        resetProject(width, height);
        NodePtr source = createNode(QString::fromUtf8(kImageTestSourceID));
        NodePtr node = makeNode();
        EXPECT_TRUE(source && node);
        if (!source || !node) {
            return NodePtr();
        }
        dynamic_cast<RawTestSource*>(source->getEffectInstance().get())->setRaw(RectI(0, 0, width, height), 4, pattern, ImageMetadata());
        connectNodes(source, node, 0, true);

        return node;
    }

    // A source with a format of its own, width x height, which the project format never feeds
    // back into, under a StillsCrop with setsProjectFormat on and aspect Free.
    NodePtr createFormatChain(int width,
                              int height)
    {
        resetProject(width, height);
        NodePtr source = createNode(QString::fromUtf8(kTestPluginIDMetadataSource));
        NodePtr node = makeNode();
        EXPECT_TRUE(source && node);
        if (!source || !node) {
            return NodePtr();
        }
        EXPECT_TRUE(setKnobValues(source, "format", { (double)width, (double)height }));
        connectNodes(source, node, 0, true);
        EXPECT_TRUE(setKnobValue(node, kStillsCropParamAspect, std::string("free")));
        EXPECT_TRUE(setKnobValues(node, kStillsCropParamSetsProjectFormat, { 1. }));

        return node;
    }

    static StillsCrop* effectOf(const NodePtr& node)
    {
        return node ? dynamic_cast<StillsCrop*>(node->getEffectInstance().get()) : NULL;
    }

    static RenderedPlane render(const NodePtr& node,
                                const RectI& window)
    {
        RenderedPlane plane;
        std::string error;

        EXPECT_TRUE(renderRawTestPlane(node, window, &plane, &error)) << error;

        return plane;
    }
};

TEST_F(NativeStillsCropTest, KnobsHaveTheirNamesLabelsAndDefaults)
{
    resetProject(64, 48);
    NodePtr node = makeNode();
    ASSERT_TRUE(bool(node));

    const struct {
        const char* name;
        const char* label;
    } labels[] = {
        { kStillsCropParamRotation, "Rotation" },
        { kStillsCropParamAspect, "Aspect" },
        { kStillsCropParamCustomAspect, "Custom Aspect" },
        { kStillsCropParamOrientation, "Orientation" },
        { kStillsCropParamSwapOrientation, "Swap Orientation" },
        { kStillsCropParamMarginLeft, "Margin Left" },
        { kStillsCropParamMarginRight, "Margin Right" },
        { kStillsCropParamMarginTop, "Margin Top" },
        { kStillsCropParamMarginBottom, "Margin Bottom" },
        { kStillsCropParamAutoCrop, "Auto Crop" },
        { kStillsCropParamResetCrop, "Reset Crop" },
        { kStillsCropParamGuides, "Guides" },
        { kStillsCropParamGuidesFlip, "Guides Flip" },
        { kStillsCropParamGridHorizontal, "Grid Horizontal" },
        { kStillsCropParamGridVertical, "Grid Vertical" },
        { kStillsCropParamGridSubdivisions, "Grid Subdivisions" },
        { kStillsCropParamSetsProjectFormat, "Sets Project Format" },
    };
    for (const auto& l : labels) {
        KnobIPtr knob = node->getKnobByName(l.name);
        ASSERT_TRUE(bool(knob)) << l.name;
        EXPECT_EQ(std::string(l.label), knob->getLabel()) << l.name;
    }

    const char* const zeroDoubles[] = { kStillsCropParamRotation, kStillsCropParamMarginLeft, kStillsCropParamMarginRight, kStillsCropParamMarginTop,
                                        kStillsCropParamMarginBottom };
    for (const char* name : zeroDoubles) {
        KnobDoublePtr knob = std::dynamic_pointer_cast<KnobDouble>(node->getKnobByName(name));
        ASSERT_TRUE(bool(knob)) << name;
        EXPECT_EQ(0., knob->getValue()) << name;
        EXPECT_TRUE(knob->isAnimationEnabled()) << name;
        EXPECT_TRUE(knob->getIsMetadataSlave()) << name;
    }
    KnobDoublePtr customAspect = std::dynamic_pointer_cast<KnobDouble>(node->getKnobByName(kStillsCropParamCustomAspect));
    ASSERT_TRUE(bool(customAspect));
    EXPECT_EQ(2, customAspect->getDimension());
    EXPECT_EQ(3., customAspect->getValue(0));
    EXPECT_EQ(2., customAspect->getValue(1));
    EXPECT_TRUE(customAspect->getIsSecret());

    EXPECT_EQ("original", activeChoice(node, kStillsCropParamAspect));
    EXPECT_EQ("auto", activeChoice(node, kStillsCropParamOrientation));
    EXPECT_EQ("ruleOfThirds", activeChoice(node, kStillsCropParamGuides));
    EXPECT_EQ("none", activeChoice(node, kStillsCropParamGuidesFlip));
    EXPECT_EQ("cubic", activeChoice(node, kResamplerParamFilterType));
    EXPECT_EQ("black", activeChoice(node, kEdgeModeParam));

    KnobBoolPtr autoCrop = std::dynamic_pointer_cast<KnobBool>(node->getKnobByName(kStillsCropParamAutoCrop));
    ASSERT_TRUE(bool(autoCrop));
    EXPECT_TRUE(autoCrop->getValue());
    KnobBoolPtr setsProjectFormat = std::dynamic_pointer_cast<KnobBool>(node->getKnobByName(kStillsCropParamSetsProjectFormat));
    ASSERT_TRUE(bool(setsProjectFormat));
    EXPECT_FALSE(setsProjectFormat->getValue());
    EXPECT_FALSE(setsProjectFormat->isAnimationEnabled());
    EXPECT_TRUE(setsProjectFormat->isHashExempt());

    const char* const gridKnobs[] = { kStillsCropParamGridHorizontal, kStillsCropParamGridVertical, kStillsCropParamGridSubdivisions };
    for (const char* name : gridKnobs) {
        KnobIntPtr knob = std::dynamic_pointer_cast<KnobInt>(node->getKnobByName(name));
        ASSERT_TRUE(bool(knob)) << name;
        EXPECT_EQ(3, knob->getValue()) << name;
        EXPECT_TRUE(knob->getIsSecret()) << name;
    }
    const char* const guideKnobs[] = { kStillsCropParamGuides, kStillsCropParamGuidesFlip, kStillsCropParamGridHorizontal, kStillsCropParamGridVertical,
                                       kStillsCropParamGridSubdivisions };
    for (const char* name : guideKnobs) {
        KnobIPtr knob = node->getKnobByName(name);
        ASSERT_TRUE(bool(knob)) << name;
        EXPECT_FALSE(knob->isAnimationEnabled()) << name;
        EXPECT_FALSE(knob->getEvaluateOnChange()) << name;
        EXPECT_TRUE(knob->isHashExempt()) << name;
    }
    // The rule of thirds cannot be flipped.
    EXPECT_TRUE(node->getKnobByName(kStillsCropParamGuidesFlip)->getIsSecret());

    ASSERT_TRUE(setKnobValue(node, kStillsCropParamAspect, std::string("custom")));
    EXPECT_FALSE(customAspect->getIsSecret());
    ASSERT_TRUE(setKnobValue(node, kStillsCropParamGuides, std::string("grid")));
    EXPECT_FALSE(node->getKnobByName(kStillsCropParamGridHorizontal)->getIsSecret());
    ASSERT_TRUE(setKnobValue(node, kStillsCropParamGuides, std::string("goldenSpiral")));
    EXPECT_FALSE(node->getKnobByName(kStillsCropParamGuidesFlip)->getIsSecret());
    EXPECT_TRUE(node->getKnobByName(kStillsCropParamGridHorizontal)->getIsSecret());
}

// At its defaults the node changes nothing: the source's format and its pixels, bit for bit.
TEST_F(NativeStillsCropTest, DefaultsAreBitExact)
{
    NodePtr node = createChain(64, 48);
    ASSERT_TRUE(bool(node));
    StillsCrop* effect = effectOf(node);
    ASSERT_TRUE(effect != NULL);

    EXPECT_TRUE(effect->getGeometry(kTime, ViewIdx(0)).identity);
    EXPECT_EQ(RectI(0, 0, 64, 48), outputFormat(node));
    const RenderedPlane plane = render(node, RectI(0, 0, 64, 48));
    ASSERT_EQ(4u, plane.channels.size());
    for (int y = 0; y < 48; ++y) {
        for (int x = 0; x < 64; ++x) {
            for (int c = 0; c < 4; ++c) {
                ASSERT_EQ(pattern(x, y, c), rawTestPlaneValue(plane, x, y, c)) << x << "," << y << " channel " << c;
            }
        }
    }
}

// Margins alone cut out the matching sub-rectangle of the source and move it to (0, 0); the
// output format is that rectangle.
TEST_F(NativeStillsCropTest, MarginsGiveTheSubRectangleAtTheOrigin)
{
    NodePtr node = createChain(64, 48);
    ASSERT_TRUE(bool(node));
    ASSERT_TRUE(setKnobValue(node, kStillsCropParamAspect, std::string("free")));
    ASSERT_TRUE(setKnobValue(node, kResamplerParamFilterType, std::string("impulse")));
    ASSERT_TRUE(setKnobValues(node, kStillsCropParamMarginLeft, { 25. }));
    ASSERT_TRUE(setKnobValues(node, kStillsCropParamMarginRight, { 12.5 }));
    ASSERT_TRUE(setKnobValues(node, kStillsCropParamMarginTop, { 25. }));
    ASSERT_TRUE(setKnobValues(node, kStillsCropParamMarginBottom, { 12.5 }));

    const RectI expected(0, 0, 40, 30);
    EXPECT_EQ(expected, outputFormat(node));
    EXPECT_EQ(expected, pixelRegionOfDefinition(node, 0));
    const RenderedPlane plane = render(node, expected);
    ASSERT_EQ(4u, plane.channels.size());
    for (int y = 0; y < 30; ++y) {
        for (int x = 0; x < 40; ++x) {
            for (int c = 0; c < 4; ++c) {
                ASSERT_EQ(pattern(x + 16, y + 6, c), rawTestPlaneValue(plane, x, y, c)) << x << "," << y << " channel " << c;
            }
        }
    }
}

// Margins and an aspect that ask for a fraction of a pixel still cut on pixel edges, so the
// default filter, at its zero offset, leaves every pixel alone.
TEST_F(NativeStillsCropTest, UnalignedMarginsAreBitExact)
{
    NodePtr node = createChain(65, 49);
    ASSERT_TRUE(bool(node));
    ASSERT_EQ("cubic", activeChoice(node, kResamplerParamFilterType));
    ASSERT_TRUE(setKnobValue(node, kStillsCropParamAspect, std::string("3:2")));
    ASSERT_TRUE(setKnobValues(node, kStillsCropParamMarginLeft, { 10. }));
    ASSERT_TRUE(setKnobValues(node, kStillsCropParamMarginRight, { 7. }));
    ASSERT_TRUE(setKnobValues(node, kStillsCropParamMarginTop, { 5. }));
    ASSERT_TRUE(setKnobValues(node, kStillsCropParamMarginBottom, { 11. }));

    const RectI expected(0, 0, 51, 34);
    EXPECT_EQ(expected, outputFormat(node));
    EXPECT_EQ(expected, pixelRegionOfDefinition(node, 0));
    const RenderedPlane plane = render(node, expected);
    ASSERT_EQ(4u, plane.channels.size());
    for (int y = 0; y < 34; ++y) {
        for (int x = 0; x < 51; ++x) {
            for (int c = 0; c < 4; ++c) {
                ASSERT_EQ(pattern(x + 8, y + 9, c), rawTestPlaneValue(plane, x, y, c)) << x << "," << y << " channel " << c;
            }
        }
    }
}

// A quarter turn counter-clockwise: the source's bottom row becomes the output's right column,
// and Auto orientation makes a landscape source a portrait crop.
TEST_F(NativeStillsCropTest, QuarterTurnIsTheRotatedSource)
{
    NodePtr node = createChain(64, 48);
    ASSERT_TRUE(bool(node));
    ASSERT_TRUE(setKnobValue(node, kResamplerParamFilterType, std::string("impulse")));
    ASSERT_TRUE(setKnobValues(node, kStillsCropParamRotation, { 90. }));

    const RectI expected(0, 0, 48, 64);
    EXPECT_EQ(expected, outputFormat(node));
    const RenderedPlane plane = render(node, expected);
    ASSERT_EQ(4u, plane.channels.size());
    for (int y = 0; y < 64; ++y) {
        for (int x = 0; x < 48; ++x) {
            for (int c = 0; c < 4; ++c) {
                ASSERT_EQ(pattern(y, 47 - x, c), rawTestPlaneValue(plane, x, y, c)) << x << "," << y << " channel " << c;
            }
        }
    }
}

TEST_F(NativeStillsCropTest, PresetAspectOnASquareSource)
{
    NodePtr node = createChain(60, 60);
    ASSERT_TRUE(bool(node));
    ASSERT_TRUE(setKnobValue(node, kStillsCropParamAspect, std::string("3:2")));

    const RectI format = outputFormat(node);
    EXPECT_EQ(RectI(0, 0, 60, 40), format);
    EXPECT_EQ(format.width() * 2, format.height() * 3);
}

// Auto Crop on leaves no empty corner of a 10 degree rotation; off, the corners are transparent.
TEST_F(NativeStillsCropTest, AutoCropRemovesTheEmptyCorners)
{
    NodePtr node = createChain(64, 48);
    ASSERT_TRUE(bool(node));
    ASSERT_TRUE(setKnobValue(node, kResamplerParamFilterType, std::string("impulse")));
    ASSERT_TRUE(setKnobValues(node, kStillsCropParamRotation, { 10. }));

    const RectI cropped = outputFormat(node);
    ASSERT_FALSE(cropped.isNull());
    EXPECT_LT(cropped.width(), 64);
    EXPECT_LT(cropped.height(), 48);
    {
        const RenderedPlane plane = render(node, cropped);
        ASSERT_EQ(4u, plane.channels.size());
        for (int y = cropped.y1; y < cropped.y2; ++y) {
            for (int x = cropped.x1; x < cropped.x2; ++x) {
                ASSERT_EQ(1.f, rawTestPlaneValue(plane, x, y, 3)) << x << "," << y;
            }
        }
    }

    ASSERT_TRUE(setKnobValues(node, kStillsCropParamAutoCrop, { 0. }));
    const RectI whole = outputFormat(node);
    EXPECT_GT(whole.width(), 64);
    EXPECT_GT(whole.height(), 48);
    const RenderedPlane plane = render(node, whole);
    ASSERT_EQ(4u, plane.channels.size());
    const int corners[4][2] = { { whole.x1, whole.y1 }, { whole.x2 - 1, whole.y1 }, { whole.x1, whole.y2 - 1 }, { whole.x2 - 1, whole.y2 - 1 } };
    for (const auto& p : corners) {
        for (int c = 0; c < 4; ++c) {
            EXPECT_EQ(0.f, rawTestPlaneValue(plane, p[0], p[1], c)) << p[0] << "," << p[1] << " channel " << c;
        }
    }
    EXPECT_EQ(1.f, rawTestPlaneValue(plane, whole.width() / 2, whole.height() / 2, 3));
}

// The region of definition scales with the render; the format does not.
TEST_F(NativeStillsCropTest, ProxyScaleHalvesThePixelRegionOnly)
{
    NodePtr node = createChain(64, 48);
    ASSERT_TRUE(bool(node));
    ASSERT_TRUE(setKnobValue(node, kStillsCropParamAspect, std::string("free")));
    ASSERT_TRUE(setKnobValues(node, kStillsCropParamMarginLeft, { 25. }));
    ASSERT_TRUE(setKnobValues(node, kStillsCropParamMarginRight, { 12.5 }));
    ASSERT_TRUE(setKnobValues(node, kStillsCropParamMarginTop, { 25. }));
    ASSERT_TRUE(setKnobValues(node, kStillsCropParamMarginBottom, { 12.5 }));

    EXPECT_EQ(RectI(0, 0, 40, 30), pixelRegionOfDefinition(node, 0));
    EXPECT_EQ(RectI(0, 0, 20, 15), pixelRegionOfDefinition(node, 1));
    EXPECT_EQ(RectI(0, 0, 40, 30), outputFormat(node));
}

TEST_F(NativeStillsCropTest, ProjectFormatFollowsTheCrop)
{
    NodePtr node = createFormatChain(64, 48);
    ASSERT_TRUE(bool(node));
    EXPECT_EQ(RectI(0, 0, 64, 48), projectFormat(getApp()));

    ASSERT_TRUE(setKnobValues(node, kStillsCropParamMarginLeft, { 25. }));
    EXPECT_EQ(RectI(0, 0, 48, 48), projectFormat(getApp()));
    ASSERT_TRUE(setKnobValues(node, kStillsCropParamMarginTop, { 50. }));
    EXPECT_EQ(RectI(0, 0, 48, 24), projectFormat(getApp()));
    EXPECT_EQ(outputFormat(node), projectFormat(getApp()));
}

// Undo re-sets the old value as a GUI edit; the project format follows it back.
TEST_F(NativeStillsCropTest, UndoRestoresTheProjectFormat)
{
    NodePtr node = createFormatChain(64, 48);
    ASSERT_TRUE(bool(node));
    KnobDoublePtr margin = std::dynamic_pointer_cast<KnobDouble>(node->getKnobByName(kStillsCropParamMarginRight));
    ASSERT_TRUE(bool(margin));

    margin->setValue(50., ViewSpec::all(), 0, eValueChangedReasonNatronGuiEdited, NULL);
    EXPECT_EQ(RectI(0, 0, 32, 48), projectFormat(getApp()));
    margin->setValue(0., ViewSpec::all(), 0, eValueChangedReasonNatronGuiEdited, NULL);
    EXPECT_EQ(RectI(0, 0, 64, 48), projectFormat(getApp()));
}

TEST_F(NativeStillsCropTest, ProjectFormatIsLeftAloneWhenOff)
{
    NodePtr node = createFormatChain(64, 48);
    ASSERT_TRUE(bool(node));
    ASSERT_TRUE(setKnobValues(node, kStillsCropParamSetsProjectFormat, { 0. }));

    ASSERT_TRUE(setKnobValues(node, kStillsCropParamMarginLeft, { 25. }));
    EXPECT_EQ(RectI(0, 0, 48, 48), outputFormat(node));
    EXPECT_EQ(RectI(0, 0, 64, 48), projectFormat(getApp()));

    // Turning it back on applies at once.
    ASSERT_TRUE(setKnobValues(node, kStillsCropParamSetsProjectFormat, { 1. }));
    EXPECT_EQ(RectI(0, 0, 48, 48), projectFormat(getApp()));
}

// A project saved with another format gets the crop's back on load.
TEST_F(NativeStillsCropTest, LoadingAProjectSetsTheFormat)
{
    NodePtr node = createFormatChain(64, 48);
    ASSERT_TRUE(bool(node));
    ASSERT_TRUE(setKnobValues(node, kStillsCropParamMarginBottom, { 25. }));
    EXPECT_EQ(RectI(0, 0, 64, 36), projectFormat(getApp()));
    const std::string name = node->getScriptName();
    node.reset();

    ProjectPtr project = getApp()->getProject();
    project->setProjectFormat(Format(0, 0, 100, 80, "nativeStillsCropOther", 1.));
    ASSERT_EQ(RectI(0, 0, 100, 80), projectFormat(getApp()));

    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString dirPath = tmp.path() + QLatin1Char('/');
    const QString fileName = QString::fromUtf8("stillscrop-format.ntpz");
    QString savedFilePath;
    ASSERT_TRUE(project->saveProject(dirPath, fileName, &savedFilePath));
    project->reset(false, true);
    ASSERT_TRUE(project->loadProject(dirPath, fileName));

    NodePtr loaded = project->getNodeByName(name);
    ASSERT_TRUE(bool(loaded));
    EXPECT_EQ(RectI(0, 0, 64, 36), outputFormat(loaded));
    EXPECT_EQ(RectI(0, 0, 64, 36), projectFormat(getApp()));
}

// A source with no format of its own takes the project's: setting that would crop it again.
TEST_F(NativeStillsCropTest, ASourceInTheProjectFormatLeavesItAlone)
{
    NodePtr node = createChain(64, 48);
    ASSERT_TRUE(bool(node));
    ASSERT_TRUE(setKnobValue(node, kStillsCropParamAspect, std::string("free")));
    ASSERT_TRUE(setKnobValues(node, kStillsCropParamSetsProjectFormat, { 1. }));
    ASSERT_TRUE(setKnobValues(node, kStillsCropParamMarginLeft, { 25. }));
    ASSERT_TRUE(setKnobValues(node, kStillsCropParamMarginTop, { 25. }));
    QCoreApplication::processEvents();

    EXPECT_EQ(RectI(0, 0, 48, 36), outputFormat(node));
    EXPECT_EQ(RectI(0, 0, 64, 48), projectFormat(getApp()));
}

// The project's format passes through another node as the project's still.
TEST_F(NativeStillsCropTest, TheProjectFormatIsKnownThroughAnotherCrop)
{
    NodePtr first = createChain(64, 48);
    NodePtr second = makeNode();
    ASSERT_TRUE(first && second);
    ASSERT_TRUE(setKnobValue(first, kStillsCropParamAspect, std::string("free")));
    ASSERT_TRUE(setKnobValues(first, kStillsCropParamMarginLeft, { 25. }));
    connectNodes(first, second, 0, true);
    ASSERT_TRUE(setKnobValues(second, kStillsCropParamSetsProjectFormat, { 1. }));
    QCoreApplication::processEvents();

    EXPECT_EQ(RectI(0, 0, 48, 48), outputFormat(second));
    EXPECT_EQ(RectI(0, 0, 64, 48), projectFormat(getApp()));
}

TEST_F(NativeStillsCropTest, ProjectFormatFollowsTheSourcesFormat)
{
    NodePtr node = createFormatChain(64, 48);
    ASSERT_TRUE(bool(node));
    ASSERT_TRUE(setKnobValues(node, kStillsCropParamMarginLeft, { 25. }));
    ASSERT_EQ(RectI(0, 0, 48, 48), projectFormat(getApp()));
    NodePtr source = node->getInput(0);
    ASSERT_TRUE(bool(source));

    ASSERT_TRUE(setKnobValues(source, "format", { 100., 80. }));
    // What a viewer or a render reads.
    EXPECT_NE(0u, node->getEffectInstance()->getRenderHash());
    QCoreApplication::processEvents();
    EXPECT_EQ(RectI(0, 0, 75, 80), outputFormat(node));
    EXPECT_EQ(RectI(0, 0, 75, 80), projectFormat(getApp()));
}

// However many sizes the crop goes through, only the last stays in the format list, and over a
// save and a load too.
TEST_F(NativeStillsCropTest, ManyCropsLeaveOneFormat)
{
    NodePtr node = createFormatChain(64, 48);
    ASSERT_TRUE(bool(node));
    const std::size_t before = additionalFormats(getApp()).size();

    for (int margin = 1; margin <= 40; ++margin) {
        ASSERT_TRUE(setKnobValues(node, kStillsCropParamMarginLeft, { (double)margin }));
        ASSERT_EQ(outputFormat(node), projectFormat(getApp())) << margin;
    }
    EXPECT_EQ(before + 1, additionalFormats(getApp()).size());
    KnobChoicePtr projectChoice = std::dynamic_pointer_cast<KnobChoice>(getApp()->getProject()->getKnobByName("outputFormat"));
    ASSERT_TRUE(bool(projectChoice));
    EXPECT_EQ(projectChoice->getNumEntries() - 1, projectChoice->getValue());

    const std::string name = node->getScriptName();
    node.reset();
    ProjectPtr project = getApp()->getProject();
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString dirPath = tmp.path() + QLatin1Char('/');
    const QString fileName = QString::fromUtf8("stillscrop-formats.ntpz");
    QString savedFilePath;
    ASSERT_TRUE(project->saveProject(dirPath, fileName, &savedFilePath));
    project->reset(false, true);
    ASSERT_TRUE(project->loadProject(dirPath, fileName));
    EXPECT_EQ(before + 1, additionalFormats(getApp()).size());

    node = project->getNodeByName(name);
    ASSERT_TRUE(bool(node));
    for (int margin = 41; margin <= 60; ++margin) {
        ASSERT_TRUE(setKnobValues(node, kStillsCropParamMarginLeft, { (double)margin }));
    }
    EXPECT_EQ(outputFormat(node), projectFormat(getApp()));
    EXPECT_EQ(before + 1, additionalFormats(getApp()).size());

    // Back at the source's size, which the project had before the crop, the crop's own goes.
    ASSERT_TRUE(setKnobValues(node, kStillsCropParamMarginLeft, { 0. }));
    EXPECT_EQ(RectI(0, 0, 64, 48), projectFormat(getApp()));
    EXPECT_EQ(before, additionalFormats(getApp()).size());
    EXPECT_TRUE(hasFormat(getApp(), 64, 48));
}

TEST_F(NativeStillsCropTest, AFormatInUseOutlivesTheCropsChanges)
{
    NodePtr node = createFormatChain(64, 48);
    ASSERT_TRUE(bool(node));
    ProjectPtr project = getApp()->getProject();
    project->setOrAddProjectFormat(Format(0, 0, 40, 48, "nativeStillsCropKept", 1.));
    ASSERT_TRUE(hasFormat(getApp(), 40, 48));
    ASSERT_TRUE(setKnobValues(node, kStillsCropParamMarginLeft, { 25. }));
    ASSERT_TRUE(hasFormat(getApp(), 48, 48));

    NodePtr reformat = createNode(QString::fromUtf8(PLUGINID_NATRON_REFORMAT), PLUGIN_MAJOR_NATRON_REFORMAT);
    ASSERT_TRUE(bool(reformat));
    KnobChoicePtr choice = std::dynamic_pointer_cast<KnobChoice>(reformat->getKnobByName(kNatronParamFormatChoice));
    ASSERT_TRUE(bool(choice));
    choice->setValue(choice->getNumEntries() - 1);
    const std::string chosen = choice->getActiveEntry().id;

    // 40x48 on the way, the format the project already had, then 32x48.
    ASSERT_TRUE(setKnobValues(node, kStillsCropParamMarginLeft, { 37.5 }));
    EXPECT_EQ(RectI(0, 0, 40, 48), projectFormat(getApp()));
    ASSERT_TRUE(setKnobValues(node, kStillsCropParamMarginLeft, { 50. }));
    EXPECT_EQ(RectI(0, 0, 32, 48), projectFormat(getApp()));
    EXPECT_TRUE(hasFormat(getApp(), 48, 48));
    EXPECT_TRUE(hasFormat(getApp(), 40, 48));
    EXPECT_EQ(chosen, choice->getActiveEntry().id);
    EXPECT_EQ(chosen, choice->getEntry(choice->getValue()).id);
}

// With the panel open and Show Context on, only a render under the viewer's display context gets
// the whole picture: a plain render, as a Write or an export makes, still gets the crop, and the
// node's plain hash never moves with the panel.
TEST_F(NativeStillsCropTest, ShowContextReachesOnlyTheViewerDisplayContext)
{
    NodePtr node = createChain(64, 48);
    ASSERT_TRUE(bool(node));
    NodePtr source = node->getInput(0);
    ASSERT_TRUE(bool(source));
    ASSERT_TRUE(setKnobValue(node, kStillsCropParamAspect, std::string("free")));
    ASSERT_TRUE(setKnobValue(node, kResamplerParamFilterType, std::string("impulse")));
    ASSERT_TRUE(setKnobValues(node, kStillsCropParamMarginLeft, { 25. }));
    ASSERT_TRUE(setKnobValues(node, kStillsCropParamMarginRight, { 12.5 }));
    ASSERT_TRUE(setKnobValues(node, kStillsCropParamMarginTop, { 25. }));
    ASSERT_TRUE(setKnobValues(node, kStillsCropParamMarginBottom, { 12.5 }));
    ASSERT_TRUE(setKnobValues(node, kStillsCropParamShowContext, { 1. }));
    StillsCrop* effect = effectOf(node);
    ASSERT_TRUE(effect != NULL);

    const RectI crop(0, 0, 40, 30);
    const RectI whole(0, 0, 64, 48);
    const U64 closedHash = effect->getHash();
    EXPECT_FALSE(effect->showsContextInViewers());
    EXPECT_FALSE(bool(viewerDisplayContextOf(node)));

    node->noteSettingsPanelVisibility(true);
    EXPECT_TRUE(effect->showsContextInViewers());
    EXPECT_EQ(closedHash, effect->getHash());

    // A plain render.
    EXPECT_EQ(crop, outputFormat(node));
    EXPECT_EQ(crop, pixelRegionOfDefinition(node, 0));
    const RenderedPlane plane = render(node, crop);
    ASSERT_EQ(4u, plane.channels.size());
    for (int y = 0; y < 30; ++y) {
        for (int x = 0; x < 40; ++x) {
            for (int c = 0; c < 4; ++c) {
                ASSERT_EQ(pattern(x + 16, y + 6, c), rawTestPlaneValue(plane, x, y, c)) << x << "," << y << " channel " << c;
            }
        }
    }
    float rgba[4];
    ASSERT_TRUE(sampleNodeColor(node, kTime, ViewIdx(0), 0, RectI(3, 4, 4, 5), ImageLayerDesc::getRGBAComponents(), rgba));
    for (int c = 0; c < 4; ++c) {
        EXPECT_EQ(pattern(3 + 16, 4 + 6, c), rgba[c]) << "channel " << c;
    }

    // The source reads nothing of the viewer's context, so it renders and caches as it would without it.
    U64 sourceKey = 1;
    EXPECT_FALSE(bool(viewerDisplayContextOf(source, &sourceKey)));
    EXPECT_EQ(0u, sourceKey);
    U64 key = 0;
    const RenderContextPtr display = viewerDisplayContextOf(node, &key);
    ASSERT_TRUE(bool(display));
    EXPECT_NE(0u, key);

    // Under the viewer's context: the whole straightened picture, which at no rotation is the source.
    {
        ActionContextScope displayed(true, display);
        EXPECT_NE(closedHash, effect->getRenderHash());
        EXPECT_EQ(mixRenderContextKey(closedHash, key), effect->getRenderHash());
        const NodeMetadataConstPtr metadata = effect->getMetadata(kTime, ViewIdx(0));
        ASSERT_TRUE(bool(metadata));
        EXPECT_EQ(whole, metadata->getOutputFormat());
        EXPECT_EQ(whole, pixelRegionOfDefinition(node, 0));
    }
    const int points[][2] = { { 0, 0 }, { 3, 4 }, { 50, 40 }, { 63, 47 } };
    for (const auto& point : points) {
        const int x = point[0];
        const int y = point[1];
        ASSERT_TRUE(sampleNodeColor(node, kTime, ViewIdx(0), 0, RectI(x, y, x + 1, y + 1), ImageLayerDesc::getRGBAComponents(), rgba, AbortableRenderInfoPtr(), display));
        for (int c = 0; c < 4; ++c) {
            EXPECT_EQ(pattern(x, y, c), rgba[c]) << x << "," << y << " channel " << c;
        }
    }

    // The plain answers are left as they were by the render under the context.
    EXPECT_EQ(crop, outputFormat(node));
    EXPECT_EQ(crop, pixelRegionOfDefinition(node, 0));
    ASSERT_TRUE(sampleNodeColor(node, kTime, ViewIdx(0), 0, RectI(0, 0, 1, 1), ImageLayerDesc::getRGBAComponents(), rgba));
    EXPECT_EQ(pattern(16, 6, 0), rgba[0]);

    // Show Context off with the panel still open: the viewer's context reaches no node.
    ASSERT_TRUE(setKnobValues(node, kStillsCropParamShowContext, { 0. }));
    EXPECT_FALSE(effect->showsContextInViewers());
    EXPECT_FALSE(bool(viewerDisplayContextOf(node)));
    ASSERT_TRUE(setKnobValues(node, kStillsCropParamShowContext, { 1. }));
    EXPECT_TRUE(bool(viewerDisplayContextOf(node)));

    node->noteSettingsPanelVisibility(false);
    EXPECT_FALSE(effect->showsContextInViewers());
    EXPECT_FALSE(bool(viewerDisplayContextOf(node)));
    EXPECT_EQ(closedHash, effect->getHash());
    EXPECT_EQ(crop, outputFormat(node));
}
