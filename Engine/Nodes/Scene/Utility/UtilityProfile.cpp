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

#include "UtilityProfile.h"

#ifdef NATRON_HAVE_GPU
#include "Engine/Gpu/GpuBufferPool.h"
#include "Engine/Gpu/GpuDevice.h"
#endif
#include "Engine/Nodes/Scene/Utility/UtilityRenderBuffer.h"

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <numeric>

#include <dirent.h>
#include <sys/resource.h>
#include <sys/syscall.h>
#include <unistd.h>

NATRON_NAMESPACE_ENTER

namespace utilityProfile {
namespace {
    const char* profilePath();

    thread_local FrameState* tFrame = nullptr;
    thread_local FrameState tLoose;
    thread_local bool tHydraCall = false;

    struct LooseTotals {
        std::mutex mutex;
        std::array<double, kStageCount> ms {};
        std::array<std::uint64_t, kStageCount> calls {};
    };

    LooseTotals&
    looseTotals()
    {
        static LooseTotals* totals = new LooseTotals;

        return *totals;
    }

    std::uint64_t
    nextSequence()
    {
        static std::atomic<std::uint64_t> sequence { 0 };

        return sequence.fetch_add(1);
    }

    void
    appendLine(const std::string& line)
    {
        static std::mutex fileMutex;
        const std::lock_guard<std::mutex> l(fileMutex);

        if (std::FILE* f = std::fopen(profilePath(), "a")) {
            std::fputs(line.c_str(), f);
            std::fclose(f);
        }
    }

    const char*
    profilePath()
    {
        static const std::string path = []() {
            const char* env = std::getenv("NATRON_UTILITY_PROFILE");

            return std::string(env ? env : "");
        }();

        return path.c_str();
    }

    double
    millisecondsBetween(FrameState::Clock::time_point from,
                        FrameState::Clock::time_point to)
    {
        return std::chrono::duration<double, std::milli>(to - from).count();
    }

    std::string
    number(double value)
    {
        char text[64];

        std::snprintf(text, sizeof(text), "%.4f", value);

        return text;
    }

    double
    monotonicMilliseconds()
    {
        return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now().time_since_epoch()).count();
    }

    std::array<std::atomic<std::uint64_t>, kCounterCount>&
    counters()
    {
        static std::array<std::atomic<std::uint64_t>, kCounterCount>* totals = new std::array<std::atomic<std::uint64_t>, kCounterCount>();

        return *totals;
    }

    std::string
    jsonString(const std::string& text)
    {
        std::string out = "\"";

        for (const char c : text) {
            if (c == '"' || c == '\\') {
                out += '\\';
                out += c;
            } else if (static_cast<unsigned char>(c) < 0x20) {
                char escaped[8];

                std::snprintf(escaped, sizeof(escaped), "\\u%04x", static_cast<unsigned int>(static_cast<unsigned char>(c)));
                out += escaped;
            } else {
                out += c;
            }
        }

        return out + "\"";
    }

    double
    cpuMilliseconds(const struct rusage& usage)
    {
        return (usage.ru_utime.tv_sec + usage.ru_stime.tv_sec) * 1e3 + (usage.ru_utime.tv_usec + usage.ru_stime.tv_usec) * 1e-3;
    }

    double
    threadCpuMilliseconds()
    {
        struct rusage usage;

        return (::getrusage(RUSAGE_THREAD, &usage) == 0) ? cpuMilliseconds(usage) : 0.;
    }

    long
    threadId()
    {
        thread_local const long tid = static_cast<long>(::syscall(SYS_gettid));

        return tid;
    }

    // The machine's stolen and its own CPU time in ms since boot, from the first line of /proc/stat: steal tells a
    // virtual machine's host took the cores, which shows as every stage slowing at once.
    bool
    machineCpuMilliseconds(double* steal,
                           double* busy)
    {
        std::FILE* f = std::fopen("/proc/stat", "r");
        if (!f) {
            return false;
        }
        unsigned long long user = 0, nice = 0, system = 0, idle = 0, iowait = 0, irq = 0, softirq = 0, stolen = 0;
        const int read = std::fscanf(f, "cpu %llu %llu %llu %llu %llu %llu %llu %llu", &user, &nice, &system, &idle, &iowait, &irq, &softirq, &stolen);
        std::fclose(f);
        if (read != 8) {
            return false;
        }
        const double msPerTick = 1e3 / static_cast<double>(::sysconf(_SC_CLK_TCK));
        *steal = static_cast<double>(stolen) * msPerTick;
        *busy = static_cast<double>(user + nice + system + irq + softirq) * msPerTick;

        return true;
    }

    double
    residentMegabytes()
    {
        std::FILE* f = std::fopen("/proc/self/statm", "r");
        if (!f) {
            return 0.;
        }
        unsigned long long size = 0, resident = 0;
        const int read = std::fscanf(f, "%llu %llu", &size, &resident);
        std::fclose(f);

        return (read == 2) ? static_cast<double>(resident) * static_cast<double>(::sysconf(_SC_PAGESIZE)) / (1024. * 1024.) : 0.;
    }

    // A sample costs a few hundred small /proc reads, so only one record in this many carries one.
    constexpr unsigned kThreadSampleEvery = 16;

    // Running totals of each of the process's threads, under its name, so a reader can tell which ones spin.
    std::string
    threadsField()
    {
        static std::atomic<unsigned> records { 0 };

        if (records.fetch_add(1, std::memory_order_relaxed) % kThreadSampleEvery != 0) {
            return std::string();
        }

        DIR* tasks = ::opendir("/proc/self/task");

        if (!tasks) {
            return std::string();
        }

        const double msPerTick = 1e3 / static_cast<double>(::sysconf(_SC_CLK_TCK));
        std::string out = ",\"threads\":[";
        bool first = true;

        while (const struct dirent* entry = ::readdir(tasks)) {
            if (entry->d_name[0] < '0' || entry->d_name[0] > '9') {
                continue;
            }

            const std::string dir = std::string("/proc/self/task/") + entry->d_name;
            char buffer[1024];
            std::FILE* f = std::fopen((dir + "/stat").c_str(), "r");

            if (!f) {
                continue;
            }

            const std::size_t length = std::fread(buffer, 1, sizeof(buffer) - 1, f);

            std::fclose(f);
            buffer[length] = 0;

            // The name sits in parentheses and may itself hold spaces and parentheses.
            const char* open = std::strchr(buffer, '(');
            const char* close = std::strrchr(buffer, ')');

            if (!open || !close || close < open) {
                continue;
            }

            unsigned long long utime = 0, stime = 0;

            if (std::sscanf(close + 1, " %*c %*d %*d %*d %*d %*d %*u %*u %*u %*u %*u %llu %llu", &utime, &stime) != 2) {
                continue;
            }

            unsigned long long voluntary = 0, involuntary = 0;

            if ((f = std::fopen((dir + "/status").c_str(), "r"))) {
                char line[256];

                while (std::fgets(line, sizeof(line), f)) {
                    std::sscanf(line, "voluntary_ctxt_switches: %llu", &voluntary);
                    std::sscanf(line, "nonvoluntary_ctxt_switches: %llu", &involuntary);
                }
                std::fclose(f);
            }
            out += first ? "" : ",";
            first = false;
            out += "{\"tid\":" + std::string(entry->d_name);
            out += ",\"comm\":" + jsonString(std::string(open + 1, close));
            out += ",\"cpu_ms\":" + number(static_cast<double>(utime + stime) * msPerTick);
            out += ",\"voluntary_switches\":" + std::to_string(voluntary);
            out += ",\"involuntary_switches\":" + std::to_string(involuntary) + "}";
        }
        ::closedir(tasks);

        return out + "]";
    }

    // Running totals of the process and machine, for a reader to difference between records as with the counters:
    // CPU time against wall time tells contention from work, involuntary switches tell preemption.
    std::string
    processField()
    {
        std::string out = ",\"process\":{";
        struct rusage usage;

        if (::getrusage(RUSAGE_SELF, &usage) == 0) {
            out += "\"cpu_ms\":" + number(cpuMilliseconds(usage));
            out += ",\"voluntary_switches\":" + std::to_string(usage.ru_nvcsw);
            out += ",\"involuntary_switches\":" + std::to_string(usage.ru_nivcsw) + ",";
        }
        double steal = 0., busy = 0.;
        if (machineCpuMilliseconds(&steal, &busy)) {
            out += "\"machine_steal_ms\":" + number(steal) + ",\"machine_busy_ms\":" + number(busy) + ",";
        }
        out += "\"rss_mb\":" + number(residentMegabytes());
#ifdef NATRON_HAVE_GPU
        out += ",\"gpu_retiring_fences\":" + std::to_string(gpu::GpuDevice::retiringFencesInProcess());
        out += ",\"gpu_quarantined_buffers\":" + std::to_string(gpu::GpuBufferPool::quarantinedBuffersInProcess());
#endif
        out += threadsField();

        return out + "}";
    }

    std::string
    countersField()
    {
        std::string out = ",\"counters\":{";

        for (std::size_t i = 0; i < kCounterCount; ++i) {
            out += i ? "," : "";
            out += jsonString(counterName(static_cast<Counter>(i))) + ":" + std::to_string(counters()[i].load(std::memory_order_relaxed));
        }

        return out + "}";
    }
} // anon namespace

const char*
counterName(Counter counter)
{
    switch (counter) {
    case Counter::SettingsSummaryRead:
        return "settings_summary_read";
    case Counter::SettingsSummaryReuse:
        return "settings_summary_reuse";
    case Counter::SettingsSummaryJoin:
        return "settings_summary_join";
    case Counter::SettingsSummaryEvaluation:
        return "settings_summary_evaluation";
    case Counter::RenderSetupRead:
        return "render_setup_read";
    case Counter::RenderSetupReuse:
        return "render_setup_reuse";
    case Counter::RenderSetupCameraRead:
        return "render_setup_camera_read";
    case Counter::ShadeTablesUploaded:
        return "shade_tables_uploaded";
    case Counter::ShadeTableSetsKept:
        return "shade_table_sets_kept";
    case Counter::RenderCall:
        return "render_call";
    case Counter::SceneEvaluation:
        return "scene_evaluation";
    case Counter::SpecAovsRead:
        return "spec_aovs_read";
    case Counter::MeshSync:
        return "mesh_syncs";
    case Counter::MeshSyncUnchanged:
        return "mesh_syncs_unchanged";
    case Counter::MaterialSync:
        return "material_syncs";
    case Counter::MaterialSyncUnchanged:
        return "material_syncs_unchanged";
    case Counter::Count:
        break;
    }

    return "unknown";
}

void
count(Counter counter,
      std::uint64_t n)
{
    if (enabled()) {
        counters()[static_cast<std::size_t>(counter)].fetch_add(n, std::memory_order_relaxed);
    }
}

const char*
stageName(Stage stage)
{
    switch (stage) {
    case Stage::ShutterSnapshot:
        return "shutter_snapshot";
    case Stage::TracerUpdate:
        return "tracer_update";
    case Stage::ShadeTables:
        return "shade_tables";
    case Stage::Uploads:
        return "uploads";
    case Stage::FilmBegin:
        return "film_begin";
    case Stage::Raster:
        return "raster";
    case Stage::RasterHits:
        return "raster_hits";
    case Stage::RasterSubmitWait:
        return "raster_submit_wait";
    case Stage::RayGenIntersect:
        return "raygen_intersect";
    case Stage::Resolve:
        return "resolve";
    case Stage::Shade:
        return "shade";
    case Stage::Bounces:
        return "bounces";
    case Stage::FilmAccumulate:
        return "film_accumulate";
    case Stage::Readback:
        return "readback";
    case Stage::GpuSubmitWait:
        return "gpu_submit_wait";
    case Stage::WriteTile:
        return "write_tile";
    case Stage::PublishPass:
        return "publish_pass";
    case Stage::CameraSteps:
        return "camera_steps";
    case Stage::PassRender:
        return "pass_render";
    case Stage::PassDrawn:
        return "pass_drawn";
    case Stage::RecorderBegin:
        return "recorder_begin";
    case Stage::RecorderEnd:
        return "recorder_end";
    case Stage::Clear:
        return "clear";
    case Stage::RenderCall:
        return "render_call";
    case Stage::MapAov:
        return "map_aov";
    case Stage::ColorDownload:
        return "color_download";
    case Stage::PickReadback:
        return "pick_readback";
    case Stage::CpuFrame:
        return "cpu_frame";
    case Stage::CpuWindow:
        return "cpu_window";
    case Stage::DecodeIds:
        return "decode_ids";
    case Stage::SceneStageSync:
        return "scene_stage_sync";
    case Stage::ConvergedWait:
        return "converged_wait";
    case Stage::ConvergedStats:
        return "converged_stats";
    case Stage::MeshSync:
        return "mesh_sync";
    case Stage::MaterialSync:
        return "material_sync";
    case Stage::MaterialResource:
        return "material_resource";
    case Stage::LightSync:
        return "light_sync";
    case Stage::InstancerSync:
        return "instancer_sync";
    case Stage::PassExecute:
        return "pass_execute";
    case Stage::SceneSnapshot:
        return "scene_snapshot";
    case Stage::TextureDecode:
        return "texture_decode";
    case Stage::TextureConvert:
        return "texture_convert";
    case Stage::TextureMips:
        return "texture_mips";
    case Stage::TexelPack:
        return "texel_pack";
    case Stage::TextureUpload:
        return "texture_upload";
    case Stage::VolumeGrids:
        return "volume_grids";
    case Stage::Count:
        break;
    }

    return "unknown";
}

bool
gpuTimeNested(Stage stage)
{
    return stage == Stage::Raster || stage == Stage::RasterHits || stage == Stage::Shade || stage == Stage::FilmAccumulate;
}

namespace {
    std::mutex&
    phaseMarksMutex()
    {
        static std::mutex m;

        return m;
    }

    std::vector<PhaseMark>&
    phaseMarks()
    {
        static std::vector<PhaseMark> marks;

        return marks;
    }
} // namespace

bool
probeEnabled()
{
    static const bool on = [] {
        const char* env = std::getenv("NATRON_TEST_PROBE");

        return env && *env && std::string(env) != "0";
    }();

    return on;
}

void
markPhase(const char* name)
{
    if (!probeEnabled()) {
        return;
    }

    const std::chrono::steady_clock::time_point now = std::chrono::steady_clock::now();
    const std::lock_guard<std::mutex> l(phaseMarksMutex());
    std::vector<PhaseMark>& marks = phaseMarks();

    if (marks.size() < kMaxPhaseMarks) {
        marks.push_back(PhaseMark { name, now });
    }
}

std::vector<PhaseMark>
takePhaseMarks()
{
    std::vector<PhaseMark> taken;
    const std::lock_guard<std::mutex> l(phaseMarksMutex());

    taken.swap(phaseMarks());

    return taken;
}

bool
enabledFromEnvironment()
{
    return profilePath()[0] != '\0';
}

FrameState*
currentFrame()
{
    return tFrame;
}

void
addGpuTime(Stage stage,
           double ms)
{
    if (FrameState* frame = currentFrame()) {
        frame->gpuMs[static_cast<std::size_t>(stage)] += ms;
    }
}

void
addRasterGpuTime(double ms)
{
    if (FrameState* frame = currentFrame()) {
        frame->rasterGpuMs.push_back(ms);
    }
}

void
noteSubmit()
{
    if (FrameState* frame = currentFrame()) {
        ++frame->submits;
    }
}

FrameState*
looseFrame()
{
    return &tLoose;
}

void
flushLoose(FrameState* loose)
{
    LooseTotals& totals = looseTotals();
    const std::lock_guard<std::mutex> l(totals.mutex);

    for (std::size_t i = 0; i < kStageCount; ++i) {
        totals.ms[i] += loose->ms[i];
        totals.calls[i] += loose->calls[i];
    }
    loose->ms.fill(0.);
    loose->inPassMs.fill(0.);
    loose->calls.fill(0);
}

void
Scope::close()
{
    const double elapsed = millisecondsBetween(_start, FrameState::Clock::now());
    const double own = std::max(0., elapsed - _childMs);
    const std::size_t index = static_cast<std::size_t>(_stage);

    _frame->ms[index] += own;
    if (_frame->inPass) {
        _frame->inPassMs[index] += own;
    }
    ++_frame->calls[index];
    if (_stage == Stage::RenderCall) {
        count(Counter::RenderCall);
    }
    _frame->open = _parent;
    if (_parent) {
        _parent->_childMs += elapsed;
    } else if (_loose) {
        flushLoose(_frame);
    }
}

Pass::Pass()
    : _frame(enabled() ? currentFrame() : nullptr)
{
    if (_frame && _frame->inPass) {
        _frame = nullptr;
    }
    if (_frame) {
        _frame->inPass = true;
        _frame->passStart = FrameState::Clock::now();
    }
}

Pass::~Pass()
{
    if (_frame) {
        _frame->passMs.push_back(millisecondsBetween(_frame->passStart, FrameState::Clock::now()));
        _frame->inPass = false;
    }
}
} // namespace utilityProfile

UtilityProfileFrame::UtilityProfileFrame(const std::string& mode,
                                         const std::string& device,
                                         int width,
                                         int height,
                                         int passes)
    : _width(width)
    , _height(height)
    , _passes(passes)
{
    if (!utilityProfile::enabled() || utilityProfile::tFrame) {
        return;
    }
    _owner = true;
    _mode = mode;
    _device = device;
    _state.start = utilityProfile::FrameState::Clock::now();
    utilityProfile::tFrame = &_state;
}

UtilityProfileFrame::~UtilityProfileFrame()
{
    if (!_owner) {
        return;
    }
    utilityProfile::tFrame = nullptr;
    try {
        write();
    } catch (...) {
    }
}

void
UtilityProfileFrame::write()
{
    using namespace utilityProfile;

    const double total = std::chrono::duration<double, std::milli>(FrameState::Clock::now() - _state.start).count();
    const std::vector<double>& passes = _state.passMs;
    const double passSum = std::accumulate(passes.begin(), passes.end(), 0.);
    const double staged = std::accumulate(_state.ms.begin(), _state.ms.end(), 0.);
    double gpu = 0.;

    for (std::size_t i = 0; i < kStageCount; ++i) {
        gpu += gpuTimeNested(static_cast<Stage>(i)) ? 0. : _state.gpuMs[i];
    }
    const double rasterGpu = std::accumulate(_state.rasterGpuMs.begin(), _state.rasterGpuMs.end(), 0.) + _state.gpuMs[static_cast<std::size_t>(Stage::Raster)];
    const double drawn = passes.empty() ? 1. : static_cast<double>(passes.size());
    const std::uint64_t submits = _state.submits;
    std::string line = "{\"record\":\"utility_profile\"";

    line += ",\"sequence\":" + std::to_string(nextSequence());
    line += ",\"pid\":" + std::to_string(static_cast<long>(::getpid()));
    line += ",\"mode\":" + jsonString(_mode);
    line += ",\"device\":" + jsonString(_device);
    line += ",\"width\":" + std::to_string(_width);
    line += ",\"height\":" + std::to_string(_height);
    line += ",\"passes_wanted\":" + std::to_string(_passes);
    line += ",\"passes\":" + std::to_string(passes.size());
    line += std::string(",\"finished\":") + (_finished ? "true" : "false");
    line += ",\"timing\":\"cpu_wall\"";
    line += ",\"tid\":" + std::to_string(threadId());
    line += countersField();
    line += processField();
    line += ",\"total_ms\":" + number(total);
    line += ",\"outside_passes_ms\":" + number(total - passSum);
    line += ",\"unstaged_ms\":" + number(total - staged);
    line += ",\"submits\":" + std::to_string(submits);
    line += ",\"submits_per_pass\":" + number(passes.empty() ? 0. : static_cast<double>(submits) / drawn);
    line += ",\"gpu_ms\":" + number(gpu);
    line += ",\"raster_gpu_ms\":" + number(rasterGpu);
    line += ",\"raster_gpu_ms_per_pass\":" + number(passes.empty() ? 0. : rasterGpu / drawn);
    line += ",\"raster_gpu_submissions_ms\":[";
    for (std::size_t i = 0; i < _state.rasterGpuMs.size(); ++i) {
        line += (i ? "," : "") + number(_state.rasterGpuMs[i]);
    }
    line += "]";
    line += ",\"pass_ms\":{\"sum\":" + number(passSum) + ",\"mean\":" + number(passes.empty() ? 0. : passSum / drawn);
    line += ",\"min\":" + number(passes.empty() ? 0. : *std::min_element(passes.begin(), passes.end()));
    line += ",\"max\":" + number(passes.empty() ? 0. : *std::max_element(passes.begin(), passes.end())) + "}";
    line += ",\"pass_times_ms\":[";
    for (std::size_t i = 0; i < passes.size(); ++i) {
        line += (i ? "," : "") + number(passes[i]);
    }
    line += "],\"stages\":{";

    bool first = true;

    for (std::size_t i = 0; i < kStageCount; ++i) {
        if (_state.calls[i] == 0) {
            continue;
        }
        line += first ? "" : ",";
        first = false;
        line += jsonString(stageName(static_cast<Stage>(i)));
        line += ":{\"ms\":" + number(_state.ms[i]);
        line += ",\"calls\":" + std::to_string(_state.calls[i]);
        line += ",\"in_passes_ms\":" + number(_state.inPassMs[i]);
        line += ",\"per_pass_ms\":" + number(_state.inPassMs[i] / drawn);
        line += ",\"gpu_ms\":" + number(_state.gpuMs[i]) + "}";
    }
    line += "}}\n";
    appendLine(line);
}

UtilityProfileHydraCall::UtilityProfileHydraCall(const std::string& kind,
                                                 const std::string& renderer,
                                                 int width,
                                                 int height)
    : _width(width)
    , _height(height)
{
    using namespace utilityProfile;

    if (!enabled() || tHydraCall) {
        return;
    }
    _owner = true;
    tHydraCall = true;
    _kind = kind;
    _renderer = renderer;

    // What was timed before the call is not the call's.
    LooseTotals& totals = looseTotals();
    const std::lock_guard<std::mutex> l(totals.mutex);

    totals.ms.fill(0.);
    totals.calls.fill(0);
    _start = std::chrono::steady_clock::now();
}

UtilityProfileHydraCall::~UtilityProfileHydraCall()
{
    if (!_owner) {
        return;
    }
    utilityProfile::tHydraCall = false;
    try {
        write();
    } catch (...) {
    }
}

void
UtilityProfileHydraCall::write()
{
    using namespace utilityProfile;

    const double total = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - _start).count();
    std::array<double, kStageCount> ms {};
    std::array<std::uint64_t, kStageCount> calls {};
    {
        LooseTotals& totals = looseTotals();
        const std::lock_guard<std::mutex> l(totals.mutex);

        std::swap(ms, totals.ms);
        std::swap(calls, totals.calls);
    }

    std::string line = "{\"record\":\"hydra_profile\"";

    line += ",\"sequence\":" + std::to_string(nextSequence());
    line += ",\"pid\":" + std::to_string(static_cast<long>(::getpid()));
    line += ",\"kind\":" + jsonString(_kind);
    line += ",\"renderer\":" + jsonString(_renderer);
    line += ",\"width\":" + std::to_string(_width);
    line += ",\"height\":" + std::to_string(_height);
    line += ",\"timing\":\"cpu_wall\"";
    line += ",\"start_mono_ms\":" + number(std::chrono::duration<double, std::milli>(_start.time_since_epoch()).count());
    line += ",\"mono_ms\":" + number(monotonicMilliseconds());
    line += ",\"total_ms\":" + number(total);
    line += ",\"tid\":" + std::to_string(threadId());
    line += countersField();
    line += processField();
    line += ",\"stages\":{";

    bool first = true;

    for (std::size_t i = 0; i < kStageCount; ++i) {
        if (calls[i] == 0) {
            continue;
        }
        line += first ? "" : ",";
        first = false;
        line += jsonString(stageName(static_cast<Stage>(i)));
        line += ":{\"ms\":" + number(ms[i]) + ",\"calls\":" + std::to_string(calls[i]) + "}";
    }
    line += "}}\n";
    appendLine(line);
}

namespace utilityProfile {
void
writeViewerFrame(const std::string& viewer,
                 double time,
                 bool deviceColor,
                 bool fallback,
                 const std::string& rung,
                 bool refining)
{
    if (!enabled()) {
        return;
    }

    std::string line = "{\"record\":\"viewer_frame\"";

    line += ",\"sequence\":" + std::to_string(nextSequence());
    line += ",\"pid\":" + std::to_string(static_cast<long>(::getpid()));
    line += ",\"mono_ms\":" + number(monotonicMilliseconds());
    line += ",\"viewer\":" + jsonString(viewer);
    line += ",\"time\":" + number(time);
    line += std::string(",\"device_color\":") + (deviceColor ? "true" : "false");
    line += std::string(",\"fallback\":") + (fallback ? "true" : "false");
    line += ",\"rung\":" + jsonString(rung);
    line += std::string(",\"refining\":") + (refining ? "true" : "false");
    line += ",\"device_downloads\":" + std::to_string(UtilityRenderBuffer::deviceDownloadCount());
    line += ",\"pick_readbacks\":" + std::to_string(UtilityRenderBuffer::pickReadbackCount());
    line += ",\"tid\":" + std::to_string(threadId());
    line += countersField();
    line += processField();
    line += "}\n";
    appendLine(line);
}

void
writeStamp(const char* name)
{
    if (!enabled()) {
        return;
    }

    std::string line = "{\"record\":\"stamp\"";

    line += ",\"sequence\":" + std::to_string(nextSequence());
    line += ",\"pid\":" + std::to_string(static_cast<long>(::getpid()));
    line += ",\"name\":" + jsonString(name);
    line += ",\"tid\":" + std::to_string(threadId());
    line += ",\"mono_ms\":" + number(monotonicMilliseconds());
    line += "}\n";
    appendLine(line);
}

void
writeSpanSince(const char* name,
               std::chrono::steady_clock::time_point start)
{
    if (!enabled()) {
        return;
    }

    std::string line = "{\"record\":\"span\"";

    line += ",\"sequence\":" + std::to_string(nextSequence());
    line += ",\"pid\":" + std::to_string(static_cast<long>(::getpid()));
    line += ",\"name\":" + jsonString(name);
    line += ",\"tid\":" + std::to_string(threadId());
    line += ",\"start_mono_ms\":" + number(std::chrono::duration<double, std::milli>(start.time_since_epoch()).count());
    line += ",\"mono_ms\":" + number(monotonicMilliseconds());
    line += "}\n";
    appendLine(line);
}

Span::Span(const char* name)
    : _name(name)
    , _on(enabled())
{
    if (_on) {
        _start = std::chrono::steady_clock::now();
        _startCpuMs = threadCpuMilliseconds();
    }
}

Span::~Span()
{
    if (!_on) {
        return;
    }
    try {
        std::string line = "{\"record\":\"span\"";

        line += ",\"sequence\":" + std::to_string(nextSequence());
        line += ",\"pid\":" + std::to_string(static_cast<long>(::getpid()));
        line += ",\"name\":" + jsonString(_name);
        if (!_node.empty()) {
            line += ",\"node\":" + jsonString(_node);
        }
        line += ",\"tid\":" + std::to_string(threadId());
        line += ",\"thread_cpu_ms\":" + number(threadCpuMilliseconds() - _startCpuMs);
        line += ",\"start_mono_ms\":" + number(std::chrono::duration<double, std::milli>(_start.time_since_epoch()).count());
        line += ",\"mono_ms\":" + number(monotonicMilliseconds());
        line += "}\n";
        appendLine(line);
    } catch (...) {
    }
}
} // namespace utilityProfile

NATRON_NAMESPACE_EXIT
