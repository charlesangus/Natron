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

#include <functional>
#include <iostream>
#include <list>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include <QString>

#include <ofxNatron.h>

#include "BaseTest.h"
#include "CountingTestEffect.h"
#include "NativeParity.h"
#include "NativePluginIdentity.h"
#include "RenderBothWays.h"

#include "Engine/AppInstance.h"
#include "Engine/EffectInstance.h"
#include "Engine/Format.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/NodeMetadata.h"
#include "Engine/Nodes/Generator/CheckerBoard.h"
#include "Engine/Nodes/Image/EdgeModeKnob.h"
#include "Engine/Nodes/Image/ExtentKnobs.h"
#include "Engine/Nodes/Image/Resampler.h"
#include "Engine/Nodes/Merge/Dissolve.h"
#include "Engine/Nodes/NativeEffectBase.h"
#include "Engine/Nodes/Transform/Crop.h"
#include "Engine/Nodes/Transform/Reformat.h"
#include "Engine/Project.h"
#include "Engine/RectD.h"
#include "Engine/RectI.h"
#include "Engine/RenderScale.h"
#include "Engine/TimeLine.h"
#include "Engine/ViewIdx.h"

NATRON_NAMESPACE_USING

namespace {

const char* const kReformatID = PLUGINID_NATRON_REFORMAT;
const int kNativeReformatMajor = PLUGIN_MAJOR_NATRON_REFORMAT;
const double kTime = 1.;

// The references are recorded from this resampler in one build; another build's float association
// order may differ in the last bits.
const ParityTolerance kReformatTolerance = ParityTolerance::resampling();

bool
isNative(const NodePtr& node)
{
    return node && dynamic_cast<NativeEffectBase*>(node->getEffectInstance().get());
}

RectD
regionOfDefinition(const NodePtr& node,
                   double time,
                   const RenderScale& scale = RenderScale::identity)
{
    RectD rod;
    EffectInstancePtr effect = node ? node->getEffectInstance() : EffectInstancePtr();

    EXPECT_TRUE(bool(effect));
    if (!effect) {
        return rod;
    }
    // Called directly rather than through the cached action: a knob edit does not always change
    // the render hash.
    const StatusEnum stat = effect->getRegionOfDefinition(effect->getRenderHash(), time, scale, ViewIdx(0), &rod);
    EXPECT_NE(eStatusFailed, stat) << node->getPluginID();

    return rod;
}

// A Crop generating a w x h format, whose output format is that size.
NodePtr
createFormatSource(const AppInstancePtr& app,
                   double w,
                   double h)
{
    NodePtr node = createNodeAtMajor(app, PLUGINID_NATRON_CROP, PLUGIN_MAJOR_NATRON_CROP);
    KnobChoice* extent = node ? dynamic_cast<KnobChoice*>(node->getKnobByName(kNativeGeneratorParamExtent).get()) : NULL;

    EXPECT_TRUE(extent != NULL);
    if (!extent) {
        return NodePtr();
    }
    const std::vector<ChoiceOption> entries = extent->getEntries_mt_safe();
    for (std::size_t i = 0; i < entries.size(); ++i) {
        if (entries[i].id == kNativeGeneratorExtentFormat) {
            extent->setValue((int)i, ViewSpec::all(), 0, eValueChangedReasonUserEdited, NULL);
        }
    }
    if (!setKnobValues(node, kNatronParamFormatSize, { w, h }) || !setKnobValues(node, kNatronParamFormatPar, { 1. }) || !setKnobValues(node, kCropParamReformat, { 1. })) {
        return NodePtr();
    }

    return node;
}

bool
isSecret(const NodePtr& node,
         const std::string& name)
{
    KnobIPtr knob = node->getKnobByName(name);

    EXPECT_TRUE(bool(knob)) << name;

    return knob && knob->getIsSecret();
}

} // namespace

class NativeReformatTest
    : public BaseTest {
protected:
    // A fresh project whose default format is width x height at the given pixel aspect ratio.
    void resetProject(int width = 64,
                      int height = 48,
                      double par = 1.)
    {
        ProjectPtr project = getApp()->getProject();

        project->reset(false, true);
        const std::string name = "nativeReformat" + std::to_string(width) + "x" + std::to_string(height) + "par" + std::to_string(par);
        project->setAutoSetProjectFormatEnabled(true);
        project->setOrAddProjectFormat(Format(0, 0, width, height, name, par));
    }

    ParityPair makePair()
    {
        ParityPair pair = makeParityPair(getApp(), kReformatID, kNativeReformatMajor);

        EXPECT_TRUE(bool(pair.native));
        EXPECT_TRUE(isNative(pair.native));
        if (pair.source) {
            setParitySourceOrigin(pair.source, 0, 0);
        }

        return pair;
    }

    // The native output's region of definition at the level, in its pixels, grown by two pixels so
    // the edges and the zero fill past them are compared too.
    RectI caseWindow(const ParityPair& pair,
                     unsigned mipmapLevel)
    {
        const RectD rod = regionOfDefinition(pair.native, kTime, RenderScale::fromMipmapLevel(mipmapLevel));
        RectI window = rod.toPixelEnclosing(mipmapLevel, pair.native->getEffectInstance()->getTimeInvariantMetadata()->getPixelAspectRatio(-1));

        window.x1 -= 2;
        window.y1 -= 2;
        window.x2 += 2;
        window.y2 += 2;

        return window;
    }

    void expectParity(const ParityPair& pair,
                      const std::string& caseName,
                      bool record)
    {
        for (unsigned mipmapLevel = 0; mipmapLevel <= 1; ++mipmapLevel) {
            const ParityResult r = compareParity(pair, caseName, caseWindow(pair, mipmapLevel), mipmapLevel, kReformatTolerance, record);
            EXPECT_TRUE(r.ok) << caseName << ", mipmap " << mipmapLevel << ": " << describe(r);
            EXPECT_GE(r.planesCompared, 1) << caseName;
            std::cout << "[ parity ] Reformat " << caseName << " mipmap " << mipmapLevel << ": planes " << r.planesCompared
                      << ", max abs diff " << r.maxAbsDiff << std::endl;
        }
    }

    // The To Box type with a 50x20 box the output is cropped to.
    bool setFixedBox(const ParityPair& pair)
    {
        return setKnobOnBoth(pair, kReformatParamType, std::string(kReformatParamTypeOptionToBox)) && setKnobOnBoth(pair, kReformatParamBoxSize, { 50., 20. }) && setKnobOnBoth(pair, kReformatParamBoxFixed, { 1. });
    }
};

TEST_F(NativeReformatTest, VisibleKnobsFollowTheType)
{
    resetProject();
    NodePtr node = createNode(QString::fromUtf8(kReformatID), kNativeReformatMajor);
    ASSERT_TRUE(isNative(node));

    KnobChoice* type = dynamic_cast<KnobChoice*>(node->getKnobByName(kReformatParamType).get());
    ASSERT_TRUE(type != NULL);
    EXPECT_EQ((int)Reformat::eReformatTypeToProjectFormat, type->getValue());
    KnobChoice* edgeMode = dynamic_cast<KnobChoice*>(node->getKnobByName(kEdgeModeParam).get());
    ASSERT_TRUE(edgeMode != NULL);
    EXPECT_EQ((int)EdgeModeChoice::Input, edgeMode->getValue());
    EXPECT_TRUE(node->getKnobByName(kResamplerParamFilterBlackOutside) == NULL);

    EXPECT_TRUE(isSecret(node, kNatronParamFormatChoice));
    EXPECT_TRUE(isSecret(node, kReformatParamBoxSize));
    EXPECT_TRUE(isSecret(node, kReformatParamScale));
    EXPECT_TRUE(isSecret(node, kNatronParamFormatSize));
    EXPECT_TRUE(isSecret(node, kNatronParamFormatPar));

    ASSERT_TRUE(setKnobValue(node, kReformatParamType, kReformatParamTypeOptionToFormat));
    EXPECT_FALSE(isSecret(node, kNatronParamFormatChoice));
    EXPECT_TRUE(isSecret(node, kReformatParamBoxSize));
    EXPECT_TRUE(isSecret(node, kReformatParamScale));

    ASSERT_TRUE(setKnobValue(node, kReformatParamType, kReformatParamTypeOptionToBox));
    EXPECT_TRUE(isSecret(node, kNatronParamFormatChoice));
    EXPECT_FALSE(isSecret(node, kReformatParamBoxSize));
    EXPECT_FALSE(isSecret(node, kReformatParamBoxPar));
    EXPECT_FALSE(isSecret(node, kReformatParamBoxFixed));
    EXPECT_TRUE(isSecret(node, kReformatParamScale));

    ASSERT_TRUE(setKnobValue(node, kReformatParamType, kReformatParamTypeOptionScale));
    EXPECT_TRUE(isSecret(node, kReformatParamBoxSize));
    EXPECT_FALSE(isSecret(node, kReformatParamScale));
    EXPECT_FALSE(isSecret(node, kReformatParamScaleUniform));
    EXPECT_TRUE(isSecret(node, kNatronParamFormatSize));
}

TEST_F(NativeReformatTest, ScaleWritesTheBoxBack)
{
    resetProject();
    ParityPair pair = makePair();
    ASSERT_TRUE(bool(pair.native));
    ASSERT_TRUE(setKnobOnBoth(pair, kReformatParamType, std::string(kReformatParamTypeOptionScale)));
    ASSERT_TRUE(setKnobOnBoth(pair, kReformatParamScale, { 0.5, 0.25 }));

    KnobInt* boxSize = dynamic_cast<KnobInt*>(pair.native->getKnobByName(kReformatParamBoxSize).get());
    ASSERT_TRUE(boxSize != NULL);
    EXPECT_EQ(32, boxSize->getValue(0));
    EXPECT_EQ(12, boxSize->getValue(1));
    KnobBool* boxFixed = dynamic_cast<KnobBool*>(pair.native->getKnobByName(kReformatParamBoxFixed).get());
    ASSERT_TRUE(boxFixed != NULL);
    EXPECT_TRUE(boxFixed->getValue());
}

TEST_F(NativeReformatTest, ToProjectFormatFromTheSourceRoD)
{
    resetProject(40, 30);
    ParityPair pair = makePair();
    ASSERT_TRUE(bool(pair.native));
    // The source is 64x48 while its format is the 40x30 project one, so only useRoD resamples.
    ASSERT_TRUE(setKnobOnBoth(pair, kReformatParamUseRoD, { 1. }));
    ASSERT_TRUE(setKnobOnBoth(pair, kReformatParamResize, std::string(kReformatParamResizeOptionFit)));
    expectParity(pair, "project", true);

    EffectInstancePtr effect = pair.native->getEffectInstance();
    EXPECT_EQ(1., effect->getTimeInvariantMetadata()->getPixelAspectRatio(-1));
    const RectI format = effect->getTimeInvariantMetadata()->getOutputFormat();
    EXPECT_EQ(0, format.x1);
    EXPECT_EQ(0, format.y1);
    EXPECT_EQ(40, format.x2);
    EXPECT_EQ(30, format.y2);
}

TEST_F(NativeReformatTest, ToFormatWithAPixelAspectRatio)
{
    resetProject();
    ParityPair pair = makePair();
    ASSERT_TRUE(bool(pair.native));
    ASSERT_TRUE(setKnobOnBoth(pair, kReformatParamType, std::string(kReformatParamTypeOptionToFormat)));
    // What the host writes when a 40x30 format at PAR 1.09 is picked, the way a PAL format is.
    ASSERT_TRUE(setKnobOnBoth(pair, kNatronParamFormatSize, { 40., 30. }));
    ASSERT_TRUE(setKnobOnBoth(pair, kNatronParamFormatPar, { 1.09 }));
    expectParity(pair, "format-par", true);
    EXPECT_EQ(1.09, pair.native->getEffectInstance()->getTimeInvariantMetadata()->getPixelAspectRatio(-1));
}

TEST_F(NativeReformatTest, FitIntoAFixedBox)
{
    resetProject();
    ParityPair pair = makePair();
    ASSERT_TRUE(bool(pair.native));
    ASSERT_TRUE(setFixedBox(pair));
    ASSERT_TRUE(setKnobOnBoth(pair, kReformatParamResize, std::string(kReformatParamResizeOptionFit)));
    expectParity(pair, "box-fit", true);
}

TEST_F(NativeReformatTest, PreserveBoundingBox)
{
    resetProject();
    ParityPair pair = makePair();
    ASSERT_TRUE(bool(pair.native));
    ASSERT_TRUE(setFixedBox(pair));
    ASSERT_TRUE(setKnobOnBoth(pair, kReformatParamResize, std::string(kReformatParamResizeOptionHeight)));
    EXPECT_FALSE(pair.native->getEffectInstance()->getCanTransform());

    ASSERT_TRUE(setKnobOnBoth(pair, kReformatParamPreserveBoundingBox, { 1. }));
    EXPECT_TRUE(pair.native->getEffectInstance()->getCanTransform());
    EXPECT_TRUE(pair.native->getCurrentCanTransform());
}

TEST_F(NativeReformatTest, NoResizeNoCenterIsIdentity)
{
    resetProject();
    ParityPair pair = makePair();
    ASSERT_TRUE(bool(pair.native));
    EffectInstancePtr effect = pair.native->getEffectInstance();
    const RectI window(0, 0, 64, 48);
    double inputTime = 0.;
    ViewIdx inputView(0);
    int inputNb = -1;

    EXPECT_FALSE(effect->isIdentity_public(false, effect->getRenderHash(), kTime, RenderScale::identity, window, ViewIdx(0), &inputTime, &inputView, &inputNb));

    ASSERT_TRUE(setKnobOnBoth(pair, kReformatParamResize, std::string(kReformatParamResizeOptionNone)));
    ASSERT_TRUE(setKnobOnBoth(pair, kReformatParamCenter, { 0. }));
    EXPECT_TRUE(effect->isIdentity_public(false, effect->getRenderHash(), kTime, RenderScale::identity, window, ViewIdx(0), &inputTime, &inputView, &inputNb));
    EXPECT_EQ(0, inputNb);

    ASSERT_TRUE(setKnobOnBoth(pair, kResamplerParamFilterClamp, { 1. }));
    EXPECT_TRUE(effect->isIdentity_public(false, effect->getRenderHash(), kTime, RenderScale::identity, window, ViewIdx(0), &inputTime, &inputView, &inputNb));
}

TEST_F(NativeReformatTest, ClampIsShownOnlyForFiltersThatHonourIt)
{
    resetProject();
    NodePtr node = createNode(QString::fromUtf8(kReformatID), kNativeReformatMajor);
    ASSERT_TRUE(isNative(node));
    KnobIPtr clamp = node->getKnobByName(kResamplerParamFilterClamp);
    ASSERT_TRUE(bool(clamp));

    EXPECT_TRUE(clamp->getIsSecret());
    ASSERT_TRUE(setKnobValue(node, kResamplerParamFilterType, "keys"));
    EXPECT_FALSE(clamp->getIsSecret());
    ASSERT_TRUE(setKnobValue(node, kResamplerParamFilterType, "cubic"));
    EXPECT_TRUE(clamp->getIsSecret());
}

TEST_F(NativeReformatTest, UnversionedRequestsGetTheNativeReformat)
{
    NodePtr unversioned = createNode(QString::fromUtf8(kReformatID));
    ASSERT_TRUE(bool(unversioned));
    EXPECT_TRUE(isNative(unversioned));
    EXPECT_EQ(kNativeReformatMajor, unversioned->getMajorVersion());
}

TEST_F(NativeReformatTest, RendersTheSameDirectAndScheduled)
{
    resetProject();
    std::vector<int> poolSizes;
    poolSizes.push_back(1);
    poolSizes.push_back(4);

    NodePtr source = createNodeAtMajor(getApp(), kTestPluginIDParitySource, -1);
    NodePtr reformat = createNode(QString::fromUtf8(kReformatID), kNativeReformatMajor);
    ASSERT_TRUE(bool(source));
    ASSERT_TRUE(isNative(reformat));
    connectNodes(source, reformat, 0, true);
    ASSERT_TRUE(setKnobValue(reformat, kReformatParamType, kReformatParamTypeOptionToBox));
    ASSERT_TRUE(setKnobValues(reformat, kReformatParamBoxSize, { 50., 20. }));
    ASSERT_TRUE(setKnobValues(reformat, kReformatParamBoxFixed, { 1. }));
    ASSERT_TRUE(setKnobValue(reformat, kReformatParamResize, kReformatParamResizeOptionFit));
    ASSERT_TRUE(setKnobValues(reformat, kReformatParamTurn, { 1. }));

    for (unsigned mipmapLevel = 0; mipmapLevel <= 1; ++mipmapLevel) {
        std::vector<int> unplannedPulls;
        const RectI window = regionOfDefinition(reformat, kTime, RenderScale::fromMipmapLevel(mipmapLevel)).toPixelEnclosing(mipmapLevel, 1.);
        const RenderMismatch m = renderBothWaysDirect(reformat, kTime, ViewIdx(0), mipmapLevel, window, poolSizes, std::function<void()>(), 0.f, &unplannedPulls);
        EXPECT_FALSE(m.any) << "mipmap " << mipmapLevel << ": " << describe(m);
        for (std::size_t p = 0; p < unplannedPulls.size(); ++p) {
            EXPECT_EQ(0, unplannedPulls[p]) << "mipmap " << mipmapLevel << ", pool " << poolSizes[p];
        }
    }
}

TEST_F(NativeReformatTest, SourceFormatFollowsTheActionTimeNotTheTimeline)
{
    resetProject();
    NodePtr a = createFormatSource(getApp(), 50., 40.);
    NodePtr b = createFormatSource(getApp(), 30., 20.);
    NodePtr dissolve = createNode(QString::fromUtf8(PLUGINID_NATRON_DISSOLVE), PLUGIN_MAJOR_NATRON_DISSOLVE);
    NodePtr reformat = createNode(QString::fromUtf8(kReformatID), kNativeReformatMajor);
    ASSERT_TRUE(bool(a) && bool(b) && bool(dissolve) && isNative(reformat));
    connectNodes(a, dissolve, Dissolve::sourceInput(0), true);
    connectNodes(b, dissolve, Dissolve::sourceInput(1), true);
    connectNodes(dissolve, reformat, 0, true);
    KnobDouble* which = dynamic_cast<KnobDouble*>(dissolve->getKnobByName(kDissolveParamWhich).get());
    ASSERT_TRUE(which != NULL);
    which->setValueAtTime(1., 0., ViewSpec::all(), 0);
    which->setValueAtTime(5., 1., ViewSpec::all(), 0);
    ASSERT_TRUE(setKnobValue(reformat, kReformatParamType, kReformatParamTypeOptionToBox));
    ASSERT_TRUE(setKnobValues(reformat, kReformatParamBoxSize, { 10., 10. }));
    ASSERT_TRUE(setKnobValues(reformat, kReformatParamBoxFixed, { 0. }));
    ASSERT_TRUE(setKnobValue(reformat, kReformatParamResize, kReformatParamResizeOptionNone));
    ASSERT_TRUE(setKnobValues(reformat, kReformatParamCenter, { 0. }));

    Reformat* effect = dynamic_cast<Reformat*>(reformat->getEffectInstance().get());
    ASSERT_TRUE(effect != NULL);
    getApp()->getTimeLine()->seekFrame(1, false, NULL, eTimelineChangeReasonOtherSeek);

    double par = 1.;
    RectD rect;
    RectI format;
    effect->computeOutputFormat(5., ViewIdx(0), 1., &par, &rect, &format);
    EXPECT_EQ(RectI(0, 0, 30, 20), format);
    effect->computeOutputFormat(1., ViewIdx(0), 1., &par, &rect, &format);
    EXPECT_EQ(RectI(0, 0, 50, 40), format);
}

TEST_F(NativeReformatTest, AnimatedBoxGivesTheOutputFormatAtTheMetadataFrame)
{
    resetProject();
    ParityPair pair = makePair();
    ASSERT_TRUE(bool(pair.native));
    ASSERT_TRUE(setFixedBox(pair));
    KnobInt* box = dynamic_cast<KnobInt*>(pair.native->getKnobByName(kReformatParamBoxSize).get());
    ASSERT_TRUE(box != NULL);
    box->setValueAtTime(1., 50, ViewSpec::all(), 0);
    box->setValueAtTime(1., 20, ViewSpec::all(), 1);
    box->setValueAtTime(5., 60, ViewSpec::all(), 0);
    box->setValueAtTime(5., 40, ViewSpec::all(), 1);

    EffectInstancePtr effect = pair.native->getEffectInstance();
    getApp()->getTimeLine()->seekFrame(5, false, NULL, eTimelineChangeReasonOtherSeek);
    effect->dropCachedMetadata();
    EXPECT_EQ(RectI(0, 0, 60, 40), effect->getTimeInvariantMetadata()->getOutputFormat());
    getApp()->getTimeLine()->seekFrame(1, false, NULL, eTimelineChangeReasonOtherSeek);
    effect->dropCachedMetadata();
    EXPECT_EQ(RectI(0, 0, 50, 20), effect->getTimeInvariantMetadata()->getOutputFormat());
}

TEST_F(NativeReformatTest, EdgePixelsDoNotDependOnTheRequestWindow)
{
    resetProject();
    NodePtr source = createNodeAtMajor(getApp(), kTestPluginIDParitySource, -1);
    NodePtr reformat = createNode(QString::fromUtf8(kReformatID), kNativeReformatMajor);
    ASSERT_TRUE(bool(source));
    ASSERT_TRUE(isNative(reformat));
    connectNodes(source, reformat, 0, true);
    ASSERT_TRUE(setKnobValue(reformat, kReformatParamType, kReformatParamTypeOptionToBox));
    ASSERT_TRUE(setKnobValues(reformat, kReformatParamBoxSize, { 100., 80. }));
    ASSERT_TRUE(setKnobValues(reformat, kReformatParamBoxFixed, { 1. }));
    ASSERT_TRUE(setKnobValue(reformat, kReformatParamResize, kReformatParamResizeOptionDistort));
    ASSERT_TRUE(setKnobValue(reformat, kEdgeModeParam, std::string("stretch")));

    const RectI full = regionOfDefinition(reformat, kTime).toPixelEnclosing(0, 1.);
    const RectI corner(full.x2 - 6, full.y2 - 6, full.x2, full.y2);
    std::list<ImageLayerDesc> layers;
    layers.push_back(ImageLayerDesc::getRGBAComponents());
    std::vector<RenderedPlane> wide;
    std::vector<RenderedPlane> narrow;
    std::string error;
    ASSERT_TRUE(renderNodePlanesDirect(reformat, kTime, ViewIdx(0), 0, full, layers, &wide, &error)) << error;
    ASSERT_TRUE(renderNodePlanesDirect(reformat, kTime, ViewIdx(0), 0, corner, layers, &narrow, &error)) << error;
    ASSERT_EQ(1u, wide.size());
    ASSERT_EQ(1u, narrow.size());

    const std::size_t nComps = wide[0].channels.size();
    ASSERT_GT(nComps, 0u);
    for (int y = corner.y1; y < corner.y2; ++y) {
        for (int x = corner.x1; x < corner.x2; ++x) {
            const std::size_t wi = ((std::size_t)(y - full.y1) * full.width() + (x - full.x1)) * nComps;
            const std::size_t ni = ((std::size_t)(y - corner.y1) * corner.width() + (x - corner.x1)) * nComps;
            for (std::size_t c = 0; c < nComps; ++c) {
                EXPECT_EQ(wide[0].pixels[wi + c], narrow[0].pixels[ni + c]) << x << "," << y << " channel " << c;
            }
        }
    }
}

// Every fourth pixel of a one-pixel checkerboard has the same colour, so Impulse lands wholly on
// black or white: the alias shows as distance from the board's mean, not as variation in the output.
TEST_F(NativeReformatTest, AQuarterScaleLanczos3HasLessAliasEnergyThanImpulse)
{
    resetProject(128, 128);
    NodePtr checker = createNode(QString::fromUtf8(PLUGINID_NATRON_CHECKERBOARD), PLUGIN_MAJOR_NATRON_CHECKERBOARD);
    NodePtr reformat = createNode(QString::fromUtf8(kReformatID), kNativeReformatMajor);
    ASSERT_TRUE(bool(checker));
    ASSERT_TRUE(isNative(reformat));
    ASSERT_TRUE(setKnobValues(checker, kCheckerBoardParamBoxSize, { 1., 1. }));
    ASSERT_TRUE(setKnobValues(checker, kCheckerBoardParamLineWidth, { 0. }));
    ASSERT_TRUE(setKnobValues(checker, kCheckerBoardParamCenterLineWidth, { 0. }));
    ASSERT_TRUE(setKnobValues(checker, kCheckerBoardParamColor0, { 0., 0., 0., 1. }));
    ASSERT_TRUE(setKnobValues(checker, kCheckerBoardParamColor1, { 1., 1., 1., 1. }));
    ASSERT_TRUE(setKnobValues(checker, kCheckerBoardParamColor2, { 0., 0., 0., 1. }));
    ASSERT_TRUE(setKnobValues(checker, kCheckerBoardParamColor3, { 1., 1., 1., 1. }));
    connectNodes(checker, reformat, 0, true);
    ASSERT_TRUE(setKnobValue(reformat, kReformatParamType, kReformatParamTypeOptionScale));
    ASSERT_TRUE(setKnobValues(reformat, kReformatParamScale, { 0.25, 0.25 }));

    const RectI full = regionOfDefinition(reformat, kTime).toPixelEnclosing(0, 1.);
    ASSERT_GE(full.width(), 32);
    ASSERT_GE(full.height(), 32);
    // The inset keeps the kernels away from the edge, where Black Outside darkens them.
    const int inset = 8;
    const auto aliasEnergy = [&](const std::string& filter) {
        EXPECT_TRUE(setKnobValue(reformat, kResamplerParamFilterType, filter));
        std::list<ImageLayerDesc> layers;
        layers.push_back(ImageLayerDesc::getRGBAComponents());
        std::vector<RenderedPlane> planes;
        std::string error;
        EXPECT_TRUE(renderNodePlanesDirect(reformat, kTime, ViewIdx(0), 0, full, layers, &planes, &error)) << error;
        if (planes.size() != 1) {
            ADD_FAILURE() << filter << " rendered " << planes.size() << " planes";

            return -1.;
        }
        const std::size_t nComps = planes[0].channels.size();
        double energy = 0.;
        int n = 0;
        for (int y = full.y1 + inset; y < full.y2 - inset; ++y) {
            for (int x = full.x1 + inset; x < full.x2 - inset; ++x) {
                const double v = planes[0].pixels[((std::size_t)(y - full.y1) * full.width() + (x - full.x1)) * nComps];
                energy += (v - 0.5) * (v - 0.5);
                ++n;
            }
        }

        return energy / n;
    };

    const double impulse = aliasEnergy("impulse");
    const double lanczos = aliasEnergy("lanczos3");
    EXPECT_GT(impulse, 0.2);
    EXPECT_GE(lanczos, 0.);
    EXPECT_LT(lanczos, 1e-2);
}

// Reformatted to a larger box without resizing, the source covers part of the format; the band
// between the source and the format lies past the Reformat's region, so what reads it there
// follows the mode the Reformat's output carries: the source's under Input, the forced one
// otherwise.
TEST_F(NativeReformatTest, ToALargerFormatTheBandFollowsTheResolvedMode)
{
    const float value = 0.25f;
    const struct {
        EdgeModeChoice choice;
        const char* id;
    } choices[] = { { EdgeModeChoice::Input, "input" }, { EdgeModeChoice::Black, "black" }, { EdgeModeChoice::Stretch, "stretch" } };

    for (bool centered : { true, false }) {
        for (EdgeMode sourceMode : { EdgeMode::Stretch, EdgeMode::Black }) {
            for (const auto& c : choices) {
                resetProject();
                const std::string what = std::string(c.id) + " over a " + ((sourceMode == EdgeMode::Stretch) ? "Stretch" : "Black") + " source" + (centered ? ", centred" : "");
                NodePtr source = createNode(QString::fromUtf8(kTestPluginIDCounting));
                ASSERT_TRUE(bool(source)) << what;
                ASSERT_TRUE(setKnobValues(source, "value", { (double)value })) << what;
                ASSERT_TRUE(setKnobValues(source, "blackEdge", { (sourceMode == EdgeMode::Black) ? 1. : 0. })) << what;
                NodePtr reformat = createNode(QString::fromUtf8(kReformatID), kNativeReformatMajor);
                ASSERT_TRUE(isNative(reformat)) << what;
                connectNodes(source, reformat, 0, true);
                ASSERT_TRUE(setKnobValue(reformat, kReformatParamType, std::string(kReformatParamTypeOptionToBox))) << what;
                ASSERT_TRUE(setKnobValues(reformat, kReformatParamBoxSize, { 96., 80. })) << what;
                ASSERT_TRUE(setKnobValues(reformat, kReformatParamBoxFixed, { 1. })) << what;
                ASSERT_TRUE(setKnobValue(reformat, kReformatParamResize, std::string(kReformatParamResizeOptionNone))) << what;
                ASSERT_TRUE(setKnobValues(reformat, kReformatParamCenter, { centered ? 1. : 0. })) << what;
                ASSERT_TRUE(setKnobValue(reformat, kEdgeModeParam, std::string(c.id))) << what;

                const EdgeMode mode = resolveEdgeMode(c.choice, sourceMode);
                EXPECT_EQ(mode, reformat->getEffectInstance()->getTimeInvariantMetadata()->getEdgeMode()) << what;
                const RectI format = reformat->getEffectInstance()->getTimeInvariantMetadata()->getOutputFormat();
                EXPECT_EQ(RectI(0, 0, 96, 80), format) << what;

                const RectI rod = regionOfDefinition(reformat, kTime).toPixelEnclosing(0, 1.);
                ASSERT_FALSE(rod.isNull()) << what;
                const int cx = (rod.x1 + rod.x2) / 2;
                const int cy = (rod.y1 + rod.y2) / 2;

                // A hard Crop under Input over the whole format reads the band in the Reformat's
                // mode.
                NodePtr reader = createNodeAtMajor(getApp(), PLUGINID_NATRON_CROP, PLUGIN_MAJOR_NATRON_CROP);
                ASSERT_TRUE(bool(reader)) << what;
                connectNodes(reformat, reader, 0, true);
                ASSERT_TRUE(setKnobValue(reader, kEdgeModeParam, std::string("input"))) << what;
                ASSERT_TRUE(setKnobValues(reader, kNativeGeneratorParamBottomLeft, { 0., 0. })) << what;
                ASSERT_TRUE(setKnobValues(reader, kNativeGeneratorParamSize, { 96., 80. })) << what;
                ASSERT_TRUE(setKnobValues(reader, kCropParamSoftness, { 0. })) << what;
                EXPECT_EQ(mode, reader->getEffectInstance()->getTimeInvariantMetadata()->getEdgeMode()) << what;

                std::list<ImageLayerDesc> layers;
                layers.push_back(ImageLayerDesc::getRGBAComponents());
                std::vector<RenderedPlane> planes;
                std::string error;
                ASSERT_TRUE(renderNodePlanesDirect(reader, kTime, ViewIdx(0), 0, format, layers, &planes, &error)) << what << ": " << error;
                ASSERT_EQ(1u, planes.size()) << what;
                const RenderedPlane& plane = planes[0];
                ASSERT_EQ(4u, plane.channels.size()) << what;
                const auto at = [&](int x, int y, int ch) {
                    return plane.pixels[((std::size_t)(y - format.y1) * format.width() + (x - format.x1)) * 4 + ch];
                };
                for (int ch = 0; ch < 4; ++ch) {
                    EXPECT_NEAR(value, at(cx, cy, ch), 1e-5) << what << ", the source, channel " << ch;
                    for (const auto& band : { std::make_pair(format.x2 - 1, format.y2 - 1), std::make_pair(format.x2 - 1, cy), std::make_pair(cx, format.y2 - 1) }) {
                        const float v = at(band.first, band.second, ch);
                        if (mode == EdgeMode::Stretch) {
                            EXPECT_NEAR(value, v, 1e-5) << what << ", the band at " << band.first << "," << band.second << " channel " << ch;
                        } else {
                            EXPECT_EQ(0.f, v) << what << ", the band at " << band.first << "," << band.second << " channel " << ch;
                        }
                    }
                }
            }
        }
    }
}

TEST_F(NativeReformatTest, RegisteredIdentity)
{
    expectNativeIdentity(PLUGINID_NATRON_REFORMAT, PLUGIN_MAJOR_NATRON_REFORMAT, "Reformat");
}

// A keyed box gives each frame its own format and PAR, whichever frame the timeline is on.
TEST_F(NativeReformatTest, AnAnimatedBoxIsEachFramesFormat)
{
    resetProject();
    NodePtr source = createNodeAtMajor(getApp(), kTestPluginIDParitySource, -1);
    NodePtr node = createNode(QString::fromUtf8(kReformatID), kNativeReformatMajor);
    ASSERT_TRUE(bool(source));
    ASSERT_TRUE(isNative(node));
    setParitySourceOrigin(source, 0, 0);
    connectNodes(source, node, 0, true);
    ASSERT_TRUE(setKnobValue(node, kReformatParamType, kReformatParamTypeOptionToBox));
    ASSERT_TRUE(setKnobValues(node, kReformatParamBoxFixed, { 1. }));
    KnobInt* boxSize = dynamic_cast<KnobInt*>(node->getKnobByName(kReformatParamBoxSize).get());
    KnobDouble* boxPar = dynamic_cast<KnobDouble*>(node->getKnobByName(kReformatParamBoxPar).get());
    ASSERT_TRUE(boxSize && boxPar);
    boxSize->setValueAtTime(1, 32, ViewSpec::all(), 0);
    boxSize->setValueAtTime(1, 24, ViewSpec::all(), 1);
    boxSize->setValueAtTime(2, 100, ViewSpec::all(), 0);
    boxSize->setValueAtTime(2, 50, ViewSpec::all(), 1);
    boxPar->setValueAtTime(1, 1., ViewSpec::all(), 0);
    boxPar->setValueAtTime(2, 2., ViewSpec::all(), 0);
    ASSERT_TRUE(boxSize->isAnimated(0) && boxPar->isAnimated(0));

    const SequenceTime timelineFrames[2] = { 2, 1 };
    for (int t = 0; t < 2; ++t) {
        getApp()->getTimeLine()->seekFrame(timelineFrames[t], false, NULL, eTimelineChangeReasonOtherSeek);
        NodeMetadataConstPtr first = node->getEffectInstance()->getMetadata(1, ViewIdx(0));
        NodeMetadataConstPtr second = node->getEffectInstance()->getMetadata(2, ViewIdx(0));
        ASSERT_TRUE(first && second);
        EXPECT_EQ(RectI(0, 0, 32, 24), first->getOutputFormat()) << "timeline at " << timelineFrames[t];
        EXPECT_DOUBLE_EQ(1., first->getPixelAspectRatio(-1)) << "timeline at " << timelineFrames[t];
        EXPECT_EQ(RectI(0, 0, 100, 50), second->getOutputFormat()) << "timeline at " << timelineFrames[t];
        EXPECT_DOUBLE_EQ(2., second->getPixelAspectRatio(-1)) << "timeline at " << timelineFrames[t];
    }
}

// A fixed box is the format itself, so it no longer follows the project's.
TEST_F(NativeReformatTest, AFixedBoxIsNotTheProjectFormat)
{
    resetProject();
    NodePtr source = createNodeAtMajor(getApp(), kTestPluginIDParitySource, -1);
    NodePtr node = createNode(QString::fromUtf8(kReformatID), kNativeReformatMajor);
    ASSERT_TRUE(bool(source));
    ASSERT_TRUE(isNative(node));
    setParitySourceOrigin(source, 0, 0);
    connectNodes(source, node, 0, true);
    ASSERT_TRUE(setKnobValue(node, kReformatParamType, kReformatParamTypeOptionToBox));
    ASSERT_TRUE(setKnobValues(node, kReformatParamBoxSize, { 50., 20. }));

    EffectInstancePtr effect = node->getEffectInstance();
    ASSERT_TRUE(setKnobValues(node, kReformatParamBoxFixed, { 0. }));
    effect->dropCachedMetadata();
    ASSERT_TRUE(source->getEffectInstance()->getTimeInvariantMetadata()->isOutputFormatFromProject());
    EXPECT_TRUE(effect->getTimeInvariantMetadata()->isOutputFormatFromProject());

    ASSERT_TRUE(setKnobValues(node, kReformatParamBoxFixed, { 1. }));
    effect->dropCachedMetadata();
    EXPECT_FALSE(effect->getTimeInvariantMetadata()->isOutputFormatFromProject());
}
