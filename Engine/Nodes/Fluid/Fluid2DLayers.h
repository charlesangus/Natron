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

#ifndef Engine_Nodes_Fluid_Fluid2DLayers_h
#define Engine_Nodes_Fluid_Fluid2DLayers_h

/**
 * The names of the layers Fluid2D outputs. The single-channel layers name their one channel
 * after the layer; vel has channels x and y.
 **/
#define kFluid2DLayerDensity "density"
#define kFluid2DLayerTemperature "temperature"
#define kFluid2DLayerVelocity "vel"
#define kFluid2DLayerFuel "fuel"
#define kFluid2DLayerFlame "flame"

#endif // Engine_Nodes_Fluid_Fluid2DLayers_h
