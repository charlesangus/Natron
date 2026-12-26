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
#include <vector>

#include <gtest/gtest.h>

#include "Engine/Nodes/Image/TransformMath.h"
#include "Engine/Nodes/Transform/StillsCropGeometry.h"

NATRON_NAMESPACE_USING

using namespace StillsCropGeometry;

namespace {
const double kTol = 1e-6;

const RectI kLandscape(0, 0, 6000, 4000);
const RectI kPortrait(0, 0, 4000, 6000);

void
mapPoint(const TransformMath::Mat3& m,
         double x,
         double y,
         double* ox,
         double* oy)
{
    const double w = m.m[6] * x + m.m[7] * y + m.m[8];

    *ox = (m.m[0] * x + m.m[1] * y + m.m[2]) / w;
    *oy = (m.m[3] * x + m.m[4] * y + m.m[5]) / w;
}

Params
withOrientation(CropOrientationEnum orientation)
{
    Params p;

    p.orientation = orientation;

    return p;
}

Params
withRotation(double degrees)
{
    Params p;

    p.rotation = degrees;

    return p;
}

void
expectCornersInsideSource(const Result& r)
{
    const double w = r.output.width() * r.par;
    const double h = r.output.height();
    const double corners[4][2] = { { 0., 0. }, { w, 0. }, { w, h }, { 0., h } };

    for (int i = 0; i < 4; ++i) {
        double x;
        double y;
        mapPoint(r.outputToSource, corners[i][0], corners[i][1], &x, &y);
        EXPECT_GE(x, r.source.x1 * r.par - kTol) << "corner " << i;
        EXPECT_LE(x, r.source.x2 * r.par + kTol) << "corner " << i;
        EXPECT_GE(y, r.source.y1 - kTol) << "corner " << i;
        EXPECT_LE(y, r.source.y2 + kTol) << "corner " << i;
    }
}

void
expectInverse(const Result& r)
{
    const double points[3][2] = { { 0., 0. }, { 1234.5, 678.25 }, { -50., 9000. } };

    for (int i = 0; i < 3; ++i) {
        double x;
        double y;
        double bx;
        double by;
        mapPoint(r.sourceToOutput, points[i][0], points[i][1], &x, &y);
        mapPoint(r.outputToSource, x, y, &bx, &by);
        EXPECT_NEAR(points[i][0], bx, 1e-6);
        EXPECT_NEAR(points[i][1], by, 1e-6);
    }
}

void
expectSize(const Result& r,
           int width,
           int height)
{
    EXPECT_EQ(0, r.output.x1);
    EXPECT_EQ(0, r.output.y1);
    EXPECT_EQ(width, r.output.width());
    EXPECT_EQ(height, r.output.height());
}
} // namespace

TEST(StillsCropGeometry, DefaultsAreIdentity)
{
    const RectI sources[3] = { kLandscape, kPortrait, RectI(0, 0, 4001, 2999) };

    for (int i = 0; i < 3; ++i) {
        const Result r = compute(sources[i], 1., Params());
        EXPECT_TRUE(r.identity) << "source " << i;
        expectSize(r, sources[i].width(), sources[i].height());
        EXPECT_TRUE(r.sourceToOutput.isIdentity());
        EXPECT_TRUE(r.outputToSource.isIdentity());
    }

    const Result anamorphic = compute(RectI(0, 0, 1000, 800), 2., Params());
    EXPECT_TRUE(anamorphic.identity);
    expectSize(anamorphic, 1000, 800);

    Params freeAspect;
    freeAspect.aspect = eAspectFree;
    EXPECT_TRUE(compute(kLandscape, 1., freeAspect).identity);

    EXPECT_TRUE(compute(kLandscape, 1., withRotation(360.)).identity);
    EXPECT_FALSE(compute(kLandscape, 1., withRotation(0.5)).identity);

    Params margin;
    margin.marginLeft = 10.;
    EXPECT_FALSE(compute(kLandscape, 1., margin).identity);

    Params portrait;
    portrait.orientation = eOrientationPortrait;
    EXPECT_FALSE(compute(kLandscape, 1., portrait).identity);

    const Result offset = compute(RectI(10, 20, 110, 220), 1., Params());
    EXPECT_FALSE(offset.identity);
    expectSize(offset, 100, 200);
    double x;
    double y;
    mapPoint(offset.sourceToOutput, 10., 20., &x, &y);
    EXPECT_NEAR(0., x, kTol);
    EXPECT_NEAR(0., y, kTol);
}

TEST(StillsCropGeometry, AspectsAndOrientationsOnLandscapeAndPortrait)
{
    struct Case {
        RectI source;
        AspectEnum aspect;
        CropOrientationEnum orientation;
        int width;
        int height;
    };
    const Case cases[] = {
        { kLandscape, eAspectFree, eOrientationAuto, 6000, 4000 },
        { kLandscape, eAspectFree, eOrientationPortrait, 6000, 4000 },
        { kLandscape, eAspectOriginal, eOrientationAuto, 6000, 4000 },
        { kLandscape, eAspectOriginal, eOrientationLandscape, 6000, 4000 },
        { kLandscape, eAspectOriginal, eOrientationPortrait, 2666, 4000 },
        { kLandscape, eAspect1x1, eOrientationAuto, 4000, 4000 },
        { kLandscape, eAspect1x1, eOrientationPortrait, 4000, 4000 },
        { kLandscape, eAspect4x5, eOrientationAuto, 5000, 4000 },
        { kLandscape, eAspect4x5, eOrientationPortrait, 3200, 4000 },
        { kLandscape, eAspect3x2, eOrientationAuto, 6000, 4000 },
        { kLandscape, eAspect3x2, eOrientationLandscape, 6000, 4000 },
        { kLandscape, eAspect3x2, eOrientationPortrait, 2666, 3999 },
        { kLandscape, eAspect16x9, eOrientationAuto, 6000, 3375 },
        { kLandscape, eAspect16x9, eOrientationPortrait, 2250, 4000 },
        { kPortrait, eAspectFree, eOrientationAuto, 4000, 6000 },
        { kPortrait, eAspectOriginal, eOrientationAuto, 4000, 6000 },
        { kPortrait, eAspectOriginal, eOrientationPortrait, 4000, 6000 },
        { kPortrait, eAspectOriginal, eOrientationLandscape, 4000, 2666 },
        { kPortrait, eAspect1x1, eOrientationAuto, 4000, 4000 },
        { kPortrait, eAspect4x5, eOrientationAuto, 4000, 5000 },
        { kPortrait, eAspect4x5, eOrientationLandscape, 4000, 3200 },
        { kPortrait, eAspect3x2, eOrientationAuto, 4000, 6000 },
        { kPortrait, eAspect3x2, eOrientationLandscape, 3999, 2666 },
        { kPortrait, eAspect16x9, eOrientationAuto, 3375, 6000 },
        { kPortrait, eAspect16x9, eOrientationLandscape, 4000, 2250 },
    };

    for (const Case& c : cases) {
        Params p;
        p.aspect = c.aspect;
        p.orientation = c.orientation;
        const Result r = compute(c.source, 1., p);
        SCOPED_TRACE(testing::Message() << "source " << c.source.width() << "x" << c.source.height() << " aspect " << c.aspect << " orientation " << c.orientation);
        expectSize(r, c.width, c.height);
        expectCornersInsideSource(r);
        // An odd trim leaves half a pixel, which goes to one side.
        EXPECT_NEAR((c.source.x1 + c.source.x2) / 2., (r.outputBox.x1 + r.outputBox.x2) / 2., 0.5 + kTol);
        EXPECT_NEAR((c.source.y1 + c.source.y2) / 2., (r.outputBox.y1 + r.outputBox.y2) / 2., 0.5 + kTol);
    }
}

// Without a resampling rotation every output pixel is one source pixel, whatever the margins and
// the aspect trim off.
TEST(StillsCropGeometry, UprightCropsLandOnSourcePixels)
{
    const struct {
        RectI source;
        double par;
        double rotation;
    } cases[] = {
        { RectI(0, 0, 65, 49), 1., 0. },
        { RectI(0, 0, 65, 49), 1., 90. },
        { RectI(0, 0, 65, 49), 1., 180. },
        { RectI(0, 0, 65, 49), 1., -90. },
        { RectI(3, 5, 68, 54), 1., 0. },
        { RectI(3, 5, 68, 54), 1., 90. },
        { RectI(0, 0, 65, 49), 2., 0. },
        { RectI(0, 0, 65, 49), 2., 180. },
    };
    const AspectEnum aspects[] = { eAspectFree, eAspectOriginal, eAspect1x1, eAspect3x2, eAspect16x9 };

    for (const auto& c : cases) {
        for (AspectEnum aspect : aspects) {
            for (bool autoCrop : { true, false }) {
                SCOPED_TRACE(testing::Message() << "source at " << c.source.x1 << " par " << c.par << " rotation " << c.rotation << " aspect " << aspect);
                Params p = withRotation(c.rotation);
                p.aspect = aspect;
                p.autoCrop = autoCrop;
                p.marginLeft = 10.;
                p.marginRight = 7.;
                p.marginTop = 5.;
                p.marginBottom = 11.;
                const Result r = compute(c.source, c.par, p);
                ASSERT_FALSE(r.output.isNull());
                expectCornersInsideSource(r);
                expectInverse(r);
                double x;
                double y;
                mapPoint(r.outputToSource, 0., 0., &x, &y);
                EXPECT_NEAR(std::round(x / c.par), x / c.par, kTol);
                EXPECT_NEAR(std::round(y), y, kTol);
            }
        }
    }

    Params p;
    p.aspect = eAspect3x2;
    p.marginLeft = 10.;
    p.marginRight = 7.;
    p.marginTop = 5.;
    p.marginBottom = 11.;
    const Result r = compute(RectI(0, 0, 65, 49), 1., p);
    expectSize(r, 51, 34);
    EXPECT_NEAR(8., r.outputBox.x1, kTol);
    EXPECT_NEAR(9., r.outputBox.y1, kTol);
}

// The half pixel of an odd trim never takes the crop over an edge of the frame.
TEST(StillsCropGeometry, UprightCropsStayInTheFrame)
{
    for (double margin : { 0., 49.3, 90. }) {
        for (int side = 0; side < 4; ++side) {
            Params p;
            p.aspect = eAspect3x2;
            (side == 0 ? p.marginLeft : (side == 1 ? p.marginRight : (side == 2 ? p.marginTop : p.marginBottom))) = margin;
            SCOPED_TRACE(testing::Message() << "margin " << margin << " on side " << side);
            const Result r = compute(RectI(0, 0, 64, 49), 1., p);
            ASSERT_FALSE(r.output.isNull());
            expectCornersInsideSource(r);
        }
    }
}

TEST(StillsCropGeometry, CustomAspectIgnoresItsOwnOrientation)
{
    Params p;

    p.aspect = eAspectCustom;
    p.customAspectWidth = 2.;
    p.customAspectHeight = 3.;
    EXPECT_NEAR(1.5, resolveAspect(p, kLandscape, 1.), 1e-12);
    p.orientation = eOrientationPortrait;
    EXPECT_NEAR(2. / 3., resolveAspect(p, kLandscape, 1.), 1e-12);

    p.orientation = eOrientationAuto;
    p.customAspectWidth = 7.5;
    p.customAspectHeight = 1.;
    expectSize(compute(kLandscape, 1., p), 6000, 800);
    expectSize(compute(kPortrait, 1., p), 800, 6000);

    p.customAspectWidth = 0.;
    EXPECT_EQ(0., resolveAspect(p, kLandscape, 1.));
}

TEST(StillsCropGeometry, PresetsGiveExactPixelRatios)
{
    const RectI sources[] = { kLandscape, kPortrait, RectI(0, 0, 4000, 4000), RectI(0, 0, 3001, 1999), RectI(0, 0, 1237, 4211) };
    const AspectEnum aspects[] = { eAspect1x1, eAspect4x5, eAspect3x2, eAspect16x9 };
    const int longs[] = { 1, 5, 3, 16 };
    const int shorts[] = { 1, 4, 2, 9 };
    const CropOrientationEnum orientations[] = { eOrientationAuto, eOrientationLandscape, eOrientationPortrait };

    for (const RectI& source : sources) {
        for (int a = 0; a < 4; ++a) {
            for (CropOrientationEnum o : orientations) {
                Params p;
                p.aspect = aspects[a];
                p.orientation = o;
                p.marginLeft = 3.7;
                p.marginTop = 11.;
                const Result r = compute(source, 1., p);
                const int w = r.output.width();
                const int h = r.output.height();
                SCOPED_TRACE(testing::Message() << source.width() << "x" << source.height() << " aspect " << aspects[a] << " orientation " << o << " -> " << w << "x" << h);
                if (resolveLandscape(p, source, 1.)) {
                    EXPECT_EQ(w * shorts[a], h * longs[a]);
                } else {
                    EXPECT_EQ(w * longs[a], h * shorts[a]);
                }
                EXPECT_LE(w, r.marginBox.width() + kTol);
                EXPECT_LE(h, r.marginBox.height() + kTol);
            }
        }
    }

    Params p;
    p.aspect = eAspect3x2;
    expectSize(compute(RectI(0, 0, 4000, 4000), 1., p), 3999, 2666);
}

TEST(StillsCropGeometry, SwapOrientation)
{
    EXPECT_EQ(eOrientationPortrait, swappedOrientation(withOrientation(eOrientationAuto), kLandscape, 1.));
    EXPECT_EQ(eOrientationLandscape, swappedOrientation(withOrientation(eOrientationAuto), kPortrait, 1.));
    EXPECT_EQ(eOrientationPortrait, swappedOrientation(withOrientation(eOrientationLandscape), kPortrait, 1.));
    EXPECT_EQ(eOrientationLandscape, swappedOrientation(withOrientation(eOrientationPortrait), kLandscape, 1.));
    EXPECT_EQ(eOrientationPortrait, swappedOrientation(withOrientation(eOrientationAuto), RectI(0, 0, 100, 100), 1.));
    // Square pixels 600 wide at a pixel aspect ratio of 2 are a landscape picture.
    EXPECT_EQ(eOrientationPortrait, swappedOrientation(withOrientation(eOrientationAuto), RectI(0, 0, 600, 1000), 2.));

    // Auto follows the straightened frame: a quarter turn makes a landscape picture portrait.
    Params turned = withRotation(90.);
    EXPECT_FALSE(resolveLandscape(turned, kLandscape, 1.));
    EXPECT_EQ(eOrientationLandscape, swappedOrientation(turned, kLandscape, 1.));
    turned.autoCrop = false;
    EXPECT_FALSE(resolveLandscape(turned, kLandscape, 1.));
    EXPECT_TRUE(resolveLandscape(withRotation(30.), kLandscape, 1.));
}

TEST(StillsCropGeometry, PixelAspectRatio)
{
    Params p;

    p.aspect = eAspect1x1;
    const Result r = compute(RectI(0, 0, 1000, 1000), 2., p);
    expectSize(r, 500, 1000);
    EXPECT_NEAR(1000., r.outputBox.width(), kTol);
    EXPECT_NEAR(1000., r.outputBox.height(), kTol);

    Params rotated = withRotation(90.);
    rotated.aspect = eAspectFree;
    const Result q = compute(RectI(0, 0, 1000, 1000), 2., rotated);
    expectSize(q, 500, 2000);
    expectCornersInsideSource(q);
}

TEST(StillsCropGeometry, Margins)
{
    Params p;

    p.aspect = eAspectFree;
    p.marginLeft = 10.;
    p.marginTop = 20.;
    Result r = compute(kLandscape, 1., p);
    expectSize(r, 5400, 3200);
    double x;
    double y;
    mapPoint(r.sourceToOutput, 600., 0., &x, &y);
    EXPECT_NEAR(0., x, kTol);
    EXPECT_NEAR(0., y, kTol);
    mapPoint(r.sourceToOutput, 6000., 3200., &x, &y);
    EXPECT_NEAR(5400., x, kTol);
    EXPECT_NEAR(3200., y, kTol);
    expectInverse(r);

    p = Params();
    p.aspect = eAspectFree;
    p.marginRight = 25.;
    p.marginBottom = 50.;
    r = compute(kLandscape, 1., p);
    expectSize(r, 4500, 2000);
    mapPoint(r.outputToSource, 0., 0., &x, &y);
    EXPECT_NEAR(0., x, kTol);
    EXPECT_NEAR(2000., y, kTol);

    p = Params();
    p.aspect = eAspect1x1;
    p.marginLeft = 50.;
    r = compute(kLandscape, 1., p);
    expectSize(r, 3000, 3000);
    EXPECT_NEAR(4500., (r.outputBox.x1 + r.outputBox.x2) / 2., kTol);
}

TEST(StillsCropGeometry, MarginsClamp)
{
    Params p;

    p.aspect = eAspectFree;
    p.marginLeft = 70.;
    p.marginRight = 60.;
    Result r = compute(kLandscape, 1., p);
    expectSize(r, 1, 4000);
    EXPECT_GE(r.outputBox.x1, 0. - kTol);
    EXPECT_LE(r.outputBox.x2, 6000. + kTol);
    expectCornersInsideSource(r);

    p = Params();
    p.aspect = eAspectFree;
    p.marginTop = 100.;
    p.marginBottom = 100.;
    r = compute(kLandscape, 1., p);
    expectSize(r, 6000, 1);

    p = Params();
    p.aspect = eAspectFree;
    p.marginLeft = 150.;
    r = compute(kLandscape, 1., p);
    expectSize(r, 1, 4000);
    EXPECT_NEAR(6000., r.outputBox.x2, kTol);

    p = Params();
    p.aspect = eAspectFree;
    p.marginLeft = -20.;
    p.marginBottom = -5.;
    r = compute(kLandscape, 1., p);
    expectSize(r, 6000, 4000);
    EXPECT_TRUE(r.identity);

    p = Params();
    p.aspect = eAspect16x9;
    p.marginLeft = 100.;
    p.marginTop = 100.;
    r = compute(kLandscape, 1., p);
    EXPECT_GE(r.output.width(), 1);
    EXPECT_GE(r.output.height(), 1);
    expectCornersInsideSource(r);
}

TEST(StillsCropGeometry, AutoCropWorkedExample)
{
    bool flip = true;

    EXPECT_NEAR(0.8873679, autoCropScale(6000., 4000., 5., &flip), kTol);
    EXPECT_FALSE(flip);

    const Result r = compute(kLandscape, 1., withRotation(5.));
    EXPECT_NEAR(0.8873679, r.autoCropScale, kTol);
    EXPECT_FALSE(r.autoCropFlip);
    expectSize(r, 5324, 3549);
    expectCornersInsideSource(r);
    expectInverse(r);
}

TEST(StillsCropGeometry, AutoCropScaleVectors)
{
    bool flip = false;

    EXPECT_NEAR(0.6188022, autoCropScale(6000., 4000., 30., &flip), kTol);
    EXPECT_FALSE(flip);
    EXPECT_NEAR(0.7751847, autoCropScale(6000., 4000., -12., &flip), kTol);
    EXPECT_FALSE(flip);
    EXPECT_NEAR(1., autoCropScale(6000., 4000., 90., &flip), kTol);
    EXPECT_TRUE(flip);
    EXPECT_NEAR(0.7071068, autoCropScale(4000., 4000., 45., &flip), kTol);
    EXPECT_TRUE(flip);
    EXPECT_NEAR(0.8030322, autoCropScale(3000., 2000., 10., &flip), kTol);
    EXPECT_FALSE(flip);
    EXPECT_EQ(1., autoCropScale(6000., 4000., 0., &flip));
    EXPECT_FALSE(flip);
    EXPECT_EQ(autoCropScale(6000., 4000., 17., NULL), autoCropScale(6000., 4000., -17., NULL));
}

TEST(StillsCropGeometry, AutoCropKeepsCornersInsideRotatedSource)
{
    const double rotations[] = { 5., 30., -12., 45., 60., -75., 135., 180. };
    const RectI sources[] = { kLandscape, kPortrait, RectI(0, 0, 4000, 4000) };

    for (const RectI& source : sources) {
        for (double rotation : rotations) {
            for (int variant = 0; variant < 3; ++variant) {
                Params p = withRotation(rotation);
                if (variant == 1) {
                    p.marginLeft = 30.;
                    p.marginBottom = 45.;
                    p.marginTop = 2.;
                } else if (variant == 2) {
                    p.aspect = eAspect16x9;
                    p.orientation = eOrientationPortrait;
                    p.marginRight = 15.;
                }
                SCOPED_TRACE(testing::Message() << source.width() << "x" << source.height() << " at " << rotation << " variant " << variant);
                const Result r = compute(source, 1., p);
                EXPECT_FALSE(r.identity);
                expectCornersInsideSource(r);
                expectInverse(r);
            }
        }
    }
}

TEST(StillsCropGeometry, AutoCropOffUsesTheRotatedBoundingBox)
{
    Params p = withRotation(30.);

    p.aspect = eAspectFree;
    p.autoCrop = false;
    const Result r = compute(kLandscape, 1., p);
    const double c = std::cos(M_PI / 6.);
    const double s = std::sin(M_PI / 6.);
    expectSize(r, static_cast<int>(std::floor(6000. * c + 4000. * s)), static_cast<int>(std::floor(6000. * s + 4000. * c)));
    EXPECT_EQ(1., r.autoCropScale);

    double x;
    double y;
    mapPoint(r.outputToSource, 0., 0., &x, &y);
    EXPECT_TRUE(x < 0. || y < 0. || x > 6000. || y > 4000.);

    Params straight;
    straight.autoCrop = false;
    EXPECT_TRUE(compute(kLandscape, 1., straight).identity);
}

TEST(StillsCropGeometry, QuarterTurnMapsWidthToHeight)
{
    for (int autoCrop = 0; autoCrop < 2; ++autoCrop) {
        Params p = withRotation(90.);
        p.aspect = eAspectFree;
        p.autoCrop = autoCrop != 0;
        Result r = compute(kLandscape, 1., p);
        expectSize(r, 4000, 6000);
        EXPECT_FALSE(r.identity);

        // Counter-clockwise: the source's bottom-left lands on the output's bottom-right and its
        // right-hand middle on the output's top middle.
        double x;
        double y;
        mapPoint(r.sourceToOutput, 0., 0., &x, &y);
        EXPECT_NEAR(4000., x, kTol);
        EXPECT_NEAR(0., y, kTol);
        mapPoint(r.sourceToOutput, 6000., 2000., &x, &y);
        EXPECT_NEAR(2000., x, kTol);
        EXPECT_NEAR(6000., y, kTol);

        p.rotation = -90.;
        r = compute(kLandscape, 1., p);
        expectSize(r, 4000, 6000);
        mapPoint(r.sourceToOutput, 0., 0., &x, &y);
        EXPECT_NEAR(0., x, kTol);
        EXPECT_NEAR(6000., y, kTol);
    }

    // At the defaults Original and Auto follow the turned frame, so the output is portrait.
    for (int autoCrop = 0; autoCrop < 2; ++autoCrop) {
        Params defaults = withRotation(90.);
        defaults.autoCrop = autoCrop != 0;
        const Result r = compute(kLandscape, 1., defaults);
        expectSize(r, 4000, 6000);
        EXPECT_FALSE(r.landscape);
        EXPECT_NEAR(4000. / 6000., r.aspect, 1e-12);
        expectCornersInsideSource(r);
    }

    Params half = withRotation(180.);
    half.aspect = eAspectFree;
    expectSize(compute(kLandscape, 1., half), 6000, 4000);
}

TEST(StillsCropGeometry, StraightenAngle)
{
    const double degrees[] = { 3., 88., -44., 4., 0., -30., 60., 90. };
    const double expected[] = { -3., 2., 44., -4., 0., 30., 30., 0. };

    for (int i = 0; i < 8; ++i) {
        const double a = TransformMath::toRadians(degrees[i]);
        const double dx = 500. * std::cos(a);
        const double dy = 500. * std::sin(a);
        EXPECT_NEAR(expected[i], straightenRotation(100., 200., 100. + dx, 200. + dy), 1e-9) << degrees[i];
        EXPECT_NEAR(expected[i], straightenRotation(100. + dx, 200. + dy, 100., 200.), 1e-9) << degrees[i] << " reversed";
    }
    EXPECT_EQ(0., straightenRotation(5., 5., 5., 5.));
    EXPECT_NEAR(0., straightenRotation(0., 0., 0., -10.), 1e-9);
}

TEST(StillsCropGeometry, StraightenLevelsTheLine)
{
    const double degrees[] = { 3., 88., -44., 12. };

    for (double d : degrees) {
        const double a = TransformMath::toRadians(d);
        Params p = withRotation(straightenRotation(1000., 1500., 1000. + 800. * std::cos(a), 1500. + 800. * std::sin(a)));
        const Result r = compute(kLandscape, 1., p);
        double x0;
        double y0;
        double x1;
        double y1;
        mapPoint(r.sourceToOutput, 1000., 1500., &x0, &y0);
        mapPoint(r.sourceToOutput, 1000. + 800. * std::cos(a), 1500. + 800. * std::sin(a), &x1, &y1);
        const bool level = std::abs(y1 - y0) < 1e-6;
        const bool plumb = std::abs(x1 - x0) < 1e-6;
        EXPECT_TRUE(level || plumb) << d;
    }
}

namespace {
void
expectInsideUnitBox(const GuideLines& g)
{
    for (const GuideSegment& s : g.segments) {
        EXPECT_GE(s.x0, -kTol);
        EXPECT_LE(s.x0, 1. + kTol);
        EXPECT_GE(s.y0, -kTol);
        EXPECT_LE(s.y0, 1. + kTol);
        EXPECT_GE(s.x1, -kTol);
        EXPECT_LE(s.x1, 1. + kTol);
        EXPECT_GE(s.y1, -kTol);
        EXPECT_LE(s.y1, 1. + kTol);
    }
    for (const std::vector<GuidePoint>& curve : g.curves) {
        for (const GuidePoint& p : curve) {
            EXPECT_GE(p.x, 0.);
            EXPECT_LE(p.x, 1.);
            EXPECT_GE(p.y, 0.);
            EXPECT_LE(p.y, 1.);
        }
    }
}

bool
hasVertical(const GuideLines& g,
            double x)
{
    for (const GuideSegment& s : g.segments) {
        if (std::abs(s.x0 - x) < 1e-5 && std::abs(s.x1 - x) < 1e-5) {
            return true;
        }
    }

    return false;
}

bool
hasHorizontal(const GuideLines& g,
              double y)
{
    for (const GuideSegment& s : g.segments) {
        if (std::abs(s.y0 - y) < 1e-5 && std::abs(s.y1 - y) < 1e-5) {
            return true;
        }
    }

    return false;
}
} // namespace

TEST(StillsCropGeometry, GuideLines)
{
    GuideParams p;

    p.type = eGuideNone;
    EXPECT_TRUE(guideLines(p, 600., 400.).segments.empty());

    p.type = eGuideRuleOfThirds;
    GuideLines g = guideLines(p, 600., 400.);
    EXPECT_EQ(4u, g.segments.size());
    EXPECT_TRUE(hasVertical(g, 1. / 3.));
    EXPECT_TRUE(hasVertical(g, 2. / 3.));
    EXPECT_TRUE(hasHorizontal(g, 1. / 3.));
    EXPECT_TRUE(hasHorizontal(g, 2. / 3.));
    p.flip = eGuidesFlipBoth;
    EXPECT_FALSE(guideSupportsFlip(p.type));
    EXPECT_EQ(4u, guideLines(p, 600., 400.).segments.size());
    p.flip = eGuidesFlipNone;

    p.type = eGuideGrid;
    g = guideLines(p, 600., 400.);
    int fine = 0;
    for (const GuideSegment& s : g.segments) {
        fine += s.fine ? 1 : 0;
    }
    EXPECT_EQ(6, static_cast<int>(g.segments.size()) - fine);
    EXPECT_EQ(24, fine);
    EXPECT_TRUE(hasHorizontal(g, 0.25));
    EXPECT_TRUE(hasVertical(g, 0.75));
    p.gridHorizontal = 0;
    p.gridSubdivisions = 0;
    g = guideLines(p, 600., 400.);
    EXPECT_EQ(3u, g.segments.size());
    p.gridHorizontal = 3;
    p.gridSubdivisions = 3;

    p.type = eGuideGoldenSections;
    g = guideLines(p, 600., 400.);
    EXPECT_EQ(4u, g.segments.size());
    EXPECT_TRUE(hasVertical(g, 0.6180340));
    EXPECT_TRUE(hasVertical(g, 0.3819660));
    EXPECT_TRUE(hasHorizontal(g, 0.6180340));
    EXPECT_TRUE(hasHorizontal(g, 0.3819660));

    p.type = eGuideGoldenSpiralSections;
    g = guideLines(p, 600., 400.);
    EXPECT_EQ(7u, g.segments.size());
    EXPECT_TRUE(hasVertical(g, 0.6180340));
    EXPECT_TRUE(hasVertical(g, 0.7639320));
    EXPECT_TRUE(hasVertical(g, 0.7294902));
    p.flip = eGuidesFlipHorizontal;
    g = guideLines(p, 600., 400.);
    EXPECT_TRUE(hasVertical(g, 1. - 0.7639320));
    EXPECT_FALSE(hasVertical(g, 0.7639320));
    p.flip = eGuidesFlipNone;

    p.type = eGuideGoldenSpiral;
    g = guideLines(p, 600., 400.);
    EXPECT_TRUE(g.segments.empty());
    EXPECT_EQ(8u, g.curves.size());
    expectInsideUnitBox(g);
    // The first two arcs meet at the foot of the first golden section.
    EXPECT_NEAR(g.curves[0].front().x, g.curves[1].back().x, 1e-9);
    EXPECT_NEAR(g.curves[0].front().y, g.curves[1].back().y, 1e-9);

    p.type = eGuideGoldenMean;
    g = guideLines(p, 600., 400.);
    EXPECT_EQ(11u, g.segments.size());
    EXPECT_EQ(8u, g.curves.size());

    p.type = eGuidePerspective;
    g = guideLines(p, 600., 400.);
    EXPECT_EQ(16u, g.segments.size());
    expectInsideUnitBox(g);
    for (const GuideSegment& s : g.segments) {
        EXPECT_NEAR(0.5, s.x0, 1e-12);
        EXPECT_NEAR(0.5, s.y0, 1e-12);
        EXPECT_TRUE(std::abs(s.x1) < 1e-9 || std::abs(s.x1 - 1.) < 1e-9 || std::abs(s.y1) < 1e-9 || std::abs(s.y1 - 1.) < 1e-9);
    }

    p.type = eGuideDiagonalMethod;
    g = guideLines(p, 600., 400.);
    ASSERT_EQ(4u, g.segments.size());
    expectInsideUnitBox(g);
    for (const GuideSegment& s : g.segments) {
        EXPECT_NEAR(std::abs((s.x1 - s.x0) * 600.), std::abs((s.y1 - s.y0) * 400.), 1e-9);
    }

    p.type = eGuideHarmoniousTriangles;
    g = guideLines(p, 600., 400.);
    ASSERT_EQ(3u, g.segments.size());
    expectInsideUnitBox(g);
    // The short lines are perpendicular to the diagonal in pixels.
    for (int i = 1; i < 3; ++i) {
        const GuideSegment& s = g.segments[i];
        const double dot = (s.x1 - s.x0) * 600. * 600. + (s.y1 - s.y0) * 400. * -400.;
        EXPECT_NEAR(0., dot, 1e-6);
    }
    g = guideLines(p, 400., 600.);
    expectInsideUnitBox(g);

    p.type = eGuideMetering;
    g = guideLines(p, 600., 400.);
    EXPECT_EQ(49u + 33u + 32u, g.segments.size());
    expectInsideUnitBox(g);
    EXPECT_TRUE(hasVertical(g, 0.5));
    EXPECT_TRUE(hasHorizontal(g, 0.5));
}

namespace {
// The crop a drag of (dx, dy) from the press at start leaves, as the knobs it sets compute it.
Result
dragged(const Result& start,
        const Params& params,
        const BoxDrag& drag,
        double dx,
        double dy)
{
    Params p = params;

    setMarginsFromBox(dragBox(start, params, drag, dx, dy), start.frame, &p);

    return compute(start.source, start.par, p);
}

BoxDrag
resizeDrag(int sideX,
           int sideY)
{
    BoxDrag d;

    d.type = eBoxDragResize;
    d.sideX = sideX;
    d.sideY = sideY;

    return d;
}
} // namespace

TEST(StillsCropGeometry, FreeCornerDragTracksThePen)
{
    Params p;

    p.aspect = eAspectFree;
    const Result start = compute(kLandscape, 1., p);
    const BoxDrag d = resizeDrag(1, 1);
    int lastW = start.output.width();
    int lastH = start.output.height();

    for (int i = 1; i <= 400; ++i) {
        const double dx = -0.37 * i;
        const double dy = -0.23 * i;
        const Result r = dragged(start, p, d, dx, dy);
        EXPECT_NEAR(0., r.outputBox.x1, kTol) << "step " << i;
        EXPECT_NEAR(0., r.outputBox.y1, kTol) << "step " << i;
        EXPECT_LE(std::abs(r.outputBox.x2 - (6000. + dx)), 0.5 + kTol) << "step " << i;
        EXPECT_LE(std::abs(r.outputBox.y2 - (4000. + dy)), 0.5 + kTol) << "step " << i;
        EXPECT_LE(r.output.width(), lastW) << "step " << i;
        EXPECT_LE(r.output.height(), lastH) << "step " << i;
        lastW = r.output.width();
        lastH = r.output.height();
    }
}

TEST(StillsCropGeometry, DragIsMeasuredFromThePress)
{
    Params p;

    p.aspect = eAspectFree;
    p.marginLeft = 10.;
    p.marginTop = 5.;
    const Result start = compute(kLandscape, 1., p);
    const BoxDrag d = resizeDrag(-1, 0);

    const Result direct = dragged(start, p, d, 150., 0.);
    const Result again = dragged(start, p, d, 150., 0.);
    EXPECT_EQ(direct.output.width(), again.output.width());
    EXPECT_NEAR(direct.outputBox.x1, again.outputBox.x1, kTol);
    EXPECT_NEAR(start.outputBox.x1 + 150., direct.outputBox.x1, kTol);
    EXPECT_NEAR(start.outputBox.x2, direct.outputBox.x2, kTol);
    EXPECT_NEAR(start.outputBox.y1, direct.outputBox.y1, kTol);
    EXPECT_NEAR(start.outputBox.y2, direct.outputBox.y2, kTol);

    const Result back = dragged(start, p, d, 0., 0.);
    EXPECT_EQ(start.output.width(), back.output.width());
    EXPECT_EQ(start.output.height(), back.output.height());
    EXPECT_NEAR(start.outputBox.x1, back.outputBox.x1, kTol);
    EXPECT_NEAR(start.outputBox.y1, back.outputBox.y1, kTol);
}

TEST(StillsCropGeometry, LockedPresetCornerDragKeepsTheFixedCorner)
{
    Params p;

    p.aspect = eAspect16x9;
    const Result start = compute(kLandscape, 1., p);
    ASSERT_EQ(6000, start.output.width());
    ASSERT_EQ(3375, start.output.height());
    const BoxDrag d = resizeDrag(1, 1);
    int lastW = start.output.width();

    // Along the ratio, so the corner the pen holds can follow it exactly.
    for (int i = 1; i <= 600; ++i) {
        const double t = 0.25 * i;
        const Result r = dragged(start, p, d, -16. * t, -9. * t);
        EXPECT_NEAR(start.outputBox.x1, r.outputBox.x1, kTol) << "step " << i;
        EXPECT_NEAR(start.outputBox.y1, r.outputBox.y1, kTol) << "step " << i;
        EXPECT_EQ(r.output.width() * 9, r.output.height() * 16) << "step " << i;
        EXPECT_LE(std::abs(r.outputBox.x2 - (start.outputBox.x2 - 16. * t)), 8. + kTol) << "step " << i;
        EXPECT_LE(r.output.width(), lastW) << "step " << i;
        lastW = r.output.width();
    }
}

TEST(StillsCropGeometry, LockedEdgeDragKeepsTheOppositeEdgeAndTheCentre)
{
    Params p;

    p.aspect = eAspect3x2;
    p.marginLeft = 20.;
    p.marginRight = 10.;
    p.marginBottom = 10.;
    const Result start = compute(kLandscape, 1., p);
    const double centreY = (start.outputBox.y1 + start.outputBox.y2) / 2.;
    const BoxDrag d = resizeDrag(1, 0);
    int lastW = start.output.width();

    for (int i = 1; i <= 300; ++i) {
        const Result r = dragged(start, p, d, -1.1 * i, 0.3 * i);
        EXPECT_NEAR(start.outputBox.x1, r.outputBox.x1, kTol) << "step " << i;
        EXPECT_LE(std::abs((r.outputBox.y1 + r.outputBox.y2) / 2. - centreY), 0.5 + kTol) << "step " << i;
        EXPECT_EQ(r.output.width() * 2, r.output.height() * 3) << "step " << i;
        EXPECT_LE(r.output.width(), lastW) << "step " << i;
        lastW = r.output.width();
    }
}

TEST(StillsCropGeometry, RotatedDragKeepsTheFixedSidesStill)
{
    Params p;

    p.aspect = eAspectFree;
    p.rotation = 4.;
    const Result start = compute(kLandscape, 1., p);
    const BoxDrag d = resizeDrag(-1, 1);
    double lastW = start.outputBox.width();

    for (int i = 1; i <= 200; ++i) {
        const Result r = dragged(start, p, d, 0.7 * i, -0.4 * i);
        EXPECT_NEAR(start.outputBox.x2, r.outputBox.x2, kTol) << "step " << i;
        EXPECT_NEAR(start.outputBox.y1, r.outputBox.y1, kTol) << "step " << i;
        EXPECT_LE(r.outputBox.width(), lastW + kTol) << "step " << i;
        lastW = r.outputBox.width();
        expectCornersInsideSource(r);
    }
}

TEST(StillsCropGeometry, ResizeDragStaysInTheFrame)
{
    Params p;

    p.aspect = eAspectFree;
    p.marginRight = 20.;
    p.marginTop = 20.;
    Result start = compute(kLandscape, 1., p);
    BoxDrag d = resizeDrag(1, 1);
    Result r = dragged(start, p, d, 10000., 10000.);
    expectSize(r, 6000, 4000);

    r = dragged(start, p, d, -10000., -10000.);
    EXPECT_NEAR(0., r.outputBox.x1, kTol);
    EXPECT_NEAR(0., r.outputBox.y1, kTol);
    EXPECT_EQ(60, r.output.width());
    EXPECT_EQ(40, r.output.height());

    p = Params();
    p.aspect = eAspect16x9;
    p.marginLeft = 30.;
    start = compute(kLandscape, 1., p);
    r = dragged(start, p, d, 10000., 10000.);
    EXPECT_NEAR(start.outputBox.x1, r.outputBox.x1, kTol);
    EXPECT_NEAR(start.outputBox.y1, r.outputBox.y1, kTol);
    EXPECT_LE(r.outputBox.x2, 6000. + kTol);
    EXPECT_LE(r.outputBox.y2, 4000. + kTol);
    EXPECT_EQ(r.output.width() * 9, r.output.height() * 16);

    d = resizeDrag(1, 1);
    d.centred = true;
    p = Params();
    p.aspect = eAspectFree;
    p.marginLeft = 25.;
    p.marginRight = 25.;
    p.marginTop = 25.;
    p.marginBottom = 25.;
    start = compute(kLandscape, 1., p);
    r = dragged(start, p, d, 300., 0.);
    EXPECT_NEAR(3000., (r.outputBox.x1 + r.outputBox.x2) / 2., 0.5 + kTol);
    EXPECT_NEAR(2000., (r.outputBox.y1 + r.outputBox.y2) / 2., 0.5 + kTol);
    EXPECT_EQ(3600, r.output.width());
    EXPECT_EQ(2400, r.output.height());
}

TEST(StillsCropGeometry, MoveDragIsMeasuredFromThePressAndStaysInside)
{
    Params p;

    p.aspect = eAspectFree;
    p.marginLeft = 25.;
    p.marginRight = 25.;
    const Result start = compute(kLandscape, 1., p);
    BoxDrag d;
    d.type = eBoxDragMove;

    Result r = dragged(start, p, d, 400., 50.);
    EXPECT_NEAR(1900., r.outputBox.x1, kTol);
    EXPECT_EQ(3000, r.output.width());
    EXPECT_EQ(4000, r.output.height());

    r = dragged(start, p, d, 5000., 0.);
    EXPECT_NEAR(6000., r.outputBox.x2, kTol);
    EXPECT_EQ(3000, r.output.width());

    d.keepX = true;
    r = dragged(start, p, d, 400., 0.);
    EXPECT_NEAR(start.outputBox.x1, r.outputBox.x1, kTol);
}

TEST(StillsCropGeometry, FrameMatricesAreTheRotationAlone)
{
    Params p;

    p.rotation = 7.;
    p.marginLeft = 10.;
    const Result r = compute(kLandscape, 1., p);
    EXPECT_FALSE(r.unrotated);
    double x;
    double y;
    mapPoint(r.sourceToFrame, 3000., 2000., &x, &y);
    EXPECT_NEAR(3000., x, kTol);
    EXPECT_NEAR(2000., y, kTol);
    double ox;
    double oy;
    double fx;
    double fy;
    mapPoint(r.sourceToOutput, 1234., 567., &ox, &oy);
    mapPoint(r.sourceToFrame, 1234., 567., &fx, &fy);
    EXPECT_NEAR(ox + r.outputBox.x1, fx, 1e-6);
    EXPECT_NEAR(oy + r.outputBox.y1, fy, 1e-6);
    mapPoint(r.frameToSource, fx, fy, &x, &y);
    EXPECT_NEAR(1234., x, 1e-6);
    EXPECT_NEAR(567., y, 1e-6);

    EXPECT_TRUE(compute(kLandscape, 1., Params()).unrotated);
}
