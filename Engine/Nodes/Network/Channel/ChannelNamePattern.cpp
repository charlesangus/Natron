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

#include "ChannelNamePattern.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <set>
#include <string>
#include <vector>

NATRON_NAMESPACE_ENTER

NATRON_NAMESPACE_ANONYMOUS_ENTER

bool
isSeparator(char c)
{
    return c == ' ' || c == '\t' || c == '\r' || c == '\n';
}

bool
isLetter(char c)
{
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z');
}

bool
isDigit(char c)
{
    return c >= '0' && c <= '9';
}

bool
isLiteralChar(char c)
{
    return isLetter(c) || isDigit(c) || c == '_';
}

bool
isPythonKeyword(const std::string& s)
{
    static const std::set<std::string> keywords = {
        "False", "None", "True", "and", "as", "assert", "async", "await", "break", "class",
        "continue", "def", "del", "elif", "else", "except", "finally", "for", "from", "global",
        "if", "import", "in", "is", "lambda", "nonlocal", "not", "or", "pass", "raise",
        "return", "try", "while", "with", "yield"
    };

    return keywords.find(s) != keywords.end();
}

struct Segment {
    enum Kind { Literal,
                Letters,
                Numbers } kind
        = Literal;
    std::string text;
    std::uint64_t first = 0;
    std::uint64_t step = 1;
    std::uint64_t count = 1;
    std::size_t width = 0;
    bool descending = false;

    std::string option(std::uint64_t i) const
    {
        switch (kind) {
        case Literal:
            return text;
        case Letters:
            return std::string(1, text[(std::size_t)i]);
        case Numbers:
            break;
        }
        const std::uint64_t offset = i * step;
        std::string digits = std::to_string(descending ? first - offset : first + offset);
        if (digits.size() < width) {
            digits.insert(0, width - digits.size(), '0');
        }

        return digits;
    }
};

bool
parseUnsigned(const std::string& s,
              std::uint64_t* out)
{
    if (s.empty()) {
        return false;
    }
    std::uint64_t v = 0;
    for (std::size_t i = 0; i < s.size(); ++i) {
        if (!isDigit(s[i])) {
            return false;
        }
        const std::uint64_t d = (std::uint64_t)(s[i] - '0');
        if (v > (UINT64_MAX - d) / 10) {
            return false;
        }
        v = v * 10 + d;
    }
    *out = v;

    return true;
}

bool
parseGroup(const std::string& body,
           Segment* seg,
           std::string* reason)
{
    if (body.empty()) {
        *reason = "empty group";

        return false;
    }
    if (isDigit(body[0])) {
        const std::size_t dash = body.find('-');
        const std::size_t colon = body.find(':');
        std::string a = body.substr(0, dash);
        std::string b = a;
        std::string s = "1";
        if (dash != std::string::npos) {
            if (colon != std::string::npos && colon < dash) {
                *reason = "step without a range";

                return false;
            }
            b = body.substr(dash + 1, colon == std::string::npos ? std::string::npos : colon - dash - 1);
            if (colon != std::string::npos) {
                s = body.substr(colon + 1);
            }
        } else if (colon != std::string::npos) {
            *reason = "step without a range";

            return false;
        }
        std::uint64_t av, bv, sv;
        if (!parseUnsigned(a, &av) || !parseUnsigned(b, &bv)) {
            *reason = "bad range bound (unsigned decimal integers up to 2^64-1 expected)";

            return false;
        }
        if (!parseUnsigned(s, &sv) || sv == 0) {
            *reason = "bad step (a positive integer expected)";

            return false;
        }
        const bool padded = (a.size() > 1 && a[0] == '0') || (b.size() > 1 && b[0] == '0');
        const std::uint64_t span = av > bv ? av - bv : bv - av;
        const std::uint64_t steps = span / sv;
        if (steps == UINT64_MAX) {
            *reason = "range holds more values than a 64-bit count";

            return false;
        }
        seg->kind = Segment::Numbers;
        seg->first = av;
        seg->step = sv;
        seg->count = steps + 1;
        seg->descending = av > bv;
        seg->width = padded ? std::max(a.size(), b.size()) : 0;

        return true;
    }

    seg->kind = Segment::Letters;
    seg->text.clear();
    for (std::size_t i = 0; i < body.size();) {
        const char c = body[i];
        if (!isLetter(c) && c != '_') {
            *reason = std::string("unexpected '") + c + "' (letters, '_' and letter ranges expected)";

            return false;
        }
        if (i + 1 < body.size() && body[i + 1] == '-') {
            if (i + 2 >= body.size() || !isLetter(c) || !isLetter(body[i + 2]) || (c >= 'a') != (body[i + 2] >= 'a')) {
                *reason = "a letter range needs two letters of the same case";

                return false;
            }
            const char e = body[i + 2];
            if (c <= e) {
                for (char x = c; x <= e; ++x) {
                    seg->text.push_back(x);
                }
            } else {
                for (char x = c; x >= e; --x) {
                    seg->text.push_back(x);
                }
            }
            i += 3;
        } else {
            seg->text.push_back(c);
            ++i;
        }
    }
    seg->count = seg->text.size();

    return true;
}

std::string
quote(const std::string& s)
{
    return "\"" + s + "\"";
}

bool
parseToken(const std::string& token,
           std::vector<Segment>* segments,
           std::string* error)
{
    const std::string prefix = "Invalid channel pattern " + quote(token) + ": ";
    std::size_t i = 0;
    while (i < token.size()) {
        const char c = token[i];
        Segment seg;
        if (c == '[') {
            const std::size_t close = token.find(']', i + 1);
            const std::size_t inner = token.find('[', i + 1);
            if (close == std::string::npos || (inner != std::string::npos && inner < close)) {
                *error = prefix + "unterminated group " + quote(token.substr(i, inner != std::string::npos && inner < close ? inner - i : std::string::npos));

                return false;
            }
            const std::string group = token.substr(i, close - i + 1);
            std::string reason;
            if (!parseGroup(token.substr(i + 1, close - i - 1), &seg, &reason)) {
                *error = prefix + reason + " in " + quote(group);

                return false;
            }
            i = close + 1;
        } else if (isLiteralChar(c)) {
            seg.kind = Segment::Literal;
            while (i < token.size() && isLiteralChar(token[i])) {
                seg.text.push_back(token[i]);
                ++i;
            }
        } else {
            *error = prefix + "unexpected '" + std::string(1, c) + "'";

            return false;
        }
        segments->push_back(seg);
    }

    const Segment& head = segments->front();
    const bool startsWithDigit = head.kind == Segment::Numbers || (head.kind == Segment::Literal && isDigit(head.text[0]));
    if (startsWithDigit) {
        *error = prefix + "a channel name must start with a letter or '_'";

        return false;
    }

    return true;
}

bool
multiply(std::uint64_t a,
         std::uint64_t b,
         std::uint64_t* out)
{
    if (a != 0 && b > UINT64_MAX / a) {
        return false;
    }
    *out = a * b;

    return true;
}

bool
wildcardMatch(const std::string& p,
              const std::string& s)
{
    std::size_t pi = 0, si = 0;
    std::size_t starPos = std::string::npos, starSi = 0;
    while (si < s.size()) {
        if (pi < p.size() && p[pi] == '*') {
            starPos = pi++;
            starSi = si;
        } else if (pi < p.size() && (p[pi] == '?' || p[pi] == s[si])) {
            ++pi;
            ++si;
        } else if (starPos != std::string::npos) {
            pi = starPos + 1;
            si = ++starSi;
        } else {
            return false;
        }
    }
    while (pi < p.size() && p[pi] == '*') {
        ++pi;
    }

    return pi == p.size();
}

std::vector<std::string>
splitTokens(const std::string& pattern)
{
    std::vector<std::string> tokens;
    std::size_t i = 0;
    while (i < pattern.size()) {
        if (isSeparator(pattern[i])) {
            ++i;
            continue;
        }
        std::size_t j = i;
        while (j < pattern.size() && !isSeparator(pattern[j])) {
            ++j;
        }
        tokens.push_back(pattern.substr(i, j - i));
        i = j;
    }

    return tokens;
}

NATRON_NAMESPACE_ANONYMOUS_EXIT

bool
expandChannelNames(const std::string& pattern,
                   std::vector<std::string>* names,
                   std::string* error)
{
    std::vector<std::vector<Segment>> parsed;
    std::vector<std::string> tokens = splitTokens(pattern);
    std::string err;
    std::uint64_t total = 0;
    for (std::size_t t = 0; t < tokens.size(); ++t) {
        parsed.push_back(std::vector<Segment>());
        if (!parseToken(tokens[t], &parsed.back(), &err)) {
            if (error) {
                *error = err;
            }

            return false;
        }
        std::uint64_t count = 1;
        bool ok = true;
        for (std::size_t g = 0; g < parsed.back().size() && ok; ++g) {
            ok = multiply(count, parsed.back()[g].count, &count);
        }
        ok = ok && count <= UINT64_MAX - total;
        total = ok ? total + count : 0;
        if (!ok || total > (std::uint64_t)std::vector<std::string>().max_size()) {
            if (error) {
                *error = "Channel pattern " + quote(tokens[t]) + " expands to more names than can be counted or held";
            }

            return false;
        }
    }

    std::vector<std::string> result;
    try {
        for (std::size_t t = 0; t < parsed.size(); ++t) {
            const std::vector<Segment>& segs = parsed[t];
            std::uint64_t count = 1;
            for (std::size_t g = 0; g < segs.size(); ++g) {
                count *= segs[g].count;
            }
            for (std::uint64_t n = 0; n < count; ++n) {
                // Mixed-radix decode, the last group varying fastest.
                std::vector<std::string> parts(segs.size());
                std::uint64_t rest = n;
                for (std::size_t g = segs.size(); g-- > 0;) {
                    parts[g] = segs[g].option(rest % segs[g].count);
                    rest /= segs[g].count;
                }
                std::string name;
                for (std::size_t g = 0; g < parts.size(); ++g) {
                    name += parts[g];
                }
                if (isPythonKeyword(name)) {
                    if (error) {
                        *error = "Invalid channel pattern " + quote(tokens[t]) + ": " + quote(name) + " is a Python keyword and cannot be a script name";
                    }

                    return false;
                }
                result.push_back(name);
            }
        }
    } catch (const std::exception&) {
        if (error) {
            *error = "Channel pattern " + quote(pattern) + " expands to more names than memory can hold";
        }

        return false;
    }
    if (names) {
        names->swap(result);
    }

    return true;
}

std::vector<std::string>
matchChannelNames(const std::string& pattern,
                  const std::vector<std::string>& names)
{
    const std::vector<std::string> tokens = splitTokens(pattern);
    std::vector<std::string> matches;
    for (std::size_t n = 0; n < names.size(); ++n) {
        for (std::size_t t = 0; t < tokens.size(); ++t) {
            if (wildcardMatch(tokens[t], names[n])) {
                matches.push_back(names[n]);
                break;
            }
        }
    }

    return matches;
}

NATRON_NAMESPACE_EXIT
