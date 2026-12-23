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

#ifndef Engine_Nodes_Network_CurveNet_CurveNetBlend_h
#define Engine_Nodes_Network_CurveNet_CurveNetBlend_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <string>

#include "Engine/EngineFwd.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetNode.h"

#define PLUGINID_CURVE_BLEND "curve_Blend"

#define kCurveNetBlendParamMethod "method"
#define kCurveNetBlendParamOmitFirstWeight "omitFirstWeightCurve"
#define kCurveNetBlendParamRotationBlending "rotationBlending"
#define kCurveNetBlendParamUseRotationHint "useRotationHint"
#define kCurveNetBlendParamRotationHint "rotationHint"

#define kCurveNetBlendInputCount 8

NATRON_NAMESPACE_ENTER

// The choices of method, in order.
enum class CurveNetBlendMethod {
    // Each source weighs in by its weight over the sum of the weights.
    Proportional,
    // The base plus each later source's difference from it, times its weight.
    Difference,
};

// The choices of rotationBlending, in order.
enum class CurveNetBlendRotation {
    Euler,
    ShortestPathLinear,
    ShortestPathFastLinear,
};

/// A rotation as a unit quaternion.
struct CurveNetQuaternion {
    double w = 1.;
    double x = 0.;
    double y = 0.;
    double z = 0.;
};

/**
 * @brief Blends the curves of the source inputs in1 to in7 by the weight curves of the in input.
 *
 * Weight curve n, in the in input's order, weighs source in<n+1>; a missing weight curve weighs
 * 0. in1 is the base: its curves in Scope are the output curves, each blended with the curve of
 * the same name in every other source that has one, on the frame of the first weight curve (the
 * base curve's own when there is none). Curves of in1 outside Scope pass through unchanged.
 *
 * Proportional divides the weighted sum of the sources by the sum of the weights, taking the base
 * where that sum is 0. Difference adds to the base each later source's difference from it, times
 * its weight; the base's weight has no effect, and with Omit First Weight Curve on the weight
 * curves start at in2. With Rotation Blending other than Euler, a triple of curves named
 * <prefix>rx, <prefix>ry and <prefix>rz is taken as a rotation in degrees, X applied first, then Y,
 * then Z, and blended as quaternions. Each result is turned back into the angles nearest the
 * previous sample's, or, for the first sample with Use Rotation Hint on, nearest Rotation Hint.
 **/
class CurveNetBlend
    : public CurveNetNode {
public:
    static EffectInstance* BuildEffect(NodePtr node);

    explicit CurveNetBlend(NodePtr node);

    virtual ~CurveNetBlend();

    virtual bool cook(const CurveNetCookContext& context,
                      CurveNetSampleSet* out,
                      std::string* error) OVERRIDE FINAL WARN_UNUSED_RETURN;

    virtual CurveNetDemand inputDemand(const CurveNetDemand& output,
                                       int input,
                                       const CurveNetDemandContext& context) const OVERRIDE FINAL;

    /// The rotation of angles in degrees, X applied first, then Y, then Z.
    static CurveNetQuaternion fromEuler(const double degrees[3]);

    /**
     * @brief The angles in degrees of q, X applied first, then Y, then Z: of the equivalent
     * triples, the one nearest near when near is not null, else the one in (-180, 180], [-90, 90],
     * (-180, 180].
     **/
    static void toEuler(const CurveNetQuaternion& q,
                        const double* near,
                        double degrees[3]);

protected:
    virtual void initializeKnobs() OVERRIDE FINAL;

    virtual void onKnobsLoaded() OVERRIDE FINAL;

    virtual bool knobChanged(KnobI* k,
                             ValueChangedReasonEnum reason,
                             ViewSpec view,
                             double time,
                             bool originatedFromMainThread) OVERRIDE FINAL WARN_UNUSED_RETURN;

private:
    void refreshBlendEnabled();
};

// Registers the plug-in, once however often it is called; registerCurveNetPortTypes() comes first.
void registerCurveNetBlendPlugin();

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Network_CurveNet_CurveNetBlend_h
