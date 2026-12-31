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
#include <map>
#include <regex>
#include <set>
#include <sstream>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include <QDir>
#include <QFile>
#include <QString>
#include <QTemporaryDir>

#include "Scene/MoonRayShaderTestUtils.h"

NATRON_NAMESPACE_USING
using namespace MoonRayShaderTestUtils;

namespace {
const char* const kModes[] = { "scalar", "vectorized" };
const int kModeCount = 2;

// Every MoonRay closure shader; each must appear in some furnace network.
const char* const kClosureClasses[] = {
    "ND_layer_bsdf",
    "ND_mix_bsdf",
    "ND_add_bsdf",
    "ND_multiply_bsdfF",
    "ND_multiply_bsdfC",
    "ND_surface",
    "ND_mix_surfaceshader",
    "ND_oren_nayar_diffuse_bsdf",
    "ND_burley_diffuse_bsdf",
    "ND_translucent_bsdf",
    "ND_sheen_bsdf",
    "ND_dielectric_bsdf",
    "ND_conductor_bsdf",
    "ND_generalized_schlick_bsdf",
    "ND_subsurface_bsdf",
    "ND_artistic_ior",
};

// The sphere's silhouette is about 16.5 pixels in radius; 13 keeps antialiased edge pixels out while
// still reaching about 60 degrees of incidence, where microfacet and sheen lobes are most likely to
// gain energy.
const double kDiscRadius = 13.;

// The delegates' dome levels agree with UsdLux within 5% (DelegateLightLevels uses the same bound),
// and a white Lambertian under a unit dome reflects exactly the dome's radiance, so 5% bounds both
// the calibration and the noise of a 500-pixel mean.
const double kFurnaceTolerance = 0.05;

// Two independent renders at 16 samples a pixel, averaged over the disc, of glossy lobes under a
// uniform dome differ by about 0.01; 0.03 is three times that.
const double kNoiseTolerance = 0.03;

const char* const kMaterial = "/World/Looks/Mat";

struct Network {
    std::string name;
    // The terminal's shader prim name and the Shader prims of the network.
    std::string root;
    std::string shaders;
    // The level every channel must reach in the furnace, or a negative number for none.
    double expected;
    // The level every channel must at least reach, or a negative number for none.
    double minimum = -1.;
};

std::string
value(const std::string& type,
      const std::string& name,
      const std::string& text)
{
    return "                " + type + " inputs:" + name + " = " + text + "\n";
}

std::string
link(const std::string& type,
     const std::string& name,
     const std::string& source)
{
    return "                " + type + " inputs:" + name + ".connect = <" + std::string(kMaterial) + "/" + source + ".outputs:out>\n";
}

std::string
closure(const std::string& name,
        const std::string& source)
{
    return link("token", name, source);
}

std::string
prim(const std::string& name,
     const std::string& id,
     const std::string& inputs,
     const std::string& outputType = "token")
{
    return "            def Shader \"" + name + "\"\n            {\n                uniform token info:id = \"" + id + "\"\n" + inputs + "                " + outputType + " outputs:out\n            }\n";
}

std::string
surface(const std::string& name,
        const std::string& bsdf,
        const std::string& extra = std::string())
{
    return prim(name, "ND_surface", closure("bsdf", bsdf) + extra);
}

std::string
whiteDiffuse(const std::string& name,
             double weight = 1.)
{
    std::ostringstream w;
    w << weight;

    return prim(name, "ND_oren_nayar_diffuse_bsdf", value("float", "weight", w.str()) + value("color3f", "color", "(1, 1, 1)") + value("float", "roughness", "0"));
}

std::string
redDiffuse(const std::string& name)
{
    return prim(name, "ND_oren_nayar_diffuse_bsdf", value("color3f", "color", "(0.8, 0.3, 0.2)") + value("float", "roughness", "0.3"));
}

std::string
roughConductor(const std::string& name)
{
    return prim(name, "ND_conductor_bsdf", value("float2", "roughness", "(0.3, 0.3)"));
}

// The nodedef's default ior and extinction are gold's.
std::string
goldConductor(const std::string& name,
              const std::string& roughness)
{
    return prim(name, "ND_conductor_bsdf", value("float2", "roughness", roughness));
}

// F0 is 0.9995 and Fresnel only rises towards grazing, so the conductor reflects all but a trace of
// what multiple scattering hands back to it; at roughness 1 a missing energy compensation loses
// about a third.
std::string
whiteConductor(const std::string& name)
{
    return prim(name, "ND_conductor_bsdf", value("color3f", "ior", "(0.05, 0.05, 0.05)") + value("color3f", "extinction", "(20, 20, 20)") + value("float2", "roughness", "(1, 1)"));
}

// A network whose only terminal shader is a surface over one leaf.
Network
leaf(const std::string& name,
     const std::string& leafPrim,
     double expected = -1.)
{
    return { name, "Surface", surface("Surface", "Leaf") + leafPrim, expected };
}

std::string
stageText(const Network& network)
{
    return "#usda 1.0\n(\n    defaultPrim = \"World\"\n    metersPerUnit = 1\n    upAxis = \"Y\"\n)\n\n"
           "def Xform \"World\"\n{\n"
           "    def Camera \"Cam\"\n    {\n        float focalLength = 35\n        float horizontalAperture = 36\n"
           "        float verticalAperture = 36\n        float2 clippingRange = (0.1, 100)\n"
           "        double3 xformOp:translate = (0, 0, 6)\n        uniform token[] xformOpOrder = [\"xformOp:translate\"]\n    }\n"
           "    def DomeLight \"Furnace\"\n    {\n        float inputs:intensity = 1\n    }\n"
           "    def Sphere \"Ball\" (\n        prepend apiSchemas = [\"MaterialBindingAPI\"]\n    )\n    {\n"
           "        double radius = 2\n        rel material:binding = <"
        + std::string(kMaterial) + ">\n    }\n"
                                   "    def Scope \"Looks\"\n    {\n        def Material \"Mat\"\n        {\n"
                                   "            token outputs:moonray:surface.connect = <"
        + std::string(kMaterial) + "/" + network.root + ".outputs:out>\n" + network.shaders + "        }\n    }\n}\n";
}

// A plain white Lambertian through a class that predates the closures: the furnace's own level, and
// the delegate warnings every MoonRay render gives.
Network
reference()
{
    return { "reference", "Dwa", prim("Dwa", "DwaBaseMaterial", value("color3f", "albedo", "(1, 1, 1)") + value("float", "specular", "0")), 1. };
}

std::vector<Network>
furnaceNetworks()
{
    std::vector<Network> ret;
    ret.push_back(leaf("oren_nayar", whiteDiffuse("Leaf"), 1.));
    ret.push_back(leaf("oren_nayar rough", prim("Leaf", "ND_oren_nayar_diffuse_bsdf", value("color3f", "color", "(1, 1, 1)") + value("float", "roughness", "0.6"))));
    ret.push_back(leaf("burley", prim("Leaf", "ND_burley_diffuse_bsdf", value("color3f", "color", "(1, 1, 1)") + value("float", "roughness", "0.5"))));
    ret.push_back({ "translucent thin-walled", "Surface", surface("Surface", "Leaf", value("bool", "thin_walled", "1")) + prim("Leaf", "ND_translucent_bsdf", value("color3f", "color", "(1, 1, 1)")), -1. });
    ret.push_back(leaf("sheen", prim("Leaf", "ND_sheen_bsdf", value("color3f", "color", "(1, 1, 1)") + value("float", "roughness", "0.3"))));
    ret.push_back(leaf("dielectric R", prim("Leaf", "ND_dielectric_bsdf", value("float", "ior", "1.5") + value("float2", "roughness", "(0.2, 0.2)") + value("string", "scatter_mode", "\"R\""))));
    ret.push_back(leaf("dielectric RT", prim("Leaf", "ND_dielectric_bsdf", value("float", "ior", "1.5") + value("float2", "roughness", "(0.1, 0.1)") + value("string", "scatter_mode", "\"RT\""))));
    ret.push_back(leaf("dielectric T anisotropic", prim("Leaf", "ND_dielectric_bsdf", value("float", "ior", "1.33") + value("float2", "roughness", "(0.1, 0.4)") + value("string", "scatter_mode", "\"T\""))));
    ret.push_back(leaf("conductor", roughConductor("Leaf")));
    ret.push_back(leaf("white conductor", whiteConductor("Leaf"), 1.));
    {
        const std::string artistic = value("color3f", "reflectivity", "(0.9, 0.9, 0.9)") + value("color3f", "edge_color", "(0.95, 0.95, 0.95)");
        ret.push_back(leaf("conductor of artistic_ior",
                           prim("Leaf", "ND_conductor_bsdf", link("color3f", "ior", "Ior") + link("color3f", "extinction", "Extinction") + value("float2", "roughness", "(0.2, 0.2)"))
                               + prim("Ior", "ND_artistic_ior", artistic + value("int", "output", "0"), "color3f")
                               + prim("Extinction", "ND_artistic_ior", artistic + value("int", "output", "1"), "color3f")));
    }
    ret.push_back(leaf("generalized_schlick", prim("Leaf", "ND_generalized_schlick_bsdf", value("color3f", "color0", "(0.9, 0.9, 0.9)") + value("float2", "roughness", "(0.2, 0.2)"))));
    ret.push_back(leaf("subsurface", prim("Leaf", "ND_subsurface_bsdf", value("color3f", "color", "(1, 1, 1)") + value("color3f", "radius", "(0.5, 0.5, 0.5)"))));
    {
        // MoonRay's layering approximates the light passed between coat and base, so the white pair
        // gets only a floor: a tenth is well above what that loses and well below a base the coat
        // blocks.
        Network coated = leaf("layer of dielectric over diffuse",
                              prim("Leaf", "ND_layer_bsdf", closure("top", "Coat") + closure("base", "Base"))
                                  + prim("Coat", "ND_dielectric_bsdf", value("float", "ior", "1.5") + value("float2", "roughness", "(0.1, 0.1)")) + whiteDiffuse("Base"));
        coated.minimum = 0.9;
        ret.push_back(coated);
    }
    ret.push_back(leaf("layer of sheen over conductor",
                       prim("Leaf", "ND_layer_bsdf", closure("top", "Fuzz") + closure("base", "Metal"))
                           + prim("Fuzz", "ND_sheen_bsdf", value("color3f", "color", "(1, 1, 1)")) + roughConductor("Metal")));
    ret.push_back(leaf("mix", prim("Leaf", "ND_mix_bsdf", closure("fg", "A") + closure("bg", "B") + value("float", "mix", "0.5")) + whiteDiffuse("A") + roughConductor("B")));
    ret.push_back(leaf("mix of two white sides", prim("Leaf", "ND_mix_bsdf", closure("fg", "A") + closure("bg", "B") + value("float", "mix", "0.5")) + whiteDiffuse("A") + whiteConductor("B"), 1.));
    ret.push_back(leaf("add of two halves", prim("Leaf", "ND_add_bsdf", closure("in1", "A") + closure("in2", "B")) + whiteDiffuse("A", 0.5) + whiteDiffuse("B", 0.5), 1.));
    ret.push_back(leaf("one closure under two parents",
                       prim("Leaf", "ND_add_bsdf", closure("in1", "HalfA") + closure("in2", "HalfB")) + prim("HalfA", "ND_multiply_bsdfF", closure("in1", "A") + value("float", "in2", "0.5"))
                           + prim("HalfB", "ND_multiply_bsdfF", closure("in1", "A") + value("float", "in2", "0.5")) + whiteDiffuse("A"),
                       1.));
    ret.push_back(leaf("multiply by a float", prim("Leaf", "ND_multiply_bsdfF", closure("in1", "A") + value("float", "in2", "0.5")) + whiteDiffuse("A")));
    ret.push_back(leaf("multiply by a colour", prim("Leaf", "ND_multiply_bsdfC", closure("in1", "A") + value("color3f", "in2", "(1, 0.5, 0.25)")) + whiteDiffuse("A")));
    ret.push_back({ "mix_surfaceshader", "Mix",
                    prim("Mix", "ND_mix_surfaceshader", closure("fg", "SurfaceA") + closure("bg", "SurfaceB") + value("float", "mix", "0.5")) + surface("SurfaceA", "A") + surface("SurfaceB", "B")
                        + whiteDiffuse("A") + roughConductor("B"),
                    -1. });

    return ret;
}

struct Level {
    double rgb[3] = { 0., 0., 0. };

    double max() const { return std::max(rgb[0], std::max(rgb[1], rgb[2])); }
};

// The mean of each colour channel over the disc at the centre of the frame, NaN if any is not finite.
Level
discLevel(const MoonRayRender& render)
{
    Level ret;
    int count = 0;
    const double centre = kSize * 0.5;
    for (int y = 0; y < kSize; ++y) {
        for (int x = 0; x < kSize; ++x) {
            const double dx = x + 0.5 - centre;
            const double dy = y + 0.5 - centre;
            if (dx * dx + dy * dy > kDiscRadius * kDiscRadius) {
                continue;
            }
            const float* p = pixelAt(render, x, y);
            for (int c = 0; c < 3; ++c) {
                ret.rgb[c] += std::isfinite(p[c]) ? (double)p[c] : NAN;
            }
            ++count;
        }
    }
    for (int c = 0; c < 3; ++c) {
        ret.rgb[c] /= count;
    }

    return ret;
}

// The mean alpha over the same disc as discLevel.
double
discAlpha(const MoonRayRender& render)
{
    double sum = 0.;
    int count = 0;
    const double centre = kSize * 0.5;
    for (int y = 0; y < kSize; ++y) {
        for (int x = 0; x < kSize; ++x) {
            const double dx = x + 0.5 - centre;
            const double dy = y + 0.5 - centre;
            if (dx * dx + dy * dy <= kDiscRadius * kDiscRadius) {
                sum += pixelAt(render, x, y)[3];
                ++count;
            }
        }
    }

    return sum / count;
}

std::string
describe(const Level& level)
{
    std::ostringstream ret;
    ret << "(" << level.rgb[0] << ", " << level.rgb[1] << ", " << level.rgb[2] << ")";

    return ret.str();
}

std::set<std::string>
classesOf(const Network& network)
{
    std::set<std::string> ret;
    static const std::regex id("info:id = \"([A-Za-z0-9_]+)\"");
    for (std::sregex_iterator it(network.shaders.begin(), network.shaders.end(), id), end; it != end; ++it) {
        ret.insert((*it)[1].str());
    }

    return ret;
}
} // anon namespace

/*
 * Hand-authored moonray-context networks of the closure shaders on a sphere in a white furnace: a
 * unit dome and no other light, so a surface that conserves energy renders at most 1. Every network
 * is rendered in scalar and in vectorized execution.
 */
class USDRenderMoonRayClosuresTest
    : public MoonRayShaderTest {
protected:
    static std::map<std::string, PXR_NS::VtValue> settingsFor(const char* mode)
    {
        std::map<std::string, PXR_NS::VtValue> ret = pixelSamples(kSamples);
        ret["executionMode"] = PXR_NS::VtValue(std::string(mode));

        return ret;
    }

    virtual std::map<std::string, PXR_NS::VtValue> rendererSettings() const OVERRIDE
    {
        return settingsFor(kModes[0]);
    }

    // USDRead -> USDRenderSettings -> USDRender on MoonRay; false after a gtest failure.
    bool buildStageGraph()
    {
        _read = createNode(QString::fromUtf8(PLUGINID_NATRON_USDREAD));
        NodePtr settings = createNode(QString::fromUtf8(PLUGINID_NATRON_USDRENDERSETTINGS));
        _render = createNode(QString::fromUtf8(PLUGINID_NATRON_USDRENDER));
        EXPECT_TRUE(_read && settings && _render);
        if (!_read || !settings || !_render) {
            return false;
        }
        KnobChoice* renderer = dynamic_cast<KnobChoice*>(_render->getKnobByName(kUSDRenderParamRenderer).get());
        EXPECT_TRUE(renderer != nullptr);
        if (!renderer || !selectEntry(renderer, kMoonRayRendererId)) {
            ADD_FAILURE() << "the Renderer menu has no " << kMoonRayRendererId;

            return false;
        }
        connectNodes(_read, settings, 0, true);
        connectNodes(settings, _render, 0, true);

        return RenderSettingsTestUtils::configure(settings, kCamera, kSize, kSize);
    }

    // Renders each network in each execution mode into (*out)[mode][network]; false after a gtest
    // failure. All of one mode's renders run before the next mode, so that only a mode change makes
    // MoonRay start again.
    bool renderAll(const std::vector<Network>& networks,
                   std::vector<std::vector<MoonRayRender>>* out)
    {
        if (!_dir.isValid() || !buildStageGraph()) {
            ADD_FAILURE() << "no stage graph or temporary directory";

            return false;
        }
        KnobFile* file = dynamic_cast<KnobFile*>(_read->getKnobByName(kUSDReadParamFile).get());
        if (!file) {
            ADD_FAILURE() << "USDRead has no file knob";

            return false;
        }
        std::vector<std::string> paths;
        for (const Network& network : networks) {
            // A path of its own per network: the layer registry hands back a layer still open under
            // the same path with its old contents.
            const QString path = QDir(_dir.path()).filePath(QString::fromUtf8("closures") + QString::number(_files++) + QString::fromUtf8(".usda"));
            QFile stage(path);
            if (!stage.open(QIODevice::WriteOnly) || (stage.write(stageText(network).c_str()) < 0)) {
                ADD_FAILURE() << "cannot write " << path.toStdString();

                return false;
            }
            stage.close();
            paths.push_back(path.toStdString());
        }
        out->assign(kModeCount, std::vector<MoonRayRender>(networks.size()));
        for (int m = 0; m < kModeCount; ++m) {
            HydraRender::setRendererSettings(kMoonRayRendererId, settingsFor(kModes[m]));
            HydraRender::releaseAllCpuEngines();
            for (std::size_t i = 0; i < networks.size(); ++i) {
                SCOPED_TRACE(std::string(kModes[m]) + ": " + networks[i].name);
                file->setValue(paths[i]);
                if (!render(&(*out)[m][i])) {
                    return false;
                }
            }
        }

        return true;
    }

    QTemporaryDir _dir;
    int _files = 0;
};

// Every closure class renders without a node or delegate warning, no network reflects more than the
// furnace gives, the lossless white networks reflect all of it, and the two execution modes agree.
TEST_F(USDRenderMoonRayClosuresTest, EveryClassRendersCleanlyWithinTheFurnace)
{
    if (!moonRayOrSkip()) {
        return;
    }
    std::vector<Network> networks(1, reference());
    const std::vector<Network> furnace = furnaceNetworks();
    networks.insert(networks.end(), furnace.begin(), furnace.end());
    std::set<std::string> covered;
    for (const Network& network : furnace) {
        const std::set<std::string> classes = classesOf(network);
        covered.insert(classes.begin(), classes.end());
    }
    for (const char* shaderClass : kClosureClasses) {
        EXPECT_EQ(1u, covered.count(shaderClass)) << "no furnace network uses " << shaderClass;
    }

    std::vector<std::vector<MoonRayRender>> renders;
    ASSERT_TRUE(renderAll(networks, &renders));
    std::vector<std::vector<Level>> levels(kModeCount);
    for (int m = 0; m < kModeCount; ++m) {
        const MoonRayRender& baseline = renders[m][0];
        EXPECT_TRUE(baseline.warning.empty()) << kModes[m] << ": " << baseline.warning;
        const std::set<std::string> known(baseline.delegateWarnings.begin(), baseline.delegateWarnings.end());
        for (std::size_t i = 0; i < networks.size(); ++i) {
            const std::string where = std::string(kModes[m]) + ", " + networks[i].name;
            const MoonRayRender& r = renders[m][i];
            EXPECT_EQ(std::string::npos, r.warning.find("MoonRay has no shader")) << where << ": " << r.warning;
            EXPECT_TRUE(r.warning.empty()) << where << ": " << r.warning;
            for (const std::string& message : r.delegateWarnings) {
                EXPECT_EQ(1u, known.count(message)) << where << ": delegate warning: " << message;
            }
            const Level level = discLevel(r);
            levels[m].push_back(level);
            EXPECT_LE(level.max(), 1. + kFurnaceTolerance) << where << " reflects more than the furnace gives: " << describe(level);
            if (networks[i].expected >= 0.) {
                for (int c = 0; c < 3; ++c) {
                    EXPECT_NEAR(networks[i].expected, level.rgb[c], kFurnaceTolerance) << where << ", channel " << c << ": " << describe(level);
                }
            }
            if (networks[i].minimum >= 0.) {
                for (int c = 0; c < 3; ++c) {
                    EXPECT_GE(level.rgb[c], networks[i].minimum) << where << ", channel " << c << " loses energy: " << describe(level);
                }
            }
        }
    }
    for (std::size_t i = 0; i < networks.size(); ++i) {
        for (int c = 0; c < 3; ++c) {
            EXPECT_NEAR(levels[0][i].rgb[c], levels[1][i].rgb[c], kNoiseTolerance)
                << networks[i].name << ", channel " << c << ": " << kModes[0] << " " << describe(levels[0][i]) << ", " << kModes[1] << " " << describe(levels[1][i]);
        }
    }
}

// A mix at 0.5, of BSDFs and of surface shaders, renders the average of its two sides alone.
TEST_F(USDRenderMoonRayClosuresTest, AnEvenMixIsTheAverageOfItsSides)
{
    if (!moonRayOrSkip()) {
        return;
    }
    const std::vector<Network> networks = {
        leaf("diffuse alone", redDiffuse("Leaf")),
        leaf("conductor alone", roughConductor("Leaf")),
        leaf("mix_bsdf", prim("Leaf", "ND_mix_bsdf", closure("fg", "A") + closure("bg", "B") + value("float", "mix", "0.5")) + redDiffuse("A") + roughConductor("B")),
        { "mix_surfaceshader", "Mix",
          prim("Mix", "ND_mix_surfaceshader", closure("fg", "SurfaceA") + closure("bg", "SurfaceB") + value("float", "mix", "0.5")) + surface("SurfaceA", "A") + surface("SurfaceB", "B") + redDiffuse("A")
              + roughConductor("B"),
          -1. },
    };
    std::vector<std::vector<MoonRayRender>> renders;
    ASSERT_TRUE(renderAll(networks, &renders));
    for (int m = 0; m < kModeCount; ++m) {
        for (const MoonRayRender& r : renders[m]) {
            EXPECT_TRUE(r.warning.empty()) << kModes[m] << ": " << r.warning;
        }
        const Level a = discLevel(renders[m][0]);
        const Level b = discLevel(renders[m][1]);
        double apart = 0.;
        for (int c = 0; c < 3; ++c) {
            apart = std::max(apart, std::fabs(a.rgb[c] - b.rgb[c]));
        }
        EXPECT_GT(apart, 3. * kNoiseTolerance) << kModes[m] << ": the sides are too alike to tell a mix from either: " << describe(a) << ", " << describe(b);
        for (std::size_t i = 2; i < networks.size(); ++i) {
            const Level mixed = discLevel(renders[m][i]);
            for (int c = 0; c < 3; ++c) {
                EXPECT_NEAR(0.5 * (a.rgb[c] + b.rgb[c]), mixed.rgb[c], kNoiseTolerance)
                    << kModes[m] << ", " << networks[i].name << ", channel " << c << ": " << describe(mixed) << " from " << describe(a) << " and " << describe(b);
            }
        }
    }
}

// A layer whose top has weight 0 renders its base alone; the same top at weight 1 visibly does not,
// so the comparison can fail.
TEST_F(USDRenderMoonRayClosuresTest, ALayerUnderAWeightlessTopIsItsBase)
{
    if (!moonRayOrSkip()) {
        return;
    }
    auto coated = [](const char* name, const char* weight) {
        return leaf(name,
                    prim("Leaf", "ND_layer_bsdf", closure("top", "Coat") + closure("base", "Base"))
                        + prim("Coat", "ND_dielectric_bsdf", value("float", "weight", weight) + value("float", "ior", "2.5") + value("float2", "roughness", "(0.1, 0.1)")) + redDiffuse("Base"));
    };
    const std::vector<Network> networks = { leaf("base alone", redDiffuse("Leaf")), coated("weightless top", "0"), coated("weighted top", "1") };
    std::vector<std::vector<MoonRayRender>> renders;
    ASSERT_TRUE(renderAll(networks, &renders));
    for (int m = 0; m < kModeCount; ++m) {
        for (const MoonRayRender& r : renders[m]) {
            EXPECT_TRUE(r.warning.empty()) << kModes[m] << ": " << r.warning;
        }
        const Level base = discLevel(renders[m][0]);
        const Level weightless = discLevel(renders[m][1]);
        const Level weighted = discLevel(renders[m][2]);
        double apart = 0.;
        for (int c = 0; c < 3; ++c) {
            EXPECT_NEAR(base.rgb[c], weightless.rgb[c], kNoiseTolerance) << kModes[m] << ", channel " << c << ": base " << describe(base) << ", layer " << describe(weightless);
            apart = std::max(apart, std::fabs(base.rgb[c] - weighted.rgb[c]));
        }
        EXPECT_GT(apart, 3. * kNoiseTolerance) << kModes[m] << ": a weighted coat changes nothing: base " << describe(base) << ", coated " << describe(weighted);
    }
}

// Multiple scattering between a conductor's microfacets multiplies its Fresnel colour at every
// bounce, so roughening gold must not make it paler. Compensating with white instead would hand the
// blue channel about as much as the red.
TEST_F(USDRenderMoonRayClosuresTest, ARoughColouredConductorKeepsItsColour)
{
    if (!moonRayOrSkip()) {
        return;
    }
    const std::vector<Network> networks = { leaf("smooth gold", goldConductor("Leaf", "(0.05, 0.05)")), leaf("rough gold", goldConductor("Leaf", "(1, 1)")) };
    std::vector<std::vector<MoonRayRender>> renders;
    ASSERT_TRUE(renderAll(networks, &renders));
    for (int m = 0; m < kModeCount; ++m) {
        for (const MoonRayRender& r : renders[m]) {
            EXPECT_TRUE(r.warning.empty()) << kModes[m] << ": " << r.warning;
        }
        const Level smooth = discLevel(renders[m][0]);
        const Level rough = discLevel(renders[m][1]);
        ASSERT_GT(smooth.rgb[0], 3. * kNoiseTolerance) << kModes[m] << ": " << describe(smooth);
        ASSERT_GT(rough.rgb[0], 3. * kNoiseTolerance) << kModes[m] << ": " << describe(rough);
        const double smoothRatio = smooth.rgb[2] / smooth.rgb[0];
        const double roughRatio = rough.rgb[2] / rough.rgb[0];
        EXPECT_LE(roughRatio, smoothRatio + kFurnaceTolerance) << kModes[m] << ": rough gold is paler than smooth gold: smooth " << describe(smooth) << ", rough " << describe(rough);
    }
}

// A surface of opacity 0 is skipped, so its disc shows the background as the frame's corner does; the
// same surface opaque does not. Alpha takes part because the dome may be invisible to the camera,
// which leaves a black surface and the background alike in colour.
TEST_F(USDRenderMoonRayClosuresTest, ASurfaceOfOpacityZeroShowsTheBackground)
{
    if (!moonRayOrSkip()) {
        return;
    }
    auto black = [](const char* name, const char* opacity) {
        return Network { name, "Surface",
                         surface("Surface", "Leaf", value("float", "opacity", opacity)) + prim("Leaf", "ND_oren_nayar_diffuse_bsdf", value("color3f", "color", "(0, 0, 0)")), -1. };
    };
    const std::vector<Network> networks = { black("opaque", "1"), black("transparent", "0") };
    std::vector<std::vector<MoonRayRender>> renders;
    ASSERT_TRUE(renderAll(networks, &renders));
    for (int m = 0; m < kModeCount; ++m) {
        for (const MoonRayRender& r : renders[m]) {
            EXPECT_TRUE(r.warning.empty()) << kModes[m] << ": " << r.warning;
        }
        const float* background = pixelAt(renders[m][1], 0, 0);
        const Level opaque = discLevel(renders[m][0]);
        const Level transparent = discLevel(renders[m][1]);
        double apart = std::fabs(background[3] - discAlpha(renders[m][0]));
        EXPECT_NEAR(background[3], discAlpha(renders[m][1]), kNoiseTolerance) << kModes[m] << ": alpha";
        for (int c = 0; c < 3; ++c) {
            EXPECT_NEAR(background[c], transparent.rgb[c], kNoiseTolerance) << kModes[m] << ", channel " << c << ": background " << background[c] << ", disc " << describe(transparent);
            apart = std::max(apart, std::fabs(background[c] - opaque.rgb[c]));
        }
        EXPECT_GT(apart, 3. * kNoiseTolerance) << kModes[m] << ": the opaque surface looks like the background: " << describe(opaque);
    }
}
