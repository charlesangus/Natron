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

#include "Engine/Nodes/Scene/UsdIncludes.h"

#include "Global/Macros.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <fstream>
#include <iterator>
#include <map>
#include <memory>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include <OpenImageIO/imageio.h>
#include <pxr/base/gf/vec2d.h>
#include <pxr/base/gf/vec3d.h>
#include <pxr/usd/sdf/layer.h>
#include <pxr/usd/usd/attribute.h>
#include <pxr/usd/usd/prim.h>
#include <pxr/usd/usd/stage.h>

#include "CyclesTestUtils.h"
#include "Engine/Nodes/Scene/CyclesAovs.h"
#include "Engine/Nodes/Scene/HydraRenderImpl.h"
#include "Engine/Nodes/Scene/MoonRayAovs.h"
#include "Engine/Nodes/Scene/RenderDelegates.h"
#include "LightLevelsTestUtils.h"

NATRON_NAMESPACE_USING

using namespace LightLevelsTestUtils;

namespace {
typedef std::map<std::string, PXR_NS::VtValue> RenderSettings;

double
lightInput(const PXR_NS::UsdPrim& prim,
           const char* name,
           double fallback)
{
    float value = static_cast<float>(fallback);
    prim.GetAttribute(PXR_NS::TfToken(name)).Get(&value);

    return value;
}

} // anon namespace

TEST(DelegateLightFeaturesPart1, IntegratorReproducesTheDiskAndRectLevels)
{
    std::size_t checked = 0;
    for (const LightCase& c : lightCases("unused.exr", 1.)) {
        const std::string name = c.name;
        const bool disk = name.find("disk") != std::string::npos;
        const bool rect = name.find("rect") != std::string::npos;
        if (!disk && !rect) {
            continue;
        }
        PXR_NS::SdfLayerRefPtr layer = PXR_NS::SdfLayer::CreateAnonymous(".usda");
        ASSERT_TRUE(layer->ImportFromString(litCard(c.light, c.metersPerUnit))) << name;
        PXR_NS::UsdStageRefPtr stage = PXR_NS::UsdStage::Open(layer);
        ASSERT_TRUE(bool(stage)) << name;
        const PXR_NS::UsdPrim prim = stage->GetPrimAtPath(PXR_NS::SdfPath(disk ? "/World/Disk" : "/World/Panel"));
        ASSERT_TRUE(prim.IsValid()) << name;

        PXR_NS::GfVec3d centre(0.);
        prim.GetAttribute(PXR_NS::TfToken("xformOp:translate")).Get(&centre);
        bool normalize = false;
        prim.GetAttribute(PXR_NS::TfToken("inputs:normalize")).Get(&normalize);
        double radiance = lightInput(prim, "inputs:intensity", 1.);
        EmitterSurface surface;
        double area = 0.;
        if (disk) {
            const double radius = lightInput(prim, "inputs:radius", 0.5);
            surface = diskEmitter(centre, radius);
            area = M_PI * radius * radius;
        } else {
            const double width = lightInput(prim, "inputs:width", 1.);
            const double height = lightInput(prim, "inputs:height", 1.);
            surface = rectEmitter(centre, width, height);
            area = width * height;
        }
        if (normalize) {
            radiance /= area;
        }
        const double level = kAlbedo / M_PI * surfaceIrradiance(surface, PXR_NS::GfVec3d(0.), PXR_NS::GfVec3d(0., 0., 1.), radiance);
        std::printf("[          ] %s: integrated %.5f, expected %.5f\n", c.name, level, c.expected);
        EXPECT_NEAR(c.expected, level, 0.005 * c.expected) << name;
        ++checked;
    }
    EXPECT_EQ(4u, checked);
}

TEST(DelegateLightFeaturesPart1, ShapingReferencesMatchHandValues)
{
    EXPECT_NEAR(1., coneFactor(5., 20., 0.5), 1e-12);
    EXPECT_NEAR(0.84375, coneFactor(12.5, 20., 0.5), 1e-12);
    EXPECT_NEAR(0.5, coneFactor(15., 20., 0.5), 1e-12);
    EXPECT_NEAR(0., coneFactor(25., 20., 0.5), 1e-12);
    EXPECT_NEAR(1., coneFactor(19., 20., 0.), 1e-12);

    EXPECT_NEAR(1., focusFactor(0., 4.)[0], 1e-12);
    EXPECT_NEAR(0.0625, focusFactor(60., 4.)[1], 1e-12);
    EXPECT_NEAR(0., focusFactor(90., 4.)[2], 1e-12);
    const PXR_NS::GfVec3d tinted = focusFactor(60., 4., PXR_NS::GfVec3d(0.2, 0.4, 1.));
    EXPECT_NEAR(0.25, tinted[0], 1e-12);
    EXPECT_NEAR(0.4375, tinted[1], 1e-12);
    EXPECT_NEAR(1., tinted[2], 1e-12);

    EXPECT_NEAR(60., iesProfileAngle(30., 0.5), 1e-12);
    EXPECT_NEAR(120., iesProfileAngle(150., -0.5), 1e-12);
    EXPECT_NEAR(30., iesProfileAngle(30., 0.), 1e-12);

    IesProfile profile;
    profile.angles = { 0., 45., 90., 135., 180. };
    profile.candela = { 100., 60., 20., 40., 80. };
    EXPECT_NEAR(100., iesCandela(profile, 0.), 1e-12);
    EXPECT_NEAR(80., iesCandela(profile, 22.5), 1e-12);
    EXPECT_NEAR(30., iesCandela(profile, 112.5), 1e-12);

    IesProfile linear;
    linear.angles = { 0., 180. };
    linear.candela = { 100., 0. };
    EXPECT_NEAR(50., iesMeanCandela(linear), 1e-3);
    IesProfile even;
    even.angles = { 0., 90., 180. };
    even.candela = { 7., 7., 7. };
    EXPECT_NEAR(7., iesMeanCandela(even), 1e-3);

    const PXR_NS::GfVec3d warm = blackbodyRgb(3200.);
    const PXR_NS::GfVec3d cool = blackbodyRgb(9000.);
    EXPECT_GT(warm[0], warm[2]);
    EXPECT_LT(cool[0], cool[2]);
}

TEST(DelegateLightFeaturesPart1, IesFileHoldsTheProfile)
{
    IesProfile profile;
    profile.angles = { 0., 90., 180. };
    profile.candela = { 10., 5., 1. };
    std::string path;
    {
        const IesFile file(profile);
        path = file.path();
        std::ifstream in(path);
        const std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
        EXPECT_NE(std::string::npos, text.find("TILT=NONE\n1 -1 1 3 1 1 2 0 0 0\n1 1 0\n0 90 180\n0\n10 5 1\n")) << text;
    }
    EXPECT_FALSE(std::filesystem::exists(path));
}

namespace {
struct DomeTexture {
    int width = 0;
    int height = 0;
    std::vector<float> rgb;
};

bool
readTexture(const std::string& path,
            DomeTexture* texture)
{
    std::unique_ptr<OIIO::ImageInput> in = OIIO::ImageInput::open(path);
    if (!in) {
        ADD_FAILURE() << OIIO::geterror();

        return false;
    }
    const OIIO::ImageSpec& spec = in->spec();
    EXPECT_EQ(OIIO::TypeDesc::HALF, spec.format.basetype) << path;
    if (spec.nchannels != 3) {
        ADD_FAILURE() << path << " has " << spec.nchannels << " channels";

        return false;
    }
    texture->width = spec.width;
    texture->height = spec.height;
    texture->rgb.assign(std::size_t(spec.width) * spec.height * 3, 0.f);
    if (!in->read_image(0, 0, 0, 3, OIIO::TypeDesc::FLOAT, texture->rgb.data())) {
        ADD_FAILURE() << in->geterror();

        return false;
    }

    return true;
}

PXR_NS::GfVec3d
texel(const DomeTexture& texture,
      int x,
      int y,
      bool wrap)
{
    x = wrap ? ((x % texture.width) + texture.width) % texture.width : std::min(texture.width - 1, std::max(0, x));
    y = std::min(texture.height - 1, std::max(0, y));
    const float* p = &texture.rgb[(std::size_t(y) * texture.width + x) * 3];

    return PXR_NS::GfVec3d(p[0], p[1], p[2]);
}

PXR_NS::GfVec3d
bilinear(const DomeTexture& texture,
         const PXR_NS::GfVec2d& uv,
         bool wrap)
{
    const double x = uv[0] * texture.width - 0.5;
    const double y = uv[1] * texture.height - 0.5;
    const int x0 = static_cast<int>(std::floor(x));
    const int y0 = static_cast<int>(std::floor(y));
    const double fx = x - x0;
    const double fy = y - y0;

    return (1. - fy) * ((1. - fx) * texel(texture, x0, y0, wrap) + fx * texel(texture, x0 + 1, y0, wrap))
        + fy * ((1. - fx) * texel(texture, x0, y0 + 1, wrap) + fx * texel(texture, x0 + 1, y0 + 1, wrap));
}

// What texture holds toward direction. A direction the format maps to a whole curve (the poles of
// a latlong, -Z of a ball or an angular map) is averaged over that curve, where the environment's
// odd terms cancel.
PXR_NS::GfVec3d
sampleDome(const DomeTexture& texture,
           DomeTextureFormatEnum format,
           const PXR_NS::GfVec3d& direction)
{
    const bool latlong = (format == eDomeTextureFormatLatlong) || (format == eDomeTextureFormatAutomatic);
    const bool disc = (format == eDomeTextureFormatMirroredBall) || (format == eDomeTextureFormatAngular);
    const int samples = 64;
    if (latlong && (std::abs(direction[1]) > 0.999)) {
        const double v = direction[1] > 0. ? 0. : 1.;
        PXR_NS::GfVec3d sum(0.);
        for (int i = 0; i < samples; ++i) {
            sum += bilinear(texture, PXR_NS::GfVec2d((i + 0.5) / samples, v), true);
        }

        return sum / samples;
    }
    if (disc && (direction[2] < -0.999)) {
        PXR_NS::GfVec3d sum(0.);
        for (int i = 0; i < samples; ++i) {
            const double phi = 2. * M_PI * (i + 0.5) / samples;
            sum += bilinear(texture, PXR_NS::GfVec2d(0.5 * (1. + std::cos(phi)), 0.5 * (1. - std::sin(phi))), false);
        }

        return sum / samples;
    }

    return bilinear(texture, domeTextureCoordinate(format, direction), latlong);
}

} // anon namespace

TEST(DelegateLightFeaturesPart1, DomeTexturesHoldTheEnvironmentAtEachAxis)
{
    const PXR_NS::GfVec3d away = environmentColour(PXR_NS::GfVec3d(0., 0., -1.));
    const PXR_NS::GfVec3d toward = environmentColour(PXR_NS::GfVec3d(0., 0., 1.));
    EXPECT_GT((toward - away).GetLength(), 0.5);

    const EnvironmentTextures textures;
    const DomeTextureFormatEnum formats[] = { eDomeTextureFormatAutomatic, eDomeTextureFormatLatlong, eDomeTextureFormatMirroredBall, eDomeTextureFormatAngular, eDomeTextureFormatCubeMapVerticalCross };
    const PXR_NS::GfVec3d axes[] = { PXR_NS::GfVec3d(1., 0., 0.), PXR_NS::GfVec3d(-1., 0., 0.), PXR_NS::GfVec3d(0., 1., 0.),
                                     PXR_NS::GfVec3d(0., -1., 0.), PXR_NS::GfVec3d(0., 0., 1.), PXR_NS::GfVec3d(0., 0., -1.) };
    for (const DomeTextureFormatEnum format : formats) {
        DomeTexture texture;
        if (!readTexture(textures.path(format), &texture)) {
            continue;
        }
        int width = 0;
        int height = 0;
        domeTextureSize(format, &width, &height);
        EXPECT_EQ(width, texture.width) << domeTextureFormatToken(format);
        EXPECT_EQ(height, texture.height) << domeTextureFormatToken(format);
        EXPECT_LE(std::max(width, height), 64) << domeTextureFormatToken(format);
        for (const PXR_NS::GfVec3d& axis : axes) {
            const PXR_NS::GfVec3d expected = environmentColour(axis);
            const PXR_NS::GfVec3d sampled = sampleDome(texture, format, axis);
            for (int c = 0; c < 3; ++c) {
                EXPECT_NEAR(expected[c], sampled[c], 0.01 * std::max(0.1, expected[c]))
                    << domeTextureFormatToken(format) << " toward (" << axis[0] << ", " << axis[1] << ", " << axis[2] << "), channel " << c;
            }
        }
    }
}

TEST(DelegateLightFeaturesPart1, DomeMappingsInvertEachOther)
{
    const DomeTextureFormatEnum formats[] = { eDomeTextureFormatLatlong, eDomeTextureFormatMirroredBall, eDomeTextureFormatAngular, eDomeTextureFormatCubeMapVerticalCross };
    const PXR_NS::GfVec3d directions[] = { PXR_NS::GfVec3d(0.3, 0.4, 0.866), PXR_NS::GfVec3d(-0.7, 0.2, 0.3), PXR_NS::GfVec3d(0.1, -0.8, -0.4), PXR_NS::GfVec3d(0.5, 0.5, -0.6) };
    for (const DomeTextureFormatEnum format : formats) {
        for (const PXR_NS::GfVec3d& raw : directions) {
            const PXR_NS::GfVec3d d = raw.GetNormalized();
            const PXR_NS::GfVec2d uv = domeTextureCoordinate(format, d);
            PXR_NS::GfVec3d back;
            ASSERT_TRUE(domeTexelDirection(format, uv[0], uv[1], &back)) << domeTextureFormatToken(format);
            EXPECT_NEAR(1., PXR_NS::GfDot(d, back.GetNormalized()), 1e-9) << domeTextureFormatToken(format);
        }
    }
}

namespace {
enum ExpectationKindEnum {
    eExpectationMatches,
    eExpectationKnownFactor,
    eExpectationKnownLevel,
    eExpectationIgnored,
};

// What a delegate does with a feature: matches UsdLux, scales the UsdLux level by a known factor,
// holds the probes at a level of its own where the UsdLux level is 0 and a factor of it says
// nothing, or ignores the feature, rendering as the case's baseline does.
struct Expectation {
    ExpectationKindEnum kind = eExpectationMatches;
    PXR_NS::GfVec3d factor = PXR_NS::GfVec3d(1.);
    // One factor per probe, for a feature the delegate scales differently across the probes.
    std::vector<PXR_NS::GfVec3d> probeFactors;
    PXR_NS::GfVec3d level = PXR_NS::GfVec3d(0.);
    std::string reason;
};

Expectation
matches()
{
    return Expectation();
}

Expectation
knownFactor(const PXR_NS::GfVec3d& factor,
            const std::string& reason)
{
    Expectation e;
    e.kind = eExpectationKnownFactor;
    e.factor = factor;
    e.reason = reason;

    return e;
}

Expectation
knownFactor(double factor,
            const std::string& reason)
{
    return knownFactor(PXR_NS::GfVec3d(factor), reason);
}

Expectation
knownFactors(const std::vector<double>& factors,
             const std::string& reason)
{
    Expectation e;
    e.kind = eExpectationKnownFactor;
    e.reason = reason;
    for (const double factor : factors) {
        e.probeFactors.push_back(PXR_NS::GfVec3d(factor));
    }

    return e;
}

Expectation
knownLevel(double level,
           const std::string& reason)
{
    Expectation e;
    e.kind = eExpectationKnownLevel;
    e.level = PXR_NS::GfVec3d(level);
    e.reason = reason;

    return e;
}

Expectation
ignoredFeature(const std::string& reason)
{
    Expectation e;
    e.kind = eExpectationIgnored;
    e.reason = reason;

    return e;
}

std::string
describe(const Expectation& e)
{
    char text[96];
    switch (e.kind) {
    case eExpectationMatches:
        return "matches";
    case eExpectationKnownFactor:
        if (!e.probeFactors.empty()) {
            return "factors per probe";
        }
        std::snprintf(text, sizeof(text), "factor (%.4g %.4g %.4g)", e.factor[0], e.factor[1], e.factor[2]);
        return text;
    case eExpectationKnownLevel:
        std::snprintf(text, sizeof(text), "level %.4g", e.level[0]);
        return text;
    case eExpectationIgnored:
        return "ignored";
    }

    return "";
}

// A region of a case's frame and the UsdLux level of the card there.
struct FeatureProbe {
    std::string name;
    CardRegion region;
    PXR_NS::GfVec3d expected;
};

struct WeightedScene {
    double weight;
    std::string usda;
};

// Groups of cases that share no frame with another group, so that a delegate's cases can be spread
// over several tests without rendering any frame twice.
enum FeatureSetEnum {
    eFeatureSetLightInputs,
    eFeatureSetSpotShaping,
    eFeatureSetIes,
    eFeatureSetShadowsAndDomes,
};

struct FeatureCase {
    std::string name;
    FeatureSetEnum set = eFeatureSetLightInputs;
    std::string usda;
    int size = kSize;
    std::vector<FeatureProbe> probes;
    // Renders on the same delegate whose weighted levels add to each probe's expected level, for a
    // feature such as the specular multiplier whose effect depends on the delegate's BRDF.
    std::vector<WeightedScene> references;
    // The scene without the feature; empty when removing it leaves nothing to compare with.
    std::string baseline;
    // The level the tolerance is a fraction of when the expected level is near 0.
    double floor = 0.;
    // The same for the comparison with the baseline, when the baseline is at another scale than the
    // expected level; floor when 0.
    double baselineFloor = 0.;
    // The level under which a reference frame makes the case vacuous, so that it fails instead.
    double referenceFloor = 0.;
    double tolerance = kTolerance;
    std::string toleranceReason;
    Expectation storm;
    Expectation cycles;
    Expectation moonRay;

    FeatureCase& expect(const Expectation& onStorm,
                        const Expectation& onCycles,
                        const Expectation& onMoonRay)
    {
        storm = onStorm;
        cycles = onCycles;
        moonRay = onMoonRay;

        return *this;
    }

    FeatureCase& within(double fraction,
                        const std::string& reason)
    {
        tolerance = fraction;
        toleranceReason = reason;

        return *this;
    }
};

FeatureCase
featureCase(const std::string& name,
            const std::string& usda,
            int size,
            const std::vector<FeatureProbe>& probes,
            const std::string& baseline = std::string(),
            double floor = 0.)
{
    FeatureCase c;
    c.name = name;
    c.usda = usda;
    c.size = size;
    c.probes = probes;
    c.baseline = baseline;
    c.floor = floor;

    return c;
}

std::vector<FeatureProbe>
frameProbe(const PXR_NS::GfVec3d& expected,
           int size = kSize)
{
    FeatureProbe probe;
    probe.name = "frame";
    probe.region = wholeFrame(size);
    probe.expected = expected;

    return std::vector<FeatureProbe>(1, probe);
}

const int kRegionSize = 64;
const int kProbeReach = 2;
const double kSpotHeight = 10.;
const double kSpotRadius = 0.1;
const double kSpotCamera = 30.;
const double kDiffuseLevel = kAlbedo / M_PI;

// A small sphere light kSpotHeight over the card, aimed down -Z (or up +Z when flipped), with the
// given ShapingAPI inputs.
std::string
spotLight(const std::string& shaping,
          double intensity,
          bool flipped = false)
{
    return "    def SphereLight \"Spot\" (prepend apiSchemas = [\"ShapingAPI\"]) {\n"
           "        float inputs:radius = "
        + usdNumber(kSpotRadius) + "\n" + "        float inputs:intensity = " + usdNumber(intensity) + "\n" + "        bool inputs:normalize = 0\n" + shaping
        + "        double3 xformOp:translate = (0, 0, " + usdNumber(kSpotHeight) + ")\n"
        + (flipped ? "        float3 xformOp:rotateXYZ = (180, 0, 0)\n"
                     "        uniform token[] xformOpOrder = [\"xformOp:translate\", \"xformOp:rotateXYZ\"]\n"
                   : "        uniform token[] xformOpOrder = [\"xformOp:translate\"]\n")
        + "    }\n";
}

// The radiance that gives the card under the spot an irradiance of 1 straight below it.
double
spotIntensity()
{
    return kSpotHeight * kSpotHeight / (M_PI * kSpotRadius * kSpotRadius);
}

CardOptions
spotCard()
{
    CardOptions options;
    options.cameraHeight = kSpotCamera;

    return options;
}

// The card level kSpotHeight below a spot of radiance intensity, its shaping giving shape(offAxis)
// toward a direction offAxis degrees from the spot's axis.
std::function<PXR_NS::GfVec3d(double, double)>
spotLevel(double intensity,
          bool flipped,
          const std::function<PXR_NS::GfVec3d(double)>& shape)
{
    return [intensity, flipped, shape](double x, double y) {
        const double d2 = x * x + y * y + kSpotHeight * kSpotHeight;
        const double cosine = kSpotHeight / std::sqrt(d2);
        const double down = std::acos(cosine) * 180. / M_PI;
        const double irradiance = intensity * M_PI * (kSpotRadius * kSpotRadius / d2) * cosine;

        return kDiffuseLevel * irradiance * shape(flipped ? 180. - down : down);
    };
}

// A probe on the card where the spot's light leaves offAxis degrees from straight down.
FeatureProbe
spotProbe(double offAxis,
          const std::function<PXR_NS::GfVec3d(double, double)>& level)
{
    char name[32];
    std::snprintf(name, sizeof(name), "%g deg", offAxis);
    FeatureProbe probe;
    probe.name = name;
    probe.region = cardRegionAt(kSpotHeight * std::tan(offAxis * M_PI / 180.), 0., kSpotCamera, kProbeReach, kRegionSize);
    probe.expected = regionAverage(probe.region, kSpotCamera, level, kRegionSize);

    return probe;
}

std::vector<FeatureProbe>
spotProbes(const std::vector<double>& offAxes,
           double intensity,
           bool flipped,
           const std::function<PXR_NS::GfVec3d(double)>& shape)
{
    std::vector<FeatureProbe> probes;
    for (const double offAxis : offAxes) {
        probes.push_back(spotProbe(offAxis, spotLevel(intensity, flipped, shape)));
    }

    return probes;
}

// The brightest probe level without the shaping, so that a probe meant to be dark is held to a
// fraction of what the light would give it unshaped.
double
unshapedFloor(const std::vector<double>& offAxes,
              double intensity,
              bool flipped)
{
    double floor = 0.;
    for (const FeatureProbe& probe : spotProbes(offAxes, intensity, flipped, [](double) { return PXR_NS::GfVec3d(1.); })) {
        floor = std::max(floor, probe.expected[0]);
    }

    return floor;
}

std::string
sun(const std::string& extra,
    const char* schemas = nullptr)
{
    return std::string("    def DistantLight \"Sun\"") + (schemas ? std::string(" (prepend apiSchemas = [\"") + schemas + "\"])" : std::string()) + " {\n"
        + "        float inputs:angle = 0.53\n"
          "        float inputs:intensity = 1\n"
          "        bool inputs:normalize = 1\n"
        + extra + "    }\n";
}

std::string
whiteDome(const std::string& path,
          const std::string& extra)
{
    return "    def DomeLight \"Dome\" {\n"
           "        asset inputs:texture:file = @"
        + path + "@\n" + "        token inputs:texture:format = \"latlong\"\n" + "        float inputs:intensity = 1\n" + extra + "    }\n";
}

std::string
domeLight(const std::string& path,
          const char* format)
{
    return "    def DomeLight \"Dome\" {\n"
           "        asset inputs:texture:file = @"
        + path + "@\n" + "        token inputs:texture:format = \"" + format + "\"\n" + "        float inputs:intensity = 1\n" + "    }\n";
}

// A sphere of radius 2 forty units over the card, as in lightCases().
std::string
farSphere(const std::string& extra)
{
    return "    def SphereLight \"Bulb\" {\n"
           "        float inputs:radius = 2\n"
           "        float inputs:intensity = "
        + usdNumber(40. * 40. / (M_PI * 4.)) + "\n" + "        bool inputs:normalize = 0\n" + extra
        + "        double3 xformOp:translate = (0, 0, 40)\n"
          "        uniform token[] xformOpOrder = [\"xformOp:translate\"]\n"
          "    }\n";
}

PXR_NS::GfVec3d
farSphereLevel()
{
    const double intensity = 40. * 40. / (M_PI * 4.);
    const auto level = [intensity](double x, double y) {
        const double d2 = x * x + y * y + 40. * 40.;
        const double cosine = 40. / std::sqrt(d2);

        return PXR_NS::GfVec3d(kDiffuseLevel * intensity * M_PI * (4. / d2) * cosine);
    };

    return regionAverage(wholeFrame(), 10., level);
}

std::string
cylinder(double intensity,
         bool normalize)
{
    return "    def CylinderLight \"Tube\" {\n"
           "        float inputs:radius = 1\n"
           "        float inputs:length = 8\n"
           "        float inputs:intensity = "
        + usdNumber(intensity) + "\n" + "        bool inputs:normalize = " + (normalize ? "1" : "0") + "\n"
        + "        double3 xformOp:translate = (0, 0, 40)\n"
          "        uniform token[] xformOpOrder = [\"xformOp:translate\"]\n"
          "    }\n";
}

// The files the cases read, which must outlive the renders.
struct FeatureFixtures {
    WhiteEnvironment white;
    EnvironmentTextures domes;
    IesProfile profile;
    std::unique_ptr<IesFile> ies;

    FeatureFixtures()
    {
        profile.angles = { 0., 45., 90., 135., 180. };
        profile.candela = { 100., 60., 20., 40., 80. };
        ies.reset(new IesFile(profile));
    }
};

std::vector<FeatureCase>
featureCases(const FeatureFixtures& fixtures)
{
    std::vector<FeatureCase> cases;
    std::size_t grouped = 0;
    const auto group = [&cases, &grouped](FeatureSetEnum set) {
        for (; grouped < cases.size(); ++grouped) {
            cases[grouped].set = set;
        }
    };
    const std::string none;

    {
        const double intensity = 100.;
        const double area = 2. * M_PI * 1. * 8.;
        const EmitterSurface tube = cylinderEmitter(PXR_NS::GfVec3d(0., 0., 40.), 1., 8.);
        const auto level = [&tube, intensity](double x, double y) {
            return PXR_NS::GfVec3d(kDiffuseLevel * surfaceIrradiance(tube, PXR_NS::GfVec3d(x, y, 0.), PXR_NS::GfVec3d(0., 0., 1.), intensity, 64));
        };
        const PXR_NS::GfVec3d expected = regionAverage(wholeFrame(), 10., level, kSize, 2);
        cases.push_back(featureCase("cylinder", litCard(cylinder(intensity, false), 1.), kSize, frameProbe(expected), litCard(none, 1.))
                            .expect(matches(), ignoredFeature("Cycles has no cylinder light, so the card renders under its grey world fallback for a scene with no lights"), matches()));
        cases.push_back(featureCase("normalized cylinder", litCard(cylinder(intensity * area, true), 1.), kSize, frameProbe(expected), litCard(cylinder(intensity * area, false), 1.))
                            .expect(matches(), ignoredFeature("Cycles has no cylinder light"), matches()));
    }

    for (const double kelvin : { 3200., 9000. }) {
        const std::string temperature = "        bool inputs:enableColorTemperature = 1\n"
                                        "        float inputs:colorTemperature = "
            + usdNumber(kelvin) + "\n";
        const PXR_NS::GfVec3d colour = blackbodyRgb(kelvin);
        const std::string kelvinName = usdNumber(kelvin) + " K";
        const PXR_NS::GfVec3d sphereLevel = farSphereLevel();
        cases.push_back(featureCase("colour temperature " + kelvinName + ", sphere", litCard(farSphere(temperature), 1.), kSize,
                                    frameProbe(PXR_NS::GfCompMult(sphereLevel, colour)), litCard(farSphere(none), 1.))
                            .expect(matches(), matches(), matches()));
        cases.push_back(featureCase("colour temperature " + kelvinName + ", dome", litCard(whiteDome(fixtures.white.path(), temperature), 1.), kSize,
                                    frameProbe(kAlbedo * colour), litCard(whiteDome(fixtures.white.path(), none), 1.))
                            .expect(matches(), matches(), matches()));
    }

    cases.push_back(featureCase("diffuse 0.5", litCard(sun("        float inputs:diffuse = 0.5\n"), 1.), kSize, frameProbe(PXR_NS::GfVec3d(0.5 * kDiffuseLevel)),
                                litCard(sun(none), 1.))
                        .expect(matches(), ignoredFeature("Cycles applies the diffuse multiplier only at 0"), ignoredFeature("MoonRay applies the diffuse multiplier only at 0")));
    cases.push_back(featureCase("diffuse 0", litCard(sun("        float inputs:diffuse = 0\n"), 1.), kSize, frameProbe(PXR_NS::GfVec3d(0.)), litCard(sun(none), 1.), kDiffuseLevel)
                        .expect(matches(), matches(), matches()));

    {
        // The specular part is the glossy card's level less that of the same card with no diffuse
        // colour, measured on the delegate itself, as only the scale of it is UsdLux's to set.
        CardOptions glossy;
        glossy.specularWorkflow = false;
        glossy.roughness = 0.4;
        glossy.ior = 1.5;
        CardOptions glossOnly = glossy;
        glossOnly.diffuseColor = 0.;
        const std::string plain = litCard(sun(none), 1., glossy);
        const std::string gloss = litCard(sun(none), 1., glossOnly);

        FeatureCase twice = featureCase("specular 2", litCard(sun("        float inputs:specular = 2\n"), 1., glossy), kSize, frameProbe(PXR_NS::GfVec3d(0.)), plain, kDiffuseLevel);
        twice.references = { { 1., plain }, { 1., gloss } };
        twice.referenceFloor = 0.05 * kDiffuseLevel;
        cases.push_back(twice.expect(matches(), ignoredFeature("Cycles applies the specular multiplier only at 0"), ignoredFeature("MoonRay applies the specular multiplier only at 0")));

        FeatureCase off = featureCase("specular 0", litCard(sun("        float inputs:specular = 0\n"), 1., glossy), kSize, frameProbe(PXR_NS::GfVec3d(0.)), plain, kDiffuseLevel);
        off.references = { { 1., plain }, { -1., gloss } };
        off.referenceFloor = 0.05 * kDiffuseLevel;
        cases.push_back(off.expect(matches(), matches(), matches()));
    }
    group(eFeatureSetLightInputs);

    const double spot = spotIntensity();
    const std::string unshapedSpot = litCard(spotLight(none, spot), 1., spotCard());
    {
        const std::vector<double> angles = { 8., 24. };
        const std::string cone = "        float inputs:shaping:cone:angle = 20\n";
        cases.push_back(featureCase("cone 20", litCard(spotLight(cone, spot), 1., spotCard()), kRegionSize,
                                    spotProbes(angles, spot, false, [](double offAxis) { return PXR_NS::GfVec3d(coneFactor(offAxis, 20., 0.)); }), unshapedSpot,
                                    unshapedFloor(angles, spot, false))
                            .expect(matches(), matches(), matches()));
    }
    {
        const std::vector<double> angles = { 12.5, 15., 17.5 };
        const std::string hard = "        float inputs:shaping:cone:angle = 20\n";
        const std::string cone = hard + "        float inputs:shaping:cone:softness = 0.5\n";
        cases.push_back(featureCase("cone 20 softness 0.5", litCard(spotLight(cone, spot), 1., spotCard()), kRegionSize,
                                    spotProbes(angles, spot, false, [](double offAxis) { return PXR_NS::GfVec3d(coneFactor(offAxis, 20., 0.5)); }),
                                    litCard(spotLight(hard, spot), 1., spotCard()), unshapedFloor(angles, spot, false))
                            .expect(ignoredFeature("Storm's lighting has no cone softness"), matches(), matches()));
    }
    {
        const std::vector<double> angles = { 5., 20., 28. };
        const PXR_NS::GfVec3d tint(0.2, 0.5, 0.8);
        cases.push_back(featureCase("focus 4", litCard(spotLight("        float inputs:shaping:focus = 4\n", spot), 1., spotCard()), kRegionSize,
                                    spotProbes(angles, spot, false, [](double offAxis) { return focusFactor(offAxis, 4.); }), unshapedSpot, unshapedFloor(angles, spot, false))
                            .expect(matches(), matches(), ignoredFeature("MoonRay's spot light has no focus")));
        cases.push_back(featureCase("focus 4 tinted",
                                    litCard(spotLight("        float inputs:shaping:focus = 4\n"
                                                      "        color3f inputs:shaping:focusTint = (0.2, 0.5, 0.8)\n",
                                                      spot),
                                            1., spotCard()),
                                    kRegionSize, spotProbes(angles, spot, false, [tint](double offAxis) { return focusFactor(offAxis, 4., tint); }),
                                    litCard(spotLight("        float inputs:shaping:focus = 4\n", spot), 1., spotCard()), unshapedFloor(angles, spot, false))
                            .expect(ignoredFeature("Storm's lighting has no focus tint"), matches(), ignoredFeature("MoonRay's spot light has no focus")));
    }
    group(eFeatureSetSpotShaping);
    {
        const IesProfile& profile = fixtures.profile;
        const std::vector<double> angles = { 5., 15., 25. };
        const double peak = 100.;
        const double plainIntensity = spot / peak;
        const std::string file = "        asset inputs:shaping:ies:file = @" + fixtures.ies->path() + "@\n";
        const auto profiled = [&profile](double scale) {
            return [&profile, scale](double offAxis) { return PXR_NS::GfVec3d(iesCandela(profile, iesProfileAngle(offAxis, scale))); };
        };
        const std::string unshaped = litCard(spotLight(none, plainIntensity), 1., spotCard());
        const double floor = peak * unshapedFloor(angles, plainIntensity, false);
        const double baselineFloor = unshapedFloor(angles, plainIntensity, false);
        // ShapingAPI's cone angle of 90 would leave the card dark under a spot aimed up.
        const std::string unconfined = "        float inputs:shaping:cone:angle = 180\n";
        const std::size_t first = cases.size();

        cases.push_back(featureCase("ies", litCard(spotLight(file, plainIntensity), 1., spotCard()), kRegionSize, spotProbes(angles, plainIntensity, false, profiled(0.)), unshaped, floor)
                            .expect(ignoredFeature("Storm's lighting has no IES profiles"), matches(), ignoredFeature("MoonRay has no IES profiles")));
        cases.push_back(featureCase("ies angleScale 0.5", litCard(spotLight(file + "        float inputs:shaping:ies:angleScale = 0.5\n", plainIntensity), 1., spotCard()), kRegionSize,
                                    spotProbes(angles, plainIntensity, false, profiled(0.5)), litCard(spotLight(file, plainIntensity), 1., spotCard()), floor)
                            .expect(ignoredFeature("Storm's lighting has no IES profiles"), matches(), ignoredFeature("MoonRay has no IES profiles")));
        cases.push_back(featureCase("ies angleScale -0.5, aimed up", litCard(spotLight(file + unconfined + "        float inputs:shaping:ies:angleScale = -0.5\n", plainIntensity, true), 1., spotCard()),
                                    kRegionSize, spotProbes(angles, plainIntensity, true, profiled(-0.5)), litCard(spotLight(file + unconfined, plainIntensity, true), 1., spotCard()), floor)
                            .expect(ignoredFeature("Storm's lighting has no IES profiles"), matches(), ignoredFeature("MoonRay has no IES profiles")));
        const double mean = iesMeanCandela(profile);
        cases.push_back(featureCase("ies normalize", litCard(spotLight(file + "        bool inputs:shaping:ies:normalize = 1\n", plainIntensity), 1., spotCard()), kRegionSize,
                                    spotProbes(angles, plainIntensity, false, [profiled, mean](double offAxis) { return profiled(0.)(offAxis) / mean; }),
                                    litCard(spotLight(file, plainIntensity), 1., spotCard()), floor / mean)
                            .expect(ignoredFeature("Storm's lighting has no IES profiles"), matches(), ignoredFeature("MoonRay has no IES profiles")));
        for (std::size_t i = first; i < cases.size(); ++i) {
            cases[i].baselineFloor = baselineFloor;
            cases[i].within(0.08, "Cycles interpolates IES profiles cubically between their angles where the reference is linear, which on this 45 degree profile parts them by up to 7%");
        }
    }
    group(eFeatureSetIes);

    {
        CardOptions shaded;
        shaded.occluderHalfSize = 10.;
        const std::string control = litCard(sun(none, "ShadowAPI"), 1., shaded);
        cases.push_back(featureCase("shadow under the occluder", control, kSize, frameProbe(PXR_NS::GfVec3d(0.)), none, kDiffuseLevel).expect(knownLevel(kDiffuseLevel, "Storm casts no shadows from scene lights"), matches(), matches()));
        cases.push_back(featureCase("shadow:enable 0", litCard(sun("        bool inputs:shadow:enable = 0\n", "ShadowAPI"), 1., shaded), kSize,
                                    frameProbe(PXR_NS::GfVec3d(kDiffuseLevel)), control, kDiffuseLevel)
                            .expect(matches(), matches(), matches()));
        cases.push_back(featureCase("shadow:color (0.2, 0.5, 0.8)", litCard(sun("        color3f inputs:shadow:color = (0.2, 0.5, 0.8)\n", "ShadowAPI"), 1., shaded), kSize,
                                    frameProbe(kDiffuseLevel * PXR_NS::GfVec3d(0.2, 0.5, 0.8)), control, kDiffuseLevel)
                            .expect(ignoredFeature("Storm casts no shadows from scene lights"), ignoredFeature("Cycles has no shadow colour"), ignoredFeature("MoonRay has no shadow colour")));
        cases.push_back(featureCase("shadow:distance 10", litCard(sun("        float inputs:shadow:distance = 10\n", "ShadowAPI"), 1., shaded), kSize,
                                    frameProbe(PXR_NS::GfVec3d(kDiffuseLevel)), control, kDiffuseLevel)
                            .expect(matches(), ignoredFeature("Cycles has no shadow distance"), matches()));
        const std::string falloff = litCard(sun("        float inputs:shadow:distance = 30\n"
                                                "        float inputs:shadow:falloff = 20\n",
                                                "ShadowAPI"),
                                            1., shaded);
        cases.push_back(featureCase("shadow:distance 30 falloff 20", falloff, kSize, frameProbe(PXR_NS::GfVec3d(0.5 * kDiffuseLevel)), control, kDiffuseLevel)
                            .expect(ignoredFeature("Storm casts no shadows from scene lights"), ignoredFeature("Cycles has no shadow distance or falloff"), ignoredFeature("MoonRay has no shadow falloff")));
        // The occluder sits halfway through the falloff zone, where the linear shadow strength of
        // 0.5 raised to the gamma of 2 leaves a quarter of the shadow.
        cases.push_back(featureCase("shadow:falloffGamma 2",
                                    litCard(sun("        float inputs:shadow:distance = 30\n"
                                                "        float inputs:shadow:falloff = 20\n"
                                                "        float inputs:shadow:falloffGamma = 2\n",
                                                "ShadowAPI"),
                                            1., shaded),
                                    kSize, frameProbe(PXR_NS::GfVec3d(0.75 * kDiffuseLevel)), falloff, kDiffuseLevel)
                            .expect(ignoredFeature("Storm casts no shadows from scene lights"), ignoredFeature("Cycles has no shadow falloff gamma"), ignoredFeature("MoonRay has no shadow falloff gamma")));
    }

    {
        const PXR_NS::GfVec3d expected = kAlbedo * environmentCardLevel();
        const DomeTextureFormatEnum formats[] = { eDomeTextureFormatAutomatic, eDomeTextureFormatLatlong, eDomeTextureFormatMirroredBall, eDomeTextureFormatAngular, eDomeTextureFormatCubeMapVerticalCross };
        for (const DomeTextureFormatEnum format : formats) {
            const std::string& path = fixtures.domes.path(format);
            const bool latlong = (format == eDomeTextureFormatAutomatic) || (format == eDomeTextureFormatLatlong);
            const Expectation latlongOnly = latlong ? matches() : ignoredFeature("reads dome textures as latlong only");
            const Expectation cycles = (latlong || (format == eDomeTextureFormatMirroredBall)) ? matches() : ignoredFeature("Cycles reads dome textures as latlong or mirroredBall only");
            cases.push_back(featureCase(std::string("dome ") + domeTextureFormatToken(format), litCard(domeLight(path, domeTextureFormatToken(format)), 1.), kSize, frameProbe(expected),
                                        latlong ? none : litCard(domeLight(path, "latlong"), 1.))
                                .expect(latlongOnly, cycles, latlongOnly));
        }
    }
    group(eFeatureSetShadowsAndDomes);

    return cases;
}

bool
chromatic(const PXR_NS::GfVec3d& v)
{
    return (std::abs(v[0] - v[1]) > 1e-6) || (std::abs(v[1] - v[2]) > 1e-6);
}

double
channelMean(const PXR_NS::GfVec3d& v)
{
    return (v[0] + v[1] + v[2]) / 3.;
}

bool
withinTolerance(const PXR_NS::GfVec3d& measured,
                const PXR_NS::GfVec3d& expected,
                double tolerance,
                double floor)
{
    for (int c = 0; c < 3; ++c) {
        if (std::abs(measured[c] - expected[c]) > tolerance * std::max(std::abs(expected[c]), floor)) {
            return false;
        }
    }

    return true;
}

std::string
levelText(const PXR_NS::GfVec3d& v,
          bool colour)
{
    char text[64];
    if (colour) {
        std::snprintf(text, sizeof(text), "%.4f (%.4f %.4f %.4f)", channelMean(v), v[0], v[1], v[2]);
    } else {
        std::snprintf(text, sizeof(text), "%.4f", channelMean(v));
    }

    return text;
}

class FrameCache {
public:
    FrameCache(const std::string& renderer,
               const RenderSettings& settings)
        : _renderer(renderer)
        , _settings(settings)
    {
    }

    const std::vector<float>* frame(const std::string& usda,
                                    int size)
    {
        const std::string key = std::to_string(size) + "\n" + usda;
        std::map<std::string, std::vector<float>>::const_iterator found = _frames.find(key);
        if (found != _frames.end()) {
            return &found->second;
        }
        std::vector<float> rgba;
        if (!renderLitCard(_renderer, usda, _settings, &rgba, size)) {
            return nullptr;
        }

        return &(_frames[key] = rgba);
    }

private:
    std::string _renderer;
    RenderSettings _settings;
    std::map<std::string, std::vector<float>> _frames;
};

void
expectFeatures(const char* delegate,
               const std::string& renderer,
               const RenderSettings& settings,
               Expectation FeatureCase::* expectation,
               const std::vector<FeatureSetEnum>& sets = { eFeatureSetLightInputs, eFeatureSetSpotShaping, eFeatureSetIes, eFeatureSetShadowsAndDomes })
{
    const FeatureFixtures fixtures;
    FrameCache cache(renderer, settings);
    for (const FeatureCase& c : featureCases(fixtures)) {
        if (std::find(sets.begin(), sets.end(), c.set) == sets.end()) {
            continue;
        }
        const Expectation& e = c.*expectation;
        const std::vector<float>* frame = cache.frame(c.usda, c.size);
        if (!frame) {
            ADD_FAILURE() << delegate << ", " << c.name << ": no frame";
            continue;
        }
        std::vector<const std::vector<float>*> references;
        bool referenced = true;
        for (const WeightedScene& reference : c.references) {
            references.push_back(cache.frame(reference.usda, c.size));
            referenced = referenced && references.back();
        }
        if (!referenced) {
            ADD_FAILURE() << delegate << ", " << c.name << ": no reference frame";
            continue;
        }
        if ((e.kind == eExpectationIgnored) && c.baseline.empty()) {
            ADD_FAILURE() << delegate << ", " << c.name << ": an ignored feature needs a baseline to compare with";
            continue;
        }
        for (std::size_t probeIndex = 0; probeIndex < c.probes.size(); ++probeIndex) {
            const FeatureProbe& probe = c.probes[probeIndex];
            PXR_NS::GfVec3d expected = probe.expected;
            for (std::size_t i = 0; i < references.size(); ++i) {
                const PXR_NS::GfVec3d reference = regionMean(*references[i], probe.region, c.size);
                EXPECT_GE(channelMean(reference), c.referenceFloor) << delegate << ", " << c.name << ", " << probe.name << ": reference " << i
                                                                    << " renders too dark for the case to measure anything";
                expected += c.references[i].weight * reference;
            }
            const PXR_NS::GfVec3d measured = regionMean(*frame, probe.region, c.size);
            const bool asUsdLux = withinTolerance(measured, expected, c.tolerance, c.floor);
            const PXR_NS::GfVec3d factor = (probeIndex < e.probeFactors.size()) ? e.probeFactors[probeIndex] : e.factor;
            const bool asFactor = withinTolerance(measured, PXR_NS::GfCompMult(expected, factor), c.tolerance, c.floor);
            const bool asLevel = withinTolerance(measured, e.level, c.tolerance, c.floor);

            bool asBaseline = false;
            bool baselineMeasured = false;
            PXR_NS::GfVec3d baseline(0.);
            if (!c.baseline.empty() && ((e.kind == eExpectationIgnored) || !asUsdLux)) {
                const std::vector<float>* without = cache.frame(c.baseline, c.size);
                if (without) {
                    baselineMeasured = true;
                    baseline = regionMean(*without, probe.region, c.size);
                    asBaseline = withinTolerance(measured, baseline, c.tolerance, std::max((c.baselineFloor > 0.) ? c.baselineFloor : c.floor, std::abs(channelMean(baseline))));
                }
            }

            char ratioText[96] = "-";
            if (std::abs(channelMean(expected)) > 1e-9) {
                if (chromatic(expected) || chromatic(measured)) {
                    std::snprintf(ratioText, sizeof(ratioText), "%.4f (%.4f %.4f %.4f)", channelMean(measured) / channelMean(expected), measured[0] / expected[0],
                                  measured[1] / expected[1], measured[2] / expected[2]);
                } else {
                    std::snprintf(ratioText, sizeof(ratioText), "%.4f", channelMean(measured) / channelMean(expected));
                }
            }
            std::string verdict;
            if (asUsdLux) {
                verdict = "matches";
            } else if (asBaseline) {
                verdict = "ignored";
            } else if ((e.kind == eExpectationKnownFactor && asFactor) || (e.kind == eExpectationKnownLevel && asLevel)) {
                verdict = describe(e);
            } else {
                verdict = std::string("differs, ratio ") + ratioText;
            }
            const bool colour = chromatic(expected) || chromatic(measured);
            std::printf("[ FEATURE  ] %-7s | %-34s | %-7s | measured %s | expected %s | ratio %s | expect %s | verdict %s%s%s\n", delegate, c.name.c_str(), probe.name.c_str(),
                        levelText(measured, colour).c_str(), levelText(expected, colour).c_str(), ratioText, describe(e).c_str(), verdict.c_str(),
                        baselineMeasured ? (std::string(" | without the feature ") + levelText(baseline, colour)).c_str() : "", c.toleranceReason.empty() ? "" : (" | tolerance: " + c.toleranceReason).c_str());
            std::fflush(stdout);

            bool pass = false;
            switch (e.kind) {
            case eExpectationMatches:
                pass = asUsdLux;
                break;
            case eExpectationKnownFactor:
                pass = asFactor;
                break;
            case eExpectationKnownLevel:
                pass = asLevel;
                break;
            case eExpectationIgnored:
                pass = asBaseline;
                break;
            }
            EXPECT_TRUE(pass) << delegate << ", " << c.name << ", " << probe.name << ": expected " << describe(e) << (e.reason.empty() ? "" : " (" + e.reason + ")") << ", measured "
                              << verdict;
        }
    }
    HydraRender::releaseAllCpuEngines();
}
} // anon namespace

TEST(DelegateLightFeaturesPart1, StormMatchesUsdLux)
{
    if (!stormOrSkip()) {
        return;
    }
    expectFeatures("Storm", kRenderDelegateStormId, RenderSettings(), &FeatureCase::storm);
}

TEST(DelegateLightFeaturesPart1, CyclesMatchesUsdLux)
{
    if (!CyclesTestUtils::cyclesOrSkip()) {
        return;
    }
    expectFeatures("Cycles", kRenderDelegateCyclesId, cyclesSettings(true), &FeatureCase::cycles);
}

// One ctest entry runs a whole suite, and MoonRay's cases together render longer than the test time
// budget allows one entry, so they are split over two suites by sets that share no frame.
TEST(DelegateLightFeaturesPart2, MoonRayMatchesUsdLuxOnLightInputsAndSpotShaping)
{
    if (!moonRayOrSkip()) {
        return;
    }
    expectFeatures("MoonRay", kMoonRayRendererId, moonRaySettings(), &FeatureCase::moonRay, { eFeatureSetLightInputs, eFeatureSetSpotShaping });
}

TEST(DelegateLightFeaturesPart3, MoonRayMatchesUsdLuxOnIesShadowsAndDomes)
{
    if (!moonRayOrSkip()) {
        return;
    }
    expectFeatures("MoonRay", kMoonRayRendererId, moonRaySettings(), &FeatureCase::moonRay, { eFeatureSetIes, eFeatureSetShadowsAndDomes });
}
