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

#include "InstanceSelector.h"

#include <algorithm>
#include <iterator>
#include <map>
#include <numeric>
#include <unordered_map>

#include <QString>

#include "Engine/EffectInstance.h"
#include "Engine/Nodes/Scene/SceneKindWalk.h"

#include <pxr/usd/usd/attributeQuery.h>

NATRON_NAMESPACE_ENTER

namespace {
typedef InstanceSelector::IndexRange IndexRange;

// Ranges a message lists before it counts the rest.
const std::size_t kMaxListedRanges = 10;

// The longest index read, in digits: any such number, and the one after it, fits an int64.
const std::size_t kMaxIndexDigits = 18;

bool
isSpace(char c)
{
    return (c == ' ') || (c == '\t') || (c == '\r') || (c == '\n');
}

// The set operators of a USD path expression, its space aside.
bool
isSetOperator(char c)
{
    return (c == '+') || (c == '&') || (c == '-') || (c == '~') || (c == '(') || (c == ')');
}

bool
isDigit(char c)
{
    return (c >= '0') && (c <= '9');
}

// Whether text from begin to end is a path such as /World/inst, with no wildcard or property.
bool
isLiteralPrimPath(const std::string& text,
                  std::size_t begin,
                  std::size_t end)
{
    if ((begin >= end) || (text[begin] != '/')) {
        return false;
    }
    bool nameStarts = false;
    for (std::size_t i = begin; i < end; ++i) {
        const char c = text[i];
        if (c == '/') {
            if (nameStarts) {
                return false;
            }
            nameStarts = true;
            continue;
        }
        // Bytes past ASCII belong to a UTF-8 name.
        const bool letter = ((c >= 'a') && (c <= 'z')) || ((c >= 'A') && (c <= 'Z')) || (c == '_') || ((unsigned char)c >= 0x80);
        if (!letter && (nameStarts || !isDigit(c))) {
            return false;
        }
        nameStarts = false;
    }

    return !nameStarts;
}

// Sorts ranges and joins those that overlap or touch.
void
normalizeRanges(std::vector<IndexRange>* ranges)
{
    const auto startsBefore = [](const IndexRange& a, const IndexRange& b) {
        return a.first < b.first;
    };
    if (!std::is_sorted(ranges->begin(), ranges->end(), startsBefore)) {
        std::sort(ranges->begin(), ranges->end(), startsBefore);
    }
    std::size_t kept = 0;
    for (const IndexRange& range : *ranges) {
        if ((kept > 0) && (range.first - 1 <= (*ranges)[kept - 1].last)) {
            (*ranges)[kept - 1].last = std::max((*ranges)[kept - 1].last, range.last);
        } else {
            (*ranges)[kept++] = range;
        }
    }
    ranges->resize(kept);
}

void
appendIndex(std::int64_t index,
            std::vector<IndexRange>* ranges)
{
    if (!ranges->empty() && (ranges->back().last == index - 1)) {
        ranges->back().last = index;
    } else {
        ranges->push_back(IndexRange { index, index });
    }
}

std::string
formatRanges(const std::vector<IndexRange>& ranges,
             std::size_t count)
{
    std::string text;
    for (std::size_t i = 0; i < count; ++i) {
        if (i > 0) {
            text += ' ';
        }
        text += std::to_string(ranges[i].first);
        if (ranges[i].last != ranges[i].first) {
            text += '-';
            text += std::to_string(ranges[i].last);
        }
    }

    return text;
}

// ranges for a message, which a long list would swamp.
QString
describeRanges(const std::vector<IndexRange>& ranges)
{
    const std::size_t listed = std::min(ranges.size(), kMaxListedRanges);
    const QString text = QString::fromStdString(formatRanges(ranges, listed));
    if (listed == ranges.size()) {
        return text;
    }
    std::int64_t rest = 0;
    for (std::size_t i = listed; i < ranges.size(); ++i) {
        rest += ranges[i].last - ranges[i].first + 1;
    }

    return EffectInstance::tr("%1 and %2 more").arg(text, QString::number(rest));
}

bool
fail(const QString& message,
     std::string* errorMessage)
{
    *errorMessage = message.toStdString();

    return false;
}

// Reads the digits of text from *pos on, up to end.
bool
readIndex(const std::string& text,
          std::size_t end,
          std::size_t* pos,
          std::int64_t* index,
          bool* tooLarge)
{
    const std::size_t begin = *pos;
    std::size_t significant = 0;
    *index = 0;
    while ((*pos < end) && isDigit(text[*pos])) {
        const int digit = text[*pos] - '0';
        if ((significant > 0) || (digit > 0)) {
            ++significant;
        }
        if (significant <= kMaxIndexDigits) {
            *index = *index * 10 + digit;
        }
        ++*pos;
    }
    if (significant > kMaxIndexDigits) {
        *tooLarge = true;
    }

    return *pos > begin;
}

// Adds what the <...> of path holds, text from begin to end, to entry.
bool
readIndexList(const std::string& text,
              std::size_t begin,
              std::size_t end,
              InstanceSelector::Entry* entry,
              std::string* errorMessage)
{
    bool any = false;
    std::size_t pos = begin;
    while (true) {
        while ((pos < end) && isSpace(text[pos])) {
            ++pos;
        }
        if (pos == end) {
            break;
        }
        any = true;
        const std::size_t itemBegin = pos;
        std::size_t itemEnd = pos;
        while ((itemEnd < end) && !isSpace(text[itemEnd])) {
            ++itemEnd;
        }
        if ((text[pos] == '*') && (itemEnd == pos + 1)) {
            entry->all = true;
            pos = itemEnd;
            continue;
        }
        IndexRange range = { 0, 0 };
        bool tooLarge = false;
        bool valid = readIndex(text, itemEnd, &pos, &range.first, &tooLarge);
        range.last = range.first;
        if (valid && (pos < itemEnd) && (text[pos] == '-')) {
            ++pos;
            valid = readIndex(text, itemEnd, &pos, &range.last, &tooLarge);
        }
        if (!valid || (pos != itemEnd)) {
            return fail(EffectInstance::tr("\"%1\" in %2<...> is not an instance: write an index such as 3, a range such as 2-5 "
                                           "without spaces, or * for every instance.")
                            .arg(QString::fromStdString(text.substr(itemBegin, itemEnd - itemBegin)), QString::fromStdString(entry->path)),
                        errorMessage);
        }
        if (tooLarge) {
            return fail(EffectInstance::tr("\"%1\" in %2<...> is too large to be an instance index.")
                            .arg(QString::fromStdString(text.substr(itemBegin, itemEnd - itemBegin)), QString::fromStdString(entry->path)),
                        errorMessage);
        }
        if (range.last < range.first) {
            return fail(EffectInstance::tr("The range %1-%2 in %3<...> runs backwards: write %2-%1.")
                            .arg(QString::number(range.first), QString::number(range.last), QString::fromStdString(entry->path)),
                        errorMessage);
        }
        if (!entry->ranges.empty() && (entry->ranges.back().last == range.first - 1)) {
            entry->ranges.back().last = range.last;
        } else {
            entry->ranges.push_back(range);
        }
    }
    if (!any) {
        return fail(EffectInstance::tr("%1<> names no instance: write an index such as %1<0>, or %1<*> for every instance.")
                        .arg(QString::fromStdString(entry->path)),
                    errorMessage);
    }

    return true;
} // readIndexList

// The end of the {...} opening at begin, whose quoted strings can hold a brace.
std::size_t
skipPredicate(const std::string& text,
              std::size_t begin)
{
    char quote = 0;
    for (std::size_t i = begin + 1; i < text.size(); ++i) {
        const char c = text[i];
        if (quote) {
            if (c == '\\') {
                ++i;
            } else if (c == quote) {
                quote = 0;
            }
        } else if ((c == '"') || (c == '\'')) {
            quote = c;
        } else if (c == '}') {
            return i + 1;
        }
    }

    return text.size();
}

std::string
trimmed(const std::string& text)
{
    std::size_t begin = 0;
    std::size_t end = text.size();
    while ((begin < end) && isSpace(text[begin])) {
        ++begin;
    }
    while ((end > begin) && isSpace(text[end - 1])) {
        --end;
    }

    return text.substr(begin, end - begin);
}

// text with each run of commas and spaces as one space, and none at either end.
std::string
withoutCommas(const std::string& text)
{
    std::string spaced;
    for (char c : text) {
        if (!isSpace(c) && (c != ',')) {
            spaced += c;
        } else if (!spaced.empty() && (spaced.back() != ' ')) {
            spaced += ' ';
        }
    }

    return trimmed(spaced);
}

std::vector<std::int64_t>
idsOf(const InstanceSelector::Selection& selection,
      const std::vector<IndexRange>& ranges)
{
    std::vector<std::int64_t> ids;
    std::size_t count = 0;
    for (const IndexRange& range : ranges) {
        count += (std::size_t)(range.last - range.first + 1);
    }
    ids.reserve(count);
    for (const IndexRange& range : ranges) {
        for (std::int64_t index = range.first; index <= range.last; ++index) {
            ids.push_back(selection.getId(index));
        }
    }
    if (!std::is_sorted(ids.begin(), ids.end())) {
        std::sort(ids.begin(), ids.end());
    }
    ids.erase(std::unique(ids.begin(), ids.end()), ids.end());

    return ids;
}

// The indices below count that ranges leaves out.
std::vector<IndexRange>
complementOf(const std::vector<IndexRange>& ranges,
             std::int64_t count)
{
    std::vector<IndexRange> others;
    std::int64_t next = 0;
    for (const IndexRange& range : ranges) {
        if (range.first > next) {
            others.push_back(IndexRange { next, range.first - 1 });
        }
        next = range.last + 1;
    }
    if (next < count) {
        others.push_back(IndexRange { next, count - 1 });
    }

    return others;
}

// Adds to selection the instances whose id a selected one has.
void
selectSharedIds(InstanceSelector::Selection* selection)
{
    if (selection->authoredIds.empty() || selection->indices.empty()) {
        return;
    }
    const std::int64_t* ids = selection->authoredIds.cdata();
    const std::int64_t* idsEnd = ids + selection->authoredIds.size();
    // Ids are nearly always increasing, and then none repeats.
    if (std::adjacent_find(ids, idsEnd, [](std::int64_t a, std::int64_t b) { return a >= b; }) == idsEnd) {
        return;
    }
    const std::vector<IndexRange> others = complementOf(selection->indices, selection->instanceCount);
    if (others.empty()) {
        return;
    }
    const std::vector<std::int64_t> selectedIds = selection->getSelectedIds();
    for (const IndexRange& range : others) {
        for (std::int64_t index = range.first; index <= range.last; ++index) {
            if (std::binary_search(selectedIds.begin(), selectedIds.end(), ids[index])) {
                appendIndex(index, &selection->sharedIndices);
            }
        }
    }
    selection->indices.insert(selection->indices.end(), selection->sharedIndices.begin(), selection->sharedIndices.end());
    normalizeRanges(&selection->indices);
}

// Reads the number of instances of the instancer at path, and its ids, left empty when it authors
// none.
bool
readInstances(const PXR_NS::UsdAttributeQuery& protoIndicesQuery,
              const PXR_NS::UsdAttributeQuery& idsQuery,
              const QString& path,
              PXR_NS::UsdTimeCode time,
              std::int64_t* count,
              PXR_NS::VtInt64Array* ids,
              std::string* errorMessage)
{
    PXR_NS::VtIntArray protoIndices;
    protoIndicesQuery.Get(&protoIndices, time);
    *count = (std::int64_t)protoIndices.size();
    if (idsQuery.Get(ids, time)) {
        if (ids->size() != protoIndices.size()) {
            return fail(EffectInstance::tr("%1 has %2 instances but %3 ids, so its instances cannot be told apart. Give it one id per "
                                           "instance, or remove its ids attribute.")
                            .arg(path, QString::number(protoIndices.size()), QString::number(ids->size())),
                        errorMessage);
        }
    } else {
        *ids = PXR_NS::VtInt64Array();
    }

    return true;
}

// The ids of all count instances but the sorted excluded ones: sorted, each once. authoredIds
// itself when that is what it holds.
PXR_NS::VtInt64Array
idsWithout(const PXR_NS::VtInt64Array& authoredIds,
           std::int64_t count,
           const std::vector<std::int64_t>& excluded)
{
    const auto isIncreasing = [](const std::int64_t* begin, const std::int64_t* end) {
        return std::adjacent_find(begin, end, [](std::int64_t a, std::int64_t b) { return a >= b; }) == end;
    };
    std::vector<std::int64_t> sorted;
    const std::int64_t* begin = authoredIds.cdata();
    const std::int64_t* end = begin + authoredIds.size();
    if (authoredIds.empty()) {
        sorted.resize((std::size_t)count);
        std::iota(sorted.begin(), sorted.end(), std::int64_t(0));
        begin = sorted.data();
        end = begin + sorted.size();
    } else if (!isIncreasing(begin, end)) {
        sorted.assign(begin, end);
        std::sort(sorted.begin(), sorted.end());
        sorted.erase(std::unique(sorted.begin(), sorted.end()), sorted.end());
        begin = sorted.data();
        end = begin + sorted.size();
    } else if (excluded.empty()) {
        return authoredIds;
    }
    if (excluded.empty()) {
        return PXR_NS::VtInt64Array(begin, end);
    }
    std::vector<std::int64_t> kept;
    kept.reserve((std::size_t)(end - begin));
    std::set_difference(begin, end, excluded.begin(), excluded.end(), std::back_inserter(kept));

    return PXR_NS::VtInt64Array(kept.begin(), kept.end());
}

// Unites the ids of consecutive times in time linear in their number, up to the sorting of births.
class IdUnion {
public:
    // Adds the sorted ids of a time, previous being those of the time before.
    void add(const PXR_NS::VtInt64Array& ids,
             const PXR_NS::VtInt64Array& previous)
    {
        std::set_difference(ids.cbegin(), ids.cend(), previous.cbegin(), previous.cend(), std::back_inserter(_born));
        if (_born.size() > _all.size()) {
            merge();
        }
    }

    std::vector<std::int64_t> take()
    {
        merge();

        return std::move(_all);
    }

private:
    void merge()
    {
        std::sort(_born.begin(), _born.end());
        const std::size_t middle = _all.size();
        _all.insert(_all.end(), _born.begin(), _born.end());
        std::inplace_merge(_all.begin(), _all.begin() + middle, _all.end());
        _all.erase(std::unique(_all.begin(), _all.end()), _all.end());
        _born.clear();
    }

    std::vector<std::int64_t> _all;
    // Unsorted, and merged only once they outnumber _all.
    std::vector<std::int64_t> _born;
};

std::string
noInstancesWarning(const QString& path)
{
    return EffectInstance::tr("%1 has no instances.").arg(path).toStdString();
}
} // anonymous namespace

bool
InstanceSelector::split(const std::string& text,
                        std::string* plainExpression,
                        std::vector<Entry>* entries,
                        std::string* errorMessage)
{
    plainExpression->clear();
    entries->clear();

    const auto failJoined = [errorMessage](const std::string& path) {
        return fail(EffectInstance::tr("%1<...> is joined to a set operator (+, &, -, ~ or parentheses), which cannot select instances. "
                                       "Separate it from the rest with a space, and put the rest in parentheses, as in "
                                       "(/World/* - /World/Box) %1<0>.")
                        .arg(QString::fromStdString(path)),
                    errorMessage);
    };
    std::map<std::string, std::size_t> entryOfPath;
    std::string plain;
    // The start of the text not yet copied to plain.
    std::size_t copied = 0;
    int depth = 0;
    // USD's space joins tighter than + & and -, so one of them outside parentheses takes in every
    // entry of the text, however far away.
    bool joined = false;
    char previous = 0;
    std::size_t pos = 0;
    while (pos < text.size()) {
        const char c = text[pos];
        if (isSpace(c)) {
            ++pos;
            continue;
        }
        if (isSetOperator(c)) {
            if (c == '(') {
                ++depth;
            } else if (c == ')') {
                --depth;
            } else if ((c != '~') && (depth == 0)) {
                joined = true;
            }
            previous = c;
            ++pos;
            continue;
        }

        const std::size_t begin = pos;
        while ((pos < text.size()) && !isSpace(text[pos]) && !isSetOperator(text[pos])) {
            if (text[pos] == '{') {
                pos = skipPredicate(text, pos);
                continue;
            }
            // A character class such as [0-3] holds a - that is no set operator.
            if (text[pos] == '[') {
                const std::size_t close = text.find(']', pos + 1);
                pos = (close == std::string::npos) ? text.size() : close + 1;
                continue;
            }
            if (text[pos] != '<') {
                ++pos;
                continue;
            }
            const std::size_t open = pos;
            const std::string path = text.substr(begin, open - begin);
            if (!isLiteralPrimPath(text, begin, open)) {
                return fail(EffectInstance::tr("\"%1<\" cannot select instances: write the path of a point instancer, with no wildcard, "
                                               "bracket or property, before the <, as in /World/inst<0>.")
                                .arg(QString::fromStdString(path)),
                            errorMessage);
            }
            const std::size_t close = text.find('>', open + 1);
            if (close == std::string::npos) {
                return fail(EffectInstance::tr("The < after %1 is never closed: write %1<0> to select an instance.")
                                .arg(QString::fromStdString(path)),
                            errorMessage);
            }
            pos = close + 1;
            if ((pos < text.size()) && !isSpace(text[pos]) && !isSetOperator(text[pos])) {
                return fail(EffectInstance::tr("%1<...> cannot be followed by more text: an entry ends at its >, and an instance inside "
                                               "an instance cannot be selected.")
                                .arg(QString::fromStdString(path)),
                            errorMessage);
            }
            const bool holdsIndices = std::all_of(text.begin() + open + 1, text.begin() + close, [](char held) {
                return isSpace(held) || isDigit(held) || (held == '-') || (held == '*') || (held == ',');
            });
            const std::string spaced = withoutCommas(text.substr(open + 1, close - open - 1));
            if (holdsIndices && !spaced.empty() && (text.find(',', open + 1) < close)) {
                return fail(EffectInstance::tr("%1 separates its instances with commas. Use spaces instead: %2<%3>.")
                                .arg(QString::fromStdString(text.substr(begin, pos - begin)), QString::fromStdString(path), QString::fromStdString(spaced)),
                            errorMessage);
            }
            if ((depth != 0) || (previous == '~')) {
                return failJoined(path);
            }
            const std::pair<std::map<std::string, std::size_t>::iterator, bool> added = entryOfPath.insert(std::make_pair(path, entries->size()));
            if (added.second) {
                entries->push_back(Entry());
                entries->back().path = path;
            }
            // Commas alone name no instance, just as spaces do.
            if (!readIndexList(text, (holdsIndices && spaced.empty()) ? close : open + 1, close, &(*entries)[added.first->second], errorMessage)) {
                return false;
            }
            plain.append(text, copied, begin - copied);
            copied = pos;
            break;
        }
        previous = 0;
    }
    if (entries->empty()) {
        *plainExpression = text;

        return true;
    }
    if (joined) {
        return failJoined(entries->front().path);
    }
    for (Entry& entry : *entries) {
        if (entry.all) {
            entry.ranges.clear();
        }
        normalizeRanges(&entry.ranges);
    }
    plain.append(text, copied, std::string::npos);
    *plainExpression = trimmed(plain);

    return true;
} // InstanceSelector::split

std::string
InstanceSelector::format(const Entry& entry)
{
    if (entry.all) {
        return entry.path + "<*>";
    }
    if (entry.ranges.empty()) {
        return std::string();
    }
    std::vector<IndexRange> ranges = entry.ranges;
    normalizeRanges(&ranges);

    return entry.path + '<' + formatRanges(ranges, ranges.size()) + '>';
}

std::int64_t
InstanceSelector::Selection::getSelectedCount() const
{
    std::int64_t count = 0;
    for (const IndexRange& range : indices) {
        count += range.last - range.first + 1;
    }

    return count;
}

std::vector<std::int64_t>
InstanceSelector::Selection::getSelectedIds() const
{
    return idsOf(*this, indices);
}

std::vector<std::int64_t>
InstanceSelector::Selection::getUnselectedIds() const
{
    return idsOf(*this, complementOf(indices, instanceCount));
}

bool
InstanceSelector::resolve(const PXR_NS::UsdStageRefPtr& stage,
                          const Entry& entry,
                          PXR_NS::UsdTimeCode time,
                          Selection* selection,
                          std::string* errorMessage)
{
    *selection = Selection();
    const QString path = QString::fromStdString(entry.path);
    if (!stage) {
        return fail(EffectInstance::tr("There is no scene to find %1 in.").arg(path), errorMessage);
    }
    if (!PXR_NS::SdfPath::IsValidPathString(entry.path) || !PXR_NS::SdfPath(entry.path).IsAbsoluteRootOrPrimPath()) {
        return fail(EffectInstance::tr("\"%1\" is not an absolute prim path such as /World/Prim.").arg(path), errorMessage);
    }
    selection->path = PXR_NS::SdfPath(entry.path);

    const PXR_NS::UsdPrim prim = stage->GetPrimAtPath(selection->path);
    const bool isInstancer = prim && prim.IsA<PXR_NS::UsdGeomPointInstancer>();
    // An unloaded payload can hold the prim's type, and an over with no definition has none.
    if (!prim || !prim.IsActive() || isUnloadedPayload(prim) || (!isInstancer && !prim.IsDefined())) {
        selection->warnings.push_back(EffectInstance::tr("No loaded prim is at %1, so none of its instances is selected.").arg(path).toStdString());

        return true;
    }
    if (prim.IsInstanceProxy()) {
        PXR_NS::UsdPrim instance = prim;
        while (instance.IsInstanceProxy()) {
            instance = instance.GetParent();
        }

        return fail(EffectInstance::tr("%1 is inside the instance %2, and nothing inside an instance can be edited. Make %2 not "
                                       "instanceable first.")
                        .arg(path, QString::fromStdString(instance.GetPath().GetString())),
                    errorMessage);
    }
    if (!isInstancer) {
        return fail(EffectInstance::tr("%1 is not a point instancer, so %1<...> selects no instance. To select the prim itself, "
                                       "leave out the <...>.")
                        .arg(path),
                    errorMessage);
    }
    selection->found = true;

    const PXR_NS::UsdGeomPointInstancer instancer(prim);
    if (!readInstances(PXR_NS::UsdAttributeQuery(instancer.GetProtoIndicesAttr()), PXR_NS::UsdAttributeQuery(instancer.GetIdsAttr()), path, time, &selection->instanceCount, &selection->authoredIds, errorMessage)) {
        return false;
    }
    if (selection->instanceCount == 0) {
        selection->warnings.push_back(noInstancesWarning(path));
    }

    const std::int64_t count = selection->instanceCount;
    if (entry.all) {
        if (count > 0) {
            selection->indices.push_back(IndexRange { 0, count - 1 });
        }

        return true;
    }
    std::vector<IndexRange> ranges = entry.ranges;
    normalizeRanges(&ranges);
    for (const IndexRange& range : ranges) {
        if (range.first < count) {
            selection->indices.push_back(IndexRange { range.first, std::min(range.last, count - 1) });
        }
        if (range.last >= count) {
            selection->missingIndices.push_back(IndexRange { std::max(range.first, count), range.last });
        }
    }
    if (!selection->missingIndices.empty() && (count > 0)) {
        selection->warnings.push_back(EffectInstance::tr("%1 does not have these instances: %2. Its instances are numbered 0 to %3.")
                                          .arg(path, describeRanges(selection->missingIndices), QString::number(count - 1))
                                          .toStdString());
    }
    selectSharedIds(selection);
    if (!selection->sharedIndices.empty()) {
        selection->warnings.push_back(EffectInstance::tr("%1 repeats ids, so these instances are selected too, each sharing its id with a "
                                                         "selected one: %2.")
                                          .arg(path, describeRanges(selection->sharedIndices))
                                          .toStdString());
    }

    return true;
} // InstanceSelector::resolve

bool
InstanceSelector::resolveOverTime(const PXR_NS::UsdStageRefPtr& stage,
                                  const Entry& entry,
                                  InstanceSetEnum set,
                                  const std::vector<PXR_NS::UsdTimeCode>& times,
                                  bool keepPerTime,
                                  const std::function<bool()>& aborted,
                                  Selection* selection,
                                  TimedIds* ids,
                                  std::string* errorMessage)
{
    *selection = Selection();
    *ids = TimedIds();
    errorMessage->clear();
    const QString path = QString::fromStdString(entry.path);
    if (times.empty()) {
        return fail(EffectInstance::tr("There is no frame to read %1 at.").arg(path), errorMessage);
    }
    if (aborted && aborted()) {
        return false;
    }
    if (!resolve(stage, entry, times.front(), selection, errorMessage)) {
        return false;
    }
    if (!selection->found) {
        return true;
    }

    const PXR_NS::UsdGeomPointInstancer instancer(stage->GetPrimAtPath(selection->path));
    const PXR_NS::UsdAttributeQuery protoIndicesQuery(instancer.GetProtoIndicesAttr());
    const PXR_NS::UsdAttributeQuery idsQuery(instancer.GetIdsAttr());
    const bool varying = (times.size() > 1) && (protoIndicesQuery.ValueMightBeTimeVarying() || idsQuery.ValueMightBeTimeVarying());
    // Indices select the same ids at every time; anything else follows what each time has.
    const bool followed = !entry.all && (set == eInstanceSetSelected);
    const bool none = entry.all && (set == eInstanceSetUnselected);
    const bool emptyAtFirst = selection->instanceCount == 0;

    if (followed) {
        ids->all = selection->getSelectedIds();
    } else if (!none && !varying) {
        ids->all = (set == eInstanceSetSelected) ? selection->getSelectedIds() : selection->getUnselectedIds();
    }
    if (!varying || ((followed || none) && !emptyAtFirst)) {
        return true;
    }

    const std::vector<std::int64_t> excluded = (set == eInstanceSetUnselected) ? selection->getSelectedIds() : std::vector<std::int64_t>();
    const bool collecting = !followed && !none;
    IdUnion all;
    PXR_NS::VtInt64Array readIds = selection->authoredIds;
    std::int64_t readCount = selection->instanceCount;
    PXR_NS::VtInt64Array current;
    bool bornLater = false;
    bool changes = false;
    if (collecting) {
        current = idsWithout(readIds, readCount, excluded);
        all.add(current, PXR_NS::VtInt64Array());
        if (keepPerTime) {
            ids->perTime.reserve(times.size());
            ids->perTime.push_back(current);
        }
    }
    for (std::size_t i = 1; i < times.size(); ++i) {
        if (aborted && aborted()) {
            return false;
        }
        std::int64_t count = 0;
        PXR_NS::VtInt64Array authoredIds;
        if (!readInstances(protoIndicesQuery, idsQuery, path, times[i], &count, &authoredIds, errorMessage)) {
            return false;
        }
        bornLater = bornLater || (count > 0);
        if (!collecting) {
            if (bornLater) {
                break;
            }
            continue;
        }
        if ((count != readCount) || (authoredIds != readIds)) {
            readCount = count;
            readIds = authoredIds;
            const PXR_NS::VtInt64Array next = idsWithout(readIds, readCount, excluded);
            if (next != current) {
                all.add(next, current);
                current = next;
                changes = true;
            }
        }
        if (keepPerTime) {
            ids->perTime.push_back(current);
        }
    }
    if (collecting) {
        ids->all = all.take();
        if (!changes) {
            ids->perTime.clear();
        }
    }
    if (emptyAtFirst && bornLater) {
        // resolve() had only this to say of an instancer without instances.
        selection->warnings.clear();
        if (!entry.all) {
            selection->warnings.push_back(EffectInstance::tr("%1 has no instances at the first frame, where indices are looked up, so none "
                                                             "is selected. Use %1<*> for all the instances that appear later.")
                                              .arg(path)
                                              .toStdString());
        }
    }

    return true;
} // InstanceSelector::resolveOverTime

bool
InstanceSelector::mapPositions(const PXR_NS::UsdStageRefPtr& stage,
                               const PXR_NS::SdfPath& path,
                               PXR_NS::UsdTimeCode from,
                               PXR_NS::UsdTimeCode to,
                               std::vector<std::int64_t>* positions,
                               std::string* errorMessage)
{
    const QString name = QString::fromStdString(path.GetString());
    const PXR_NS::UsdPrim prim = stage ? stage->GetPrimAtPath(path) : PXR_NS::UsdPrim();
    if (!prim || !prim.IsA<PXR_NS::UsdGeomPointInstancer>()) {
        return fail(EffectInstance::tr("%1 is not a point instancer.").arg(name), errorMessage);
    }
    const PXR_NS::UsdGeomPointInstancer instancer(prim);
    const PXR_NS::UsdAttributeQuery protoIndicesQuery(instancer.GetProtoIndicesAttr());
    const PXR_NS::UsdAttributeQuery idsQuery(instancer.GetIdsAttr());
    std::int64_t fromCount = 0;
    PXR_NS::VtInt64Array fromIds;
    if (!readInstances(protoIndicesQuery, idsQuery, name, from, &fromCount, &fromIds, errorMessage)) {
        return false;
    }
    const bool varying = (from != to) && (protoIndicesQuery.ValueMightBeTimeVarying() || idsQuery.ValueMightBeTimeVarying());
    std::int64_t toCount = fromCount;
    PXR_NS::VtInt64Array toIds = fromIds;
    if (varying && !readInstances(protoIndicesQuery, idsQuery, name, to, &toCount, &toIds, errorMessage)) {
        return false;
    }
    const bool sameIds = (fromIds.empty() && toIds.empty()) || (fromIds == toIds);
    const auto idAt = [&fromIds](std::int64_t position) {
        return fromIds.empty() ? position : fromIds.cdata()[position];
    };
    // A few picks are found by a scan; a large selection pays for the lookup table once.
    const bool scan = positions->size() <= 16;
    std::unordered_map<std::int64_t, std::int64_t> positionOf;
    if (!sameIds && !toIds.empty() && !scan) {
        positionOf.reserve(toIds.size());
        for (std::size_t i = 0; i < toIds.size(); ++i) {
            positionOf.emplace(toIds.cdata()[i], (std::int64_t)i);
        }
    }
    for (std::int64_t& position : *positions) {
        if ((position < 0) || (position >= fromCount)) {
            position = -1;
            continue;
        }
        if (sameIds) {
            position = (position < toCount) ? position : -1;
            continue;
        }
        const std::int64_t id = idAt(position);
        if (toIds.empty()) {
            position = ((id >= 0) && (id < toCount)) ? id : -1;
        } else if (scan) {
            const std::int64_t* begin = toIds.cdata();
            const std::int64_t* found = std::find(begin, begin + toIds.size(), id);
            position = (found == begin + toIds.size()) ? -1 : (std::int64_t)(found - begin);
        } else {
            const std::unordered_map<std::int64_t, std::int64_t>::const_iterator found = positionOf.find(id);
            position = (found == positionOf.end()) ? -1 : found->second;
        }
    }

    return true;
} // InstanceSelector::mapPositions

NATRON_NAMESPACE_EXIT
