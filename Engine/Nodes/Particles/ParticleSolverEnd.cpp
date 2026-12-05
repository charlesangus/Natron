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

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "ParticleSolverEnd.h"

#include <exception>
#include <memory>
#include <vector>

#include <QtCore/QString>

#include "Engine/AppInstance.h"
#include "Engine/Geo/GeoSdfCollide.h"
#include "Engine/KnobTypes.h"

NATRON_NAMESPACE_ENTER

ParticleSolverEnd::ParticleSolverEnd(NodePtr node)
    : GeoSolverEnd(node)
{
}

ParticleSolverEnd::~ParticleSolverEnd()
{
}

const NodeSpec*
ParticleSolverEnd::nodeSpec() const
{
    return staticNodeSpec<kNodeSpec>();
}

GeoParticleIntegratorEnum
ParticleSolverEnd::getIntegrator() const
{
    KnobChoicePtr integrator = _integrator.lock();

    return integrator ? (GeoParticleIntegratorEnum)integrator->getValue() : eGeoParticleIntegratorSymplecticEuler;
}

GeoParticleSpaceEnum
ParticleSolverEnd::getSpace() const
{
    KnobChoicePtr space = _space.lock();

    return (space && (space->getValue() == (int)eGeoParticleSpace2D)) ? eGeoParticleSpace2D : eGeoParticleSpace3D;
}

void
ParticleSolverEnd::initializeSolverKnobs(const KnobPagePtr& page)
{
    KnobChoicePtr integrator = createKnob<KnobChoice>(tr("Integrator").toStdString());
    integrator->setName(kParticleSolverEndParamIntegrator);
    integrator->setAnimationEnabled(false);
    integrator->setHintToolTip(tr("How each substep moves the particles from their velocity v and their force, over the "
                                  "substep's time in seconds.")
                                   .toStdString());
    {
        std::vector<ChoiceOption> options;
        options.push_back(ChoiceOption("euler", tr("Euler").toStdString(),
                                       tr("Moves P by v, then v by force / mass. The simplest, and the least stable: "
                                          "orbits and springs gain energy.")
                                           .toStdString()));
        options.push_back(ChoiceOption("symplecticEuler", tr("Symplectic Euler").toStdString(),
                                       tr("Moves v by force / mass, then P by the new v. As cheap as Euler, and keeps "
                                          "orbits and springs stable.")
                                           .toStdString()));
        options.push_back(ChoiceOption("constantAcceleration", tr("Constant Acceleration").toStdString(),
                                       tr("Moves P by v and half the substep's change of velocity, then v by force / "
                                          "mass. Exact under a constant force such as gravity.")
                                           .toStdString()));
        integrator->populateChoices(options);
    }
    integrator->setDefaultValue((int)eGeoParticleIntegratorSymplecticEuler);
    page->addKnob(integrator);
    _integrator = integrator;

    KnobChoicePtr space = createKnob<KnobChoice>(tr("Space").toStdString());
    space->setName(kParticleSolverEndParamSpace);
    space->setAnimationEnabled(false);
    space->setHintToolTip(tr("Where the particles move.").toStdString());
    {
        std::vector<ChoiceOption> options;
        options.push_back(ChoiceOption("3d", tr("3D").toStdString(),
                                       tr("Anywhere in space.").toStdString()));
        options.push_back(ChoiceOption("2d", tr("2D").toStdString(),
                                       tr("In the z = 0 plane, as on an image in its canonical coordinates: the z of "
                                          "force is ignored, and each substep sets the z of P and v to 0.")
                                           .toStdString()));
        space->populateChoices(options);
    }
    space->setDefaultValue((int)eGeoParticleSpace3D);
    page->addKnob(space);
    _space = space;
}

StatusEnum
ParticleSolverEnd::finishSubstep(const GeoDetailConstPtr& bodyOutput,
                                 double frames,
                                 GeoDetailConstPtr* result,
                                 std::string* errorMessage)
{
    const AppInstancePtr app = getApp();
    const double fps = app ? app->getProjectFrameRate() : 0.;
    const float dt = (fps > 0.) ? (float)(frames / fps) : 0.f;

    try {
        GeoDetailBuilder builder(*bodyOutput);
        geoSdfCollideEndStep(builder);
        GeoParticles::step(builder, getIntegrator(), dt, getSpace() == eGeoParticleSpace2D);
        *result = std::make_shared<const GeoDetail>(builder.finish());
    } catch (const std::exception& e) {
        if (errorMessage) {
            *errorMessage = e.what();
        }

        return eStatusFailed;
    }

    return eStatusOK;
}

NATRON_NAMESPACE_EXIT
