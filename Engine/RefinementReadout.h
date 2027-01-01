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

#ifndef Engine_RefinementReadout_h
#define Engine_RefinementReadout_h

#include <cstdint>

#include <QString>

#include "Global/Macros.h"

NATRON_NAMESPACE_ENTER

/**
 * The line a viewer writes over a refining render: "12 / 64 samples" once the delegate has shown a
 * frame, otherwise the delegate's status alone, such as "Render Prep 42%"; " (paused)" after either
 * while paused, then " · 4.4 GB" when the delegate reports the memory it renders in. Empty when
 * there is neither a count nor a status, unless uncounted is set: the count is then written "-", as
 * in "- / 64 samples". samples is negative before the first frame; a targetSamples of 0 or less
 * counts without a target, and a negative memoryBytes is no memory.
 **/
QString refinementReadout(int samples,
                          int targetSamples,
                          bool paused,
                          const QString& status,
                          std::int64_t memoryBytes,
                          bool uncounted = false);

// memoryBytes as the readout writes it: "512 MB" below a gigabyte, "4.4 GB" from one on.
QString refinementMemoryText(std::int64_t memoryBytes);

NATRON_NAMESPACE_EXIT

#endif // Engine_RefinementReadout_h
