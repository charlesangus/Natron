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
#include <iostream>
#include <iterator>
#include <list>
#include <memory>
#include <sstream>
#include <string>

#include <gtest/gtest.h>

#include <QFileInfo>
#include <QString>
#include <QTemporaryDir>

#include "BaseTest.h"

#include "Engine/AppInstance.h"
#include "Engine/AppManager.h"
#include "Engine/CLArgs.h"
#include "Engine/CreateNodeArgs.h"
#include "Engine/EffectInstance.h"
#include "Engine/Knob.h"
#include "Engine/KnobTypes.h"
#include "Engine/LogEntry.h"
#include "Engine/Node.h"
#include "Engine/NodeGroup.h"
#include "Engine/Nodes/Filter/Blur.h"
#include "Engine/Project.h"
#include "Engine/Settings.h"
#include "Engine/ViewIdx.h"

NATRON_NAMESPACE_USING
NATRON_PYTHON_NAMESPACE_USING

namespace {

// A second app instance lives in the same process as the test's own. Quitting it synchronously
// before the test ends keeps it from becoming the top-level app of whatever runs next.
class ScopedSecondApp {
public:
    explicit ScopedSecondApp(const AppInstancePtr& original)
        : _original(original)
    {
        CLArgs args;

        _app = appPTR->newBackgroundInstance(args, true);
        // Creating an instance makes it the top-level one; engine code that asks for the
        // top-level app must keep seeing the test's own.
        if (original) {
            appPTR->setAsTopLevelInstance(original->getAppID());
        }
    }

    ~ScopedSecondApp()
    {
        if (_app) {
            appPTR->quitNow(_app);
            _app.reset();
        }
        if (_original) {
            appPTR->setAsTopLevelInstance(_original->getAppID());
        }
    }

    const AppInstancePtr& get() const
    {
        return _app;
    }

private:
    AppInstancePtr _original;
    AppInstancePtr _app;
};

NodePtr
createNamedNode(const AppInstancePtr& app,
                const char* pluginID,
                const std::string& name)
{
    CreateNodeArgs args(pluginID, app->getProject());

    if (!name.empty()) {
        args.setProperty<std::string>(kCreateNodeArgsPropNodeInitialName, name);
    }

    return app->createNode(args);
}

NodePtr
findChild(const NodePtr& group,
          const std::string& pluginID)
{
    NodeGroupPtr collection = std::dynamic_pointer_cast<NodeGroup>(group->getEffectInstance());
    if (!collection) {
        return NodePtr();
    }
    NodesList children = collection->getNodes();
    for (NodesList::const_iterator it = children.begin(); it != children.end(); ++it) {
        if ((*it)->getPluginID() == pluginID) {
            return *it;
        }
    }

    return NodePtr();
}

KnobDoublePtr
blurSize(const NodePtr& blur)
{
    return std::dynamic_pointer_cast<KnobDouble>(blur->getKnobByName(kBlurParamSize));
}

class OnProjectCreatedCallbackRestorer {
public:
    OnProjectCreatedCallbackRestorer()
        : _previous(appPTR->getCurrentSettings()->getOnProjectCreatedCB())
    {
    }

    ~OnProjectCreatedCallbackRestorer()
    {
        appPTR->getCurrentSettings()->setOnProjectCreatedCB(_previous);
    }

private:
    std::string _previous;
};

// Runs a Python cleanup script when the scope ends, so an early ASSERT_* return does not leak
// main-module globals into later tests.
class ScopedPythonCleanup {
public:
    explicit ScopedPythonCleanup(const std::string& script)
        : _script(script)
    {
    }

    ~ScopedPythonCleanup()
    {
        std::string error;
        interpretPythonScript(_script, &error, 0);
    }

private:
    std::string _script;
};

// A background app reports callback errors on std::cout.
class ScopedCoutCapture {
public:
    ScopedCoutCapture()
        : _previous(std::cout.rdbuf(_captured.rdbuf()))
    {
    }

    ~ScopedCoutCapture()
    {
        std::cout.rdbuf(_previous);
    }

    std::string text() const
    {
        return _captured.str();
    }

private:
    std::stringstream _captured;
    std::streambuf* _previous;
};

KnobStringPtr
projectStringKnob(const AppInstancePtr& app,
                  const std::string& name)
{
    return std::dynamic_pointer_cast<KnobString>(app->getProject()->getKnobByName(name));
}

} // namespace

class SecondBackgroundApp
    : public BaseTest {
protected:
    virtual void SetUp() OVERRIDE
    {
        BaseTest::SetUp();
        getApp()->getProject()->reset(false, true);
    }

    virtual void TearDown() OVERRIDE
    {
        getApp()->getProject()->reset(false, true);
        BaseTest::TearDown();
    }

    bool run(const std::string& script)
    {
        std::string error;
        std::string output;
        bool ok = interpretPythonScript(script, &error, &output);
        if (!ok) {
            ADD_FAILURE() << script << "\n"
                          << error;
        }

        return ok;
    }

    // Python's own assert is skipped under -O, so a false condition raises explicitly.
    bool pyTrue(const std::string& condition)
    {
        return run("if not (" + condition + "):\n    raise RuntimeError('false: ' + " + quoted(condition) + ")\n");
    }

    static std::string quoted(const std::string& text)
    {
        std::string out("'");
        for (std::string::const_iterator it = text.begin(); it != text.end(); ++it) {
            if ((*it == '\'') || (*it == '\\')) {
                out += '\\';
            }
            out += *it;
        }
        out += '\'';

        return out;
    }

    // Saves the app's project and loads it back into the same app, running its save and load
    // callbacks.
    void saveAndReload(const AppInstancePtr& app,
                       const QTemporaryDir& dir)
    {
        QString savedPath;
        ProjectPtr project = app->getProject();
        ASSERT_TRUE(project->saveProject(dir.path() + QLatin1Char('/'), QString::fromUtf8("secondApp.ntp"), &savedPath));
        const QFileInfo info(savedPath);
        ASSERT_TRUE(project->loadProject(info.absolutePath() + QLatin1Char('/'), info.fileName()));
    }

    // Makes creating a group named groupName in the app named appVar fail at its first child
    // whose script name starts with childPrefix: the declaration of that child under the group
    // is dropped, so the child's Python fields cannot be declared.
    bool installChildDroppingProxy(const std::string& appVar,
                                   const std::string& groupName,
                                   const std::string& childPrefix)
    {
        return run("class SecondAppChildDropper(object):\n"
                   "    def __init__(self, real, prefix):\n"
                   "        object.__setattr__(self, '_real', real)\n"
                   "        object.__setattr__(self, '_prefix', prefix)\n"
                   "    def __getattr__(self, attr):\n"
                   "        return getattr(object.__getattribute__(self, '_real'), attr)\n"
                   "    def __setattr__(self, attr, value):\n"
                   "        if not attr.startswith(object.__getattribute__(self, '_prefix')):\n"
                   "            setattr(object.__getattribute__(self, '_real'), attr, value)\n"
                   "class SecondAppGroupProxy(object):\n"
                   "    def __init__(self, real, name, prefix):\n"
                   "        object.__setattr__(self, '_real', real)\n"
                   "        object.__setattr__(self, '_name', name)\n"
                   "        object.__setattr__(self, '_prefix', prefix)\n"
                   "    def __getattr__(self, attr):\n"
                   "        return getattr(object.__getattribute__(self, '_real'), attr)\n"
                   "    def __setattr__(self, attr, value):\n"
                   "        if attr == object.__getattribute__(self, '_name'):\n"
                   "            object.__setattr__(self, attr, SecondAppChildDropper(value, object.__getattribute__(self, '_prefix')))\n"
                   "        else:\n"
                   "            setattr(object.__getattribute__(self, '_real'), attr, value)\n"
                   + appVar + " = SecondAppGroupProxy(" + appVar + ", " + quoted(groupName) + ", " + quoted(childPrefix) + ")\n");
    }

    static std::string proxyCleanupScript(const AppInstancePtr& app)
    {
        std::stringstream ss;
        ss << app->getAppIDString() << " = " << NATRON_ENGINE_PYTHON_MODULE_NAME << ".natron.getInstance(" << app->getAppID() << ")\n"
           << "globals().pop('SecondAppGroupProxy', None)\n"
           << "globals().pop('SecondAppChildDropper', None)\n";

        return ss.str();
    }

    void expectGroupCreationFailsCleanly(const AppInstancePtr& app,
                                         const std::string& groupName,
                                         const std::string& childPrefix)
    {
        ScopedPythonCleanup cleanup(proxyCleanupScript(app));
        ASSERT_TRUE(installChildDroppingProxy(app->getAppIDString(), groupName, childPrefix));

        std::list<LogEntry> before;
        appPTR->getErrorLog_mt_safe(&before);

        NodePtr group = createNamedNode(app, PLUGINID_NATRON_GROUP, groupName);
        EXPECT_EQ(group, nullptr);
        group.reset();
        EXPECT_EQ(app->getProject()->getNodeByName(groupName), nullptr);

        std::list<LogEntry> after;
        appPTR->getErrorLog_mt_safe(&after);
        EXPECT_GT(after.size(), before.size());
        bool logged = false;
        std::list<LogEntry>::const_iterator it = after.begin();
        std::advance(it, std::min(before.size(), after.size()));
        for (; it != after.end(); ++it) {
            if (it->message.contains(QString::fromUtf8(groupName.c_str()))) {
                logged = true;
            }
        }
        EXPECT_TRUE(logged);
    }
};

TEST_F(SecondBackgroundApp, FirstAppKeepsAppAndALaterOneNamesItsOwnVariable)
{
    ASSERT_EQ(0, getApp()->getAppID());
    EXPECT_EQ(std::string("app"), getApp()->getAppIDString());

    ScopedSecondApp second(getApp());
    ASSERT_NE(second.get(), nullptr);
    ASSERT_NE(getApp()->getAppID(), second.get()->getAppID());
    const std::string appVar = "app" + std::to_string(second.get()->getAppID() + 1);
    EXPECT_EQ(appVar, second.get()->getAppIDString());
    EXPECT_TRUE(pyTrue(appVar + ".getAppID() == " + std::to_string(second.get()->getAppID())));
    EXPECT_TRUE(pyTrue("app is app1"));
}

TEST_F(SecondBackgroundApp, GroupInASecondAppHasItsOutputReachableFromPython)
{
    ScopedSecondApp second(getApp());
    ASSERT_NE(second.get(), nullptr);
    const std::string appVar = second.get()->getAppIDString();

    NodePtr group = createNamedNode(second.get(), PLUGINID_NATRON_GROUP, std::string());
    ASSERT_NE(group, nullptr);
    NodePtr output = findChild(group, PLUGINID_NATRON_OUTPUT);
    ASSERT_NE(output, nullptr);
    EXPECT_NE(findChild(group, PLUGINID_NATRON_INPUT), nullptr);

    const std::string groupName = group->getScriptName();
    const std::string outputPath = groupName + "." + output->getScriptName();
    EXPECT_TRUE(pyTrue(appVar + ".getNode(" + quoted(groupName) + ") is not None"));
    EXPECT_TRUE(pyTrue(appVar + ".getNode(" + quoted(outputPath) + ") is not None"));
    EXPECT_TRUE(pyTrue(appVar + "." + groupName + ".getScriptName() == " + quoted(groupName)));
    EXPECT_TRUE(pyTrue(appVar + "." + outputPath + ".getScriptName() == " + quoted(output->getScriptName())));
    EXPECT_TRUE(pyTrue("app1.getNode(" + quoted(groupName) + ") is None"));
    EXPECT_TRUE(pyTrue("app is app1"));
}

TEST_F(SecondBackgroundApp, ExpressionInASecondAppReadsItsOwnSibling)
{
    const std::string sourceName("secondAppSource");
    NodePtr firstSource = createNamedNode(getApp(), PLUGINID_NATRON_BLUR, sourceName);
    ASSERT_NE(firstSource, nullptr);
    ASSERT_EQ(sourceName, firstSource->getScriptName());
    KnobDoublePtr firstSize = blurSize(firstSource);
    ASSERT_NE(firstSize, nullptr);
    firstSize->setValue(3., ViewSpec::all(), 0);

    ScopedSecondApp second(getApp());
    ASSERT_NE(second.get(), nullptr);
    NodePtr source = createNamedNode(second.get(), PLUGINID_NATRON_BLUR, sourceName);
    NodePtr reader = createNamedNode(second.get(), PLUGINID_NATRON_BLUR, "secondAppReader");
    ASSERT_NE(source, nullptr);
    ASSERT_NE(reader, nullptr);
    ASSERT_EQ(sourceName, source->getScriptName());
    KnobDoublePtr sourceSize = blurSize(source);
    KnobDoublePtr readerSize = blurSize(reader);
    ASSERT_NE(sourceSize, nullptr);
    ASSERT_NE(readerSize, nullptr);
    sourceSize->setValue(7., ViewSpec::all(), 0);

    ASSERT_NO_THROW(readerSize->setExpression(0, "app." + sourceName + "." kBlurParamSize ".getValue(0)", false, true));
    EXPECT_DOUBLE_EQ(7., readerSize->getValue(0));
}

TEST_F(SecondBackgroundApp, CallbacksOfASecondAppLeaveAppNamingTheFirst)
{
    ScopedPythonCleanup cleanup("globals().pop('secondAppRecordApp', None)\n"
                                "globals().pop('secondAppRecordSave', None)\n"
                                "globals().pop('secondAppCallbackIds', None)\n");
    ASSERT_TRUE(run("secondAppCallbackIds = []\n"
                    "def secondAppRecordApp(app):\n"
                    "    secondAppCallbackIds.append(app.getAppID())\n"
                    "def secondAppRecordSave(filename, app, autoSave):\n"
                    "    secondAppCallbackIds.append(app.getAppID())\n"
                    "    return filename\n"));
    OnProjectCreatedCallbackRestorer restoreCreated;
    appPTR->getCurrentSettings()->setOnProjectCreatedCB("secondAppRecordApp");

    EXPECT_TRUE(pyTrue("app is app1"));
    EXPECT_TRUE(pyTrue("root is app1"));
    getApp()->execOnProjectCreatedCallback();
    EXPECT_TRUE(pyTrue("secondAppCallbackIds[-1] == 0"));
    EXPECT_TRUE(pyTrue("app is app1"));
    EXPECT_TRUE(pyTrue("root is app1"));

    ScopedSecondApp second(getApp());
    ASSERT_NE(second.get(), nullptr);
    const std::string id = std::to_string(second.get()->getAppID());

    second.get()->execOnProjectCreatedCallback();
    EXPECT_TRUE(pyTrue("secondAppCallbackIds[-1] == " + id));
    EXPECT_TRUE(pyTrue("app is app1"));
    EXPECT_TRUE(pyTrue("root is app1"));

    KnobStringPtr onClose = projectStringKnob(second.get(), "beforeProjectClose");
    KnobStringPtr onSave = projectStringKnob(second.get(), "beforeProjectSave");
    KnobStringPtr onLoad = projectStringKnob(second.get(), "afterProjectLoad");
    ASSERT_NE(onClose, nullptr);
    ASSERT_NE(onSave, nullptr);
    ASSERT_NE(onLoad, nullptr);

    onClose->setValue(std::string("secondAppRecordApp"));
    run("secondAppCallbackIds.append(-1)\n");
    second.get()->getProject()->reset(false, true);
    EXPECT_TRUE(pyTrue("secondAppCallbackIds[-1] == " + id));
    EXPECT_TRUE(pyTrue("app is app1"));
    EXPECT_TRUE(pyTrue("root is app1"));

    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    onClose->setValue(std::string());
    onSave->setValue(std::string("secondAppRecordSave"));
    onLoad->setValue(std::string("secondAppRecordApp"));
    run("secondAppCallbackIds[:] = []\n");
    saveAndReload(second.get(), dir);
    EXPECT_TRUE(pyTrue("secondAppCallbackIds[:1] == [" + id + "]"));
    EXPECT_TRUE(pyTrue("secondAppCallbackIds[-1] == " + id));
    EXPECT_TRUE(pyTrue("len(secondAppCallbackIds) >= 2"));
    EXPECT_TRUE(pyTrue("app is app1"));
    EXPECT_TRUE(pyTrue("root is app1"));
}

TEST_F(SecondBackgroundApp, RaisingCallbacksOfASecondAppStillRestoreTheFirstAndReport)
{
    ScopedPythonCleanup cleanup("globals().pop('secondAppRaise', None)\n"
                                "globals().pop('secondAppRaiseOnSave', None)\n");
    ASSERT_TRUE(run("def secondAppRaise(app):\n"
                    "    raise RuntimeError('secondAppRaise from ' + str(app.getAppID()))\n"
                    "def secondAppRaiseOnSave(filename, app, autoSave):\n"
                    "    raise RuntimeError('secondAppRaiseOnSave from ' + str(app.getAppID()))\n"));
    OnProjectCreatedCallbackRestorer restoreCreated;
    appPTR->getCurrentSettings()->setOnProjectCreatedCB("secondAppRaise");

    ScopedSecondApp second(getApp());
    ASSERT_NE(second.get(), nullptr);
    const std::string raisedHere = "secondAppRaise from " + std::to_string(second.get()->getAppID());
    const std::string raisedOnSave = "secondAppRaiseOnSave from " + std::to_string(second.get()->getAppID());

    {
        ScopedCoutCapture capture;
        second.get()->execOnProjectCreatedCallback();
        const std::string reported = capture.text();
        EXPECT_NE(reported.find("Failed to run onProjectCreated callback"), std::string::npos) << reported;
        EXPECT_NE(reported.find(raisedHere), std::string::npos) << reported;
    }
    EXPECT_TRUE(pyTrue("app is app1"));
    EXPECT_TRUE(pyTrue("root is app1"));

    KnobStringPtr onClose = projectStringKnob(second.get(), "beforeProjectClose");
    KnobStringPtr onSave = projectStringKnob(second.get(), "beforeProjectSave");
    KnobStringPtr onLoad = projectStringKnob(second.get(), "afterProjectLoad");
    ASSERT_NE(onClose, nullptr);
    ASSERT_NE(onSave, nullptr);
    ASSERT_NE(onLoad, nullptr);

    onClose->setValue(std::string("secondAppRaise"));
    {
        ScopedCoutCapture capture;
        second.get()->getProject()->reset(false, true);
        const std::string reported = capture.text();
        EXPECT_NE(reported.find("Failed to run onProjectClose callback"), std::string::npos) << reported;
        EXPECT_NE(reported.find(raisedHere), std::string::npos) << reported;
    }
    EXPECT_TRUE(pyTrue("app is app1"));
    EXPECT_TRUE(pyTrue("root is app1"));

    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    onClose->setValue(std::string());
    onSave->setValue(std::string("secondAppRaiseOnSave"));
    onLoad->setValue(std::string("secondAppRaise"));
    {
        ScopedCoutCapture capture;
        saveAndReload(second.get(), dir);
        const std::string reported = capture.text();
        EXPECT_NE(reported.find("Failed to run onProjectSave callback"), std::string::npos) << reported;
        EXPECT_NE(reported.find(raisedOnSave), std::string::npos) << reported;
        EXPECT_NE(reported.find("Failed to run onProjectLoaded callback"), std::string::npos) << reported;
    }
    EXPECT_TRUE(pyTrue("app is app1"));
    EXPECT_TRUE(pyTrue("root is app1"));

    const std::string nodeName("afterRaisingCallbacks");
    NodePtr firstAppNode = createNamedNode(getApp(), PLUGINID_NATRON_BLUR, nodeName);
    ASSERT_NE(firstAppNode, nullptr);
    EXPECT_TRUE(pyTrue("app." + nodeName + " is not None"));
    EXPECT_TRUE(pyTrue("app." + nodeName + ".getScriptName() == " + quoted(nodeName)));
}

TEST_F(SecondBackgroundApp, FailedGroupOutputIsAnErrorNotACrash)
{
    ScopedSecondApp second(getApp());
    ASSERT_NE(second.get(), nullptr);

    expectGroupCreationFailsCleanly(second.get(), "secondAppNoOutputGroup", "Output");

    NodePtr blur = createNamedNode(second.get(), PLUGINID_NATRON_BLUR, std::string());
    EXPECT_NE(blur, nullptr);
}

TEST_F(SecondBackgroundApp, FailedGroupInputIsAnErrorNotACrash)
{
    ScopedSecondApp second(getApp());
    ASSERT_NE(second.get(), nullptr);

    expectGroupCreationFailsCleanly(second.get(), "secondAppNoInputGroup", "Input");

    NodePtr blur = createNamedNode(second.get(), PLUGINID_NATRON_BLUR, std::string());
    EXPECT_NE(blur, nullptr);
}
