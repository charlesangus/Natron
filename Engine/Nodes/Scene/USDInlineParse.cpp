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

#include "USDInlineParse.h"

#include <algorithm>
#include <cctype>
#include <regex>

#include "Engine/Nodes/Scene/SceneNodeAuthoring.h"

NATRON_NAMESPACE_ENTER

namespace {
const char* const kEmptyLayerText = "#usda 1.0\n";

// A layer identifier holds no whitespace, so the location cannot start past the first word, and a
// time or version later in the message is never taken for it.
const std::regex&
locationPattern()
{
    static const std::regex pattern("^[^\\s]*?:([0-9]+):[0-9]+:\\s*");

    return pattern;
}

int
toLineNumber(const std::string& digits)
{
    // Longer than any text line count, and would overflow an int.
    if (digits.empty() || (digits.size() > 9)) {
        return 0;
    }

    return std::stoi(digits);
}
} // anonymous namespace

bool
USDInlineParse::isBlank(const std::string& text)
{
    return std::all_of(text.begin(), text.end(), [](unsigned char c) { return std::isspace(c) != 0; });
}

int
USDInlineParse::findLineNumber(const std::string& message)
{
    static const std::regex word("\\bline\\s+([0-9]+)", std::regex::icase);
    std::smatch match;

    if (std::regex_search(message, match, word)) {
        return toLineNumber(match[1].str());
    }
    if (std::regex_search(message, match, locationPattern())) {
        return toLineNumber(match[1].str());
    }

    return 0;
}

std::string
USDInlineParse::withoutLocation(const std::string& message)
{
    std::smatch match;

    if (std::regex_search(message, match, locationPattern())) {
        return match.suffix().str();
    }

    return message;
}

bool
USDInlineParse::importUsdText(const PXR_NS::SdfLayerRefPtr& layer,
                              const std::string& text,
                              std::vector<std::string>* warnings,
                              std::string* error,
                              int* line)
{
    if (warnings) {
        warnings->clear();
    }
    if (error) {
        error->clear();
    }
    if (line) {
        *line = 0;
    }
    if (!layer) {
        if (error) {
            *error = "No layer to import the text into.";
        }

        return false;
    }

    // ImportFromString parses with the target layer's own file format, whose header must match the
    // text's: a layer created without an extension expects "#sdf", not "#usda". Parsing into a usda
    // layer of its own also leaves layer untouched when the text fails.
    std::vector<std::string> messages;
    bool imported = false;
    PXR_NS::SdfLayerRefPtr parsed;
    {
        PXR_NS::TfErrorMark mark;
        parsed = PXR_NS::SdfLayer::CreateAnonymous("inline.usda");
        imported = parsed && parsed->ImportFromString(isBlank(text) ? std::string(kEmptyLayerText) : text);
        for (PXR_NS::TfErrorMark::Iterator it = mark.GetBegin(); it != mark.GetEnd(); ++it) {
            messages.push_back(it->GetCommentary());
        }
        mark.Clear();
    }
    if (!imported) {
        if (messages.empty()) {
            messages.push_back("USD could not parse the text.");
        }
        // The parser's own message names the line; a generic failure may be posted before it.
        int found = 0;
        for (std::vector<std::string>::iterator it = messages.begin(); it != messages.end(); ++it) {
            found = findLineNumber(*it);
            if (found > 0) {
                std::rotate(messages.begin(), it, it + 1);
                break;
            }
        }
        if (line) {
            *line = found;
        }
        if (error) {
            for (const std::string& message : messages) {
                if (!error->empty()) {
                    *error += '\n';
                }
                *error += message;
            }
        }

        return false;
    }
    layer->TransferContent(parsed);
    if (warnings) {
        *warnings = messages;
    }

    return true;
} // USDInlineParse::importUsdText

void
USDInlineParse::anchorAssetPaths(const PXR_NS::SdfLayerRefPtr& layer,
                                 const std::string& directory)
{
    if (!layer || directory.empty()) {
        return;
    }
    PXR_NS::UsdUtilsModifyAssetPaths(layer, [&directory](const std::string& assetPath) {
        // A variable expression is evaluated by USD itself; anchoring would break its quoting.
        if (!assetPath.empty() && (assetPath[0] == '`')) {
            return assetPath;
        }

        return SceneNodeAuthoring::anchorAssetPath(assetPath, directory);
    });
}

NATRON_NAMESPACE_EXIT
