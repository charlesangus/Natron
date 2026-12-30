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

#include <cstring>
#include <list>
#include <sstream>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include <QString>

#include "BaseTest.h"
#include "Native/NativeGolden.h"
#include "NativeParity.h"
#include "RenderBothWays.h"

#include "Engine/AbortableRenderInfo.h"
#include "Engine/AppInstance.h"
#include "Engine/AppManager.h"
#include "Engine/DeepImage.h"
#include "Engine/EffectInstance.h"
#include "Engine/Format.h"
#include "Engine/ImageLayerDesc.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/NodeMetadata.h"
#include "Engine/Nodes/Color/Grade.h"
#include "Engine/Nodes/Deep/DeepConstant.h"
#include "Engine/Nodes/Deep/DeepCrop.h"
#include "Engine/Nodes/Deep/DeepToImage.h"
#include "Engine/Nodes/Filter/Blur.h"
#include "Engine/Nodes/Image/EdgeModeKnob.h"
#include "Engine/Nodes/Image/ExtentKnobs.h"
#include "Engine/Nodes/Transform/Crop.h"
#include "Engine/Nodes/Transform/LensDistortion.h"
#include "Engine/Nodes/Transform/Position.h"
#include "Engine/Nodes/Transform/Transform.h"
#include "Engine/ParallelRenderArgs.h"
#include "Engine/Plugin.h"
#include "Engine/Project.h"
#include "Engine/RectD.h"
#include "Engine/RectI.h"
#include "Engine/RenderScale.h"
#include "Engine/TimeLine.h"
#include "Engine/ViewIdx.h"

#include <ofxNatron.h>

NATRON_NAMESPACE_USING

namespace {

const double kTime = 1.;
const char* const kGroup = "PixelAspectSameRatio";
const double kRatios[] = { 1., 2. };

std::string
ratioName(double ratio)
{
    return (ratio == 1.) ? "par1" : "par2";
}

class RenderScaleDisabledGuard {
public:
    explicit RenderScaleDisabledGuard(const char* pluginID)
        : _plugin(appPTR->getPluginBinary(QString::fromUtf8(pluginID), -1, -1, false))
        , _saved(_plugin ? _plugin->isRenderScaleEnabled() : true)
    {
        if (_plugin) {
            _plugin->setRenderScaleEnabled(false);
        }
    }

    ~RenderScaleDisabledGuard()
    {
        if (_plugin) {
            _plugin->setRenderScaleEnabled(_saved);
        }
    }

    RenderScaleDisabledGuard(const RenderScaleDisabledGuard&) = delete;
    RenderScaleDisabledGuard& operator=(const RenderScaleDisabledGuard&) = delete;

    bool valid() const
    {
        return _plugin != NULL;
    }

private:
    Plugin* _plugin;
    bool _saved;
};

bool
samePlaneBits(const RenderedPlane& a,
              const RenderedPlane& b,
              std::string* first)
{
    if ((a.window != b.window) || (a.channels != b.channels) || (a.pixels.size() != b.pixels.size())) {
        *first = "the two renders differ in window, channels or size";

        return false;
    }
    const std::size_t nComps = a.channels.empty() ? 1 : a.channels.size();
    for (std::size_t i = 0; i < a.pixels.size(); ++i) {
        if (std::memcmp(&a.pixels[i], &b.pixels[i], sizeof(float)) != 0) {
            const std::size_t pixel = i / nComps;
            std::ostringstream ss;
            ss.precision(9);
            ss << "first at (" << (a.window.x1 + (int)(pixel % a.window.width())) << "," << (a.window.y1 + (int)(pixel / a.window.width())) << ") channel "
               << (i % nComps) << ": expected " << a.pixels[i] << ", warm " << b.pixels[i];
            *first = ss.str();

            return false;
        }
    }

    return true;
}

} // namespace

class PixelAspectSameRatioTest
    : public BaseTest {
protected:
    void resetProject(double ratio)
    {
        ProjectPtr project = getApp()->getProject();

        project->reset(false, true);
        project->setAutoSetProjectFormatEnabled(true);
        project->setOrAddProjectFormat(Format(0, 0, kGoldenWidth, kGoldenHeight, "pixelAspectSameRatio_" + ratioName(ratio), ratio));
    }

    NodePtr makeSource()
    {
        NodePtr source = createNodeAtMajor(getApp(), kTestPluginIDParitySource, -1);

        EXPECT_NE(nullptr, source.get());
        if (source) {
            setParitySourceNoise(source, true);
            setParitySourceOrigin(source, 3, 2);
        }

        return source;
    }

    NodePtr make(const char* pluginID,
                 int major,
                 const NodePtr& input)
    {
        NodePtr node = createNode(QString::fromUtf8(pluginID), major);

        EXPECT_NE(nullptr, node.get()) << pluginID;
        if (node && input) {
            connectNodes(input, node, 0, true);
        }

        return node;
    }

    // The guard is only worth anything while every node of the graph shares the project ratio.
    bool expectRatio(const std::vector<NodePtr>& nodes,
                     double ratio)
    {
        bool ok = true;

        for (std::size_t i = 0; i < nodes.size(); ++i) {
            if (!nodes[i]) {
                ADD_FAILURE() << "node " << i << " of the graph was not created";
                ok = false;
                continue;
            }
            const NodeMetadataConstPtr metadata = nodes[i]->getEffectInstance()->getTimeInvariantMetadata();
            if (!metadata) {
                ADD_FAILURE() << nodes[i]->getPluginID() << " has no metadata";
                ok = false;
                continue;
            }
            const int nInputs = nodes[i]->getNInputs();
            for (int clip = -1; clip < nInputs; ++clip) {
                if ((clip >= 0) && !nodes[i]->getInput(clip)) {
                    continue;
                }
                if (metadata->getPixelAspectRatio(clip) != ratio) {
                    ADD_FAILURE() << nodes[i]->getPluginID() << " clip " << clip << " has pixel aspect " << metadata->getPixelAspectRatio(clip) << ", the project "
                                  << ratio;
                    ok = false;
                }
            }
        }

        return ok;
    }

    // The source's whole RoD at level 0, cached as an upstream pull would have left it. Deep
    // sources go through renderDeepRoI() under the frame render args the scheduler would install.
    void cacheWholeSource(const NodePtr& source,
                          bool deepSource,
                          const std::string& caseName)
    {
        const EffectInstancePtr effect = source->getEffectInstance();
        RectD rod;
        bool isProjectFormat = false;
        ASSERT_NE(eStatusFailed, effect->getRegionOfDefinition_public(effect->getRenderHash(), kTime, RenderScale::identity, ViewIdx(0), &rod, &isProjectFormat)) << caseName;
        const RectI window = rod.toPixelEnclosing(0u, effect->getTimeInvariantMetadata()->getPixelAspectRatio(-1));
        ASSERT_FALSE(window.isNull()) << caseName;

        if (deepSource) {
            AbortableRenderInfoPtr abortInfo = AbortableRenderInfo::create(true, 0);
            ParallelRenderArgsSetter frameRenderArgs(kTime,
                                                     ViewIdx(0),
                                                     true /*isRenderUserInteraction*/,
                                                     false /*isSequential*/,
                                                     abortInfo,
                                                     source,
                                                     0 /*textureIndex*/,
                                                     getApp()->getTimeLine().get(),
                                                     NodePtr(),
                                                     false /*isAnalysis*/,
                                                     false /*draftMode*/,
                                                     RenderStatsPtr());
            EffectInstance::RenderDeepRoIArgs args(kTime,
                                                   RenderScale::identity,
                                                   0 /*mipmapLevel*/,
                                                   ViewIdx(0),
                                                   false /*byPassCache*/,
                                                   window,
                                                   RectD(),
                                                   0 /*caller*/,
                                                   kTime);
            DeepImagePtr image;
            ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, effect->renderDeepRoI(args, &image)) << caseName;
            ASSERT_NE(nullptr, image.get()) << caseName;

            return;
        }

        std::list<ImageLayerDesc> layers;
        effect->getPresentLayers(kTime, ViewIdx(0), -1, &layers);
        ASSERT_FALSE(layers.empty()) << caseName;
        std::vector<RenderedPlane> planes;
        std::string error;
        ASSERT_TRUE(renderNodePlanesDirect(source, kTime, ViewIdx(0), 0, window, layers, &planes, &error, false /*byPassCache*/)) << caseName << " source: " << error;
    }

    // Renders through the cache from an empty one, then again with only the source's whole RoD
    // cached, and checks the cold render against its golden and the warm one bit for bit against the
    // cold one, or against a cold render of warmReference when given. The second render must take the
    // source from the cache: a plan that depended on what the source's entry covers would show up as
    // a difference.
    void checkCase(const NodePtr& node,
                   const NodePtr& source,
                   bool deepSource,
                   const std::string& caseName,
                   unsigned mipmapLevel,
                   const NodePtr& warmReference = NodePtr())
    {
        GpuPlacementOffGuard cpuOnly;
        std::list<ImageLayerDesc> layers;

        node->getEffectInstance()->getPresentLayers(kTime, ViewIdx(0), -1, &layers);
        ASSERT_FALSE(layers.empty()) << caseName;
        const RectI window = goldenWindow(mipmapLevel);

        appPTR->clearAllCaches();
        std::vector<RenderedPlane> cold;
        std::string error;
        ASSERT_TRUE(renderNodePlanesDirect(node, kTime, ViewIdx(0), mipmapLevel, window, layers, &cold, &error, false /*byPassCache*/)) << caseName << " cold: " << error;

        std::vector<RenderedPlane> reference;
        if (warmReference) {
            appPTR->clearAllCaches();
            ASSERT_TRUE(renderNodePlanesDirect(warmReference, kTime, ViewIdx(0), mipmapLevel, window, layers, &reference, &error, false /*byPassCache*/))
                << caseName << " warm reference: " << error;
        }

        appPTR->clearAllCaches();
        cacheWholeSource(source, deepSource, caseName);
        if (HasFatalFailure()) {
            return;
        }
        source->takeExecutionCount(Node::eExecutionDeviceCpu);
        std::vector<RenderedPlane> warm;
        ASSERT_TRUE(renderNodePlanesDirect(node, kTime, ViewIdx(0), mipmapLevel, window, layers, &warm, &error, false /*byPassCache*/)) << caseName << " warm: " << error;
        EXPECT_EQ(0, source->takeExecutionCount(Node::eExecutionDeviceCpu)) << caseName << ": the warm render ran the source instead of reading its cached entry";
        appPTR->clearAllCaches();

        const std::vector<RenderedPlane>& expected = warmReference ? reference : cold;
        ASSERT_EQ(layers.size(), cold.size()) << caseName;
        ASSERT_EQ(expected.size(), warm.size()) << caseName;
        for (std::size_t i = 0; i < expected.size(); ++i) {
            std::string first;
            EXPECT_TRUE(samePlaneBits(expected[i], warm[i], &first)) << caseName << " plane " << expected[i].layer.getLayerID() << ": the render with the source cached differs from "
                                                                     << (warmReference ? "the warm reference" : "the cold one") << "; " << first;
        }
        checkGoldenPlanes(cold, kGroup, caseName);
    }
};

TEST_F(PixelAspectSameRatioTest, GoldenCropFormatExtent)
{
    for (double ratio : kRatios) {
        resetProject(ratio);
        NodePtr source = makeSource();
        NodePtr crop = make(PLUGINID_NATRON_CROP, PLUGIN_MAJOR_NATRON_CROP, source);
        ASSERT_NE(nullptr, crop.get());
        ASSERT_TRUE(setKnobValue(crop, kNativeGeneratorParamExtent, std::string(kNativeGeneratorExtentFormat)));
        ASSERT_TRUE(setKnobValues(crop, kNatronParamFormatSize, { 50., 40. }));
        ASSERT_TRUE(setKnobValues(crop, kNatronParamFormatPar, { ratio }));
        ASSERT_TRUE(setKnobValues(crop, kCropParamReformat, { 1. }));
        ASSERT_TRUE(setKnobValues(crop, kCropParamSoftness, { 0. }));
        ASSERT_TRUE(setKnobValue(crop, kEdgeModeParam, std::string("black")));
        ASSERT_TRUE(expectRatio({ source, crop }, ratio));
        checkCase(crop, source, false, "Crop_format_" + ratioName(ratio), 0);
    }
}

TEST_F(PixelAspectSameRatioTest, GoldenPosition)
{
    for (double ratio : kRatios) {
        resetProject(ratio);
        NodePtr source = makeSource();
        NodePtr position = make(PLUGINID_NATRON_POSITION, PLUGIN_MAJOR_NATRON_POSITION, source);
        ASSERT_NE(nullptr, position.get());
        ASSERT_TRUE(setKnobValues(position, kPositionParamTranslate, { 7., -4. }));
        ASSERT_TRUE(expectRatio({ source, position }, ratio));
        checkCase(position, source, false, "Position_" + ratioName(ratio), 0);
    }
}

TEST_F(PixelAspectSameRatioTest, GoldenTransformChain)
{
    for (double ratio : kRatios) {
        resetProject(ratio);
        NodePtr source = makeSource();
        NodePtr first = make(PLUGINID_NATRON_TRANSFORM, PLUGIN_MAJOR_NATRON_TRANSFORM, source);
        NodePtr second = make(PLUGINID_NATRON_TRANSFORM, PLUGIN_MAJOR_NATRON_TRANSFORM, first);
        ASSERT_NE(nullptr, first.get());
        ASSERT_NE(nullptr, second.get());
        ASSERT_TRUE(setKnobValues(first, kTransformNodeParamTranslate, { 3.5, -2.25 }));
        ASSERT_TRUE(setKnobValues(first, kTransformNodeParamRotate, { 12. }));
        ASSERT_TRUE(setKnobValues(second, kTransformNodeParamScale, { 0.8 }));
        ASSERT_TRUE(setKnobValues(second, kTransformNodeParamTranslate, { -1.75, 4.5 }));
        ASSERT_TRUE(expectRatio({ source, first, second }, ratio));
        checkCase(second, source, false, "TransformChain_" + ratioName(ratio), 0);
    }
}

TEST_F(PixelAspectSameRatioTest, GoldenBlur)
{
    for (double ratio : kRatios) {
        resetProject(ratio);
        NodePtr source = makeSource();
        NodePtr blur = make(PLUGINID_NATRON_BLUR, PLUGIN_MAJOR_NATRON_BLUR, source);
        ASSERT_NE(nullptr, blur.get());
        ASSERT_TRUE(setKnobValues(blur, kBlurParamSize, { 5. }));
        ASSERT_TRUE(expectRatio({ source, blur }, ratio));
        checkCase(blur, source, false, "Blur_" + ratioName(ratio), 0);
    }
}

TEST_F(PixelAspectSameRatioTest, GoldenLensDistortion)
{
    for (double ratio : kRatios) {
        resetProject(ratio);
        NodePtr source = makeSource();
        NodePtr lens = make(PLUGINID_NATRON_LENSDISTORTION, PLUGIN_MAJOR_NATRON_LENSDISTORTION, source);
        ASSERT_NE(nullptr, lens.get());
        ASSERT_TRUE(setKnobValue(lens, kLensDistortionParamModel, std::string(kLensDistortionModelNuke)));
        ASSERT_TRUE(setKnobValue(lens, kLensDistortionParamDirection, std::string(kLensDistortionDirectionDistort)));
        ASSERT_TRUE(setKnobValues(lens, kLensDistortionParamK1, { 0.12 }));
        ASSERT_TRUE(expectRatio({ source, lens }, ratio));
        checkCase(lens, source, false, "LensDistortion_" + ratioName(ratio), 0);
    }
}

TEST_F(PixelAspectSameRatioTest, GoldenNoRenderScaleAtMipmap1)
{
    for (double ratio : kRatios) {
        resetProject(ratio);
        NodePtr source = makeSource();
        NodePtr fullScale;
        {
            RenderScaleDisabledGuard noRenderScale(PLUGINID_NATRON_BLUR);
            ASSERT_TRUE(noRenderScale.valid());
            fullScale = make(PLUGINID_NATRON_BLUR, PLUGIN_MAJOR_NATRON_BLUR, source);
        }
        ASSERT_NE(nullptr, fullScale.get());
        ASSERT_EQ(EffectInstance::eSupportsNo, fullScale->getEffectInstance()->supportsRenderScaleMaybe());
        ASSERT_TRUE(setKnobValues(fullScale, kBlurParamSize, { 3. }));
        NodePtr grade = make(PLUGINID_NATRON_GRADE, PLUGIN_MAJOR_NATRON_GRADE, fullScale);
        ASSERT_NE(nullptr, grade.get());
        ASSERT_TRUE(setKnobValues(grade, "multiply", { 1.25 }));
        ASSERT_TRUE(expectRatio({ source, fullScale, grade }, ratio));

        // The warm render reads the source's level-0 entry box-downscaled to level 1, where a cold one
        // renders the noise at level 1. A source without render scale renders level 0 and downscales
        // it the same way, so the same graph over it gives what the warm render must.
        NodePtr referenceSource = makeSource();
        ASSERT_NE(nullptr, referenceSource.get());
        referenceSource->getEffectInstance()->setSupportsRenderScaleMaybe(EffectInstance::eSupportsNo);
        NodePtr referenceBlur;
        {
            RenderScaleDisabledGuard noRenderScale(PLUGINID_NATRON_BLUR);
            ASSERT_TRUE(noRenderScale.valid());
            referenceBlur = make(PLUGINID_NATRON_BLUR, PLUGIN_MAJOR_NATRON_BLUR, referenceSource);
        }
        ASSERT_NE(nullptr, referenceBlur.get());
        ASSERT_EQ(EffectInstance::eSupportsNo, referenceBlur->getEffectInstance()->supportsRenderScaleMaybe());
        ASSERT_TRUE(setKnobValues(referenceBlur, kBlurParamSize, { 3. }));
        NodePtr referenceGrade = make(PLUGINID_NATRON_GRADE, PLUGIN_MAJOR_NATRON_GRADE, referenceBlur);
        ASSERT_NE(nullptr, referenceGrade.get());
        ASSERT_TRUE(setKnobValues(referenceGrade, "multiply", { 1.25 }));
        ASSERT_TRUE(expectRatio({ referenceSource, referenceBlur, referenceGrade }, ratio));

        checkCase(grade, source, false, "NoRenderScale_" + ratioName(ratio) + "_s05", 1, referenceGrade);
    }
}

TEST_F(PixelAspectSameRatioTest, GoldenDeepCropFlatten)
{
    for (double ratio : kRatios) {
        resetProject(ratio);
        NodePtr constant = make(PLUGINID_NATRON_DEEPCONSTANT, -1, NodePtr());
        NodePtr crop = make(PLUGINID_NATRON_DEEPCROP, -1, constant);
        NodePtr flatten = make(PLUGINID_NATRON_DEEPTOIMAGE, -1, crop);
        ASSERT_NE(nullptr, constant.get());
        ASSERT_NE(nullptr, crop.get());
        ASSERT_NE(nullptr, flatten.get());
        ASSERT_TRUE(setKnobValues(constant, kNatronParamFormatSize, { (double)kGoldenWidth, (double)kGoldenHeight }));
        ASSERT_TRUE(setKnobValues(constant, kNatronParamFormatPar, { ratio }));
        ASSERT_TRUE(setKnobValues(constant, kDeepConstantParamSamples, { 3. }));
        ASSERT_TRUE(setKnobValues(constant, kDeepConstantParamColorFront, { 0.6, 0.3, 0.1, 0.4 }));
        ASSERT_TRUE(setKnobValues(crop, "bbox", { 9. * ratio, 7., 41. * ratio, 37. }));
        ASSERT_TRUE(setKnobValues(crop, "useBbox", { 1. }));
        ASSERT_TRUE(expectRatio({ constant, crop, flatten }, ratio));
        checkCase(flatten, constant, true, "DeepCropFlatten_" + ratioName(ratio), 0);
    }
}
