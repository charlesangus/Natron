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

#ifndef Gui_AnchorPicker_h
#define Gui_AnchorPicker_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <memory>

#include <QDialog>
#include <QPointF>

#include "Gui/GuiFwd.h"

NATRON_NAMESPACE_ENTER

/**
 * @brief A frameless popup listing the anchors, and in find mode the labelled backdrops, of a node
 * graph's current level, filtered by what is typed. Up and Down move the selection, Enter accepts
 * and Escape closes. It deletes itself when closed.
 **/
class AnchorPicker
    : public QDialog {
    GCC_DIAG_SUGGEST_OVERRIDE_OFF
    Q_OBJECT
    GCC_DIAG_SUGGEST_OVERRIDE_ON

public:
    enum Mode {
        // The pick is jumped to.
        eModeFind,
        // A link to the picked anchor is created at the scene position.
        eModeLink
    };

    AnchorPicker(NodeGraph* graph,
                 Mode mode,
                 const QPointF& scenePos,
                 QWidget* parent);

    ~AnchorPicker() override;

private Q_SLOTS:

    void onFilterChanged(const QString& filter);
    void acceptCurrent();

private:
    bool eventFilter(QObject* watched, QEvent* event) override;

    struct Implementation;
    std::unique_ptr<Implementation> _imp;
};

NATRON_NAMESPACE_EXIT

#endif // Gui_AnchorPicker_h
