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

#include <cmath>
#include <map>
#include <memory>
#include <sstream>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include <QString>

#include "BaseTest.h"
#include "NativeParity.h"
#include "RenderBothWays.h"

#include "Engine/AppInstance.h"
#include "Engine/AppManager.h"
#include "Engine/EffectInstance.h"
#include "Engine/Format.h"
#include "Engine/ImageLayerDesc.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/NodeMetadata.h"
#include "Engine/Nodes/Color/Grade.h"
#include "Engine/Nodes/Transform/Reformat.h"
#include "Engine/Nodes/Transform/Transform.h"
#include "Engine/ParallelRenderArgs.h"
#include "Engine/Project.h"
#include "Engine/RectD.h"
#include "Engine/RectI.h"
#include "Engine/RenderScale.h"
#include "Engine/Settings.h"
#include "Engine/Transform.h"
#include "Engine/ViewIdx.h"

NATRON_NAMESPACE_USING

namespace {

const double kTime = 1.;
const double kTranslateX = 8.;
const double kTranslateY = 4.;

// A source ratio and the ratio a Reformat to a box turns it into.
struct RatioCase {
    double source;
    double reformat;
    const char* name;
};

const RatioCase kRatioCases[] = {
    { 2., 1., "source2_reformat1" },
    { 1., 2., "source1_reformat2" },
};

const unsigned kLevels[] = { 0u, 1u };

class ConcatenationGuard {
public:
    explicit ConcatenationGuard(bool enabled)
        : _knob(std::dynamic_pointer_cast<KnobBool>(appPTR->getCurrentSettings()->getKnobByName("transformCatSupport")))
        , _saved(_knob ? _knob->getValue() : true)
    {
        if (_knob) {
            _knob->setValue(enabled);
        }
    }

    ~ConcatenationGuard()
    {
        if (_knob) {
            _knob->setValue(_saved);
        }
    }

    ConcatenationGuard(const ConcatenationGuard&) = delete;
    ConcatenationGuard& operator=(const ConcatenationGuard&) = delete;

    bool valid() const
    {
        return (bool)_knob;
    }

private:
    KnobBoolPtr _knob;
    bool _saved;
};

std::string
describe(const RectD& r)
{
    std::ostringstream ss;

    ss.precision(12);
    ss << "(" << r.x1 << ", " << r.y1 << ") - (" << r.x2 << ", " << r.y2 << ")";

    return ss.str();
}

bool
nearlyEqual(const RectD& a,
            const RectD& b)
{
    const double eps = 1e-9;

    return (std::fabs(a.x1 - b.x1) <= eps) && (std::fabs(a.y1 - b.y1) <= eps) && (std::fabs(a.x2 - b.x2) <= eps) && (std::fabs(a.y2 - b.y2) <= eps);
}

double
outputRatio(const NodePtr& node)
{
    const NodeMetadataConstPtr metadata = node->getEffectInstance()->getRenderMetadata(kTime, ViewIdx(0));

    return metadata ? metadata->getPixelAspectRatio(-1) : 0.;
}

} // namespace

class PixelAspectMultiRatioTest
    : public BaseTest {
protected:
    void resetProject(double ratio)
    {
        ProjectPtr project = getApp()->getProject();

        project->reset(false, true);
        project->setAutoSetProjectFormatEnabled(true);
        project->setOrAddProjectFormat(Format(0, 0, 64, 48, ratio == 1. ? "pixelAspectMultiRatio_par1" : "pixelAspectMultiRatio_par2", ratio));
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

    NodePtr makeTranslate(const NodePtr& input)
    {
        NodePtr node = make(PLUGINID_NATRON_TRANSFORM, PLUGIN_MAJOR_NATRON_TRANSFORM, input);

        if (node) {
            EXPECT_TRUE(setKnobValues(node, kTransformNodeParamTranslate, { kTranslateX, kTranslateY }));
        }

        return node;
    }

    // A box of another pixel aspect ratio that keeps the bounding box, so that the Reformat
    // concatenates.
    NodePtr makeReformat(const NodePtr& input,
                         double ratio)
    {
        NodePtr node = make(PLUGINID_NATRON_REFORMAT, PLUGIN_MAJOR_NATRON_REFORMAT, input);

        if (node) {
            EXPECT_TRUE(setKnobValue(node, kReformatParamType, kReformatParamTypeOptionToBox));
            EXPECT_TRUE(setKnobValues(node, kReformatParamBoxSize, { 48. / ratio, 40. }));
            EXPECT_TRUE(setKnobValues(node, kReformatParamBoxFixed, { 1. }));
            EXPECT_TRUE(setKnobValues(node, kReformatParamBoxPar, { ratio }));
            EXPECT_TRUE(setKnobValue(node, kReformatParamResize, kReformatParamResizeOptionDistort));
            EXPECT_TRUE(setKnobValues(node, kReformatParamPreserveBoundingBox, { 1. }));
        }

        return node;
    }

    NodePtr makeGrade(const NodePtr& input)
    {
        NodePtr node = make(PLUGINID_NATRON_GRADE, PLUGIN_MAJOR_NATRON_GRADE, input);

        if (node) {
            EXPECT_TRUE(setKnobValues(node, "multiply", { 1.25 }));
        }

        return node;
    }

    // What transformInputRois() leaves for the source of consumer's input 0 when consumer asks
    // for roi on it, and the region the matrix itself gives with the input clip's ratio on the
    // consumer side and the source's on the other.
    void pullBack(const NodePtr& consumer,
                  const NodePtr& source,
                  unsigned mipmapLevel,
                  const RectD& roi,
                  RectD* actual,
                  RectD* fromMatrix)
    {
        const EffectInstancePtr effect = consumer->getEffectInstance();
        const RenderScale scale = RenderScale::fromMipmapLevel(mipmapLevel);
        InputMatrixMapPtr transforms = std::make_shared<InputMatrixMap>();

        effect->tryConcatenateTransforms(kTime, false, ViewIdx(0), scale, transforms.get());
        const InputMatrixMap::const_iterator found = transforms->find(0);
        ASSERT_TRUE(found != transforms->end()) << consumer->getPluginID() << " concatenates nothing on input 0";
        ASSERT_NE(nullptr, found->second.cat.get()) << "the chain is not matrices alone";
        ASSERT_NE(nullptr, found->second.newInputEffect.get());
        const EffectInstancePtr rerouted = found->second.newInputEffect->getInput(found->second.newInputNbToFetchFrom);
        ASSERT_EQ(source->getEffectInstance(), rerouted) << "the chain stops before the source";

        const EffectInstancePtr input = effect->getInput(0);
        ASSERT_NE(nullptr, input.get());
        RoIMap rois;
        rois[input] = roi;
        std::map<int, EffectInstancePtr> reroutes;
        EffectInstance::transformInputRois(effect.get(), transforms, kTime, ViewIdx(0), scale, &rois, &reroutes);
        const RoIMap::const_iterator pulled = rois.find(rerouted);
        ASSERT_TRUE(pulled != rois.end()) << "no region of interest for the source";
        *actual = pulled->second;

        const NodeMetadataConstPtr metadata = effect->getRenderMetadata(kTime, ViewIdx(0));
        ASSERT_NE(nullptr, metadata.get());
        const double inputPar = metadata->getPixelAspectRatio(0);
        const double sourcePar = outputRatio(source);
        const double det = Transform::matDeterminant(*found->second.cat);
        ASSERT_NE(0., det);
        const OfxPointD s = scale.toOfxPointD();
        const Transform::Matrix3x3 inverse = Transform::matInverse(*found->second.cat, det);
        const Transform::Matrix3x3 m = Transform::matMul(Transform::matMul(Transform::matPixelToCanonical(sourcePar, s.x, s.y, false), inverse),
                                                         Transform::matCanonicalToPixel(inputPar, s.x, s.y, false));
        Transform::transformRegionFromRoD(roi, m, *fromMatrix);
    }

    // The middle of node's region of definition at mipmapLevel, in its pixels.
    RectI tileOf(const NodePtr& node,
                 unsigned mipmapLevel)
    {
        const EffectInstancePtr effect = node->getEffectInstance();
        RectD rod;
        bool isProjectFormat = false;

        EXPECT_NE(eStatusFailed, effect->getRegionOfDefinition_public(effect->getRenderHash(), kTime, RenderScale::fromMipmapLevel(mipmapLevel), ViewIdx(0), &rod, &isProjectFormat));
        const RectI whole = rod.toPixelEnclosing(mipmapLevel, outputRatio(node));
        const int w = whole.width();
        const int h = whole.height();

        return RectI(whole.x1 + w / 4, whole.y1 + h / 4, whole.x1 + (3 * w) / 4, whole.y1 + (3 * h) / 4);
    }

    // Renders the graph ending at node over its middle tile with and without concatenation. Each
    // resample but the Reformat's is a whole-pixel offset, so both renders filter once and only
    // rounding in the composed matrix separates them; a region of interest pulled back at the
    // wrong ratio leaves black or misplaced pixels.
    void expectConcatenationKeepsPixels(const NodePtr& node,
                                        unsigned mipmapLevel,
                                        const std::string& caseName)
    {
        GpuPlacementOffGuard cpuOnly;
        const RectI tile = tileOf(node, mipmapLevel);
        ASSERT_FALSE(tile.isNull()) << caseName;

        std::vector<RenderedPlane> concatenated;
        std::vector<RenderedPlane> separate;
        std::string error;
        {
            ConcatenationGuard on(true);
            ASSERT_TRUE(on.valid());
            ASSERT_TRUE(renderNodePlanesScheduled(node, kTime, ViewIdx(0), mipmapLevel, tile, true /*byPassCache*/, &concatenated, &error)) << caseName << " concatenated: " << error;
        }
        {
            ConcatenationGuard off(false);
            ASSERT_TRUE(renderNodePlanesScheduled(node, kTime, ViewIdx(0), mipmapLevel, tile, true /*byPassCache*/, &separate, &error)) << caseName << " separate: " << error;
        }
        ASSERT_EQ(separate.size(), concatenated.size()) << caseName;
        for (std::size_t p = 0; p < separate.size(); ++p) {
            ASSERT_EQ(separate[p].window, concatenated[p].window) << caseName;
            ASSERT_EQ(separate[p].pixels.size(), concatenated[p].pixels.size()) << caseName;
            float worst = 0.f;
            std::size_t worstAt = 0;
            for (std::size_t i = 0; i < separate[p].pixels.size(); ++i) {
                const float diff = std::fabs(separate[p].pixels[i] - concatenated[p].pixels[i]);
                if (!(diff <= worst)) {
                    worst = diff;
                    worstAt = i;
                }
            }
            EXPECT_LE(worst, 1e-4f) << caseName << " plane " << separate[p].layer.getLayerID() << ": value " << worstAt << " is " << separate[p].pixels[worstAt]
                                    << " without concatenation, " << concatenated[p].pixels[worstAt] << " with it";
        }
    }
};

// Source -> Transform -> Reformat -> Transform -> Grade: the second Transform concatenates the
// Reformat and the first Transform, whose matrix maps the source's pixels to the Reformat's.
TEST_F(PixelAspectMultiRatioTest, TransformOverReformatPullsBackAtTheSourceRatio)
{
    for (const RatioCase& ratios : kRatioCases) {
        resetProject(ratios.source);
        NodePtr source = makeSource();
        NodePtr first = makeTranslate(source);
        NodePtr reformat = makeReformat(first, ratios.reformat);
        NodePtr second = makeTranslate(reformat);
        NodePtr grade = makeGrade(second);
        ASSERT_TRUE(source && first && reformat && second && grade);
        ASSERT_EQ(ratios.source, outputRatio(source)) << ratios.name;
        ASSERT_EQ(ratios.reformat, outputRatio(reformat)) << ratios.name;
        ASSERT_EQ(ratios.reformat, outputRatio(second)) << ratios.name;

        for (unsigned level : kLevels) {
            const std::string caseName = std::string(ratios.name) + "_level" + std::to_string(level);
            const RectD roi(10., 8., 30., 26.);
            RectD actual, fromMatrix;
            pullBack(second, source, level, roi, &actual, &fromMatrix);
            if (HasFatalFailure()) {
                return;
            }
            EXPECT_TRUE(nearlyEqual(fromMatrix, actual)) << caseName << ": pulled back to " << describe(actual) << ", the matrix at the clips' ratios gives " << describe(fromMatrix);
            expectConcatenationKeepsPixels(grade, level, caseName);
        }
    }
}

// Source -> Transform -> Reformat -> Grade: the Reformat, whose clips have two ratios, concatenates
// the Transform. A translation pulls a region back by the translation, in canonical coordinates,
// whatever the ratios.
TEST_F(PixelAspectMultiRatioTest, ReformatOverTransformPullsBackAtItsInputRatio)
{
    for (const RatioCase& ratios : kRatioCases) {
        resetProject(ratios.source);
        NodePtr source = makeSource();
        NodePtr first = makeTranslate(source);
        NodePtr reformat = makeReformat(first, ratios.reformat);
        NodePtr grade = makeGrade(reformat);
        ASSERT_TRUE(source && first && reformat && grade);
        ASSERT_EQ(ratios.source, outputRatio(first)) << ratios.name;
        ASSERT_EQ(ratios.reformat, outputRatio(reformat)) << ratios.name;

        for (unsigned level : kLevels) {
            const std::string caseName = std::string(ratios.name) + "_level" + std::to_string(level);
            const RectD roi(10., 8., 30., 26.);
            RectD actual, fromMatrix;
            pullBack(reformat, source, level, roi, &actual, &fromMatrix);
            if (HasFatalFailure()) {
                return;
            }
            const RectD translated(roi.x1 - kTranslateX, roi.y1 - kTranslateY, roi.x2 - kTranslateX, roi.y2 - kTranslateY);
            EXPECT_TRUE(nearlyEqual(translated, actual)) << caseName << ": pulled back to " << describe(actual) << ", expected " << describe(translated);
            EXPECT_TRUE(nearlyEqual(fromMatrix, actual)) << caseName << ": pulled back to " << describe(actual) << ", the matrix at the clips' ratios gives " << describe(fromMatrix);
            expectConcatenationKeepsPixels(grade, level, caseName);
        }
    }
}
