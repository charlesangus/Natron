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

#ifndef Engine_Nodes_Network_CurveNet_CurveNetRename_h
#define Engine_Nodes_Network_CurveNet_CurveNetRename_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <string>
#include <vector>

#include "Engine/EngineFwd.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetNode.h"

#define PLUGINID_CURVE_RENAME "curve_Rename"

// from and to are Python keywords, which a knob's script name cannot be.
#define kCurveNetRenameParamFrom "renameFrom"
#define kCurveNetRenameParamTo "renameTo"

NATRON_NAMESPACE_ENTER

/**
 * @brief Renames curves of its input. The curves whose names Rename From matches take, in input
 * order, the names Rename To gives. Samples, settings and order are kept.
 *
 * Rename From is a list of names separated by spaces, where * matches any run of characters and
 * ? any one character, and a token without either may use the counting and letter groups of a
 * curve name ([1-3], [xyz]). Rename To is a curve name pattern (expandCurveNames()). An empty
 * Rename To renames nothing. Rename To giving a different number of names from the curves Rename
 * From matches is an error, as is a result where two curves share a name. Neither knob can be
 * animated.
 **/
class CurveNetRename
    : public CurveNetNode {
public:
    static EffectInstance* BuildEffect(NodePtr node);

    explicit CurveNetRename(NodePtr node);

    virtual ~CurveNetRename();

    virtual bool cook(const CurveNetCookContext& context,
                      CurveNetSampleSet* out,
                      std::string* error) OVERRIDE FINAL WARN_UNUSED_RETURN;

    /**
     * @brief The names of names that pattern, as Rename From takes it, matches, in the order of
     * names. False, with *error set, when a counting or letter group is malformed.
     **/
    static bool matchFrom(const std::string& pattern,
                          const std::vector<std::string>& names,
                          std::vector<std::string>* matched,
                          std::string* error);

protected:
    virtual void initializeKnobs() OVERRIDE FINAL;
};

// Registers the plug-in, once however often it is called; registerCurveNetPortTypes() comes first.
void registerCurveNetRenamePlugin();

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Network_CurveNet_CurveNetRename_h
