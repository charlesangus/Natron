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

#ifndef Engine_Nodes_Network_CurveNet_CurveNetGeometry_h
#define Engine_Nodes_Network_CurveNet_CurveNetGeometry_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <string>
#include <vector>

#include "Engine/EngineFwd.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetCamera.h"

#define PLUGINID_CURVE_GEOMETRY "curve_Geometry"

#define kCurveNetGeometryParamSource kCurveNetCameraParamSource
#define kCurveNetGeometryParamGroup "group"
#define kCurveNetGeometryParamAttributes "attributes"

NATRON_NAMESPACE_ENTER

/**
 * @brief Makes curves of the point attributes of a geometry node over time, one per component of
 * each point: <attribute>_<component>_<point>, as P_x_12, or <attribute>_<point> for an attribute
 * of one component. Components are x, y, z and w, then numbers from 4 for longer tuples.
 *
 * Points are matched across frames by number. The group picks the points, read at each frame; a
 * point that is missing or out of the group at a frame holds its last value there, its first one
 * before it appears, with one warning for the cook.
 **/
class CurveNetGeometry
    : public CurveNetSourceReader {
public:
    static EffectInstance* BuildEffect(NodePtr node);

    explicit CurveNetGeometry(NodePtr node);

    virtual ~CurveNetGeometry();

    virtual bool cook(const CurveNetCookContext& context,
                      CurveNetSampleSet* out,
                      std::string* error) OVERRIDE FINAL WARN_UNUSED_RETURN;

    /// The name of component of a tuple of tupleSize components; empty for a single one.
    static std::string componentName(int component,
                                     int tupleSize);

    /// The attribute names of text, split at spaces and commas, each once, in order.
    static std::vector<std::string> attributeNames(const std::string& text);

protected:
    virtual void initializeKnobs() OVERRIDE FINAL;
};

// Registers the plug-in, once however often it is called; registerCurveNetPortTypes() comes first.
void registerCurveNetGeometryPlugin();

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Network_CurveNet_CurveNetGeometry_h
