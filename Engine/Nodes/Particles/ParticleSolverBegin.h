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

#ifndef Engine_Nodes_Particles_ParticleSolverBegin_h
#define Engine_Nodes_Particles_ParticleSolverBegin_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include "Engine/EngineFwd.h"
#include "Engine/Nodes/Loop/GeoSolverBegin.h"

#define PLUGINID_NATRON_PARTICLESOLVERBEGIN "ParticleSolverBegin"

NATRON_NAMESPACE_ENTER

/**
 * @brief Opens a particle solver closed by the ParticleSolverEnd below it. It is a GeoSolverBegin
 * under its own name: the two open the same kind of solver and pair with either end.
 **/
class ParticleSolverBegin
    : public GeoSolverBegin {
public:
    static constexpr NodeSpec kNodeSpec = {
        .id = PLUGINID_NATRON_PARTICLESOLVERBEGIN,
        .label = "ParticleSolverBegin",
        .description = "Opens a particle solver closed by the ParticleSolverEnd below it. Particles are the points "
                       "of the geometry. The nodes between the two cook once per substep and add to each point's "
                       "force; the ParticleSolverEnd then moves the points, ages them and removes the dead. Method "
                       "chooses what this node outputs: the particles of the substep before (Prev Frame), whose "
                       "input is what the simulation starts from at Start Frame, or its input at the time being "
                       "solved (Input), to bring live geometry such as a moving emitter into the solver. Outside a "
                       "cook of the solver it outputs its input.",
        .grouping = PLUGIN_GROUP_3D "/Particles",
        .majorVersion = 1,
        .minorVersion = 0,
        .isWriter = false,
        .outputKind = eDataKindGeometry,
        .inputs = GeoSolverBegin::kInputs,
    };

    static EffectInstance* BuildEffect(NodePtr node)
    {
        return new ParticleSolverBegin(node);
    }

    explicit ParticleSolverBegin(NodePtr node);
    virtual ~ParticleSolverBegin();

private:
    virtual const NodeSpec* nodeSpec() const OVERRIDE FINAL WARN_UNUSED_RETURN;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Particles_ParticleSolverBegin_h
