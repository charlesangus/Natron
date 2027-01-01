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

#include "StallMonitor.h"

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <csignal>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <map>
#include <string>
#include <utility>
#include <vector>

#include <dirent.h>
#include <dlfcn.h>
#include <execinfo.h>
#include <sys/syscall.h>
#include <unistd.h>

#include <QDebug>
#include <QFile>

NATRON_NAMESPACE_ENTER

std::atomic<int> StallMonitor::s_active(0);

namespace {
const int kMaxFrames = 64;
const int kMaxSlots = 1024;
const int kMaxSamplesPerStall = 25;
const int kDefaultStackIntervalMs = 20;
const double kSampleWaitMs = 100.;
// Three snapshots bound what a long stall costs: the signal and the wait for its answer.
const int kLineSnapshots = 3;
const double kLineIntervalMs = 25.;
const int kLineFrames = 48;

enum SlotStateEnum {
    eSlotFree = 0,
    eSlotRequested = 1,
    eSlotDone = 2
};

// One thread's sample. Only the watcher hands slots out; the signal handler of the thread a slot
// names fills it. A slot whose thread never answered (its signals blocked) stays requested, and its
// thread is not asked again until it has answered, so a late answer never lands in a reused slot.
// The watcher frees a late answer, and a request whose thread has exited, before its next sample.
struct SampleSlot {
    std::atomic<long> tid;
    std::atomic<int> state;
    int depth;
    void* frames[kMaxFrames];
};

SampleSlot s_slots[kMaxSlots];
int s_sampleSignal = 0;

long
currentTid()
{
    return (long)syscall(SYS_gettid);
}

void
onSampleSignal(int)
{
    const int savedErrno = errno;
    const long tid = currentTid();

    for (int i = 0; i < kMaxSlots; ++i) {
        SampleSlot& slot = s_slots[i];
        if ((slot.tid.load(std::memory_order_acquire) == tid) && (slot.state.load(std::memory_order_acquire) == eSlotRequested)) {
            slot.depth = backtrace(slot.frames, kMaxFrames);
            slot.state.store(eSlotDone, std::memory_order_release);
            break;
        }
    }
    errno = savedErrno;
}

bool
installSampleHandler()
{
    static int installed = -1;

    if (installed >= 0) {
        return installed == 1;
    }
    // backtrace() loads libgcc on its first call, which allocates; the handler must not.
    void* frame = nullptr;
    backtrace(&frame, 1);
    const int sig = SIGRTMIN + 3;
    struct sigaction old;
    std::memset(&old, 0, sizeof(old));
    sigaction(sig, nullptr, &old);
    const bool taken = (old.sa_flags & SA_SIGINFO) ? (old.sa_sigaction != nullptr) : (old.sa_handler != SIG_DFL);
    if (taken) {
        std::fprintf(stderr, "StallMonitor: signal %d already has a handler; no stacks are sampled\n", sig);
        installed = 0;

        return false;
    }
    struct sigaction action;
    std::memset(&action, 0, sizeof(action));
    action.sa_handler = &onSampleSignal;
    sigemptyset(&action.sa_mask);
    action.sa_flags = SA_RESTART;
    if (sigaction(sig, &action, nullptr) != 0) {
        installed = 0;

        return false;
    }
    s_sampleSignal = sig;
    installed = 1;

    return true;
}

std::string
readFirstLine(const std::string& path)
{
    std::ifstream f(path);
    std::string line;
    std::getline(f, line);

    return line;
}

std::string
taskPath(long tid,
         const char* leaf)
{
    return "/proc/self/task/" + std::to_string(tid) + "/" + leaf;
}

double
ranMs(long tid)
{
    const std::string line = readFirstLine(taskPath(tid, "schedstat"));

    return line.empty() ? -1. : std::strtod(line.c_str(), nullptr) / 1e6;
}

char
stateOf(long tid)
{
    const std::string stat = readFirstLine(taskPath(tid, "stat"));
    const std::string::size_type close = stat.rfind(')');

    return ((close == std::string::npos) || (close + 2 >= stat.size())) ? '?' : stat[close + 2];
}

std::vector<long>
processTids()
{
    std::vector<long> tids;
    DIR* dir = opendir("/proc/self/task");

    if (!dir) {
        return tids;
    }
    while (struct dirent* entry = readdir(dir)) {
        char* end = nullptr;
        const long tid = std::strtol(entry->d_name, &end, 10);
        if ((tid > 0) && end && (*end == '\0')) {
            tids.push_back(tid);
        }
    }
    closedir(dir);

    return tids;
}

bool
isOutstanding(long tid)
{
    for (int i = 0; i < kMaxSlots; ++i) {
        if ((s_slots[i].tid.load(std::memory_order_acquire) == tid) && (s_slots[i].state.load(std::memory_order_acquire) == eSlotRequested)) {
            return true;
        }
    }

    return false;
}

// The handler only writes requested slots, so a done slot here (an answer after kSampleWaitMs) is no
// longer read by anyone, and a requested slot whose thread is gone can never be answered.
void
reclaimSlots()
{
    const long pid = (long)getpid();

    for (int i = 0; i < kMaxSlots; ++i) {
        SampleSlot& slot = s_slots[i];
        const int state = slot.state.load(std::memory_order_acquire);
        if (state == eSlotFree) {
            continue;
        }
        const long tid = slot.tid.load(std::memory_order_acquire);
        if ((state == eSlotRequested) && !((syscall(SYS_tgkill, pid, tid, 0) != 0) && (errno == ESRCH))) {
            continue;
        }
        slot.state.store(eSlotFree, std::memory_order_release);
        slot.tid.store(0, std::memory_order_release);
    }
}

// The stacks of the threads of tids that answered within kSampleWaitMs. Watcher thread only.
std::vector<std::pair<long, std::vector<void*>>>
sampleThreads(const std::vector<long>& tids)
{
    std::vector<std::pair<long, int>> asked;
    int next = 0;

    reclaimSlots();

    for (const long tid : tids) {
        if (isOutstanding(tid)) {
            continue;
        }
        while ((next < kMaxSlots) && (s_slots[next].state.load(std::memory_order_acquire) != eSlotFree)) {
            ++next;
        }
        if (next >= kMaxSlots) {
            break;
        }
        SampleSlot& slot = s_slots[next];
        slot.depth = 0;
        slot.tid.store(tid, std::memory_order_release);
        slot.state.store(eSlotRequested, std::memory_order_release);
        if (syscall(SYS_tgkill, (long)getpid(), tid, s_sampleSignal) != 0) {
            slot.state.store(eSlotFree, std::memory_order_release);
            slot.tid.store(0, std::memory_order_release);
            continue;
        }
        asked.push_back(std::make_pair(tid, next));
        ++next;
    }
    const double deadline = StallMonitor::nowMs() + kSampleWaitMs;
    for (;;) {
        bool pending = false;
        for (const std::pair<long, int>& a : asked) {
            if (s_slots[a.second].state.load(std::memory_order_acquire) != eSlotDone) {
                pending = true;
                break;
            }
        }
        if (!pending || (StallMonitor::nowMs() > deadline)) {
            break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    std::vector<std::pair<long, std::vector<void*>>> stacks;
    for (const std::pair<long, int>& a : asked) {
        SampleSlot& slot = s_slots[a.second];
        if (slot.state.load(std::memory_order_acquire) != eSlotDone) {
            continue;
        }
        // Frame 0 is the handler: dropping it lets the same stack match across samples.
        const int depth = std::min(std::max(slot.depth, 0), kMaxFrames);
        std::vector<void*> frames(slot.frames + std::min(depth, 1), slot.frames + depth);
        slot.state.store(eSlotFree, std::memory_order_release);
        slot.tid.store(0, std::memory_order_release);
        stacks.push_back(std::make_pair(a.first, std::move(frames)));
    }

    return stacks;
}

std::map<std::vector<void*>, int> s_stackIds;

// The number of stack, printing it under that number the first time it is seen. Watcher thread only.
int
stackId(const std::vector<void*>& frames)
{
    const std::map<std::vector<void*>, int>::const_iterator found = s_stackIds.find(frames);

    if (found != s_stackIds.end()) {
        return found->second;
    }
    const int id = (int)s_stackIds.size() + 1;
    s_stackIds[frames] = id;
    std::fprintf(stderr, "StallMonitor: stack #%d:\n", id);
    char** symbols = frames.empty() ? nullptr : backtrace_symbols(frames.data(), (int)frames.size());
    for (std::size_t i = 0; i < frames.size(); ++i) {
        std::fprintf(stderr, "StallMonitor:   #%d.%zu %s\n", id, i, symbols ? symbols[i] : "?");
    }
    std::free(symbols);

    return id;
}

void
appendJsonString(std::string& out,
                 const char* text)
{
    out += '"';
    for (const char* c = text; *c; ++c) {
        const unsigned char u = (unsigned char)*c;
        if ((u == '"') || (u == '\\')) {
            out += '\\';
            out += *c;
        } else if (u < 0x20) {
            char escaped[8];
            std::snprintf(escaped, sizeof(escaped), "\\u%04x", u);
            out += escaped;
        } else {
            out += *c;
        }
    }
    out += '"';
}

std::string
stacksJson(const std::vector<std::vector<void*>>& stacks)
{
    std::string out = "[";

    for (std::size_t i = 0; i < stacks.size(); ++i) {
        out += (i == 0) ? "[" : ", [";
        for (std::size_t j = 0; j < stacks[i].size(); ++j) {
            void* const address = stacks[i][j];
            Dl_info info;
            std::memset(&info, 0, sizeof(info));
            const bool found = (dladdr(address, &info) != 0) && info.dli_fname && info.dli_fname[0];
            const std::uintptr_t base = found ? (std::uintptr_t)info.dli_fbase : 0;
            char offset[32];
            std::snprintf(offset, sizeof(offset), "0x%llx", (unsigned long long)((std::uintptr_t)address - base));
            out += (j == 0) ? "{\"module\": " : ", {\"module\": ";
            appendJsonString(out, found ? info.dli_fname : "?");
            out += ", \"offset\": \"";
            out += offset;
            out += "\"}";
        }
        out += "]";
    }
    out += "]";

    return out;
}
} // anon namespace

double
StallMonitor::nowMs()
{
    return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

std::unique_ptr<StallMonitor>
StallMonitor::createFromEnvironment()
{
    const QString path = qEnvironmentVariable("NATRON_STALL_LOG");
    if (path.isEmpty()) {
        return std::unique_ptr<StallMonitor>();
    }
    int thresholdMs = kDefaultThresholdMs;
    bool ok = false;
    const int envThreshold = qEnvironmentVariableIntValue("NATRON_STALL_THRESHOLD_MS", &ok);
    if (ok && envThreshold > 0) {
        thresholdMs = envThreshold;
    }
    const QString stacksName = qEnvironmentVariable("NATRON_STALL_STACKS");
    StacksEnum stacks = eStacksNone;
    if (stacksName == QString::fromUtf8("main")) {
        stacks = eStacksMain;
    } else if (stacksName == QString::fromUtf8("all")) {
        stacks = eStacksAll;
    } else if (stacksName == QString::fromUtf8("line")) {
        stacks = eStacksLine;
    } else if (!stacksName.isEmpty()) {
        qWarning() << "StallMonitor: NATRON_STALL_STACKS is main, all or line, not" << stacksName;
    }
    int stackIntervalMs = kDefaultStackIntervalMs;
    const int envInterval = qEnvironmentVariableIntValue("NATRON_STALL_STACKS_INTERVAL_MS", &ok);
    if (ok && envInterval > 0) {
        stackIntervalMs = envInterval;
    }

    return create(path, thresholdMs, stacks, stackIntervalMs);
}

std::unique_ptr<StallMonitor>
StallMonitor::create(const QString& logPath,
                     int thresholdMs)
{
    return create(logPath, thresholdMs, eStacksNone, kDefaultStackIntervalMs);
}

std::unique_ptr<StallMonitor>
StallMonitor::create(const QString& logPath,
                     int thresholdMs,
                     StacksEnum stacks,
                     int stackIntervalMs)
{
    std::FILE* log = (logPath == QString::fromUtf8("stderr")) ? stderr : std::fopen(QFile::encodeName(logPath).constData(), "a");
    if (!log) {
        qWarning() << "StallMonitor: cannot open" << logPath << "for appending";

        return std::unique_ptr<StallMonitor>();
    }
    if ((stacks != eStacksNone) && !installSampleHandler()) {
        stacks = eStacksNone;
    }

    return std::unique_ptr<StallMonitor>(new StallMonitor(log, thresholdMs, stacks, stackIntervalMs));
}

StallMonitor::StallMonitor(std::FILE* log,
                           int thresholdMs,
                           StacksEnum stacks,
                           int stackIntervalMs)
    : _log(log)
    , _thresholdMs(thresholdMs)
    , _stacks(stacks)
    , _stackIntervalMs(stackIntervalMs)
    , _mainTid(currentTid())
    , _stallSamples(0)
    , _nextSampleMs(0.)
    , _stallRanMs(0.)
    , _lineStacks()
    , _heartbeatTimer()
    , _lastBeatMs(nowMs())
    , _stopMutex()
    , _stopCond()
    , _stop(false)
    , _watcher()
{
    _heartbeatTimer.setTimerType(Qt::PreciseTimer);
    _heartbeatTimer.setInterval(kHeartbeatIntervalMs);
    QObject::connect(&_heartbeatTimer, &QTimer::timeout, [this]() {
        _lastBeatMs.store(nowMs());
    });
    _heartbeatTimer.start();
    ++s_active;
    _watcher = std::thread(&StallMonitor::watch, this);
}

StallMonitor::~StallMonitor()
{
    _heartbeatTimer.stop();
    {
        std::lock_guard<std::mutex> lock(_stopMutex);
        _stop = true;
    }
    _stopCond.notify_all();
    _watcher.join();
    --s_active;
    if (_log != stderr) {
        std::fclose(_log);
    }
}

int
StallMonitor::activeCount()
{
    return s_active.load();
}

void
StallMonitor::watch()
{
    bool inStall = false;
    double stallStartMs = 0.;
    std::unique_lock<std::mutex> lock(_stopMutex);

    while (!_stop) {
        // Polling at half the heartbeat interval bounds detection latency without burning a core.
        _stopCond.wait_for(lock, std::chrono::milliseconds(kHeartbeatIntervalMs / 2));
        if (_stop) {
            break;
        }
        const double beat = _lastBeatMs.load();
        if (!inStall) {
            if (nowMs() - beat > _thresholdMs) {
                inStall = true;
                stallStartMs = beat;
                if (_stacks == eStacksLine) {
                    _lineStacks.clear();
                    _stallSamples = 0;
                    _nextSampleMs = nowMs();
                } else if (_stacks != eStacksNone) {
                    openStallStacks(stallStartMs);
                }
            }
        } else if (beat > stallStartMs) {
            writeStall(stallStartMs, beat - stallStartMs);
            if ((_stacks == eStacksMain) || (_stacks == eStacksAll)) {
                closeStallStacks(beat - stallStartMs);
            }
            inStall = false;
        }
        if (inStall && (_stacks == eStacksLine)) {
            if ((_stallSamples < kLineSnapshots) && (nowMs() >= _nextSampleMs)) {
                snapshotMainStack();
            }
        } else if (inStall && (_stacks != eStacksNone) && (_stallSamples < kMaxSamplesPerStall) && (nowMs() >= _nextSampleMs)) {
            sampleStall(stallStartMs, (_stacks == eStacksAll) && (_stallSamples == 0));
        }
    }
    // A stall still open at shutdown is the main thread tearing down, not a hang worth reporting.
}

void
StallMonitor::writeStall(double startMs,
                         double durationMs)
{
    if (_stacks == eStacksLine) {
        std::fprintf(_log, "{\"start_ms\": %.3f, \"duration_ms\": %.3f, \"stacks\": %s}\n", startMs, durationMs, stacksJson(_lineStacks).c_str());
        _lineStacks.clear();
    } else {
        std::fprintf(_log, "{\"start_ms\": %.3f, \"duration_ms\": %.3f}\n", startMs, durationMs);
    }
    std::fflush(_log);
}

void
StallMonitor::snapshotMainStack()
{
    const std::vector<std::pair<long, std::vector<void*>>> stacks = sampleThreads(std::vector<long>(1, _mainTid));

    ++_stallSamples;
    _nextSampleMs += kLineIntervalMs;
    for (const std::pair<long, std::vector<void*>>& stack : stacks) {
        if (!stack.second.empty()) {
            const std::size_t depth = std::min(stack.second.size(), (std::size_t)kLineFrames);
            _lineStacks.push_back(std::vector<void*>(stack.second.begin(), stack.second.begin() + depth));
        }
    }
}

void
StallMonitor::openStallStacks(double startMs)
{
    _stallSamples = 0;
    _nextSampleMs = nowMs();
    _stallRanMs = ranMs(_mainTid);
    const double epochMs = std::chrono::duration<double, std::milli>(std::chrono::system_clock::now().time_since_epoch()).count() - (nowMs() - startMs);
    std::fprintf(stderr, "StallMonitor: stall from %.3f ms (epoch %.3f ms), main thread %ld\n", startMs, epochMs, _mainTid);
    std::fflush(stderr);
}

void
StallMonitor::sampleStall(double startMs,
                          bool allThreads)
{
    const double atMs = nowMs();
    std::vector<long> tids;
    const long self = currentTid();

    tids.push_back(_mainTid);
    if (allThreads) {
        for (const long tid : processTids()) {
            if ((tid != _mainTid) && (tid != self)) {
                tids.push_back(tid);
            }
        }
    }
    const char mainState = stateOf(_mainTid);
    const double mainRan = ranMs(_mainTid);
    const std::vector<std::pair<long, std::vector<void*>>> stacks = sampleThreads(tids);
    ++_stallSamples;
    _nextSampleMs = atMs + _stackIntervalMs;
    bool mainAnswered = false;
    for (const std::pair<long, std::vector<void*>>& stack : stacks) {
        const int id = stackId(stack.second);
        if (stack.first == _mainTid) {
            mainAnswered = true;
            std::fprintf(stderr, "StallMonitor: +%.1f ms main state %c wchan %s ran %.1f ms since the stall was seen: stack #%d\n",
                         atMs - startMs, mainState, readFirstLine(taskPath(_mainTid, "wchan")).c_str(), mainRan - _stallRanMs, id);
        } else {
            std::fprintf(stderr, "StallMonitor: +%.1f ms thread %ld (%s) state %c: stack #%d\n",
                         atMs - startMs, stack.first, readFirstLine(taskPath(stack.first, "comm")).c_str(), stateOf(stack.first), id);
        }
    }
    if (!mainAnswered) {
        std::fprintf(stderr, "StallMonitor: +%.1f ms main state %c: no stack within %.0f ms\n", atMs - startMs, mainState, kSampleWaitMs);
    }
    if (allThreads) {
        std::fprintf(stderr, "StallMonitor: +%.1f ms %zu of %zu threads answered\n", atMs - startMs, stacks.size(), tids.size());
    }
    std::fflush(stderr);
}

void
StallMonitor::closeStallStacks(double durationMs)
{
    std::fprintf(stderr, "StallMonitor: stall over after %.1f ms, main thread ran %.1f ms after it was seen, %d sample(s)\n",
                 durationMs, ranMs(_mainTid) - _stallRanMs, _stallSamples);
    std::fflush(stderr);
}

NATRON_NAMESPACE_EXIT
