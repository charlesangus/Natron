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
#include <cstddef>
#include <fstream>
#include <iostream>
#include <memory>
#include <set>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

#include <gtest/gtest.h>

#include <OpenImageIO/imageio.h>

#include <QDir>
#include <QFileInfo>
#include <QString>
#include <QStringList>
#include <QTemporaryDir>

#include "Engine/Geo/GeoOpenVDB.h"

#include "Engine/EffectInstance.h"
#include "Engine/Geo/GeoVDB.h"
#include "Engine/KnobFile.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Geometry/GeoToUSD.h"
#include "Engine/Nodes/Geometry/VDBRead.h"
#include "Engine/Nodes/Scene/SceneNodeKnobs.h"
#include "Engine/Nodes/Scene/USDAssignMaterial.h"
#include "Engine/Nodes/Scene/USDEditTransform.h"
#include "Engine/Nodes/Scene/USDVolumeMaterial.h"
#include "Engine/Nodes/Scene/VdbMapStore.h"
#include "Engine/Project.h"
#include "Engine/ProjectColorManagement.h"

#include "Scene/MoonRayShaderTestUtils.h"
#include "Tests/Native/NativeGolden.h"

NATRON_NAMESPACE_USING
using namespace MoonRayShaderTestUtils;

/*
 * A volume made in the graph (VDBRead -> GeoToUSD, so its fields are served from the geometry
 * cache, not a file of the scene), seen by MoonRay through a BaseVolume whose emission colour is
 * OpenVdbMap(temperature) -> RgbToFloatMap(r) -> RampMap(input). No light is in the scene and the
 * volume's diffuse colour is black, so the colour channels hold its emission alone and alpha its
 * density.
 *
 * The volume file, written here: a sphere of radius kRadius at the origin with density 1 and a
 * temperature rising from 0 at x = 0 to 1 at x = kRadius, absent where x < 0. The builder's network
 * also needs an emission grid of (1, 1, 1) over it, which MoonRay multiplies the emission colour by
 * (BaseVolume emits nothing on a volume without one); a Blackbody USDVolumeMaterial needs none, as
 * the render brings its own. Emission therefore sits on the +x half of the density, which is
 * what the map sampling the volume in the volume's own space gives wherever the volume is moved.
 */
namespace {
const char* const kVolume = "/geo/volume_0";
const char* const kFileVolume = "/World/Smoke";
const int kFrame = 64;
const double kRadius = 0.5;
const double kVoxelSize = 0.05;
// The camera at (0, 0, kDistance) looking down -Z with a square aperture: kPixelsPerUnit pixels per
// unit at z = 0.
const double kDistance = 6.;
const double kFocalLength = 20.;
const double kAperture = 20.955;
const double kPixelsPerUnit = kFrame * kFocalLength / (kAperture * kDistance);
const double kMoveX = 1.;
const double kMoveY = 0.5;
const double kScale = 1.5;
// Alpha below this is outside the volume.
const float kAlphaCovered = 0.01f;
// The sphere's projection is a little larger than its section at z = 0, and MoonRay's pixel filter
// spreads it further, so its centre is held to this many pixels.
const double kCentreTolerance = 1.5;

struct Footprint {
    double weight = 0.;
    double cx = 0.;
    double cy = 0.;
    int x0 = kFrame;
    int y0 = kFrame;
    int x1 = -1;
    int y1 = -1;
};

const float*
pixel(const RenderedPlane& plane,
      int x,
      int y)
{
    return &plane.pixels[((std::size_t)y * (std::size_t)kFrame + (std::size_t)x) * 4];
}

float
emission(const float* rgba)
{
    return rgba[0] + rgba[1] + rgba[2];
}

// The centroid and bounds of the pixels whose weight is above threshold, at pixel centres.
template <typename Weight>
Footprint
footprint(const RenderedPlane& plane,
          Weight weightOf,
          float threshold)
{
    Footprint f;
    for (int y = 0; y < kFrame; ++y) {
        for (int x = 0; x < kFrame; ++x) {
            const float w = weightOf(pixel(plane, x, y));
            if (!(w > threshold)) {
                continue;
            }
            f.weight += w;
            f.cx += w * (x + 0.5);
            f.cy += w * (y + 0.5);
            f.x0 = std::min(f.x0, x);
            f.y0 = std::min(f.y0, y);
            f.x1 = std::max(f.x1, x);
            f.y1 = std::max(f.y1, y);
        }
    }
    if (f.weight > 0.) {
        f.cx /= f.weight;
        f.cy /= f.weight;
    }

    return f;
}

double
emissionIn(const RenderedPlane& plane,
           int x0,
           int x1)
{
    double sum = 0.;
    for (int y = 0; y < kFrame; ++y) {
        for (int x = std::max(0, x0); x <= std::min(kFrame - 1, x1); ++x) {
            sum += emission(pixel(plane, x, y));
        }
    }

    return sum;
}

void
writeVolume(const std::string& path,
            bool withEmission)
{
    geoInitializeOpenVDB();
    const openvdb::math::Transform::Ptr transform = openvdb::math::Transform::createLinearTransform(kVoxelSize);
    openvdb::FloatGrid::Ptr density = openvdb::FloatGrid::create(0.f);
    openvdb::FloatGrid::Ptr temperature = openvdb::FloatGrid::create(0.f);
    openvdb::Vec3SGrid::Ptr glow = openvdb::Vec3SGrid::create(openvdb::Vec3s(0.f, 0.f, 0.f));
    density->setName("density");
    density->setGridClass(openvdb::GRID_FOG_VOLUME);
    temperature->setName("temperature");
    temperature->setGridClass(openvdb::GRID_FOG_VOLUME);
    glow->setName("emission");
    density->setTransform(transform);
    temperature->setTransform(transform->copy());
    glow->setTransform(transform->copy());
    openvdb::FloatGrid::Accessor densityAccess = density->getAccessor();
    openvdb::FloatGrid::Accessor temperatureAccess = temperature->getAccessor();
    openvdb::Vec3SGrid::Accessor glowAccess = glow->getAccessor();
    const int extent = (int)std::ceil(kRadius / kVoxelSize) + 1;
    for (int i = -extent; i <= extent; ++i) {
        for (int j = -extent; j <= extent; ++j) {
            for (int k = -extent; k <= extent; ++k) {
                const double x = i * kVoxelSize;
                const double y = j * kVoxelSize;
                const double z = k * kVoxelSize;
                if (x * x + y * y + z * z > kRadius * kRadius) {
                    continue;
                }
                const openvdb::Coord ijk(i, j, k);
                densityAccess.setValue(ijk, 1.f);
                glowAccess.setValue(ijk, openvdb::Vec3s(1.f, 1.f, 1.f));
                if (x > 0.) {
                    temperatureAccess.setValue(ijk, (float)std::min(1., x / kRadius));
                }
            }
        }
    }
    openvdb::GridPtrVec grids { density, temperature };
    if (withEmission) {
        grids.push_back(glow);
    }
    openvdb::io::File file(path);
    file.write(grids);
    file.close();
}

// With a volume file, the scene also holds a Volume at kFileVolume whose density and temperature
// fields read it, and with an emission grid a field bound as emission reading that grid.
void
writeCamera(const std::string& path,
            const std::string& volumeFile = std::string(),
            const std::string& emissionGrid = std::string())
{
    std::ofstream out(path.c_str());
    out << "#usda 1.0\n";
    out << "(\n    defaultPrim = \"World\"\n    upAxis = \"Y\"\n    metersPerUnit = 1\n)\n";
    out << "def Xform \"World\"\n{\n    def Camera \"Cam\"\n    {\n";
    out << "        float focalLength = " << kFocalLength << "\n";
    out << "        float horizontalAperture = " << kAperture << "\n";
    out << "        float verticalAperture = " << kAperture << "\n";
    out << "        float2 clippingRange = (0.1, 100)\n";
    out << "        double3 xformOp:translate = (0, 0, " << kDistance << ")\n";
    out << "        uniform token[] xformOpOrder = [\"xformOp:translate\"]\n";
    out << "    }\n";
    if (!volumeFile.empty()) {
        out << "    def Volume \"Smoke\"\n    {\n";
        out << "        rel field:density = </World/Smoke/density>\n";
        out << "        rel field:temperature = </World/Smoke/temperature>\n";
        std::vector<std::pair<std::string, std::string>> fields { { "density", "density" }, { "temperature", "temperature" } };
        if (!emissionGrid.empty()) {
            out << "        rel field:emission = </World/Smoke/emission>\n";
            fields.emplace_back("emission", emissionGrid);
        }
        for (const std::pair<std::string, std::string>& field : fields) {
            out << "        def OpenVDBAsset \"" << field.first << "\"\n        {\n";
            out << "            asset filePath = @" << volumeFile << "@\n";
            out << "            token fieldName = \"" << field.second << "\"\n";
            out << "        }\n";
        }
        out << "    }\n";
    }
    out << "}\n";
}

// When the gate records goldens, the render goes next to them for review, as EXR and as an sRGB
// PNG; it is never compared, as the tests check the render's geometry instead.
void
saveForReview(const RenderedPlane& plane,
              const std::string& name)
{
    const std::string root = goldenRecordDir();
    if (root.empty()) {
        return;
    }
    const QString dir = QDir(QString::fromStdString(root)).filePath(QString::fromUtf8("MoonRayVdbMap"));
    ASSERT_TRUE(QDir().mkpath(dir)) << dir.toStdString();
    std::vector<float> topDown(plane.pixels.size());
    std::vector<float> display(plane.pixels.size());
    const std::size_t row = (std::size_t)kFrame * 4;
    for (int y = 0; y < kFrame; ++y) {
        std::copy(plane.pixels.begin() + (std::ptrdiff_t)(y * row), plane.pixels.begin() + (std::ptrdiff_t)((y + 1) * row), topDown.begin() + (std::ptrdiff_t)((kFrame - 1 - y) * row));
    }
    for (std::size_t i = 0; i < topDown.size(); ++i) {
        const float v = std::max(0.f, std::min(1.f, topDown[i]));
        display[i] = ((i % 4) == 3) ? v : ((v <= 0.0031308f) ? 12.92f * v : 1.055f * std::pow(v, 1.f / 2.4f) - 0.055f);
    }
    const std::string base = QDir(dir).filePath(QString::fromStdString(name)).toStdString();
    {
        std::unique_ptr<OIIO::ImageOutput> out = OIIO::ImageOutput::create(base + ".exr");
        ASSERT_TRUE(out != nullptr) << OIIO::geterror();
        OIIO::ImageSpec spec(kFrame, kFrame, 4, OIIO::TypeDesc::HALF);
        spec.attribute("compression", "zip");
        ASSERT_TRUE(out->open(base + ".exr", spec)) << out->geterror();
        EXPECT_TRUE(out->write_image(OIIO::TypeDesc::FLOAT, topDown.data())) << out->geterror();
        EXPECT_TRUE(out->close()) << out->geterror();
    }
    {
        std::unique_ptr<OIIO::ImageOutput> out = OIIO::ImageOutput::create(base + ".png");
        ASSERT_TRUE(out != nullptr) << OIIO::geterror();
        OIIO::ImageSpec spec(kFrame, kFrame, 4, OIIO::TypeDesc::UINT8);
        ASSERT_TRUE(out->open(base + ".png", spec)) << out->geterror();
        EXPECT_TRUE(out->write_image(OIIO::TypeDesc::FLOAT, display.data())) << out->geterror();
        EXPECT_TRUE(out->close()) << out->geterror();
    }
    std::cout << "[ render ] saved " << base << ".exr and .png" << std::endl;
}

// GeoToUSD binds every grid of the file as a field and MoonRay renders no temperature field, so the
// render reports that one skipped even though the map samples it; any other warning is a failure.
void
expectOnlyTheTemperatureSkip(const std::string& warning,
                             const char* volume = kVolume)
{
    const std::string skipped = std::string(volume) + " (temperature)";
    std::istringstream lines(warning);
    std::string line;
    while (std::getline(lines, line)) {
        EXPECT_NE(std::string::npos, line.find(skipped)) << warning;
    }
}

// The volume shows at centre, the projection of its centre (cx, cy) in pixels, and glows on the +x
// half of its density and nowhere else.
void
expectEmissionOnTheHotHalf(const RenderedPlane& plane,
                           double cx,
                           double cy)
{
    const Footprint density = footprint(plane, [](const float* p) { return p[3]; }, kAlphaCovered);
    ASSERT_GT(density.weight, 0.) << "the volume is not in the render";
    EXPECT_NEAR(cx, density.cx, kCentreTolerance) << "the density is not where the volume is";
    EXPECT_NEAR(cy, density.cy, kCentreTolerance) << "the density is not where the volume is";

    float brightest = 0.f;
    for (int y = 0; y < kFrame; ++y) {
        for (int x = 0; x < kFrame; ++x) {
            brightest = std::max(brightest, emission(pixel(plane, x, y)));
        }
    }
    ASSERT_GT(brightest, 0.05f) << "the volume does not glow";
    const Footprint glow = footprint(plane, emission, 0.02f * brightest);
    ASSERT_GT(glow.weight, 0.);

    // Where no density covers a pixel or its neighbours, nothing glows: the bounds alone would pass
    // an emission that fills the corners of the volume's box around the sphere.
    int glowingOutside = 0;
    float brightestOutside = 0.f;
    for (int y = 0; y < kFrame; ++y) {
        for (int x = 0; x < kFrame; ++x) {
            bool outside = true;
            for (int ny = std::max(0, y - 1); outside && (ny <= std::min(kFrame - 1, y + 1)); ++ny) {
                for (int nx = std::max(0, x - 1); nx <= std::min(kFrame - 1, x + 1); ++nx) {
                    if (!(pixel(plane, nx, ny)[3] < kAlphaCovered)) {
                        outside = false;
                    }
                }
            }
            if (outside && !(emission(pixel(plane, x, y)) < 0.01f)) {
                ++glowingOutside;
                brightestOutside = std::max(brightestOutside, emission(pixel(plane, x, y)));
            }
        }
    }
    EXPECT_EQ(0, glowingOutside) << "pixels outside the volume glow, up to " << brightestOutside;
    EXPECT_GE(glow.x0, density.x0 - 1);
    EXPECT_LE(glow.x1, density.x1 + 1);
    EXPECT_GE(glow.y0, density.y0 - 1);
    EXPECT_LE(glow.y1, density.y1 + 1);

    // Temperature only rises along +x, so the glow is centred on the density vertically and lies
    // right of it.
    const double halfWidth = 0.5 * (density.x1 - density.x0 + 1);
    EXPECT_NEAR(density.cy, glow.cy, kCentreTolerance) << "the glow is not level with the density";
    EXPECT_GT(glow.cx, density.cx + 0.2 * halfWidth) << "the glow is not on the volume's hot +x half";
    const int third = (int)std::floor((density.x1 - density.x0 + 1) / 3.);
    const double left = emissionIn(plane, density.x0, density.x0 + third - 1);
    const double right = emissionIn(plane, density.x1 - third + 1, density.x1);
    EXPECT_GT(right, 0.);
    EXPECT_LT(left, 0.25 * right) << "the cold -x third of the volume glows: " << left << " against " << right;
}
} // anon namespace

class MoonRayVdbMapRenderTest
    : public MoonRayShaderTest {
protected:
    virtual void SetUp() OVERRIDE
    {
        MoonRayShaderTest::SetUp();
        _size = kFrame;
        VdbMapStore::instance().clear();
    }

    virtual void TearDown() OVERRIDE
    {
        _volumeMaterial.reset();
        _map.reset();
        _transform.reset();
        _toUSD.reset();
        _vdbRead.reset();
        MoonRayShaderTest::TearDown();
        VdbMapStore::instance().clear();
    }

    // VDBRead -> GeoToUSD over the camera's USDRead -> USDEditTransform of the volume -> the
    // builder's material assigned to the volume -> USDRenderSettings -> USDRender.
    void buildScene(bool withEmission = true)
    {
        ASSERT_TRUE(_tmp.isValid());
        const std::string volumeFile = _tmp.filePath(QString::fromUtf8("sphere.vdb")).toStdString();
        const std::string cameraFile = _tmp.filePath(QString::fromUtf8("camera.usda")).toStdString();
        writeVolume(volumeFile, withEmission);
        writeCamera(cameraFile);

        _vdbRead = createNode(QString::fromUtf8(PLUGINID_NATRON_VDBREAD));
        _toUSD = createNode(QString::fromUtf8(PLUGINID_NATRON_GEOTOUSD));
        _transform = createNode(QString::fromUtf8(PLUGINID_NATRON_USDEDITTRANSFORM));
        ASSERT_TRUE(_vdbRead != nullptr);
        ASSERT_TRUE(_toUSD != nullptr);
        ASSERT_TRUE(_transform != nullptr);
        const KnobFilePtr file = std::dynamic_pointer_cast<KnobFile>(_vdbRead->getKnobByName(kVDBReadParamFile));
        const KnobStringBasePtr prefix = std::dynamic_pointer_cast<KnobStringBase>(_toUSD->getKnobByName(kGeoToUSDParamPathPrefix));
        const KnobStringBasePtr pattern = std::dynamic_pointer_cast<KnobStringBase>(_transform->getKnobByName(kUSDEditTransformParamPrimPattern));
        ASSERT_TRUE(file != nullptr);
        ASSERT_TRUE(prefix != nullptr);
        ASSERT_TRUE(pattern != nullptr);
        file->setValue(volumeFile);
        prefix->setValue(std::string("/geo"));
        pattern->setValue(std::string(kVolume));

        ASSERT_TRUE(buildGraph(cameraFile.c_str(), kVolume));
        const NodePtr settings = _render->getInput(0);
        const NodePtr assign = settings ? settings->getInput(0) : NodePtr();
        ASSERT_TRUE(assign != nullptr);
        ASSERT_EQ(std::string(PLUGINID_NATRON_USDASSIGNMATERIAL), assign->getPluginID());
        ASSERT_TRUE(_toUSD->connectInput(_vdbRead, kGeoToUSDInputGeometry));
        ASSERT_TRUE(_toUSD->connectInput(_read, kGeoToUSDInputScene));
        ASSERT_TRUE(_transform->connectInput(_toUSD, 0));
        ASSERT_TRUE(assign->replaceInput(_transform, kUSDAssignMaterialInputScene));
    }

    // The scene's USDRead holds the camera and a Volume reading the file, with no emission grid, and
    // the builder's material is assigned to that volume.
    void buildFileScene(const std::string& emissionGrid = std::string())
    {
        ASSERT_TRUE(_tmp.isValid());
        const std::string volumeFile = _tmp.filePath(QString::fromUtf8("sphere.vdb")).toStdString();
        const std::string sceneFile = _tmp.filePath(QString::fromUtf8("scene.usda")).toStdString();
        writeVolume(volumeFile, false);
        writeCamera(sceneFile, volumeFile, emissionGrid);
        ASSERT_TRUE(buildGraph(sceneFile.c_str(), kFileVolume));
    }

    // OpenVdbMap(temperature) -> RgbToFloatMap(r) -> RampMap(input) -> BaseVolume.emission_color on
    // the MoonRay Volume terminal; the map is left reading from its texture.
    void buildEmissionNetwork()
    {
        NodePtr volume = shader("BaseVolume");
        _map = shader("OpenVdbMap");
        NodePtr toFloat = shader("RgbToFloatMap");
        NodePtr ramp = shader("RampMap");
        ASSERT_TRUE(volume && _map && toFloat && ramp);
        ASSERT_TRUE(set(volume, "diffuse_color", { 0., 0., 0. }));
        ASSERT_TRUE(setText(_map, "grid_name", std::string("temperature")));
        ASSERT_TRUE(setText(toFloat, "mode", std::string("r")));
        ASSERT_TRUE(setText(ramp, "ramp_type", std::string("input")));
        ASSERT_TRUE(connect(_map, "out", toFloat, "input"));
        ASSERT_TRUE(connect(toFloat, "out", ramp, "input"));
        ASSERT_TRUE(connect(ramp, "out", volume, "emission_color"));
        ASSERT_TRUE(connectTerminal(volume, "out", "moonray_volume"));
    }

    // The map samples the volume its material is bound to.
    void readTheBoundVolume()
    {
        ASSERT_TRUE(setText(_map, "vdb_source", std::string("from OpenVdbGeometry")));
    }

    // The map reads the VDBRead's grid through a builder input, as a natronvdb:// texture.
    void readTheGraphVdb()
    {
        NodePtr input = shader(PLUGINID_NATRON_INPUT);
        ASSERT_TRUE(input != nullptr);
        ASSERT_TRUE(connect(input, std::string(), _map, "texture"));
        ASSERT_TRUE(_builder->connectInput(_vdbRead, 0));
    }

    // A USDVolumeMaterial in its Blackbody mode takes the builder's place on the assign, reading the
    // fixture's temperature grid, which runs 0 to 1, normalized. Its Color is black so the colour
    // channels hold the emission alone.
    void useTheBlackbody()
    {
        const NodePtr settings = _render->getInput(0);
        const NodePtr assign = settings ? settings->getInput(0) : NodePtr();
        ASSERT_TRUE(assign != nullptr);
        _volumeMaterial = createNode(QString::fromUtf8(PLUGINID_NATRON_USDVOLUMEMATERIAL));
        ASSERT_TRUE(_volumeMaterial != nullptr);
        ASSERT_TRUE(assign->replaceInput(_volumeMaterial, kUSDAssignMaterialInputMaterial));
        const KnobChoicePtr mode = std::dynamic_pointer_cast<KnobChoice>(_volumeMaterial->getKnobByName(kUSDVolumeMaterialParamEmissionMode));
        const KnobStringBasePtr field = std::dynamic_pointer_cast<KnobStringBase>(_volumeMaterial->getKnobByName(kUSDVolumeMaterialParamTemperatureField));
        const KnobBoolPtr normalize = std::dynamic_pointer_cast<KnobBool>(_volumeMaterial->getKnobByName(kUSDVolumeMaterialParamNormalize));
        const KnobColorPtr color = std::dynamic_pointer_cast<KnobColor>(_volumeMaterial->getKnobByName(kUSDVolumeMaterialParamColor));
        ASSERT_TRUE(mode != nullptr);
        ASSERT_TRUE(field != nullptr);
        ASSERT_TRUE(normalize != nullptr);
        ASSERT_TRUE(color != nullptr);
        mode->setValue((int)eUSDVolumeMaterialEmissionModeBlackbody);
        field->setValue(std::string("temperature"));
        normalize->setValue(true);
        for (int c = 0; c < 3; ++c) {
            color->setValue(0., ViewSpec::all(), c);
        }
    }

    void setBlackbody(const char* name,
                      double value)
    {
        const KnobDoublePtr knob = std::dynamic_pointer_cast<KnobDouble>(_volumeMaterial->getKnobByName(name));
        ASSERT_TRUE(knob != nullptr) << name;
        knob->setValue(value);
    }

    void moveVolume(double x,
                    double y,
                    double scale)
    {
        const KnobDoublePtr translate = std::dynamic_pointer_cast<KnobDouble>(_transform->getKnobByName(kSceneParamTranslate));
        const KnobDoublePtr uniformScale = std::dynamic_pointer_cast<KnobDouble>(_transform->getKnobByName(kSceneParamUniformScale));
        ASSERT_TRUE(translate != nullptr);
        ASSERT_TRUE(uniformScale != nullptr);
        translate->setValue(x, ViewSpec::all(), 0);
        translate->setValue(y, ViewSpec::all(), 1);
        uniformScale->setValue(scale);
    }

    QTemporaryDir _tmp;
    NodePtr _vdbRead;
    NodePtr _toUSD;
    NodePtr _transform;
    NodePtr _map;
    NodePtr _volumeMaterial;
};

// The bound-volume map follows a moved and scaled volume: the glow lands on the hot half of where
// the density is drawn.
TEST_F(MoonRayVdbMapRenderTest, GoldenABoundVolumeMapGlowsAlignedWithAMovedVolume)
{
    if (!moonRayOrSkip()) {
        return;
    }
    buildScene();
    buildEmissionNetwork();
    readTheBoundVolume();
    moveVolume(kMoveX, kMoveY, kScale);
    if (HasFatalFailure()) {
        return;
    }

    MoonRayRender rendered;
    ASSERT_TRUE(render(&rendered));
    saveForReview(rendered.rgba, "bound-volume-moved");
    expectOnlyTheTemperatureSkip(rendered.warning);
    expectEmissionOnTheHotHalf(rendered.rgba, 0.5 * kFrame + kMoveX * kPixelsPerUnit, 0.5 * kFrame + kMoveY * kPixelsPerUnit);
}

// Moving the volume after a render moves its glow with it. The render helper clears every cache
// around a render, which may give each render a render index of its own, so a render index that
// lives on is covered by MoonRayVolumeFields_Test: a move gives the map a new copy to load.
TEST_F(MoonRayVdbMapRenderTest, GoldenMovingTheVolumeMovesTheBoundVolumeMapsGlow)
{
    if (!moonRayOrSkip()) {
        return;
    }
    buildScene();
    buildEmissionNetwork();
    readTheBoundVolume();
    if (HasFatalFailure()) {
        return;
    }

    MoonRayRender still;
    ASSERT_TRUE(render(&still));
    saveForReview(still.rgba, "bound-volume-still");
    expectEmissionOnTheHotHalf(still.rgba, 0.5 * kFrame, 0.5 * kFrame);

    moveVolume(kMoveX, kMoveY, kScale);
    if (HasFatalFailure()) {
        return;
    }
    MoonRayRender moved;
    ASSERT_TRUE(render(&moved));
    saveForReview(moved.rgba, "bound-volume-edited");
    expectOnlyTheTemperatureSkip(moved.warning);
    expectEmissionOnTheHotHalf(moved.rgba, 0.5 * kFrame + kMoveX * kPixelsPerUnit, 0.5 * kFrame + kMoveY * kPixelsPerUnit);
}

// The same network fed the graph's VDB through a builder input renders the glow. The map samples
// the grid in the file's own space, so the volume stays where the file puts it.
TEST_F(MoonRayVdbMapRenderTest, GoldenAGraphVdbThroughABuilderInputGlows)
{
    if (!moonRayOrSkip()) {
        return;
    }
    buildScene();
    buildEmissionNetwork();
    readTheGraphVdb();
    if (HasFatalFailure()) {
        return;
    }

    MoonRayRender rendered;
    ASSERT_TRUE(render(&rendered));
    saveForReview(rendered.rgba, "graph-vdb");
    expectOnlyTheTemperatureSkip(rendered.warning);
    expectEmissionOnTheHotHalf(rendered.rgba, 0.5 * kFrame, 0.5 * kFrame);
}

namespace {
// The names of the .vdb files of the VDB cache directory.
std::set<std::string>
vdbCacheFiles()
{
    std::set<std::string> files;
    const QDir dir(QString::fromStdString(geoVDBCacheDirectory()));
    for (const QFileInfo& info : dir.entryInfoList(QStringList() << QString::fromUtf8("*.vdb"), QDir::Files)) {
        files.insert(info.fileName().toStdString());
    }

    return files;
}

struct Glow {
    double r = 0.;
    double g = 0.;
    double b = 0.;
    double luma[3] = { 0.2126, 0.7152, 0.0722 };

    double luminance() const
    {
        return luma[0] * r + luma[1] * g + luma[2] * b;
    }
};

// The emission summed over columns x0 to x1.
Glow
glowIn(const RenderedPlane& plane,
       int x0,
       int x1,
       const double* luma = nullptr)
{
    Glow sum;
    if (luma) {
        for (int c = 0; c < 3; ++c) {
            sum.luma[c] = luma[c];
        }
    }
    for (int y = 0; y < kFrame; ++y) {
        for (int x = std::max(0, x0); x <= std::min(kFrame - 1, x1); ++x) {
            const float* p = pixel(plane, x, y);
            sum.r += p[0];
            sum.g += p[1];
            sum.b += p[2];
        }
    }

    return sum;
}
} // anon namespace

namespace {
// The matrix from CIE XYZ to the project working space, from the project's colour management.
std::array<double, 9>
xyzToWorkingOf(const ProjectPtr& project)
{
    double m[9];
    EXPECT_TRUE(project->getColorManagement()->getWorkingToXYZ(m));
    const double c0 = m[4] * m[8] - m[5] * m[7];
    const double c1 = m[5] * m[6] - m[3] * m[8];
    const double c2 = m[3] * m[7] - m[4] * m[6];
    const double det = m[0] * c0 + m[1] * c1 + m[2] * c2;
    const std::array<double, 9> inverse = { { c0 / det, (m[2] * m[7] - m[1] * m[8]) / det, (m[1] * m[5] - m[2] * m[4]) / det,
                                              c1 / det, (m[0] * m[8] - m[2] * m[6]) / det, (m[2] * m[3] - m[0] * m[5]) / det,
                                              c2 / det, (m[1] * m[6] - m[0] * m[7]) / det, (m[0] * m[4] - m[1] * m[3]) / det } };

    return inverse;
}
} // anon namespace

class MoonRayVdbMapRenderBlackbodyTest
    : public MoonRayVdbMapRenderTest {
protected:
    // With Kelvin Min and Kelvin Max equal the whole volume is at one temperature, and its glow grows
    // brighter and bluer with it, in step with the Planck luminance the ramp is tabulated from, and
    // has the Planck colour of the project working space. Without a temperature field it gives off
    // nothing.
    void expectTheBlackbodyIn(const char* workingSpace);
};

TEST_F(MoonRayVdbMapRenderBlackbodyTest, TheBlackbodyBrightensAndWhitensWithTemperature)
{
    expectTheBlackbodyIn(nullptr);
}

TEST_F(MoonRayVdbMapRenderBlackbodyTest, TheBlackbodyBrightensAndWhitensWithTemperatureInLinearRec709)
{
    expectTheBlackbodyIn("Linear Rec.709 (sRGB)");
}

void
MoonRayVdbMapRenderBlackbodyTest::expectTheBlackbodyIn(const char* workingSpace)
{
    if (!moonRayOrSkip()) {
        return;
    }
    const ProjectPtr project = getApp()->getProject();
    if (workingSpace) {
        KnobChoicePtr choice = project->getKnobByNameAndType<KnobChoice>("workingSpace");
        ASSERT_TRUE(bool(choice));
        choice->setValueFromID(workingSpace, 0);
        ASSERT_EQ(std::string(workingSpace), project->getWorkingColorSpace());
    }
    const std::array<double, 9> toWorking = xyzToWorkingOf(project);
    double luma[3];
    project->getColorManagement()->getWorkingLuma(luma);
    buildScene(false);
    useTheBlackbody();
    if (HasFatalFailure()) {
        return;
    }
    const double temperatures[] = { 1500., 2000., 3000., 4500. };
    setBlackbody(kUSDVolumeMaterialParamIntensity, 1. / USDVolumeMaterial::getBlackbodyLuminance(temperatures[2]));
    double firstLuminance = 0.;
    double previousLuminance = 0.;
    double previousBlue = -1.;
    double firstBlue = 0.;
    for (std::size_t i = 0; i < sizeof(temperatures) / sizeof(temperatures[0]); ++i) {
        const double t = temperatures[i];
        setBlackbody(kUSDVolumeMaterialParamKelvinMin, t);
        setBlackbody(kUSDVolumeMaterialParamKelvinMax, t);
        MoonRayRender rendered;
        ASSERT_TRUE(render(&rendered));
        if (i + 1 == sizeof(temperatures) / sizeof(temperatures[0])) {
            saveForReview(rendered.rgba, "blackbody-hot");
        }
        expectOnlyTheTemperatureSkip(rendered.warning);
        const Glow glow = glowIn(rendered.rgba, 0, kFrame - 1, luma);
        ASSERT_GT(glow.r, 0.) << t << " K";
        const USDVolumeMaterial::RampColor planck = USDVolumeMaterial::getBlackbodyEmission(t, toWorking.data());
        ASSERT_GT(planck[0], 0.f) << t << " K";
        const double glowOverRed[3] = { 1., glow.g / glow.r, glow.b / glow.r };
        const char* const ratioNames[3] = { "r/r", "g/r", "b/r" };
        for (int c = 1; c < 3; ++c) {
            // A cold blackbody's blue lies outside a narrow working space such as linear Rec.709,
            // where the ramp clamps it to 0, so the glow has none to compare a ratio against.
            if (planck[c] > 0.f) {
                EXPECT_NEAR(1., glowOverRed[c] / ((double)planck[c] / planck[0]), 0.05) << t << " K " << ratioNames[c];
            } else {
                EXPECT_LT(glowOverRed[c], 1e-3) << t << " K " << ratioNames[c];
            }
        }
        EXPECT_GT(glow.luminance(), previousLuminance) << t << " K";
        EXPECT_GE(glow.b / glow.r, previousBlue) << t << " K";
        if (i == 0) {
            firstLuminance = glow.luminance();
        } else {
            const double expected = USDVolumeMaterial::getBlackbodyLuminance(t) / USDVolumeMaterial::getBlackbodyLuminance(temperatures[0]);
            EXPECT_NEAR(1., (glow.luminance() / firstLuminance) / expected, 0.1) << t << " K";
        }
        if (i == 0) {
            firstBlue = glow.b / glow.r;
        }
        previousLuminance = glow.luminance();
        previousBlue = glow.b / glow.r;
    }
    EXPECT_GT(previousBlue, firstBlue + 0.1) << "the glow does not whiten";

    const KnobStringBasePtr field = std::dynamic_pointer_cast<KnobStringBase>(_volumeMaterial->getKnobByName(kUSDVolumeMaterialParamTemperatureField));
    ASSERT_TRUE(field != nullptr);
    field->setValue(std::string());
    MoonRayRender dark;
    ASSERT_TRUE(render(&dark));
    const Glow none = glowIn(dark.rgba, 0, kFrame - 1, luma);
    EXPECT_LT(none.luminance(), 1e-3 * previousLuminance) << "the volume glows without a temperature field";
}

// Across the fixture's temperature ramp, 0 on the -x half rising to 1 at the +x edge, normalized
// to 2000 K to 6500 K, the glow brightens and whitens from the cold left third to the hot right one.
// Kelvin Min is not lower as a 1000 K blackbody has about 1e-8 of the light of a 4000 K one, which
// the render gives as no light at all.
TEST_F(MoonRayVdbMapRenderTest, TheBlackbodyFollowsTheTemperatureRamp)
{
    if (!moonRayOrSkip()) {
        return;
    }
    buildScene(false);
    useTheBlackbody();
    setBlackbody(kUSDVolumeMaterialParamKelvinMin, 2000.);
    setBlackbody(kUSDVolumeMaterialParamKelvinMax, 6500.);
    setBlackbody(kUSDVolumeMaterialParamIntensity, 1. / USDVolumeMaterial::getBlackbodyLuminance(4000.));
    if (HasFatalFailure()) {
        return;
    }
    MoonRayRender rendered;
    ASSERT_TRUE(render(&rendered));
    saveForReview(rendered.rgba, "blackbody-ramp");
    expectOnlyTheTemperatureSkip(rendered.warning);

    const Footprint density = footprint(rendered.rgba, [](const float* p) { return p[3]; }, kAlphaCovered);
    ASSERT_GT(density.weight, 0.) << "the volume is not in the render";
    const int third = (int)std::floor((density.x1 - density.x0 + 1) / 3.);
    ASSERT_GT(third, 0);
    const Glow cold = glowIn(rendered.rgba, density.x0, density.x0 + third - 1);
    const Glow warm = glowIn(rendered.rgba, density.x0 + third, density.x1 - third);
    const Glow hot = glowIn(rendered.rgba, density.x1 - third + 1, density.x1);
    ASSERT_GT(cold.r, 0.) << "the cold third gives off nothing at 2000 K";
    EXPECT_GT(warm.luminance(), cold.luminance());
    EXPECT_GT(hot.luminance(), warm.luminance());
    EXPECT_GT(hot.b / hot.r, cold.b / cold.r + 0.1) << "the hot third is no whiter than the cold one";
}

// A volume read from a file of the scene, whose file holds no emission grid, glows on its hot half
// under the Blackbody, and a second render reuses the file the first one wrote.
TEST_F(MoonRayVdbMapRenderTest, TheBlackbodyGlowsOnAVolumeReadFromAFile)
{
    if (!moonRayOrSkip()) {
        return;
    }
    buildFileScene();
    useTheBlackbody();
    setBlackbody(kUSDVolumeMaterialParamKelvinMin, 1000.);
    setBlackbody(kUSDVolumeMaterialParamKelvinMax, 6500.);
    setBlackbody(kUSDVolumeMaterialParamIntensity, 1. / USDVolumeMaterial::getBlackbodyLuminance(4000.));
    if (HasFatalFailure()) {
        return;
    }
    // render() empties the VDB cache directory on both sides of a render, so a second render that
    // syncs the fields again writes the combined file anew, under the same name as it is named by
    // its content.
    std::set<std::string> written;
    MoonRayRender rendered;
    ASSERT_TRUE(render(&rendered, nullptr, 1., [&]() { written = vdbCacheFiles(); }));
    saveForReview(rendered.rgba, "blackbody-file");
    expectOnlyTheTemperatureSkip(rendered.warning, kFileVolume);
    expectEmissionOnTheHotHalf(rendered.rgba, 0.5 * kFrame, 0.5 * kFrame);
    ASSERT_FALSE(written.empty()) << "the render wrote no combined file to " << geoVDBCacheDirectory();

    std::set<std::string> rewritten;
    MoonRayRender again;
    ASSERT_TRUE(render(&again, nullptr, 1., [&]() { rewritten = vdbCacheFiles(); }));
    expectOnlyTheTemperatureSkip(again.warning, kFileVolume);
    for (const std::string& name : rewritten) {
        EXPECT_EQ(1u, written.count(name)) << "the second render wrote another file: " << name;
    }
    const Glow first = glowIn(rendered.rgba, 0, kFrame - 1);
    const Glow second = glowIn(again.rgba, 0, kFrame - 1);
    ASSERT_GT(first.luminance(), 0.);
    EXPECT_NEAR(1., second.luminance() / first.luminance(), 0.05);
}

// A volume read from a file whose field bound as emission is a float grid, which MoonRay renders
// the volume without, still glows on its hot half in the Ramp mode with that binding as Emission
// Grid: the material's map reads it by name from the combined file.
TEST_F(MoonRayVdbMapRenderTest, TheRampReadsTheEmissionBindingOfAVolumeReadFromAFile)
{
    if (!moonRayOrSkip()) {
        return;
    }
    buildFileScene("temperature");
    useTheBlackbody();
    if (HasFatalFailure()) {
        return;
    }
    const KnobChoicePtr mode = std::dynamic_pointer_cast<KnobChoice>(_volumeMaterial->getKnobByName(kUSDVolumeMaterialParamEmissionMode));
    const KnobStringBasePtr grid = std::dynamic_pointer_cast<KnobStringBase>(_volumeMaterial->getKnobByName(kUSDVolumeMaterialParamEmissionGrid));
    const KnobDoublePtr strength = std::dynamic_pointer_cast<KnobDouble>(_volumeMaterial->getKnobByName(kUSDVolumeMaterialParamEmissionStrength));
    ASSERT_TRUE(mode != nullptr);
    ASSERT_TRUE(grid != nullptr);
    ASSERT_TRUE(strength != nullptr);
    mode->setValue((int)eUSDVolumeMaterialEmissionModeRamp);
    grid->setValue(std::string("emission"));
    strength->setValue(1.);

    MoonRayRender rendered;
    ASSERT_TRUE(render(&rendered));
    saveForReview(rendered.rgba, "ramp-file-emission");
    const std::string skipped = std::string(kFileVolume) + " (";
    std::istringstream lines(rendered.warning);
    std::string line;
    while (std::getline(lines, line)) {
        EXPECT_NE(std::string::npos, line.find(skipped)) << rendered.warning;
    }
    expectEmissionOnTheHotHalf(rendered.rgba, 0.5 * kFrame, 0.5 * kFrame);
}
