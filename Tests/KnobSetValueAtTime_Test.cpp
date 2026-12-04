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

#include <gtest/gtest.h>

#include "BaseTest.h"

#include "Engine/AppManager.h"
#include "Engine/Curve.h"
#include "Engine/Knob.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Transform.h"
#include "Engine/ViewIdx.h"

NATRON_NAMESPACE_USING

namespace {

template <typename K>
std::shared_ptr<K>
makeKnob(const NodePtr& node, const char* name)
{
    return AppManager::createKnob<K>(node->getEffectInstance().get(), std::string(name), 1, false);
}

}

TEST_F(BaseTest, SetValueAtTimeNullKeyDouble)
{
    NodePtr node = createNode(_generatorPluginID);
    ASSERT_TRUE(bool(node));
    KnobDoublePtr knob = makeKnob<KnobDouble>(node, "nullKeyDouble");
    ASSERT_TRUE(bool(knob));

    EXPECT_NE(KnobHelper::eValueChangedReturnCodeNothingChanged,
              knob->setValueAtTime(10, 2.5, ViewSpec::all(), 0, eValueChangedReasonNatronInternalEdited, NULL));
    EXPECT_EQ(1, knob->getKeyFramesCount(ViewSpec::all(), 0));
    EXPECT_EQ(2.5, knob->getValueAtTime(10, 0));

    knob->setValueAtTime(20, 4., ViewSpec::all(), 0, eValueChangedReasonNatronInternalEdited);
    EXPECT_EQ(2, knob->getKeyFramesCount(ViewSpec::all(), 0));
    EXPECT_EQ(4., knob->getValueAtTime(20, 0));
}

TEST_F(BaseTest, SetValueAtTimeNullKeyInt)
{
    NodePtr node = createNode(_generatorPluginID);
    ASSERT_TRUE(bool(node));
    KnobIntPtr knob = makeKnob<KnobInt>(node, "nullKeyInt");
    ASSERT_TRUE(bool(knob));

    EXPECT_NE(KnobHelper::eValueChangedReturnCodeNothingChanged,
              knob->setValueAtTime(10, 7, ViewSpec::all(), 0, eValueChangedReasonNatronInternalEdited, NULL));
    EXPECT_EQ(1, knob->getKeyFramesCount(ViewSpec::all(), 0));
    EXPECT_EQ(7, knob->getValueAtTime(10, 0));
}

TEST_F(BaseTest, SetValueAtTimeNullKeyBool)
{
    NodePtr node = createNode(_generatorPluginID);
    ASSERT_TRUE(bool(node));
    KnobBoolPtr knob = makeKnob<KnobBool>(node, "nullKeyBool");
    ASSERT_TRUE(bool(knob));

    EXPECT_NE(KnobHelper::eValueChangedReturnCodeNothingChanged,
              knob->setValueAtTime(10, true, ViewSpec::all(), 0, eValueChangedReasonNatronInternalEdited, NULL));
    EXPECT_EQ(1, knob->getKeyFramesCount(ViewSpec::all(), 0));
    EXPECT_TRUE(knob->getValueAtTime(10, 0));
}

TEST_F(BaseTest, SetValueAtTimeNullKeyString)
{
    NodePtr node = createNode(_generatorPluginID);
    ASSERT_TRUE(bool(node));
    KnobStringPtr knob = makeKnob<KnobString>(node, "nullKeyString");
    ASSERT_TRUE(bool(knob));

    EXPECT_NE(KnobHelper::eValueChangedReturnCodeNothingChanged,
              knob->setValueAtTime(10, std::string("hello"), ViewSpec::all(), 0, eValueChangedReasonNatronInternalEdited, NULL));
    EXPECT_EQ(1, knob->getKeyFramesCount(ViewSpec::all(), 0));
    EXPECT_EQ(std::string("hello"), knob->getValueAtTime(10, 0));
}

TEST_F(BaseTest, SetValueAtTimeFillsKeyWhenGiven)
{
    NodePtr node = createNode(_generatorPluginID);
    ASSERT_TRUE(bool(node));
    KnobDoublePtr knob = makeKnob<KnobDouble>(node, "filledKey");
    ASSERT_TRUE(bool(knob));

    KeyFrame key;
    EXPECT_NE(KnobHelper::eValueChangedReturnCodeNothingChanged,
              knob->setValueAtTime(12, 3.5, ViewSpec::all(), 0, eValueChangedReasonNatronInternalEdited, &key));
    EXPECT_EQ(12., key.getTime());
    EXPECT_EQ(3.5, key.getValue());
}

TEST_F(BaseTest, KeyframeEditsAcceptNullKey)
{
    NodePtr node = createNode(_generatorPluginID);
    ASSERT_TRUE(bool(node));
    KnobDoublePtr knob = makeKnob<KnobDouble>(node, "nullKeyEdits");
    ASSERT_TRUE(bool(knob));

    knob->setValueAtTime(10, 2.5, ViewSpec::all(), 0, eValueChangedReasonNatronInternalEdited);
    knob->setValueAtTime(30, 4., ViewSpec::all(), 0, eValueChangedReasonNatronInternalEdited);
    ASSERT_EQ(2, knob->getKeyFramesCount(ViewSpec::all(), 0));

    EXPECT_TRUE(knob->moveValueAtTime(eCurveChangeReasonInternal, 10, ViewSpec::all(), 0, 5., 1., NULL));
    EXPECT_EQ(3.5, knob->getValueAtTime(15, 0));
    EXPECT_EQ(2, knob->getKeyFramesCount(ViewSpec::all(), 0));

    EXPECT_TRUE(knob->transformValueAtTime(eCurveChangeReasonInternal, 15, ViewSpec::all(), 0, Transform::Matrix3x3(), NULL));
    EXPECT_EQ(3.5, knob->getValueAtTime(15, 0));
    EXPECT_EQ(2, knob->getKeyFramesCount(ViewSpec::all(), 0));

    EXPECT_TRUE(knob->setInterpolationAtTime(eCurveChangeReasonInternal, ViewSpec::all(), 0, 15, eKeyframeTypeConstant, NULL));
    KeyFrame key;
    ASSERT_TRUE(knob->getCurve(ViewSpec::all(), 0)->getKeyFrameWithTime(15, &key));
    EXPECT_EQ(eKeyframeTypeConstant, key.getInterpolation());
}
