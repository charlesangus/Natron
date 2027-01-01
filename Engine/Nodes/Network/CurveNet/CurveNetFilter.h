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

#ifndef Engine_Nodes_Network_CurveNet_CurveNetFilter_h
#define Engine_Nodes_Network_CurveNet_CurveNetFilter_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <string>

#include "Engine/EngineFwd.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetNode.h"

#define PLUGINID_CURVE_FILTER "curve_Filter"

#define kCurveNetFilterParamType "type"
#define kCurveNetFilterParamEffect "effect"
#define kCurveNetFilterParamFilterWidth "filterWidth"
#define kCurveNetFilterParamSpikeTolerance "spikeTolerance"
#define kCurveNetFilterParamPasses "passes"

NATRON_NAMESPACE_ENTER

// The choices of type, in order.
enum class CurveNetFilterType {
    Gaussian,
    LeftHalfGaussian,
    Box,
    LeftHalfBox,
    EdgeDetect,
    Sharpen,
    Despike,
};

/**
 * @brief Smooths, sharpens or despikes the scoped curves of its input.
 *
 * With w the Filter Width in samples of the curve (Units turned into samples), the kernels are:
 *  - Gaussian: weights exp(-j^2 / (2 sigma^2)) for j from -R to R, sigma = w / 6, R = ceil(w / 2).
 *  - Box: equal weights for j from -R to R, R = floor(w / 2).
 *  - Left Half Gaussian and Left Half Box: the same weights for j from -R to 0 only, so that
 *    each sample is made of itself and the samples before it.
 * The weights are normalised to sum to 1, and sample i becomes the sum of weight(j) * x[i + j].
 * An R of 0 leaves the curve as it is. Edge Detect is x minus its Gaussian, and Sharpen is x plus
 * its Edge Detect. Despike replaces a sample by the median of the samples from i - R to i + R,
 * R = max(1, floor(w / 2)), when it lies further than Spike Tolerance from that median.
 *
 * Samples beyond the curve's ends are read through the input curve's interpolation and extend
 * modes, so a cycled curve filters seamlessly. Effect blends: x + Effect * (filtered - x). The
 * whole filter, blend included, runs Passes times. Effect and Spike Tolerance may be animated,
 * read at each curve's own sample frames; the other knobs are one value for the cook.
 **/
class CurveNetFilter
    : public CurveNetNode {
public:
    static EffectInstance* BuildEffect(NodePtr node);

    explicit CurveNetFilter(NodePtr node);

    virtual ~CurveNetFilter();

    virtual bool cook(const CurveNetCookContext& context,
                      CurveNetSampleSet* out,
                      std::string* error) OVERRIDE FINAL WARN_UNUSED_RETURN;

    virtual CurveNetDemand inputDemand(const CurveNetDemand& output,
                                       int input,
                                       const CurveNetDemandContext& context) const OVERRIDE FINAL;

protected:
    virtual void initializeKnobs() OVERRIDE FINAL;

    virtual void onKnobsLoaded() OVERRIDE FINAL;

    virtual bool knobChanged(KnobI* k,
                             ValueChangedReasonEnum reason,
                             ViewSpec view,
                             double time,
                             bool originatedFromMainThread) OVERRIDE FINAL WARN_UNUSED_RETURN;

private:
    void refreshFilterEnabled();
};

// Registers the plug-in, once however often it is called; registerCurveNetPortTypes() comes first.
void registerCurveNetFilterPlugin();

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Network_CurveNet_CurveNetFilter_h
