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

#ifndef Gui_KernelCompletion_h
#define Gui_KernelCompletion_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <cstddef>
#include <string>
#include <vector>

#include "Global/GlobalDefines.h"

#include "Engine/Kernel/KernelCatalogue.h"
#include "Engine/Kernel/KernelDiagnostics.h"

NATRON_NAMESPACE_ENTER

/** @brief Where the cursor stands, as far as completion is concerned. */
enum class KernelCompletionSite {
    // Nothing is completed here.
    eNone,
    // A plain identifier: a function, keyword, type or variable.
    eIdentifier,
    // The name after @ or after a type prefix such as v@.
    eAttribute,
    // The name after @opinput1_, taken from the second input.
    eSecondInputAttribute,
    // The first string argument of ch, chf, chi, chv, chs or chramp.
    eParameterName,
    // Inside a comment: only an explicit request completes, and only identifiers.
    eComment,
    // Inside an ordinary string: only an explicit request completes, and only identifiers.
    eString,
};

enum class KernelCompletionKind {
    eFunction,
    eKeyword,
    eType,
    eVariable,
    eAttribute,
    eParameter,
};

struct KernelCompletionCandidate {
    std::string name;
    KernelCompletionKind kind = KernelCompletionKind::eVariable;
    // A function's first signature, an attribute's type and class, or a word's description.
    std::string detail;
    // What accepting the candidate puts in place of the prefix: name( for a function, name otherwise.
    std::string insertText;
};

struct KernelCompletionResult {
    KernelCompletionSite site = KernelCompletionSite::eNone;
    // Byte offsets into the text: accepting a candidate replaces [prefixBegin, prefixEnd).
    // A type prefix such as v@ lies before prefixBegin and is kept.
    std::size_t prefixBegin = 0;
    std::size_t prefixEnd = 0;
    // Prefix matches first, then substring matches, each group in name order.
    std::vector<KernelCompletionCandidate> candidates;
};

struct KernelCompletionSources {
    const KernelCatalogue* catalogue = nullptr;
    std::string contextId;
    std::vector<KernelInputAttribute> input0;
    std::vector<KernelInputAttribute> input1;
    std::vector<std::string> parameters;
};

/**
 * @brief Works out what to offer at a byte offset of the kernel source. Touches no widget and no
 * global state. An identifier completes automatically after 2 characters; explicitRequest asks
 * for candidates at any length, in comments and ordinary strings too.
 **/
KernelCompletionResult kernelComplete(const std::string& text,
                                      std::size_t cursor,
                                      const KernelCompletionSources& sources,
                                      bool explicitRequest);

NATRON_NAMESPACE_EXIT

#endif // Gui_KernelCompletion_h
