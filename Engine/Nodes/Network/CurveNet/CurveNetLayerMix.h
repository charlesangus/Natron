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

#ifndef Engine_Nodes_Network_CurveNet_CurveNetLayerMix_h
#define Engine_Nodes_Network_CurveNet_CurveNetLayerMix_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <string>

#include "Engine/EngineFwd.h"
#include "Engine/Nodes/NativeKnobRepeat.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetNode.h"

#define PLUGINID_CURVE_LAYERMIX "curve_LayerMix"

#define kCurveNetLayerMixParamActiveLayer "activeLayer"
#define kCurveNetLayerMixParamLayerCount "layerCount"

// Layer n is a group named layer<n> holding the knobs layer<n>Name, layer<n>Weight and so on, n counting from 1.
#define kCurveNetLayerMixLayerGroup "layer"
#define kCurveNetLayerMixLayerName "name"
#define kCurveNetLayerMixLayerWeight "weight"
#define kCurveNetLayerMixLayerMode "mode"
#define kCurveNetLayerMixLayerMute "mute"
#define kCurveNetLayerMixLayerSolo "solo"

#define kCurveNetLayerMixInputCount 8

NATRON_NAMESPACE_ENTER

// The choices of a layer's mode, in order.
enum class CurveNetLayerMixMode {
    // The layer replaces what is below it, by its weight.
    Override,
    // The layer, times its weight, is added to what is below it.
    Add,
};

/**
 * @brief Mixes layers of curves onto a base: the in input is the base and in<n> is layer n.
 *
 * Each base curve in Scope is mixed with the curve of the same name in each layer that has one,
 * layer 1 first and each later layer on top of the result: Override gives
 * (1 - weight) * below + weight * layer and Add gives below + weight * layer, with the weight
 * read at every sample. A weight of 0 leaves the value below exactly as it is, and a weight of 1
 * in Override gives the layer's value exactly. A muted layer takes no part; when any unmuted
 * layer is soloed, only the soloed ones do. Layer curves are read at the base curve's sample
 * frames, and the output keeps the base curve's frame and settings. Base curves outside Scope,
 * and layer curves the base does not have, take no part in the mix.
 *
 * Each layer's controls are a block of knobs, added up to Layer Count. A connected layer input
 * past Layer Count has no controls and takes no part, with a warning.
 **/
class CurveNetLayerMix
    : public CurveNetNode {
public:
    static EffectInstance* BuildEffect(NodePtr node);

    explicit CurveNetLayerMix(NodePtr node);

    virtual ~CurveNetLayerMix();

    virtual bool cook(const CurveNetCookContext& context,
                      CurveNetSampleSet* out,
                      std::string* error) OVERRIDE FINAL WARN_UNUSED_RETURN;

    virtual CurveNetDemand inputDemand(const CurveNetDemand& output,
                                       int input,
                                       const CurveNetDemandContext& context) const OVERRIDE FINAL;

protected:
    virtual void initializeKnobs() OVERRIDE FINAL;

    // The layers' blocks must exist before the loader applies the values saved in them. NetworkNode
    // calls this first, from its own, final, onKnobsAboutToBeLoaded().
    virtual void restoreExtraAttributes(const Serialization::NodeSerializationPtr& serialization) OVERRIDE FINAL;

    virtual void onKnobsLoaded() OVERRIDE FINAL;

    virtual bool knobChanged(KnobI* k,
                             ValueChangedReasonEnum reason,
                             ViewSpec view,
                             double time,
                             bool originatedFromMainThread) OVERRIDE FINAL WARN_UNUSED_RETURN;

private:
    static RepeatedBlockSpec layerSpec();

    NativeKnobRepeat _layers;
};

// Registers the plug-in, once however often it is called; registerCurveNetPortTypes() comes first.
void registerCurveNetLayerMixPlugin();

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Network_CurveNet_CurveNetLayerMix_h
