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

#include "PyroFieldForce.h"

#include <algorithm>
#include <memory>
#include <string>
#include <utility>

#include <QString>

#include "Engine/AppManager.h"
#include "Engine/ChoiceOption.h"
#include "Engine/Geo/Pyro/PyroSource.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Geometry/GeoNodeKnobUtils.h"

NATRON_NAMESPACE_ENTER

PyroFieldForce::PyroFieldForce(NodePtr node)
    : PyroMicrosolverNode(node)
{
}

PyroFieldForce::~PyroFieldForce()
{
}

const NodeSpec*
PyroFieldForce::nodeSpec() const
{
    return staticNodeSpec<kNodeSpec>();
}

std::vector<int>
PyroFieldForce::sideInputs() const
{
    return { kPyroFieldForceVolumesInput };
}

void
PyroFieldForce::initializeKnobs()
{
    const PyroFieldForceSettings defaults;
    const KnobPagePtr page = createKnob<KnobPage>(tr("Controls").toStdString());

    // In PyroFieldForceMode order.
    std::vector<ChoiceOption> modes;
    modes.push_back(ChoiceOption("scaled", tr("Scaled").toStdString(),
                                 tr("The forces act in proportion to Density Field, so they move dense smoke and leave empty "
                                    "air alone.")
                                     .toStdString()));
    modes.push_back(ChoiceOption("absolute", tr("Absolute").toStdString(),
                                 tr("The forces act wherever they are, whatever the density.").toStdString()));
    _mode = geoAddChoiceKnob(this, page, tr("Mode").toStdString(), kPyroFieldForceParamMode,
                             tr("How the force volumes act on the smoke.").toStdString(), modes, (int)defaults.mode);

    KnobDoublePtr scale = AppManager::createKnob<KnobDouble>(this, tr("Scale").toStdString());
    scale->setName(kPyroFieldForceParamScale);
    scale->setHintToolTip(tr("Scales the force volumes. Negative values push the other way.").toStdString());
    scale->setDefaultValue(defaults.scale);
    scale->setDisplayMinimum(-10.);
    scale->setDisplayMaximum(10.);
    page->addKnob(scale);
    _scale = scale;

    _densityField = geoAddStringKnob(this, page, tr("Density Field").toStdString(), kPyroFieldForceParamDensityField,
                                     tr("The field the forces are scaled by in the Scaled mode.").toStdString(), defaults.densityField);
    _volumes = geoAddStringKnob(this, page, tr("Volumes").toStdString(), kPyroFieldForceParamVolumes,
                                tr("The volumes of Force Volumes holding accelerations, in world units per second squared, "
                                   "separated by spaces. A name is a vector volume; a scalar volume, which pushes along its "
                                   "gradient, from low values toward high ones; or else the three volumes <name>.x, <name>.y "
                                   "and <name>.z. Empty takes every vector volume.")
                                    .toStdString(),
                                std::string());
    _treatAsWind = geoAddBoolKnob(this, page, tr("Treat As Wind").toStdString(), kPyroFieldForceParamTreatAsWind,
                                  tr("Takes the volumes times Scale as a target velocity, in world units per second, instead of an "
                                     "acceleration: the velocity eases toward it at Join Speed and stops there.")
                                      .toStdString(),
                                  defaults.treatAsWind);
    _joinSpeed = geoAddDoubleKnob(this, page, tr("Join Speed").toStdString(), kPyroFieldForceParamJoinSpeed,
                                  tr("How fast, per second, the velocity closes on the target with Treat As Wind: each substep keeps "
                                     "e^(-rate * dt) of the gap, the rate being Join Speed in the Absolute mode and Join Speed "
                                     "times Density Field, clamped at 0, in the Scaled mode.")
                                      .toStdString(),
                                  defaults.joinSpeed, 0., 10.);
    addStencilFieldKnob(page, tr("the forces").toStdString());
} // PyroFieldForce::initializeKnobs

PyroFieldForceSettings
PyroFieldForce::readSettings(double time,
                             ViewIdx view) const
{
    PyroFieldForceSettings s;
    const int mode = geoKnobValueAt<int>(_mode, (int)s.mode, time, view);
    s.mode = (PyroFieldForceMode)std::clamp(mode, (int)PyroFieldForceMode::eScaled, (int)PyroFieldForceMode::eAbsolute);
    s.scale = geoKnobValueAt<double>(_scale, s.scale, time, view);
    const std::vector<std::string> density = pyroSplitNames(geoKnobValueAt<std::string>(_densityField, s.densityField, time, view));
    s.densityField = density.empty() ? std::string() : density.front();
    s.volumes = pyroSplitNames(geoKnobValueAt<std::string>(_volumes, std::string(), time, view));
    s.treatAsWind = geoKnobValueAt<bool>(_treatAsWind, s.treatAsWind, time, view);
    s.joinSpeed = geoKnobValueAt<double>(_joinSpeed, s.joinSpeed, time, view);
    s.stencil = readStencilSettings(time, view);

    return s;
}

PyroMicrosolverStepConstPtr
PyroFieldForce::makeStep(double substepTime,
                         ViewIdx view,
                         const PyroMicrosolverInputs& inputs) const
{
    PyroSideInputTilesConstPtr volumes;
    if ((std::size_t)kPyroFieldForceVolumesInput < inputs.tiles.size()) {
        volumes = inputs.tiles[(std::size_t)kPyroFieldForceVolumesInput];
    }

    PyroFieldForceSettings settings = readSettings(substepTime, view);
    postVolumesMessage(pyroFieldForceVolumesNote(settings, volumes.get()));

    return std::make_shared<PyroFieldForceStep>(std::move(settings), volumes);
}

// makeStep() is const so that the solver can call it on a shared node, but the message is the
// node's own state, as it is for any render. The node's held message is compared rather than the
// last one posted, since a clear from elsewhere may have taken it away since.
void
PyroFieldForce::postVolumesMessage(const std::string& message) const
{
    const NodePtr node = getNode();
    if (!node) {
        return;
    }
    std::lock_guard<std::mutex> lock(_messageMutex);
    if (message.empty()) {
        if (!_message.empty()) {
            (void)node->clearPersistentMessageIfEquals(_message);
        }
    } else {
        QString held;
        int type = 0;
        node->getPersistentMessage(&held, &type, false);
        if ((held.toStdString() != message) || (type != (int)eMessageTypeWarning)) {
            const_cast<PyroFieldForce*>(this)->setPersistentMessage(eMessageTypeWarning, message);
        }
    }
    _message = message;
}

// The solver rereads the input at its next solve; until then an unconnected input is already known
// to push nothing, and any other message may be stale.
void
PyroFieldForce::onInputChanged(int inputNo)
{
    if (inputNo != kPyroFieldForceVolumesInput) {
        return;
    }
    postVolumesMessage(getInput(kPyroFieldForceVolumesInput) ? std::string() : pyroFieldForceVolumesNote(PyroFieldForceSettings(), nullptr));
}

void
PyroFieldForce::refreshEnabledKnobs()
{
    const KnobChoicePtr mode = _mode.lock();
    const KnobStringPtr density = _densityField.lock();
    if (density) {
        density->setAllDimensionsEnabled(mode && (mode->getValue() == (int)PyroFieldForceMode::eScaled));
    }
    const KnobBoolPtr treatAsWind = _treatAsWind.lock();
    if (const KnobDoublePtr joinSpeed = _joinSpeed.lock()) {
        joinSpeed->setSecret(!(treatAsWind && treatAsWind->getValue()));
    }
}

bool
PyroFieldForce::knobChanged(KnobI* k,
                            ValueChangedReasonEnum /*reason*/,
                            ViewSpec /*view*/,
                            double /*time*/,
                            bool /*originatedFromMainThread*/)
{
    const KnobChoicePtr mode = _mode.lock();
    const KnobBoolPtr treatAsWind = _treatAsWind.lock();
    if ((mode && (k == mode.get())) || (treatAsWind && (k == treatAsWind.get()))) {
        refreshEnabledKnobs();

        return true;
    }

    return false;
}

void
PyroFieldForce::onKnobsLoaded()
{
    refreshEnabledKnobs();
}

// A new node loads no knobs, so its enabled states come from the defaults here.
void
PyroFieldForce::onEffectCreated(bool /*mayCreateFileDialog*/,
                                const CreateNodeArgs& /*args*/)
{
    refreshEnabledKnobs();
}

NATRON_NAMESPACE_EXIT
