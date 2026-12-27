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

#include <memory>
#include <string>

#include <gtest/gtest.h>

#include "BaseTest.h"

#include "Engine/EditModeKind.h"
#include "Engine/EditModeRuler.h"
#include "Engine/EditModeStroke.h"
#include "Engine/EffectInstance.h"
#include "Engine/Knob.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Filter/Blur.h"
#include "Engine/Nodes/Filter/Glow.h"
#include "Engine/Nodes/Image/Resampler.h"
#include "Engine/Nodes/Transform/Transform.h"

NATRON_NAMESPACE_USING

TEST(EditModeKind, NameHeuristicMatchesWholeWordsCaseInsensitively)
{
    EXPECT_EQ(eValueRoleTranslate, valueRoleFromName("translate", ""));
    EXPECT_EQ(eValueRoleTranslate, valueRoleFromName("boxPosition", ""));
    EXPECT_EQ(eValueRoleTranslate, valueRoleFromName("Offset", ""));
    EXPECT_EQ(eValueRoleRotate, valueRoleFromName("rotation", ""));
    EXPECT_EQ(eValueRoleRotate, valueRoleFromName("lightAngle", ""));
    EXPECT_EQ(eValueRoleScale, valueRoleFromName("SCALE", ""));
    EXPECT_EQ(eValueRoleSize, valueRoleFromName("blur_size", ""));
    EXPECT_EQ(eValueRoleSkew, valueRoleFromName("skewX", ""));
    EXPECT_EQ(eValueRoleSkew, valueRoleFromName("skew2", ""));

    EXPECT_EQ(eValueRoleNone, valueRoleFromName("resize", ""));
    EXPECT_EQ(eValueRoleNone, valueRoleFromName("rotated", ""));
    EXPECT_EQ(eValueRoleNone, valueRoleFromName("upscaled", ""));
    EXPECT_EQ(eValueRoleNone, valueRoleFromName("", ""));
}

TEST(EditModeKind, NameHeuristicTriesTheNameBeforeTheLabel)
{
    EXPECT_EQ(eValueRoleSize, valueRoleFromName("param1", "Kernel Size"));
    EXPECT_EQ(eValueRoleRotate, valueRoleFromName("angle", "Size"));
    EXPECT_EQ(eValueRoleScale, valueRoleFromName("scaleSize", ""));
}

TEST_F(BaseTest, EditModeKindClassifiesEveryBranch)
{
    NodePtr transform = createNode(QString::fromUtf8(PLUGINID_NATRON_TRANSFORM), PLUGIN_MAJOR_NATRON_TRANSFORM);
    ASSERT_TRUE(bool(transform));
    EffectInstancePtr effect = transform->getEffectInstance();
    ASSERT_TRUE(bool(effect));

    EXPECT_EQ(eEditModeKindIneligible, classifyEditModeKind(KnobIPtr()));

    // Explicit roles from the transform interact.
    EXPECT_EQ(eEditModeKindTranslate, classifyEditModeKind(transform->getKnobByName(kTransformNodeParamTranslate)));
    EXPECT_EQ(eEditModeKindRotate, classifyEditModeKind(transform->getKnobByName(kTransformNodeParamRotate)));
    EXPECT_EQ(eEditModeKindScale, classifyEditModeKind(transform->getKnobByName(kTransformNodeParamScale)));
    EXPECT_EQ(eEditModeKindSkew, classifyEditModeKind(transform->getKnobByName(kTransformNodeParamSkewX)));
    EXPECT_EQ(eEditModeKindSkew, classifyEditModeKind(transform->getKnobByName(kTransformNodeParamSkewY)));

    // Center has no role and no matching name, but is a 2D spatial double.
    EXPECT_EQ(eEditModeKindGenericSpatial2D, classifyEditModeKind(transform->getKnobByName(kTransformNodeParamCenter)));

    KnobColorPtr colour = effect->createColorKnob("tint", "Tint", 3);
    ASSERT_TRUE(bool(colour));
    EXPECT_EQ(eEditModeKindColor, classifyEditModeKind(colour));

    KnobBoolPtr toggle = effect->createBoolKnob("scaleToggle", "Scale Toggle");
    ASSERT_TRUE(bool(toggle));
    EXPECT_EQ(eEditModeKindIneligible, classifyEditModeKind(toggle));

    KnobDoublePtr heuristic = effect->createDoubleKnob("kernelSize", "Kernel Size", 1);
    ASSERT_TRUE(bool(heuristic));
    EXPECT_EQ(eEditModeKindSize, classifyEditModeKind(heuristic));

    KnobIntPtr heuristicInt = effect->createIntKnob("stepAngle", "Step Angle", 1);
    ASSERT_TRUE(bool(heuristicInt));
    EXPECT_EQ(eEditModeKindRotate, classifyEditModeKind(heuristicInt));

    KnobDoublePtr misleading = effect->createDoubleKnob("offsetAmount", "Offset Amount", 1);
    ASSERT_TRUE(bool(misleading));
    misleading->setValueRole(eValueRoleScale);
    EXPECT_EQ(eEditModeKindScale, classifyEditModeKind(misleading));

    KnobDoublePtr plainSpatial1D = effect->createDoubleKnob("pivotX", "Pivot X", 1);
    ASSERT_TRUE(bool(plainSpatial1D));
    plainSpatial1D->setSpatial(true);
    EXPECT_EQ(eEditModeKindGeneric, classifyEditModeKind(plainSpatial1D));

    KnobDoublePtr plain2D = effect->createDoubleKnob("gain2", "Gain 2", 2);
    ASSERT_TRUE(bool(plain2D));
    EXPECT_EQ(eEditModeKindGeneric, classifyEditModeKind(plain2D));

    KnobIntPtr plainInt = effect->createIntKnob("iterations", "Iterations", 1);
    ASSERT_TRUE(bool(plainInt));
    EXPECT_EQ(eEditModeKindGeneric, classifyEditModeKind(plainInt));
}

TEST_F(BaseTest, EditModeKindNameHintsFallBackToGenericWhereTheyDoNotFit)
{
    NodePtr transform = createNode(QString::fromUtf8(PLUGINID_NATRON_TRANSFORM), PLUGIN_MAJOR_NATRON_TRANSFORM);
    ASSERT_TRUE(bool(transform));
    EffectInstancePtr effect = transform->getEffectInstance();
    ASSERT_TRUE(bool(effect));

    KnobDoublePtr offset1D = effect->createDoubleKnob("frameOffset", "Frame Offset", 1);
    ASSERT_TRUE(bool(offset1D));
    EXPECT_EQ(eEditModeKindGeneric, classifyEditModeKind(offset1D));

    KnobDoublePtr offset2D = effect->createDoubleKnob("uvOffset", "UV Offset", 2);
    ASSERT_TRUE(bool(offset2D));
    EXPECT_EQ(eEditModeKindGeneric, classifyEditModeKind(offset2D));

    KnobDoublePtr spatialOffset = effect->createDoubleKnob("cornerOffset", "Corner Offset", 2);
    ASSERT_TRUE(bool(spatialOffset));
    spatialOffset->setSpatial(true);
    EXPECT_EQ(eEditModeKindTranslate, classifyEditModeKind(spatialOffset));

    KnobIntPtr intOffset = effect->createIntKnob("pixelOffset", "Pixel Offset", 2);
    ASSERT_TRUE(bool(intOffset));
    EXPECT_EQ(eEditModeKindTranslate, classifyEditModeKind(intOffset));

    KnobDoublePtr loneSkew = effect->createDoubleKnob("skewAmount", "Skew Amount", 1);
    ASSERT_TRUE(bool(loneSkew));
    EXPECT_EQ(eEditModeKindGeneric, classifyEditModeKind(loneSkew));

    KnobDoublePtr pairedSkew = effect->createDoubleKnob("shearSkewX", "Shear Skew X", 1);
    ASSERT_TRUE(bool(pairedSkew));
    EXPECT_EQ(eEditModeKindSkew, classifyEditModeKind(pairedSkew));

    KnobIntPtr intScale = effect->createIntKnob("scaleSteps", "Scale Steps", 1);
    ASSERT_TRUE(bool(intScale));
    EXPECT_EQ(eEditModeKindGeneric, classifyEditModeKind(intScale));

    // An explicit role is trusted even where the name hint would be dropped.
    KnobDoublePtr explicitOffset = effect->createDoubleKnob("driftOffset", "Drift Offset", 1);
    ASSERT_TRUE(bool(explicitOffset));
    explicitOffset->setValueRole(eValueRoleTranslate);
    EXPECT_EQ(eEditModeKindTranslate, classifyEditModeKind(explicitOffset));
}

TEST_F(BaseTest, EditModeShutterCustomOffsetIsAFractionalRuler)
{
    NodePtr transform = createNode(QString::fromUtf8(PLUGINID_NATRON_TRANSFORM), PLUGIN_MAJOR_NATRON_TRANSFORM);
    ASSERT_TRUE(bool(transform));

    KnobDoublePtr offset = std::dynamic_pointer_cast<KnobDouble>(transform->getKnobByName(kResamplerParamShutterCustomOffset));
    ASSERT_TRUE(bool(offset));

    const EditModeKindEnum kind = classifyEditModeKind(offset);
    EXPECT_EQ(eEditModeKindGeneric, kind);
    EXPECT_TRUE(editModeKindUsesRuler(kind));

    EditModeValueStrokeSpec spec;
    spec.kind = kind;
    spec.increments = offset->getIncrements();
    ASSERT_EQ(1u, spec.increments.size());

    EditModeValueStroke stroke;
    stroke.begin(std::vector<double>(1, 0.));
    stroke.addMove(3., 0., 1.);

    const std::vector<double> values = stroke.evaluate(spec, EditModeValueRates());
    ASSERT_EQ(1u, values.size());
    EXPECT_NEAR(0.3, values[0], 1e-9);
}

TEST_F(BaseTest, EditModeKindSkipsKnobsWhoseEveryDimensionIsDriven)
{
    NodePtr blur = createNode(QString::fromUtf8(PLUGINID_NATRON_BLUR), PLUGIN_MAJOR_NATRON_BLUR);
    ASSERT_TRUE(bool(blur));
    KnobIPtr size = blur->getKnobByName(kBlurParamSize);
    ASSERT_TRUE(bool(size));
    EXPECT_EQ(eEditModeKindSize, classifyEditModeKind(size));

    ASSERT_NO_THROW(size->setExpression(0, "3", false, true));
    EXPECT_FALSE(isEditModeDimensionWritable(size, 0));
    EXPECT_TRUE(isEditModeDimensionWritable(size, 1));
    EXPECT_EQ(eEditModeKindSize, classifyEditModeKind(size));

    KnobDoublePtr master = blur->getEffectInstance()->createDoubleKnob("sizeMaster", "Size Master", 1);
    ASSERT_TRUE(bool(master));
    ASSERT_TRUE(size->slaveTo(1, master, 0));
    EXPECT_FALSE(isEditModeDimensionWritable(size, 1));
    EXPECT_EQ(eEditModeKindIneligible, classifyEditModeKind(size));
}

TEST_F(BaseTest, EditModeEditableDimensionIsEnabled)
{
    NodePtr transform = createNode(QString::fromUtf8(PLUGINID_NATRON_TRANSFORM), PLUGIN_MAJOR_NATRON_TRANSFORM);
    ASSERT_TRUE(bool(transform));
    KnobIPtr translate = transform->getKnobByName(kTransformNodeParamTranslate);
    ASSERT_TRUE(bool(translate));

    translate->setEnabled(1, false);
    EXPECT_TRUE(isEditModeDimensionWritable(translate, 0));
    EXPECT_FALSE(isEditModeDimensionWritable(translate, 1));

    // Eligibility asks whether any dimension can be edited, not just the first.
    translate->setEnabled(1, true);
    translate->setEnabled(0, false);
    EXPECT_FALSE(isEditModeDimensionWritable(translate, 0));
    EXPECT_TRUE(hasEditModeWritableDimension(translate));
    EXPECT_TRUE(isEditModeKnobEditable(translate));
    EXPECT_EQ(eEditModeKindTranslate, classifyEditModeKind(translate));

    translate->setEnabled(1, false);
    EXPECT_FALSE(hasEditModeWritableDimension(translate));
    EXPECT_FALSE(isEditModeKnobEditable(translate));
    EXPECT_EQ(eEditModeKindIneligible, classifyEditModeKind(translate));
}

TEST_F(BaseTest, EditModeRotateDirectionComesFromTheValueRole)
{
    NodePtr transform = createNode(QString::fromUtf8(PLUGINID_NATRON_TRANSFORM), PLUGIN_MAJOR_NATRON_TRANSFORM);
    NodePtr glow = createNode(QString::fromUtf8(PLUGINID_NATRON_GLOW), PLUGIN_MAJOR_NATRON_GLOW);
    ASSERT_TRUE(transform && glow);

    KnobDoublePtr transformRotate = std::dynamic_pointer_cast<KnobDouble>(transform->getKnobByName(kTransformNodeParamRotate));
    KnobDoublePtr glowRotate = std::dynamic_pointer_cast<KnobDouble>(glow->getKnobByName(kGlowParamRotate));
    ASSERT_TRUE(transformRotate && glowRotate);

    EXPECT_EQ(eValueRoleRotate, glowRotate->getValueRole());
    EXPECT_TRUE(glowRotate->isValueRoleClockwise());
    EXPECT_FALSE(transformRotate->isValueRoleClockwise());
}
