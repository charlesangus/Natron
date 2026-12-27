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

#ifndef Engine_Nodes_Scene_HydraDeepHost_h
#define Engine_Nodes_Scene_HydraDeepHost_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <atomic>
#include <cstdint>
#include <functional>
#include <map>
#include <string>

#include "Engine/DeepCompaction.h"
#include "Engine/Nodes/Scene/HydraDeepBuffer.h"
#include "Engine/Nodes/Scene/UsdIncludes.h"

#include <pxr/base/vt/value.h>

// The renderer settings the host compacts a delegate's deep frame by, for every renderer whose deep frame the host
// compacts. No delegate reads them; the merge distance is each renderer's own setting, which its delegate reads too.
#define kHydraDeepMaxSamplesKey "natron:deepMaxSamples"
#define kHydraDeepAlphaCullKey "natron:deepAlphaCull"
#define kHydraDeepOcclusionCutoffKey "natron:deepOcclusionCutoff"

NATRON_NAMESPACE_ENTER

/**
 * @brief What the host does to the HydraDeepBuffer a delegate hands out before the deep output reads it.
 **/
namespace HydraDeepHost {
/**
 * @brief The number settings holds at key, as a float, a double or an int, or fallback when it holds none.
 **/
double numberSetting(const std::map<std::string, PXR_NS::VtValue>& settings,
                     const char* key,
                     double fallback) WARN_UNUSED_RETURN;

/**
 * @brief The compaction settings asks of the deep frame: mergeDistance, and Deep Max Samples, Deep Alpha Cull and
 * Deep Occlusion Cutoff as sent, each at DeepCompaction::Settings' default when not sent.
 **/
DeepCompaction::Settings compaction(const std::map<std::string, PXR_NS::VtValue>& settings,
                                    float mergeDistance) WARN_UNUSED_RETURN;

/**
 * @brief Removes from settings the compaction settings the host applies itself, so that changing them recompacts the
 * frame rather than making the engine again. Every renderer's settings may go through it: no delegate reads them.
 **/
void eraseHostSettings(std::map<std::string, PXR_NS::VtValue>* settings);

/**
 * @brief Tidies every pixel of *deep, splitting each volume sample at the depths of the samples inside it, and
 * compacts it by settings, into samples of its own. Point samples at one depth become one first, each over the next
 * in the order they are stored, so the pixel flattens as the renderer wrote it. With settings a no-op, a frame with
 * neither a volume sample nor such points is left as it is, and one with any is tidied all the same. False, with *deep
 * unchanged, when cancel is set first; cancel may be null.
 **/
bool tidyAndCompact(const DeepCompaction::Settings& settings,
                    const std::atomic<bool>* cancel,
                    HydraDeepBuffer* deep) WARN_UNUSED_RETURN;

/**
 * @brief How a delegate's primId.id and instanceId.id hold their Hydra indices.
 **/
enum class IdEncoding {
    // The index's value, as Cycles writes it: exact up to 2^24.
    eValue,
    // The index's int32 bits, as Utility writes them: exact for every index.
    eInt32Bits,
};

/**
 * @brief Turns the Hydra prim index in primId.id of every sample of *deep, held as encoding says, into the id the flat
 * primId holds for it, idOf(prim, instance), with instance the sample's instanceId.id (-1 when *deep has no such
 * channel). A negative index becomes 0. With eInt32Bits, instanceId.id is left holding each index's value. *deep is
 * left as it is without a primId.id channel. False, with *deep unchanged, when cancel is set first; cancel may be null.
 **/
bool decodeIds(const std::function<float(std::int32_t prim, std::int32_t instance)>& idOf,
               IdEncoding encoding,
               const std::atomic<bool>* cancel,
               HydraDeepBuffer* deep) WARN_UNUSED_RETURN;
} // namespace HydraDeepHost

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Scene_HydraDeepHost_h
