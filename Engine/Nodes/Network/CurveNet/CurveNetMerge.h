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

#ifndef Engine_Nodes_Network_CurveNet_CurveNetMerge_h
#define Engine_Nodes_Network_CurveNet_CurveNetMerge_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <string>

#include "Engine/EngineFwd.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetNode.h"

#define PLUGINID_CURVE_MERGE "curve_Merge"

#define kCurveNetMergeParamDuplicates "duplicates"

#define kCurveNetMergeInputCount 8

NATRON_NAMESPACE_ENTER

// The choices of duplicates, in order: what happens to curves of different inputs sharing a name.
enum class CurveNetMergeDuplicates {
    // Every curve is kept; a repeated name takes the smallest number from 1 that makes it unused.
    MakeUniqueNames,
    // The first curve of each name, in input order, is kept.
    KeepFirst,
    // The last curve of each name is kept.
    KeepLast,
    // The in input's curves, each replaced by the last curve of its name; other names are dropped.
    OverrideExisting,
};

/**
 * @brief Puts the curves of all its inputs in one set, in input order, the in input's curves
 * ahead of in1's and so on. Every kept curve is read on the frame Align and Rate Match find for
 * all of them together.
 **/
class CurveNetMerge
    : public CurveNetNode {
public:
    static EffectInstance* BuildEffect(NodePtr node);

    explicit CurveNetMerge(NodePtr node);

    virtual ~CurveNetMerge();

    virtual bool cook(const CurveNetCookContext& context,
                      CurveNetSampleSet* out,
                      std::string* error) OVERRIDE FINAL WARN_UNUSED_RETURN;

    virtual CurveNetDemand inputDemand(const CurveNetDemand& output,
                                       int input,
                                       const CurveNetDemandContext& context) const OVERRIDE FINAL;

protected:
    virtual void initializeKnobs() OVERRIDE FINAL;
};

// Registers the plug-in, once however often it is called; registerCurveNetPortTypes() comes first.
void registerCurveNetMergePlugin();

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Network_CurveNet_CurveNetMerge_h
