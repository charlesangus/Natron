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

#ifndef NATRON_GUI_SCENEARRANGEDIALOG_H
#define NATRON_GUI_SCENEARRANGEDIALOG_H

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <functional>

#include <QCoreApplication>
#include <QDialog>

#include "Gui/SceneArrange.h"

class QCheckBox;
class QDoubleSpinBox;
class QPushButton;
class QSpinBox;

NATRON_NAMESPACE_ENTER

/**
 * @brief The 3D viewer's Randomize popup: ranges for translate, rotate and uniform scale plus a
 * seed. Apply randomizes the selection as one undo step; Re-roll moves to the next seed and
 * draws again from where the last Apply started.
 **/
class SceneArrangeDialog
    : public QDialog {
    Q_DECLARE_TR_FUNCTIONS(SceneArrangeDialog)

public:
    using Callback = std::function<void(const SceneArrange::Command&)>;

    explicit SceneArrangeDialog(QWidget* parent);

    void setApply(Callback apply);
    void setReroll(Callback reroll);

    /// The axis Up Axis Only rotates about, 0, 1 or 2 for X, Y or Z.
    void setUpAxis(int axis);

    SceneArrange::Command getCommand() const;

private:
    void refreshRotateFields();

    Callback _apply;
    Callback _reroll;
    int _upAxis = 1;
    QDoubleSpinBox* _translate[3] = { nullptr, nullptr, nullptr };
    QDoubleSpinBox* _rotate[3] = { nullptr, nullptr, nullptr };
    QCheckBox* _upAxisOnly = nullptr;
    QDoubleSpinBox* _scaleMin = nullptr;
    QDoubleSpinBox* _scaleMax = nullptr;
    QSpinBox* _seed = nullptr;
    QPushButton* _applyButton = nullptr;
    QPushButton* _rerollButton = nullptr;
};

NATRON_NAMESPACE_EXIT

#endif // NATRON_GUI_SCENEARRANGEDIALOG_H
