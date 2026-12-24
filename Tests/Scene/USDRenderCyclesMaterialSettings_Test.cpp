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
#include <fstream>
#include <iostream>
#include <list>
#include <map>
#include <sstream>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include <QString>
#include <QTemporaryDir>

#include <pxr/usd/usd/attribute.h>
#include <pxr/usd/usd/prim.h>
#include <pxr/usd/usd/stage.h>

#include "BaseTest.h"
#include "CyclesTestUtils.h"
#include "RenderBothWays.h"
#include "RenderSettingsTestUtils.h"

#include "Engine/ImageLayerDesc.h"
#include "Engine/KnobFile.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Scene/CyclesAovs.h"
#include "Engine/Nodes/Scene/HydraRenderImpl.h"
#include "Engine/Nodes/Scene/LiveTextureStore.h"
#include "Engine/Nodes/Scene/SceneQueryPool.h"
#include "Engine/Nodes/Scene/Shaders/MaterialSettings.h"
#include "Engine/Nodes/Scene/USDRead.h"
#include "Engine/Nodes/Scene/USDRender.h"
#include "Engine/Nodes/Scene/USDRenderSettings.h"
#include "Engine/ViewIdx.h"

NATRON_NAMESPACE_USING

namespace {
const int kWidth = 320;
const int kHeight = 180;
const int kSamples = 4;
const char* const kFixture = NATRON_TESTS_FIXTURES_DIR "/scene-material-settings.usda";
const char* const kCamera = "/World/Cam";
const char* const kDisplacedMaterial = "Displaced";

// The region mean difference between a bump and a true-displaced plane.
const double kChangedMean = 0.01;
// Two renders of the same scene with the same seed.
const double kSameMean = 1e-3;
// The region mean difference a probe's setting must make, well above what two renders of one scene
// differ by.
const double kProbeChangedMean = 5e-3;

struct Frame {
    std::vector<float> rgba;
    std::string message;
};

// A material setting set to a value other than its default, as the usda text of an attribute.
bool
authoredAttribute(const MaterialSetting& setting,
                  std::string* out)
{
    std::ostringstream text;
    const std::string name = "config:" + setting.configKey;
    switch (setting.type) {
    case MaterialSettingType::Enum: {
        const std::string& defaultName = setting.choices[(std::size_t)setting.defaultChoice].name;
        for (const MaterialSettingChoice& choice : setting.choices) {
            if (choice.name != defaultName) {
                text << "token " << name << " = \"" << choice.name << "\"";
                *out = text.str();

                return true;
            }
        }

        return false;
    }
    case MaterialSettingType::Bool:
        text << "bool " << name << " = " << ((setting.defaultValue != 0.) ? 0 : 1);
        break;
    case MaterialSettingType::Float:
        text << "float " << name << " = " << ((setting.defaultValue == 0.) ? 0.5 : setting.defaultValue * 0.5);
        break;
    case MaterialSettingType::Int:
        text << "int " << name << " = " << (int)(setting.defaultValue + 3.);
        break;
    case MaterialSettingType::String:
        return false;
    }
    *out = text.str();

    return true;
}

// The pixel rectangle, rows counted from the bottom, that the world-space box of the displaced
// plane covers from /World/Cam: a pinhole at (-0.5, 4.5, 13) pitched down 14 degrees, 35 mm lens on
// a 36 x 20.25 mm aperture.
struct Region {
    int x0 = kWidth, y0 = kHeight, x1 = 0, y1 = 0;

    void add(double wx,
             double wy,
             double wz)
    {
        const double pitch = 14. * M_PI / 180.;
        const double dx = wx + 0.5;
        const double dy = wy - 4.5;
        const double dz = wz - 13.;
        const double cx = dx;
        const double cy = dy * std::cos(pitch) - dz * std::sin(pitch);
        const double cz = dy * std::sin(pitch) + dz * std::cos(pitch);
        const double scale = 35. / 18. * (kWidth / 2.);
        const int px = (int)std::lround(kWidth / 2. + cx / -cz * scale);
        const int py = (int)std::lround(kHeight / 2. + cy / -cz * scale);
        x0 = std::min(x0, px);
        x1 = std::max(x1, px);
        y0 = std::min(y0, py);
        y1 = std::max(y1, py);
    }
};

// The mean absolute difference of every channel over the rectangle, clipped to the frame.
double
regionDifference(const Frame& a,
                 const Frame& b,
                 const Region& region)
{
    const int x0 = std::max(0, region.x0);
    const int x1 = std::min(kWidth - 1, region.x1);
    const int y0 = std::max(0, region.y0);
    const int y1 = std::min(kHeight - 1, region.y1);
    double sum = 0.;
    std::size_t count = 0;
    for (int y = y0; y <= y1; ++y) {
        for (int x = x0; x <= x1; ++x) {
            const std::size_t at = ((std::size_t)y * kWidth + (std::size_t)x) * 4;
            for (std::size_t c = 0; c < 4; ++c) {
                sum += std::fabs(a.rgba[at + c] - b.rgba[at + c]);
                ++count;
            }
        }
    }

    return count ? sum / (double)count : -1.;
}

// The mean of the colour channels over the rectangle, clipped to the frame.
double
regionMean(const Frame& frame,
           const Region& region)
{
    const int x0 = std::max(0, region.x0);
    const int x1 = std::min(kWidth - 1, region.x1);
    const int y0 = std::max(0, region.y0);
    const int y1 = std::min(kHeight - 1, region.y1);
    double sum = 0.;
    std::size_t count = 0;
    for (int y = y0; y <= y1; ++y) {
        for (int x = x0; x <= x1; ++x) {
            const std::size_t at = ((std::size_t)y * kWidth + (std::size_t)x) * 4;
            for (std::size_t c = 0; c < 3; ++c) {
                sum += frame.rgba[at + c];
                ++count;
            }
        }
    }

    return count ? sum / (double)count : -1.;
}

double
frameDifference(const Frame& a,
                const Frame& b)
{
    Region all;
    all.x0 = 0;
    all.y0 = 0;
    all.x1 = kWidth - 1;
    all.y1 = kHeight - 1;

    return regionDifference(a, b, all);
}

// The pixels covering the world-space box from /World/Cam.
Region
boxRegion(const double box[6])
{
    Region region;
    for (int corner = 0; corner < 8; ++corner) {
        region.add(box[(corner & 1) ? 3 : 0], box[(corner & 2) ? 4 : 1], box[(corner & 4) ? 5 : 2]);
    }

    return region;
}

// The mean red of a block at the bottom middle of the frame, where only the floor is seen.
double
floorRed(const Frame& frame)
{
    double sum = 0.;
    int count = 0;
    for (int y = 1; y <= 4; ++y) {
        for (int x = kWidth / 2 - 10; x <= kWidth / 2 + 10; ++x) {
            sum += frame.rgba[((std::size_t)y * kWidth + (std::size_t)x) * 4];
            ++count;
        }
    }

    return sum / count;
}

enum class ProbeEffect {
    // The render differs over the box.
    Changes,
    // The box is darker.
    Darkens,
    // The floor shows the setting's value.
    FloorReads,
};

// A scene in which one Cycles setting shows: prims added under /World and the shaders of
// /World/Materials/Probe, which carries the setting.
struct Probe {
    const char* key;
    const char* attribute;
    const char* prims;
    const char* shaders;
    ProbeEffect effect;
    double box[6];
    double value;
    // Renders both ways with the integrator's volume ray marching on.
    bool rayMarching;
};

const Probe kProbes[] = {
    // A fully transparent veil between the lamp and the floor, which shadows the floor only when
    // the veil's transparency does not reach shadow rays. The box is a patch of floor in front of
    // the spheres and clear of their shadows, which the veil hides from the lamp and much of the sky.
    {
        "use_transparent_shadow",
        "bool config:cycles:use_transparent_shadow = 0",
        R"(
    def Mesh "Veil" (
        prepend apiSchemas = ["MaterialBindingAPI"]
    )
    {
        int[] faceVertexCounts = [4]
        int[] faceVertexIndices = [0, 1, 2, 3]
        point3f[] points = [(-6, 4, -6), (-6, 4, 4), (2, 4, 4), (2, 4, -6)]
        rel material:binding = </World/Materials/Probe>
    }
)",
        R"(
            token outputs:cycles:surface.connect = </World/Materials/Probe/Veil.outputs:BSDF>
            def Shader "Veil"
            {
                uniform token info:id = "cycles_transparent_bsdf"
                color3f inputs:color = (1, 1, 1)
                token outputs:BSDF
            }
)",
        ProbeEffect::Darkens,
        { -4.5, 0., 2.5, 0., 0., 5.5 },
        0.,
        false,
    },
    // An emissive panel just above the floor: unsampled as a light, it lights the floor only where
    // diffuse bounces happen to hit it, with other noise.
    {
        "emission_sampling_method",
        "token config:cycles:emission_sampling_method = \"none\"",
        R"(
    def Mesh "Panel" (
        prepend apiSchemas = ["MaterialBindingAPI"]
    )
    {
        int[] faceVertexCounts = [4]
        int[] faceVertexIndices = [0, 1, 2, 3]
        point3f[] points = [(-1, 1.2, 5), (1, 1.2, 5), (1, 1.2, 7), (-1, 1.2, 7)]
        rel material:binding = </World/Materials/Probe>
    }
)",
        R"(
            token outputs:cycles:surface.connect = </World/Materials/Probe/Glow.outputs:Emission>
            def Shader "Glow"
            {
                uniform token info:id = "cycles_emission"
                color3f inputs:color = (1, 0.9, 0.8)
                float inputs:strength = 5
                token outputs:Emission
            }
)",
        ProbeEffect::Changes,
        { -3., 0., 3., 3., 1.2, 9. },
        0.,
        false,
    },
    // A floor bumped steeply everywhere, seen at grazing angles, where uncorrected bumped normals
    // reflect below the surface.
    {
        "use_bump_map_correction",
        "bool config:cycles:use_bump_map_correction = 0",
        R"(
    over "Floor"
    {
        rel material:binding = </World/Materials/Probe>
    }
)",
        R"(
            token outputs:cycles:surface.connect = </World/Materials/Probe/Surface.outputs:BSDF>
            def Shader "Position"
            {
                uniform token info:id = "cycles_geometry"
                point3f outputs:Position
            }
            def Shader "Noise"
            {
                uniform token info:id = "cycles_noise_texture"
                float inputs:scale = 4
                point3f inputs:vector.connect = </World/Materials/Probe/Position.outputs:Position>
                float outputs:Fac
            }
            def Shader "Bump"
            {
                uniform token info:id = "cycles_bump"
                float inputs:strength = 1
                float inputs:distance = 1
                float inputs:height.connect = </World/Materials/Probe/Noise.outputs:Fac>
                normal3f outputs:Normal
            }
            def Shader "Surface"
            {
                uniform token info:id = "cycles_principled_bsdf"
                float inputs:roughness = 0.3
                normal3f inputs:normal.connect = </World/Materials/Probe/Bump.outputs:Normal>
                token outputs:BSDF
            }
)",
        ProbeEffect::Changes,
        { -20., 0., -20., 20., 0., 12. },
        0.,
        false,
    },
    // A lit box of uniform fog: equiangular sampling picks other points along the rays through it.
    {
        "volume_sampling_method",
        "token config:cycles:volume_sampling_method = \"equiangular\"",
        R"(
    def Cube "Fog" (
        prepend apiSchemas = ["MaterialBindingAPI"]
    )
    {
        double size = 3
        double3 xformOp:translate = (0, 1.5, 5)
        uniform token[] xformOpOrder = ["xformOp:translate"]
        rel material:binding = </World/Materials/Probe>
    }
)",
        R"(
            token outputs:cycles:volume.connect = </World/Materials/Probe/Fog.outputs:Volume>
            def Shader "Fog"
            {
                uniform token info:id = "cycles_principled_volume"
                float inputs:density = 0.5
                token outputs:Volume
            }
)",
        ProbeEffect::Changes,
        { -1.5, 0., 3.5, 1.5, 3., 6.5 },
        0.,
        false,
    },
    // The same box with a density that varies in space. Cycles reads a shader's step rate only when
    // it ray marches volumes, and otherwise integrates them with no fixed steps, so this probe turns
    // ray marching on.
    {
        "volume_step_rate",
        "float config:cycles:volume_step_rate = 8",
        R"(
    def Cube "Fog" (
        prepend apiSchemas = ["MaterialBindingAPI"]
    )
    {
        double size = 3
        double3 xformOp:translate = (0, 1.5, 5)
        uniform token[] xformOpOrder = ["xformOp:translate"]
        rel material:binding = </World/Materials/Probe>
    }
)",
        R"(
            token outputs:cycles:volume.connect = </World/Materials/Probe/Fog.outputs:Volume>
            def Shader "Position"
            {
                uniform token info:id = "cycles_geometry"
                point3f outputs:Position
            }
            def Shader "Noise"
            {
                uniform token info:id = "cycles_noise_texture"
                float inputs:scale = 2
                point3f inputs:vector.connect = </World/Materials/Probe/Position.outputs:Position>
                float outputs:Fac
            }
            def Shader "Fog"
            {
                uniform token info:id = "cycles_principled_volume"
                float inputs:density.connect = </World/Materials/Probe/Noise.outputs:Fac>
                token outputs:Volume
            }
)",
        ProbeEffect::Changes,
        { -1.5, 0., 3.5, 1.5, 3., 6.5 },
        0.,
        true,
    },
    // A voxel grid scaled up three times: cubic interpolation reshapes the falloff at its edge.
    {
        "volume_interpolation_method",
        "token config:cycles:volume_interpolation_method = \"cubic\"",
        R"(
    def Volume "Grid" (
        prepend apiSchemas = ["MaterialBindingAPI"]
    )
    {
        double3 xformOp:translate = (1.5, 2, 4)
        double3 xformOp:scale = (3, 3, 3)
        uniform token[] xformOpOrder = ["xformOp:translate", "xformOp:scale"]
        rel field:density = </World/Grid/density>
        rel material:binding = </World/Materials/Probe>

        def OpenVDBAsset "density"
        {
            asset filePath = @)" NATRON_TESTS_FIXTURES_DIR R"(/volume-sphere.0001.vdb@
            token fieldName = "density"
        }
    }
)",
        R"(
            token outputs:cycles:volume.connect = </World/Materials/Probe/Fog.outputs:Volume>
            def Shader "Grid"
            {
                uniform token info:id = "cycles_attribute"
                string inputs:attribute = "density"
                float outputs:Fac
            }
            def Shader "Fog"
            {
                uniform token info:id = "cycles_principled_volume"
                float inputs:density.connect = </World/Materials/Probe/Grid.outputs:Fac>
                token outputs:Volume
            }
)",
        ProbeEffect::Changes,
        { -1.875, 0.5, 2.5, 1.125, 3.5, 5.5 },
        0.,
        false,
    },
    // A floor that emits its material index, which Cycles takes from the pass id.
    {
        "pass_id",
        "int config:cycles:pass_id = 3",
        R"(
    over "Floor"
    {
        rel material:binding = </World/Materials/Probe>
    }
)",
        R"(
            token outputs:cycles:surface.connect = </World/Materials/Probe/Glow.outputs:Emission>
            def Shader "Info"
            {
                uniform token info:id = "cycles_object_info"
                float outputs:material_index
            }
            def Shader "Glow"
            {
                uniform token info:id = "cycles_emission"
                color3f inputs:color = (1, 1, 1)
                float inputs:strength.connect = </World/Materials/Probe/Info.outputs:material_index>
                token outputs:Emission
            }
)",
        ProbeEffect::FloorReads,
        { 0., 0., 0., 0., 0., 0. },
        3.,
        false,
    },
};

const int kProbeCount = (int)(sizeof(kProbes) / sizeof(kProbes[0]));

double
frameSum(const Frame& frame)
{
    double sum = 0.;
    for (float value : frame.rgba) {
        sum += value;
    }

    return sum;
}
} // anon namespace

class USDRenderCyclesMaterialSettingsTest
    : public BaseTest {
protected:
    virtual void SetUp() OVERRIDE
    {
        BaseTest::SetUp();
        useRendererSettings(false);
    }

    static void useRendererSettings(bool rayMarching)
    {
        std::map<std::string, PXR_NS::VtValue> settings = CyclesTestUtils::fixedSampling(kSamples);
        // A displaced plane only moves when it is subdivided and diced.
        settings[kCyclesSubdivisionSurfacesKey] = PXR_NS::VtValue(true);
        settings["natron:dicingRate"] = PXR_NS::VtValue(1.f);
        if (rayMarching) {
            settings["cycles:integrator:volume_ray_marching"] = PXR_NS::VtValue(true);
        }
        HydraRender::setRendererSettings(kRenderDelegateCyclesId, settings);
    }

    virtual void TearDown() OVERRIDE
    {
        _read.reset();
        _render.reset();
        HydraRender::setRendererSettings(kRenderDelegateCyclesId, std::map<std::string, PXR_NS::VtValue>());
        HydraRender::releaseAllCpuEngines();
        SceneQueryPool::instance().releaseIdle();
        LiveTextureStore::instance().clear();
        BaseTest::TearDown();
    }

    // The layer over the fixture: every entry of configs is an attribute line authored on the
    // Material prim of that name, and the displaced plane with its OpenPBR material is added when
    // displaced is set. The fixture's MoonRay-only material is deactivated with the box bound to it:
    // Cycles rightly warns that it finds no surface in it, which would hide a setting's rejection.
    static std::string layerText(const std::map<std::string, std::vector<std::string>>& configs,
                                 bool displaced)
    {
        std::ostringstream text;
        text << "#usda 1.0\n(\n    defaultPrim = \"World\"\n    metersPerUnit = 1\n    subLayers = [@" << kFixture << "@]\n)\n\n"
             << "over \"World\"\n{\n    over \"ImportedBox\" (\n        active = false\n    )\n    {\n    }\n"
             << "    over \"Materials\"\n    {\n"
             << "        over \"ImportedMoonRay\" (\n            active = false\n        )\n        {\n        }\n";
        std::map<std::string, std::vector<std::string>> all = configs;
        for (const std::pair<const std::string, std::vector<std::string>>& entry : all) {
            if (entry.first == kDisplacedMaterial) {
                continue;
            }
            text << "        over \"" << entry.first << "\"\n        {\n";
            for (const std::string& line : entry.second) {
                text << "            " << line << "\n";
            }
            text << "        }\n";
        }
        if (displaced) {
            const std::string path = std::string("</World/Materials/") + kDisplacedMaterial;
            text << "        def Material \"" << kDisplacedMaterial << "\"\n        {\n"
                 << "            token outputs:mtlx:surface.connect = " << path << "/Surface.outputs:out>\n"
                 << "            token outputs:mtlx:displacement.connect = " << path << "/Disp.outputs:out>\n";
            const std::map<std::string, std::vector<std::string>>::const_iterator found = all.find(kDisplacedMaterial);
            if (found != all.end()) {
                for (const std::string& line : found->second) {
                    text << "            " << line << "\n";
                }
            }
            text << "            def Shader \"Surface\"\n            {\n"
                 << "                uniform token info:id = \"ND_open_pbr_surface_surfaceshader\"\n"
                 << "                color3f inputs:base_color = (0.8, 0.8, 0.8)\n"
                 << "                token outputs:out\n            }\n"
                 << "            def Shader \"Disp\"\n            {\n"
                 << "                uniform token info:id = \"ND_displacement_float\"\n"
                 << "                float inputs:displacement = 1\n                float inputs:scale = 1\n"
                 << "                token outputs:out\n            }\n";
            text << "        }\n";
        }
        text << "    }\n";
        if (displaced) {
            text << "    def Mesh \"Displaced\" (\n        prepend apiSchemas = [\"MaterialBindingAPI\"]\n    )\n    {\n"
                 << "        int[] faceVertexCounts = [4]\n        int[] faceVertexIndices = [0, 1, 2, 3]\n"
                 << "        point3f[] points = [(-2.5, 1, 6), (1.5, 1, 6), (1.5, 1, 3), (-2.5, 1, 3)]\n"
                 << "        uniform token subdivisionScheme = \"catmullClark\"\n"
                 << "        rel material:binding = </World/Materials/" << kDisplacedMaterial << ">\n    }\n";
        }
        text << "}\n";

        return text.str();
    }

    // The fixture with the probe's prims and material, set up as layerText() does, with the setting
    // on the material when authored is set.
    static std::string probeLayer(const Probe& probe,
                                  bool authored)
    {
        std::ostringstream text;
        text << "#usda 1.0\n(\n    defaultPrim = \"World\"\n    metersPerUnit = 1\n    subLayers = [@" << kFixture << "@]\n)\n\n"
             << "over \"World\"\n{\n    over \"ImportedBox\" (\n        active = false\n    )\n    {\n    }\n"
             << probe.prims
             << "    over \"Materials\"\n    {\n"
             << "        over \"ImportedMoonRay\" (\n            active = false\n        )\n        {\n        }\n"
             << "        def Material \"Probe\"\n        {\n";
        if (authored) {
            text << "            " << probe.attribute << "\n";
        }
        text << probe.shaders << "        }\n    }\n}\n";

        return text.str();
    }

    // The footprint of the displaced plane both undisplaced and displaced one unit up.
    static Region displacedRegion()
    {
        Region region;
        for (double y : { 1., 2. }) {
            region.add(-2.5, y, 6.);
            region.add(1.5, y, 6.);
            region.add(1.5, y, 3.);
            region.add(-2.5, y, 3.);
        }

        return region;
    }

    // Writes the layer to a path of its own, as the layer registry hands back a layer still open
    // under the same path with its old contents; false after a gtest failure.
    bool write(const std::string& text,
               std::string* path)
    {
        if (!_dir.isValid()) {
            ADD_FAILURE() << "no temporary directory";

            return false;
        }
        *path = (_dir.path() + QString::fromUtf8("/layer") + QString::number(_files++) + QString::fromUtf8(".usda")).toStdString();
        std::ofstream out(path->c_str());
        out << text;
        if (!out) {
            ADD_FAILURE() << "cannot write " << *path;

            return false;
        }
        out.close();
        const PXR_NS::UsdStageRefPtr stage = PXR_NS::UsdStage::Open(*path);
        if (!stage || !stage->GetPrimAtPath(PXR_NS::SdfPath("/World/Materials/Floor"))) {
            ADD_FAILURE() << *path << " does not compose over the fixture";

            return false;
        }

        return true;
    }

    // Renders layer text through USDRead -> USDRenderSettings -> USDRender. The nodes are made on the
    // first call and every later one points the same USDRead at a new layer, so the renderer session
    // lives on unless freshEngine is set. False after a gtest failure.
    bool render(const std::string& text,
                bool freshEngine,
                Frame* out)
    {
        std::string path;
        if (!write(text, &path)) {
            return false;
        }
        if (freshEngine) {
            HydraRender::releaseAllCpuEngines();
        }
        if (!_render) {
            _read = createNode(QString::fromUtf8(PLUGINID_NATRON_USDREAD));
            NodePtr settings = createNode(QString::fromUtf8(PLUGINID_NATRON_USDRENDERSETTINGS));
            _render = createNode(QString::fromUtf8(PLUGINID_NATRON_USDRENDER));
            if (!_read || !settings || !_render) {
                ADD_FAILURE() << "a 3D node is not registered";

                return false;
            }
            KnobChoice* renderer = dynamic_cast<KnobChoice*>(_render->getKnobByName(kUSDRenderParamRenderer).get());
            if (!renderer) {
                ADD_FAILURE() << "USDRender lacks the Renderer knob";

                return false;
            }
            const std::vector<ChoiceOption> entries = renderer->getEntries_mt_safe();
            bool found = false;
            for (std::size_t i = 0; i < entries.size() && !found; ++i) {
                if (entries[i].id == kRenderDelegateCyclesId) {
                    renderer->setValue((int)i);
                    found = true;
                }
            }
            if (!found) {
                ADD_FAILURE() << "the Renderer menu has no " << kRenderDelegateCyclesId;

                return false;
            }
            connectNodes(_read, settings, 0, true);
            connectNodes(settings, _render, 0, true);
            if (!RenderSettingsTestUtils::configure(settings, kCamera, kWidth, kHeight)) {
                return false;
            }
        }
        KnobFile* file = dynamic_cast<KnobFile*>(_read->getKnobByName(kUSDReadParamFile).get());
        if (!file) {
            ADD_FAILURE() << "USDRead lacks the file knob";

            return false;
        }
        file->setValue(path);

        CyclesTestUtils::CodingErrors errors;
        std::list<ImageLayerDesc> layers;
        layers.push_back(ImageLayerDesc::getRGBAComponents());
        std::vector<RenderedPlane> planes;
        std::string error;
        if (!renderNodePlanesDirect(_render, 1., ViewIdx(0), 0, RectI(0, 0, kWidth, kHeight), layers, &planes, &error, true /*byPassCache*/)) {
            ADD_FAILURE() << "renderRoI failed: " << error;

            return false;
        }
        if (planes.size() != 1 || planes[0].pixels.size() != (std::size_t)kWidth * (std::size_t)kHeight * 4) {
            ADD_FAILURE() << "the render is not one RGBA plane of the format";

            return false;
        }
        out->rgba = planes[0].pixels;
        QString message;
        int type = (int)eMessageTypeInfo;
        _render->getPersistentMessage(&message, &type, false);
        out->message = (_render->hasPersistentMessage() && type != (int)eMessageTypeInfo) ? message.toStdString() : std::string();
        EXPECT_TRUE(errors.text().empty()) << errors.text();

        return true;
    }

    NodePtr _read;
    NodePtr _render;
    QTemporaryDir _dir;
    int _files = 0;
};

class USDRenderCyclesMaterialSettingsEveryTest
    : public USDRenderCyclesMaterialSettingsTest,
      public ::testing::WithParamInterface<int> {
};

// The MaterialX translation keeps the material's config, so a setting on the translated OpenPBR
// material reaches Cycles as it does on a UsdPreviewSurface one, and neither is rejected.
TEST_P(USDRenderCyclesMaterialSettingsEveryTest, ASettingAwayFromItsDefaultRenders)
{
    if (!CyclesTestUtils::cyclesOrSkip()) {
        return;
    }
    const MaterialSetting& setting = MaterialSettings::cycles()[(std::size_t)GetParam()];
    SCOPED_TRACE(setting.configKey);
    std::string attribute;
    ASSERT_TRUE(authoredAttribute(setting, &attribute));

    for (const char* material : { "CausticGlass", "Floor" }) {
        SCOPED_TRACE(material);
        std::map<std::string, std::vector<std::string>> configs;
        configs[material].push_back(attribute);
        Frame frame;
        ASSERT_TRUE(render(layerText(configs, false), true, &frame));
        EXPECT_TRUE(frame.message.empty()) << frame.message;
        EXPECT_GT(frameSum(frame), 1.) << "the render is black";
    }
}

INSTANTIATE_TEST_CASE_P(CyclesSettings, USDRenderCyclesMaterialSettingsEveryTest, ::testing::Range(0, (int)MaterialSettings::cycles().size()));

TEST_F(USDRenderCyclesMaterialSettingsTest, TheCyclesTableHasEightSettings)
{
    EXPECT_EQ(8u, MaterialSettings::cycles().size());
}

class USDRenderCyclesMaterialSettingsProbeTest
    : public USDRenderCyclesMaterialSettingsTest,
      public ::testing::WithParamInterface<int> {
};

// Each setting renders its probe scene differently from Cycles' default, which hdCycles would not
// do if it dropped or ignored the setting.
TEST_P(USDRenderCyclesMaterialSettingsProbeTest, TheSettingReachesTheCyclesShader)
{
    if (!CyclesTestUtils::cyclesOrSkip()) {
        return;
    }
    const Probe& probe = kProbes[GetParam()];
    SCOPED_TRACE(probe.key);
    useRendererSettings(probe.rayMarching);

    Frame unset;
    Frame set;
    ASSERT_TRUE(render(probeLayer(probe, false), true, &unset));
    ASSERT_TRUE(render(probeLayer(probe, true), true, &set));
    EXPECT_TRUE(unset.message.empty()) << unset.message;
    EXPECT_TRUE(set.message.empty()) << set.message;
    switch (probe.effect) {
    case ProbeEffect::Changes: {
        const double changed = regionDifference(unset, set, boxRegion(probe.box));
        std::cout << probe.key << ": region mean difference " << changed << ", whole frame " << frameDifference(unset, set) << std::endl;
        EXPECT_GT(changed, kProbeChangedMean);
        break;
    }
    case ProbeEffect::Darkens: {
        const double before = regionMean(unset, boxRegion(probe.box));
        const double after = regionMean(set, boxRegion(probe.box));
        std::cout << probe.key << ": region mean " << before << " unset, " << after << " set" << std::endl;
        EXPECT_GT(before, 0.);
        EXPECT_LT(after, 0.6 * before);
        break;
    }
    case ProbeEffect::FloorReads:
        EXPECT_NEAR(0., floorRed(unset), 0.05);
        EXPECT_NEAR(probe.value, floorRed(set), 0.05);
        break;
    }
}

INSTANTIATE_TEST_CASE_P(CyclesProbes, USDRenderCyclesMaterialSettingsProbeTest, ::testing::Range(0, kProbeCount));

TEST_F(USDRenderCyclesMaterialSettingsTest, EveryCyclesSettingHasARenderCheck)
{
    for (const MaterialSetting& setting : MaterialSettings::cycles()) {
        bool found = setting.key == "displacement_method";
        for (int i = 0; i < kProbeCount && !found; ++i) {
            found = setting.key == kProbes[i].key;
        }
        EXPECT_TRUE(found) << setting.key << " has no probe";
    }
}

// With true displacement the plane's surface rises a unit, which moves its outline and shading;
// with bump it stays where it was and only its shading tilts.
TEST_F(USDRenderCyclesMaterialSettingsTest, TrueDisplacementRendersDifferentlyFromBump)
{
    if (!CyclesTestUtils::cyclesOrSkip()) {
        return;
    }
    std::map<std::string, std::vector<std::string>> bump;
    bump[kDisplacedMaterial].push_back("token config:cycles:displacement_method = \"bump\"");
    std::map<std::string, std::vector<std::string>> truth;
    truth[kDisplacedMaterial].push_back("token config:cycles:displacement_method = \"true\"");

    Frame bumped;
    Frame moved;
    ASSERT_TRUE(render(layerText(bump, true), true, &bumped));
    ASSERT_TRUE(render(layerText(truth, true), true, &moved));
    EXPECT_TRUE(bumped.message.empty()) << bumped.message;
    EXPECT_TRUE(moved.message.empty()) << moved.message;
    const double region = regionDifference(bumped, moved, displacedRegion());
    std::cout << "displacement true vs bump: region mean difference " << region << ", whole frame " << frameDifference(bumped, moved) << std::endl;
    EXPECT_GT(region, kChangedMean);
}

// With no method authored, the MaterialX translation displaces a translated material's geometry.
TEST_F(USDRenderCyclesMaterialSettingsTest, AnUnauthoredTranslatedDisplacementRendersAsTrue)
{
    if (!CyclesTestUtils::cyclesOrSkip()) {
        return;
    }
    const std::map<std::string, std::vector<std::string>> none;
    std::map<std::string, std::vector<std::string>> truth;
    truth[kDisplacedMaterial].push_back("token config:cycles:displacement_method = \"true\"");

    Frame unset;
    Frame moved;
    ASSERT_TRUE(render(layerText(none, true), true, &unset));
    ASSERT_TRUE(render(layerText(truth, true), true, &moved));
    const double region = regionDifference(unset, moved, displacedRegion());
    std::cout << "unauthored vs true: region mean difference " << region << std::endl;
    EXPECT_LT(region, kSameMean);
}

// A material whose setting is removed renders as it did before the setting was authored, both in
// the renderer session that rendered it with the setting and in a new one. Only the config
// changes between the renders, so the material has to be marked dirty by that alone.
TEST_F(USDRenderCyclesMaterialSettingsTest, RemovingTheSettingRestoresTheDefaultRender)
{
    if (!CyclesTestUtils::cyclesOrSkip()) {
        return;
    }
    const std::map<std::string, std::vector<std::string>> none;
    std::map<std::string, std::vector<std::string>> bump;
    bump[kDisplacedMaterial].push_back("token config:cycles:displacement_method = \"bump\"");

    Frame defaults;
    Frame bumped;
    Frame restored;
    Frame fresh;
    ASSERT_TRUE(render(layerText(none, true), true, &defaults));
    ASSERT_TRUE(render(layerText(bump, true), false, &bumped));
    ASSERT_TRUE(render(layerText(none, true), false, &restored));
    ASSERT_TRUE(render(layerText(none, true), true, &fresh));

    const Region region = displacedRegion();
    const double changed = regionDifference(defaults, bumped, region);
    const double back = regionDifference(defaults, restored, region);
    const double freshBack = regionDifference(defaults, fresh, region);
    std::cout << "default vs bump " << changed << ", default vs restored " << back << ", default vs fresh " << freshBack << std::endl;
    EXPECT_GT(changed, kChangedMean) << "the setting changed nothing, so restoring it proves nothing";
    EXPECT_LT(back, kSameMean);
    EXPECT_LT(freshBack, kSameMean);
    EXPECT_LT(frameDifference(defaults, restored), kSameMean);
}
