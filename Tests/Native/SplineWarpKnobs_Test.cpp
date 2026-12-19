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

#include <Python.h>

#include "Global/Macros.h"

#include <memory>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include <QString>

#include "BaseTest.h"
#include "NativeParity.h"
#include "SplineWarpTestCurves.h"

#include "Engine/AppInstance.h"
#include "Engine/EffectInstance.h"
#include "Engine/Format.h"
#include "Engine/Knob.h"
#include "Engine/KnobChannelSelect.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Filter/MapInput.h"
#include "Engine/Nodes/Image/EdgeModeKnob.h"
#include "Engine/Nodes/Image/Resampler.h"
#include "Engine/Nodes/Transform/SplineWarp/SplineWarp.h"
#include "Engine/Nodes/Transform/SplineWarp/SplineWarpInteract.h"
#include "Engine/Project.h"
#include "Engine/RectD.h"
#include "Engine/RenderScale.h"
#include "Engine/ViewIdx.h"

NATRON_NAMESPACE_USING

using namespace SplineWarpTestCurves;

namespace {
struct KnobRow {
    const char* name;
    const char* label;
    const char* page;
    // One value per dimension, or a single value for every dimension.
    std::vector<double> defaults;
};

const char* const kWarp = "Warp";
const char* const kTransform = "Transform";
const char* const kRender = "Render";

// The mask and Resampler knobs are shared with every native node, so their labels are the
// shared ones.
const std::vector<KnobRow>&
auditRows()
{
    static const std::vector<KnobRow> rows = {
        { kSplineWarpParamCropToFormat, "Crop To Format", kWarp, { 1. } },
        { kSplineWarpParamBoundaryBBox, "Boundary BBox", kWarp, { 1. } },
        { kSplineWarpUIParamOutputWarped, "Output Warped", kWarp, { 1. } },
        { kSplineWarpParamAmount, "Amount", kWarp, { 1. } },
        { kSplineWarpParamLayerAmount, "Layer Amount", kWarp, { 1. } },
        { kSplineWarpParamLinkAmount, "Link Amount", kWarp, { 1. } },
        { "translate", "Translate", kTransform, { 0., 0. } },
        { "rotate", "Rotate", kTransform, { 0. } },
        { "scale", "Scale", kTransform, { 1., 1. } },
        { "uniform", "Uniform", kTransform, { 1. } },
        { "skewx", "Skew X", kTransform, { 0. } },
        { "skewy", "Skew Y", kTransform, { 0. } },
        { "skewOrder", "Skew Order", kTransform, { 0. } },
        // Normalized: a new curve's centre is set to the Source format's centre.
        { "center", "Center", kTransform, { 0.5, 0.5 } },
        { "extraMatrix", "Extra Matrix", kTransform, { 1., 0., 0., 0., 1., 0., 0., 0., 1. } },
        { kSplineWarpParamCurveResolution, "Curve Resolution", kRender, { 4. } },
        { kSplineWarpParamBoundaryCurveResolution, "Boundary Curve Resolution", kRender, { 4. } },
        { kSplineWarpParamPreviewResolution, "Preview Resolution", kRender, { 25. } },
        { kSplineWarpParamSolver, "Solver", kRender, { 0. } },
        { kResamplerParamFilterType, "Filter", kRender, { (double)Resampler::eFilterCubic } },
        { kResamplerParamLobes, "Lobes", kRender, { 4. } },
        { kResamplerParamBicubicB, "Bicubic B", kRender, { 1. / 3. } },
        { kResamplerParamBicubicC, "Bicubic C", kRender, { 1. / 3. } },
        { kOfxMaskInvertParamName, "Invert Mask", kWarp, { 0. } },
        { kOfxMixParamName, "Mix", kWarp, { 1. } },

        { kSplineWarpParamInvert, "Invert", kWarp, { 0. } },
        { kSplineWarpParamSmoothness, "Smoothness", kRender, { 0. } },
        { kSplineWarpParamFieldResolution, "Field Resolution", kRender, { 8. } },
        { kResamplerParamFilterClamp, "Clamp", kRender, { 0. } },
        { kSplineWarpParamBBox, "BBox", kRender, { 0. } },
        { kSplineWarpParamMotionBlur, "Motion Blur", kRender, { 0. } },
        { kSplineWarpParamShutter, "Shutter", kRender, { 0.5 } },
        { kResamplerParamShutterOffset, "Shutter Offset", kRender, { (double)Resampler::eShutterOffsetStart } },
        { kResamplerParamShutterCustomOffset, kResamplerParamShutterCustomOffsetLabel, kRender, { 0. } },
        { kMapInputParamInvert, "Invert Map", kWarp, { 0. } },
        { kMapInputParamResponse, "Map Response", kWarp, { 0. } },
        { kMapInputParamGamma, "Map Gamma", kWarp, { 1. } },
    };

    return rows;
}

bool
defaultAt(const KnobIPtr& knob,
          int dimension,
          double* value)
{
    if (KnobDoubleBasePtr d = std::dynamic_pointer_cast<KnobDoubleBase>(knob)) {
        *value = d->getDefaultValue(dimension);

        return true;
    }
    if (KnobIntBasePtr i = std::dynamic_pointer_cast<KnobIntBase>(knob)) {
        *value = i->getDefaultValue(dimension);

        return true;
    }
    if (KnobBoolBasePtr b = std::dynamic_pointer_cast<KnobBoolBase>(knob)) {
        *value = b->getDefaultValue(dimension) ? 1. : 0.;

        return true;
    }

    return false;
}

RectD
rodOf(const NodePtr& node)
{
    EffectInstancePtr effect = node->getEffectInstance();
    RectD rod;
    bool isProjectFormat = false;
    EXPECT_NE(eStatusFailed, effect->getRegionOfDefinition_public(effect->getRenderHash(), kTime, RenderScale::identity, ViewIdx(0), &rod, &isProjectFormat)) << node->getScriptName();

    return rod;
}

void
expectRectNear(const RectD& expected,
               const RectD& actual,
               const char* what)
{
    EXPECT_NEAR(expected.x1, actual.x1, 1e-6) << what;
    EXPECT_NEAR(expected.y1, actual.y1, 1e-6) << what;
    EXPECT_NEAR(expected.x2, actual.x2, 1e-6) << what;
    EXPECT_NEAR(expected.y2, actual.y2, 1e-6) << what;
}
} // anonymous namespace

class SplineWarpKnobsTest
    : public BaseTest {
protected:
    virtual void SetUp() OVERRIDE
    {
        BaseTest::SetUp();
        getApp()->getProject()->reset(false, true);
    }

    virtual void TearDown() OVERRIDE
    {
        getApp()->getProject()->reset(false, true);
        BaseTest::TearDown();
    }
};

TEST_F(SplineWarpKnobsTest, EveryAuditedKnobHasItsNameLabelDefaultAndPage)
{
    NodePtr node = createNode(QString::fromUtf8(PLUGINID_NATRON_SPLINEWARP), PLUGIN_MAJOR_NATRON_SPLINEWARP);
    ASSERT_TRUE(bool(node));

    for (const KnobRow& row : auditRows()) {
        KnobIPtr knob = node->getKnobByName(row.name);
        ASSERT_TRUE(bool(knob)) << row.name;
        EXPECT_EQ(std::string(row.label), knob->getLabel()) << row.name;
        KnobPagePtr page = knob->getTopLevelPage();
        ASSERT_TRUE(bool(page)) << row.name;
        EXPECT_EQ(std::string(row.page), page->getLabel()) << row.name;

        const int dims = knob->getDimension();
        if (row.defaults.size() > 1) {
            ASSERT_EQ((int)row.defaults.size(), dims) << row.name;
        }
        for (int d = 0; d < dims; ++d) {
            double value = 0.;
            ASSERT_TRUE(defaultAt(knob, d, &value)) << row.name;
            const double expected = row.defaults.size() > 1 ? row.defaults[d] : row.defaults[0];
            EXPECT_DOUBLE_EQ(expected, value) << row.name << "[" << d << "]";
        }
    }

    EXPECT_FALSE(bool(node->getKnobByName(kResamplerParamFilterBlackOutside)));
    EXPECT_TRUE(bool(node->getKnobByName(kEdgeModeParam)));

    KnobDoublePtr center = std::dynamic_pointer_cast<KnobDouble>(node->getKnobByName("center"));
    ASSERT_TRUE(bool(center));
    EXPECT_TRUE(center->getDefaultValuesAreNormalized());

    KnobChannelSelectPtr outputMask = std::dynamic_pointer_cast<KnobChannelSelect>(node->getKnobByName(kSplineWarpParamOutputMask));
    ASSERT_TRUE(bool(outputMask));
    EXPECT_EQ(std::string("Output Mask"), outputMask->getLabel());
    KnobPagePtr outputMaskPage = outputMask->getTopLevelPage();
    ASSERT_TRUE(bool(outputMaskPage));
    EXPECT_EQ(std::string(kWarp), outputMaskPage->getLabel());
    EXPECT_EQ(std::string(kSplineWarpOutputMaskLayer) + "." + kSplineWarpOutputMaskChannel, outputMask->get());
}

TEST_F(SplineWarpKnobsTest, MapIsAnOptionalAuxInputWithItsKnobsOnTheWarpPage)
{
    NodePtr node = createNode(QString::fromUtf8(PLUGINID_NATRON_SPLINEWARP), PLUGIN_MAJOR_NATRON_SPLINEWARP);
    ASSERT_TRUE(node != nullptr);

    EXPECT_EQ(4, node->getNInputs());
    EXPECT_EQ(kSplineWarpInputMap, node->getNInputs() - 1);
    EXPECT_EQ(std::string("Source"), node->getInputLabel(kSplineWarpInputSource));
    EXPECT_EQ(std::string("Mask"), node->getInputLabel(kSplineWarpInputMask));
    EXPECT_EQ(std::string(kVectorFollowInputLabel), node->getInputLabel(kSplineWarpInputVectors));
    EXPECT_EQ(std::string(kMapInputLabel), node->getInputLabel(kSplineWarpInputMap));
    EXPECT_TRUE(node->getEffectInstance()->isInputOptional(kSplineWarpInputMap));
    EXPECT_FALSE(node->getEffectInstance()->getInputHint(kSplineWarpInputMap).empty());

    KnobChannelSelectPtr channel = std::dynamic_pointer_cast<KnobChannelSelect>(node->getKnobByName(kMapInputParamChannel));
    ASSERT_TRUE(channel != nullptr);
    EXPECT_EQ(std::string("Map Channel"), channel->getLabel());
    KnobPagePtr page = channel->getTopLevelPage();
    ASSERT_TRUE(page != nullptr);
    EXPECT_EQ(std::string(kWarp), page->getLabel());
    EXPECT_EQ(std::string(kNatronColorViewRGBA) + ".A", channel->get());

    // A warp has no size, so there is no Size At Black.
    EXPECT_TRUE(node->getKnobByName(kMapInputParamSizeAtBlack) == nullptr);
}

TEST_F(SplineWarpKnobsTest, MapReadsTheGrownWindowAndTheSourceWhole)
{
    ProjectPtr project = getApp()->getProject();
    project->setAutoSetProjectFormatEnabled(true);
    project->setOrAddProjectFormat(Format(0, 0, kParitySourceWidth, kParitySourceHeight, "splineWarpKnobs64x48", 1.));

    NodePtr source = createNodeAtMajor(getApp(), kTestPluginIDParitySource, -1);
    NodePtr map = createNodeAtMajor(getApp(), kTestPluginIDParitySource, -1);
    NodePtr node = createNode(QString::fromUtf8(PLUGINID_NATRON_SPLINEWARP), PLUGIN_MAJOR_NATRON_SPLINEWARP);
    ASSERT_TRUE(source != nullptr);
    ASSERT_TRUE(map != nullptr);
    ASSERT_TRUE(node != nullptr);
    setParitySourceOrigin(source, 0, 0);
    setParitySourceOrigin(map, 0, 0);
    connectNodes(source, node, kSplineWarpInputSource, true);
    ASSERT_TRUE(linkQuad(contextOf(node), 20., 15., 16., 3.5, -2.25) != nullptr);

    const RectD renderWindow(26., 18., 38., 30.);
    EffectInstancePtr effect = node->getEffectInstance();
    const EffectInstancePtr sourceEffect = source->getEffectInstance();
    const EffectInstancePtr mapEffect = map->getEffectInstance();
    const RectD sourceRoD = rodOf(source);

    RoIMap unmapped;
    effect->getRegionsOfInterest_public(kTime, RenderScale::identity, rodOf(node), renderWindow, ViewIdx(0), &unmapped);
    RoIMap::const_iterator found = unmapped.find(sourceEffect);
    ASSERT_TRUE(found != unmapped.end());
    EXPECT_LT((found->second.x2 - found->second.x1) * (found->second.y2 - found->second.y1), (sourceRoD.x2 - sourceRoD.x1) * (sourceRoD.y2 - sourceRoD.y1))
        << "without a Map the window reads part of the Source";
    EXPECT_TRUE(unmapped.find(mapEffect) == unmapped.end());

    connectNodes(map, node, kSplineWarpInputMap, true);
    RoIMap mapped;
    effect->getRegionsOfInterest_public(kTime, RenderScale::identity, rodOf(node), renderWindow, ViewIdx(0), &mapped);
    found = mapped.find(sourceEffect);
    ASSERT_TRUE(found != mapped.end());
    expectRectNear(sourceRoD, found->second, "Source with a Map");
    found = mapped.find(mapEffect);
    ASSERT_TRUE(found != mapped.end());
    expectRectNear(RectD(25., 17., 39., 31.), found->second, "Map");

    // Crop To Format, on by default, bounds the Source a Map makes the warp read.
    setParitySourceOrigin(source, -10, -6);
    RoIMap cropped;
    effect->getRegionsOfInterest_public(kTime, RenderScale::identity, rodOf(node), renderWindow, ViewIdx(0), &cropped);
    found = cropped.find(sourceEffect);
    ASSERT_TRUE(found != cropped.end());
    expectRectNear(RectD(0., 0., kParitySourceWidth - 10., kParitySourceHeight - 6.), found->second, "cropped Source with a Map");

    ASSERT_TRUE(setKnobValues(node, kSplineWarpParamCropToFormat, { 0. }));
    RoIMap uncropped;
    effect->getRegionsOfInterest_public(kTime, RenderScale::identity, rodOf(node), renderWindow, ViewIdx(0), &uncropped);
    found = uncropped.find(sourceEffect);
    ASSERT_TRUE(found != uncropped.end());
    expectRectNear(rodOf(source), found->second, "uncropped Source with a Map");
}
