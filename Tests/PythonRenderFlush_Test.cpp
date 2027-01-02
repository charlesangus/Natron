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
#include <cstdlib>
#include <functional>
#include <iostream>
#include <list>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include <gtest/gtest.h>

#include <QFile>
#include <QFileInfo>
#include <QString>
#include <QTemporaryDir>
#include <QThread>

#include "BaseTest.h"
#include "ImageFileTestUtils.h"

#include "Engine/AbortWatchdog.h"
#include "Engine/AppInstance.h"
#include "Engine/AppManager.h"
#include "Engine/BlockingBackgroundRender.h"
#include "Engine/EffectInstance.h"
#include "Engine/Format.h"
#include "Engine/KnobTypes.h"
#include "Engine/LogEntry.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Generator/Constant.h"
#include "Engine/OutputEffectInstance.h"
#include "Engine/Project.h"
#include "Engine/TLSHolder.h"
#include "Engine/ViewIdx.h"

NATRON_NAMESPACE_USING

namespace {
const int kGuardSeconds = 30;
// Long enough that a render started at once begins while the holder still holds the node.
const int kHoldMs = 30;
const int kRepeats = 20;
const int kBackgroundFrames = 8;

bool
waitUntil(const std::function<bool()>& done)
{
    const std::chrono::steady_clock::time_point deadline = std::chrono::steady_clock::now() + std::chrono::seconds(kGuardSeconds);
    while (!done()) {
        if (std::chrono::steady_clock::now() > deadline) {
            return false;
        }
        QThread::msleep(1);
    }

    return true;
}

// Aborts the run when a render never returns, so a hang reports itself instead of stalling until
// the ctest timeout.
class RenderWatchdog {
public:
    RenderWatchdog()
        : _mutex()
        , _cond()
        , _done(false)
        , _thread([this]() {
            std::unique_lock<std::mutex> lock(_mutex);
            if (!_cond.wait_for(lock, std::chrono::seconds(kGuardSeconds), [this]() { return _done; })) {
                std::cerr << "a render started from Python did not return within " << kGuardSeconds << " s" << std::endl;
                std::abort();
            }
        })
    {
    }

    ~RenderWatchdog()
    {
        {
            std::lock_guard<std::mutex> lock(_mutex);
            _done = true;
        }
        _cond.notify_all();
        _thread.join();
    }

private:
    std::mutex _mutex;
    std::condition_variable _cond;
    bool _done;
    std::thread _thread;
};

// Stands in for a render on another thread, such as a viewer's that ignores its abort: it holds
// the node from construction until release(), or until releaseAfterMs when that is positive.
// Its end, on that thread, queues the node's dequeue to the main thread's event loop, as a real
// render's does.
class RenderHolder {
public:
    RenderHolder(const NodePtr& node,
                 int releaseAfterMs)
        : _mutex()
        , _cond()
        , _holding(false)
        , _released(false)
        , _thread()
    {
        _thread = std::thread([this, node, releaseAfterMs]() {
            {
                RenderingFlagSetter flag(node);
                std::unique_lock<std::mutex> lock(_mutex);
                _holding = true;
                _cond.notify_all();
                const std::chrono::milliseconds holdFor = (releaseAfterMs > 0) ? std::chrono::milliseconds(releaseAfterMs) : std::chrono::milliseconds(kGuardSeconds * 1000);
                _cond.wait_for(lock, holdFor, [this]() { return _released; });
            }
            appPTR->getAppTLS()->cleanupTLSForThread();
        });
    }

    ~RenderHolder()
    {
        release();
    }

    bool waitHolding()
    {
        std::unique_lock<std::mutex> lock(_mutex);

        return _cond.wait_for(lock, std::chrono::seconds(kGuardSeconds), [this]() { return _holding; });
    }

    void release()
    {
        {
            std::lock_guard<std::mutex> lock(_mutex);
            _released = true;
        }
        _cond.notify_all();
        if (_thread.joinable()) {
            _thread.join();
        }
    }

private:
    std::mutex _mutex;
    std::condition_variable _cond;
    bool _holding;
    bool _released;
    std::thread _thread;
};

KnobChoice*
choiceKnob(const NodePtr& node,
           const std::string& name)
{
    return dynamic_cast<KnobChoice*>(node->getKnobByName(name).get());
}

KnobColor*
colorKnob(const NodePtr& constant)
{
    return dynamic_cast<KnobColor*>(constant->getKnobByName(kConstantParamColor).get());
}
} // namespace

class PythonRenderFlushTest
    : public BaseTest {
protected:
    virtual void SetUp() OVERRIDE
    {
        BaseTest::SetUp();
        appPTR->clearRenderFailedForTesting();
        project()->reset(false, true);
        project()->setAutoSetProjectFormatEnabled(true);
        project()->setOrAddProjectFormat(Format(0, 0, 16, 8, "pythonRenderFlush", 1.));
        ASSERT_TRUE(_dir.isValid());
        // A background application applies writes at once otherwise, and queues nothing.
        EffectInstance::setQueuesWritesDuringBackgroundRendersForTesting(true);

        _constant = createConstant(0.);
        ASSERT_TRUE(bool(_constant));
        _outputPath = _dir.path() + QString::fromUtf8("/flush.exr");
        _writer = createFloatWriter(_outputPath);
        ASSERT_TRUE(bool(_writer));
        connectNodes(_constant, _writer, 0, true);
    }

    virtual void TearDown() OVERRIDE
    {
        EffectInstance::setQueuesWritesDuringBackgroundRendersForTesting(false);
        AbortWatchdog::setTimeoutForTesting(0);
        appPTR->clearRenderFailedForTesting();
        _writer.reset();
        _constant.reset();
        project()->reset(false, true);
        BaseTest::TearDown();
    }

    ProjectPtr project() const
    {
        return getApp()->getProject();
    }

    NodePtr createConstant(double red)
    {
        NodePtr constant = createNode(QString::fromUtf8(PLUGINID_NATRON_CONSTANT), PLUGIN_MAJOR_NATRON_CONSTANT);
        if (!constant) {
            return constant;
        }
        KnobColor* color = colorKnob(constant);
        EXPECT_TRUE(color != NULL);
        if (color) {
            color->setValue(red, ViewSpec::all(), 0, eValueChangedReasonUserEdited, NULL);
            color->setValue(1., ViewSpec::all(), 3, eValueChangedReasonUserEdited, NULL);
        }

        return constant;
    }

    // A Write of unconverted, uncompressed 32-bit floats, so the written red is the rendered one.
    NodePtr createFloatWriter(const QString& path)
    {
        NodePtr writer = createNativeWriter(path.toStdString());
        if (!writer) {
            return writer;
        }
        KnobChoice* bitDepth = choiceKnob(writer, "bitDepth");
        EXPECT_TRUE(bitDepth != NULL);
        if (bitDepth) {
            bitDepth->setValueFromID("32f", 0);
        }
        KnobChoice* compression = choiceKnob(writer, "compression");
        EXPECT_TRUE(compression != NULL);
        if (compression) {
            compression->setValueFromID("none", 0);
        }
        writer->setOutputFilesForWriter(path.toStdString());

        return writer;
    }

    std::string pyNode(const NodePtr& node) const
    {
        return getApp()->getAppIDString() + ".getNode('" + node->getFullyQualifiedName() + "')";
    }

    // Runs app.render() from Python, as a script does, either with a Write or a list of tasks.
    bool renderFromPython(const std::string& arguments,
                          std::string* error)
    {
        std::string output;
        RenderWatchdog watchdog;

        return Natron::Python::interpretPythonScript(getApp()->getAppIDString() + ".render(" + arguments + ")\n", error, &output);
    }

    bool renderWriter(std::string* error)
    {
        return renderFromPython(pyNode(_writer) + ", 1, 1, 1", error);
    }

    bool renderWriterAsTask(std::string* error)
    {
        return renderFromPython("[(" + pyNode(_writer) + ", 1, 1, 1)]", error);
    }

    // A Write of frames 1 to kBackgroundFrames downstream of the Constant, whose slow frames keep
    // its render going while the script's render starts.
    void createSlowBackgroundWriter(OutputEffectInstance** effect)
    {
        NodePtr background = createFloatWriter(_dir.path() + QString::fromUtf8("/background.####.exr"));
        ASSERT_TRUE(bool(background));
        connectNodes(_constant, background, 0, true);
        *effect = dynamic_cast<OutputEffectInstance*>(background->getEffectInstance().get());
        ASSERT_TRUE(*effect != NULL);
        KnobString* beforeFrameRender = dynamic_cast<KnobString*>(background->getKnobByName("beforeFrameRender").get());
        ASSERT_TRUE(beforeFrameRender != NULL);

        std::string error, output;
        ASSERT_TRUE(Natron::Python::interpretPythonScript("import time\n"
                                                          "def pythonRenderFlushSlowFrame(frame, thisNode, app):\n"
                                                          "    time.sleep(0.05)\n",
                                                          &error, &output))
            << error;
        beforeFrameRender->setValue(std::string("pythonRenderFlushSlowFrame"));
    }

    bool errorLogMentions(const NodePtr& node) const
    {
        std::list<LogEntry> entries;
        appPTR->getErrorLog_mt_safe(&entries);
        for (std::list<LogEntry>::const_iterator it = entries.begin(); it != entries.end(); ++it) {
            if (it->message.contains(QString::fromUtf8(node->getFullyQualifiedName().c_str()))) {
                return true;
            }
        }

        return false;
    }

    static bool readRed(const QString& path,
                        float* red)
    {
        std::vector<float> values;
        int width = 0, height = 0;
        std::string error;
        if (!readExrChannel(path.toStdString(), "R", &values, &width, &height, &error) || values.empty()) {
            return false;
        }
        *red = values[0];

        return true;
    }

    NodePtr _constant;
    NodePtr _writer;
    QString _outputPath;
    QTemporaryDir _dir;
};

// Without the flush, the render starts at once and reads the value the node had before the edit,
// as the edit waits for the holder's end to reach an event loop that nothing runs meanwhile.
TEST_F(PythonRenderFlushTest, AValueSetWhileARenderHoldsTheNodeIsRendered)
{
    KnobColor* color = colorKnob(_constant);
    ASSERT_TRUE(color != NULL);

    for (int i = 0; i < kRepeats; ++i) {
        const double red = i + 1.;
        QFile::remove(_outputPath);
        RenderHolder holder(_constant, kHoldMs);
        ASSERT_TRUE(holder.waitHolding());
        color->setValue(red, ViewSpec::all(), 0, eValueChangedReasonUserEdited, NULL);
        ASSERT_TRUE(_constant->hasQueuedActions()) << "iteration " << i;

        std::string error;
        ASSERT_TRUE(renderWriter(&error)) << error;
        holder.release();

        float written = -1.f;
        ASSERT_TRUE(readRed(_outputPath, &written)) << "iteration " << i;
        EXPECT_EQ((float)red, written) << "iteration " << i;
    }
}

// Without the flush, the render follows the input the Write had before the change, which stays
// queued for the same reason as a value.
TEST_F(PythonRenderFlushTest, AnInputChangedWhileARenderHoldsTheWriteIsRendered)
{
    NodePtr other = createConstant(-1.);
    ASSERT_TRUE(bool(other));
    const NodePtr sources[2] = { other, _constant };
    const float reds[2] = { -1.f, 0.f };

    for (int i = 0; i < kRepeats; ++i) {
        const int source = i % 2;
        QFile::remove(_outputPath);
        RenderHolder holder(_writer, kHoldMs);
        ASSERT_TRUE(holder.waitHolding());
        ASSERT_TRUE(_writer->replaceInput(sources[source], 0)) << "iteration " << i;
        ASSERT_TRUE(_writer->hasQueuedActions()) << "iteration " << i;

        std::string error;
        ASSERT_TRUE(renderWriterAsTask(&error)) << error;
        holder.release();

        float written = 1.f;
        ASSERT_TRUE(readRed(_outputPath, &written)) << "iteration " << i;
        EXPECT_EQ(reds[source], written) << "iteration " << i;
    }
}

// A Write's render refuses edits to the nodes it reads rather than queueing them, so the edit is
// queued by a render holding the node before the Write starts.
TEST_F(PythonRenderFlushTest, AWriteRenderingTheNodeInTheBackgroundFinishesAllItsFrames)
{
    OutputEffectInstance* backgroundEffect = NULL;
    ASSERT_NO_FATAL_FAILURE(createSlowBackgroundWriter(&backgroundEffect));
    KnobColor* color = colorKnob(_constant);
    ASSERT_TRUE(color != NULL);

    std::string error;
    bool rendered = false;
    {
        RenderHolder holder(_constant, kHoldMs);
        ASSERT_TRUE(holder.waitHolding());
        color->setValue(2., ViewSpec::all(), 0, eValueChangedReasonUserEdited, NULL);
        ASSERT_TRUE(_constant->hasQueuedActions());
        BlockingBackgroundRender backgroundRender(backgroundEffect);
        std::thread backgroundThread([&backgroundRender]() {
            backgroundRender.blockingRender(false, 1, kBackgroundFrames, 1);
            appPTR->getAppTLS()->cleanupTLSForThread();
        });
        const bool started = waitUntil([backgroundEffect]() { return backgroundEffect->isDoingSequentialRender(); });
        rendered = renderWriter(&error);
        backgroundThread.join();
        EXPECT_TRUE(started);
    }
    ASSERT_TRUE(rendered) << error;

    for (int frame = 1; frame <= kBackgroundFrames; ++frame) {
        const QString path = _dir.path() + QString::fromUtf8("/background.%1.exr").arg(frame, 4, 10, QLatin1Char('0'));
        EXPECT_TRUE(QFileInfo::exists(path)) << path.toStdString();
    }
    float written = -1.f;
    ASSERT_TRUE(readRed(_outputPath, &written));
    EXPECT_EQ(2.f, written);
}

// The holder keeps the node until the render has returned: a render that waited for it with
// nothing to apply would time out and write nothing.
TEST_F(PythonRenderFlushTest, ARenderWithNothingQueuedDoesNotWaitForTheRendersHoldingTheNode)
{
    AbortWatchdog::setTimeoutForTesting(200);
    QFile::remove(_outputPath);
    RenderHolder holder(_constant, 0);
    ASSERT_TRUE(holder.waitHolding());
    ASSERT_FALSE(_constant->hasQueuedActions());

    std::string error;
    EXPECT_TRUE(renderWriter(&error)) << error;
    holder.release();

    float written = -1.f;
    ASSERT_TRUE(readRed(_outputPath, &written));
    EXPECT_EQ(0.f, written);
}

TEST_F(PythonRenderFlushTest, ARenderHoldingTheNodePastTheAbortTimeoutFailsTheRenderWithAnError)
{
    KnobColor* color = colorKnob(_constant);
    ASSERT_TRUE(color != NULL);
    AbortWatchdog::setTimeoutForTesting(100);
    appPTR->clearErrorLog_mt_safe();
    QFile::remove(_outputPath);
    RenderHolder holder(_constant, 0);
    ASSERT_TRUE(holder.waitHolding());
    color->setValue(3., ViewSpec::all(), 0, eValueChangedReasonUserEdited, NULL);
    ASSERT_TRUE(_constant->hasQueuedActions());

    std::string error;
    EXPECT_TRUE(renderWriter(&error)) << error;
    holder.release();

    EXPECT_FALSE(QFileInfo::exists(_outputPath));
    EXPECT_TRUE(errorLogMentions(_constant));
    EXPECT_TRUE(appPTR->hasRenderFailed());
}

// The holder stands in for a frame that never ends while a Write renders downstream, whose own
// frames then wait on the node: a wait that restarted while that Write renders would never end.
// The edit is queued before the Write starts, since the Write's render refuses it afterwards.
TEST_F(PythonRenderFlushTest, AStuckRenderHoldingTheNodeWhileAWriteRendersDownstreamFailsTheRender)
{
    OutputEffectInstance* backgroundEffect = NULL;
    ASSERT_NO_FATAL_FAILURE(createSlowBackgroundWriter(&backgroundEffect));
    KnobColor* color = colorKnob(_constant);
    ASSERT_TRUE(color != NULL);
    // The wait for a Write lasts 60 times as long, 3 s here.
    AbortWatchdog::setTimeoutForTesting(50);
    appPTR->clearErrorLog_mt_safe();
    QFile::remove(_outputPath);

    std::string error;
    bool rendered = false;
    bool started = false;
    {
        RenderHolder holder(_constant, 0);
        ASSERT_TRUE(holder.waitHolding());
        color->setValue(4., ViewSpec::all(), 0, eValueChangedReasonUserEdited, NULL);
        ASSERT_TRUE(_constant->hasQueuedActions());
        BlockingBackgroundRender backgroundRender(backgroundEffect);
        std::thread backgroundThread([&backgroundRender]() {
            backgroundRender.blockingRender(false, 1, kBackgroundFrames, 1);
            appPTR->getAppTLS()->cleanupTLSForThread();
        });
        started = waitUntil([backgroundEffect]() { return backgroundEffect->isDoingSequentialRender(); });
        rendered = renderWriter(&error);
        holder.release();
        backgroundThread.join();
    }
    EXPECT_TRUE(started);
    EXPECT_TRUE(rendered) << error;
    EXPECT_FALSE(QFileInfo::exists(_outputPath));
    EXPECT_TRUE(errorLogMentions(_constant));
    EXPECT_TRUE(appPTR->hasRenderFailed());
}
