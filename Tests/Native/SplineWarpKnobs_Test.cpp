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

#include <bitset>
#include <list>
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
#include "Engine/ImageLayerDesc.h"
#include "Engine/Knob.h"
#include "Engine/KnobChannelSelect.h"
#include "Engine/KnobLayerSelect.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Filter/MapInput.h"
#include "Engine/Nodes/Image/EdgeModeKnob.h"
#include "Engine/Nodes/Image/Resampler.h"
#include "Engine/Nodes/Transform/SplineWarp/SplineWarp.h"
#include "Engine/Nodes/Transform/SplineWarp/SplineWarpInteract.h"
#include "Engine/Project.h"
#include "Engine/RectD.h"
#include "Engine/RectI.h"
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
        { kSplineWarpParamBoundaryBBox, "Boundary Bbox", kWarp, { 1. } },
        { kSplineWarpUIParamOutputWarped, "Output Warped", kWarp, { 1. } },
        { kSplineWarpParamAmount, "Amount", kWarp, { 1. } },
        { kSplineWarpParamLayerAmount, "Layer Amount", kWarp, { 1. } },
        { kSplineWarpParamLinkAmount, "Link Amount", kWarp, { 1. } },
        { "translate", "Translate", kTransform, { 0., 0. } },
        { "rotate", "Rotate", kTransform, { 0. } },
        { "scale", "Scale", kTransform, { 1., 1. } },
        { "uniform", "Uniform", kTransform, { 1. } },
        { "skewX", "Skew X", kTransform, { 0. } },
        { "skewY", "Skew Y", kTransform, { 0. } },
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
        { kOfxMaskInvertParamName, "Mask Invert", kWarp, { 0. } },
        { kOfxMixParamName, "Mix", kWarp, { 1. } },

        { kSplineWarpParamInvert, "Invert", kWarp, { 0. } },
        { kSplineWarpParamSmoothness, "Smoothness", kRender, { 0. } },
        { kSplineWarpParamFieldResolution, "Field Resolution", kRender, { 8. } },
        { kResamplerParamFilterClamp, "Clamp", kRender, { 0. } },
        { kSplineWarpParamBBox, "Bbox", kRender, { 0. } },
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
// Whether node produces layerID, among the planes it outputs.
bool
producesLayer(const NodePtr& node,
              const std::string& layerID)
{
    EffectInstancePtr effect = node->getEffectInstance();
    EffectInstance::ComponentsNeededMap comps;
    std::list<ImageLayerDesc> passThroughLayers;
    double passThroughTime = 0.;
    int passThroughView = 0;
    std::bitset<4> processChannels;
    EffectInstance::ProcessChannelsPerPlaneMap processChannelsPerPlane;
    int passThroughInput = -1;

    effect->getComponentsNeededAndProduced_public(effect->getRenderHash(), kTime, ViewIdx(0), &comps, &passThroughLayers, &passThroughTime, &passThroughView, &processChannels, &processChannelsPerPlane, &passThroughInput);
    for (const ImageLayerDesc& layer : comps[-1]) {
        if (layer.getLayerID() == layerID) {
            return true;
        }
    }

    return false;
}

bool
isIdentityOnSource(const NodePtr& node)
{
    EffectInstancePtr effect = node->getEffectInstance();
    const RectI window(0, 0, kParitySourceWidth, kParitySourceHeight);
    double inputTime = 0.;
    ViewIdx inputView(0);
    int inputNb = -1;
    const bool identity = effect->isIdentity_public(false, effect->getRenderHash(), kTime, RenderScale::identity, window, ViewIdx(0), &inputTime, &inputView, &inputNb);

    return identity && (inputNb == kSplineWarpInputSource);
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

TEST_F(SplineWarpKnobsTest, DataOutputKnobsAreOffWithTheirLayerSelectorsDisabled)
{
    NodePtr node = createNode(QString::fromUtf8(PLUGINID_NATRON_SPLINEWARP), PLUGIN_MAJOR_NATRON_SPLINEWARP);
    ASSERT_TRUE(node != nullptr);

    const struct
    {
        const char* boolName;
        const char* boolLabel;
        const char* layerName;
        const char* layerLabel;
        const char* defaultLayer;
        int nComps;
    } rows[] = {
        { kSplineWarpParamOutputUV, "Output UV", kSplineWarpParamOutputUVLayer, "Output UV Layer", kSplineWarpOutputUVLayer, 4 },
        { kSplineWarpParamOutputVector, "Output Vector", kSplineWarpParamOutputVectorLayer, "Output Vector Layer", kSplineWarpOutputVectorLayer, 2 },
    };
    ProjectPtr project = getApp()->getProject();
    for (const auto& row : rows) {
        KnobBoolPtr enabled = std::dynamic_pointer_cast<KnobBool>(node->getKnobByName(row.boolName));
        ASSERT_TRUE(enabled != nullptr) << row.boolName;
        EXPECT_EQ(std::string(row.boolLabel), enabled->getLabel());
        EXPECT_FALSE(enabled->getDefaultValue(0)) << row.boolName;
        EXPECT_FALSE(enabled->getValue()) << row.boolName;
        EXPECT_FALSE(enabled->isAnimationEnabled()) << row.boolName;
        KnobPagePtr page = enabled->getTopLevelPage();
        ASSERT_TRUE(page != nullptr) << row.boolName;
        EXPECT_EQ(std::string(kWarp), page->getLabel()) << row.boolName;

        KnobLayerSelectPtr layer = std::dynamic_pointer_cast<KnobLayerSelect>(node->getKnobByName(row.layerName));
        ASSERT_TRUE(layer != nullptr) << row.layerName;
        EXPECT_EQ(std::string(row.layerLabel), layer->getLabel());
        EXPECT_EQ(std::string(row.defaultLayer), layer->getLayer()) << row.layerName;
        EXPECT_FALSE(layer->getWithChannelButtons()) << row.layerName;
        page = layer->getTopLevelPage();
        ASSERT_TRUE(page != nullptr) << row.layerName;
        EXPECT_EQ(std::string(kWarp), page->getLabel()) << row.layerName;
        EXPECT_FALSE(layer->isEnabled(0)) << row.layerName << " while " << row.boolName << " is off";

        ImageLayerDesc registered;
        ASSERT_TRUE(project->findLayer(row.defaultLayer, &registered)) << row.defaultLayer;
        EXPECT_EQ(row.nComps, registered.getNumComponents()) << row.defaultLayer;

        ASSERT_TRUE(setKnobValues(node, row.boolName, { 1. }));
        EXPECT_TRUE(layer->isEnabled(0)) << row.layerName << " while " << row.boolName << " is on";
        ASSERT_TRUE(setKnobValues(node, row.boolName, { 0. }));
        EXPECT_FALSE(layer->isEnabled(0)) << row.layerName << " once " << row.boolName << " is off again";
    }

    const ImageLayerDesc uv = SplineWarp::defaultOutputDataLayer(SplineWarp::eDataPlaneUV);
    ASSERT_EQ(4, uv.getNumComponents());
    EXPECT_EQ(std::string("U"), uv.getChannels()[0]);
    EXPECT_EQ(std::string("V"), uv.getChannels()[1]);
    EXPECT_EQ(std::string("B"), uv.getChannels()[2]);
    EXPECT_EQ(std::string("A"), uv.getChannels()[3]);
    const ImageLayerDesc vector = SplineWarp::defaultOutputDataLayer(SplineWarp::eDataPlaneVector);
    ASSERT_EQ(2, vector.getNumComponents());
    EXPECT_EQ(std::string("X"), vector.getChannels()[0]);
    EXPECT_EQ(std::string("Y"), vector.getChannels()[1]);
}

TEST_F(SplineWarpKnobsTest, DataLayersAreProducedOnlyWhileTheirKnobIsOn)
{
    ProjectPtr project = getApp()->getProject();
    project->setAutoSetProjectFormatEnabled(true);
    project->setOrAddProjectFormat(Format(0, 0, kParitySourceWidth, kParitySourceHeight, "splineWarpKnobs64x48", 1.));

    NodePtr source = createNodeAtMajor(getApp(), kTestPluginIDParitySource, -1);
    NodePtr node = createNode(QString::fromUtf8(PLUGINID_NATRON_SPLINEWARP), PLUGIN_MAJOR_NATRON_SPLINEWARP);
    ASSERT_TRUE(source != nullptr);
    ASSERT_TRUE(node != nullptr);
    setParitySourceOrigin(source, 0, 0);
    connectNodes(source, node, kSplineWarpInputSource, true);
    std::shared_ptr<SplineWarp> warp = std::dynamic_pointer_cast<SplineWarp>(node->getEffectInstance());
    ASSERT_TRUE(warp != nullptr);

    EXPECT_FALSE(producesLayer(node, kSplineWarpOutputUVLayer));
    EXPECT_FALSE(producesLayer(node, kSplineWarpOutputVectorLayer));
    EXPECT_FALSE(warp->hasDataPlane(kTime, ViewIdx(0)));

    ASSERT_TRUE(setKnobValues(node, kSplineWarpParamOutputUV, { 1. }));
    EXPECT_TRUE(producesLayer(node, kSplineWarpOutputUVLayer));
    EXPECT_FALSE(producesLayer(node, kSplineWarpOutputVectorLayer));
    EXPECT_TRUE(warp->isDataPlane(SplineWarp::defaultOutputDataLayer(SplineWarp::eDataPlaneUV), kTime, ViewIdx(0)));
    EXPECT_FALSE(warp->isDataPlane(ImageLayerDesc::getRGBAComponents(), kTime, ViewIdx(0)));

    ASSERT_TRUE(setKnobValues(node, kSplineWarpParamOutputVector, { 1. }));
    EXPECT_TRUE(producesLayer(node, kSplineWarpOutputUVLayer));
    EXPECT_TRUE(producesLayer(node, kSplineWarpOutputVectorLayer));
    EXPECT_EQ(SplineWarp::eDataPlaneVector, warp->getDataPlaneKind(SplineWarp::defaultOutputDataLayer(SplineWarp::eDataPlaneVector), kTime, ViewIdx(0)));
    std::string message;
    EXPECT_TRUE(node->checkSelectedChannelsPresent(kTime, ViewIdx(0), &message)) << message;

    // A layer the user creates becomes the plane the vectors go to.
    const std::vector<std::string> customChannels = { "dx", "dy", "dz" };
    const ImageLayerDesc custom("warpVectors", customChannels);
    std::string error;
    project->addLayer(custom, LayerRegistryEntry::eOriginUser, &error);
    ImageLayerDesc found;
    ASSERT_TRUE(project->findLayer("warpVectors", &found)) << error;
    KnobLayerSelectPtr vectorLayer = std::dynamic_pointer_cast<KnobLayerSelect>(node->getKnobByName(kSplineWarpParamOutputVectorLayer));
    ASSERT_TRUE(vectorLayer != nullptr);
    vectorLayer->setLayer("warpVectors");
    EXPECT_TRUE(producesLayer(node, "warpVectors"));
    EXPECT_FALSE(producesLayer(node, kSplineWarpOutputVectorLayer));
    ImageLayerDesc produced;
    ASSERT_TRUE(warp->getOutputDataLayer(SplineWarp::eDataPlaneVector, kTime, ViewIdx(0), &produced));
    EXPECT_EQ(std::string("warpVectors"), produced.getLayerID());
    EXPECT_EQ(3, produced.getNumComponents());

    // One plane holds one output: the vectors give way to the UVs on a shared layer, and the
    // colour layer is never a data plane.
    vectorLayer->setLayer(kSplineWarpOutputUVLayer);
    EXPECT_FALSE(warp->getOutputDataLayer(SplineWarp::eDataPlaneVector, kTime, ViewIdx(0), &produced));
    EXPECT_TRUE(producesLayer(node, kSplineWarpOutputUVLayer));
    vectorLayer->setLayer(ImageLayerDesc::getRGBAComponents().getLayerID());
    EXPECT_FALSE(warp->getOutputDataLayer(SplineWarp::eDataPlaneVector, kTime, ViewIdx(0), &produced));

    ASSERT_TRUE(setKnobValues(node, kSplineWarpParamOutputUV, { 0. }));
    ASSERT_TRUE(setKnobValues(node, kSplineWarpParamOutputVector, { 0. }));
    EXPECT_FALSE(producesLayer(node, kSplineWarpOutputUVLayer));
    EXPECT_FALSE(warp->hasDataPlane(kTime, ViewIdx(0)));
}

// A data plane is written from the warp's own coordinates, so a node that would fold the warp
// into a downstream sampler, or skip it as an identity, would lose it.
TEST_F(SplineWarpKnobsTest, DataLayersStopFoldingAndIdentity)
{
    ProjectPtr project = getApp()->getProject();
    project->setAutoSetProjectFormatEnabled(true);
    project->setOrAddProjectFormat(Format(0, 0, kParitySourceWidth, kParitySourceHeight, "splineWarpKnobs64x48", 1.));

    NodePtr source = createNodeAtMajor(getApp(), kTestPluginIDParitySource, -1);
    NodePtr node = createNode(QString::fromUtf8(PLUGINID_NATRON_SPLINEWARP), PLUGIN_MAJOR_NATRON_SPLINEWARP);
    ASSERT_TRUE(source != nullptr);
    ASSERT_TRUE(node != nullptr);
    setParitySourceOrigin(source, 0, 0);
    connectNodes(source, node, kSplineWarpInputSource, true);
    EffectInstancePtr effect = node->getEffectInstance();

    EXPECT_TRUE(isIdentityOnSource(node)) << "no link";
    for (const char* name : { kSplineWarpParamOutputUV, kSplineWarpParamOutputVector }) {
        ASSERT_TRUE(setKnobValues(node, name, { 1. }));
        EXPECT_FALSE(isIdentityOnSource(node)) << name;
        ASSERT_TRUE(setKnobValues(node, name, { 0. }));
        EXPECT_TRUE(isIdentityOnSource(node)) << name << " off";
    }

    ASSERT_TRUE(linkQuad(contextOf(node), 20., 15., 16., 3.5, -2.25) != nullptr);
    int inputNb = -1;
    EXPECT_TRUE(effect->canOfferInverseWarp(kTime, ViewIdx(0), false, &inputNb));
    EXPECT_EQ(kSplineWarpInputSource, inputNb);
    for (const char* name : { kSplineWarpParamOutputUV, kSplineWarpParamOutputVector }) {
        ASSERT_TRUE(setKnobValues(node, name, { 1. }));
        EXPECT_FALSE(effect->canOfferInverseWarp(kTime, ViewIdx(0), false, &inputNb)) << name;
        ASSERT_TRUE(setKnobValues(node, name, { 0. }));
        EXPECT_TRUE(effect->canOfferInverseWarp(kTime, ViewIdx(0), false, &inputNb)) << name << " off";
    }
}

// Either output knob stops folding and the identity while its layer selector names the colour
// layer or a layer that does not resolve, where no data plane is produced.
TEST_F(SplineWarpKnobsTest, DataOutputKnobsStopFoldingWithoutAProducedLayer)
{
    ProjectPtr project = getApp()->getProject();
    project->setAutoSetProjectFormatEnabled(true);
    project->setOrAddProjectFormat(Format(0, 0, kParitySourceWidth, kParitySourceHeight, "splineWarpKnobs64x48", 1.));

    NodePtr source = createNodeAtMajor(getApp(), kTestPluginIDParitySource, -1);
    NodePtr node = createNode(QString::fromUtf8(PLUGINID_NATRON_SPLINEWARP), PLUGIN_MAJOR_NATRON_SPLINEWARP);
    ASSERT_TRUE(source != nullptr);
    ASSERT_TRUE(node != nullptr);
    setParitySourceOrigin(source, 0, 0);
    connectNodes(source, node, kSplineWarpInputSource, true);
    EffectInstancePtr effect = node->getEffectInstance();
    std::shared_ptr<SplineWarp> warp = std::dynamic_pointer_cast<SplineWarp>(effect);
    ASSERT_TRUE(warp != nullptr);

    const struct
    {
        const char* boolName;
        const char* layerName;
    } rows[] = {
        { kSplineWarpParamOutputUV, kSplineWarpParamOutputUVLayer },
        { kSplineWarpParamOutputVector, kSplineWarpParamOutputVectorLayer },
    };
    const std::string unproduced[] = { ImageLayerDesc::getRGBAComponents().getLayerID(), std::string("noSuchLayer") };
    for (const auto& row : rows) {
        KnobLayerSelectPtr layer = std::dynamic_pointer_cast<KnobLayerSelect>(node->getKnobByName(row.layerName));
        ASSERT_TRUE(layer != nullptr) << row.layerName;
        const std::string original = layer->getLayer();
        ASSERT_TRUE(setKnobValues(node, row.boolName, { 1. }));
        for (const std::string& layerID : unproduced) {
            layer->setLayer(layerID);
            const std::string what = std::string(row.boolName) + " on " + layerID;
            EXPECT_FALSE(warp->hasDataPlane(kTime, ViewIdx(0))) << what;
            EXPECT_FALSE(isIdentityOnSource(node)) << what;
        }
        ASSERT_TRUE(setKnobValues(node, row.boolName, { 0. }));
        EXPECT_TRUE(isIdentityOnSource(node)) << row.boolName << " off";
        layer->setLayer(original);
    }

    ASSERT_TRUE(linkQuad(contextOf(node), 20., 15., 16., 3.5, -2.25) != nullptr);
    int inputNb = -1;
    EXPECT_TRUE(effect->canOfferInverseWarp(kTime, ViewIdx(0), false, &inputNb));
    for (const auto& row : rows) {
        KnobLayerSelectPtr layer = std::dynamic_pointer_cast<KnobLayerSelect>(node->getKnobByName(row.layerName));
        ASSERT_TRUE(layer != nullptr) << row.layerName;
        const std::string original = layer->getLayer();
        ASSERT_TRUE(setKnobValues(node, row.boolName, { 1. }));
        for (const std::string& layerID : unproduced) {
            layer->setLayer(layerID);
            EXPECT_FALSE(effect->canOfferInverseWarp(kTime, ViewIdx(0), false, &inputNb)) << row.boolName << " on " << layerID;
        }
        ASSERT_TRUE(setKnobValues(node, row.boolName, { 0. }));
        EXPECT_TRUE(effect->canOfferInverseWarp(kTime, ViewIdx(0), false, &inputNb)) << row.boolName << " off";
        layer->setLayer(original);
    }
}
