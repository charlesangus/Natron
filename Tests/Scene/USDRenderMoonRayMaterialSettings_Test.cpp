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
#include <cstdlib>
#include <fstream>
#include <iostream>
#include <list>
#include <map>
#include <regex>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

#include <gtest/gtest.h>

#include <QFileInfo>
#include <QString>
#include <QTemporaryDir>

#include <pxr/base/gf/camera.h>
#include <pxr/base/gf/frustum.h>
#include <pxr/base/gf/matrix4d.h>
#include <pxr/base/gf/vec3d.h>
#include <pxr/usd/sdf/path.h>
#include <pxr/usd/usd/prim.h>
#include <pxr/usd/usd/stage.h>
#include <pxr/usd/usd/timeCode.h>
#include <pxr/usd/usdGeom/camera.h>

#include "Scene/MoonRayShaderTestUtils.h"

#include "Engine/Nodes/Scene/RenderSettingsKnobs.h"
#include "Engine/Nodes/Scene/Shaders/MaterialSettings.h"

NATRON_NAMESPACE_USING
using namespace MoonRayShaderTestUtils;

namespace {
const char* const kFixture = NATRON_TESTS_FIXTURES_DIR "/scene-material-settings.usda";
const char* const kFixtureCamera = "/World/Cam";
const char* const kMaterials = "/World/Materials/";
const int kWidth = 320;
const int kHeight = 180;
const double kChangedMean = 0.01;

struct Frame {
    std::vector<float> rgba;
    std::string warning;
};

// Pixel bounds, inclusive, with rows counted from the bottom as renderNodePlanesDirect() reads them.
struct Region {
    int x0 = 0;
    int y0 = 0;
    int x1 = -1;
    int y1 = -1;
};

std::ostream&
operator<<(std::ostream& out,
           const Region& region)
{
    return out << "x " << region.x0 << ".." << region.x1 << ", rows from the bottom " << region.y0 << ".." << region.y1;
}

// The pixels the world-space box lo..hi covers through the fixture's camera; false after a gtest failure.
bool
projectedRegion(const PXR_NS::GfVec3d& lo,
                const PXR_NS::GfVec3d& hi,
                Region* out)
{
    const PXR_NS::UsdStageRefPtr stage = PXR_NS::UsdStage::Open(std::string(kFixture));
    if (!stage) {
        ADD_FAILURE() << "cannot open " << kFixture;

        return false;
    }
    const PXR_NS::UsdGeomCamera camera(stage->GetPrimAtPath(PXR_NS::SdfPath(kFixtureCamera)));
    if (!camera) {
        ADD_FAILURE() << kFixture << " has no camera " << kFixtureCamera;

        return false;
    }
    const PXR_NS::GfFrustum frustum = camera.GetCamera(PXR_NS::UsdTimeCode::Default()).GetFrustum();
    const PXR_NS::GfMatrix4d worldToNdc = frustum.ComputeViewMatrix() * frustum.ComputeProjectionMatrix();
    double minX = kWidth, minY = kHeight, maxX = -1., maxY = -1.;
    for (int corner = 0; corner < 8; ++corner) {
        const PXR_NS::GfVec3d world((corner & 1) ? hi[0] : lo[0], (corner & 2) ? hi[1] : lo[1], (corner & 4) ? hi[2] : lo[2]);
        const PXR_NS::GfVec3d ndc = worldToNdc.Transform(world);
        const double x = (ndc[0] * 0.5 + 0.5) * kWidth;
        const double y = (ndc[1] * 0.5 + 0.5) * kHeight;
        minX = std::min(minX, x);
        maxX = std::max(maxX, x);
        minY = std::min(minY, y);
        maxY = std::max(maxY, y);
    }
    out->x0 = std::max(0, (int)std::floor(minX));
    out->x1 = std::min(kWidth - 1, (int)std::ceil(maxX));
    out->y0 = std::max(0, (int)std::floor(minY));
    out->y1 = std::min(kHeight - 1, (int)std::ceil(maxY));
    if ((out->x1 - out->x0 < 4) || (out->y1 - out->y0 < 4)) {
        ADD_FAILURE() << "the box projects to almost nothing in the frame: " << *out;

        return false;
    }

    return true;
}

// The mean absolute difference of the colour channels of a and b over region.
double
regionDifference(const Frame& a,
                 const Frame& b,
                 const Region& region)
{
    if ((a.rgba.size() != b.rgba.size()) || a.rgba.empty()) {
        return -1.;
    }
    double sum = 0.;
    std::size_t count = 0;
    for (int y = region.y0; y <= region.y1; ++y) {
        for (int x = region.x0; x <= region.x1; ++x) {
            const std::size_t at = ((std::size_t)y * kWidth + (std::size_t)x) * 4;
            for (std::size_t c = 0; c < 3; ++c) {
                sum += std::fabs(a.rgba[at + c] - b.rgba[at + c]);
                ++count;
            }
        }
    }

    return count ? sum / (double)count : -1.;
}

// The sum over the colour channels of how far the channel's mean over region moves from a to b.
// Per-pixel noise cancels in the means, so only a shift of the region's colour counts.
double
regionColourShift(const Frame& a,
                  const Frame& b,
                  const Region& region)
{
    if ((a.rgba.size() != b.rgba.size()) || a.rgba.empty()) {
        return -1.;
    }
    double shift[3] = { 0., 0., 0. };
    std::size_t count = 0;
    for (int y = region.y0; y <= region.y1; ++y) {
        for (int x = region.x0; x <= region.x1; ++x) {
            const std::size_t at = ((std::size_t)y * kWidth + (std::size_t)x) * 4;
            for (std::size_t c = 0; c < 3; ++c) {
                shift[c] += b.rgba[at + c] - a.rgba[at + c];
            }
            ++count;
        }
    }
    if (!count) {
        return -1.;
    }

    return (std::fabs(shift[0]) + std::fabs(shift[1]) + std::fabs(shift[2])) / (double)count;
}

double
regionMean(const Frame& frame,
           const Region& region)
{
    double sum = 0.;
    std::size_t count = 0;
    for (int y = region.y0; y <= region.y1; ++y) {
        for (int x = region.x0; x <= region.x1; ++x) {
            const std::size_t at = ((std::size_t)y * kWidth + (std::size_t)x) * 4;
            for (std::size_t c = 0; c < 3; ++c) {
                sum += frame.rgba[at + c];
                ++count;
            }
        }
    }

    return count ? sum / (double)count : 0.;
}

// A setting away from its default: the usda line authoring it on a Material prim, and the texts the
// RDLA writer may print for the value.
struct AwayValue {
    std::string usda;
    std::vector<std::string> rdla;
    bool isFloat = false;
    double floatValue = 0.;
};

bool
awayFromDefault(const MaterialSetting& setting,
                AwayValue* out)
{
    const std::string name = "config:" + setting.configKey;
    std::ostringstream usda;
    switch (setting.type) {
    case MaterialSettingType::Bool: {
        const bool value = (setting.defaultValue == 0.);
        usda << "bool " << name << " = " << (value ? 1 : 0);
        out->rdla.push_back(value ? "true" : "false");
        break;
    }
    case MaterialSettingType::Int: {
        const int value = (int)setting.defaultValue + 3;
        usda << "int " << name << " = " << value;
        out->rdla.push_back(std::to_string(value));
        break;
    }
    case MaterialSettingType::Float: {
        const double value = (setting.defaultValue == 0.) ? 0.5 : setting.defaultValue * 0.5;
        usda << "float " << name << " = " << value;
        out->isFloat = true;
        out->floatValue = value;
        break;
    }
    case MaterialSettingType::String:
        usda << "string " << name << " = \"settingsProbe\"";
        out->rdla.push_back("\"settingsProbe\"");
        break;
    case MaterialSettingType::Enum: {
        bool found = false;
        for (std::size_t i = 0; (i < setting.choices.size()) && !found; ++i) {
            if ((int)i == setting.defaultChoice) {
                continue;
            }
            usda << "int " << name << " = " << setting.choices[i].value;
            // The writer prints an enum by its description and falls back to the number.
            out->rdla.push_back("\"" + setting.choices[i].name + "\"");
            out->rdla.push_back(std::to_string(setting.choices[i].value));
            found = true;
        }
        if (!found) {
            return false;
        }
        break;
    }
    }
    out->usda = usda.str();

    return true;
}

bool
rdlaValueIs(const AwayValue& expected,
            const std::string& text)
{
    if (expected.isFloat) {
        char* end = nullptr;
        const double value = std::strtod(text.c_str(), &end);

        return (end != text.c_str()) && (std::fabs(value - expected.floatValue) < 1e-4);
    }

    return std::find(expected.rdla.begin(), expected.rdla.end(), text) != expected.rdla.end();
}

struct RdlObject {
    std::string className;
    std::string name;
    std::map<std::string, std::string> values;
};

// The objects of the RDLA text at path with their single-line attribute values.
std::vector<RdlObject>
readRdla(const std::string& path)
{
    static const std::regex header("^([A-Za-z_][A-Za-z0-9_]*)\\(\"(.*)\"\\) \\{$");
    static const std::regex value("^\\s+\\[\"([^\"]+)\"\\] = (.*),$");
    std::vector<RdlObject> objects;
    std::ifstream file(path);
    std::string line;
    bool inObject = false;
    std::smatch match;
    while (std::getline(file, line)) {
        if (std::regex_match(line, match, header)) {
            RdlObject object;
            object.className = match[1].str();
            object.name = match[2].str();
            objects.push_back(object);
            inObject = true;
        } else if (line == "}") {
            inObject = false;
        } else if (inObject && std::regex_match(line, match, value)) {
            objects.back().values[match[1].str()] = match[2].str();
        }
    }

    return objects;
}

std::string
describe(const std::vector<RdlObject>& objects)
{
    std::ostringstream text;
    for (const RdlObject& object : objects) {
        text << "  " << object.className << "(\"" << object.name << "\")\n";
    }

    return text.str();
}

void
expectNoRejection(const Frame& frame,
                  const std::string& material)
{
    EXPECT_EQ(std::string::npos, frame.warning.find("has no such attribute")) << frame.warning;
    EXPECT_EQ(std::string::npos, frame.warning.find("could not take all of the material " + material)) << frame.warning;
}
} // anon namespace

class USDRenderMoonRayMaterialSettingsTest
    : public MoonRayShaderTest {
protected:
    // Clamping caps every sample after the first diffuse bounce, which is where a caustic's light
    // arrives, so it would measure the clamp rather than the caustic.
    virtual std::map<std::string, PXR_NS::VtValue> rendererSettings() const OVERRIDE
    {
        std::map<std::string, PXR_NS::VtValue> settings = MoonRayShaderTest::rendererSettings();
        settings["moonray:sceneVariable:sample_clamping_value"] = PXR_NS::VtValue(0.f);

        return settings;
    }

    virtual void TearDown() OVERRIDE
    {
        _settings.reset();
        MoonRayShaderTest::TearDown();
    }

    typedef std::map<std::string, std::vector<std::string>> Configs;

    // A layer over the fixture with each entry of configs authored on the Material prim it names;
    // materials is added inside /World/Materials and world inside /World.
    static std::string layerText(const Configs& configs,
                                 const std::string& materials = std::string(),
                                 const std::string& world = std::string())
    {
        std::ostringstream text;
        text << "#usda 1.0\n(\n    defaultPrim = \"World\"\n    metersPerUnit = 1\n    upAxis = \"Y\"\n    subLayers = [@" << kFixture << "@]\n)\n\n"
             << "over \"World\"\n{\n"
             << world << "    over \"Materials\"\n    {\n";
        for (const std::pair<const std::string, std::vector<std::string>>& entry : configs) {
            text << "        over \"" << entry.first << "\"\n        {\n";
            for (const std::string& line : entry.second) {
                text << "            " << line << "\n";
            }
            text << "        }\n";
        }
        text << materials << "    }\n}\n";

        return text.str();
    }

    // Each layer gets a path of its own: the layer registry hands back a layer still open under
    // the same path with its old contents.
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
            ADD_FAILURE() << *path << " does not compose over the fixture:\n"
                          << text;

            return false;
        }

        return true;
    }

    // A new path under the test's directory for MoonRay's RDLA dump.
    std::string rdlaPath(const std::string& name)
    {
        return (_dir.path() + QString::fromUtf8("/") + QString::fromStdString(name) + QString::fromUtf8(".rdla")).toStdString();
    }

    bool makeGraph()
    {
        _read = createNode(QString::fromUtf8(PLUGINID_NATRON_USDREAD));
        _settings = createNode(QString::fromUtf8(PLUGINID_NATRON_USDRENDERSETTINGS));
        _render = createNode(QString::fromUtf8(PLUGINID_NATRON_USDRENDER));
        if (!_read || !_settings || !_render) {
            ADD_FAILURE() << "a 3D node is not registered";

            return false;
        }
        KnobChoice* renderer = dynamic_cast<KnobChoice*>(_render->getKnobByName(kUSDRenderParamRenderer).get());
        if (!renderer || !selectEntry(renderer, kMoonRayRendererId)) {
            ADD_FAILURE() << "the Renderer menu has no " << kMoonRayRendererId;

            return false;
        }
        connectNodes(_read, _settings, 0, true);
        connectNodes(_settings, _render, 0, true);

        return RenderSettingsTestUtils::configure(_settings, kFixtureCamera, kWidth, kHeight);
    }

    // Renders the layer text through USDRead -> USDRenderSettings -> USDRender with MoonRay, having
    // MoonRay write its scene to rdla when it is not empty. False after a gtest failure.
    bool renderLayer(const std::string& text,
                     const std::string& rdla,
                     Frame* out)
    {
        std::string path;
        if (!write(text, &path)) {
            return false;
        }
        if (!_render && !makeGraph()) {
            return false;
        }
        KnobFile* file = dynamic_cast<KnobFile*>(_read->getKnobByName(kUSDReadParamFile).get());
        if (!file) {
            ADD_FAILURE() << "USDRead lacks the file knob";

            return false;
        }
        file->setValue(path);
        if (!rdla.empty()) {
            USDRenderSettings* settings = RenderSettingsTestUtils::settingsOf(_render);
            const RenderSettingsKnobs* knobs = settings ? settings->renderSettings() : nullptr;
            KnobString* rdlOutput = knobs ? dynamic_cast<KnobString*>(knobs->knob(kMoonRayRendererId, "rdlOutput").get()) : nullptr;
            if (!rdlOutput) {
                ADD_FAILURE() << "USDRenderSettings has no MoonRay rdlOutput knob";

                return false;
            }
            rdlOutput->setValue(rdla);
        }

        std::list<ImageLayerDesc> layers;
        layers.push_back(ImageLayerDesc::getRGBAComponents());
        std::vector<RenderedPlane> planes;
        std::string error;
        bool rendered = false;
        appPTR->clearAllCaches();
        // clearAllCaches() belongs to the main thread, while renders run off it as they do outside the tests.
        std::thread worker([&]() {
            rendered = renderNodePlanesDirect(_render, 1., ViewIdx(0), 0, RectI(0, 0, kWidth, kHeight), layers, &planes, &error, false /*byPassCache*/);
        });
        worker.join();
        appPTR->clearAllCaches();
        if (!rendered || (planes.size() != 1) || (planes[0].pixels.size() != (std::size_t)kWidth * (std::size_t)kHeight * 4)) {
            ADD_FAILURE() << (rendered ? std::string() : "renderRoI failed: " + error + "; ") << "the render gave no " << kWidth << " x " << kHeight << " RGBA plane";

            return false;
        }
        out->rgba = planes[0].pixels;
        QString message;
        int type = (int)eMessageTypeInfo;
        _render->getPersistentMessage(&message, &type, false);
        out->warning = ((type == (int)eMessageTypeWarning) || (type == (int)eMessageTypeError)) ? message.toStdString() : std::string();

        return true;
    }

    NodePtr _settings;
    QTemporaryDir _dir;
    int _files = 0;
};

TEST_F(USDRenderMoonRayMaterialSettingsTest, CastsCausticsLightsTheFloorUnderTheGlass)
{
    if (!moonRayOrSkip()) {
        return;
    }
    // The lamp at (-2.2, 6, -2) shines through the sphere's centre onto the floor at z 0.4; the ball
    // lens gathers the light into a patch around there, which off is the sphere's shadow.
    Region region;
    ASSERT_TRUE(projectedRegion(PXR_NS::GfVec3d(-3., 0., -0.4), PXR_NS::GfVec3d(-1.4, 0.1, 1.4), &region));

    Configs off;
    off["CausticGlass"].push_back("bool config:moonray:casts_caustics = 0");
    Configs on;
    on["CausticGlass"].push_back("bool config:moonray:casts_caustics = 1");
    Frame without;
    Frame with;
    ASSERT_TRUE(renderLayer(layerText(off), std::string(), &without));
    ASSERT_TRUE(renderLayer(layerText(on), std::string(), &with));
    expectNoRejection(without, std::string(kMaterials) + "CausticGlass");
    expectNoRejection(with, std::string(kMaterials) + "CausticGlass");

    const double brightening = regionMean(with, region) - regionMean(without, region);
    std::cout << "[   INFO   ] casts_caustics off vs on over " << region << ": mean difference " << regionDifference(without, with, region)
              << ", mean off " << regionMean(without, region) << ", mean on " << regionMean(with, region) << std::endl;
    EXPECT_GT(brightening, kChangedMean) << "the caustic does not light the floor over " << region;
}

TEST_F(USDRenderMoonRayMaterialSettingsTest, SwappingPrioritiesChangesTheOverlap)
{
    if (!moonRayOrSkip()) {
        return;
    }
    // Centres at x 1.9 and 3.1 with radius 1 overlap between x 2.1 and 2.9, in a lens of radius 0.8.
    Region region;
    ASSERT_TRUE(projectedRegion(PXR_NS::GfVec3d(2.1, 0.2, -0.8), PXR_NS::GfVec3d(2.9, 1.8, 0.8), &region));

    Configs redFirst;
    redFirst["OverlapRed"].push_back("int config:moonray:priority = 1");
    redFirst["OverlapBlue"].push_back("int config:moonray:priority = 2");
    Configs blueFirst;
    blueFirst["OverlapRed"].push_back("int config:moonray:priority = 2");
    blueFirst["OverlapBlue"].push_back("int config:moonray:priority = 1");
    Frame red;
    Frame blue;
    ASSERT_TRUE(renderLayer(layerText(redFirst), std::string(), &red));
    ASSERT_TRUE(renderLayer(layerText(blueFirst), std::string(), &blue));
    for (const Frame* frame : { &red, &blue }) {
        expectNoRejection(*frame, std::string(kMaterials) + "OverlapRed");
        expectNoRejection(*frame, std::string(kMaterials) + "OverlapBlue");
    }

    // Which sphere's surfaces count inside the overlap decides whose tint the light there takes.
    const double shift = regionColourShift(red, blue, region);
    std::cout << "[   INFO   ] priority red 1 / blue 2 vs red 2 / blue 1 over " << region << ": mean difference " << regionDifference(red, blue, region)
              << ", colour shift " << shift << std::endl;
    EXPECT_GT(shift, kChangedMean) << "over " << region;
}

TEST_F(USDRenderMoonRayMaterialSettingsTest, TheMoonRayTableHasNineSettings)
{
    EXPECT_EQ(9u, MaterialSettings::moonray().size());
}

// Shows that the rejection checks can fail: a key no material class has reaches the surface
// material and hdMoonray refuses it by name.
TEST_F(USDRenderMoonRayMaterialSettingsTest, AnAttributeTheMaterialLacksIsRejected)
{
    if (!moonRayOrSkip()) {
        return;
    }
    Configs configs;
    configs["CausticGlass"].push_back("int config:moonray:not_a_material_setting = 1");
    Frame frame;
    ASSERT_TRUE(renderLayer(layerText(configs), std::string(), &frame));
    EXPECT_NE(std::string::npos, frame.warning.find("could not take all of the material " + std::string(kMaterials) + "CausticGlass")) << frame.warning;
    EXPECT_NE(std::string::npos, frame.warning.find("not_a_material_setting")) << frame.warning;
    EXPECT_NE(std::string::npos, frame.warning.find("has no such attribute")) << frame.warning;
}

TEST_F(USDRenderMoonRayMaterialSettingsTest, CastsCausticsReachesBothBasesOfALayerMaterial)
{
    if (!moonRayOrSkip()) {
        return;
    }
    const std::string layered = std::string(kMaterials) + "Layered";
    std::ostringstream material;
    material << "        def Material \"Layered\"\n        {\n"
             << "            bool config:moonray:casts_caustics = 1\n"
             << "            token outputs:moonray:surface.connect = <" << layered << "/Layer.outputs:out>\n"
             << "            def Shader \"Layer\"\n            {\n"
             << "                uniform token info:id = \"DwaLayerMaterial\"\n"
             << "                float inputs:mask = 0.5\n"
             << "                token inputs:material_A.connect = <" << layered << "/BaseA.outputs:out>\n"
             << "                token inputs:material_B.connect = <" << layered << "/BaseB.outputs:out>\n"
             << "                token outputs:out\n            }\n"
             << "            def Shader \"BaseA\"\n            {\n"
             << "                uniform token info:id = \"DwaBaseMaterial\"\n"
             << "                color3f inputs:albedo = (0.8, 0.2, 0.2)\n"
             << "                token outputs:out\n            }\n"
             << "            def Shader \"BaseB\"\n            {\n"
             << "                uniform token info:id = \"DwaBaseMaterial\"\n"
             << "                color3f inputs:albedo = (0.2, 0.2, 0.8)\n"
             << "                token outputs:out\n            }\n"
             << "        }\n";
    const std::string world = "    over \"CausticGlass\"\n    {\n        rel material:binding = <" + layered + ">\n    }\n";
    const std::string rdla = rdlaPath("layered");

    Frame frame;
    ASSERT_TRUE(renderLayer(layerText(Configs(), material.str(), world), rdla, &frame));
    expectNoRejection(frame, layered);

    ASSERT_TRUE(QFileInfo::exists(QString::fromStdString(rdla))) << "MoonRay wrote no scene to " << rdla;
    const std::vector<RdlObject> objects = readRdla(rdla);
    // hdMoonray makes one object per connected output of a node, named "<node path>.<output>".
    for (const char* base : { "/BaseA", "/BaseB" }) {
        const std::string name = layered + base;
        std::size_t found = 0;
        for (const RdlObject& object : objects) {
            if ((object.name != name) && (object.name.compare(0, name.size() + 1, name + ".") != 0)) {
                continue;
            }
            ++found;
            EXPECT_EQ(std::string("DwaBaseMaterial"), object.className) << object.name;
            const std::map<std::string, std::string>::const_iterator value = object.values.find("casts_caustics");
            ASSERT_TRUE(value != object.values.end()) << object.name << " does not cast caustics";
            EXPECT_EQ(std::string("true"), value->second) << object.name;
        }
        EXPECT_LT(0u, found) << "the scene has no " << name << "; it has:\n"
                             << describe(objects);
    }
}

class USDRenderMoonRayMaterialSettingsEveryTest
    : public USDRenderMoonRayMaterialSettingsTest,
      public ::testing::WithParamInterface<int> {
};

// MtlxSceneIndex keeps the config through the OpenPBR translation, so each setting reaches the
// translated DwaBaseMaterial as an rdl2 attribute.
TEST_P(USDRenderMoonRayMaterialSettingsEveryTest, ASettingReachesTheTranslatedMaterial)
{
    if (!moonRayOrSkip()) {
        return;
    }
    const MaterialSetting& setting = MaterialSettings::moonray()[(std::size_t)GetParam()];
    SCOPED_TRACE(setting.configKey);
    AwayValue away;
    ASSERT_TRUE(awayFromDefault(setting, &away));
    const std::string material = std::string(kMaterials) + "CausticGlass";
    Configs configs;
    configs["CausticGlass"].push_back(away.usda);
    const std::string rdla = rdlaPath(setting.key);

    Frame frame;
    ASSERT_TRUE(renderLayer(layerText(configs), rdla, &frame));
    expectNoRejection(frame, material);

    ASSERT_TRUE(QFileInfo::exists(QString::fromStdString(rdla))) << "MoonRay wrote no scene to " << rdla;
    const std::vector<RdlObject> objects = readRdla(rdla);
    std::size_t materials = 0;
    for (const RdlObject& object : objects) {
        if ((object.className != "DwaBaseMaterial") || (object.name.compare(0, material.size() + 1, material + "/") != 0)) {
            continue;
        }
        ++materials;
        const std::map<std::string, std::string>::const_iterator value = object.values.find(setting.key);
        ASSERT_TRUE(value != object.values.end()) << object.name << " has no " << setting.key << " away from its default";
        EXPECT_TRUE(rdlaValueIs(away, value->second)) << object.name << "." << setting.key << " = " << value->second << " after " << away.usda;
    }
    EXPECT_LT(0u, materials) << "the scene has no DwaBaseMaterial under " << material << "; it has:\n"
                             << describe(objects);
}

INSTANTIATE_TEST_CASE_P(MoonRaySettings, USDRenderMoonRayMaterialSettingsEveryTest, ::testing::Range(0, (int)MaterialSettings::moonray().size()));
