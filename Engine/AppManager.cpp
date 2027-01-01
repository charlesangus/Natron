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
#undef Py_LIMITED_API  // Needed for PyRun_SimpleString, PyRun_String, Py_NoUserSiteDirectory
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "AppManager.h"

#if defined(__APPLE__) && defined(_LIBCPP_VERSION)
#include <AvailabilityMacros.h>
#if __MAC_OS_X_VERSION_MIN_REQUIRED < 1090
// Disable availability macros on macOS
// because we may be using libc++ on an older macOS,
// so that std::locale::numeric may be available
// even on macOS < 10.9.
// see _LIBCPP_AVAILABILITY_LOCALE_CATEGORY
// in /opt/local/libexec/llvm-5.0/include/c++/v1/__config
// and /opt/local/libexec/llvm-5.0/include/c++/v1/__locale
#if defined(_LIBCPP_USE_AVAILABILITY_APPLE)
#error "this must be compiled with _LIBCPP_DISABLE_AVAILABILITY defined"
#else
#ifndef _LIBCPP_DISABLE_AVAILABILITY
#define _LIBCPP_DISABLE_AVAILABILITY
#endif
#endif
#endif
#endif

#include <algorithm>
#include <atomic>
#include <cassert>
#include <chrono>
#include <clocale>
#include <condition_variable>
#include <csignal>
#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <cstring> // for std::memcpy
#include <iostream>
#include <locale>
#include <mutex>
#include <optional>
#include <sstream> // stringstream
#include <stdexcept>
#include <thread>
#include <vector>

#include <QtGlobal> // for Q_OS_*
#if defined(Q_OS_LINUX)
#include <sys/signal.h>
#ifndef __USE_GNU
#define __USE_GNU
#endif
#include <cxxabi.h>
#include <exception>
#include <execinfo.h>
#include <typeinfo>
#include <ucontext.h>
#endif

#ifdef Q_OS_UNIX
#include <cerrno>
#include <fcntl.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>
#ifdef Q_OS_DARWIN
#include <sys/sysctl.h>
#include <libproc.h>
#endif
#endif

#ifdef Q_OS_WIN
#include <shlobj.h>
#endif

#include <cairo/cairo.h>
#include <boost/version.hpp>
#include <libs/hoedown/src/version.h>
#include <ceres/version.h>
#include <openMVG/version.hpp>

#include <QDateTime>
#include <QDebug>
#include <QDir>
#include <QCoreApplication>
#include <QSettings>
#include <QThreadPool>
#include <QTextStream>
#include <QAbstractSocket>
#include <QLocalServer>
#include <QLocalSocket>

#include "Global/FloatingPointExceptions.h"
#include "Global/GLIncludes.h"
#include "Global/GitVersion.h"
#include "Global/ProcInfo.h"
#include "Global/PythonUtils.h"
#include "Global/StrUtils.h"

#include "Engine/AbortWatchdog.h"
#include "Engine/Ai/InferenceBackend.h"
#include "Engine/Ai/InferenceSession.h"
#include "Engine/Ai/ModelDownloader.h"
#include "Engine/Ai/ModelRegistry.h"
#include "Engine/Anchor.h"
#include "Engine/AppInstance.h"
#include "Engine/Backdrop.h"
#include "Engine/CLArgs.h"
#include "Engine/CacheDeviceTier.h"
#include "Engine/CacheDiskTier.h"
#include "Engine/CacheRetention.h"
#include "Engine/DiskCacheNode.h"
#include "Engine/Dot.h"
#include "Engine/FileSystemModel.h"
#include "Engine/GPUContextPool.h"
#include "Engine/Geo/GeoVDB.h"
#include "Engine/Link.h"
#include "Engine/MallocDefaults.h"
#ifdef NATRON_HAVE_GPU
#include "Engine/Gpu/GpuDevice.h"
#endif
#include "Engine/GpuDeviceList.h"
#include "Engine/GroupInput.h"
#include "Engine/GroupOutput.h"
#include "Engine/JoinViewsNode.h"
#include "Engine/LibraryBinary.h"
#include "Engine/Log.h"
#include "Engine/MemoryInfo.h" // getSystemTotalRAM, printAsRAM
#include "Engine/Node.h"
#include "Engine/OSGLContext.h"
#include "Engine/OfxEffectInstance.h"
#include "Engine/OfxHost.h"
#include "Engine/OfxImageEffectInstance.h"
#include "Engine/OneViewNode.h"
#include "Engine/OverlayMapFetch.h"
#include "Engine/Photo/PhotoThumbnailWorker.h"
#include "Engine/Plugin.h"
#include "Engine/PrecompNode.h"
#include "Engine/ProcessHandler.h" // ProcessInputChannel
#include "Engine/Project.h"
#include "Engine/RenderScheduler.h"
#include "Engine/RotoLatencyProbe.h"
#include "Engine/RotoPaint.h"
#include "Engine/RotoSmear.h"
#include "Engine/StandardPaths.h"
#include "Engine/StartupGLDiag.h"
#include "Engine/TLSHolder.h"
#include "Engine/TemplateNode.h"
#include "Engine/ThreadPool.h"
#include "Engine/TrackerNode.h"

#include "Engine/Nodes/Deep/DeepRead.h"
#include "Engine/Nodes/Geometry/GeoKernelGraph.h"
#include "Engine/Nodes/Geometry/GeoSdfFileFormat.h"
#include "Engine/Nodes/IO/OiioReadSupport.h"
#include "Engine/Nodes/IO/OiioWriteSupport.h"
#include "Engine/Nodes/IO/RawExtensions.h"
#include "Engine/Nodes/NativeEffectBase.h"
#include "Engine/Nodes/NativeRegistry.h"
#include "Engine/Nodes/Network/CurveNet/CurveKernelGraph.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetArea.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetBlend.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetCamera.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetConstant.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetCycle.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetDelete.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetExport.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetExpression.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetFetch.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetFilter.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetGeometry.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetImageSample.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetKernel.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetKeyed.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetLag.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetLayerMix.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetLimit.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetMath.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetMerge.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetNoise.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetOutput.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetPortTypes.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetProject.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetRename.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetResample.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetShape.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetShift.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetSlope.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetSpring.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetStretch.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetSwitch.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetTrack.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetTrim.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetViewer.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetWave.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetwork.h"
#include "Engine/Nodes/Network/Kernel/KernelContextNodes.h"
#include "Engine/Nodes/Network/Kernel/KernelGroup.h"
#include "Engine/Nodes/Network/Kernel/KernelNodeLibrary.h"
#include "Engine/Nodes/Network/Kernel/KernelParameter.h"
#include "Engine/Nodes/Network/Kernel/KernelPortTypes.h"
#include "Engine/Nodes/Network/Kernel/KernelStructureNodes.h"
#include "Engine/Nodes/NodeSpec.h"
#include "Engine/Nodes/Particles/ParticleKernelGraph.h"
#include "Engine/Nodes/Scene/EngineLifecycle.h"
#include "Engine/Nodes/Scene/MoonRayMaterialSettings.h"
#include "Engine/Nodes/Scene/MoonRayRuntime.h"
#include "Engine/Nodes/Scene/Mtlx/MtlxCyclesBackend.h"
#include "Engine/Nodes/Scene/Mtlx/MtlxMoonRayBackend.h"
#include "Engine/Nodes/Scene/Mtlx/MtlxSceneIndex.h"
#include "Engine/Nodes/Scene/SceneCaches.h"
#include "Engine/Nodes/Scene/SceneNodeKnobs.h"
#include "Engine/Nodes/Scene/SceneSchemas.h"
#include "Engine/Nodes/Scene/SceneTeardown.h"
#include "Engine/Nodes/Scene/Shaders/ShaderGroup.h"
#include "Engine/Nodes/Scene/Shaders/ShaderManifest.h"
#include "Engine/Nodes/Scene/Shaders/ShaderOutput.h"
#include "Engine/Nodes/Scene/Shaders/ShaderParameter.h"
#include "Engine/Nodes/Scene/Shaders/ShaderPlaceholder.h"
#include "Engine/Nodes/Scene/USDEditMaterial.h"
#include "Engine/Nodes/Scene/USDMaterialBuilder.h"
#include "Engine/Nodes/Scene/USDTexturePaintBaker.h"
#include "Engine/Nodes/Test/OverlayImageGuiTestNode.h"
#include "Engine/Nodes/Test/OverlayTestNode.h"
#include "Engine/Nodes/Test/PortTestNode.h"

#include "Engine/NodeGroup.h"
#include "Engine/Utils.h"
#include "Engine/ViewIdx.h"
#include "Engine/ViewerInstance.h" // RenderStatsMap

#include "sbkversion.h" // shiboken/pyside version

#include "AppManagerPrivate.h"

NATRON_NAMESPACE_ENTER

AppManager* AppManager::_instance = 0;

namespace {

// NATRON_SHUTDOWN_WATCHDOG_SECONDS: once a quit can no longer be cancelled, the process gets this long (default 30,
// fractions allowed, 0 turns the watchdog off) to end before it prints the stalled stage and exits with 124.
#define kNatronShutdownWatchdogEnv "NATRON_SHUTDOWN_WATCHDOG_SECONDS"
// NATRON_DEBUG_SHUTDOWN_STALL_SECONDS (DEBUG builds only): sleeps this long at the start of ~AppManager, a stall
// for testing the watchdog.
#define kNatronDebugShutdownStallEnv "NATRON_DEBUG_SHUTDOWN_STALL_SECONDS"

const double kDefaultShutdownWatchdogSeconds = 30.;

// How long a background process, which has no event loop to take a quit request, waits after aborting its renders
// for the main thread to reach teardown on its own before it leaves anyway.
const std::chrono::seconds kBackgroundSignalGrace(5);

static_assert(std::atomic<int>::is_always_lock_free && std::atomic<bool>::is_always_lock_free,
              "the termination signal handler relies on lock-free atomics");

// Once set, a termination signal ends the process at once: the manager may be half destroyed, or gone.
std::atomic<bool> g_pastTeardown(false);
std::atomic<int> g_signalsReceived(0);
std::atomic<int> g_signalExitCode(0);
int g_signalPipe[2] = { -1, -1 };

// Heap-allocated and never destroyed: the reader and watchdog threads outlive main() on every exit() path.
struct ShutdownState {
    // Held by the signal reader while it uses the manager, and taken to set g_pastTeardown from the main thread,
    // so the reader never touches a manager whose destruction has begun.
    std::mutex readerMutex;
    std::condition_variable teardownStarted;

    std::mutex watchdogMutex;
    bool watchdogArmed = false;
    // Unset while the watchdog is not armed, or is turned off.
    std::optional<std::chrono::steady_clock::time_point> watchdogDeadline;
    std::atomic<const char*> stage { "quitting" };
};

ShutdownState&
shutdownState()
{
    static ShutdownState* state = new ShutdownState;

    return *state;
}

double
shutdownWatchdogSeconds()
{
    const char* env = std::getenv(kNatronShutdownWatchdogEnv);
    if (!env || !*env) {
        return kDefaultShutdownWatchdogSeconds;
    }
    char* end = nullptr;
    const double seconds = std::strtod(env, &end);
    if ((end == env) || (*end != '\0') || !(seconds >= 0.)) {
        std::cerr << kNatronShutdownWatchdogEnv << "=" << env << " is not a number of seconds; using "
                  << kDefaultShutdownWatchdogSeconds << std::endl;

        return kDefaultShutdownWatchdogSeconds;
    }

    return seconds;
}

void
setTeardownStage(const char* stage)
{
    shutdownState().stage.store(stage);
}

// Started by the first quit that cannot be cancelled any more, and never disarmed: the process is ending either way,
// and _exit() takes the thread down with it.
void
armShutdownWatchdog(const char* stage)
{
    ShutdownState& state = shutdownState();

    state.stage.store(stage);
    std::lock_guard<std::mutex> k(state.watchdogMutex);
    if (state.watchdogArmed) {
        return;
    }
    state.watchdogArmed = true;
    const double seconds = shutdownWatchdogSeconds();
    if (seconds <= 0.) {
        return;
    }
    const std::chrono::steady_clock::time_point deadline = std::chrono::steady_clock::now() + std::chrono::duration_cast<std::chrono::steady_clock::duration>(std::chrono::duration<double>(seconds));
    state.watchdogDeadline = deadline;
    std::thread([seconds, deadline]() {
        std::this_thread::sleep_until(deadline);
        char line[512];
        int n = std::snprintf(line, sizeof(line), "Natron: shutdown stalled for %g s while %s; exiting with 124 (" kNatronShutdownWatchdogEnv " sets the limit)\n",
                              seconds, shutdownState().stage.load());
        if (n > 0) {
            ssize_t ignored = ::write(STDERR_FILENO, line, std::min<std::size_t>((std::size_t)n, sizeof(line) - 1));
            (void)ignored;
        }
        _exit(124);
    }).detach();
}

// The time left before the shutdown watchdog ends the process, at most capMs. capMs if it is not
// armed or is turned off.
int
shutdownWatchdogRemainingMs(int capMs)
{
    ShutdownState& state = shutdownState();
    std::lock_guard<std::mutex> k(state.watchdogMutex);

    if (!state.watchdogDeadline) {
        return capMs;
    }
    const long long remaining = std::chrono::duration_cast<std::chrono::milliseconds>(*state.watchdogDeadline - std::chrono::steady_clock::now()).count();

    return (int)std::clamp<long long>(remaining, 0, capMs);
}

void
beginTeardown(const char* stage)
{
    ShutdownState& state = shutdownState();
    {
        std::lock_guard<std::mutex> k(state.readerMutex);
        g_pastTeardown.store(true);
    }
    state.teardownStarted.notify_all();
    armShutdownWatchdog(stage);
}

#ifdef __NATRON_UNIX__

void
handleShutDownSignal(int signalId)
{
    if (g_pastTeardown.load() || (g_signalsReceived.fetch_add(1) > 0)) {
        static const char kImmediate[] = "\nNatron: termination signal during shutdown, exiting at once\n";
        ssize_t ignored = ::write(STDERR_FILENO, kImmediate, sizeof(kImmediate) - 1);
        (void)ignored;
        _exit(128 + signalId);
    }
    const int savedErrno = errno;
    g_signalExitCode.store(128 + signalId);
    const unsigned char byte = (unsigned char)signalId;
    if (::write(g_signalPipe[1], &byte, 1) != 1) {
        _exit(128 + signalId);
    }
    errno = savedErrno;
}

void
onTerminationSignal(int signalId)
{
    ShutdownState& state = shutdownState();
    std::unique_lock<std::mutex> k(state.readerMutex);

    // The flag first: beginTeardown() cannot set it while this thread holds readerMutex, so once it reads false the
    // destructor has not started and _instance is not being written.
    if (g_pastTeardown.load()) {
        return;
    }
    AppManager* manager = AppManager::instance();
    if (!manager) {
        return;
    }
    std::cerr << "\nCaught termination signal, exiting!" << std::endl;
    armShutdownWatchdog("quitting after a termination signal");

    if (!manager->isBackground()) {
        // The closure holds no manager: it may be delivered by an event loop pumped during teardown, so it looks the
        // manager up again and gives up once teardown has begun.
        QMetaObject::invokeMethod(manager, []() {
            if (g_pastTeardown.load()) {
                return;
            }
            if (AppManager* current = AppManager::instance()) {
                current->requestTermination();
            } }, Qt::QueuedConnection);

        return;
    }

    // A background main thread blocks in its render or in the Python interpreter and never runs an event loop.
    manager->abortAnyProcessing();
    if (!state.teardownStarted.wait_for(k, kBackgroundSignalGrace, []() { return g_pastTeardown.load(); })) {
        AppManager::exitWithoutLibraryDestructors(128 + signalId);
    }
}

void
runTerminationSignalReader()
{
    for (;;) {
        struct pollfd pfd;
        pfd.fd = g_signalPipe[0];
        pfd.events = POLLIN;
        pfd.revents = 0;
        if (::poll(&pfd, 1, -1) < 0) {
            if (errno == EINTR) {
                continue;
            }
            std::perror("polling the termination signal pipe");

            return;
        }
        unsigned char byte = 0;
        if (::read(g_signalPipe[0], &byte, 1) == 1) {
            onTerminationSignal(byte);
        }
    }
}

void
setShutDownSignal(int signalId)
{
    static std::once_flag readerStarted;
    std::call_once(readerStarted, []() {
        if (::pipe2(g_signalPipe, O_NONBLOCK | O_CLOEXEC) == -1) {
            std::perror("creating the termination signal pipe");
            AppManager::exitWithoutLibraryDestructors(1);
        }
        std::thread(runTerminationSignalReader).detach();
    });

    struct sigaction sa;
    sa.sa_flags = SA_RESTART;
    sigemptyset(&sa.sa_mask);
    sa.sa_handler = handleShutDownSignal;
    if (sigaction(signalId, &sa, NULL) == -1) {
        std::perror("setting up termination signal");
        AppManager::exitWithoutLibraryDestructors(1);
    }
}

#endif // __NATRON_UNIX__

#if defined(__GLIBC__)
// exit() called while the manager is alive (sys.exit() reaching PyErr_Print(), Qt's xcb plugin on a lost X
// connection, a glog fatal check) would otherwise go on to the library destructors. A program that destroys its
// manager and then returns from main(), such as the unit tests, keeps its normal exit.
void
exitGuard(int status,
          void* /*arg*/)
{
    if (AppManager::instance()) {
        AppManager::exitWithoutLibraryDestructors(status);
    }
}
#endif

} // anon namespace

bool
AppManager::isTearingDown()
{
    return g_pastTeardown.load();
}

void
AppManager::markTeardownStarted(const char* stage)
{
    beginTeardown(stage);
}

void
AppManager::requestTermination()
{
    // File > Quit's path without its save question: it stops the viewers and then waits for the renders off the main
    // thread. quitApplication() would wait on the main thread instead, and deadlock against a playback scheduler
    // blocked in requestExecutionOnMainThread(). The last closed project ends the event loop; the explicit
    // qApp->quit() is only for a request that arrives before the first project exists, because quitting the loop
    // while a close is still waiting would leave ~AppManager to close that project with the same blocking wait.
    if (_imp->terminationRequested) {
        return;
    }
    _imp->terminationRequested = true;
    exitApp(false);
    if (qApp && (getNumInstances() == 0)) {
        qApp->quit();
    }
}

void
AppManager::exitWithoutLibraryDestructors(int rc)
{
    g_pastTeardown.store(true);
    setTeardownStage("flushing output before exit");
    const int signalExitCode = g_signalExitCode.load();
    if (signalExitCode != 0) {
        rc = signalExitCode;
    }
    RenderScheduler::flushProfile();
#ifdef NATRON_LOG
    Log::Destroy();
#endif
    std::cout.flush();
    std::cerr.flush();
    std::clog.flush();
    std::fflush(nullptr);
#ifdef __NATRON_UNIX__
    // libGLX_nvidia's library destructor (driver 580) can deadlock in _dl_fini against its own CPMMListener thread.
    _exit(rc);
#else
    std::exit(rc);
#endif
}

#if defined(__NATRON_LINUX__) && !defined(__FreeBSD__)

#define NATRON_UNIX_BACKTRACE_STACK_DEPTH 16

static std::string
currentThreadLabel(QThread* curThread)
{
    std::string threadName;
    if (curThread) {
        threadName = (qApp && qApp->thread() == curThread) ? "Main" : curThread->objectName().toStdString();
    }
    return threadName;
}

static void
printBacktraceFrames(void* const* trace,
                     int trace_size)
{
    char** messages = backtrace_symbols(trace, trace_size);
    /* skip first stack frame (points here) */
    std::cerr << "Backtrace:" << std::endl;
    for (int i = 1; messages && i < trace_size; ++i) {
        std::cerr << "[Frame " << i << "]: " << messages[i] << std::endl;
    }
}

static void
backTraceSigSegvHandler(int sig,
                        siginfo_t *info,
                        void *secret)
{
    void *trace[NATRON_UNIX_BACKTRACE_STACK_DEPTH];
    int trace_size = 0;
    ucontext_t *uc = (ucontext_t *)secret;

    /* Do something useful with siginfo_t */
    if ((sig == SIGSEGV) || (sig == SIGFPE)) {
        QThread* curThread = QThread::currentThread();
        const std::string threadName = currentThreadLabel(curThread);
#ifndef __x86_64__
        void* const faultyAddress = (void*)uc->uc_mcontext.gregs[REG_EIP];
#else
        void* const faultyAddress = (void*)uc->uc_mcontext.gregs[REG_RIP];
#endif
        if (sig == SIGSEGV) {
            std::cerr << "Caught segmentation fault (SIGSEGV)";
        } else {
            // Debug builds trap floating-point exceptions on the main and render threads; the code says which one.
            const char* what = "other";
            switch (info->si_code) {
            case FPE_FLTDIV:
                what = "float division by zero";
                break;
            case FPE_FLTINV:
                what = "invalid float operation";
                break;
            case FPE_FLTOVF:
                what = "float overflow";
                break;
            case FPE_INTDIV:
                what = "integer division by zero";
                break;
            default:
                break;
            }
            std::cerr << "Caught floating-point exception (SIGFPE, " << what << ")";
        }
        std::cerr << " from thread " << threadName << "(" << curThread << "), faulty address is " << faultyAddress << " from " << info->si_addr << std::endl;
    } else {
        printf("Got signal %d#92;n", sig);
    }

    trace_size = backtrace(trace, NATRON_UNIX_BACKTRACE_STACK_DEPTH);
    /* overwrite sigaction with caller's address */
#ifndef __x86_64__
    trace[1] = (void *) uc->uc_mcontext.gregs[REG_EIP];
#else
    trace[1] = (void *) uc->uc_mcontext.gregs[REG_RIP];
#endif

    printBacktraceFrames(trace, trace_size);
    // exit() would run the static destructors, and the global thread pool's destructor waits for every running task, so a
    // fault on a pool thread would wait on itself forever. Dying of the signal also keeps the core dump.
    struct sigaction dfl;
    sigemptyset(&dfl.sa_mask);
    dfl.sa_flags = 0;
    dfl.sa_handler = SIG_DFL;
    sigaction(sig, &dfl, NULL);
    raise(sig);
}

static void
backTraceTerminateHandler()
{
    std::string typeName = "unknown";
    std::string whatStr;
    if (const std::type_info* ti = abi::__cxa_current_exception_type()) {
        int status = 0;
        char* demangled = abi::__cxa_demangle(ti->name(), NULL, NULL, &status);
        typeName = (status == 0 && demangled) ? demangled : ti->name();
        std::free(demangled);
        // Inside terminate() the exception is still current, so it can be rethrown to read what().
        try {
            throw;
        } catch (const std::exception& e) {
            whatStr = e.what();
        } catch (...) {
        }
    }

    QThread* curThread = QThread::currentThread();
    std::cerr << "Uncaught C++ exception (" << typeName << "): " << whatStr
              << " from thread " << currentThreadLabel(curThread) << "(" << curThread << ")" << std::endl;

    void* trace[NATRON_UNIX_BACKTRACE_STACK_DEPTH];
    const int trace_size = backtrace(trace, NATRON_UNIX_BACKTRACE_STACK_DEPTH);
    printBacktraceFrames(trace, trace_size);
    std::abort();
}

static void
setSigSegvSignal()
{
    // A stack overflow leaves no stack for the handler, so the crash would end without a backtrace.
    // The alternate stack only covers the thread that installs it, the main thread.
    static std::vector<char> altStack(256 * 1024);
    stack_t ss;
    ss.ss_sp = altStack.data();
    ss.ss_size = altStack.size();
    ss.ss_flags = 0;
    const bool hasAltStack = sigaltstack(&ss, NULL) == 0;

    struct sigaction sa;

    sigemptyset (&sa.sa_mask);
    sa.sa_flags = SA_RESTART | SA_SIGINFO | (hasAltStack ? SA_ONSTACK : 0);
    /* if SA_SIGINFO is set, sa_sigaction is to be used instead of sa_handler. */
    sa.sa_sigaction = backTraceSigSegvHandler;

    if (sigaction(SIGSEGV, &sa, NULL) == -1) {
        std::perror("setting up sigsegv signal");
        AppManager::exitWithoutLibraryDestructors(1);
    }
    if (sigaction(SIGFPE, &sa, NULL) == -1) {
        std::perror("setting up sigfpe signal");
        AppManager::exitWithoutLibraryDestructors(1);
    }
    std::set_terminate(backTraceTerminateHandler);
}

#endif // if defined(__NATRON_LINUX__) && !defined(__FreeBSD__)

//} // anon namespace

void
AppManager::saveCaches() const
{
    _imp->saveCaches();
}

int
AppManager::getHardwareIdealThreadCount()
{
    return _imp->idealThreadCount;
}

int
AppManager::getMaxThreadCount()
{
    return QThreadPool::globalInstance()->maxThreadCount();
}

AppManager::AppManager()
    : QObject()
    , _imp( new AppManagerPrivate() )
{
    assert(!_instance);
    _instance = this;

    applyMallocDefaults();

    CacheRetention::readAdmissionPolicyOverrideFromEnvironment();

    QObject::connect( this, SIGNAL(s_requestOFXDialogOnMainThread(OfxImageEffectInstance*,void*)), this, SLOT(onOFXDialogOnMainThreadReceived(OfxImageEffectInstance*,void*)) );

#ifdef __NATRON_WIN32__
    FileSystemModel::initDriveLettersToNetworkShareNamesMapping();
#endif
}

#ifdef USE_NATRON_GIL
void
AppManager::takeNatronGIL()
{
    _imp->natronPythonGIL.lock();
}

void
AppManager::releaseNatronGIL()
{
    _imp->natronPythonGIL.unlock();
}
#endif

void
StrUtils::ensureLastPathSeparator(QString& path)
{
    static const QChar separator( QLatin1Char('/') );

    if ( !path.endsWith(separator) ) {
        path += separator;
    }
}


bool
AppManager::loadFromArgs(const CLArgs& cl)
{

#ifdef DEBUG
    for (std::size_t i = 0; i < _imp->commandLineArgsWide.size(); ++i) {
        std::cout << "argv[" << i << "] = " << StrUtils::utf16_to_utf8( std::wstring(_imp->commandLineArgsWide[i]) ) << std::endl;
    }
#endif

    // This needs to be done BEFORE creating qApp because
    // on Linux, X11 will create a context that would corrupt
    // the XUniqueContext created by Qt
    // scoped_ptr
    _imp->renderingContextPool.reset( new GPUContextPool() );
    initializeOpenGLFunctionsOnce(true);

    //  QCoreApplication will hold a reference to that appManagerArgc integer until it dies.
    //  Thus ensure that the QCoreApplication is destroyed when returning this function.
    initializeQApp(_imp->nArgs, &_imp->commandLineArgsUtf8.front()); // calls QCoreApplication::QCoreApplication(), which calls setlocale()
    // see C++ standard 23.2.4.2 vector capacity [lib.vector.capacity]
    // resizing to a smaller size doesn't free/move memory, so the data pointer remains valid
    assert(_imp->nArgs <= (int)_imp->commandLineArgsUtf8.size());
    _imp->commandLineArgsUtf8.resize(_imp->nArgs); // Qt may have reduced the numlber of args

    if (!checkGLContextRequirements()) {
        return false;
    }

#ifdef QT_CUSTOM_THREADPOOL
    // Set the global thread pool (pointed is owned and deleted by QThreadPool at exit)
    QThreadPool::setGlobalInstance(new ThreadPool);
#endif

    // set fontconfig path on all platforms
    if ( qgetenv("FONTCONFIG_PATH").isNull() ) {
        // set FONTCONFIG_PATH to Natron/Resources/etc/fonts (required by plugins using fontconfig)
        QString path = QCoreApplication::applicationDirPath() + QString::fromUtf8("/../Resources/etc/fonts");
        QFileInfo fileInfo(path);
        if ( !fileInfo.exists() ) {
            std::cerr <<  "Fontconfig configuration file " << path.toStdString() << " does not exist, not setting FONTCONFIG_PATH "<< std::endl;
        } else {
            QString fcPath = fileInfo.canonicalFilePath();

            std::string stdFcPath = fcPath.toStdString();

            qDebug() << "Setting FONTCONFIG_PATH to" << stdFcPath.c_str();
#if 0 //def __NATRON_WIN32__ // commented out in https://github.com/NatronGitHub/Natron/commit/3445d671f15fbd97bca164b53ceb41cef47c61c3
            // qputenv on mingw will just call putenv, but we want to keep the utf16 info, so we need to call _wputenv
            _wputenv_s(L"FONTCONFIG_PATH", StrUtils::utf8_to_utf16(stdFcPath).c_str());
#else
             qputenv( "FONTCONFIG_PATH", stdFcPath.c_str() );
#endif
        }
    }

    // Before Python or a scene lists Hydra renderers: registers the bundled MoonRay delegate.
    MoonRayRuntime::setUp(QCoreApplication::applicationDirPath().toStdString());

    // Before Python or a scene asks OpenUSD for its resolver, which reads the registered ones once.
    {
        std::string liveTextureError;
        if (!SceneCaches::registerLiveTextures(&liveTextureError)) {
            std::cerr << liveTextureError << std::endl;
        }
        std::string geoLayerError;
        if (!GeoLayers::registerPlugin(&geoLayerError)) {
            std::cerr << geoLayerError << std::endl;
        }
        std::string lensSchemaError;
        if (!SceneSchemas::registerLensSchema(&lensSchemaError)) {
            std::cerr << lensSchemaError << std::endl;
        }
    }
    // Every MaterialX backend must be registered before this, as it registers each renderer once.
    registerMtlxCyclesBackend();
    registerMtlxMoonRayBackend();
    EngineLifecycle::addSceneIndexRegistration(&MtlxSceneIndex::registerForRenderers);
    EngineLifecycle::addSceneIndexRegistration(&MoonRayMaterialSettings::registerForMoonRay);
    // After the plug-in registrations above: the scene index registry discovers its plug-ins once,
    // when first used.
    EngineLifecycle::registerAllSceneIndices();

    try {
        initPython(); // calls Py_InitializeEx(), which calls setlocale()
    } catch (const std::runtime_error& e) {
        std::cerr << e.what() << std::endl;
        _imp->loadFailed = true;

        return false;
    }

    _imp->idealThreadCount = QThread::idealThreadCount();

    // A cold RoD query on a deep chain recurses through the OFX host at about 2 kB of stack per node; only the pages a
    // thread touches are committed. The size only applies to threads the pool creates later, and pool threads never
    // expire, so a thread created before this call would keep the default stack for the life of the process.
    if (QThreadPool::globalInstance()->activeThreadCount() > 0) {
        qDebug() << "The global thread pool already has" << QThreadPool::globalInstance()->activeThreadCount()
                 << "active threads, which keep the default stack size";
    }
    QThreadPool::globalInstance()->setStackSize(64 * 1024 * 1024);
    QThreadPool::globalInstance()->setExpiryTimeout(-1); //< make threads never exit on their own
    //otherwise it might crash with thread-local storage

#if defined(__GLIBC__)
    // Registered after OpenGL, Python and the global thread pool exist, so exit() reaches it before their
    // destructors, and long before _dl_fini.
    static std::once_flag exitGuardRegistered;
    std::call_once(exitGuardRegistered, []() {
        ::on_exit(exitGuard, nullptr);
    });
#endif

    ///the QCoreApplication must have been created so far.
    assert(qApp);

    bool ret = false;
    try {
        ret = loadInternal(cl);
    } catch (const std::exception& e) {
        // In the GUI this includes an exception that left an event handler and ended exec().
        std::cerr << e.what() << std::endl;
        _imp->loadFailed = true;
    }
    return ret;
} // loadFromArgs

bool
AppManager::hasLoadFailed() const
{
    return _imp->loadFailed;
}

bool
AppManager::load(int argc,
                 char **argv,
                 const CLArgs& cl)
{
    // Ensure application has correct locale before doing anything
    // Warning: Qt resets it in the QCoreApplication constructor
    // see http://doc.qt.io/qt-4.8/qcoreapplication.html#locale-settings
    setApplicationLocale();
    _imp->handleCommandLineArgs(argc, argv);
    return loadFromArgs(cl);
}

bool
AppManager::loadW(int argc,
                 wchar_t **argv,
                 const CLArgs& cl)
{
    // Ensure application has correct locale before doing anything
    // Warning: Qt resets it in the QCoreApplication constructor
    // see http://doc.qt.io/qt-4.8/qcoreapplication.html#locale-settings
    setApplicationLocale();
    _imp->handleCommandLineArgsW(argc, argv);
    return loadFromArgs(cl);
}

AppManager::~AppManager()
{
    beginTeardown("closing the remaining projects");
#ifdef DEBUG
    if (const char* stall = std::getenv(kNatronDebugShutdownStallEnv)) {
        const double seconds = std::atof(stall);
        if (seconds > 0.) {
            setTeardownStage("stalling on " kNatronDebugShutdownStallEnv);
            std::this_thread::sleep_for(std::chrono::duration<double>(seconds));
        }
    }
#endif

    bool appsEmpty;
    {
        QMutexLocker k(&_imp->_appInstancesMutex);
        appsEmpty = _imp->_appInstances.empty();
    }
    while (!appsEmpty) {
        AppInstancePtr front;
        {
            QMutexLocker k(&_imp->_appInstancesMutex);
            front = _imp->_appInstances.front();
        }
        if (front) {
            front->quitNow();
        }
        {
            QMutexLocker k(&_imp->_appInstancesMutex);
            appsEmpty = _imp->_appInstances.empty();
        }
    }

    // No event loop deletes retired bakers or lands bakes any more: every texture paint bake is
    // stopped and joined here, the files of those that never landed go back, and every file step
    // runs whole, while the plug-ins and statics they use still exist.
    setTeardownStage("stopping the texture paint bakers");
    USDTexturePaintBaker::shutdownAll();
    // Overlay map fetches run on the global pool and use the app TLS and the plugins.
    setTeardownStage("waiting for overlay map fetches");
    OverlayMapFetch::abortAllFetches(true);
    SceneCaches::releaseOverlayMaps(5000);

    // The nodes are gone, so every scene job is cancelled; they read the caches, Python and the
    // QApplication torn down below. Bounded: a job stuck past it is left to the process exit.
    setTeardownStage("waiting for the scene workers");
    SceneWorker::joinAll(5000);
    // The projects' resets waited for the scene queries of expressions already; this keeps one
    // started since from reaching the QApplication or Python torn down below.
    setTeardownStage("waiting for the scene queries of expressions");
    SceneCaches::shutDownExpressionQueries(5000);
    // A stage built for a render that was cancelled still composes on its own thread, unlike
    // the render threads waited for above.
    setTeardownStage("stopping the scene query builds");
    SceneCaches::stopQueryBuilds(5000);

    // What the closed projects let go of still uses OpenUSD, the caches and the plug-ins' libraries.
    setTeardownStage("closing the released scenes");
    SceneTeardown::shutdown();

    for (PluginsMap::iterator it = _imp->_plugins.begin(); it != _imp->_plugins.end(); ++it) {
        for (PluginVersionsOrdered::reverse_iterator itver = it->second.rbegin(); itver != it->second.rend(); ++itver) {
            delete *itver;
        }
    }

    _imp->_backgroundIPC.reset();

    setTeardownStage("saving the caches");
    try {
        _imp->saveCaches();
    } catch (std::runtime_error&) {
        // ignore errors
    }

    setTeardownStage("waiting for the global thread pool");
    ///Caches may have launched some threads to delete images, wait for them to be done
    QThreadPool::globalInstance()->waitForDone();

    // The viewers closed above left their delegates to stop on their own threads, which still use
    // OpenUSD and the delegates' libraries. Bounded, so a stuck delegate cannot hang
    // the exit.
    if (!SceneCaches::waitForViewerRenderWorkers(30000)) {
        // The rest of the teardown frees what a live worker still uses (the caches, Python, GL),
        // and the delegates' libraries unload at exit: the process ends here instead, the
        // caches already saved, without running static destructors or atexit handlers.
        qWarning("A viewer's render delegate did not stop; exiting without the rest of the teardown.");
        std::fflush(nullptr);
        std::_Exit(EXIT_FAILURE);
    }

    // The engines' delegates run threads and child processes of their own, which exit would cut
    // short or leave running. Both waits fit in what the shutdown watchdog has left, less a margin,
    // so the render processes are always ended before it fires and leaves them orphaned.
    constexpr int kWatchdogMarginMs = 1000;
    const auto teardownBudgetMs = [](int capMs) {
        return std::max(0, shutdownWatchdogRemainingMs(capMs + kWatchdogMarginMs) - kWatchdogMarginMs);
    };
    setTeardownStage("releasing the render delegates' engines");
    const bool enginesReleased = SceneCaches::releaseCpuRenderEnginesAndWait(teardownBudgetMs(10000));
    setTeardownStage("waiting for MoonRay's render processes");
    (void)MoonRayRuntime::endRenderProcesses(teardownBudgetMs(5500));
    if (!enginesReleased) {
        // The render thread is still releasing them, in OpenUSD and the delegates' libraries, which
        // the rest of the teardown frees: as for a viewer's delegate above, the process ends here.
        qWarning("A render delegate's engine was not released; exiting without the rest of the teardown.");
        std::fflush(nullptr);
        std::_Exit(EXIT_FAILURE);
    }

    // No render is left to abort, and the watchdog thread reads this manager.
    AbortWatchdog::shutdown();

    {
        QMutexLocker k(&_imp->renderSchedulerMutex);
        _imp->renderScheduler.reset();
    }

    setTeardownStage("releasing the AI sessions");
    InferenceBackend::shutdown();

    setTeardownStage("stopping the caches");
    _imp->dropDeviceTier();
    ///Kill caches now because decreaseNCacheFilesOpened can be called
    if (_imp->_nodeCache) {
        _imp->_nodeCache->waitForDeleterThread();
    }
    if (_imp->_viewerCache) {
        _imp->_viewerCache->waitForDeleterThread();
    }
    if (_imp->_geoDetailCache) {
        _imp->_geoDetailCache->waitForDeleterThread();
    }
    _imp->_nodeCache.reset();
    _imp->_viewerCache.reset();
    _imp->_geoDetailCache.reset();

    setTeardownStage("finalizing Python");
    tearDownPython();
    setTeardownStage("tearing down OpenGL");
    _imp->tearDownGL();

    _instance = 0;

    setTeardownStage("destroying the QApplication and the manager's state");

    // After this line, everything is cleaned-up (should be) and the process may resume in the main and could in theory be able to re-create a new AppManager
    _imp->_qApp.reset();
}

class QuitInstanceArgs
    : public GenericWatcherCallerArgs
{
public:

    AppInstanceWPtr instance;

    QuitInstanceArgs()
        : GenericWatcherCallerArgs()
        , instance()
    {
    }

    virtual ~QuitInstanceArgs() {}
};

typedef std::shared_ptr<QuitInstanceArgs> QuitInstanceArgsPtr;

void
AppManager::afterQuitProcessingCallback(const GenericWatcherCallerArgsPtr& args)
{
    QuitInstanceArgs* inArgs = dynamic_cast<QuitInstanceArgs*>( args.get() );

    if (!inArgs) {
        return;
    }

    AppInstancePtr instance = inArgs->instance.lock();

    instance->aboutToQuit();

    appPTR->removeInstance( instance->getAppID() );

    int nbApps = getNumInstances();
    ///if we exited the last instance, exit the event loop, this will make
    /// the exec() function return.
    if (nbApps == 0) {
        assert(qApp);
        qApp->quit();
    }

    // This should kill the AppInstance
    instance.reset();
}

void
AppManager::quitNow(const AppInstancePtr& instance)
{
    NodesList nodesToWatch;

    instance->getProject()->getNodes_recursive(nodesToWatch, false);
    if ( !nodesToWatch.empty() ) {
        for (NodesList::iterator it = nodesToWatch.begin(); it != nodesToWatch.end(); ++it) {
            (*it)->quitAnyProcessing_blocking(false);
        }
    }
    QuitInstanceArgsPtr args = std::make_shared<QuitInstanceArgs>();
    args->instance = instance;
    afterQuitProcessingCallback(args);
}

void
AppManager::quit(const AppInstancePtr& instance)
{
    QuitInstanceArgsPtr args = std::make_shared<QuitInstanceArgs>();

    args->instance = instance;
    if ( !instance->getProject()->quitAnyProcessingForAllNodes(this, args) ) {
        afterQuitProcessingCallback(args);
    }
}

void
AppManager::quitApplication()
{
    bool appsEmpty;
    {
        QMutexLocker k(&_imp->_appInstancesMutex);
        appsEmpty = _imp->_appInstances.empty();
    }

    while (!appsEmpty) {
        AppInstancePtr app;
        {
            QMutexLocker k(&_imp->_appInstancesMutex);
            app = _imp->_appInstances.front();
        }
        if (app) {
            quitNow(app);
        }

        {
            QMutexLocker k(&_imp->_appInstancesMutex);
            appsEmpty = _imp->_appInstances.empty();
        }
    }
}

void
AppManager::initializeQApp(int &argc,
                           char **argv)
{
    assert(!_imp->_qApp);
    // scoped_ptr
    _imp->_qApp.reset( new QCoreApplication(argc, argv) );
}

// setApplicationLocale is called twice:
// - before parsing the command-line arguments
// - after the QCoreApplication was constructed, because the QCoreApplication
// constructor resets the locale to the system locale
// see http://doc.qt.io/qt-4.8/qcoreapplication.html#locale-settings
void
AppManager::setApplicationLocale()
{
    // Natron is not yet internationalized, so it is better for now to use the "C" locale,
    // until it is tested for robustness against locale choice.
    // The locale affects numerics printing and scanning, date and time.
    // Note that with other locales (e.g. "de" or "fr"), the floating-point numbers may have
    // a comma (",") as the decimal separator instead of a point (".").
    // There is also an OpenCOlorIO issue with non-C numeric locales:
    // https://github.com/imageworks/OpenColorIO/issues/297
    //
    // this must be done after initializing the QCoreApplication, see
    // https://qt-project.org/doc/qt-5/qcoreapplication.html#locale-settings

    // Set the C and C++ locales
    // see http://en.cppreference.com/w/cpp/locale/locale/global
    // Maybe this can also workaround the OSX crash in loadlocale():
    // https://discussions.apple.com/thread/3479591
    // https://github.com/cth103/dcpomatic/blob/master/src/lib/safe_stringstream.h
    // stringstreams don't seem to be thread-safe on OSX because the change the locale.

    // We also set explicitly the LC_NUMERIC locale to "C" to avoid juggling
    // between locales when using stringstreams.
    // See function __convert_from_v(...) in
    // /usr/include/c++/4.2.1/x86_64-apple-darwin10/bits/c++locale.h
    // https://www.opensource.apple.com/source/libstdcxx/libstdcxx-104.1/include/c++/4.2.1/bits/c++locale.h
    // See also https://stackoverflow.com/questions/22753707/is-ostream-operator-in-libstdc-thread-hostile

    // set the C++ locale first
#if defined(__APPLE__) && defined(_LIBCPP_VERSION) && (defined(_LIBCPP_USE_AVAILABILITY_APPLE) || !defined(_LIBCPP_DISABLE_AVAILABILITY)) && (__MAC_OS_X_VERSION_MIN_REQUIRED < 1090)
    try {
        std::locale::global( std::locale("C") );
    } catch (std::runtime_error&) {
        qDebug() << "Could not set C++ locale!";
    }
#else
    try {
        std::locale::global( std::locale(std::locale("en_US.UTF-8"), "C", std::locale::numeric) );
    } catch (std::runtime_error&) {
        try {
            std::locale::global( std::locale(std::locale("C.UTF-8"), "C", std::locale::numeric) );
        } catch (std::runtime_error&) {
            try {
                std::locale::global( std::locale(std::locale("UTF-8"), "C", std::locale::numeric) );
            } catch (std::runtime_error&) {
                try {
                    std::locale::global( std::locale("C") );
                } catch (std::runtime_error&) {
                    qDebug() << "Could not set C++ locale!";
                }
            }
        }
    }
#endif

    // set the C locale second, because it will not overwrite the changes you made to the C++ locale
    // see https://stackoverflow.com/questions/12373341/does-stdlocaleglobal-make-affect-to-printf-function
    char *category = std::setlocale(LC_ALL, "en_US.UTF-8");
    if (category == NULL) {
        category = std::setlocale(LC_ALL, "C.UTF-8");
    }
    if (category == NULL) {
        category = std::setlocale(LC_ALL, "UTF-8");
    }
    if (category == NULL) {
        category = std::setlocale(LC_ALL, "C");
    }
    if (category == NULL) {
        qDebug() << "Could not set C locale!";
    }
    std::setlocale(LC_NUMERIC, "C"); // set the locale for LC_NUMERIC only
    QLocale::setDefault( QLocale(QLocale::English, QLocale::UnitedStates) );
}

// --list-models: one line per model, tab-separated so that scripts can cut it.
static bool
printModelList()
{
    try {
        const std::shared_ptr<const ModelRegistry> registry = ModelRegistry::process();
        std::cout << "id\ttask\tstatus\tsize\tweights licence\ttraining-data licence\tosaid" << std::endl;
        for (const AiModelEntry& entry : registry->models()) {
            const bool installed = registry->status(entry.id) == AiModelStatus::eInstalled;
            std::cout << entry.id << '\t' << aiModelTaskName(entry.task) << '\t' << (installed ? "Installed" : "Missing")
                      << '\t' << entry.downloadSize() << '\t' << entry.weightsLicence << '\t' << entry.trainingDataLicence
                      << '\t' << entry.osaid << std::endl;
        }
    } catch (const ModelRegistryError& e) {
        std::cerr << "Cannot read the AI model list: " << e.what() << std::endl;

        return false;
    }

    return true;
}

static bool
downloadModel(const std::string& id)
{
    try {
        std::string error;
        if (!ModelDownloader::process()->download(id, &error)) {
            std::cerr << "Cannot download the AI model " << id << ": " << error << std::endl;

            return false;
        }
        const AiModelResolution resolution = ModelDownloader::process()->registry()->resolve(id);
        std::cout << "Installed the AI model " << id << " in " << resolution.directory << std::endl;
    } catch (const ModelRegistryError& e) {
        std::cerr << "Cannot read the AI model list: " << e.what() << std::endl;

        return false;
    }

    return true;
}

bool
AppManager::loadInternal(const CLArgs& cl)
{
    assert(!_imp->_loaded);

    _imp->_binaryPath = QCoreApplication::applicationDirPath();
    assert(StrUtils::is_utf8(_imp->_binaryPath.toStdString().c_str()));

    registerEngineMetaTypes();
    registerGuiMetaTypes();
    geoInitializeOpenVDB();

    qApp->setOrganizationName( QString::fromUtf8(NATRON_ORGANIZATION_NAME) );
    qApp->setOrganizationDomain( QString::fromUtf8(NATRON_ORGANIZATION_DOMAIN) );
    qApp->setApplicationName( QString::fromUtf8(NATRON_APPLICATION_NAME) );

    //Set it once setApplicationName is set since it relies on it
    refreshDiskCacheLocation();

    // Set the locale AGAIN, because Qt resets it in the QCoreApplication constructor and in Py_InitializeEx
    // see http://doc.qt.io/qt-4.8/qcoreapplication.html#locale-settings
    setApplicationLocale();
    
    Log::instance(); //< enable logging
    bool mustSetSignalsHandlers = true;

# ifdef __NATRON_UNIX__
    if (mustSetSignalsHandlers) {
        setShutDownSignal(SIGINT);   // shut down on ctrl-c
        setShutDownSignal(SIGTERM);   // shut down on killall
#     if defined(__NATRON_LINUX__) && !defined(__FreeBSD__)
        setSigSegvSignal();
#     endif
    }
# else
    Q_UNUSED(mustSetSignalsHandlers);
# endif


    _imp->_settings = std::make_shared<Settings>();
    _imp->_settings->initializeKnobsPublic();

    StartupGLDiag::logActiveSwitches();

    // Probed even when the rendering requirements are not met, since the
    // About window and the requirements message list what was found.
    if (_imp->hasInitializedOpenGLFunctions) {
        _imp->probeOpenGLRenderersOnce();
        for (std::list<OpenGLRendererInfo>::iterator it = _imp->openGLRenderers.begin(); it != _imp->openGLRenderers.end(); ++it) {
            qDebug() << "Found OpenGL Renderer:" << it->rendererName.c_str() << ", Vendor:" << it->vendorName.c_str()
                     << ", OpenGL Version:" << it->glVersionString.c_str() << ", Max. Texture Size" << it->maxTextureSize <<
                ",Max GPU Memory:" << printAsRAM(it->maxMemBytes);;
        }
    }
    // setenv races with getenv on other threads, and the GPU context starts one, so the token must be set first.
#ifdef NATRON_HAVE_GPU
    gpu::requestTransferOnlyFamily();
#endif
    const std::vector<GpuDeviceSummary> gpuDevices = enumerateGpuDevices();
    _imp->_settings->populateGpuDevices(gpuDevices);

    // Settings: we must load these and set the custom settings (using python) ASAP, before creating the OFX Plugin Cache
    // Settings: always call restoreSettings, but call restoreKnobsFromSettings conditionally
    // Call restore after initializing knobs
    _imp->_settings->restoreSettings( cl.isLoadedUsingDefaultSettings() );

    // Model commands need no project, plug-ins or GPU, so they run and exit here.
    if (cl.isListModels() || !cl.getDownloadModelId().isEmpty()) {
        bool ok = true;
        if (!cl.getDownloadModelId().isEmpty()) {
            ok = downloadModel(cl.getDownloadModelId().toStdString());
        }
        if (ok && cl.isListModels()) {
            ok = printModelList();
        }

        return ok;
    }
    {
        const GpuResolvedMode gpuMode = GpuContext::resolveMode(_imp->_settings->getGpuComputeMode(), std::getenv("NATRON_GPU"));
        const std::string gpuDeviceId = _imp->_settings->getGpuDevice();
        const std::string gpuSelector = gpuSelectorForDeviceId(gpuDevices, gpuDeviceId);

        const GpuDeviceSummary* chosenDevice = nullptr;
        if (!gpuSelector.empty()) {
            for (const GpuDeviceSummary& d : gpuDevices) {
                if (std::to_string(d.index) == gpuSelector) {
                    chosenDevice = &d;
                    break;
                }
            }
        }

        // Under Auto the GL suite never uses a software renderer; only NATRON_GPU=force allows one.
        const GLRendererPick glPick = OSGLContext::pickRenderer(_imp->openGLRenderers, chosenDevice, gpuMode == GpuResolvedMode::Force);
        const bool glEnabled = gpuMode != GpuResolvedMode::Off && glPick.enabled && isOpenGLLoaded();
        // Before the render threads exist: the GL suite's worker contexts are made current and compile on them.
        if (glEnabled && glPick.software) {
            boost_adaptbx::floating_point::note_software_renderer();
        }
        const std::string glStatus = glEnabled ? glPick.reason : "GL suite disabled (" + glPick.reason + ")";
        _imp->renderingContextPool->setRenderingState(glEnabled, glPick.rendererID, glStatus);
        _imp->_settings->setGpuStatus(_imp->renderingContextPool->getRendererStatus());
        qInfo().noquote() << QString::fromUtf8("GPU: Preferences device \"%1\" (%2); OpenGL renderer: %3")
                                 .arg(QString::fromStdString(gpuDeviceId.empty() ? std::string("auto") : gpuDeviceId))
                                 .arg(chosenDevice ? QString::fromStdString(chosenDevice->name) : QString::fromUtf8("none selected"))
                                 .arg(QString::fromStdString(glStatus));

        GpuContextOptions gpuOptions;
        gpuOptions.mode = gpuMode;
        gpuOptions.device = gpuSelector;
        gpuOptions.memoryBudgetMB = _imp->_settings->getGpuMemoryBudgetMB();
        _imp->gpuContext.reset(new GpuContext(gpuOptions));
    }
    // The scheduler enables GPU placement when it is created, which must happen before the first frame is placed.
    getRenderScheduler();
    if (cl.isLoadedUsingDefaultSettings()) {
        _imp->_settings->setSaveSettings(false);
    }

    _imp->declareSettingsToPython();

    // executeCommandLineSettingCommands
    {
        const std::list<std::string>& commands = cl.getSettingCommands();

        // do not save settings if there is a --setting option
        if ( !commands.empty() ) {
            _imp->_settings->setSaveSettings(false);
        }
        for (std::list<std::string>::const_iterator it = commands.begin(); it != commands.end(); ++it) {
            std::string err;
            std::string output;
            bool ok  = NATRON_PYTHON_NAMESPACE::interpretPythonScript(*it, &err, &output);
            if (!ok) {
                const QString sp( QString::fromUtf8(" ") );
                QString m = tr("Failed to execute the following Python command:") + sp +
                QString::fromUtf8( it->c_str() ) + sp +
                tr("Error:") + sp +
                QString::fromUtf8( err.c_str() );
                throw std::runtime_error( m.toStdString() );
            } else if ( !output.empty() ) {
                std::cout << output << std::endl;
            }
        }
    }

    InferenceSession::prepareFormatChoice();

    ///basically show a splashScreen load fonts etc...
    return initGui(cl);
} // loadInternal

const std::list<OpenGLRendererInfo>&
AppManager::getOpenGLRenderers() const
{
    return _imp->openGLRenderers;
}

void
AppManager::setPluginsUseInputImageCopyToRender(bool b)
{
    _imp->pluginsUseInputImageCopyToRender = b;
}

bool
AppManager::isCopyInputImageForPluginRenderEnabled() const
{
    return _imp->pluginsUseInputImageCopyToRender;
}

bool
AppManager::isOnWayland() const
{
    return _imp->onWayland;
}

bool
AppManager::isOpenGLLoaded() const
{
    QMutexLocker k(&_imp->openGLFunctionsMutex);

    return _imp->hasInitializedOpenGLFunctions;
}

bool
AppManager::isTextureFloatSupported() const
{
    return _imp->glHasTextureFloat;
}

bool
AppManager::hasOpenGLForRequirements(OpenGLRequirementsTypeEnum type, QString* missingOpenGLError ) const
{
    std::map<OpenGLRequirementsTypeEnum,AppManagerPrivate::OpenGLRequirementsData>::const_iterator found =  _imp->glRequirements.find(type);
    assert(found != _imp->glRequirements.end());
    if (found == _imp->glRequirements.end()) {
        return false;
    }
    if (missingOpenGLError && !found->second.hasRequirements) {
        *missingOpenGLError = found->second.error;
    }
    return found->second.hasRequirements;
}

bool
AppManager::initializeOpenGLFunctionsOnce(bool createOpenGLContext)
{
    QMutexLocker k(&_imp->openGLFunctionsMutex);

    if (!_imp->hasInitializedOpenGLFunctions) {
        // Everything below is the GL driver's own code or glue to it. Software rasterisers such as
        // Mesa's llvmpipe raise FE_INVALID/FE_DIVBYZERO compiling their built-in shaders as the context
        // is made and first used, and the main thread traps those in a debug build.
        const boost_adaptbx::floating_point::FpTrapGuard noTraps;
        OSGLContextPtr glContext;
        bool checkRenderingReq = true;
        if (createOpenGLContext) {
            try {
                _imp->initGLAPISpecific();

                // The default renderer: the one picked in the settings is only known once they are loaded.
                glContext = std::make_shared<OSGLContext>(FramebufferConfig(), nullptr, GLVersion.major, GLVersion.minor, GLRendererID());
                glContext->setContextCurrentNoRender();

            } catch (const std::exception& e) {
                std::cerr << "Error while loading OpenGL: " << e.what() << std::endl;
                std::cerr << "OpenGL rendering is disabled. " << std::endl;
                AppManagerPrivate::OpenGLRequirementsData& vdata = _imp->glRequirements[eOpenGLRequirementsTypeViewer];
                AppManagerPrivate::OpenGLRequirementsData& rdata = _imp->glRequirements[eOpenGLRequirementsTypeRendering];
                rdata.hasRequirements = false;
                vdata.hasRequirements = false;
                vdata.error = tr("Error while creating OpenGL context: %1").arg(QString::fromUtf8(e.what()));
                rdata.error = tr("Error while creating OpenGL context: %1").arg(QString::fromUtf8(e.what()));
                _imp->addOpenGLRequirementsString(rdata.error, eOpenGLRequirementsTypeRendering);
                _imp->addOpenGLRequirementsString(vdata.error, eOpenGLRequirementsTypeViewer);
                checkRenderingReq = false;
            }
            if (!glContext) {
                return false;
            }
        }

        // The following requires a valid OpenGL context to be created
        _imp->initGl(checkRenderingReq);
        if (createOpenGLContext) {
            if (hasOpenGLForRequirements(eOpenGLRequirementsTypeRendering)) {
                try {
                    OSGLContext::checkOpenGLVersion();
                } catch (const std::exception& e) {
                    AppManagerPrivate::OpenGLRequirementsData& data = _imp->glRequirements[eOpenGLRequirementsTypeRendering];
                    data.hasRequirements = false;
                    if ( !data.error.isEmpty() ) {
                        data.error = QString::fromUtf8( e.what() );
                    }
                }
            }

            glContext->unsetCurrentContextNoRender();
            glContext.reset();
        } else {
            updateAboutWindowLibrariesVersion();
        }

        return true;
    }

    return false;
}

#ifdef __NATRON_WIN32__
const OSGLContext_wgl_data*
AppManager::getWGLData() const
{
    return _imp->wglInfo.get();
}

#endif
#ifdef __NATRON_LINUX__
const OSGLContext_egl_data*
AppManager::getEGLData() const
{
    return _imp->eglInfo.get();
}

const OSGLContext_glx_data*
AppManager::getGLXData() const
{
    return _imp->glxInfo.get();
}

#endif


bool
AppManager::initGui(const CLArgs& cl)
{
    ///In background mode, directly call the rest of the loading code
    return loadInternalAfterInitGui(cl);
}

static CacheDiskTierPtr
openNodeCacheDiskTier(const Settings& settings)
{
    const U64 sizeBytes = settings.getDiskTierSizeBytes();
    const char* const envSwitch = std::getenv("NATRON_CACHE_DISK_TIER");

    if ((sizeBytes == 0) || (envSwitch && (std::strcmp(envSwitch, "off") == 0))) {
        return CacheDiskTierPtr();
    }

    // Files of another build are not read, so every build needs only tell itself apart. Executables
    // that cannot be stamped share a directory rather than leave a new one behind every launch, and
    // since nothing then proves what wrote its files, such a session adds none.
    bool stamped = false;
    const U64 stamp = Plugin::runningExecutablesStamp(&stamped);
    const std::string build = std::string(NATRON_VERSION_STRING) + GIT_COMMIT + (stamped ? std::to_string(stamp) : std::string("unstamped"));
    char buildId[17];
    std::snprintf(buildId, sizeof(buildId), "%016llx",
                  (unsigned long long)CacheDiskTier::hashBytes(build.data(), build.size()));

    CacheDiskTier::Config config;
    config.root = settings.getDiskTierLocation();
    config.buildId = buildId;
    config.sizeBytes = sizeBytes;
    config.publish = stamped;

    std::string warning;
    CacheDiskTierPtr tier = CacheDiskTier::openWithFallback(config, Settings::defaultDiskTierLocation(), &warning);
    if (!warning.empty()) {
        qWarning("%s", warning.c_str());
    }

    return tier;
}

bool
AppManager::loadInternalAfterInitGui(const CLArgs& cl)
{
    // Never stopped: render threads may still hold it at exit, and each line is flushed as written.
    RotoRenderProfile::startFromEnvironment();
    try {
        size_t maxCacheRAM = _imp->_settings->getRamMaximumPercent() * getSystemTotalRAM();
        U64 viewerCacheSize = _imp->_settings->getMaximumViewerDiskCacheSize();
        U64 maxDiskCacheNode = _imp->_settings->getMaximumDiskCacheNodeSize();
        U64 maxGeoDetailCache = _imp->_settings->getMaximumGeoDetailCacheSize();

        _imp->_nodeCache = std::make_shared<Cache<Image> >("NodeCache", NATRON_CACHE_VERSION, maxCacheRAM, 1.);
        _imp->_nodeCache->useEvictionScore();
        _imp->_nodeCache->setDiskTier(openNodeCacheDiskTier(*_imp->_settings));
        setNodeCachePinBudget(maxDiskCacheNode);
        _imp->_viewerCache = std::make_shared<Cache<FrameEntry>>("ViewerCache", NATRON_CACHE_VERSION, viewerCacheSize, 0.);
        // RAM-only with its own budget, so geometry can never evict the image caches.
        _imp->_geoDetailCache = std::make_shared<Cache<GeoDetailCacheEntry>>("GeoDetailCache", NATRON_CACHE_VERSION, maxGeoDetailCache, 1.);
        _imp->setViewerCacheTileSize();
    } catch (std::logic_error&) {
        // ignore
    }

    int oldCacheVersion = 0;
    {
        QSettings settings( QString::fromUtf8(NATRON_ORGANIZATION_NAME), QString::fromUtf8(NATRON_APPLICATION_NAME) );

        if ( settings.contains( QString::fromUtf8(kNatronCacheVersionSettingsKey) ) ) {
            oldCacheVersion = settings.value( QString::fromUtf8(kNatronCacheVersionSettingsKey) ).toInt();
        }
        settings.setValue(QString::fromUtf8(kNatronCacheVersionSettingsKey), NATRON_CACHE_VERSION);
    }

    if (cl.isCacheClearRequestedOnLaunch()) {
        setLoadingStatus( tr("Clearing the image cache...") );
        wipeAndCreateDiskCacheStructure();
    } else if (oldCacheVersion != NATRON_CACHE_VERSION) {
        // Not the node cache's disk tier: peers may be using its files right now, and every build
        // already keeps to its own.
        setLoadingStatus(tr("Clearing the image cache..."));
        abortAnyProcessing();
        clearDiskCache();
        rebuildDiskCacheStructure();
    } else {
        setLoadingStatus( tr("Restoring the image cache...") );
        _imp->restoreCaches();
    }

    if (cl.isOpenFXCacheClearRequestedOnLaunch()) {
        setLoadingStatus( tr("Clearing the OpenFX Plugins cache...") );
        clearPluginsLoadedCache();
    } else {
        setLoadingStatus( tr("Loading plugin cache...") );
    }


    ///Set host properties after restoring settings since it depends on the host name.
    try {
        _imp->ofxHost->setProperties();
    } catch (std::logic_error&) {
        // ignore
    }

    /*loading all plugins*/
    try {
        loadAllPlugins();
        _imp->loadBuiltinFormats();
    } catch (std::logic_error&) {
        // ignore
    }

    if ( isBackground() && !cl.getIPCPipeName().isEmpty() ) {
        _imp->initProcessInputChannel( cl.getIPCPipeName() );
    }


    if ( cl.isInterpreterMode() ) {
        _imp->_appType = eAppTypeInterpreter;
    } else if ( isBackground() ) {
        if ( !cl.getScriptFilename().isEmpty() ) {
            if ( !cl.getIPCPipeName().isEmpty() ) {
                _imp->_appType = eAppTypeBackgroundAutoRunLaunchedFromGui;
            } else {
                _imp->_appType = eAppTypeBackgroundAutoRun;
            }
        } else {
            _imp->_appType = eAppTypeBackground;
        }
    } else {
        _imp->_appType = eAppTypeGui;
    }

    //Now that the locale is set, re-parse the command line arguments because the filenames might have non UTF-8 encodings
    CLArgs args;
    if ( !cl.getScriptFilename().isEmpty() ) {
        const QStringList& appArgs = qApp->arguments();
        args = CLArgs( appArgs, cl.isBackgroundMode() );
    } else {
        args = cl;
    }

    AppInstancePtr mainInstance = newAppInstance(args, false);

    hideSplashScreen();

    if (!mainInstance) {
        qApp->quit();

        return false;
    } else {
        onLoadCompleted();

        const bool photoWorker = !cl.getPhotoThumbnailWorker().isEmpty();
        bool workerOk = true;
        if (photoWorker) {
            workerOk = runPhotoThumbnailWorker(cl.getPhotoThumbnailWorker()) == 0;
        }

        ///In background project auto-run the rendering is finished at this point, just exit the instance
        if ((photoWorker || (_imp->_appType == eAppTypeBackgroundAutoRun) || (_imp->_appType == eAppTypeBackgroundAutoRunLaunchedFromGui) || (_imp->_appType == eAppTypeInterpreter)) && mainInstance) {
            bool wasKilled = true;
            const AppInstanceVec& instances = appPTR->getAppInstances();
            for (AppInstanceVec::const_iterator it = instances.begin(); it != instances.end(); ++it) {
                if ( (*it == mainInstance) ) {
                    wasKilled = false;
                }
            }
            // The interpreter reset its projects before Python finalised; resetting again would run
            // the close callback without Python.
            if (!wasKilled && (_imp->_appType != eAppTypeInterpreter)) {
                try {
                    mainInstance->getProject()->reset(true/*aboutToQuit*/, true /*blocking*/);
                } catch (std::logic_error&) {
                    // ignore
                }
            }
            if (!wasKilled) {
                try {
                    mainInstance->quitNow();
                } catch (std::logic_error&) {
                    // ignore
                }
            }
        }

        return workerOk;
    }
} // AppManager::loadInternalAfterInitGui

void
AppManager::onViewerTileCacheSizeChanged()
{
    if (_imp->_viewerCache) {
        _imp->_viewerCache->clear();
        _imp->setViewerCacheTileSize();
    }
}

void
AppManagerPrivate::setViewerCacheTileSize()
{
    if (!_viewerCache) {
        return;
    }
    std::size_t tileSize =  (std::size_t)ipow( 2, _settings->getViewerTilesPowerOf2() );

    // Viewer tiles are always RGBA
    tileSize = tileSize * tileSize * 4;


    ImageBitDepthEnum viewerDepth = _settings->getViewersBitDepth();
    switch (viewerDepth) {
        case eImageBitDepthFloat:
        case eImageBitDepthHalf:
            tileSize *= sizeof(float);
            break;
        default:
            break;
    }
    _viewerCache->setTiled(true, tileSize);
}

AppInstancePtr
AppManager::newAppInstanceInternal(const CLArgs& cl,
                                   bool alwaysBackground,
                                   bool makeEmptyInstance)
{
    AppInstancePtr instance;

    if (!alwaysBackground) {
        instance = makeNewInstance(_imp->_availableID);
    } else {
        instance = std::make_shared<AppInstance>(_imp->_availableID);
    }

    {
        QMutexLocker k(&_imp->_appInstancesMutex);
        _imp->_appInstances.push_back(instance);
    }

    setAsTopLevelInstance( instance->getAppID() );

    ++_imp->_availableID;

    try {
        instance->load(cl, makeEmptyInstance);
    } catch (const std::exception & e) {
        Dialogs::errorDialog( NATRON_APPLICATION_NAME, e.what(), false );
        removeInstance(_imp->_availableID);
        instance.reset();
        --_imp->_availableID;

        return instance;
    } catch (...) {
        Dialogs::errorDialog( NATRON_APPLICATION_NAME, tr("Cannot load project").toStdString(), false );
        removeInstance(_imp->_availableID);
        instance.reset();
        --_imp->_availableID;

        return instance;
    }

    ///flag that we finished loading the Appmanager even if it was already true
    _imp->_loaded = true;

    return instance;
}

AppInstancePtr
AppManager::newBackgroundInstance(const CLArgs& cl,
                                  bool makeEmptyInstance)
{
    return newAppInstanceInternal(cl, true, makeEmptyInstance);
}

AppInstancePtr
AppManager::newAppInstance(const CLArgs& cl,
                           bool makeEmptyInstance)
{
    return newAppInstanceInternal(cl, false, makeEmptyInstance);
}

AppInstancePtr
AppManager::getAppInstance(int appID) const
{
    QMutexLocker k(&_imp->_appInstancesMutex);

    for (AppInstanceVec::const_iterator it = _imp->_appInstances.begin(); it != _imp->_appInstances.end(); ++it) {
        if ( (*it)->getAppID() == appID ) {
            return *it;
        }
    }

    return AppInstancePtr();
}

int
AppManager::getNumInstances() const
{
    QMutexLocker k(&_imp->_appInstancesMutex);

    return (int)_imp->_appInstances.size();
}

const AppInstanceVec &
AppManager::getAppInstances() const
{
    assert( QThread::currentThread() == qApp->thread() );

    return _imp->_appInstances;
}

void
AppManager::removeInstance(int appID)
{
    int newApp = -1;
    {
        QMutexLocker k(&_imp->_appInstancesMutex);
        for (AppInstanceVec::iterator it = _imp->_appInstances.begin(); it != _imp->_appInstances.end(); ++it) {
            if ( (*it)->getAppID() == appID ) {
                _imp->_appInstances.erase(it);
                break;
            }
        }

        if ( !_imp->_appInstances.empty() ) {
            newApp = _imp->_appInstances.front()->getAppID();
        }
    }

    if (newApp != -1) {
        setAsTopLevelInstance(newApp);
    }
}

AppManager::AppTypeEnum
AppManager::getAppType() const
{
    return _imp->_appType;
}

void
AppManager::clearPlaybackCache()
{
    if (!_imp->_viewerCache) {
        return;
    }
    _imp->_viewerCache->clearInMemoryPortion();
    clearLastRenderedTextures();
}

void
AppManager::clearViewerCache()
{
    if (!_imp->_viewerCache) {
        return;
    }

    _imp->_viewerCache->clear();
}

void
AppManager::clearDiskCache()
{
    if (!_imp->_viewerCache) {
        return;
    }

    clearLastRenderedTextures();
    _imp->_viewerCache->clear();
    if (_imp->_nodeCache) {
        _imp->_nodeCache->clearPins();
    }
    geoClearVDBCacheDirectory();
}

void
AppManager::clearNodeCache()
{
    AppInstanceVec copy;
    {
        QMutexLocker k(&_imp->_appInstancesMutex);
        copy = _imp->_appInstances;
    }

    for (AppInstanceVec::iterator it = copy.begin(); it != copy.end(); ++it) {
        (*it)->clearAllLastRenderedImages();
    }
    _imp->_nodeCache->clear();
}

void
AppManager::clearPluginsLoadedCache()
{
    _imp->ofxHost->clearPluginsLoadedCache();
}

void
AppManager::freeGpuMemory()
{
    SceneCaches::releaseRenderEnginesGpuMemory();
    SceneCaches::releaseLiveTextures();
    releaseSceneViewEngines(false);
    if (_imp->gpuContext) {
        _imp->gpuContext->releaseIdleMemory();
    }
}

void
AppManager::clearAllCaches()
{
    clearCaches(false);
}

void
AppManager::clearAllCachesInRam()
{
    clearCaches(true);
}

void
AppManager::clearCaches(bool inRamOnly)
{
    AppInstanceVec copy;
    {
        QMutexLocker k(&_imp->_appInstancesMutex);
        copy = _imp->_appInstances;
    }

    for (AppInstanceVec::iterator it = copy.begin(); it != copy.end(); ++it) {
        (*it)->abortAllViewers();
    }

    // A holder's queued cleanup names it by cache ID, which a node created after the clear may
    // reuse; run them all now so none removes that node's fresh entries later.
    if (_imp->_nodeCache) {
        _imp->_nodeCache->waitForDeleterThread();
    }
    if (_imp->_viewerCache) {
        _imp->_viewerCache->waitForDeleterThread();
    }
    if (_imp->_geoDetailCache) {
        _imp->_geoDetailCache->waitForDeleterThread();
    }

    if (inRamOnly) {
        clearLastRenderedTextures();
        if (_imp->_viewerCache) {
            _imp->_viewerCache->clearInMemoryPortion();
        }
        for (AppInstanceVec::iterator it = copy.begin(); it != copy.end(); ++it) {
            (*it)->clearAllLastRenderedImages();
        }
        if (_imp->_nodeCache) {
            _imp->_nodeCache->clearInRam();
        }
    } else {
        clearDiskCache();
        clearNodeCache();
    }
    if (_imp->_geoDetailCache) {
        _imp->_geoDetailCache->clear();
    }
    SceneCaches::releaseIdleQueryStages();
    SceneCaches::releaseExpressionQueries();
    SceneCaches::releaseOverlayMaps(0);
    // Not freeGpuMemory(): the GPU pool's free buffers are what the next renders reuse.
    SceneCaches::releaseRenderEngines();
    SceneCaches::releaseLiveTextures();
    SceneCaches::releaseCpuRenderEngines();
    // A Storm view's engine is drawing and would only be made again by a full sync on the GUI
    // thread, but one kept behind another delegate holds the scene's GPU memory unused.
    releaseSceneViewEngines(true);

    ///for each app instance clear all its nodes cache
    for (AppInstanceVec::iterator it = copy.begin(); it != copy.end(); ++it) {
        (*it)->clearOpenFXPluginsCaches();
    }

    for (AppInstanceVec::iterator it = copy.begin(); it != copy.end(); ++it) {
        (*it)->renderAllViewers(true);
    }

    if (!inRamOnly) {
        Project::clearAutoSavesDir();
    }
}

void
AppManager::wipeAndCreateDiskCacheStructure()
{
    //Should be called on the main-thread because potentially can interact with rendering
    assert( QThread::currentThread() == qApp->thread() );

    abortAnyProcessing();

    clearAllCaches();
    rebuildDiskCacheStructure();
}

void
AppManager::rebuildDiskCacheStructure()
{
    assert(_imp->_viewerCache);
    _imp->cleanUpCacheDiskStructure( _imp->_viewerCache->getCachePath() , true);
}

AppInstancePtr
AppManager::getTopLevelInstance () const
{
    QMutexLocker k(&_imp->_appInstancesMutex);

    for (AppInstanceVec::const_iterator it = _imp->_appInstances.begin(); it != _imp->_appInstances.end(); ++it) {
        if ( (*it)->getAppID() == _imp->_topLevelInstanceID ) {
            return *it;
        }
    }

    return AppInstancePtr();
}

void
AppManager::setRenderFailed()
{
    QMutexLocker k(&_imp->renderFailedMutex);

    _imp->renderFailed = true;
}

bool
AppManager::hasRenderFailed() const
{
    QMutexLocker k(&_imp->renderFailedMutex);

    return _imp->renderFailed;
}

bool
AppManager::isLoaded() const
{
    return _imp->_loaded;
}

void
AppManager::abortAnyProcessing()
{
    AppInstanceVec copy;
    {
        QMutexLocker k(&_imp->_appInstancesMutex);
        copy = _imp->_appInstances;
    }

    for (AppInstanceVec::iterator it = copy.begin(); it != copy.end(); ++it) {
        (*it)->getProject()->quitAnyProcessingForAllNodes_non_blocking();
    }
}

bool
AppManager::writeToOutputPipe(const QString & longMessage,
                              const QString & shortMessage,
                              bool printIfNoChannel)
{
    if (!_imp->_backgroundIPC) {
        if (printIfNoChannel) {
            QMutexLocker k(&_imp->errorLogMutex);
            ///Don't use qdebug here which is disabled if QT_NO_DEBUG_OUTPUT is defined.
            std::cout << longMessage.toStdString() << std::endl;
        }

        return false;
    }
    _imp->_backgroundIPC->writeToOutputChannel(shortMessage);

    return true;
}

void
AppManager::setApplicationsCachesMaximumMemoryPercent(double p)
{
    // A --setting is applied before the caches exist; they are then made with the new value.
    if (!_imp->_nodeCache) {
        return;
    }
    setApplicationsCachesMaximumMemoryBytes(static_cast<U64>(p * getSystemTotalRAM_conditionnally()));
}

void
AppManager::setApplicationsCachesMaximumMemoryBytes(U64 bytes)
{
    if (!_imp->_nodeCache) {
        return;
    }
    _imp->_nodeCache->setMaximumCacheSize(bytes);
    _imp->_nodeCache->setMaximumInMemorySize(1);
}

U64
AppManager::getApplicationsCachesMaximumMemoryBytes() const
{
    return _imp->_nodeCache ? _imp->_nodeCache->getMaximumSize() : 0;
}

void
AppManager::setApplicationsCachesMaximumViewerDiskSpace(unsigned long long size)
{
    _imp->_viewerCache->setMaximumCacheSize(size);
}

void
AppManager::setNodeCachePinBudget(U64 bytes)
{
    if (_imp->_nodeCache && _imp->_nodeCache->diskTier()) {
        _imp->_nodeCache->diskTier()->setPinBudget(bytes);
    }
}

void
AppManager::setApplicationsCachesMaximumGeoDetailCacheSize(unsigned long long size)
{
    _imp->_geoDetailCache->setMaximumCacheSize(size);
    _imp->_geoDetailCache->setMaximumInMemorySize(1);
}

void
AppManager::loadAllPlugins()
{
    assert( _imp->_plugins.empty() );
    assert( _imp->_formats.empty() );

    // Load plug-ins bundled into Natron
    loadBuiltinNodePlugins();

    // Load OpenFX plug-ins
    _imp->ofxHost->loadOFXPlugins();

    // Load PyPlugs and init.py scripts
    // Should be done after settings are declared
    loadPythonGroups();

    _imp->_settings->restorePluginSettings();


    onAllPluginsLoaded();
}

void
AppManager::onAllPluginsLoaded()
{
    //We try to make nicer plug-in labels, only do this if the user use Natron with some sort of interaction (either command line
    //or GUI, otherwise don't bother doing this)

    AppManager::AppTypeEnum appType = appPTR->getAppType();

    if ( (appType != AppManager::eAppTypeBackground) &&
         ( appType != AppManager::eAppTypeGui) &&
         ( appType != AppManager::eAppTypeInterpreter) ) {
        return;
    }

    //Make sure there is no duplicates with the same label
    const PluginsMap& plugins = getPluginsList();
    for (PluginsMap::const_iterator it = plugins.begin(); it != plugins.end(); ++it) {
        assert( !it->second.empty() );
        if (it->second.empty()) {
            continue;
        }
        PluginVersionsOrdered::reverse_iterator first = it->second.rbegin();
        bool isUserCreatable = false;
        for (PluginVersionsOrdered::reverse_iterator itver = it->second.rbegin(); itver != it->second.rend(); ++itver) {
            if ( (*itver)->getIsUserCreatable() ) {
                isUserCreatable = true;
            } else {
                (*itver)->setLabelWithoutSuffix( (*itver)->getPluginLabel() );
            }
        }
        if (!isUserCreatable) {
            continue;
        }

        QString labelWithoutSuffix = Plugin::makeLabelWithoutSuffix( (*first)->getPluginLabel() );

        //Find a duplicate
        for (PluginsMap::const_iterator it2 = plugins.begin(); it2 != plugins.end(); ++it2) {
            if (it->first == it2->first) {
                continue;
            }


            PluginVersionsOrdered::reverse_iterator other = it2->second.rbegin();
            bool isOtherUserCreatable = false;
            for (PluginVersionsOrdered::reverse_iterator it2ver = it2->second.rbegin(); it2ver != it2->second.rend(); ++it2ver) {
                if ( (*it2ver)->getIsUserCreatable() ) {
                    isOtherUserCreatable = true;
                    break;
                }
            }

            if (!isOtherUserCreatable) {
                continue;
            }

            QString otherLabelWithoutSuffix = Plugin::makeLabelWithoutSuffix( (*other)->getPluginLabel() );
            if (otherLabelWithoutSuffix == labelWithoutSuffix) {
                QString otherGrouping = (*other)->getGrouping().join( QChar::fromLatin1('/') );
                const QStringList& thisGroupingSplit = (*first)->getGrouping();
                QString thisGrouping = thisGroupingSplit.join( QChar::fromLatin1('/') );
                if (otherGrouping == thisGrouping) {
                    labelWithoutSuffix = (*first)->getPluginLabel();
                }
                break;
            }
        }


        for (PluginVersionsOrdered::reverse_iterator itver = it->second.rbegin(); itver != it->second.rend(); ++itver) {
            if ( (*itver)->getIsUserCreatable() ) {
                (*itver)->setLabelWithoutSuffix(labelWithoutSuffix);
                onPluginLoaded(*itver);
            }
        }
    }
} // AppManager::onAllPluginsLoaded

Plugin*
AppManager::registerBuiltInEffect(const EffectInstancePtr& node,
                                  void (*buildEffect)(),
                                  const QString& iconPath,
                                  bool isDeprecated,
                                  bool internalUseOnly)
{
    std::map<std::string, void (*)()> functions;

    functions.insert(std::make_pair("BuildEffect", buildEffect));
    LibraryBinary *binary = new LibraryBinary(functions);
    assert(binary);

    std::list<std::string> grouping;
    node->getPluginGrouping(&grouping);
    QStringList qgrouping;

    for (std::list<std::string>::iterator it = grouping.begin(); it != grouping.end(); ++it) {
        qgrouping.push_back( QString::fromUtf8( it->c_str() ) );
    }

    // Empty since statically bundled
    QString resourcesPath = QString();
    Plugin* p = registerPlugin(resourcesPath, qgrouping, QString::fromUtf8( node->getPluginID().c_str() ), QString::fromUtf8( node->getPluginLabel().c_str() ),
                               iconPath, QStringList(), node->isReader(), node->isWriter(), binary, node->renderThreadSafety() == eRenderSafetyUnsafe, node->getMajorVersion(), node->getMinorVersion(), isDeprecated);
    std::list<PluginActionShortcut> shortcuts;
    node->getPluginShortcuts(&shortcuts);
    p->setShorcuts(shortcuts);
    std::vector<std::string> searchAliases;
    node->getPluginSearchAliases(&searchAliases);
    p->setSearchAliases(searchAliases);

    PluginOpenGLRenderSupport glSupport = node->supportsOpenGLRender();
    p->setOpenGLRenderSupport(glSupport);

    if (internalUseOnly) {
        p->setForInternalUseOnly(true);
    }
    if (dynamic_cast<const NodeGroup*>(node.get())) {
        // A group's inputs are its Input nodes, and it has none until it is created.
        p->setFirstInputDataKind(true, eDataKindPolymorphic);
        p->setInputDataKinds({ eDataKindPolymorphic });
        p->setOutputDataKind(eDataKindPolymorphic);
    } else {
        p->setOutputDataKind(node->getOutputDataKind());
        p->setFirstInputDataKind(node->getNInputs() > 0, (node->getNInputs() > 0) ? node->getInputDataKind(0) : eDataKindImage);
        std::vector<DataKindEnum> kinds;
        for (int i = 0; i < node->getNInputs(); ++i) {
            if (!node->isInputMask(i)) {
                kinds.push_back(node->getInputDataKind(i));
            }
        }
        p->setInputDataKinds(kinds);
    }

    return p;
}

template <typename PLUGIN>
void
AppManager::registerBuiltInPlugin(const QString& iconPath,
                                  bool isDeprecated,
                                  bool internalUseOnly)
{
    EffectInstancePtr node(PLUGIN::BuildEffect(NodePtr()));

    registerBuiltInEffect(node, (void (*)())&PLUGIN::BuildEffect, iconPath, isDeprecated, internalUseOnly);
}

template <typename PLUGIN>
void
AppManager::registerNativePlugin()
{
    EffectInstancePtr node(PLUGIN::BuildEffect(NodePtr()));
    // Through the built effect rather than PLUGIN: not every node exposes its spec as a static
    // member (Keyer's lives in its .cpp, MissingPluginNode builds its own).
    const NativeEffectBase* native = dynamic_cast<const NativeEffectBase*>(node.get());
    if (!native) {
        throw std::logic_error("A native node registration fragment names " + node->getPluginID() + ", which is not a NativeEffectBase");
    }
    const NodeSpec* spec = native->nodeSpec();

    Plugin* plugin = registerBuiltInEffect(node, (void (*)())&PLUGIN::BuildEffect, QString::fromUtf8(spec->icon.data(), static_cast<int>(spec->icon.size())), spec->deprecated, spec->internal);
    if (plugin) {
        plugin->setPrimPathKnob(std::string(spec->primPathKnob), spec->primPathKnobTakesPattern);
    }
}

void
AppManager::loadBuiltinNodePlugins()
{
    registerBuiltInPlugin<Backdrop>(QString::fromUtf8(NATRON_IMAGES_PATH "backdrop_icon.png"), false, false);
    registerBuiltInPlugin<TemplateNode>(QString(), false, true);
    registerBuiltInPlugin<GroupOutput>(QString::fromUtf8(NATRON_IMAGES_PATH "output_icon.png"), false, false);
    registerBuiltInPlugin<GroupInput>(QString::fromUtf8(NATRON_IMAGES_PATH "input_icon.png"), false, false);
    registerBuiltInPlugin<NodeGroup>(QString::fromUtf8(NATRON_IMAGES_PATH "group_icon.png"), false, false);
    registerBuiltInPlugin<Dot>(QString::fromUtf8(NATRON_IMAGES_PATH "dot_icon.png"), false, false);
    registerBuiltInPlugin<Anchor>(QString::fromUtf8(NATRON_IMAGES_PATH "dot_icon.png"), false, false);
    registerBuiltInPlugin<Link>(QString::fromUtf8(NATRON_IMAGES_PATH "dot_icon.png"), false, false);
    registerBuiltInPlugin<LocalLink>(QString::fromUtf8(NATRON_IMAGES_PATH "dot_icon.png"), false, false);
    registerBuiltInPlugin<DiskCacheNode>(QString::fromUtf8(NATRON_IMAGES_PATH "diskcache_icon.png"), false, false);
    registerBuiltInPlugin<RotoPaint>(QString::fromUtf8(NATRON_ICONS_PATH "lucide/brush.svg"), false, false);
    registerBuiltInPlugin<RotoNode>(QString::fromUtf8(NATRON_IMAGES_PATH "rotoNodeIcon.png"), false, false);
    registerBuiltInPlugin<RotoSmear>(QString::fromUtf8(""), false, true);
    registerBuiltInPlugin<PrecompNode>(QString::fromUtf8(NATRON_IMAGES_PATH "precompNodeIcon.png"), false, false);
    registerBuiltInPlugin<TrackerNode>(QString::fromUtf8(NATRON_IMAGES_PATH "trackerNodeIcon.png"), false, false);
    registerBuiltInPlugin<USDMaterialBuilder>(QString::fromUtf8(NATRON_IMAGES_PATH "NativeNodes/USDPreviewSurface.png"), false, false);
    NetworkBuilder::registerBuilderPlugin(PLUGINID_NATRON_USDMATERIALBUILDER, USDMaterialBuilder::builderTargets());
    USDEditMaterial::describePlugin(registerBuiltInEffect(EffectInstancePtr(USDEditMaterial::BuildEffect(NodePtr())), (void (*)())&USDEditMaterial::BuildEffect,
                                                          QString::fromUtf8(NATRON_IMAGES_PATH "NativeNodes/USDEditMaterial.png"), false, false));
    NetworkBuilder::registerBuilderPlugin(PLUGINID_NATRON_USDEDITMATERIAL, USDEditMaterial::builderTargets());
    registerBuiltInPlugin<GeoKernelGraph>(QString::fromUtf8(NATRON_IMAGES_PATH "NativeNodes/GeoKernel.png"), false, false);
    NetworkBuilder::registerBuilderPlugin(PLUGINID_NATRON_GEOKERNELGRAPH, GeoKernelGraph::builderTargets());
    registerBuiltInPlugin<ParticleKernelGraph>(QString::fromUtf8(NATRON_ICONS_PATH "natron/particle-kernel.svg"), false, false);
    NetworkBuilder::registerBuilderPlugin(PLUGINID_NATRON_PARTICLEKERNELGRAPH, ParticleKernelGraph::builderTargets());
    registerBuiltInPlugin<KernelGroup>(QString::fromUtf8(NATRON_IMAGES_PATH "group_icon.png"), false, true);
    NetworkBuilder::registerBuilderPlugin(PLUGINID_KERNEL_GROUP, KernelGroup::builderTargets(), true);
    registerBuiltInPlugin<CurveNetwork>(QString::fromUtf8(NATRON_IMAGES_PATH "NativeNodes/CurveNetwork.png"), false, false);
    NetworkBuilder::registerBuilderPlugin(PLUGINID_NATRON_CURVENETWORK, CurveNetwork::builderTargets());
    registerBuiltInPlugin<CurveKernelGraph>(QString::fromUtf8(NATRON_IMAGES_PATH "NativeNodes/CurveKernelGraph.png"), false, true);
    NetworkBuilder::registerBuilderPlugin(PLUGINID_CURVE_KERNELGRAPH, CurveKernelGraph::builderTargets(), false, CurveKernelGraph::hostTargets());
    registerBuiltInPlugin<ShaderGroup>(QString::fromUtf8(NATRON_IMAGES_PATH "group_icon.png"), false, true);
    NetworkBuilder::registerBuilderPlugin(PLUGINID_NATRON_SHADERGROUP, ShaderGroup::builderTargets(), true);
    registerBuiltInPlugin<JoinViewsNode>(QString::fromUtf8(NATRON_IMAGES_PATH "joinViewsNode.png"), false, false);
    registerBuiltInPlugin<OneViewNode>(QString::fromUtf8(NATRON_IMAGES_PATH "oneViewNode.png"), false, false);

#include "NativeRegistryAll.inc"

    if (qgetenv(kNatronGuiTestNodesEnvVar) == "1") {
        registerNativePlugin<OverlayTestNode>();
        registerNativePlugin<OverlayImageGuiTestNode>();
        PortTestNode::registerPlugins();
    }

    // One plug-in per shader of each renderer's manifest, created by ID and kept out of menus.
    (void)registerBuiltinShaderPlugins();
    registerKernelPortTypes();
    registerCurveNetPortTypes();
    registerCurveNetOutputPlugin();
    registerCurveNetConstantPlugin();
    registerCurveNetFetchPlugin();
    registerCurveNetImageSamplePlugin();
    registerCurveNetShapePlugin();
    registerCurveNetTrackPlugin();
    registerCurveNetCameraPlugin();
    registerCurveNetProjectPlugin();
    registerCurveNetGeometryPlugin();
    registerCurveNetExportPlugin();
    registerCurveNetWavePlugin();
    registerCurveNetNoisePlugin();
    registerCurveNetLimitPlugin();
    registerCurveNetSlopePlugin();
    registerCurveNetAreaPlugin();
    registerCurveNetFilterPlugin();
    registerCurveNetLagPlugin();
    registerCurveNetSpringPlugin();
    registerCurveNetShiftPlugin();
    registerCurveNetTrimPlugin();
    registerCurveNetStretchPlugin();
    registerCurveNetResamplePlugin();
    registerCurveNetCyclePlugin();
    registerCurveNetRenamePlugin();
    registerCurveNetDeletePlugin();
    registerCurveNetSwitchPlugin();
    registerCurveNetMergePlugin();
    registerCurveNetMathPlugin();
    registerCurveNetBlendPlugin();
    registerCurveNetLayerMixPlugin();
    registerCurveNetKeyedPlugin();
    registerCurveNetKernelPlugin();
    registerCurveNetExpressionPlugin();
    registerCurveNetViewerPlugin();
    (void)registerBuiltinKernelPlugins();
    registerKernelContextPlugins(GeoKernelContext::instance());
    registerKernelContextPlugins(ParticleKernelContext::instance());
    registerKernelContextPlugins(CurveKernelContext::instance());
    registerKernelParameterPlugin();
    registerKernelStructurePlugins();
    registerKernelGroupPlugins();
    registerShaderOutputPlugin();
    registerShaderParameterPlugin();
    registerShaderGroupPlugins();
    registerShaderSceneInputPlugin();
    registerShaderPlaceholderPlugin();

    // Registered in the background too, so that a script that loads and saves a project keeps its
    // viewers. Without a viewer widget a viewer never renders.
    registerBuiltInPlugin<ViewerInstance>(QString::fromUtf8(NATRON_IMAGES_PATH "viewer_icon.png"), false, false);
}

bool
AppManager::findAndRunScriptFile(const QString& path,
                     const QStringList& files,
                     const QString& script)
{
#ifdef NATRON_RUN_WITHOUT_PYTHON

    return false;
#endif
    for (QStringList::const_iterator it = files.begin(); it != files.end(); ++it) {
        if (*it == script) {
            QString absolutePath = path + *it;
            QFile file(absolutePath);
            if ( file.open(QIODevice::ReadOnly) ) {
                QTextStream ts(&file);
                QString content = ts.readAll();
                PythonGILLocker pgl;

                PyRun_SimpleString( content.toStdString().c_str() );


                PyObject* mainModule = NATRON_PYTHON_NAMESPACE::getMainModule();
                std::string error, output;

                ///Gui session, do stdout, stderr redirection
                PyObject *errCatcher = 0;
                PyObject *outCatcher = 0;

                if ( PyObject_HasAttrString(mainModule, "catchErr") ) {
                    errCatcher = PyObject_GetAttrString(mainModule, "catchErr"); //get our catchOutErr created above, new ref
                }

                if ( PyObject_HasAttrString(mainModule, "catchOut") ) {
                    outCatcher = PyObject_GetAttrString(mainModule, "catchOut"); //get our catchOutErr created above, new ref
                }

                PyErr_Print(); //make python print any errors

                PyObject *errorObj = 0;
                if (errCatcher) {
                    errorObj = PyObject_GetAttrString(errCatcher, "value"); //get the  stderr from our catchErr object, new ref
                    assert(errorObj);

                    error = NATRON_PYTHON_NAMESPACE::PyStringToStdString(errorObj);
                    PyObject* unicode = PyUnicode_FromString("");
                    PyObject_SetAttrString(errCatcher, "value", unicode);
                    Py_DECREF(errorObj);
                    Py_DECREF(errCatcher);
                }
                PyObject *outObj = 0;
                if (outCatcher) {
                    outObj = PyObject_GetAttrString(outCatcher, "value"); //get the stdout from our catchOut object, new ref
                    assert(outObj);
                    output = NATRON_PYTHON_NAMESPACE::PyStringToStdString(outObj);
                    PyObject* unicode = PyUnicode_FromString("");
                    PyObject_SetAttrString(outCatcher, "value", unicode);
                    Py_DECREF(outObj);
                    Py_DECREF(outCatcher);
                }


                if ( !error.empty() ) {
                    QString message(tr("Failed to load %1: %2").arg(absolutePath).arg(QString::fromUtf8( error.c_str() )) );
                    appPTR->writeToErrorLog_mt_safe(tr("Python Script"), QDateTime::currentDateTime(), message, false);
                    std::cerr << message.toStdString() << std::endl;

                    return false;
                }
                if ( !output.empty() ) {
                    QString message;
                    message.append(absolutePath);
                    message.append( QString::fromUtf8(": ") );
                    message.append( QString::fromUtf8( output.c_str() ) );
                    if ( appPTR->getTopLevelInstance() ) {
                        appPTR->getTopLevelInstance()->appendToScriptEditor( message.toStdString() );
                    }
                    std::cout << message.toStdString() << std::endl;
                }

                return true;
            }
            break;
        }
    }

    return false;
} // findAndRunScriptFile

QStringList
AppManager::getAllNonOFXPluginsPaths() const
{
    QStringList templatesSearchPath;

    //add ~/.Natron
    QString dataLocation = QDir::homePath();
    QString mainPath = dataLocation + QString::fromUtf8("/.") + QString::fromUtf8(NATRON_APPLICATION_NAME);
    QDir mainPathDir(mainPath);

    if ( !mainPathDir.exists() ) {
        QDir dataDir(dataLocation);
        if ( dataDir.exists() ) {
            dataDir.mkdir( QChar::fromLatin1('.') + QString( QString::fromUtf8(NATRON_APPLICATION_NAME) ) );
        }
    }

    QString envvar( QString::fromUtf8( qgetenv(NATRON_PLUGIN_PATH_ENV_VAR) ) );
# ifdef __NATRON_WIN32__
    const QChar pathSep = QChar::fromLatin1(';');
# else
    const QChar pathSep = QChar::fromLatin1(':');
# endif
    QStringList splitDirs = envvar.split(pathSep);
    std::list<std::string> userSearchPaths;
    _imp->_settings->getPythonGroupsSearchPaths(&userSearchPaths);


    //This is the bundled location for PyPlugs
    QDir cwd( QCoreApplication::applicationDirPath() );
    cwd.cdUp();
    QString natronBundledPluginsPath = QString( cwd.absolutePath() +  QString::fromUtf8("/Plugins/PyPlugs") );
    bool preferBundleOverSystemWide = _imp->_settings->preferBundledPlugins();
    bool useBundledPlugins = _imp->_settings->loadBundledPlugins();
    if (preferBundleOverSystemWide && useBundledPlugins) {
        ///look-in the bundled plug-ins
        templatesSearchPath.push_back(natronBundledPluginsPath);
    }

    ///look-in the main system wide plugin path
    templatesSearchPath.push_back(mainPath);

    ///look-in the global system wide plugin path
    templatesSearchPath.push_back( getPyPlugsGlobalPath() );

    ///look-in the locations indicated by NATRON_PLUGIN_PATH
    Q_FOREACH(const QString &splitDir, splitDirs) {
        if ( !splitDir.isEmpty() ) {
            templatesSearchPath.push_back(splitDir);
        }
    }

    ///look-in extra search path set in the preferences
    for (std::list<std::string>::iterator it = userSearchPaths.begin(); it != userSearchPaths.end(); ++it) {
        if ( !it->empty() ) {
            templatesSearchPath.push_back( QString::fromUtf8( it->c_str() ) );
        }
    }

    if (!preferBundleOverSystemWide && useBundledPlugins) {
        ///look-in the bundled plug-ins
        templatesSearchPath.push_back(natronBundledPluginsPath);
    }
    qDebug() << "templatesSearchPath: " << templatesSearchPath;
    
    return templatesSearchPath;
} // AppManager::getAllNonOFXPluginsPaths

QString
AppManager::getPyPlugsGlobalPath() const
{
    QString path;

#ifdef __NATRON_UNIX__
#ifdef __NATRON_OSX__
    path = QString::fromUtf8("/Library/Application Support/%1/Plugins").arg( QString::fromUtf8(NATRON_APPLICATION_NAME) );
#else
    path = QString::fromUtf8("/usr/share/%1/Plugins").arg( QString::fromUtf8(NATRON_APPLICATION_NAME) );
#endif
#elif defined(__NATRON_WIN32__)
    wchar_t buffer[MAX_PATH];
    SHGetFolderPathW(NULL, CSIDL_PROGRAM_FILES_COMMON, NULL, SHGFP_TYPE_CURRENT, buffer);
    std::wstring str;
    str.append(L"\\");
    str.append( QString::fromUtf8("%1\\Plugins").arg( QString::fromUtf8(NATRON_APPLICATION_NAME) ).toStdWString() );
    wcscat_s(buffer, MAX_PATH, str.c_str());
    path = QString::fromStdWString( std::wstring(buffer) );
#endif

    return path;
}

typedef void (*NatronPathFunctor)(const QDir&);
static void
operateOnPathRecursive(NatronPathFunctor functor,
                       const QDir& directory)
{
    if ( !directory.exists() ) {
        return;
    }

    functor(directory);

    QStringList subDirs = directory.entryList(QDir::AllDirs | QDir::NoDotAndDotDot);
    Q_FOREACH(const QString &subDir, subDirs) {
        QDir d(directory.absolutePath() + QChar::fromLatin1('/') + subDir);

        operateOnPathRecursive(functor, d);
    }
}

static void
addToPythonPathFunctor(const QDir& directory)
{
    std::string addToPythonPath("sys.path.append(str('");

    addToPythonPath += directory.absolutePath().toStdString();
    addToPythonPath += "'))\n";

    std::string err;
    bool ok  = NATRON_PYTHON_NAMESPACE::interpretPythonScript(addToPythonPath, &err, 0);
    if (!ok) {
        std::string message = QCoreApplication::translate("AppManager", "Could not add %1 to python path:").arg( directory.absolutePath() ).toStdString() + ' ' + err;
        std::cerr << message << std::endl;
        AppInstancePtr topLevel = appPTR->getTopLevelInstance();
        if (topLevel) {
            topLevel->appendToScriptEditor( message.c_str() );
        }
    }
}

void
AppManager::findAllScriptsRecursive(const QDir& directory,
                                    QStringList& allPlugins,
                                    QStringList* foundInit,
                                    QStringList* initGuiDirs)
{
    if ( !directory.exists() ) {
        return;
    }

    QStringList filters;
    filters << QString::fromUtf8("*.py");
    QStringList files = directory.entryList(filters, QDir::Files | QDir::NoDotAndDotDot);
    bool ok = findAndRunScriptFile( directory.absolutePath() + QChar::fromLatin1('/'), files, QString::fromUtf8("init.py") );
    if (ok) {
        foundInit->append( directory.absolutePath() + QString::fromUtf8("/init.py") );
    }
    if (!appPTR->isBackground() && files.contains(QString::fromUtf8("initGui.py"))) {
        initGuiDirs->append(directory.absolutePath());
    }

    for (QStringList::iterator it = files.begin(); it != files.end(); ++it) {
        if ( it->endsWith( QString::fromUtf8(".py") ) && ( *it != QString::fromUtf8("init.py") ) && ( *it != QString::fromUtf8("initGui.py") ) ) {
            allPlugins.push_back(directory.absolutePath() + QChar::fromLatin1('/') + *it);
        }
    }

    QStringList subDirs = directory.entryList(QDir::AllDirs | QDir::NoDotAndDotDot);
    Q_FOREACH(const QString &subDir, subDirs) {
        QDir d(directory.absolutePath() + QChar::fromLatin1('/') + subDir);

        findAllScriptsRecursive(d, allPlugins, foundInit, initGuiDirs);
    }
}

static void
addNewSearchPathsToPythonPath(const QStringList& previousSearchPath)
{
    QStringList newSearchPath = appPTR->getAllNonOFXPluginsPaths();
    Q_FOREACH (const QString& dir, newSearchPath) {
        if (!previousSearchPath.contains(dir)) {
            QDir d(dir);
            operateOnPathRecursive(&addToPythonPathFunctor, d);
        }
    }
}

void
AppManager::runInitGuiScripts()
{
#ifdef NATRON_RUN_WITHOUT_PYTHON

    return;
#endif
    if (isBackground() || _imp->initGuiScriptsRan) {
        return;
    }
    _imp->initGuiScriptsRan = true;

    QStringList dirs;
    dirs.swap(_imp->pendingInitGuiDirs);
    if (dirs.isEmpty()) {
        std::cout << tr("Info: initGui.py script not loaded (this is not an error)").toStdString() << std::endl;

        return;
    }

    PythonGILLocker pgl;
    QStringList searchPathBefore = getAllNonOFXPluginsPaths();

    QStringList loaded;
    Q_FOREACH (const QString& dir, dirs) {
        if (findAndRunScriptFile(dir + QChar::fromLatin1('/'), QStringList(QString::fromUtf8("initGui.py")), QString::fromUtf8("initGui.py"))) {
            loaded.append(dir + QString::fromUtf8("/initGui.py"));
        }
    }

    if (loaded.isEmpty()) {
        std::cout << tr("Info: initGui.py script not loaded (this is not an error)").toStdString() << std::endl;
    } else {
        // No splash text: the splash screen pumps the event loop, and this runs with the main window half-built.
        Q_FOREACH (const QString& found, loaded) {
            std::cout << tr("Info: initGui.py script found and loaded at %1").arg(found).toStdString() << std::endl;
        }
    }

    addNewSearchPathsToPythonPath(searchPathBefore);
} // AppManager::runInitGuiScripts

void
AppManager::loadPythonGroups()
{
#ifdef NATRON_RUN_WITHOUT_PYTHON

    return;
#endif
    PythonGILLocker pgl; // useless?
    QStringList templatesSearchPath = getAllNonOFXPluginsPaths();
    std::string err;
    QStringList allPlugins;

    /// For all search paths, first add the path to the python path, then run init.py; initGui.py waits for the first GUI window
    Q_FOREACH(const QString &templatesSearchDir, templatesSearchPath) {
        //Adding Qt resources to Python path is useless as Python does not know how to use it
        if ( templatesSearchDir.startsWith( QString::fromUtf8(":/Resources") ) ) {
            continue;
        }
        QDir d(templatesSearchDir);
        operateOnPathRecursive(&addToPythonPathFunctor, d);
    }

    ///Also import PySide6.QtCore and PySide6.QtGui (the later only in non background mode)
    ///This is the same PySide6 that NatronEngine/NatronGui are bound against, imported
    ///directly rather than through a third-party Qt-binding abstraction layer: this fork
    ///targets exactly one Qt (6.8) and one Python (3.13), so that indirection bought
    ///nothing. See M2.P3.T1g in PLAN/.
    {
        std::string s;
        s = "import PySide6\nfrom PySide6 import QtCore";
        bool ok  = NATRON_PYTHON_NAMESPACE::interpretPythonScript(s, &err, 0);
        if (!ok) {
            QString message = tr("Failed to import PySide6.QtCore, make sure it is bundled with your Natron installation "
                                     "or reachable through the Python path. "
                                     "Note that Natron disables usage "
                                 "of site-packages).");
            std::cerr << message.toStdString() << std::endl;
            appPTR->writeToErrorLog_mt_safe(QLatin1String("PySide6.QtCore"), QDateTime::currentDateTime(), message);
        }
    }

    if ( !isBackground() ) {
        std::string s = "from PySide6 import QtGui";
        bool ok  = NATRON_PYTHON_NAMESPACE::interpretPythonScript(s, &err, 0);
        if (!ok) {
            QString message = tr("Failed to import PySide6.QtGui");
            std::cerr << message.toStdString() << std::endl;
            appPTR->writeToErrorLog_mt_safe(QLatin1String("PySide6.QtGui"), QDateTime::currentDateTime(), message);
        }
    }

    QStringList foundInit;
    Q_FOREACH(const QString &templatesSearchDir, templatesSearchPath) {
        QDir d(templatesSearchDir);

        findAllScriptsRecursive(d, allPlugins, &foundInit, &_imp->pendingInitGuiDirs);
    }
    if ( foundInit.isEmpty() ) {
        QString message = tr("Info: init.py script not loaded (this is not an error)");
        appPTR->setLoadingStatus(message);
        if ( !appPTR->isBackground() ) {
            std::cout << message.toStdString() << std::endl;
        }
    } else {
        Q_FOREACH(const QString &found, foundInit) {
            QString message = tr("Info: init.py script found and loaded at %1").arg(found);

            appPTR->setLoadingStatus(message);
            if ( !appPTR->isBackground() ) {
                std::cout << message.toStdString() << std::endl;
            }
        }
    }

    // init.py may have called appendToNatronPath
    addNewSearchPathsToPythonPath(templatesSearchPath);

    appPTR->setLoadingStatus( tr("Loading PyPlugs...") );

    Q_FOREACH(const QString &plugin, allPlugins) {
        QString moduleName = plugin;
        QString modulePath;
        int lastDot = moduleName.lastIndexOf( QChar::fromLatin1('.') );

        if (lastDot != -1) {
            moduleName = moduleName.left(lastDot);
        }
        int lastSlash = moduleName.lastIndexOf( QChar::fromLatin1('/') );
        if (lastSlash != -1) {
            modulePath = moduleName.mid(0, lastSlash + 1);
            moduleName = moduleName.remove(0, lastSlash + 1);
        }


        {
            // Open the file and check for a line that imports NatronGui, if so do not attempt to load the script.
            QFile file(plugin);
            if (!file.open(QIODevice::ReadOnly)) {
                continue;
            }
            QTextStream ts(&file);
            bool gotNatronGuiImport = false;
            bool isPyPlug = false;
            while (!ts.atEnd()) {
                QString line = ts.readLine();
                if (line.startsWith(QString::fromUtf8("import %1").arg(QLatin1String(NATRON_GUI_PYTHON_MODULE_NAME))) ||
                    line.startsWith(QString::fromUtf8("from %1 import").arg(QLatin1String(NATRON_GUI_PYTHON_MODULE_NAME)))) {
                    gotNatronGuiImport = true;
                }
                // We have to find a way to tell PyPlugs from other python files.
                // We could check if the file was created by Natron...
                if (line.startsWith(QString::fromUtf8(NATRON_PYPLUG_GENERATED))) {
                    isPyPlug = true;
                }
                // Or we could check if createInstance(app,group) is defined
                if ( line.startsWith( QString::fromUtf8("def createInstance(") ) ) {
                    isPyPlug = true;
                }
                // Or we could check if it implements getIsToolSet()
                if ( line.startsWith( QString::fromUtf8("def getIsToolSet(") ) ) {
                    isPyPlug = true;
                }
                // Or we could check for the magic line that is in the doc.
                // See https://natron.readthedocs.io/en/master/devel/groups.html#creating-a-group-by-hand
                // and https://natron.readthedocs.io/en/master/devel/groups.html#toolsets
                if ( line.startsWith( QString::fromUtf8(NATRON_PYPLUG_MAGIC) ) ) {
                    isPyPlug = true;
                }
            }
            if (appPTR->isBackground() && gotNatronGuiImport) {
                continue;
            }
            if (!isPyPlug) {
                continue;
            }
        }

        std::string pluginLabel, pluginID, pluginGrouping, iconFilePath, pluginDescription;
        unsigned int version;
        bool isToolset;
        bool gotInfos = NATRON_PYTHON_NAMESPACE::getGroupInfos(modulePath.toStdString(), moduleName.toStdString(), &pluginID, &pluginLabel, &iconFilePath, &pluginGrouping, &pluginDescription, &isToolset, &version);


        if (gotInfos) {
            qDebug() << "Loading" << moduleName;
            QStringList grouping = QString::fromUtf8( pluginGrouping.c_str() ).split( QChar::fromLatin1('/') );
            Plugin* p = registerPlugin(modulePath, grouping, QString::fromUtf8( pluginID.c_str() ), QString::fromUtf8( pluginLabel.c_str() ), QString::fromUtf8( iconFilePath.c_str() ), QStringList(), false, false, 0, false, version, 0, false);

            p->setPythonModule(modulePath + moduleName);
            p->setToolsetScript(isToolset);
            // Its inputs are only known once its script has built it.
            p->setFirstInputDataKind(true, eDataKindPolymorphic);
            p->setInputDataKinds({ eDataKindPolymorphic });
            p->setOutputDataKind(eDataKindPolymorphic);
        }
    }
} // AppManager::loadPythonGroups

Plugin*
AppManager::registerPlugin(const QString& resourcesPath,
                           const QStringList & groups,
                           const QString & pluginID,
                           const QString & pluginLabel,
                           const QString & pluginIconPath,
                           const QStringList & groupIconPath,
                           bool isReader,
                           bool isWriter,
                           LibraryBinary* binary,
                           bool mustCreateMutex,
                           int major,
                           int minor,
                           bool isDeprecated)
{
    QRecursiveMutex* pluginMutex = nullptr;

    if (mustCreateMutex) {
        pluginMutex = new QRecursiveMutex();
    }
    Plugin* plugin = new Plugin(binary, resourcesPath, pluginID, pluginLabel, pluginIconPath, groupIconPath, groups, pluginMutex, major, minor,
                                isReader, isWriter, isDeprecated);
    std::string stdID = pluginID.toStdString();

    PluginsMap::iterator found = _imp->_plugins.find(stdID);
    if ( found != _imp->_plugins.end() ) {
        found->second.insert(plugin);
    } else {
        PluginVersionsOrdered set;
        set.insert(plugin);
        _imp->_plugins.insert( std::make_pair(stdID, set) );
    }

    return plugin;
}

Format
AppManager::findExistingFormat(int w,
                               int h,
                               double par) const
{
    for (U32 i = 0; i < _imp->_formats.size(); ++i) {
        const Format& frmt = _imp->_formats[i];
        if ( (frmt.width() == w) && (frmt.height() == h) && (frmt.getPixelAspectRatio() == par) ) {
            return frmt;
        }
    }

    return Format();
}

void
AppManager::setAsTopLevelInstance(int appID)
{
    QMutexLocker k(&_imp->_appInstancesMutex);

    if (_imp->_topLevelInstanceID == appID) {
        return;
    }
    _imp->_topLevelInstanceID = appID;
    for (AppInstanceVec::iterator it = _imp->_appInstances.begin();
         it != _imp->_appInstances.end();
         ++it) {
        if ( (*it)->getAppID() != _imp->_topLevelInstanceID ) {
            if ( !isBackground() ) {
                (*it)->disconnectViewersFromViewerCache();
            }
        } else {
            if ( !isBackground() ) {
                (*it)->connectViewersToViewerCache();
                setOFXHostHandle( (*it)->getOfxHostOSHandle() );
            }
        }
    }
}

void
AppManager::setOFXHostHandle(void* handle)
{
    _imp->ofxHost->setOfxHostOSHandle(handle);
}

void
AppManager::clearExceedingEntriesFromNodeCache()
{
    _imp->_nodeCache->clearExceedingEntries();
    _imp->_geoDetailCache->clearExceedingEntries();
}

const PluginsMap&
AppManager::getPluginsList() const
{
    return _imp->_plugins;
}


const std::vector<Format> &
AppManager::getFormats() const
{
    return _imp->_formats;
}

const KnobFactory &
AppManager::getKnobFactory() const
{
    return *(_imp->_knobFactory);
}

Plugin*
AppManager::getPluginBinary(const QString & pluginId,
                            int majorVersion,
                            int minorVersion,
                            bool convertToLowerCase) const
{
    Q_UNUSED(minorVersion);
    
    PluginsMap::const_iterator foundID = _imp->_plugins.find( pluginId.toStdString() );
    if ( convertToLowerCase && foundID == _imp->_plugins.end() ) {
        foundID = _imp->_plugins.end();
        for (PluginsMap::const_iterator it = _imp->_plugins.begin(); it != _imp->_plugins.end(); ++it) {
            QString pID = QString::fromUtf8( it->first.c_str() );
            if (pID.toLower() == pluginId) {
                foundID = it;
                break;
            }
        }
    }

    if ( foundID != _imp->_plugins.end() ) {
        assert( !foundID->second.empty() );

        // see also OFX::Host::PluginCache::getPluginById()

        if (majorVersion == -1) {
            // -1 means we want to load the highest version existing
            return *foundID->second.rbegin();
        }

        // Let's be a bit smarter than HostSupport.
        // The best compatible plugin is, by order of preference
        // - the plugin with the same major version and the highest minor
        // - the plugin with the closest major above and the highest minor
        // - the plugin with the highest major and the highest minor
        //
        // For example, if versions (1,0) (1,2) (3,1) (3,4) (4,2) are available,
        // - asking for (1,0) returns (1,2)
        // - asking for (2,7) returns (3,4)
        // - asking for (3,1) returns (3,4)
        // - asking for (6,0) returns (4,2)

        // Try to find the exact major version, with the highest minor
        // (thus the reverse iterator)
        Plugin* nextPlugin = *(foundID->second.rbegin());
        int nextVersion = nextPlugin->getMajorVersion();
        for (PluginVersionsOrdered::const_reverse_iterator itver = foundID->second.rbegin(); itver != foundID->second.rend(); ++itver) {
            int thisMajorVersion = (*itver)->getMajorVersion();
            if (thisMajorVersion == majorVersion) {
                return *itver;
            } else if (thisMajorVersion > majorVersion &&
                       thisMajorVersion < nextVersion) {
                nextPlugin = *itver;
                nextVersion = thisMajorVersion;
            } else if (thisMajorVersion < majorVersion) {
                // no need to continue
                break;
            }
        }
        assert(nextPlugin != NULL); // there should be at least one version

        // Could not find the exact version... get the major version above,
        // else the highest version.
        return nextPlugin;
    }
    QString exc = QString::fromUtf8("Couldn't find a plugin attached to the ID %1, with a major version of %2")
                  .arg(pluginId)
                  .arg(majorVersion);

    throw std::invalid_argument( exc.toStdString() );

    return 0;
}

EffectInstancePtr
AppManager::createOFXEffect(NodePtr node,
                            const CreateNodeArgs& args) const
{
    return _imp->ofxHost->createOfxEffect(node, args);
}

void
AppManager::removeFromNodeCache(const ImagePtr & image)
{
    _imp->_nodeCache->removeEntry(image);
}

void
AppManager::removeFromViewerCache(const FrameEntryPtr & texture)
{
    _imp->_viewerCache->removeEntry(texture);
}

void
AppManager::removeFromNodeCache(const DeepImageCacheEntryPtr& entry)
{
    _imp->_nodeCache->removeEntry(entry);
}

void
AppManager::removeFromGeoDetailCache(const GeoDetailCacheEntryPtr& entry)
{
    _imp->_geoDetailCache->removeEntry(entry);
}

void
AppManager::removeFromNodeCache(U64 hash)
{
    _imp->_nodeCache->removeEntry(hash);
}

void
AppManager::removeFromNodeCache(const ImageKey& key)
{
    _imp->_nodeCache->removeEntryAndFiles<Image>(key);
}

void
AppManager::setNodeCacheDiskTierSize(U64 bytes)
{
    if (_imp->_nodeCache && _imp->_nodeCache->diskTier()) {
        _imp->_nodeCache->diskTier()->setSizeBytes(bytes);
    }
}

void
AppManager::removeFromViewerCache(U64 hash)
{
    _imp->_viewerCache->removeEntry(hash);
}

void
AppManager::getMemoryStatsForCacheEntryHolder(const CacheEntryHolder* holder,
                                              std::size_t* ramOccupied,
                                              std::size_t* diskOccupied) const
{
    assert(holder);

    *ramOccupied = 0;
    *diskOccupied = 0;

    std::size_t viewerCacheMem = 0;
    std::size_t viewerCacheDisk = 0;
    std::size_t nodeCacheMem = 0;
    std::size_t nodeCacheDisk = 0;
    std::size_t geoCacheMem = 0;
    std::size_t geoCacheDisk = 0; // the geometry cache is RAM-only, so this is always 0
    const Node* isNode = dynamic_cast<const Node*>(holder);
    if (isNode) {
        ViewerInstance* isViewer = isNode->isEffectViewer();
        if (isViewer) {
            _imp->_viewerCache->getMemoryStatsForCacheEntryHolder(holder, &viewerCacheMem, &viewerCacheDisk);
        }
    }
    _imp->_nodeCache->getMemoryStatsForCacheEntryHolder(holder, &nodeCacheMem, &nodeCacheDisk);
    _imp->_geoDetailCache->getMemoryStatsForCacheEntryHolder(holder, &geoCacheMem, &geoCacheDisk);

    const CacheDiskTierPtr tier = _imp->_nodeCache->diskTier();
    const std::size_t pinnedDisk = tier ? (std::size_t)tier->pinnedBytesOf(holder->getCacheID()) : 0;

    *ramOccupied = viewerCacheMem + nodeCacheMem + geoCacheMem;
    *diskOccupied = viewerCacheDisk + nodeCacheDisk + pinnedDisk;
}

void
AppManager::removeAllCacheEntriesForHolder(const CacheEntryHolder* holder,
                                           bool blocking)
{
    _imp->_nodeCache->removeAllEntriesForHolderPublic(holder, blocking);
    if (_imp->_nodeCache->diskTier()) {
        _imp->_nodeCache->diskTier()->releaseHolder(holder->getCacheID());
    }
    _imp->_viewerCache->removeAllEntriesForHolderPublic(holder, blocking);
    _imp->_geoDetailCache->removeAllEntriesForHolderPublic(holder, blocking);
}

const QString &
AppManager::getApplicationBinaryPath() const
{
    return _imp->_binaryPath;
}

void
AppManager::setNumberOfThreads(int threadsNb)
{
    if (_imp->_settings) {
        _imp->_settings->setNumberOfThreads(threadsNb);
    }
}

bool
AppManager::getImage(const ImageKey & key,
                     std::list<ImagePtr>* returnValue) const
{
    return _imp->_nodeCache->get(key, returnValue);
}

bool
AppManager::peekImage(const ImageKey& key,
                      std::list<ImagePtr>* returnValue) const
{
    return _imp->_nodeCache->peek(key, returnValue);
}

bool
AppManager::getImageOrCreate(const ImageKey & key,
                             const ImageParamsPtr& params,
                             ImagePtr* returnValue) const
{
    return _imp->_nodeCache->getOrCreate(key.forEntry(params->getMipmapLevel(), params->getComponents(), params->getBitDepth()), params, 0, returnValue);
}

bool
AppManager::getPinnedImage(const ImageKey& key,
                           std::list<ImagePtr>* returnValue) const
{
    return _imp->_nodeCache->getPinned(key, returnValue);
}

bool
AppManager::peekPinnedImage(const ImageKey& key,
                            std::list<ImagePtr>* returnValue) const
{
    return _imp->_nodeCache->peekPinned(key, returnValue);
}

bool
AppManager::getPinnedImageOrCreate(const ImageKey& key,
                                   const ImageParamsPtr& params,
                                   ImagePtr* returnValue) const
{
    return _imp->_nodeCache->getOrCreatePinned(key.forEntry(params->getMipmapLevel(), params->getComponents(), params->getBitDepth()), params, returnValue);
}

void
AppManager::createUnpublishedImage(const ImageKey& key,
                                   const ImageParamsPtr& params,
                                   ImagePtr* returnValue) const
{
    _imp->_nodeCache->createUnpublished(key.forEntry(params->getMipmapLevel(), params->getComponents(), params->getBitDepth()), params, returnValue);
}

CachePurgeStamp
AppManager::nodeCachePurgeStamp() const
{
    return _imp->_nodeCache->purgeStamp();
}

ImagePtr
AppManager::publishImage(const ImagePtr& image,
                         const CachePurgeStamp& stamp,
                         bool* published) const
{
    return _imp->_nodeCache->publishOrGetExisting(image, stamp, published);
}

void
AppManager::pinRenderedImage(const std::string& holderID,
                             const ImagePtr& image)
{
    if (_imp->_nodeCache->diskTier()) {
        (void)_imp->_nodeCache->diskTier()->publishPin(holderID, image);
    }
}

bool
AppManager::getDeepImage(const DeepImageKey& key,
                         std::list<DeepImageCacheEntryPtr>* returnValue) const
{
    return _imp->_nodeCache->get(key, returnValue);
}

bool
AppManager::getDeepImageOrCreate(const DeepImageKey& key,
                                 const DeepImageParamsPtr& params,
                                 DeepImageCacheEntryPtr* returnValue) const
{
    return _imp->_nodeCache->getOrCreate(key, params, 0, returnValue);
}

bool
AppManager::getGeoDetail(const GeoDetailKey& key,
                         std::list<GeoDetailCacheEntryPtr>* returnValue) const
{
    return _imp->_geoDetailCache->get(key, returnValue);
}

bool
AppManager::getGeoDetailOrCreate(const GeoDetailKey& key,
                                 const GeoDetailParamsPtr& params,
                                 GeoDetailCacheEntryPtr* returnValue) const
{
    return _imp->_geoDetailCache->getOrCreate(key, params, 0, returnValue);
}

bool
AppManager::getTexture(const FrameKey & key,
                       std::list<FrameEntryPtr>* returnValue) const
{
    std::list<FrameEntryPtr> retList;
    bool ret =  _imp->_viewerCache->get(key, &retList);

    *returnValue = retList;

    return ret;
}

bool
AppManager::getTextureOrCreate(const FrameKey & key,
                               const FrameParamsPtr& params,
                               FrameEntryLocker* locker,
                               FrameEntryPtr* returnValue) const
{
    return _imp->_viewerCache->getOrCreate(key, params, locker, returnValue);
}

U64
AppManager::getCachesTotalMemorySize() const
{
    return  _imp->_nodeCache->getMemoryCacheSize();
}

U64
AppManager::getCachesTotalDiskSize() const
{
    const CacheDiskTierPtr tier = _imp->_nodeCache->diskTier();

    return (tier ? (U64)tier->used() + tier->pinnedBytes() : 0) + _imp->_viewerCache->getDiskCacheSize();
}

CacheSignalEmitterPtr
AppManager::getOrActivateViewerCacheSignalEmitter() const
{
    return _imp->_viewerCache->activateSignalEmitter();
}

void
AppManager::getViewerCachedFrames(const std::string& holderID,
                                  U64 viewerHash,
                                  unsigned int mipmapLevel,
                                  const ViewerFrameFilter* filter,
                                  std::map<SequenceTime, StorageModeEnum>* frames) const
{
    frames->clear();
    if (!_imp->_viewerCache) {
        return;
    }
    std::map<SequenceTime, std::vector<TextureRect>> tilesHeld;
    _imp->_viewerCache->visitEntryKeys([&](const FrameKey& key, StorageModeEnum storage) {
        if ((key.getTreeVersion() != viewerHash) || (key.getMipmapLevel() != mipmapLevel) || (key.getCacheHolderID() != holderID)) {
            return;
        }
        if (filter && (key.isDraft() || !key.hasTheDisplaySettingsOf(filter->settings))) {
            return;
        }
        if (filter) {
            tilesHeld[key.getTime()].push_back(key.getTexRect());
        }
        std::map<SequenceTime, StorageModeEnum>::iterator found = frames->find(key.getTime());
        if (found == frames->end()) {
            frames->insert(std::make_pair(key.getTime(), storage));
        } else if (storage == eStorageModeRAM) {
            found->second = eStorageModeRAM;
        }
    });
    if (!filter) {
        return;
    }
    for (std::map<SequenceTime, StorageModeEnum>::iterator it = frames->begin(); it != frames->end();) {
        const std::vector<TextureRect>& held = tilesHeld[it->first];
        bool covered = true;
        for (const TextureRect& tile : filter->tiles) {
            if (std::find(held.begin(), held.end(), tile) == held.end()) {
                covered = false;
                break;
            }
        }
        if (covered) {
            ++it;
        } else {
            frames->erase(it++);
        }
    }
}

SettingsPtr AppManager::getCurrentSettings() const
{
    return _imp->_settings;
}

void
AppManager::setLoadingStatus(const QString & str)
{
    if ( isLoaded() ) {
        return;
    }
    std::cout << str.toStdString() << std::endl;
}

AppInstancePtr
AppManager::makeNewInstance(int appID) const
{
    return std::make_shared<AppInstance>(appID);
}

void
AppManager::registerEngineMetaTypes() const
{
    qRegisterMetaType<Variant>("Variant");
    qRegisterMetaType<Format>("Format");
    qRegisterMetaType<SequenceTime>("SequenceTime");
    qRegisterMetaType<StandardButtons>("StandardButtons");
    qRegisterMetaType<RectI>("RectI");
    qRegisterMetaType<RectD>("RectD");
    qRegisterMetaType<RenderStatsPtr>("RenderStatsPtr");
    qRegisterMetaType<RenderStatsMap>("RenderStatsMap");
    qRegisterMetaType<ViewIdx>("ViewIdx");
    qRegisterMetaType<ViewSpec>("ViewSpec");
    qRegisterMetaType<NodePtr>("NodePtr");
    qRegisterMetaType<std::list<double> >("std::list<double>");
}

void
AppManager::refreshDiskCacheLocation()
{
    QMutexLocker k(&_imp->diskCachesLocationMutex);
    QString path = QString::fromUtf8(qgetenv(NATRON_DISK_CACHE_PATH_ENV_VAR));
    if ( !path.isEmpty() ) {
        QDir d(path);
        // create the full path if the directory does not exist
        if ( d.exists() || d.mkpath(path) ) {
            _imp->diskCachesLocation = path;
            return;
        }
    }
    _imp->diskCachesLocation = StandardPaths::writableLocation(StandardPaths::eStandardLocationCache);
}

const QString&
AppManager::getDiskCacheLocation() const
{
    QMutexLocker k(&_imp->diskCachesLocationMutex);

    return _imp->diskCachesLocation;
}

bool
AppManager::isNCacheFilesOpenedCapped() const
{
    QMutexLocker l(&_imp->currentCacheFilesCountMutex);

    return _imp->currentCacheFilesCount >= _imp->maxCacheFiles;
}

size_t
AppManager::getNCacheFilesOpened() const
{
    QMutexLocker l(&_imp->currentCacheFilesCountMutex);

    return _imp->currentCacheFilesCount;
}

void
AppManager::increaseNCacheFilesOpened()
{
    QMutexLocker l(&_imp->currentCacheFilesCountMutex);

    ++_imp->currentCacheFilesCount;
#ifdef DEBUG
    if (_imp->currentCacheFilesCount > _imp->maxCacheFiles) {
        qDebug() << "Cache has more files opened than the limit allowed:" << _imp->currentCacheFilesCount << '/' << _imp->maxCacheFiles;
    }
#endif
#ifdef NATRON_DEBUG_CACHE
    qDebug() << "N Cache Files Opened:" << _imp->currentCacheFilesCount;
#endif
}

void
AppManager::decreaseNCacheFilesOpened()
{
    QMutexLocker l(&_imp->currentCacheFilesCountMutex);

    --_imp->currentCacheFilesCount;
#ifdef NATRON_DEBUG_CACHE
    qDebug() << "NFiles Opened:" << _imp->currentCacheFilesCount;
#endif
}

void
AppManager::onMaxPanelsOpenedChanged(int maxPanels)
{
    AppInstanceVec copy;
    {
        QMutexLocker k(&_imp->_appInstancesMutex);
        copy = _imp->_appInstances;
    }

    for (AppInstanceVec::iterator it = copy.begin(); it != copy.end(); ++it) {
        (*it)->onMaxPanelsOpenedChanged(maxPanels);
    }
}

void
AppManager::onQueueRendersChanged(bool queuingEnabled)
{
    AppInstanceVec copy;
    {
        QMutexLocker k(&_imp->_appInstancesMutex);
        copy = _imp->_appInstances;
    }

    for (AppInstanceVec::iterator it = copy.begin(); it != copy.end(); ++it) {
        (*it)->onRenderQueuingChanged(queuingEnabled);
    }
}

int
AppManager::exec()
{
#ifdef DEBUG
    boost_adaptbx::floating_point::exception_trapping trap(0);
#endif
    const int rc = qApp->exec();
    beginTeardown("leaving the event loop");

    return rc;
}

void
AppManager::onNodeMemoryRegistered(qint64 mem)
{
    ///runs only in the main thread
    assert( QThread::currentThread() == qApp->thread() );

    if ( ( (qint64)_imp->_nodesGlobalMemoryUse + mem ) < 0 ) {
        qDebug() << "Memory underflow...a node is trying to release more memory than it registered.";
        _imp->_nodesGlobalMemoryUse = 0;

        return;
    }

    _imp->_nodesGlobalMemoryUse += mem;
}

qint64
AppManager::getTotalNodesMemoryRegistered() const
{
    assert( QThread::currentThread() == qApp->thread() );

    return _imp->_nodesGlobalMemoryUse;
}

void
AppManager::getErrorLog_mt_safe(std::list<LogEntry>* entries) const
{
    QMutexLocker l(&_imp->errorLogMutex);
    *entries = _imp->errorLog;
}

NotificationCenter&
AppManager::getNotificationCenter() const
{
    return *_imp->notificationCenter;
}

void
AppManager::writeToErrorLog_mt_safe(const QString& context,
                                    const QDateTime& date,
                                    const QString & str,
                                    bool isHtml,
                                    const LogEntry::LogEntryColor& color)
{
    QMutexLocker l(&_imp->errorLogMutex);
    LogEntry e;
    e.context = context;
    e.date = date;
    e.message = str;
    e.isHtml = isHtml;
    e.color = color;
    _imp->errorLog.push_back(e);
}

void
AppManager::showErrorLog()
{
    std::list<LogEntry> log;
    getErrorLog_mt_safe(&log);
    for (std::list<LogEntry>::iterator it = log.begin(); it != log.end(); ++it) {
        // only print time - QTime.toString() uses the system locale, that's not what we want
        std::cout << QString::fromUtf8("[%2] %1: %3")
                     .arg(it->context)
                     .arg( QLocale().toString( it->date.time(), QString::fromUtf8("HH:mm:ss.zzz")) )
                     .arg(it->message).toStdString() << std::endl;
    }
}

void
AppManager::clearErrorLog_mt_safe()
{
    QMutexLocker l(&_imp->errorLogMutex);

    _imp->errorLog.clear();
}

void
AppManager::exitApp(bool /*warnUserForSave*/)
{
    // A copy: quitting an instance removes it from the manager's list.
    const AppInstanceVec instances = getAppInstances();

    for (AppInstanceVec::const_iterator it = instances.begin(); it != instances.end(); ++it) {
        (*it)->quitNow();
    }
}

#ifdef Q_OS_UNIX
QString
AppManager::qt_tildeExpansion(const QString &path,
                              bool *expanded)
{
    if (expanded != 0) {
        *expanded = false;
    }
    if ( !path.startsWith( QLatin1Char('~') ) ) {
        return path;
    }
    QString ret = path;
    QStringList tokens = ret.split( QDir::separator() );
    if ( tokens.first() == QLatin1String("~") ) {
        ret.replace( 0, 1, QDir::homePath() );
    } /*else {
         QString userName = tokens.first();
         userName.remove(0, 1);

         const QString homePath = QString::fro#if defined(Q_OS_VXWORKS)
         const QString homePath = QDir::homePath();
         #elif defined(_POSIX_THREAD_SAFE_FUNCTIONS) && !defined(Q_OS_OPENBSD)
         passwd pw;
         passwd *tmpPw;
         char buf[200];
         const int bufSize = sizeof(buf);
         int err = 0;
         #if defined(Q_OS_SOLARIS) && (_POSIX_C_SOURCE - 0 < 199506L)
         tmpPw = getpwnam_r(userName.toLocal8Bit().constData(), &pw, buf, bufSize);
         #else
         err = getpwnam_r(userName.toLocal8Bit().constData(), &pw, buf, bufSize, &tmpPw);
         #endif
         if (err || !tmpPw)
         return ret;mLocal8Bit(pw.pw_dir);
         #else
         passwd *pw = getpwnam(userName.toLocal8Bit().constData());
         if (!pw)
         return ret;
         const QString homePath = QString::fromLocal8Bit(pw->pw_dir);
         #endif
         ret.replace(0, tokens.first().length(), homePath);
         }*/
    if (expanded != 0) {
        *expanded = true;
    }

    return ret;
}

#endif

bool
AppManager::isNodeCacheAlmostFull() const
{
    std::size_t nodeCacheSize = _imp->_nodeCache->getMemoryCacheSize();
    std::size_t nodeMaxCacheSize = _imp->_nodeCache->getMaximumMemorySize();

    if (nodeMaxCacheSize == 0) {
        return true;
    }

    if ( (double)nodeCacheSize / nodeMaxCacheSize >= NATRON_CACHE_LIMIT_PERCENT ) {
        return true;
    } else {
        return false;
    }
}

bool
AppManager::evictLRUFromMemoryCaches()
{
    bool evictedFromNodeCache = _imp->_nodeCache->evictLRUInMemoryEntry();
    bool evictedFromGeoDetailCache = _imp->_geoDetailCache->evictLRUInMemoryEntry();

    return evictedFromNodeCache || evictedFromGeoDetailCache;
}

void
evictMemoryCachesUntilShortfallCovered(std::size_t totalAvailableRAM,
                                       std::size_t systemRAMToKeepFree,
                                       const std::function<std::size_t()>& getAccountedMemory,
                                       const std::function<bool()>& evictOnce)
{
    if (totalAvailableRAM > systemRAMToKeepFree) {
        return;
    }

    const std::size_t shortfall = systemRAMToKeepFree - totalAvailableRAM;
    const std::size_t accountedAtStart = getAccountedMemory();
    std::size_t freedSoFar = 0;

    while (freedSoFar < shortfall) {
#ifdef NATRON_DEBUG_CACHE
        qDebug() << "Total system available RAM is below the threshold:" << printAsRAM(totalAvailableRAM)
                 << ", clearing least recently used NodeCache entry...";
#endif
        if (!evictOnce()) {
            break;
        }

        const std::size_t accountedNow = getAccountedMemory();
        freedSoFar = (accountedAtStart > accountedNow) ? (accountedAtStart - accountedNow) : 0;
    }
}

CacheHostTier&
AppManager::getNodeCacheHostTier() const
{
    return _imp->_nodeCache->hostTier();
}

const CacheDeviceHost*
AppManager::getNodeCacheHost() const
{
    return _imp->_nodeCache.get();
}

std::shared_ptr<CacheDiskTier>
AppManager::getNodeCacheDiskTier() const
{
    return _imp->_nodeCache ? _imp->_nodeCache->diskTier() : std::shared_ptr<CacheDiskTier>();
}

void
AppManager::checkCacheFreeMemoryIsGoodEnough()
{
    size_t systemRAMToKeepFree = getSystemTotalRAM() * appPTR->getCurrentSettings()->getUnreachableRamPercent();
    size_t totalAvailableRAM = getAmountAvailablePhysicalRAM();

    _imp->_nodeCache->hostTier().setSystemMemory(totalAvailableRAM, systemRAMToKeepFree);
    evictMemoryCachesUntilShortfallCovered(totalAvailableRAM, systemRAMToKeepFree, [this]() { return _imp->_nodeCache->getMemoryCacheSize(); }, [this]() { return evictLRUFromMemoryCaches(); });
}

void
AppManager::setNThreadsToRender(int nThreads)
{
    QMutexLocker l(&_imp->nThreadsMutex);

    _imp->nThreadsToRender = nThreads;
}

void
AppManager::getNThreadsSettings(int* nThreadsToRender,
                                int* nThreadsPerEffect) const
{
    QMutexLocker l(&_imp->nThreadsMutex);

    *nThreadsToRender = _imp->nThreadsToRender;
    *nThreadsPerEffect = _imp->nThreadsPerEffect;
}

void
AppManager::setNThreadsPerEffect(int nThreadsPerEffect)
{
    QMutexLocker l(&_imp->nThreadsMutex);

    _imp->nThreadsPerEffect = nThreadsPerEffect;
}

GpuContext*
AppManager::getGpuContext() const
{
    return _imp->gpuContext.get();
}

CacheDeviceTierPtr
AppManager::getDeviceCacheTier() const
{
    GpuContext* gpu = _imp->gpuContext.get();
    gpu::GpuRuntime* runtime = (gpu && gpu->isAvailable()) ? gpu->runtime() : nullptr;
    std::lock_guard<std::mutex> k(_imp->deviceTierMutex);
    if (!runtime || !_imp->_nodeCache) {
        return CacheDeviceTierPtr();
    }
    if (!_imp->deviceTier) {
        _imp->deviceTier = std::make_shared<CacheDeviceTier>(runtime);
        // Looks the context up on each call: the tier can outlive a context swapped out for tests, so it must not keep
        // a pointer to it, and only the context still running the tier's runtime protects it.
        _imp->deviceTier->setRuntimeHold([runtime]() -> std::shared_ptr<void> {
            GpuContext* current = appPTR ? appPTR->getGpuContext() : nullptr;
            if (!current || (current->runtime() != runtime)) {
                return std::shared_ptr<void>();
            }

            return current->holdRuntime();
        });
        _imp->_nodeCache->addDeviceTier(_imp->deviceTier);
    }

    return (_imp->deviceTier->runtime() == runtime) ? _imp->deviceTier : CacheDeviceTierPtr();
}

void
AppManagerPrivate::dropDeviceTier()
{
    CacheDeviceTierPtr tier;
    {
        std::lock_guard<std::mutex> k(deviceTierMutex);
        tier.swap(deviceTier);
    }
    if (!tier) {
        return;
    }
    if (_nodeCache) {
        _nodeCache->removeDeviceTier(tier);
    } else {
        tier->clear();
    }
}

std::unique_ptr<GpuContext>
AppManager::swapGpuContextForTests(std::unique_ptr<GpuContext> context)
{
    // The caller usually destroys the context returned, which the scene engines and their queued
    // releases may still be using.
    SceneCaches::releaseRenderEnginesAndWait();
    _imp->dropDeviceTier();
    _imp->gpuContext.swap(context);

    return context;
}

void
AppManager::setUseThreadPool(bool useThreadPool)
{
    QMutexLocker l(&_imp->nThreadsMutex);

    _imp->useThreadPool = useThreadPool;
}

bool
AppManager::getUseThreadPool() const
{
    QMutexLocker l(&_imp->nThreadsMutex);

    return _imp->useThreadPool;
}

void
AppManager::fetchAndAddNRunningThreads(int nThreads)
{
    _imp->runningThreadsCount.fetchAndAddRelaxed(nThreads);
}

int
AppManager::getNRunningThreads() const
{
    return (int)_imp->runningThreadsCount;
}

int
AppManager::getNCPUsAvailableForEffect()
{
    int nThreadsToRender, nThreadsPerEffect;
    getNThreadsSettings(&nThreadsToRender, &nThreadsPerEffect);

    if (nThreadsToRender == -1) {
        return 1;
    }

    const int budget = AppTLS::currentThreadBudget();
    if (budget > 0) {
        return std::min(budget, (nThreadsPerEffect > 0) ? nThreadsPerEffect : budget);
    }

    // Threads already running for the multiThreadSuite + parallel renders
    const int runningThreadsCount = getNRunningThreads();

    // better than QThread::idealThreadCount();, because it can be set by a global preference:
    int maxThreadsCount = QThreadPool::globalInstance()->maxThreadCount();
    assert(maxThreadsCount >= 0);

    if (nThreadsPerEffect == 0) {
        // A pool larger than the machine serves concurrent tasks; one effect splitting past the cores only adds
        // context switches.
        const int hwConcurrency = std::min(maxThreadsCount, getHardwareIdealThreadCount());

        nThreadsPerEffect = (hwConcurrency <= 0) ? 1 : hwConcurrency;
    }

    return computeNCPUsAvailable(maxThreadsCount, QThreadPool::globalInstance()->activeThreadCount(), runningThreadsCount, nThreadsPerEffect);
}

int
AppManager::getStableNCPUsForEffect()
{
    int nThreadsToRender, nThreadsPerEffect;
    getNThreadsSettings(&nThreadsToRender, &nThreadsPerEffect);

    if (nThreadsToRender == -1) {
        return 1;
    }

    const int poolMax = getMaxThreadCount();
    if (nThreadsPerEffect == 0) {
        nThreadsPerEffect = std::max(1, std::min(poolMax, getHardwareIdealThreadCount()));
    }

    return computeNCPUsAvailable(poolMax, 0, 0, nThreadsPerEffect);
}

int
AppManager::computeNCPUsAvailable(int poolMax,
                                  int active,
                                  int running,
                                  int perEffect)
{
    // activeThreadCount may be negative (for example if releaseThread() is called)
    const int busy = std::max(0, active + running);

    // +1 because the calling thread runs a share of the parallel work itself, so it should not count as busy.
    return std::max(1, std::min(poolMax - busy + 1, perEffect));
}

void
AppManager::setThreadAsActionCaller(OfxImageEffectInstance* instance,
                                    bool actionCaller)
{
    _imp->ofxHost->setThreadAsActionCaller(instance, actionCaller);
}

void
AppManager::requestOFXDIalogOnMainThread(OfxImageEffectInstance* instance,
                                         void* instanceData)
{
    if ( QThread::currentThread() == qApp->thread() ) {
        onOFXDialogOnMainThreadReceived(instance, instanceData);
    } else {
        Q_EMIT s_requestOFXDialogOnMainThread(instance, instanceData);
    }
}

void
AppManager::onOFXDialogOnMainThreadReceived(OfxImageEffectInstance* instance,
                                            void* instanceData)
{
    assert( QThread::currentThread() == qApp->thread() );
    if (instance == NULL) {
        // instance may be NULL if using OfxDialogSuiteV1
        OfxHost::OfxHostDataTLSPtr tls = _imp->ofxHost->getTLSData();
        instance = tls->lastEffectCallingMainEntry;
    } else {
#ifdef DEBUG
        OfxHost::OfxHostDataTLSPtr tls = _imp->ofxHost->getTLSData();
        assert(instance == tls->lastEffectCallingMainEntry);
#endif
    }
#ifdef OFX_SUPPORTS_DIALOG
    if (instance) {
        instance->dialog(instanceData);
    }
#else
    Q_UNUSED(instanceData);
#endif
}

std::list<std::string>
AppManager::getPluginIDs() const
{
    std::list<std::string> ret;

    for (PluginsMap::const_iterator it = _imp->_plugins.begin(); it != _imp->_plugins.end(); ++it) {
        assert( !it->second.empty() );
        ret.push_back(it->first);
    }

    return ret;
}

std::list<std::string>
AppManager::getPluginIDs(const std::string& filter)
{
    QString qFilter = QString::fromUtf8( filter.c_str() );
    std::list<std::string> ret;

    for (PluginsMap::const_iterator it = _imp->_plugins.begin(); it != _imp->_plugins.end(); ++it) {
        assert( !it->second.empty() );

        QString pluginID = QString::fromUtf8( it->first.c_str() );
        if ( pluginID.contains(qFilter, Qt::CaseInsensitive) ) {
            ret.push_back(it->first);
        }
    }

    return ret;
}


void
AppManager::initPython()
{
#ifdef NATRON_RUN_WITHOUT_PYTHON

    return;
#endif
    //Disable user sites as they could conflict with Natron bundled packages.
    //If this is set, Python won’t add the user site-packages directory to sys.path.
    //See https://www.python.org/dev/peps/pep-0370/
    //The Py_NoUserSiteDirectory global that used to be bumped here as well was deprecated
    //in Python 3.12; initializePython3() sets PyConfig::user_site_directory instead.
    //This qputenv() MUST stay ahead of Py_Initialize() (called by initializePython3()
    //below): CPython reads PYTHONNOUSERSITE while building its config during interpreter
    //startup, and snapshots the C environment into os.environ at the same point, so a
    //setenv() issued afterwards is visible to getenv() but changes nothing for Python.
    qputenv("PYTHONNOUSERSITE", "1");

    //
    // set up paths, clear those that don't exist or are not valid
    //
    QString binPath = QCoreApplication::applicationDirPath();
    binPath = QDir::toNativeSeparators(binPath);
    NATRON_PYTHON_NAMESPACE::setupPythonEnv(binPath.toStdString());

    ///Must be called prior to Py_Initialize (calls PyImport_AppendInittab())
    initBuiltinPythonModules();
    
    _imp->mainModule = NATRON_PYTHON_NAMESPACE::initializePython3(_imp->commandLineArgsWide);

    std::string err;
    std::string modulename = NATRON_ENGINE_PYTHON_MODULE_NAME;
    bool ok = NATRON_PYTHON_NAMESPACE::interpretPythonScript("import sys\nfrom math import *\nimport " + modulename, &err, 0);
    if (!ok) {
        throw std::runtime_error( tr("Error while loading python module %1: %2").arg( QString::fromUtf8( modulename.c_str() ) ).arg( QString::fromUtf8( err.c_str() ) ).toStdString() );
    }

    ok = NATRON_PYTHON_NAMESPACE::interpretPythonScript(modulename + ".natron = " + modulename + ".PyCoreApplication()\n", &err, 0);
    assert(ok);
    if (!ok) {
        throw std::runtime_error( tr("Error while loading python module %1: %2").arg( QString::fromUtf8( modulename.c_str() ) ).arg( QString::fromUtf8( err.c_str() ) ).toStdString() );
    }

    // The bindings cannot declare *paths, so Scene.load() is the Python wrapper of the list form.
    ok = NATRON_PYTHON_NAMESPACE::interpretPythonScript("def _natronSceneLoad(self, *paths, descendants=True):\n"
                                                        "    return self._load(list(paths), descendants)\n"
                                                        "_natronSceneLoad.__doc__ = "
                                                            + modulename + ".Scene._load.__doc__\n"
                                                            + modulename + ".Scene.load = _natronSceneLoad\n"
                                                                           "del _natronSceneLoad\n",
                                                        &err, 0);
    if (!ok) {
        qDebug() << "Scene.load() is unavailable:" << err.c_str();
    }

    if ( !isBackground() ) {
        modulename = NATRON_GUI_PYTHON_MODULE_NAME;
        ok = NATRON_PYTHON_NAMESPACE::interpretPythonScript("import sys\nimport " + modulename, &err, 0);
        assert(ok);
        if (!ok) {
            throw std::runtime_error( tr("Error while loading python module %1: %2").arg( QString::fromUtf8( modulename.c_str() ) ).arg( QString::fromUtf8( err.c_str() ) ).toStdString() );
        }

        ok = NATRON_PYTHON_NAMESPACE::interpretPythonScript(modulename + ".natron = " +
                                                            modulename + ".PyGuiApplication()\n", &err, 0);
        assert(ok);
        if (!ok) {
            throw std::runtime_error( tr("Error while loading python module %1: %2").arg( QString::fromUtf8( modulename.c_str() ) ).arg( QString::fromUtf8( err.c_str() ) ).toStdString() );
        }

        //redirect stdout/stderr
        std::string script(
            "class StreamCatcher:\n"
            "   def __init__(self):\n"
            "       self.value = ''\n"
            "   def write(self,txt):\n"
            "       self.value += txt\n"
            "   def clear(self):\n"
            "       self.value = ''\n"
            "catchOut = StreamCatcher()\n"
            "catchErr = StreamCatcher()\n"
            "sys.stdout = catchOut\n"
            "sys.stderr = catchErr\n");
        ok = NATRON_PYTHON_NAMESPACE::interpretPythonScript(script, &err, 0);
        assert(ok);
        if (!ok) {
            throw std::runtime_error( tr("Error while loading StreamCatcher: %1").arg( QString::fromUtf8( err.c_str() ) ).toStdString() );
        }
    }
} // AppManager::initPython

void
AppManager::tearDownPython()
{
#ifdef NATRON_RUN_WITHOUT_PYTHON

    return;
#endif
    if ( !Py_IsInitialized() ) {
        return;
    }

    ///See https://web.archive.org/web/20150918224620/http://wiki.blender.org/index.php/Dev:2.4/Source/Python/API/Threads
#if !defined(NDEBUG)
    QThread* curThread = QThread::currentThread();
    QString threadname = (qApp && qApp->thread() == curThread) ? QString::fromUtf8("Main") : curThread->objectName();
    qDebug() << QString::fromUtf8("Thread '%1' is asking the Python GIL").arg(threadname);
#endif
    PyGILState_Ensure();
#if !defined(NDEBUG)
    qDebug() << QString::fromUtf8("Thread '%1' got the Python GIL").arg(threadname);
#endif

    Py_DECREF(_imp->mainModule);
    // The stream catchers only feed the script editor, so an error raised while Python finalizes
    // (an atexit callback, a thread left running) would be lost in them.
    const char* const streams[][2] = { { "stdout", "__stdout__" }, { "stderr", "__stderr__" } };
    for (const auto& stream : streams) {
        PyObject* original = PySys_GetObject(stream[1]);
        if (original && (original != Py_None)) {
            PySys_SetObject(stream[0], original);
        }
    }
#if !defined(NDEBUG)
    qDebug() << "Finalizing Python";
#endif
    if (Py_FinalizeEx() < 0) {
        qWarning() << "Natron: Python could not flush its buffered output while finalizing";
    }
}

PyObject*
AppManager::getMainModule()
{
    return _imp->mainModule;
}

///The symbol has been generated by Shiboken in  Engine/NatronEngine/natronengine_module_wrapper.cpp
extern "C"
{
PyObject* PyInit_NatronEngine();
}

void
AppManager::initBuiltinPythonModules()
{
    int ret = PyImport_AppendInittab(NATRON_ENGINE_PYTHON_MODULE_NAME, &PyInit_NatronEngine);
    if (ret == -1) {
        throw std::runtime_error("Failed to initialize built-in Python module.");
    }
}

namespace {
// Py_Main finalises Python before it returns, and resetting a project runs Python: its close
// callback and the removal of each node's variable. The projects are reset from Python's exit
// handlers instead, which run before it finalises.
PyObject*
resetProjectsBeforePythonExit(PyObject* /*self*/,
                              PyObject* /*args*/)
{
    if (appPTR) {
        // A node's processing may need the Python lock to finish.
        PythonGILUnlocker unlocker;
        const AppInstanceVec instances = appPTR->getAppInstances();
        for (AppInstanceVec::const_iterator it = instances.begin(); it != instances.end(); ++it) {
            // No exception may cross Python's frames.
            try {
                (*it)->getProject()->reset(true /*aboutToQuit*/, true /*blocking*/);
            } catch (const std::exception& e) {
                std::cerr << "Resetting a project before Python exits failed: " << e.what() << std::endl;
            }
        }
    }
    Py_RETURN_NONE;
}

PyMethodDef resetProjectsBeforePythonExitDef = { "resetProjectsBeforePythonExit", resetProjectsBeforePythonExit, METH_NOARGS, nullptr };

bool
registerProjectsResetAtPythonExit()
{
    PyObject* atexitModule = PyImport_ImportModule("atexit");
    PyObject* function = atexitModule ? PyCFunction_New(&resetProjectsBeforePythonExitDef, nullptr) : nullptr;
    PyObject* result = function ? PyObject_CallMethod(atexitModule, "register", "O", function) : nullptr;

    Py_XDECREF(result);
    Py_XDECREF(function);
    Py_XDECREF(atexitModule);
    if (!result) {
        PyErr_Print();

        return false;
    }

    return true;
}
} // anon namespace

void
AppManager::launchPythonInterpreter()
{
    std::string err;
    std::string s = "app = app1\nroot = app\n";
    bool ok = NATRON_PYTHON_NAMESPACE::interpretPythonScript(s, &err, 0);

    assert(ok);
    if (!ok) {
        throw std::runtime_error("AppInstance::launchPythonInterpreter(): interpretPythonScript(" + s + " failed!");
    }

    PyGILState_Ensure(); // Py_Main does PyGILState_Release() for us.

    assert(PyThreadState_Get());
#if PY_VERSION_HEX >= 0x030400F0
    assert(PyGILState_Check()); // Not available prior to Python 3.4
#endif

    if (!registerProjectsResetAtPythonExit()) {
        throw std::runtime_error("AppManager::launchPythonInterpreter(): could not register the projects' reset with Python's atexit.");
    }

    Py_Main(1, &_imp->commandLineArgsWide[0]);
}

int
AppManager::isProjectAlreadyOpened(const std::string& projectFilePath) const
{
    QMutexLocker k(&_imp->_appInstancesMutex);

    for (AppInstanceVec::iterator it = _imp->_appInstances.begin(); it != _imp->_appInstances.end(); ++it) {
        ProjectPtr proj = (*it)->getProject();
        if (proj) {
            QString path = proj->getProjectPath();
            QString name = proj->getProjectFilename();
            std::string existingProject = path.toStdString() + name.toStdString();
            if (existingProject == projectFilePath) {
                return (*it)->getAppID();
            }
        }
    }

    return -1;
}

void
AppManager::setOnProjectLoadedCallback(const std::string& pythonFunc)
{
    _imp->_settings->setOnProjectLoadedCB(pythonFunc);
}

void
AppManager::setOnProjectCreatedCallback(const std::string& pythonFunc)
{
    _imp->_settings->setOnProjectCreatedCB(pythonFunc);
}

OFX::Host::ImageEffect::Descriptor*
AppManager::getPluginContextAndDescribe(OFX::Host::ImageEffect::ImageEffectPlugin* plugin,
                                        ContextEnum* ctx)
{
    return _imp->ofxHost->getPluginContextAndDescribe(plugin, ctx);
}

std::list<std::string>
AppManager::getNatronPath()
{
    std::list<std::string> ret;
    QStringList p = appPTR->getAllNonOFXPluginsPaths();

    for (QStringList::iterator it = p.begin(); it != p.end(); ++it) {
        ret.push_back( it->toStdString() );
    }

    return ret;
}

void
AppManager::appendToNatronPath(const std::string& path)
{
    appPTR->getCurrentSettings()->appendPythonGroupsPath(path);
}

#ifdef __NATRON_WIN32__
void
AppManager::registerUNCPath(const QString& path,
                            const QChar& driveLetter)
{
    assert( QThread::currentThread() == qApp->thread() );
    _imp->uncPathMapping[driveLetter] = path;
}

QString
AppManager::mapUNCPathToPathWithDriveLetter(const QString& uncPath) const
{
    assert( QThread::currentThread() == qApp->thread() );
    if ( uncPath.isEmpty() ) {
        return uncPath;
    }
    for (std::map<QChar, QString>::const_iterator it = _imp->uncPathMapping.begin(); it != _imp->uncPathMapping.end(); ++it) {
        int index = uncPath.indexOf(it->second);
        if (index == 0) {
            //We found the UNC mapping at the start of the path, replace it with a drive letter
            QString ret = uncPath;
            ret.remove( 0, it->second.size() );
            QString drive;
            drive.append(it->first);
            drive.append( QLatin1Char(':') );
            if ( !ret.isEmpty() && !ret.startsWith( QLatin1Char('/') ) ) {
                drive.append( QLatin1Char('/') );
            }
            ret.prepend(drive);

            return ret;
        }
    }

    return uncPath;
}

#endif

void
AppManager::getSupportedReaderFileFormats(std::vector<std::string>* formats) const
{
    *formats = OiioReadSupport::readableExtensions();
    for (std::string_view raw : RawExtensions::kExtensions) {
        if (std::find(formats->begin(), formats->end(), std::string(raw)) == formats->end()) {
            formats->push_back(std::string(raw));
        }
    }
}

void
AppManager::getSupportedWriterFileFormats(std::vector<std::string>* formats) const
{
    *formats = OiioWriteSupport::writableExtensions();
}

std::string
AppManager::getReaderPluginIDForFileType(const std::string & extension) const
{
    // The native Read decodes camera raw files itself, whatever OpenImageIO makes of them.
    if (RawExtensions::isRawExtension(extension)) {
        return std::string(PLUGINID_NATRON_READ);
    }

    return OiioReadSupport::formatNameForExtension(extension).empty() ? std::string() : std::string(PLUGINID_NATRON_READ);
}

std::string
AppManager::getReaderPluginIDForFile(const std::string& originalPath,
                                     const ProjectPtr& project) const
{
    std::string path = originalPath;
    if (project) {
        project->canonicalizePath(path);
    }
    const std::string::size_type dot = path.find_last_of('.');
    const std::string::size_type sep = path.find_last_of('/');
    const std::string extension = (dot == std::string::npos || (sep != std::string::npos && dot < sep)) ? std::string() : path.substr(dot + 1);
    const std::string byExtension = getReaderPluginIDForFileType(extension);
    if (byExtension.empty()) {
        return byExtension;
    }
    std::string firstFile = path;
    if (path.find_first_of("#%") != std::string::npos) {
        std::map<int, std::map<int, std::string>> sequence;
        FileSystemModel::filesListFromPattern(path, &sequence);
        if (!sequence.empty() && !sequence.begin()->second.empty()) {
            firstFile = sequence.begin()->second.begin()->second;
        }
    }
    // DeepRead reads the first part, so that is the part that decides.
    const std::shared_ptr<const OiioReadSupport::Header> header = OiioReadSupport::readHeader(firstFile, NULL, FilePin::eDisk);
    if (header && !header->subimages.empty() && header->subimages[0].deep) {
        return std::string(PLUGINID_NATRON_DEEPREAD);
    }

    return byExtension;
}

std::string
AppManager::getWriterPluginIDForFileType(const std::string & extension) const
{
    return OiioWriteSupport::formatNameForWritableExtension(extension).empty() ? std::string() : std::string(PLUGINID_NATRON_WRITE);
}


AppTLS*
AppManager::getAppTLS() const
{
    return &_imp->globalTLS;
}

RenderScheduler*
AppManager::getRenderScheduler()
{
    QMutexLocker k(&_imp->renderSchedulerMutex);

    if (!_imp->renderScheduler) {
        _imp->renderScheduler = std::make_shared<RenderScheduler>();
    }

    return _imp->renderScheduler.get();
}

bool
AppManager::hasRenderScheduler() const
{
    QMutexLocker k(&_imp->renderSchedulerMutex);

    return bool(_imp->renderScheduler);
}

QString
AppManager::getBoostVersion() const
{
    return QString::fromUtf8(BOOST_LIB_VERSION);
}

QString
AppManager::getQtVersion() const
{
    return QString::fromUtf8(QT_VERSION_STR) + QString::fromUtf8(" / ") + QString::fromUtf8( qVersion() );
}

QString
AppManager::getCairoVersion() const
{
    return QString::fromUtf8(CAIRO_VERSION_STRING) + QString::fromUtf8(" / ") + QString::fromUtf8( cairo_version_string() );
}


QString
AppManager::getHoedownVersion() const
{
    int major, minor, revision;
    hoedown_version(&major, &minor, &revision);
    return QString::fromUtf8(HOEDOWN_VERSION) + QString::fromUtf8(" / ") + QString::fromUtf8("%1.%2.%3").arg(major).arg(minor).arg(revision);
}


QString
AppManager::getCeresVersion() const
{
    return QString::fromUtf8(CERES_VERSION_STRING);
}


QString
AppManager::getOpenMVGVersion() const
{
    return QString::fromUtf8(OPENMVG_VERSION_STRING);
}


QString
AppManager::getPySideVersion() const
{
    return QString::fromUtf8(SHIBOKEN_VERSION);
}

const NATRON_NAMESPACE::OfxHost*
AppManager::getOFXHost() const
{
    return _imp->ofxHost.get();
}

GPUContextPool*
AppManager::getGPUContextPool() const
{
    return _imp->renderingContextPool.get();
}

static void
postNotification(NotificationSeverityEnum severity,
                 const char* consolePrefix,
                 const std::string& title,
                 const std::string& message,
                 const std::vector<NotificationAction>& actions,
                 bool useHtml,
                 bool writeToErrorLog)
{
    if (appPTR->isBackground() || !appPTR->getTopLevelInstance()) {
        std::cout << consolePrefix << ": " << title << ": " << message << std::endl;
    }
    appPTR->getNotificationCenter().post(severity, QString::fromStdString(title), QString::fromStdString(message), actions, useHtml, writeToErrorLog);
}

void
Notifications::error(const std::string& title, const std::string& message, bool useHtml, bool writeToErrorLog)
{
    postNotification(eNotificationSeverityError, "ERROR", title, message, std::vector<NotificationAction>(), useHtml, writeToErrorLog);
}

void
Notifications::warning(const std::string& title, const std::string& message, bool useHtml, bool writeToErrorLog)
{
    postNotification(eNotificationSeverityWarning, "WARNING", title, message, std::vector<NotificationAction>(), useHtml, writeToErrorLog);
}

void
Notifications::info(const std::string& title, const std::string& message, bool useHtml, bool writeToErrorLog)
{
    postNotification(eNotificationSeverityInfo, "INFO", title, message, std::vector<NotificationAction>(), useHtml, writeToErrorLog);
}

void
Notifications::error(const std::string& title, const std::string& message, const std::vector<NotificationAction>& actions, bool useHtml, bool writeToErrorLog)
{
    postNotification(eNotificationSeverityError, "ERROR", title, message, actions, useHtml, writeToErrorLog);
}

void
Notifications::warning(const std::string& title, const std::string& message, const std::vector<NotificationAction>& actions, bool useHtml, bool writeToErrorLog)
{
    postNotification(eNotificationSeverityWarning, "WARNING", title, message, actions, useHtml, writeToErrorLog);
}

void
Notifications::info(const std::string& title, const std::string& message, const std::vector<NotificationAction>& actions, bool useHtml, bool writeToErrorLog)
{
    postNotification(eNotificationSeverityInfo, "INFO", title, message, actions, useHtml, writeToErrorLog);
}

void
Dialogs::errorDialog(const std::string & title,
                     const std::string & message,
                     bool useHtml)
{
    appPTR->hideSplashScreen();
    AppInstancePtr topLvlInstance = appPTR->getTopLevelInstance();
    if ( topLvlInstance && !appPTR->isBackground() ) {
        topLvlInstance->errorDialog(title, message, useHtml);
    } else {
        std::cerr << "ERROR: " << title << ": " <<  message << std::endl;
    }
}

void
Dialogs::errorDialog(const std::string & title,
                     const std::string & message,
                     bool* stopAsking,
                     bool useHtml)
{
    appPTR->hideSplashScreen();
    AppInstancePtr topLvlInstance = appPTR->getTopLevelInstance();
    if ( topLvlInstance && !appPTR->isBackground() ) {
        topLvlInstance->errorDialog(title, message, stopAsking, useHtml);
    } else {
        std::cerr << "ERROR: " << title << ": " <<  message << std::endl;
    }
}

void
Dialogs::warningDialog(const std::string & title,
                       const std::string & message,
                       bool useHtml)
{
    appPTR->hideSplashScreen();
    AppInstancePtr topLvlInstance = appPTR->getTopLevelInstance();
    if ( topLvlInstance && !appPTR->isBackground() ) {
        topLvlInstance->warningDialog(title, message, useHtml);
    } else {
        std::cerr << "WARNING: " << title << ": " << message << std::endl;
    }
}

void
Dialogs::warningDialog(const std::string & title,
                       const std::string & message,
                       bool* stopAsking,
                       bool useHtml)
{
    appPTR->hideSplashScreen();
    AppInstancePtr topLvlInstance = appPTR->getTopLevelInstance();
    if ( topLvlInstance && !appPTR->isBackground() ) {
        topLvlInstance->warningDialog(title, message, stopAsking, useHtml);
    } else {
        std::cerr << "WARNING: " << title << ":" << message << std::endl;
    }
}

void
Dialogs::informationDialog(const std::string & title,
                           const std::string & message,
                           bool useHtml)
{
    appPTR->hideSplashScreen();
    AppInstancePtr topLvlInstance = appPTR->getTopLevelInstance();
    if ( topLvlInstance && !appPTR->isBackground() ) {
        topLvlInstance->informationDialog(title, message, useHtml);
    } else {
        std::cout << "INFO: " << title << ":" << message << std::endl;
    }
}

void
Dialogs::informationDialog(const std::string & title,
                           const std::string & message,
                           bool* stopAsking,
                           bool useHtml)
{
    appPTR->hideSplashScreen();
    AppInstancePtr topLvlInstance = appPTR->getTopLevelInstance();
    if ( topLvlInstance && !appPTR->isBackground() ) {
        topLvlInstance->informationDialog(title, message, stopAsking, useHtml);
    } else {
        std::cout << "INFO: " << title << ":" << message << std::endl;
    }
}

StandardButtonEnum
Dialogs::questionDialog(const std::string & title,
                        const std::string & message,
                        bool useHtml,
                        StandardButtons buttons,
                        StandardButtonEnum defaultButton)
{
    appPTR->hideSplashScreen();
    AppInstancePtr topLvlInstance = appPTR->getTopLevelInstance();
    if ( topLvlInstance && !appPTR->isBackground() ) {
        return topLvlInstance->questionDialog(title, message, useHtml, buttons, defaultButton);
    } else {
        std::cout << "QUESTION ASKED: " << title << ":" << message << std::endl;
        std::cout << NATRON_APPLICATION_NAME " answered yes." << std::endl;

        return eStandardButtonYes;
    }
}

StandardButtonEnum
Dialogs::questionDialog(const std::string & title,
                        const std::string & message,
                        bool useHtml,
                        StandardButtons buttons,
                        StandardButtonEnum defaultButton,
                        bool* stopAsking)
{
    appPTR->hideSplashScreen();
    AppInstancePtr topLvlInstance = appPTR->getTopLevelInstance();
    if ( topLvlInstance && !appPTR->isBackground() ) {
        return topLvlInstance->questionDialog(title, message, useHtml, buttons, defaultButton, stopAsking);
    } else {
        std::cout << "QUESTION ASKED: " << title << ":" << message << std::endl;
        std::cout << NATRON_APPLICATION_NAME " answered yes." << std::endl;

        return eStandardButtonYes;
    }
}

#if 0 // dead code
std::size_t
NATRON_PYTHON_NAMESPACE::findNewLineStartAfterImports(std::string& script)
{
    ///Find position of the last import
    size_t foundImport = script.find("import ");

    if (foundImport != std::string::npos) {
        for (;; ) {
            size_t found = script.find("import ", foundImport + 1);
            if (found == std::string::npos) {
                break;
            } else {
                foundImport = found;
            }
        }
    }

    if (foundImport == std::string::npos) {
        return 0;
    }

    ///find the next end line aftr the import
    size_t endLine = script.find('\n', foundImport + 1);


    if (endLine == std::string::npos) {
        //no end-line, add one
        script.append("\n");

        return script.size();
    } else {
        return endLine + 1;
    }
}

#endif

PyObject*
NATRON_PYTHON_NAMESPACE::getMainModule()
{
    return appPTR->getMainModule();
}

#if 0 // dead code
std::size_t
NATRON_PYTHON_NAMESPACE::ensureScriptHasModuleImport(const std::string& moduleName,
                                                     std::string& script)
{
    /// import module
    script = "from " + moduleName + " import * \n" + script;

    return NATRON_PYTHON_NAMESPACE::findNewLineStartAfterImports(script);
}

#endif

namespace {
std::atomic<U64> gInterpretedScripts { 0 };
}

U64
NATRON_PYTHON_NAMESPACE::getInterpretedScriptsCount()
{
    return gInterpretedScripts.load();
}

bool
NATRON_PYTHON_NAMESPACE::interpretPythonScript(const std::string& script,
                                               std::string* error,
                                               std::string* output)
{
#ifdef NATRON_RUN_WITHOUT_PYTHON

    return true;
#endif
    gInterpretedScripts.fetch_add(1);
    PythonGILLocker pgl;
    PyObject* mainModule = NATRON_PYTHON_NAMESPACE::getMainModule();
    int status = -1;
#if 0 //USE_PYRUN_SIMPLESTRING
    status = PyRun_SimpleString(script.c_str());
#else
    PyObject* dict = PyModule_GetDict(mainModule);

    PyErr_Clear();

    ///This is faster than PyRun_SimpleString since is doesn't call PyImport_AddModule("__main__")
    PyObject* v = PyRun_String(script.c_str(), Py_file_input, dict, 0);
    if (v) {
        Py_DECREF(v);
        status = 0;
    }
#endif

    if (error) {
        error->clear();
    }
    PyObject* ex = PyErr_Occurred();
    if (ex) {
        assert(status < 0);
        if (!error) {
            PyErr_Clear();
        } else {
            PyObject *pyExcType;
            PyObject *pyExcValue;
            PyObject *pyExcTraceback;
            PyErr_Fetch(&pyExcType, &pyExcValue, &pyExcTraceback); // also clears the error indicator
            //PyErr_NormalizeException(&pyExcType, &pyExcValue, &pyExcTraceback);

            PyObject* pyStr = PyObject_Str(pyExcValue);
            if (pyStr) {
                std::string str = NATRON_PYTHON_NAMESPACE::PyStringToStdString(pyStr);
                if ( error && !str.empty() ) {
                    *error += std::string("Python exception: ") + str + '\n';
                }
                Py_DECREF(pyStr);

                // See if we can get a full traceback
                PyObject* module_name = PyUnicode_FromString("traceback");
                PyObject* pyth_module = PyImport_Import(module_name);
                Py_DECREF(module_name);

                if (pyth_module != NULL) {
                    PyObject* pyth_func;
                    if (!pyExcTraceback) {
                        pyth_func = PyObject_GetAttrString(pyth_module, "format_exception_only");
                    } else {
                        pyth_func = PyObject_GetAttrString(pyth_module, "format_exception");
                    }
                    Py_DECREF(pyth_module);
                    if (pyth_func && PyCallable_Check(pyth_func)) {
                        PyObject *pyth_val = PyObject_CallFunctionObjArgs(pyth_func, pyExcType, pyExcValue, pyExcTraceback, NULL);
                        if (pyth_val) {
                            PyObject *emptyString = PyUnicode_FromString("");
                            PyObject *strList = PyObject_CallMethod(emptyString, (char*)"join", (char*)"(O)", pyth_val);
                            Py_DECREF(emptyString);
                            Py_DECREF(pyth_val);
                            pyStr = PyObject_Str(strList);
                            Py_DECREF(strList);
                            if (pyStr) {
                                str = NATRON_PYTHON_NAMESPACE::PyStringToStdString(pyStr);
                                if ( error && !str.empty() ) {
                                    *error += str + '\n';
                                }
                                Py_DECREF(pyStr);
                            }
                        }
                    }
                }
            }
        }
    }
    if ( !appPTR->isBackground() ) {
        ///Gui session, do stdout, stderr redirection
        PyObject *errCatcher = 0;
        PyObject *outCatcher = 0;

        if ( error && PyObject_HasAttrString(mainModule, "catchErr") ) {
            errCatcher = PyObject_GetAttrString(mainModule, "catchErr"); //get our catchOutErr created above, new ref
        }

        if ( output && PyObject_HasAttrString(mainModule, "catchOut") ) {
            outCatcher = PyObject_GetAttrString(mainModule, "catchOut"); //get our catchOutErr created above, new ref
        }

        PyErr_Print(); //make python print any errors

        PyObject *errorObj = 0;
        if (errCatcher && error) {
            errorObj = PyObject_GetAttrString(errCatcher, "value"); //get the  stderr from our catchErr object, new ref
            assert(errorObj);
            *error += PyStringToStdString(errorObj);
            PyObject* unicode = PyUnicode_FromString("");
            PyObject_SetAttrString(errCatcher, "value", unicode);
            Py_DECREF(errorObj);
            Py_DECREF(errCatcher);
        }
        PyObject *outObj = 0;
        if (outCatcher && output) {
            outObj = PyObject_GetAttrString(outCatcher, "value"); //get the stdout from our catchOut object, new ref
            assert(outObj);
            *output = PyStringToStdString(outObj);
            PyObject* unicode = PyUnicode_FromString("");
            PyObject_SetAttrString(outCatcher, "value", unicode);
            Py_DECREF(outObj);
            Py_DECREF(outCatcher);
        }

        if ( error && !error->empty() ) {
            *error = "While executing script:\n" + script + "Python error:\n" + *error;

            return false;
        }

        return status == 0;
    } else {
        if (ex) {
            PyErr_Print();

            return false;
        } else {
            return status == 0;
        }
    }
} // NATRON_PYTHON_NAMESPACE::interpretPythonScript

#if 0 // dead code
void
NATRON_PYTHON_NAMESPACE::compilePyScript(const std::string& script,
                                         PyObject** code)
{
    ///Must be locked
    assert( PyThreadState_Get() );

    *code = (PyObject*)Py_CompileString(script.c_str(), "<string>", Py_file_input);
    if (PyErr_Occurred() || !*code) {
#ifdef DEBUG
        PyErr_Print();
#endif
        throw std::runtime_error("failed to compile the script");
    }
}

#endif

static std::string
makeNameScriptFriendlyInternal(const std::string& str,
                               bool allowDots)
{
    if (str == "from") {
        return "pFrom";
    } else if (str == "lambda") {
        return "pLambda";
    }
    ///Remove any non alpha-numeric characters from the baseName
    std::locale loc;
    std::string cpy;
    for (std::size_t i = 0; i < str.size(); ++i) {
        ///Ignore starting digits
        if ( cpy.empty() && std::isdigit(str[i], loc) ) {
            cpy.push_back('p');
            cpy.push_back(str[i]);
            continue;
        }

        ///Spaces becomes underscores
        if ( std::isspace(str[i], loc) ) {
            cpy.push_back('_');
        }
        ///Non alpha-numeric characters are not allowed in python
        else if ( (str[i] == '_') || std::isalnum(str[i], loc) || ( allowDots && (str[i] == '.') ) ) {
            cpy.push_back(str[i]);
        }
    }

    return cpy;
}

std::string
NATRON_PYTHON_NAMESPACE::makeNameScriptFriendlyWithDots(const std::string& str)
{
    return makeNameScriptFriendlyInternal(str, true);
}

std::string
NATRON_PYTHON_NAMESPACE::makeNameScriptFriendly(const std::string& str)
{
    return makeNameScriptFriendlyInternal(str, false);
}

bool
NATRON_PYTHON_NAMESPACE::isKeyword(const std::string& str)
{
    const char* const kw[] = { "False", "None", "True", "and", "as", "assert",
        "async", "await", "break", "class", "continue", "def", "del", "elif",
        "else", "except", "finally", "for", "from", "global", "if", "import",
        "in", "is", "lambda", "nonlocal", "not", "or", "pass", "raise", "return",
        "try", "while", "with", "yield", NULL };
    for (const char* const *k = kw; *k != NULL; ++k) {
        if (str == *k) {
            return true;
        }
    }
    return false;
}

#if !defined(NDEBUG) && !defined(DEBUG_PYTHON_GIL)
//#pragma message WARN("define DEBUG_PYTHON_GIL in AppManager.h to debug Python GIL issues")
#endif

#ifdef DEBUG_PYTHON_GIL
QMap<QString,int> PythonGILLocker::pythonCount;
#ifdef USE_NATRON_GIL
QMap<QString,int> PythonGILLocker::natronCount;
#endif
#endif

// Follow https://web.archive.org/web/20150918224620/http://wiki.blender.org/index.php/Dev:2.4/Source/Python/API/Threads
PythonGILLocker::PythonGILLocker()
    : state(PyGILState_UNLOCKED)
{
#ifdef DEBUG_PYTHON_GIL
    if (!Py_IsInitialized()) {
        throw std::runtime_error("Trying to execute python code, but Py_IsInitialized() returns false");
    }
#endif
    assert(Py_IsInitialized());

    // Also take the Python GIL, since not doing so seems to crash Natron during recursive Natron->Python->Natron->Python calls, see https://github.com/NatronGitHub/Natron/issues/379
    // Follow https://web.archive.org/web/20150918224620/http://wiki.blender.org/index.php/Dev:2.4/Source/Python/API/Threads
    // Take the GIL for this thread
#ifdef DEBUG_PYTHON_GIL
    QThread* curThread = QThread::currentThread();
    QString threadname = (qApp && qApp->thread() == curThread) ? QString::fromUtf8("Main") : curThread->objectName();
    qDebug() << QString::fromUtf8("Thread '%1' is asking the Python GIL").arg(threadname);
#endif
    state = PyGILState_Ensure();
#ifdef DEBUG_PYTHON_GIL
    ++pythonCount[threadname];
    qDebug() << QString::fromUtf8("Thread '%1' got the Python GIL (%2)").arg(threadname).arg(pythonCount[threadname]);
#endif

#ifdef USE_NATRON_GIL
    // Take the Natron GIL https://github.com/NatronGitHub/Natron/commit/46d9d616dfebfbb931a79776734e2fa17202f7cb
    // We do this after we got the Python GIL, to avoid deadlocks:
    // If we do it the other way, this thread may be waiting for the Python GIL while keeping the Natron GIL
    // locked, thus preventing other threads from getting the Python GIL.
    if (appPTR) {
#ifdef DEBUG_PYTHON_GIL
        qDebug() << QString::fromUtf8("Thread '%1' is asking the Natron GIL").arg(threadname);
#endif
        appPTR->takeNatronGIL();
#ifdef DEBUG_PYTHON_GIL
        ++natronCount[threadname];
        qDebug() << QString::fromUtf8("Thread '%1' got the Natron GIL (%2)").arg(threadname).arg(natronCount[threadname]);
#endif
    }
#endif

    assert(PyThreadState_Get());
#if PY_VERSION_HEX >= 0x030400F0
    assert(PyGILState_Check()); // Not available prior to Python 3.4
#endif
}

PythonGILLocker::~PythonGILLocker()
{
    // Release the Natron GIL https://github.com/NatronGitHub/Natron/commit/46d9d616dfebfbb931a79776734e2fa17202f7cb
#ifdef DEBUG_PYTHON_GIL
    QThread* curThread = QThread::currentThread();
    QString threadname = (qApp && qApp->thread() == curThread) ? QString::fromUtf8("Main") : curThread->objectName();
#endif
#ifdef USE_NATRON_GIL
    if (appPTR) {
#ifdef DEBUG_PYTHON_GIL
        qDebug() << QString::fromUtf8("Thread '%1' is releasing the Natron GIL (%2)").arg(threadname).arg(natronCount[threadname]);
        --natronCount[threadname];
#endif
        appPTR->releaseNatronGIL();
    }
#endif

    // We took the Python GIL too, so release it here.
    // Follow https://web.archive.org/web/20150918224620/http://wiki.blender.org/index.php/Dev:2.4/Source/Python/API/Threads
#if PY_VERSION_HEX >= 0x030400F0
    assert(PyGILState_Check());  // Not available prior to Python 3.4
#endif
    // Release the GIL, no thread will own it afterwards.
#ifdef DEBUG_PYTHON_GIL
    qDebug() << QString::fromUtf8("Thread '%1' is releasing the Python GIL (%2)").arg(threadname).arg(pythonCount[threadname]);
    --pythonCount[threadname];
#endif
    PyGILState_Release(state);
}

PythonGILUnlocker::PythonGILUnlocker()
{
#ifdef DEBUG_PYTHON_GIL
    if (!Py_IsInitialized()) {
        throw std::runtime_error("Trying to execute python code, but Py_IsInitialized() returns false");
    }
#endif
    assert(Py_IsInitialized());

    // Also take the Python GIL, since not doing so seems to crash Natron during recursive Natron->Python->Natron->Python calls, see https://github.com/NatronGitHub/Natron/issues/379
    // Follow https://web.archive.org/web/20150918224620/http://wiki.blender.org/index.php/Dev:2.4/Source/Python/API/Threads
    // Take the GIL for this thread
#ifdef DEBUG_PYTHON_GIL
    QThread* curThread = QThread::currentThread();
    QString threadname = (qApp && qApp->thread() == curThread) ? QString::fromUtf8("Main") : curThread->objectName();
    qDebug() << QString::fromUtf8("Thread '%1' is releasing the Python GIL").arg(threadname);
#endif
    assert(PyThreadState_Get());
#if PY_VERSION_HEX >= 0x030400F0
    assert(PyGILState_Check()); // Not available prior to Python 3.4
#endif
    PyGILState_Release(PyGILState_UNLOCKED);
#ifdef DEBUG_PYTHON_GIL
    qDebug() << QString::fromUtf8("Thread '%1' released the Python GIL").arg(threadname);
#endif

#ifdef USE_NATRON_GIL
    // Take the Natron GIL https://github.com/NatronGitHub/Natron/commit/46d9d616dfebfbb931a79776734e2fa17202f7cb
    // We do this after we got the Python GIL, to avoid deadlocks:
    // If we do it the other way, this thread may be waiting for the Python GIL while keeping the Natron GIL
    // locked, thus preventing other threads from getting the Python GIL.
    if (appPTR) {
#ifdef DEBUG_PYTHON_GIL
        qDebug() << QString::fromUtf8("Thread '%1' is releasing the Natron GIL").arg(threadname);
#endif
        appPTR->releaseNatronGIL();
#ifdef DEBUG_PYTHON_GIL
        qDebug() << QString::fromUtf8("Thread '%1' released the Natron GIL").arg(threadname);
#endif
    }
#endif
}

PythonGILUnlocker::~PythonGILUnlocker()
{
    // Take the Natron GIL https://github.com/NatronGitHub/Natron/commit/46d9d616dfebfbb931a79776734e2fa17202f7cb
#ifdef DEBUG_PYTHON_GIL
    QThread* curThread = QThread::currentThread();
    QString threadname = (qApp && qApp->thread() == curThread) ? QString::fromUtf8("Main") : curThread->objectName();
#endif
#ifdef USE_NATRON_GIL
    if (appPTR) {
#ifdef DEBUG_PYTHON_GIL
        qDebug() << QString::fromUtf8("Thread '%1' is asking the Natron GIL").arg(threadname);
#endif
        appPTR->takeNatronGIL();
    }
#endif

    // We released the Python GIL too, so take it here.
    // Follow https://web.archive.org/web/20150918224620/http://wiki.blender.org/index.php/Dev:2.4/Source/Python/API/Threads
#if PY_VERSION_HEX >= 0x030400F0
    assert(!PyGILState_Check());  // Not available prior to Python 3.4
#endif
    // Release the GIL, no thread will own it afterwards.
#ifdef DEBUG_PYTHON_GIL
    qDebug() << QString::fromUtf8("Thread '%1' is asking the Python GIL").arg(threadname);
#endif
    /* PyGILState_STATE state = */
    PyGILState_Ensure();
#ifdef DEBUG_PYTHON_GIL
    qDebug() << QString::fromUtf8("Thread '%1' got the Python GIL").arg(threadname);
#endif

    assert(PyThreadState_Get());
#if PY_VERSION_HEX >= 0x030400F0
    assert(PyGILState_Check()); // Not available prior to Python 3.4
#endif
}

PythonUnlockedWhileWaiting::PythonUnlockedWhileWaiting()
    : _state(nullptr)
{
    if (Py_IsInitialized() && PyGILState_Check()) {
        _state = PyEval_SaveThread();
    }
}

PythonUnlockedWhileWaiting::~PythonUnlockedWhileWaiting()
{
    if (_state) {
        PyEval_RestoreThread(_state);
    }
}

static bool
getGroupInfosInternal(const std::string& modulePath,
                      const std::string& pythonModule,
                      std::string* pluginID,
                      std::string* pluginLabel,
                      std::string* iconFilePath,
                      std::string* grouping,
                      std::string* description,
                      bool* isToolset,
                      unsigned int* version)
{
#ifdef NATRON_RUN_WITHOUT_PYTHON

    return false;
#endif
    PythonGILLocker pgl;
    static const QString script = QString::fromUtf8("import sys\n"
                                                    "import %1\n"
                                                    "ret = True\n"
                                                    "if not hasattr(%1,\"createInstance\") or not hasattr(%1.createInstance,\"__call__\"):\n"
                                                    "    ret = False\n"
                                                    "if not hasattr(%1,\"getLabel\") or not hasattr(%1.getLabel,\"__call__\"):\n"
                                                    "    ret = False\n"
                                                    "templateLabel=\"\"\n"
                                                    "if ret == True:\n"
                                                    "    templateLabel = %1.getLabel()\n"
                                                    "pluginID = templateLabel\n"
                                                    "version = 1\n"
                                                    "isToolset = False\n"
                                                    "if hasattr(%1,\"getVersion\") and hasattr(%1.getVersion,\"__call__\"):\n"
                                                    "    version = %1.getVersion()\n"
                                                    "if hasattr(%1,\"getIsToolset\") and hasattr(%1.getIsToolset,\"__call__\"):\n"
                                                    "    isToolset = %1.getIsToolset()\n"
                                                    "description=\"\"\n"
                                                    "if hasattr(%1,\"getPluginDescription\") and hasattr(%1.getPluginDescription,\"__call__\"):\n"
                                                    "    description = %1.getPluginDescription()\n"
                                                    "elif hasattr(%1,\"getDescription\") and hasattr(%1.getDescription,\"__call__\"):\n" // Check old function name for compat
                                                    "    description = %1.getDescription()\n"
                                                    "if hasattr(%1,\"getPluginID\") and hasattr(%1.getPluginID,\"__call__\"):\n"
                                                    "    pluginID = %1.getPluginID()\n"
                                                    "if ret == True and hasattr(%1,\"getIconPath\") and hasattr(%1.getIconPath,\"__call__\"):\n"
                                                    "    global templateIcon\n"
                                                    "    templateIcon = %1.getIconPath()\n"
                                                    "if ret == True and hasattr(%1,\"getGrouping\") and hasattr(%1.getGrouping,\"__call__\"):\n"
                                                    "    global templateGrouping\n"
                                                    "    templateGrouping =  %1.getGrouping()\n");
    std::string toRun = script.arg( QString::fromUtf8( pythonModule.c_str() ) ).toStdString();
    std::string err;
    if ( !NATRON_PYTHON_NAMESPACE::interpretPythonScript(toRun, &err, 0) ) {
        QString logStr = QCoreApplication::translate("AppManager", "Was not recognized as a PyPlug: %1").arg( QString::fromUtf8( err.c_str() ) );
        appPTR->writeToErrorLog_mt_safe(QString::fromUtf8(pythonModule.c_str()), QDateTime::currentDateTime(), logStr);

        return false;
    }

    PyObject* mainModule = NATRON_PYTHON_NAMESPACE::getMainModule();
    PyObject* retObj = PyObject_GetAttrString(mainModule, "ret"); //new ref
    assert(retObj);
    if (PyObject_IsTrue(retObj) == 0) {
        Py_XDECREF(retObj);

        return false;
    }
    Py_XDECREF(retObj);

    std::string deleteScript("del ret\n"
                             "del templateLabel\n");
    PyObject* labelObj = 0;
    labelObj = PyObject_GetAttrString(mainModule, "templateLabel"); //new ref

    PyObject* idObj = 0;
    idObj = PyObject_GetAttrString(mainModule, "pluginID"); //new ref

    PyObject* iconObj = 0;
    if ( PyObject_HasAttrString(mainModule, "templateIcon") ) {
        iconObj = PyObject_GetAttrString(mainModule, "templateIcon"); //new ref
    }
    PyObject* iconGrouping = 0;
    if ( PyObject_HasAttrString(mainModule, "templateGrouping") ) {
        iconGrouping = PyObject_GetAttrString(mainModule, "templateGrouping"); //new ref
    }

    PyObject* versionObj = 0;
    if ( PyObject_HasAttrString(mainModule, "version") ) {
        versionObj = PyObject_GetAttrString(mainModule, "version"); //new ref
    }

    PyObject* isToolsetObj = 0;
    if ( PyObject_HasAttrString(mainModule, "isToolset") ) {
        isToolsetObj = PyObject_GetAttrString(mainModule, "isToolset"); //new ref
    }

    PyObject* pluginDescriptionObj = 0;
    if ( PyObject_HasAttrString(mainModule, "description") ) {
        pluginDescriptionObj = PyObject_GetAttrString(mainModule, "description"); //new ref
    }

    assert(labelObj);


    *pluginLabel = NATRON_PYTHON_NAMESPACE::PyStringToStdString(labelObj);
    Py_XDECREF(labelObj);

    if (idObj) {
        *pluginID = NATRON_PYTHON_NAMESPACE::PyStringToStdString(idObj);
        deleteScript.append("del pluginID\n");
        Py_XDECREF(idObj);
    }

    if (iconObj) {
        *iconFilePath = NATRON_PYTHON_NAMESPACE::PyStringToStdString(iconObj);
        QFileInfo iconInfo( QString::fromUtf8( modulePath.c_str() ) + QString::fromUtf8( iconFilePath->c_str() ) );
        *iconFilePath =  iconInfo.canonicalFilePath().toStdString();

        deleteScript.append("del templateIcon\n");
        Py_XDECREF(iconObj);
    }
    if (iconGrouping) {
        *grouping = NATRON_PYTHON_NAMESPACE::PyStringToStdString(iconGrouping);
        deleteScript.append("del templateGrouping\n");
        Py_XDECREF(iconGrouping);
    }

    if (versionObj) {
        *version = (unsigned int)PyLong_AsLong(versionObj);
        deleteScript.append("del version\n");
        Py_XDECREF(versionObj);
    }

    if ( isToolsetObj && PyBool_Check(isToolsetObj) ) {
        *isToolset = (isToolsetObj == Py_True) ? true : false;
        deleteScript.append("del isToolset\n");
        Py_XDECREF(isToolsetObj);
    }


    if (pluginDescriptionObj) {
        *description = NATRON_PYTHON_NAMESPACE::PyStringToStdString(pluginDescriptionObj);
        deleteScript.append("del description\n");
        Py_XDECREF(pluginDescriptionObj);
    }

    if ( grouping->empty() ) {
        *grouping = PLUGIN_GROUP_OTHER;
    }


    bool ok = NATRON_PYTHON_NAMESPACE::interpretPythonScript(deleteScript, &err, NULL);
    assert(ok);
    if (!ok) {
        throw std::runtime_error("getGroupInfos(): interpretPythonScript(" + deleteScript + " failed!");
    }

    return true;
} // getGroupInfosInternal

static
bool
getGroupInfosFromQtResourceFile(const std::string& resourceFileName,
                                const std::string& modulePath,
                                const std::string& pythonModule,
                                std::string* pluginID,
                                std::string* pluginLabel,
                                std::string* iconFilePath,
                                std::string* grouping,
                                std::string* description,
                                bool* isToolset,
                                unsigned int* version)
{
    ///Must be locked
    assert( PyThreadState_Get() );

    QString qModulePath = QString::fromUtf8( resourceFileName.c_str() );

    assert( qModulePath.startsWith( QString::fromUtf8(":/Resources") ) );

    QFile moduleContent(qModulePath);
    if ( !moduleContent.open(QIODevice::ReadOnly | QIODevice::Text) ) {
        return false;
    }

    QByteArray utf8bytes = QString::fromUtf8( pythonModule.c_str() ).toUtf8();
    char *moduleName = utf8bytes.data();
    PyObject* moduleCode = Py_CompileString(moduleContent.readAll().constData(), moduleName, Py_file_input);
    if (!moduleCode) {
        return false;
    }
    PyObject* module = PyImport_ExecCodeModule(moduleName, moduleCode);
    if (!module) {
        return false;
    }

    //Now that the module is loaded, use the regular version
    return getGroupInfosInternal(modulePath, pythonModule, pluginID, pluginLabel, iconFilePath, grouping, description, isToolset, version);
    //PyDict_SetItemString(priv->globals, moduleName, module);
}

bool
NATRON_PYTHON_NAMESPACE::getGroupInfos(const std::string& modulePath,
                                       const std::string& pythonModule,
                                       std::string* pluginID,
                                       std::string* pluginLabel,
                                       std::string* iconFilePath,
                                       std::string* grouping,
                                       std::string* description,
                                       bool* isToolset,
                                       unsigned int* version)
{
#ifdef NATRON_RUN_WITHOUT_PYTHON

    return false;
#endif

    {
        std::string tofind(":/Resources");
        if (modulePath.substr( 0, tofind.size() ) == tofind) {
            std::string resourceFileName = modulePath + pythonModule + ".py";

            return getGroupInfosFromQtResourceFile(resourceFileName, modulePath, pythonModule, pluginID, pluginLabel, iconFilePath, grouping, description, isToolset, version);
        }
    }

    return getGroupInfosInternal(modulePath, pythonModule, pluginID, pluginLabel, iconFilePath, grouping, description, isToolset, version);
}

void
NATRON_PYTHON_NAMESPACE::getFunctionArguments(const std::string& pyFunc,
                                              std::string* error,
                                              std::vector<std::string>* args)
{
#ifdef NATRON_RUN_WITHOUT_PYTHON

    return;
#endif
    std::stringstream ss;
    ss << "import inspect\n";
    ss << "args_spec = inspect.getfullargspec(" << pyFunc << ")\n";
    std::string script = ss.str();
    std::string output;
    bool ok = NATRON_PYTHON_NAMESPACE::interpretPythonScript(script, error, &output);
    if (!ok) {
        throw std::runtime_error("NATRON_PYTHON_NAMESPACE::getFunctionArguments(): interpretPythonScript(" + script + " failed!");
    }
    PyObject* mainModule = NATRON_PYTHON_NAMESPACE::getMainModule();
    PyObject* args_specObj = 0;
    PythonGILLocker pgl;

    if ( PyObject_HasAttrString(mainModule, "args_spec") ) {
        args_specObj = PyObject_GetAttrString(mainModule, "args_spec");
    }
    assert(args_specObj);
    PyObject* argListObj = 0;

    if (args_specObj) {
        argListObj = PyTuple_GetItem(args_specObj, 0);
        assert(argListObj);
        if (argListObj) {
            // size = PyObject_Size(argListObj)
            assert( PyList_Check(argListObj) );
            Py_ssize_t size = PyList_Size(argListObj);
            for (Py_ssize_t i = 0; i < size; ++i) {
                PyObject* itemObj = PyList_GetItem(argListObj, i);
                assert(itemObj);
                if (itemObj) {
                    std::string itemName = PyStringToStdString(itemObj);
                    assert( !itemName.empty() );
                    if ( !itemName.empty() ) {
                        args->push_back(itemName);
                    }
                }
            }
            if ( (PyTuple_GetItem(args_specObj, 1) != Py_None) || (PyTuple_GetItem(args_specObj, 2) != Py_None) ) {
                error->append("Function contains variadic arguments which is unsupported.");

                return;
            }
        }
    }
}

/**
 * @brief Given a fullyQualifiedName, e.g: app1.Group1.Blur1
 * this function returns the PyObject attribute of Blur1 if it is defined, or Group1 otherwise
 * If app1 or Group1 does not exist at this point, this is a failure.
 **/
PyObject*
NATRON_PYTHON_NAMESPACE::getAttrRecursive(const std::string& fullyQualifiedName,
                                          PyObject* parentObj,
                                          bool* isDefined)
{
#ifdef NATRON_RUN_WITHOUT_PYTHON

    return 0;
#endif
    std::size_t foundDot = fullyQualifiedName.find(".");
    std::string attrName = foundDot == std::string::npos ? fullyQualifiedName : fullyQualifiedName.substr(0, foundDot);
    PyObject* obj = 0;
    {
        PythonGILLocker pgl;
        if ( PyObject_HasAttrString( parentObj, attrName.c_str() ) ) {
            obj = PyObject_GetAttrString( parentObj, attrName.c_str() );
        }
    }
    ///We either found the parent object or we are on the last object in which case we return the parent
    if (!obj) {
        //assert(fullyQualifiedName.find(".") == std::string::npos);
        *isDefined = false;

        return parentObj;
    } else {
        std::string recurseName;
        if (foundDot != std::string::npos) {
            recurseName = fullyQualifiedName;
            recurseName.erase(0, foundDot + 1);
        }
        if ( !recurseName.empty() ) {
            return NATRON_PYTHON_NAMESPACE::getAttrRecursive(recurseName, obj, isDefined);
        } else {
            *isDefined = true;

            return obj;
        }
    }
}

NATRON_NAMESPACE_EXIT

NATRON_NAMESPACE_USING
#include "moc_AppManager.cpp"
