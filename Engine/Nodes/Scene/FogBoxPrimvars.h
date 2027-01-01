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

#ifndef Engine_Nodes_Scene_FogBoxPrimvars_h
#define Engine_Nodes_Scene_FogBoxPrimvars_h

// The constant primvars USDFogBox authors on its volume prim, read by the renderers. They are
// primvars rather than plain attributes because Hydra hands a volume prim's primvars to render
// delegates and drops its other attributes. Free of USD so node headers can include it.
#define kFogBoxPrimvarDensity "natron:fog:density"
#define kFogBoxPrimvarNoiseAmplitude "natron:fog:noiseAmplitude"
#define kFogBoxPrimvarNoiseFrequency "natron:fog:noiseFrequency"
#define kFogBoxPrimvarNoiseOctaves "natron:fog:noiseOctaves"
#define kFogBoxPrimvarNoiseOffset "natron:fog:noiseOffset"
#define kFogBoxPrimvarStepSize "natron:fog:stepSize"

#define kFogBoxMinNoiseOctaves 1
#define kFogBoxMaxNoiseOctaves 4

// A Step Size of 0 steps at the placed box's world diagonal over this.
#define kFogBoxAutoStepDivisions 64.

#endif // Engine_Nodes_Scene_FogBoxPrimvars_h
