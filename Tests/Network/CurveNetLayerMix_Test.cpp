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

#include <cctype>
#include <cstddef>
#include <cstring>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include "CurveNetOperatorTestFixture.h"

#include "Engine/KnobTypes.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetLayerMix.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetOperator.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetSampleSet.h"
#include "Engine/ViewIdx.h"

using CurveNetOperatorTest::makeCurve;
using CurveNetOperatorTest::makeSet;
using CurveNetOperatorTest::namesOf;
using NATRON_NAMESPACE::CurveNetLayerMixMode;
using NATRON_NAMESPACE::CurveNetSampleSet;
using NATRON_NAMESPACE::CurveNetSampleSetConstPtr;

class CurveNetLayerMix
    : public CurveNetOperatorTest::Fixture {
protected:
    virtual const char* pluginId() const OVERRIDE { return PLUGINID_CURVE_LAYERMIX; }

    template <typename KNOB>
    KNOB* layerKnob(int layer,
                    const std::string& stem)
    {
        const std::string name = std::string(kCurveNetLayerMixLayerGroup) + std::to_string(layer) + (char)std::toupper(stem[0]) + stem.substr(1);
        KNOB* knob = dynamic_cast<KNOB*>(node->getKnobByName(name).get());
        EXPECT_TRUE(knob != nullptr) << name;

        return knob;
    }

    void setLayerCount(int count)
    {
        NATRON_NAMESPACE::KnobInt* knob = dynamic_cast<NATRON_NAMESPACE::KnobInt*>(node->getKnobByName(kCurveNetLayerMixParamLayerCount).get());
        ASSERT_TRUE(knob != nullptr);
        knob->setValue(count);
    }

    void setWeight(int layer,
                   double weight)
    {
        if (NATRON_NAMESPACE::KnobDouble* knob = layerKnob<NATRON_NAMESPACE::KnobDouble>(layer, kCurveNetLayerMixLayerWeight)) {
            knob->setValue(weight);
        }
    }

    void setMode(int layer,
                 CurveNetLayerMixMode mode)
    {
        if (NATRON_NAMESPACE::KnobChoice* knob = layerKnob<NATRON_NAMESPACE::KnobChoice>(layer, kCurveNetLayerMixLayerMode)) {
            knob->setValue((int)mode);
        }
    }

    void setFlag(int layer,
                 const char* stem,
                 bool on)
    {
        if (NATRON_NAMESPACE::KnobBool* knob = layerKnob<NATRON_NAMESPACE::KnobBool>(layer, stem)) {
            knob->setValue(on);
        }
    }

    static void expectBitIdentical(const std::vector<double>& expected,
                                   const std::vector<double>& actual,
                                   const std::string& what)
    {
        ASSERT_EQ(expected.size(), actual.size()) << what;
        for (std::size_t i = 0; i < expected.size(); ++i) {
            EXPECT_EQ(0, std::memcmp(&expected[i], &actual[i], sizeof(double))) << what << " sample " << i << ": " << actual[i];
        }
    }
};

TEST_F(CurveNetLayerMix, WeightZeroReturnsBaseExactly)
{
    const std::vector<double> samples = { 0.1, -0., 1e-310, 1. / 3., -7.25 };
    const CurveNetSampleSetConstPtr base = makeSet({ makeCurve("tx", samples, 48., 2.) });
    const CurveNetSampleSetConstPtr layer = makeSet({ makeCurve("tx", { 5., 6., 7., 8., 9. }, 24., 1.) });

    setWeight(1, 0.);
    for (CurveNetLayerMixMode mode : { CurveNetLayerMixMode::Override, CurveNetLayerMixMode::Add }) {
        setMode(1, mode);
        CurveNetSampleSet out;
        cookOk({ base, layer }, &out);
        ASSERT_EQ((std::vector<std::string> { "tx" }), namesOf(out));
        expectBitIdentical(samples, out.curve(0).samples(), "mode " + std::to_string((int)mode));
        EXPECT_EQ(48., out.curve(0).sampleRate());
        EXPECT_EQ(2., out.curve(0).startFrame());
    }
    EXPECT_TRUE(warnings.empty());
}

TEST_F(CurveNetLayerMix, WeightOneReturnsLayerExactly)
{
    const std::vector<double> layerSamples = { 0.1, -0., 1e-310, 1. / 3., -7.25 };
    const CurveNetSampleSetConstPtr base = makeSet({ makeCurve("tx", { 1., 2., 3., 4., 5. }), makeCurve("ty", { 4., 4., 4., 4., 4. }) });
    const CurveNetSampleSetConstPtr layer = makeSet({ makeCurve("tx", layerSamples), makeCurve("tz", { 9. }) });

    CurveNetSampleSet out;
    cookOk({ base, layer }, &out);
    // The layer's tz is not in the base, so it takes no part; ty has no layer curve.
    ASSERT_EQ((std::vector<std::string> { "tx", "ty" }), namesOf(out));
    expectBitIdentical(layerSamples, out.curve(0).samples(), "tx");
    EXPECT_EQ((std::vector<double> { 4., 4., 4., 4., 4. }), out.curve(1).samples());

    setText(kCurveNetOperatorParamScope, "ty");
    CurveNetSampleSet unscoped;
    cookOk({ base, layer }, &unscoped);
    EXPECT_EQ((std::vector<double> { 1., 2., 3., 4., 5. }), unscoped.curve(0).samples());
}

TEST_F(CurveNetLayerMix, AddMode)
{
    setLayerCount(2);
    showPort("in2");
    const CurveNetSampleSetConstPtr base = makeSet({ makeCurve("tx", { 1., 2., 3. }) });
    const CurveNetSampleSetConstPtr first = makeSet({ makeCurve("tx", { 10., 20., 30. }) });
    const CurveNetSampleSetConstPtr second = makeSet({ makeCurve("tx", { 100., 100., 100. }) });

    setMode(1, CurveNetLayerMixMode::Add);
    setWeight(1, 0.5);
    setWeight(2, 0.);
    CurveNetSampleSet added;
    cookOk({ base, first, second }, &added);
    EXPECT_EQ((std::vector<double> { 6., 12., 18. }), added.curve(0).samples());

    // Layer 2 goes on top of layer 1's result.
    setWeight(2, 0.25);
    CurveNetSampleSet stacked;
    cookOk({ base, first, second }, &stacked);
    EXPECT_EQ((std::vector<double> { 0.75 * 6. + 25., 0.75 * 12. + 25., 0.75 * 18. + 25. }), stacked.curve(0).samples());

    setMode(2, CurveNetLayerMixMode::Add);
    setWeight(2, -1.);
    CurveNetSampleSet subtracted;
    cookOk({ base, first, second }, &subtracted);
    EXPECT_EQ((std::vector<double> { -94., -88., -82. }), subtracted.curve(0).samples());
    EXPECT_TRUE(warnings.empty());
}

TEST_F(CurveNetLayerMix, MuteSolo)
{
    setLayerCount(3);
    showPort("in2");
    showPort("in3");
    for (int layer = 1; layer <= 3; ++layer) {
        setMode(layer, CurveNetLayerMixMode::Add);
    }
    const std::vector<CurveNetSampleSetConstPtr> inputs = {
        makeSet({ makeCurve("tx", { 0. }) }),
        makeSet({ makeCurve("tx", { 1. }) }),
        makeSet({ makeCurve("tx", { 10. }) }),
        makeSet({ makeCurve("tx", { 100. }) }),
    };
    const auto mixed = [&]() {
        CurveNetSampleSet out;
        cookOk(inputs, &out);

        return (out.curveCount() == 1) ? out.curve(0).samples() : std::vector<double>();
    };

    EXPECT_EQ(std::vector<double> { 111. }, mixed());
    setFlag(2, kCurveNetLayerMixLayerMute, true);
    EXPECT_EQ(std::vector<double> { 101. }, mixed());
    setFlag(3, kCurveNetLayerMixLayerSolo, true);
    EXPECT_EQ(std::vector<double> { 100. }, mixed());
    setFlag(1, kCurveNetLayerMixLayerSolo, true);
    EXPECT_EQ(std::vector<double> { 101. }, mixed());
    // Mute beats solo: layer 3 drops out, and layer 1 is the only soloed layer left.
    setFlag(3, kCurveNetLayerMixLayerMute, true);
    EXPECT_EQ(std::vector<double> { 1. }, mixed());
    // A muted soloed layer does not silence the others.
    setFlag(1, kCurveNetLayerMixLayerSolo, false);
    EXPECT_EQ(std::vector<double> { 1. }, mixed());
    setFlag(2, kCurveNetLayerMixLayerMute, false);
    EXPECT_EQ(std::vector<double> { 11. }, mixed());
    EXPECT_TRUE(warnings.empty());

    // A connected input past Layer Count takes no part, with a warning.
    setLayerCount(2);
    EXPECT_EQ(std::vector<double> { 11. }, mixed());
    EXPECT_EQ(1u, warnings.size());
}

TEST_F(CurveNetLayerMix, AnimatedWeight)
{
    NATRON_NAMESPACE::KnobDouble* weight = layerKnob<NATRON_NAMESPACE::KnobDouble>(1, kCurveNetLayerMixLayerWeight);
    ASSERT_TRUE(weight != nullptr);
    weight->setValueAtTime(10., 0., NATRON_NAMESPACE::ViewSpec::all(), 0);
    weight->setValueAtTime(14., 1., NATRON_NAMESPACE::ViewSpec::all(), 0);
    ASSERT_TRUE(weight->isAnimated(0));

    const CurveNetSampleSetConstPtr base = makeSet({ makeCurve("tx", { 2., 2., 2., 2., 2., 2., 2., 2., 2. }, 48., 10.) });
    const CurveNetSampleSetConstPtr layer = makeSet({ makeCurve("tx", { 10., 10., 10., 10., 10., 10., 10., 10., 10., 10., 10., 10., 10., 10., 10., 10. }, 24., 0.) });
    CurveNetSampleSet out;
    cookOk({ base, layer }, &out);
    const CurveNetSampleSet::SampledCurve& curve = out.curve(0);
    ASSERT_EQ(9u, curve.sampleCount());
    // The weight is read at each base sample's frame, half frames included.
    for (std::size_t i = 0; i < curve.sampleCount(); ++i) {
        const double frame = curve.frameAtIndex((double)i);
        const double w = weight->getValueAtTime(frame, 0);
        EXPECT_DOUBLE_EQ((1. - w) * 2. + w * 10., curve.samples()[i]) << frame;
    }
    EXPECT_EQ(2., curve.samples()[0]);
    EXPECT_EQ(10., curve.samples()[8]);
    EXPECT_NE(curve.samples()[1], curve.samples()[2]);
}
