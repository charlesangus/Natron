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

#include "MtlxTranslationTimings.h"

#include <atomic>

NATRON_NAMESPACE_ENTER

namespace {
constexpr std::size_t kStages = static_cast<std::size_t>(MtlxTranslationStage::Count);

std::array<std::atomic<std::uint64_t>, kStages> g_nanoseconds {};
std::array<std::atomic<std::uint64_t>, kStages> g_counts {};
} // anon namespace

void
MtlxTranslationTimings::add(MtlxTranslationStage stage,
                            std::uint64_t nanoseconds)
{
    const std::size_t index = static_cast<std::size_t>(stage);
    g_nanoseconds[index].fetch_add(nanoseconds, std::memory_order_relaxed);
    g_counts[index].fetch_add(1, std::memory_order_relaxed);
}

MtlxTranslationTimings::Snapshot
MtlxTranslationTimings::snapshot()
{
    Snapshot result;
    for (std::size_t i = 0; i < kStages; ++i) {
        result[i].nanoseconds = g_nanoseconds[i].load(std::memory_order_relaxed);
        result[i].count = g_counts[i].load(std::memory_order_relaxed);
    }
    return result;
}

void
MtlxTranslationTimings::reset()
{
    for (std::size_t i = 0; i < kStages; ++i) {
        g_nanoseconds[i].store(0, std::memory_order_relaxed);
        g_counts[i].store(0, std::memory_order_relaxed);
    }
}

const char*
MtlxTranslationTimings::name(MtlxTranslationStage stage)
{
    switch (stage) {
    case MtlxTranslationStage::NetworkInterface:
        return "network_interface";
    case MtlxTranslationStage::DocumentBuild:
        return "document_build";
    case MtlxTranslationStage::Resolve:
        return "resolve";
    case MtlxTranslationStage::ConvertColours:
        return "convert_colours";
    case MtlxTranslationStage::MapNetwork:
        return "map_network";
    case MtlxTranslationStage::Prune:
        return "prune";
    case MtlxTranslationStage::SessionTeardown:
        return "session_teardown";
    case MtlxTranslationStage::Write:
        return "write";
    case MtlxTranslationStage::FinishNetwork:
        return "finish_network";
    case MtlxTranslationStage::Count:
        break;
    }
    return "";
}

NATRON_NAMESPACE_EXIT
