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

#ifndef Gui_SceneToolBar_h
#define Gui_SceneToolBar_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <functional>
#include <vector>

#include <QPointer>
#include <QString>
#include <QWidget>

class QButtonGroup;
class QDoubleSpinBox;
class QSpinBox;
class QToolButton;

NATRON_NAMESPACE_ENTER

class SceneViewport;

/**
 * @brief The 3D view's left bar: the transform tools, the node handle tool, the transform space
 * and pivot menus, the geometry pick modes, snapping, then the UV view's align and straighten menus and display options. The node handle tool shows the handle the node being edited offers
 * (NodeViewerContext::registerHandleTool()), and is disabled while there is none. The snap button
 * turns snapping on and off; its menu, shown on a right-click or a held press, picks the mode and
 * sets the increments, or in the UV view the UV snap targets, the grid spacing and the pixel resolution.
 **/
class SceneToolBar
    : public QWidget {
public:
    explicit SceneToolBar(QWidget* parent);

    // The view whose tool the buttons pick and show; set once it exists.
    void setViewport(SceneViewport* viewport);

    /**
     * @brief Whether the buttons act: the transform tools while the 3D view is shown, the pick
     * modes while it shows geometry. Buttons that cannot act are disabled, never hidden, so the
     * bar keeps its layout.
     **/
    void setActive(bool shown, bool geometry);

    // Shows the pick mode, a GeoComponentEnum, without calling the pick mode callback.
    void setPickMode(int mode);

    // Called with the pick mode the user chose.
    void setPickModeCallback(const std::function<void(int)>& callback);

private:
    void refreshTools();
    // Checks the button of the pick mode shown, or Vertices while the UV view picks them, and
    // enables Vertices only in the UV view.
    void refreshPickMode();
    void refreshNodeHandle();
    QToolButton* makeSnapButton();

    QPointer<SceneViewport> _viewport;
    // In the order of the view's transform tool actions.
    std::vector<QToolButton*> _toolButtons;
    QToolButton* _nodeHandle = nullptr;
    QToolButton* _snap = nullptr;
    // The UV view's attribute and Show Points menu.
    QToolButton* _uvAttribute = nullptr;
    // The UV view's texture input menu, with the opacity box.
    QToolButton* _uvTexture = nullptr;
    QDoubleSpinBox* _uvTextureOpacity = nullptr;
    // The UV view's stretch metric menu: Off, Area, Angle.
    QToolButton* _uvStretch = nullptr;
    QToolButton* _uvChecker = nullptr;
    // The UV view's align and straighten menus, acting on the open GeoUVEdit's selection.
    QToolButton* _uvAlign = nullptr;
    QToolButton* _uvStraighten = nullptr;
    // The translate, rotate and scale increments in the snap menu.
    std::vector<QDoubleSpinBox*> _snapSteps;
    // The UV view's grid spacing and pixel resolution in the snap menu.
    QDoubleSpinBox* _snapUVGridSpacing = nullptr;
    QSpinBox* _snapUVPixelWidth = nullptr;
    QSpinBox* _snapUVPixelHeight = nullptr;
    std::vector<QToolButton*> _menuButtons;
    // What _nodeHandle's tooltip says, to set it only when it changes.
    QString _nodeHandleTip;
    QButtonGroup* _pickModes;
    // The id of the Vertices button in _pickModes, outside GeoComponentEnum: the 3D view has no
    // vertex pick mode, only the UV view does.
    static constexpr int kPickVerticesId = 1000;
    QToolButton* _pickVertices = nullptr;
    QToolButton* _uvTearOff = nullptr;
    QString _uvTearOffTip;
    // The Cut and Sew seam tools, shown while a GeoUVFlatten panel is open.
    QToolButton* _uvSeamCut = nullptr;
    QToolButton* _uvSeamSew = nullptr;
    // The GeoComponentEnum last shown by setPickMode().
    int _pickMode = 0;
    std::function<void(int)> _pickModeCallback;
    bool _shown = false;
    bool _geometry = false;
};

NATRON_NAMESPACE_EXIT

#endif // Gui_SceneToolBar_h
