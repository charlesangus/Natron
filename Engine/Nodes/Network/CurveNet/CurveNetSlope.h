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

#ifndef Engine_Nodes_Network_CurveNet_CurveNetSlope_h
#define Engine_Nodes_Network_CurveNet_CurveNetSlope_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <string>

#include "Engine/EngineFwd.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetNode.h"

#define PLUGINID_CURVE_SLOPE "curve_Slope"

#define kCurveNetSlopeParamType "type"
#define kCurveNetSlopeParamMethod "method"

NATRON_NAMESPACE_ENTER

// The choices of type, in order: how many times the curve is differentiated, less one.
enum class CurveNetSlopeType {
    Slope,
    Acceleration,
    AccelerationOfSlope,
};

// The choices of method, in order: the samples each difference is taken between.
enum class CurveNetSlopeMethod {
    PreviousAndCurrent,
    CurrentAndNext,
    PreviousAndNext,
};

/**
 * @brief Replaces each scoped curve of its input with its rate of change: once for Slope, twice
 * for Acceleration, three times for Acceleration Of Slope, in value per unit of time (Units), so
 * per second by default. One pass, with x the samples and s the samples per unit:
 *  - Previous And Current: (x[i] - x[i - 1]) * s; the first sample takes the next one's.
 *  - Current And Next: (x[i + 1] - x[i]) * s; the last sample takes the one before's.
 *  - Previous And Next: (x[i + 1] - x[i - 1]) * s / 2, and the second-order one-sided differences
 *    (-3 x[0] + 4 x[1] - x[2]) * s / 2 and (3 x[n-1] - 4 x[n-2] + x[n-3]) * s / 2 at the ends, so
 *    that a parabola has its exact slope at every sample. With two samples both take
 *    (x[1] - x[0]) * s.
 * A one-sample curve has a slope of 0. Every knob is one value for the cook.
 **/
class CurveNetSlope
    : public CurveNetNode {
public:
    static EffectInstance* BuildEffect(NodePtr node);

    explicit CurveNetSlope(NodePtr node);

    virtual ~CurveNetSlope();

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
void registerCurveNetSlopePlugin();

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Network_CurveNet_CurveNetSlope_h
