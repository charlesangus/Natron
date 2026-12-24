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

#include <gtest/gtest.h>

#include <algorithm>
#include <cmath>
#include <cstddef>

#include <lcms2.h>

#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QTemporaryDir>

#include "Engine/Icc/IccProfile.h"
#include "IccTestProfiles.h"

NATRON_NAMESPACE_USING

namespace {

typedef IccTestProfiles::Bytes Bytes;

IccProfile::Ptr
load(const Bytes& bytes, const QString& name = QStringLiteral("test.icc"))
{
    QString error;
    IccProfile::Ptr p = IccProfile::fromBytes(bytes, name, &error);
    EXPECT_TRUE(error.isEmpty()) << error.toStdString();
    return p;
}

bool
writeFile(const QString& path, const Bytes& bytes)
{
    QFile f(path);
    if (!f.open(QIODevice::WriteOnly)) {
        return false;
    }
    return f.write(reinterpret_cast<const char*>(bytes.data()), static_cast<qint64>(bytes.size())) == static_cast<qint64>(bytes.size());
}

double
deltaE(const IccProfile::Lab& x, const IccTestProfiles::Lab& y)
{
    return std::sqrt((x.L - y.L) * (x.L - y.L) + (x.a - y.a) * (x.a - y.a) + (x.b - y.b) * (x.b - y.b));
}

struct Handle {
    cmsHPROFILE h;
    explicit Handle(const IccProfile& p)
        : h(cmsOpenProfileFromMem(p.bytes().data(), static_cast<cmsUInt32Number>(p.bytes().size())))
    {
    }
    ~Handle()
    {
        if (h != nullptr) {
            cmsCloseProfile(h);
        }
    }

private:
    Handle(const Handle&);
    Handle& operator=(const Handle&);
};

} // namespace

TEST(IccProfile, MonitorIsMatrix)
{
    const IccProfile::Ptr p = load(IccTestProfiles::monitorRgb());
    ASSERT_TRUE(p.get() != nullptr);
    EXPECT_EQ(IccProfile::eKindMatrix, p->kind());
    EXPECT_EQ(IccProfile::eClassDisplay, p->deviceClass());
    EXPECT_EQ(IccProfile::eSpaceRgb, p->colorSpace());
    EXPECT_EQ(IccProfile::ePcsXyz, p->connectionSpace());
    EXPECT_TRUE(p->isRgb());
    EXPECT_TRUE(p->canProof());
    EXPECT_FALSE(p->isProofOnly());
    EXPECT_FALSE(p->hasTable(1, true));
    EXPECT_FALSE(p->paperSimulationVisible());
    EXPECT_TRUE(p->unsupportedReason().isEmpty());
}

TEST(IccProfile, PrinterIsLutWithTables)
{
    const IccProfile::Ptr p = load(IccTestProfiles::printerRgbLut());
    ASSERT_TRUE(p.get() != nullptr);
    EXPECT_EQ(IccProfile::eKindLut, p->kind());
    EXPECT_EQ(IccProfile::eClassOutput, p->deviceClass());
    EXPECT_EQ(IccProfile::ePcsLab, p->connectionSpace());
    EXPECT_TRUE(p->isRgb());
    EXPECT_FALSE(p->isProofOnly());
    EXPECT_TRUE(p->hasTable(0, true));
    EXPECT_TRUE(p->hasTable(0, false));
    EXPECT_TRUE(p->hasTable(1, true));
    EXPECT_TRUE(p->hasTable(1, false));
    EXPECT_FALSE(p->hasTable(2, true));
    EXPECT_TRUE(p->hasTable(3, true));
    EXPECT_TRUE(p->hasTable(3, false));
    EXPECT_FALSE(p->hasTable(4, true));
    EXPECT_FALSE(p->hasTable(-1, true));
}

TEST(IccProfile, PrinterPaperAndBlackMatchTheModel)
{
    const IccProfile::Ptr p = load(IccTestProfiles::printerRgbLut());
    ASSERT_TRUE(p.get() != nullptr);
    EXPECT_LT(deltaE(p->paperWhite(), IccTestProfiles::printerPaperWhite()), 1.0);
    EXPECT_LT(deltaE(p->black(), IccTestProfiles::printerBlack()), 1.5);
    EXPECT_TRUE(p->hasBlack());
    EXPECT_FALSE(p->whiteIsD50());
    EXPECT_TRUE(p->paperSimulationVisible());
}

TEST(IccProfile, HybridIsNotMatrixOrLut)
{
    const IccProfile::Ptr p = load(IccTestProfiles::hybridRgb());
    ASSERT_TRUE(p.get() != nullptr);
    EXPECT_EQ(IccProfile::eKindHybrid, p->kind());
    EXPECT_TRUE(p->isRgb());
    EXPECT_TRUE(p->hasTable(1, true));
}

TEST(IccProfile, CmykIsProofOnly)
{
    const IccProfile::Ptr p = load(IccTestProfiles::cmykOutput());
    ASSERT_TRUE(p.get() != nullptr);
    EXPECT_EQ(IccProfile::eKindLut, p->kind());
    EXPECT_EQ(IccProfile::eSpaceCmyk, p->colorSpace());
    EXPECT_FALSE(p->isRgb());
    EXPECT_TRUE(p->isProofOnly());
    EXPECT_TRUE(p->canProof());
    EXPECT_TRUE(p->hasBlack());
}

TEST(IccProfile, GreyIsUnsupportedWithReason)
{
    const IccProfile::Ptr p = load(IccTestProfiles::grey());
    ASSERT_TRUE(p.get() != nullptr);
    EXPECT_EQ(IccProfile::eKindUnsupported, p->kind());
    EXPECT_EQ(IccProfile::eSpaceGray, p->colorSpace());
    EXPECT_FALSE(p->isRgb());
    EXPECT_FALSE(p->canProof());
    EXPECT_TRUE(p->unsupportedReason().contains(QLatin1String("grey")));
}

TEST(IccProfile, HashFollowsContentNotPath)
{
    const Bytes monitor = IccTestProfiles::monitorRgb();
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const QString a = dir.filePath(QStringLiteral("a.icc"));
    const QString b = dir.filePath(QStringLiteral("b.icm"));
    ASSERT_TRUE(writeFile(a, monitor));
    ASSERT_TRUE(writeFile(b, monitor));

    QString error;
    const IccProfile::Ptr pa = IccProfile::fromFile(a, &error);
    const IccProfile::Ptr pb = IccProfile::fromFile(b, &error);
    const IccProfile::Ptr pm = IccProfile::fromBytes(monitor, QStringLiteral("memory"), &error);
    ASSERT_TRUE(pa.get() != nullptr);
    ASSERT_TRUE(pb.get() != nullptr);
    ASSERT_TRUE(pm.get() != nullptr);
    EXPECT_EQ(pa->sha256(), pb->sha256());
    EXPECT_EQ(pa->sha256(), pm->sha256());
    EXPECT_EQ(32, pa->sha256().size());
    EXPECT_EQ(QCryptographicHash::hash(QByteArray(reinterpret_cast<const char*>(monitor.data()), static_cast<qsizetype>(monitor.size())), QCryptographicHash::Sha256), pa->sha256());
    EXPECT_EQ(a, pa->name());

    ASSERT_TRUE(writeFile(a, IccTestProfiles::printerRgbLut()));
    const IccProfile::Ptr replaced = IccProfile::fromFile(a, &error);
    ASSERT_TRUE(replaced.get() != nullptr);
    EXPECT_NE(pa->sha256(), replaced->sha256());
    EXPECT_EQ(IccProfile::eKindLut, replaced->kind());
}

TEST(IccProfile, EmptyAndTruncatedFilesNameTheFile)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const Bytes full = IccTestProfiles::printerRgbLut();
    const size_t lengths[] = { 0, 1, 40, 127, 128, 131, 200, full.size() / 2, full.size() - 1 };
    for (size_t i = 0; i < sizeof(lengths) / sizeof(lengths[0]); ++i) {
        const QString path = dir.filePath(QStringLiteral("cut%1.icc").arg(lengths[i]));
        ASSERT_TRUE(writeFile(path, Bytes(full.begin(), full.begin() + static_cast<std::ptrdiff_t>(lengths[i]))));
        QString error;
        const IccProfile::Ptr p = IccProfile::fromFile(path, &error);
        EXPECT_TRUE(p.get() == nullptr) << "length " << lengths[i];
        EXPECT_TRUE(error.contains(path)) << "length " << lengths[i] << ": " << error.toStdString();
    }
}

TEST(IccProfile, MissingFileNamesTheFile)
{
    QString error;
    const QString path = QStringLiteral("/nonexistent/dir/missing.icc");
    EXPECT_TRUE(IccProfile::fromFile(path, &error).get() == nullptr);
    EXPECT_TRUE(error.contains(path));
}

TEST(IccProfile, GarbageIsRefused)
{
    Bytes junk(4096, 0x5a);
    QString error;
    EXPECT_TRUE(IccProfile::fromBytes(junk, QStringLiteral("junk.icc"), &error).get() == nullptr);
    EXPECT_TRUE(error.contains(QLatin1String("junk.icc")));
}

TEST(IccProfile, CorruptTagDirectoryNeverCrashes)
{
    const Bytes full = IccTestProfiles::hybridRgb();
    const unsigned tagCount = (full[128] << 24) | (full[129] << 16) | (full[130] << 8) | full[131];
    ASSERT_LT(tagCount, 64u);
    const unsigned values[] = { 0xfffffff0u, 0x00000000u, 0x00000001u };
    for (unsigned tag = 0; tag < tagCount; ++tag) {
        for (int field = 0; field < 2; ++field) {
            for (size_t v = 0; v < sizeof(values) / sizeof(values[0]); ++v) {
                Bytes bad = full;
                const size_t at = 132 + tag * 12 + 4 + field * 4;
                bad[at] = static_cast<unsigned char>(values[v] >> 24);
                bad[at + 1] = static_cast<unsigned char>(values[v] >> 16);
                bad[at + 2] = static_cast<unsigned char>(values[v] >> 8);
                bad[at + 3] = static_cast<unsigned char>(values[v]);
                QString error;
                const IccProfile::Ptr p = IccProfile::fromBytes(bad, QStringLiteral("bad.icc"), &error);
                EXPECT_TRUE(p.get() != nullptr || error.contains(QLatin1String("bad.icc")));
            }
        }
    }
}

TEST(IccProfile, OversizedDescriptionIsLeftOut)
{
    const IccProfile::Ptr fits = load(IccTestProfiles::monitorWithDescription(1000));
    ASSERT_TRUE(fits.get() != nullptr);
    EXPECT_EQ(1000, fits->description().size());
    const std::size_t lengths[] = { 1025, 100000 };
    for (const std::size_t length : lengths) {
        const IccProfile::Ptr p = load(IccTestProfiles::monitorWithDescription(length));
        ASSERT_TRUE(p.get() != nullptr) << length;
        EXPECT_EQ(IccProfile::eKindMatrix, p->kind()) << length;
        EXPECT_TRUE(p->description().isEmpty()) << length << ": " << p->description().size();
    }
}

TEST(IccProfile, AnyTableBesideAMatrixIsHybrid)
{
    const IccProfile::Ptr inverse = load(IccTestProfiles::matrixWithPcsToDevice());
    ASSERT_TRUE(inverse.get() != nullptr);
    EXPECT_EQ(IccProfile::eKindHybrid, inverse->kind());
    EXPECT_FALSE(inverse->hasTable(0, true));
    EXPECT_TRUE(inverse->hasTable(0, false));

    const IccProfile::Ptr floating = load(IccTestProfiles::matrixWithFloatTable());
    ASSERT_TRUE(floating.get() != nullptr);
    EXPECT_EQ(IccProfile::eKindHybrid, floating->kind());
    EXPECT_TRUE(floating->hasTable(0, true));
    EXPECT_FALSE(floating->hasTable(0, false));
}

TEST(IccProfile, ADamagedFloatTableFailsTheLoad)
{
    Bytes bytes = IccTestProfiles::matrixWithFloatTable();
    const char element[] = "matf";
    const Bytes::iterator at = std::search(bytes.begin(), bytes.end(), element, element + 4);
    ASSERT_TRUE(at != bytes.end());
    *at = 'x';
    QString error;
    EXPECT_TRUE(IccProfile::fromBytes(bytes, QStringLiteral("float.icc"), &error).get() == nullptr);
    EXPECT_TRUE(error.contains(QLatin1String("float.icc"))) << error.toStdString();
    EXPECT_TRUE(error.contains(QLatin1String("D2B0"))) << error.toStdString();
}

namespace {

// How far the profile's white moves, in dE76, between relative and absolute colorimetric in lcms2.
double
absoluteShiftOfWhite(const IccProfile& profile)
{
    Handle h(profile);
    cmsHPROFILE lab = cmsCreateLab4Profile(nullptr);
    const double white[3] = { 1., 1., 1. };
    double out[2][3] = { { 0., 0., 0. }, { 0., 0., 0. } };
    const cmsUInt32Number intents[2] = { INTENT_RELATIVE_COLORIMETRIC, INTENT_ABSOLUTE_COLORIMETRIC };
    for (int i = 0; i < 2; ++i) {
        const cmsHTRANSFORM t = cmsCreateTransform(h.h, TYPE_RGB_DBL, lab, TYPE_Lab_DBL, intents[i], cmsFLAGS_NOOPTIMIZE);
        EXPECT_TRUE(t != nullptr);
        if (t != nullptr) {
            cmsDoTransform(t, white, out[i], 1);
            cmsDeleteTransform(t);
        }
    }
    cmsCloseProfile(lab);
    return std::sqrt((out[0][0] - out[1][0]) * (out[0][0] - out[1][0]) + (out[0][1] - out[1][1]) * (out[0][1] - out[1][1]) + (out[0][2] - out[1][2]) * (out[0][2] - out[1][2]));
}

} // namespace

TEST(IccProfile, PaperSimulationIsVisibleWhenAbsoluteColorimetricMovesWhite)
{
    const struct {
        const char* name;
        Bytes bytes;
        bool visible;
    } cases[] = {
        { "monitor", IccTestProfiles::monitorRgb(), false },
        { "printer", IccTestProfiles::printerRgbLut(), true },
        { "version 2 display tables", IccTestProfiles::displayLutVersion2(), false },
        { "version 2 output matrix", IccTestProfiles::outputMatrixVersion2(), true },
        { "perceptual only", IccTestProfiles::printerPerceptualOnly(), true },
    };
    for (const auto& c : cases) {
        const IccProfile::Ptr p = load(c.bytes);
        ASSERT_TRUE(p.get() != nullptr) << c.name;
        EXPECT_EQ(c.visible, p->paperSimulationVisible()) << c.name;
        EXPECT_EQ(!c.visible, p->whiteIsD50()) << c.name;
        const double shift = absoluteShiftOfWhite(*p);
        EXPECT_EQ(c.visible, shift > 0.5) << c.name << ": " << shift;
    }
}

TEST(IccProfile, APrinterWithoutARelativeTableTakesThePerceptualBlack)
{
    const IccProfile::Ptr p = load(IccTestProfiles::printerPerceptualOnly());
    ASSERT_TRUE(p.get() != nullptr);
    EXPECT_EQ(IccProfile::eKindLut, p->kind());
    EXPECT_FALSE(p->hasTable(1, true));
    EXPECT_TRUE(p->hasBlack());
    EXPECT_NEAR(3., p->black().L, 0.5);
}

TEST(IccProfile, CmykWithoutPcsToDeviceTablesIsUnsupported)
{
    const IccProfile::Ptr p = load(IccTestProfiles::cmykWithoutPcsToDevice());
    ASSERT_TRUE(p.get() != nullptr);
    EXPECT_EQ(IccProfile::eKindUnsupported, p->kind());
    EXPECT_FALSE(p->isProofOnly());
    EXPECT_FALSE(p->canProof());
    EXPECT_TRUE(p->unsupportedReason().contains(QLatin1String("both directions"))) << p->unsupportedReason().toStdString();
}

namespace {

struct BuiltinCase {
    IccProfile::Builtin which;
    double colorants[3][3];
    double gamma;
    double linearCut;
};

class BuiltinProfiles : public ::testing::TestWithParam<int> {
};

const BuiltinCase kCases[] = {
    { IccProfile::eBuiltinSRGB, { { 0.4360, 0.2225, 0.0139 }, { 0.3851, 0.7169, 0.0971 }, { 0.1431, 0.0606, 0.7141 } }, 0., 0.04045 },
    { IccProfile::eBuiltinAdobeRgb, { { 0.6097, 0.3111, 0.0195 }, { 0.2053, 0.6257, 0.0609 }, { 0.1492, 0.0632, 0.7447 } }, 563. / 256., 0. },
    { IccProfile::eBuiltinDisplayP3, { { 0.5151, 0.2412, -0.0011 }, { 0.2920, 0.6922, 0.0419 }, { 0.1571, 0.0666, 0.7841 } }, 0., 0.04045 },
};

double
srgbToLinear(double v)
{
    return v <= 0.04045 ? v / 12.92 : std::pow((v + 0.055) / 1.055, 2.4);
}

} // namespace

TEST_P(BuiltinProfiles, PrimariesAndCurvesMatchTheStandard)
{
    const BuiltinCase& c = kCases[GetParam()];
    const IccProfile::Ptr p = IccProfile::builtin(c.which);
    ASSERT_TRUE(p.get() != nullptr);
    EXPECT_EQ(IccProfile::eKindMatrix, p->kind());
    EXPECT_TRUE(p->isRgb());
    EXPECT_EQ(IccProfile::eSpaceRgb, p->colorSpace());
    EXPECT_LE(p->bytes().size(), 736u);
    EXPECT_FALSE(p->description().isEmpty());
    EXPECT_TRUE(p->whiteIsD50());
    EXPECT_FALSE(p->hasBlack());
    EXPECT_FALSE(p->paperSimulationVisible());

    Handle h(*p);
    ASSERT_TRUE(h.h != nullptr);
    const cmsTagSignature colorants[3] = { cmsSigRedColorantTag, cmsSigGreenColorantTag, cmsSigBlueColorantTag };
    const cmsTagSignature curves[3] = { cmsSigRedTRCTag, cmsSigGreenTRCTag, cmsSigBlueTRCTag };
    for (int i = 0; i < 3; ++i) {
        const cmsCIEXYZ* xyz = static_cast<const cmsCIEXYZ*>(cmsReadTag(h.h, colorants[i]));
        ASSERT_TRUE(xyz != nullptr);
        EXPECT_NEAR(c.colorants[i][0], xyz->X, 0.002);
        EXPECT_NEAR(c.colorants[i][1], xyz->Y, 0.002);
        EXPECT_NEAR(c.colorants[i][2], xyz->Z, 0.002);

        const cmsToneCurve* curve = static_cast<const cmsToneCurve*>(cmsReadTag(h.h, curves[i]));
        ASSERT_TRUE(curve != nullptr);
        const double samples[] = { 0.02, 0.04, 0.1, 0.25, 0.5, 0.75, 1.0 };
        for (size_t s = 0; s < sizeof(samples) / sizeof(samples[0]); ++s) {
            const double expected = c.gamma > 0. ? std::pow(samples[s], c.gamma) : srgbToLinear(samples[s]);
            EXPECT_NEAR(expected, cmsEvalToneCurveFloat(curve, static_cast<cmsFloat32Number>(samples[s])), 0.002) << "curve " << i << " at " << samples[s];
        }
    }
}

INSTANTIATE_TEST_CASE_P(Builtins, BuiltinProfiles, ::testing::Values(0, 1, 2));

TEST(IccProfile, BuiltinsAreCachedAndDistinct)
{
    const IccProfile::Ptr a = IccProfile::builtin(IccProfile::eBuiltinSRGB);
    const IccProfile::Ptr b = IccProfile::builtin(IccProfile::eBuiltinSRGB);
    const IccProfile::Ptr c = IccProfile::builtin(IccProfile::eBuiltinDisplayP3);
    ASSERT_TRUE(a.get() != nullptr);
    ASSERT_TRUE(c.get() != nullptr);
    EXPECT_TRUE(a.get() == b.get());
    EXPECT_NE(a->sha256(), c->sha256());
}
