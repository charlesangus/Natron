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

#include "KernelCompletion.h"

#include <algorithm>
#include <cctype>
#include <utility>

NATRON_NAMESPACE_ENTER

namespace {

constexpr std::size_t kAutoTriggerLength = 2;

bool
isIdentChar(char c)
{
    return std::isalnum(static_cast<unsigned char>(c)) || c == '_';
}

char
lower(char c)
{
    return static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
}

enum class Lexical {
    eCode,
    eLineComment,
    eBlockComment,
    eString,
};

struct LexicalState {
    Lexical lexical = Lexical::eCode;
    // Offset of the opening quote while in a string.
    std::size_t stringBegin = 0;
};

// The lexical state at cursor, found by scanning from the start of the text.
LexicalState
scanState(const std::string& text, std::size_t cursor)
{
    LexicalState state;
    char quote = 0;
    for (std::size_t i = 0; i < cursor; ++i) {
        const char c = text[i];
        switch (state.lexical) {
        case Lexical::eCode:
            if (c == '/' && i + 1 < cursor && text[i + 1] == '/') {
                state.lexical = Lexical::eLineComment;
                ++i;
            } else if (c == '/' && i + 1 < cursor && text[i + 1] == '*') {
                state.lexical = Lexical::eBlockComment;
                ++i;
            } else if (c == '"' || c == '\'') {
                state.lexical = Lexical::eString;
                state.stringBegin = i;
                quote = c;
            }
            break;
        case Lexical::eLineComment:
            if (c == '\n') {
                state.lexical = Lexical::eCode;
            }
            break;
        case Lexical::eBlockComment:
            if (c == '*' && i + 1 < cursor && text[i + 1] == '/') {
                state.lexical = Lexical::eCode;
                ++i;
            }
            break;
        case Lexical::eString:
            if (c == '\\') {
                ++i;
            } else if (c == quote || c == '\n') {
                state.lexical = Lexical::eCode;
            }
            break;
        }
    }
    return state;
}

bool
isParameterReader(const std::string& name)
{
    static const char* const readers[] = { "ch", "chf", "chi", "chv", "chs", "chramp" };
    for (const char* r : readers) {
        if (name == r) {
            return true;
        }
    }
    return false;
}

// True when the string opened at quoteBegin is the first argument of a ch* call.
bool
isFirstChArgument(const std::string& text, std::size_t quoteBegin)
{
    std::size_t i = quoteBegin;
    while (i > 0 && std::isspace(static_cast<unsigned char>(text[i - 1]))) {
        --i;
    }
    if (i == 0 || text[i - 1] != '(') {
        return false;
    }
    --i;
    while (i > 0 && std::isspace(static_cast<unsigned char>(text[i - 1]))) {
        --i;
    }
    std::size_t end = i;
    while (i > 0 && isIdentChar(text[i - 1])) {
        --i;
    }
    if (i == end) {
        return false;
    }
    if (i > 0 && (text[i - 1] == '@' || text[i - 1] == '.')) {
        return false;
    }
    return isParameterReader(text.substr(i, end - i));
}

std::string
attributeClassName(KernelAttributeClass c)
{
    switch (c) {
    case KernelAttributeClass::ePoint:
        return "point";
    case KernelAttributeClass::ePrimitive:
        return "primitive";
    case KernelAttributeClass::eVertex:
        return "vertex";
    case KernelAttributeClass::eDetail:
        return "detail";
    case KernelAttributeClass::eGrid:
        return "grid";
    case KernelAttributeClass::eVariable:
        return "variable";
    }
    return std::string();
}

std::string
signatureOf(const KernelCatalogueFunction& fn, const KernelCatalogueOverload& o)
{
    std::string s = kernelTypeName(o.result) + " " + fn.name + "(";
    for (std::size_t i = 0; i < o.params.size(); ++i) {
        const KernelCatalogueParameter& p = o.params[i];
        if (i > 0) {
            s += ", ";
        }
        s += kernelTypeName(p.type) + " " + p.name;
        if (p.optional()) {
            s += " = " + p.defaultValue;
        }
    }
    if (o.variadic) {
        s += o.params.empty() ? "..." : ", ...";
    }
    return s + ")";
}

// Fills the candidates whose name matches prefix, prefix matches before substring matches.
class Ranker {
public:
    explicit Ranker(const std::string& prefix)
        : _prefix(prefix)
    {
        for (char& c : _prefix) {
            c = lower(c);
        }
    }

    void add(KernelCompletionCandidate candidate)
    {
        std::string name = candidate.name;
        for (char& c : name) {
            c = lower(c);
        }
        const std::size_t at = name.find(_prefix);
        if (at == std::string::npos) {
            return;
        }
        for (const Entry& e : _entries) {
            // The same name on several attribute classes stays as separate rows so each class shows.
            if (e.candidate.name == candidate.name && e.candidate.kind == candidate.kind
                && e.candidate.detail == candidate.detail) {
                return;
            }
        }
        _entries.push_back({ std::move(candidate), std::move(name), at != 0 });
    }

    std::vector<KernelCompletionCandidate> take()
    {
        std::stable_sort(_entries.begin(), _entries.end(), [](const Entry& a, const Entry& b) {
            if (a.substringOnly != b.substringOnly) {
                return !a.substringOnly;
            }
            return a.lowered < b.lowered;
        });
        std::vector<KernelCompletionCandidate> out;
        out.reserve(_entries.size());
        for (Entry& e : _entries) {
            out.push_back(std::move(e.candidate));
        }
        return out;
    }

private:
    struct Entry {
        KernelCompletionCandidate candidate;
        std::string lowered;
        bool substringOnly;
    };

    std::string _prefix;
    std::vector<Entry> _entries;
};

KernelCompletionCandidate
makeCandidate(const std::string& name, KernelCompletionKind kind, const std::string& detail)
{
    KernelCompletionCandidate c;
    c.name = name;
    c.kind = kind;
    c.detail = detail;
    c.insertText = kind == KernelCompletionKind::eFunction ? name + "(" : name;
    return c;
}

std::string
attributeDetail(const KernelInputAttribute& a)
{
    return kernelTypeName(a.type) + ", " + attributeClassName(a.attributeClass);
}

void
addIdentifiers(Ranker& ranker, const KernelCompletionSources& s)
{
    for (const KernelInputAttribute& a : s.input0) {
        if (a.attributeClass == KernelAttributeClass::eVariable) {
            ranker.add(makeCandidate(a.name, KernelCompletionKind::eVariable, kernelTypeName(a.type) + ", variable"));
        }
    }
    if (!s.catalogue) {
        return;
    }
    const KernelCatalogue& cat = *s.catalogue;
    for (const KernelCatalogueFunction* fn : cat.functionsFor(s.contextId)) {
        const std::vector<const KernelCatalogueOverload*> overloads = cat.overloadsFor(fn->name, s.contextId);
        std::string detail;
        if (!overloads.empty()) {
            detail = signatureOf(*fn, *overloads.front());
        } else if (!fn->overloads.empty()) {
            detail = signatureOf(*fn, fn->overloads.front());
        }
        ranker.add(makeCandidate(fn->name, KernelCompletionKind::eFunction, detail));
    }
    for (const KernelCatalogueWord& w : cat.keywords()) {
        ranker.add(makeCandidate(w.name, KernelCompletionKind::eKeyword, w.description));
    }
    for (const KernelCatalogueWord& w : cat.types()) {
        ranker.add(makeCandidate(w.name, KernelCompletionKind::eType, w.description));
    }
    for (const KernelCatalogueVariable& v : cat.variablesFor(s.contextId)) {
        ranker.add(makeCandidate(v.name, KernelCompletionKind::eVariable, kernelTypeName(v.type)));
    }
}

void
addInputAttributes(Ranker& ranker, const std::vector<KernelInputAttribute>& attributes)
{
    for (const KernelInputAttribute& a : attributes) {
        if (a.attributeClass == KernelAttributeClass::eVariable) {
            continue;
        }
        ranker.add(makeCandidate(a.name, KernelCompletionKind::eAttribute, attributeDetail(a)));
    }
}

void
addAttributes(Ranker& ranker, const KernelCompletionSources& s)
{
    // The input's own entries come first so that a name it shares with a standard
    // attribute keeps the class the input reports.
    addInputAttributes(ranker, s.input0);
    if (s.catalogue) {
        for (const KernelCatalogueAttribute& a : s.catalogue->attributes()) {
            const bool shadowed = std::any_of(s.input0.begin(), s.input0.end(), [&](const KernelInputAttribute& in) {
                return in.name == a.name && in.attributeClass != KernelAttributeClass::eVariable;
            });
            if (shadowed) {
                continue;
            }
            ranker.add(makeCandidate(a.name, KernelCompletionKind::eAttribute, kernelTypeName(a.type) + ", standard"));
        }
    }
}

} // namespace

KernelCompletionResult
kernelComplete(const std::string& text,
               std::size_t cursor,
               const KernelCompletionSources& sources,
               bool explicitRequest)
{
    KernelCompletionResult result;
    cursor = std::min(cursor, text.size());

    const LexicalState state = scanState(text, cursor);

    std::size_t wordBegin = cursor;
    while (wordBegin > 0 && isIdentChar(text[wordBegin - 1])) {
        --wordBegin;
    }

    if (state.lexical == Lexical::eLineComment || state.lexical == Lexical::eBlockComment) {
        result.site = KernelCompletionSite::eComment;
    } else if (state.lexical == Lexical::eString) {
        if (!isFirstChArgument(text, state.stringBegin)) {
            result.site = KernelCompletionSite::eString;
        } else {
            const std::size_t nameBegin = state.stringBegin + 1;
            result.site = KernelCompletionSite::eParameterName;
            result.prefixBegin = nameBegin;
            result.prefixEnd = cursor;
            for (std::size_t i = nameBegin; i < cursor; ++i) {
                if (!isIdentChar(text[i])) {
                    result.site = KernelCompletionSite::eString;
                    break;
                }
            }
            if (result.site == KernelCompletionSite::eParameterName) {
                Ranker ranker(text.substr(nameBegin, cursor - nameBegin));
                for (const std::string& p : sources.parameters) {
                    ranker.add(makeCandidate(p, KernelCompletionKind::eParameter, "parameter"));
                }
                result.candidates = ranker.take();
                return result;
            }
        }
    }

    if (result.site == KernelCompletionSite::eComment || result.site == KernelCompletionSite::eString) {
        result.prefixBegin = wordBegin;
        result.prefixEnd = cursor;
        if (explicitRequest) {
            Ranker ranker(text.substr(wordBegin, cursor - wordBegin));
            addIdentifiers(ranker, sources);
            result.candidates = ranker.take();
        }
        return result;
    }

    if (wordBegin > 0 && text[wordBegin - 1] == '@') {
        const std::string word = text.substr(wordBegin, cursor - wordBegin);
        static const char kSecondInput[] = "opinput1_";
        const std::size_t prefixLen = sizeof(kSecondInput) - 1;
        if (word.compare(0, prefixLen, kSecondInput) == 0) {
            result.site = KernelCompletionSite::eSecondInputAttribute;
            result.prefixBegin = wordBegin + prefixLen;
            result.prefixEnd = cursor;
            Ranker ranker(text.substr(result.prefixBegin, cursor - result.prefixBegin));
            addInputAttributes(ranker, sources.input1);
            result.candidates = ranker.take();
            return result;
        }
        result.site = KernelCompletionSite::eAttribute;
        result.prefixBegin = wordBegin;
        result.prefixEnd = cursor;
        Ranker ranker(word);
        addAttributes(ranker, sources);
        result.candidates = ranker.take();
        return result;
    }

    result.prefixBegin = wordBegin;
    result.prefixEnd = cursor;
    const std::size_t length = cursor - wordBegin;
    if (length == 0 && !explicitRequest) {
        return result;
    }
    // A number's suffix, or a member such as v.x, is not a name to complete.
    if (length > 0 && std::isdigit(static_cast<unsigned char>(text[wordBegin]))) {
        return result;
    }
    result.site = KernelCompletionSite::eIdentifier;
    if (wordBegin > 0 && text[wordBegin - 1] == '.' && !explicitRequest) {
        result.site = KernelCompletionSite::eNone;
        return result;
    }
    if (length < kAutoTriggerLength && !explicitRequest) {
        return result;
    }
    Ranker ranker(text.substr(wordBegin, length));
    addIdentifiers(ranker, sources);
    result.candidates = ranker.take();
    return result;
}

NATRON_NAMESPACE_EXIT
