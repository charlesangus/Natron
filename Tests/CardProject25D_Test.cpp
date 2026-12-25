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
#include <array>
#include <cmath>
#include <cstddef>
#include <fstream>
#include <limits>
#include <list>
#include <memory>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

#include <gtest/gtest.h>

#include <QPointF>
#include <QString>
#include <QTemporaryDir>

#include "BaseTest.h"
#include "LensMapTestUtils.h"
#include "Native/NativeGpuParity.h"
#include "NativeParity.h"
#include "RenderBothWays.h"

#include "Engine/AppInstance.h"
#include "Engine/AppManager.h"
#include "Engine/EffectInstance.h"
#include "Engine/Format.h"
#include "Engine/ImageLayerDesc.h"
#include "Engine/KnobChannelSelect.h"
#include "Engine/KnobFile.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Generator/Constant.h"
#include "Engine/Nodes/Generator/Ramp.h"
#include "Engine/Nodes/Image/Resampler.h"
#include "Engine/Nodes/Scene/SceneLensMaps.h"
#include "Engine/Nodes/Scene/SceneLensSource.h"
#include "Engine/Nodes/Scene/SceneNodeKnobs.h"
#include "Engine/Nodes/Scene/SceneSchemas.h"
#include "Engine/Nodes/Scene/USDCamera.h"
#include "Engine/Nodes/Scene/USDLensDistortion.h"
#include "Engine/Nodes/Scene/USDRead.h"
#include "Engine/Nodes/Transform/CardProject25D.h"
#include "Engine/Nodes/Transform/CardProjectMath.h"
#include "Engine/Nodes/Transform/LensDistortion.h"
#include "Engine/OverlayDrawList.h"
#include "Engine/OverlaySupport.h"
#include "Engine/Project.h"
#include "Engine/RectD.h"
#include "Engine/RectI.h"
#include "Engine/TimeLine.h"
#include "Engine/ViewIdx.h"

NATRON_NAMESPACE_USING

namespace {

const double kPi = 3.14159265358979323846;

// The default USDCamera's 50 mm lens over its 36 mm horizontal aperture, on a 64 x 48 frame.
const double kFocal = 50.;
const double kAperture = 36.;
const double kFrameWidth = 64.;
const double kFrameHeight = 48.;

double
kx()
{
    return kFocal / kAperture;
}

double
ky()
{
    return kFocal / (kAperture * kFrameHeight / kFrameWidth);
}

typedef std::array<double, 16> Matrix;

Matrix
multiply(const Matrix& a,
         const Matrix& b)
{
    Matrix r;
    for (int i = 0; i < 4; ++i) {
        for (int j = 0; j < 4; ++j) {
            double s = 0.;
            for (int k = 0; k < 4; ++k) {
                s += a[i * 4 + k] * b[k * 4 + j];
            }
            r[i * 4 + j] = s;
        }
    }

    return r;
}

Matrix
identity4()
{
    Matrix m;
    m.fill(0.);
    m[0] = m[5] = m[10] = m[15] = 1.;

    return m;
}

// Camera space to frame, for row vectors: a pinhole looking down -Z, w = -z.
Matrix
cameraToFrame()
{
    Matrix m;
    m.fill(0.);
    m[0 * 4 + 0] = kx();
    m[1 * 4 + 1] = ky();
    m[2 * 4 + 0] = -0.5;
    m[2 * 4 + 1] = -0.5;
    m[2 * 4 + 3] = -1.;
    m[3 * 4 + 2] = 1.;

    return m;
}

// A camera at the origin turned by degrees about Y, so positive turns it to the left.
Matrix
worldToCameraPanned(double degrees)
{
    const double t = degrees * kPi / 180.;
    Matrix m = identity4();
    // For row vectors world to camera is the column-vector camera-to-world rotation itself.
    m[0 * 4 + 0] = std::cos(t);
    m[0 * 4 + 2] = std::sin(t);
    m[2 * 4 + 0] = -std::sin(t);
    m[2 * 4 + 2] = std::cos(t);

    return m;
}

CardProjectMath::Camera
pannedCamera(double degrees)
{
    CardProjectMath::Camera camera;
    camera.worldToFrame = multiply(worldToCameraPanned(degrees), cameraToFrame());
    camera.frame = RectD(0., 0., kFrameWidth, kFrameHeight);

    return camera;
}

CardProjectMath::Card
cardAt(double z,
       double width,
       double height)
{
    CardProjectMath::Card card;
    const std::array<double, 3> translate = { 0., 0., z };
    const std::array<double, 3> zero = { 0., 0., 0. };
    const std::array<double, 3> one = { 1., 1., 1. };
    card.world = CardProjectMath::cardMatrix(translate, zero, one, 1., eGeoTransformOrderSRT, eGeoRotateOrderXYZ);
    card.width = width;
    card.height = height;

    return card;
}

void
applyMat3(const TransformMath::Mat3& m,
          double x,
          double y,
          double* ox,
          double* oy)
{
    const double w = m.m[6] * x + m.m[7] * y + m.m[8];
    *ox = (m.m[0] * x + m.m[1] * y + m.m[2]) / w;
    *oy = (m.m[3] * x + m.m[4] * y + m.m[5]) / w;
}

// Where a source point of the unturned camera lands in the camera turned by degrees.
void
pannedPoint(double degrees,
            double sx,
            double sy,
            double* ox,
            double* oy)
{
    const double t = degrees * kPi / 180.;
    const double dx = (sx / kFrameWidth - 0.5) / kx();
    const double dy = (sy / kFrameHeight - 0.5) / ky();
    const double dz = -1.;
    // R^T d for R the turn about Y.
    const double cx = std::cos(t) * dx - std::sin(t) * dz;
    const double cz = std::sin(t) * dx + std::cos(t) * dz;
    *ox = kFrameWidth * (0.5 + kx() * cx / -cz);
    *oy = kFrameHeight * (0.5 + ky() * dy / -cz);
}
} // namespace

TEST(CardProjectMathTest, IdenticalCamerasAndAFillingCardGiveTheIdentity)
{
    const Matrix toFrame = cameraToFrame();
    CardProjectMath::Placement placement;
    ASSERT_TRUE(CardProjectMath::placeInFront(identity4(), toFrame, 10., eGeoTransformOrderSRT, eGeoRotateOrderXYZ, &placement));
    const std::array<double, 3> one = { 1., 1., 1. };
    CardProjectMath::Card card;
    card.world = CardProjectMath::cardMatrix(placement.translate, placement.rotateDegrees, one, 1., eGeoTransformOrderSRT, eGeoRotateOrderXYZ);
    card.width = placement.width;
    card.height = placement.height;

    const CardProjectMath::Camera camera = pannedCamera(0.);
    const CardProjectMath::Projection p = CardProjectMath::build(camera, camera, card, false);
    ASSERT_TRUE(p.valid);
    ASSERT_NE(0., p.forward.m[8]);
    for (int i = 0; i < 9; ++i) {
        const double expected = ((i % 4) == 0) ? 1. : 0.;
        EXPECT_NEAR(expected, p.forward.m[i] / p.forward.m[8], 1e-9) << "element " << i;
    }
    double sx = 0.;
    double sy = 0.;
    ASSERT_TRUE(CardProjectMath::outputToSource(p, 0.25, 47.75, &sx, &sy));
    EXPECT_NEAR(0.25, sx, 1e-9);
    EXPECT_NEAR(47.75, sy, 1e-9);
}

TEST(CardProjectMathTest, ATenDegreePanGivesTheRotationHomography)
{
    const CardProjectMath::Projection p = CardProjectMath::build(pannedCamera(0.), pannedCamera(10.), cardAt(-10., 100., 100.), false);
    ASSERT_TRUE(p.valid);
    const double points[][2] = { { 32., 24. }, { 0., 0. }, { 64., 48. }, { 10., 40. }, { 55., 3. } };
    for (const auto& point : points) {
        double ex = 0.;
        double ey = 0.;
        pannedPoint(10., point[0], point[1], &ex, &ey);
        double ox = 0.;
        double oy = 0.;
        applyMat3(p.forward, point[0], point[1], &ox, &oy);
        EXPECT_NEAR(ex, ox, 1e-9) << point[0] << ", " << point[1];
        EXPECT_NEAR(ey, oy, 1e-9) << point[0] << ", " << point[1];
        double sx = 0.;
        double sy = 0.;
        ASSERT_TRUE(CardProjectMath::outputToSource(p, ex, ey, &sx, &sy));
        EXPECT_NEAR(point[0], sx, 1e-9);
        EXPECT_NEAR(point[1], sy, 1e-9);
    }
}

TEST(CardProjectMathTest, ACardBehindTheCameraIsInvalid)
{
    const CardProjectMath::Camera camera = pannedCamera(0.);
    const CardProjectMath::Projection p = CardProjectMath::build(camera, camera, cardAt(10., 100., 100.), false);
    EXPECT_FALSE(p.valid);
    double sx = 0.;
    double sy = 0.;
    EXPECT_FALSE(CardProjectMath::outputToSource(p, 32., 24., &sx, &sy));
}

namespace {
const char* const kRadialLens = "            uniform token model = \"nuke\"\n"
                                "            float parameters:k1 = -0.05\n";

// Writes plane, whose rows run bottom-up, as a float EXR over its window.
bool
writeMap(const std::string& path,
         const RenderedPlane& plane)
{
    const int width = plane.window.width();
    const int height = plane.window.height();

    return LensMapTest::writeExr(path, width, height, RectI(0, 0, width, height), plane.pixels);
}
} // namespace

class CardProject25DTest
    : public BaseTest {
protected:
    virtual void SetUp() OVERRIDE
    {
        BaseTest::SetUp();
        ASSERT_TRUE(_dir.isValid());
        ASSERT_TRUE(SceneSchemas::registerLensSchema(nullptr));
        getApp()->getProject()->reset(false, true);
        getApp()->getProject()->setAutoSetProjectFormatEnabled(true);
        getApp()->getProject()->setOrAddProjectFormat(Format(0, 0, (int)kFrameWidth, (int)kFrameHeight, "cardProject64x48", 1.));
    }

    // A blocking destroy: a queued one would leave the nodes active with no event loop to run it.
    virtual void TearDown() OVERRIDE
    {
        for (std::vector<NodePtr>::reverse_iterator it = _nodes.rbegin(); it != _nodes.rend(); ++it) {
            (*it)->destroyNode(true, false);
        }
        _nodes.clear();
        getApp()->getProject()->reset(false, true);
        BaseTest::TearDown();
    }

    NodePtr make(const char* pluginID)
    {
        NodePtr node = createNode(QString::fromUtf8(pluginID));
        if (node) {
            _nodes.push_back(node);
        }

        return node;
    }

    static CardProject25D* effectOf(const NodePtr& node)
    {
        return dynamic_cast<CardProject25D*>(node->getEffectInstance().get());
    }

    // Source and Render connected, Projection Frame 1, impulse filtering and the card filling
    // the camera's frame. Horizontal fit, so the 36 mm aperture spans the format's width.
    void makeSetup(NodePtr* source,
                   NodePtr* camera,
                   NodePtr* card)
    {
        *source = make(kTestPluginIDParitySource);
        ASSERT_TRUE(bool(*source));
        *camera = make(PLUGINID_NATRON_USDCAMERA);
        ASSERT_TRUE(bool(*camera));
        *card = make(PLUGINID_NATRON_CARDPROJECT25D);
        ASSERT_TRUE(bool(*card));
        connectNodes(*source, *card, kCardProject25DInputSource, true);
        connectNodes(*camera, *card, kCardProject25DInputRender, true);
        ASSERT_TRUE(setKnobValues(*card, kCardProject25DParamProjectionFrame, { 1. }));
        ASSERT_TRUE(setKnobValues(*card, kCardProject25DParamFitMode, { 1. }));
        ASSERT_TRUE(setKnobValues(*card, kResamplerParamFilterType, { (double)Resampler::eFilterImpulse }));
        CardProject25D* effect = effectOf(*card);
        ASSERT_TRUE(effect != NULL);
        std::string error;
        ASSERT_TRUE(effect->placeInFrontOfCamera(&error)) << error;
    }

    static bool renderRGBA(const NodePtr& node,
                           double time,
                           RenderedPlane* plane,
                           std::string* error,
                           bool byPassCache = true)
    {
        const std::list<ImageLayerDesc> rgba(1, ImageLayerDesc::getRGBAComponents());
        std::vector<RenderedPlane> planes;
        if (!renderNodePlanesDirect(node, time, ViewIdx(0), 0, RectI(0, 0, (int)kFrameWidth, (int)kFrameHeight), rgba, &planes, error, byPassCache)
            || (planes.size() != 1)) {
            return false;
        }
        *plane = planes[0];

        return true;
    }

    static double maxDifference(const RenderedPlane& a,
                                const RenderedPlane& b)
    {
        if (a.pixels.size() != b.pixels.size()) {
            return 1e30;
        }
        double d = 0.;
        for (std::size_t i = 0; i < a.pixels.size(); ++i) {
            d = std::max(d, (double)std::abs(a.pixels[i] - b.pixels[i]));
        }

        return d;
    }

    NodePtr makeReader(const std::string& text)
    {
        const std::string path = (_dir.path() + QString::fromUtf8("/scene") + QString::number(_files++) + QString::fromUtf8(".usda")).toStdString();
        {
            std::ofstream out(path.c_str());
            out << text;
        }
        NodePtr reader = make(PLUGINID_NATRON_USDREAD);
        EXPECT_TRUE(bool(reader));
        if (!reader) {
            return reader;
        }
        KnobFile* file = dynamic_cast<KnobFile*>(reader->getKnobByName(kUSDReadParamFile).get());
        EXPECT_TRUE(file != nullptr);
        if (file) {
            file->setValue(path);
        }

        return reader;
    }

    // A camera at the origin whose 36 x 27 mm aperture has the format's aspect, so Fit Mode
    // spreads its lenses over exactly the format; lens is the NatronLens prim's body.
    static std::string lensScene(const std::string& lens)
    {
        return "#usda 1.0\n"
               "def Xform \"World\"\n{\n"
               "    def Camera \"Cam\"\n    {\n"
               "        float focalLength = 50\n"
               "        float horizontalAperture = 36\n"
               "        float verticalAperture = 27\n"
               "        def NatronLens \"lens\"\n        {\n"
            + lens + "        }\n"
                     "    }\n}\n";
    }

    // makeSetup() with the camera read from scene text, both lenses at None and a cubic filter.
    void makeLensSetup(const std::string& text,
                       NodePtr* source,
                       NodePtr* reader,
                       NodePtr* card)
    {
        *source = make(kTestPluginIDParitySource);
        ASSERT_TRUE(bool(*source));
        *reader = makeReader(text);
        ASSERT_TRUE(bool(*reader));
        *card = make(PLUGINID_NATRON_CARDPROJECT25D);
        ASSERT_TRUE(bool(*card));
        connectNodes(*source, *card, kCardProject25DInputSource, true);
        connectNodes(*reader, *card, kCardProject25DInputRender, true);
        ASSERT_TRUE(setKnobValue(*card, kCardProject25DParamRenderCameraPath, std::string("/World/Cam")));
        ASSERT_TRUE(setKnobValue(*card, kCardProject25DParamRenderLens, std::string(SceneLensSource::noneLensId())));
        ASSERT_TRUE(setKnobValue(*card, kCardProject25DParamProjectionLens, std::string(SceneLensSource::noneLensId())));
        ASSERT_TRUE(setKnobValues(*card, kCardProject25DParamProjectionFrame, { 1. }));
        ASSERT_TRUE(setKnobValues(*card, kCardProject25DParamFitMode, { 1. }));
        ASSERT_TRUE(setKnobValues(*card, kResamplerParamFilterType, { (double)Resampler::eFilterCubic }));
        CardProject25D* effect = effectOf(*card);
        ASSERT_TRUE(effect != NULL);
        std::string error;
        ASSERT_TRUE(effect->placeInFrontOfCamera(&error)) << error;
    }

    std::string mapPath()
    {
        return (_dir.path() + QString::fromUtf8("/map") + QString::number(_files++) + QString::fromUtf8(".exr")).toStdString();
    }

    // An STMap of the lens on the camera of reader, as LensDistortion renders it.
    NodePtr makeLensMap(const NodePtr& source,
                        const NodePtr& reader,
                        const char* direction)
    {
        NodePtr node = make(PLUGINID_NATRON_LENSDISTORTION);
        EXPECT_TRUE(bool(node));
        if (!node) {
            return node;
        }
        connectNodes(source, node, kLensDistortionInputSource, true);
        connectNodes(reader, node, kLensDistortionInputScene, true);
        EXPECT_TRUE(setKnobValue(node, kLensDistortionParamModelSource, std::string(kLensDistortionModelSourceScene)));
        EXPECT_TRUE(setKnobValue(node, kLensDistortionParamCameraPath, std::string("/World/Cam")));
        EXPECT_TRUE(setKnobValue(node, kLensDistortionParamDirection, std::string(direction)));
        EXPECT_TRUE(setKnobValue(node, kLensDistortionParamOutputMode, std::string(kLensDistortionOutputSTMap)));

        return node;
    }

    // The largest difference away from a border of the frame, where the maps clamp.
    static double maxInteriorDifference(const RenderedPlane& a,
                                        const RenderedPlane& b,
                                        int border)
    {
        if (a.pixels.size() != b.pixels.size()) {
            return 1e30;
        }
        double d = 0.;
        for (int y = border; y < (int)kFrameHeight - border; ++y) {
            for (int x = border; x < (int)kFrameWidth - border; ++x) {
                for (int c = 0; c < 4; ++c) {
                    const std::size_t i = ((std::size_t)y * (std::size_t)kFrameWidth + (std::size_t)x) * 4 + (std::size_t)c;
                    d = std::max(d, (double)std::abs(a.pixels[i] - b.pixels[i]));
                }
            }
        }

        return d;
    }

    // Where maxInteriorDifference() finds its largest difference, and how many values exceed tolerance.
    static std::string describeInteriorDifference(const RenderedPlane& a,
                                                  const RenderedPlane& b,
                                                  int border,
                                                  double tolerance)
    {
        std::ostringstream out;
        if (a.pixels.size() != b.pixels.size()) {
            out << "plane sizes differ: " << a.pixels.size() << " vs " << b.pixels.size();

            return out.str();
        }
        double worst = -1.;
        int wx = -1;
        int wy = -1;
        int wc = -1;
        int over = 0;
        for (int y = border; y < (int)kFrameHeight - border; ++y) {
            for (int x = border; x < (int)kFrameWidth - border; ++x) {
                for (int c = 0; c < 4; ++c) {
                    const std::size_t i = ((std::size_t)y * (std::size_t)kFrameWidth + (std::size_t)x) * 4 + (std::size_t)c;
                    const double d = std::abs((double)a.pixels[i] - (double)b.pixels[i]);
                    if (!(d <= tolerance)) {
                        ++over;
                    }
                    if (d > worst) {
                        worst = d;
                        wx = x;
                        wy = y;
                        wc = c;
                    }
                }
            }
        }
        out << "worst at (" << wx << ", " << wy << ") channel " << wc;
        if (wc >= 0) {
            const std::size_t i = ((std::size_t)wy * (std::size_t)kFrameWidth + (std::size_t)wx) * 4 + (std::size_t)wc;
            out << ": " << a.pixels[i] << " vs " << b.pixels[i];
        }
        out << "; " << over << " values over " << tolerance;

        return out.str();
    }

    // A zero IDistort map on input, which moves nothing but keeps a lone map on the other side
    // from standing in for it through its inverse.
    void connectIdentityMap(const NodePtr& card,
                            int input,
                            const char* modeParam)
    {
        NodePtr zero = make(PLUGINID_NATRON_CONSTANT);
        ASSERT_TRUE(bool(zero));
        ASSERT_TRUE(setKnobValues(zero, kConstantParamColor, { 0., 0., 0., 0. }));
        ASSERT_TRUE(setKnobValue(card, modeParam, std::string(kCardProject25DMapModeIDistort)));
        connectNodes(zero, card, input, true);
    }

    // makeLensSetup() with a camera whose lens has maps and no model: files written from maps, the
    // Undistort and the Redistort STMap of kRadialLens.
    void makeMapLensSetup(NodePtr* source,
                          NodePtr* card,
                          NodePtr maps[2])
    {
        std::string attributes;
        NodePtr mapSource = make(kTestPluginIDParitySource);
        ASSERT_TRUE(bool(mapSource));
        NodePtr modelReader = makeReader(lensScene(kRadialLens));
        ASSERT_TRUE(bool(modelReader));
        const char* const directions[2] = { kLensDistortionDirectionUndistort, kLensDistortionDirectionDistort };
        const char* const names[2] = { "undistortMap", "redistortMap" };
        for (int k = 0; k < 2; ++k) {
            maps[k] = makeLensMap(mapSource, modelReader, directions[k]);
            ASSERT_TRUE(bool(maps[k]));
            RenderedPlane plane;
            std::string error;
            ASSERT_TRUE(renderRGBA(maps[k], 1., &plane, &error)) << error;
            // The map inputs ignore alpha, where a lens's map is transparent at alpha 0.
            for (std::size_t i = 3; i < plane.pixels.size(); i += 4) {
                plane.pixels[i] = 1.f;
            }
            const std::string path = (_dir.path() + QString::fromUtf8("/map") + QString::number(_files++) + QString::fromUtf8(".exr")).toStdString();
            ASSERT_TRUE(writeMap(path, plane)) << path;
            attributes += std::string("            asset ") + names[k] + " = @" + path + "@\n";
        }
        NodePtr reader;
        makeLensSetup(lensScene(attributes), source, &reader, card);
    }

    std::vector<NodePtr> _nodes;
    QTemporaryDir _dir;
    int _files = 0;
};

TEST_F(CardProject25DTest, DefaultsAndScriptNames)
{
    NodePtr card = make(PLUGINID_NATRON_CARDPROJECT25D);
    ASSERT_TRUE(bool(card));

    struct DoubleDefault {
        const char* name;
        int dimensions;
        double values[3];
    };
    const DoubleDefault doubles[] = {
        { kCardProject25DParamTranslate, 3, { 0., 0., -10. } },
        { kCardProject25DParamRotate, 3, { 0., 0., 0. } },
        { kCardProject25DParamScale, 3, { 1., 1., 1. } },
        { kCardProject25DParamUniformScale, 1, { 1. } },
        { kCardProject25DParamCardWidth, 1, { 7.2 } },
        { kCardProject25DParamCardHeight, 1, { 4.05 } },
        { kCardProject25DParamDistance, 1, { 10. } },
        { kCardProject25DParamUndistortUVOffset, 2, { 0., 0. } },
        { kCardProject25DParamUndistortUVScale, 2, { 1., 1. } },
        { kCardProject25DParamRedistortUVOffset, 2, { 0., 0. } },
        { kCardProject25DParamRedistortUVScale, 2, { 1., 1. } },
        { kCardProject25DParamMotionBlur, 1, { 0. } },
        { kCardProject25DParamShutter, 1, { 0.5 } },
        { kCardProject25DParamShutterCustomOffset, 1, { 0. } },
    };
    for (const DoubleDefault& d : doubles) {
        KnobDoublePtr knob = std::dynamic_pointer_cast<KnobDouble>(card->getKnobByName(d.name));
        ASSERT_TRUE(bool(knob)) << d.name;
        ASSERT_EQ(d.dimensions, knob->getDimension()) << d.name;
        for (int i = 0; i < d.dimensions; ++i) {
            EXPECT_DOUBLE_EQ(d.values[i], knob->getValue(i)) << d.name << " " << i;
        }
    }

    KnobDoublePtr projectionFrame = std::dynamic_pointer_cast<KnobDouble>(card->getKnobByName(kCardProject25DParamProjectionFrame));
    ASSERT_TRUE(bool(projectionFrame));
    EXPECT_DOUBLE_EQ((double)getApp()->getTimeLine()->currentFrame(), projectionFrame->getValue());

    struct ChoiceDefault {
        const char* name;
        int index;
    };
    const ChoiceDefault choices[] = {
        { kCardProject25DParamRenderCamera, 0 },
        { kCardProject25DParamProjectionCamera, 0 },
        { kCardProject25DParamRenderLens, 0 },
        { kCardProject25DParamProjectionLens, 0 },
        { kCardProject25DParamFitMode, 0 },
        { kCardProject25DParamTransformOrder, 0 },
        { kCardProject25DParamRotateOrder, 0 },
        { kCardProject25DParamUndistortMode, 0 },
        { kCardProject25DParamRedistortMode, 0 },
        { kCardProject25DParamFormatFrom, 0 },
        { kCardProject25DParamOutside, 0 },
        { kResamplerParamFilterType, (int)Resampler::eFilterCubic },
        { kCardProject25DParamShutterOffset, (int)Resampler::eShutterOffsetStart },
    };
    for (const ChoiceDefault& c : choices) {
        KnobChoicePtr knob = std::dynamic_pointer_cast<KnobChoice>(card->getKnobByName(c.name));
        ASSERT_TRUE(bool(knob)) << c.name;
        EXPECT_EQ(c.index, knob->getValue()) << c.name;
    }

    struct BoolDefault {
        const char* name;
        bool value;
    };
    const BoolDefault bools[] = {
        { kCardProject25DParamFrameHold, true },
        { kCardProject25DParamHoldSource, true },
        { kResamplerParamFilterClamp, false },
        { kCardProject25DParamBackFaceCull, false },
    };
    for (const BoolDefault& b : bools) {
        KnobBoolPtr knob = std::dynamic_pointer_cast<KnobBool>(card->getKnobByName(b.name));
        ASSERT_TRUE(bool(knob)) << b.name;
        EXPECT_EQ(b.value, knob->getValue()) << b.name;
    }

    const char* const paths[] = { kCardProject25DParamRenderCameraPath, kCardProject25DParamProjectionCameraPath };
    for (const char* name : paths) {
        KnobStringPtr knob = std::dynamic_pointer_cast<KnobString>(card->getKnobByName(name));
        ASSERT_TRUE(bool(knob)) << name;
        EXPECT_EQ(std::string(), knob->getValue()) << name;
    }
    EXPECT_TRUE(bool(std::dynamic_pointer_cast<KnobButton>(card->getKnobByName(kCardProject25DParamPlaceInFrontOfCamera))));

    struct ChannelDefault {
        const char* name;
        const char* channel;
    };
    const ChannelDefault channels[] = {
        { kCardProject25DParamUndistortChannelU, "R" },
        { kCardProject25DParamUndistortChannelV, "G" },
        { kCardProject25DParamRedistortChannelU, "R" },
        { kCardProject25DParamRedistortChannelV, "G" },
    };
    for (const ChannelDefault& c : channels) {
        KnobChannelSelectPtr knob = std::dynamic_pointer_cast<KnobChannelSelect>(card->getKnobByName(c.name));
        ASSERT_TRUE(bool(knob)) << c.name;
        EXPECT_EQ(knob->encode(std::string(kNatronColorViewRGBA) + "." + c.channel), knob->getValue()) << c.name;
    }
}

TEST_F(CardProject25DTest, AnUnresolvedCameraPathNamesIt)
{
    NodePtr source;
    NodePtr camera;
    NodePtr card;
    makeSetup(&source, &camera, &card);

    ASSERT_TRUE(setKnobValue(card, kCardProject25DParamProjectionCameraPath, std::string("/nowhere")));
    std::string error;
    EXPECT_FALSE(effectOf(card)->placeInFrontOfCamera(&error));
    EXPECT_NE(std::string::npos, error.find("/nowhere")) << error;

    ASSERT_TRUE(setKnobValue(card, kCardProject25DParamRenderCameraPath, std::string("/nope")));
    RenderedPlane plane;
    EXPECT_FALSE(renderRGBA(card, 1., &plane, &error));
    ASSERT_TRUE(card->hasPersistentMessage());
    QString message;
    int type = 0;
    card->getPersistentMessage(&message, &type, false);
    EXPECT_TRUE(message.contains(QString::fromUtf8("/nope"))) << message.toStdString();
}

TEST_F(CardProject25DTest, IdenticalCamerasRenderTheSource)
{
    NodePtr source;
    NodePtr camera;
    NodePtr card;
    makeSetup(&source, &camera, &card);

    std::string error;
    RenderedPlane expected;
    ASSERT_TRUE(renderRGBA(source, 1., &expected, &error)) << error;
    RenderedPlane plane;
    ASSERT_TRUE(renderRGBA(card, 1., &plane, &error)) << error;
    EXPECT_LE(maxDifference(expected, plane), 1e-4);
}

TEST_F(CardProject25DTest, ACancellingMapPairAndOneMapWithItsInverseRenderAlike)
{
    NodePtr source;
    NodePtr camera;
    NodePtr card;
    makeSetup(&source, &camera, &card);
    // Twice the frame, so the shifted positions stay on the card.
    ASSERT_TRUE(setKnobValues(card, kCardProject25DParamUniformScale, { 2. }));

    // A constant IDistort offset of (3, 2) pixels, taken off again by its negative.
    NodePtr redistort = make(PLUGINID_NATRON_CONSTANT);
    ASSERT_TRUE(bool(redistort));
    ASSERT_TRUE(setKnobValues(redistort, kConstantParamColor, { 3., 2., 0., 0. }));
    NodePtr undistort = make(PLUGINID_NATRON_CONSTANT);
    ASSERT_TRUE(bool(undistort));
    ASSERT_TRUE(setKnobValues(undistort, kConstantParamColor, { -3., -2., 0., 0. }));
    ASSERT_TRUE(setKnobValue(card, kCardProject25DParamRedistortMode, std::string(kCardProject25DMapModeIDistort)));
    ASSERT_TRUE(setKnobValue(card, kCardProject25DParamUndistortMode, std::string(kCardProject25DMapModeIDistort)));
    connectNodes(redistort, card, kCardProject25DInputRedistort, true);
    connectNodes(undistort, card, kCardProject25DInputUndistort, true);

    std::string error;
    RenderedPlane expected;
    ASSERT_TRUE(renderRGBA(source, 1., &expected, &error)) << error;
    RenderedPlane pair;
    ASSERT_TRUE(renderRGBA(card, 1., &pair, &error)) << error;
    EXPECT_LE(maxDifference(expected, pair), 1e-4);

    disconnectNodes(undistort, card, true);
    RenderedPlane inverted;
    ASSERT_TRUE(renderRGBA(card, 1., &inverted, &error)) << error;
    // Half a pixel of the source's steepest slope, which is under 0.06 a pixel.
    EXPECT_LE(maxDifference(pair, inverted), 0.03);
}

TEST_F(CardProject25DTest, HoldSourceReadsTheHeldFrame)
{
    NodePtr source;
    NodePtr camera;
    NodePtr card;
    makeSetup(&source, &camera, &card);

    std::string error;
    RenderedPlane held;
    ASSERT_TRUE(renderRGBA(source, 1., &held, &error)) << error;
    RenderedPlane current;
    ASSERT_TRUE(renderRGBA(source, 5., &current, &error)) << error;
    RenderedPlane plane;
    ASSERT_TRUE(renderRGBA(card, 5., &plane, &error)) << error;
    EXPECT_LE(maxDifference(held, plane), 1e-4);

    ASSERT_TRUE(setKnobValues(card, kCardProject25DParamHoldSource, { 0. }));
    ASSERT_TRUE(renderRGBA(card, 5., &plane, &error)) << error;
    EXPECT_LE(maxDifference(current, plane), 1e-4);
}

TEST_F(CardProject25DTest, OnlyACardCoveringTheOutputOffersItsHomographyToConcatenate)
{
    NodePtr source;
    NodePtr camera;
    NodePtr card;
    makeSetup(&source, &camera, &card);
    CardProject25D* effect = effectOf(card);
    ASSERT_TRUE(effect != NULL);

    EffectInstancePtr input;
    Transform::Matrix3x3 matrix;
    EXPECT_EQ(eStatusOK, effect->getTransform_public(1., RenderScale::identity, false, ViewIdx(0), &input, &matrix));
    EXPECT_TRUE(input == source->getEffectInstance());

    // Half the frame: the rest of the output is Outside, which a concatenated matrix would fill
    // with the stretched Source.
    ASSERT_TRUE(setKnobValues(card, kCardProject25DParamUniformScale, { 0.5 }));
    input.reset();
    EXPECT_EQ(eStatusReplyDefault, effect->getTransform_public(1., RenderScale::identity, false, ViewIdx(0), &input, &matrix));
    EXPECT_EQ(eStatusOK, effect->getOverlayTransform_public(1., RenderScale::identity, true, ViewIdx(0), &input, &matrix));

    // Filling the frame again, but turned away from the camera and culled.
    ASSERT_TRUE(setKnobValues(card, kCardProject25DParamUniformScale, { 1. }));
    ASSERT_TRUE(setKnobValues(card, kCardProject25DParamRotate, { 0., 180., 0. }));
    ASSERT_TRUE(setKnobValues(card, kCardProject25DParamBackFaceCull, { 1. }));
    EXPECT_EQ(eStatusReplyDefault, effect->getTransform_public(1., RenderScale::identity, false, ViewIdx(0), &input, &matrix));
}

TEST_F(CardProject25DTest, MotionBlurOfAStaticSetupChangesNothing)
{
    NodePtr source;
    NodePtr camera;
    NodePtr card;
    makeSetup(&source, &camera, &card);

    std::string error;
    RenderedPlane still;
    ASSERT_TRUE(renderRGBA(card, 1., &still, &error)) << error;
    ASSERT_TRUE(setKnobValues(card, kCardProject25DParamMotionBlur, { 1. }));
    RenderedPlane blurred;
    ASSERT_TRUE(renderRGBA(card, 1., &blurred, &error)) << error;
    EXPECT_LE(maxDifference(still, blurred), 1e-5);
}

TEST_F(CardProject25DTest, APanningCameraBlursTheCardEdgeToTheSweptWidth)
{
    NodePtr source;
    NodePtr camera;
    NodePtr card;
    makeSetup(&source, &camera, &card);

    // Equal steps, so the curve is a straight line between the inner keys.
    KnobDoublePtr rotate = std::dynamic_pointer_cast<KnobDouble>(camera->getKnobByName(kSceneParamRotate));
    ASSERT_TRUE(bool(rotate));
    for (int frame = 0; frame <= 5; ++frame) {
        rotate->setValueAtTime(frame, -8. * (frame - 1), ViewSpec::all(), 1);
    }
    ASSERT_TRUE(setKnobValue(card, kCardProject25DParamOutside, std::string(kCardProject25DOutsideTransparent)));
    ASSERT_TRUE(setKnobValues(card, kCardProject25DParamMotionBlur, { 1. }));
    ASSERT_TRUE(setKnobValues(card, kCardProject25DParamShutter, { 0.5 }));

    std::string error;
    RenderedPlane plane;
    ASSERT_TRUE(renderRGBA(card, 2., &plane, &error)) << error;
    ASSERT_EQ(4u, plane.channels.size());

    // The card's right edge, at the source's right edge, as the camera turns over 2 .. 2.5.
    const double degreesStart = rotate->getValueAtTime(2., 1);
    const double degreesEnd = rotate->getValueAtTime(2.5, 1);
    double xStart = 0.;
    double xEnd = 0.;
    double y = 0.;
    pannedPoint(degreesStart, kFrameWidth, kFrameHeight / 2., &xStart, &y);
    pannedPoint(degreesEnd, kFrameWidth, kFrameHeight / 2., &xEnd, &y);
    const double width = std::abs(xEnd - xStart);
    ASSERT_GT(width, 3.);
    ASSERT_LT(std::max(xStart, xEnd), kFrameWidth);

    // Row 29 is in one of the source's alpha 1 bands.
    const int row = 29;
    int partial = 0;
    for (int x = 0; x < (int)kFrameWidth; ++x) {
        const float alpha = plane.pixels[((std::size_t)row * (std::size_t)kFrameWidth + x) * 4 + 3];
        if ((alpha > 1e-3f) && (alpha < 1.f - 1e-3f)) {
            ++partial;
        }
    }
    EXPECT_NEAR(width, (double)partial, 1.);
}

TEST_F(CardProject25DTest, AProjectionLensRendersAsItsUndistortMap)
{
    NodePtr source;
    NodePtr reader;
    NodePtr card;
    makeLensSetup(lensScene(kRadialLens), &source, &reader, &card);
    std::string error;
    RenderedPlane plain;
    ASSERT_TRUE(renderRGBA(card, 1., &plain, &error)) << error;

    ASSERT_TRUE(setKnobValue(card, kCardProject25DParamProjectionLens, std::string(SceneLensSource::defaultLensId())));
    RenderedPlane lens;
    ASSERT_TRUE(renderRGBA(card, 1., &lens, &error)) << error;
    EXPECT_GT(maxInteriorDifference(plain, lens, 2), 0.01);

    ASSERT_TRUE(setKnobValue(card, kCardProject25DParamProjectionLens, std::string(SceneLensSource::noneLensId())));
    NodePtr map = makeLensMap(source, reader, kLensDistortionDirectionUndistort);
    ASSERT_TRUE(bool(map));
    connectNodes(map, card, kCardProject25DInputUndistort, true);
    connectIdentityMap(card, kCardProject25DInputRedistort, kCardProject25DParamRedistortMode);
    RenderedPlane mapped;
    ASSERT_TRUE(renderRGBA(card, 1., &mapped, &error)) << error;
    // The map holds float UVs sampled between its pixel centres; the lens is exact.
    EXPECT_LE(maxInteriorDifference(mapped, lens, 2), 2e-3) << describeInteriorDifference(mapped, lens, 2, 2e-3);
}

TEST_F(CardProject25DTest, ARenderLensRendersAsItsRedistortMap)
{
    NodePtr source;
    NodePtr reader;
    NodePtr card;
    makeLensSetup(lensScene(kRadialLens), &source, &reader, &card);
    ASSERT_TRUE(setKnobValue(card, kCardProject25DParamRenderLens, std::string(SceneLensSource::defaultLensId())));
    std::string error;
    RenderedPlane lens;
    ASSERT_TRUE(renderRGBA(card, 1., &lens, &error)) << error;

    ASSERT_TRUE(setKnobValue(card, kCardProject25DParamRenderLens, std::string(SceneLensSource::noneLensId())));
    NodePtr map = makeLensMap(source, reader, kLensDistortionDirectionDistort);
    ASSERT_TRUE(bool(map));
    connectNodes(map, card, kCardProject25DInputRedistort, true);
    connectIdentityMap(card, kCardProject25DInputUndistort, kCardProject25DParamUndistortMode);
    RenderedPlane mapped;
    ASSERT_TRUE(renderRGBA(card, 1., &mapped, &error)) << error;
    EXPECT_LE(maxInteriorDifference(mapped, lens, 2), 2e-3) << describeInteriorDifference(mapped, lens, 2, 2e-3);
}

// A lens with maps and no model against the same maps, from the lens as a model, on the map inputs.
TEST_F(CardProject25DTest, AMapOnlyLensRendersAsItsMapsConnected)
{
    NodePtr source;
    NodePtr card;
    NodePtr maps[2];
    makeMapLensSetup(&source, &card, maps);
    if (HasFatalFailure()) {
        return;
    }
    ASSERT_TRUE(setKnobValues(card, kCardProject25DParamRotate, { 0., 0., 7. }));
    std::string error;
    const std::string none = SceneLensSource::noneLensId();
    const std::string first = SceneLensSource::defaultLensId();
    RenderedPlane plain;
    ASSERT_TRUE(renderRGBA(card, 1., &plain, &error)) << error;

    ASSERT_TRUE(setKnobValue(card, kCardProject25DParamProjectionLens, first));
    RenderedPlane projection;
    ASSERT_TRUE(renderRGBA(card, 1., &projection, &error)) << error;
    EXPECT_GT(maxInteriorDifference(plain, projection, 2), 0.01);

    ASSERT_TRUE(setKnobValue(card, kCardProject25DParamRenderLens, first));
    RenderedPlane both;
    ASSERT_TRUE(renderRGBA(card, 1., &both, &error)) << error;
    EXPECT_GT(maxInteriorDifference(projection, both, 2), 0.01);

    ASSERT_TRUE(setKnobValue(card, kCardProject25DParamProjectionLens, none));
    ASSERT_TRUE(setKnobValue(card, kCardProject25DParamRenderLens, none));
    connectNodes(maps[0], card, kCardProject25DInputUndistort, true);
    connectNodes(maps[1], card, kCardProject25DInputRedistort, true);
    RenderedPlane mapped;
    ASSERT_TRUE(renderRGBA(card, 1., &mapped, &error)) << error;
    EXPECT_LE(maxInteriorDifference(mapped, both, 2), 1e-4) << describeInteriorDifference(mapped, both, 2, 1e-4);

    disconnectNodes(maps[1], card, true);
    connectIdentityMap(card, kCardProject25DInputRedistort, kCardProject25DParamRedistortMode);
    ASSERT_TRUE(renderRGBA(card, 1., &mapped, &error)) << error;
    EXPECT_LE(maxInteriorDifference(mapped, projection, 2), 1e-4) << describeInteriorDifference(mapped, projection, 2, 1e-4);
}

TEST_F(CardProject25DTest, AMissingLensMapFileIsAnError)
{
    NodePtr source;
    NodePtr reader;
    NodePtr card;
    const std::string path = (_dir.path() + QString::fromUtf8("/missing.exr")).toStdString();
    makeLensSetup(lensScene("            asset undistortMap = @" + path + "@\n"), &source, &reader, &card);
    if (HasFatalFailure()) {
        return;
    }
    ASSERT_TRUE(setKnobValue(card, kCardProject25DParamProjectionLens, std::string(SceneLensSource::defaultLensId())));
    RenderedPlane plane;
    std::string error;
    EXPECT_FALSE(renderRGBA(card, 1., &plane, &error));
    QString message;
    int type = 0;
    card->getPersistentMessage(&message, &type, false);
    EXPECT_EQ((int)eMessageTypeError, type);
    EXPECT_NE(-1, message.indexOf(QString::fromUtf8("Projection Lens"))) << message.toStdString();
}

// A map of another resolution than the plate's is the same lens: here one scaling the plate.
TEST_F(CardProject25DTest, ALensMapOfAnotherResolutionRendersAlike)
{
    const int sizes[3][2] = { { (int)kFrameWidth, (int)kFrameHeight }, { 160, 120 }, { 32, 24 } };
    RenderedPlane atPlateResolution;
    for (int i = 0; i < 3; ++i) {
        SCOPED_TRACE(sizes[i][0]);
        const std::string path = mapPath();
        ASSERT_TRUE(LensMapTest::writeScalingMap(path, sizes[i][0], sizes[i][1], 0.5)) << path;
        NodePtr source;
        NodePtr reader;
        NodePtr card;
        makeLensSetup(lensScene("            asset undistortMap = @" + path + "@\n"), &source, &reader, &card);
        if (HasFatalFailure()) {
            return;
        }
        std::string error;
        RenderedPlane plain;
        ASSERT_TRUE(renderRGBA(card, 1., &plain, &error)) << error;
        ASSERT_TRUE(setKnobValue(card, kCardProject25DParamProjectionLens, std::string(SceneLensSource::defaultLensId())));
        RenderedPlane mapped;
        ASSERT_TRUE(renderRGBA(card, 1., &mapped, &error)) << error;
        EXPECT_GT(maxInteriorDifference(plain, mapped, 3), 0.01);
        if (i == 0) {
            atPlateResolution = mapped;
        } else {
            // Within the border a coarse map keeps its edge texels' displacement.
            EXPECT_LE(maxInteriorDifference(atPlateResolution, mapped, 3), 2e-3) << describeInteriorDifference(atPlateResolution, mapped, 3, 2e-3);
        }
    }
}

// The lens a map was made from renders as the map does whatever the map's own aspect ratio: the
// model scales with the aperture's width alone, so the map must not stretch to the aperture's height.
TEST_F(CardProject25DTest, ALensMapOfAnotherAspectRendersAsItsModel)
{
    const double k1 = -0.2;
    NodePtr source;
    NodePtr reader;
    NodePtr card;
    makeLensSetup(lensScene("            uniform token model = \"nuke\"\n"
                            "            float parameters:k1 = -0.2\n"),
                  &source, &reader, &card);
    if (HasFatalFailure()) {
        return;
    }
    std::string error;
    RenderedPlane plain;
    ASSERT_TRUE(renderRGBA(card, 1., &plain, &error)) << error;
    ASSERT_TRUE(setKnobValue(card, kCardProject25DParamProjectionLens, std::string(SceneLensSource::defaultLensId())));
    RenderedPlane modelled;
    ASSERT_TRUE(renderRGBA(card, 1., &modelled, &error)) << error;
    ASSERT_GT(maxInteriorDifference(plain, modelled, 3), 0.02);

    struct MapFormat {
        int width;
        int height;
        double par;
    };
    const MapFormat formats[3] = { { 256, 192, 1. }, { 256, 256, 1. }, { 128, 256, 2. } };
    for (const MapFormat& format : formats) {
        SCOPED_TRACE(std::to_string(format.width) + "x" + std::to_string(format.height));
        const std::string path = mapPath();
        ASSERT_TRUE(LensMapTest::writeRadialMap(path, format.width, format.height, format.par, k1)) << path;
        makeLensSetup(lensScene("            asset undistortMap = @" + path + "@\n"), &source, &reader, &card);
        if (HasFatalFailure()) {
            return;
        }
        ASSERT_TRUE(setKnobValue(card, kCardProject25DParamProjectionLens, std::string(SceneLensSource::defaultLensId())));
        RenderedPlane mapped;
        ASSERT_TRUE(renderRGBA(card, 1., &mapped, &error)) << error;
        // Stretching the square map moves the frame's top edge by about 2 pixels, 0.08 in green.
        EXPECT_LE(maxInteriorDifference(modelled, mapped, 3), 5e-3) << describeInteriorDifference(modelled, mapped, 3, 5e-3);
    }
}

// The render lens sends the frame's edge past the format, onto a larger card, and the projection
// lens brings it back: the two cancel only where the projection map's overscan is read.
TEST_F(CardProject25DTest, AnOverscanLensMapIsUsedOutsideItsFormat)
{
    const int width = (int)kFrameWidth;
    const int height = (int)kFrameHeight;
    const std::string redistort = mapPath();
    ASSERT_TRUE(LensMapTest::writeScalingMap(redistort, width, height, 1.25)) << redistort;
    const RectI windows[2] = { RectI(-16, -12, width + 16, height + 12), RectI(0, 0, width, height) };
    for (int i = 0; i < 2; ++i) {
        SCOPED_TRACE(i);
        const std::string undistort = mapPath();
        ASSERT_TRUE(LensMapTest::writeScalingMap(undistort, width, height, windows[i], 0.8)) << undistort;
        NodePtr source;
        NodePtr reader;
        NodePtr card;
        makeLensSetup(lensScene("            asset undistortMap = @" + undistort + "@\n            asset redistortMap = @" + redistort + "@\n"), &source, &reader, &card);
        if (HasFatalFailure()) {
            return;
        }
        ASSERT_TRUE(setKnobValues(card, kCardProject25DParamUniformScale, { 2. }));
        std::string error;
        RenderedPlane plain;
        ASSERT_TRUE(renderRGBA(card, 1., &plain, &error)) << error;
        ASSERT_TRUE(setKnobValue(card, kCardProject25DParamProjectionLens, std::string(SceneLensSource::defaultLensId())));
        ASSERT_TRUE(setKnobValue(card, kCardProject25DParamRenderLens, std::string(SceneLensSource::defaultLensId())));
        RenderedPlane both;
        ASSERT_TRUE(renderRGBA(card, 1., &both, &error)) << error;
        if (i == 0) {
            EXPECT_LE(maxInteriorDifference(plain, both, 2), 2e-3) << describeInteriorDifference(plain, both, 2, 2e-3);
        } else {
            EXPECT_GT(maxInteriorDifference(plain, both, 2), 0.01);
        }
    }
}

// The redistort map halves the plate, so its inverse has positions over the middle half alone: that
// half must render to its edge as with the undistort map that has positions everywhere.
TEST_F(CardProject25DTest, ALensWithOnlyARedistortMapRendersToTheEdgeOfItsInverse)
{
    const int width = (int)kFrameWidth;
    const int height = (int)kFrameHeight;
    const std::string undistort = mapPath();
    const std::string redistort = mapPath();
    ASSERT_TRUE(LensMapTest::writeScalingMap(undistort, 4 * width, 4 * height, 2.)) << undistort;
    ASSERT_TRUE(LensMapTest::writeScalingMap(redistort, 4 * width, 4 * height, 0.5)) << redistort;
    const std::string lenses[2] = { "            asset undistortMap = @" + undistort + "@\n", "            asset redistortMap = @" + redistort + "@\n" };
    RenderedPlane planes[2];
    for (int i = 0; i < 2; ++i) {
        SCOPED_TRACE(i);
        NodePtr source;
        NodePtr reader;
        NodePtr card;
        makeLensSetup(lensScene(lenses[i]), &source, &reader, &card);
        if (HasFatalFailure()) {
            return;
        }
        ASSERT_TRUE(setKnobValue(card, kCardProject25DParamProjectionLens, std::string(SceneLensSource::defaultLensId())));
        std::string error;
        ASSERT_TRUE(renderRGBA(card, 1., &planes[i], &error)) << error;
        ASSERT_EQ((std::size_t)width * height * 4, planes[i].pixels.size());
    }
    double worst = 0.;
    double brightest = 0.;
    for (int y = height / 4; y < 3 * height / 4; ++y) {
        for (int x = width / 4; x < 3 * width / 4; ++x) {
            for (int c = 0; c < 4; ++c) {
                const std::size_t i = ((std::size_t)y * width + x) * 4 + c;
                worst = std::max(worst, (double)std::abs(planes[0].pixels[i] - planes[1].pixels[i]));
                brightest = std::max(brightest, (double)planes[1].pixels[i]);
            }
        }
    }
    EXPECT_GT(brightest, 0.1);
    EXPECT_LE(worst, 5e-3);
}

TEST_F(CardProject25DTest, ALiveLensMapRendersAsItsFileDoes)
{
    NodePtr mapSource = make(kTestPluginIDParitySource);
    NodePtr modelReader = makeReader(lensScene(kRadialLens));
    ASSERT_TRUE(mapSource && modelReader);
    NodePtr map = makeLensMap(mapSource, modelReader, kLensDistortionDirectionUndistort);
    ASSERT_TRUE(bool(map));
    std::string error;
    RenderedPlane positions;
    ASSERT_TRUE(renderRGBA(map, 1., &positions, &error)) << error;
    const std::string path = mapPath();
    ASSERT_TRUE(writeMap(path, positions)) << path;

    const std::string first = SceneLensSource::defaultLensId();
    NodePtr source;
    NodePtr reader;
    NodePtr card;
    makeLensSetup(lensScene("            asset undistortMap = @" + path + "@\n"), &source, &reader, &card);
    if (HasFatalFailure()) {
        return;
    }
    RenderedPlane plain;
    ASSERT_TRUE(renderRGBA(card, 1., &plain, &error)) << error;
    ASSERT_TRUE(setKnobValue(card, kCardProject25DParamProjectionLens, first));
    RenderedPlane fromFile;
    ASSERT_TRUE(renderRGBA(card, 1., &fromFile, &error)) << error;
    EXPECT_GT(maxInteriorDifference(plain, fromFile, 2), 0.01);

    const std::string bareCamera = "#usda 1.0\n"
                                   "def Xform \"World\"\n{\n"
                                   "    def Camera \"Cam\"\n    {\n"
                                   "        float focalLength = 50\n"
                                   "        float horizontalAperture = 36\n"
                                   "        float verticalAperture = 27\n"
                                   "    }\n}\n";
    makeLensSetup(bareCamera, &source, &reader, &card);
    if (HasFatalFailure()) {
        return;
    }
    NodePtr sceneLens = make(PLUGINID_NATRON_USDLENSDISTORTION);
    ASSERT_TRUE(bool(sceneLens));
    disconnectNodes(reader, card, true);
    connectNodes(reader, sceneLens, kUSDLensDistortionInputScene, true);
    connectNodes(map, sceneLens, kUSDLensDistortionInputUndistortMap, true);
    ASSERT_TRUE(setKnobValue(sceneLens, kUSDLensDistortionParamPrimPattern, std::string("/World/Cam")));
    ASSERT_TRUE(setKnobValue(sceneLens, kUSDLensDistortionParamAddToLenses, std::string("append")));
    ASSERT_TRUE(setKnobValue(sceneLens, "model", std::string("none")));
    connectNodes(sceneLens, card, kCardProject25DInputRender, true);
    ASSERT_TRUE(setKnobValue(card, kCardProject25DParamProjectionLens, first));
    RenderedPlane live;
    // A live map is only ever rendered on a render thread, and clearing the caches purges every
    // node, which only the main thread may do.
    bool rendered = false;
    appPTR->clearAllCaches();
    std::thread renderThread([&]() { rendered = renderRGBA(card, 1., &live, &error, false); });
    renderThread.join();
    appPTR->clearAllCaches();
    ASSERT_TRUE(rendered) << error;
    EXPECT_LE(maxInteriorDifference(fromFile, live, 2), 1e-4) << describeInteriorDifference(fromFile, live, 2, 1e-4);
}

TEST_F(CardProject25DTest, ALensWithAModelAndMapsUsesTheModel)
{
    const std::string path = mapPath();
    ASSERT_TRUE(LensMapTest::writeScalingMap(path, (int)kFrameWidth, (int)kFrameHeight, 0.5)) << path;
    const std::string maps = "            asset undistortMap = @" + path + "@\n            asset redistortMap = @" + path + "@\n";
    const char* const lensParams[2] = { kCardProject25DParamProjectionLens, kCardProject25DParamRenderLens };
    for (const char* lensParam : lensParams) {
        SCOPED_TRACE(lensParam);
        const std::string lenses[3] = { kRadialLens, kRadialLens + maps, maps };
        RenderedPlane planes[3];
        for (int i = 0; i < 3; ++i) {
            NodePtr source;
            NodePtr reader;
            NodePtr card;
            makeLensSetup(lensScene(lenses[i]), &source, &reader, &card);
            if (HasFatalFailure()) {
                return;
            }
            ASSERT_TRUE(setKnobValue(card, lensParam, std::string(SceneLensSource::defaultLensId())));
            std::string error;
            ASSERT_TRUE(renderRGBA(card, 1., &planes[i], &error)) << error;
            QString message;
            int type = 0;
            card->getPersistentMessage(&message, &type, false);
            EXPECT_TRUE(message.isEmpty()) << message.toStdString();
        }
        EXPECT_EQ(0., maxDifference(planes[0], planes[1]));
        EXPECT_GT(maxInteriorDifference(planes[2], planes[1], 2), 0.01);
    }
}

TEST_F(CardProject25DTest, AnAbortedLensMapLoadLeavesNoMessageAndTheNextRenderLoadsIt)
{
    // Large enough to be read in several bands.
    const std::string path = mapPath();
    ASSERT_TRUE(LensMapTest::writeScalingMap(path, 1024, 768, 0.5)) << path;
    NodePtr source;
    NodePtr reader;
    NodePtr card;
    makeLensSetup(lensScene("            asset undistortMap = @" + path + "@\n"), &source, &reader, &card);
    if (HasFatalFailure()) {
        return;
    }
    std::string error;
    RenderedPlane plain;
    ASSERT_TRUE(renderRGBA(card, 1., &plain, &error)) << error;
    ASSERT_TRUE(setKnobValue(card, kCardProject25DParamProjectionLens, std::string(SceneLensSource::defaultLensId())));
    SceneLensMaps::Request request;
    request.undistortMap = path;
    {
        const LensMapTest::AbortInMapRead abort;
        EXPECT_EQ(EffectInstance::eRenderRoIRetCodeAborted,
                  LensMapTest::renderAbortable(card, 1., RectI(0, 0, (int)kFrameWidth, (int)kFrameHeight), abort.abortInfo()));
        EXPECT_TRUE(abort.reached());
    }
    EXPECT_TRUE(SceneLensMaps::findLoaded(request, SceneLensMaps::eDirectionUndistort) == nullptr);
    QString message;
    int type = 0;
    card->getPersistentMessage(&message, &type, false);
    EXPECT_TRUE(message.isEmpty()) << message.toStdString();

    RenderedPlane mapped;
    ASSERT_TRUE(renderRGBA(card, 1., &mapped, &error)) << error;
    EXPECT_GT(maxInteriorDifference(plain, mapped, 2), 0.01);
    EXPECT_FALSE(SceneLensMaps::findLoaded(request, SceneLensMaps::eDirectionUndistort) == nullptr);
}

TEST_F(CardProject25DTest, AConnectedMapOverridesTheLens)
{
    NodePtr source;
    NodePtr reader;
    NodePtr card;
    makeLensSetup(lensScene(kRadialLens), &source, &reader, &card);
    std::string error;
    RenderedPlane plain;
    ASSERT_TRUE(renderRGBA(card, 1., &plain, &error)) << error;

    // Zero IDistort offsets on both sides move nothing, so only a lens could change the result.
    NodePtr undistort = make(PLUGINID_NATRON_CONSTANT);
    ASSERT_TRUE(bool(undistort));
    ASSERT_TRUE(setKnobValues(undistort, kConstantParamColor, { 0., 0., 0., 0. }));
    NodePtr redistort = make(PLUGINID_NATRON_CONSTANT);
    ASSERT_TRUE(bool(redistort));
    ASSERT_TRUE(setKnobValues(redistort, kConstantParamColor, { 0., 0., 0., 0. }));
    ASSERT_TRUE(setKnobValue(card, kCardProject25DParamRedistortMode, std::string(kCardProject25DMapModeIDistort)));
    ASSERT_TRUE(setKnobValue(card, kCardProject25DParamUndistortMode, std::string(kCardProject25DMapModeIDistort)));
    connectNodes(undistort, card, kCardProject25DInputUndistort, true);
    connectNodes(redistort, card, kCardProject25DInputRedistort, true);
    ASSERT_TRUE(setKnobValue(card, kCardProject25DParamRenderLens, std::string(SceneLensSource::defaultLensId())));
    ASSERT_TRUE(setKnobValue(card, kCardProject25DParamProjectionLens, std::string(SceneLensSource::defaultLensId())));
    RenderedPlane mapped;
    ASSERT_TRUE(renderRGBA(card, 1., &mapped, &error)) << error;
    EXPECT_LE(maxInteriorDifference(plain, mapped, 0), 1e-4);

    QString message;
    int type = 0;
    card->getPersistentMessage(&message, &type, false);
    EXPECT_TRUE(message.isEmpty()) << message.toStdString();

    // Without the Redistort map the render lens takes that side.
    disconnectNodes(redistort, card, true);
    RenderedPlane half;
    ASSERT_TRUE(renderRGBA(card, 1., &half, &error)) << error;
    EXPECT_GT(maxInteriorDifference(plain, half, 2), 0.01);
}

TEST_F(CardProject25DTest, ALensWithholdsTheHomography)
{
    NodePtr source;
    NodePtr reader;
    NodePtr card;
    makeLensSetup(lensScene(kRadialLens), &source, &reader, &card);
    CardProject25D* effect = effectOf(card);
    ASSERT_TRUE(effect != NULL);
    EffectInstancePtr input;
    Transform::Matrix3x3 matrix;
    EXPECT_EQ(eStatusOK, effect->getTransform_public(1., RenderScale::identity, false, ViewIdx(0), &input, &matrix));

    const char* const lenses[] = { kCardProject25DParamRenderLens, kCardProject25DParamProjectionLens };
    for (const char* name : lenses) {
        ASSERT_TRUE(setKnobValue(card, name, std::string(SceneLensSource::defaultLensId())));
        input.reset();
        EXPECT_EQ(eStatusReplyDefault, effect->getTransform_public(1., RenderScale::identity, false, ViewIdx(0), &input, &matrix)) << name;
        ASSERT_TRUE(setKnobValue(card, name, std::string(SceneLensSource::noneLensId())));
    }
}

// A named lens the camera lacks warns, while Default on a camera with no lens says nothing.
TEST_F(CardProject25DTest, OnlyAMissingNamedLensWarns)
{
    NodePtr source;
    NodePtr reader;
    NodePtr card;
    makeLensSetup("#usda 1.0\n"
                  "def Xform \"World\"\n{\n"
                  "    def Camera \"Cam\"\n    {\n"
                  "        float focalLength = 50\n"
                  "        float horizontalAperture = 36\n"
                  "        float verticalAperture = 27\n"
                  "    }\n}\n",
                  &source, &reader, &card);
    ASSERT_TRUE(setKnobValue(card, kCardProject25DParamRenderLens, std::string(SceneLensSource::defaultLensId())));
    std::string error;
    RenderedPlane plane;
    ASSERT_TRUE(renderRGBA(card, 1., &plane, &error)) << error;
    QString message;
    int type = 0;
    card->getPersistentMessage(&message, &type, false);
    EXPECT_TRUE(message.isEmpty()) << message.toStdString();

    KnobChoicePtr lens = std::dynamic_pointer_cast<KnobChoice>(card->getKnobByName(kCardProject25DParamRenderLens));
    ASSERT_TRUE(lens != nullptr);
    std::vector<ChoiceOption> options = lens->getEntries_mt_safe();
    options.push_back(ChoiceOption("plate", "plate", ""));
    lens->populateChoices(options);
    ASSERT_TRUE(setKnobValue(card, kCardProject25DParamRenderLens, std::string("plate")));
    ASSERT_TRUE(renderRGBA(card, 1., &plane, &error)) << error;
    card->getPersistentMessage(&message, &type, false);
    EXPECT_EQ((int)eMessageTypeWarning, type);
    EXPECT_NE(-1, message.indexOf(QString::fromUtf8("Render Lens"))) << message.toStdString();
}

// One case of CPU/GPU parity: the frame rendered at time with the GPU and without.
class CardProject25DGpuTest
    : public CardProject25DTest {
protected:
    void expectGpuParity(const char* what,
                         const std::vector<NodePtr>& graph,
                         const NodePtr& card,
                         double time)
    {
        const EndToEndResult result = renderEndToEnd(graph, card, RectI(0, 0, (int)kFrameWidth, (int)kFrameHeight), time);
        if (result.skipped) {
            return;
        }
        ASSERT_TRUE(result.ok) << what << ": " << result.error;
        EXPECT_EQ(1u, result.gpuTasksPerNode.count(card->getScriptName_mt_safe())) << what << ": the card fell back to the CPU";
        ASSERT_EQ(result.cpu.size(), result.gpu.size()) << what;
        const ImageDiff diff = compareImages(result.cpu, result.gpu, ParityTolerance::resampling());
        EXPECT_GT(diff.compared, 0u) << what;
        EXPECT_EQ(0u, diff.mismatches) << what << ": worst " << diff.worstAbsolute << ", first at float " << diff.firstMismatchIndex;
    }
};

class CardProject25DGpuLensTest
    : public CardProject25DGpuTest {
};

// A turned, shrunk card under a cubic filter, so the frame has filtered taps, the card's edges and
// the opaque outside.
TEST_F(CardProject25DGpuTest, ATurnedCardRendersAlikeOnTheGpu)
{
    NodePtr source;
    NodePtr camera;
    NodePtr card;
    makeSetup(&source, &camera, &card);
    ASSERT_TRUE(setKnobValues(card, kCardProject25DParamRotate, { 0., 0., 7. }));
    ASSERT_TRUE(setKnobValues(card, kCardProject25DParamUniformScale, { 0.8 }));
    ASSERT_TRUE(setKnobValues(card, kResamplerParamFilterType, { (double)Resampler::eFilterCubic }));
    expectGpuParity("opaque outside", { source, camera, card }, card, 1.);

    ASSERT_TRUE(setKnobValue(card, kCardProject25DParamOutside, std::string(kCardProject25DOutsideTransparent)));
    expectGpuParity("transparent outside", { source, camera, card }, card, 1.);
}

TEST_F(CardProject25DGpuTest, AHeldSourceRendersAlikeOnTheGpu)
{
    NodePtr source;
    NodePtr camera;
    NodePtr card;
    makeSetup(&source, &camera, &card);
    ASSERT_TRUE(setKnobValues(card, kCardProject25DParamRotate, { 0., 0., 7. }));
    expectGpuParity("held at frame 1, rendered at 5", { source, camera, card }, card, 5.);
}

TEST_F(CardProject25DGpuTest, MotionBlurRendersAlikeOnTheGpu)
{
    NodePtr source;
    NodePtr camera;
    NodePtr card;
    makeSetup(&source, &camera, &card);
    KnobDoublePtr rotate = std::dynamic_pointer_cast<KnobDouble>(camera->getKnobByName(kSceneParamRotate));
    ASSERT_TRUE(bool(rotate));
    for (int frame = 0; frame <= 5; ++frame) {
        rotate->setValueAtTime(frame, -8. * (frame - 1), ViewSpec::all(), 1);
    }
    ASSERT_TRUE(setKnobValues(card, kCardProject25DParamMotionBlur, { 1. }));
    ASSERT_TRUE(setKnobValues(card, kResamplerParamFilterType, { (double)Resampler::eFilterCubic }));
    expectGpuParity("panning camera", { source, camera, card }, card, 2.);
}

TEST_F(CardProject25DGpuLensTest, AMapPairRendersAlikeOnTheGpu)
{
    NodePtr source;
    NodePtr camera;
    NodePtr card;
    makeSetup(&source, &camera, &card);
    ASSERT_TRUE(setKnobValues(card, kCardProject25DParamRotate, { 0., 0., 7. }));
    ASSERT_TRUE(setKnobValues(card, kResamplerParamFilterType, { (double)Resampler::eFilterCubic }));
    NodePtr redistort = make(PLUGINID_NATRON_CONSTANT);
    ASSERT_TRUE(bool(redistort));
    ASSERT_TRUE(setKnobValues(redistort, kConstantParamColor, { 3., 2., 0., 0. }));
    NodePtr undistort = make(PLUGINID_NATRON_CONSTANT);
    ASSERT_TRUE(bool(undistort));
    ASSERT_TRUE(setKnobValues(undistort, kConstantParamColor, { -1.5, 2.5, 0., 0. }));
    ASSERT_TRUE(setKnobValue(card, kCardProject25DParamRedistortMode, std::string(kCardProject25DMapModeIDistort)));
    ASSERT_TRUE(setKnobValue(card, kCardProject25DParamUndistortMode, std::string(kCardProject25DMapModeIDistort)));
    connectNodes(redistort, card, kCardProject25DInputRedistort, true);
    connectNodes(undistort, card, kCardProject25DInputUndistort, true);
    expectGpuParity("IDistort pair", { source, camera, redistort, undistort, card }, card, 1.);

    // Constant UVs of an STMap pair send the whole frame to one point of the card.
    ASSERT_TRUE(setKnobValue(card, kCardProject25DParamRedistortMode, std::string(kCardProject25DMapModeSTMap)));
    ASSERT_TRUE(setKnobValue(card, kCardProject25DParamUndistortMode, std::string(kCardProject25DMapModeSTMap)));
    ASSERT_TRUE(setKnobValues(redistort, kConstantParamColor, { 0.4, 0.6, 0., 0. }));
    ASSERT_TRUE(setKnobValues(undistort, kConstantParamColor, { 0.3, 0.55, 0., 0. }));
    expectGpuParity("STMap pair", { source, camera, redistort, undistort, card }, card, 1.);
}

// A single map's other side is its inverse, solved on the CPU. The map is a diagonal IDistort ramp,
// so its inverse is not a translation.
TEST_F(CardProject25DGpuLensTest, AOneMapRendersAlikeOnTheGpu)
{
    NodePtr source;
    NodePtr camera;
    NodePtr card;
    makeSetup(&source, &camera, &card);
    ASSERT_TRUE(setKnobValues(card, kCardProject25DParamRotate, { 0., 0., 7. }));
    ASSERT_TRUE(setKnobValues(card, kResamplerParamFilterType, { (double)Resampler::eFilterCubic }));
    NodePtr map = make(PLUGINID_NATRON_RAMP);
    ASSERT_TRUE(bool(map));
    ASSERT_TRUE(setKnobValues(map, kRampParamPoint0, { 0., 0. }));
    ASSERT_TRUE(setKnobValues(map, kRampParamPoint1, { kFrameWidth, kFrameHeight }));
    ASSERT_TRUE(setKnobValues(map, kRampParamColor0, { -2., -1.5, 0., 0. }));
    ASSERT_TRUE(setKnobValues(map, kRampParamColor1, { 3., 2., 0., 0. }));
    ASSERT_TRUE(setKnobValue(card, kCardProject25DParamRedistortMode, std::string(kCardProject25DMapModeIDistort)));
    ASSERT_TRUE(setKnobValue(card, kCardProject25DParamUndistortMode, std::string(kCardProject25DMapModeIDistort)));

    connectNodes(map, card, kCardProject25DInputUndistort, true);
    expectGpuParity("Undistort only", { source, camera, map, card }, card, 1.);

    disconnectNodes(map, card, true);
    connectNodes(map, card, kCardProject25DInputRedistort, true);
    expectGpuParity("Redistort only", { source, camera, map, card }, card, 1.);
}

// The inverse is solved from the map's pixels before the card's region records, so a map rendered
// on the GPU is read back from the frame's store rather than rendered again while the region holds
// its buffers.
TEST_F(CardProject25DGpuLensTest, AOneMapRenderedOnTheGpuRendersAlike)
{
    NodePtr source;
    NodePtr camera;
    NodePtr card;
    makeSetup(&source, &camera, &card);
    ASSERT_TRUE(setKnobValues(card, kCardProject25DParamRotate, { 0., 0., 7. }));
    ASSERT_TRUE(setKnobValues(card, kResamplerParamFilterType, { (double)Resampler::eFilterCubic }));
    NodePtr map = make(PLUGINID_NATRON_RAMP);
    ASSERT_TRUE(bool(map));
    ASSERT_TRUE(setKnobValues(map, kRampParamPoint0, { 0., 0. }));
    ASSERT_TRUE(setKnobValues(map, kRampParamPoint1, { kFrameWidth, kFrameHeight }));
    ASSERT_TRUE(setKnobValues(map, kRampParamColor0, { -2., -1.5, 0., 0. }));
    ASSERT_TRUE(setKnobValues(map, kRampParamColor1, { 3., 2., 0., 0. }));
    ASSERT_TRUE(setKnobValue(card, kCardProject25DParamUndistortMode, std::string(kCardProject25DMapModeIDistort)));
    connectNodes(map, card, kCardProject25DInputUndistort, true);

    const std::vector<NodePtr> graph = { source, camera, map, card };
    const EndToEndResult result = renderEndToEnd(graph, card, RectI(0, 0, (int)kFrameWidth, (int)kFrameHeight), 1.);
    if (result.skipped) {
        return;
    }
    ASSERT_TRUE(result.ok) << result.error;
    EXPECT_EQ(1u, result.gpuTasksPerNode.count(map->getScriptName_mt_safe())) << "the map was not rendered on the GPU";
    EXPECT_EQ(1u, result.gpuTasksPerNode.count(card->getScriptName_mt_safe())) << "the card fell back to the CPU";
    ASSERT_EQ(result.cpu.size(), result.gpu.size());
    const ImageDiff diff = compareImages(result.cpu, result.gpu, ParityTolerance::resampling());
    EXPECT_GT(diff.compared, 0u);
    EXPECT_EQ(0u, diff.mismatches) << "worst " << diff.worstAbsolute << ", first at float " << diff.firstMismatchIndex;

    // A second frame finds the inverse cached and solves nothing before the region.
    expectGpuParity("cached inverse", graph, card, 1.);
}

// A 3DE anamorphic lens on both cameras, with the card turned so the lenses do not cancel.
TEST_F(CardProject25DGpuLensTest, SceneLensesRenderAlikeOnTheGpu)
{
    NodePtr source;
    NodePtr reader;
    NodePtr card;
    makeLensSetup(lensScene("            uniform token model = \"3deanamorphic6\"\n"
                            "            float parameters:tde4_Cx02_Degree_2 = 0.03\n"
                            "            float parameters:tde4_Cy02_Degree_2 = -0.02\n"
                            "            float parameters:tde4_Cx22_Degree_2 = 0.01\n"),
                  &source, &reader, &card);
    ASSERT_TRUE(setKnobValues(card, kCardProject25DParamRotate, { 0., 0., 7. }));
    ASSERT_TRUE(setKnobValue(card, kCardProject25DParamRenderLens, std::string(SceneLensSource::defaultLensId())));
    ASSERT_TRUE(setKnobValue(card, kCardProject25DParamProjectionLens, std::string(SceneLensSource::defaultLensId())));
    expectGpuParity("both lenses", { source, reader, card }, card, 1.);

    ASSERT_TRUE(setKnobValue(card, kCardProject25DParamRenderLens, std::string(SceneLensSource::noneLensId())));
    expectGpuParity("projection lens", { source, reader, card }, card, 1.);
}

TEST_F(CardProject25DGpuLensTest, AMapOnlyLensRendersAlikeOnTheGpu)
{
    NodePtr source;
    NodePtr card;
    NodePtr maps[2];
    makeMapLensSetup(&source, &card, maps);
    if (HasFatalFailure()) {
        return;
    }
    ASSERT_TRUE(setKnobValues(card, kCardProject25DParamRotate, { 0., 0., 7. }));
    ASSERT_TRUE(setKnobValue(card, kCardProject25DParamRenderLens, std::string(SceneLensSource::defaultLensId())));
    ASSERT_TRUE(setKnobValue(card, kCardProject25DParamProjectionLens, std::string(SceneLensSource::defaultLensId())));
    expectGpuParity("both lenses", { source, card }, card, 1.);

    ASSERT_TRUE(setKnobValue(card, kCardProject25DParamRenderLens, std::string(SceneLensSource::noneLensId())));
    expectGpuParity("projection lens", { source, card }, card, 1.);
}

namespace {
// The pen catches a handle within a few hundredths of a canonical unit; nothing is drawn.
class CardGizmoViewport
    : public OverlaySupport {
public:
    virtual void swapOpenGLBuffers() OVERRIDE FINAL { }

    virtual void redraw() OVERRIDE FINAL { }

    virtual void getViewportSize(double& width, double& height) const OVERRIDE FINAL
    {
        width = 1000.;
        height = 1000.;
    }

    virtual void getPixelScale(double& xScale, double& yScale) const OVERRIDE FINAL
    {
        xScale = 0.02;
        yScale = 0.02;
    }

#ifdef OFX_EXTENSIONS_NATRON
    virtual double getScreenPixelRatio() const OVERRIDE FINAL { return 1.; }
#endif

    virtual void getBackgroundColour(double& r, double& g, double& b) const OVERRIDE FINAL
    {
        r = g = b = 0.;
    }

    virtual void saveOpenGLContext() OVERRIDE FINAL { }

    virtual void restoreOpenGLContext() OVERRIDE FINAL { }

    virtual RectD getViewportRect() const OVERRIDE FINAL { return RectD(0., 0., 1000., 1000.); }

    virtual void getCursorPosition(double& x, double& y) const OVERRIDE FINAL
    {
        x = y = 0.;
    }

    virtual void toWidgetCoordinates(double* /*x*/, double* /*y*/) const OVERRIDE FINAL { }

    virtual void toCanonicalCoordinates(double* /*x*/, double* /*y*/) const OVERRIDE FINAL { }

    virtual void drawOverlayDrawList(const OverlayDrawList& /*list*/, const OverlayDrawState& /*state*/) OVERRIDE FINAL { }

    virtual int getWidgetFontHeight() const OVERRIDE FINAL { return 10; }

    virtual int getStringWidthForCurrentFont(const std::string& string) const OVERRIDE FINAL { return (int)string.size() * 6; }
};

// Handle ids of CardProject25D's gizmo: X, Y and Z axis tips, then the four corners.
const int kGizmoAxisX = 0;
const int kGizmoAxisY = 1;
const int kGizmoCorner0 = 3;
} // namespace

class CardProject25DGizmoTest
    : public CardProject25DTest {
protected:
    // The gizmo's camera is evaluated on a worker, so the first list waits for it.
    static const OverlayDrawList& readyList(const EffectInstancePtr& effect)
    {
        effect->buildOverlay_public(1., RenderScale::identity, ViewIdx(0));
        EXPECT_TRUE(SceneWorker::waitAllIdle(30000));

        return effect->buildOverlay_public(1., RenderScale::identity, ViewIdx(0));
    }

    static Point handle(const EffectInstancePtr& effect,
                        int id)
    {
        readyList(effect);
        Point p;
        p.x = p.y = std::numeric_limits<double>::quiet_NaN();
        EXPECT_TRUE(effect->getOverlayDrawList().getHandlePosition(id, &p.x, &p.y)) << id;

        return p;
    }

    // Presses at from, moves through to and releases there.
    static void drag(const EffectInstancePtr& effect,
                     const Point& from,
                     const std::vector<Point>& to)
    {
        readyList(effect);
        ASSERT_TRUE(effect->onOverlayPenDown_public(1., RenderScale::identity, ViewIdx(0), QPointF(from.x, from.y), QPointF(from.x, from.y), 1., 0., ePenTypeLMB));
        for (const Point& p : to) {
            EXPECT_TRUE(effect->onOverlayPenMotion_public(1., RenderScale::identity, ViewIdx(0), QPointF(p.x, p.y), QPointF(p.x, p.y), 1., 0.));
        }
        const Point& last = to.back();
        EXPECT_TRUE(effect->onOverlayPenUp_public(1., RenderScale::identity, ViewIdx(0), QPointF(last.x, last.y), QPointF(last.x, last.y), 1., 0.));
    }
};

TEST_F(CardProject25DGizmoTest, TheOutlineFollowsTheProjectedCard)
{
    NodePtr source;
    NodePtr camera;
    NodePtr card;
    makeSetup(&source, &camera, &card);
    const EffectInstancePtr effect = card->getEffectInstance();
    ASSERT_TRUE(effect->hasOverlayDrawList());
    CardGizmoViewport viewport;
    effect->setCurrentViewportForOverlays_public(&viewport);
    const OverlayDrawList& list = readyList(effect);

    // Placed in front of the camera, the card fills the frame.
    const double corners[4][2] = { { 0., 0. }, { kFrameWidth, 0. }, { kFrameWidth, kFrameHeight }, { 0., kFrameHeight } };
    int outlines = 0;
    for (const OverlayDrawList::Primitive& p : list.primitives()) {
        if ((p.type != OverlayDrawList::ePrimitiveTypePolyline) || !p.deformable) {
            continue;
        }
        ++outlines;
        ASSERT_EQ(4u, p.count);
        for (int k = 0; k < 4; ++k) {
            EXPECT_NEAR(corners[k][0], list.points()[p.first + k].x, 1e-6) << k;
            EXPECT_NEAR(corners[k][1], list.points()[p.first + k].y, 1e-6) << k;
        }
    }
    EXPECT_EQ(1, outlines);
    for (int k = 0; k < 4; ++k) {
        double x = 0.;
        double y = 0.;
        ASSERT_TRUE(list.getHandlePosition(kGizmoCorner0 + k, &x, &y));
        EXPECT_NEAR(corners[k][0], x, 1e-6) << k;
        EXPECT_NEAR(corners[k][1], y, 1e-6) << k;
    }
    effect->setCurrentViewportForOverlays_public(NULL);
}

TEST_F(CardProject25DGizmoTest, DragsTranslateRotateAndScale)
{
    NodePtr source;
    NodePtr camera;
    NodePtr card;
    makeSetup(&source, &camera, &card);
    const EffectInstancePtr effect = card->getEffectInstance();
    KnobDoublePtr translate = std::dynamic_pointer_cast<KnobDouble>(card->getKnobByName(kCardProject25DParamTranslate));
    KnobDoublePtr rotate = std::dynamic_pointer_cast<KnobDouble>(card->getKnobByName(kCardProject25DParamRotate));
    KnobDoublePtr uniformScale = std::dynamic_pointer_cast<KnobDouble>(card->getKnobByName(kCardProject25DParamUniformScale));
    ASSERT_TRUE(translate && rotate && uniformScale);
    CardGizmoViewport viewport;
    effect->setCurrentViewportForOverlays_public(&viewport);
    const double startTranslate[3] = { translate->getValueAtTime(1., 0), translate->getValueAtTime(1., 1), translate->getValueAtTime(1., 2) };

    // The X axis lies in the image plane, so its tip moves exactly as far as the pen.
    const Point x0 = handle(effect, kGizmoAxisX);
    Point x1 = x0;
    x1.x += 5.;
    drag(effect, x0, { x1 });
    EXPECT_GT(translate->getValueAtTime(1., 0), startTranslate[0]);
    EXPECT_DOUBLE_EQ(startTranslate[1], translate->getValueAtTime(1., 1));
    EXPECT_DOUBLE_EQ(startTranslate[2], translate->getValueAtTime(1., 2));
    const Point moved = handle(effect, kGizmoAxisX);
    EXPECT_NEAR(x1.x, moved.x, 1e-6);
    EXPECT_NEAR(x1.y, moved.y, 1e-6);

    // Ctrl turns the Y tip a quarter turn counter-clockwise about the card's centre.
    const Point y0 = handle(effect, kGizmoAxisY);
    // The Y tip is straight above the centre, the X tip level with it.
    const double cx = y0.x;
    const double cy = moved.y;
    const double r = y0.y - cy;
    ASSERT_GT(r, 0.);
    effect->onOverlayPenDownModifiers(KeyboardModifiers(eKeyboardModifierControl));
    Point half;
    half.x = cx - r * std::sqrt(0.5);
    half.y = cy + r * std::sqrt(0.5);
    Point quarter;
    quarter.x = cx - r;
    quarter.y = cy;
    drag(effect, y0, { half, quarter });
    effect->onOverlayPenDownModifiers(KeyboardModifiers(eKeyboardModifierNone));
    EXPECT_NEAR(90., rotate->getValueAtTime(1., 1), 1e-6);
    EXPECT_DOUBLE_EQ(0., rotate->getValueAtTime(1., 0));
    EXPECT_DOUBLE_EQ(0., rotate->getValueAtTime(1., 2));
    rotate->setValue(0., ViewSpec::all(), 1);

    // A corner dragged twice as far from the centre doubles Uniform Scale.
    const double startScale = uniformScale->getValueAtTime(1., 0);
    const Point c0 = handle(effect, kGizmoCorner0);
    Point c1;
    c1.x = cx + 2. * (c0.x - cx);
    c1.y = cy + 2. * (c0.y - cy);
    drag(effect, c0, { c1 });
    EXPECT_NEAR(2. * startScale, uniformScale->getValueAtTime(1., 0), 1e-9);

    effect->setCurrentViewportForOverlays_public(NULL);
}

TEST_F(CardProject25DGizmoTest, ALostReleaseEndsTheDragGesture)
{
    NodePtr source;
    NodePtr camera;
    NodePtr card;
    makeSetup(&source, &camera, &card);
    const EffectInstancePtr effect = card->getEffectInstance();
    CardGizmoViewport viewport;
    effect->setCurrentViewportForOverlays_public(&viewport);

    const Point x0 = handle(effect, kGizmoAxisX);
    ASSERT_TRUE(effect->onOverlayPenDown_public(1., RenderScale::identity, ViewIdx(0), QPointF(x0.x, x0.y), QPointF(x0.x, x0.y), 1., 0., ePenTypeLMB));
    EXPECT_NE(0u, effect->getUndoGestureKey());

    // The viewer ends the step on every release, whichever overlay the release reached.
    EffectInstance::closeOverlayEditStep();
    EXPECT_EQ(0u, effect->getUndoGestureKey());

    effect->setCurrentViewportForOverlays_public(NULL);
}
