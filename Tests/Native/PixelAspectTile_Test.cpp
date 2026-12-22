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

#include <list>
#include <sstream>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include <QString>

#include "BaseTest.h"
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
#include "Engine/Nodes/Deep/DeepConstant.h"
#include "Engine/Nodes/Deep/DeepMerge.h"
#include "Engine/Nodes/Deep/DeepToImage.h"
#include "Engine/Nodes/Image/EdgeModeKnob.h"
#include "Engine/Nodes/Image/NativeGenerator.h"
#include "Engine/Nodes/Transform/Crop.h"
#include "Engine/ParallelRenderArgs.h"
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

ImageLayerDesc
colorLayer(const NodePtr& node)
{
    std::list<ImageLayerDesc> layers;

    node->getEffectInstance()->getPresentLayers(kTime, ViewIdx(0), -1, &layers);
    for (std::list<ImageLayerDesc>::const_iterator it = layers.begin(); it != layers.end(); ++it) {
        if (it->isColorLayer()) {
            return *it;
        }
    }

    return ImageLayerDesc();
}

// Reads through the cache: a render that bypasses it would hide the dependence under test.
bool
renderCached(const NodePtr& node,
             const RectI& window,
             RenderedPlane* plane)
{
    std::list<ImageLayerDesc> layers;
    layers.push_back(colorLayer(node));
    std::vector<RenderedPlane> planes;
    std::string error;
    const bool ok = renderNodePlanesDirect(node, kTime, ViewIdx(0), 0, window, layers, &planes, &error, false /*byPassCache*/);
    EXPECT_TRUE(ok) << error;
    if (!ok || (planes.size() != 1)) {
        return false;
    }
    *plane = planes[0];

    return true;
}

void
expectSamePlanes(const RenderedPlane& cold,
                 const RenderedPlane& warm,
                 const RectI& tile)
{
    ASSERT_EQ(cold.pixels.size(), warm.pixels.size());
    const std::size_t nComps = cold.channels.size();
    ASSERT_GT(nComps, 0u);
    std::size_t differing = 0;
    std::ostringstream first;
    for (std::size_t i = 0; i < cold.pixels.size(); ++i) {
        if (cold.pixels[i] != warm.pixels[i]) {
            if (differing == 0) {
                const std::size_t pixel = i / nComps;
                first << "first at (" << (tile.x1 + (int)(pixel % tile.width())) << "," << (tile.y1 + (int)(pixel / tile.width())) << ") channel " << (i % nComps) << ": empty cache " << cold.pixels[i] << ", larger entry cached " << warm.pixels[i];
            }
            ++differing;
        }
    }
    EXPECT_EQ(0u, differing) << "the tile's pixels depended on the cache contents: " << differing << " values differ between an empty cache and one holding a larger source entry; " << first.str();
}

// Every pixel of the tile holds what its first one holds: a tile inside constant inputs.
void
expectUniform(const RenderedPlane& plane,
              const RectI& tile)
{
    const std::size_t nComps = plane.channels.size();
    ASSERT_GT(nComps, 0u);
    ASSERT_GE(plane.pixels.size(), nComps);
    std::size_t differing = 0;
    std::ostringstream first;
    for (std::size_t i = nComps; i < plane.pixels.size(); ++i) {
        if (plane.pixels[i] != plane.pixels[i % nComps]) {
            if (differing == 0) {
                const std::size_t pixel = i / nComps;
                first << "first at (" << (tile.x1 + (int)(pixel % tile.width())) << "," << (tile.y1 + (int)(pixel / tile.width())) << ") channel " << (i % nComps) << ": " << plane.pixels[i]
                      << ", at the tile's origin " << plane.pixels[i % nComps];
            }
            ++differing;
        }
    }
    EXPECT_EQ(0u, differing) << "the tile over constant inputs is not uniform: " << differing << " values differ; " << first.str();
}

} // namespace

class PixelAspectTileTest
    : public BaseTest {
protected:
    void resetProject()
    {
        ProjectPtr project = getApp()->getProject();

        project->reset(false, true);
        project->setAutoSetProjectFormatEnabled(true);
        project->setOrAddProjectFormat(Format(0, 0, kParitySourceWidth, kParitySourceHeight, "pixelAspectTilePar1", 1.));
    }

    // Under the frame render args the scheduler would install, so the deep entry lands in the
    // cache exactly as an upstream pull would have left it.
    bool renderDeepCached(const NodePtr& node,
                          const RectI& window)
    {
        AbortableRenderInfoPtr abortInfo = AbortableRenderInfo::create(true, 0);
        ParallelRenderArgsSetter frameRenderArgs(kTime,
                                                 ViewIdx(0),
                                                 true /*isRenderUserInteraction*/,
                                                 false /*isSequential*/,
                                                 abortInfo,
                                                 node,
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

        return (node->getEffectInstance()->renderDeepRoI(args, &image) == EffectInstance::eRenderRoIRetCodeOk) && (image != nullptr);
    }
};

TEST_F(PixelAspectTileTest, CropTileDoesNotDependOnTheCache)
{
    resetProject();
    NodePtr source = createNodeAtMajor(getApp(), kTestPluginIDParitySource, -1);
    NodePtr crop = createNode(QString::fromUtf8(PLUGINID_NATRON_CROP), PLUGIN_MAJOR_NATRON_CROP);
    ASSERT_TRUE(bool(source));
    ASSERT_TRUE(bool(crop));
    setParitySourceComponents(source, "rgba");
    setParitySourceOrigin(source, 3, 5);
    connectNodes(source, crop, 0, true);
    ASSERT_TRUE(setKnobValue(crop, kNativeGeneratorParamExtent, std::string(kNativeGeneratorExtentFormat)));
    ASSERT_TRUE(setKnobValues(crop, kNatronParamFormatSize, { 50., 40. }));
    ASSERT_TRUE(setKnobValues(crop, kNatronParamFormatPar, { 2. }));
    ASSERT_TRUE(setKnobValues(crop, kCropParamReformat, { 1. }));
    ASSERT_TRUE(setKnobValues(crop, kCropParamSoftness, { 0. }));
    ASSERT_TRUE(setKnobValue(crop, kEdgeModeParam, std::string("black")));
    ASSERT_EQ(1., source->getEffectInstance()->getTimeInvariantMetadata()->getPixelAspectRatio(-1));
    ASSERT_EQ(2., crop->getEffectInstance()->getTimeInvariantMetadata()->getPixelAspectRatio(-1));

    const RectI tile(20, 5, 45, 35);
    const RectI sourceWindow = paritySourceWindow(source, kTime, 0);

    appPTR->clearAllCaches();
    RenderedPlane cold;
    ASSERT_TRUE(renderCached(crop, tile, &cold));

    appPTR->clearAllCaches();
    RenderedPlane larger;
    ASSERT_TRUE(renderCached(source, sourceWindow, &larger));
    RenderedPlane warm;
    ASSERT_TRUE(renderCached(crop, tile, &warm));
    appPTR->clearAllCaches();

    expectSamePlanes(cold, warm, tile);
}

// No deep node changes the ratio itself, so DeepMerge's first input sets it: B, at ratio 1,
// reaches the merge through a clip forced to A's ratio 2.
TEST_F(PixelAspectTileTest, DeepTileDoesNotDependOnTheCache)
{
    resetProject();
    NodePtr front = createNode(QString::fromUtf8(PLUGINID_NATRON_DEEPCONSTANT), -1);
    NodePtr back = createNode(QString::fromUtf8(PLUGINID_NATRON_DEEPCONSTANT), -1);
    NodePtr merge = createNode(QString::fromUtf8(PLUGINID_NATRON_DEEPMERGE), -1);
    NodePtr flatten = createNode(QString::fromUtf8(PLUGINID_NATRON_DEEPTOIMAGE), -1);
    ASSERT_NE(nullptr, front.get());
    ASSERT_NE(nullptr, back.get());
    ASSERT_NE(nullptr, merge.get());
    ASSERT_NE(nullptr, flatten.get());
    ASSERT_TRUE(setKnobValues(front, kNatronParamFormatSize, { 32., 40. }));
    ASSERT_TRUE(setKnobValues(front, kNatronParamFormatPar, { 1. }));
    ASSERT_TRUE(setKnobValues(front, kDeepConstantParamSamples, { 1. }));
    ASSERT_TRUE(setKnobValues(front, kDeepConstantParamColorFront, { 0.2, 0.1, 0.05, 0.3 }));
    ASSERT_TRUE(setKnobValues(back, kNatronParamFormatSize, { 64., 40. }));
    ASSERT_TRUE(setKnobValues(back, kNatronParamFormatPar, { 1. }));
    ASSERT_TRUE(setKnobValues(back, kDeepConstantParamSamples, { 3. }));
    ASSERT_TRUE(setKnobValues(back, kDeepConstantParamColorFront, { 0.6, 0.3, 0.1, 0.4 }));
    // Connected at one ratio first: a single-ratio node refuses an input at a different one.
    connectNodes(front, merge, 0, true);
    connectNodes(back, merge, 1, true);
    connectNodes(merge, flatten, 0, true);
    ASSERT_TRUE(setKnobValues(front, kNatronParamFormatPar, { 2. }));
    ASSERT_EQ(1., back->getEffectInstance()->getTimeInvariantMetadata()->getPixelAspectRatio(-1));
    ASSERT_EQ(2., merge->getEffectInstance()->getTimeInvariantMetadata()->getPixelAspectRatio(-1));
    ASSERT_EQ(2., merge->getEffectInstance()->getTimeInvariantMetadata()->getPixelAspectRatio(1));
    ASSERT_EQ(2., flatten->getEffectInstance()->getTimeInvariantMetadata()->getPixelAspectRatio(-1));

    const RectI tile(5, 5, 25, 35);
    RectD backRoD;
    bool isProjectFormat = false;
    EffectInstancePtr backEffect = back->getEffectInstance();
    ASSERT_NE(eStatusFailed, backEffect->getRegionOfDefinition_public(backEffect->getRenderHash(), kTime, RenderScale::identity, ViewIdx(0), &backRoD, &isProjectFormat));
    const RectI backWindow = backRoD.toPixelEnclosing(0u, 1.);
    ASSERT_GE(backWindow.x2, 2 * tile.x2);

    appPTR->clearAllCaches();
    RenderedPlane cold;
    ASSERT_TRUE(renderCached(flatten, tile, &cold));

    // Both constants cover the whole tile. The merge indexes back's samples by its own columns 5 to
    // 25; converted at back's own ratio 1 instead, the request would be columns 10 to 50, leaving
    // columns 5 to 9 without back's samples from an empty cache.
    expectUniform(cold, tile);

    appPTR->clearAllCaches();
    ASSERT_TRUE(renderDeepCached(back, backWindow));
    RenderedPlane warm;
    ASSERT_TRUE(renderCached(flatten, tile, &warm));
    appPTR->clearAllCaches();

    expectSamePlanes(cold, warm, tile);
}
