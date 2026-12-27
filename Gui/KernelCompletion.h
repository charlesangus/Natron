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

enum class KernelCharClass {
    eCode,
    eComment,
    eStringOpen, // a string's opening quote
    eString,
};

enum class KernelLexical {
    eCode,
    eLineComment,
    eBlockComment,
    eString,
};

struct KernelLexicalState {
    KernelLexical lexical = KernelLexical::eCode;
    // Offset of the opening quote while in a string.
    std::size_t stringBegin = 0;
};

/**
 * @brief The one lexing of comments and strings that completion, signature help, hover and bracket
 * matching share. Calls visit(i, class) for every unit of [0, end) in order and returns the state
 * at end. unitAt(i) gives a byte or UTF-16 unit, so a QString line lexes without conversion. A
 * string ends at its closing quote or at a newline; startsInBlockComment resumes a line that
 * opens inside a block comment.
 **/
template <class UnitAt, class Visit>
KernelLexicalState
kernelLex(std::size_t end,
          UnitAt unitAt,
          bool startsInBlockComment,
          Visit visit)
{
    KernelLexicalState state;
    if (startsInBlockComment) {
        state.lexical = KernelLexical::eBlockComment;
    }
    int quote = 0;
    for (std::size_t i = 0; i < end; ++i) {
        const int c = int(unitAt(i));
        switch (state.lexical) {
        case KernelLexical::eCode:
            if (c == '/' && i + 1 < end && int(unitAt(i + 1)) == '/') {
                state.lexical = KernelLexical::eLineComment;
                visit(i, KernelCharClass::eComment);
                visit(++i, KernelCharClass::eComment);
            } else if (c == '/' && i + 1 < end && int(unitAt(i + 1)) == '*') {
                state.lexical = KernelLexical::eBlockComment;
                visit(i, KernelCharClass::eComment);
                visit(++i, KernelCharClass::eComment);
            } else if (c == '"' || c == '\'') {
                state.lexical = KernelLexical::eString;
                state.stringBegin = i;
                quote = c;
                visit(i, KernelCharClass::eStringOpen);
            } else {
                visit(i, KernelCharClass::eCode);
            }
            break;
        case KernelLexical::eLineComment:
            visit(i, KernelCharClass::eComment);
            if (c == '\n') {
                state.lexical = KernelLexical::eCode;
            }
            break;
        case KernelLexical::eBlockComment:
            visit(i, KernelCharClass::eComment);
            if (c == '*' && i + 1 < end && int(unitAt(i + 1)) == '/') {
                visit(++i, KernelCharClass::eComment);
                state.lexical = KernelLexical::eCode;
            }
            break;
        case KernelLexical::eString:
            visit(i, KernelCharClass::eString);
            if (c == '\\') {
                if (++i < end) {
                    visit(i, KernelCharClass::eString);
                }
            } else if (c == quote || c == '\n') {
                state.lexical = KernelLexical::eCode;
            }
            break;
        }
    }
    return state;
}

/** @brief The name of an attribute class as the editor shows it: point, primitive, ... */
std::string kernelAttributeClassName(KernelAttributeClass c);

/**
 * @brief One overload's signature, `result name(type name = default, ...)`, with output parameters
 * marked "out". html escapes it, italicises the marks and makes parameter boldParam bold; -1 makes
 * none bold and an index past the parameters a variadic tail.
 **/
std::string kernelSignatureText(const KernelCatalogueFunction& function,
                                const KernelCatalogueOverload& overload,
                                int boldParam = -1,
                                bool html = false);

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

/** @brief The call a cursor stands inside, as far as signature help is concerned. */
struct KernelCallSite {
    // The innermost enclosing call's function name; empty when the cursor is in no call.
    std::string name;
    // Byte offset of the call's opening parenthesis.
    std::size_t openParen = 0;
    // Zero-based index of the argument the cursor is in.
    std::size_t argIndex = 0;
    // Arguments written so far, counting the one being typed when it is not empty.
    std::size_t argCount = 0;
};

/**
 * @brief Finds the call enclosing a byte offset. Commas and parentheses inside comments, strings,
 * nested calls, brackets and braces do not count, and the scan crosses lines. Parentheses that
 * are not a call, such as grouping or the condition of an if, are looked through. An offset inside
 * a string or comment still finds the call around it, so signature help survives typing one.
 **/
KernelCallSite findCallSite(const std::string& text, std::size_t cursor);

/** @brief Every call enclosing a byte offset, innermost first, from one scan. */
std::vector<KernelCallSite> findCallSites(const std::string& text, std::size_t cursor);

/**
 * @brief The fewest arguments the call can take, given where the cursor is: an argument after a
 * comma counts even before anything is typed in it.
 **/
std::size_t callArity(const KernelCallSite& site);

/**
 * @brief The call signature help describes at a byte offset: the innermost enclosing call when it
 * is a catalogue function in contextId, and none otherwise, even if a known call encloses it.
 **/
KernelCallSite signatureCallSite(const std::string& text,
                                 std::size_t cursor,
                                 const KernelCatalogue& catalogue,
                                 const std::string& contextId);

/** @brief The same, from the calls findCallSites gave. */
KernelCallSite signatureCallSite(const std::vector<KernelCallSite>& sites,
                                 const KernelCatalogue& catalogue,
                                 const std::string& contextId);

/**
 * @brief The function's overloads, those that accept argCount arguments first, then those that
 * still need more arguments, then the rest, each group in catalogue order. A variadic overload
 * accepts any count from its required parameters up.
 **/
std::vector<const KernelCatalogueOverload*> rankOverloads(const KernelCatalogueFunction& function,
                                                          std::size_t argCount);

enum class KernelHoverKind {
    eNone,
    eFunction,
    eVariable,
    eAttribute,
    eKeyword,
    eType,
};

struct KernelHoverTarget {
    KernelHoverKind kind = KernelHoverKind::eNone;
    // The name looked up, without any attribute prefix.
    std::string word;
    // For an attribute, what precedes the name: a type prefix and @, then opinput1_ when present.
    std::string prefix;
    // Byte range of word.
    std::size_t begin = 0;
    std::size_t end = 0;
};

/**
 * @brief Classifies the word under a byte offset, using the same catalogue and context as
 * kernelComplete. Comments and strings give eNone.
 **/
KernelHoverTarget hoverTarget(const std::string& text, std::size_t position, const KernelCompletionSources& sources);

NATRON_NAMESPACE_EXIT

#endif // Gui_KernelCompletion_h
