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
#include <cstring>
#include <unordered_set>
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

// When code is given it is sized to cursor: 1 marks code, 2 a string's opening quote, 0 the rest.
LexicalState
scanState(const std::string& text, std::size_t cursor, std::vector<char>* code = nullptr)
{
    LexicalState state;
    if (code) {
        code->assign(cursor, 0);
    }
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
                if (code) {
                    (*code)[i] = 2;
                }
            } else if (code) {
                (*code)[i] = 1;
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
        // The same name on several attribute classes stays as separate rows so each class shows.
        std::string key = candidate.name;
        key += '\0';
        key += char(candidate.kind);
        key += '\0';
        key += candidate.detail;
        if (!_seen.insert(std::move(key)).second) {
            return;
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
    std::unordered_set<std::string> _seen;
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
addAttributes(Ranker& ranker, const KernelCompletionSources& s, const std::vector<KernelInputAttribute>& input, bool firstInput)
{
    // Built-in variables exist only as @name on the first input; a bare name is an unknown variable.
    std::vector<std::string> builtins;
    if (firstInput && s.catalogue) {
        for (const KernelCatalogueVariable& v : s.catalogue->variablesFor(s.contextId)) {
            builtins.push_back(v.name);
            ranker.add(makeCandidate(v.name, KernelCompletionKind::eAttribute, kernelTypeName(v.type) + ", built-in"));
        }
    }
    // The input's own entries come first so that a name it shares with a standard
    // attribute keeps the class the input reports.
    for (const KernelInputAttribute& a : input) {
        if (std::find(builtins.begin(), builtins.end(), a.name) == builtins.end()) {
            addInputAttributes(ranker, std::vector<KernelInputAttribute> { a });
        }
    }
    if (s.catalogue) {
        for (const KernelCatalogueAttribute& a : s.catalogue->attributes()) {
            const bool shadowed = std::any_of(input.begin(), input.end(), [&](const KernelInputAttribute& in) {
                return in.name == a.name && in.attributeClass != KernelAttributeClass::eVariable;
            });
            if (shadowed || std::find(builtins.begin(), builtins.end(), a.name) != builtins.end()) {
                continue;
            }
            ranker.add(makeCandidate(a.name, KernelCompletionKind::eAttribute, kernelTypeName(a.type) + ", standard"));
        }
    }
}

bool
isControlKeyword(const std::string& name)
{
    return name == "if" || name == "while" || name == "for" || name == "switch" || name == "return";
}

std::size_t
requiredParameters(const KernelCatalogueOverload& o)
{
    std::size_t n = 0;
    for (const KernelCatalogueParameter& p : o.params) {
        if (!p.optional()) {
            ++n;
        }
    }
    return n;
}

// The identifier ending just before end, skipping whitespace; empty when it is a member or
// attribute name, which is not a callable.
std::string
calleeBefore(const std::string& text, std::size_t end)
{
    while (end > 0 && std::isspace(static_cast<unsigned char>(text[end - 1]))) {
        --end;
    }
    std::size_t begin = end;
    while (begin > 0 && isIdentChar(text[begin - 1])) {
        --begin;
    }
    if (begin == end || std::isdigit(static_cast<unsigned char>(text[begin]))) {
        return std::string();
    }
    if (begin > 0 && (text[begin - 1] == '@' || text[begin - 1] == '.')) {
        return std::string();
    }
    std::string name = text.substr(begin, end - begin);
    return isControlKeyword(name) ? std::string() : name;
}

struct CallFrame {
    std::string name; // empty for grouping parentheses and for brackets
    std::size_t open = 0;
    std::size_t argIndex = 0;
    bool argHasContent = false;
    bool paren = false;
};

} // namespace

KernelCallSite
findCallSite(const std::string& text, std::size_t cursor)
{
    cursor = std::min(cursor, text.size());
    std::vector<char> code;
    scanState(text, cursor, &code);

    std::vector<CallFrame> stack;
    for (std::size_t i = 0; i < cursor; ++i) {
        if (code[i] != 1) {
            if (code[i] == 2 && !stack.empty()) {
                stack.back().argHasContent = true;
            }
            continue;
        }
        const char c = text[i];
        if (c == '(' || c == '[' || c == '{') {
            if (!stack.empty()) {
                stack.back().argHasContent = true;
            }
            CallFrame f;
            f.open = i;
            f.paren = c == '(';
            if (f.paren) {
                f.name = calleeBefore(text, i);
            }
            stack.push_back(std::move(f));
        } else if (c == ')' || c == ']' || c == '}') {
            if (!stack.empty()) {
                stack.pop_back();
            }
        } else if (c == ',') {
            if (!stack.empty()) {
                ++stack.back().argIndex;
                stack.back().argHasContent = false;
            }
        } else if (!std::isspace(static_cast<unsigned char>(c)) && !stack.empty()) {
            stack.back().argHasContent = true;
        }
    }

    for (auto it = stack.rbegin(); it != stack.rend(); ++it) {
        if (!it->name.empty()) {
            KernelCallSite site;
            site.name = it->name;
            site.openParen = it->open;
            site.argIndex = it->argIndex;
            site.argCount = it->argIndex + (it->argHasContent ? 1 : 0);
            return site;
        }
    }
    return KernelCallSite();
}

std::size_t
callArity(const KernelCallSite& site)
{
    return site.argIndex > 0 ? site.argIndex + 1 : site.argCount;
}

KernelCallSite
signatureCallSite(const std::string& text,
                  std::size_t cursor,
                  const KernelCatalogue& catalogue,
                  const std::string& contextId)
{
    const KernelCallSite site = findCallSite(text, cursor);
    if (site.name.empty() || catalogue.overloadsFor(site.name, contextId).empty()) {
        return KernelCallSite();
    }
    return site;
}

std::vector<const KernelCatalogueOverload*>
rankOverloads(const KernelCatalogueFunction& function, std::size_t argCount)
{
    std::vector<const KernelCatalogueOverload*> accepting, needMore, rest;
    for (const KernelCatalogueOverload& o : function.overloads) {
        const std::size_t required = requiredParameters(o);
        const bool roomFor = o.variadic || argCount <= o.params.size();
        if (roomFor && argCount >= required) {
            accepting.push_back(&o);
        } else if (roomFor) {
            needMore.push_back(&o);
        } else {
            rest.push_back(&o);
        }
    }
    accepting.insert(accepting.end(), needMore.begin(), needMore.end());
    accepting.insert(accepting.end(), rest.begin(), rest.end());
    return accepting;
}

KernelHoverTarget
hoverTarget(const std::string& text, std::size_t position, const KernelCompletionSources& sources)
{
    KernelHoverTarget none;
    if (position >= text.size() || !isIdentChar(text[position])) {
        return none;
    }
    std::vector<char> code;
    scanState(text, text.size(), &code);
    if (code[position] != 1) {
        return none;
    }

    std::size_t begin = position;
    while (begin > 0 && isIdentChar(text[begin - 1])) {
        --begin;
    }
    std::size_t end = position;
    while (end < text.size() && isIdentChar(text[end])) {
        ++end;
    }

    // The lexer's binding prefix grammar: one type code, optionally followed by [].
    const auto isTypeCode = [&](std::size_t i) {
        return text[i] != '\0' && std::strchr("fivpsu234d", text[i]) != nullptr && (i == 0 || !isIdentChar(text[i - 1]));
    };
    std::size_t typeBegin = begin;
    if (begin > 0 && text[begin - 1] == '@') {
        const std::size_t at = begin - 1;
        typeBegin = at;
        if (at >= 1 && isTypeCode(at - 1)) {
            typeBegin = at - 1;
        } else if (at >= 3 && text[at - 1] == ']' && text[at - 2] == '[' && isTypeCode(at - 3)) {
            typeBegin = at - 3;
        }
    } else if (end - begin == 1 && isTypeCode(begin)) {
        std::size_t at = end;
        if (at + 2 < text.size() && text[at] == '[' && text[at + 1] == ']') {
            at += 2;
        }
        if (at + 1 < text.size() && text[at] == '@' && isIdentChar(text[at + 1])) {
            typeBegin = begin;
            begin = at + 1;
            end = begin;
            while (end < text.size() && isIdentChar(text[end])) {
                ++end;
            }
        }
    }

    if (typeBegin != begin) {
        static const char kSecondInput[] = "opinput1_";
        const std::size_t secondLen = sizeof(kSecondInput) - 1;
        KernelHoverTarget t;
        t.kind = KernelHoverKind::eAttribute;
        t.prefix = text.substr(typeBegin, begin - typeBegin);
        if (end - begin > secondLen && text.compare(begin, secondLen, kSecondInput) == 0) {
            t.prefix += kSecondInput;
            begin += secondLen;
        }
        t.begin = begin;
        t.end = end;
        t.word = text.substr(begin, end - begin);
        return t;
    }

    if (std::isdigit(static_cast<unsigned char>(text[begin])) || (begin > 0 && text[begin - 1] == '.')) {
        return none;
    }

    KernelHoverTarget t;
    t.begin = begin;
    t.end = end;
    t.word = text.substr(begin, end - begin);

    std::size_t after = end;
    while (after < text.size() && std::isspace(static_cast<unsigned char>(text[after]))) {
        ++after;
    }
    const bool called = after < text.size() && text[after] == '(';

    const bool inputVariable = std::any_of(sources.input0.begin(), sources.input0.end(), [&](const KernelInputAttribute& a) {
        return a.attributeClass == KernelAttributeClass::eVariable && a.name == t.word;
    });
    if (!sources.catalogue) {
        if (inputVariable && !called) {
            t.kind = KernelHoverKind::eVariable;
            return t;
        }
        return none;
    }
    const KernelCatalogue& cat = *sources.catalogue;
    const auto hasWord = [&](const std::vector<KernelCatalogueWord>& words) {
        return std::any_of(words.begin(), words.end(), [&](const KernelCatalogueWord& w) { return w.name == t.word; });
    };
    if (hasWord(cat.keywords())) {
        t.kind = KernelHoverKind::eKeyword;
    } else if (hasWord(cat.types())) {
        t.kind = KernelHoverKind::eType;
    } else if (called && !cat.overloadsFor(t.word, sources.contextId).empty()) {
        t.kind = KernelHoverKind::eFunction;
    } else if (inputVariable) {
        t.kind = KernelHoverKind::eVariable;
    } else if (!cat.overloadsFor(t.word, sources.contextId).empty()) {
        t.kind = KernelHoverKind::eFunction;
    } else {
        return none;
    }
    return t;
}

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
            addAttributes(ranker, sources, sources.input1, false);
            result.candidates = ranker.take();
            return result;
        }
        result.site = KernelCompletionSite::eAttribute;
        result.prefixBegin = wordBegin;
        result.prefixEnd = cursor;
        Ranker ranker(word);
        addAttributes(ranker, sources, sources.input0, true);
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
