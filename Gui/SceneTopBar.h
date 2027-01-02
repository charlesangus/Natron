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

#ifndef Gui_SceneTopBar_h
#define Gui_SceneTopBar_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <vector>

#include <QPointer>
#include <QWidget>

#include "Engine/EngineFwd.h"

class QAction;
class QComboBox;
class QFrame;
class QHBoxLayout;
class QSlider;
class QToolButton;
class QWidgetAction;

NATRON_NAMESPACE_ENTER

class Button;
class ClippingRow;
class Label;
class OverflowBar;
class SceneViewport;
class SpinBox;

/**
 * @brief The 3D view's top bar: the renderer, look-through, view and clipping menus, the
 * progressive render controls, and the tool options of the scene node the viewer targets,
 * including the UV view's Tear Off, Align, Straighten, Cut and Sew tools of the node edited there.
 **/
class SceneTopBar
    : public QWidget {
public:
    explicit SceneTopBar(QWidget* parent);

    // The view whose menus the buttons open; set once it exists.
    void setViewport(SceneViewport* viewport);

    /**
     * @brief Whether the menus act, and whether the renderer refines progressively. The
     * progressive controls hide under a renderer that does not; the bar's height stays, so the 3D
     * view never resizes, which would rescale its fitted framing.
     **/
    void setActive(bool shown, bool progressive);

    SpinBox* getMaxSamplesBox() const;
    Button* getRefinementPausedButton() const;
    Button* getRenderEverythingButton() const;
    Button* getRenderRegionButton() const;
    Label* getRefineSamplesLabel() const;

    // The plate controls, enabled only while the view looks through a camera.
    Button* getPlateButton() const;
    QComboBox* getPlateInputBox() const;
    QSlider* getPlateOpacitySlider() const;

    /**
     * @brief The label of the node whose plate source override is in force, empty when none is.
     * While one is, the plate button and input choice are disabled and the button's tooltip
     * names the node.
     **/
    void setPlateOverrideOwner(const QString& owner);

    /**
     * @brief Adds the viewer controls of node to the tool options, after a divider and node's
     * label, which follows renames. The divider and label show while container does; the area
     * takes no room while empty.
     **/
    void addToolOptions(QWidget* container, const NodePtr& node);

    // Whether container is in the tool options.
    bool hasToolOptions(QWidget* container) const;

    void removeToolOptions(QWidget* container);

    // At least the buttons' height whatever is shown, so hiding controls never moves the view.
    QSize sizeHint() const override;
    QSize minimumSizeHint() const override;

protected:
    bool eventFilter(QObject* watched, QEvent* event) override;

private:
    struct ToolOptionsEntry {
        QWidget* container;
        QFrame* divider;
        Label* name;
    };

    void refreshToolOptions();
    void fitToolOptions();
    void refreshUVStandIns();
    void refreshView();
    // Enabled while the tool can be used or is on, so it can always be turned off; the tooltip
    // says why it is disabled or read-only.
    void refreshRenderRegionButton();
    void refreshUVTools();
    void refreshPlateEnabled();

    QPointer<SceneViewport> _viewport;
    OverflowBar* _bar;
    QToolButton* _menus[3];
    Button* _plate;
    QWidgetAction* _plateItem;
    QComboBox* _plateInput;
    QAction* _plateInputItem;
    QSlider* _plateOpacity;
    QWidgetAction* _plateOpacityItem;
    QString _plateOverrideOwner;
    bool _active;
    SpinBox* _maxSamples;
    QWidgetAction* _maxSamplesItem;
    QWidgetAction* _refinementPausedItem;
    QWidgetAction* _renderEverythingItem;
    QWidgetAction* _renderRegionItem;
    QWidgetAction* _refineSamplesItem;
    Button* _refinementPaused;
    Button* _renderEverything;
    Button* _renderRegion;
    Label* _refineSamples;
    ClippingRow* _toolOptions;
    QHBoxLayout* _toolOptionsLayout;
    std::vector<ToolOptionsEntry> _toolOptionsEntries;
    // The view's own tools for the GeoUVEdit or GeoUVFlatten it edits in UV mode, which have no
    // parameters for the tool options to show.
    OverflowBar* _uvBar;
    Label* _uvToolsNode;
    QAction* _uvToolsNodeItem;
    QToolButton* _uvTearOff;
    QAction* _uvTearOffItem;
    QToolButton* _uvAlign;
    QAction* _uvAlignItem;
    QToolButton* _uvStraighten;
    QAction* _uvStraightenItem;
    QString _uvTearOffTip;
    QToolButton* _uvSeamCut;
    QAction* _uvSeamCutItem;
    QToolButton* _uvSeamSew;
    QAction* _uvSeamSewItem;
};

NATRON_NAMESPACE_EXIT

#endif // Gui_SceneTopBar_h
