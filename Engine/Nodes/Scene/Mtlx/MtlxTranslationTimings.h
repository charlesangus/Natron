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

#ifndef Engine_Nodes_Scene_Mtlx_MtlxTranslationTimings_h
#define Engine_Nodes_Scene_Mtlx_MtlxTranslationTimings_h

#include "Global/Macros.h"

#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>

NATRON_NAMESPACE_ENTER

enum class MtlxTranslationStage : std::size_t {
    NetworkInterface,
    DocumentBuild,
    Resolve,
    ConvertColours,
    MapNetwork,
    Prune,
    SessionTeardown,
    Write,
    FinishNetwork,
    Count
};

struct MtlxStageTotal {
    std::uint64_t nanoseconds = 0;
    std::uint64_t count = 0;
};

/**
Process-wide per-stage totals of material translation, summed over every thread. The stages do not
nest, but scopes on different threads overlap, so the sum can exceed wall time; subtracting it from
wall time is meaningful only for a serial measurement. Cheap enough to stay on in
release: a scope costs two steady_clock reads and two relaxed atomic adds.
**/
class MtlxTranslationTimings {
public:
    typedef std::array<MtlxStageTotal, static_cast<std::size_t>(MtlxTranslationStage::Count)> Snapshot;

    static void add(MtlxTranslationStage stage, std::uint64_t nanoseconds);
    static Snapshot snapshot();
    static void reset();
    static const char* name(MtlxTranslationStage stage);
};

class MtlxScopedStageTimer {
public:
    explicit MtlxScopedStageTimer(MtlxTranslationStage stage)
        : _stage(stage)
        , _start(std::chrono::steady_clock::now())
    {
    }

    ~MtlxScopedStageTimer()
    {
        const std::chrono::nanoseconds elapsed = std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - _start);
        MtlxTranslationTimings::add(_stage, static_cast<std::uint64_t>(elapsed.count()));
    }

    MtlxScopedStageTimer(const MtlxScopedStageTimer&) = delete;
    MtlxScopedStageTimer& operator=(const MtlxScopedStageTimer&) = delete;

private:
    MtlxTranslationStage _stage;
    std::chrono::steady_clock::time_point _start;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Scene_Mtlx_MtlxTranslationTimings_h
