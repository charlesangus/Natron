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
        std::map<std::string, PXR_NS::VtValue> settings = CyclesTestUtils::fixedSampling(kSamples);
        // A displaced plane only moves when it is subdivided and diced.
        settings[kCyclesSubdivisionSurfacesKey] = PXR_NS::VtValue(true);
        settings["natron:dicingRate"] = PXR_NS::VtValue(1.f);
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
