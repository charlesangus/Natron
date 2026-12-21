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

#ifndef Engine_Nodes_Network_Channel_ChannelGenerator_h
#define Engine_Nodes_Network_Channel_ChannelGenerator_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <cstddef>
#include <functional>
#include <string>
#include <vector>

#include "Engine/Nodes/Network/Channel/ChannelCookContext.h"
#include "Engine/Nodes/Network/NetworkNode.h"

NATRON_NAMESPACE_ENTER

/**
 * @brief What the nodes that make channels from nothing (Constant, Wave, Noise, Fetch) share.
 **/
namespace ChannelGenerator {
/// Attribute builders for a generator's layout; each puts the attribute on page and takes its
/// label from the script name.
NetworkAttribute numberAttribute(const std::string& name,
                                 const std::string& page,
                                 double defaultValue,
                                 double displayMinimum,
                                 double displayMaximum,
                                 const std::string& hint);

/// ids are script names; the first choice is the default unless defaultChoice says otherwise.
NetworkAttribute choiceAttribute(const std::string& name,
                                 const std::string& page,
                                 const std::vector<std::string>& ids,
                                 int defaultChoice,
                                 const std::string& hint);

/// A text attribute holding a channel-name pattern.
NetworkAttribute channelNameAttribute(const std::string& name,
                                      const std::string& page,
                                      const std::string& defaultPattern,
                                      const std::string& hint);

/// The optional input whose channels the generated ones are added to.
NetworkAttribute inputAttribute(const std::string& name,
                                const std::string& page);

/// The one output of a generator.
OutputPortDescriptor outputPort(const std::string& name);

/**
 * @brief Expands a channel-name pattern (expandChannelNames()) into the channels a generator
 * makes. False, with *error set, when the pattern is malformed, names no channel or names one twice.
 **/
bool expandNames(const std::string& pattern,
                 std::vector<std::string>* names,
                 std::string* error);

/// The time of a sample in seconds, which is its frame over the project frame rate: time 0 is
/// frame 0 whatever the range, so a result does not move when the range does.
double sampleSeconds(const ChannelCookContext& context,
                     std::size_t sampleIndex);

/**
 * @brief How many threads, the caller's included, cookChannels() shares a cook of this many
 * channels between: what the global thread pool has free, plus the caller when it is a thread of
 * that pool (cookChannels() gives its slot back while the cook runs), at most one fewer than the
 * cores so that the main thread keeps one, and at least 1.
 **/
int cookThreadCount(std::size_t channels);

/**
 * @brief Fills samples (already sampleCount() long) of the channel at index channel. Returns false
 * when it stopped because the cook was cancelled, or with *error set. It is called from the calling
 * thread and from global pool threads, for different channels, and must poll context.isCancelled()
 * at least every kChannelCookCancelInterval samples.
 **/
typedef std::function<bool(std::size_t channel,
                           std::vector<double>* samples,
                           std::string* error)>
    FillChannel;

/**
 * @brief Cooks one channel per name, in parallel over channels on cookThreadCount() threads of the
 * global pool, into *out (an empty set). The
 * values a FillChannel makes get the input 0 channel of the same name added at each sample frame
 * (read like any input: interpolated and extended), and the input's channels that no name matches
 * follow as they are, read at the node's sample frames. Each channel has the context's range,
 * rate, interpolation, extend modes and default. The result does not depend on the thread count.
 * False when cancelled, or with *error set; memory running out throws std::bad_alloc.
 **/
bool cookChannels(const ChannelCookContext& context,
                  const std::vector<std::string>& names,
                  const FillChannel& fill,
                  ChannelSampleSet* out,
                  std::string* error);
} // namespace ChannelGenerator

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Network_Channel_ChannelGenerator_h
