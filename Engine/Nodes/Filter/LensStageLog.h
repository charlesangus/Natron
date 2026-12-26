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

namespace Natron {
namespace LensTrace {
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
            Extend,
            Reach,
            StageCount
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
        // at a time except PoolThreads and MeshThreads, which sum the time of every pool thread.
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

        // The log line's stage fields for a bake of totalMs. The pool's wall time is the fit and mesh
        // stages together, split by the thread time each took, so the stages add up to the bake; other
        // is what no stage covers.
        std::string fields(double totalMs) const
        {
            const auto ms = [&](Stage s) { return 1e-6 * (double)_ns[s].load(); };
            const double threads = ms(PoolThreads), mesh = std::min(ms(MeshThreads), threads);
            const double meshShare = threads > 0. ? mesh / threads : 0.;
            const double fit = ms(Pool) * (1. - meshShare), meshWall = ms(Pool) * meshShare;
            const double other = std::max(0., totalMs - ms(Focus) - ms(Search) - ms(Tracer) - ms(Pool) - ms(Extend) - ms(Reach));
            char buffer[256];
            std::snprintf(buffer, sizeof buffer, " focus_ms=%.3f search_ms=%.3f tracer_ms=%.3f fit_ms=%.3f mesh_ms=%.3f extend_ms=%.3f reach_ms=%.3f other_ms=%.3f",
                          ms(Focus), ms(Search), ms(Tracer), fit, meshWall, ms(Extend), ms(Reach), other);

            return buffer;
        }

    private:
        std::atomic<std::int64_t> _ns[StageCount] = {};
    };
} // namespace LensTrace
} // namespace Natron

#endif
