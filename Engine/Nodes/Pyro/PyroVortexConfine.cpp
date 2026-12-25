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

#include "PyroVortexConfine.h"

#include <memory>

#include "Engine/Geo/Pyro/PyroSource.h"
#include "Engine/Geo/Pyro/PyroStep.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Geometry/GeoNodeKnobUtils.h"

NATRON_NAMESPACE_ENTER

namespace {

constexpr double kDefaultAmount = 0.5;

} // anonymous namespace

PyroVortexConfine::PyroVortexConfine(NodePtr node)
    : PyroMicrosolverNode(node)
{
}

PyroVortexConfine::~PyroVortexConfine()
{
}

const NodeSpec*
PyroVortexConfine::nodeSpec() const
{
    return staticNodeSpec<kNodeSpec>();
}

void
PyroVortexConfine::initializeKnobs()
{
    const KnobPagePtr page = createKnob<KnobPage>(tr("Controls").toStdString());

    _amount = geoAddDoubleKnob(this, page, tr("Amount").toStdString(), kPyroVortexConfineParamAmount,
                               tr("The strength of the push around each vortex core: the acceleration is Amount * voxel size * "
                                  "the vorticity, turned to point around the core. 0 leaves the velocity as it is.")
                                   .toStdString(),
                               kDefaultAmount, 0., 2.);

    addControlFieldKnobs(page,
                         tr("Scales the push in each voxel by Control Field, mapped from Control Range and, when Remap "
                            "Control Field is on, passed through Control Ramp.")
                             .toStdString(),
                         tr("The scalar field that scales the push. A field the solve does not hold leaves the push at "
                            "full strength.")
                             .toStdString(),
                         tr("The share of the push a voxel gets, by its Control Field value mapped from Control Range.").toStdString());

    addExportGuideFieldKnob(page,
                            tr("Writes the vorticity magnitude, the size of the swirl the push works from, into a "
                               "scalar field of the solve named after this node with \"_guide\" appended. The "
                               "PyroSolver adds it to its output after Export Fields.")
                                .toStdString());
} // PyroVortexConfine::initializeKnobs

PyroVortexSettings
PyroVortexConfine::readSettings(double time,
                                ViewIdx view) const
{
    PyroVortexSettings s;
    s.amount = geoKnobValueAt<double>(_amount, kDefaultAmount, time, view);
    s.control = readControlSettings(time, view);

    return s;
}

PyroMicrosolverStepConstPtr
PyroVortexConfine::makeStep(double substepTime,
                            ViewIdx view,
                            const PyroMicrosolverInputs& /*inputs*/) const
{
    return std::make_shared<PyroVortexConfineStep>(readSettings(substepTime, view), guideFieldAt(substepTime, view));
}

bool
PyroVortexConfine::knobChanged(KnobI* k,
                               ValueChangedReasonEnum /*reason*/,
                               ViewSpec /*view*/,
                               double /*time*/,
                               bool /*originatedFromMainThread*/)
{
    return controlKnobChanged(k);
}

void
PyroVortexConfine::onKnobsLoaded()
{
    refreshControlKnobs();
}

// A new node loads no knobs, so its enabled states come from the defaults here.
void
PyroVortexConfine::onEffectCreated(bool /*mayCreateFileDialog*/,
                                   const CreateNodeArgs& /*args*/)
{
    refreshControlKnobs();
}

NATRON_NAMESPACE_EXIT
