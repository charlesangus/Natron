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

#include "GeoOpUtils.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <iterator>
#include <memory>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <type_traits>
#include <vector>

#include "Engine/Geo/GeoBezier.h"
#include "Engine/Nodes/Geometry/GeoInterpolate.h"

NATRON_NAMESPACE_ENTER

namespace {

template <typename F>
void
visitNumericStorage(GeoStorageEnum storage,
                    F&& f)
{
    switch (storage) {
    case eGeoStorageInt32:
        f(std::int32_t());
        break;
    case eGeoStorageInt64:
        f(std::int64_t());
        break;
    case eGeoStorageFloat32:
        f(float());
        break;
    case eGeoStorageFloat64:
        f(double());
        break;
    case eGeoStorageDict:
    case eGeoStorageString:
        break;
    }
}

bool
isFloatStorage(GeoStorageEnum s)
{
    return s == eGeoStorageFloat32 || s == eGeoStorageFloat64;
}

bool
isWideStorage(GeoStorageEnum s)
{
    return s == eGeoStorageInt64 || s == eGeoStorageFloat64;
}

std::vector<std::string_view>
splitTokens(std::string_view text)
{
    std::vector<std::string_view> tokens;
    std::size_t i = 0;
    while (i < text.size()) {
        while (i < text.size() && std::isspace((unsigned char)text[i])) {
            ++i;
        }
        const std::size_t start = i;
        while (i < text.size() && !std::isspace((unsigned char)text[i])) {
            ++i;
        }
        if (i > start) {
            tokens.push_back(text.substr(start, i - start));
        }
    }

    return tokens;
}

bool
parseUnsigned(std::string_view text,
              std::size_t* pos,
              GeoIndex* value)
{
    const std::size_t start = *pos;
    GeoIndex v = 0;
    while (*pos < text.size() && std::isdigit((unsigned char)text[*pos])) {
        v = v * 10 + GeoIndex(text[*pos] - '0');
        ++(*pos);
    }
    *value = v;

    return *pos > start;
}

void
selectAllLive(const GeoIndexMap& map,
              GeoElementMask& out)
{
    map.forEachLiveRun([&](GeoIndex /*index*/, GeoOffset offset, GeoOffset count) {
        std::fill_n(out.begin() + std::ptrdiff_t(offset), count, char(1));
    });
}

bool
selectNumbers(GeoIndex count,
              const GeoIndexMap* map,
              std::string_view token,
              GeoElementMask& out,
              std::string* error)
{
    std::size_t pos = 0;
    GeoIndex first = 0;
    GeoIndex last = 0;
    GeoIndex take = 1;
    GeoIndex every = 1;
    bool ok = parseUnsigned(token, &pos, &first);
    last = first;
    if (ok && pos < token.size() && token[pos] == '-') {
        ++pos;
        ok = parseUnsigned(token, &pos, &last);
    }
    if (ok && pos < token.size() && token[pos] == ':') {
        ++pos;
        ok = parseUnsigned(token, &pos, &every);
        if (ok && pos < token.size() && token[pos] == ',') {
            ++pos;
            take = every;
            ok = parseUnsigned(token, &pos, &every);
        }
    }
    if (!ok || pos != token.size() || every <= 0 || take <= 0) {
        if (error) {
            *error = "malformed number range \"" + std::string(token) + "\"";
        }

        return false;
    }
    const GeoIndex lo = std::min(first, last);
    const GeoIndex hi = std::min(std::max(first, last), count - 1);
    for (GeoIndex i = lo; i <= hi; ++i) {
        if ((i - lo) % every < take) {
            out[std::size_t(map ? map->offsetFromIndex(i) : GeoOffset(i))] = 1;
        }
    }

    return true;
}

template <typename T>
double
componentAsDouble(const GeoAttribute& a,
                  std::size_t offset,
                  int component)
{
    return double(a.get<T>(offset, component));
}

double
numericComponent(const GeoAttribute& a,
                 std::size_t offset,
                 int component)
{
    switch (a.storage()) {
    case eGeoStorageInt32:
        return componentAsDouble<std::int32_t>(a, offset, component);
    case eGeoStorageInt64:
        return componentAsDouble<std::int64_t>(a, offset, component);
    case eGeoStorageFloat32:
        return componentAsDouble<float>(a, offset, component);
    case eGeoStorageFloat64:
        return componentAsDouble<double>(a, offset, component);
    case eGeoStorageDict:
    case eGeoStorageString:
        break;
    }

    return 0.;
}

template <typename T>
bool
compareValues(const T& a,
              const T& b,
              GeoCompareOpEnum op)
{
    switch (op) {
    case eGeoCompareEqual:
        return a == b;
    case eGeoCompareNotEqual:
        return a != b;
    case eGeoCompareLess:
        return a < b;
    case eGeoCompareLessEqual:
        return a <= b;
    case eGeoCompareGreater:
        return a > b;
    case eGeoCompareGreaterEqual:
        return a >= b;
    }

    return false;
}

// The group a comparison of a group_<name> attribute reads, found as selectByCompare() finds attributes; null when
// an attribute of that name exists or no such group does.
const GeoElementGroup*
comparedGroup(const GeoDetail& detail,
              GeoAttribClassEnum cls,
              const std::string& attribute,
              bool* viaPoint)
{
    *viaPoint = false;
    const std::string_view name = geoGroupAttributeName(attribute);
    if (name.empty() || cls == eGeoAttribClassDetail || detail.findAttribute(cls, attribute)) {
        return nullptr;
    }
    if (const GeoElementGroup* group = detail.findGroup(cls, name)) {
        return group;
    }
    if (cls == eGeoAttribClassVertex && !detail.findAttribute(eGeoAttribClassPoint, attribute)) {
        *viaPoint = true;
        return detail.findGroup(eGeoAttribClassPoint, name);
    }

    return nullptr;
}

bool
evalGroupCompare(const GeoElementGroup& group,
                 GeoOffset offset,
                 const GeoAttribCompare& compare)
{
    if (compare.component != 0) {
        return false;
    }
    char* end = nullptr;
    const double value = std::strtod(compare.value.c_str(), &end);
    if (compare.value.empty() || end != compare.value.c_str() + compare.value.size()) {
        return false;
    }

    return compareValues<double>(group.contains(offset) ? 1. : 0., value, compare.op);
}

bool
selectByCompare(const GeoDetail& detail,
                GeoAttribClassEnum cls,
                std::string_view token,
                GeoElementMask& out,
                std::string* error)
{
    GeoAttribCompare compare;
    if (!geoParseAttribCompare(token, &compare, error)) {
        return false;
    }
    const GeoIndexMap& map = detail.indexMap(cls);
    bool viaPoint = false;
    if (const GeoElementGroup* group = comparedGroup(detail, cls, compare.attribute, &viaPoint)) {
        map.forEachLive([&](GeoIndex /*index*/, GeoOffset offset) {
            if (evalGroupCompare(*group, viaPoint ? detail.vertexPoint(offset) : offset, compare)) {
                out[std::size_t(offset)] = 1;
            }
        });

        return true;
    }
    if (const GeoAttribute* a = detail.findAttribute(cls, compare.attribute)) {
        map.forEachLive([&](GeoIndex /*index*/, GeoOffset offset) {
            if (geoEvalAttribCompare(*a, std::size_t(offset), compare)) {
                out[std::size_t(offset)] = 1;
            }
        });

        return true;
    }
    if (cls == eGeoAttribClassVertex) {
        if (const GeoAttribute* a = detail.findAttribute(eGeoAttribClassPoint, compare.attribute)) {
            map.forEachLive([&](GeoIndex /*index*/, GeoOffset offset) {
                if (geoEvalAttribCompare(*a, std::size_t(detail.vertexPoint(offset)), compare)) {
                    out[std::size_t(offset)] = 1;
                }
            });
        }
    }

    return true;
}

bool
selectToken(const GeoDetail& detail,
            GeoAttribClassEnum cls,
            std::string_view token,
            GeoElementMask& out,
            std::string* error)
{
    const GeoIndexMap& map = detail.indexMap(cls);
    if (token.empty()) {
        return true;
    }
    if (token == "*") {
        selectAllLive(map, out);

        return true;
    }
    if (token.front() == '@') {
        return selectByCompare(detail, cls, token, out, error);
    }
    if (std::isdigit((unsigned char)token.front())) {
        return selectNumbers(map.size(), &map, token, out, error);
    }
    for (const std::string& name : detail.groupNames(cls)) {
        if (!geoGlobMatch(token, name)) {
            continue;
        }
        if (const GeoElementGroup* group = detail.findGroup(cls, name)) {
            group->forEachLiveMember(map, [&](GeoIndex /*index*/, GeoOffset offset) {
                out[std::size_t(offset)] = 1;
            });
        }
    }

    return true;
}

// The shared pattern loop over an element domain: liveFill marks every element, tokenFn marks what one token selects.
template <typename LiveFill, typename TokenFn>
bool
selectPattern(std::size_t size,
              LiveFill&& liveFill,
              TokenFn&& tokenFn,
              std::string_view pattern,
              GeoElementMask* mask,
              std::string* error)
{
    mask->assign(size, 0);
    const std::vector<std::string_view> tokens = geoSplitPattern(pattern);
    if (tokens.empty()) {
        liveFill(*mask);

        return true;
    }
    GeoElementMask live(size, 0);
    liveFill(live);
    GeoElementMask tokenMask;
    for (std::string_view token : tokens) {
        const bool remove = token.front() == '^';
        if (remove) {
            token.remove_prefix(1);
        }
        const bool negate = !token.empty() && token.front() == '!';
        if (negate) {
            token.remove_prefix(1);
        }
        tokenMask.assign(size, 0);
        if (!tokenFn(token, tokenMask, error)) {
            return false;
        }
        for (std::size_t i = 0; i < size; ++i) {
            const bool hit = negate ? (live[i] && !tokenMask[i]) : bool(tokenMask[i]);
            if (hit) {
                (*mask)[i] = remove ? 0 : 1;
            }
        }
    }

    return true;
}

GeoMatrix4
axisRotation(int axis,
             double degrees)
{
    const double r = degrees * M_PI / 180.;
    const double c = std::cos(r);
    const double s = std::sin(r);
    GeoMatrix4 m = geoMatrixIdentity();
    const int a = (axis + 1) % 3;
    const int b = (axis + 2) % 3;
    m[a * 4 + a] = c;
    m[a * 4 + b] = -s;
    m[b * 4 + a] = s;
    m[b * 4 + b] = c;

    return m;
}

GeoMatrix4
translation(double x,
            double y,
            double z)
{
    GeoMatrix4 m = geoMatrixIdentity();
    m[3] = x;
    m[7] = y;
    m[11] = z;

    return m;
}

} // anonymous namespace

std::vector<std::size_t>
geoLiveOffsets(const GeoIndexMap& map)
{
    std::vector<std::size_t> offsets;
    offsets.reserve(std::size_t(map.size()));
    map.forEachLiveRun([&](GeoIndex /*index*/, GeoOffset offset, GeoOffset count) {
        for (GeoOffset i = 0; i < count; ++i) {
            offsets.push_back(std::size_t(offset + i));
        }
    });

    return offsets;
}

std::vector<std::string_view>
geoSplitPattern(std::string_view pattern)
{
    const std::vector<std::string_view> words = splitTokens(pattern);
    std::vector<std::string_view> tokens;
    tokens.reserve(words.size());
    for (std::size_t i = 0; i < words.size(); ++i) {
        const std::string_view word = words[i];
        const std::size_t at = word.find_first_not_of("^!");
        if ((at == std::string_view::npos) || (word[at] != '@')) {
            tokens.push_back(word);
            continue;
        }
        // Words are views into pattern, so a comparison spread over several is the span from the
        // first word's start to the last one's end.
        const char* const begin = word.data();
        std::size_t last = i;
        auto joined = [&]() {
            return std::string_view(begin, std::size_t(words[last].data() + words[last].size() - begin));
        };
        auto valueOf = [](std::string_view comparison) -> std::optional<std::string_view> {
            const std::size_t op = comparison.find_first_of("=!<>", comparison.find('@') + 1);
            if (op == std::string_view::npos) {
                return std::nullopt;
            }
            const std::size_t value = comparison.find_first_not_of("=!<> \t\r\n", op);

            return value == std::string_view::npos ? std::string_view() : comparison.substr(value);
        };
        auto unclosedQuote = [](std::string_view value) {
            return !value.empty() && ((value.front() == '"') || (value.front() == '\'')) && ((value.size() < 2) || (value.back() != value.front()));
        };
        while (last + 1 < words.size()) {
            const std::optional<std::string_view> value = valueOf(joined());
            if (!value) {
                if (std::string_view("=!<>").find(words[last + 1].front()) == std::string_view::npos) {
                    break;
                }
            } else if (!value->empty() && !unclosedQuote(*value)) {
                break;
            }
            ++last;
        }
        tokens.push_back(joined());
        i = last;
    }

    return tokens;
}

std::vector<std::array<double, 3>>
geoPointPositions(const GeoDetail& detail)
{
    const std::size_t n = std::size_t(detail.pointMap().offsetSize());
    std::vector<std::array<double, 3>> out(n);
    if (n == 0) {
        return out;
    }
    const GeoAttribute& p = detail.position();
    if (p.storage() == eGeoStorageFloat64) {
        p.copyDense<double>(0, n, std::span<double>(out.front().data(), n * 3));
    } else {
        std::vector<float> values(n * 3);
        p.copyDense<float>(0, n, std::span<float>(values));
        for (std::size_t i = 0; i < n; ++i) {
            out[i] = { double(values[i * 3]), double(values[i * 3 + 1]), double(values[i * 3 + 2]) };
        }
    }

    return out;
}

std::vector<GeoOffset>
geoMaskedOffsets(const GeoElementMask& mask)
{
    std::vector<GeoOffset> offsets;
    for (std::size_t i = 0; i < mask.size(); ++i) {
        if (mask[i]) {
            offsets.push_back(GeoOffset(i));
        }
    }

    return offsets;
}

bool
geoGlobMatch(std::string_view pattern,
             std::string_view s)
{
    std::size_t p = 0;
    std::size_t i = 0;
    std::size_t starP = std::string_view::npos;
    std::size_t starI = 0;
    while (i < s.size()) {
        if (p < pattern.size() && (pattern[p] == '?' || pattern[p] == s[i])) {
            ++p;
            ++i;
        } else if (p < pattern.size() && pattern[p] == '*') {
            starP = p++;
            starI = i;
        } else if (starP != std::string_view::npos) {
            p = starP + 1;
            i = ++starI;
        } else {
            return false;
        }
    }
    while (p < pattern.size() && pattern[p] == '*') {
        ++p;
    }

    return p == pattern.size();
}

bool
geoNameMatchesPattern(std::string_view patternList,
                      std::string_view name)
{
    bool matched = false;
    for (std::string_view token : splitTokens(patternList)) {
        if (token.front() == '^') {
            if (geoGlobMatch(token.substr(1), name)) {
                matched = false;
            }
        } else if (geoGlobMatch(token, name)) {
            matched = true;
        }
    }

    return matched;
}

bool
geoParseAttribComponent(std::string_view text,
                        std::string* name,
                        int* component)
{
    std::size_t end = 0;
    while (end < text.size() && text[end] != '.' && text[end] != '[') {
        ++end;
    }
    if (end == 0) {
        return false;
    }
    *name = std::string(text.substr(0, end));
    *component = 0;
    if (end == text.size()) {
        return true;
    }
    const std::string_view suffix = text.substr(end);
    if (suffix.front() == '.') {
        if (suffix.size() != 2) {
            return false;
        }
        switch (suffix[1]) {
        case 'x':
        case 'r':
        case 'u':
            *component = 0;
            return true;
        case 'y':
        case 'g':
        case 'v':
            *component = 1;
            return true;
        case 'z':
        case 'b':
            *component = 2;
            return true;
        case 'w':
        case 'a':
            *component = 3;
            return true;
        default:
            return false;
        }
    }
    if (suffix.back() != ']' || suffix.size() < 3) {
        return false;
    }
    std::size_t pos = 1;
    GeoIndex value = 0;
    if (!parseUnsigned(suffix, &pos, &value) || pos != suffix.size() - 1 || value >= GeoAttribute::kMaxTupleSize) {
        return false;
    }
    *component = int(value);

    return true;
}

bool
geoParseAttribCompare(std::string_view text,
                      GeoAttribCompare* compare,
                      std::string* error)
{
    std::string_view t = text;
    if (!t.empty() && t.front() == '@') {
        t.remove_prefix(1);
    }
    const std::size_t opPos = t.find_first_of("=!<>");
    const auto fail = [&]() {
        if (error) {
            *error = "malformed attribute comparison \"" + std::string(text) + "\"";
        }

        return false;
    };
    if (opPos == std::string_view::npos) {
        return fail();
    }
    std::string_view attribute = t.substr(0, opPos);
    while (!attribute.empty() && std::isspace((unsigned char)attribute.back())) {
        attribute.remove_suffix(1);
    }
    if (!geoParseAttribComponent(attribute, &compare->attribute, &compare->component)) {
        return fail();
    }
    std::string_view rest = t.substr(opPos);
    static const std::pair<std::string_view, GeoCompareOpEnum> kOps[] = {
        { "==", eGeoCompareEqual },
        { "!=", eGeoCompareNotEqual },
        { "<=", eGeoCompareLessEqual },
        { ">=", eGeoCompareGreaterEqual },
        { "=", eGeoCompareEqual },
        { "<", eGeoCompareLess },
        { ">", eGeoCompareGreater },
    };
    for (const auto& op : kOps) {
        if (rest.substr(0, op.first.size()) == op.first) {
            compare->op = op.second;
            rest.remove_prefix(op.first.size());
            while (!rest.empty() && std::isspace((unsigned char)rest.front())) {
                rest.remove_prefix(1);
            }
            while (!rest.empty() && std::isspace((unsigned char)rest.back())) {
                rest.remove_suffix(1);
            }
            if ((rest.size() >= 2) && ((rest.front() == '"') || (rest.front() == '\'')) && (rest.back() == rest.front())) {
                rest = rest.substr(1, rest.size() - 2);
            }
            compare->value = std::string(rest);

            return true;
        }
    }

    return fail();
}

std::string_view
geoGroupAttributeName(std::string_view attributeName)
{
    constexpr std::string_view prefix = "group_";
    if (attributeName.size() <= prefix.size() || attributeName.substr(0, prefix.size()) != prefix) {
        return std::string_view();
    }

    return attributeName.substr(prefix.size());
}

bool
geoEvalAttribCompare(const GeoAttribute& attribute,
                     std::size_t offset,
                     const GeoAttribCompare& compare)
{
    if (attribute.isArray() || attribute.storage() == eGeoStorageDict || compare.component < 0 || compare.component >= attribute.tupleSize()) {
        return false;
    }
    if (attribute.storage() == eGeoStorageString) {
        const std::string_view s = attribute.getString(offset, compare.component);
        if (compare.op == eGeoCompareEqual) {
            return geoGlobMatch(compare.value, s);
        }
        if (compare.op == eGeoCompareNotEqual) {
            return !geoGlobMatch(compare.value, s);
        }

        return compareValues<std::string_view>(s, compare.value, compare.op);
    }
    char* end = nullptr;
    const double value = std::strtod(compare.value.c_str(), &end);
    if (compare.value.empty() || end != compare.value.c_str() + compare.value.size()) {
        return false;
    }

    return compareValues<double>(numericComponent(attribute, offset, compare.component), value, compare.op);
}

bool
geoSelectElements(const GeoDetail& detail,
                  GeoAttribClassEnum cls,
                  std::string_view pattern,
                  GeoElementMask* mask,
                  std::string* error)
{
    const GeoIndexMap& map = detail.indexMap(cls);

    return selectPattern(
        std::size_t(map.offsetSize()),
        [&](GeoElementMask& out) { selectAllLive(map, out); },
        [&](std::string_view token, GeoElementMask& out, std::string* err) {
            return selectToken(detail, cls, token, out, err);
        },
        pattern,
        mask,
        error);
}

bool
geoSelectElementsInDomain(std::size_t count,
                          std::span<const GeoNamedElementGroup> namedGroups,
                          std::string_view pattern,
                          GeoElementMask* mask,
                          std::string* error,
                          bool allowAttributes)
{
    return selectPattern(
        count,
        [&](GeoElementMask& out) { std::fill(out.begin(), out.end(), char(1)); },
        [&](std::string_view token, GeoElementMask& out, std::string* err) {
            if (token.empty()) {
                return true;
            }
            if (token == "*") {
                std::fill(out.begin(), out.end(), char(1));

                return true;
            }
            if (token.front() == '@') {
                if (!allowAttributes) {
                    if (err) {
                        *err = "Attribute tests are not supported on USD prims";
                    }

                    return false;
                }

                return true;
            }
            if (std::isdigit((unsigned char)token.front())) {
                return selectNumbers(GeoIndex(count), nullptr, token, out, err);
            }
            for (const GeoNamedElementGroup& group : namedGroups) {
                if (!geoGlobMatch(token, group.name)) {
                    continue;
                }
                for (const std::int32_t element : group.elements) {
                    if ((element >= 0) && (std::size_t(element) < count)) {
                        out[std::size_t(element)] = 1;
                    }
                }
            }

            return true;
        },
        pattern,
        mask,
        error);
}

std::string
geoEncodePattern(const GeoDetail& detail,
                 GeoAttribClassEnum cls,
                 const GeoElementMask& mask,
                 bool emptyMeansEverything,
                 bool collapseFull)
{
    const GeoIndexMap& map = detail.indexMap(cls);
    std::vector<GeoIndex> numbers;
    map.forEachLiveRun([&](GeoIndex index, GeoOffset offset, GeoOffset count) {
        for (GeoOffset i = 0; i < count; ++i) {
            const std::size_t at = std::size_t(offset + i);
            if (at < mask.size() && mask[at]) {
                numbers.push_back(index + GeoIndex(i));
            }
        }
    });
    if (numbers.empty()) {
        return emptyMeansEverything ? std::string() : std::string("^*");
    }
    if (collapseFull && numbers.size() > 1 && GeoIndex(numbers.size()) == map.size()) {
        return "*";
    }
    std::string out;
    const std::size_t n = numbers.size();
    std::size_t i = 0;
    while (i < n) {
        std::size_t last = i;
        GeoIndex step = 0;
        if (i + 1 < n) {
            step = numbers[i + 1] - numbers[i];
            last = i + 1;
            while (last + 1 < n && numbers[last + 1] - numbers[last] == step) {
                ++last;
            }
        }
        if (!out.empty()) {
            out += ' ';
        }
        if (last - i + 1 >= 3) {
            out += std::to_string(numbers[i]) + '-' + std::to_string(numbers[last]);
            if (step != 1) {
                out += ':' + std::to_string(step);
            }
            i = last + 1;
        } else {
            out += std::to_string(numbers[i]);
            ++i;
        }
    }

    return out;
}

std::string
geoEncodeEdgePattern(const GeoDetail& detail,
                     std::span<const GeoEdge> edges,
                     bool emptyMeansEverything)
{
    const GeoIndexMap& points = detail.pointMap();
    std::vector<std::pair<GeoIndex, GeoIndex>> pairs;
    pairs.reserve(edges.size());
    for (const GeoEdge& e : edges) {
        if (e.p0 >= 0 && e.p1 >= 0 && points.isLive(e.p0) && points.isLive(e.p1) && e.p0 != e.p1) {
            pairs.emplace_back(points.indexFromOffset(e.p0), points.indexFromOffset(e.p1));
        }
    }
    std::sort(pairs.begin(), pairs.end());
    pairs.erase(std::unique(pairs.begin(), pairs.end()), pairs.end());
    if (pairs.empty()) {
        return emptyMeansEverything ? std::string() : std::string("^*");
    }

    // Each entry of a point's list is (neighbour, edge); the lists come out ascending because
    // the pairs are sorted and element numbers follow offset order.
    std::vector<std::vector<std::pair<GeoIndex, std::size_t>>> adjacency(std::size_t(points.size()));
    for (std::size_t e = 0; e < pairs.size(); ++e) {
        adjacency[std::size_t(pairs[e].first)].emplace_back(pairs[e].second, e);
        adjacency[std::size_t(pairs[e].second)].emplace_back(pairs[e].first, e);
    }
    std::vector<char> used(pairs.size(), 0);
    std::vector<std::size_t> cursor(adjacency.size(), 0);
    std::vector<std::size_t> remaining(adjacency.size(), 0);
    for (std::size_t v = 0; v < adjacency.size(); ++v) {
        remaining[v] = adjacency[v].size();
    }

    std::string out;
    auto walkFrom = [&](std::size_t start) {
        std::string path = "p" + std::to_string(start);
        std::size_t current = start;
        for (;;) {
            auto& list = adjacency[current];
            std::size_t& at = cursor[current];
            while (at < list.size() && used[list[at].second]) {
                ++at;
            }
            if (at == list.size()) {
                break;
            }
            used[list[at].second] = 1;
            --remaining[current];
            --remaining[std::size_t(list[at].first)];
            current = std::size_t(list[at].first);
            path += '-' + std::to_string(current);
        }
        if (!out.empty()) {
            out += ' ';
        }
        out += path;
    };
    // Starting at an odd-degree point first keeps the path count low: a walk from
    // one can only end at another, so loops are left for the pass that follows.
    for (int pass = 0; pass < 2; ++pass) {
        for (std::size_t v = 0; v < adjacency.size(); ++v) {
            while (remaining[v] > 0 && (pass == 1 || (remaining[v] & 1))) {
                walkFrom(v);
            }
        }
    }

    return out;
}

std::optional<GeoAttributeDesc>
geoPromotedDesc(const GeoAttributeDesc& a,
                const GeoAttributeDesc& b)
{
    if (a.isArray != b.isArray) {
        return std::nullopt;
    }
    if ((a.storage == eGeoStorageString) != (b.storage == eGeoStorageString) || (a.storage == eGeoStorageDict) != (b.storage == eGeoStorageDict)) {
        return std::nullopt;
    }
    GeoAttributeDesc out = a;
    out.tupleSize = std::max(a.tupleSize, b.tupleSize);
    if (out.typeInfo == eGeoTypeInfoNone) {
        out.typeInfo = b.typeInfo;
    }
    if (a.storage == eGeoStorageString || a.storage == eGeoStorageDict) {
        return out;
    }
    const bool wide = isWideStorage(a.storage) || isWideStorage(b.storage);
    if (isFloatStorage(a.storage) || isFloatStorage(b.storage)) {
        out.storage = wide ? eGeoStorageFloat64 : eGeoStorageFloat32;
    } else {
        out.storage = wide ? eGeoStorageInt64 : eGeoStorageInt32;
    }

    return out;
}

void
geoCopyAttributeElements(const GeoAttribute& src,
                         std::span<const std::size_t> srcOffsets,
                         GeoAttribute& dst,
                         std::span<const std::size_t> dstOffsets)
{
    const std::size_t n = std::min(srcOffsets.size(), dstOffsets.size());
    srcOffsets = srcOffsets.first(n);
    dstOffsets = dstOffsets.first(n);
    if (n == 0 || src.isArray() != dst.isArray()) {
        return;
    }
    const int srcTuple = src.tupleSize();
    const int dstTuple = dst.tupleSize();
    const int shared = std::min(srcTuple, dstTuple);
    const bool srcString = src.storage() == eGeoStorageString;
    if (srcString != (dst.storage() == eGeoStorageString)) {
        return;
    }
    const bool srcDict = src.storage() == eGeoStorageDict;
    if (srcDict != (dst.storage() == eGeoStorageDict)) {
        return;
    }

    if (srcDict) {
        if (src.isArray()) {
            std::vector<GeoDictConstPtr> in;
            std::vector<GeoDictConstPtr> out;
            for (std::size_t i = 0; i < n; ++i) {
                src.getDictArray(srcOffsets[i], in);
                const std::size_t tuples = in.size() / std::size_t(srcTuple);
                out.assign(tuples * std::size_t(dstTuple), GeoDict::emptyDict());
                for (std::size_t t = 0; t < tuples; ++t) {
                    for (int c = 0; c < shared; ++c) {
                        out[t * std::size_t(dstTuple) + std::size_t(c)] = in[t * std::size_t(srcTuple) + std::size_t(c)];
                    }
                }
                dst.setDictArray(dstOffsets[i], out);
            }

            return;
        }
        for (std::size_t i = 0; i < n; ++i) {
            for (int c = 0; c < shared; ++c) {
                dst.setDict(dstOffsets[i], src.getDict(srcOffsets[i], c), c);
            }
        }

        return;
    }

    if (srcString) {
        if (src.isArray()) {
            std::vector<std::string> in;
            std::vector<std::string> out;
            for (std::size_t i = 0; i < n; ++i) {
                src.getStringArray(srcOffsets[i], in);
                const std::size_t tuples = in.size() / std::size_t(srcTuple);
                out.assign(tuples * std::size_t(dstTuple), std::string());
                for (std::size_t t = 0; t < tuples; ++t) {
                    for (int c = 0; c < shared; ++c) {
                        out[t * std::size_t(dstTuple) + std::size_t(c)] = in[t * std::size_t(srcTuple) + std::size_t(c)];
                    }
                }
                dst.setStringArray(dstOffsets[i], out);
            }

            return;
        }
        for (std::size_t i = 0; i < n; ++i) {
            for (int c = 0; c < shared; ++c) {
                dst.setString(dstOffsets[i], src.getString(srcOffsets[i], c), c);
            }
        }

        return;
    }

    visitNumericStorage(src.storage(), [&](auto srcZero) {
        using S = decltype(srcZero);
        visitNumericStorage(dst.storage(), [&](auto dstZero) {
            using D = decltype(dstZero);
            if (src.isArray()) {
                std::vector<S> in;
                std::vector<D> out;
                for (std::size_t i = 0; i < n; ++i) {
                    src.template getArray<S>(srcOffsets[i], in);
                    const std::size_t tuples = in.size() / std::size_t(srcTuple);
                    out.assign(tuples * std::size_t(dstTuple), D(0));
                    for (std::size_t t = 0; t < tuples; ++t) {
                        for (int c = 0; c < shared; ++c) {
                            out[t * std::size_t(dstTuple) + std::size_t(c)] = static_cast<D>(in[t * std::size_t(srcTuple) + std::size_t(c)]);
                        }
                    }
                    dst.template setArray<D>(dstOffsets[i], std::span<const D>(out));
                }

                return;
            }
            std::vector<S> in(n * std::size_t(srcTuple));
            src.template copyDense<S>(srcOffsets, std::span<S>(in));
            if constexpr (std::is_same_v<S, D>) {
                if (srcTuple == dstTuple) {
                    dst.template scatterDense<D>(dstOffsets, std::span<const D>(in));

                    return;
                }
            }
            std::vector<D> out(n * std::size_t(dstTuple), D(0));
            for (std::size_t i = 0; i < n; ++i) {
                for (int c = 0; c < shared; ++c) {
                    out[i * std::size_t(dstTuple) + std::size_t(c)] = static_cast<D>(in[i * std::size_t(srcTuple) + std::size_t(c)]);
                }
            }
            dst.template scatterDense<D>(dstOffsets, std::span<const D>(out));
        });
    });
}

GeoAttribute&
geoConformAttribute(GeoDetailBuilder& builder,
                    GeoAttribClassEnum cls,
                    const GeoAttributeDesc& desc)
{
    const GeoAttribute* existing = builder.detail().findAttribute(cls, desc.name);
    if (!existing || existing->desc() == desc) {
        return builder.addAttribute(cls, desc);
    }
    const GeoAttribute old = *existing;
    GeoAttribute& conformed = builder.addAttribute(cls, desc);
    if (cls == eGeoAttribClassDetail) {
        const std::size_t zero = 0;
        geoCopyAttributeElements(old, std::span<const std::size_t>(&zero, 1), conformed, std::span<const std::size_t>(&zero, 1));
    } else {
        const std::vector<std::size_t> live = geoLiveOffsets(builder.detail().indexMap(cls));
        geoCopyAttributeElements(old, live, conformed, live);
    }

    return conformed;
}

void
geoFillWithDefaultOf(const GeoAttribute& src,
                     GeoAttribute& dst,
                     std::size_t begin,
                     std::size_t end)
{
    if (begin >= end || src.isArray() || dst.isArray()) {
        return;
    }
    const int srcTuple = src.tupleSize();
    const int dstTuple = dst.tupleSize();
    visitNumericStorage(src.storage(), [&](auto srcZero) {
        using S = decltype(srcZero);
        std::array<S, GeoAttribute::kMaxTupleSize> in {};
        src.template getDefault<S>(std::span<S>(in.data(), std::size_t(srcTuple)));
        visitNumericStorage(dst.storage(), [&](auto dstZero) {
            using D = decltype(dstZero);
            std::array<D, GeoAttribute::kMaxTupleSize> out {};
            for (int c = 0; c < std::min(srcTuple, dstTuple); ++c) {
                out[std::size_t(c)] = static_cast<D>(in[std::size_t(c)]);
            }
            dst.template fill<D>(begin, end, std::span<const D>(out.data(), std::size_t(dstTuple)));
        });
    });
}

void
geoAdoptDefault(const GeoAttribute& src,
                GeoAttribute& dst)
{
    if (dst.size() != 0) {
        geoFillWithDefaultOf(src, dst, 0, dst.size());

        return;
    }
    if (src.isArray() || dst.isArray()) {
        return;
    }
    const int srcTuple = src.tupleSize();
    const int dstTuple = dst.tupleSize();
    visitNumericStorage(src.storage(), [&](auto srcZero) {
        using S = decltype(srcZero);
        std::array<S, GeoAttribute::kMaxTupleSize> in {};
        src.template getDefault<S>(std::span<S>(in.data(), std::size_t(srcTuple)));
        visitNumericStorage(dst.storage(), [&](auto dstZero) {
            using D = decltype(dstZero);
            std::array<D, GeoAttribute::kMaxTupleSize> out {};
            for (int c = 0; c < std::min(srcTuple, dstTuple); ++c) {
                out[std::size_t(c)] = static_cast<D>(in[std::size_t(c)]);
            }
            dst.template setDefault<D>(std::span<const D>(out.data(), std::size_t(dstTuple)));
        });
    });
}

const char*
geoKindOf(const GeoAttributeDesc& desc)
{
    switch (desc.storage) {
    case eGeoStorageString:
        return desc.isArray ? "a text array" : "text";
    case eGeoStorageDict:
        return desc.isArray ? "a dict array" : "a dict";
    case eGeoStorageInt32:
    case eGeoStorageInt64:
    case eGeoStorageFloat32:
    case eGeoStorageFloat64:
        break;
    }

    return desc.isArray ? "a numeric array" : "numeric";
}

void
geoCopyElements(GeoDetailBuilder& builder,
                const GeoDetail& source,
                GeoAttribClassEnum cls,
                std::span<const std::pair<GeoOffset, GeoOffset>> pairs)
{
    if (pairs.empty()) {
        return;
    }
    for (std::size_t i = 0; i < source.attributeCount(cls); ++i) {
        const GeoAttribute& from = source.attribute(cls, i);
        GeoAttribute* to = (cls == eGeoAttribClassPoint && from.name() == GeoDetail::kPositionName)
            ? &builder.positionForWriting()
            : builder.attributeForWriting(cls, from.name());
        if (!to) {
            continue;
        }
        for (const auto& [destination, element] : pairs) {
            geoCopyElement(*to, std::size_t(destination), from, std::size_t(element));
        }
    }
    for (const std::string& name : source.groupNames(cls)) {
        const GeoElementGroup* from = source.findGroup(cls, name);
        GeoElementGroup* to = builder.groupForWriting(cls, name);
        if (!from || !to) {
            continue;
        }
        for (const auto& [destination, element] : pairs) {
            const bool member = from->contains(element);
            if (to->contains(destination) != member) {
                to->set(destination, member);
            }
        }
    }
}

void
geoCarryMix(const GeoAttributePairs& pairs,
            std::size_t destination,
            const GeoElementMix& mix)
{
    for (const auto& [src, dst] : pairs) {
        if (mix.a == mix.b || mix.t <= 0.) {
            geoCopyElement(*dst, destination, *src, std::size_t(mix.a));
        } else if (mix.t >= 1.) {
            geoCopyElement(*dst, destination, *src, std::size_t(mix.b));
        } else {
            const GeoOffset offsets[2] = { mix.a, mix.b };
            const double weights[2] = { 1. - mix.t, mix.t };
            geoBlendElement(*dst, destination, *src, offsets, weights);
        }
    }
}

GeoMatrix4
geoComposeTransform(const std::array<double, 3>& translate,
                    const std::array<double, 3>& rotateDegrees,
                    const std::array<double, 3>& scale,
                    const std::array<double, 3>& pivot,
                    GeoRotateOrderEnum order)
{
    static const int kAxes[6][3] = {
        { 0, 1, 2 },
        { 0, 2, 1 },
        { 1, 0, 2 },
        { 1, 2, 0 },
        { 2, 0, 1 },
        { 2, 1, 0 },
    };
    const int o = (order >= eGeoRotateOrderXYZ && order <= eGeoRotateOrderZYX) ? int(order) : 0;
    GeoMatrix4 rotation = geoMatrixIdentity();
    for (int i = 0; i < 3; ++i) {
        const int axis = kAxes[o][i];
        rotation = geoMatrixMultiply(axisRotation(axis, rotateDegrees[std::size_t(axis)]), rotation);
    }
    GeoMatrix4 scaling = geoMatrixIdentity();
    scaling[0] = scale[0];
    scaling[5] = scale[1];
    scaling[10] = scale[2];

    GeoMatrix4 m = translation(translate[0], translate[1], translate[2]);
    m = geoMatrixMultiply(m, translation(pivot[0], pivot[1], pivot[2]));
    m = geoMatrixMultiply(m, rotation);
    m = geoMatrixMultiply(m, scaling);

    return geoMatrixMultiply(m, translation(-pivot[0], -pivot[1], -pivot[2]));
}

namespace {
GeoMatrix4
orderedRotation(const std::array<double, 3>& degrees,
                GeoRotateOrderEnum order)
{
    static const int kAxes[6][3] = {
        { 0, 1, 2 },
        { 0, 2, 1 },
        { 1, 0, 2 },
        { 1, 2, 0 },
        { 2, 0, 1 },
        { 2, 1, 0 },
    };
    const int o = (order >= eGeoRotateOrderXYZ && order <= eGeoRotateOrderZYX) ? int(order) : 0;
    GeoMatrix4 rotation = geoMatrixIdentity();
    for (int i = 0; i < 3; ++i) {
        const int axis = kAxes[o][i];
        rotation = geoMatrixMultiply(axisRotation(axis, degrees[std::size_t(axis)]), rotation);
    }

    return rotation;
}
} // anonymous namespace

GeoMatrix4
geoComposeTransform(const std::array<double, 3>& translate,
                    const std::array<double, 3>& rotateDegrees,
                    const std::array<double, 3>& scale,
                    const std::array<double, 3>& shear,
                    const std::array<double, 3>& pivot,
                    const std::array<double, 3>& pivotRotateDegrees,
                    GeoTransformOrderEnum transformOrder,
                    GeoRotateOrderEnum rotateOrder)
{
    GeoMatrix4 scaling = geoMatrixIdentity();
    scaling[0] = scale[0];
    scaling[5] = scale[1];
    scaling[10] = scale[2];
    GeoMatrix4 shearing = geoMatrixIdentity();
    shearing[1] = shear[0];
    shearing[2] = shear[1];
    shearing[6] = shear[2];
    const GeoMatrix4 steps[3] = {
        geoMatrixMultiply(shearing, scaling),
        orderedRotation(rotateDegrees, rotateOrder),
        translation(translate[0], translate[1], translate[2]),
    };
    // Indices into steps, first applied first.
    static const int kOrders[6][3] = {
        { 0, 1, 2 },
        { 0, 2, 1 },
        { 1, 0, 2 },
        { 1, 2, 0 },
        { 2, 0, 1 },
        { 2, 1, 0 },
    };
    const int o = (transformOrder >= eGeoTransformOrderSRT && transformOrder <= eGeoTransformOrderTRS) ? int(transformOrder) : 0;
    GeoMatrix4 local = geoMatrixIdentity();
    for (int i = 0; i < 3; ++i) {
        local = geoMatrixMultiply(steps[kOrders[o][i]], local);
    }

    const GeoMatrix4 pivotRotation = orderedRotation(pivotRotateDegrees, rotateOrder);
    GeoMatrix4 pivotInverseRotation = pivotRotation;
    for (int r = 0; r < 3; ++r) {
        for (int c = 0; c < 3; ++c) {
            pivotInverseRotation[r * 4 + c] = pivotRotation[c * 4 + r];
        }
    }
    GeoMatrix4 m = translation(pivot[0], pivot[1], pivot[2]);
    m = geoMatrixMultiply(m, pivotRotation);
    m = geoMatrixMultiply(m, local);
    m = geoMatrixMultiply(m, pivotInverseRotation);

    return geoMatrixMultiply(m, translation(-pivot[0], -pivot[1], -pivot[2]));
}

std::set<GeoEdge>
geoAllEdges(const GeoDetail& detail)
{
    std::set<GeoEdge> edges;
    geoForEachEdge(detail, [&](const GeoEdge& e, GeoOffset /*prim*/) {
        edges.insert(e);
    });

    return edges;
}

void
geoRemapEdgeGroups(GeoDetailBuilder& builder,
                   const GeoDetail& source,
                   const std::vector<char>& replacedPoints,
                   std::span<const std::pair<GeoEdge, GeoEdge>> lineage)
{
    const std::vector<std::string> names = source.edgeGroupNames();
    if (names.empty()) {
        return;
    }
    std::vector<GeoEdge> live;
    geoForEachEdge(builder.detail(), [&live](const GeoEdge& e, GeoOffset /*prim*/) {
        live.push_back(e);
    });
    std::sort(live.begin(), live.end());
    live.erase(std::unique(live.begin(), live.end()), live.end());
    auto isLive = [&live](const GeoEdge& e) {
        return std::binary_search(live.begin(), live.end(), e);
    };
    auto replaced = [&replacedPoints](GeoOffset p) {
        return p >= 0 && std::size_t(p) < replacedPoints.size() && replacedPoints[std::size_t(p)] != 0;
    };
    std::vector<GeoEdge> members;
    for (const std::string& name : names) {
        const GeoEdgeGroup* from = source.findEdgeGroup(name);
        GeoEdgeGroup* to = builder.edgeGroupForWriting(name);
        if (!from || !to) {
            continue;
        }
        members.clear();
        bool changed = false;
        for (const GeoEdge& e : to->edges()) {
            if (replaced(e.p0) && replaced(e.p1) && !isLive(e)) {
                changed = true;
            } else {
                members.push_back(e);
            }
        }
        for (const std::pair<GeoEdge, GeoEdge>& step : lineage) {
            if (from->contains(step.first.p0, step.first.p1) && isLive(step.second)) {
                members.push_back(step.second);
                changed = true;
            }
        }
        if (changed) {
            to->clear();
            to->add(std::span<const GeoEdge>(members));
        }
    }
}

namespace {

bool
parsePointPath(const GeoDetail& detail,
               std::string_view token,
               std::set<GeoEdge>* out)
{
    std::vector<GeoOffset> path;
    std::size_t pos = 1;
    while (pos <= token.size()) {
        const std::size_t start = pos;
        GeoIndex value = 0;
        while (pos < token.size() && std::isdigit((unsigned char)token[pos])) {
            value = value * 10 + GeoIndex(token[pos] - '0');
            ++pos;
        }
        if (pos == start) {
            return false;
        }
        path.push_back(value < detail.pointCount() ? detail.pointMap().offsetFromIndex(value) : GeoOffset(-1));
        if (pos == token.size()) {
            break;
        }
        if (token[pos] != '-') {
            return false;
        }
        ++pos;
    }
    if (path.size() < 2) {
        return false;
    }
    for (std::size_t i = 0; i + 1 < path.size(); ++i) {
        if (path[i] >= 0 && path[i + 1] >= 0 && path[i] != path[i + 1]) {
            out->insert(GeoEdge(path[i], path[i + 1]));
        }
    }

    return true;
}

} // anonymous namespace

bool
geoSelectEdges(const GeoDetail& detail,
               const std::string& pattern,
               std::set<GeoEdge>* edges,
               std::string* error)
{
    const std::vector<std::string_view> tokens = geoSplitPattern(pattern);
    edges->clear();
    // Only "*", "!" and "@" terms need every edge, and a point path just a membership test, so
    // the sorted list is built on first use rather than for each pattern.
    std::vector<GeoEdge> all;
    bool haveAll = false;
    const auto allEdges = [&]() -> const std::vector<GeoEdge>& {
        if (!haveAll) {
            geoForEachEdge(detail, [&](const GeoEdge& e, GeoOffset /*prim*/) {
                all.push_back(e);
            });
            std::sort(all.begin(), all.end());
            all.erase(std::unique(all.begin(), all.end()), all.end());
            haveAll = true;
        }

        return all;
    };
    if (tokens.empty()) {
        const std::vector<GeoEdge>& every = allEdges();
        edges->insert(every.begin(), every.end());

        return true;
    }
    for (std::string_view token : tokens) {
        const bool remove = token.front() == '^';
        if (remove) {
            token.remove_prefix(1);
        }
        const bool negate = !token.empty() && token.front() == '!';
        if (negate) {
            token.remove_prefix(1);
        }
        std::set<GeoEdge> hit;
        if (token.empty()) {
            continue;
        } else if (token == "*") {
            const std::vector<GeoEdge>& every = allEdges();
            hit.insert(every.begin(), every.end());
        } else if (token.front() == '@') {
            GeoAttribCompare compare;
            if (!geoParseAttribCompare(token, &compare, error)) {
                return false;
            }
            if (const GeoAttribute* a = detail.findAttribute(eGeoAttribClassPoint, compare.attribute)) {
                for (const GeoEdge& e : allEdges()) {
                    if (geoEvalAttribCompare(*a, std::size_t(e.p0), compare) && geoEvalAttribCompare(*a, std::size_t(e.p1), compare)) {
                        hit.insert(e);
                    }
                }
            }
        } else if (token.size() > 1 && token.front() == 'p' && std::isdigit((unsigned char)token[1])) {
            std::set<GeoEdge> candidates;
            if (!parsePointPath(detail, token, &candidates)) {
                if (error) {
                    *error = "malformed point path \"" + std::string(token) + "\"";
                }

                return false;
            }
            // A path names point pairs, and only those that are edges of the detail are selected.
            if (!candidates.empty()) {
                if (haveAll) {
                    for (const GeoEdge& e : candidates) {
                        if (std::binary_search(all.begin(), all.end(), e)) {
                            hit.insert(e);
                        }
                    }
                } else {
                    geoForEachEdge(detail, [&](const GeoEdge& e, GeoOffset /*prim*/) {
                        if (candidates.count(e)) {
                            hit.insert(e);
                        }
                    });
                }
            }
        } else if (std::isdigit((unsigned char)token.front())) {
            if (error) {
                *error = "edges are named by point paths such as p0-1, not by numbers: \"" + std::string(token) + "\"";
            }

            return false;
        } else {
            for (const std::string& name : detail.edgeGroupNames()) {
                if (!geoGlobMatch(token, name)) {
                    continue;
                }
                if (const GeoEdgeGroup* group = detail.findEdgeGroup(name)) {
                    for (const GeoEdge& e : group->edges()) {
                        if (detail.pointMap().isLive(e.p0) && detail.pointMap().isLive(e.p1)) {
                            hit.insert(e);
                        }
                    }
                }
            }
        }
        if (negate) {
            std::set<GeoEdge> complement;
            std::set_difference(allEdges().begin(), allEdges().end(), hit.begin(), hit.end(), std::inserter(complement, complement.end()));
            hit.swap(complement);
        }
        for (const GeoEdge& e : hit) {
            if (remove) {
                edges->erase(e);
            } else {
                edges->insert(e);
            }
        }
    }

    return true;
}

namespace {

struct GuessTerm {
    bool classified = false;
    GeoGroupTypeEnum type = eGeoGroupTypePoints;
};

GuessTerm
classifyTerm(const GeoDetail& detail,
             std::string_view token)
{
    GuessTerm term;
    if (token.empty() || token == "*") {
        return term;
    }
    const auto set = [&](GeoGroupTypeEnum type) {
        term.classified = true;
        term.type = type;
    };
    if (token.front() == '@') {
        GeoAttribCompare compare;
        std::string ignored;
        if (!geoParseAttribCompare(token, &compare, &ignored)) {
            return term;
        }
        const std::string_view group = geoGroupAttributeName(compare.attribute);
        if (detail.findAttribute(eGeoAttribClassPrimitive, compare.attribute)) {
            set(eGeoGroupTypePrimitives);
        } else if (detail.findAttribute(eGeoAttribClassPoint, compare.attribute)) {
            set(eGeoGroupTypePoints);
        } else if (!group.empty() && detail.findGroup(eGeoAttribClassPrimitive, group)) {
            set(eGeoGroupTypePrimitives);
        } else if (!group.empty() && detail.findGroup(eGeoAttribClassPoint, group)) {
            set(eGeoGroupTypePoints);
        }

        return term;
    }
    if (token.size() > 1 && token.front() == 'p' && std::isdigit((unsigned char)token[1])) {
        set(eGeoGroupTypeEdges);

        return term;
    }
    if (std::isdigit((unsigned char)token.front())) {
        return term;
    }
    const auto matches = [&](const std::vector<std::string>& names) {
        return std::any_of(names.begin(), names.end(), [&](const std::string& n) {
            return geoGlobMatch(token, n);
        });
    };
    if (matches(detail.groupNames(eGeoAttribClassPrimitive))) {
        set(eGeoGroupTypePrimitives);
    } else if (matches(detail.groupNames(eGeoAttribClassPoint))) {
        set(eGeoGroupTypePoints);
    } else if (matches(detail.edgeGroupNames())) {
        set(eGeoGroupTypeEdges);
    }

    return term;
}

const char*
groupTypeName(GeoGroupTypeEnum type)
{
    switch (type) {
    case eGeoGroupTypePoints:
        return "points";
    case eGeoGroupTypePrimitives:
        return "primitives";
    case eGeoGroupTypeEdges:
        return "edges";
    case eGeoGroupTypeGuess:
        break;
    }

    return "guess";
}

} // anonymous namespace

bool
geoGuessGroupType(const GeoDetail& detail,
                  std::string_view pattern,
                  std::span<const GeoGroupTypeEnum> allowed,
                  GeoGroupTypeEnum fallback,
                  GeoGroupTypeEnum* type,
                  std::string* error)
{
    const auto isAllowed = [&](GeoGroupTypeEnum t) {
        return std::find(allowed.begin(), allowed.end(), t) != allowed.end();
    };
    bool found = false;
    GeoGroupTypeEnum resolved = fallback;
    std::string firstTerm;
    for (std::string_view token : geoSplitPattern(pattern)) {
        std::string_view bare = token;
        if (!bare.empty() && bare.front() == '^') {
            bare.remove_prefix(1);
        }
        if (!bare.empty() && bare.front() == '!') {
            bare.remove_prefix(1);
        }
        const GuessTerm term = classifyTerm(detail, bare);
        if (!term.classified) {
            continue;
        }
        if (!isAllowed(term.type)) {
            if (error) {
                *error = "\"" + std::string(token) + "\" selects " + groupTypeName(term.type) + ", which this node does not take";
            }

            return false;
        }
        if (!found) {
            found = true;
            resolved = term.type;
            firstTerm = std::string(token);
        } else if (term.type != resolved) {
            if (error) {
                *error = "the group mixes " + std::string(groupTypeName(resolved)) + " (\"" + firstTerm + "\") and " + groupTypeName(term.type) + " (\"" + std::string(token) + "\"); set the group type instead of guessing";
            }

            return false;
        }
    }
    if (!found && !isAllowed(fallback) && !allowed.empty()) {
        resolved = allowed.front();
    }
    *type = resolved;

    return true;
}

namespace {

constexpr std::string_view kEncodedNamePrefix = "xn__";

bool
isNameStart(unsigned char c)
{
    return std::isalpha(c) || c == '_';
}

bool
isNameChar(unsigned char c)
{
    return std::isalnum(c) || c == '_';
}

bool
isValidName(std::string_view s)
{
    if (s.empty() || !isNameStart((unsigned char)s[0])) {
        return false;
    }
    for (const char c : s) {
        if (!isNameChar((unsigned char)c) || (unsigned char)c >= 128) {
            return false;
        }
    }

    return true;
}

bool
isBasicCodePoint(std::uint32_t c)
{
    return c < 128 && isNameChar((unsigned char)c);
}

std::vector<std::uint32_t>
utf8ToCodePoints(std::string_view s)
{
    std::vector<std::uint32_t> out;
    for (std::size_t i = 0; i < s.size();) {
        const unsigned char c = (unsigned char)s[i];
        std::size_t len = 1;
        std::uint32_t cp = c;
        if (c >= 0xF0 && c < 0xF8) {
            len = 4;
            cp = c & 0x07;
        } else if (c >= 0xE0) {
            len = 3;
            cp = c & 0x0F;
        } else if (c >= 0xC0) {
            len = 2;
            cp = c & 0x1F;
        }
        bool ok = c < 0xF8 && (c < 0x80 || c >= 0xC0) && i + len <= s.size();
        for (std::size_t k = 1; ok && k < len; ++k) {
            const unsigned char cc = (unsigned char)s[i + k];
            ok = (cc & 0xC0) == 0x80;
            cp = (cp << 6) | (cc & 0x3F);
        }
        if (!ok || cp > 0x10FFFF) {
            cp = 0xFFFD;
            len = 1;
        }
        out.push_back(cp == 0 ? 0xFFFD : cp);
        i += len;
    }

    return out;
}

void
appendUtf8(std::string& out, std::uint32_t cp)
{
    if (cp < 0x80) {
        out += char(cp);
    } else if (cp < 0x800) {
        out += char(0xC0 | (cp >> 6));
        out += char(0x80 | (cp & 0x3F));
    } else if (cp < 0x10000) {
        out += char(0xE0 | (cp >> 12));
        out += char(0x80 | ((cp >> 6) & 0x3F));
        out += char(0x80 | (cp & 0x3F));
    } else {
        out += char(0xF0 | (cp >> 18));
        out += char(0x80 | ((cp >> 12) & 0x3F));
        out += char(0x80 | ((cp >> 6) & 0x3F));
        out += char(0x80 | (cp & 0x3F));
    }
}

// RFC 3492 constants; the first code point is 1 because names cannot hold a NUL.
constexpr std::uint32_t kPunyBase = 36;
constexpr std::uint32_t kPunyTMin = 1;
constexpr std::uint32_t kPunyTMax = 26;
constexpr std::uint32_t kPunySkew = 38;
constexpr std::uint32_t kPunyDamp = 700;
constexpr std::uint32_t kPunyInitialBias = 72;
constexpr std::uint32_t kPunyInitialN = 1;

std::uint32_t
punyAdapt(std::uint64_t delta,
          std::uint32_t numPoints,
          bool first)
{
    delta = first ? delta / kPunyDamp : delta / 2;
    delta += delta / numPoints;
    std::uint32_t k = 0;
    while (delta > ((kPunyBase - kPunyTMin) * kPunyTMax) / 2) {
        delta /= kPunyBase - kPunyTMin;
        k += kPunyBase;
    }

    return k + std::uint32_t(((kPunyBase - kPunyTMin + 1) * delta) / (delta + kPunySkew));
}

std::uint32_t
punyThreshold(std::uint32_t k,
              std::uint32_t bias)
{
    return k <= bias ? kPunyTMin : (k >= bias + kPunyTMax ? kPunyTMax : k - bias);
}

char
punyDigit(std::uint32_t d)
{
    return d < 26 ? char('a' + d) : char('0' + (d - 26));
}

int
punyDigitValue(char c)
{
    if (c >= 'a' && c <= 'z') {
        return c - 'a';
    }
    if (c >= 'A' && c <= 'Z') {
        return c - 'A';
    }
    if (c >= '0' && c <= '9') {
        return c - '0' + 26;
    }

    return -1;
}

std::string
punyEncode(const std::vector<std::uint32_t>& cps)
{
    std::string out;
    std::uint32_t basic = 0;
    for (const std::uint32_t c : cps) {
        if (isBasicCodePoint(c)) {
            out += char(c);
            ++basic;
        }
    }
    if (basic > 0) {
        out += '_';
    }
    std::uint32_t n = kPunyInitialN;
    std::uint64_t delta = 0;
    std::uint32_t bias = kPunyInitialBias;
    std::uint32_t handled = basic;
    while (handled < cps.size()) {
        std::uint32_t m = 0xFFFFFFFFu;
        for (const std::uint32_t c : cps) {
            if (!isBasicCodePoint(c) && c >= n && c < m) {
                m = c;
            }
        }
        delta += std::uint64_t(m - n) * (handled + 1);
        n = m;
        for (const std::uint32_t c : cps) {
            if (isBasicCodePoint(c) || c < n) {
                ++delta;
            } else if (c == n) {
                std::uint64_t q = delta;
                for (std::uint32_t k = kPunyBase;; k += kPunyBase) {
                    const std::uint32_t t = punyThreshold(k, bias);
                    if (q < t) {
                        break;
                    }
                    out += punyDigit(std::uint32_t(t + (q - t) % (kPunyBase - t)));
                    q = (q - t) / (kPunyBase - t);
                }
                out += punyDigit(std::uint32_t(q));
                bias = punyAdapt(delta, handled + 1, handled == basic);
                delta = 0;
                ++handled;
            }
        }
        ++delta;
        ++n;
    }

    return out;
}

bool
punyDecode(std::string_view s,
           std::vector<std::uint32_t>* cps)
{
    cps->clear();
    const std::size_t delimiter = s.rfind('_');
    std::size_t pos = 0;
    if (delimiter != std::string_view::npos) {
        for (std::size_t i = 0; i < delimiter; ++i) {
            cps->push_back((unsigned char)s[i]);
        }
        pos = delimiter + 1;
    }
    std::uint32_t n = kPunyInitialN;
    std::uint64_t i = 0;
    std::uint32_t bias = kPunyInitialBias;
    while (pos < s.size()) {
        const std::uint64_t oldi = i;
        std::uint64_t w = 1;
        for (std::uint32_t k = kPunyBase;; k += kPunyBase) {
            if (pos >= s.size()) {
                return false;
            }
            const int digit = punyDigitValue(s[pos++]);
            if (digit < 0) {
                return false;
            }
            i += std::uint64_t(digit) * w;
            const std::uint32_t t = punyThreshold(k, bias);
            if (std::uint32_t(digit) < t) {
                break;
            }
            w *= kPunyBase - t;
            if (w > (std::uint64_t(1) << 40) || i > (std::uint64_t(1) << 40)) {
                return false;
            }
        }
        const std::uint32_t outLen = std::uint32_t(cps->size()) + 1;
        bias = punyAdapt(i - oldi, outLen, oldi == 0);
        const std::uint64_t nextN = n + i / outLen;
        if (nextN == 0 || nextN > 0x10FFFF) {
            return false;
        }
        n = std::uint32_t(nextN);
        i %= outLen;
        cps->insert(cps->begin() + std::ptrdiff_t(i), n);
        ++i;
    }

    return true;
}
} // anonymous namespace

bool
geoIsValidAttribName(std::string_view name)
{
    return isValidName(name);
}

std::string
geoEncodeAttribName(std::string_view name)
{
    if (isValidName(name)) {
        if (name.substr(0, kEncodedNamePrefix.size()) == kEncodedNamePrefix) {
            return std::string(kEncodedNamePrefix) + std::string(name);
        }

        return std::string(name);
    }

    return std::string(kEncodedNamePrefix) + punyEncode(utf8ToCodePoints(name));
}

std::string
geoDecodeAttribName(std::string_view name)
{
    if (name.substr(0, kEncodedNamePrefix.size()) != kEncodedNamePrefix) {
        return std::string(name);
    }
    const std::string_view rest = name.substr(kEncodedNamePrefix.size());
    if (isValidName(rest) && rest.substr(0, kEncodedNamePrefix.size()) == kEncodedNamePrefix) {
        return std::string(rest);
    }
    std::vector<std::uint32_t> cps;
    if (!punyDecode(rest, &cps)) {
        return std::string(name);
    }
    std::string out;
    for (const std::uint32_t c : cps) {
        appendUtf8(out, c);
    }

    return out;
}

namespace {

struct GeoBlendList {
    std::vector<std::size_t> dst;
    std::vector<std::size_t> a;
    std::vector<std::size_t> b;
    std::vector<double> t;

    void add(std::size_t d,
             std::size_t from,
             std::size_t to,
             double weight)
    {
        dst.push_back(d);
        a.push_back(from);
        b.push_back(to);
        t.push_back(weight);
    }
};

template <typename T>
void
lerpElements(const GeoAttribute& src,
             GeoAttribute& dst,
             const GeoBlendList& blends)
{
    const std::size_t n = std::size_t(src.tupleSize());
    std::array<T, GeoAttribute::kMaxTupleSize> va;
    std::array<T, GeoAttribute::kMaxTupleSize> vb;
    std::array<T, GeoAttribute::kMaxTupleSize> out;
    for (std::size_t i = 0; i < blends.dst.size(); ++i) {
        src.getTuple<T>(blends.a[i], std::span<T>(va.data(), n));
        src.getTuple<T>(blends.b[i], std::span<T>(vb.data(), n));
        for (std::size_t c = 0; c < n; ++c) {
            out[c] = T(double(va[c]) * (1. - blends.t[i]) + double(vb[c]) * blends.t[i]);
        }
        dst.setTuple<T>(blends.dst[i], std::span<const T>(out.data(), n));
    }
}

bool
isCurveIntrinsic(GeoAttribClassEnum cls,
                 const std::string& name)
{
    return cls == eGeoAttribClassPrimitive && (name == kGeoBezierOrderAttr || name == kGeoBezierClosedAttr);
}

void
applyBlends(const GeoDetail& source,
            GeoDetailBuilder& builder,
            GeoAttribClassEnum cls,
            const GeoBlendList& blends)
{
    if (blends.dst.empty()) {
        return;
    }
    for (std::size_t i = 0; i < source.attributeCount(cls); ++i) {
        const GeoAttribute& src = source.attribute(cls, i);
        if ((cls == eGeoAttribClassPoint && src.name() == GeoDetail::kPositionName) || isCurveIntrinsic(cls, src.name())) {
            continue;
        }
        GeoAttribute* dst = builder.attributeForWriting(cls, src.name());
        if (!dst) {
            continue;
        }
        if (!src.isArray() && src.storage() == eGeoStorageFloat32) {
            lerpElements<float>(src, *dst, blends);
        } else if (!src.isArray() && src.storage() == eGeoStorageFloat64) {
            lerpElements<double>(src, *dst, blends);
        } else {
            std::vector<std::size_t> nearest(blends.dst.size());
            for (std::size_t k = 0; k < nearest.size(); ++k) {
                nearest[k] = blends.t[k] < 0.5 ? blends.a[k] : blends.b[k];
            }
            geoCopyAttributeElements(src, nearest, *dst, blends.dst);
        }
    }
}

bool
isSelectedPrimitive(const GeoElementMask* selected,
                    GeoOffset prim)
{
    return !selected || (std::size_t(prim) < selected->size() && (*selected)[std::size_t(prim)]);
}

std::vector<GeoOffset>
selectedPrimitivesOfType(const GeoDetail& detail,
                         GeoPrimitiveTypeEnum type,
                         const GeoElementMask* selected,
                         GeoOffset minVertices)
{
    std::vector<GeoOffset> out;
    detail.primitiveMap().forEachLive([&](GeoIndex /*index*/, GeoOffset prim) {
        if (detail.primitiveType(prim) == type && isSelectedPrimitive(selected, prim) && detail.primitiveVertices(prim).count >= minVertices) {
            out.push_back(prim);
        }
    });

    return out;
}

void
dropCurveIntrinsicsIfUnused(GeoDetailBuilder& builder)
{
    bool any = false;
    const GeoDetail& detail = builder.detail();
    detail.primitiveMap().forEachLive([&](GeoIndex /*index*/, GeoOffset prim) {
        any = any || detail.primitiveType(prim) == eGeoPrimitiveBezierCurve;
    });
    if (!any) {
        builder.removeAttribute(eGeoAttribClassPrimitive, kGeoBezierOrderAttr);
        builder.removeAttribute(eGeoAttribClassPrimitive, kGeoBezierClosedAttr);
    }
}

struct CurveSample {
    std::array<double, 3> position;
    std::size_t controlA;
    std::size_t controlB;
    double t;
};

std::int32_t
segmentsForSpan(const GeoBezierCurve& curve,
                std::int32_t span,
                const GeoCurveSampling& sampling)
{
    if (sampling.mode == eGeoCurveSamplingSegmentsPerSpan) {
        return sampling.segmentsPerSpan;
    }
    const double steps = std::ceil(curve.spanLength(span) / sampling.segmentLength);
    if (steps > double(1 << 28)) {
        throw std::invalid_argument("The segment length is too small for the curve");
    }

    return std::max<std::int32_t>(1, std::int32_t(steps));
}
} // anonymous namespace

std::size_t
geoBezierToPolylines(GeoDetailBuilder& builder,
                     const GeoElementMask* selected,
                     const GeoCurveSampling& sampling)
{
    if (sampling.mode == eGeoCurveSamplingSegmentsPerSpan ? sampling.segmentsPerSpan < 1 : !(sampling.segmentLength > 0.)) {
        throw std::invalid_argument("The curve sampling must be positive");
    }
    const GeoDetail source = builder.detail();
    const std::vector<GeoOffset> curves = selectedPrimitivesOfType(source, eGeoPrimitiveBezierCurve, selected, 0);
    if (curves.empty()) {
        return 0;
    }

    std::vector<std::vector<CurveSample>> samples(curves.size());
    std::vector<std::int32_t> counts(curves.size());
    std::size_t newPoints = 0;
    for (std::size_t c = 0; c < curves.size(); ++c) {
        const GeoBezierCurve curve(source, curves[c]);
        const std::size_t controls = curve.controlPoints().size();
        const std::size_t step = std::size_t(curve.order() - 1);
        const auto controlB = [&](std::int32_t span) {
            return curve.closed() ? (std::size_t(span) + 1) * step % controls : (std::size_t(span) + 1) * step;
        };
        for (std::int32_t span = 0; span < curve.spanCount(); ++span) {
            const std::int32_t segments = segmentsForSpan(curve, span, sampling);
            for (std::int32_t k = 0; k < segments; ++k) {
                const double t = double(k) / double(segments);
                samples[c].push_back({ curve.position(double(span) + t), std::size_t(span) * step, controlB(span), t });
            }
        }
        const std::int32_t last = curve.spanCount() - 1;
        samples[c].push_back({ curve.position(double(curve.spanCount())), std::size_t(last) * step, controlB(last), 1. });
        counts[c] = std::int32_t(samples[c].size());
        newPoints += samples[c].size() - (curve.closed() ? 1 : 0);
    }

    const GeoOffset firstPoint = builder.appendPoints(GeoIndex(newPoints));
    std::vector<GeoOffset> primitivePoints;
    GeoBlendList pointBlends;
    GeoOffset nextPoint = firstPoint;
    for (std::size_t c = 0; c < curves.size(); ++c) {
        const GeoVertexRange range = source.primitiveVertices(curves[c]);
        const GeoBezierCurve curve(source, curves[c]);
        const GeoOffset curveFirst = nextPoint;
        for (std::size_t j = 0; j < samples[c].size(); ++j) {
            const CurveSample& s = samples[c][j];
            if (curve.closed() && j + 1 == samples[c].size()) {
                primitivePoints.push_back(curveFirst);
                break;
            }
            builder.setPointPosition(nextPoint, s.position[0], s.position[1], s.position[2]);
            pointBlends.add(std::size_t(nextPoint),
                            std::size_t(source.vertexPoint(range.start + GeoOffset(s.controlA))),
                            std::size_t(source.vertexPoint(range.start + GeoOffset(s.controlB))), s.t);
            primitivePoints.push_back(nextPoint++);
        }
    }
    const GeoOffset firstPrim = builder.appendPrimitives(eGeoPrimitivePolyline, counts, primitivePoints);

    GeoBlendList vertexBlends;
    GeoBlendList primitiveBlends;
    for (std::size_t c = 0; c < curves.size(); ++c) {
        const GeoVertexRange range = source.primitiveVertices(curves[c]);
        const GeoVertexRange fresh = builder.detail().primitiveVertices(firstPrim + GeoOffset(c));
        for (std::size_t j = 0; j < samples[c].size(); ++j) {
            const CurveSample& s = samples[c][j];
            vertexBlends.add(std::size_t(fresh.start) + j, std::size_t(range.start) + s.controlA, std::size_t(range.start) + s.controlB, s.t);
        }
        primitiveBlends.add(std::size_t(firstPrim) + c, std::size_t(curves[c]), std::size_t(curves[c]), 0.);
    }
    applyBlends(source, builder, eGeoAttribClassPoint, pointBlends);
    applyBlends(source, builder, eGeoAttribClassVertex, vertexBlends);
    applyBlends(source, builder, eGeoAttribClassPrimitive, primitiveBlends);

    std::vector<GeoOffset> oldPoints;
    for (GeoOffset prim : curves) {
        const GeoVertexRange range = source.primitiveVertices(prim);
        for (GeoOffset v = range.start; v < range.start + range.count; ++v) {
            oldPoints.push_back(source.vertexPoint(v));
        }
    }
    builder.deletePrimitives(curves);
    builder.deletePoints(oldPoints, eGeoPointDeleteKeepReferenced);
    dropCurveIntrinsicsIfUnused(builder);

    return curves.size();
}

std::size_t
geoPolylinesToBezier(GeoDetailBuilder& builder,
                     const GeoElementMask* selected)
{
    const GeoDetail source = builder.detail();
    const std::vector<GeoOffset> lines = selectedPrimitivesOfType(source, eGeoPrimitivePolyline, selected, 2);
    if (lines.empty()) {
        return 0;
    }

    // A polyline whose last vertex reuses its first point is a closed loop; its repeated end is
    // dropped and the closing span wraps back to the first anchor.
    std::vector<GeoOffset> openLines;
    std::vector<GeoOffset> closedLines;
    for (GeoOffset line : lines) {
        const GeoVertexRange range = source.primitiveVertices(line);
        const bool loop = range.count >= 4 && source.vertexPoint(range.start) == source.vertexPoint(range.start + range.count - 1);
        (loop ? closedLines : openLines).push_back(line);
    }

    const auto convertBatch = [&](const std::vector<GeoOffset>& batch, bool closed) {
        if (batch.empty()) {
            return;
        }
        std::size_t handleCount = 0;
        std::vector<std::int32_t> counts(batch.size());
        for (std::size_t l = 0; l < batch.size(); ++l) {
            const GeoOffset n = source.primitiveVertices(batch[l]).count - (closed ? 1 : 0);
            const GeoOffset spans = closed ? n : n - 1;
            counts[l] = std::int32_t(closed ? 3 * n : 3 * spans + 1);
            handleCount += std::size_t(2 * spans);
        }
        const GeoOffset firstHandle = builder.appendPoints(GeoIndex(handleCount));

        std::vector<GeoOffset> controlPoints;
        GeoBlendList pointBlends;
        GeoBlendList vertexBlends;
        GeoOffset nextHandle = firstHandle;
        for (std::size_t l = 0; l < batch.size(); ++l) {
            const GeoVertexRange range = source.primitiveVertices(batch[l]);
            const std::size_t n = std::size_t(range.count) - (closed ? 1 : 0);
            std::vector<std::array<double, 3>> p(n);
            for (std::size_t i = 0; i < n; ++i) {
                p[i] = source.pointPosition(source.vertexPoint(range.start + GeoOffset(i)));
            }
            const auto tangent = [&](std::size_t i) {
                std::size_t lo;
                std::size_t hi;
                double scale = 0.5;
                if (closed) {
                    lo = (i + n - 1) % n;
                    hi = (i + 1) % n;
                } else {
                    lo = i == 0 ? 0 : i - 1;
                    hi = i + 1 == n ? n - 1 : i + 1;
                    scale = (i == 0 || i + 1 == n) ? 1. : 0.5;
                }
                std::array<double, 3> m;
                for (std::size_t k = 0; k < 3; ++k) {
                    m[k] = (p[hi][k] - p[lo][k]) * scale;
                }

                return m;
            };
            const std::size_t spans = closed ? n : n - 1;
            for (std::size_t i = 0; i < spans; ++i) {
                const std::size_t j = (i + 1) % n;
                controlPoints.push_back(source.vertexPoint(range.start + GeoOffset(i)));
                vertexBlends.add(0, std::size_t(range.start) + i, std::size_t(range.start) + i, 0.);
                const std::array<double, 3> m0 = tangent(i);
                const std::array<double, 3> m1 = tangent(j);
                std::array<double, 3> h0;
                std::array<double, 3> h1;
                for (std::size_t k = 0; k < 3; ++k) {
                    h0[k] = p[i][k] + m0[k] / 3.;
                    h1[k] = p[j][k] - m1[k] / 3.;
                }
                const std::size_t pa = std::size_t(source.vertexPoint(range.start + GeoOffset(i)));
                const std::size_t pb = std::size_t(source.vertexPoint(range.start + GeoOffset(j)));
                for (int h = 0; h < 2; ++h) {
                    const double t = h == 0 ? 1. / 3. : 2. / 3.;
                    const std::array<double, 3>& pos = h == 0 ? h0 : h1;
                    builder.setPointPosition(nextHandle, pos[0], pos[1], pos[2]);
                    pointBlends.add(std::size_t(nextHandle), pa, pb, t);
                    vertexBlends.add(0, std::size_t(range.start) + i, std::size_t(range.start) + j, t);
                    controlPoints.push_back(nextHandle++);
                }
            }
            if (!closed) {
                controlPoints.push_back(source.vertexPoint(range.start + GeoOffset(n - 1)));
                vertexBlends.add(0, std::size_t(range.start) + n - 1, std::size_t(range.start) + n - 1, 0.);
            }
        }
        const GeoOffset firstPrim = builder.appendBezierCurves(4, closed, counts, controlPoints);

        std::size_t next = 0;
        GeoBlendList primitiveBlends;
        for (std::size_t l = 0; l < batch.size(); ++l) {
            const GeoVertexRange fresh = builder.detail().primitiveVertices(firstPrim + GeoOffset(l));
            for (GeoOffset j = 0; j < fresh.count; ++j) {
                vertexBlends.dst[next++] = std::size_t(fresh.start + j);
            }
            primitiveBlends.add(std::size_t(firstPrim) + l, std::size_t(batch[l]), std::size_t(batch[l]), 0.);
        }
        applyBlends(source, builder, eGeoAttribClassPoint, pointBlends);
        applyBlends(source, builder, eGeoAttribClassVertex, vertexBlends);
        applyBlends(source, builder, eGeoAttribClassPrimitive, primitiveBlends);
    };
    convertBatch(openLines, false);
    convertBatch(closedLines, true);
    builder.deletePrimitives(lines);

    return lines.size();
}

bool
geoEnsurePolylines(GeoDetailBuilder& builder,
                   std::string* infoMessage)
{
    bool any = false;
    builder.detail().primitiveMap().forEachLive([&](GeoIndex /*index*/, GeoOffset prim) {
        any = any || builder.detail().primitiveType(prim) == eGeoPrimitiveBezierCurve;
    });
    if (!any) {
        return false;
    }
    const std::size_t converted = geoBezierToPolylines(builder, nullptr, GeoCurveSampling());
    if (infoMessage) {
        *infoMessage = "Converted " + std::to_string(converted) + " Bezier curve(s) to polylines at "
            + std::to_string(kGeoDefaultCurveLod) + " segments per span";
    }

    return true;
}

bool
geoEnsurePolylines(GeoDetailConstPtr* detail,
                   std::string* infoMessage)
{
    if (!detail || !*detail) {
        return false;
    }
    GeoDetailBuilder builder(**detail);
    if (!geoEnsurePolylines(builder, infoMessage)) {
        return false;
    }
    *detail = std::make_shared<const GeoDetail>(builder.finish());

    return true;
}

std::vector<std::array<std::size_t, 3>>
geoEarClip(std::span<const std::array<double, 2>> q)
{
    const std::size_t n = q.size();
    std::vector<std::array<std::size_t, 3>> out;
    if (n < 3) {
        return out;
    }
    double area = 0.;
    std::array<double, 2> lo = q[0];
    std::array<double, 2> hi = q[0];
    for (std::size_t i = 0; i < n; ++i) {
        const std::array<double, 2>& a = q[i];
        const std::array<double, 2>& b = q[(i + 1) % n];
        area += a[0] * b[1] - a[1] * b[0];
        for (std::size_t k = 0; k < 2; ++k) {
            lo[k] = std::min(lo[k], a[k]);
            hi[k] = std::max(hi[k], a[k]);
        }
    }
    const auto fan = [&](const std::vector<std::size_t>& loop) {
        for (std::size_t k = 1; k + 1 < loop.size(); ++k) {
            out.push_back({ loop[0], loop[k], loop[k + 1] });
        }
    };
    std::vector<std::size_t> rest(n);
    for (std::size_t i = 0; i < n; ++i) {
        rest[i] = i;
    }
    if (n == 3 || !(area != 0.)) {
        fan(rest);

        return out;
    }
    const double sign = area > 0. ? 1. : -1.;
    const double extent = std::max(hi[0] - lo[0], hi[1] - lo[1]);
    const double eps = 1e-12 * extent * extent;
    const double same = 1e-12 * extent;
    const auto turn = [&](std::size_t a, std::size_t b, std::size_t c) {
        return sign * ((q[b][0] - q[a][0]) * (q[c][1] - q[a][1]) - (q[b][1] - q[a][1]) * (q[c][0] - q[a][0]));
    };
    const auto coincident = [&](std::size_t a, std::size_t b) {
        return std::abs(q[a][0] - q[b][0]) <= same && std::abs(q[a][1] - q[b][1]) <= same;
    };

    std::size_t at = 0;
    while (rest.size() > 3) {
        const std::size_t m = rest.size();
        bool clipped = false;
        for (std::size_t tries = 0; tries < m; ++tries) {
            const std::size_t a = rest[(at + m - 1) % m];
            const std::size_t b = rest[at];
            const std::size_t c = rest[(at + 1) % m];
            bool ear = turn(a, b, c) > eps;
            for (std::size_t i = 0; ear && i < m; ++i) {
                const std::size_t r = rest[i];
                if (r == a || r == b || r == c || coincident(r, a) || coincident(r, b) || coincident(r, c)) {
                    continue;
                }
                if (turn(a, b, r) >= -eps && turn(b, c, r) >= -eps && turn(c, a, r) >= -eps) {
                    ear = false;
                }
            }
            if (ear) {
                out.push_back({ a, b, c });
                rest.erase(rest.begin() + std::ptrdiff_t(at));
                at = (at + rest.size() - 1) % rest.size();
                clipped = true;
                break;
            }
            at = (at + 1) % m;
        }
        if (clipped) {
            continue;
        }
        bool removed = false;
        for (std::size_t i = 0; i < m && !removed; ++i) {
            const std::size_t a = rest[(i + m - 1) % m];
            const std::size_t b = rest[i];
            const std::size_t c = rest[(i + 1) % m];
            if (std::abs(turn(a, b, c)) <= eps) {
                out.push_back({ a, b, c });
                rest.erase(rest.begin() + std::ptrdiff_t(i));
                at = 0;
                removed = true;
            }
        }
        if (!removed) {
            fan(rest);
            rest.clear();
        }
    }
    if (rest.size() == 3) {
        out.push_back({ rest[0], rest[1], rest[2] });
    }

    return out;
}

GeoAttribute&
geoVertexUVAttribute(GeoDetailBuilder& builder)
{
    GeoAttribute* existing = builder.attributeForWriting(eGeoAttribClassVertex, "uv");
    if (existing && !existing->isArray() && existing->tupleSize() >= 2
        && (existing->storage() == eGeoStorageFloat32 || existing->storage() == eGeoStorageFloat64)) {
        return *existing;
    }
    GeoAttributeDesc desc;
    desc.name = "uv";
    desc.storage = eGeoStorageFloat32;
    desc.tupleSize = 3;

    return builder.addAttribute(eGeoAttribClassVertex, desc);
}

NATRON_NAMESPACE_EXIT
