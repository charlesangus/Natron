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
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <set>
#include <thread>
#include <vector>

#include <QThreadPool>

#include <lcms2.h>

#include "Engine/Icc/IccCube.h"
#include "IccTestProfiles.h"

NATRON_NAMESPACE_USING

namespace {

typedef std::vector<float> Floats;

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

IccCube::Description
proofDescription(int gridSize, IccTransform::Simulation simulation = IccTransform::eSimulatePaperAndInk)
{
    IccCube::Description d;
    d.content = IccCube::eContentProof;
    d.input = displayP3();
    d.file = step(sRGB());
    d.paper = step(printer());
    d.simulation = simulation;
    d.gridSize = gridSize;
    return d;
}

IccCube::Description
monitorDescription(int gridSize)
{
    IccCube::Description d;
    d.content = IccCube::eContentMonitor;
    d.input = displayP3();
    d.monitor = step(monitor());
    d.gridSize = gridSize;
    return d;
}

IccCube::Description
distanceDescription(int gridSize, bool bpc)
{
    IccCube::Description d;
    d.content = IccCube::eContentDistance;
    d.input = displayP3();
    d.target = step(printer(), IccTransform::eIntentRelativeColorimetric, bpc);
    d.gridSize = gridSize;
    return d;
}

IccCube::Ptr
bake(const IccCube::Description& d)
{
    QString error;
    const IccCube::Ptr cube = IccCube::bake(d, nullptr, &error);
    EXPECT_TRUE(cube != nullptr) << error.toStdString();
    return cube;
}

IccTransform::Ptr
directTransform(const IccCube::Description& d)
{
    QString error;
    IccTransform::Ptr t;
    switch (d.content) {
    case IccCube::eContentProof:
        t = IccTransform::proof(IccTransform::toFile(d.input, d.file, &error), d.paper, d.simulation, &error);
        break;
    case IccCube::eContentMonitor:
        t = IccTransform::toMonitor(d.input, d.monitor, &error);
        break;
    case IccCube::eContentDistance:
        t = IccTransform::distance(d.input, d.target.profile, &error, d.target.blackPointCompensation);
        break;
    }
    EXPECT_TRUE(t != nullptr) << error.toStdString();
    return t;
}

// A processor made the way a caller must make it: from a config whose cache is off.
OCIO_NAMESPACE::ConstCPUProcessorRcPtr
processorOf(const IccCube& cube)
{
    OCIO_NAMESPACE::ConfigRcPtr config = OCIO_NAMESPACE::Config::CreateRaw()->createEditableCopy();
    config->setProcessorCacheFlags(OCIO_NAMESPACE::PROCESSOR_CACHE_OFF);
    return config->getProcessor(cube.toLut3D())->getOptimizedCPUProcessor(OCIO_NAMESPACE::OPTIMIZATION_LOSSLESS);
}

Floats
applyCube(const IccCube& cube, const Floats& in)
{
    Floats rgb = in;
    OCIO_NAMESPACE::PackedImageDesc image(rgb.data(), static_cast<long>(rgb.size() / 3), 1, 3);
    processorOf(cube)->apply(image);
    return rgb;
}

Floats
runDirect(const IccTransform::Ptr& t, const Floats& in)
{
    Floats out(in.size() / 3 * t->outputChannels(), -1.f);
    t->apply(in.data(), out.data(), in.size() / 3);
    return out;
}

// Uniform pseudo-random colours, then a grey ramp.
Floats
samples(std::size_t uniform, std::size_t grey)
{
    Floats v;
    std::uint32_t state = 12345u;
    for (std::size_t i = 0; i < uniform * 3; ++i) {
        state = state * 1664525u + 1013904223u;
        v.push_back(static_cast<float>(state >> 8) / static_cast<float>(1u << 24));
    }
    for (std::size_t i = 0; i < grey; ++i) {
        const float g = static_cast<float>(i) / static_cast<float>(grey - 1);
        v.push_back(g);
        v.push_back(g);
        v.push_back(g);
    }
    return v;
}

std::vector<double>
labOf(const IccProfile::Ptr& profile, const Floats& rgb)
{
    const cmsHPROFILE from = cmsOpenProfileFromMem(profile->bytes().data(), static_cast<cmsUInt32Number>(profile->bytes().size()));
    const cmsHPROFILE lab = cmsCreateLab4Profile(nullptr);
    cmsHTRANSFORM t = cmsCreateTransform(from, TYPE_RGB_FLT, lab, TYPE_Lab_DBL, INTENT_RELATIVE_COLORIMETRIC, cmsFLAGS_NOCACHE | cmsFLAGS_NOOPTIMIZE);
    std::vector<double> out(rgb.size());
    EXPECT_TRUE(t != nullptr);
    if (t != nullptr) {
        cmsDoTransform(t, rgb.data(), out.data(), static_cast<cmsUInt32Number>(rgb.size() / 3));
        cmsDeleteTransform(t);
    }
    cmsCloseProfile(from);
    cmsCloseProfile(lab);
    return out;
}

struct Spread {
    double max = 0.;
    double p99 = 0.;
};

// The dE00 between the cube and the direct transform, on colours of the output encoding.
Spread
colourError(const IccCube::Description& d, const IccCube::Ptr& cube)
{
    const Floats in = samples(20000, 2000);
    const Floats direct = runDirect(directTransform(d), in);
    Floats got = applyCube(*cube, in);
    const std::vector<double> a = labOf(cube->outputProfile(), direct);
    const std::vector<double> b = labOf(cube->outputProfile(), got);
    std::vector<double> errors;
    for (std::size_t i = 0; i < a.size() / 3; ++i) {
        const cmsCIELab x = { a[3 * i], a[3 * i + 1], a[3 * i + 2] };
        const cmsCIELab y = { b[3 * i], b[3 * i + 1], b[3 * i + 2] };
        errors.push_back(cmsCIE2000DeltaE(&x, &y, 1., 1., 1.));
    }
    std::sort(errors.begin(), errors.end());
    Spread s;
    s.max = errors.back();
    s.p99 = errors[errors.size() * 99 / 100];
    return s;
}

double
bakeMilliseconds(const IccCube::Description& d)
{
    const std::chrono::steady_clock::time_point start = std::chrono::steady_clock::now();
    bake(d);
    return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
}

} // namespace

TEST(IccCube, ColourCubesMatchTheDirectTransform)
{
    const char* names[3] = { "proof paper+ink", "proof ink", "monitor" };
    for (int which = 0; which < 3; ++which) {
        for (const int size : { 33, 65 }) {
            IccCube::Description d = which == 0 ? proofDescription(size) : (which == 1 ? proofDescription(size, IccTransform::eSimulateInk) : monitorDescription(size));
            const double ms = bakeMilliseconds(d);
            const IccCube::Ptr cube = bake(d);
            ASSERT_TRUE(cube != nullptr);
            EXPECT_EQ(3, cube->channels());
            EXPECT_EQ(size, cube->gridSize());
            const Spread s = colourError(d, cube);
            std::printf("%s %d points: max dE00 %.4f, p99 %.4f, bake %.1f ms\n", names[which], size, s.max, s.p99, ms);
            if (size == 65) {
                EXPECT_LT(s.max, 2.0) << names[which];
                EXPECT_LT(s.p99, 0.5) << names[which];
            }
        }
    }
}

TEST(IccCube, ProofCubeOutputsTheWideContainerAndMonitorCubeItsProfile)
{
    const IccCube::Ptr proof = bake(proofDescription(9));
    const IccCube::Ptr mon = bake(monitorDescription(9));
    ASSERT_TRUE(proof != nullptr && mon != nullptr);
    EXPECT_TRUE(proof->outputProfile() == IccTransform::wideContainer());
    EXPECT_TRUE(mon->outputProfile() == monitor());
}

TEST(IccCube, LatticePointsKeepOcioIndexOrder)
{
    // Distinct values on all three axes: a swapped axis moves the point.
    const int n = 9;
    const IccCube::Description d = monitorDescription(n);
    const IccCube::Ptr cube = bake(d);
    ASSERT_TRUE(cube != nullptr);
    Floats lattice;
    for (int r = 0; r < n; ++r) {
        for (int g = 0; g < n; ++g) {
            for (int b = 0; b < n; ++b) {
                lattice.push_back(static_cast<float>(r) / (n - 1));
                lattice.push_back(static_cast<float>(g) / (n - 1));
                lattice.push_back(static_cast<float>(b) / (n - 1));
            }
        }
    }
    const Floats direct = runDirect(directTransform(d), lattice);
    const Floats got = applyCube(*cube, lattice);
    ASSERT_EQ(direct.size(), got.size());
    float worst = 0.f;
    for (std::size_t i = 0; i < got.size(); ++i) {
        worst = std::max(worst, std::fabs(got[i] - direct[i]));
    }
    EXPECT_LT(worst, 1e-5f);

    // The corners: white and each primary come out in the right channel order.
    const Floats corners = applyCube(*cube, Floats { 1.f, 0.f, 0.f, 0.f, 1.f, 0.f, 0.f, 0.f, 1.f });
    const Floats expected = runDirect(directTransform(d), Floats { 1.f, 0.f, 0.f, 0.f, 1.f, 0.f, 0.f, 0.f, 1.f });
    for (std::size_t i = 0; i < corners.size(); ++i) {
        EXPECT_NEAR(expected[i], corners[i], 1e-5f);
    }
}

TEST(IccCube, DistanceCubeSeparatesPrintableColours)
{
    for (const bool bpc : { false, true }) {
        for (const int size : { 33, 65 }) {
            const IccCube::Description d = distanceDescription(size, bpc);
            const IccCube::Ptr cube = bake(d);
            ASSERT_TRUE(cube != nullptr);
            EXPECT_EQ(1, cube->channels());
            EXPECT_TRUE(cube->outputProfile() == nullptr);
            EXPECT_DOUBLE_EQ(100., cube->distanceScale());

            const Floats in = samples(20000, 2000);
            const Floats direct = runDirect(directTransform(d), in);
            const Floats got = applyCube(*cube, in);
            const double threshold = 5.;
            std::size_t wrong = 0;
            for (std::size_t i = 0; i < direct.size(); ++i) {
                const bool far = direct[i] > threshold;
                const bool farFromCube = got[3 * i] * cube->distanceScale() > threshold;
                EXPECT_FLOAT_EQ(got[3 * i], got[3 * i + 1]);
                EXPECT_FLOAT_EQ(got[3 * i], got[3 * i + 2]);
                if (far != farFromCube) {
                    ++wrong;
                }
            }
            const double rate = static_cast<double>(wrong) / static_cast<double>(direct.size());
            std::printf("distance bpc=%d %d points: %.3f%% misclassified at 5\n", bpc ? 1 : 0, size, rate * 100.);
            if (size == 65) {
                EXPECT_LT(rate, 0.01) << "bpc " << bpc;
            }
        }
    }
}

TEST(IccCube, DistanceScaleIsRecordedAndLimits)
{
    IccCube::Description d = distanceDescription(17, false);
    d.distanceScale = 10.;
    const IccCube::Ptr cube = bake(d);
    ASSERT_TRUE(cube != nullptr);
    EXPECT_DOUBLE_EQ(10., cube->distanceScale());
    const Floats got = applyCube(*cube, Floats { 0.f, 1.f, 0.f, 1.f, 1.f, 1.f });
    EXPECT_FLOAT_EQ(1.f, got[0]);
    EXPECT_LT(got[3], 0.1f);
    for (const float v : cube->values()) {
        EXPECT_GE(v, 0.f);
        EXPECT_LE(v, 1.f);
    }
}

TEST(IccCube, KeysSeparateEverythingTheCubeDependsOn)
{
    std::set<QByteArray> keys;
    const auto add = [&keys](const IccCube::Description& d) { keys.insert(IccCube::key(d)); };

    const IccCube::Description base = proofDescription(33);
    EXPECT_EQ(32, IccCube::key(base).size());
    EXPECT_EQ(IccCube::key(base), IccCube::key(proofDescription(33)));
    add(base);

    IccCube::Description d = base;
    d.gridSize = 65;
    add(d);
    d = base;
    d.simulation = IccTransform::eSimulateInk;
    add(d);
    d = base;
    d.simulation = IccTransform::eSimulateNothing;
    add(d);
    d = base;
    d.paper = step(cmyk());
    add(d);
    d = base;
    d.paper = step(printer(), IccTransform::eIntentAbsoluteColorimetric);
    add(d);
    d = base;
    d.paper.blackPointCompensation = false;
    add(d);
    d = base;
    d.file = step(sRGB(), IccTransform::eIntentRelativeColorimetric, false);
    add(d);
    d = base;
    d.file = step(IccProfile::builtin(IccProfile::eBuiltinAdobeRgb));
    add(d);
    d = base;
    d.input = sRGB();
    add(d);
    d = base;
    d.input = IccTransform::wideContainer();
    add(d);
    add(monitorDescription(33));
    add(distanceDescription(33, false));
    add(distanceDescription(33, true));
    IccCube::Description scaled = distanceDescription(33, false);
    scaled.distanceScale = 50.;
    add(scaled);
    EXPECT_EQ(15u, keys.size());

    // Profiles swapped between roles do not collide.
    IccCube::Description swapped = base;
    swapped.file = step(printer());
    swapped.paper = step(sRGB());
    EXPECT_TRUE(keys.find(IccCube::key(swapped)) == keys.end());

    // Black point compensation that the intent ignores is not a different cube.
    IccCube::Description a = base;
    a.paper = step(printer(), IccTransform::eIntentPerceptual, true);
    IccCube::Description b = a;
    b.paper.blackPointCompensation = false;
    EXPECT_EQ(IccCube::key(a), IccCube::key(b));

    // A field the content does not use does not change the key.
    IccCube::Description mon = monitorDescription(33);
    IccCube::Description mon2 = mon;
    mon2.paper = step(cmyk());
    EXPECT_EQ(IccCube::key(mon), IccCube::key(mon2));
}

TEST(IccCube, CubeCarriesItsKey)
{
    const IccCube::Description d = monitorDescription(9);
    const IccCube::Ptr cube = bake(d);
    ASSERT_TRUE(cube != nullptr);
    EXPECT_EQ(IccCube::key(d), cube->key());
    EXPECT_EQ(64, cube->keyHex().size());
}

TEST(IccCube, SameSizeAndRangeButOtherContentGiveOtherPixels)
{
    // Both cubes span the same 0-1 range at the same size, which is all OpenColorIO's cache sees.
    const IccCube::Ptr a = bake(proofDescription(9, IccTransform::eSimulateNothing));
    const IccCube::Ptr b = bake(proofDescription(9, IccTransform::eSimulatePaperAndInk));
    ASSERT_TRUE(a != nullptr && b != nullptr);
    EXPECT_NE(a->key(), b->key());
    const Floats in { 0.5f, 0.5f, 0.5f, 1.f, 1.f, 1.f };
    const Floats x = applyCube(*a, in);
    const Floats y = applyCube(*b, in);
    EXPECT_NE(x[3], y[3]);
}

TEST(IccCube, InputEncodingIsTheBuiltInOrTheWideContainer)
{
    EXPECT_TRUE(IccCube::inputEncoding(sRGB()) == sRGB());
    EXPECT_TRUE(IccCube::inputEncoding(displayP3()) == displayP3());
    EXPECT_TRUE(IccCube::inputEncoding(IccProfile::builtin(IccProfile::eBuiltinAdobeRgb)) == IccProfile::builtin(IccProfile::eBuiltinAdobeRgb));
    EXPECT_TRUE(IccCube::inputEncoding(monitor()) == IccTransform::wideContainer());
    EXPECT_TRUE(IccCube::inputEncoding(IccProfile::Ptr()) == IccTransform::wideContainer());

    // The same bytes read from memory are still the built-in.
    QString error;
    const IccProfile::Ptr copy = IccProfile::fromBytes(sRGB()->bytes(), QStringLiteral("copy.icc"), &error);
    ASSERT_TRUE(copy != nullptr) << error.toStdString();
    EXPECT_TRUE(IccCube::inputEncoding(copy) == copy);
}

TEST(IccCube, CancelReturnsNoCube)
{
    std::atomic<bool> cancel(true);
    QString error;
    EXPECT_TRUE(IccCube::bake(proofDescription(65), &cancel, &error) == nullptr);
    EXPECT_TRUE(error.isEmpty());

    // Cancelled while sampling: either it stopped, or it had already finished.
    cancel.store(false);
    std::thread canceller([&cancel]() {
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
        cancel.store(true);
    });
    const IccCube::Ptr maybe = IccCube::bake(proofDescription(129), &cancel, &error);
    canceller.join();
    EXPECT_TRUE(maybe == nullptr);
    EXPECT_TRUE(error.isEmpty());

    cancel.store(false);
    EXPECT_TRUE(IccCube::bake(proofDescription(9), &cancel, &error) != nullptr);
}

TEST(IccCube, BadDescriptionsGiveErrors)
{
    QString error;
    IccCube::Description d = proofDescription(33);
    d.input = IccProfile::Ptr();
    EXPECT_TRUE(IccCube::bake(d, nullptr, &error) == nullptr);
    EXPECT_FALSE(error.isEmpty());

    d = proofDescription(1);
    error.clear();
    EXPECT_TRUE(IccCube::bake(d, nullptr, &error) == nullptr);
    EXPECT_FALSE(error.isEmpty());

    d = proofDescription(33);
    d.paper = step(IccProfile::Ptr());
    error.clear();
    EXPECT_TRUE(IccCube::bake(d, nullptr, &error) == nullptr);
    EXPECT_FALSE(error.isEmpty());

    d = distanceDescription(33, false);
    d.distanceScale = 0.;
    error.clear();
    EXPECT_TRUE(IccCube::bake(d, nullptr, &error) == nullptr);
    EXPECT_FALSE(error.isEmpty());
}

TEST(IccCube, BakesFromEveryPoolThreadWithoutDeadlock)
{
    QThreadPool* pool = QThreadPool::globalInstance();
    const int tasks = std::max(2, pool->maxThreadCount()) * 2;
    std::atomic<int> finished(0);
    std::atomic<int> good(0);
    for (int i = 0; i < tasks; ++i) {
        pool->start([&finished, &good]() {
            QString error;
            const IccCube::Ptr cube = IccCube::bake(proofDescription(17), nullptr, &error);
            if (cube) {
                ++good;
            }
            ++finished;
        });
    }
    const std::chrono::steady_clock::time_point start = std::chrono::steady_clock::now();
    while (finished.load() < tasks && std::chrono::steady_clock::now() - start < std::chrono::seconds(120)) {
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    EXPECT_EQ(tasks, finished.load());
    EXPECT_EQ(tasks, good.load());
}

TEST(IccCube, ConcurrentBakesAgree)
{
    const IccCube::Description d = proofDescription(17);
    const IccCube::Ptr reference = bake(d);
    ASSERT_TRUE(reference != nullptr);
    IccCube::Ptr others[3];
    std::vector<std::thread> threads;
    for (IccCube::Ptr& slot : others) {
        threads.emplace_back([&slot, &d]() { slot = IccCube::bake(d, nullptr, nullptr); });
    }
    for (std::thread& t : threads) {
        t.join();
    }
    for (const IccCube::Ptr& c : others) {
        ASSERT_TRUE(c != nullptr);
        EXPECT_TRUE(c->values() == reference->values());
    }
}
