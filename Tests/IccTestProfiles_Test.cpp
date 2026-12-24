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

#include <gtest/gtest.h>

#include <algorithm>
#include <cmath>

#include <lcms2.h>

#include "IccTestProfiles.h"

namespace {

struct Profile {
    cmsHPROFILE handle;

    explicit Profile(const IccTestProfiles::Bytes& bytes)
        : handle(cmsOpenProfileFromMem(bytes.data(), static_cast<cmsUInt32Number>(bytes.size())))
    {
    }

    ~Profile()
    {
        if (handle != nullptr) {
            cmsCloseProfile(handle);
        }
    }

    bool valid() const { return handle != nullptr; }
    bool has(cmsTagSignature tag) const { return cmsIsTag(handle, tag) != 0; }

private:
    Profile(const Profile&);
    Profile& operator=(const Profile&);
};

struct Transform {
    cmsHTRANSFORM handle;

    Transform(cmsHPROFILE in, cmsUInt32Number inFormat, cmsHPROFILE out, cmsUInt32Number outFormat, cmsUInt32Number intent)
        : handle(cmsCreateTransform(in, inFormat, out, outFormat, intent, cmsFLAGS_NOOPTIMIZE))
    {
    }

    ~Transform()
    {
        if (handle != nullptr) {
            cmsDeleteTransform(handle);
        }
    }

private:
    Transform(const Transform&);
    Transform& operator=(const Transform&);
};

IccTestProfiles::Lab
toLab(cmsHPROFILE device, cmsUInt32Number format, const double* in, cmsUInt32Number intent)
{
    cmsHPROFILE lab = cmsCreateLab4Profile(nullptr);
    Transform t(device, format, lab, TYPE_Lab_DBL, intent);
    cmsCloseProfile(lab);
    IccTestProfiles::Lab r = { -1000., 0., 0. };
    if (t.handle != nullptr) {
        double out[3];
        cmsDoTransform(t.handle, in, out, 1);
        r.L = out[0];
        r.a = out[1];
        r.b = out[2];
    }
    return r;
}

bool
fromLab(cmsHPROFILE device, cmsUInt32Number format, const IccTestProfiles::Lab& lab, cmsUInt32Number intent, double* out)
{
    cmsHPROFILE labProfile = cmsCreateLab4Profile(nullptr);
    Transform t(labProfile, TYPE_Lab_DBL, device, format, intent);
    cmsCloseProfile(labProfile);
    if (t.handle == nullptr) {
        return false;
    }
    const double in[3] = { lab.L, lab.a, lab.b };
    cmsDoTransform(t.handle, in, out, 1);
    return true;
}

double
deltaE(const IccTestProfiles::Lab& x, const IccTestProfiles::Lab& y)
{
    return std::sqrt((x.L - y.L) * (x.L - y.L) + (x.a - y.a) * (x.a - y.a) + (x.b - y.b) * (x.b - y.b));
}

void
expectTables(const Profile& p, bool present)
{
    EXPECT_EQ(present, p.has(cmsSigAToB0Tag));
    EXPECT_EQ(present, p.has(cmsSigBToA0Tag));
    EXPECT_EQ(present, p.has(cmsSigAToB1Tag));
    EXPECT_EQ(present, p.has(cmsSigBToA1Tag));
}

void
expectMatrixTags(const Profile& p, bool present)
{
    EXPECT_EQ(present, p.has(cmsSigRedColorantTag));
    EXPECT_EQ(present, p.has(cmsSigGreenColorantTag));
    EXPECT_EQ(present, p.has(cmsSigBlueColorantTag));
    EXPECT_EQ(present, p.has(cmsSigRedTRCTag));
    EXPECT_EQ(present, p.has(cmsSigGreenTRCTag));
    EXPECT_EQ(present, p.has(cmsSigBlueTRCTag));
}

} // namespace

TEST(IccTestProfiles, EveryProfileIsDeterministic)
{
    EXPECT_TRUE(IccTestProfiles::monitorRgb() == IccTestProfiles::monitorRgb());
    EXPECT_TRUE(IccTestProfiles::printerRgbLut() == IccTestProfiles::printerRgbLut());
    EXPECT_TRUE(IccTestProfiles::hybridRgb() == IccTestProfiles::hybridRgb());
    EXPECT_TRUE(IccTestProfiles::cmykOutput() == IccTestProfiles::cmykOutput());
    EXPECT_TRUE(IccTestProfiles::grey() == IccTestProfiles::grey());
    EXPECT_TRUE(IccTestProfiles::matrixWithPcsToDevice() == IccTestProfiles::matrixWithPcsToDevice());
    EXPECT_TRUE(IccTestProfiles::matrixWithFloatTable() == IccTestProfiles::matrixWithFloatTable());
    EXPECT_TRUE(IccTestProfiles::displayLutVersion2() == IccTestProfiles::displayLutVersion2());
    EXPECT_TRUE(IccTestProfiles::outputMatrixVersion2() == IccTestProfiles::outputMatrixVersion2());
    EXPECT_TRUE(IccTestProfiles::printerPerceptualOnly() == IccTestProfiles::printerPerceptualOnly());
    EXPECT_TRUE(IccTestProfiles::cmykWithoutPcsToDevice() == IccTestProfiles::cmykWithoutPcsToDevice());

    const IccTestProfiles::Bytes bytes = IccTestProfiles::printerRgbLut();
    ASSERT_GE(bytes.size(), static_cast<size_t>(128));
    for (size_t i = 84; i < 100; ++i) {
        EXPECT_EQ(0, bytes[i]) << "profile ID byte " << i;
    }
}

TEST(IccTestProfiles, MonitorIsAMatrixProfile)
{
    Profile p(IccTestProfiles::monitorRgb());
    ASSERT_TRUE(p.valid());
    EXPECT_EQ(cmsSigDisplayClass, cmsGetDeviceClass(p.handle));
    EXPECT_EQ(cmsSigRgbData, cmsGetColorSpace(p.handle));
    expectMatrixTags(p, true);
    expectTables(p, false);

    const double white[3] = { 1., 1., 1. };
    const IccTestProfiles::Lab lab = toLab(p.handle, TYPE_RGB_DBL, white, INTENT_RELATIVE_COLORIMETRIC);
    EXPECT_NEAR(100., lab.L, 0.5);
    EXPECT_NEAR(0., lab.a, 1.5);
    EXPECT_NEAR(0., lab.b, 1.5);
}

TEST(IccTestProfiles, PrinterHasTablesAndNoMatrix)
{
    Profile p(IccTestProfiles::printerRgbLut());
    ASSERT_TRUE(p.valid());
    EXPECT_EQ(cmsSigOutputClass, cmsGetDeviceClass(p.handle));
    EXPECT_EQ(cmsSigRgbData, cmsGetColorSpace(p.handle));
    EXPECT_EQ(cmsSigLabData, cmsGetPCS(p.handle));
    expectTables(p, true);
    expectMatrixTags(p, false);
    EXPECT_TRUE(p.has(cmsSigMediaWhitePointTag));
}

TEST(IccTestProfiles, PrinterPaperWhiteAndBlackAreIntended)
{
    const IccTestProfiles::Lab white = IccTestProfiles::printerPaperWhite();
    EXPECT_NEAR(95., white.L, 0.01);
    EXPECT_NEAR(0., white.a, 0.01);
    EXPECT_NEAR(4., white.b, 0.01);
    EXPECT_NEAR(17., IccTestProfiles::printerBlack().L, 0.5);

    Profile p(IccTestProfiles::printerRgbLut());
    ASSERT_TRUE(p.valid());
    const double paper[3] = { 1., 1., 1. };
    const double ink[3] = { 0., 0., 0. };

    const IccTestProfiles::Lab absWhite = toLab(p.handle, TYPE_RGB_DBL, paper, INTENT_ABSOLUTE_COLORIMETRIC);
    EXPECT_LT(deltaE(absWhite, white), 0.7);
    const IccTestProfiles::Lab absBlack = toLab(p.handle, TYPE_RGB_DBL, ink, INTENT_ABSOLUTE_COLORIMETRIC);
    EXPECT_NEAR(17., absBlack.L, 0.7);

    const IccTestProfiles::Lab relWhite = toLab(p.handle, TYPE_RGB_DBL, paper, INTENT_RELATIVE_COLORIMETRIC);
    EXPECT_NEAR(100., relWhite.L, 0.5);
    EXPECT_NEAR(0., relWhite.a, 0.5);
    EXPECT_NEAR(0., relWhite.b, 0.5);
}

TEST(IccTestProfiles, PrinterTablesFollowTheModel)
{
    Profile p(IccTestProfiles::printerRgbLut());
    ASSERT_TRUE(p.valid());
    double worst = 0.;
    for (int r = 0; r <= 4; ++r) {
        for (int g = 0; g <= 4; ++g) {
            for (int b = 0; b <= 4; ++b) {
                const double rgb[3] = { r / 4., g / 4., b / 4. };
                const IccTestProfiles::Lab got = toLab(p.handle, TYPE_RGB_DBL, rgb, INTENT_ABSOLUTE_COLORIMETRIC);
                worst = std::max(worst, deltaE(got, IccTestProfiles::printerModelRgbToLab(rgb[0], rgb[1], rgb[2])));
            }
        }
    }
    EXPECT_LT(worst, 1.0);
}

class PrinterRoundTrip : public ::testing::TestWithParam<cmsUInt32Number> {
};

TEST_P(PrinterRoundTrip, DeviceToLabToDeviceReturns)
{
    const cmsUInt32Number intent = GetParam();
    Profile p(IccTestProfiles::printerRgbLut());
    ASSERT_TRUE(p.valid());
    double worstDevice = 0.;
    double worstLab = 0.;
    int count = 0;
    for (int r = 0; r <= 8; ++r) {
        for (int g = 0; g <= 8; ++g) {
            for (int b = 0; b <= 8; ++b) {
                const double rgb[3] = { 0.02 + 0.96 * r / 8., 0.02 + 0.96 * g / 8., 0.02 + 0.96 * b / 8. };
                const IccTestProfiles::Lab lab = toLab(p.handle, TYPE_RGB_DBL, rgb, intent);
                double back[3];
                ASSERT_TRUE(fromLab(p.handle, TYPE_RGB_DBL, lab, intent, back));
                const IccTestProfiles::Lab again = toLab(p.handle, TYPE_RGB_DBL, back, intent);
                for (int i = 0; i < 3; ++i) {
                    worstDevice = std::max(worstDevice, std::fabs(back[i] - rgb[i]));
                }
                worstLab = std::max(worstLab, deltaE(lab, again));
                ++count;
            }
        }
    }
    EXPECT_EQ(729, count);
    // The worst cases sit beside the gamut surface, where the inverse table clamps.
    EXPECT_LT(worstDevice, 0.1);
    EXPECT_LT(worstLab, 1.2);
}

INSTANTIATE_TEST_CASE_P(Intents, PrinterRoundTrip, ::testing::Values(static_cast<cmsUInt32Number>(INTENT_PERCEPTUAL), static_cast<cmsUInt32Number>(INTENT_RELATIVE_COLORIMETRIC)));

TEST(IccTestProfiles, HybridCarriesBothAndTheyDisagree)
{
    Profile p(IccTestProfiles::hybridRgb());
    ASSERT_TRUE(p.valid());
    EXPECT_EQ(cmsSigRgbData, cmsGetColorSpace(p.handle));
    expectTables(p, true);
    expectMatrixTags(p, true);

    const double rgb[3] = { 0.25, 0.5, 0.75 };
    const IccTestProfiles::Lab viaTables = toLab(p.handle, TYPE_RGB_DBL, rgb, INTENT_RELATIVE_COLORIMETRIC);
    const IccTestProfiles::Lab expected = IccTestProfiles::printerModelRgbToLab(rgb[0], rgb[1], rgb[2]);
    EXPECT_GT(deltaE(viaTables, expected), 0.) << "relative tables hold the paper-relative values";

    // The matrix reading: linear TRC, so the colorants add up directly.
    const cmsCIEXYZ* col[3] = {
        static_cast<const cmsCIEXYZ*>(cmsReadTag(p.handle, cmsSigRedColorantTag)),
        static_cast<const cmsCIEXYZ*>(cmsReadTag(p.handle, cmsSigGreenColorantTag)),
        static_cast<const cmsCIEXYZ*>(cmsReadTag(p.handle, cmsSigBlueColorantTag)),
    };
    ASSERT_TRUE(col[0] != nullptr && col[1] != nullptr && col[2] != nullptr);
    const cmsToneCurve* trc = static_cast<const cmsToneCurve*>(cmsReadTag(p.handle, cmsSigRedTRCTag));
    ASSERT_TRUE(trc != nullptr);
    cmsCIEXYZ xyz = { 0., 0., 0. };
    for (int i = 0; i < 3; ++i) {
        const double lin = cmsEvalToneCurveFloat(trc, static_cast<cmsFloat32Number>(rgb[i]));
        xyz.X += lin * col[i]->X;
        xyz.Y += lin * col[i]->Y;
        xyz.Z += lin * col[i]->Z;
    }
    cmsCIELab matrixLab;
    cmsXYZ2Lab(cmsD50_XYZ(), &matrixLab, &xyz);
    const IccTestProfiles::Lab viaMatrix = { matrixLab.L, matrixLab.a, matrixLab.b };
    EXPECT_GT(deltaE(viaTables, viaMatrix), 15.);
}

TEST(IccTestProfiles, CmykOutputHasTablesOverFourInks)
{
    Profile p(IccTestProfiles::cmykOutput());
    ASSERT_TRUE(p.valid());
    EXPECT_EQ(cmsSigOutputClass, cmsGetDeviceClass(p.handle));
    EXPECT_EQ(cmsSigCmykData, cmsGetColorSpace(p.handle));
    EXPECT_EQ(cmsSigLabData, cmsGetPCS(p.handle));
    expectTables(p, true);
    expectMatrixTags(p, false);

    const double bare[4] = { 0., 0., 0., 0. };
    const double solid[4] = { 100., 100., 100., 100. };
    EXPECT_LT(deltaE(toLab(p.handle, TYPE_CMYK_DBL, bare, INTENT_ABSOLUTE_COLORIMETRIC), IccTestProfiles::printerPaperWhite()), 0.7);
    EXPECT_NEAR(17., toLab(p.handle, TYPE_CMYK_DBL, solid, INTENT_ABSOLUTE_COLORIMETRIC).L, 0.7);
}

TEST(IccTestProfiles, CmykLabToInkToLabReturns)
{
    Profile p(IccTestProfiles::cmykOutput());
    ASSERT_TRUE(p.valid());
    double worst = 0.;
    for (int r = 0; r <= 6; ++r) {
        for (int g = 0; g <= 6; ++g) {
            for (int b = 0; b <= 6; ++b) {
                const IccTestProfiles::Lab lab = IccTestProfiles::printerModelRgbToLab(0.03 + 0.94 * r / 6., 0.03 + 0.94 * g / 6., 0.03 + 0.94 * b / 6.);
                double ink[4];
                ASSERT_TRUE(fromLab(p.handle, TYPE_CMYK_DBL, lab, INTENT_ABSOLUTE_COLORIMETRIC, ink));
                const IccTestProfiles::Lab again = toLab(p.handle, TYPE_CMYK_DBL, ink, INTENT_ABSOLUTE_COLORIMETRIC);
                worst = std::max(worst, deltaE(lab, again));
            }
        }
    }
    EXPECT_LT(worst, 1.5);
}

TEST(IccTestProfiles, GreyIsAGreyProfile)
{
    Profile p(IccTestProfiles::grey());
    ASSERT_TRUE(p.valid());
    EXPECT_EQ(cmsSigDisplayClass, cmsGetDeviceClass(p.handle));
    EXPECT_EQ(cmsSigGrayData, cmsGetColorSpace(p.handle));
    EXPECT_TRUE(p.has(cmsSigGrayTRCTag));
    expectTables(p, false);
    expectMatrixTags(p, false);

    const double mid = 0.5;
    const IccTestProfiles::Lab lab = toLab(p.handle, TYPE_GRAY_DBL, &mid, INTENT_RELATIVE_COLORIMETRIC);
    EXPECT_NEAR(std::pow(0.5, 2.2) > 0.008856 ? 116. * std::cbrt(std::pow(0.5, 2.2)) - 16. : 903.3 * std::pow(0.5, 2.2), lab.L, 0.5);
    EXPECT_NEAR(0., lab.a, 0.5);
    EXPECT_NEAR(0., lab.b, 0.5);
}
