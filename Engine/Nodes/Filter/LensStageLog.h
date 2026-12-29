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

#ifndef NATRON_ENGINE_NODES_FILTER_LENSSTAGELOG_H
#define NATRON_ENGINE_NODES_FILTER_LENSSTAGELOG_H

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <string>
#include <utility>

namespace Natron {
namespace LensTrace {
    // What a bake asked of the device, added up over its tracers. Milliseconds of wall time on the tracer's
    // thread, and of the device's own clock for gpuMs.
    struct LensDeviceUse {
        std::uint64_t submits = 0;
        // The most work the device was given in one submit, as gpu::GpuRecordContext::chargeWork() counts it.
        std::uint64_t batchWork = 0;
        // Buffers the device's pool did not have.
        std::uint64_t newAllocs = 0;
        double acquireMs = 0.;
        double packMs = 0.;
        double uploadMs = 0.;
        double recordMs = 0.;
        double waitMs = 0.;
        double downloadMs = 0.;
        // Of the entries' measurements alone: the build's pool unpacks the meshes.
        double unpackMs = 0.;
        // The rays, the outlines, the meshes' first aims, their sweeps, then the extension and reach; zero where
        // the device has no timestamps. A pause between two submits counts towards the one it interrupts.
        double gpuMs[5] = {};
    };

    // Wall time of a lens table bake's stages, for the NATRON_LENS_TABLE_LOG line. A bake installs
    // one on its thread; a stage that finds none reads no clock.
    class LensStageLog {
    public:
        enum Stage {
            Focus,
            Search,
            Tracer,
            Pool,
            PoolThreads,
            MeshThreads,
            UnpackThreads,
            Extend,
            Reach,
            StageCount
        };

        // Entries a device was given and left to the build: without a ray that reaches the stop, without a base
        // ray, and with too little light to fit.
        enum Remade {
            NoRays,
            NoBase,
            Sliver,
            RemadeCount
        };

        static LensStageLog*& current()
        {
            static thread_local LensStageLog* log = nullptr;

            return log;
        }

        class Install {
        public:
            explicit Install(LensStageLog* log)
                : _previous(current())
            {
                current() = log;
            }

            ~Install() { current() = _previous; }

            Install(const Install&) = delete;
            Install& operator=(const Install&) = delete;

        private:
            LensStageLog* _previous;
        };

        // Adds the time from construction to stop() or destruction to a stage. Stages run on one thread
        // at a time except PoolThreads, MeshThreads and UnpackThreads, which sum the time of every pool thread.
        class Timer {
        public:
            Timer(LensStageLog* log, Stage stage)
                : _log(log)
                , _stage(stage)
            {
                if (_log) {
                    _start = std::chrono::steady_clock::now();
                }
            }

            ~Timer() { stop(); }

            Timer(const Timer&) = delete;
            Timer& operator=(const Timer&) = delete;

            void stop()
            {
                if (_log) {
                    const auto elapsed = std::chrono::steady_clock::now() - _start;
                    _log->_ns[_stage] += std::chrono::duration_cast<std::chrono::nanoseconds>(elapsed).count();
                    _log = nullptr;
                }
            }

        private:
            LensStageLog* _log;
            Stage _stage;
            std::chrono::steady_clock::time_point _start;
        };

        void addRemade(Remade why) { _remade[why].fetch_add(1, std::memory_order_relaxed); }

        // The log line's stage fields for a bake of totalMs, then the parts of them that are the device's and
        // what it left to the build. The pool's wall time is the fit and mesh stages together, split by the
        // thread time each took, so the stages add up to the bake; other is what no stage covers.
        std::string fields(double totalMs) const
        {
            const auto ms = [&](Stage s) { return 1e-6 * (double)_ns[s].load(); };
            const double threads = ms(PoolThreads), mesh = std::min(ms(MeshThreads), threads);
            const double meshShare = threads > 0. ? mesh / threads : 0.;
            const double fit = ms(Pool) * (1. - meshShare), meshWall = ms(Pool) * meshShare;
            const double other = std::max(0., totalMs - ms(Focus) - ms(Search) - ms(Tracer) - ms(Pool) - ms(Extend) - ms(Reach));
            const double unpackWall = threads > 0. ? ms(Pool) * std::min(ms(UnpackThreads), threads) / threads : 0.;
            std::string line;
            const auto add = [&line](const char* name, const char* format, auto value) {
                char text[64];
                std::snprintf(text, sizeof text, format, value);
                line.append(" ").append(name).append("=").append(text);
            };
            const std::pair<const char*, double> times[] = {
                { "focus_ms", ms(Focus) },
                { "search_ms", ms(Search) },
                { "tracer_ms", ms(Tracer) },
                { "fit_ms", fit },
                { "mesh_ms", meshWall },
                { "extend_ms", ms(Extend) },
                { "reach_ms", ms(Reach) },
                { "other_ms", other },
                { "acquire_ms", device.acquireMs },
                { "pack_ms", device.packMs },
                { "upload_ms", device.uploadMs },
                { "record_ms", device.recordMs },
                { "wait_ms", device.waitMs },
                { "download_ms", device.downloadMs },
                { "unpack_ms", device.unpackMs + unpackWall },
                { "gpu_trace_ms", device.gpuMs[0] },
                { "gpu_outline_ms", device.gpuMs[1] },
                { "gpu_aim_ms", device.gpuMs[2] },
                { "gpu_sweep_ms", device.gpuMs[3] },
                { "gpu_finish_ms", device.gpuMs[4] },
            };
            for (const auto& [name, value] : times) {
                add(name, "%.3f", value);
            }
            const std::pair<const char*, std::uint64_t> counts[] = {
                { "submits", device.submits },
                { "batch_work", device.batchWork },
                { "new_allocs", device.newAllocs },
                { "remade_norays", _remade[NoRays].load() },
                { "remade_nobase", _remade[NoBase].load() },
                { "remade_sliver", _remade[Sliver].load() },
            };
            for (const auto& [name, value] : counts) {
                add(name, "%llu", (unsigned long long)value);
            }

            return line;
        }

        // Only the bake's own thread adds to it.
        LensDeviceUse device;

    private:
        std::atomic<std::uint64_t> _remade[RemadeCount] = {};
        std::atomic<std::int64_t> _ns[StageCount] = {};
    };
} // namespace LensTrace
} // namespace Natron

#endif
