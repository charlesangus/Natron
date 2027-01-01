/* ***** BEGIN LICENSE BLOCK *****
 * This file is part of Natron <https://natrongithub.github.io/>,
 * (C) 2018-2023 The Natron developers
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

#include "Engine/Nodes/Filter/LensTableCache.h"

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <exception>
#include <filesystem>
#include <list>
#include <map>
#include <mutex>
#include <system_error>

#include "Engine/Nodes/Filter/LensStageLog.h"
#include "Engine/Optics/ZemaxParser.h"

#ifdef NATRON_HAVE_GPU
#include "Engine/AppManager.h"
#include "Engine/Gpu/GpuLensTable.h"
#include "Engine/GpuContext.h"
#endif

namespace Natron {
namespace LensTrace {

    namespace {

        // How often a request waiting on another's trace checks its own cancellation.
        const std::chrono::milliseconds kWaitPoll(10);

#ifdef NATRON_HAVE_GPU
        // How long a GPU context going away waits for the kernel builds still running on its runtime.
        const std::chrono::seconds kKernelTeardownWait(2);
#endif

        // The application's device when it has one, holding its runtime through the trace; empty, so
        // the build traces on its own threads, otherwise. So does a build that comes before the device's
        // kernels are ready, which a first bake would wait seconds for.
        LensGridTracer deviceTracer()
        {
#ifdef NATRON_HAVE_GPU
            return [](const LensGridJob& job, std::vector<LensGridPoint>* points, const std::function<bool()>& cancelled) {
                Natron::GpuContext* gpu = appPTR ? appPTR->getGpuContext() : nullptr;
                const std::shared_ptr<void> held = gpu ? gpu->holdRuntime() : std::shared_ptr<void>();
                gpu::GpuRuntime* runtime = held ? gpu->runtime() : nullptr;
                if (!runtime) {
                    return false;
                }
                static std::once_flag registered;
                std::call_once(registered, []() {
                    Natron::GpuContext::addTeardownWaiter([](const gpu::GpuRuntime& r) { return gpu::stopLensEntriesBuild(r, kKernelTeardownWait); });
                });
                if (!gpu::lensEntriesReady(*runtime, held)) {
                    return false;
                }
                std::string error;
                LensStageLog* const log = LensStageLog::current();
                if (!log) {
                    return gpu::makeLensEntries(*runtime, job, points, &error, cancelled);
                }
                gpu::GpuLensEntriesUse use;
                static_cast<LensDeviceUse&>(use) = log->device;
                const bool made = gpu::makeLensEntries(*runtime, job, points, &error, cancelled, &use);
                log->device = use;

                return made;
            };
#else
            return {};
#endif
        }

        template <typename T>
        void append(std::string* key, const T& v)
        {
            key->append(reinterpret_cast<const char*>(&v), sizeof(v));
        }

        void appendString(std::string* key, const std::string& s)
        {
            append(key, s.size());
            key->append(s);
        }

        // The lobes' angle and their facing the centre act at lookup only, so one bake serves every
        // value of them; and one focus has one form, so a Filmback Offset of 0 shares the bake at
        // kFarthestFocusMm.
        LensTableParams
        bakeParams(const LensTableParams& p)
        {
            LensTableParams baked = focusedParams(p);
            baked.terms.lobeAngle = 0.;
            baked.terms.lobesFaceCenter = false;
            baked.phaseSlopes = p.spotMeshes && (p.phaseSlopes || p.terms.phase.active());
            baked.terms.phase = Optics::PupilPhase();

            return baked;
        }

        // Every value of the prescription and the parameters the trace reads, byte for byte, so two
        // keys match only when the tables would.
        std::string tableKey(const Optics::Prescription& lens,
                             const Optics::GlassCatalogue& catalogue,
                             const LensTableParams& p)
        {
            std::string key;
            const Optics::GlassCatalogue* cat = &catalogue;
            append(&key, cat);
            append(&key, lens.surfaces.size());
            for (const Optics::Surface& s : lens.surfaces) {
                append(&key, (int)s.type);
                append(&key, s.curvature);
                append(&key, s.spacing);
                append(&key, s.semiDiameter);
                append(&key, s.conic);
                append(&key, s.nd);
                append(&key, s.vd);
                append(&key, s.curvatureX);
                append(&key, s.conicX);
                append(&key, s.rotationRadius);
                append(&key, s.coefficients.size());
                for (double c : s.coefficients) {
                    append(&key, c);
                }
            }
            append(&key, lens.imageDistance.has_value());
            append(&key, lens.imageDistance.value_or(0.));
            append(&key, lens.fNumber);
            append(&key, p.focalLengthMm);
            append(&key, p.fNumber);
            // A filmback offset's build does not read the focus distance.
            const bool byOffset = !std::isnan(p.filmbackOffsetMm);
            append(&key, byOffset);
            append(&key, byOffset ? p.filmbackOffsetMm : p.focusDistanceMm);
            append(&key, p.fieldRadiusMm);
            append(&key, std::max(1., p.fieldCoverage));
            for (double w : p.wavelengthNm) {
                append(&key, w);
            }
            append(&key, p.colour);
            appendString(&key, p.glassVendor);
            append(&key, p.abbeOffset);
            append(&key, p.useAspheric);
            append(&key, (int)p.quality);
            append(&key, p.spotMeshes);
            append(&key, p.frontFootprint);
            append(&key, p.fieldGrid);
            append(&key, p.phaseSlopes);
            append(&key, p.doubleGrids);
            append(&key, !p.terms.neutral());
            if (!p.terms.neutral()) {
                const Optics::PupilTerms& t = p.terms;
                for (double v : { t.impression, t.impressionPower, t.coma, t.astigmatism, t.fieldCurvature, t.zonalRipple, t.rippleRings, t.lobes, t.lobeCount,
                                  t.lobePower, t.caGreenMagenta, t.caRedBlue }) {
                    append(&key, v);
                }
            }
            append(&key, p.meshPasses);
            append(&key, p.defocusStride);

            return key;
        }

        // The file NATRON_LENS_TABLE_LOG names, or empty: a debugging aid for timing focus racks,
        // read once.
        const std::string& buildLogPath()
        {
            static const std::string path = [] {
                const char* env = std::getenv("NATRON_LENS_TABLE_LOG");

                return (env && *env) ? std::string(env) : std::string();
            }();

            return path;
        }

        // One line per trace: its wall time, whether the device traced its sampling grids, and how it ended.
        void logBuild(const std::string& path,
                      double milliseconds,
                      bool onDevice,
                      bool built,
                      bool cancelled,
                      const LensTableParams& p,
                      const std::string& stages)
        {
            static std::mutex mutex;
            std::lock_guard<std::mutex> lock(mutex);
            std::FILE* file = std::fopen(path.c_str(), "a");
            if (!file) {
                return;
            }
            std::fprintf(file, "lens-table build_ms=%.3f device=%d ok=%d cancelled=%d focus_mm=%.6g f_number=%.6g colour=%d quality=%d%s\n",
                         milliseconds, onDevice ? 1 : 0, built ? 1 : 0, cancelled ? 1 : 0, p.focusDistanceMm, p.fNumber, p.colour ? 1 : 0, (int)p.quality, stages.c_str());
            std::fclose(file);
        }

    } // namespace

    namespace {

        struct Slot {
            std::mutex mutex;
            std::condition_variable done;
            bool finished = false;
            bool cancelled = false;
            std::shared_ptr<const LensTable> table;
            std::string error;
        };

        struct Entry {
            std::shared_ptr<Slot> slot;
            std::list<std::string>::iterator order;
        };

        struct LensFile {
            std::filesystem::file_time_type mtime;
            std::uintmax_t size = 0;
            bool ok = false;
            Optics::Prescription lens;
            std::string error;
            std::list<std::string>::iterator order;
        };

    } // namespace

    struct LensTableCache::State {
        explicit State(std::size_t c)
            : capacity(std::max<std::size_t>(1, c))
        {
        }

        const std::size_t capacity;
        std::mutex mutex;
        // Most recently used first.
        std::list<std::string> order;
        std::map<std::string, Entry> entries;
        std::list<std::string> fileOrder;
        std::map<std::string, LensFile> files;
        std::map<std::string, LensSensorHold> holds;
        LensGridTracer testTracer;
        std::string testLog;
    };

    LensTableCache::LensTableCache(std::size_t capacity)
        : _s(std::make_unique<State>(capacity))
    {
    }

    LensTableCache::~LensTableCache() = default;

    LensTableCache&
    LensTableCache::global()
    {
        static LensTableCache cache;

        return cache;
    }

    void
    LensTableCache::clear()
    {
        std::lock_guard<std::mutex> lock(_s->mutex);
        _s->entries.clear();
        _s->order.clear();
        _s->files.clear();
        _s->fileOrder.clear();
        _s->holds.clear();
    }

    void
    LensTableCache::setGridTracerForTests(const LensGridTracer& tracer)
    {
        std::lock_guard<std::mutex> lock(_s->mutex);
        _s->testTracer = tracer;
    }

    void
    LensTableCache::setBuildLogForTests(const std::string& path)
    {
        std::lock_guard<std::mutex> lock(_s->mutex);
        _s->testLog = path;
    }

    std::shared_ptr<const LensTable>
    LensTableCache::get(const Optics::Prescription& lens,
                        const Optics::GlassCatalogue& catalogue,
                        const LensTableParams& requested,
                        std::string* error,
                        const std::function<bool()>& cancelled)
    {
        const LensTableParams p = bakeParams(requested);
        const std::string key = tableKey(lens, catalogue, p);

        for (;;) {
            std::shared_ptr<Slot> slot;
            bool build = false;
            {
                std::lock_guard<std::mutex> lock(_s->mutex);
                auto it = _s->entries.find(key);
                if (it != _s->entries.end()) {
                    _s->order.splice(_s->order.begin(), _s->order, it->second.order);
                    slot = it->second.slot;
                } else {
                    slot = std::make_shared<Slot>();
                    _s->order.push_front(key);
                    _s->entries.emplace(key, Entry { slot, _s->order.begin() });
                    while (_s->entries.size() > _s->capacity) {
                        _s->entries.erase(_s->order.back());
                        _s->order.pop_back();
                    }
                    build = true;
                }
            }

            if (build) {
                ++_builds;
                std::string buildError;
                std::shared_ptr<const LensTable> table;
                bool wasCancelled = false;
                bool threw = false;
                try {
                    LensGridTracer tracer;
                    std::string logPath;
                    {
                        std::lock_guard<std::mutex> lock(_s->mutex);
                        tracer = _s->testTracer;
                        logPath = _s->testLog.empty() ? buildLogPath() : _s->testLog;
                    }
                    if (!tracer) {
                        tracer = deviceTracer();
                    }
                    const bool logging = !logPath.empty();
                    std::shared_ptr<std::atomic<bool>> onDevice;
                    if (logging && tracer) {
                        onDevice = std::make_shared<std::atomic<bool>>(false);
                        tracer = [inner = tracer, onDevice](const LensGridJob& job, std::vector<LensGridPoint>* points, const std::function<bool()>& isCancelled) {
                            const bool traced = inner(job, points, isCancelled);
                            if (traced) {
                                *onDevice = true;
                            }

                            return traced;
                        };
                    }
                    LensStageLog stageLog;
                    const LensStageLog::Install installed(logging ? &stageLog : nullptr);
                    const std::chrono::steady_clock::time_point started = std::chrono::steady_clock::now();
                    table = LensTable::build(lens, catalogue, p, &buildError, cancelled, tracer);
                    wasCancelled = !table && cancelled && cancelled();
                    if (logging) {
                        const std::chrono::duration<double, std::milli> elapsed = std::chrono::steady_clock::now() - started;
                        logBuild(logPath, elapsed.count(), onDevice && *onDevice, bool(table), wasCancelled, p, stageLog.fields(elapsed.count()));
                    }
                } catch (const std::exception& e) {
                    table.reset();
                    threw = true;
                    buildError = std::string("The lens could not be traced: ") + e.what();
                } catch (...) {
                    table.reset();
                    threw = true;
                    buildError = "The lens could not be traced";
                }
                if (wasCancelled || threw) {
                    // Out of the map before the waiters wake, so that a later request traces again.
                    std::lock_guard<std::mutex> lock(_s->mutex);
                    auto it = _s->entries.find(key);
                    if ((it != _s->entries.end()) && (it->second.slot == slot)) {
                        _s->order.erase(it->second.order);
                        _s->entries.erase(it);
                    }
                }
                {
                    std::lock_guard<std::mutex> lock(slot->mutex);
                    slot->finished = true;
                    slot->cancelled = wasCancelled;
                    slot->table = table;
                    slot->error = buildError;
                }
                slot->done.notify_all();
                if (!table && error) {
                    *error = buildError;
                }

                return LensTable::withLookupTerms(table, requested.terms);
            }

            std::unique_lock<std::mutex> lock(slot->mutex);
            while (!slot->finished) {
                if (cancelled && cancelled()) {
                    if (error) {
                        *error = "cancelled";
                    }

                    return nullptr;
                }
                slot->done.wait_for(lock, kWaitPoll);
            }
            if (slot->cancelled) {
                continue;
            }
            if (!slot->table && error) {
                *error = slot->error;
            }

            return LensTable::withLookupTerms(slot->table, requested.terms);
        }
    } // LensTableCache::get

    std::shared_ptr<const LensTable>
    LensTableCache::peek(const Optics::Prescription& lens,
                         const Optics::GlassCatalogue& catalogue,
                         const LensTableParams& p) const
    {
        const std::string key = tableKey(lens, catalogue, bakeParams(p));
        std::shared_ptr<Slot> slot;
        {
            std::lock_guard<std::mutex> lock(_s->mutex);
            auto it = _s->entries.find(key);
            if (it == _s->entries.end()) {
                return nullptr;
            }
            slot = it->second.slot;
        }
        std::lock_guard<std::mutex> lock(slot->mutex);

        return slot->finished ? LensTable::withLookupTerms(slot->table, p.terms) : nullptr;
    }

    bool
    LensTableCache::sensorHold(const Optics::Prescription& lens,
                               const Optics::GlassCatalogue& catalogue,
                               const LensTableParams& p,
                               LensSensorHold* out,
                               std::string* error)
    {
        // The hold traces without the pupil terms, but their colour fringes still trace in colour.
        LensTableParams held = bakeParams(p);
        held.colour = held.colour || held.terms.chromatic();
        held.terms = Optics::PupilTerms();
        held.phaseSlopes = false;
        held.frontFootprint = false;
        held.filmbackOffsetMm = -1.;
        held.focusDistanceMm = 0.;
        const std::string key = tableKey(lens, catalogue, held);
        const double offset = p.filmbackOffsetMm;
        LensSensorHold hold;
        bool known = false;
        {
            std::lock_guard<std::mutex> lock(_s->mutex);
            auto it = _s->holds.find(key);
            if (it != _s->holds.end()) {
                hold = it->second;
                known = true;
            }
        }
        if (known && (!(offset < hold.insideBelowMm) || !std::isnan(hold.heldMm))) {
            *out = hold;

            return true;
        }
        if (!known && !LensTable::sensorHold(lens, catalogue, held, false, &hold, error)) {
            return false;
        }
        if ((offset < hold.insideBelowMm) && !LensTable::sensorHold(lens, catalogue, held, true, &hold, error)) {
            return false;
        }
        {
            std::lock_guard<std::mutex> lock(_s->mutex);
            if (_s->holds.size() >= 4 * _s->capacity) {
                _s->holds.clear();
            }
            _s->holds[key] = hold;
        }
        *out = hold;

        return true;
    }

    std::shared_ptr<const LensTable>
    LensTableCache::getFile(const std::string& path,
                            const Optics::GlassCatalogue& catalogue,
                            const LensTableParams& p,
                            std::string* error,
                            const std::function<bool()>& cancelled)
    {
        std::error_code ec;
        const std::filesystem::file_time_type mtime = std::filesystem::last_write_time(path, ec);
        const std::uintmax_t size = ec ? 0 : std::filesystem::file_size(path, ec);
        if (ec) {
            if (error) {
                *error = path + ": " + ec.message();
            }

            return nullptr;
        }

        Optics::Prescription lens;
        {
            std::lock_guard<std::mutex> lock(_s->mutex);
            auto it = _s->files.find(path);
            if ((it == _s->files.end()) || (it->second.mtime != mtime) || (it->second.size != size)) {
                if (it != _s->files.end()) {
                    _s->fileOrder.erase(it->second.order);
                    _s->files.erase(it);
                }
                LensFile file;
                file.mtime = mtime;
                file.size = size;
                Optics::LensFileError parseError;
                file.ok = Optics::loadLensFile(path, &file.lens, &parseError);
                if (!file.ok) {
                    file.error = path + ": " + parseError.text();
                }
                _s->fileOrder.push_front(path);
                file.order = _s->fileOrder.begin();
                it = _s->files.emplace(path, std::move(file)).first;
                while (_s->files.size() > _s->capacity) {
                    _s->files.erase(_s->fileOrder.back());
                    _s->fileOrder.pop_back();
                }
            } else {
                _s->fileOrder.splice(_s->fileOrder.begin(), _s->fileOrder, it->second.order);
            }
            if (!it->second.ok) {
                if (error) {
                    *error = it->second.error;
                }

                return nullptr;
            }
            lens = it->second.lens;
        }

        return get(lens, catalogue, p, error, cancelled);
    } // LensTableCache::getFile

} // namespace LensTrace
} // namespace Natron
