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

#include "SceneToolBar.h"

#include <QAction>
#include <QActionGroup>
#include <QButtonGroup>
#include <QCoreApplication>
#include <QDoubleSpinBox>
#include <QFormLayout>
#include <QFrame>
#include <QMenu>
#include <QSignalBlocker>
#include <QSpinBox>
#include <QToolButton>
#include <QVBoxLayout>
#include <QWidgetAction>

#include "Engine/AppManager.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Geometry/GeoViewerLayer.h"
#include "Engine/Settings.h"
#include "Gui/ActionShortcuts.h"
#include "Gui/GuiDensity.h"
#include "Gui/NodeViewerContext.h"
#include "Gui/SceneBarCommon.h"
#include "Gui/SceneViewport.h"

NATRON_NAMESPACE_ENTER

namespace {

const char* const kNodeHandleIcon = "natron/handle-transform.svg";
// The script name of the view's node handle tool action.
const char* const kNodeHandleActionName = "nodeHandle";

QString
noNodeHandleTip()
{
    return QCoreApplication::translate("SceneToolBar", "Node Handle: draws the handle of the node being edited. "
                                                       "No node with its settings panel open offers one.");
}

QString
uvTearOffTip()
{
    return QCoreApplication::translate("SceneToolBar", "Tear Off: moving selected edges or faces in the UV view moves only their own corners, tearing them "
                                                       "away from the faces around them, instead of dragging the shared corners along. Hold Shift as a drag "
                                                       "starts to flip it for that drag. Acts on the GeoUVEdit whose settings panel is open.");
}

} // namespace

SceneToolBar::SceneToolBar(QWidget* parent)
    : QWidget(parent)
    , _pickModes(new QButtonGroup(this))
{
    setObjectName(QString::fromUtf8("sceneToolBar"));
    setFixedWidth(TO_DPIX(SceneBar::kBarSize));
    QVBoxLayout* layout = new QVBoxLayout(this);
    layout->setContentsMargins(TO_DPIX(2), TO_DPIY(2), TO_DPIX(2), TO_DPIY(2));
    layout->setSpacing(TO_DPIY(NATRON_DENSITY_TOOLBAR_SPACING));

    // The names match the view's transform tool actions, whose order they keep.
    const struct
    {
        const char* name;
        const char* icon;
        const char* shortcut;
        QString tip;
    } tools[] = {
        { "sceneToolSelect", "lucide/mouse-pointer-2.svg", kShortcutIDActionViewer3DSelectTool,
          tr("Select: a click or marquee picks, with no transform handle drawn.") },
        { "sceneToolTranslate", "lucide/move.svg", kShortcutIDActionViewer3DTranslateTool,
          tr("Translate: draws the move handle on the selection.") },
        { "sceneToolRotate", "lucide/rotate-ccw.svg", kShortcutIDActionViewer3DRotateTool,
          tr("Rotate: draws the rotate handle on the selection.") },
        { "sceneToolScale", "lucide/expand.svg", kShortcutIDActionViewer3DScaleTool,
          tr("Scale: draws the scale handle on the selection.") },
        { "sceneToolTransform", "natron/transform-combined.svg", kShortcutIDActionViewer3DTransformTool,
          tr("Transform: draws move arrows and planes, rotate rings and scale boxes together on the selection. "
             "Its right-click menu holds the handle's options.") },
    };
    for (const auto& tool : tools) {
        QToolButton* button = SceneBar::makeIconButton(this, tool.name, tool.icon, true);
        SceneBar::setShortcutTip(button, kShortcutGroupViewer3D, tool.shortcut, SceneBar::tipWithShortcut(tool.tip));
        const int index = int(_toolButtons.size());
        QObject::connect(button, &QToolButton::clicked, this, [this, index]() {
            if (_viewport && (index < _viewport->getTransformToolActions().size())) {
                _viewport->getTransformToolActions()[index]->trigger();
            }
            refreshTools();
        });
        _toolButtons.push_back(button);
        layout->addWidget(button, 0, Qt::AlignHCenter);
    }
    _nodeHandle = SceneBar::makeIconButton(this, "sceneToolNodeHandle", kNodeHandleIcon, true);
    SceneBar::setShortcutTip(_nodeHandle, kShortcutGroupViewer3D, kShortcutIDActionViewer3DNodeHandleTool, SceneBar::tipWithShortcut(noNodeHandleTip()));
    QObject::connect(_nodeHandle, &QToolButton::clicked, this, [this]() {
        if (_viewport) {
            for (QAction* action : _viewport->getTransformToolActions()) {
                if (action->objectName() == QLatin1String(kNodeHandleActionName)) {
                    action->trigger();
                }
            }
        }
        refreshTools();
    });
    layout->addWidget(_nodeHandle, 0, Qt::AlignHCenter);

    // The menus show the view's own actions, so they agree with its context menu.
    const struct
    {
        const char* name;
        const char* icon;
        QString tip;
        bool space;
    } menus[] = {
        { "sceneToolSpace", "natron/transform-space.svg", tr("Space: whether the handles point along the world's axes, "
                                                             "the current prim's or its parent's."),
          true },
        { "sceneToolPivot", "lucide/locate-fixed.svg", tr("Pivot: where the handles sit: the centre of the selection, "
                                                          "the current prim's origin, or a pivot moved in pivot mode."),
          false },
    };
    for (const auto& entry : menus) {
        QToolButton* button = SceneBar::makeIconButton(this, entry.name, entry.icon, false);
        button->setToolTip(entry.tip);
        QMenu* menu = new QMenu(button);
        menu->setObjectName(QString::fromUtf8(entry.name) + QString::fromUtf8("Menu"));
        button->setMenu(menu);
        button->setPopupMode(QToolButton::InstantPopup);
        const bool space = entry.space;
        QObject::connect(menu, &QMenu::aboutToShow, this, [this, menu, space]() {
            menu->clear();
            if (_viewport) {
                menu->addActions(space ? _viewport->getTransformSpaceActions() : _viewport->getTransformPivotActions());
            }
        });
        _menuButtons.push_back(button);
        layout->addWidget(button, 0, Qt::AlignHCenter);
    }

    layout->addWidget(SceneBar::makeSeparator(this, true));

    const QString pickTip = tr("What a click or marquee in the 3D view selects of the geometry shown.");
    _pickModes->setExclusive(true);
    const struct
    {
        GeoComponentEnum mode;
        const char* name;
        const char* icon;
        const char* shortcut;
        QString tip;
    } picks[] = {
        { eGeoComponentObjects, "geoPickObjects", "lucide/box.svg", kShortcutIDActionViewer3DPickObjects, tr("Objects: selects whole prims.") },
        { eGeoComponentPoints, "geoPickPoints", "natron/pick-points.svg", kShortcutIDActionViewer3DPickPoints,
          tr("Points: selects points, marking every point to pick from.") },
        { eGeoComponentEdges, "geoPickEdges", "natron/pick-edges.svg", kShortcutIDActionViewer3DPickEdges,
          tr("Edges: selects the edges of polygons, as pairs of points.") },
        { eGeoComponentPrimitives, "geoPickPrimitives", "natron/pick-primitives.svg", kShortcutIDActionViewer3DPickPrimitives,
          tr("Primitives: selects primitives; a packed primitive is picked whole.") },
    };
    for (const auto& pick : picks) {
        QToolButton* button = SceneBar::makeIconButton(this, pick.name, pick.icon, true);
        button->setChecked(pick.mode == eGeoComponentObjects);
        SceneBar::setShortcutTip(button, kShortcutGroupViewer3D, pick.shortcut, SceneBar::tipWithShortcut(pick.tip + QString::fromUtf8(" ") + pickTip));
        _pickModes->addButton(button, int(pick.mode));
        layout->addWidget(button, 0, Qt::AlignHCenter);
    }
    _pickVertices = SceneBar::makeIconButton(this, "uvPickVertices", "natron/pick-vertices.svg", true);
    SceneBar::setShortcutTip(_pickVertices, kShortcutGroupViewer3D, kShortcutIDActionViewer3DUVPickVertices,
                             SceneBar::tipWithShortcut(tr("Vertices: selects single corners of faces, so that moving one side of a seam tears it. "
                                                          "Acts in the UV view; the 3D view picks points meanwhile.")));
    _pickModes->addButton(_pickVertices, kPickVerticesId);
    layout->addWidget(_pickVertices, 0, Qt::AlignHCenter);
    _uvTearOff = SceneBar::makeIconButton(this, "uvTearOff", "natron/uv-tear-off.svg", true);
    _uvTearOffTip = QString::fromStdString(SceneBar::tipWithShortcut(uvTearOffTip()));
    SceneBar::setShortcutTip(_uvTearOff, kShortcutGroupViewer3D, kShortcutIDActionViewer3DUVTearOff, _uvTearOffTip.toStdString());
    QObject::connect(_uvTearOff, &QToolButton::toggled, this, [this](bool on) {
        if (_viewport) {
            _viewport->setUVTearOff(on);
        }
    });
    layout->addWidget(_uvTearOff, 0, Qt::AlignHCenter);
    const struct
    {
        QToolButton** button;
        const char* name;
        const char* icon;
        const char* tool;
        QString tip;
    } seamTools[] = {
        { &_uvSeamCut, "uvSeamCut", "natron/uv-cut.svg", "cut",
          tr("Cut: adds the edges clicked, in the 3D view or the UV view, to the Seams of the GeoUVFlatten whose settings panel is open, "
             "so that the flatten splits the surface along them. With Quick Selection off (right-click the viewer), select edges and press Enter instead. "
             "Each cut is one undoable edit of Seams.") },
        { &_uvSeamSew, "uvSeamSew", "natron/uv-sew.svg", "sew",
          tr("Sew: takes the seam edges clicked, on either side of the split in the UV view or in the 3D view, out of the Seams of the GeoUVFlatten "
             "whose settings panel is open, joining the surface there again. With Quick Selection off (right-click the viewer), select edges and press Enter instead. "
             "Each sew is one undoable edit of Seams.") },
    };
    for (const auto& entry : seamTools) {
        QToolButton* button = SceneBar::makeIconButton(this, entry.name, entry.icon, true);
        button->setToolTip(entry.tip);
        const QString tool = QString::fromLatin1(entry.tool);
        QObject::connect(button, &QToolButton::clicked, this, [this, tool](bool on) {
            if (_viewport) {
                _viewport->setUVSeamTool(on ? tool : QString());
            }
        });
        button->setVisible(false);
        *entry.button = button;
        layout->addWidget(button, 0, Qt::AlignHCenter);
    }
    QObject::connect(_pickModes, &QButtonGroup::idClicked, this, [this](int mode) {
        if (mode == kPickVerticesId) {
            if (_viewport) {
                _viewport->setUVPickVertices(true);
            }
        } else if (_pickModeCallback) {
            _pickModeCallback(mode);
        }
    });

    layout->addWidget(SceneBar::makeSeparator(this, true));
    layout->addWidget(makeSnapButton(), 0, Qt::AlignHCenter);

    layout->addWidget(SceneBar::makeSeparator(this, true));
    const struct
    {
        QToolButton** button;
        const char* name;
        const char* icon;
        QString tip;
        bool straighten;
    } uvOperations[] = {
        { &_uvAlign, "sceneUVAlign", "natron/uv-align.svg",
          tr("UV Align: moves the selected uvs to the smallest, the largest or the middle u or v of the selection, "
             "as one undoable edit of the GeoUVEdit whose settings panel is open. Acts in the UV view."),
          false },
        { &_uvStraighten, "sceneUVStraighten", "natron/uv-straighten.svg",
          tr("UV Straighten: moves the points of the selected open chain of edges, or of the edges between the selected "
             "points or vertices, onto the line fitted through them. UV Straighten keeps the length of each edge of the chain, "
             "UV Straighten Evenly spaces the points equally between the ends. A chain along a UV seam is refused. One undoable edit of the GeoUVEdit whose settings "
             "panel is open; a chain that branches or closes is refused. Acts in the UV view."),
          true },
    };
    for (const auto& entry : uvOperations) {
        QToolButton* button = SceneBar::makeIconButton(this, entry.name, entry.icon, false);
        button->setToolTip(entry.tip);
        QMenu* menu = new QMenu(button);
        menu->setObjectName(QString::fromUtf8(entry.name) + QString::fromUtf8("Menu"));
        button->setMenu(menu);
        button->setPopupMode(QToolButton::InstantPopup);
        const bool straighten = entry.straighten;
        QObject::connect(menu, &QMenu::aboutToShow, this, [this, menu, straighten]() {
            menu->clear();
            if (_viewport) {
                _viewport->refreshActionShortcuts();
                const QList<QAction*>& actions = straighten ? _viewport->getUVStraightenActions() : _viewport->getUVAlignActions();
                if (straighten) {
                    menu->addActions(actions);
                } else {
                    menu->addActions(actions.mid(0, 3));
                    menu->addSeparator();
                    menu->addActions(actions.mid(3));
                }
            }
        });
        *entry.button = button;
        layout->addWidget(button, 0, Qt::AlignHCenter);
    }

    layout->addWidget(SceneBar::makeSeparator(this, true));
    _uvAttribute = SceneBar::makeIconButton(this, "sceneUVAttribute", "natron/checkerboard.svg", false);
    _uvAttribute->setToolTip(tr("UV Attribute: the uv attribute or texcoord primvar the UV view draws, "
                                "and whether it shows the points. Acts in the UV view."));
    QMenu* uvMenu = new QMenu(_uvAttribute);
    uvMenu->setObjectName(QString::fromUtf8("sceneUVAttributeMenu"));
    _uvAttribute->setMenu(uvMenu);
    _uvAttribute->setPopupMode(QToolButton::InstantPopup);
    QObject::connect(uvMenu, &QMenu::aboutToShow, this, [this, uvMenu]() {
        if (_viewport) {
            _viewport->populateUVAttributeMenu(uvMenu);
        } else {
            uvMenu->clear();
        }
    });
    layout->addWidget(_uvAttribute, 0, Qt::AlignHCenter);

    _uvTexture = SceneBar::makeIconButton(this, "sceneUVTexture", "lucide/image.svg", false);
    _uvTexture->setToolTip(tr("UV Texture: the viewer input whose image the UV view shows on the 0-1 tile under the "
                              "wireframe, and how opaque it is. Acts in the UV view."));
    QMenu* uvTextureMenu = new QMenu(_uvTexture);
    uvTextureMenu->setObjectName(QString::fromUtf8("sceneUVTextureMenu"));
    _uvTexture->setMenu(uvTextureMenu);
    _uvTexture->setPopupMode(QToolButton::InstantPopup);
    // Parented to the button, so clearing the menu keeps it.
    QWidget* opacityRow = new QWidget(_uvTexture);
    QFormLayout* opacityForm = new QFormLayout(opacityRow);
    _uvTextureOpacity = new QDoubleSpinBox(opacityRow);
    _uvTextureOpacity->setObjectName(QString::fromUtf8("sceneUVTextureOpacity"));
    _uvTextureOpacity->setRange(0., 1.);
    _uvTextureOpacity->setDecimals(2);
    _uvTextureOpacity->setSingleStep(0.05);
    _uvTextureOpacity->setKeyboardTracking(false);
    opacityForm->addRow(tr("Opacity"), _uvTextureOpacity);
    QObject::connect(_uvTextureOpacity, &QDoubleSpinBox::valueChanged, this, [this](double value) {
        if (_viewport) {
            _viewport->setUVTextureOpacity(value);
        }
    });
    QWidgetAction* opacityAction = new QWidgetAction(_uvTexture);
    opacityAction->setDefaultWidget(opacityRow);
    QObject::connect(uvTextureMenu, &QMenu::aboutToShow, this, [this, uvTextureMenu, opacityAction]() {
        uvTextureMenu->clear();
        if (!_viewport) {
            return;
        }
        const int current = _viewport->getUVTextureInput();
        const int count = _viewport->getUVTextureInputCount();
        for (int input = 0; input <= count; ++input) {
            QAction* action = uvTextureMenu->addAction((input == 0) ? tr("None") : QString::number(input));
            action->setCheckable(true);
            action->setChecked(input == current);
            QObject::connect(action, &QAction::triggered, this, [this, input]() {
                if (_viewport) {
                    _viewport->setUVTextureInput(input);
                }
            });
        }
        uvTextureMenu->addSeparator();
        {
            const QSignalBlocker blocker(_uvTextureOpacity);
            _uvTextureOpacity->setValue(_viewport->getUVTextureOpacity());
        }
        uvTextureMenu->addAction(opacityAction);
    });
    layout->addWidget(_uvTexture, 0, Qt::AlignHCenter);

    _uvStretch = SceneBar::makeIconButton(this, "sceneUVStretch", "lucide/palette.svg", false);
    _uvStretch->setToolTip(tr("Stretch: colours the faces by how much the uv layout distorts the surface. "
                              "Area is blue where uv area is squeezed and red where it is stretched, against the mesh average; "
                              "Angle is white where corner angles match the surface and red where they differ. "
                              "In the 3D view each face takes the colour of its worst triangle."));
    QMenu* uvStretchMenu = new QMenu(_uvStretch);
    uvStretchMenu->setObjectName(QString::fromUtf8("sceneUVStretchMenu"));
    _uvStretch->setMenu(uvStretchMenu);
    _uvStretch->setPopupMode(QToolButton::InstantPopup);
    QObject::connect(uvStretchMenu, &QMenu::aboutToShow, this, [this, uvStretchMenu]() {
        uvStretchMenu->clear();
        if (!_viewport) {
            return;
        }
        QActionGroup* group = new QActionGroup(uvStretchMenu);
        const QString current = _viewport->getUVStretchMode();
        const struct {
            const char* label;
            const char* mode;
        } entries[] = { { "Off", "off" }, { "Area", "area" }, { "Angle", "angle" } };
        for (const auto& entry : entries) {
            QAction* action = uvStretchMenu->addAction(tr(entry.label));
            action->setCheckable(true);
            action->setChecked(current == QLatin1String(entry.mode));
            action->setActionGroup(group);
            const QString mode = QString::fromLatin1(entry.mode);
            QObject::connect(action, &QAction::triggered, this, [this, mode]() {
                if (_viewport) {
                    _viewport->setUVStretchMode(mode);
                }
            });
        }
    });
    layout->addWidget(_uvStretch, 0, Qt::AlignHCenter);

    _uvChecker = SceneBar::makeIconButton(this, "sceneUVChecker", "lucide/table.svg", true);
    _uvChecker->setToolTip(tr("Checker: shows a labelled uv checker on the meshes in the 3D view and under the faces in the UV view, "
                              "over the uv attribute chosen for the UV view, to show how the layout lies on the surface. "
                              "Each UDIM tile the uvs cover, 1001 to 1100, gets its own image: 10 by 10 cells named by column "
                              "letter and row number, the tile number in the middle, red corner markers, bold centre lines, "
                              "a thick arrow towards +V and a thin one towards +U. Uvs outside those tiles show no checker. "
                              "A Stretch heat map shown at the same time wins over it in the 3D view."));
    QObject::connect(_uvChecker, &QToolButton::toggled, this, [this](bool on) {
        if (_viewport) {
            _viewport->setUVChecker(on);
        }
    });
    layout->addWidget(_uvChecker, 0, Qt::AlignHCenter);
    layout->addStretch();

    setActive(false, false);
}

QToolButton*
SceneToolBar::makeSnapButton()
{
    _snap = SceneBar::makeIconButton(this, "sceneToolSnap", "natron/snap.svg", true);
    SceneBar::setShortcutTip(_snap, kShortcutGroupViewer3D, kShortcutIDActionViewer3DSnapHold, SceneBar::tipWithShortcut(tr("Snapping: handle drags move onto the grid shown, or go in whole "
                                                                                                                            "increments, as its menu says. Ctrl snaps a drag to increments; "
                                                                                                                            "holding the key below snaps the other way while it is down. "
                                                                                                                            "In the UV view, handle drags snap to the uv grid, texture pixels, tile edges or other uvs instead, and pin drags to all but other uvs. "
                                                                                                                            "Right-click or hold for the mode and the increments, or in the UV view the targets.")));
    QObject::connect(_snap, &QToolButton::clicked, this, [this](bool on) {
        if (_viewport) {
            _viewport->setSnap(on);
        }
    });

    QMenu* menu = new QMenu(_snap);
    menu->setObjectName(QString::fromUtf8("sceneToolSnapMenu"));
    _snap->setMenu(menu);
    _snap->setPopupMode(QToolButton::DelayedPopup);
    _snap->setContextMenuPolicy(Qt::CustomContextMenu);
    QObject::connect(_snap, &QWidget::customContextMenuRequested, _snap, &QToolButton::showMenu);

    // Parented to the button, so clearing the menu keeps them.
    QWidget* steps = new QWidget(_snap);
    QFormLayout* form = new QFormLayout(steps);
    const struct
    {
        const char* name;
        QString label;
        double minimum;
        double maximum;
        int decimals;
        double singleStep;
        QString suffix;
    } fields[] = {
        { "snapTranslateStep", tr("Translate Step"), 0.000001, 1e6, 4, 0.1, QString() },
        { "snapRotateStep", tr("Rotate Step"), 0.001, 360., 3, 5., QString::fromUtf8("\u00b0") },
        { "snapScaleStep", tr("Scale Step"), 0.000001, 1e3, 4, 0.05, QString() },
    };
    for (const auto& field : fields) {
        QDoubleSpinBox* box = new QDoubleSpinBox(steps);
        box->setObjectName(QString::fromUtf8(field.name));
        box->setRange(field.minimum, field.maximum);
        box->setDecimals(field.decimals);
        box->setSingleStep(field.singleStep);
        box->setSuffix(field.suffix);
        box->setKeyboardTracking(false);
        _snapSteps.push_back(box);
        form->addRow(field.label, box);
        const int index = int(_snapSteps.size()) - 1;
        QObject::connect(box, &QDoubleSpinBox::valueChanged, this, [index](double value) {
            SettingsPtr settings = appPTR->getCurrentSettings();
            if (!settings) {
                return;
            }
            if (index == 0) {
                settings->setViewer3DSnapTranslateStep(value);
            } else if (index == 1) {
                settings->setViewer3DSnapRotateStep(value);
            } else {
                settings->setViewer3DSnapScaleStep(value);
            }
        });
    }
    QWidgetAction* stepsAction = new QWidgetAction(_snap);
    stepsAction->setDefaultWidget(steps);

    QWidget* uvFields = new QWidget(_snap);
    QFormLayout* uvForm = new QFormLayout(uvFields);
    _snapUVGridSpacing = new QDoubleSpinBox(uvFields);
    _snapUVGridSpacing->setObjectName(QString::fromUtf8("snapUVGridSpacing"));
    // Before the range, which QDoubleSpinBox rounds to the decimals.
    _snapUVGridSpacing->setDecimals(6);
    _snapUVGridSpacing->setRange(0.000001, 1e3);
    _snapUVGridSpacing->setSingleStep(0.0625);
    _snapUVGridSpacing->setKeyboardTracking(false);
    _snapUVGridSpacing->setToolTip(tr("Grid Spacing: the spacing, in uv units, of the grid drags snap to."));
    uvForm->addRow(tr("Grid Spacing"), _snapUVGridSpacing);
    QObject::connect(_snapUVGridSpacing, &QDoubleSpinBox::valueChanged, this, [this](double value) {
        if (_viewport) {
            _viewport->setUVSnapGridSpacing(value);
        }
    });
    const struct
    {
        QSpinBox** box;
        const char* name;
        QString label;
    } pixelFields[] = {
        { &_snapUVPixelWidth, "snapUVPixelWidth", tr("Pixel Width") },
        { &_snapUVPixelHeight, "snapUVPixelHeight", tr("Pixel Height") },
    };
    for (const auto& field : pixelFields) {
        QSpinBox* box = new QSpinBox(uvFields);
        box->setObjectName(QString::fromUtf8(field.name));
        box->setRange(0, 1 << 20);
        box->setKeyboardTracking(false);
        box->setToolTip(tr("Pixel Width and Pixel Height: the texture resolution Pixel snapping lands on the pixel corners of. "
                           "0 by 0 takes the image the UV view shows; with no image either, Pixel snaps to the grid. "
                           "One side 0 takes the other, for a square texture."));
        *field.box = box;
        uvForm->addRow(field.label, box);
        QObject::connect(box, &QSpinBox::valueChanged, this, [this]() {
            if (_viewport) {
                _viewport->setUVSnapPixelResolution(_snapUVPixelWidth->value(), _snapUVPixelHeight->value());
            }
        });
    }
    QWidgetAction* uvFieldsAction = new QWidgetAction(_snap);
    uvFieldsAction->setDefaultWidget(uvFields);

    QObject::connect(menu, &QMenu::aboutToShow, this, [this, menu, stepsAction, uvFieldsAction]() {
        menu->clear();
        if (_viewport && _viewport->isUVMode()) {
            const QList<QAction*>& actions = _viewport->getSnapActions();
            menu->addActions(actions.mid(0, 1));
            menu->addSeparator();
            menu->addActions(_viewport->getUVSnapActions());
            menu->addSeparator();
            if (SettingsPtr settings = appPTR->getCurrentSettings()) {
                const QSignalBlocker spacingBlocker(_snapUVGridSpacing);
                _snapUVGridSpacing->setValue(settings->getViewerUVSnapGridSpacing());
                const QSignalBlocker widthBlocker(_snapUVPixelWidth);
                _snapUVPixelWidth->setValue(settings->getViewerUVSnapPixelWidth());
                const QSignalBlocker heightBlocker(_snapUVPixelHeight);
                _snapUVPixelHeight->setValue(settings->getViewerUVSnapPixelHeight());
            }
            menu->addAction(uvFieldsAction);

            return;
        }
        if (_viewport) {
            const QList<QAction*>& actions = _viewport->getSnapActions();
            menu->addActions(actions.mid(0, 1));
            menu->addSeparator();
            menu->addActions(actions.mid(1));
            menu->addSeparator();
        }
        if (SettingsPtr settings = appPTR->getCurrentSettings()) {
            const double values[] = { settings->getViewer3DSnapTranslateStep(), settings->getViewer3DSnapRotateStep(), settings->getViewer3DSnapScaleStep() };
            for (std::size_t i = 0; i < _snapSteps.size(); ++i) {
                const QSignalBlocker blocker(_snapSteps[i]);
                _snapSteps[i]->setValue(values[i]);
            }
        }
        menu->addAction(stepsAction);
    });

    return _snap;
} // SceneToolBar::makeSnapButton

void
SceneToolBar::setViewport(SceneViewport* viewport)
{
    if (_viewport == viewport) {
        return;
    }
    if (_viewport) {
        QObject::disconnect(_viewport, nullptr, this, nullptr);
    }
    _viewport = viewport;
    if (_viewport) {
        QObject::connect(_viewport, &SceneViewport::displayStateChanged, this, [this]() { refreshTools(); });
    }
    refreshTools();
}

void
SceneToolBar::setActive(bool shown,
                        bool geometry)
{
    _shown = shown;
    for (QToolButton* button : _toolButtons) {
        button->setEnabled(shown && _viewport);
    }
    for (QToolButton* button : _menuButtons) {
        button->setEnabled(shown && _viewport);
    }
    _snap->setEnabled(shown && _viewport);
    _geometry = geometry;
    for (QAbstractButton* button : _pickModes->buttons()) {
        button->setEnabled(shown && geometry && _viewport);
    }
    refreshTools();
}

void
SceneToolBar::setPickMode(int mode)
{
    _pickMode = mode;
    refreshPickMode();
}

void
SceneToolBar::refreshPickMode()
{
    const QSignalBlocker blocker(_pickModes);
    const bool uv = _viewport && _viewport->isUVMode();

    _pickVertices->setEnabled(_shown && _geometry && uv);
    if (QAbstractButton* button = _pickModes->button((uv && _viewport->getUVPickVertices()) ? kPickVerticesId : _pickMode)) {
        button->setChecked(true);
    }
}

void
SceneToolBar::setPickModeCallback(const std::function<void(int)>& callback)
{
    _pickModeCallback = callback;
}

void
SceneToolBar::refreshTools()
{
    const QList<QAction*> actions = _viewport ? _viewport->getTransformToolActions() : QList<QAction*>();
    const QAction* nodeHandleAction = nullptr;
    for (const QAction* action : actions) {
        if (action->objectName() == QLatin1String(kNodeHandleActionName)) {
            nodeHandleAction = action;
        }
    }
    for (std::size_t i = 0; i < _toolButtons.size(); ++i) {
        SceneBar::showActionChecked(_toolButtons[i], (int(i) < actions.size()) ? actions[int(i)] : nullptr);
    }
    SceneBar::showActionChecked(_nodeHandle, nodeHandleAction);
    const QList<QAction*> snapActions = _viewport ? _viewport->getSnapActions() : QList<QAction*>();
    SceneBar::showActionChecked(_snap, snapActions.isEmpty() ? nullptr : snapActions[0]);
    _uvAttribute->setEnabled(_shown && _viewport && _viewport->isUVMode());
    _uvTexture->setEnabled(_shown && _viewport && _viewport->isUVMode());
    _uvStretch->setEnabled(_shown && _viewport);
    _uvChecker->setEnabled(_shown && _viewport);
    {
        const bool edit = _shown && _viewport && _viewport->isUVMode() && _viewport->isUVEditOpen();
        const bool tears = edit && _viewport->canUVTearOff();
        _uvTearOff->setEnabled(tears);
        const QSignalBlocker blocker(_uvTearOff);
        _uvTearOff->setChecked(_viewport && _viewport->getUVTearOff());
        const QString why = (edit && !tears) ? tr(" Not available: the uv edited is a point attribute, which keeps one uv for all the corners of a point, so there is nothing to tear.")
                                             : QString();
        const QString tip = QString::fromStdString(SceneBar::tipWithShortcut(uvTearOffTip() + why));
        if (tip != _uvTearOffTip) {
            _uvTearOffTip = tip;
            _uvTearOff->setToolTip(tip);
        }
    }
    {
        const bool seams = _shown && _viewport && _viewport->isUVSeamToolAvailable();
        const QString tool = _viewport ? _viewport->getUVSeamTool() : QString();
        _uvSeamCut->setVisible(seams);
        _uvSeamSew->setVisible(seams);
        const QSignalBlocker cutBlocker(_uvSeamCut);
        const QSignalBlocker sewBlocker(_uvSeamSew);
        _uvSeamCut->setChecked(seams && (tool == QLatin1String("cut")));
        _uvSeamSew->setChecked(seams && (tool == QLatin1String("sew")));
    }
    _uvAlign->setEnabled(_shown && _viewport && _viewport->isUVEditOpen());
    _uvStraighten->setEnabled(_shown && _viewport && _viewport->isUVEditOpen());
    {
        const QSignalBlocker blocker(_uvChecker);
        _uvChecker->setChecked(_viewport && _viewport->getUVChecker());
    }
    refreshPickMode();
    refreshNodeHandle();
}

void
SceneToolBar::refreshNodeHandle()
{
    const NodePtr node = _viewport ? _viewport->getHandleNode() : NodePtr();
    const NodeHandleTool* tool = node ? NodeViewerContext::findHandleTool(node->getPluginID()) : nullptr;

    _nodeHandle->setEnabled(_shown && tool);
    SceneBar::setIcon(_nodeHandle, tool ? tool->icon.toUtf8().constData() : kNodeHandleIcon);
    const QString tip = QString::fromStdString(SceneBar::tipWithShortcut(tool ? (tool->label + QString::fromUtf8(": ") + tool->tip) : noNodeHandleTip()));
    if (tip != _nodeHandleTip) {
        _nodeHandleTip = tip;
        _nodeHandle->setToolTip(tip);
    }
}

NATRON_NAMESPACE_EXIT
