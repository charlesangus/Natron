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

#include <algorithm>
#include <cmath>
#include <limits>
#include <set>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include "Engine/Nodes/Color/CameraColour.h"

NATRON_NAMESPACE_USING

namespace {
using namespace CameraColour;

constexpr double kRoundTrip = 1e-4;
// Below this magnitude the round-trip error is held absolute, since the log segments lose
// relative precision near zero.
constexpr double kRoundTripFloor = 1e-3;
// Several vendors publish their constants to few digits, so adjacent segments only meet to within
// about one 10-bit code value (Leica L-Log's encode cut is the widest at 9e-4).
constexpr double kCutJump = 1e-3;
constexpr double kTenBitCode = 0.5 / 1023.0;

constexpr float kLogC4Cut = -0.0180569943f;
constexpr float kLogC4Slope = 0.113597222f;

double
roundTripError(Curve curve,
               float x)
{
    const float back = decode(curve, encode(curve, x));
    return std::fabs(static_cast<double>(back) - x) / std::max(std::fabs(static_cast<double>(x)), kRoundTripFloor);
}

float
cineonBlack()
{
    const double offset = std::pow(10.0, (95.0 - 685.0) / 300.0);
    return static_cast<float>(-offset / (1.0 - offset));
}

bool
inLogC4Gap(float x)
{
    return x >= kLogC4Cut + kLogC4Cut * kLogC4Slope && x < kLogC4Cut;
}

float
lowerBound(Curve curve)
{
    switch (curve) {
    case Curve::ACEScc:
        return std::numeric_limits<float>::min();
    case Curve::NikonNLog:
        return -0.0075f;
    case Curve::GoProProtune:
        return -1.0f / 112.0f;
    case Curve::KodakCineon:
        return cineonBlack() * 0.99f;
    default:
        return -0.05f;
    }
}

std::vector<float>
roundTripSamples()
{
    std::vector<float> xs = { -0.05f, -0.03f, -0.02f, -0.019f, -0.015f, -0.01f, -0.008f, -0.005f, -0.002f,
                              -0.001f, -1e-4f, 0.0f };
    for (int i = 0; i <= 90; ++i) {
        xs.push_back(1e-5f * std::pow(10.0f, i / 10.0f));
    }
    xs.push_back(65504.0f);
    return xs;
}

TEST(CameraColourCurve, IdsAreUniqueAndRoundTrip)
{
    const char* expected[kCurveCount] = { "acescc", "acescct", "arri_logc3", "arri_logc4", "blackmagic_filmgen5",
                                          "canon_clog2", "canon_clog3", "dji_dlog", "fujifilm_flog",
                                          "fujifilm_flog2", "gopro_protune", "leica_llog", "nikon_nlog",
                                          "panasonic_vlog", "red_log3g10", "sony_slog2", "sony_slog3",
                                          "davinci_intermediate", "filmlight_tlog", "kodak_cineon" };
    std::set<std::string> ids;
    for (int i = 0; i < kCurveCount; ++i) {
        const Curve curve = static_cast<Curve>(i);
        const CurveInfo& info = curveInfo(curve);
        EXPECT_EQ(info.curve, curve);
        EXPECT_STREQ(info.id, expected[i]);
        EXPECT_TRUE(info.label && *info.label);
        EXPECT_TRUE(info.source && *info.source);
        EXPECT_TRUE(ids.insert(info.id).second) << info.id;
        Curve found = Curve::KodakCineon;
        EXPECT_TRUE(curveFromId(info.id, &found));
        EXPECT_EQ(found, curve);
        EXPECT_EQ(encoder(curve)(0.18f), encode(curve, 0.18f));
        EXPECT_EQ(decoder(curve)(0.4f), decode(curve, 0.4f));
    }
    Curve unused = Curve::ACEScc;
    EXPECT_FALSE(curveFromId("", &unused));
    EXPECT_FALSE(curveFromId("logc3", &unused));
}

TEST(CameraColourCurve, RoundTripsOverFiniteDomain)
{
    const std::vector<float> xs = roundTripSamples();
    for (int i = 0; i < kCurveCount; ++i) {
        const Curve curve = static_cast<Curve>(i);
        for (float x : xs) {
            if (x < lowerBound(curve) || (curve == Curve::ArriLogC4 && inLogC4Gap(x))) {
                continue;
            }
            EXPECT_LE(roundTripError(curve, x), kRoundTrip) << curveInfo(curve).id << " x=" << x;
        }
    }
}

TEST(CameraColourCurve, CineonRoundTripsDownToItsBlack)
{
    EXPECT_LE(roundTripError(Curve::KodakCineon, cineonBlack() * 0.99f), kRoundTrip);
    EXPECT_NEAR(encode(Curve::KodakCineon, 0.0f), 95.0 / 1023.0, 1e-6);
    EXPECT_NEAR(decode(Curve::KodakCineon, 685.0f / 1023.0f), 1.0, 1e-5);
}

struct Cut {
    Curve curve;
    bool decoding;
    float at;
};

TEST(CameraColourCurve, ContinuousAtEachCut)
{
    const Cut cuts[] = {
        { Curve::ACEScc, false, std::pow(2.0f, -15.0f) },
        { Curve::ACEScc, true, (9.72f - 15.0f) / 17.52f },
        { Curve::ACEScc, true, (std::log2(65504.0f) + 9.72f) / 17.52f },
        { Curve::ACEScct, false, 0.0078125f },
        { Curve::ACEScct, true, 0.155251141552511f },
        { Curve::ArriLogC3, false, 0.010591f },
        { Curve::ArriLogC3, true, 5.367655f * 0.010591f + 0.092809f },
        { Curve::ArriLogC4, false, kLogC4Cut },
        { Curve::ArriLogC4, true, kLogC4Cut },
        { Curve::BlackmagicFilmGen5, false, 0.005f },
        { Curve::BlackmagicFilmGen5, true, 8.283605932402494f * 0.005f + 0.09246575342465753f },
        { Curve::CanonCLog2, false, 0.0f },
        { Curve::CanonCLog2, true, 0.092864125f },
        { Curve::CanonCLog3, false, -0.014f * 0.9f },
        { Curve::CanonCLog3, false, 0.014f * 0.9f },
        { Curve::CanonCLog3, true, 0.09746547f },
        { Curve::CanonCLog3, true, 0.15277891f },
        { Curve::DjiDLog, false, 0.0078f },
        { Curve::DjiDLog, true, 0.14f },
        { Curve::FujifilmFLog, false, 0.00089f },
        { Curve::FujifilmFLog, true, 0.1005377752f },
        { Curve::FujifilmFLog2, false, 0.000889f },
        { Curve::FujifilmFLog2, true, 0.100686685370811f },
        { Curve::LeicaLLog, false, 0.006f },
        { Curve::LeicaLLog, true, 0.138f },
        { Curve::NikonNLog, false, 0.328f },
        { Curve::NikonNLog, true, 452.0f / 1023.0f },
        { Curve::PanasonicVLog, false, 0.01f },
        { Curve::PanasonicVLog, true, 0.181f },
        { Curve::RedLog3G10, false, -0.01f },
        { Curve::RedLog3G10, true, 0.0f },
        { Curve::SonySLog2, false, 0.0f },
        { Curve::SonySLog2, true, 0.030001222851889303f * (876.0f / 1023.0f) + 64.0f / 1023.0f },
        { Curve::SonySLog3, false, 0.01125f },
        { Curve::SonySLog3, true, 171.2102946929f / 1023.0f },
        { Curve::DaVinciIntermediate, false, 0.00262409f },
        { Curve::DaVinciIntermediate, true, 0.02740668f },
        { Curve::FilmlightTLog, false, 0.0f },
        { Curve::FilmlightTLog, true, 0.075f },
    };
    for (const Cut& cut : cuts) {
        const CurveFn f = cut.decoding ? decoder(cut.curve) : encoder(cut.curve);
        const float below = f(std::nextafter(cut.at, -std::numeric_limits<float>::infinity()));
        const float at = f(cut.at);
        const float above = f(std::nextafter(cut.at, std::numeric_limits<float>::infinity()));
        const double bound = kCutJump * std::max(1.0, std::fabs(static_cast<double>(at)));
        EXPECT_LE(std::fabs(static_cast<double>(at) - below), bound)
            << curveInfo(cut.curve).id << (cut.decoding ? " decode" : " encode") << " cut " << cut.at;
        EXPECT_LE(std::fabs(static_cast<double>(above) - at), bound)
            << curveInfo(cut.curve).id << (cut.decoding ? " decode" : " encode") << " cut " << cut.at;
    }
}

struct Grey {
    Curve curve;
    double value;
    double tolerance;
};

TEST(CameraColourCurve, PublishedGreyValues)
{
    const Grey greys[] = {
        { Curve::ACEScc, 0.4135884, 1e-6 },
        { Curve::ACEScct, 0.4135884, 1e-6 },
        { Curve::ArriLogC3, 0.391007, 1e-6 },
        { Curve::ArriLogC4, 0.278396, 1e-6 },
        { Curve::CanonCLog3, 0.343, 5e-4 },
        { Curve::DjiDLog, 408.0 / 1023.0, kTenBitCode },
        { Curve::FujifilmFLog, 470.0 / 1023.0, kTenBitCode },
        { Curve::PanasonicVLog, 433.0 / 1023.0, kTenBitCode },
        { Curve::RedLog3G10, 1.0 / 3.0, 1e-6 },
        { Curve::SonySLog2, 347.0 / 1023.0, kTenBitCode },
        { Curve::SonySLog3, 420.0 / 1023.0, kTenBitCode },
        { Curve::DaVinciIntermediate, 0.336043, 1e-6 },
    };
    for (const Grey& grey : greys) {
        EXPECT_NEAR(encode(grey.curve, 0.18f), grey.value, grey.tolerance) << curveInfo(grey.curve).id;
        EXPECT_NEAR(decode(grey.curve, static_cast<float>(grey.value)), 0.18, 0.18 * grey.tolerance * 20.0)
            << curveInfo(grey.curve).id;
    }
}

TEST(CameraColourCurve, AcesccSpecValues)
{
    const float floorValue = (-16.0f + 9.72f) / 17.52f;
    EXPECT_EQ(encode(Curve::ACEScc, 0.0f), floorValue);
    EXPECT_EQ(encode(Curve::ACEScc, -1.0f), floorValue);
    EXPECT_EQ(encode(Curve::ACEScc, -65504.0f), floorValue);

    const float cap = (std::log2(65504.0f) + 9.72f) / 17.52f;
    EXPECT_EQ(decode(Curve::ACEScc, cap), 65504.0f);
    EXPECT_EQ(decode(Curve::ACEScc, 2.0f), 65504.0f);
    EXPECT_EQ(decode(Curve::ACEScc, std::numeric_limits<float>::infinity()), 65504.0f);
    EXPECT_TRUE(std::isnan(decode(Curve::ACEScc, std::numeric_limits<float>::quiet_NaN())));

    EXPECT_NEAR(encode(Curve::ACEScc, 1.0f), (0.0 + 9.72) / 17.52, 1e-6);
    EXPECT_NEAR(decode(Curve::ACEScc, (9.72f - 15.0f) / 17.52f), std::pow(2.0, -15.0), 1e-10);
}

// Upstream's LogC4 decode switches segment at the linear cut t instead of at t's encoded value 0, so
// linear values just below t encode into [t, 0) and decode through the log segment.
TEST(CameraColourCurve, LogC4DecodeKeepsUpstreamSegmentChoice)
{
    for (float x = kLogC4Cut + kLogC4Cut * kLogC4Slope; x < kLogC4Cut; x += 2e-4f) {
        const float back = decode(Curve::ArriLogC4, encode(Curve::ArriLogC4, x));
        EXPECT_LE(std::fabs(back - x), 2.5e-4f) << x;
    }
    EXPECT_NEAR(encode(Curve::ArriLogC4, kLogC4Cut), 0.0, 1e-7);
    EXPECT_GT(std::fabs(decode(Curve::ArriLogC4, encode(Curve::ArriLogC4, -0.019f)) + 0.019f), 1e-5f);
}
} // namespace
