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

#ifndef Engine_Nodes_Scene_USDInlineParse_h
#define Engine_Nodes_Scene_USDInlineParse_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Engine/Nodes/Scene/UsdIncludes.h"

#include "Global/Macros.h"

#include <string>
#include <vector>

NATRON_NAMESPACE_ENTER

namespace USDInlineParse {
// Whether text holds nothing but whitespace.
bool isBlank(const std::string& text);

/**
 * @brief Replaces the content of layer, root metadata included, with the usda text. Blank text
 * empties it. On success returns true with *warnings set to the diagnostics USD posted while still
 * accepting the text. On failure returns false, leaving layer as it was, with *error set to
 * every diagnostic USD posted, one per line, and *line to the first text line a diagnostic names,
 * or 0 when none names one. The diagnostic *line comes from leads *error, the others following in
 * the order USD posted them. Any of warnings, error and line may be null.
 **/
bool importUsdText(const PXR_NS::SdfLayerRefPtr& layer,
                   const std::string& text,
                   std::vector<std::string>* warnings,
                   std::string* error,
                   int* line);

/**
 * @brief The text line a USD parser diagnostic names ("... line 7 ..." or a leading
 * "<layer>:7:12:" location), or 0.
 **/
int findLineNumber(const std::string& message);

// message without a leading "<layer>:7:12:" location, the spaces after it included.
std::string withoutLocation(const std::string& message);

/**
 * @brief Makes every relative asset path layer holds (sublayers, references, payloads,
 * asset-valued attributes and metadata) absolute against directory. Variable expressions
 * (backtick-quoted) are kept as written.
 **/
void anchorAssetPaths(const PXR_NS::SdfLayerRefPtr& layer,
                      const std::string& directory);
} // namespace USDInlineParse

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Scene_USDInlineParse_h
