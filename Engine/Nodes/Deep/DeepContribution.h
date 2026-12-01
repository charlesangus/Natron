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

#ifndef Engine_Nodes_Deep_DeepContribution_h
#define Engine_Nodes_Deep_DeepContribution_h

#include <Python.h>

#include "Global/Macros.h"

#include <cstddef>
#include <vector>

#include "Global/GlobalDefines.h"

NATRON_NAMESPACE_ENTER

/**
 * The contribution form of a deep pixel: every sample is a record of its depths, the alpha it had
 * in its own pixel (which sets how a cut shares out a volumetric sample's contribution), then one
 * contribution per value channel. Contributions add, so records from several pixels can be
 * merged into one tidy front to back list without changing their sum.
 **/
namespace DeepContribution {
enum {
    kRecZ = 0,
    kRecZBack,
    kRecDensity,
    kRecValues
};

struct Scratch {
    std::vector<float> fragments;
    std::vector<float> boundaries;
    std::vector<int> order;
};

double clampAlpha(double a);

/**
 * Turns the n records in gather (kRecValues + numValues floats each) into merged, replacing its
 * contents, and returns how many records it holds: volumetric records are cut at every depth where
 * another record starts or ends, records with the same depth range are summed, and records
 * contributing nothing are dropped. The result is sorted front to back.
 **/
std::size_t mergeCoincident(const std::vector<float>& gather,
                            int numValues,
                            int alphaIndex,
                            Scratch& s,
                            std::vector<float>* merged);
} // namespace DeepContribution

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Deep_DeepContribution_h
