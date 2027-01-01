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

#ifndef Engine_Nodes_Filter_LensTableCache_h
#define Engine_Nodes_Filter_LensTableCache_h

#include <atomic>
#include <cstddef>
#include <functional>
#include <memory>
#include <string>

#include "Engine/Nodes/Filter/LensTable.h"

namespace Natron {
namespace LensTrace {

    // Lens tables by everything that shapes them, so the renders of one lens share one trace:
    // tracing costs milliseconds to seconds and renders ask per tile. Thread-safe; the least recently
    // used tables go past the capacity.
    class LensTableCache {
    public:
        explicit LensTableCache(std::size_t capacity = 16);
        ~LensTableCache();
        LensTableCache(const LensTableCache&) = delete;
        LensTableCache& operator=(const LensTableCache&) = delete;

        static LensTableCache& global();

        // As LensTable::build(), tracing the sampling grids on the application's GPU when it has one
        // with double-precision shaders. Concurrent requests for one table trace it once; the others wait
        // for it, still polling their own cancelled(). A failure is kept like a table; a cancelled
        // build is not, nor one that throws, whose requests get null and the exception's message.
        std::shared_ptr<const LensTable> get(const Optics::Prescription& lens,
                                             const Optics::GlassCatalogue& catalogue,
                                             const LensTableParams& p,
                                             std::string* error,
                                             const std::function<bool()>& cancelled = {});

        // The table get() would return when it is already traced, else null: never traces and
        // never waits on a trace in progress.
        std::shared_ptr<const LensTable> peek(const Optics::Prescription& lens,
                                              const Optics::GlassCatalogue& catalogue,
                                              const LensTableParams& p) const;

        // As LensTable::sensorLimit(), traced once for everything the limit reads, which leaves out
        // the offset asked for and the pupil terms, so that a drag of the offset traces it once.
        // Concurrent requests wait as get()'s do. get() serves every offset past the limit the one
        // bake at the limit, marked sensorInside.
        bool sensorLimit(const Optics::Prescription& lens,
                         const Optics::GlassCatalogue& catalogue,
                         const LensTableParams& p,
                         LensSensorLimit* out,
                         std::string* error,
                         const std::function<bool()>& cancelled = {});

        // The limit sensorLimit() would give when it is already traced: never traces and never waits.
        bool knownSensorLimit(const Optics::Prescription& lens,
                              const Optics::GlassCatalogue& catalogue,
                              const LensTableParams& p,
                              LensSensorLimit* out) const;

        // The table of a lens file, read again when its modification time or size changes.
        std::shared_ptr<const LensTable> getFile(const std::string& path,
                                                 const Optics::GlassCatalogue& catalogue,
                                                 const LensTableParams& p,
                                                 std::string* error,
                                                 const std::function<bool()>& cancelled = {});

        // Traces the sampling grids with tracer in place of the device; empty restores the device.
        void setGridTracerForTests(const LensGridTracer& tracer);

        // Logs this cache's traces to path in place of the file NATRON_LENS_TABLE_LOG names; empty restores it.
        void setBuildLogForTests(const std::string& path);

        // Tables traced so far, failed and cancelled ones included.
        int buildCount() const { return _builds.load(); }
        // Sensor limits traced so far, cancelled ones included.
        int sensorLimitTraceCount() const { return _limitTraces.load(); }
        void clear();

    private:
        struct State;

        std::atomic<int> _builds { 0 };
        std::atomic<int> _limitTraces { 0 };
        std::unique_ptr<State> _s;
    };

} // namespace LensTrace
} // namespace Natron

#endif // Engine_Nodes_Filter_LensTableCache_h
