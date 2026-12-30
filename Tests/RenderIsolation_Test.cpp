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
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <list>
#include <mutex>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

#include <gtest/gtest.h>

#include <QCoreApplication>
#include <QFile>
#include <QObject>
#include <QProcess>
#include <QString>
#include <QStringList>
#include <QTemporaryDir>
#include <QThread>
#include <QThreadPool>

#include <SequenceParsing.h>

#include "BaseTest.h"
#include "FlatExrReader.h"

#include "Engine/AppInstance.h"
#include "Engine/AppManager.h"
#include "Engine/CLArgs.h"
#include "Engine/CreateNodeArgs.h"
#include "Engine/EffectInstance.h"
#include "Engine/Format.h"
#include "Engine/IsolatedJob.h"
#include "Engine/KnobFile.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/NodeGroup.h"
#include "Engine/Nodes/Color/Grade.h"
#include "Engine/Nodes/IO/NativeWrite.h"
#include "Engine/OutputEffectInstance.h"
#include "Engine/OutputSchedulerThread.h"
#include "Engine/ProcessHandler.h"
#include "Engine/Project.h"
#include "Engine/Settings.h"
#include "Engine/TLSHolder.h"
#include "Engine/TrackMarker.h"
#include "Engine/TrackerContext.h"
#include "Engine/ViewIdx.h"

NATRON_NAMESPACE_USING

namespace {

const char* const kCheckerBoardPluginID = "CheckerBoard";
const int kFirstFrame = 1;
const int kLastFrame = 20;
const int kActionFrame = 3;

} // namespace

class RenderIsolation
    : public BaseTest {
protected:
    virtual void SetUp() OVERRIDE
    {
        BaseTest::SetUp();
        getApp()->getProject()->reset(false, true);
        Format format(0, 0, 64, 64, "renderIsolationFormat", 1.);
        getApp()->getProject()->setOrAddProjectFormat(format);
    }

    virtual void TearDown() OVERRIDE
    {
        getApp()->getProject()->reset(false, true);
        BaseTest::TearDown();
    }

    // Checker -> Grade -> Write, the Write rendering into `dir`.
    void buildGraph(const QTemporaryDir& dir)
    {
        _source = createNode(QString::fromUtf8(kCheckerBoardPluginID));
        ASSERT_TRUE(bool(_source));
        _grade = createNode(QString::fromUtf8(PLUGINID_NATRON_GRADE));
        ASSERT_TRUE(bool(_grade));
        _writer = createNativeWriter();
        ASSERT_TRUE(bool(_writer));
        connectNodes(_source, _grade, 0, true);
        connectNodes(_grade, _writer, 0, true);

        setPattern(dir);

        // The layout readFlatExr() reads.
        KnobChoice* bitDepth = dynamic_cast<KnobChoice*>(_writer->getKnobByName("bitDepth").get());
        ASSERT_TRUE(bitDepth != NULL);
        bitDepth->setValueFromID("32f", 0);
        KnobChoice* compression = dynamic_cast<KnobChoice*>(_writer->getKnobByName("compression").get());
        ASSERT_TRUE(compression != NULL);
        compression->setValueFromID("none", 0);
    }

    // Points the Write at `dir`.
    void setPattern(const QTemporaryDir& dir)
    {
        _pattern = (dir.path() + QString::fromUtf8("/isolation.####.exr")).toStdString();
        _writer->setOutputFilesForWriter(_pattern);
    }

    // Checker -> `depth` nested Groups, each fed through its Input, with the Write in the innermost one.
    void buildGroupedGraph(const QTemporaryDir& dir,
                           int depth)
    {
        _source = createNode(QString::fromUtf8(kCheckerBoardPluginID));
        ASSERT_TRUE(bool(_source));
        NodeCollectionPtr collection = getApp()->getProject();
        NodePtr feed = _source;
        for (int level = 0; level < depth; ++level) {
            CreateNodeArgs groupArgs(PLUGINID_NATRON_GROUP, collection);
            groupArgs.setProperty<bool>(kCreateNodeArgsPropNodeGroupDisableCreateInitialNodes, true);
            groupArgs.setProperty<bool>(kCreateNodeArgsPropAutoConnect, false);
            NodePtr group = getApp()->createNode(groupArgs);
            ASSERT_TRUE(group != nullptr);
            _groups.push_back(group);
            collection = std::dynamic_pointer_cast<NodeCollection>(group->getEffectInstance());
            ASSERT_TRUE(collection != nullptr);
            CreateNodeArgs inputArgs(PLUGINID_NATRON_INPUT, collection);
            inputArgs.setProperty<bool>(kCreateNodeArgsPropAutoConnect, false);
            NodePtr input = getApp()->createNode(inputArgs);
            ASSERT_TRUE(input != nullptr);
            ASSERT_TRUE(group->connectInput(feed, 0));
            feed = input;
        }
        CreateNodeArgs writeArgs(PLUGINID_NATRON_WRITE, collection);
        writeArgs.setProperty<int>(kCreateNodeArgsPropPluginVersion, PLUGIN_MAJOR_NATRON_WRITE, 0);
        writeArgs.setProperty<bool>(kCreateNodeArgsPropAutoConnect, false);
        _writer = getApp()->createNode(writeArgs);
        ASSERT_TRUE(_writer != nullptr);
        fileInWorkingSpace(_writer);
        ASSERT_TRUE(_writer->connectInput(feed, 0));
        setPattern(dir);
    }

    std::string expectedQualifiedWriterName() const
    {
        std::string name;
        for (const NodePtr& group : _groups) {
            name += group->getScriptName_mt_safe() + ".";
        }

        return name + _writer->getScriptName_mt_safe();
    }

    void expectBackgroundRenderNamesGroupedWriter(int depth)
    {
        QTemporaryDir tmp;
        ASSERT_TRUE(tmp.isValid());
        buildGroupedGraph(tmp, depth);
        ASSERT_TRUE(bool(_writer));
        ASSERT_EQ((std::size_t)depth, _groups.size());

        const std::string qualified = expectedQualifiedWriterName();
        EXPECT_EQ(qualified, _writer->getFullyQualifiedName());
        const QString log = backgroundRenderLog();
        const QString expected = QString::fromUtf8(" -w %1 ").arg(QString::fromStdString(qualified));
        EXPECT_TRUE(log.contains(expected)) << "expected \"" << expected.toStdString() << "\" in: " << log.toStdString();
    }

    // Resolves `-w <name> [<file>] <project> <first>-<last>` the way the render process does and renders the result.
    void renderThroughCommandLine(const std::string& writerName,
                                  const QString& overrideFilename,
                                  int firstFrame,
                                  int lastFrame)
    {
        QStringList args;
        args << QString::fromUtf8("NatronRendererTest")
             << QString::fromUtf8("-w") << QString::fromStdString(writerName);
        if (!overrideFilename.isEmpty()) {
            args << overrideFilename;
        }
        args << QString::fromUtf8("grouped-writer-test.ntpz")
             << QString::fromUtf8("%1-%2").arg(firstFrame).arg(lastFrame);
        CLArgs cl(args, true /*forceBackground*/);
        ASSERT_FALSE(cl.getError().has_value());

        std::list<AppInstance::RenderWork> works;
        getApp()->getWritersWorkForCL(cl, works);
        ASSERT_EQ((std::size_t)1, works.size());
        EXPECT_EQ(dynamic_cast<OutputEffectInstance*>(_writer->getEffectInstance().get()), works.front().writer);
        EXPECT_EQ(firstFrame, works.front().firstFrame);
        EXPECT_EQ(lastFrame, works.front().lastFrame);

        getApp()->startWritersRendering(eRenderModeBlocking, works);
    }

    // The message getWritersWorkForCL() rejects `-w <name>` with, or empty if it accepts it.
    std::string commandLineRejection(const std::string& writerName)
    {
        QStringList args;
        args << QString::fromUtf8("NatronRendererTest")
             << QString::fromUtf8("-w") << QString::fromStdString(writerName)
             << QString::fromUtf8("grouped-writer-test.ntpz")
             << QString::fromUtf8("1");
        CLArgs cl(args, true /*forceBackground*/);
        EXPECT_FALSE(cl.getError().has_value());

        std::list<AppInstance::RenderWork> works;
        try {
            getApp()->getWritersWorkForCL(cl, works);
        } catch (const std::invalid_argument& e) {
            return e.what();
        }

        return std::string();
    }

    // Saves the project for a render process and restarts a background render of the Write without launching
    // it, returning the arguments the process would have been started with.
    QString backgroundRenderLog()
    {
        OutputEffectInstance* writerEffect = dynamic_cast<OutputEffectInstance*>(_writer->getEffectInstance().get());
        EXPECT_TRUE(writerEffect != NULL);
        if (!writerEffect) {
            return QString();
        }
        QString savePath;
        EXPECT_TRUE(getApp()->getProject()->saveForRenderProcess(&savePath));

        // Without this the restart would launch the test executable as a render process.
        ProcessHandler::setLaunchDisabledForTesting(true);
        const bool restarted = getApp()->restartBackgroundRender(AppInstance::RenderWork(writerEffect, kFirstFrame, kLastFrame, 1, false), savePath);
        ProcessHandlerPtr process = getApp()->getRenderProcess(writerEffect);
        ProcessHandler::setLaunchDisabledForTesting(false);

        EXPECT_TRUE(restarted);
        EXPECT_TRUE(process != nullptr);
        QString log;
        if (process) {
            log = process->getProcessLog();
            Q_EMIT process->processFinished(0);
        }
        getApp()->releaseRenderSaveFile(savePath);

        return log;
    }

    ::testing::AssertionResult readFrames(std::vector<FlatExrImage>* frames) const;

    QString frameFile(int frame) const
    {
        const std::vector<std::string> viewNames = getApp()->getProject()->getProjectViewNames();

        return QString::fromStdString(SequenceParsing::generateFileNameFromPattern(_pattern, viewNames, frame, 0));
    }

    // The thread an action passed to renderWithActionAtFrame() runs on.
    enum ActionThreadEnum {
        // A thread of its own, as an edit from outside the render that may come from any thread.
        eActionThreadOwn,
        // The main thread, for main-thread-only calls such as deactivating a node, as the GUI makes them.
        eActionThreadMain
    };

    /**
     * @brief Renders the Write over the whole range, blocking, and runs `action` on `actionThread` once frame
     * kActionFrame is reported. The render runs on a thread of its own while the main thread processes events, so
     * the main thread is free to run the action. The render waits for the action to return, so the action always
     * lands while frames remain to be rendered.
     * A render still running after `deadline` is aborted and kRenderTimedOut returned, so a stalled render fails
     * its test instead of reaching the ctest timeout; zero disables the deadline. One that does not return from
     * the abort within a further deadline of its own ends the process, since the render thread still refers to this
     * frame's locals.
     * With `actionReady`, the action instead runs at the first reported frame from kActionFrame up to, but not
     * including, kLastFrame for which it returns true, and never runs if there is none. It is called on the scheduler
     * thread.
     * With `peakFramesInFlight`, it receives the most frames the engine had in flight at once while the render ran.
     * Returns the render's exit code, or -1 if it never reported one.
     **/
    int renderWithActionAtFrame(const std::function<void()>& action,
                                ActionThreadEnum actionThread,
                                bool* actionRan,
                                std::chrono::milliseconds deadline = kDefaultRenderDeadline,
                                int* peakFramesInFlight = NULL,
                                const std::function<bool()>& actionReady = std::function<bool()>())
    {
        *actionRan = false;
        if (peakFramesInFlight) {
            *peakFramesInFlight = 0;
        }
        OutputEffectInstance* writerEffect = dynamic_cast<OutputEffectInstance*>(_writer->getEffectInstance().get());
        EXPECT_TRUE(writerEffect != NULL);
        if (!writerEffect) {
            return -1;
        }
        RenderEnginePtr engine = writerEffect->getRenderEngine();

        // A deactivation runs Python, as an edit may through callbacks.
        const auto runAction = [&action]() {
            PythonGILLocker pgl;
            action();
        };

        std::mutex mutex;
        std::condition_variable changed;
        bool mainActionPending = false;
        bool mainActionDone = false;
        bool renderReturned = false;

        std::atomic<bool> ran { false };
        std::atomic<int> peakFrames { 0 };
        std::atomic<int> lastReportedFrame { kFirstFrame - 1 };
        const auto samplePeak = [&engine, &peakFrames]() {
            const int nFrames = engine->getNFramesInFlight();
            int seen = peakFrames.load();
            while ((nFrames > seen) && !peakFrames.compare_exchange_weak(seen, nFrames)) {
            }
        };
        // Runs on the scheduler thread, which is in the render's own context: the action must run elsewhere.
        const auto runActionAtFrame = [&](int time, double /*progress*/) {
            samplePeak();
            lastReportedFrame = time;
            if (actionReady) {
                if ((time < kActionFrame) || (time >= kLastFrame) || !actionReady()) {
                    return;
                }
            } else if (time != kActionFrame) {
                return;
            }
            if (ran.exchange(true)) {
                return;
            }
            if (actionThread == eActionThreadOwn) {
                std::thread ownThread(runAction);
                ownThread.join();

                return;
            }
            std::unique_lock<std::mutex> lock(mutex);
            mainActionPending = true;
            changed.notify_all();
            changed.wait(lock, [&mainActionDone]() { return mainActionDone; });
        };
        QMetaObject::Connection onFrame = QObject::connect(engine.get(), &RenderEngine::frameRendered, engine.get(), runActionAtFrame, Qt::DirectConnection);
        int finishedCode = -1;
        QMetaObject::Connection finished = QObject::connect(engine.get(), &RenderEngine::renderFinished, engine.get(), [&finishedCode](int retCode) { finishedCode = retCode; }, Qt::DirectConnection);

        std::list<AppInstance::RenderWork> works;
        works.push_back(AppInstance::RenderWork(writerEffect, kFirstFrame, kLastFrame, 1, false));
        AppInstancePtr app = getApp();
        std::thread renderThread([&]() {
            app->startWritersRendering(eRenderModeBlocking, works);
            appPTR->getAppTLS()->cleanupTLSForThread();
            std::lock_guard<std::mutex> lock(mutex);
            renderReturned = true;
            changed.notify_all();
        });

        const std::chrono::steady_clock::time_point started = std::chrono::steady_clock::now();
        bool timedOut = false;
        std::chrono::steady_clock::time_point abortRequested;
        {
            std::unique_lock<std::mutex> lock(mutex);
            while (!renderReturned) {
                if (mainActionPending) {
                    mainActionPending = false;
                    lock.unlock();
                    runAction();
                    lock.lock();
                    mainActionDone = true;
                    changed.notify_all();
                    continue;
                }
                lock.unlock();
                QCoreApplication::processEvents();
                lock.lock();
                changed.wait_for(lock, std::chrono::milliseconds(10), [&]() { return renderReturned || mainActionPending; });
                samplePeak();
                if (renderReturned || (deadline == std::chrono::milliseconds::zero())) {
                    continue;
                }
                const std::chrono::steady_clock::time_point now = std::chrono::steady_clock::now();
                if (!timedOut && (now - started > deadline)) {
                    timedOut = true;
                    const ::testing::TestInfo* stalledInfo = ::testing::UnitTest::GetInstance()->current_test_info();
                    std::fprintf(stderr, "RenderIsolation: %s.%s stalled past %lld ms after frame %d was reported (of %d-%d); aborting the render\n",
                                 stalledInfo ? stalledInfo->test_case_name() : "?", stalledInfo ? stalledInfo->name() : "?", (long long)deadline.count(), lastReportedFrame.load(), kFirstFrame, kLastFrame);
                    std::fflush(stderr);
                    lock.unlock();
                    engine->abortRenderingNoRestart(false);
                    abortRequested = std::chrono::steady_clock::now();
                    lock.lock();
                } else if (timedOut && (now - abortRequested > deadline)) {
                    const ::testing::TestInfo* info = ::testing::UnitTest::GetInstance()->current_test_info();
                    std::fprintf(stderr, "RenderIsolation: %s.%s stalled past %lld ms after frame %d was reported (of %d-%d) and did not return from its abort\n",
                                 info ? info->test_case_name() : "?", info ? info->name() : "?", (long long)deadline.count(), lastReportedFrame.load(), kFirstFrame, kLastFrame);
                    std::fflush(stderr);
                    std::abort();
                }
            }
        }
        renderThread.join();
        QCoreApplication::processEvents();

        QObject::disconnect(onFrame);
        QObject::disconnect(finished);
        *actionRan = ran.load();
        if (peakFramesInFlight) {
            *peakFramesInFlight = peakFrames.load();
        }

        return timedOut ? kRenderTimedOut : finishedCode;
    }

    // Far above the seconds a 20-frame render takes on a loaded debug runner, and with the abort grace still well
    // inside the ctest timeout.
    static constexpr std::chrono::milliseconds kDefaultRenderDeadline { 60000 };
    static constexpr int kRenderTimedOut = -2;

    NodePtr _source;
    NodePtr _grade;
    NodePtr _writer;
    std::vector<NodePtr> _groups;
    std::string _pattern;
};

// Reads every frame of the current pattern, in order. False, with a message, if one is missing or unreadable.
::testing::AssertionResult
RenderIsolation::readFrames(std::vector<FlatExrImage>* frames) const
{
    frames->clear();
    for (int frame = kFirstFrame; frame <= kLastFrame; ++frame) {
        FlatExrImage image;
        std::string error;
        if (!readFlatExr(frameFile(frame).toStdString(), &image, &error)) {
            return ::testing::AssertionFailure() << "frame " << frame << ": " << error;
        }
        frames->push_back(image);
    }

    return ::testing::AssertionSuccess();
}

// A C++ write to a node upstream of a Write while it renders, from a thread outside the render, is
// refused without an exception and changes nothing: the render runs to its end, every frame is the
// one it renders untouched, and once it has finished the same write goes through.
TEST_F(RenderIsolation, EditUpstreamIsRefusedDuringWriteRender)
{
    QTemporaryDir referenceDir;
    QTemporaryDir tmp;
    ASSERT_TRUE(referenceDir.isValid());
    ASSERT_TRUE(tmp.isValid());
    buildGraph(referenceDir);
    ASSERT_TRUE(bool(_writer));

    KnobColor* multiply = dynamic_cast<KnobColor*>(_grade->getKnobByName("multiply").get());
    ASSERT_TRUE(multiply != NULL);
    // A gain that changes every pixel, so an edit that got through would show in the frames.
    multiply->setValue(0.5, ViewSpec::all(), 0, eValueChangedReasonUserEdited, NULL);
    const double before = multiply->getValue(0);

    bool actionRan = false;
    ASSERT_EQ(0, renderWithActionAtFrame([]() { }, eActionThreadOwn, &actionRan));
    std::vector<FlatExrImage> reference;
    ASSERT_TRUE(readFrames(&reference));

    setPattern(tmp);
    std::atomic<bool> threw { false };
    std::atomic<int> returnCode { -1 };
    std::atomic<double> valueAfterWrite { 0. };
    const std::function<void()> edit = [multiply, &threw, &returnCode, &valueAfterWrite]() {
        try {
            returnCode = (int)multiply->setValue(1.5, ViewSpec::all(), 0, eValueChangedReasonUserEdited, NULL);
            valueAfterWrite = multiply->getValue(0);
        } catch (...) {
            threw = true;
        }
    };
    const int finishedCode = renderWithActionAtFrame(edit, eActionThreadOwn, &actionRan);

    ASSERT_TRUE(actionRan) << "frame " << kActionFrame << " was never reported";
    EXPECT_FALSE(threw.load());
    EXPECT_EQ((int)KnobHelper::eValueChangedReturnCodeNothingChanged, returnCode.load());
    EXPECT_DOUBLE_EQ(before, valueAfterWrite.load());
    EXPECT_DOUBLE_EQ(before, multiply->getValue(0));
    EXPECT_EQ(0, finishedCode);

    std::vector<FlatExrImage> frames;
    ASSERT_TRUE(readFrames(&frames));
    ASSERT_EQ(reference.size(), frames.size());
    for (std::size_t i = 0; i < frames.size(); ++i) {
        EXPECT_EQ(reference[i].width, frames[i].width) << "frame " << (kFirstFrame + (int)i);
        EXPECT_EQ(reference[i].height, frames[i].height) << "frame " << (kFirstFrame + (int)i);
        EXPECT_EQ(reference[i].channels, frames[i].channels) << "frame " << (kFirstFrame + (int)i);
        EXPECT_TRUE(reference[i].pixels == frames[i].pixels) << "frame " << (kFirstFrame + (int)i) << " differs from the reference";
    }

    // Once the render has returned, nothing reads the Grade any more.
    multiply->setValue(1.5, ViewSpec::all(), 0, eValueChangedReasonUserEdited, NULL);
    EXPECT_DOUBLE_EQ(1.5, multiply->getValue(0));
}

// Python sees a refused write as a RuntimeError, from a binding that calls the parameter directly
// (setValue) as from one whose call is custom binding code (setExpression), and the parameter keeps
// its value and has no expression.
TEST_F(RenderIsolation, RefusedPythonWriteRaisesRuntimeError)
{
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    buildGraph(tmp);
    ASSERT_TRUE(bool(_writer));

    KnobColor* multiply = dynamic_cast<KnobColor*>(_grade->getKnobByName("multiply").get());
    ASSERT_TRUE(multiply != NULL);
    const double before = multiply->getValue(0);

    const std::string script = "param = " + getApp()->getAppIDString() + ".getNode(\"" + _grade->getScriptName() + "\").getParam(\"multiply\")\n"
                                                                                                                   "try:\n"
                                                                                                                   "    param.setValue(1.5, 0)\n"
                                                                                                                   "    renderIsolationRefusal = ''\n"
                                                                                                                   "except RuntimeError as e:\n"
                                                                                                                   "    renderIsolationRefusal = str(e)\n"
                                                                                                                   "assert 'multiply while a render reads it' in renderIsolationRefusal, renderIsolationRefusal\n"
                                                                                                                   "try:\n"
                                                                                                                   "    param.setExpression('1.5', False, 0)\n"
                                                                                                                   "    renderIsolationRefusal = ''\n"
                                                                                                                   "except RuntimeError as e:\n"
                                                                                                                   "    renderIsolationRefusal = str(e)\n"
                                                                                                                   "assert 'multiply while a render reads it' in renderIsolationRefusal, renderIsolationRefusal\n";
    std::atomic<bool> scriptPassed { false };
    std::string error;
    const std::function<void()> edit = [&script, &scriptPassed, &error]() {
        std::string output;
        scriptPassed = NATRON_NAMESPACE::NATRON_PYTHON_NAMESPACE::interpretPythonScript(script, &error, &output);
    };
    bool actionRan = false;
    const int finishedCode = renderWithActionAtFrame(edit, eActionThreadOwn, &actionRan);

    ASSERT_TRUE(actionRan) << "frame " << kActionFrame << " was never reported";
    EXPECT_TRUE(scriptPassed.load()) << error;
    EXPECT_DOUBLE_EQ(before, multiply->getValue(0));
    EXPECT_TRUE(multiply->getExpression(0).empty()) << multiply->getExpression(0);
    EXPECT_EQ(0, finishedCode);
}

// A write a render's own before-frame callback makes goes through: the callback is part of the render.
TEST_F(RenderIsolation, BeforeFrameCallbackWritesUpstream)
{
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    buildGraph(tmp);
    ASSERT_TRUE(bool(_writer));

    KnobColor* multiply = dynamic_cast<KnobColor*>(_grade->getKnobByName("multiply").get());
    ASSERT_TRUE(multiply != NULL);

    const std::string define = "renderIsolationCallbackErrors = []\n"
                               "def renderIsolationBeforeFrame(frame, thisNode, app):\n"
                               "    try:\n"
                               "        app.getNode(\""
        + _grade->getScriptName() + "\").getParam(\"multiply\").setValue(1.25, 0)\n"
                                    "    except Exception as e:\n"
                                    "        renderIsolationCallbackErrors.append(str(e))\n";
    std::string error, output;
    ASSERT_TRUE(NATRON_NAMESPACE::NATRON_PYTHON_NAMESPACE::interpretPythonScript(define, &error, &output)) << error;
    KnobString* beforeFrame = dynamic_cast<KnobString*>(_writer->getKnobByName("beforeFrameRender").get());
    ASSERT_TRUE(beforeFrame != NULL);
    beforeFrame->setValue(std::string("renderIsolationBeforeFrame"));

    bool actionRan = false;
    EXPECT_EQ(0, renderWithActionAtFrame([]() { }, eActionThreadOwn, &actionRan));
    beforeFrame->setValue(std::string());

    EXPECT_DOUBLE_EQ(1.25, multiply->getValue(0));
    ASSERT_TRUE(NATRON_NAMESPACE::NATRON_PYTHON_NAMESPACE::interpretPythonScript("assert renderIsolationCallbackErrors == [], renderIsolationCallbackErrors\n", &error, &output)) << error;
}

// A write to a node the render does not read goes through while it runs.
TEST_F(RenderIsolation, EditOutsideTheRenderGoesThrough)
{
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    buildGraph(tmp);
    ASSERT_TRUE(bool(_writer));

    NodePtr loose = createNode(QString::fromUtf8(PLUGINID_NATRON_GRADE));
    ASSERT_TRUE(bool(loose));
    KnobColor* looseMultiply = dynamic_cast<KnobColor*>(loose->getKnobByName("multiply").get());
    ASSERT_TRUE(looseMultiply != NULL);

    std::atomic<int> returnCode { -1 };
    const std::function<void()> edit = [looseMultiply, &returnCode]() {
        returnCode = (int)looseMultiply->setValue(1.5, ViewSpec::all(), 0, eValueChangedReasonUserEdited, NULL);
    };
    bool actionRan = false;
    const int finishedCode = renderWithActionAtFrame(edit, eActionThreadOwn, &actionRan);

    ASSERT_TRUE(actionRan) << "frame " << kActionFrame << " was never reported";
    EXPECT_NE((int)KnobHelper::eValueChangedReturnCodeNothingChanged, returnCode.load());
    EXPECT_DOUBLE_EQ(1.5, looseMultiply->getValue(0));
    EXPECT_EQ(0, finishedCode);
}

// Changing the inputs of a node a render reads, from C++, is refused without an exception and
// changes nothing; from Python it raises a RuntimeError. The render runs to its end.
TEST_F(RenderIsolation, InputEditUpstreamIsRefusedDuringWriteRender)
{
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    buildGraph(tmp);
    ASSERT_TRUE(bool(_writer));
    NodePtr loose = createNode(QString::fromUtf8(kCheckerBoardPluginID));
    ASSERT_TRUE(bool(loose));
    // Connecting to an input that is already connected changes nothing and is turned down before
    // any refusal, so the connections are tried on an input left free.
    int freeInput = -1;
    for (int i = 0; i < _grade->getNInputs(); ++i) {
        if (!_grade->getInput(i)) {
            freeInput = i;
            break;
        }
    }
    ASSERT_GE(freeInput, 0) << "the Grade has no free input";
    const Node::CanConnectInputReturnValue canConnect = _grade->canConnectInput(loose, freeInput);
    ASSERT_TRUE((canConnect == Node::eCanConnectInput_ok) || (canConnect == Node::eCanConnectInput_differentFPS) || (canConnect == Node::eCanConnectInput_differentPars)) << canConnect;

    const std::string script = "grade = " + getApp()->getAppIDString() + ".getNode(\"" + _grade->getScriptName() + "\")\n"
                                                                                                                   "loose = "
        + getApp()->getAppIDString() + ".getNode(\"" + loose->getScriptName() + "\")\n"
                                                                                "try:\n"
                                                                                "    grade.connectInput("
        + std::to_string(freeInput) + ", loose)\n"
                                      "    renderIsolationRefusal = ''\n"
                                      "except RuntimeError as e:\n"
                                      "    renderIsolationRefusal = str(e)\n"
                                      "assert 'the inputs of' in renderIsolationRefusal, renderIsolationRefusal\n"
                                      "try:\n"
                                      "    grade.disconnectInput(0)\n"
                                      "    renderIsolationRefusal = ''\n"
                                      "except RuntimeError as e:\n"
                                      "    renderIsolationRefusal = str(e)\n"
                                      "assert 'the inputs of' in renderIsolationRefusal, renderIsolationRefusal\n";
    NodePtr grade = _grade;
    bool scriptPassed = false;
    std::string error;
    bool threw = false;
    bool connected = true;
    bool replaced = true;
    int disconnected = 0;
    NodePtr inputAfterEdits;
    NodePtr freeInputAfterEdits;
    const std::function<void()> edit = [&]() {
        std::string output;
        scriptPassed = NATRON_NAMESPACE::NATRON_PYTHON_NAMESPACE::interpretPythonScript(script, &error, &output);
        try {
            connected = grade->connectInput(loose, freeInput);
            replaced = grade->replaceInput(loose, 0);
            grade->switchInput0And1();
            disconnected = grade->disconnectInput(0);
        } catch (...) {
            threw = true;
        }
        inputAfterEdits = grade->getInput(0);
        freeInputAfterEdits = grade->getInput(freeInput);
    };
    bool actionRan = false;
    const int finishedCode = renderWithActionAtFrame(edit, eActionThreadMain, &actionRan);

    ASSERT_TRUE(actionRan) << "frame " << kActionFrame << " was never reported";
    EXPECT_TRUE(scriptPassed) << error;
    EXPECT_FALSE(threw);
    EXPECT_FALSE(connected);
    EXPECT_FALSE(replaced);
    EXPECT_EQ(-1, disconnected);
    EXPECT_TRUE(inputAfterEdits == _source);
    EXPECT_FALSE(freeInputAfterEdits);
    EXPECT_TRUE(_grade->getInput(0) == _source);
    EXPECT_EQ(0, finishedCode);

    // Once the render has returned, nothing reads the Grade any more.
    EXPECT_TRUE(_grade->replaceInput(loose, 0));
    EXPECT_TRUE(_grade->getInput(0) == loose);
}

// A render reads the project's parameters (format, frame rate and the like): a write to one while
// it runs is refused.
TEST_F(RenderIsolation, ProjectParamWriteIsRefusedDuringWriteRender)
{
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    buildGraph(tmp);
    ASSERT_TRUE(bool(_writer));

    KnobDouble* frameRate = dynamic_cast<KnobDouble*>(getApp()->getProject()->getKnobByName("frameRate").get());
    ASSERT_TRUE(frameRate != NULL);
    const double before = frameRate->getValue(0);
    const double changed = before + 1.;

    std::atomic<int> returnCode { -1 };
    const std::function<void()> edit = [frameRate, changed, &returnCode]() {
        returnCode = (int)frameRate->setValue(changed, ViewSpec::all(), 0, eValueChangedReasonUserEdited, NULL);
    };
    bool actionRan = false;
    const int finishedCode = renderWithActionAtFrame(edit, eActionThreadOwn, &actionRan);

    ASSERT_TRUE(actionRan) << "frame " << kActionFrame << " was never reported";
    EXPECT_EQ((int)KnobHelper::eValueChangedReturnCodeNothingChanged, returnCode.load());
    EXPECT_DOUBLE_EQ(before, frameRate->getValue(0));
    EXPECT_EQ(0, finishedCode);

    frameRate->setValue(changed, ViewSpec::all(), 0, eValueChangedReasonUserEdited, NULL);
    EXPECT_DOUBLE_EQ(changed, frameRate->getValue(0));
}

// The project knobs a save rewrites are not read by renders: they take writes while a render reads
// the project, whereas a knob a render does read, the frame rate, is still refused.
TEST_F(RenderIsolation, ProjectSaveBookkeepingIsNotRefusedDuringWriteRender)
{
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    buildGraph(tmp);
    ASSERT_TRUE(bool(_writer));

    const char* const bookkeeping[] = { "lastSaveDate", "lastAuthor", "softwareVersion", "projectName" };
    const std::size_t nBookkeeping = sizeof(bookkeeping) / sizeof(bookkeeping[0]);
    std::vector<KnobString*> knobs;
    for (std::size_t i = 0; i < nBookkeeping; ++i) {
        KnobString* knob = dynamic_cast<KnobString*>(getApp()->getProject()->getKnobByName(bookkeeping[i]).get());
        ASSERT_TRUE(knob != NULL) << bookkeeping[i];
        EXPECT_FALSE(knob->isReadByRenders()) << bookkeeping[i];
        knobs.push_back(knob);
    }
    KnobDouble* frameRate = dynamic_cast<KnobDouble*>(getApp()->getProject()->getKnobByName("frameRate").get());
    ASSERT_TRUE(frameRate != NULL);
    EXPECT_TRUE(frameRate->isReadByRenders());
    const double rateBefore = frameRate->getValue(0);

    std::vector<int> codes(nBookkeeping, -1);
    std::atomic<int> rateCode { -1 };
    const std::function<void()> edit = [&]() {
        for (std::size_t i = 0; i < nBookkeeping; ++i) {
            codes[i] = (int)knobs[i]->setValue(std::string("saved"), ViewSpec::all(), 0, eValueChangedReasonUserEdited, NULL);
        }
        rateCode = (int)frameRate->setValue(rateBefore + 1., ViewSpec::all(), 0, eValueChangedReasonUserEdited, NULL);
    };
    bool actionRan = false;
    const int finishedCode = renderWithActionAtFrame(edit, eActionThreadOwn, &actionRan);

    ASSERT_TRUE(actionRan) << "frame " << kActionFrame << " was never reported";
    for (std::size_t i = 0; i < nBookkeeping; ++i) {
        EXPECT_NE((int)KnobHelper::eValueChangedReturnCodeNothingChanged, codes[i]) << bookkeeping[i];
        EXPECT_EQ(std::string("saved"), knobs[i]->getValue(0)) << bookkeeping[i];
    }
    EXPECT_EQ((int)KnobHelper::eValueChangedReturnCodeNothingChanged, rateCode.load());
    EXPECT_DOUBLE_EQ(rateBefore, frameRate->getValue(0));
    EXPECT_EQ(0, finishedCode);
}

// A parameter of the rendered graph that reads another node's metadata makes the render read that
// node and everything upstream of it, though neither is connected to the Write: a write upstream of
// the metadata source is refused while the render runs.
TEST_F(RenderIsolation, EditUpstreamOfMetadataSourceIsRefusedDuringWriteRender)
{
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    buildGraph(tmp);
    ASSERT_TRUE(bool(_writer));

    // upstream -> metadataSource, outside the Write's inputs.
    NodePtr upstream = createNode(QString::fromUtf8(PLUGINID_NATRON_GRADE));
    ASSERT_TRUE(bool(upstream));
    NodePtr metadataSource = createNode(QString::fromUtf8(PLUGINID_NATRON_GRADE));
    ASSERT_TRUE(bool(metadataSource));
    connectNodes(upstream, metadataSource, 0, true);

    KnobIPtr mix = _grade->getKnobByName("mix");
    ASSERT_TRUE(bool(mix));
    mix->addMetadataDependency(0, metadataSource);
    std::list<NodePtr> sources;
    mix->getMetadataDependencies(0, &sources);
    ASSERT_EQ(1u, sources.size());

    KnobColor* upstreamMultiply = dynamic_cast<KnobColor*>(upstream->getKnobByName("multiply").get());
    ASSERT_TRUE(upstreamMultiply != NULL);
    const double before = upstreamMultiply->getValue(0);
    const double changed = before + 0.5;

    std::atomic<int> returnCode { -1 };
    const std::function<void()> edit = [upstreamMultiply, changed, &returnCode]() {
        returnCode = (int)upstreamMultiply->setValue(changed, ViewSpec::all(), 0, eValueChangedReasonUserEdited, NULL);
    };
    bool actionRan = false;
    const int finishedCode = renderWithActionAtFrame(edit, eActionThreadOwn, &actionRan);

    ASSERT_TRUE(actionRan) << "frame " << kActionFrame << " was never reported";
    EXPECT_EQ((int)KnobHelper::eValueChangedReturnCodeNothingChanged, returnCode.load());
    EXPECT_DOUBLE_EQ(before, upstreamMultiply->getValue(0));
    EXPECT_EQ(0, finishedCode);

    upstreamMultiply->setValue(changed, ViewSpec::all(), 0, eValueChangedReasonUserEdited, NULL);
    EXPECT_DOUBLE_EQ(changed, upstreamMultiply->getValue(0));
}

class TrackingIsolation
    : public BaseTest {
};

// The end of a tracking run that reaches the tracker after a later run has started leaves the later
// run's job running: writes to the tracker are still refused until the later run's own end. The
// tracker has no tracks, so a run's end solves nothing and ends its job at once, without an event
// loop.
TEST_F(TrackingIsolation, StaleRunEndLeavesTheLaterRunsJob)
{
    NodePtr tracker = createNode(QString::fromUtf8(PLUGINID_NATRON_TRACKER));
    ASSERT_TRUE(bool(tracker));
    TrackerContextPtr context = tracker->getTrackerContext();
    ASSERT_TRUE(bool(context));
    KnobDouble* maxError = dynamic_cast<KnobDouble*>(tracker->getKnobByName("maxError").get());
    ASSERT_TRUE(maxError != NULL);
    const double before = maxError->getValue(0);
    const double changed = before + 0.5;

    const quint64 firstRun = context->startTrackingJob();
    const quint64 laterRun = context->startTrackingJob();
    ASSERT_NE(firstRun, laterRun);
    ASSERT_TRUE(context->getRunningTrackingJob() != NULL);

    context->onSchedulerRunEnded(firstRun);
    EXPECT_TRUE(context->getRunningTrackingJob() != NULL);
    EXPECT_EQ(KnobHelper::eValueChangedReturnCodeNothingChanged,
              maxError->setValue(changed, ViewSpec::all(), 0, eValueChangedReasonUserEdited, NULL));
    EXPECT_DOUBLE_EQ(before, maxError->getValue(0));

    context->onSchedulerRunEnded(laterRun);
    EXPECT_TRUE(context->getRunningTrackingJob() == NULL);
    maxError->setValue(changed, ViewSpec::all(), 0, eValueChangedReasonUserEdited, NULL);
    EXPECT_DOUBLE_EQ(changed, maxError->getValue(0));
}

// A tracking run its scheduler refuses to start, here because the tracker's thread has quit for
// good, ends its job at once and reports trackingJobFinished, rather than leaving the tracker
// refusing every write.
TEST_F(TrackingIsolation, RefusedTrackStartLeavesNoJob)
{
    NodePtr source = createNode(QString::fromUtf8(kCheckerBoardPluginID));
    ASSERT_TRUE(bool(source));
    NodePtr tracker = createNode(QString::fromUtf8(PLUGINID_NATRON_TRACKER));
    ASSERT_TRUE(bool(tracker));
    connectNodes(source, tracker, 0, true);
    TrackerContextPtr context = tracker->getTrackerContext();
    ASSERT_TRUE(bool(context));
    TrackMarkerPtr marker = context->createMarker();
    ASSERT_TRUE(bool(marker));
    marker->getCenterKnob()->setValue(32., ViewSpec::all(), 0);
    marker->getCenterKnob()->setValue(32., ViewSpec::all(), 1);
    std::list<TrackMarkerPtr> markers;
    markers.push_back(marker);

    int jobsFinished = 0;
    QObject receiver;
    QObject::connect(context.get(), &TrackerContext::trackingJobFinished, &receiver, [&jobsFinished]() {
        ++jobsFinished;
    });

    // A first run starts the scheduler thread, which can only quit once it runs.
    context->trackMarkers(markers, 1, 3, 1, NULL);
    for (int i = 0; i < 3000 && jobsFinished == 0; ++i) {
        QCoreApplication::processEvents();
        QThread::msleep(10);
    }
    ASSERT_EQ(1, jobsFinished) << "the first tracking run did not finish in time";
    ASSERT_TRUE(context->getRunningTrackingJob() == NULL);

    context->quitTrackerThread_blocking(false);
    context->trackMarkers(markers, 1, 3, 1, NULL);
    EXPECT_TRUE(context->getRunningTrackingJob() == NULL);
    EXPECT_EQ(2, jobsFinished);

    KnobDouble* maxError = dynamic_cast<KnobDouble*>(tracker->getKnobByName("maxError").get());
    ASSERT_TRUE(maxError != NULL);
    const double changed = maxError->getValue(0) + 0.5;
    maxError->setValue(changed, ViewSpec::all(), 0, eValueChangedReasonUserEdited, NULL);
    EXPECT_DOUBLE_EQ(changed, maxError->getValue(0));
}

// Deactivating a node upstream of a Write while it renders aborts the render.
TEST_F(RenderIsolation, DeactivatingUpstreamAbortsWriteRender)
{
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    buildGraph(tmp);
    ASSERT_TRUE(bool(_writer));

    NodePtr grade = _grade;
    bool actionRan = false;
    const std::function<void()> deactivate = [grade]() {
        grade->deactivate(std::list<NodePtr>(), true, false, true, false);
    };
    const int finishedCode = renderWithActionAtFrame(deactivate, eActionThreadMain, &actionRan);

    ASSERT_TRUE(actionRan) << "frame " << kActionFrame << " was never reported";
    EXPECT_FALSE(grade->isActivated());
    EXPECT_EQ(1, finishedCode);
}

// A foreground render returns only once every frame is written, as the modal dialog in the GUI
// relies on: nothing can edit the graph while the render reads it.
TEST_F(RenderIsolation, ForegroundRenderWritesEveryFrameBeforeReturning)
{
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    buildGraph(tmp);
    ASSERT_TRUE(bool(_writer));
    OutputEffectInstance* writerEffect = dynamic_cast<OutputEffectInstance*>(_writer->getEffectInstance().get());
    ASSERT_TRUE(writerEffect != NULL);

    std::list<AppInstance::RenderWork> works;
    works.push_back(AppInstance::RenderWork(writerEffect, kFirstFrame, kLastFrame, 1, false));
    getApp()->renderForeground(works);

    EXPECT_FALSE(getApp()->isRenderActiveOrQueued(writerEffect));
    for (int frame = kFirstFrame; frame <= kLastFrame; ++frame) {
        EXPECT_TRUE(QFile::exists(frameFile(frame))) << "frame " << frame << " was not written";
    }
}

// Lowering the parallel-render cap below the number of frames in flight mid-render lets those frames end and
// admits the rest one at a time.
TEST_F(RenderIsolation, LoweringParallelRendersMidRenderFinishes)
{
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    buildGraph(tmp);
    ASSERT_TRUE(bool(_writer));

    struct ParallelRendersScope {
        int saved;

        ParallelRendersScope()
            : saved(appPTR->getCurrentSettings()->getNumberOfParallelRenders())
        {
            appPTR->getCurrentSettings()->setNumberOfParallelRenders(4);
        }

        ~ParallelRendersScope()
        {
            appPTR->getCurrentSettings()->setNumberOfParallelRenders(saved);
        }
    } parallelRenders;

    // With a single pool thread admission never has a second frame in flight and the cap never bites.
    struct PoolThreadsScope {
        int saved;

        PoolThreadsScope()
            : saved(QThreadPool::globalInstance()->maxThreadCount())
        {
            if (saved < 2) {
                QThreadPool::globalInstance()->setMaxThreadCount(2);
            }
        }

        ~PoolThreadsScope()
        {
            QThreadPool::globalInstance()->setMaxThreadCount(saved);
        }
    } poolThreads;

    OutputEffectInstance* writerEffect = dynamic_cast<OutputEffectInstance*>(_writer->getEffectInstance().get());
    ASSERT_TRUE(writerEffect != NULL);
    RenderEnginePtr engine = writerEffect->getRenderEngine();

    std::atomic<int> capSeenByAction { -1 };
    std::atomic<int> framesSeenByAction { -1 };
    const std::function<void()> lowerCap = [&capSeenByAction, &framesSeenByAction, engine]() {
        // Read as is: the scheduler thread, which admits the frames, is blocked on this action.
        const int nFrames = engine->getNFramesInFlight();
        framesSeenByAction = nFrames;
        appPTR->getCurrentSettings()->setNumberOfParallelRenders(1);
        capSeenByAction = appPTR->getCurrentSettings()->getNumberOfParallelRenders();
    };
    bool actionRan = false;
    // Frames render fast enough that a fixed frame often has no second frame in flight yet.
    const std::function<bool()> secondFrameInFlight = [engine]() { return engine->getNFramesInFlight() > 1; };
    const int finishedCode = renderWithActionAtFrame(lowerCap, eActionThreadOwn, &actionRan, kDefaultRenderDeadline, NULL, secondFrameInFlight);

    ASSERT_TRUE(actionRan) << "no frame from " << kActionFrame << " to " << (kLastFrame - 1) << " was reported with more than one frame in flight";
    EXPECT_GT(framesSeenByAction.load(), 1) << "only " << framesSeenByAction.load() << " frame(s) in flight when the cap was lowered, so the cap was never above what was running";
    EXPECT_EQ(1, capSeenByAction.load()) << "the Settings write was refused mid-render";
    EXPECT_EQ(0, finishedCode);
    for (int frame = kFirstFrame; frame <= kLastFrame; ++frame) {
        EXPECT_TRUE(QFile::exists(frameFile(frame))) << "frame " << frame << " was not written";
    }
}

// The refused-edit render, repeated under the task-graph scheduler with fewer parallel renders allowed than pool
// threads: frames ending together then race to admit the next ones, which is where a render that strands its
// remaining frames would come from. Each render has a deadline, so a stall fails here rather than at the
// ctest timeout.
TEST_F(RenderIsolation, RefusedEditRenderStress)
{
    QTemporaryDir firstDir;
    ASSERT_TRUE(firstDir.isValid());
    buildGraph(firstDir);
    ASSERT_TRUE(bool(_writer));

    struct StressScope {
        int savedPoolThreads;
        int savedParallelRenders;

        StressScope()
            : savedPoolThreads(QThreadPool::globalInstance()->maxThreadCount())
            , savedParallelRenders(appPTR->getCurrentSettings()->getNumberOfParallelRenders())
        {
            // Room for more frames in flight than the caps below allow, whatever the runner's core count.
            QThreadPool::globalInstance()->setMaxThreadCount(std::max(6, savedPoolThreads));
        }

        ~StressScope()
        {
            appPTR->getCurrentSettings()->setNumberOfParallelRenders(savedParallelRenders);
            QThreadPool::globalInstance()->setMaxThreadCount(savedPoolThreads);
        }
    } stress;

    KnobColor* multiply = dynamic_cast<KnobColor*>(_grade->getKnobByName("multiply").get());
    ASSERT_TRUE(multiply != NULL);
    const double before = multiply->getValue(0);
    std::atomic<int> returnCode { -1 };
    const std::function<void()> edit = [multiply, before, &returnCode]() {
        returnCode = (int)multiply->setValue(before + 1., ViewSpec::all(), 0, eValueChangedReasonUserEdited, NULL);
    };

    // Every round runs, however slow the runner; the budget only ends the loop early once enough rounds are done.
    const int kRounds = 40;
    const int kMinRounds = 5;
    const std::chrono::milliseconds kRenderDeadline = kDefaultRenderDeadline;
    const std::chrono::minutes kLoopBudget(5);
    const std::chrono::steady_clock::time_point loopStart = std::chrono::steady_clock::now();
    int rounds = 0;
    int roundsWithConcurrentFrames = 0;
    for (; rounds < kRounds; ++rounds) {
        if ((rounds >= kMinRounds) && (std::chrono::steady_clock::now() - loopStart > kLoopBudget)) {
            break;
        }
        QTemporaryDir tmp;
        ASSERT_TRUE(tmp.isValid());
        setPattern(tmp);
        appPTR->getCurrentSettings()->setNumberOfParallelRenders(2 + (rounds % 3));
        returnCode = -1;

        bool actionRan = false;
        int peakFrames = 0;
        const int finishedCode = renderWithActionAtFrame(edit, eActionThreadOwn, &actionRan, kRenderDeadline, &peakFrames);

        ASSERT_NE(kRenderTimedOut, finishedCode) << "render " << rounds << " stalled for " << kRenderDeadline.count() << " ms";
        ASSERT_TRUE(actionRan) << "render " << rounds << ": frame " << kActionFrame << " was never reported";
        ASSERT_EQ((int)KnobHelper::eValueChangedReturnCodeNothingChanged, returnCode.load()) << "render " << rounds;
        ASSERT_EQ(0, finishedCode) << "render " << rounds;
        for (int frame = kFirstFrame; frame <= kLastFrame; ++frame) {
            ASSERT_TRUE(QFile::exists(frameFile(frame))) << "render " << rounds << ": frame " << frame << " was not written";
        }
        if (peakFrames > 1) {
            ++roundsWithConcurrentFrames;
        }
    }
    EXPECT_DOUBLE_EQ(before, multiply->getValue(0));
    EXPECT_GE(rounds, kMinRounds);
    EXPECT_GT(roundsWithConcurrentFrames * 2, rounds)
        << "only " << roundsWithConcurrentFrames << " of " << rounds << " renders had more than one frame in flight at once, so the admission race was not exercised";
}

// Restarting a background render reuses the project file saved when it was submitted, which outlives
// the render process and goes only once released.
TEST_F(RenderIsolation, BackgroundRestartReusesSubmittedProjectFile)
{
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    buildGraph(tmp);
    ASSERT_TRUE(bool(_writer));
    OutputEffectInstance* writerEffect = dynamic_cast<OutputEffectInstance*>(_writer->getEffectInstance().get());
    ASSERT_TRUE(writerEffect != NULL);

    QString savePath;
    ASSERT_TRUE(getApp()->getProject()->saveForRenderProcess(&savePath));
    ASSERT_TRUE(QFile::exists(savePath));

    // Without this the restart would launch the test executable as a render process.
    ProcessHandler::setLaunchDisabledForTesting(true);
    const bool restarted = getApp()->restartBackgroundRender(AppInstance::RenderWork(writerEffect, kFirstFrame, kLastFrame, 1, false), savePath);
    ProcessHandlerPtr process = getApp()->getRenderProcess(writerEffect);
    ProcessHandler::setLaunchDisabledForTesting(false);

    ASSERT_TRUE(restarted);
    ASSERT_TRUE(bool(process));
    EXPECT_EQ(savePath, process->getProjectPath());
    EXPECT_TRUE(getApp()->isRenderActiveOrQueued(writerEffect));

    Q_EMIT process->processFinished(0);
    EXPECT_FALSE(getApp()->isRenderActiveOrQueued(writerEffect));
    EXPECT_TRUE(QFile::exists(savePath)) << "the file must survive the process, so the task can restart again";

    getApp()->releaseRenderSaveFile(savePath);
    EXPECT_FALSE(QFile::exists(savePath));
}

// A restart from a project file that is gone fails instead of rendering the live project.
TEST_F(RenderIsolation, BackgroundRestartWithoutProjectFileFails)
{
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    buildGraph(tmp);
    ASSERT_TRUE(bool(_writer));
    OutputEffectInstance* writerEffect = dynamic_cast<OutputEffectInstance*>(_writer->getEffectInstance().get());
    ASSERT_TRUE(writerEffect != NULL);

    const QString missing = tmp.path() + QString::fromUtf8("/missing.ntp");
    EXPECT_FALSE(getApp()->restartBackgroundRender(AppInstance::RenderWork(writerEffect, kFirstFrame, kLastFrame, 1, false), missing));
    EXPECT_FALSE(getApp()->isRenderActiveOrQueued(writerEffect));
}

// A render process that fails to start never finishes, so it must leave the queue for the render
// queued behind it to start; a failure from a handler already retired leaves the later render alone.
TEST_F(RenderIsolation, FailedRenderProcessStartStartsTheQueuedRender)
{
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    buildGraph(tmp);
    ASSERT_TRUE(bool(_writer));
    OutputEffectInstance* writerEffect = dynamic_cast<OutputEffectInstance*>(_writer->getEffectInstance().get());
    ASSERT_TRUE(writerEffect != NULL);

    QString savePath;
    ASSERT_TRUE(getApp()->getProject()->saveForRenderProcess(&savePath));

    struct QueueScope {
        bool savedQueuing;

        QueueScope()
            : savedQueuing(appPTR->getCurrentSettings()->isRenderQueuingEnabled())
        {
            appPTR->getCurrentSettings()->setRenderQueuingEnabled(true);
            // Without this the renders would launch the test executable as render processes.
            ProcessHandler::setLaunchDisabledForTesting(true);
        }

        ~QueueScope()
        {
            ProcessHandler::setLaunchDisabledForTesting(false);
            appPTR->getCurrentSettings()->setRenderQueuingEnabled(savedQueuing);
        }
    } queueScope;

    const AppInstance::RenderWork work(writerEffect, kFirstFrame, kLastFrame, 1, false);
    ASSERT_TRUE(getApp()->restartBackgroundRender(work, savePath));
    const ProcessHandlerPtr first = getApp()->getRenderProcess(writerEffect);
    ASSERT_TRUE(bool(first));
    ASSERT_TRUE(getApp()->restartBackgroundRender(work, savePath));
    ASSERT_EQ(first, getApp()->getRenderProcess(writerEffect)) << "a separate-process render waits for the running one";

    first->onProcessError(QProcess::FailedToStart);
    EXPECT_TRUE(first->failedToStart());
    EXPECT_EQ(first, getApp()->getRenderProcess(writerEffect)) << "the handler still emitting must not be retired";

    QCoreApplication::processEvents();
    const ProcessHandlerPtr second = getApp()->getRenderProcess(writerEffect);
    ASSERT_TRUE(bool(second));
    EXPECT_NE(first, second);

    first->onProcessError(QProcess::FailedToStart);
    QCoreApplication::processEvents();
    EXPECT_EQ(second, getApp()->getRenderProcess(writerEffect)) << "a stale failure must not retire the later render";

    // Only an active render is retired by its process finishing, so this also shows the queued
    // render was started rather than left waiting.
    Q_EMIT second->processFinished(0);
    EXPECT_FALSE(getApp()->isRenderActiveOrQueued(writerEffect));

    getApp()->releaseRenderSaveFile(savePath);
}

// The render process resolves the Write from the project root, so a Write inside a group must be
// named by its group-qualified name.
TEST_F(RenderIsolation, BackgroundRenderNamesAGroupedWriterByItsQualifiedName)
{
    expectBackgroundRenderNamesGroupedWriter(1);
}

TEST_F(RenderIsolation, BackgroundRenderNamesAWriterTwoGroupsDownByItsQualifiedName)
{
    expectBackgroundRenderNamesGroupedWriter(2);
}

TEST_F(RenderIsolation, BackgroundRenderNamesARootWriterByItsScriptName)
{
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    buildGraph(tmp);
    ASSERT_TRUE(bool(_writer));

    const QString log = backgroundRenderLog();
    const QString expected = QString::fromUtf8(" -w %1 ").arg(QString::fromStdString(_writer->getScriptName_mt_safe()));
    EXPECT_TRUE(log.contains(expected)) << "expected \"" << expected.toStdString() << "\" in: " << log.toStdString();
}

TEST_F(RenderIsolation, CommandLineRendersAGroupedWriterWithItsOwnFile)
{
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    buildGroupedGraph(tmp, 1);
    ASSERT_TRUE(bool(_writer));

    renderThroughCommandLine(expectedQualifiedWriterName(), QString(), 1, 3);
    for (int frame = 1; frame <= 3; ++frame) {
        EXPECT_TRUE(QFile::exists(frameFile(frame))) << "frame " << frame << " was not written";
    }
}

// The file override lands on the resolved Write, not on a root Write that has the same script name.
TEST_F(RenderIsolation, CommandLineRendersAWriterTwoGroupsDownWithAFileOverride)
{
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    buildGroupedGraph(tmp, 2);
    ASSERT_TRUE(bool(_writer));
    const std::string ownPattern = _pattern;

    CreateNodeArgs decoyArgs(PLUGINID_NATRON_WRITE, getApp()->getProject());
    decoyArgs.setProperty<int>(kCreateNodeArgsPropPluginVersion, PLUGIN_MAJOR_NATRON_WRITE, 0);
    decoyArgs.setProperty<bool>(kCreateNodeArgsPropAutoConnect, false);
    NodePtr decoy = getApp()->createNode(decoyArgs);
    ASSERT_TRUE(decoy != nullptr);
    if (decoy->getScriptName_mt_safe() != _writer->getScriptName_mt_safe()) {
        decoy->setScriptName(_writer->getScriptName_mt_safe());
    }
    ASSERT_EQ(_writer->getScriptName_mt_safe(), decoy->getScriptName_mt_safe());
    const std::string decoyPattern = (tmp.path() + QString::fromUtf8("/decoy.####.exr")).toStdString();
    decoy->setOutputFilesForWriter(decoyPattern);

    const QString overridePattern = tmp.path() + QString::fromUtf8("/override.####.exr");
    renderThroughCommandLine(expectedQualifiedWriterName(), overridePattern, 1, 3);

    KnobOutputFile* knob = dynamic_cast<KnobOutputFile*>(_writer->getKnobByName("filename").get());
    ASSERT_TRUE(knob != NULL);
    EXPECT_EQ(overridePattern.toStdString(), knob->getValue());
    for (int frame = 1; frame <= 3; ++frame) {
        EXPECT_FALSE(QFile::exists(frameFile(frame))) << "frame " << frame << " was written to the Write's own file";
    }
    _pattern = overridePattern.toStdString();
    for (int frame = 1; frame <= 3; ++frame) {
        EXPECT_TRUE(QFile::exists(frameFile(frame))) << "frame " << frame << " was not written to the override";
    }
    _pattern = ownPattern;

    KnobOutputFile* decoyKnob = dynamic_cast<KnobOutputFile*>(decoy->getKnobByName("filename").get());
    ASSERT_TRUE(decoyKnob != NULL);
    EXPECT_EQ(decoyPattern, decoyKnob->getValue()) << "the override reached the root Write of the same script name";
}

TEST_F(RenderIsolation, CommandLineRejectsAGroupAndAMissingWriterName)
{
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    buildGroupedGraph(tmp, 2);
    ASSERT_TRUE(bool(_writer));

    const std::string groupName = _groups.front()->getScriptName_mt_safe() + "." + _groups.back()->getScriptName_mt_safe();
    const std::string groupRejection = commandLineRejection(groupName);
    EXPECT_NE(std::string::npos, groupRejection.find("is not an output node")) << groupRejection;

    const std::string missingRejection = commandLineRejection(groupName + ".NoSuchWrite");
    EXPECT_NE(std::string::npos, missingRejection.find("does not belong to the project file")) << missingRejection;

    const std::string unqualifiedRejection = commandLineRejection(_writer->getScriptName_mt_safe());
    EXPECT_NE(std::string::npos, unqualifiedRejection.find("does not belong to the project file")) << unqualifiedRejection;
}
