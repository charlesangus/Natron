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

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "GeoDictJson.h"

#include <charconv>
#include <cmath>
#include <cstdint>
#include <system_error>
#include <unordered_set>
#include <utility>
#include <vector>

NATRON_NAMESPACE_ENTER

namespace {

// Bounds the recursion so hostile input cannot overflow the stack.
constexpr int kMaxDepth = 256;

bool
isDigit(int c) noexcept
{
    return c >= '0' && c <= '9';
}

void
appendUtf8(std::string& out,
           std::uint32_t cp)
{
    if (cp < 0x80) {
        out += static_cast<char>(cp);
    } else if (cp < 0x800) {
        out += static_cast<char>(0xC0 | (cp >> 6));
        out += static_cast<char>(0x80 | (cp & 0x3F));
    } else if (cp < 0x10000) {
        out += static_cast<char>(0xE0 | (cp >> 12));
        out += static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
        out += static_cast<char>(0x80 | (cp & 0x3F));
    } else {
        out += static_cast<char>(0xF0 | (cp >> 18));
        out += static_cast<char>(0x80 | ((cp >> 12) & 0x3F));
        out += static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
        out += static_cast<char>(0x80 | (cp & 0x3F));
    }
}

class Parser {
public:
    explicit Parser(std::string_view text)
        : _s(text)
    {
    }

    GeoDictConstPtr parseDocument()
    {
        skipWhitespace();
        if (peek() != '{') {
            fail("expected an object", _pos);
        }
        GeoDictConstPtr dict = parseObject(1);
        skipWhitespace();
        if (_pos != _s.size()) {
            fail("unexpected text after the object", _pos);
        }

        return dict;
    }

private:
    [[noreturn]] void fail(const std::string& what,
                           std::size_t at) const
    {
        throw GeoDictJsonError(what, at);
    }

    int peek() const noexcept
    {
        return _pos < _s.size() ? static_cast<unsigned char>(_s[_pos]) : -1;
    }

    void skipWhitespace() noexcept
    {
        while (_pos < _s.size() && (_s[_pos] == ' ' || _s[_pos] == '\t' || _s[_pos] == '\n' || _s[_pos] == '\r')) {
            ++_pos;
        }
    }

    void checkDepth(int depth,
                    std::size_t at) const
    {
        if (depth > kMaxDepth) {
            fail("nesting deeper than " + std::to_string(kMaxDepth) + " levels", at);
        }
    }

    bool consumeLiteral(std::string_view literal)
    {
        if (_s.substr(_pos, literal.size()) != literal) {
            return false;
        }
        _pos += literal.size();

        return true;
    }

    GeoDictConstPtr parseObject(int depth)
    {
        const std::size_t open = _pos;
        checkDepth(depth, open);
        ++_pos;
        skipWhitespace();
        if (peek() == '}') {
            ++_pos;

            return GeoDict::emptyDict();
        }
        std::vector<GeoDict::Entry> entries;
        std::unordered_set<std::string> seen;
        for (;;) {
            skipWhitespace();
            if (peek() != '"') {
                fail("expected a string key", _pos);
            }
            const std::size_t keyAt = _pos;
            std::string key = parseString();
            if (!seen.insert(key).second) {
                fail("repeated key \"" + key + "\"", keyAt);
            }
            skipWhitespace();
            if (peek() != ':') {
                fail("expected ':'", _pos);
            }
            ++_pos;
            skipWhitespace();
            GeoDictValue value = parseValue(depth);
            entries.emplace_back(std::move(key), std::move(value));
            skipWhitespace();
            if (peek() == ',') {
                ++_pos;
                continue;
            }
            if (peek() == '}') {
                ++_pos;
                break;
            }
            fail("expected ',' or '}'", _pos);
        }

        return GeoDict::make(std::move(entries));
    }

    GeoDictValue parseValue(int depth)
    {
        const int c = peek();
        switch (c) {
        case '{':
            return GeoDictValue(parseObject(depth + 1));
        case '[':
            return parseArray(depth + 1);
        case '"':
            return GeoDictValue(parseString());
        case -1:
            fail("unexpected end of input", _pos);
        default:
            break;
        }
        const std::size_t at = _pos;
        if (consumeLiteral("true")) {
            return GeoDictValue(1);
        }
        if (consumeLiteral("false")) {
            return GeoDictValue(0);
        }
        if (consumeLiteral("null")) {
            fail("null is not supported", at);
        }
        if (c == '-' || isDigit(c)) {
            return parseNumber();
        }
        fail("unexpected character", at);
    }

    GeoDictValue parseArray(int depth)
    {
        const std::size_t open = _pos;
        checkDepth(depth, open);
        ++_pos;
        skipWhitespace();
        std::vector<GeoDictValue> items;
        if (peek() == ']') {
            ++_pos;

            return GeoDictValue(std::vector<std::int64_t>());
        }
        for (;;) {
            skipWhitespace();
            if (peek() == '[') {
                fail("nested arrays are not supported", _pos);
            }
            items.push_back(parseValue(depth));
            skipWhitespace();
            if (peek() == ',') {
                ++_pos;
                continue;
            }
            if (peek() == ']') {
                ++_pos;
                break;
            }
            fail("expected ',' or ']'", _pos);
        }

        return arrayOf(items, open);
    }

    GeoDictValue arrayOf(const std::vector<GeoDictValue>& items,
                         std::size_t open) const
    {
        bool anyFloat = false;
        bool anyNumber = false;
        bool anyString = false;
        bool anyDict = false;
        for (const GeoDictValue& item : items) {
            switch (item.type()) {
            case eGeoDictValueTypeInt:
                anyNumber = true;
                break;
            case eGeoDictValueTypeFloat:
                anyNumber = true;
                anyFloat = true;
                break;
            case eGeoDictValueTypeString:
                anyString = true;
                break;
            case eGeoDictValueTypeDict:
                anyDict = true;
                break;
            default:
                fail("nested arrays are not supported", open);
            }
        }
        if (int(anyNumber) + int(anyString) + int(anyDict) > 1) {
            fail("array mixes numbers, strings and objects", open);
        }
        if (anyString) {
            std::vector<std::string> v;
            v.reserve(items.size());
            for (const GeoDictValue& item : items) {
                v.push_back(item.asString());
            }

            return GeoDictValue(std::move(v));
        }
        if (anyDict) {
            std::vector<GeoDictConstPtr> v;
            v.reserve(items.size());
            for (const GeoDictValue& item : items) {
                v.push_back(item.asDict());
            }

            return GeoDictValue(std::move(v));
        }
        if (anyFloat) {
            std::vector<double> v;
            v.reserve(items.size());
            for (const GeoDictValue& item : items) {
                v.push_back(item.type() == eGeoDictValueTypeFloat ? item.asFloat() : static_cast<double>(item.asInt()));
            }

            return GeoDictValue(std::move(v));
        }
        std::vector<std::int64_t> v;
        v.reserve(items.size());
        for (const GeoDictValue& item : items) {
            v.push_back(item.asInt());
        }

        return GeoDictValue(std::move(v));
    }

    GeoDictValue parseNumber()
    {
        const std::size_t start = _pos;
        if (peek() == '-') {
            ++_pos;
        }
        if (!isDigit(peek())) {
            fail("invalid number", start);
        }
        if (peek() == '0') {
            ++_pos;
        } else {
            while (isDigit(peek())) {
                ++_pos;
            }
        }
        bool isFloat = false;
        if (peek() == '.') {
            ++_pos;
            isFloat = true;
            if (!isDigit(peek())) {
                fail("expected a digit after '.'", _pos);
            }
            while (isDigit(peek())) {
                ++_pos;
            }
        }
        if (peek() == 'e' || peek() == 'E') {
            ++_pos;
            isFloat = true;
            if (peek() == '+' || peek() == '-') {
                ++_pos;
            }
            if (!isDigit(peek())) {
                fail("expected a digit in the exponent", _pos);
            }
            while (isDigit(peek())) {
                ++_pos;
            }
        }
        const char* begin = _s.data() + start;
        const char* end = _s.data() + _pos;
        if (isFloat) {
            double d = 0.;
            const std::from_chars_result r = std::from_chars(begin, end, d);
            if (r.ec != std::errc() || r.ptr != end) {
                fail("float out of range", start);
            }

            return GeoDictValue(d);
        }
        std::int64_t i = 0;
        const std::from_chars_result r = std::from_chars(begin, end, i);
        if (r.ec != std::errc() || r.ptr != end) {
            fail("integer outside the 64-bit range", start);
        }

        return GeoDictValue(i);
    }

    std::uint32_t parseHex4(std::size_t escapeAt)
    {
        if (_s.size() - _pos < 4) {
            fail("truncated \\u escape", escapeAt);
        }
        std::uint32_t v = 0;
        for (int k = 0; k < 4; ++k) {
            const char c = _s[_pos];
            std::uint32_t digit;
            if (c >= '0' && c <= '9') {
                digit = std::uint32_t(c - '0');
            } else if (c >= 'a' && c <= 'f') {
                digit = std::uint32_t(c - 'a' + 10);
            } else if (c >= 'A' && c <= 'F') {
                digit = std::uint32_t(c - 'A' + 10);
            } else {
                fail("invalid hex digit in \\u escape", _pos);
            }
            v = (v << 4) | digit;
            ++_pos;
        }

        return v;
    }

    std::string parseString()
    {
        const std::size_t open = _pos;
        ++_pos;
        std::string out;
        for (;;) {
            if (_pos >= _s.size()) {
                fail("unterminated string", open);
            }
            const unsigned char c = static_cast<unsigned char>(_s[_pos]);
            if (c == '"') {
                ++_pos;

                return out;
            }
            if (c < 0x20) {
                fail("control character in a string", _pos);
            }
            if (c != '\\') {
                out += static_cast<char>(c);
                ++_pos;
                continue;
            }
            const std::size_t escapeAt = _pos;
            ++_pos;
            if (_pos >= _s.size()) {
                fail("unterminated string", open);
            }
            switch (_s[_pos++]) {
            case '"':
                out += '"';
                break;
            case '\\':
                out += '\\';
                break;
            case '/':
                out += '/';
                break;
            case 'b':
                out += '\b';
                break;
            case 'f':
                out += '\f';
                break;
            case 'n':
                out += '\n';
                break;
            case 'r':
                out += '\r';
                break;
            case 't':
                out += '\t';
                break;
            case 'u': {
                std::uint32_t cp = parseHex4(escapeAt);
                if (cp >= 0xD800 && cp <= 0xDBFF) {
                    if (!consumeLiteral("\\u")) {
                        fail("unpaired surrogate in \\u escape", escapeAt);
                    }
                    const std::uint32_t low = parseHex4(escapeAt);
                    if (low < 0xDC00 || low > 0xDFFF) {
                        fail("unpaired surrogate in \\u escape", escapeAt);
                    }
                    cp = 0x10000 + ((cp - 0xD800) << 10) + (low - 0xDC00);
                } else if (cp >= 0xDC00 && cp <= 0xDFFF) {
                    fail("unpaired surrogate in \\u escape", escapeAt);
                }
                appendUtf8(out, cp);
                break;
            }
            default:
                fail("invalid escape", escapeAt);
            }
        }
    }

    std::string_view _s;
    std::size_t _pos = 0;
};

void
writeString(std::string& out,
            std::string_view s)
{
    static const char kHex[] = "0123456789abcdef";
    out += '"';
    for (const char ch : s) {
        const unsigned char c = static_cast<unsigned char>(ch);
        switch (c) {
        case '"':
            out += "\\\"";
            break;
        case '\\':
            out += "\\\\";
            break;
        case '\b':
            out += "\\b";
            break;
        case '\f':
            out += "\\f";
            break;
        case '\n':
            out += "\\n";
            break;
        case '\r':
            out += "\\r";
            break;
        case '\t':
            out += "\\t";
            break;
        default:
            if (c < 0x20) {
                out += "\\u00";
                out += kHex[c >> 4];
                out += kHex[c & 0xF];
            } else {
                out += ch;
            }
        }
    }
    out += '"';
}

void
writeInt(std::string& out,
         std::int64_t v)
{
    char buf[24];
    const std::to_chars_result r = std::to_chars(buf, buf + sizeof(buf), v);
    out.append(buf, r.ptr);
}

void
writeFloat(std::string& out,
           double v)
{
    if (!std::isfinite(v)) {
        throw std::invalid_argument("geoDictToJson: JSON cannot represent an infinite or NaN float");
    }
    char buf[32];
    const std::to_chars_result r = std::to_chars(buf, buf + sizeof(buf), v);
    const std::string_view text(buf, std::size_t(r.ptr - buf));
    out += text;
    if (text.find_first_of(".e") == std::string_view::npos) {
        out += ".0";
    }
}

void writeDict(std::string& out, const GeoDict& dict);

template <typename T, typename F>
void
writeArray(std::string& out,
           const std::vector<T>& values,
           F&& writeOne)
{
    out += '[';
    for (std::size_t i = 0; i < values.size(); ++i) {
        if (i) {
            out += ',';
        }
        writeOne(values[i]);
    }
    out += ']';
}

void
writeValue(std::string& out,
           const GeoDictValue& value)
{
    switch (value.type()) {
    case eGeoDictValueTypeInt:
        writeInt(out, value.asInt());
        break;
    case eGeoDictValueTypeFloat:
        writeFloat(out, value.asFloat());
        break;
    case eGeoDictValueTypeString:
        writeString(out, value.asString());
        break;
    case eGeoDictValueTypeIntArray:
        writeArray(out, value.asIntArray(), [&](std::int64_t v) { writeInt(out, v); });
        break;
    case eGeoDictValueTypeFloatArray:
        writeArray(out, value.asFloatArray(), [&](double v) { writeFloat(out, v); });
        break;
    case eGeoDictValueTypeStringArray:
        writeArray(out, value.asStringArray(), [&](const std::string& v) { writeString(out, v); });
        break;
    case eGeoDictValueTypeDict:
        writeDict(out, *value.asDict());
        break;
    case eGeoDictValueTypeDictArray:
        writeArray(out, value.asDictArray(), [&](const GeoDictConstPtr& v) { writeDict(out, *v); });
        break;
    }
}

void
writeDict(std::string& out,
          const GeoDict& dict)
{
    out += '{';
    bool first = true;
    for (const GeoDict::Entry& entry : dict.entries()) {
        if (!first) {
            out += ',';
        }
        first = false;
        writeString(out, entry.first);
        out += ':';
        writeValue(out, entry.second);
    }
    out += '}';
}

} // namespace

GeoDictJsonError::GeoDictJsonError(const std::string& message,
                                   std::size_t offset)
    : std::runtime_error("GeoDict JSON: " + message + " at offset " + std::to_string(offset))
    , _message(message)
    , _offset(offset)
{
}

GeoDictConstPtr
geoDictFromJson(std::string_view json)
{
    return Parser(json).parseDocument();
}

std::string
geoDictToJson(const GeoDict& dict)
{
    std::string out;
    writeDict(out, dict);

    return out;
}

NATRON_NAMESPACE_EXIT
