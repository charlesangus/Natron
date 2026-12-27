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

#include "SceneArrangeDialog.h"

#include <algorithm>
#include <limits>
#include <utility>

#include <QCheckBox>
#include <QDialogButtonBox>
#include <QDoubleSpinBox>
#include <QFormLayout>
#include <QPushButton>
#include <QSpinBox>
#include <QVBoxLayout>

NATRON_NAMESPACE_ENTER

namespace {
QDoubleSpinBox*
makeAmount(QWidget* parent,
           const char* name,
           double maximum,
           double step,
           double value,
           const QString& suffix,
           const QString& tip)
{
    QDoubleSpinBox* box = new QDoubleSpinBox(parent);
    box->setObjectName(QString::fromUtf8(name));
    box->setDecimals(3);
    box->setRange(0., maximum);
    box->setSingleStep(step);
    box->setValue(value);
    box->setSuffix(suffix);
    box->setToolTip(tip);

    return box;
}
} // anonymous namespace

SceneArrangeDialog::SceneArrangeDialog(QWidget* parent)
    : QDialog(parent)
{
    setObjectName(QString::fromUtf8("sceneArrangeDialog"));
    setWindowTitle(tr("Randomize"));
    setModal(false);

    QVBoxLayout* layout = new QVBoxLayout(this);
    QFormLayout* form = new QFormLayout();
    layout->addLayout(form);

    const char* const translateNames[] = { "translateX", "translateY", "translateZ" };
    const char* const rotateNames[] = { "rotateX", "rotateY", "rotateZ" };
    const QString axisLetters[] = { QString::fromUtf8("X"), QString::fromUtf8("Y"), QString::fromUtf8("Z") };
    for (int axis = 0; axis < 3; ++axis) {
        _translate[axis] = makeAmount(this, translateNames[axis], 1e6, 0.1, 0., QString(),
                                      tr("Each item moves by up to this much either way along %1, in world units.").arg(axisLetters[axis]));
        form->addRow(tr("Translate %1").arg(axisLetters[axis]), _translate[axis]);
    }
    for (int axis = 0; axis < 3; ++axis) {
        _rotate[axis] = makeAmount(this, rotateNames[axis], 180., 5., 0., QString::fromUtf8(" deg"),
                                   tr("Each item turns by up to this many degrees either way about the world %1 axis, "
                                      "around its own centre.")
                                       .arg(axisLetters[axis]));
        form->addRow(tr("Rotate %1").arg(axisLetters[axis]), _rotate[axis]);
    }
    _upAxisOnly = new QCheckBox(tr("Up Axis Only"), this);
    _upAxisOnly->setObjectName(QString::fromUtf8("upAxisOnly"));
    _upAxisOnly->setToolTip(tr("Rotate only about the snapping up axis, so items stay standing on the ground."));
    form->addRow(QString(), _upAxisOnly);
    _scaleMin = makeAmount(this, "uniformScaleMin", 1e6, 0.05, 1., QString(),
                           tr("The smallest uniform scale an item is given, about its own centre."));
    _scaleMin->setMinimum(0.001);
    form->addRow(tr("Uniform Scale Min"), _scaleMin);
    _scaleMax = makeAmount(this, "uniformScaleMax", 1e6, 0.05, 1., QString(),
                           tr("The largest uniform scale an item is given, about its own centre."));
    _scaleMax->setMinimum(0.001);
    form->addRow(tr("Uniform Scale Max"), _scaleMax);
    _seed = new QSpinBox(this);
    _seed->setObjectName(QString::fromUtf8("seed"));
    _seed->setRange(0, std::numeric_limits<int>::max());
    _seed->setValue(1);
    _seed->setToolTip(tr("The same seed and selection always give the same result."));
    form->addRow(tr("Seed"), _seed);

    QDialogButtonBox* buttons = new QDialogButtonBox(this);
    _applyButton = buttons->addButton(tr("Apply"), QDialogButtonBox::ApplyRole);
    _applyButton->setObjectName(QString::fromUtf8("apply"));
    _applyButton->setToolTip(tr("Randomize the selection with these settings, as one undo step."));
    _rerollButton = buttons->addButton(tr("Re-roll"), QDialogButtonBox::ActionRole);
    _rerollButton->setObjectName(QString::fromUtf8("reroll"));
    _rerollButton->setToolTip(tr("Move to the next seed and draw again. Straight after an Apply or Re-roll it replaces "
                                 "that draw, starting from the same positions, still one undo step."));
    QPushButton* close = buttons->addButton(QDialogButtonBox::Close);
    close->setObjectName(QString::fromUtf8("close"));
    layout->addWidget(buttons);

    QObject::connect(_upAxisOnly, &QCheckBox::toggled, this, [this]() {
        refreshRotateFields();
    });
    QObject::connect(_scaleMin, &QDoubleSpinBox::valueChanged, this, [this](double value) {
        if (_scaleMax->value() < value) {
            _scaleMax->setValue(value);
        }
    });
    QObject::connect(_scaleMax, &QDoubleSpinBox::valueChanged, this, [this](double value) {
        if (_scaleMin->value() > value) {
            _scaleMin->setValue(value);
        }
    });
    QObject::connect(_applyButton, &QPushButton::clicked, this, [this]() {
        if (_apply) {
            _apply(getCommand());
        }
    });
    QObject::connect(_rerollButton, &QPushButton::clicked, this, [this]() {
        _seed->setValue((_seed->value() < _seed->maximum()) ? (_seed->value() + 1) : 0);
        if (_reroll) {
            _reroll(getCommand());
        }
    });
    QObject::connect(close, &QPushButton::clicked, this, &QDialog::close);
    refreshRotateFields();
}

void
SceneArrangeDialog::setApply(Callback apply)
{
    _apply = std::move(apply);
}

void
SceneArrangeDialog::setReroll(Callback reroll)
{
    _reroll = std::move(reroll);
}

void
SceneArrangeDialog::setUpAxis(int axis)
{
    _upAxis = std::clamp(axis, 0, 2);
    refreshRotateFields();
}

void
SceneArrangeDialog::refreshRotateFields()
{
    for (int axis = 0; axis < 3; ++axis) {
        _rotate[axis]->setEnabled(!_upAxisOnly->isChecked() || (axis == _upAxis));
    }
}

SceneArrange::Command
SceneArrangeDialog::getCommand() const
{
    SceneArrange::Command command;

    command.kind = SceneArrange::eKindRandomize;
    for (int axis = 0; axis < 3; ++axis) {
        command.translateRange[axis] = _translate[axis]->value();
        command.rotateRange[axis] = _rotate[axis]->value();
    }
    command.upAxisOnly = _upAxisOnly->isChecked();
    command.upAxis = _upAxis;
    command.scaleMin = _scaleMin->value();
    command.scaleMax = _scaleMax->value();
    command.seed = (std::uint64_t)_seed->value();

    return command;
}

NATRON_NAMESPACE_EXIT
