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

#ifndef Gui_AnchorPickerMatch_h
#define Gui_AnchorPickerMatch_h

#include "Global/Macros.h"

#include <algorithm>
#include <cstddef>
#include <string>
#include <vector>

NATRON_NAMESPACE_ENTER

// How well a filter matches a label as a case-insensitive subsequence. Better matches sort first:
// contiguous, then starting at the first character, then fewer skipped characters.
struct AnchorPickerMatch {
    bool matched;
    bool contiguous;
    bool prefix;
    std::size_t gaps;

    AnchorPickerMatch()
        : matched(false)
        , contiguous(false)
        , prefix(false)
        , gaps(0)
    {
    }
};

inline char
anchorPickerLower(char c)
{
    return (c >= 'A' && c <= 'Z') ? static_cast<char>(c - 'A' + 'a') : c;
}

inline AnchorPickerMatch
anchorPickerMatch(const std::string& filter,
                  const std::string& label)
{
    AnchorPickerMatch result;
    std::string needle(filter);
    std::string text(label);

    for (char& c : needle) {
        c = anchorPickerLower(c);
    }
    for (char& c : text) {
        c = anchorPickerLower(c);
    }

    const std::size_t whole = text.find(needle);
    if (whole != std::string::npos) {
        result.matched = true;
        result.contiguous = true;
        result.prefix = (whole == 0);

        return result;
    }

    std::size_t pos = 0;
    std::size_t first = 0;
    std::size_t last = 0;
    for (std::size_t i = 0; i < needle.size(); ++i) {
        pos = text.find(needle[i], pos);
        if (pos == std::string::npos) {
            return AnchorPickerMatch();
        }
        if (i == 0) {
            first = pos;
        }
        last = pos;
        ++pos;
    }
    result.matched = true;
    result.prefix = (first == 0);
    result.gaps = (last - first + 1) - needle.size();

    return result;
}

// Indices of the labels that match the filter, best first. Equal matches keep their given order,
// and an empty filter keeps every label in its given order.
inline std::vector<std::size_t>
anchorPickerRank(const std::string& filter,
                 const std::vector<std::string>& labels)
{
    std::vector<AnchorPickerMatch> matches(labels.size());
    std::vector<std::size_t> order;

    for (std::size_t i = 0; i < labels.size(); ++i) {
        matches[i] = anchorPickerMatch(filter, labels[i]);
        if (matches[i].matched) {
            order.push_back(i);
        }
    }
    std::stable_sort(order.begin(), order.end(), [&matches](std::size_t a, std::size_t b) {
        const AnchorPickerMatch& ma = matches[a];
        const AnchorPickerMatch& mb = matches[b];

        if (ma.contiguous != mb.contiguous) {
            return ma.contiguous;
        }
        if (ma.prefix != mb.prefix) {
            return ma.prefix;
        }

        return ma.gaps < mb.gaps;
    });

    return order;
}

NATRON_NAMESPACE_EXIT

#endif // Gui_AnchorPickerMatch_h
