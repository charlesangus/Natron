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

#include <gtest/gtest.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <limits>
#include <thread>
#include <vector>

#include <lcms2.h>

#include "Engine/Icc/IccTransform.h"
#include "IccTestProfiles.h"

NATRON_NAMESPACE_USING

namespace {

typedef std::vector<float> Floats;
typedef std::vector<double> Doubles;

IccProfile::Ptr
load(const IccTestProfiles::Bytes& bytes, const char* name)
{
    QString error;
    IccProfile::Ptr p = IccProfile::fromBytes(bytes, QString::fromLatin1(name), &error);
    EXPECT_TRUE(p != nullptr) << error.toStdString();
    return p;
}

IccProfile::Ptr
printer()
{
    static const IccProfile::Ptr p = load(IccTestProfiles::printerRgbLut(), "printer.icc");
    return p;
}

IccProfile::Ptr
cmyk()
{
    static const IccProfile::Ptr p = load(IccTestProfiles::cmykOutput(), "cmyk.icc");
    return p;
}

IccProfile::Ptr
monitor()
{
    static const IccProfile::Ptr p = load(IccTestProfiles::monitorRgb(), "monitor.icc");
    return p;
}

// sRGB with a formula for its curve, which lcms2 does not limit to 0-1 in float.
IccProfile::Ptr
parametricSRGB()
{
    cmsHPROFILE h = cmsCreate_sRGBProfile();
    cmsUInt32Number size = 0;
    cmsSaveProfileToMem(h, nullptr, &size);
    IccTestProfiles::Bytes bytes(size);
    cmsSaveProfileToMem(h, bytes.data(), &size);
    cmsCloseProfile(h);
    return load(bytes, "parametric-srgb.icc");
}

IccProfile::Ptr
displayP3()
{
    return IccProfile::builtin(IccProfile::eBuiltinDisplayP3);
}

IccProfile::Ptr
sRGB()
{
    return IccProfile::builtin(IccProfile::eBuiltinSRGB);
}

IccTransform::Step
step(const IccProfile::Ptr& profile, IccTransform::Intent intent = IccTransform::eIntentRelativeColorimetric, bool bpc = true)
{
    IccTransform::Step s;
    s.profile = profile;
    s.intent = intent;
    s.blackPointCompensation = bpc;
    return s;
}

IccTransform::Ptr
fileOf(const IccProfile::Ptr& picture, const IccTransform::Step& file)
{
    QString error;
    const IccTransform::Ptr t = IccTransform::toFile(picture, file, &error);
    EXPECT_TRUE(t != nullptr) << error.toStdString();
    return t;
}

IccTransform::Ptr
proofOf(const IccProfile::Ptr& picture, const IccTransform::Step& file, const IccTransform::Step& paper, IccTransform::Simulation simulation)
{
    QString error;
    const IccTransform::Ptr t = IccTransform::proof(fileOf(picture, file), paper, simulation, &error);
    EXPECT_TRUE(t != nullptr) << error.toStdString();
    return t;
}

Floats
run(const IccTransform::Ptr& t, const Floats& in)
{
    Floats out(in.size() / 3 * t->outputChannels(), -1.f);
    t->apply(in.data(), out.data(), in.size() / 3);
    return out;
}

Floats
grid(int n)
{
    Floats v;
    for (int r = 0; r < n; ++r) {
        for (int g = 0; g < n; ++g) {
            for (int b = 0; b < n; ++b) {
                v.push_back(static_cast<float>(r) / (n - 1));
                v.push_back(static_cast<float>(g) / (n - 1));
                v.push_back(static_cast<float>(b) / (n - 1));
            }
        }
    }
    return v;
}

struct Handle {
    cmsHPROFILE h;
    explicit Handle(const IccProfile::Ptr& p)
        : h(cmsOpenProfileFromMem(p->bytes().data(), static_cast<cmsUInt32Number>(p->bytes().size())))
    {
    }
    explicit Handle(cmsHPROFILE profile)
        : h(profile)
    {
    }
    ~Handle() { cmsCloseProfile(h); }
    Handle(const Handle&) = delete;
    Handle& operator=(const Handle&) = delete;
};

Doubles
runPlain(cmsHTRANSFORM t, const Doubles& in, int inChannels, int outChannels)
{
    EXPECT_TRUE(t != nullptr);
    Doubles out(in.size() / inChannels * outChannels);
    if (t != nullptr) {
        cmsDoTransform(t, in.data(), out.data(), static_cast<cmsUInt32Number>(in.size() / inChannels));
        cmsDeleteTransform(t);
    }
    return out;
}

Doubles
convertPlain(const Handle& from, const Handle& to, const Doubles& in, cmsUInt32Number intent, cmsUInt32Number flags, bool toCmyk = false)
{
    cmsHTRANSFORM t = cmsCreateTransform(from.h, TYPE_RGB_DBL, to.h, toCmyk ? TYPE_CMYK_DBL : TYPE_RGB_DBL, intent, flags | cmsFLAGS_NOCACHE | cmsFLAGS_NOOPTIMIZE);
    Doubles out = runPlain(t, in, 3, toCmyk ? 4 : 3);
    for (double& v : out) {
        v = std::min(toCmyk ? 100. : 1., std::max(0., v));
    }
    return out;
}

Doubles
labPlain(const Handle& from, const Doubles& in, bool fromCmyk = false)
{
    const Handle lab(cmsCreateLab4Profile(nullptr));
    cmsHTRANSFORM t = cmsCreateTransform(from.h, fromCmyk ? TYPE_CMYK_DBL : TYPE_RGB_DBL, lab.h, TYPE_Lab_DBL, INTENT_RELATIVE_COLORIMETRIC, cmsFLAGS_NOCACHE | cmsFLAGS_NOOPTIMIZE);
    return runPlain(t, in, fromCmyk ? 4 : 3, 3);
}

double
worstDeltaE2000(const Doubles& labA, const Doubles& labB)
{
    EXPECT_EQ(labA.size(), labB.size());
    double worst = 0.;
    for (std::size_t i = 0; i + 2 < labA.size(); i += 3) {
        const cmsCIELab a = { labA[i], labA[i + 1], labA[i + 2] };
        const cmsCIELab b = { labB[i], labB[i + 1], labB[i + 2] };
        worst = std::max(worst, cmsCIE2000DeltaE(&a, &b, 1., 1., 1.));
    }
    return worst;
}

Doubles
widen(const Floats& v)
{
    return Doubles(v.begin(), v.end());
}

double
worstDifference(const Floats& a, const Floats& b)
{
    EXPECT_EQ(a.size(), b.size());
    double worst = 0.;
    for (std::size_t i = 0; i < std::min(a.size(), b.size()); ++i) {
        worst = std::max(worst, std::fabs(static_cast<double>(a[i]) - b[i]));
    }
    return worst;
}

// Rec.2020 gamma 2.4 to D50 Lab from the published primaries, without a profile.
cmsCIELab
decodeWide(const float* rgb)
{
    const double m[3][3] = {
        { 0.6734241, 0.1656411, 0.1251286 },
        { 0.2790177, 0.6753402, 0.0456377 },
        { -0.0019300, 0.0299784, 0.7973330 },
    };
    double lin[3];
    for (int i = 0; i < 3; ++i) {
        lin[i] = std::pow(static_cast<double>(rgb[i]), 2.4);
    }
    const cmsCIEXYZ xyz = {
        m[0][0] * lin[0] + m[0][1] * lin[1] + m[0][2] * lin[2],
        m[1][0] * lin[0] + m[1][1] * lin[1] + m[1][2] * lin[2],
        m[2][0] * lin[0] + m[2][1] * lin[1] + m[2][2] * lin[2],
    };
    cmsCIELab lab;
    cmsXYZ2Lab(nullptr, &lab, &xyz);
    return lab;
}

// The model's absolute colour as it looks relative to its own paper.
cmsCIELab
relativeToPaper(const IccTestProfiles::Lab& absolute)
{
    const IccTestProfiles::Lab paper = IccTestProfiles::printerPaperWhite();
    const cmsCIELab absLab = { absolute.L, absolute.a, absolute.b };
    const cmsCIELab paperLab = { paper.L, paper.a, paper.b };
    cmsCIEXYZ x;
    cmsCIEXYZ w;
    cmsLab2XYZ(nullptr, &x, &absLab);
    cmsLab2XYZ(nullptr, &w, &paperLab);
    cmsCIELab lab;
    cmsXYZ2Lab(&w, &lab, &x);
    return lab;
}

void
expectLab(const cmsCIELab& got, const cmsCIELab& want, double tolerance, const char* what)
{
    EXPECT_NEAR(got.L, want.L, tolerance) << what;
    EXPECT_NEAR(got.a, want.a, tolerance) << what;
    EXPECT_NEAR(got.b, want.b, tolerance) << what;
}

} // namespace

struct SimulationCase {
    IccTransform::Simulation simulation;
    bool paper;
    bool ink;
};

class IccTransformSimulation : public ::testing::TestWithParam<SimulationCase> {
};

TEST_P(IccTransformSimulation, WhiteAndBlackMatchThePrinterModel)
{
    const SimulationCase c = GetParam();
    const IccTestProfiles::Lab paper = IccTestProfiles::printerPaperWhite();
    const IccTestProfiles::Lab black = IccTestProfiles::printerBlack();
    const cmsCIELab perfectWhite = { 100., 0., 0. };
    const cmsCIELab perfectBlack = { 0., 0., 0. };
    const cmsCIELab paperLab = { paper.L, paper.a, paper.b };
    const cmsCIELab blackLab = { black.L, black.a, black.b };
    const cmsCIELab wantWhite = c.paper ? paperLab : perfectWhite;
    const cmsCIELab wantBlack = !c.ink ? perfectBlack : (c.paper ? blackLab : relativeToPaper(black));

    // Neutral white falls between two nodes of the profile's table, next to nodes limited by the
    // printer's gamut, so the table itself misses the model by up to 0.35 there.
    const double tolerance = 0.4;
    // Black point compensation takes the ink for neutral, so the tint of the model's black stays.
    const double blackTolerance = c.ink ? tolerance : 0.7;
    const IccProfile::Ptr papers[2] = { printer(), cmyk() };
    for (const IccProfile::Ptr& target : papers) {
        for (int bpc = 0; bpc < 2; ++bpc) {
            const IccTransform::Ptr t = proofOf(sRGB(), step(sRGB()), step(target, IccTransform::eIntentRelativeColorimetric, bpc != 0), c.simulation);
            ASSERT_TRUE(t != nullptr);
            const Floats out = run(t, Floats { 1.f, 1.f, 1.f, 0.f, 0.f, 0.f });
            expectLab(decodeWide(&out[0]), wantWhite, tolerance, "white");
            expectLab(decodeWide(&out[3]), wantBlack, blackTolerance, "black");
        }
    }
}

// Absolute colorimetric depends on an adaptation state that lcms2 also keeps as a global default.
TEST_P(IccTransformSimulation, IgnoresTheGlobalAdaptationState)
{
    const Floats in = grid(5);
    const Floats before = run(proofOf(displayP3(), step(sRGB()), step(printer()), GetParam().simulation), in);
    const cmsFloat64Number previous = cmsSetAdaptationState(0.);
    const Floats after = run(proofOf(displayP3(), step(sRGB()), step(printer()), GetParam().simulation), in);
    cmsSetAdaptationState(previous);
    EXPECT_EQ(before, after);
}

TEST_P(IccTransformSimulation, MatchesAPlainLcms2Chain)
{
    const Floats in = grid(17);
    const IccTransform::Simulation simulation = GetParam().simulation;
    const Handle picture(displayP3());
    const Handle container(IccTransform::wideContainer());
    const IccProfile::Ptr files[2] = { sRGB(), IccProfile::builtin(IccProfile::eBuiltinAdobeRgb) };
    const IccProfile::Ptr papers[2] = { printer(), cmyk() };
    const cmsUInt32Number intents[2] = { INTENT_PERCEPTUAL, INTENT_RELATIVE_COLORIMETRIC };

    double worst = 0.;
    for (const IccProfile::Ptr& fileProfile : files) {
        const Handle file(fileProfile);
        const Doubles device = convertPlain(picture, file, widen(in), INTENT_RELATIVE_COLORIMETRIC, cmsFLAGS_BLACKPOINTCOMPENSATION);
        for (const IccProfile::Ptr& paperProfile : papers) {
            const Handle paper(paperProfile);
            for (const cmsUInt32Number intent : intents) {
                const cmsBool bpc = intent == INTENT_RELATIVE_COLORIMETRIC;
                cmsHTRANSFORM t;
                if (simulation == IccTransform::eSimulateNothing) {
                    cmsHPROFILE chain[4] = { file.h, paper.h, paper.h, container.h };
                    cmsBool compensate[4] = { bpc, bpc, FALSE, TRUE };
                    cmsUInt32Number steps[4] = { intent, intent, INTENT_RELATIVE_COLORIMETRIC, INTENT_RELATIVE_COLORIMETRIC };
                    cmsFloat64Number adaptation[4] = { 1., 1., 1., 1. };
                    t = cmsCreateExtendedTransform(nullptr, 4, chain, compensate, steps, adaptation, nullptr, 0, TYPE_RGB_DBL, TYPE_RGB_DBL, cmsFLAGS_NOCACHE | cmsFLAGS_NOOPTIMIZE);
                } else {
                    const cmsUInt32Number last = simulation == IccTransform::eSimulatePaperAndInk ? INTENT_ABSOLUTE_COLORIMETRIC : INTENT_RELATIVE_COLORIMETRIC;
                    t = cmsCreateProofingTransform(file.h, TYPE_RGB_DBL, container.h, TYPE_RGB_DBL, paper.h, intent, last,
                                                   cmsFLAGS_SOFTPROOFING | cmsFLAGS_NOCACHE | cmsFLAGS_NOOPTIMIZE | (bpc ? cmsFLAGS_BLACKPOINTCOMPENSATION : 0));
                }
                const Doubles want = labPlain(container, runPlain(t, device, 3, 3));
                const IccTransform::Ptr ours = proofOf(displayP3(), step(fileProfile), step(paperProfile, static_cast<IccTransform::Intent>(intent), bpc != 0), simulation);
                ASSERT_TRUE(ours != nullptr);
                EXPECT_TRUE(ours->outputProfile() == IccTransform::wideContainer());
                worst = std::max(worst, worstDeltaE2000(labPlain(container, widen(run(ours, in))), want));
            }
        }
    }
    std::printf("simulation %d: worst dE00 against lcms2 %.6f\n", static_cast<int>(simulation), worst);
    EXPECT_LT(worst, 0.01);
}

INSTANTIATE_TEST_CASE_P(PaperAndInk, IccTransformSimulation,
                        ::testing::Values(SimulationCase { IccTransform::eSimulatePaperAndInk, true, true },
                                          SimulationCase { IccTransform::eSimulateInk, false, true },
                                          SimulationCase { IccTransform::eSimulateNothing, false, false }));

TEST(IccTransform, WideContainerIsStableAndMatchesRec2020)
{
    const IccProfile::Ptr container = IccTransform::wideContainer();
    ASSERT_TRUE(container != nullptr);
    EXPECT_EQ(IccProfile::eKindMatrix, container->kind());
    // Bytes 24 to 35 hold the creation date.
    const unsigned char date[12] = { 0x07, 0xE4, 0, 1, 0, 1, 0, 0, 0, 0, 0, 0 };
    EXPECT_EQ(0, std::memcmp(container->bytes().data() + 24, date, sizeof(date)));

    const Floats in = grid(5);
    const Doubles got = labPlain(Handle(container), widen(in));
    for (std::size_t i = 0; i < in.size(); i += 3) {
        const cmsCIELab lab = { got[i], got[i + 1], got[i + 2] };
        expectLab(lab, decodeWide(&in[i]), 0.1, "container");
    }
}

TEST(IccTransform, WideRedIsLimitedAtTheFileProfile)
{
    const IccProfile::Ptr file = parametricSRGB();
    const Floats red = { 1.f, 0.f, 0.f };

    cmsHTRANSFORM plain = cmsCreateTransform(Handle(displayP3()).h, TYPE_RGB_DBL, Handle(file).h, TYPE_RGB_DBL, INTENT_RELATIVE_COLORIMETRIC, cmsFLAGS_NOCACHE);
    const Doubles unlimited = runPlain(plain, widen(red), 3, 3);
    ASSERT_GT(unlimited[0], 1.05);

    EXPECT_EQ(red, run(fileOf(displayP3(), step(file)), red));

    // The print must be that of the limited red, not of the red the file could not hold.
    const Floats wide = run(proofOf(displayP3(), step(file), step(printer()), IccTransform::eSimulateNothing), red);
    const Floats narrow = run(proofOf(file, step(file), step(printer()), IccTransform::eSimulateNothing), red);
    EXPECT_LT(worstDifference(wide, narrow), 1e-4);
}

TEST(IccTransform, MatrixPaperIsLimitedToo)
{
    const IccProfile::Ptr narrow = parametricSRGB();
    const Floats red = { 1.f, 0.f, 0.f };
    const Floats out = run(proofOf(displayP3(), step(displayP3()), step(narrow), IccTransform::eSimulateNothing), red);
    const Doubles want = convertPlain(Handle(narrow), Handle(IccTransform::wideContainer()), widen(red), INTENT_RELATIVE_COLORIMETRIC, 0);
    for (int i = 0; i < 3; ++i) {
        EXPECT_NEAR(want[i], out[i], 1e-3);
    }
}

TEST(IccTransform, FileMatchesLcms2)
{
    const Floats in = grid(17);
    const IccProfile::Ptr files[3] = { sRGB(), IccProfile::builtin(IccProfile::eBuiltinAdobeRgb), printer() };
    for (const IccProfile::Ptr& file : files) {
        const Doubles want = convertPlain(Handle(displayP3()), Handle(file), widen(in), INTENT_RELATIVE_COLORIMETRIC, cmsFLAGS_BLACKPOINTCOMPENSATION);
        const IccTransform::Ptr t = fileOf(displayP3(), step(file));
        ASSERT_TRUE(t != nullptr);
        EXPECT_TRUE(t->outputProfile() == file);
        const Floats got = run(t, in);
        double worst = 0.;
        for (std::size_t i = 0; i < got.size(); ++i) {
            worst = std::max(worst, std::fabs(got[i] - want[i]));
        }
        EXPECT_LT(worst, 1e-5) << file->name().toStdString();
    }
}

TEST(IccTransform, ProofContinuesFromTheFileValues)
{
    const Floats in = grid(9);
    const IccTransform::Ptr file = fileOf(displayP3(), step(sRGB()));
    QString error;
    const IccTransform::Ptr whole = IccTransform::proof(file, step(printer()), IccTransform::eSimulatePaperAndInk, &error);
    ASSERT_TRUE(whole != nullptr) << error.toStdString();

    const Floats device = run(file, in);
    const Handle paper(printer());
    const Doubles ink = convertPlain(Handle(sRGB()), paper, widen(device), INTENT_RELATIVE_COLORIMETRIC, cmsFLAGS_BLACKPOINTCOMPENSATION);
    const Doubles shown = convertPlain(paper, Handle(IccTransform::wideContainer()), ink, INTENT_ABSOLUTE_COLORIMETRIC, 0);
    const Floats got = run(whole, in);
    for (std::size_t i = 0; i < got.size(); ++i) {
        ASSERT_NEAR(shown[i], got[i], 1e-3);
    }
}

TEST(IccTransform, ThreadsGiveTheSameBytes)
{
    const Floats in = grid(25);
    QString error;
    const IccTransform::Ptr transforms[2] = {
        proofOf(displayP3(), step(sRGB()), step(printer()), IccTransform::eSimulateNothing),
        IccTransform::distance(displayP3(), printer(), &error),
    };
    for (const IccTransform::Ptr& t : transforms) {
        ASSERT_TRUE(t != nullptr) << error.toStdString();
        const Floats want = run(t, in);
        std::vector<Floats> results(8);
        std::vector<std::thread> threads;
        for (Floats& result : results) {
            threads.emplace_back([&t, &in, &result] { result = run(t, in); });
        }
        for (std::thread& thread : threads) {
            thread.join();
        }
        for (const Floats& result : results) {
            ASSERT_EQ(want.size(), result.size());
            EXPECT_EQ(0, std::memcmp(want.data(), result.data(), want.size() * sizeof(float)));
        }
    }
}

TEST(IccTransform, SplitAndInPlaceCallsGiveTheSameBytes)
{
    const Floats in = grid(11);
    const IccTransform::Ptr t = proofOf(displayP3(), step(sRGB()), step(printer()), IccTransform::eSimulateInk);
    const Floats want = run(t, in);
    Floats inPlace = in;
    t->apply(inPlace.data(), inPlace.data(), inPlace.size() / 3);
    EXPECT_EQ(want, inPlace);

    Floats split(want.size());
    const std::size_t pixels = in.size() / 3;
    for (std::size_t done = 0; done < pixels;) {
        const std::size_t n = std::min<std::size_t>(37, pixels - done);
        t->apply(&in[done * 3], &split[done * 3], n);
        done += n;
    }
    EXPECT_EQ(want, split);
    t->apply(nullptr, nullptr, 0);
}

TEST(IccTransform, DistanceMatchesTheRoundTrip)
{
    const Floats in = grid(17);
    const Handle picture(displayP3());
    const Doubles own = labPlain(picture, widen(in));
    const IccProfile::Ptr targets[3] = { printer(), cmyk(), parametricSRGB() };
    for (const IccProfile::Ptr& target : targets) {
        const bool isCmyk = target->colorSpace() == IccProfile::eSpaceCmyk;
        const Handle device(target);
        const Doubles back = labPlain(device, convertPlain(picture, device, widen(in), INTENT_RELATIVE_COLORIMETRIC, 0, isCmyk), isCmyk);

        QString error;
        const IccTransform::Ptr t = IccTransform::distance(displayP3(), target, &error);
        ASSERT_TRUE(t != nullptr) << error.toStdString();
        EXPECT_EQ(1, t->outputChannels());
        EXPECT_TRUE(t->outputProfile() == nullptr);
        const Floats got = run(t, in);
        ASSERT_EQ(in.size() / 3, got.size());
        double worst = 0.;
        for (std::size_t i = 0; i < got.size(); ++i) {
            const cmsCIELab a = { own[3 * i], own[3 * i + 1], own[3 * i + 2] };
            const cmsCIELab b = { back[3 * i], back[3 * i + 1], back[3 * i + 2] };
            worst = std::max(worst, std::fabs(cmsDeltaE(&a, &b) - got[i]));
        }
        std::printf("%s: worst dE76 difference in distance %.6f\n", target->name().toStdString().c_str(), worst);
        EXPECT_LT(worst, 0.02) << target->name().toStdString();
    }
}

TEST(IccTransform, DistanceSeparatesPrintableColours)
{
    QString error;
    const IccTransform::Ptr paper = IccTransform::distance(displayP3(), printer(), &error);
    ASSERT_TRUE(paper != nullptr) << error.toStdString();
    // White, mid grey, a saturated green, and a black deeper than the ink.
    const Floats d = run(paper, Floats { 1.f, 1.f, 1.f, 0.6f, 0.6f, 0.6f, 0.f, 1.f, 0.f, 0.f, 0.f, 0.f });
    EXPECT_LT(d[0], 0.5f);
    EXPECT_LT(d[1], 0.5f);
    EXPECT_GT(d[2], 20.f);
    const cmsCIELab ink = relativeToPaper(IccTestProfiles::printerBlack());
    EXPECT_NEAR(std::sqrt(ink.L * ink.L + ink.a * ink.a + ink.b * ink.b), d[3], 0.2);

    const IccTransform::Ptr file = IccTransform::distance(displayP3(), parametricSRGB(), &error);
    ASSERT_TRUE(file != nullptr) << error.toStdString();
    const Floats f = run(file, Floats { 0.5f, 0.5f, 0.5f, 1.f, 0.f, 0.f });
    EXPECT_LT(f[0], 0.05f);
    EXPECT_GT(f[1], 5.f);
}

TEST(IccTransform, DistanceBlackPointCompensationForgivesDeeperBlacks)
{
    QString error;
    const IccTransform::Ptr off = IccTransform::distance(displayP3(), printer(), &error);
    const IccTransform::Ptr on = IccTransform::distance(displayP3(), printer(), &error, true);
    ASSERT_TRUE(off != nullptr && on != nullptr) << error.toStdString();
    // Black is deeper than the ink; a light grey and white are inside the printer either way.
    const Floats in { 0.f, 0.f, 0.f, 0.05f, 0.05f, 0.05f, 0.6f, 0.6f, 0.6f, 1.f, 1.f, 1.f };
    const Floats far = run(off, in);
    const Floats near = run(on, in);
    EXPECT_GT(far[0], 5.f);
    EXPECT_LT(near[0], 1.f);
    EXPECT_LT(near[2], 1.f);
    EXPECT_LT(near[3], 1.f);
    std::printf("black distance: %.3f without, %.3f with compensation\n", far[0], near[0]);

    const IccTransform::Ptr green = IccTransform::distance(displayP3(), printer(), &error, true);
    EXPECT_GT(run(green, Floats { 0.f, 1.f, 0.f })[0], 20.f);
}

TEST(IccTransform, BlackPointCompensationOnlyWhereItApplies)
{
    const Floats in = grid(9);
    const IccTransform::Intent ignored[2] = { IccTransform::eIntentPerceptual, IccTransform::eIntentAbsoluteColorimetric };
    for (const IccTransform::Intent intent : ignored) {
        EXPECT_FALSE(IccTransform::usesBlackPointCompensation(intent, *printer()));
        EXPECT_FALSE(IccTransform::usesBlackPointCompensation(intent, *sRGB()));
        EXPECT_EQ(run(fileOf(displayP3(), step(printer(), intent, false)), in), run(fileOf(displayP3(), step(printer(), intent, true)), in));
    }
    EXPECT_TRUE(IccTransform::usesBlackPointCompensation(IccTransform::eIntentRelativeColorimetric, *printer()));
    EXPECT_GT(worstDifference(run(fileOf(displayP3(), step(printer(), IccTransform::eIntentRelativeColorimetric, false)), in),
                              run(fileOf(displayP3(), step(printer(), IccTransform::eIntentRelativeColorimetric, true)), in)),
              0.05);

    // The test printer is version 4, where saturation always compensates.
    EXPECT_FALSE(IccTransform::usesBlackPointCompensation(IccTransform::eIntentSaturation, *printer()));
    EXPECT_TRUE(IccTransform::usesBlackPointCompensation(IccTransform::eIntentSaturation, *sRGB()));
    EXPECT_EQ(run(fileOf(displayP3(), step(printer(), IccTransform::eIntentSaturation, false)), in),
              run(fileOf(displayP3(), step(printer(), IccTransform::eIntentSaturation, true)), in));
}

TEST(IccTransform, HybridUsesItsTables)
{
    const Floats in = grid(9);
    const IccProfile::Ptr hybrid = load(IccTestProfiles::hybridRgb(), "hybrid.icc");
    EXPECT_EQ(run(fileOf(displayP3(), step(printer())), in), run(fileOf(displayP3(), step(hybrid)), in));
    EXPECT_EQ(run(proofOf(displayP3(), step(sRGB()), step(printer()), IccTransform::eSimulatePaperAndInk), in),
              run(proofOf(displayP3(), step(sRGB()), step(hybrid), IccTransform::eSimulatePaperAndInk), in));
}

TEST(IccTransform, MonitorStageMatchesLcms2)
{
    const Floats in = grid(17);
    const IccProfile::Ptr sources[2] = { IccTransform::wideContainer(), displayP3() };
    const IccProfile::Ptr monitors[2] = { monitor(), printer() };
    for (const IccProfile::Ptr& source : sources) {
        for (const IccProfile::Ptr& target : monitors) {
            QString error;
            const IccTransform::Ptr t = IccTransform::toMonitor(source, step(target), &error);
            ASSERT_TRUE(t != nullptr) << error.toStdString();
            const Handle device(target);
            const Doubles want = convertPlain(Handle(source), device, widen(in), INTENT_RELATIVE_COLORIMETRIC, cmsFLAGS_BLACKPOINTCOMPENSATION);
            EXPECT_LT(worstDeltaE2000(labPlain(device, widen(run(t, in))), labPlain(device, want)), 0.01);
        }
    }
}

TEST(IccTransform, RefusesProfilesInTheWrongRole)
{
    const IccProfile::Ptr grey = load(IccTestProfiles::grey(), "grey.icc");
    const IccProfile::Ptr wrong[3] = { cmyk(), grey, IccProfile::Ptr() };
    const IccTransform::Ptr file = fileOf(displayP3(), step(sRGB()));
    for (const IccProfile::Ptr& p : wrong) {
        const char* const name = p ? (p == grey ? "grey.icc" : "cmyk.icc") : "no ";
        QString errors[4];
        EXPECT_TRUE(IccTransform::toFile(displayP3(), step(p), &errors[0]) == nullptr);
        EXPECT_TRUE(IccTransform::toMonitor(displayP3(), step(p), &errors[1]) == nullptr);
        EXPECT_TRUE(IccTransform::toFile(p, step(sRGB()), &errors[2]) == nullptr);
        EXPECT_TRUE(IccTransform::distance(p, sRGB(), &errors[3]) == nullptr);
        for (const QString& error : errors) {
            EXPECT_TRUE(error.contains(QLatin1String(name))) << error.toStdString();
        }
        EXPECT_TRUE(IccTransform::toFile(displayP3(), step(p), nullptr) == nullptr);
        if (p != cmyk()) {
            QString error;
            EXPECT_TRUE(IccTransform::proof(file, step(p), IccTransform::eSimulateNothing, &error) == nullptr);
            EXPECT_TRUE(error.contains(QLatin1String(name))) << error.toStdString();
        }
    }
    QString cmykError;
    IccTransform::toFile(displayP3(), step(cmyk()), &cmykError);
    EXPECT_TRUE(cmykError.contains(QLatin1String("CMYK"))) << cmykError.toStdString();

    QString error;
    EXPECT_TRUE(IccTransform::proof(IccTransform::Ptr(), step(printer()), IccTransform::eSimulateNothing, &error) == nullptr);
    EXPECT_FALSE(error.isEmpty());
    const IccTransform::Ptr toScreen = IccTransform::toMonitor(displayP3(), step(sRGB()), &error);
    error.clear();
    EXPECT_TRUE(IccTransform::proof(toScreen, step(printer()), IccTransform::eSimulateNothing, &error) == nullptr);
    EXPECT_FALSE(error.isEmpty());
}

TEST(IccTransform, NonFiniteAndHugeValuesAreLimited)
{
    const float nan = std::numeric_limits<float>::quiet_NaN();
    const float inf = std::numeric_limits<float>::infinity();
    const Floats odd = { nan, -nan, nan, inf, inf, inf, -inf, -inf, -inf, 1e30f, -1e30f, 0.5f, nan, inf, -inf };
    const Floats limitedIn = { 0.f, 0.f, 0.f, 1.f, 1.f, 1.f, 0.f, 0.f, 0.f, 1.f, 0.f, 0.5f, 0.f, 1.f, 0.f };
    QString error;
    const IccTransform::Ptr transforms[5] = {
        fileOf(displayP3(), step(parametricSRGB())),
        fileOf(displayP3(), step(printer())),
        proofOf(displayP3(), step(sRGB()), step(cmyk()), IccTransform::eSimulatePaperAndInk),
        IccTransform::distance(displayP3(), printer(), &error),
        IccTransform::toMonitor(IccTransform::wideContainer(), step(monitor()), &error),
    };
    for (const IccTransform::Ptr& t : transforms) {
        ASSERT_TRUE(t != nullptr) << error.toStdString();
        const Floats out = run(t, odd);
        for (const float v : out) {
            EXPECT_TRUE(std::isfinite(v));
        }
        EXPECT_EQ(run(t, limitedIn), out);
    }
}
