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

#include <array>
#include <cmath>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include <QString>

#include "BaseTest.h"

#include "Engine/AppInstance.h"
#include "Engine/EffectInstance.h"
#include "Engine/Format.h"
#include "Engine/Geo/FrustumCullTest.h"
#include "Engine/Geo/GeoPacked.h"
#include "Engine/Geo/GeoTopology.h"
#include "Engine/GeoDetail.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Geometry/GeoFrustumCull.h"
#include "Engine/Nodes/Geometry/GeoPrimitive.h"
#include "Engine/Nodes/Scene/SceneNodeKnobs.h"
#include "Engine/Nodes/Scene/USDCamera.h"
#include "Engine/Nodes/Scene/USDXformPrim.h"
#include "Engine/Project.h"
#include "Engine/ViewIdx.h"

NATRON_NAMESPACE_USING

namespace {

// The aperture has the format's 4:3 shape, so the frame is the aperture whatever the fit.
const double kFocalLength = 20.;
const double kHorizontalAperture = 41.;
const double kVerticalAperture = 30.75;
const double kCameraHeight = 5.;

// The camera at (0, height, cameraZ) looking down -Z, projected by hand.
bool
expectedVisible(const std::array<double, 3>& p,
                double cameraZ)
{
    const double x = p[0];
    const double y = p[1] - kCameraHeight;
    const double z = p[2] - cameraZ;
    if (!(z < 0.)) {
        return false;
    }

    return std::fabs(x / -z) <= kHorizontalAperture / (2. * kFocalLength)
        && std::fabs(y / -z) <= kVerticalAperture / (2. * kFocalLength);
}

class GeoFrustumCullTest
    : public BaseTest {
protected:
    virtual void SetUp() OVERRIDE
    {
        BaseTest::SetUp();
        getApp()->getProject()->reset(false, true);
        getApp()->getProject()->setAutoSetProjectFormatEnabled(true);
        getApp()->getProject()->setOrAddProjectFormat(Format(0, 0, 640, 480, "frustumCull640x480", 1.));
    }

    virtual void TearDown() OVERRIDE
    {
        destroyNodes();
        getApp()->getProject()->reset(false, true);
        BaseTest::TearDown();
    }

    // A blocking destroy: a queued one would leave the nodes active with no event loop to run it.
    void destroyNodes()
    {
        for (std::vector<NodePtr>::reverse_iterator it = _nodes.rbegin(); it != _nodes.rend(); ++it) {
            (*it)->destroyNode(true, false);
        }
        _nodes.clear();
    }

    NodePtr make(const char* pluginID)
    {
        NodePtr node = createNode(QString::fromUtf8(pluginID));
        if (node) {
            _nodes.push_back(node);
        }

        return node;
    }

    template <typename K>
    std::shared_ptr<K> knob(const NodePtr& node,
                            const char* name)
    {
        return std::dynamic_pointer_cast<K>(node->getKnobByName(name));
    }

    // A 100 by 100 point grid, 40 units square on the XZ plane, culled by a camera above it.
    void makeSetup(bool withCamera)
    {
        _grid = make(PLUGINID_NATRON_GEOPRIMITIVE);
        ASSERT_TRUE(bool(_grid));
        KnobChoicePtr type = knob<KnobChoice>(_grid, kGeoPrimitiveParamType);
        KnobDoublePtr size = knob<KnobDouble>(_grid, kGeoPrimitiveParamGridSize);
        KnobIntPtr rows = knob<KnobInt>(_grid, kGeoPrimitiveParamGridRows);
        KnobIntPtr columns = knob<KnobInt>(_grid, kGeoPrimitiveParamGridColumns);
        ASSERT_TRUE(type && size && rows && columns);
        type->setValue((int)eGeoShapeGrid);
        size->setValue(40., ViewSpec::all(), 0);
        size->setValue(40., ViewSpec::all(), 1);
        rows->setValue(99);
        columns->setValue(99);

        _cull = make(PLUGINID_NATRON_GEOFRUSTUMCULL);
        ASSERT_TRUE(bool(_cull));
        connectNodes(_grid, _cull, 0, true);
        KnobDoublePtr backOffset = knob<KnobDouble>(_cull, kGeoFrustumCullParamBackOffset);
        ASSERT_TRUE(bool(backOffset));
        backOffset->setValue(0.);

        if (withCamera) {
            _camera = make(PLUGINID_NATRON_USDCAMERA);
            ASSERT_TRUE(bool(_camera));
            KnobDoublePtr translate = knob<KnobDouble>(_camera, kSceneParamTranslate);
            KnobDoublePtr focal = knob<KnobDouble>(_camera, kUSDCameraParamFocalLength);
            KnobDoublePtr horizontal = knob<KnobDouble>(_camera, kUSDCameraParamHorizontalAperture);
            KnobDoublePtr vertical = knob<KnobDouble>(_camera, kUSDCameraParamVerticalAperture);
            ASSERT_TRUE(translate && focal && horizontal && vertical);
            translate->setValue(kCameraHeight, ViewSpec::all(), 1);
            focal->setValue(kFocalLength);
            horizontal->setValue(kHorizontalAperture);
            vertical->setValue(kVerticalAperture);
            connectNodes(_camera, _cull, 1, true);
        }
    }

    GeoDetailConstPtr cook(const NodePtr& node,
                           double frame,
                           EffectInstance::RenderRoIRetCode* code = nullptr,
                           std::string* error = nullptr)
    {
        GeoDetailConstPtr detail;
        std::string message;
        const EffectInstance::RenderRoIRetCode result = node->getEffectInstance()->evaluateGeometry(EffectInstance::EvaluateGeometryArgs(frame, ViewIdx(0), false), &detail, &message);
        if (code) {
            *code = result;
        } else {
            EXPECT_EQ(EffectInstance::eRenderRoIRetCodeOk, result) << node->getScriptName_mt_safe() << " at " << frame << ": " << message;
        }
        if (error) {
            *error = message;
        }

        return detail;
    }

    // Every surviving point is one the hand projection keeps, and as many survive as it keeps.
    void expectMatchesProjection(double frame,
                                 double cameraZ)
    {
        const GeoDetailConstPtr input = cook(_grid, frame);
        const GeoDetailConstPtr output = cook(_cull, frame);
        ASSERT_TRUE(input && output);
        ASSERT_EQ(10000, input->pointCount());
        GeoIndex visible = 0;
        input->pointMap().forEachLive([&](GeoIndex /*index*/, GeoOffset point) {
            visible += expectedVisible(input->pointPosition(point), cameraZ) ? 1 : 0;
        });
        EXPECT_GT(visible, 0);
        EXPECT_LT(visible, 10000);
        EXPECT_EQ(visible, output->pointCount()) << "at frame " << frame;
        output->pointMap().forEachLive([&](GeoIndex /*index*/, GeoOffset point) {
            const std::array<double, 3> p = output->pointPosition(point);
            EXPECT_TRUE(expectedVisible(p, cameraZ)) << p[0] << ", " << p[1] << ", " << p[2] << " at frame " << frame;
        });
    }

    std::vector<NodePtr> _nodes;
    NodePtr _grid;
    NodePtr _camera;
    NodePtr _cull;
};

typedef std::array<double, 16> Matrix;

Matrix
identityMatrix()
{
    return { 1., 0., 0., 0., 0., 1., 0., 0., 0., 0., 1., 0., 0., 0., 0., 1. };
}

// Row-vector layout, a camera at the origin seeing from -1 to 1 in x and y at depth 1.
Matrix
unitPerspective()
{
    Matrix m {};
    m[0] = 0.5;
    m[5] = 0.5;
    m[8] = -0.5;
    m[9] = -0.5;
    m[10] = 1.;
    m[11] = -1.;

    return m;
}

} // anon namespace

TEST_F(GeoFrustumCullTest, GridMatchesAnIndependentProjection)
{
    makeSetup(true);
    expectMatchesProjection(1., 0.);
}

TEST_F(GeoFrustumCullTest, AnotherFrameChangesTheResult)
{
    makeSetup(true);
    KnobDoublePtr translate = knob<KnobDouble>(_camera, kSceneParamTranslate);
    ASSERT_TRUE(bool(translate));
    translate->setValueAtTimeFromPlugin(1., 0., ViewSpec::all(), 2);
    translate->setValueAtTimeFromPlugin(10., 12., ViewSpec::all(), 2);

    const GeoDetailConstPtr first = cook(_cull, 1.);
    const GeoDetailConstPtr later = cook(_cull, 10.);
    ASSERT_TRUE(first && later);
    EXPECT_NE(first->pointCount(), later->pointCount());
    expectMatchesProjection(1., 0.);
    expectMatchesProjection(10., 12.);
}

TEST_F(GeoFrustumCullTest, MissingCameraInputIsAnError)
{
    makeSetup(false);
    EffectInstance::RenderRoIRetCode code = EffectInstance::eRenderRoIRetCodeOk;
    std::string error;
    cook(_cull, 1., &code, &error);
    EXPECT_NE(EffectInstance::eRenderRoIRetCodeOk, code);
    EXPECT_FALSE(error.empty());
}

TEST_F(GeoFrustumCullTest, SceneWithoutACameraIsAnError)
{
    makeSetup(false);
    NodePtr xform = make(PLUGINID_NATRON_USDXFORMPRIM);
    ASSERT_TRUE(bool(xform));
    connectNodes(xform, _cull, 1, true);
    EffectInstance::RenderRoIRetCode code = EffectInstance::eRenderRoIRetCodeOk;
    std::string error;
    cook(_cull, 1., &code, &error);
    EXPECT_NE(EffectInstance::eRenderRoIRetCodeOk, code);
    EXPECT_FALSE(error.empty());
}

TEST(GeoFrustumCullPrimitives, HidesOutsidePackedPrimitivesAndKeepsTheCount)
{
    GeoDetailBuilder contentBuilder;
    contentBuilder.setPointPosition(contentBuilder.appendPoints(1), 0., 0., 0.);
    const GeoDetailConstPtr content = std::make_shared<const GeoDetail>(contentBuilder.finish());

    const std::vector<std::array<double, 3>> anchors = {
        { 0., 0., -5. },
        { 10., 0., -5. },
        { 0., 0., 5. },
        { -0.5, 0.5, -2. },
        { 0., -3., -2. },
    };
    const std::vector<bool> outside = { false, true, true, false, true };
    GeoDetailBuilder builder;
    const GeoOffset first = builder.appendPoints(GeoIndex(anchors.size() + 3));
    std::vector<GeoOffset> packed;
    for (std::size_t i = 0; i < anchors.size(); ++i) {
        builder.setPointPosition(first + GeoOffset(i), anchors[i][0], anchors[i][1], anchors[i][2]);
        packed.push_back(geoAppendPackedGeometry(builder, first + GeoOffset(i), content));
    }
    // A triangle far outside the view, which cannot be hidden.
    const GeoOffset corners[] = { first + GeoOffset(anchors.size()), first + GeoOffset(anchors.size() + 1), first + GeoOffset(anchors.size() + 2) };
    builder.setPointPosition(corners[0], 100., 0., 0.);
    builder.setPointPosition(corners[1], 101., 0., 0.);
    builder.setPointPosition(corners[2], 100., 1., 0.);
    const GeoOffset triangle = builder.appendPrimitive(eGeoPrimitivePolygon, corners);
    GeoAttribute& lod = builder.addAttribute(eGeoAttribClassPrimitive,
                                             GeoAttributeDesc { kGeoViewportLodAttr, eGeoStorageString, 1, eGeoTypeInfoNone, false });
    lod.setString(std::size_t(packed[0]), "box");

    const std::optional<FrustumCullTest> test = FrustumCullTest::create(identityMatrix(), unitPerspective(), FrustumCullParams());
    ASSERT_TRUE(test.has_value());
    GeoFrustumCullParams params;
    params.method = eGeoFrustumCullMethodPrimitives;
    std::string info;
    std::string error;
    ASSERT_TRUE(GeoFrustumCull::cull(builder, params, *test, &info, &error)) << error;
    EXPECT_FALSE(info.empty());

    const GeoDetail result = builder.finish();
    EXPECT_EQ(GeoIndex(anchors.size() + 1), result.primitiveCount());
    EXPECT_EQ(GeoIndex(anchors.size() + 3), result.pointCount());
    const GeoAttribute* values = result.findAttribute(eGeoAttribClassPrimitive, kGeoViewportLodAttr);
    ASSERT_TRUE(values != nullptr);
    EXPECT_EQ("box", std::string(values->getString(std::size_t(packed[0]))));
    for (std::size_t i = 1; i < anchors.size(); ++i) {
        EXPECT_EQ(outside[i] ? std::string("hidden") : std::string(), std::string(values->getString(std::size_t(packed[i])))) << "primitive " << i;
    }
    EXPECT_EQ(std::string(), std::string(values->getString(std::size_t(triangle))));
}

TEST(GeoFrustumCullPrimitives, GroupLimitsWhatIsHidden)
{
    GeoDetailBuilder contentBuilder;
    contentBuilder.setPointPosition(contentBuilder.appendPoints(1), 0., 0., 0.);
    const GeoDetailConstPtr content = std::make_shared<const GeoDetail>(contentBuilder.finish());

    GeoDetailBuilder builder;
    const GeoOffset first = builder.appendPoints(2);
    builder.setPointPosition(first, 10., 0., -5.);
    builder.setPointPosition(first + 1, -10., 0., -5.);
    const GeoOffset a = geoAppendPackedGeometry(builder, first, content);
    const GeoOffset b = geoAppendPackedGeometry(builder, first + 1, content);

    const std::optional<FrustumCullTest> test = FrustumCullTest::create(identityMatrix(), unitPerspective(), FrustumCullParams());
    ASSERT_TRUE(test.has_value());
    GeoFrustumCullParams params;
    params.method = eGeoFrustumCullMethodPrimitives;
    params.group = "0";
    params.groupType = eGeoSelectionClassPrimitives;
    std::string error;
    ASSERT_TRUE(GeoFrustumCull::cull(builder, params, *test, nullptr, &error)) << error;

    const GeoDetail result = builder.finish();
    const GeoAttribute* values = result.findAttribute(eGeoAttribClassPrimitive, kGeoViewportLodAttr);
    ASSERT_TRUE(values != nullptr);
    EXPECT_EQ("hidden", std::string(values->getString(std::size_t(a))));
    EXPECT_EQ(std::string(), std::string(values->getString(std::size_t(b))));
}
