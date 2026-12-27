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

#include <string>
#include <utility>
#include <vector>

#include <gtest/gtest.h>

#include <ofxNatron.h>

#include "BaseTest.h"
#include "NativeGolden.h"
#include "NativeParity.h"
#include "SplineWarpTestCurves.h"

#include "Engine/AppInstance.h"
#include "Engine/Curve.h"
#include "Engine/EffectInstance.h"
#include "Engine/ImageLayerDesc.h"
#include "Engine/KnobChannelSet.h"
#include "Engine/KnobLayerSelect.h"
#include "Engine/KnobTypes.h"
#include "Engine/LayerRegistry.h"
#include "Engine/Node.h"
#include "Engine/NodeGroup.h"
#include "Engine/Nodes/Color/Clamp.h"
#include "Engine/Nodes/Color/ColorCorrect.h"
#include "Engine/Nodes/Color/ColorLookup.h"
#include "Engine/Nodes/Color/ColorMathNode.h"
#include "Engine/Nodes/Color/ColorMatrix.h"
#include "Engine/Nodes/Color/Colorspace.h"
#include "Engine/Nodes/Color/Grade.h"
#include "Engine/Nodes/Color/HSVTool.h"
#include "Engine/Nodes/Color/HueCorrect.h"
#include "Engine/Nodes/Color/Invert.h"
#include "Engine/Nodes/Color/Posterize.h"
#include "Engine/Nodes/Color/Premult.h"
#include "Engine/Nodes/Color/Saturation.h"
#include "Engine/Nodes/Color/Threshold.h"
#include "Engine/Nodes/Filter/Bloom.h"
#include "Engine/Nodes/Filter/Blur.h"
#include "Engine/Nodes/Filter/EdgeClamp.h"
#include "Engine/Nodes/Filter/EdgeDetail.h"
#include "Engine/Nodes/Filter/EdgeDetect.h"
#include "Engine/Nodes/Filter/EdgeDistort.h"
#include "Engine/Nodes/Filter/EdgePush.h"
#include "Engine/Nodes/Filter/EdgePushVector.h"
#include "Engine/Nodes/Filter/EdgeSmear.h"
#include "Engine/Nodes/Filter/ErodeDilate.h"
#include "Engine/Nodes/Filter/Glow.h"
#include "Engine/Nodes/Filter/Sharpen.h"
#include "Engine/Nodes/Generator/CheckerBoard.h"
#include "Engine/Nodes/Generator/Constant.h"
#include "Engine/Nodes/Generator/LensFlare.h"
#include "Engine/Nodes/Generator/Noise.h"
#include "Engine/Nodes/Generator/Radial.h"
#include "Engine/Nodes/Image/EdgeModeKnob.h"
#include "Engine/Nodes/Image/ExtentKnobs.h"
#include "Engine/Nodes/Image/Resampler.h"
#include "Engine/Nodes/Keyer/ColorDifferenceKeyer.h"
#include "Engine/Nodes/Keyer/Despill.h"
#include "Engine/Nodes/Keyer/HSVKeyer.h"
#include "Engine/Nodes/Keyer/Keyer.h"
#include "Engine/Nodes/Keyer/ScreenKeyer.h"
#include "Engine/Nodes/Keyer/ScreenPlate.h"
#include "Engine/Nodes/Merge/Dissolve.h"
#include "Engine/Nodes/Merge/Merge.h"
#include "Engine/Nodes/Time/FrameHold.h"
#include "Engine/Nodes/Time/FrameRange.h"
#include "Engine/Nodes/Time/Retime.h"
#include "Engine/Nodes/Time/TimeOffset.h"
#include "Engine/Nodes/Time/TimeRounding.h"
#include "Engine/Nodes/Time/TimeWarp.h"
#include "Engine/Nodes/Transform/Crop.h"
#include "Engine/Nodes/Transform/Position.h"
#include "Engine/Nodes/Transform/Reformat.h"
#include "Engine/Nodes/Transform/SplineWarp/SplineWarp.h"
#include "Engine/Nodes/Transform/Transform.h"
#include "Engine/Project.h"

NATRON_NAMESPACE_USING

namespace {

typedef std::function<bool(const GoldenGraph&)> Apply;

bool
num(const GoldenGraph& g,
    const std::string& name,
    const std::vector<double>& values)
{
    return setKnobValues(g.node, name, values);
}

bool
choice(const GoldenGraph& g,
       const std::string& name,
       const std::string& id)
{
    return setKnobValue(g.node, name, id);
}

// Sets the node's Channels knob to process R, G, B and A of the colour plane.
bool
processRgba(const GoldenGraph& g)
{
    KnobChannelSetPtr channels = std::dynamic_pointer_cast<KnobChannelSet>(g.node->getKnobByName(kNodeParamChannelSet));

    if (!channels) {
        return false;
    }
    channels->setChannels(0, std::vector<std::string> { "R", "G", "B", "A" });

    return true;
}

GoldenVariant
variant(const std::string& name,
        const Apply& apply = Apply())
{
    GoldenVariant v;

    v.name = name;
    v.apply = apply;

    return v;
}

GoldenVariant
maskVariant(const std::string& name,
            const Apply& apply)
{
    GoldenVariant v = variant(name, apply);

    v.mask = true;

    return v;
}

// The colour point-ops' shared tail: the given setting under "(Un)premult by" = A, and under a
// mask with mix.
void
addPremultAndMaskMix(std::vector<GoldenVariant>* variants,
                     const Apply& setting)
{
    variants->push_back(variant("premultA", [setting](const GoldenGraph& g) {
        return (!setting || setting(g)) && setGoldenChannelSelect(g.node, kUnPremultByKnobName, "rgba.A");
    }));
    variants->push_back(maskVariant("maskmix", [setting](const GoldenGraph& g) {
        return (!setting || setting(g)) && num(g, kOfxMixParamName, { 0.6 });
    }));
}

// A filter's mask-and-mix case, with the mask inverted so that the inversion is covered too.
GoldenVariant
filterMaskMix(const Apply& setting)
{
    return maskVariant("maskmix", [setting](const GoldenGraph& g) {
        return setting(g) && num(g, kOfxMixParamName, { 0.5 }) && num(g, kOfxMaskInvertParamName, { 1. });
    });
}

// The fill nodes write their edge mask to edge.mask by default. Their cases are recorded with no
// mask plane, so each starts at None; a case that wants the plane names the layer itself.
std::vector<GoldenVariant>
withoutEdgeMask(const std::vector<GoldenVariant>& variants)
{
    std::vector<GoldenVariant> wrapped = variants;

    for (GoldenVariant& v : wrapped) {
        const Apply apply = v.apply;
        v.apply = [apply](const GoldenGraph& g) {
            KnobLayerSelectPtr knob = std::dynamic_pointer_cast<KnobLayerSelect>(g.node->getEffectInstance()->getKnobByName(kEdgeFillParamEdgeMaskLayer));
            if (!knob) {
                ADD_FAILURE() << g.node->getPluginID() << " has no " << kEdgeFillParamEdgeMaskLayer << " knob";

                return false;
            }
            knob->setLayer(std::string());

            return !apply || apply(g);
        };
    }

    return wrapped;
}

GoldenNodeSpec
filterSpec(const std::string& name,
           const std::string& id,
           int major)
{
    GoldenNodeSpec spec;

    spec.name = name;
    spec.pluginID = id;
    spec.major = major;
    spec.maskInput = "Mask";

    return spec;
}

GoldenNodeSpec
plainSpec(const std::string& name,
          const std::string& id,
          int major)
{
    GoldenNodeSpec spec;

    spec.name = name;
    spec.pluginID = id;
    spec.major = major;

    return spec;
}

GoldenNodeSpec
generatorSpec(const std::string& name,
              const std::string& id,
              int major)
{
    GoldenNodeSpec spec = plainSpec(name, id, major);

    spec.generator = true;

    return spec;
}

bool
editColorLookupCurves(const GoldenGraph& g)
{
    return num(g, kColorLookupParamSource, { 0.2, 0.3, 0.4, 0.5 }) && num(g, kColorLookupParamTarget, { 0.6, 0.25, 0.8, 0.9 }) && pressGoldenButton(g.node, kColorLookupParamSetRGB) && pressGoldenButton(g.node, kColorLookupParamSetA) && num(g, kColorLookupParamSource, { 0.7, 0.7, 0.7, 0.7 }) && num(g, kColorLookupParamTarget, { 0.55, 0.55, 0.55, 0.55 }) && pressGoldenButton(g.node, kColorLookupParamSetMaster);
}

bool
centerTransform(const GoldenGraph& g)
{
    return num(g, kTransformNodeParamCenter, { 32., 24. });
}

bool
rotateAndScale(const GoldenGraph& g)
{
    return centerTransform(g) && num(g, kTransformNodeParamRotate, { 30. }) && num(g, kTransformNodeParamScale, { 0.5, 0.75 }) && choice(g, kResamplerParamFilterType, "cubic");
}

// The Keyer's range as the trapezoid a <= b <= c <= d: outer low, inner low, centre, inner high
// and outer high, the centre midway along the plateau.
std::vector<double>
keyerRange(double a,
           double b,
           double c,
           double d)
{
    const double centre = 0.5 * (b + c);

    return { b - a, centre - b, centre, c - centre, d - c };
}

bool
keyerGreen(const GoldenGraph& g)
{
    return choice(g, kKeyerParamKeySource, "green") && num(g, kKeyerParamRange, keyerRange(0.1, 0.3, 0.7, 1.2));
}

GoldenNodeSpec
mergeSpec(const std::string& name,
          const std::string& id,
          bool secondA)
{
    GoldenNodeSpec spec = plainSpec(name, id, PLUGIN_MAJOR_NATRON_NATIVE_MERGE);

    spec.maskInput = "Mask";
    spec.extraInputs.push_back("A");
    if (secondA) {
        spec.extraInputs.push_back("A2");
    }

    return spec;
}

Apply
mergeOperation(const std::string& operation)
{
    return [operation](const GoldenGraph& g) { return choice(g, kNativeMergeParamOperation, operation); };
}

// Layers set to All, so that the non-colour case, which turns on the sources' spec layer, merges
// spec rather than passing it through from B.
bool
mergeAllLayers(const GoldenGraph& g)
{
    KnobChannelSetPtr layers = g.node->getEffectInstance()->getKnobByNameAndType<KnobChannelSet>(kNativeMergeParamLayers);

    if (!layers) {
        ADD_FAILURE() << "Merge has no " kNativeMergeParamLayers " knob";

        return false;
    }
    std::vector<ChannelSetRow> rows(1);
    rows[0].mode = ChannelSetRow::eModeAll;
    layers->setRows(rows);

    return true;
}

// The cases every Merge registration shares, each merging every layer: B and the A inputs sit at
// different origins, so each A reaches outside the render window and the bounding box modes
// differ.
void
addMergeCases(std::vector<GoldenVariant>* variants,
              const std::string& operation)
{
    const auto allLayers = [](const Apply& apply) {
        return Apply([apply](const GoldenGraph& g) { return mergeAllLayers(g) && apply(g); });
    };
    const Apply op = mergeOperation(operation);

    variants->push_back(variant("default", allLayers(op)));
    variants->push_back(variant("bboxa", allLayers([operation](const GoldenGraph& g) { return choice(g, kNativeMergeParamOperation, operation) && choice(g, kNativeMergeParamSetBBox, kNativeMergeBBoxA); })));
    variants->push_back(variant("bboxintersection", allLayers([operation](const GoldenGraph& g) { return choice(g, kNativeMergeParamOperation, operation) && choice(g, kNativeMergeParamSetBBox, kNativeMergeBBoxIntersection); })));
    variants->push_back(variant("noalpha", allLayers([operation](const GoldenGraph& g) {
                                    return choice(g, kNativeMergeParamOperation, operation) && setGoldenChannelSelect(g.node, kNativeMergeParamAAlpha, std::string()) && setGoldenChannelSelect(g.node, kNativeMergeParamBAlpha, std::string());
                                })));
    variants->push_back(maskVariant("maskmix", allLayers([operation](const GoldenGraph& g) {
                                        return choice(g, kNativeMergeParamOperation, operation) && num(g, kOfxMixParamName, { 0.5 }) && num(g, kOfxMaskInvertParamName, { 1. });
                                    })));
    variants->push_back(maskVariant("maskplain", allLayers(op)));
}

// SplineWarp curves live in the 64x48 frame, keyed at the time checkGolden renders.
SplineWarpContextPtr
splineWarpContext(const GoldenGraph& g)
{
    SplineWarpContextPtr ctx = SplineWarpTestCurves::contextOf(g.node);

    if (!ctx) {
        ADD_FAILURE() << "SplineWarp has no SplineWarp curve context";
    }

    return ctx;
}

// A scaled, shifted link and a shifted one bent by two correspondences.
bool
splineWarpTwoLinks(const GoldenGraph& g)
{
    SplineWarpContextPtr ctx = splineWarpContext(g);
    if (!ctx || !SplineWarpTestCurves::linkQuad(ctx, 10., 8., 12., 2., -1.5, 1.3)) {
        return false;
    }
    SplineWarpLinkPtr bent = SplineWarpTestCurves::linkQuad(ctx, 38., 24., 10., -2.5, 2.);
    if (!bent) {
        return false;
    }
    ctx->addCorrespondence(bent, 0.5, 1.);
    ctx->addCorrespondence(bent, 2.5, 2.25);

    return true;
}

// A one-point curve moved against a still quadrilateral, which keeps the warp from being a plain
// translation.
bool
splineWarpSinglePoint(const GoldenGraph& g)
{
    SplineWarpContextPtr ctx = splineWarpContext(g);
    if (!ctx) {
        return false;
    }
    BezierPtr from = SplineWarpTestCurves::makeCurve(ctx, { { 20., 16. } }, false);
    BezierPtr to = SplineWarpTestCurves::makeCurve(ctx, { { 24., 19. } }, false);

    return from && to && ctx->linkWithAlignment(from, to, 0., false) && SplineWarpTestCurves::linkQuad(ctx, 40., 28., 10., 0., 0.);
}

bool
splineWarpOpenCurve(const GoldenGraph& g)
{
    SplineWarpContextPtr ctx = splineWarpContext(g);
    if (!ctx) {
        return false;
    }
    BezierPtr from = SplineWarpTestCurves::makeCurve(ctx, { { 8., 30. }, { 30., 38. }, { 56., 28. } }, false);
    BezierPtr to = SplineWarpTestCurves::makeCurve(ctx, { { 8., 27. }, { 30., 41. }, { 56., 25. } }, false);

    return from && to && ctx->linkWithAlignment(from, to, 0., false);
}

bool
splineWarpFeatheredBoundary(const GoldenGraph& g)
{
    SplineWarpContextPtr ctx = splineWarpContext(g);
    if (!ctx) {
        return false;
    }
    BezierPtr boundary = SplineWarpTestCurves::makeRectangle(ctx, 14., 10., 50., 38.);
    if (!boundary) {
        return false;
    }
    boundary->setFeatherDistance(6., SplineWarpTestCurves::kTime);
    ctx->setBoundary(boundary, true);

    return bool(SplineWarpTestCurves::linkQuad(ctx, 26., 19., 8., 2.5, 1.5));
}

// Puts a rotating, scaling Transform between the source and the SplineWarp, which concatenates it
// into its own resample.
bool
splineWarpAfterTransform(const GoldenGraph& g)
{
    NodePtr transform = createNodeAtMajor(g.node->getApp(), PLUGINID_NATRON_TRANSFORM, PLUGIN_MAJOR_NATRON_TRANSFORM);
    if (!transform) {
        return false;
    }
    if (!NodeCollection::connectNodes(0, g.source, transform) || !g.node->replaceInput(transform, kSplineWarpInputSource)) {
        ADD_FAILURE() << "cannot put a Transform before the SplineWarp";

        return false;
    }
    if (!setKnobValues(transform, kTransformNodeParamCenter, { 32., 24. }) || !setKnobValues(transform, kTransformNodeParamRotate, { 30. }) || !setKnobValues(transform, kTransformNodeParamScale, { 0.5, 0.5 })) {
        return false;
    }
    SplineWarpContextPtr ctx = splineWarpContext(g);

    return ctx && SplineWarpTestCurves::linkQuad(ctx, 26., 18., 10., 2.5, 1.5);
}

// Puts on the EdgePushVector's Matte, read by its alpha, a hard-edged white ellipse over transparent
// black: inscribed in the box of the given size from bottomLeft, or with no size in the project
// format, a wider curve.
bool
edgePushVectorEllipseMatte(const GoldenGraph& g,
                           const std::vector<double>& bottomLeft,
                           const std::vector<double>& size)
{
    NodePtr radial = createNodeAtMajor(g.node->getApp(), PLUGINID_NATRON_RADIAL, PLUGIN_MAJOR_NATRON_RADIAL);
    if (!radial) {
        return false;
    }
    if (!g.node->replaceInput(radial, kEdgePushVectorInputMatte)) {
        ADD_FAILURE() << "cannot connect a Radial to the EdgePushVector's Matte";

        return false;
    }
    const bool extent = size.empty() ? setKnobValue(radial, kNativeGeneratorParamExtent, std::string(kNativeGeneratorExtentProject))
                                     : (setKnobValue(radial, kNativeGeneratorParamExtent, std::string(kNativeGeneratorExtentSize)) && setKnobValues(radial, kNativeGeneratorParamBottomLeft, bottomLeft) && setKnobValues(radial, kNativeGeneratorParamSize, size));

    return extent && setKnobValues(radial, kRadialParamColor0, { 0., 0., 0., 0. }) && setKnobValues(radial, kRadialParamColor1, { 1., 1., 1., 1. }) && setKnobValues(radial, kRadialParamSoftness, { 0. }) && choice(g, kEdgeFillParamMatte, kEdgeFillMatteAlpha);
}

// Puts an EdgePush between the plate and the EdgeDetail's Source, its Matte a hard-edged disc over
// transparent black read by alpha, and the plate on the Original. With edgeMask the EdgePush writes
// its edge mask to the layer the EdgeDetail reads by default. With premultiplied the plate is
// premultiplied first and the EdgePush reads and writes premultiplied colour: the plate's straight
// colour reaches far past its small alphas, which unpremultiplying would blow up.
bool
edgeDetailAfterEdgePush(const GoldenGraph& g,
                        bool edgeMask,
                        bool premultiplied = false)
{
    const AppInstancePtr app = g.node->getApp();
    NodePtr push = createNodeAtMajor(app, PLUGINID_NATRON_EDGEPUSH, PLUGIN_MAJOR_NATRON_EDGEPUSH);
    NodePtr disc = createNodeAtMajor(app, PLUGINID_NATRON_RADIAL, PLUGIN_MAJOR_NATRON_RADIAL);
    if (!push || !disc) {
        return false;
    }
    NodePtr plate = g.source;
    if (premultiplied) {
        plate = createNodeAtMajor(app, PLUGINID_NATRON_PREMULT, PLUGIN_MAJOR_NATRON_PREMULT);
        if (!plate || !NodeCollection::connectNodes(0, g.source, plate)) {
            ADD_FAILURE() << "cannot premultiply the EdgeDetail's plate";

            return false;
        }
        if (!setKnobValues(push, kEdgeFillParamSourcePremultiplied, { 1. }) || !setKnobValues(push, kEdgeFillParamPremultiplyOutput, { 1. })) {
            return false;
        }
    }
    if (!NodeCollection::connectNodes(0, plate, push) || !push->replaceInput(disc, kEdgePushInputMatte) || !g.node->replaceInput(push, kEdgeDetailInputSource) || !g.node->replaceInput(plate, kEdgeDetailInputOriginal)) {
        ADD_FAILURE() << "cannot wire an EdgePush into the EdgeDetail";

        return false;
    }
    if (!setKnobValue(disc, kNativeGeneratorParamExtent, std::string(kNativeGeneratorExtentSize)) || !setKnobValues(disc, kNativeGeneratorParamBottomLeft, { 12., 6. }) || !setKnobValues(disc, kNativeGeneratorParamSize, { 40., 36. }) || !setKnobValues(disc, kRadialParamColor0, { 0., 0., 0., 0. }) || !setKnobValues(disc, kRadialParamColor1, { 1., 1., 1., 1. }) || !setKnobValues(disc, kRadialParamSoftness, { 0. })) {
        return false;
    }
    if (!setKnobValue(push, kEdgeFillParamMatte, std::string(kEdgeFillMatteAlpha)) || !setKnobValues(push, kEdgeFillParamErode, { 2. })) {
        return false;
    }
    KnobLayerSelectPtr knob = std::dynamic_pointer_cast<KnobLayerSelect>(push->getEffectInstance()->getKnobByName(kEdgeFillParamEdgeMaskLayer));
    if (!knob) {
        return false;
    }
    if (!edgeMask) {
        knob->setLayer(std::string());

        return true;
    }
    std::string error;
    ProjectPtr project = app->getProject();
    const ImageLayerDesc desc("edge", std::vector<std::string>(1, "mask"));
    const LayerRegistry::AddResultEnum added = project->addLayer(desc, LayerRegistryEntry::eOriginUser, &error);
    if (added != LayerRegistry::eAddResultAdded && added != LayerRegistry::eAddResultUnchanged) {
        return false;
    }
    knob->setLayer("edge");

    return true;
}

} // namespace

class NativeGoldenTest
    : public BaseTest {
protected:
    void run(const GoldenNodeSpec& spec,
             const std::vector<GoldenVariant>& variants)
    {
        runGoldenCases(getApp(), spec, variants);
    }
};

TEST_F(NativeGoldenTest, Invert)
{
    std::vector<GoldenVariant> v;
    v.push_back(variant("default"));
    addPremultAndMaskMix(&v, Apply());
    run(filterSpec("Invert", PLUGINID_NATRON_INVERT, PLUGIN_MAJOR_NATRON_INVERT), v);
}

TEST_F(NativeGoldenTest, Clamp)
{
    const Apply range = [](const GoldenGraph& g) { return num(g, kClampParamMinimum, { 0.2 }) && num(g, kClampParamMaximum, { 0.8 }); };
    std::vector<GoldenVariant> v;
    v.push_back(variant("default"));
    v.push_back(variant("range", range));
    v.push_back(variant("clampto", [](const GoldenGraph& g) {
        return num(g, kClampParamMinimum, { 0.3 }) && num(g, kClampParamMaximum, { 0.6 }) && num(g, kClampParamMinClampTo, { -1., 2., -3., 0.25 }) && num(g, kClampParamMinClampToEnable, { 1. }) && num(g, kClampParamMaxClampTo, { 5., -5., 0.5, 0.75 }) && num(g, kClampParamMaxClampToEnable, { 1. });
    }));
    addPremultAndMaskMix(&v, range);
    run(filterSpec("Clamp", PLUGINID_NATRON_CLAMP, PLUGIN_MAJOR_NATRON_CLAMP), v);
}

TEST_F(NativeGoldenTest, Saturation)
{
    const Apply boost = [](const GoldenGraph& g) { return num(g, kSaturationParamSaturation, { 1.8 }); };
    std::vector<GoldenVariant> v;
    v.push_back(variant("default"));
    v.push_back(variant("boost", [](const GoldenGraph& g) { return num(g, kSaturationParamSaturation, { 2.5 }); }));
    v.push_back(variant("rec2020", [](const GoldenGraph& g) {
        return num(g, kSaturationParamSaturation, { 0.4 }) && num(g, kSaturationParamClampBlack, { 1. }) && choice(g, "luminanceMath", "rec2020");
    }));
    addPremultAndMaskMix(&v, boost);
    run(filterSpec("Saturation", PLUGINID_NATRON_SATURATION, PLUGIN_MAJOR_NATRON_SATURATION), v);
}

// Premult and Unpremult: the default divisor (alpha), another channel as the divisor, alpha
// processed too, no divisor at all, and a mask with mix.
void
addPremultVariants(std::vector<GoldenVariant>* v)
{
    v->push_back(variant("default"));
    v->push_back(variant("byG", [](const GoldenGraph& g) { return setGoldenChannelSelect(g.node, kUnPremultByKnobName, "rgba.G"); }));
    v->push_back(variant("processA", processRgba));
    v->push_back(variant("none", [](const GoldenGraph& g) { return setGoldenChannelSelect(g.node, kUnPremultByKnobName, std::string()); }));
    v->push_back(maskVariant("maskmix", [](const GoldenGraph& g) { return num(g, kOfxMixParamName, { 0.6 }); }));
}

TEST_F(NativeGoldenTest, Premult)
{
    std::vector<GoldenVariant> v;
    addPremultVariants(&v);
    run(filterSpec("Premult", PLUGINID_NATRON_PREMULT, PLUGIN_MAJOR_NATRON_PREMULT), v);
}

TEST_F(NativeGoldenTest, Unpremult)
{
    std::vector<GoldenVariant> v;
    addPremultVariants(&v);
    run(filterSpec("Unpremult", PLUGINID_NATRON_UNPREMULT, PLUGIN_MAJOR_NATRON_PREMULT), v);
}

TEST_F(NativeGoldenTest, ColorMatrix)
{
    const Apply hdr = [](const GoldenGraph& g) {
        return num(g, kColorMatrixParamMatrixSize, { (double)ColorMatrixOp::eMatrixSize4x4 }) && num(g, kColorMatrixParamMatrix, { 1.75, -0.4, 0.25, 0.5, 0.3, 2.5, -0.8, 0., -1.2, 0.1, 3., -0.25, 0.2, 0.3, 0.1, 0.6 });
    };
    std::vector<GoldenVariant> v;
    v.push_back(variant("default"));
    v.push_back(variant("hdr", hdr));
    v.push_back(variant("clamps", [hdr](const GoldenGraph& g) { return hdr(g) && num(g, kColorMatrixParamClampBlack, { 1. }) && num(g, kColorMatrixParamClampWhite, { 1. }); }));
    addPremultAndMaskMix(&v, hdr);
    run(filterSpec("ColorMatrix", PLUGINID_NATRON_COLORMATRIX, PLUGIN_MAJOR_NATRON_COLORMATRIX), v);
}

TEST_F(NativeGoldenTest, Threshold)
{
    const Apply ramp = [](const GoldenGraph& g) { return num(g, kThresholdParamLevel, { 0.5, 0.25, 1.2, 0.5 }) && num(g, kThresholdParamSoftness, { 0.25, 0.5, 0.4, 0.1 }); };
    std::vector<GoldenVariant> v;
    v.push_back(variant("default"));
    v.push_back(variant("hard", [](const GoldenGraph& g) { return num(g, kThresholdParamLevel, { 0.5, 1., -0.1, 0.5 }); }));
    v.push_back(variant("ramp", ramp));
    addPremultAndMaskMix(&v, ramp);
    run(filterSpec("Threshold", PLUGINID_NATRON_THRESHOLD, PLUGIN_MAJOR_NATRON_THRESHOLD), v);
}

TEST_F(NativeGoldenTest, Posterize)
{
    const Apply bands = [](const GoldenGraph& g) { return num(g, kPosterizeParamLevels, { 5. }); };
    const auto dithered = [](const std::string& id) {
        return [id](const GoldenGraph& g) { return num(g, kPosterizeParamLevels, { 4. }) && choice(g, kPosterizeParamDither, id); };
    };
    std::vector<GoldenVariant> v;
    v.push_back(variant("default"));
    v.push_back(variant("bands", bands));
    v.push_back(variant("range", [](const GoldenGraph& g) { return num(g, kPosterizeParamLevels, { 3.5 }) && num(g, kPosterizeParamRangeMin, { -0.25 }) && num(g, kPosterizeParamRangeMax, { 2. }); }));
    v.push_back(variant("bayer2x2", dithered("bayer2x2")));
    v.push_back(variant("bayer4x4", dithered("bayer4x4")));
    v.push_back(variant("bayer8x8", dithered("bayer8x8")));
    v.push_back(variant("vac14x14", dithered("vac14x14")));
    v.push_back(variant("vac25x25", dithered("vac25x25")));
    v.push_back(variant("random", dithered("random")));
    v.push_back(variant("randomStatic", [dithered](const GoldenGraph& g) { return dithered("random")(g) && num(g, kPosterizeParamSeed, { 77. }) && num(g, kPosterizeParamStaticSeed, { 1. }); }));
    v.push_back(variant("alpha", [bands](const GoldenGraph& g) { return bands(g) && processRgba(g); }));
    addPremultAndMaskMix(&v, bands);
    run(filterSpec("Posterize", PLUGINID_NATRON_POSTERIZE, PLUGIN_MAJOR_NATRON_POSTERIZE), v);
}

TEST_F(NativeGoldenTest, Colorspace)
{
    const auto models = [](int in, int out) {
        return [in, out](const GoldenGraph& g) { return num(g, kColorspaceParamIn, { (double)in }) && num(g, kColorspaceParamOut, { (double)out }); };
    };
    const Apply toLab = models(ColorMath::eColorspaceModelRGB, ColorMath::eColorspaceModelLab);
    std::vector<GoldenVariant> v;
    v.push_back(variant("default"));
    v.push_back(variant("toHsv", models(ColorMath::eColorspaceModelRGB, ColorMath::eColorspaceModelHSV)));
    v.push_back(variant("toHsi", models(ColorMath::eColorspaceModelRGB, ColorMath::eColorspaceModelHSI)));
    v.push_back(variant("toLab", toLab));
    v.push_back(variant("toXyY", models(ColorMath::eColorspaceModelRGB, ColorMath::eColorspaceModelXyY)));
    v.push_back(variant("toYCbCr709", models(ColorMath::eColorspaceModelRGB, ColorMath::eColorspaceModelYCbCr709)));
    v.push_back(variant("hslToRgb", models(ColorMath::eColorspaceModelHSL, ColorMath::eColorspaceModelRGB)));
    v.push_back(variant("labToYuv601", models(ColorMath::eColorspaceModelLab, ColorMath::eColorspaceModelYUV601)));
    addPremultAndMaskMix(&v, toLab);
    run(filterSpec("Colorspace", PLUGINID_NATRON_COLORSPACE, PLUGIN_MAJOR_NATRON_COLORSPACE), v);
}

TEST_F(NativeGoldenTest, HSVTool)
{
    const Apply greens = [](const GoldenGraph& g) {
        return num(g, kHSVToolParamHueRange, { 60., 180. }) && num(g, kHSVToolParamHueRangeRolloff, { 30. }) && num(g, kHSVToolParamHueRotation, { 40. }) && num(g, kHSVToolParamSaturationAdjustment, { 0.2 }) && num(g, kHSVToolParamBrightnessAdjustment, { -0.1 });
    };
    std::vector<GoldenVariant> v;
    v.push_back(variant("default"));
    v.push_back(variant("greens", greens));
    v.push_back(variant("acrossRed", [](const GoldenGraph& g) {
        return num(g, kHSVToolParamHueRange, { 300., 60. }) && num(g, kHSVToolParamHueRotationGain, { 0.5 }) && num(g, kHSVToolParamSaturationRange, { 0.2, 0.9 }) && num(g, kHSVToolParamSaturationAdjustmentGain, { 1.5 }) && num(g, kHSVToolParamOutputAlpha, { (double)HSVToolOp::eOutputAlphaAll });
    }));
    v.push_back(variant("clamps", [greens](const GoldenGraph& g) { return greens(g) && num(g, kHSVToolParamClampBlack, { 1. }) && num(g, kHSVToolParamClampWhite, { 1. }); }));
    addPremultAndMaskMix(&v, greens);
    run(filterSpec("HSVTool", PLUGINID_NATRON_HSVTOOL, PLUGIN_MAJOR_NATRON_HSVTOOL), v);
}

// Sets point `nth` of one HueCorrect curve to value.
static bool
hueCurvePoint(const GoldenGraph& g,
              int curve,
              int nth,
              double value)
{
    KnobParametricPtr knob = std::dynamic_pointer_cast<KnobParametric>(g.node->getKnobByName(kHueCorrectParamHue));
    double key = 0.;
    double old = 0.;

    return knob && (knob->getNthControlPoint(curve, nth, &key, &old) == eStatusOK) && (knob->setNthControlPoint(eValueChangedReasonUserEdited, curve, nth, key, value) == eStatusOK);
}

TEST_F(NativeGoldenTest, HueCorrect)
{
    // Desaturate and darken greens, warm the reds.
    const Apply greens = [](const GoldenGraph& g) {
        return hueCurvePoint(g, HueCorrectOp::eCurveSat, 2, 0.3) && hueCurvePoint(g, HueCorrectOp::eCurveLum, 2, 0.7) && hueCurvePoint(g, HueCorrectOp::eCurveRed, 1, 1.4);
    };
    std::vector<GoldenVariant> v;
    v.push_back(variant("default"));
    v.push_back(variant("greens", greens));
    v.push_back(variant("hueShiftSuppress", [](const GoldenGraph& g) {
        return hueCurvePoint(g, HueCorrectOp::eCurveHue, 3, 1.4) && hueCurvePoint(g, HueCorrectOp::eCurveGSup, 2, 0.4) && hueCurvePoint(g, HueCorrectOp::eCurveSatThrsh, 2, 0.3);
    }));
    v.push_back(variant("mixLuminance", [greens](const GoldenGraph& g) { return greens(g) && num(g, kHueCorrectParamMixLuminance, { 0.7 }); }));
    v.push_back(variant("clamps", [greens](const GoldenGraph& g) { return greens(g) && num(g, kHueCorrectParamClampBlack, { 1. }) && num(g, kHueCorrectParamClampWhite, { 1. }); }));
    addPremultAndMaskMix(&v, greens);
    run(filterSpec("HueCorrect", PLUGINID_NATRON_HUECORRECT, PLUGIN_MAJOR_NATRON_HUECORRECT), v);
}

TEST_F(NativeGoldenTest, HSVKeyer)
{
    // The model is set before the ranges: changing it recentres them on the source colour.
    std::vector<GoldenVariant> v;
    v.push_back(variant("default"));
    v.push_back(variant("acrossRed", [](const GoldenGraph& g) {
        return choice(g, kHSVKeyerParamColorModel, "hsv") && num(g, kHSVKeyerParamHueRange, { 0.1, 0.05, 0., 0.05, 0.1 }) && num(g, kHSVKeyerParamSaturationRange, { 0.3, 0.35, 0.65, 0.35, 0. }) && num(g, kHSVKeyerParamLumaRange, { 0.05, 0.45, 1., 0.5, 1. });
    }));
    v.push_back(variant("hsl", [](const GoldenGraph& g) {
        return choice(g, kHSVKeyerParamColorModel, "hsl") && num(g, kHSVKeyerParamHueRange, { 0.08, 0.06, 0.34, 0.06, 0.1 }) && num(g, kHSVKeyerParamLumaRange, { 0.2, 0.2, 0.5, 0.2, 0.2 });
    }));
    v.push_back(variant("oklch", [](const GoldenGraph& g) {
        return choice(g, kHSVKeyerParamColorModel, "oklch") && num(g, kHSVKeyerParamHueRange, { 0.06, 0.04, 0.4, 0.04, 0.06 }) && num(g, kHSVKeyerParamSaturationRange, { 0.04, 0.17, 0.23, 0.17, 0.1 }) && num(g, kHSVKeyerParamLumaRange, { 0.2, 0.25, 0.65, 0.25, 0.3 });
    }));
    v.push_back(variant("smooth", [](const GoldenGraph& g) {
        return num(g, kHSVKeyerParamHueSmooth, { 1. }) && num(g, kHSVKeyerParamSaturationSmooth, { 1. }) && num(g, kHSVKeyerParamLumaSmooth, { 1. });
    }));
    v.push_back(variant("premultipliedHueOnly", [](const GoldenGraph& g) {
        return num(g, kHSVKeyerParamUseSaturation, { 0. }) && num(g, kHSVKeyerParamUseLuma, { 0. }) && choice(g, kHSVKeyerParamOutputMode, "premultiplied");
    }));
    v.push_back(variant("matteInvert", [](const GoldenGraph& g) {
        return num(g, kHSVKeyerParamInvert, { 1. }) && choice(g, kHSVKeyerParamOutputMode, "matte");
    }));
    v.push_back(filterMaskMix([](const GoldenGraph& g) { return num(g, kHSVKeyerParamHueRange, { 0.15, 0.1, 0.35, 0.1, 0.15 }); }));
    run(filterSpec("HSVKeyer", PLUGINID_NATRON_HSVKEYER, PLUGIN_MAJOR_NATRON_HSVKEYER), v);
}

TEST_F(NativeGoldenTest, Despill)
{
    const Apply blue = [](const GoldenGraph& g) { return num(g, kDespillParamScreenColor, { 0., 0., 1. }); };
    std::vector<GoldenVariant> v;
    v.push_back(variant("default"));
    v.push_back(variant("blue", blue));
    v.push_back(variant("custom", [](const GoldenGraph& g) {
        return num(g, kDespillParamScreenColor, { 0.07, 0.65, 0.16 }) && choice(g, kDespillParamLimit, "custom") && num(g, kDespillParamLimitWeights, { 0.7, 0.3 });
    }));
    v.push_back(variant("maxLimit", [](const GoldenGraph& g) { return choice(g, kDespillParamLimit, "max") && num(g, kDespillParamStrength, { 0.6 }); }));
    v.push_back(variant("minLimitExpand", [](const GoldenGraph& g) { return choice(g, kDespillParamLimit, "min") && num(g, kDespillParamExpand, { 0.4 }); }));
    v.push_back(variant("replace", [](const GoldenGraph& g) { return num(g, kDespillParamReplaceColor, { 0.8, 0.5, 0.3 }) && num(g, kDespillParamLumaRestore, { 1. }); }));
    v.push_back(variant("spillMap", [](const GoldenGraph& g) { return choice(g, kDespillParamSpillMap, "alpha"); }));
    addPremultAndMaskMix(&v, blue);
    run(filterSpec("Despill", PLUGINID_NATRON_DESPILL, PLUGIN_MAJOR_NATRON_DESPILL), v);
}

TEST_F(NativeGoldenTest, ColorCorrect)
{
    const Apply master = [](const GoldenGraph& g) {
        const std::string group = kColorCorrectGroupMaster;
        return num(g, group + kColorCorrectParamSaturation, { 1.4, 0.7, 1.1, 1. }) && num(g, group + kColorCorrectParamContrast, { 1.3, 0.8, 1.15, 1.2 }) && num(g, group + kColorCorrectParamGamma, { 0.8, 1.25, 0.6, 0.9 }) && num(g, group + kColorCorrectParamGain, { 1.2, 0.9, 1.5, 0.8 }) && num(g, group + kColorCorrectParamOffset, { 0.05, -0.03, 0.1, 0.02 });
    };
    std::vector<GoldenVariant> v;
    v.push_back(variant("default"));
    v.push_back(variant("master", master));
    v.push_back(variant("ranges", [](const GoldenGraph& g) {
        return num(g, std::string(kColorCorrectGroupShadows) + kColorCorrectParamGain, { 1.5 }) && num(g, std::string(kColorCorrectGroupMidtones) + kColorCorrectParamGamma, { 0.7 }) && num(g, std::string(kColorCorrectGroupHighlights) + kColorCorrectParamContrast, { 1.3 }) && num(g, kColorCorrectParamClampWhite, { 1. });
    }));
    addPremultAndMaskMix(&v, master);
    run(filterSpec("ColorCorrect", PLUGINID_NATRON_COLORCORRECT, PLUGIN_MAJOR_NATRON_COLORCORRECT), v);
}

TEST_F(NativeGoldenTest, ColorLookup)
{
    std::vector<GoldenVariant> v;
    v.push_back(variant("default"));
    v.push_back(variant("curves", editColorLookupCurves));
    v.push_back(variant("filmlike", [](const GoldenGraph& g) { return editColorLookupCurves(g) && choice(g, kColorLookupParamMasterCurveMode, "filmlike"); }));
    addPremultAndMaskMix(&v, editColorLookupCurves);
    run(filterSpec("ColorLookup", PLUGINID_NATRON_COLORLOOKUP, PLUGIN_MAJOR_NATRON_COLORLOOKUP), v);
}

TEST_F(NativeGoldenTest, Add)
{
    const Apply perChannel = [](const GoldenGraph& g) { return num(g, kColorMathParamValue, { 0.2, -0.1, 0.3, 0.05 }); };
    std::vector<GoldenVariant> v;
    v.push_back(variant("default"));
    v.push_back(variant("perchannel", perChannel));
    v.push_back(variant("uniform", [](const GoldenGraph& g) { return num(g, kColorMathParamValue, { -0.15 }); }));
    addPremultAndMaskMix(&v, perChannel);
    run(filterSpec("Add", PLUGINID_NATRON_ADD, PLUGIN_MAJOR_NATRON_COLORMATH), v);
}

TEST_F(NativeGoldenTest, Multiply)
{
    const Apply perChannel = [](const GoldenGraph& g) { return num(g, kColorMathParamValue, { 1.5, 0.5, 2., 0.8 }); };
    std::vector<GoldenVariant> v;
    v.push_back(variant("default"));
    v.push_back(variant("perchannel", perChannel));
    v.push_back(variant("negative", [](const GoldenGraph& g) { return num(g, kColorMathParamValue, { -0.75 }); }));
    addPremultAndMaskMix(&v, perChannel);
    run(filterSpec("Multiply", PLUGINID_NATRON_MULTIPLY, PLUGIN_MAJOR_NATRON_COLORMATH), v);
}

TEST_F(NativeGoldenTest, Gamma)
{
    const Apply perChannel = [](const GoldenGraph& g) { return num(g, kColorMathParamValue, { 0.8, 1.25, 2.2, 1. }); };
    std::vector<GoldenVariant> v;
    v.push_back(variant("default"));
    v.push_back(variant("perchannel", perChannel));
    v.push_back(variant("invert", [perChannel](const GoldenGraph& g) { return perChannel(g) && num(g, kColorMathParamInvert, { 1. }); }));
    addPremultAndMaskMix(&v, perChannel);
    run(filterSpec("Gamma", PLUGINID_NATRON_GAMMA, PLUGIN_MAJOR_NATRON_COLORMATH), v);
}

TEST_F(NativeGoldenTest, Grade)
{
    const Apply multiplyOffset = [](const GoldenGraph& g) {
        return num(g, kGradeParamMultiply, { 1.5, 0.75, 2., 1.25 }) && num(g, kGradeParamOffset, { 0.1, -0.05, 0.2, 0. }) && num(g, kGradeParamBlackPoint, { 0.05 }) && num(g, kGradeParamGain, { 1.1 }) && num(g, kGradeParamGamma, { 0.8 }) && num(g, kGradeParamClampBlack, { 1. });
    };
    std::vector<GoldenVariant> v;
    v.push_back(variant("default"));
    v.push_back(variant("multiplyoffset", multiplyOffset));
    v.push_back(variant("reverse", [](const GoldenGraph& g) {
        return num(g, kGradeParamReverse, { 1. }) && num(g, kGradeParamMultiply, { 1.5 }) && num(g, kGradeParamLift, { 0.1 }) && num(g, kGradeParamGamma, { 0.8 }) && num(g, kGradeParamClampBlack, { 0. });
    }));
    addPremultAndMaskMix(&v, multiplyOffset);
    run(filterSpec("Grade", PLUGINID_NATRON_GRADE, PLUGIN_MAJOR_NATRON_GRADE), v);
}

TEST_F(NativeGoldenTest, Constant)
{
    std::vector<GoldenVariant> v;
    v.push_back(variant("default"));
    v.push_back(variant("color", [](const GoldenGraph& g) { return num(g, kConstantParamColor, { 0.25, -0.5, 1.75, 0.6 }); }));
    v.push_back(variant("extent", [](const GoldenGraph& g) {
        return choice(g, kNativeGeneratorParamExtent, kNativeGeneratorExtentSize) && num(g, kNativeGeneratorParamBottomLeft, { 11., 7. }) && num(g, kNativeGeneratorParamSize, { 37., 23. }) && num(g, kConstantParamColor, { 0.1, 0.2, 0.3, 0.4 });
    }));
    run(generatorSpec("Constant", PLUGINID_NATRON_CONSTANT, PLUGIN_MAJOR_NATRON_CONSTANT), v);
}

TEST_F(NativeGoldenTest, CheckerBoard)
{
    std::vector<GoldenVariant> v;
    v.push_back(variant("default"));
    v.push_back(variant("lines", [](const GoldenGraph& g) {
        return num(g, kCheckerBoardParamBoxSize, { 10., 7. }) && num(g, kCheckerBoardParamLineWidth, { 2. }) && num(g, kCheckerBoardParamCenterLineWidth, { 3. }) && num(g, kCheckerBoardParamLineColor, { 0.25, 0.5, 0.75, 1. });
    }));
    v.push_back(variant("boxes", [](const GoldenGraph& g) { return num(g, kCheckerBoardParamBoxSize, { 12., 9. }) && num(g, kCheckerBoardParamLineWidth, { 2. }); }));
    run(generatorSpec("CheckerBoard", PLUGINID_NATRON_CHECKERBOARD, PLUGIN_MAJOR_NATRON_CHECKERBOARD), v);
}

// A fast trace for the golden crops: few wavelengths and divisions, and the smallest ghost image.
bool
quickLensFlare(const GoldenGraph& g)
{
    return num(g, kLensFlareParamWavelengths, { 3. }) && num(g, kLensFlareParamMinDivisions, { 4. }) && num(g, kLensFlareParamMaxDivisions, { 8. }) && num(g, kLensFlareParamGhostResolution, { 0. });
}

bool
quickStarburst(const GoldenGraph& g, double blades)
{
    return quickLensFlare(g) && num(g, kLensFlareParamStarburstResolution, { 0. }) && num(g, kLensFlareParamStarburstSamples, { 3. }) && num(g, std::string(kLensFlareStarburstAperturePrefix) + "Blades", { blades });
}

bool
offAxisLight(const GoldenGraph& g)
{
    return num(g, std::string(kLensFlareParamLightPrefix) + "1" + kLensFlareLightPositionSuffix, { 50., 10. });
}

// Every LensFlare case renders all of the node's layers, each a render of its own, so the cases
// are spread over suites that ctest runs side by side. The case names start with Golden, which is
// what the golden recording run selects them by outside NativeGoldenTest.
class NativeLensFlareGoldenTest
    : public NativeGoldenTest {
protected:
    void runLensFlare(const std::vector<GoldenVariant>& variants)
    {
        GoldenNodeSpec spec = generatorSpec("LensFlare", PLUGINID_NATRON_LENSFLARE, PLUGIN_MAJOR_NATRON_LENSFLARE);

        spec.layersShareGraph = true;
        run(spec, variants);
    }
};

class NativeLensFlareGhostsGoldenTest : public NativeLensFlareGoldenTest { };
class NativeLensFlareDiagramGoldenTest : public NativeLensFlareGoldenTest { };
class NativeLensFlareStarburstGoldenTest : public NativeLensFlareGoldenTest { };

TEST_F(NativeLensFlareGoldenTest, GoldenDefault)
{
    runLensFlare({ variant("default", [](const GoldenGraph& g) { return quickLensFlare(g); }) });
}

TEST_F(NativeLensFlareGoldenTest, GoldenOffAxis)
{
    runLensFlare({ variant("offAxis", [](const GoldenGraph& g) { return quickLensFlare(g) && offAxisLight(g); }) });
}

TEST_F(NativeLensFlareGhostsGoldenTest, GoldenCoatingsSeed1)
{
    runLensFlare({ variant("coatingsSeed1", [](const GoldenGraph& g) { return quickLensFlare(g) && num(g, kLensFlareParamCoatingSeed, { 1. }); }) });
}

TEST_F(NativeLensFlareGhostsGoldenTest, GoldenIsolatedGhost)
{
    runLensFlare({ variant("isolatedGhost", [](const GoldenGraph& g) {
        return quickLensFlare(g) && num(g, kLensFlareParamIsolateGhost, { 1. }) && num(g, kLensFlareParamGhost, { 2. });
    }) });
}

// Sized to the golden window, so that the crop holds the whole lens.
TEST_F(NativeLensFlareDiagramGoldenTest, GoldenDiagram)
{
    runLensFlare({ variant("diagram", [](const GoldenGraph& g) {
        return quickLensFlare(g) && choice(g, kLensFlareParamOutput, kLensFlareOutputDiagram) && num(g, kLensFlareParamDiagramSize, { 64., 48. }) && num(g, kLensFlareParamGhost, { 3. });
    }) });
}

TEST_F(NativeLensFlareStarburstGoldenTest, GoldenBlades)
{
    runLensFlare({ variant("blades6", [](const GoldenGraph& g) { return quickStarburst(g, 6.); }), variant("blades7", [](const GoldenGraph& g) { return quickStarburst(g, 7.); }) });
}

TEST_F(NativeLensFlareStarburstGoldenTest, GoldenDustyOffAxis)
{
    runLensFlare({ variant("dustyOffAxis", [](const GoldenGraph& g) {
        const std::string prefix = kLensFlareStarburstAperturePrefix;
        return quickStarburst(g, 6.) && offAxisLight(g) && num(g, prefix + "DustStrength", { 1. }) && num(g, prefix + "DustDensity", { 0.8 }) && num(g, prefix + "ScratchesStrength", { 1. });
    }) });
}

TEST_F(NativeLensFlareStarburstGoldenTest, GoldenScaleWithFStop)
{
    runLensFlare({ variant("scaleWithFStop", [](const GoldenGraph& g) {
        return quickStarburst(g, 6.) && num(g, kLensFlareParamFStop, { 11. }) && num(g, kLensFlareParamStarburstScaleWithFStop, { 1. });
    }) });
}

TEST_F(NativeGoldenTest, Noise)
{
    std::vector<GoldenVariant> v;
    v.push_back(variant("perlin", [](const GoldenGraph& g) { return choice(g, kNoiseParamType, "perlin") && num(g, kNoiseParamSize, { 24. }) && num(g, kNoiseParamSeed, { 7. }); }));
    v.push_back(variant("cellularF1", [](const GoldenGraph& g) {
        return choice(g, kNoiseParamType, "cellular") && choice(g, kNoiseParamOutput, "f1") && num(g, kNoiseParamSize, { 20. }) && num(g, kNoiseParamSeed, { 3. });
    }));
    v.push_back(variant("white", [](const GoldenGraph& g) { return choice(g, kNoiseParamType, "white") && num(g, kNoiseParamSize, { 2. }) && num(g, kNoiseParamSeed, { 11. }); }));
    v.push_back(variant("fractal", [](const GoldenGraph& g) {
        return choice(g, kNoiseParamType, "perlin") && choice(g, kNoiseParamFractal, "fbm") && num(g, kNoiseParamOctaves, { 4. }) && num(g, kNoiseParamSize, { 32. });
    }));
    v.push_back(variant("warp", [](const GoldenGraph& g) {
        return choice(g, kNoiseParamType, "simplex") && choice(g, kNoiseParamWarpType, "perlin") && num(g, kNoiseParamWarpAmount, { 0.5 }) && num(g, kNoiseParamSize, { 28. });
    }));
    v.push_back(variant("transform", [](const GoldenGraph& g) {
        return choice(g, kNoiseParamType, "perlin") && num(g, kNoiseParamSize, { 24. }) && num(g, kNoiseParamRotate, { 30. }) && num(g, kNoiseParamScale, { 1.5, 0.75 }) && num(g, kNoiseParamTranslate, { 13., -9. });
    }));
    run(generatorSpec("Noise", PLUGINID_NATRON_NOISE, PLUGIN_MAJOR_NATRON_NOISE), v);
}

TEST_F(NativeGoldenTest, Blur)
{
    const Apply gaussian = [](const GoldenGraph& g) { return choice(g, kBlurParamFilter, kBlurParamFilterGaussian) && num(g, kBlurParamSize, { 6. }); };
    std::vector<GoldenVariant> v;
    v.push_back(variant("default"));
    v.push_back(variant("firgaussian", [](const GoldenGraph& g) { return num(g, kBlurParamSize, { 5., 3. }); }));
    v.push_back(variant("gaussian", gaussian));
    v.push_back(variant("box", [](const GoldenGraph& g) {
        return choice(g, kBlurParamFilter, kBlurParamFilterBox) && num(g, kBlurParamSize, { 7., 2. }) && num(g, kBlurParamCropToFormat, { 0. });
    }));
    v.push_back(filterMaskMix(gaussian));
    run(filterSpec("Blur", PLUGINID_NATRON_BLUR, PLUGIN_MAJOR_NATRON_BLUR), v);
}

TEST_F(NativeGoldenTest, EdgeDetect)
{
    const Apply sobel = [](const GoldenGraph& g) {
        return choice(g, kEdgeDetectParamFilter, kEdgeDetectParamFilterSobel) && choice(g, kEdgeDetectParamMultiChannel, kEdgeDetectParamMultiChannelRMS);
    };
    std::vector<GoldenVariant> v;
    v.push_back(variant("default"));
    v.push_back(variant("sobel", sobel));
    v.push_back(variant("blurnms", [](const GoldenGraph& g) {
        return num(g, kEdgeDetectParamBlurSize, { 3. }) && num(g, kEdgeDetectParamErodeSize, { 1. }) && num(g, kEdgeDetectParamNMS, { 1. }) && choice(g, kEdgeDetectParamMultiChannel, kEdgeDetectParamMultiChannelSeparate);
    }));
    v.push_back(filterMaskMix(sobel));
    run(filterSpec("EdgeDetect", PLUGINID_NATRON_EDGEDETECT, PLUGIN_MAJOR_NATRON_EDGEDETECT), v);
}

TEST_F(NativeGoldenTest, EdgeClamp)
{
    const Apply keep = [](const GoldenGraph&) { return true; };
    std::vector<GoldenVariant> v;
    v.push_back(variant("default"));
    v.push_back(variant("smoothing", [](const GoldenGraph& g) { return num(g, kEdgeClampParamSmoothing, { 16. }); }));
    v.push_back(variant("erode", [](const GoldenGraph& g) { return num(g, kEdgeFillParamErode, { 2. }) && num(g, kEdgeClampParamSmoothing, { 6. }); }));
    v.push_back(variant("matte", [](const GoldenGraph& g) {
        return choice(g, kEdgeFillParamMatte, kEdgeFillMatteAlpha) && num(g, kEdgeFillParamThreshold, { 0.5 });
    }));
    v.push_back(variant("softness", [](const GoldenGraph& g) { return num(g, kEdgeFillParamThreshold, { 0.5 }) && num(g, kEdgeFillParamSoftness, { 0.2 }); }));
    v.push_back(variant("premultiplied", [](const GoldenGraph& g) {
        return num(g, kEdgeFillParamSourcePremultiplied, { 1. }) && num(g, kEdgeFillParamPremultiplyOutput, { 1. }) && num(g, kEdgeFillParamThreshold, { 0.9 });
    }));
    v.push_back(filterMaskMix(keep));
    GoldenNodeSpec spec = filterSpec("EdgeClamp", PLUGINID_NATRON_EDGECLAMP, PLUGIN_MAJOR_NATRON_EDGECLAMP);
    spec.extraInputs.push_back(kEdgeFillInputMatteLabel);
    run(spec, withoutEdgeMask(v));
}

TEST_F(NativeGoldenTest, EdgePush)
{
    const Apply keep = [](const GoldenGraph&) { return true; };
    std::vector<GoldenVariant> v;
    v.push_back(variant("default"));
    v.push_back(variant("matte", [](const GoldenGraph& g) {
        return choice(g, kEdgeFillParamMatte, kEdgeFillMatteAlpha) && num(g, kEdgeFillParamThreshold, { 0.5 });
    }));
    v.push_back(variant("erodepos", [](const GoldenGraph& g) { return num(g, kEdgeFillParamErode, { 2. }); }));
    v.push_back(variant("erodeneg", [](const GoldenGraph& g) { return num(g, kEdgeFillParamErode, { -2. }); }));
    v.push_back(variant("softness", [](const GoldenGraph& g) { return num(g, kEdgeFillParamThreshold, { 0.5 }) && num(g, kEdgeFillParamSoftness, { 0.2 }); }));
    v.push_back(variant("extentformat", [](const GoldenGraph& g) { return choice(g, kEdgeFillParamFillExtent, kEdgeFillExtentSourceRoDAndFormat); }));
    v.push_back(variant("edgemask", [](const GoldenGraph& g) {
        std::string error;
        ProjectPtr project = g.node->getApp()->getProject();
        KnobLayerSelectPtr knob = std::dynamic_pointer_cast<KnobLayerSelect>(g.node->getEffectInstance()->getKnobByName(kEdgeFillParamEdgeMaskLayer));
        if (!knob) {
            return false;
        }
        const ImageLayerDesc desc("edge", std::vector<std::string>(1, "mask"));
        const LayerRegistry::AddResultEnum added = project->addLayer(desc, LayerRegistryEntry::eOriginUser, &error);
        if (added != LayerRegistry::eAddResultAdded && added != LayerRegistry::eAddResultUnchanged) {
            return false;
        }
        knob->setLayer("edge");

        return true;
    }));
    v.push_back(variant("premultiplied", [](const GoldenGraph& g) {
        return num(g, kEdgeFillParamSourcePremultiplied, { 1. }) && num(g, kEdgeFillParamPremultiplyOutput, { 1. }) && num(g, kEdgeFillParamThreshold, { 0.9 });
    }));
    v.push_back(filterMaskMix(keep));
    GoldenNodeSpec spec = filterSpec("EdgePush", PLUGINID_NATRON_EDGEPUSH, PLUGIN_MAJOR_NATRON_EDGEPUSH);
    spec.extraInputs.push_back(kEdgeFillInputMatteLabel);
    run(spec, withoutEdgeMask(v));
}

TEST_F(NativeGoldenTest, EdgePushVector)
{
    const Apply keep = [](const GoldenGraph&) { return true; };
    std::vector<GoldenVariant> v;
    v.push_back(variant("default"));
    v.push_back(variant("disc", [](const GoldenGraph& g) { return edgePushVectorEllipseMatte(g, { 20., 12. }, { 24., 24. }); }));
    v.push_back(variant("curve", [](const GoldenGraph& g) {
        return edgePushVectorEllipseMatte(g, {}, {}) && num(g, kEdgePushVectorParamLength, { 2. }) && num(g, kEdgePushVectorParamMatteBlur, { 2. });
    }));
    v.push_back(variant("iterations", [](const GoldenGraph& g) {
        return edgePushVectorEllipseMatte(g, { 20., 12. }, { 24., 24. }) && num(g, kEdgePushVectorParamIterations, { 2. }) && num(g, kEdgePushVectorParamVectorBlur, { 0. });
    }));
    v.push_back(variant("erode", [](const GoldenGraph& g) {
        return num(g, kEdgeFillParamErode, { 2. }) && num(g, kEdgeFillParamSoftness, { 0.3 }) && num(g, kEdgeFillParamThreshold, { 0.5 });
    }));
    v.push_back(filterMaskMix(keep));
    GoldenNodeSpec spec = filterSpec("EdgePushVector", PLUGINID_NATRON_EDGEPUSHVECTOR, PLUGIN_MAJOR_NATRON_EDGEPUSHVECTOR);
    spec.extraInputs.push_back(kEdgeFillInputMatteLabel);
    run(spec, withoutEdgeMask(v));
}

TEST_F(NativeGoldenTest, EdgeSmear)
{
    const Apply keep = [](const GoldenGraph&) { return true; };
    std::vector<GoldenVariant> v;
    v.push_back(variant("default"));
    v.push_back(variant("erode", [](const GoldenGraph& g) { return num(g, kEdgeFillParamErode, { 2. }); }));
    v.push_back(variant("filter", [](const GoldenGraph& g) {
        return choice(g, kResamplerParamFilterType, "lanczos4") && num(g, kResamplerParamFilterClamp, { 1. });
    }));
    v.push_back(variant("matte", [](const GoldenGraph& g) {
        return choice(g, kEdgeFillParamMatte, kEdgeFillMatteAlpha) && num(g, kEdgeFillParamThreshold, { 0.5 });
    }));
    v.push_back(filterMaskMix(keep));
    GoldenNodeSpec spec = filterSpec("EdgeSmear", PLUGINID_NATRON_EDGESMEAR, PLUGIN_MAJOR_NATRON_EDGESMEAR);
    spec.extraInputs.push_back(kEdgeFillInputMatteLabel);
    run(spec, withoutEdgeMask(v));
}

TEST_F(NativeGoldenTest, EdgeDistort)
{
    const Apply keep = [](const GoldenGraph&) { return true; };
    std::vector<GoldenVariant> v;
    v.push_back(variant("default"));
    v.push_back(variant("amount", [](const GoldenGraph& g) { return num(g, kEdgeDistortParamAmount, { 4. }) && num(g, kEdgeDistortParamBlur, { 3. }); }));
    v.push_back(variant("erode", [](const GoldenGraph& g) { return num(g, kEdgeFillParamErode, { 2. }); }));
    v.push_back(variant("filter", [](const GoldenGraph& g) {
        return choice(g, kResamplerParamFilterType, "lanczos4") && num(g, kResamplerParamFilterClamp, { 1. });
    }));
    v.push_back(variant("matte", [](const GoldenGraph& g) { return choice(g, kEdgeFillParamMatte, kEdgeFillMatteAlpha); }));
    v.push_back(variant("premultiplied", [](const GoldenGraph& g) {
        return num(g, kEdgeFillParamSourcePremultiplied, { 1. }) && num(g, kEdgeFillParamPremultiplyOutput, { 1. });
    }));
    v.push_back(filterMaskMix(keep));
    GoldenNodeSpec spec = filterSpec("EdgeDistort", PLUGINID_NATRON_EDGEDISTORT, PLUGIN_MAJOR_NATRON_EDGEDISTORT);
    spec.extraInputs.push_back(kEdgeFillInputMatteLabel);
    run(spec, withoutEdgeMask(v));
}

TEST_F(NativeGoldenTest, EdgeDistortVector)
{
    std::vector<GoldenVariant> v;
    v.push_back(variant("default"));
    v.push_back(variant("amount", [](const GoldenGraph& g) { return num(g, kEdgeDistortParamAmount, { 4. }); }));
    v.push_back(variant("filter", [](const GoldenGraph& g) { return choice(g, kResamplerParamFilterType, "impulse"); }));
    GoldenNodeSpec spec = filterSpec("EdgeDistortVector", PLUGINID_NATRON_EDGEDISTORT, PLUGIN_MAJOR_NATRON_EDGEDISTORT);
    spec.extraInputs.push_back(kEdgeFillInputMatteLabel);
    spec.extraInputs.push_back(kEdgeDistortInputVectorLabel);
    run(spec, withoutEdgeMask(v));
}

TEST_F(NativeGoldenTest, EdgeDetail)
{
    std::vector<GoldenVariant> v;
    v.push_back(variant("default", [](const GoldenGraph& g) { return edgeDetailAfterEdgePush(g, true); }));
    v.push_back(variant("amount", [](const GoldenGraph& g) {
        return edgeDetailAfterEdgePush(g, true) && num(g, kEdgeDetailParamAmount, { 2. }) && num(g, kEdgeDetailParamSize, { 1. });
    }));
    v.push_back(variant("maskAlpha", [](const GoldenGraph& g) {
        return edgeDetailAfterEdgePush(g, false) && choice(g, kEdgeDetailParamMaskSource, kEdgeDetailMaskSourceMaskAlpha) && g.node->replaceInput(g.inputs[0], kEdgeDetailInputMask);
    }));
    v.push_back(variant("premultiplied", [](const GoldenGraph& g) {
        return edgeDetailAfterEdgePush(g, true, true) && num(g, kEdgeDetailParamOriginalPremultiplied, { 1. }) && num(g, kEdgeFillParamSourcePremultiplied, { 1. });
    }));
    GoldenNodeSpec spec = filterSpec("EdgeDetail", PLUGINID_NATRON_EDGEDETAIL, PLUGIN_MAJOR_NATRON_EDGEDETAIL);
    spec.maskInput.clear();
    spec.extraInputs.push_back(kEdgeDetailInputOriginalLabel);
    spec.extraInputs.push_back(kEdgeDetailInputMaskLabel);
    run(spec, v);
}

TEST_F(NativeGoldenTest, Sharpen)
{
    const Apply soften = [](const GoldenGraph& g) {
        return choice(g, kSharpenParamMode, kSharpenParamModeSoften) && num(g, kSharpenParamAmount, { 0.7 });
    };
    std::vector<GoldenVariant> v;
    v.push_back(variant("default"));
    v.push_back(variant("soften", soften));
    v.push_back(variant("laplacian", [](const GoldenGraph& g) {
        return choice(g, kSharpenParamMode, kSharpenParamModeLaplacian) && num(g, kSharpenParamSize, { 5., 2. }) && num(g, kSharpenParamAmount, { 2. });
    }));
    v.push_back(variant("threshold", [](const GoldenGraph& g) {
        return num(g, kSharpenParamThreshold, { 0.2 }) && num(g, kSharpenParamAmount, { 1.5 });
    }));
    v.push_back(variant("gaussian", [](const GoldenGraph& g) {
        return choice(g, kSharpenParamFilter, kBlurParamFilterGaussian) && num(g, kSharpenParamSize, { 6. });
    }));
    v.push_back(variant("box", [](const GoldenGraph& g) { return choice(g, kSharpenParamFilter, kBlurParamFilterBox) && num(g, kSharpenParamSize, { 7., 2. }); }));
    v.push_back(filterMaskMix(soften));
    run(filterSpec("Sharpen", PLUGINID_NATRON_SHARPEN, PLUGIN_MAJOR_NATRON_SHARPEN), v);
}

TEST_F(NativeGoldenTest, Bloom)
{
    const Apply pyramid = [](const GoldenGraph& g) { return num(g, kBloomParamSize, { 6. }); };
    std::vector<GoldenVariant> v;
    v.push_back(variant("pyramid", pyramid));
    v.push_back(variant("anisotropic", [](const GoldenGraph& g) {
        return num(g, kBloomParamSize, { 12., 3. }) && num(g, kBloomParamRatio, { 1.5 }) && num(g, kBloomParamCount, { 4. });
    }));
    v.push_back(variant("single", [](const GoldenGraph& g) { return num(g, kBloomParamSize, { 8. }) && num(g, kBloomParamCount, { 1. }); }));
    v.push_back(variant("gaussian", [](const GoldenGraph& g) {
        return choice(g, kBloomParamFilter, kBlurParamFilterGaussian) && num(g, kBloomParamSize, { 4. }) && num(g, kBloomParamCount, { 3. });
    }));
    v.push_back(variant("box", [](const GoldenGraph& g) {
        return choice(g, kBloomParamFilter, kBlurParamFilterBox) && num(g, kBloomParamSize, { 3. }) && num(g, kBloomParamCount, { 3. });
    }));
    v.push_back(filterMaskMix(pyramid));
    run(filterSpec("Bloom", PLUGINID_NATRON_BLOOM, PLUGIN_MAJOR_NATRON_BLOOM), v);
}

TEST_F(NativeGoldenTest, Glow)
{
    const Apply small = [](const GoldenGraph& g) { return num(g, kGlowParamThreshold, { 0.1 }) && num(g, kGlowParamSize, { 3. }) && num(g, kGlowParamCount, { 3. }); };
    std::vector<GoldenVariant> v;
    v.push_back(variant("default", [](const GoldenGraph& g) { return num(g, kGlowParamThreshold, { 0.1 }); }));
    v.push_back(variant("small", small));
    v.push_back(variant("preview", [small](const GoldenGraph& g) { return small(g) && num(g, kGlowParamPreview, { 1. }); }));
    v.push_back(variant("graded", [small](const GoldenGraph& g) {
        return small(g) && num(g, kGlowParamTint, { 1.5, 0.75, 0.5, 0.6 }) && num(g, kGlowParamBrightness, { 2. }) && num(g, kGlowParamSaturation, { 0.4, 1.3, 0. }) && num(g, kGlowParamGamma, { 1.8, 1., 0.6, 2.5 }) && num(g, kGlowParamStretch, { 0.5 });
    }));
    v.push_back(variant("screenAddInput", [small](const GoldenGraph& g) { return small(g) && num(g, kGlowParamScreen, { 1. }) && num(g, kGlowParamAddInput, { 1. }); }));
    v.push_back(variant("glowOnly", [small](const GoldenGraph& g) { return small(g) && num(g, kGlowParamGlowOnly, { 1. }); }));
    v.push_back(variant("box", [small](const GoldenGraph& g) { return small(g) && choice(g, kGlowParamFilter, kBlurParamFilterBox); }));
    v.push_back(maskVariant("mask", small));
    v.push_back(variant("rotated", [small](const GoldenGraph& g) { return small(g) && num(g, kGlowParamStretch, { 0.6 }) && num(g, kGlowParamRotate, { 30. }); }));
    v.push_back(variant("hue", [small](const GoldenGraph& g) { return small(g) && num(g, kGlowParamIsolateHue, { 1. }) && num(g, kGlowParamPickHue, { 0.8, 0.2, 0.2 }); }));
    run(filterSpec("Glow", PLUGINID_NATRON_GLOW, PLUGIN_MAJOR_NATRON_GLOW), v);
}

TEST_F(NativeGoldenTest, ErodeDilate)
{
    const Apply wide = [](const GoldenGraph& g) { return num(g, kErodeDilateParamSize, { 3., 1. }); };
    const Apply dilate = [](const GoldenGraph& g) { return num(g, kErodeDilateParamSize, { -1., -1. }); };
    const Apply dilateWide = [](const GoldenGraph& g) { return num(g, kErodeDilateParamSize, { -3., -1. }); };
    std::vector<GoldenVariant> v;
    v.push_back(variant("default"));
    v.push_back(variant("wide", wide));
    v.push_back(variant("dilateClipped", [](const GoldenGraph& g) { return num(g, kErodeDilateParamSize, { -2., -2. }) && num(g, kErodeDilateParamExpandRoD, { 0. }); }));
    v.push_back(filterMaskMix(wide));
    v.push_back(variant("dilate", dilate));
    v.push_back(variant("dilateWide", dilateWide));
    v.push_back(variant("erodeClipped", [](const GoldenGraph& g) { return num(g, kErodeDilateParamSize, { 2., 2. }) && num(g, kErodeDilateParamExpandRoD, { 0. }); }));
    v.push_back(maskVariant("dilateMaskmix", [dilateWide](const GoldenGraph& g) {
        return dilateWide(g) && num(g, kOfxMixParamName, { 0.5 }) && num(g, kOfxMaskInvertParamName, { 1. });
    }));
    run(filterSpec("ErodeDilate", PLUGINID_NATRON_ERODEDILATE, PLUGIN_MAJOR_NATRON_ERODEDILATE), v);
}

TEST_F(NativeGoldenTest, Transform)
{
    std::vector<GoldenVariant> v;
    v.push_back(variant("default", centerTransform));
    v.push_back(variant("rotatescale", rotateAndScale));
    v.push_back(variant("skew", [](const GoldenGraph& g) {
        return centerTransform(g) && num(g, kTransformNodeParamSkewX, { 0.3 }) && num(g, kTransformNodeParamSkewY, { -0.2 }) && num(g, kTransformNodeParamTranslate, { 3.25, -2.5 }) && choice(g, kTransformNodeParamSkewOrder, "YX") && choice(g, kResamplerParamFilterType, "keys");
    }));
    v.push_back(variant("invert", [](const GoldenGraph& g) {
        return centerTransform(g) && num(g, kTransformNodeParamRotate, { 12. }) && num(g, kTransformNodeParamTranslate, { -4.5, 2. }) && num(g, kTransformNodeParamInvert, { 1. }) && choice(g, kResamplerParamFilterType, "bilinear");
    }));
    v.push_back(maskVariant("maskmix", [](const GoldenGraph& g) {
        return centerTransform(g) && num(g, kTransformNodeParamTranslate, { 4.5, -2.25 }) && num(g, kTransformNodeParamRotate, { 20. }) && num(g, kOfxMixParamName, { 0.5 });
    }));
    v.push_back(variant("sinclobes3", [](const GoldenGraph& g) {
        return rotateAndScale(g) && choice(g, kResamplerParamFilterType, "sinc") && num(g, kResamplerParamLobes, { 3. });
    }));
    run(filterSpec("Transform", PLUGINID_NATRON_TRANSFORM, PLUGIN_MAJOR_NATRON_TRANSFORM), v);
}

TEST_F(NativeGoldenTest, Crop)
{
    const Apply rect = [](const GoldenGraph& g) { return num(g, kNativeGeneratorParamBottomLeft, { 6., 4. }) && num(g, kNativeGeneratorParamSize, { 40., 30. }); };
    std::vector<GoldenVariant> v;
    v.push_back(variant("default"));
    v.push_back(variant("rect", rect));
    v.push_back(variant("soft", [rect](const GoldenGraph& g) { return rect(g) && num(g, kCropParamSoftness, { 7. }) && choice(g, kEdgeModeParam, "black"); }));
    v.push_back(variant("reformat", [rect](const GoldenGraph& g) { return rect(g) && num(g, kCropParamReformat, { 1. }); }));
    run(plainSpec("Crop", PLUGINID_NATRON_CROP, PLUGIN_MAJOR_NATRON_CROP), v);
}

TEST_F(NativeGoldenTest, Reformat)
{
    std::vector<GoldenVariant> v;
    v.push_back(variant("default"));
    v.push_back(variant("box", [](const GoldenGraph& g) {
        return choice(g, kReformatParamType, kReformatParamTypeOptionToBox) && num(g, kReformatParamBoxSize, { 50., 20. }) && num(g, kReformatParamBoxFixed, { 1. }) && choice(g, kReformatParamResize, kReformatParamResizeOptionFit);
    }));
    v.push_back(variant("scale", [](const GoldenGraph& g) {
        return choice(g, kReformatParamType, kReformatParamTypeOptionScale) && num(g, kReformatParamScale, { 0.5, 0.75 }) && choice(g, kResamplerParamFilterType, "keys");
    }));
    v.push_back(variant("flipturn", [](const GoldenGraph& g) {
        return choice(g, kReformatParamType, kReformatParamTypeOptionToBox) && num(g, kReformatParamBoxSize, { 40., 30. }) && num(g, kReformatParamBoxFixed, { 1. }) && choice(g, kReformatParamResize, kReformatParamResizeOptionDistort) && num(g, kReformatParamFlip, { 1. }) && num(g, kReformatParamTurn, { 1. }) && num(g, kResamplerParamFilterClamp, { 1. });
    }));
    v.push_back(variant("lanczos3downscale", [](const GoldenGraph& g) {
        return choice(g, kReformatParamType, kReformatParamTypeOptionScale) && num(g, kReformatParamScale, { 0.25, 0.25 }) && choice(g, kResamplerParamFilterType, "lanczos3");
    }));
    run(plainSpec("Reformat", PLUGINID_NATRON_REFORMAT, PLUGIN_MAJOR_NATRON_REFORMAT), v);
}

TEST_F(NativeGoldenTest, Position)
{
    std::vector<GoldenVariant> v;
    v.push_back(variant("default"));
    v.push_back(variant("integer", [](const GoldenGraph& g) { return num(g, kPositionParamTranslate, { 10., -3. }); }));
    v.push_back(variant("fractional", [](const GoldenGraph& g) { return num(g, kPositionParamTranslate, { 10.4, -3.6 }); }));
    run(plainSpec("Position", PLUGINID_NATRON_POSITION, PLUGIN_MAJOR_NATRON_POSITION), v);
}

TEST_F(NativeGoldenTest, Dissolve)
{
    GoldenNodeSpec spec = filterSpec("Dissolve", PLUGINID_NATRON_DISSOLVE, PLUGIN_MAJOR_NATRON_DISSOLVE);
    spec.extraInputs.push_back("1");
    std::vector<GoldenVariant> v;
    v.push_back(variant("default"));
    v.push_back(variant("which03", [](const GoldenGraph& g) { return num(g, kDissolveParamWhich, { 0.3 }); }));
    v.push_back(variant("which1", [](const GoldenGraph& g) { return num(g, kDissolveParamWhich, { 1. }); }));
    v.push_back(maskVariant("mask", [](const GoldenGraph& g) { return num(g, kDissolveParamWhich, { 0.4 }); }));
    run(spec, v);
}

// The golden graphs render at frame 1 from a source that brightens with time, so each case reads
// a different source frame.
TEST_F(NativeGoldenTest, TimeOffset)
{
    std::vector<GoldenVariant> v;
    v.push_back(variant("default"));
    v.push_back(variant("offset3", [](const GoldenGraph& g) { return num(g, kTimeOffsetParamTimeOffset, { 3. }); }));
    v.push_back(variant("fractional", [](const GoldenGraph& g) {
        return num(g, kTimeOffsetParamTimeOffset, { 0.5 }) && choice(g, kTimeOffsetParamRoundingMode, kTimeRoundingFractional);
    }));
    run(plainSpec("TimeOffset", PLUGINID_NATRON_TIMEOFFSET, PLUGIN_MAJOR_NATRON_TIMEOFFSET), v);
}

TEST_F(NativeGoldenTest, FrameHold)
{
    std::vector<GoldenVariant> v;
    v.push_back(variant("default"));
    v.push_back(variant("first7", [](const GoldenGraph& g) { return num(g, kFrameHoldParamFirstFrame, { 7. }); }));
    v.push_back(variant("increment", [](const GoldenGraph& g) { return num(g, kFrameHoldParamFirstFrame, { -3. }) && num(g, kFrameHoldParamIncrement, { 3 }); }));
    v.push_back(variant("fractional", [](const GoldenGraph& g) {
        return num(g, kFrameHoldParamFirstFrame, { 2.5 }) && choice(g, kFrameHoldParamRoundingMode, kTimeRoundingFractional);
    }));
    run(plainSpec("FrameHold", PLUGINID_NATRON_FRAMEHOLD, PLUGIN_MAJOR_NATRON_FRAMEHOLD), v);
}

TEST_F(NativeGoldenTest, FrameRange)
{
    // Frame 1 lies before the range [5, 9].
    const Apply range = [](const GoldenGraph& g) { return num(g, kFrameRangeParamFirstFrame, { 5 }) && num(g, kFrameRangeParamLastFrame, { 9 }); };
    std::vector<GoldenVariant> v;
    v.push_back(variant("default"));
    // Black renders an empty output, which has no golden; NativeFrameRangeTest.BlackIsEmptyOutsideTheRange covers it.
    const char* const modes[] = { kFrameRangeOriginal, kFrameRangeHold, kFrameRangeLoop, kFrameRangeBounce };
    for (const char* mode : modes) {
        const std::string id(mode);
        v.push_back(variant(std::string("before") + id, [range, id](const GoldenGraph& g) { return range(g) && choice(g, kFrameRangeParamBefore, id); }));
    }
    run(plainSpec("FrameRange", PLUGINID_NATRON_FRAMERANGE, PLUGIN_MAJOR_NATRON_FRAMERANGE), v);
}

TEST_F(NativeGoldenTest, Retime)
{
    // Input frame 1 lands on -2 and plays at a quarter speed, so frame 1 reads input frame 1.75.
    const Apply quarter = [](const GoldenGraph& g) {
        return num(g, kRetimeParamOriginalIn, { 1. }) && num(g, kRetimeParamNewIn, { -2. }) && num(g, kRetimeParamSpeed, { 0.25 });
    };
    std::vector<GoldenVariant> v;
    v.push_back(variant("default"));
    v.push_back(variant("blend", quarter));
    v.push_back(variant("nearest", [quarter](const GoldenGraph& g) { return quarter(g) && choice(g, kRetimeParamFilter, kRetimeFilterNearest); }));
    v.push_back(variant("fractional", [quarter](const GoldenGraph& g) { return quarter(g) && choice(g, kRetimeParamFilter, kRetimeFilterFractional); }));
    v.push_back(variant("reverse", [](const GoldenGraph& g) { return num(g, kRetimeParamReverse, { 1. }); }));
    run(plainSpec("Retime", PLUGINID_NATRON_RETIME, PLUGIN_MAJOR_NATRON_RETIME), v);
}

TEST_F(NativeGoldenTest, TimeWarp)
{
    // Frame 1 looks up input frame 1.75 on a curve of slope 0.25.
    const Apply quarter = [](const GoldenGraph& g) {
        KnobDoublePtr lookup = std::dynamic_pointer_cast<KnobDouble>(g.node->getKnobByName(kTimeWarpParamLookup));
        if (!lookup) {
            return false;
        }
        lookup->removeAnimation(ViewSpec::all(), 0);
        for (const std::pair<double, double>& key : { std::make_pair(1., 1.75), std::make_pair(5., 2.75) }) {
            lookup->setValueAtTime(key.first, key.second, ViewSpec::all(), 0);
            KeyFrame k;
            if (!lookup->setInterpolationAtTime(eCurveChangeReasonInternal, ViewSpec::all(), 0, key.first, eKeyframeTypeLinear, &k)) {
                return false;
            }
        }

        return true;
    };
    std::vector<GoldenVariant> v;
    v.push_back(variant("default"));
    v.push_back(variant("blend", quarter));
    v.push_back(variant("box", [quarter](const GoldenGraph& g) { return quarter(g) && choice(g, kTimeWarpParamFilter, kTimeSampleFilterBox) && num(g, kTimeWarpParamShutter, { 2. }); }));
    run(plainSpec("TimeWarp", PLUGINID_NATRON_TIMEWARP, PLUGIN_MAJOR_NATRON_TIMEWARP), v);
}

TEST_F(NativeGoldenTest, MergeOver)
{
    std::vector<GoldenVariant> v;
    addMergeCases(&v, "over");
    run(mergeSpec("MergeOver", PLUGINID_NATRON_NATIVE_MERGE, false), v);
}

TEST_F(NativeGoldenTest, MergePlusOperation)
{
    std::vector<GoldenVariant> v;
    addMergeCases(&v, "plus");
    run(mergeSpec("MergePlusOperation", PLUGINID_NATRON_NATIVE_MERGE, false), v);
}

TEST_F(NativeGoldenTest, MergeA2)
{
    std::vector<GoldenVariant> v;
    addMergeCases(&v, "over");
    run(mergeSpec("MergeA2", PLUGINID_NATRON_NATIVE_MERGE, true), v);
}

TEST_F(NativeGoldenTest, MergeA2Plus)
{
    std::vector<GoldenVariant> v;
    addMergeCases(&v, "plus");
    run(mergeSpec("MergeA2Plus", PLUGINID_NATRON_NATIVE_MERGE, true), v);
}

TEST_F(NativeGoldenTest, MergeMultiply)
{
    std::vector<GoldenVariant> v;
    addMergeCases(&v, "multiply");
    run(mergeSpec("MergeMultiply", PLUGINID_NATRON_NATIVE_MERGE, false), v);
}

TEST_F(NativeGoldenTest, Keyer)
{
    GoldenNodeSpec spec = plainSpec("Keyer", PLUGINID_NATRON_KEYER, PLUGIN_MAJOR_NATRON_KEYER);
    spec.maskInput = "Mask";
    std::vector<GoldenVariant> v;
    v.push_back(variant("default"));
    v.push_back(variant("green", keyerGreen));
    v.push_back(variant("hardedges", [](const GoldenGraph& g) {
        return choice(g, kKeyerParamLuminanceMath, "rec709") && num(g, kKeyerParamRange, keyerRange(0.2, 0.2, 0.6, 0.6));
    }));
    v.push_back(maskVariant("mask", keyerGreen));
    run(spec, v);
}

TEST_F(NativeGoldenTest, ColorDifferenceKeyer)
{
    GoldenNodeSpec spec = plainSpec("ColorDifferenceKeyer", PLUGINID_NATRON_COLORDIFFERENCEKEYER, PLUGIN_MAJOR_NATRON_COLORDIFFERENCEKEYER);
    std::vector<GoldenVariant> v;
    v.push_back(variant("default"));
    v.push_back(variant("green", [](const GoldenGraph& g) {
        return choice(g, kColorDifferenceKeyerParamScreenType, "green");
    }));
    v.push_back(variant("pick", [](const GoldenGraph& g) {
        return choice(g, kColorDifferenceKeyerParamScreenType, "pick") && num(g, kColorDifferenceKeyerParamScreenColor, { 0.1, 0.8, 0.2 });
    }));
    v.push_back(variant("luminance", [](const GoldenGraph& g) {
        return choice(g, kColorDifferenceKeyerParamScreenType, "green") && num(g, kColorDifferenceKeyerParamLuminanceMatch, { 1. }) && num(g, kColorDifferenceKeyerParamScreenRange, { 0.6 }) && num(g, kColorDifferenceKeyerParamLuminanceLevelEnable, { 1. }) && num(g, kColorDifferenceKeyerParamLuminanceLevel, { 0.3 });
    }));
    v.push_back(variant("nosubtraction", [](const GoldenGraph& g) {
        return choice(g, kColorDifferenceKeyerParamScreenType, "green") && num(g, kColorDifferenceKeyerParamScreenSubtraction, { 0. });
    }));
    v.push_back(variant("mix", [](const GoldenGraph& g) {
        return choice(g, kColorDifferenceKeyerParamScreenType, "green") && num(g, kOfxMixParamName, { 0.6 });
    }));
    run(spec, v);
}

TEST_F(NativeGoldenTest, ScreenPlate)
{
    GoldenNodeSpec spec = plainSpec("ScreenPlate", PLUGINID_NATRON_SCREENPLATE, PLUGIN_MAJOR_NATRON_SCREENPLATE);
    const Apply green = [](const GoldenGraph& g) { return choice(g, kScreenPlateParamScreenType, "green"); };
    std::vector<GoldenVariant> v;
    v.push_back(variant("default"));
    v.push_back(variant("green", green));
    v.push_back(variant("erodepatch", [green](const GoldenGraph& g) {
        return green(g) && num(g, kScreenPlateParamErode, { 1.5 }) && num(g, kScreenPlateParamPatchBlack, { 2. });
    }));
    run(spec, v);

    spec.extraInputs.push_back("Inside Mask");
    std::vector<GoldenVariant> inside;
    inside.push_back(variant("insidemask", green));
    run(spec, inside);
}

// The parity source's green leads in its upper left half, and its blue sits between its red and
// green, so each screen colour matches a region of it and a balance near 1 keys blue there.
TEST_F(NativeGoldenTest, ScreenKeyer)
{
    GoldenNodeSpec spec = plainSpec("ScreenKeyer", PLUGINID_NATRON_SCREENKEYER, PLUGIN_MAJOR_NATRON_SCREENKEYER);
    const Apply green = [](const GoldenGraph& g) { return num(g, kScreenKeyerParamScreenColor, { 0.1, 1.4, 0.7 }); };
    std::vector<GoldenVariant> v;
    v.push_back(variant("green", green));
    v.push_back(variant("blue", [](const GoldenGraph& g) {
        return num(g, kScreenKeyerParamScreenColor, { 0.1, 0.2, 0.9 }) && num(g, kScreenKeyerParamScreenBalance, { 0.95 });
    }));
    v.push_back(variant("cliprollback", [green](const GoldenGraph& g) {
        return green(g) && num(g, kScreenKeyerParamClipBlack, { 0.2 }) && num(g, kScreenKeyerParamClipWhite, { 0.8 }) && num(g, kScreenKeyerParamClipRollback, { 2. });
    }));
    v.push_back(variant("despotsoftness", [green](const GoldenGraph& g) {
        return green(g) && num(g, kScreenKeyerParamScreenDespotBlack, { 2. }) && num(g, kScreenKeyerParamScreenDespotWhite, { 1. }) && num(g, kScreenKeyerParamScreenSoftness, { 1.5 });
    }));
    v.push_back(variant("status", [green](const GoldenGraph& g) {
        return green(g) && choice(g, kScreenKeyerParamView, "status");
    }));
    v.push_back(variant("hardcolor", [green](const GoldenGraph& g) {
        return green(g) && num(g, kScreenKeyerParamClipBlack, { 0.1 }) && num(g, kScreenKeyerParamClipWhite, { 0.7 }) && choice(g, kScreenKeyerParamScreenReplace, "hardColor") && num(g, kScreenKeyerParamScreenReplaceColor, { 0.9, 0.2, 0.6 });
    }));
    v.push_back(variant("mix", [green](const GoldenGraph& g) {
        return green(g) && num(g, kOfxMixParamName, { 0.6 });
    }));
    run(spec, v);
}

TEST_F(NativeGoldenTest, SplineWarp)
{
    GoldenNodeSpec spec = filterSpec("SplineWarp", PLUGINID_NATRON_SPLINEWARP, PLUGIN_MAJOR_NATRON_SPLINEWARP);
    spec.allowNonUserCreatable = true;
    std::vector<GoldenVariant> v;
    v.push_back(variant("twolinks", splineWarpTwoLinks));
    v.push_back(variant("singlepoint", splineWarpSinglePoint));
    v.push_back(variant("opencurve", splineWarpOpenCurve));
    v.push_back(variant("featheredboundary", splineWarpFeatheredBoundary));
    v.push_back(variant("aftertransform", splineWarpAfterTransform));
    run(spec, v);
}
