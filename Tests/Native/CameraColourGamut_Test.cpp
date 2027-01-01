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
#include <set>
#include <string>

#include <gtest/gtest.h>

#include "Engine/Nodes/Color/CameraColour.h"

NATRON_NAMESPACE_USING

namespace {
using namespace CameraColour;

constexpr double kUpstreamConstants = 1e-9;
constexpr double kExact = 1e-12;

struct UpstreamMatrix {
    const char* id;
    Mat3 m;
};

// utilities/GamutConvert.dctl's precomputed matrices, keyed by its enumerators without the i_/o_
// prefix. Its XYZ is D65: the ACES gamuts are adapted to D65 with CAT02.
const UpstreamMatrix kToXyz[] = {
    { "ap0",
      { { { 0.93863094875, -0.00574192055, 0.017566898852 },
          { 0.338093594922, 0.727213902811, -0.065307497733 },
          { 0.000723121511, 0.000818441849, 1.0875161874 } } } },
    { "ap1",
      { { { 0.652418717672, 0.127179925538, 0.170857283842 },
          { 0.268064059194, 0.672464478993, 0.059471461813 },
          { -0.00546992851, 0.005182799977, 1.08934487929 } } } },
    { "p3d65",
      { { { 0.486570948648, 0.265667693169, 0.198217285234 },
          { 0.22897456407, 0.691738521837, 0.079286914094 },
          { -0.0, 0.045113381859, 1.0439443689 } } } },
    { "rec2020",
      { { { 0.636958048301, 0.144616903586, 0.168880975164 },
          { 0.262700212011, 0.677998071519, 0.05930171647 },
          { 0.0, 0.028072693049, 1.06098505771 } } } },
    { "rec709",
      { { { 0.412390799266, 0.357584339384, 0.180480788402 },
          { 0.212639005872, 0.715168678768, 0.072192315361 },
          { 0.019330818716, 0.119194779795, 0.95053215225 } } } },
    { "awg3",
      { { { 0.638007619284, 0.214703856337, 0.097744451431 },
          { 0.291953779, 0.823841041511, -0.11579482051 },
          { 0.002798279032, -0.067034235689, 1.15329370742 } } } },
    { "awg4",
      { { { 0.704858320407, 0.12976029517, 0.115837311474 },
          { 0.254524176404, 0.781477732712, -0.036001909116 },
          { 0.0, 0.0, 1.08905775076 } } } },
    { "rwg",
      { { { 0.735275245906, 0.068609410614, 0.146571270532 },
          { 0.2866940995, 0.842979134017, -0.129673233517 },
          { -0.079680856878, -0.347343216994, 1.51608182463 } } } },
    { "sgamut3",
      { { { 0.706482713192, 0.128801049791, 0.115172164069 },
          { 0.270979670813, 0.786606411221, -0.057586082034 },
          { -0.009677845386, 0.004600037493, 1.09413555865 } } } },
    { "sgamut3cine",
      { { { 0.599083920758, 0.248925516115, 0.102446490178 },
          { 0.215075820116, 0.885068501744, -0.100144321859 },
          { -0.032065849545, -0.027658390679, 1.14878199098 } } } },
    { "vgamut",
      { { { 0.679644469878, 0.15221141244, 0.118600044733 },
          { 0.26068555009, 0.77489446333, -0.03558001342 },
          { -0.009310198218, -0.004612467044, 1.10298041602 } } } },
    { "fgamutc",
      { { { 0.789274967789, 0.02004022988, 0.141140729383 },
          { 0.285007008241, 0.741945697114, -0.026952705355 },
          { 0.0, 0.0, 1.08905775076 } } } },
    { "bmdwg",
      { { { 0.606538368283, 0.220412735329, 0.12350482344 },
          { 0.267992940057, 0.832748409123, -0.10074134918 },
          { -0.02944255416, -0.086612430277, 1.2051127352 } } } },
    { "egamut",
      { { { 0.705396850088, 0.16404132831, 0.081017748654 },
          { 0.280130724091, 0.82020664155, -0.100337365641 },
          { -0.103781511569, -0.072907257027, 1.26574651936 } } } },
    { "egamut2",
      { { { 0.736477700184, 0.130739651087, 0.083238575781 },
          { 0.275069984406, 0.828017790216, -0.103087774621 },
          { -0.124225154248, -0.087159767391, 1.3004426724 } } } },
    { "davinciwg",
      { { { 0.700622392094, 0.148774815123, 0.101058719835 },
          { 0.274118510907, 0.87363189594, -0.147750406847 },
          { -0.098962912883, -0.137895325076, 1.32591598872 } } } },
};

const UpstreamMatrix kFromXyz[] = {
    { "ap0",
      { { { 1.06236610705, 0.008406953654, -0.016655789633 },
          { -0.493941371628, 1.37110952521, 0.090316586974 },
          { -0.000334668577, -0.001037458272, 0.919469647322 } } } },
    { "ap1",
      { { { 1.65885430847, -0.311856975397, -0.243156007126 },
          { -0.662283287108, 1.61219957087, 0.015859126603 },
          { 0.011480566457, -0.009236324924, 0.916686513449 } } } },
    { "p3d65",
      { { { 2.49349691194, -0.931383617919, -0.402710784451 },
          { -0.829488969562, 1.76266406032, 0.023624685842 },
          { 0.035845830244, -0.076172389268, 0.956884524008 } } } },
    { "rec2020",
      { { { 1.71665118797, -0.355670783776, -0.253366281374 },
          { -0.666684351832, 1.61648123664, 0.015768545814 },
          { 0.017639857445, -0.042770613258, 0.942103121235 } } } },
    { "rec709",
      { { { 3.2409699419, -1.53738317757, -0.498610760293 },
          { -0.969243636281, 1.87596750151, 0.041555057407 },
          { 0.055630079697, -0.203976958889, 1.05697151424 } } } },
    { "awg3",
      { { { 1.78906555097, -0.482533863771, -0.200075792936 },
          { -0.639848659902, 1.39639995686, 0.194432291778 },
          { -0.041531545853, 0.082335373554, 0.878868480293 } } } },
    { "awg4",
      { { { 1.50921547224, -0.250597345204, -0.168811475294 },
          { -0.491545451661, 1.36124554593, 0.097282942014 },
          { 0.0, 0.0, 0.918224951158 } } } },
    { "rwg",
      { { { 1.41280648037, -0.17752320099, -0.151770732029 },
          { -0.48620327686, 1.2906964268, 0.15740061473 },
          { -0.037139010853, 0.286375999779, 0.687679778862 } } } },
    { "sgamut3",
      { { { 1.50739989906, -0.245822137385, -0.171611680816 },
          { -0.518151727083, 1.3553912409, 0.125878668162 },
          { 0.015511698158, -0.007872771427, 0.911916365575 } } } },
    { "sgamut3cine",
      { { { 1.84677896929, -0.525986122969, -0.210545211388 },
          { -0.444153262903, 1.25944290281, 0.149399972888 },
          { 0.040855421196, 0.01564088931, 0.868207248699 } } } },
    { "vgamut",
      { { { 1.58901177387, -0.31320448446, -0.180964851528 },
          { -0.534052910449, 1.39601143335, 0.102457671017 },
          { 0.011179448843, 0.003194128241, 0.905535356281 } } } },
    { "fgamutc",
      { { { 1.27946475834, -0.034558820113, -0.166672559633 },
          { -0.491486673948, 1.36108277177, 0.0973811081 },
          { 0.0, 0.0, 0.918224951158 } } } },
    { "bmdwg",
      { { { 1.86635773561, -0.518390508775, -0.234606716542 },
          { -0.600329854462, 1.37811995056, 0.176728109838 },
          { 0.002451481064, 0.086381609339, 0.836767715319 } } } },
    { "egamut",
      { { { 1.52505277041, -0.315913510935, -0.122658264605 },
          { -0.509152559971, 1.33332740873, 0.138284365141 },
          { 0.095715345314, 0.050897443852, 0.787955770285 } } } },
    { "egamut2",
      { { { 1.42776075557, -0.237033581941, -0.110177895085 },
          { -0.461174449232, 1.2944289444, 0.13212985645 },
          { 0.105477884785, 0.064114008399, 0.767299906963 } } } },
    { "davinciwg",
      { { { 1.51667204202, -0.281478047879, -0.146963633237 },
          { -0.464917101233, 1.25142377568, 0.174884608865 },
          { 0.064849047067, 0.109139343711, 0.76141462155 } } } },
};

Gamut
gamutById(const std::string& id)
{
    Gamut g = Gamut::XYZ;

    EXPECT_TRUE(gamutFromId(id, &g)) << id;

    return g;
}

void
expectNear(const Mat3& expected,
           const Mat3& actual,
           double tolerance,
           const std::string& what)
{
    for (int i = 0; i < 3; ++i) {
        for (int j = 0; j < 3; ++j) {
            EXPECT_NEAR(expected[i][j], actual[i][j], tolerance) << what << " [" << i << "][" << j << "]";
        }
    }
}

bool
isWhiteD65(const Xy& w)
{
    const Xy d65 = whitePoint(White::D65);

    return w.x == d65.x && w.y == d65.y;
}

// What GamutConvert.dctl's matrices take each gamut to: XYZ adapted to D65.
Mat3
toXyzD65(Gamut g)
{
    return rgbToXyzAdapted(gamutInfo(g).chromaticities, whitePoint(White::D65), Adaptation::CAT02);
}

std::string
pairName(Gamut in,
         Gamut out,
         Adaptation a,
         bool invert)
{
    return std::string(gamutInfo(in).id) + " -> " + gamutInfo(out).id + " " + adaptationInfo(a).id + (invert ? " inverted" : "");
}

TEST(CameraColourGamut, IdsAreUniqueAndRoundTrip)
{
    std::set<std::string> ids;

    for (int i = 0; i < kGamutCount; ++i) {
        const Gamut g = static_cast<Gamut>(i);
        const GamutInfo& info = gamutInfo(g);

        EXPECT_EQ(g, info.gamut);
        EXPECT_TRUE(ids.insert(info.id).second) << info.id;
        EXPECT_EQ(g, gamutById(info.id));
    }
    Gamut untouched = Gamut::Rec709;
    EXPECT_FALSE(gamutFromId("i_rec709", &untouched));
    EXPECT_EQ(Gamut::Rec709, untouched);

    for (int i = 0; i < kAdaptationCount; ++i) {
        const Adaptation a = static_cast<Adaptation>(i);
        Adaptation found = Adaptation::None;

        EXPECT_TRUE(adaptationFromId(adaptationInfo(a).id, &found));
        EXPECT_EQ(a, found);
    }
}

TEST(CameraColourGamut, MenuOrderAndLabels)
{
    const char* labels[] = { "XYZ", "XYZ D65", "ACES 2065-1", "ACEScg", "P3D65", "Rec.2020", "Rec.709",
                             "Arri Wide Gamut 3", "Arri Wide Gamut 4", "Red Wide Gamut RGB", "Sony SGamut3",
                             "Sony SGamut3Cine", "Panasonic V-Gamut", "Fujifilm F-GamutC", "Blackmagic Wide Gamut",
                             "Filmlight E-Gamut", "Filmlight E-Gamut2", "DaVinci Wide Gamut", "Canon Cinema Gamut",
                             "DJI D-Gamut", "GoPro Protune Native", "Adobe RGB", "P3D60", "P3DCI" };

    ASSERT_EQ(static_cast<int>(sizeof(labels) / sizeof(labels[0])), kMenuGamutCount);
    for (int i = 0; i < kMenuGamutCount; ++i) {
        EXPECT_STREQ(labels[i], gamutInfo(static_cast<Gamut>(i)).label);
    }
    EXPECT_EQ(kMenuGamutCount + 1, kGamutCount);
    EXPECT_FALSE(gamutInfo(Gamut::XYZ).isRgb);
    EXPECT_FALSE(gamutInfo(Gamut::XYZD65).isRgb);
}

TEST(CameraColourGamut, NpmMatchesUpstreamConstants)
{
    for (const UpstreamMatrix& u : kToXyz) {
        const Gamut g = gamutById(u.id);
        const Chromaticities& chr = gamutInfo(g).chromaticities;

        if (isWhiteD65(chr.w)) {
            expectNear(u.m, npm(chr), kUpstreamConstants, std::string(u.id) + " npm");
        }
        expectNear(u.m, toXyzD65(g), kUpstreamConstants, std::string(u.id) + " to XYZ D65");
    }
    for (const UpstreamMatrix& u : kFromXyz) {
        const Gamut g = gamutById(u.id);

        expectNear(u.m, inverse(toXyzD65(g)), kUpstreamConstants, std::string(u.id) + " from XYZ D65");
    }
}

TEST(CameraColourGamut, RowSumsAreTheWhite)
{
    const std::array<double, 3> d65 = xyToXyz(whitePoint(White::D65));

    for (int i = 0; i < kGamutCount; ++i) {
        const GamutInfo& info = gamutInfo(static_cast<Gamut>(i));

        if (!info.isRgb) {
            continue;
        }

        const std::array<double, 3> white = xyToXyz(info.chromaticities.w);
        const std::array<double, 3> native = matVec(npm(info.chromaticities), { 1., 1., 1. });

        for (Adaptation a : { Adaptation::CAT02, Adaptation::Bradford }) {
            const std::array<double, 3> adapted = matVec(rgbToXyzAdapted(info.chromaticities, whitePoint(White::D65), a), { 1., 1., 1. });

            for (int k = 0; k < 3; ++k) {
                EXPECT_NEAR(white[k], native[k], kExact) << info.id;
                EXPECT_NEAR(d65[k], adapted[k], kExact) << info.id << " " << adaptationInfo(a).id;
            }
        }
    }
}

TEST(CameraColourGamut, AdaptedRgbToRgbKeepsWhite)
{
    for (int i = 0; i < kGamutCount; ++i) {
        for (int o = 0; o < kGamutCount; ++o) {
            const Gamut in = static_cast<Gamut>(i);
            const Gamut out = static_cast<Gamut>(o);

            if (!gamutInfo(in).isRgb || !gamutInfo(out).isRgb) {
                continue;
            }
            for (Adaptation a : { Adaptation::CAT02, Adaptation::Bradford }) {
                const std::array<double, 3> w = matVec(gamutConvertMatrix(in, out, a, false), { 1., 1., 1. });

                for (int k = 0; k < 3; ++k) {
                    EXPECT_NEAR(1., w[k], kExact) << pairName(in, out, a, false);
                }
            }
        }
    }
}

TEST(CameraColourGamut, EveryPairRoundTrips)
{
    for (int i = 0; i < kGamutCount; ++i) {
        for (int o = 0; o < kGamutCount; ++o) {
            const Gamut in = static_cast<Gamut>(i);
            const Gamut out = static_cast<Gamut>(o);

            for (int ai = 0; ai < kAdaptationCount; ++ai) {
                const Adaptation a = static_cast<Adaptation>(ai);
                const Mat3 forward = gamutConvertMatrix(in, out, a, false);

                expectNear(identity(), multiply(gamutConvertMatrix(out, in, a, false), forward), kExact, pairName(in, out, a, false) + " and back");
                expectNear(identity(), multiply(gamutConvertMatrix(in, out, a, true), forward), kExact, pairName(in, out, a, true) + " after forward");
            }
        }
    }
}

TEST(CameraColourGamut, IdentityCases)
{
    for (int i = 0; i < kGamutCount; ++i) {
        const Gamut g = static_cast<Gamut>(i);

        for (int ai = 0; ai < kAdaptationCount; ++ai) {
            const Adaptation a = static_cast<Adaptation>(ai);

            EXPECT_EQ(identity(), gamutConvertMatrix(g, g, a, false)) << gamutInfo(g).id;
            EXPECT_EQ(identity(), gamutConvertMatrix(g, g, a, true)) << gamutInfo(g).id;
        }
    }
    for (int ai = 0; ai < kAdaptationCount; ++ai) {
        const Adaptation a = static_cast<Adaptation>(ai);

        for (bool invert : { false, true }) {
            EXPECT_EQ(identity(), gamutConvertMatrix(Gamut::XYZ, Gamut::XYZD65, a, invert));
            EXPECT_EQ(identity(), gamutConvertMatrix(Gamut::XYZD65, Gamut::XYZ, a, invert));
        }
    }
    EXPECT_EQ(identity(), inverse(Mat3 {}));
    EXPECT_EQ(identity(), cat(whitePoint(White::ACES), whitePoint(White::D65), Adaptation::None));
    EXPECT_EQ(identity(), cat(whitePoint(White::D65), whitePoint(White::D65), Adaptation::CAT02));
}

TEST(CameraColourGamut, XyzSemantics)
{
    const Gamut ap0 = Gamut::ACES2065_1;
    const Chromaticities& chr = gamutInfo(ap0).chromaticities;
    const Xy d65 = whitePoint(White::D65);

    for (Adaptation a : { Adaptation::CAT02, Adaptation::Bradford }) {
        expectNear(npm(chr), gamutConvertMatrix(ap0, Gamut::XYZ, a, false), kExact, "ap0 -> xyz");
        expectNear(inverse(npm(chr)), gamutConvertMatrix(Gamut::XYZ, ap0, a, false), kExact, "xyz -> ap0");
        expectNear(rgbToXyzAdapted(chr, d65, a), gamutConvertMatrix(ap0, Gamut::XYZD65, a, false), kExact, "ap0 -> xyz_d65");
        expectNear(inverse(rgbToXyzAdapted(chr, d65, a)), gamutConvertMatrix(Gamut::XYZD65, ap0, a, false), kExact, "xyz_d65 -> ap0");
    }
    for (int i = 0; i < kGamutCount; ++i) {
        const Gamut g = static_cast<Gamut>(i);

        for (bool invert : { false, true }) {
            EXPECT_EQ(gamutConvertMatrix(g, Gamut::XYZ, Adaptation::None, invert), gamutConvertMatrix(g, Gamut::XYZD65, Adaptation::None, invert)) << gamutInfo(g).id;
            EXPECT_EQ(gamutConvertMatrix(Gamut::XYZ, g, Adaptation::None, invert), gamutConvertMatrix(Gamut::XYZD65, g, Adaptation::None, invert)) << gamutInfo(g).id;
        }
    }
}

TEST(CameraColourGamut, AdaptationChoiceMatters)
{
    const Mat3 cat02 = gamutConvertMatrix(Gamut::ACES2065_1, Gamut::Rec709, Adaptation::CAT02, false);
    const Mat3 bradford = gamutConvertMatrix(Gamut::ACES2065_1, Gamut::Rec709, Adaptation::Bradford, false);
    const Mat3 none = gamutConvertMatrix(Gamut::ACES2065_1, Gamut::Rec709, Adaptation::None, false);

    EXPECT_GT(std::fabs(cat02[0][0] - bradford[0][0]), 1e-4);
    EXPECT_GT(std::fabs(bradford[0][0] - none[0][0]), 1e-4);
    expectNear(cat02, none, kExact, "ap0 -> rec709 none is the CAT02 conversion");

    // Between two D65 gamuts there is nothing to adapt.
    const Mat3 d65 = gamutConvertMatrix(Gamut::Rec2020, Gamut::Rec709, Adaptation::CAT02, false);
    EXPECT_EQ(d65, gamutConvertMatrix(Gamut::Rec2020, Gamut::Rec709, Adaptation::Bradford, false));
    expectNear(d65, gamutConvertMatrix(Gamut::Rec2020, Gamut::Rec709, Adaptation::None, false), kExact, "rec2020 -> rec709 none");
}

TEST(CameraColourGamut, FloatMatrixApplication)
{
    const Mat3f m = toFloat(gamutConvertMatrix(Gamut::Rec709, Gamut::XYZ, Adaptation::CAT02, false));
    float rgb[3] = { 1.f, 0.f, 0.f };

    applyMatrix(m, rgb);
    EXPECT_FLOAT_EQ(0.412390799266f, rgb[0]);
    EXPECT_FLOAT_EQ(0.212639005872f, rgb[1]);
    EXPECT_FLOAT_EQ(0.019330818716f, rgb[2]);
}
} // namespace
