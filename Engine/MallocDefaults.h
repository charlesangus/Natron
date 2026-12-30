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

#ifndef NATRON_ENGINE_MALLOCDEFAULTS_H
#define NATRON_ENGINE_MALLOCDEFAULTS_H

#include "Global/Macros.h"

#include <cstddef>

NATRON_NAMESPACE_ENTER

/**
 * @brief Tunes glibc malloc so large freed buffers are returned to the OS instead of piling up as
 * free heap. Linux/glibc only. Idempotent, and must run before worker threads start allocating.
 * NATRON_MALLOC_DEFAULTS=1 keeps the glibc defaults; a user-set MALLOC_ARENA_MAX is respected.
 * Also runs as the program loads, before any thread exists: glibc fixes its arena limit once
 * more than eight arenas were made, after which M_ARENA_MAX has no effect.
 * @returns true if every setting was accepted.
 **/
bool applyMallocDefaults();

/**
 * @brief Gives the free pages inside the heaps back to the OS with malloc_trim(0), unless less
 * than minFreeBytes is free there or NATRON_MALLOC_DEFAULTS=1. Takes milliseconds on large heaps,
 * so never on the main thread; a call made while another trims returns at once.
 * @returns true if it trimmed.
 **/
bool trimFreedMemory(std::size_t minFreeBytes = std::size_t(64) << 20);

NATRON_NAMESPACE_EXIT

#endif // NATRON_ENGINE_MALLOCDEFAULTS_H
