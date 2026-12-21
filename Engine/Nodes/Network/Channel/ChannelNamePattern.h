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

#ifndef Engine_Nodes_Network_Channel_ChannelNamePattern_h
#define Engine_Nodes_Network_Channel_ChannelNamePattern_h

#include "Global/Macros.h"

#include <string>
#include <vector>

NATRON_NAMESPACE_ENTER

/**
 * @brief Expands a channel-name pattern into the ordered list of names it denotes.
 *
 * Grammar (ASCII, case sensitive):
 *  - The pattern is a list of tokens separated by whitespace (space, tab, CR, LF; any run of
 *    them). An empty or all-whitespace pattern is valid and yields no names. The result lists
 *    the tokens' names in token order.
 *  - A token is a sequence of literal characters [A-Za-z0-9_] and bracket groups. Brackets do
 *    not nest, and ']' or '[' outside a group is an error.
 *  - A token with several groups is the cartesian product, the leftmost group varying slowest:
 *    "c[xy][12]" is cx1 cx2 cy1 cy2.
 *  - A numeric group has the form [A], [A-B] or [A-B:S]. A, B and S are unsigned decimal
 *    integers that fit 64 bits; S is a positive step and defaults to 1. It counts from A to B
 *    inclusive, in steps of S, and stops at the last value that does not pass B. A descending
 *    range (A > B) counts down by the same S: [4-1] is 4 3 2 1 and [9-1:2] is 9 7 5 3 1. The
 *    step is never negative. If A or B is written with a leading zero ("01", "007") every value
 *    is zero padded to the longer of the two written widths: [08-11] is 08 09 10 11 and [1-10]
 *    is unpadded.
 *  - A letter group, which is any group that is not numeric, lists letters and '_' : [xyz]. A
 *    letter range a-e inside it expands to every letter between its ends, descending when the
 *    first end is later in the alphabet, and both ends must be letters of the same case:
 *    [a-cx] is a b c x, [c-a] is c b a. Digits cannot be mixed into a letter group.
 *  - Every produced name must be a valid script identifier: it starts with an ASCII letter or
 *    '_', continues with ASCII letters, digits or '_', and is not a Python keyword. Later
 *    members address a channel as net.node.name, so a name that is not an identifier is
 *    refused rather than rewritten. A token that begins with a digit or a numeric group is
 *    therefore an error.
 *  - Duplicates are kept: "a a" and "[xx]" give two entries each, and tokens that overlap
 *    ("t[xy] tx") repeat the name. Each name appears as often as the pattern produces it, so
 *    the caller can refuse duplicates with a message that names the channel.
 *
 * A malformed pattern returns false with an error naming the offending text, and leaves
 * @p names untouched; there is never a partial list. The number of names is computed first
 * with overflow checks, and a count that does not fit the machine is an error. Beyond that
 * there is no limit: a legitimate large expansion is produced, and failing to allocate it is
 * also reported as an error.
 **/
bool expandChannelNames(const std::string& pattern,
                        std::vector<std::string>* names,
                        std::string* error);

/**
 * @brief Selects the entries of @p names matched by @p pattern.
 *
 * The pattern is a whitespace separated list of wildcard tokens, in the same whitespace sense as
 * expandChannelNames(). A name is selected when any token matches it entirely: '*' matches any
 * run of characters, including none, '?' matches exactly one character, and every other
 * character, brackets included, matches itself. Matching is case sensitive. The result keeps
 * the order and the repeats of @p names; the order of the tokens does not matter. An empty
 * pattern selects nothing. Matching runs in time proportional to the product of the lengths of a
 * token and a name, however many '*' it holds.
 **/
std::vector<std::string> matchChannelNames(const std::string& pattern,
                                           const std::vector<std::string>& names);

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Network_Channel_ChannelNamePattern_h
