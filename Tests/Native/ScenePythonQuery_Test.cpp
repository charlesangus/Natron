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

#include <chrono>
#include <condition_variable>
#include <filesystem>
#include <functional>
#include <list>
#include <mutex>
#include <set>
#include <stdexcept>
#include <string>

#include <QCoreApplication>
#include <QElapsedTimer>
#include <QFile>
#include <QRegularExpression>
#include <QString>
#include <QTemporaryDir>
#include <QThread>

#include <gtest/gtest.h>

#include "BaseTest.h"

#include "Engine/AppInstance.h"
#include "Engine/AppManager.h"
#include "Engine/EffectInstance.h"
#include "Engine/Knob.h"
#include "Engine/KnobFile.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Filter/Blur.h"
#include "Engine/Nodes/Scene/SceneExpressionQuery.h"
#include "Engine/Nodes/Scene/SceneNodeKnobs.h"
#include "Engine/Nodes/Scene/USDCamera.h"
#include "Engine/Nodes/Scene/USDEditTransform.h"
#include "Engine/Nodes/Scene/USDMerge.h"
#include "Engine/Nodes/Scene/USDRead.h"
#include "Engine/Nodes/Transform/Transform.h"
#include "Engine/Project.h"
#include "Engine/ViewIdx.h"

NATRON_NAMESPACE_USING

namespace {

// A render-driving string knob: the text the Text generator draws.
const char* const kTextPluginID = "net.fxarena.openfx.Text";
const char* const kTextParamText = "text";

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

QString
readText(const QString& path)
{
    QFile f(path);

    if (!f.open(QIODevice::ReadOnly)) {
        return QString();
    }

    return QString::fromUtf8(f.readAll());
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
                           "        point3f[] cloud = [(1, 2, 3), (4, 5, 6)]\n"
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
// Holds each query run on its worker, once it has answered and before it reports, until the test
// releases it, so that the test can move the node's hash while the run is in flight.
class RunGate {
public:
    RunGate()
    {
        SceneExpressionQuery::setRunHookForTesting([this]() { hold(); });
    }

    ~RunGate()
    {
        SceneExpressionQuery::setRunHookForTesting(std::function<void()>());
        std::unique_lock<std::mutex> lock(_mutex);
        _open = true;
        _changed.notify_all();
        _changed.wait(lock, [this]() { return _inside == 0; });
    }

    RunGate(const RunGate&) = delete;
    RunGate& operator=(const RunGate&) = delete;

    // Main thread: runs its events, which report the runs and start the reruns, until the count of
    // runs held reaches runs.
    bool waitForRuns(int runs)
    {
        QElapsedTimer timer;

        timer.start();
        while (getRuns() < runs) {
            if (timer.elapsed() >= 20000) {
                return false;
            }
            QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
            QThread::msleep(2);
        }

        return true;
    }

    // Lets the first runs runs report.
    void release(int runs)
    {
        std::lock_guard<std::mutex> lock(_mutex);
        _released = runs;
        _changed.notify_all();
    }

    int getRuns() const
    {
        std::lock_guard<std::mutex> lock(_mutex);

        return _runs;
    }

private:
    void hold()
    {
        std::unique_lock<std::mutex> lock(_mutex);
        const int run = ++_runs;
        ++_inside;
        _changed.notify_all();
        _changed.wait(lock, [this, run]() { return _open || (_released >= run); });
        --_inside;
        _changed.notify_all();
    }

    mutable std::mutex _mutex;
    std::condition_variable _changed;
    int _runs = 0;
    int _released = 0;
    int _inside = 0;
    bool _open = false;
};
} // anonymous namespace

class ScenePythonQueryTest
    : public BaseTest {
protected:
    virtual void SetUp() OVERRIDE
    {
        BaseTest::SetUp();
        getApp()->getProject()->reset(false, true);
        SceneExpressionQuery::releaseAll();
        KnobDouble* metersPerUnit = dynamic_cast<KnobDouble*>(getApp()->getProject()->getKnobByName("metersPerUnit").get());
        ASSERT_TRUE(metersPerUnit != NULL);
        metersPerUnit->setValue(0.01);
        KnobDouble* frameRate = dynamic_cast<KnobDouble*>(getApp()->getProject()->getKnobByName("frameRate").get());
        ASSERT_TRUE(frameRate != NULL);
        frameRate->setValue(24.);

        ASSERT_TRUE(_dir.isValid());
        _scenePath = _dir.filePath(QString::fromUtf8("scene.usda")).toStdString();
        writeFile(_dir.filePath(QString::fromUtf8("set.usda")).toStdString(), kPayload);
        writeFile(_scenePath, kScene);
        _reader = createReader(_scenePath);
        ASSERT_TRUE(_reader != nullptr);
        _readerVar = variableOf(_reader);
    }

    virtual void TearDown() OVERRIDE
    {
        _reader.reset();
        SceneExpressionQuery::waitForPending(10000);
        getApp()->getProject()->reset(false, true);
        SceneExpressionQuery::releaseAll();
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

    NodePtr createCamera(double x,
                         double y,
                         double z)
    {
        NodePtr camera = createNode(QString::fromUtf8(PLUGINID_NATRON_USDCAMERA));

        if (!camera) {
            return camera;
        }
        KnobString* primPath = dynamic_cast<KnobString*>(camera->getKnobByName(kSceneParamPrimPath).get());
        KnobDouble* translate = dynamic_cast<KnobDouble*>(camera->getKnobByName(kSceneParamTranslate).get());
        if (!primPath || !translate) {
            return NodePtr();
        }
        primPath->setValue(std::string("/camera1"));
        translate->setValue(x, ViewSpec::all(), 0);
        translate->setValue(y, ViewSpec::all(), 1);
        translate->setValue(z, ViewSpec::all(), 2);

        return camera;
    }

    std::string variableOf(const NodePtr& node) const
    {
        return getApp()->getAppIDString() + "." + node->getFullyQualifiedName();
    }

    void runPython(const std::string& script)
    {
        std::string error, output;

        EXPECT_TRUE(NATRON_NAMESPACE::NATRON_PYTHON_NAMESPACE::interpretPythonScript(script, &error, &output)) << error;
    }

    // The knob's value once every scene query it started has answered.
    template <typename KnobType>
    static auto settledValue(KnobType* knob,
                             int dimension = 0) -> decltype(knob->getValue(dimension))
    {
        knob->getValue(dimension);
        EXPECT_TRUE(SceneExpressionQuery::waitForPending(20000));

        return knob->getValue(dimension);
    }

    QTemporaryDir _dir;
    std::string _scenePath;
    NodePtr _reader;
    std::string _readerVar;
};

TEST_F(ScenePythonQueryTest, SceneMethodsReturnPythonValues)
{
    runPython("s = " + _readerVar + ".scene()\n"
                                    "assert type(s).__name__ == 'Scene'\n"
                                    "assert s.upAxis() == 'Y'\n"
                                    "assert type(s.metersPerUnit()) is float and abs(s.metersPerUnit() - 0.01) < 1e-9\n"
                                    "assert s.timeCodesPerSecond() == 24.0\n"
                                    "assert s.defaultPrim() == 'World'\n"
                                    "assert s.renderSettings() is None\n"
                                    "assert s.renderCamera() is None\n"
                                    "assert s.renderCamera(1) is None\n"
                                    "assert s.loadedPaths() == []\n"
                                    "p = s.prim('/World/Grp/Child')\n"
                                    "assert type(p).__name__ == 'ScenePrim'\n"
                                    "assert p.path() == '/World/Grp/Child' and p.name() == 'Child'\n"
                                    "assert type(p.parent()).__name__ == 'ScenePrim' and p.parent().path() == '/World/Grp'\n");
}

TEST_F(ScenePythonQueryTest, PrimMethodsReturnPythonValues)
{
    runPython("s = " + _readerVar + ".scene()\n"
                                    "def near(a, b, eps=1e-6):\n"
                                    "    if isinstance(a, (tuple, list)):\n"
                                    "        return len(a) == len(b) and all(near(x, y, eps) for x, y in zip(a, b))\n"
                                    "    return abs(a - b) < eps\n"
                                    "child = s.prim('/World/Grp/Child')\n"
                                    "assert child.exists() is True and child.exists(5) is True\n"
                                    "assert s.prim('/World/Nowhere').exists() is False\n"
                                    "assert s.prim('/World/Grp/Missing/Deeper').closestAncestor().path() == '/World/Grp'\n"
                                    "assert [c.path() for c in s.prim('/World/Grp').children()] == ['/World/Grp/Child']\n"
                                    "assert s.prim('/World/Grp').typeName() == 'Xform'\n"
                                    "assert s.prim('/World').kind() == 'assembly'\n"
                                    "assert s.prim('/World').isActive() is True\n"
                                    "assert s.prim('/World/Plain').purpose() == 'default'\n"
                                    "inside = s.prim('/World/Hidden/Inside')\n"
                                    "assert inside.isVisible() is False and s.prim('/World/Plain').isVisible() is True\n"
                                    "assert inside.invisibleAncestors() == ['/World/Hidden']\n"
                                    "m = child.worldTransform(11)\n"
                                    "assert type(m) is tuple and len(m) == 16 and near(m[12:15], (10.0, 1.0, 0.0))\n"
                                    "assert near(child.localTransform(11)[12:15], (0.0, 1.0, 0.0))\n"
                                    "assert near(child.worldTransform(11, True)[12:15], (-10.0, -1.0, 0.0))\n"
                                    "assert near(child.relativeTransform('/World/Moved', 11)[12:15], (5.0, 1.0, 0.0))\n"
                                    "assert near(child.relativeTransform(s.prim('/World/Moved'), 11)[12:15], (5.0, 1.0, 0.0))\n"
                                    "t = child.translate(11)\n"
                                    "assert type(t) is tuple and near(t, (10.0, 1.0, 0.0))\n"
                                    "assert near(child.translate(11, 'relative', '/World/Grp'), (0.0, 1.0, 0.0))\n"
                                    "assert near(child.translate(11, space='local'), (0.0, 1.0, 0.0))\n"
                                    "assert near(child.translate(11, 'relative', '/World/Nowhere'), (0.0, 0.0, 0.0))\n"
                                    "assert near(child.rotate(1, order='ZYX'), (0.0, 0.0, 0.0))\n"
                                    "assert near(child.scale(1), (1.0, 1.0, 1.0))\n"
                                    "for bad in (lambda: child.translate(1, 'camera'), lambda: child.rotate(1, order='XXY'), lambda: child.translate(1, 'relative')):\n"
                                    "    try:\n"
                                    "        bad()\n"
                                    "    except ValueError:\n"
                                    "        continue\n"
                                    "    raise AssertionError('accepted')\n"
                                    "ball = s.prim('/World/Moved/Ball')\n"
                                    "b = ball.bound()\n"
                                    "assert type(b) is tuple and near(b, ((3.0, -2.0, -2.0), (7.0, 2.0, 2.0)))\n"
                                    "assert near(ball.boundCenter(), (5.0, 0.0, 0.0)) and near(ball.boundSize(), (4.0, 4.0, 4.0))\n"
                                    "assert near(ball.boundCenter(space='local'), (0.0, 0.0, 0.0))\n"
                                    "assert near(ball.bound(purposes=('default', 'render')), b)\n"
                                    "assert ball.material() == '/Looks/Red' and s.prim('/World/Plain').material() == ''\n"
                                    "assert s.prim('/World').metadata('kind') == 'assembly'\n"
                                    "assert s.prim('/World').metadata('noSuchField') is None\n"
                                    "try:\n"
                                    "    s.prim('/World').metadata('customData')\n"
                                    "    raise AssertionError('a dictionary converted')\n"
                                    "except TypeError as e:\n"
                                    "    assert 'Python' in str(e), str(e)\n"
                                    "cam = s.prim('/World/Cam')\n"
                                    "assert near(cam.fieldOfView(), 39.5978, 1e-3)\n"
                                    "assert cam.fieldOfView(axis='vertical') < cam.fieldOfView()\n"
                                    "assert near(cam.apertureAspectRatio(), 1.5)\n"
                                    "assert near(cam.frustum(), (-0.36, 0.36, -0.24, 0.24), 1e-5)\n"
                                    "assert near(cam.projectPoint((0, 0, -10)), (0.5, 0.5, 10.0))\n"
                                    "assert near(cam.projectPoint([0, 0, -10], 1), (0.5, 0.5, 10.0))\n");
}

TEST_F(ScenePythonQueryTest, AttributeAndRelationshipValues)
{
    runPython("s = " + _readerVar + ".scene()\n"
                                    "radius = s.prim('/World/Hidden/Inside').attribute('radius')\n"
                                    "assert type(radius).__name__ == 'SceneAttribute'\n"
                                    "assert radius.exists() is True and radius.get() == 1.0\n"
                                    "assert radius.source() == 'fallback' and radius.isAuthored() is False\n"
                                    "assert radius.typeName() == 'double'\n"
                                    "animated = s.prim('/World/Plain').attribute('animated')\n"
                                    "assert animated.timeSamples() == [1.0, 5.0]\n"
                                    "assert animated.source(3) == 'timeSamples'\n"
                                    "assert animated.get(1) == 1.0 and animated.get(5) == 2.0\n"
                                    "assert s.prim('/World/Plain').attribute('cloud').get() == [(1.0, 2.0, 3.0), (4.0, 5.0, 6.0)]\n"
                                    "missing = s.prim('/World/Plain').attribute('noSuchAttribute')\n"
                                    "assert missing.exists() is False and missing.get() is None\n"
                                    "assert missing.get(1, 7) == 7 and missing.get(default='x') == 'x'\n"
                                    "assert missing.source() == 'none'\n"
                                    "child = s.prim('/World/Grp/Child')\n"
                                    "assert child.primvar('tint').get() == (1.0, 0.0, 0.0)\n"
                                    "assert child.primvar('tint', inherit=False).exists() is False\n"
                                    "assert child.primvar('tint', False).get(default=0) == 0\n"
                                    "friends = s.prim('/World/Plain').relationship('friends')\n"
                                    "assert type(friends).__name__ == 'SceneRelationship'\n"
                                    "assert friends.targets() == ['/World/Grp', '/World/Moved']\n"
                                    "assert s.prim('/World/Plain').relationship('noSuchRelationship').targets() == []\n");
}

TEST_F(ScenePythonQueryTest, LoadChainsAndLeavesTheOriginalUnchanged)
{
    runPython("s = " + _readerVar + ".scene()\n"
                                    "a = s.load('/World/Set', descendants=False)\n"
                                    "b = a.load('/World/Cam', '/World/Set')\n"
                                    "assert s.loadedPaths() == []\n"
                                    "assert a.loadedPaths() == [('/World/Set', False)]\n"
                                    "assert sorted(b.loadedPaths()) == [('/World/Cam', True), ('/World/Set', True)]\n"
                                    "assert s.prim('/World/Set/Tree').exists() is False\n"
                                    "assert a.prim('/World/Set/Tree').exists() is True\n"
                                    "assert s.load('/World/Set/Tree').prim('/World/Set/Tree').exists() is True\n"
                                    "assert s.load('/World/Nowhere').prim('/World/Nowhere').exists() is False\n"
                                    "assert s.prim('/World').bound()[0][1] == -2.0\n"
                                    "assert s.load('/World/Set').prim('/World').bound()[0][1] == -3.0\n");
}

TEST_F(ScenePythonQueryTest, ANodeWithoutASceneRaisesValueError)
{
    NodePtr blur = createNode(QString::fromUtf8(PLUGINID_NATRON_BLUR));
    ASSERT_TRUE(blur != nullptr);

    runPython("try:\n"
              "    "
              + variableOf(blur) + ".scene()\n"
                                   "    raise AssertionError('a blur gave a scene')\n"
                                   "except ValueError as e:\n"
                                   "    assert 'no scene' in str(e), str(e)\n");
}

TEST_F(ScenePythonQueryTest, AFailingUpstreamRaisesRuntimeErrorWithItsMessage)
{
    const std::string missing = _dir.filePath(QString::fromUtf8("missing.usda")).toStdString();
    NodePtr reader = createReader(missing);
    ASSERT_TRUE(reader != nullptr);

    runPython("try:\n"
              "    "
              + variableOf(reader) + ".scene().prim('/World').exists()\n"
                                     "    raise AssertionError('a missing file read')\n"
                                     "except RuntimeError as e:\n"
                                     "    assert 'missing.usda' in str(e), str(e)\n");
}

TEST_F(ScenePythonQueryTest, APrimOutlivesItsNodeAndThenRaises)
{
    runPython("import __main__\n"
              "__main__.keptPrim = "
              + _readerVar + ".scene().prim('/World')\n"
                             "assert __main__.keptPrim.exists() is True\n");

    NodeWPtr weak = _reader;
    _reader.reset();
    getApp()->getProject()->reset(false, true);
    ASSERT_TRUE(weak.expired());

    runPython("import __main__\n"
              "try:\n"
              "    __main__.keptPrim.exists()\n"
              "    raise AssertionError('a dead node answered')\n"
              "except RuntimeError as e:\n"
              "    assert 'no longer exists' in str(e), str(e)\n"
              "for call in (lambda: __main__.keptPrim.relativeTransform(42),\n"
              "             lambda: __main__.keptPrim.translate(None, 'relative', 42),\n"
              "             lambda: __main__.keptPrim.projectPoint(None)):\n"
              "    try:\n"
              "        call()\n"
              "        raise AssertionError('a dead node answered')\n"
              "    except RuntimeError as e:\n"
              "        assert 'no longer exists' in str(e), str(e)\n"
              "assert __main__.keptPrim.path() == '/World'\n"
              "del __main__.keptPrim\n");
}

TEST_F(ScenePythonQueryTest, AnExpressionFollowsTheCameraWithoutAReload)
{
    NodePtr camera = createCamera(3., 4., 5.);
    NodePtr transform = createNode(QString::fromUtf8(PLUGINID_NATRON_TRANSFORM), PLUGIN_MAJOR_NATRON_TRANSFORM);
    ASSERT_TRUE(camera != nullptr);
    ASSERT_TRUE(transform != nullptr);
    KnobDouble* translate = dynamic_cast<KnobDouble*>(transform->getKnobByName(kTransformNodeParamTranslate).get());
    KnobDouble* cameraTranslate = dynamic_cast<KnobDouble*>(camera->getKnobByName(kSceneParamTranslate).get());
    ASSERT_TRUE(translate != NULL);
    ASSERT_TRUE(cameraTranslate != NULL);

    ASSERT_NO_THROW(translate->setExpression(0, camera->getScriptName() + ".scene().prim('/camera1').translate()[0]", false, true));
    std::list<NodePtr> sources;
    translate->getMetadataDependencies(0, &sources);
    EXPECT_EQ((std::size_t)1, sources.size());
    EXPECT_DOUBLE_EQ(3., settledValue(translate));
    EXPECT_TRUE(translate->isExpressionValid(0, NULL));

    cameraTranslate->setValue(7., ViewSpec::all(), 0);
    camera->getHashValue();
    EXPECT_DOUBLE_EQ(7., settledValue(translate));

    camera->deactivate();
    EXPECT_FALSE(translate->isExpressionValid(0, NULL));
}

TEST_F(ScenePythonQueryTest, ReadingADownstreamSceneIsRefusedAsACycle)
{
    NodePtr edit = createNode(QString::fromUtf8(PLUGINID_NATRON_USDEDITTRANSFORM));
    NodePtr merge = createNode(QString::fromUtf8(PLUGINID_NATRON_USDMERGE));
    ASSERT_TRUE(edit != nullptr);
    ASSERT_TRUE(merge != nullptr);
    connectNodes(_reader, edit, 0, true);
    connectNodes(edit, merge, 0, true);
    KnobDouble* pivot = dynamic_cast<KnobDouble*>(edit->getKnobByName(kUSDEditTransformParamPivot).get());
    ASSERT_TRUE(pivot != NULL);

    std::string message;
    try {
        pivot->setExpression(0, merge->getScriptName() + ".scene().prim('/World/Moved').translate()[0]", false, true);
    } catch (const std::exception& e) {
        message = e.what();
    }
    EXPECT_NE(std::string::npos, message.find("forms a cycle")) << message;
    EXPECT_TRUE(pivot->getExpression(0).empty());
}

TEST_F(ScenePythonQueryTest, ExpressionsSurviveASaveAndLoad)
{
    NodePtr camera = createCamera(4., 5., 6.);
    NodePtr holder = createNode(QString::fromUtf8(kTextPluginID));
    NodePtr transform = createNode(QString::fromUtf8(PLUGINID_NATRON_TRANSFORM), PLUGIN_MAJOR_NATRON_TRANSFORM);
    ASSERT_TRUE(camera != nullptr);
    ASSERT_TRUE(holder != nullptr);
    ASSERT_TRUE(transform != nullptr);
    KnobString* label = dynamic_cast<KnobString*>(holder->getKnobByName(kTextParamText).get());
    KnobDouble* translate = dynamic_cast<KnobDouble*>(transform->getKnobByName(kTransformNodeParamTranslate).get());
    ASSERT_TRUE(label != NULL);
    ASSERT_TRUE(translate != NULL);

    const std::string scene = _reader->getScriptName() + ".scene()";
    ASSERT_NO_THROW(label->setExpression(0, scene + ".prim('/World/Cam').typeName()", false, true));
    ASSERT_NO_THROW(translate->setExpression(0, camera->getScriptName() + ".scene().prim('/camera1').translate()[0]", false, true));
    ASSERT_NO_THROW(translate->setExpression(1, camera->getScriptName() + ".scene().prim('/camera1').translate()[1]", false, true));
    EXPECT_EQ(std::string("Camera"), settledValue(label));
    EXPECT_DOUBLE_EQ(4., settledValue(translate, 0));
    EXPECT_DOUBLE_EQ(5., settledValue(translate, 1));

    const std::string holderName = holder->getScriptName();
    const std::string transformName = transform->getScriptName();
    ProjectPtr project = getApp()->getProject();
    const QString dirPath = _dir.path() + QLatin1Char('/');
    const QString fileName = QString::fromUtf8("scene-expressions.ntpz");
    QString savedFilePath;
    ASSERT_TRUE(project->saveProject(dirPath, fileName, &savedFilePath));

    camera.reset();
    holder.reset();
    transform.reset();
    _reader.reset();
    project->reset(false, true);
    SceneExpressionQuery::releaseAll();
    ASSERT_TRUE(project->loadProject(dirPath, fileName));

    NodePtr holder2 = project->getNodeByName(holderName);
    NodePtr transform2 = project->getNodeByName(transformName);
    ASSERT_TRUE(holder2 != nullptr);
    ASSERT_TRUE(transform2 != nullptr);
    KnobString* label2 = dynamic_cast<KnobString*>(holder2->getKnobByName(kTextParamText).get());
    KnobDouble* translate2 = dynamic_cast<KnobDouble*>(transform2->getKnobByName(kTransformNodeParamTranslate).get());
    ASSERT_TRUE(label2 != NULL);
    ASSERT_TRUE(translate2 != NULL);
    EXPECT_EQ(std::string("Camera"), settledValue(label2));
    EXPECT_DOUBLE_EQ(4., settledValue(translate2, 0));
    EXPECT_DOUBLE_EQ(5., settledValue(translate2, 1));
}

TEST_F(ScenePythonQueryTest, AQueryWhoseNodeHashMovedWhileItRanSettlesUnderTheNewHash)
{
    NodePtr camera = createCamera(3., 4., 5.);
    ASSERT_TRUE(camera != nullptr);
    KnobDouble* cameraTranslate = dynamic_cast<KnobDouble*>(camera->getKnobByName(kSceneParamTranslate).get());
    ASSERT_TRUE(cameraTranslate != NULL);
    SceneExpressionQuery::Request request;
    request.node = camera;
    request.path = "/camera1";
    request.kind = SceneExpressionQuery::eKindTranslate;

    RunGate gate;
    SceneExpressionQuery::Outcome outcome;
    ASSERT_FALSE(SceneExpressionQuery::findOrStart(request, &outcome));
    ASSERT_TRUE(gate.waitForRuns(1));
    const U64 startHash = camera->getHashValue();
    cameraTranslate->setValue(7., ViewSpec::all(), 0);
    EXPECT_NE(startHash, camera->getHashValue());
    gate.release(1);
    ASSERT_TRUE(gate.waitForRuns(2));
    gate.release(2);
    EXPECT_TRUE(SceneExpressionQuery::waitForPending(20000));
    EXPECT_EQ(2, gate.getRuns());

    // Without the rerun the answer would be filed under the start hash, and this read would
    // start another query and return a placeholder.
    ASSERT_TRUE(SceneExpressionQuery::findOrStart(request, &outcome));
    EXPECT_EQ((std::size_t)0, SceneExpressionQuery::getNumPending());
    EXPECT_EQ(SceneExpressionQuery::eErrorNone, outcome.error) << outcome.message;
    ASSERT_EQ((std::size_t)3, outcome.value.items.size());
    EXPECT_DOUBLE_EQ(7., outcome.value.items[0].doubleValue);
    EXPECT_DOUBLE_EQ(4., outcome.value.items[1].doubleValue);
    EXPECT_DOUBLE_EQ(5., outcome.value.items[2].doubleValue);
}

TEST_F(ScenePythonQueryTest, AQueryWhoseNodeHashKeepsMovingSettlesAndStopsRerunning)
{
    NodePtr camera = createCamera(3., 4., 5.);
    ASSERT_TRUE(camera != nullptr);
    KnobDouble* cameraTranslate = dynamic_cast<KnobDouble*>(camera->getKnobByName(kSceneParamTranslate).get());
    ASSERT_TRUE(cameraTranslate != NULL);
    SceneExpressionQuery::Request request;
    request.node = camera;
    request.path = "/camera1";
    request.kind = SceneExpressionQuery::eKindTypeName;

    RunGate gate;
    SceneExpressionQuery::Outcome outcome;
    ASSERT_FALSE(SceneExpressionQuery::findOrStart(request, &outcome));
    // The first run and both reruns each see the hash move.
    for (int run = 1; run <= 3; ++run) {
        ASSERT_TRUE(gate.waitForRuns(run));
        cameraTranslate->setValue(5. + run, ViewSpec::all(), 2);
        camera->getHashValue();
        gate.release(run);
    }
    EXPECT_TRUE(SceneExpressionQuery::waitForPending(20000));
    EXPECT_EQ(3, gate.getRuns());
    ASSERT_TRUE(SceneExpressionQuery::findOrStart(request, &outcome));
    EXPECT_EQ((std::size_t)0, SceneExpressionQuery::getNumPending());
    EXPECT_EQ(SceneExpressionQuery::eErrorNone, outcome.error) << outcome.message;
    EXPECT_EQ(std::string("Camera"), outcome.value.stringValue);

    // The next change of a node whose hash kept moving costs one run, even when it moves again.
    cameraTranslate->setValue(10., ViewSpec::all(), 2);
    camera->getHashValue();
    ASSERT_FALSE(SceneExpressionQuery::findOrStart(request, &outcome));
    ASSERT_TRUE(gate.waitForRuns(4));
    cameraTranslate->setValue(11., ViewSpec::all(), 2);
    camera->getHashValue();
    gate.release(4);
    EXPECT_TRUE(SceneExpressionQuery::waitForPending(20000));
    EXPECT_EQ(4, gate.getRuns());
    ASSERT_TRUE(SceneExpressionQuery::findOrStart(request, &outcome));
    EXPECT_EQ(std::string("Camera"), outcome.value.stringValue);
}

TEST_F(ScenePythonQueryTest, TheDocListsEveryBoundMethod)
{
    const QString engineDir = QString::fromUtf8(NATRON_TESTS_ENGINE_DIR);
    const QString header = readText(engineDir + QString::fromUtf8("/PyScene.h"));
    const QString doc = readText(engineDir + QString::fromUtf8("/Nodes/Scene/docs/SceneExpressions.md"));
    ASSERT_FALSE(header.isEmpty());
    ASSERT_FALSE(doc.isEmpty());

    // Shiboken binds every public method of the four value types; the private and removed ones
    // are not part of the Python API.
    const std::set<QString> hidden = { QString::fromUtf8("_load"), QString::fromUtf8("primAt"), QString::fromUtf8("ofNode"),
                                       QString::fromUtf8("addAsDependencyOf") };
    const QRegularExpression declaration(QString::fromUtf8("^\\s+(?:PyObject\\*|QString|Scene|ScenePrim|SceneAttribute|SceneRelationship|void)\\s+(\\w+)\\("),
                                         QRegularExpression::MultilineOption);
    std::set<QString> names;
    for (QRegularExpressionMatchIterator it = declaration.globalMatch(header); it.hasNext();) {
        const QString name = it.next().captured(1);
        if (hidden.count(name) == 0) {
            names.insert(name);
        }
    }
    EXPECT_GE(names.size(), (std::size_t)40);
    names.insert(QString::fromUtf8("load"));
    names.insert(QString::fromUtf8("scene"));
    names.insert(QString::fromUtf8("waitForSceneQueries"));

    for (const QString& name : names) {
        EXPECT_TRUE(doc.contains(name + QLatin1Char('('))) << name.toStdString() << " is not documented";
    }
}
