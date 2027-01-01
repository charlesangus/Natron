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

#include <gtest/gtest.h>

#include <QString>
#include <QDir>

#include "Engine/ContentHasher.h"
#include "Engine/Curve.h"

NATRON_NAMESPACE_USING

TEST(KeyFrame,
     Basic)
{
    KeyFrame k;

    k.setValue(10.);
    EXPECT_EQ( 10., k.getValue() );
    k.setTime(50.);
    EXPECT_EQ( 50., k.getTime() );
    k.setLeftDerivative(-1.);
    EXPECT_EQ( -1., k.getLeftDerivative() );
    k.setRightDerivative(-2.);
    EXPECT_EQ( -2., k.getRightDerivative() );
    k.setInterpolation(eKeyframeTypeCatmullRom);
    EXPECT_EQ( eKeyframeTypeCatmullRom, k.getInterpolation() );

    KeyFrame k1(10., 20.);
    EXPECT_NE(k, k1);
    EXPECT_TRUE( KeyFrame_compare_time() (k1, k) );
    EXPECT_TRUE( k1.getTime() < k.getTime() );
    k1.setValue(10.);
    k1.setTime(50.);
    k1.setLeftDerivative(-1.);
    k1.setRightDerivative(-2.);
    k1.setInterpolation(eKeyframeTypeCatmullRom);
    EXPECT_EQ(k, k1);
}

TEST(Curve, Basic)
{
    Curve c;

    // empty curve
    EXPECT_FALSE( c.isAnimated() );

    // one keyframe
    EXPECT_TRUE( c.addKeyFrame( KeyFrame(0., 5.) ) );
    EXPECT_EQ( 5., c.getValueAt(0.) );
    EXPECT_EQ( 5., c.getValueAt(10.) );
    EXPECT_EQ( 5., c.getValueAt(-10.) );
    EXPECT_TRUE( c.isAnimated() );

    // two keyframes
    EXPECT_FALSE( c.addKeyFrame( KeyFrame(0., 10.) ) ); // keyframe already exists, replacing it
    EXPECT_TRUE( c.addKeyFrame( KeyFrame(1., 20.) ) );
    EXPECT_EQ( 10., c.getValueAt(0.) );
    EXPECT_EQ( 20., c.getValueAt(1.) );
    EXPECT_EQ( 10., c.getValueAt(-10.) ); // before first keyframe
    EXPECT_EQ( 20., c.getValueAt(10.) ); // after last keyframe
    EXPECT_EQ( 15., c.getValueAt(0.5) ); // middle
    // derivative
    EXPECT_EQ( 10., c.getDerivativeAt(0.) );
    EXPECT_EQ( 10., c.getDerivativeAt(0.5) ); // middle
    EXPECT_EQ( 10., c.getDerivativeAt(0.99) );
    EXPECT_EQ( 0., c.getDerivativeAt(1.) ); // from last keyframe, it's constant

    // integrate
    EXPECT_EQ( 100., c.getIntegrateFromTo(-10., 0.) );
    EXPECT_EQ( 15., c.getIntegrateFromTo(0., 1.) );
    EXPECT_EQ( 200., c.getIntegrateFromTo(1., 11.) );
    EXPECT_EQ( 315., c.getIntegrateFromTo(-10., 11.) );

    KeyFrameSet ks = c.getKeyFrames_mt_safe();

    c.clearKeyFrames();
    // empty curve
    EXPECT_FALSE( c.isAnimated() );

    // two keyframes, constant interpolation
    EXPECT_TRUE( c.addKeyFrame( KeyFrame(0., 10., 0., 0., eKeyframeTypeConstant) ) ); // keyframe already exists, replacing it
    EXPECT_TRUE( c.addKeyFrame( KeyFrame(1., 20., 0., 0., eKeyframeTypeConstant) ) );
    EXPECT_EQ( 10., c.getValueAt(0.) );
    EXPECT_EQ( 20., c.getValueAt(1.) );
    EXPECT_EQ( 10., c.getValueAt(-10.) ); // before first keyframe
    EXPECT_EQ( 20., c.getValueAt(10.) ); // after last keyframe
    EXPECT_EQ( 10., c.getValueAt(0.5) ); // middle
    // derivative
    EXPECT_EQ( 0., c.getDerivativeAt(0.) );
    EXPECT_EQ( 0., c.getDerivativeAt(0.5) ); // middle
    EXPECT_EQ( 0., c.getDerivativeAt(0.99) );
    EXPECT_EQ( 0., c.getDerivativeAt(1.) ); // from last keyframe, it's constant
    // integrate
    EXPECT_EQ( 100., c.getIntegrateFromTo(-10., 0.) );
    EXPECT_EQ( 10., c.getIntegrateFromTo(0., 1.) );
    EXPECT_EQ( 200., c.getIntegrateFromTo(1., 11.) );
    EXPECT_EQ( 310., c.getIntegrateFromTo(-10., 11.) );

    KeyFrame k2(1., 20.);
}

TEST(KeyFrame, WeightsOnlyOnFreeAndBrokenKeys)
{
    KeyFrame smooth(0., 1.);
    smooth.setLeftWeight(0.5);
    EXPECT_EQ(Interpolation::kDefaultTangentWeight, smooth.getLeftWeight());

    KeyFrame free(0., 1., 2., 2., eKeyframeTypeFree, 0.25, 0.75);
    EXPECT_EQ(0.25, free.getLeftWeight());
    EXPECT_EQ(0.75, free.getRightWeight());

    free.setRightWeight(5.);
    EXPECT_EQ(Interpolation::kMaxTangentWeight, free.getRightWeight());
    free.setRightWeight(-1.);
    EXPECT_EQ(Interpolation::kMinTangentWeight, free.getRightWeight());
    free.setRightWeight(std::nan(""));
    EXPECT_EQ(Interpolation::kDefaultTangentWeight, free.getRightWeight());

    KeyFrame other(free);
    EXPECT_EQ(free, other);
    other.setLeftWeight(0.5);
    EXPECT_NE(free, other);

    other.setInterpolation(eKeyframeTypeBroken);
    EXPECT_EQ(0.5, other.getLeftWeight());
    other.setInterpolation(eKeyframeTypeLinear);
    EXPECT_EQ(Interpolation::kDefaultTangentWeight, other.getLeftWeight());
    EXPECT_EQ(Interpolation::kDefaultTangentWeight, other.getRightWeight());
}

namespace {
void
addFreeKeys(Curve& c)
{
    c.addKeyFrame(KeyFrame(0., 0., 1., 1., eKeyframeTypeFree));
    c.addKeyFrame(KeyFrame(10., 5., 0., 0., eKeyframeTypeFree));
    c.addKeyFrame(KeyFrame(20., 0., -1., -1., eKeyframeTypeFree));
}

U64
curveHash(const Curve& c)
{
    ContentHasher h;
    c.appendContentHash(h);

    return h.finalize();
}
} // anon namespace

TEST(Curve, WeightedKeyChangesSegmentsNotKeys)
{
    Curve c;
    addFreeKeys(c);
    const double before5 = c.getValueAt(5.);
    const double before15 = c.getValueAt(15.);
    const double integralBefore = c.getIntegrateFromTo(0., 20.);
    const U64 hashBefore = curveHash(c);

    const KeyFrame key = c.setKeyFrameTangents(0., 0., 0.8, 0.8, 1);
    EXPECT_EQ(0.8, key.getLeftWeight());
    EXPECT_EQ(0.8, key.getRightWeight());
    EXPECT_EQ(eKeyframeTypeFree, key.getInterpolation());

    EXPECT_EQ(0., c.getValueAt(0.));
    EXPECT_EQ(5., c.getValueAt(10.));
    EXPECT_EQ(0., c.getValueAt(20.));
    EXPECT_NE(before5, c.getValueAt(5.));
    EXPECT_NE(before15, c.getValueAt(15.));
    // Longer flat handles at the peak keep the curve nearer the peak for longer.
    EXPECT_GT(c.getValueAt(5.), before5);
    EXPECT_GT(c.getIntegrateFromTo(0., 20.), integralBefore);
    EXPECT_NEAR(0., c.getDerivativeAt(10.), 1e-9);

    // Only the weights changed, so only they can have moved the hash.
    EXPECT_NE(hashBefore, curveHash(c));
    c.setKeyFrameTangents(0., 0., Interpolation::kDefaultTangentWeight, Interpolation::kDefaultTangentWeight, 1);
    EXPECT_EQ(hashBefore, curveHash(c));
    EXPECT_EQ(before5, c.getValueAt(5.));
    EXPECT_EQ(before15, c.getValueAt(15.));
}

TEST(Curve, LeavingFreeResetsWeights)
{
    Curve c;
    addFreeKeys(c);
    c.setKeyFrameTangents(0., 0., 0.6, 0.2, 1);

    const KeyFrame smooth = c.setKeyFrameInterpolation(eKeyframeTypeSmooth, 1);
    EXPECT_EQ(Interpolation::kDefaultTangentWeight, smooth.getLeftWeight());
    EXPECT_EQ(Interpolation::kDefaultTangentWeight, smooth.getRightWeight());

    // Weights given to a key that is not Free or Broken do not hold.
    const KeyFrame stillSmooth = c.setKeyFrameTangents(0., 0., 0.6, 0.2, 1);
    EXPECT_EQ(Interpolation::kDefaultTangentWeight, stillSmooth.getLeftWeight());
    EXPECT_EQ(Interpolation::kDefaultTangentWeight, stillSmooth.getRightWeight());
}

TEST(Curve, CopiesKeepWeights)
{
    Curve c;
    addFreeKeys(c);
    c.setKeyFrameTangents(0., 0., 0.6, 0.2, 1);
    const U64 hash = curveHash(c);

    Curve cloned;
    cloned.clone(c);
    Curve assigned;
    assigned = c;
    Curve copied(c);

    for (const Curve* other : { &cloned, &assigned, &copied }) {
        KeyFrame key;
        ASSERT_TRUE(other->getKeyFrameWithIndex(1, &key));
        EXPECT_EQ(0.6, key.getLeftWeight());
        EXPECT_EQ(0.2, key.getRightWeight());
        EXPECT_EQ(c.getValueAt(5.), other->getValueAt(5.));
        EXPECT_EQ(hash, curveHash(*other));
    }
}

namespace {
const double kOrderTimes[] = { 1., 11., 21., 31., 41., 51. };
const double kOrderValues[] = { 0., 4., 9., 5., 12., 14. };
const int kOrderKeyCount = (int)(sizeof(kOrderTimes) / sizeof(kOrderTimes[0]));

KeyframeTypeEnum
orderKeyInterpolation(int i,
                      KeyframeTypeEnum interp,
                      bool linearAt31)
{
    return (linearAt31 && kOrderTimes[i] == 31.) ? eKeyframeTypeLinear : interp;
}

KeyFrame
orderKey(int i,
         KeyframeTypeEnum interp,
         bool linearAt31)
{
    return KeyFrame(kOrderTimes[i], kOrderValues[i], 0., 0., orderKeyInterpolation(i, interp, linearAt31));
}

void
expectSameCurve(const Curve& expected,
                const Curve& actual,
                const char* what)
{
    SCOPED_TRACE(what);
    ASSERT_EQ(expected.getKeyFramesCount(), actual.getKeyFramesCount());
    for (int i = 0; i < expected.getKeyFramesCount(); ++i) {
        KeyFrame e;
        KeyFrame a;
        ASSERT_TRUE(expected.getKeyFrameWithIndex(i, &e));
        ASSERT_TRUE(actual.getKeyFrameWithIndex(i, &a));
        EXPECT_EQ(e.getTime(), a.getTime());
        EXPECT_EQ(e.getValue(), a.getValue());
        EXPECT_EQ(e.getInterpolation(), a.getInterpolation());
        EXPECT_NEAR(e.getLeftDerivative(), a.getLeftDerivative(), 1e-9) << "key at " << e.getTime();
        EXPECT_NEAR(e.getRightDerivative(), a.getRightDerivative(), 1e-9) << "key at " << e.getTime();
    }
    for (double t = -4.; t <= 56.; t += 0.25) {
        EXPECT_NEAR(expected.getValueAt(t, false), actual.getValueAt(t, false), 1e-9) << "at " << t;
    }
}
} // anon namespace

TEST(CurveTest, SameKeysSameCurveWhateverEditOrder)
{
    const KeyframeTypeEnum interps[] = {
        eKeyframeTypeSmooth, eKeyframeTypeCatmullRom, eKeyframeTypeSmooth, eKeyframeTypeCubic, eKeyframeTypeCubic
    };
    const bool linearAt31[] = { false, false, true, false, true };
    const int variantCount = (int)(sizeof(interps) / sizeof(interps[0]));

    for (int variant = 0; variant < variantCount; ++variant) {
        const KeyframeTypeEnum interp = interps[variant];
        const bool linear = linearAt31[variant];
        SCOPED_TRACE(variant);

        // Stored derivatives are wrong on purpose: they must be recomputed.
        Serialization::CurveSerialization serialization;
        for (int i = kOrderKeyCount - 1; i >= 0; --i) {
            Serialization::KeyFrameSerialization k;
            k.time = kOrderTimes[i];
            k.value = kOrderValues[i];
            k.interpolation = (int)orderKeyInterpolation(i, interp, linear);
            k.leftDerivative = 100.;
            k.rightDerivative = -100.;
            serialization.keyframes.push_back(k);
        }
        Curve reference;
        reference.fromSerialization(serialization);

        {
            Serialization::CurveSerialization saved;
            reference.toSerialization(&saved);
            Curve reloaded;
            reloaded.fromSerialization(saved);
            expectSameCurve(reference, reloaded, "a second full recompute");
        }

        {
            Curve c;
            for (int i = 0; i < kOrderKeyCount; ++i) {
                c.addKeyFrame(orderKey(i, interp, linear));
            }
            expectSameCurve(reference, c, "keys added in time order");
        }

        {
            Curve c;
            for (int i = kOrderKeyCount - 1; i >= 0; --i) {
                c.addKeyFrame(orderKey(i, interp, linear));
            }
            expectSameCurve(reference, c, "keys added in reverse time order");
        }

        {
            Curve c;
            const int order[] = { 3, 0, 5, 2, 1, 4 };
            for (int i = 0; i < kOrderKeyCount; ++i) {
                c.addKeyFrame(orderKey(order[i], interp, linear));
            }
            expectSameCurve(reference, c, "keys added out of order");
        }

        {
            Curve c;
            for (int i = 0; i < kOrderKeyCount; ++i) {
                KeyFrame k = orderKey(i, interp, linear);
                if (kOrderTimes[i] < 40.) {
                    k.setValue(kOrderValues[i] + 3. * (i + 1));
                }
                c.addKeyFrame(k);
            }
            for (int i = 0; i < 4; ++i) {
                c.addKeyFrame(orderKey(i, interp, linear));
            }
            expectSameCurve(reference, c, "keys 1, 11, 21 and 31 replaced in turn");
        }

        {
            Curve c;
            for (int i = 0; i < kOrderKeyCount; ++i) {
                c.addKeyFrame(orderKey(i, interp, linear));
            }
            c.addKeyFrame(KeyFrame(26., 30., 0., 0., interp));
            c.removeKeyFrameWithTime(26.);
            c.removeKeyFrameWithTime(21.);
            c.addKeyFrame(orderKey(2, interp, linear));
            c.removeKeyFrameWithTime(1.);
            c.addKeyFrame(orderKey(0, interp, linear));
            c.removeKeyFrameWithTime(51.);
            c.addKeyFrame(orderKey(5, interp, linear));
            expectSameCurve(reference, c, "keys removed and added again");
        }

        {
            Curve c;
            for (int i = 0; i < kOrderKeyCount; ++i) {
                KeyFrame k = orderKey(i, interp, linear);
                if (kOrderTimes[i] == 11.) {
                    k.setTime(26.);
                } else if (kOrderTimes[i] == 51.) {
                    k.setTime(61.);
                    k.setValue(-7.);
                }
                c.addKeyFrame(k);
            }
            ASSERT_TRUE(c.moveKeyFrameValueAndTime(61., -10., 21., NULL));
            const int index = c.keyFrameIndex(26.);
            ASSERT_EQ(2, index);
            c.setKeyFrameValueAndTime(11., kOrderValues[1], index, NULL);
            expectSameCurve(reference, c, "keys moved past others");
        }

        {
            Curve c;
            for (int i = 0; i < kOrderKeyCount; ++i) {
                KeyFrame k = orderKey(i, interp, linear);
                k.setInterpolation(eKeyframeTypeHorizontal);
                c.addKeyFrame(k);
            }
            for (int i = kOrderKeyCount - 1; i >= 0; --i) {
                c.setKeyFrameInterpolation(orderKeyInterpolation(i, interp, linear), i, NULL);
            }
            expectSameCurve(reference, c, "interpolations set after the keys");
        }
    }
}

namespace {
Curve
referenceCurve(const std::vector<KeyFrame>& keys,
               bool periodic)
{
    Serialization::CurveSerialization serialization;
    for (std::size_t i = 0; i < keys.size(); ++i) {
        Serialization::KeyFrameSerialization k;
        k.time = keys[i].getTime();
        k.value = keys[i].getValue();
        k.interpolation = (int)keys[i].getInterpolation();
        k.leftDerivative = keys[i].getInterpolation() == eKeyframeTypeFree ? keys[i].getLeftDerivative() : 100.;
        k.rightDerivative = keys[i].getInterpolation() == eKeyframeTypeFree ? keys[i].getRightDerivative() : -100.;
        serialization.keyframes.push_back(k);
    }
    Curve c;
    c.setXRange(0., 60.);
    c.setPeriodic(periodic);
    c.fromSerialization(serialization);

    return c;
}

std::vector<KeyFrame>
orderKeys(KeyframeTypeEnum interp,
          int first,
          int last)
{
    std::vector<KeyFrame> keys;
    for (int i = first; i <= last; ++i) {
        keys.push_back(orderKey(i, interp, false));
    }

    return keys;
}
} // anon namespace

TEST(CurveTest, SameCurveWhateverEditPathBeyondKeyAdds)
{
    const KeyframeTypeEnum interps[] = { eKeyframeTypeSmooth, eKeyframeTypeCatmullRom, eKeyframeTypeCubic };
    const int variantCount = (int)(sizeof(interps) / sizeof(interps[0]));

    for (int variant = 0; variant < variantCount; ++variant) {
        const KeyframeTypeEnum interp = interps[variant];
        SCOPED_TRACE(variant);

        {
            Curve c;
            c.setXRange(0., 60.);
            for (int i = 0; i < kOrderKeyCount; ++i) {
                c.addKeyFrame(orderKey(i, interp, false));
            }
            std::list<int> removed;
            c.removeKeyFramesBeforeTime(21., &removed);
            expectSameCurve(referenceCurve(orderKeys(interp, 2, 5), false), c, "keys removed before a time");
        }

        {
            Curve c;
            c.setXRange(0., 60.);
            for (int i = 0; i < kOrderKeyCount; ++i) {
                c.addKeyFrame(orderKey(i, interp, false));
            }
            std::list<int> removed;
            c.removeKeyFramesAfterTime(31., &removed);
            expectSameCurve(referenceCurve(orderKeys(interp, 0, 3), false), c, "keys removed after a time");
        }

        {
            std::vector<KeyFrame> keys = orderKeys(interp, 0, kOrderKeyCount - 1);
            Curve c;
            c.setXRange(0., 60.);
            c.setPeriodic(true);
            for (int i = kOrderKeyCount - 1; i >= 0; --i) {
                c.addKeyFrame(keys[i]);
            }
            expectSameCurve(referenceCurve(keys, true), c, "periodic keys added in reverse time order");

            keys[0].setValue(-6.);
            keys[kOrderKeyCount - 1].setValue(20.);
            c.addKeyFrame(keys[kOrderKeyCount - 1]);
            c.addKeyFrame(keys[0]);
            expectSameCurve(referenceCurve(keys, true), c, "periodic first and last keys replaced");
        }

        {
            Curve c;
            c.setXRange(0., 60.);
            for (int i = 0; i < kOrderKeyCount; ++i) {
                KeyFrame k = orderKey(i, interp, false);
                if (kOrderTimes[i] == 21.) {
                    k.setInterpolation(eKeyframeTypeFree);
                }
                c.addKeyFrame(k);
            }
            c.setKeyFrameLeftDerivative(2.5, 2, NULL);
            c.setKeyFrameRightDerivative(-1.5, 2, NULL);

            std::vector<KeyFrame> keys = orderKeys(interp, 0, kOrderKeyCount - 1);
            KeyFrame freeKey;
            ASSERT_TRUE(c.getKeyFrameWithIndex(2, &freeKey));
            ASSERT_EQ(eKeyframeTypeFree, freeKey.getInterpolation());
            keys[2] = freeKey;
            expectSameCurve(referenceCurve(keys, false), c, "derivatives set on a free key");
        }

        for (int count = 2; count <= 3; ++count) {
            const std::vector<KeyFrame> keys = orderKeys(interp, 0, count - 1);
            Curve forward;
            Curve backward;
            forward.setXRange(0., 60.);
            backward.setXRange(0., 60.);
            for (int i = 0; i < count; ++i) {
                forward.addKeyFrame(keys[i]);
                backward.addKeyFrame(keys[count - 1 - i]);
            }
            const Curve reference = referenceCurve(keys, false);
            expectSameCurve(reference, forward, "short curve built in time order");
            expectSameCurve(reference, backward, "short curve built in reverse time order");
        }
    }
}

namespace {
Curve
curveWithStoredSlopes(const std::vector<KeyFrame>& keys,
                      double storedSlope)
{
    Serialization::CurveSerialization serialization;
    for (std::size_t i = 0; i < keys.size(); ++i) {
        Serialization::KeyFrameSerialization k;
        k.time = keys[i].getTime();
        k.value = keys[i].getValue();
        k.interpolation = (int)keys[i].getInterpolation();
        k.leftDerivative = storedSlope;
        k.rightDerivative = storedSlope;
        serialization.keyframes.push_back(k);
    }
    Curve c;
    c.fromSerialization(serialization);

    return c;
}
} // anon namespace

TEST(CurveTest, CubicRunSlopesIndependentOfStoredSlopes)
{
    for (int variant = 0; variant < 2; ++variant) {
        SCOPED_TRACE(variant);
        std::vector<KeyFrame> keys;
        for (int i = 0; i < kOrderKeyCount; ++i) {
            keys.push_back(orderKey(i, eKeyframeTypeCubic, variant == 1));
        }

        const Curve reference = curveWithStoredSlopes(keys, 0.);
        expectSameCurve(reference, curveWithStoredSlopes(keys, 100.), "reloaded with stored slopes 100");
        expectSameCurve(reference, curveWithStoredSlopes(keys, -100.), "reloaded with stored slopes -100");

        Serialization::CurveSerialization saved;
        reference.toSerialization(&saved);
        Curve reloaded;
        reloaded.fromSerialization(saved);
        expectSameCurve(reference, reloaded, "saved and reloaded");

        Serialization::CurveSerialization savedAgain;
        reloaded.toSerialization(&savedAgain);
        Curve reloadedAgain;
        reloadedAgain.fromSerialization(savedAgain);
        for (int i = 0; i < reference.getKeyFramesCount(); ++i) {
            KeyFrame e;
            KeyFrame a;
            ASSERT_TRUE(reloaded.getKeyFrameWithIndex(i, &e));
            ASSERT_TRUE(reloadedAgain.getKeyFrameWithIndex(i, &a));
            EXPECT_EQ(e.getLeftDerivative(), a.getLeftDerivative()) << "key at " << e.getTime();
            EXPECT_EQ(e.getRightDerivative(), a.getRightDerivative()) << "key at " << e.getTime();
        }
    }
}

TEST(CurveTest, LongCubicRunEditMatchesFullRecompute)
{
    const int count = 200;
    std::vector<KeyFrame> keys;
    for (int i = 0; i < count; ++i) {
        keys.push_back(KeyFrame(1. + 0.25 * i, 5. * std::sin(0.37 * i), 0., 0., eKeyframeTypeCubic));
    }

    Curve c = curveWithStoredSlopes(keys, 0.);
    keys[3].setValue(7.);
    keys[197].setValue(-7.);
    c.addKeyFrame(keys[3]);
    c.addKeyFrame(keys[197]);

    expectSameCurve(curveWithStoredSlopes(keys, 50.), c, "keys 3 and 197 edited");
}

namespace {
void
expectEditPathsMatchReload(std::vector<KeyFrame> keys,
                           bool periodic)
{
    const int count = (int)keys.size();
    std::vector<KeyframeTypeEnum> types;
    for (int i = 0; i < count; ++i) {
        types.push_back(keys[i].getInterpolation());
    }
    const Curve reference = referenceCurve(keys, periodic);

    {
        Curve c;
        c.setXRange(0., 60.);
        c.setPeriodic(periodic);
        for (int i = 0; i < count; ++i) {
            c.addKeyFrame(keys[i]);
        }
        expectSameCurve(reference, c, "keys added in time order");
    }

    {
        Curve c;
        c.setXRange(0., 60.);
        c.setPeriodic(periodic);
        for (int i = count - 1; i >= 0; --i) {
            c.addKeyFrame(keys[i]);
        }
        expectSameCurve(reference, c, "keys added in reverse time order");
    }

    {
        Curve c;
        c.setXRange(0., 60.);
        c.setPeriodic(periodic);
        for (int i = 0; i < count; ++i) {
            c.addKeyFrame(keys[(3 * i + 2) % count]);
        }
        expectSameCurve(reference, c, "keys added out of order");
    }

    {
        Curve c;
        c.setXRange(0., 60.);
        c.setPeriodic(periodic);
        for (int i = 0; i < count; ++i) {
            KeyFrame k = keys[i];
            k.setValue(k.getValue() + 3. * (i + 1));
            c.addKeyFrame(k);
        }
        for (int i = 0; i < count; ++i) {
            c.addKeyFrame(keys[i]);
        }
        expectSameCurve(reference, c, "every key replaced in turn");
    }

    {
        Curve c;
        c.setXRange(0., 60.);
        c.setPeriodic(periodic);
        for (int i = 0; i < count; ++i) {
            c.addKeyFrame(keys[i]);
        }
        for (int i = 0; i < count; i += 2) {
            c.removeKeyFrameWithTime(keys[i].getTime());
        }
        for (int i = 0; i < count; i += 2) {
            c.addKeyFrame(keys[i]);
        }
        expectSameCurve(reference, c, "every other key removed and added again");
    }

    {
        Curve c;
        c.setXRange(0., 60.);
        c.setPeriodic(periodic);
        for (int i = 0; i < count; ++i) {
            KeyFrame k = keys[i];
            k.setInterpolation(eKeyframeTypeHorizontal);
            c.addKeyFrame(k);
        }
        for (int i = count - 1; i >= 0; --i) {
            c.setKeyFrameInterpolation(types[i], i, NULL);
        }
        expectSameCurve(reference, c, "interpolations set after the keys");
    }

    {
        Curve c;
        c.setXRange(0., 60.);
        c.setPeriodic(periodic);
        for (int i = 0; i < count; ++i) {
            KeyFrame k = keys[i];
            if (i == 1) {
                k.setTime(keys[count - 1].getTime() - 1.);
                k.setValue(-7.);
            }
            c.addKeyFrame(k);
        }
        ASSERT_TRUE(c.moveKeyFrameValueAndTime(keys[count - 1].getTime() - 1.,
                                               keys[1].getTime() - keys[count - 1].getTime() + 1.,
                                               keys[1].getValue() + 7.,
                                               NULL));
        expectSameCurve(reference, c, "a key moved back past the others");
    }
}
} // anon namespace

TEST(CurveTest, CubicBesideValueOnlyKeysWhateverEditOrder)
{
    const KeyframeTypeEnum interps[] = {
        eKeyframeTypeSmooth, eKeyframeTypeCubic, eKeyframeTypeCubic, eKeyframeTypeHorizontal,
        eKeyframeTypeCubic, eKeyframeTypeConstant, eKeyframeTypeCubic, eKeyframeTypeCubic,
        eKeyframeTypeCatmullRom, eKeyframeTypeCubic, eKeyframeTypeSmooth
    };
    const double values[] = { 0., 4., 9., 5., 12., 14., 3., 8., -2., 6., 1. };
    const int count = (int)(sizeof(interps) / sizeof(interps[0]));

    std::vector<KeyFrame> keys;
    for (int i = 0; i < count; ++i) {
        keys.push_back(KeyFrame(1. + 5. * i, values[i], 0., 0., interps[i]));
    }
    expectEditPathsMatchReload(keys, false);
}

TEST(CurveTest, PeriodicCubicRunAcrossTheEndWhateverEditOrder)
{
    // The cubic run 44, 50, 56, 2, 8 wraps past the end of the curve, and is short enough that
    // the span refreshed around an edit near the wrap does not cover every keyframe.
    const KeyframeTypeEnum interps[] = {
        eKeyframeTypeCubic, eKeyframeTypeCubic, eKeyframeTypeSmooth, eKeyframeTypeCatmullRom,
        eKeyframeTypeSmooth, eKeyframeTypeHorizontal, eKeyframeTypeLinear, eKeyframeTypeCubic,
        eKeyframeTypeCubic, eKeyframeTypeCubic
    };
    const double values[] = { 0., 4., 9., 5., 12., 14., 3., 8., -2., 6. };
    const int count = (int)(sizeof(interps) / sizeof(interps[0]));

    for (int variant = 0; variant < 2; ++variant) {
        SCOPED_TRACE(variant);
        std::vector<KeyFrame> keys;
        for (int i = 0; i < count; ++i) {
            // With a linear key before it, the run's first keyframe reads the next one's slope.
            const KeyframeTypeEnum interp = (i == 6 && variant == 1) ? eKeyframeTypeSmooth : interps[i];
            keys.push_back(KeyFrame(2. + 6. * i, values[i], 0., 0., interp));
        }
        expectEditPathsMatchReload(keys, true);

        Curve c;
        c.setXRange(0., 60.);
        c.setPeriodic(true);
        for (int i = count - 1; i >= 0; --i) {
            c.addKeyFrame(keys[i]);
        }
        keys[0].setValue(-6.);
        c.addKeyFrame(keys[0]);
        expectSameCurve(referenceCurve(keys, true), c, "first key replaced");
        keys[count - 1].setValue(20.);
        c.addKeyFrame(keys[count - 1]);
        expectSameCurve(referenceCurve(keys, true), c, "last key replaced");
        c.removeKeyFrameWithTime(keys[1].getTime());
        std::vector<KeyFrame> fewer = keys;
        fewer.erase(fewer.begin() + 1);
        expectSameCurve(referenceCurve(fewer, true), c, "key after the wrap removed");
    }
}

TEST(CurveTest, CubicPerTimeCopyMatchesAFullClone)
{
    const int count = 19;
    Curve source;
    for (int i = 0; i < count; ++i) {
        source.addKeyFrame(KeyFrame(1. + 2.5 * i, 5. * std::sin(0.7 * i), 0., 0., eKeyframeTypeCubic));
    }
    Curve copy;
    copy.clone(source);

    // A cubic slope reads the keyframes before it but at most two after it, so only an edit
    // near the head of the run reaches the far end.
    const int nearIndex = 4;
    KeyFrame nearBefore, lastBefore;
    ASSERT_TRUE(source.getKeyFrameWithIndex(nearIndex, &nearBefore));
    ASSERT_TRUE(source.getKeyFrameWithIndex(count - 1, &lastBefore));
    source.addKeyFrame(KeyFrame(1., -4., 0., 0., eKeyframeTypeCubic));
    KeyFrame nearAfter, lastAfter;
    ASSERT_TRUE(source.getKeyFrameWithIndex(nearIndex, &nearAfter));
    ASSERT_TRUE(source.getKeyFrameWithIndex(count - 1, &lastAfter));
    // Otherwise the copy below would match without reaching past the keyframes beside the edit.
    ASSERT_GT(std::abs(nearBefore.getRightDerivative() - nearAfter.getRightDerivative()), 1e-6);
    ASSERT_NE(lastBefore.getLeftDerivative(), lastAfter.getLeftDerivative());

    copy.copyKeyFrameFrom(source, 1.);
    expectSameCurve(source, copy, "after replacing the first keyframe");
    for (int i = 0; i < count; ++i) {
        KeyFrame e;
        KeyFrame a;
        ASSERT_TRUE(source.getKeyFrameWithIndex(i, &e));
        ASSERT_TRUE(copy.getKeyFrameWithIndex(i, &a));
        EXPECT_EQ(e.getLeftDerivative(), a.getLeftDerivative()) << "key at " << e.getTime();
        EXPECT_EQ(e.getRightDerivative(), a.getRightDerivative()) << "key at " << e.getTime();
    }

    const double lastTime = 1. + 2.5 * (count - 1);
    source.addKeyFrame(KeyFrame(lastTime, 9., 0., 0., eKeyframeTypeCubic));
    copy.copyKeyFrameFrom(source, lastTime);
    expectSameCurve(source, copy, "after replacing the last keyframe");

    source.addKeyFrame(KeyFrame(51., 2., 0., 0., eKeyframeTypeCubic));
    copy.copyKeyFrameFrom(source, 51.);
    expectSameCurve(source, copy, "after adding a last keyframe");

    source.removeKeyFrameWithTime(26.);
    copy.copyKeyFrameFrom(source, 26.);
    expectSameCurve(source, copy, "after removing a keyframe mid-run");

    for (int i = 0; i < source.getKeyFramesCount(); ++i) {
        KeyFrame e;
        KeyFrame a;
        ASSERT_TRUE(source.getKeyFrameWithIndex(i, &e));
        ASSERT_TRUE(copy.getKeyFrameWithIndex(i, &a));
        EXPECT_EQ(e.getLeftDerivative(), a.getLeftDerivative()) << "key at " << e.getTime();
        EXPECT_EQ(e.getRightDerivative(), a.getRightDerivative()) << "key at " << e.getTime();
    }
}
