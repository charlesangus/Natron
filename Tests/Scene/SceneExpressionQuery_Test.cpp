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

#include <chrono>
#include <cmath>
#include <filesystem>
#include <string>
#include <thread>
#include <vector>

#include <gtest/gtest.h>

#include <QCoreApplication>
#include <QElapsedTimer>
#include <QFile>
#include <QString>
#include <QTemporaryDir>
#include <QThread>

#include "BaseTest.h"

#include "Engine/AbortableRenderInfo.h"
#include "Engine/AppInstance.h"
#include "Engine/EffectInstance.h"
#include "Engine/KnobFile.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Scene/SceneExpressionQuery.h"
#include "Engine/Nodes/Scene/SceneQueryPool.h"
#include "Engine/Nodes/Scene/USDRead.h"
#include "Engine/Project.h"

NATRON_NAMESPACE_USING

namespace {

using SceneExpressionQuery::Outcome;
using SceneExpressionQuery::Request;

void
writeFile(const std::string& path,
          const std::string& content)
{
    {
        QFile f(QString::fromStdString(path));

        ASSERT_TRUE(f.open(QIODevice::WriteOnly | QIODevice::Truncate));
        f.write(content.c_str(), (qint64)content.size());
    }
    // USD reloads a layer only when its file's modification time moved.
    static int writes = 0;
    ++writes;
    std::error_code ec;
    std::filesystem::last_write_time(path, std::filesystem::file_time_type::clock::now() + std::chrono::seconds(writes), ec);
    ASSERT_FALSE(ec) << ec.message();
}

const char* const kScene = "#usda 1.0\n"
                           "(\n"
                           "    timeCodesPerSecond = 24\n"
                           "    upAxis = \"Y\"\n"
                           "    metersPerUnit = 0.01\n"
                           "    defaultPrim = \"World\"\n"
                           ")\n"
                           "def Xform \"World\" (\n"
                           "    kind = \"assembly\"\n"
                           "    customData = { string note = \"hello\" }\n"
                           ")\n"
                           "{\n"
                           "    def Xform \"Grp\"\n"
                           "    {\n"
                           "        double3 xformOp:translate.timeSamples = { 1: (0, 0, 0), 11: (10, 0, 0) }\n"
                           "        uniform token[] xformOpOrder = [\"xformOp:translate\"]\n"
                           "        color3f primvars:tint = (1, 0, 0) ( interpolation = \"constant\" )\n"
                           "        def Xform \"Child\"\n"
                           "        {\n"
                           "            double3 xformOp:translate = (0, 1, 0)\n"
                           "            uniform token[] xformOpOrder = [\"xformOp:translate\"]\n"
                           "        }\n"
                           "    }\n"
                           "    def Xform \"Spun\"\n"
                           "    {\n"
                           "        float3 xformOp:rotateXYZ = (30, 40, 50)\n"
                           "        uniform token[] xformOpOrder = [\"xformOp:rotateXYZ\"]\n"
                           "    }\n"
                           "    def Xform \"Turned\"\n"
                           "    {\n"
                           "        float xformOp:rotateY = 30\n"
                           "        uniform token[] xformOpOrder = [\"xformOp:rotateY\"]\n"
                           "    }\n"
                           "    def Xform \"Stretched\"\n"
                           "    {\n"
                           "        float3 xformOp:scale = (2, 3, 4)\n"
                           "        uniform token[] xformOpOrder = [\"xformOp:scale\"]\n"
                           "    }\n"
                           "    def Xform \"Moved\"\n"
                           "    {\n"
                           "        double3 xformOp:translate = (5, 0, 0)\n"
                           "        uniform token[] xformOpOrder = [\"xformOp:translate\"]\n"
                           "        def Sphere \"Ball\" (\n"
                           "            prepend apiSchemas = [\"MaterialBindingAPI\"]\n"
                           "        )\n"
                           "        {\n"
                           "            double radius = 2\n"
                           "            float3[] extent = [(-2, -2, -2), (2, 2, 2)]\n"
                           "            rel material:binding = </Looks/Red>\n"
                           "        }\n"
                           "    }\n"
                           "    def Xform \"Hidden\"\n"
                           "    {\n"
                           "        token visibility = \"invisible\"\n"
                           "        def Sphere \"Inside\"\n"
                           "        {\n"
                           "        }\n"
                           "    }\n"
                           "    def Sphere \"Plain\"\n"
                           "    {\n"
                           "        double animated.timeSamples = { 1: 1, 5: 2 }\n"
                           "        float[] primvars:weights = [10, 20] ( interpolation = \"vertex\" )\n"
                           "        int[] primvars:weights:indices = [1, 0, 1]\n"
                           "        point3f[] cloud = [(1, 2, 3), (4, 5, 6)]\n"
                           "        matrix4d placement = ( (1, 0, 0, 0), (0, 1, 0, 0), (0, 0, 1, 0), (7, 8, 9, 1) )\n"
                           "        rel friends = [</World/Grp>, </World/Moved>]\n"
                           "    }\n"
                           "    def Camera \"Cam\"\n"
                           "    {\n"
                           "        float focalLength = 50\n"
                           "        float horizontalAperture = 36\n"
                           "        float verticalAperture = 24\n"
                           "    }\n"
                           "    def Xform \"Set\" (\n"
                           "        prepend payload = @./set.usda@\n"
                           "    )\n"
                           "    {\n"
                           "    }\n"
                           "}\n"
                           "def Scope \"Looks\"\n"
                           "{\n"
                           "    def Material \"Red\"\n"
                           "    {\n"
                           "    }\n"
                           "}\n";

const char* const kPayload = "#usda 1.0\n"
                             "(\n"
                             "    defaultPrim = \"Set\"\n"
                             ")\n"
                             "def Xform \"Set\"\n"
                             "{\n"
                             "    def Sphere \"Tree\"\n"
                             "    {\n"
                             "        double radius = 3\n"
                             "        float3[] extent = [(-3, -3, -3), (3, 3, 3)]\n"
                             "    }\n"
                             "}\n";

std::vector<double>
doublesOf(const SceneExpressionValue& value)
{
    std::vector<double> values;
    for (const SceneExpressionValue& item : value.items) {
        values.push_back(item.type == SceneExpressionValue::eTypeInt ? (double)item.intValue : item.doubleValue);
    }

    return values;
}

std::vector<std::string>
stringsOf(const SceneExpressionValue& value)
{
    std::vector<std::string> values;
    for (const SceneExpressionValue& item : value.items) {
        values.push_back(item.stringValue);
    }

    return values;
}

void
expectNear(const std::vector<double>& expected,
           const std::vector<double>& actual,
           double tolerance = 1e-6)
{
    ASSERT_EQ(expected.size(), actual.size());
    for (std::size_t i = 0; i < expected.size(); ++i) {
        EXPECT_NEAR(expected[i], actual[i], tolerance) << "at " << i;
    }
}
} // anonymous namespace

class SceneExpressionQueryTest
    : public BaseTest {
protected:
    virtual void SetUp() OVERRIDE
    {
        BaseTest::SetUp();
        SceneExpressionQuery::releaseAll();
        KnobDouble* metersPerUnit = dynamic_cast<KnobDouble*>(getApp()->getProject()->getKnobByName("metersPerUnit").get());
        ASSERT_TRUE(metersPerUnit != NULL);
        metersPerUnit->setValue(0.01);
        _frameRate = dynamic_cast<KnobDouble*>(getApp()->getProject()->getKnobByName("frameRate").get());
        ASSERT_TRUE(_frameRate != NULL);
        _originalFrameRate = _frameRate->getValue();
        _frameRate->setValue(24.);

        ASSERT_TRUE(_dir.isValid());
        _scenePath = _dir.filePath(QString::fromUtf8("scene.usda")).toStdString();
        writeFile(_dir.filePath(QString::fromUtf8("set.usda")).toStdString(), kPayload);
        writeFile(_scenePath, kScene);
        _reader = createReader(_scenePath);
        ASSERT_TRUE(_reader != nullptr);
    }

    virtual void TearDown() OVERRIDE
    {
        if (_frameRate) {
            _frameRate->setValue(_originalFrameRate);
        }
        _reader.reset();
        SceneExpressionQuery::releaseAll();
        SceneQueryPool::instance().releaseIdle();
        BaseTest::TearDown();
    }

    NodePtr createReader(const std::string& path)
    {
        NodePtr reader = createNode(QString::fromUtf8(PLUGINID_NATRON_USDREAD));

        if (!reader) {
            return reader;
        }
        KnobFile* file = dynamic_cast<KnobFile*>(reader->getKnobByName(kUSDReadParamFile).get());
        if (!file) {
            return NodePtr();
        }
        file->setValue(path);

        return reader;
    }

    Request request(const std::string& path,
                    SceneExpressionQuery::KindEnum kind,
                    double frame = 1.) const
    {
        Request r;
        r.node = _reader;
        r.path = path;
        r.kind = kind;
        r.frame = frame;

        return r;
    }

    // The value of a query expected to succeed.
    static SceneExpressionValue valueOf(const Request& r)
    {
        const Outcome outcome = SceneExpressionQuery::run(r);

        EXPECT_EQ(SceneExpressionQuery::eErrorNone, outcome.error) << outcome.message;

        return outcome.value;
    }

    QTemporaryDir _dir;
    std::string _scenePath;
    NodePtr _reader;
    KnobDouble* _frameRate = NULL;
    double _originalFrameRate = 24.;
};

TEST_F(SceneExpressionQueryTest, WorldTransformFollowsAnimationAtEachFrame)
{
    const std::vector<double> atFirst = doublesOf(valueOf(request("/World/Grp/Child", SceneExpressionQuery::eKindWorldTransform, 1.)));
    const std::vector<double> atLast = doublesOf(valueOf(request("/World/Grp/Child", SceneExpressionQuery::eKindWorldTransform, 11.)));

    ASSERT_EQ((std::size_t)16, atFirst.size());
    ASSERT_EQ((std::size_t)16, atLast.size());
    // Row-major with the translation in the last row.
    expectNear({ 0., 1., 0. }, { atFirst[12], atFirst[13], atFirst[14] });
    expectNear({ 10., 1., 0. }, { atLast[12], atLast[13], atLast[14] });
    expectNear({ 10., 1., 0. }, doublesOf(valueOf(request("/World/Grp/Child", SceneExpressionQuery::eKindTranslate, 11.))));

    Request local = request("/World/Grp/Child", SceneExpressionQuery::eKindTranslate, 11.);
    local.space = "local";
    expectNear({ 0., 1., 0. }, doublesOf(valueOf(local)));
}

TEST_F(SceneExpressionQueryTest, RelativeAndInvertedTransforms)
{
    Request relative = request("/World/Grp/Child", SceneExpressionQuery::eKindTranslate, 11.);
    relative.space = "relative";
    relative.relativeTo = "/World/Grp";
    expectNear({ 0., 1., 0. }, doublesOf(valueOf(relative)));

    Request matrix = request("/World/Grp/Child", SceneExpressionQuery::eKindRelativeTransform, 11.);
    matrix.relativeTo = "/World/Moved";
    const std::vector<double> m = doublesOf(valueOf(matrix));
    ASSERT_EQ((std::size_t)16, m.size());
    expectNear({ 5., 1., 0. }, { m[12], m[13], m[14] });

    Request inverted = request("/World/Grp/Child", SceneExpressionQuery::eKindTranslate, 11.);
    inverted.invert = true;
    expectNear({ -10., -1., 0. }, doublesOf(valueOf(inverted)));

    Request missingOther = request("/World/Grp/Child", SceneExpressionQuery::eKindTranslate, 11.);
    missingOther.space = "relative";
    missingOther.relativeTo = "/World/Nothing";
    EXPECT_EQ(SceneExpressionQuery::defaultValue(SceneExpressionQuery::eKindTranslate), valueOf(missingOther));

    Request noOther = request("/World/Grp/Child", SceneExpressionQuery::eKindTranslate, 11.);
    noOther.space = "relative";
    EXPECT_EQ(SceneExpressionQuery::eErrorValue, SceneExpressionQuery::run(noOther).error);

    Request badSpace = request("/World/Grp/Child", SceneExpressionQuery::eKindTranslate, 11.);
    badSpace.space = "camera";
    EXPECT_EQ(SceneExpressionQuery::eErrorValue, SceneExpressionQuery::run(badSpace).error);
}

TEST_F(SceneExpressionQueryTest, RotateAndScaleDecompose)
{
    expectNear({ 30., 40., 50. }, doublesOf(valueOf(request("/World/Spun", SceneExpressionQuery::eKindRotate))), 1e-4);

    const char* const orders[] = { "XYZ", "XZY", "YXZ", "YZX", "ZXY", "ZYX" };
    for (const char* order : orders) {
        Request turned = request("/World/Turned", SceneExpressionQuery::eKindRotate);
        turned.order = order;
        expectNear({ 0., 30., 0. }, doublesOf(valueOf(turned)), 1e-4);
    }

    Request badOrder = request("/World/Turned", SceneExpressionQuery::eKindRotate);
    badOrder.order = "XXZ";
    EXPECT_EQ(SceneExpressionQuery::eErrorValue, SceneExpressionQuery::run(badOrder).error);

    expectNear({ 2., 3., 4. }, doublesOf(valueOf(request("/World/Stretched", SceneExpressionQuery::eKindScale))), 1e-6);
}

TEST_F(SceneExpressionQueryTest, ExistenceAndPrimProperties)
{
    EXPECT_TRUE(valueOf(request("/World/Grp/Child", SceneExpressionQuery::eKindExists)).boolValue);
    EXPECT_FALSE(valueOf(request("/World/Grp/Missing/Deeper", SceneExpressionQuery::eKindExists)).boolValue);
    EXPECT_FALSE(valueOf(request("not a path", SceneExpressionQuery::eKindExists)).boolValue);
    EXPECT_EQ(std::string("/World/Grp"), valueOf(request("/World/Grp/Missing/Deeper", SceneExpressionQuery::eKindClosestAncestor)).stringValue);
    EXPECT_EQ(std::string("Xform"), valueOf(request("/World/Grp", SceneExpressionQuery::eKindTypeName)).stringValue);
    EXPECT_EQ(std::string("assembly"), valueOf(request("/World", SceneExpressionQuery::eKindKind)).stringValue);
    EXPECT_TRUE(valueOf(request("/World", SceneExpressionQuery::eKindIsActive)).boolValue);
    EXPECT_EQ(std::string("default"), valueOf(request("/World/Plain", SceneExpressionQuery::eKindPurpose)).stringValue);
    EXPECT_EQ(std::vector<std::string>({ "/World/Grp/Child" }), stringsOf(valueOf(request("/World/Grp", SceneExpressionQuery::eKindChildren))));

    EXPECT_EQ(std::string("Y"), valueOf(request("", SceneExpressionQuery::eKindUpAxis)).stringValue);
    EXPECT_DOUBLE_EQ(0.01, valueOf(request("", SceneExpressionQuery::eKindMetersPerUnit)).doubleValue);
    EXPECT_DOUBLE_EQ(24., valueOf(request("", SceneExpressionQuery::eKindTimeCodesPerSecond)).doubleValue);
    EXPECT_EQ(std::string("World"), valueOf(request("", SceneExpressionQuery::eKindDefaultPrim)).stringValue);
    EXPECT_EQ(SceneExpressionValue::none(), valueOf(request("", SceneExpressionQuery::eKindRenderSettings)));

    Request note = request("/World", SceneExpressionQuery::eKindMetadata);
    note.name = "kind";
    EXPECT_EQ(std::string("assembly"), valueOf(note).stringValue);
    note.name = "noSuchField";
    EXPECT_EQ(SceneExpressionValue::missing(), valueOf(note));
}

TEST_F(SceneExpressionQueryTest, PayloadsLoadOnlyThroughLoadPaths)
{
    EXPECT_TRUE(valueOf(request("/World/Set", SceneExpressionQuery::eKindExists)).boolValue);
    EXPECT_FALSE(valueOf(request("/World/Set/Tree", SceneExpressionQuery::eKindExists)).boolValue);

    Request loaded = request("/World/Set/Tree", SceneExpressionQuery::eKindExists);
    SceneExpressionQuery::addLoadPaths(&loaded.loadPaths, { "/World/Set" }, false);
    EXPECT_TRUE(valueOf(loaded).boolValue);

    // A path inside the unloaded payload loads the payloads on the way to it.
    Request inside = request("/World/Set/Tree", SceneExpressionQuery::eKindExists);
    SceneExpressionQuery::addLoadPaths(&inside.loadPaths, { "/World/Set/Tree" }, false);
    EXPECT_TRUE(valueOf(inside).boolValue);

    Request unloadedBound = request("/World", SceneExpressionQuery::eKindBound);
    Request loadedBound = unloadedBound;
    SceneExpressionQuery::addLoadPaths(&loadedBound.loadPaths, { "/World/Set" }, true);
    const SceneExpressionValue without = valueOf(unloadedBound);
    const SceneExpressionValue with = valueOf(loadedBound);
    ASSERT_EQ((std::size_t)2, without.items.size());
    ASSERT_EQ((std::size_t)2, with.items.size());
    EXPECT_NEAR(-2., doublesOf(without.items[0])[1], 1e-6);
    EXPECT_NEAR(-3., doublesOf(with.items[0])[1], 1e-6);
}

TEST_F(SceneExpressionQueryTest, LoadPathsAccumulate)
{
    std::vector<SceneExpressionQuery::LoadPath> first;
    SceneExpressionQuery::addLoadPaths(&first, { "/b" }, false);
    std::vector<SceneExpressionQuery::LoadPath> second = first;
    SceneExpressionQuery::addLoadPaths(&second, { "/a", "/b" }, true);

    ASSERT_EQ((std::size_t)1, first.size());
    EXPECT_FALSE(first[0].descendants);
    ASSERT_EQ((std::size_t)2, second.size());
    EXPECT_EQ(std::string("/a"), second[0].path);
    EXPECT_EQ(std::string("/b"), second[1].path);
    EXPECT_TRUE(second[1].descendants);

    std::vector<SceneExpressionQuery::LoadPath> again = second;
    SceneExpressionQuery::addLoadPaths(&again, { "/b" }, false);
    EXPECT_TRUE(again == second);
}

TEST_F(SceneExpressionQueryTest, AttributesPrimvarsAndRelationships)
{
    Request radius = request("/World/Grp/Child", SceneExpressionQuery::eKindAttributeGet);
    radius.path = "/World/Hidden/Inside";
    radius.name = "radius";
    EXPECT_DOUBLE_EQ(1., valueOf(radius).doubleValue);
    radius.kind = SceneExpressionQuery::eKindAttributeSource;
    EXPECT_EQ(std::string("fallback"), valueOf(radius).stringValue);
    radius.kind = SceneExpressionQuery::eKindAttributeIsAuthored;
    EXPECT_FALSE(valueOf(radius).boolValue);
    radius.kind = SceneExpressionQuery::eKindAttributeTypeName;
    EXPECT_EQ(std::string("double"), valueOf(radius).stringValue);

    Request animated = request("/World/Plain", SceneExpressionQuery::eKindAttributeTimeSamples);
    animated.name = "animated";
    expectNear({ 1., 5. }, doublesOf(valueOf(animated)));
    animated.kind = SceneExpressionQuery::eKindAttributeSource;
    EXPECT_EQ(std::string("timeSamples"), valueOf(animated).stringValue);

    Request tint = request("/World/Grp/Child", SceneExpressionQuery::eKindAttributeGet);
    tint.name = "tint";
    tint.primvar = true;
    tint.inherit = true;
    expectNear({ 1., 0., 0. }, doublesOf(valueOf(tint)));
    tint.inherit = false;
    EXPECT_EQ(SceneExpressionValue::missing(), valueOf(tint));
    tint.kind = SceneExpressionQuery::eKindAttributeExists;
    EXPECT_FALSE(valueOf(tint).boolValue);

    Request weights = request("/World/Plain", SceneExpressionQuery::eKindAttributeGet);
    weights.name = "weights";
    weights.primvar = true;
    expectNear({ 20., 10., 20. }, doublesOf(valueOf(weights)));

    Request cloud = request("/World/Plain", SceneExpressionQuery::eKindAttributeGet);
    cloud.name = "cloud";
    const SceneExpressionValue points = valueOf(cloud);
    EXPECT_EQ(SceneExpressionValue::eTypeList, points.type);
    ASSERT_EQ((std::size_t)2, points.items.size());
    expectNear({ 4., 5., 6. }, doublesOf(points.items[1]));

    Request placement = request("/World/Plain", SceneExpressionQuery::eKindAttributeGet);
    placement.name = "placement";
    const std::vector<double> m = doublesOf(valueOf(placement));
    ASSERT_EQ((std::size_t)16, m.size());
    expectNear({ 7., 8., 9., 1. }, { m[12], m[13], m[14], m[15] });

    Request missing = request("/World/Plain", SceneExpressionQuery::eKindAttributeGet);
    missing.name = "noSuchAttribute";
    EXPECT_EQ(SceneExpressionValue::missing(), valueOf(missing));

    Request friends = request("/World/Plain", SceneExpressionQuery::eKindRelationshipTargets);
    friends.name = "friends";
    EXPECT_EQ(std::vector<std::string>({ "/World/Grp", "/World/Moved" }), stringsOf(valueOf(friends)));
}

TEST_F(SceneExpressionQueryTest, BoundVisibilityMaterialAndCamera)
{
    const SceneExpressionValue bound = valueOf(request("/World/Moved/Ball", SceneExpressionQuery::eKindBound));
    ASSERT_EQ((std::size_t)2, bound.items.size());
    expectNear({ 3., -2., -2. }, doublesOf(bound.items[0]));
    expectNear({ 7., 2., 2. }, doublesOf(bound.items[1]));
    expectNear({ 5., 0., 0. }, doublesOf(valueOf(request("/World/Moved/Ball", SceneExpressionQuery::eKindBoundCenter))));
    expectNear({ 4., 4., 4. }, doublesOf(valueOf(request("/World/Moved/Ball", SceneExpressionQuery::eKindBoundSize))));

    Request localBound = request("/World/Moved/Ball", SceneExpressionQuery::eKindBoundCenter);
    localBound.space = "local";
    expectNear({ 0., 0., 0. }, doublesOf(valueOf(localBound)));

    Request badPurpose = request("/World/Moved/Ball", SceneExpressionQuery::eKindBound);
    badPurpose.purposes = { "shadow" };
    EXPECT_EQ(SceneExpressionQuery::eErrorValue, SceneExpressionQuery::run(badPurpose).error);

    EXPECT_FALSE(valueOf(request("/World/Hidden/Inside", SceneExpressionQuery::eKindIsVisible)).boolValue);
    EXPECT_TRUE(valueOf(request("/World/Plain", SceneExpressionQuery::eKindIsVisible)).boolValue);
    EXPECT_EQ(std::vector<std::string>({ "/World/Hidden" }), stringsOf(valueOf(request("/World/Hidden/Inside", SceneExpressionQuery::eKindInvisibleAncestors))));

    EXPECT_EQ(std::string("/Looks/Red"), valueOf(request("/World/Moved/Ball", SceneExpressionQuery::eKindMaterial)).stringValue);
    EXPECT_EQ(std::string(), valueOf(request("/World/Plain", SceneExpressionQuery::eKindMaterial)).stringValue);

    EXPECT_NEAR(39.5978, valueOf(request("/World/Cam", SceneExpressionQuery::eKindFieldOfView)).doubleValue, 1e-3);
    EXPECT_NEAR(1.5, valueOf(request("/World/Cam", SceneExpressionQuery::eKindApertureAspectRatio)).doubleValue, 1e-6);
    expectNear({ -0.36, 0.36, -0.24, 0.24 }, doublesOf(valueOf(request("/World/Cam", SceneExpressionQuery::eKindFrustum))), 1e-5);

    Request project = request("/World/Cam", SceneExpressionQuery::eKindProjectPoint);
    project.point = { 0., 0., -10. };
    expectNear({ 0.5, 0.5, 10. }, doublesOf(valueOf(project)), 1e-6);
}

TEST_F(SceneExpressionQueryTest, MissingPrimsReadTheirDefaults)
{
    const SceneExpressionQuery::KindEnum kinds[] = {
        SceneExpressionQuery::eKindTypeName,
        SceneExpressionQuery::eKindWorldTransform,
        SceneExpressionQuery::eKindTranslate,
        SceneExpressionQuery::eKindScale,
        SceneExpressionQuery::eKindBound,
        SceneExpressionQuery::eKindChildren,
        SceneExpressionQuery::eKindFieldOfView,
        SceneExpressionQuery::eKindAttributeSource,
    };
    for (SceneExpressionQuery::KindEnum kind : kinds) {
        EXPECT_EQ(SceneExpressionQuery::defaultValue(kind), valueOf(request("/World/Nowhere", kind))) << (int)kind;
    }
}

TEST_F(SceneExpressionQueryTest, ANodeWithoutSceneOrGoneIsAnError)
{
    NodePtr dot = createNode(QString::fromUtf8(PLUGINID_NATRON_DOT));
    ASSERT_TRUE(dot != nullptr);
    Request r = request("/World", SceneExpressionQuery::eKindExists);
    r.node = dot;
    EXPECT_EQ(SceneExpressionQuery::eErrorValue, SceneExpressionQuery::run(r).error);
    r.node = NodeWPtr();
    EXPECT_EQ(SceneExpressionQuery::eErrorRuntime, SceneExpressionQuery::run(r).error);
}

TEST_F(SceneExpressionQueryTest, ResultsAreCachedPerFrameAndScene)
{
    const Request r = request("/World/Grp/Child", SceneExpressionQuery::eKindWorldTransform, 3.);
    const std::size_t before = SceneExpressionQuery::getNumBorrows();

    valueOf(r);
    EXPECT_EQ(before + 1, SceneExpressionQuery::getNumBorrows());
    valueOf(r);
    EXPECT_EQ(before + 1, SceneExpressionQuery::getNumBorrows());

    valueOf(request("/World/Grp/Child", SceneExpressionQuery::eKindWorldTransform, 4.));
    EXPECT_EQ(before + 2, SceneExpressionQuery::getNumBorrows());

    std::string edited = kScene;
    edited.replace(edited.find("(0, 1, 0)"), 9, "(0, 2, 0)");
    writeFile(_scenePath, edited);
    KnobButton* reload = dynamic_cast<KnobButton*>(_reader->getKnobByName(kUSDReadParamReload).get());
    ASSERT_TRUE(reload != NULL);
    reload->trigger();
    Request translate = r;
    translate.kind = SceneExpressionQuery::eKindTranslate;
    const std::size_t beforeEdit = SceneExpressionQuery::getNumBorrows();
    expectNear({ 2., 2., 0. }, doublesOf(valueOf(translate)));
    EXPECT_EQ(beforeEdit + 1, SceneExpressionQuery::getNumBorrows());
    EXPECT_GT(SceneExpressionQuery::getCacheSize(), (std::size_t)0);

    SceneExpressionQuery::releaseAll();
    EXPECT_EQ((std::size_t)0, SceneExpressionQuery::getCacheSize());
}

TEST_F(SceneExpressionQueryTest, ConcurrentRequestsComputeOnce)
{
    const Request r = request("/World/Moved/Ball", SceneExpressionQuery::eKindBound, 7.);
    const std::size_t before = SceneExpressionQuery::getNumBorrows();
    std::vector<SceneExpressionValue> results(8);
    std::vector<std::thread> threads;

    for (std::size_t i = 0; i < results.size(); ++i) {
        threads.emplace_back([&r, &results, i]() {
            results[i] = SceneExpressionQuery::run(r).value;
        });
    }
    for (std::thread& t : threads) {
        t.join();
    }
    EXPECT_EQ(before + 1, SceneExpressionQuery::getNumBorrows());
    for (const SceneExpressionValue& value : results) {
        EXPECT_EQ(results[0], value);
        EXPECT_EQ((std::size_t)2, value.items.size());
    }
}

namespace {

// Starts r on a worker the way the main thread's evaluation of a knob of reader does.
bool
startOnWorker(const Request& r,
              const KnobHolder* reader = nullptr)
{
    const SceneExpressionQuery::NonBlockingScope nonBlocking;
    const SceneExpressionQuery::PendingScope pending(reader);
    Outcome outcome;

    return !SceneExpressionQuery::findOrStart(r, &outcome) && pending.isPending();
}

// Workers hand the nodes they held back to the main thread, so events run while waiting.
bool
waitForWorkers(int timeoutMs)
{
    QElapsedTimer timer;

    timer.start();
    while (SceneExpressionQuery::getNumRunning() > 0) {
        if (timer.elapsed() >= timeoutMs) {
            return false;
        }
        QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
        QThread::msleep(2);
    }
    QCoreApplication::processEvents(QEventLoop::AllEvents, 10);

    return true;
}

const int kPromptMs = 5000;

} // anonymous namespace

TEST_F(SceneExpressionQueryTest, AnAbortedQueryBorrowsNoStage)
{
    const AbortableRenderInfoPtr abortInfo = AbortableRenderInfo::create(true, 0);
    abortInfo->setAborted();
    const std::size_t before = SceneExpressionQuery::getNumBorrows();
    const Outcome outcome = SceneExpressionQuery::run(request("/World/Moved/Ball", SceneExpressionQuery::eKindBound, 3.), abortInfo);

    EXPECT_EQ(SceneExpressionQuery::eErrorRuntime, outcome.error);
    EXPECT_EQ(before, SceneExpressionQuery::getNumBorrows());
    EXPECT_EQ((std::size_t)0, SceneExpressionQuery::getCacheSize());
}

TEST_F(SceneExpressionQueryTest, DeletingTheReadNodeAbortsItsQueriesInFlight)
{
    ASSERT_TRUE(startOnWorker(request("/World/Moved/Ball", SceneExpressionQuery::eKindBound, 4.)));
    ASSERT_EQ((std::size_t)1, SceneExpressionQuery::getNumPending());

    QElapsedTimer timer;
    timer.start();
    _reader->deactivate();
    EXPECT_EQ((std::size_t)0, SceneExpressionQuery::getNumPending());
    EXPECT_TRUE(SceneExpressionQuery::waitForPending(kPromptMs));
    EXPECT_TRUE(waitForWorkers(kPromptMs));
    EXPECT_LT(timer.elapsed(), (qint64)kPromptMs);
}

TEST_F(SceneExpressionQueryTest, AProjectResetWithAQueryInFlightReturnsPromptly)
{
    const Request r = request("/World/Moved/Ball", SceneExpressionQuery::eKindBound, 5.);
    ASSERT_TRUE(startOnWorker(r));
    ASSERT_EQ((std::size_t)1, SceneExpressionQuery::getNumPending());
    _reader.reset();

    QElapsedTimer timer;
    timer.start();
    getApp()->getProject()->reset(false, true);
    EXPECT_LT(timer.elapsed(), (qint64)kPromptMs);
    // The reset waited for the worker, without the events of a later wait.
    EXPECT_EQ((std::size_t)0, SceneExpressionQuery::getNumRunning());
    EXPECT_EQ((std::size_t)0, SceneExpressionQuery::getNumPending());
    EXPECT_TRUE(SceneExpressionQuery::waitForPending(kPromptMs));
    EXPECT_TRUE(waitForWorkers(kPromptMs));
    EXPECT_TRUE(r.node.expired());
}

TEST_F(SceneExpressionQueryTest, DeletingTheReadingNodesAbortsTheQueriesOnlyTheyWaitFor)
{
    NodePtr first = createNode(QString::fromUtf8(PLUGINID_NATRON_DOT));
    NodePtr second = createNode(QString::fromUtf8(PLUGINID_NATRON_DOT));
    ASSERT_TRUE(first != nullptr);
    ASSERT_TRUE(second != nullptr);
    const Request r = request("/World/Moved/Ball", SceneExpressionQuery::eKindBound, 6.);
    ASSERT_TRUE(startOnWorker(r, first->getEffectInstance().get()));
    ASSERT_TRUE(startOnWorker(r, second->getEffectInstance().get()));
    ASSERT_EQ((std::size_t)1, SceneExpressionQuery::getNumPending());

    first->deactivate();
    EXPECT_EQ((std::size_t)1, SceneExpressionQuery::getNumPending());
    second->deactivate();
    EXPECT_EQ((std::size_t)0, SceneExpressionQuery::getNumPending());
    EXPECT_TRUE(waitForWorkers(kPromptMs));
}

TEST_F(SceneExpressionQueryTest, AnswersThatReadNoTimeComposeOnceAcrossFrames)
{
    const std::size_t before = SceneExpressionQuery::getNumBorrows();
    const SceneExpressionValue atThree = valueOf(request("/World/Grp/Child", SceneExpressionQuery::eKindTypeName, 3.));
    EXPECT_EQ(before + 1, SceneExpressionQuery::getNumBorrows());
    EXPECT_EQ(atThree, valueOf(request("/World/Grp/Child", SceneExpressionQuery::eKindTypeName, 4.)));
    EXPECT_EQ(before + 1, SceneExpressionQuery::getNumBorrows());
}
