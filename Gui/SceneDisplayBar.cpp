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

#include "SceneDisplayBar.h"

#include <QAction>
#include <QCheckBox>
#include <QComboBox>
#include <QDoubleSpinBox>
#include <QFormLayout>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QMenu>
#include <QSignalBlocker>
#include <QSpinBox>
#include <QToolButton>
#include <QVBoxLayout>
#include <QWidgetAction>

#include "Engine/AppManager.h"
#include "Engine/Geo/GeoAttribute.h"
#include "Engine/GeoDetail.h"
#include "Engine/ViewerInstance.h"
#include "Gui/ActionShortcuts.h"
#include "Gui/GeoDisplay.h"
#include "Gui/GeoVisualiserPanel.h"
#include "Gui/GuiDensity.h"
#include "Gui/OverflowBar.h"
#include "Gui/SceneBarCommon.h"
#include "Gui/SceneViewport.h"

NATRON_NAMESPACE_ENTER

namespace {

// A button that opens menu, which the view's shared actions fill each time it opens.
QToolButton*
makeMenuButton(QWidget* parent,
               const char* name,
               const char* icon,
               const QString& tip,
               QMenu** menu)
{
    QToolButton* button = SceneBar::makeIconButton(parent, name, icon, false);
    button->setToolTip(tip);
    *menu = new QMenu(button);
    button->setMenu(*menu);
    button->setPopupMode(QToolButton::InstantPopup);

    return button;
}

// The purposes shown, as the one tile of the only purpose drawn besides the default prims, the
// default tile when none is, or the stacked tile when several are.
const char*
purposesIcon(const QList<QAction*>& actions)
{
    const char* const icons[][2] = {
        { "proxy", "natron/purpose-proxy.svg" },
        { "render", "natron/purpose-render.svg" },
        { "guide", "natron/purpose-guide.svg" },
    };
    const char* icon = "natron/purpose-default.svg";
    int shown = 0;

    for (const QAction* action : actions) {
        if (!action->isChecked()) {
            continue;
        }
        ++shown;
        for (const auto& entry : icons) {
            if (action->objectName() == QLatin1String(entry[0])) {
                icon = entry[1];
            }
        }
    }

    return (shown > 1) ? "natron/purpose-several.svg" : icon;
}

/**
 * @brief Shows on button the icon of the checked one of actions, looked up by action name in
 * icons (pairs of action name and icon path, ending with a null name); fallback when none matches.
 **/
void
showCheckedIcon(QToolButton* button,
                const QList<QAction*>& actions,
                const char* const icons[][2],
                const char* fallback)
{
    const char* icon = fallback;

    for (const QAction* action : actions) {
        if (!action->isChecked()) {
            continue;
        }
        for (int i = 0; icons[i][0]; ++i) {
            if (action->objectName() == QLatin1String(icons[i][0])) {
                icon = icons[i][1];
            }
        }
    }
    SceneBar::setIcon(button, icon);
}

// The view's draw mode and lighting actions, by script name, and the icons showing them.
const char* const kDrawModeIcons[][2] = {
    { "unshaded", "natron/draw-unshaded.svg" },
    { "shaded", "natron/draw-shaded.svg" },
    { "wireframe", "natron/draw-wireframe.svg" },
    { nullptr, nullptr },
};
const char* const kLightingIcons[][2] = {
    { "auto", "natron/lighting-auto.svg" },
    { "scene", "natron/lighting-scene.svg" },
    { "headlight", "natron/lighting-headlight.svg" },
    { nullptr, nullptr },
};

void
fillMenu(QMenu* menu,
         const QList<QAction*>& actions)
{
    menu->clear();
    menu->addActions(actions);
}

} // namespace

SceneDisplayBar::SceneDisplayBar(QWidget* parent)
    : QWidget(parent)
    , _editedCategory(eViewerMarkerCategoryDisplayed)
{
    setObjectName(QString::fromUtf8("sceneDisplayBar"));
    setFixedWidth(TO_DPIX(SceneBar::kBarSize));
    QVBoxLayout* layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(0);
    OverflowBar* bar = new OverflowBar(Qt::Vertical, this);
    bar->setObjectName(QString::fromUtf8("overflowBar"));
    bar->setContentsMargins(TO_DPIX(2), TO_DPIY(2), TO_DPIX(2), TO_DPIY(2));
    bar->setSpacing(TO_DPIY(NATRON_DENSITY_TOOLBAR_SPACING));
    layout->addWidget(bar);

    _drawMode = makeMenuButton(this, "sceneDrawMode", "natron/draw-shaded.svg",
                               tr("Draw Mode: unshaded, shaded or wireframe."), &_drawModeMenu);
    _purposes = makeMenuButton(this, "scenePurposes", "natron/purpose-default.svg",
                               tr("Purposes: which of the proxy, render and guide prims the view draws besides the default ones. "
                                  "The button shows the one drawn, D for the default prims alone, or stacked tiles for several."),
                               &_purposesMenu);
    _lighting = makeMenuButton(this, "sceneLighting", "natron/lighting-scene.svg",
                               tr("Lighting: the scene's lights, a headlight, or the scene's lights when it has any."), &_lightingMenu);
    _showGrid = SceneBar::makeIconButton(this, "sceneShowGrid", "natron/show-grid.svg", true);
    SceneBar::setShortcutTip(_showGrid, kShortcutGroupViewer3D, kShortcutIDActionViewer3DShowGrid, SceneBar::tipWithShortcut(tr("Show Grid: draws the ground grid.")));
    QObject::connect(_drawModeMenu, &QMenu::aboutToShow, this, [this]() {
        if (_viewport) {
            _viewport->refreshActionShortcuts();
        }
        fillMenu(_drawModeMenu, _viewport ? _viewport->getDrawModeActions() : QList<QAction*>());
    });
    QObject::connect(_purposesMenu, &QMenu::aboutToShow, this, [this]() {
        fillMenu(_purposesMenu, _viewport ? _viewport->getPurposeActions() : QList<QAction*>());
    });
    QObject::connect(_lightingMenu, &QMenu::aboutToShow, this, [this]() {
        fillMenu(_lightingMenu, _viewport ? _viewport->getLightingActions() : QList<QAction*>());
    });
    QObject::connect(_showGrid, &QToolButton::clicked, this, [this]() {
        if (_viewport) {
            _viewport->getShowGridAction()->trigger();
        }
        refreshDisplay();
    });
    for (QToolButton* button : { _drawMode, _purposes, _lighting, _showGrid }) {
        bar->addButton(button);
    }

    bar->addSeparator();

    // Without shortcuts, the buttons take the actions' text, tooltip and checked state directly.
    const struct
    {
        const char* icon;
        QString text;
        QString tip;
    } toggles[eViewerMarkerCount] = {
        { "natron/point-markers.svg", tr("Point Markers"), tr("Point Markers: marks every point.") },
        { "natron/point-numbers.svg", tr("Point Numbers"), tr("Point Numbers: numbers the points in view, up to a limit per frame.") },
        { "natron/normals.svg", tr("Normals"), tr("Normals: draws the N attribute as a line from each point, else from each vertex.") },
        { "natron/point-uvs.svg", tr("Point UVs"), tr("Point UVs: writes the uv attribute beside each point, else each vertex, up to a limit per frame.") },
        { "natron/point-positions.svg", tr("Point Positions"), tr("Point Positions: writes the position of each point in view, up to a limit per frame.") },
        { "natron/vertex-markers.svg", tr("Vertex Markers"), tr("Vertex Markers: marks every vertex, moved a little towards its primitive's centre.") },
        { "natron/vertex-numbers.svg", tr("Vertex Numbers"), tr("Vertex Numbers: numbers the vertices of each primitive, up to a limit per frame.") },
        { "natron/primitive-numbers.svg", tr("Primitive Numbers"),
          tr("Primitive Numbers: numbers the primitives in view at their centres, up to a limit per frame.") },
        { "natron/primitive-normals.svg", tr("Primitive Normals"), tr("Primitive Normals: draws each primitive's normal as a line from its centre.") },
        { "natron/hulls.svg", tr("Hulls"), tr("Hulls: outlines every polygon and draws the line through every curve's points.") },
        { "natron/tint-backfaces.svg", tr("Tint Backfaces"), tr("Tint Backfaces: tints the back faces of polygons.") },
    };
    for (int m = 0; m < eViewerMarkerCount; ++m) {
        const char* name = viewerMarkerName(ViewerMarkerEnum(m));
        QToolButton* button = SceneBar::makeIconButton(this, name, toggles[m].icon, true);
        QAction* action = new QAction(button->icon(), toggles[m].text, this);
        action->setObjectName(QString::fromUtf8(name));
        action->setCheckable(true);
        action->setToolTip(toggles[m].tip);
        button->setDefaultAction(action);
        QObject::connect(action, &QAction::triggered, this, [this, m](bool checked) {
            editSettings([m, checked](ViewerMarkerSettings& settings) { settings.shown[m] = checked; });
        });
        _geometryToggles.push_back(action);
        bar->addButton(button);
    }

    _displayOptions = SceneBar::makeIconButton(this, "sceneDisplayOptions", "lucide/settings.svg", false);
    _displayOptions->setToolTip(tr("Display Options: the category of geometry the markers are set for, the marker sizes, "
                                   "where each marker is drawn, and how finely SDFs are shown as surfaces."));
    _displayOptions->setPopupMode(QToolButton::InstantPopup);
    QMenu* optionsMenu = new QMenu(_displayOptions);
    optionsMenu->setObjectName(QString::fromUtf8("sceneDisplayOptionsMenu"));
    QWidget* options = new QWidget(optionsMenu);
    QHBoxLayout* columns = new QHBoxLayout(options);
    columns->setContentsMargins(TO_DPIX(6), TO_DPIY(6), TO_DPIX(6), TO_DPIY(6));
    columns->setSpacing(TO_DPIX(12));
    QFormLayout* form = new QFormLayout;
    QGridLayout* visibilities = new QGridLayout;
    columns->addLayout(form);
    columns->addLayout(visibilities);

    _category = new QComboBox(options);
    _category->setObjectName(QString::fromUtf8(kViewerParamMarkerCategory));
    _category->addItems({ tr("Displayed"), tr("Selected"), tr("Template"), tr("Ghost") });
    _category->setToolTip(tr("The category of geometry whose markers the bar and these options set: the geometry viewed, its "
                             "selected components, or template and ghost geometry shown beside it. Template sets the markers, "
                             "labels and line size of the wireframe drawn from the node flagged Template Display in the "
                             "viewed group. The template has no selection, so its markers shown on selected components only "
                             "are not drawn, and only its labels can be shown near the pointer."));
    form->addRow(tr("Marker Category"), _category);

    _useDisplayed = new QCheckBox(tr("Use Displayed Settings"), options);
    _useDisplayed->setObjectName(QString::fromUtf8("useDisplayedSettings"));
    _useDisplayed->setToolTip(tr("Takes every marker setting from the Displayed category. Changing a marker setting of the "
                                 "category turns it off, starting from a copy of the Displayed settings."));
    form->addRow(QString(), _useDisplayed);

    const struct
    {
        QString label;
        QString tip;
        double step;
    } sizes[eViewerMarkerSizeLabel] = {
        { tr("Point Size"), tr("Multiplies the size point and vertex markers are drawn at, which follows the size of the geometry."), 0.25 },
        { tr("Line Size"), tr("Multiplies the width normals, hulls and other guide lines are drawn at, which follows the size of the geometry."), 0.25 },
        { tr("Normal Scale"), tr("The length, in scene units, a normal of length 1 is drawn at."), 0.01 },
        { tr("Vector Scale"), tr("Multiplies the length vector attributes are drawn at."), 0.25 },
    };
    for (int i = 0; i < eViewerMarkerSizeLabel; ++i) {
        QDoubleSpinBox* box = new QDoubleSpinBox(options);
        box->setObjectName(QString::fromUtf8(viewerMarkerSizeName(ViewerMarkerSizeEnum(i))));
        box->setDecimals(4);
        box->setRange(0., 1e6);
        box->setSingleStep(sizes[i].step);
        box->setKeyboardTracking(false);
        box->setToolTip(sizes[i].tip);
        box->setMaximumWidth(TO_DPIX(160));
        form->addRow(sizes[i].label, box);
        _sizes[i] = box;
        QObject::connect(box, qOverload<double>(&QDoubleSpinBox::valueChanged), this, [this, i](double value) {
            editSettings([i, value](ViewerMarkerSettings& settings) {
                double* const fields[eViewerMarkerSizeLabel] = { &settings.pointSize, &settings.lineSize, &settings.normalScale, &settings.vectorScale };
                *fields[i] = value;
            });
        });
    }
    _labelSize = new QSpinBox(options);
    _labelSize->setObjectName(QString::fromUtf8(viewerMarkerSizeName(eViewerMarkerSizeLabel)));
    _labelSize->setRange(4, 1000);
    _labelSize->setSuffix(tr(" px"));
    _labelSize->setKeyboardTracking(false);
    _labelSize->setToolTip(tr("The height, in pixels, of the numbers and coordinates written over the geometry."));
    _labelSize->setMaximumWidth(TO_DPIX(160));
    form->addRow(tr("Label Size"), _labelSize);
    QObject::connect(_labelSize, qOverload<int>(&QSpinBox::valueChanged), this, [this](int value) {
        editSettings([value](ViewerMarkerSettings& settings) { settings.labelSize = value; });
    });

    _sdfAdaptivity = new QDoubleSpinBox(options);
    _sdfAdaptivity->setObjectName(QString::fromUtf8(kViewerParamSdfAdaptivity));
    _sdfAdaptivity->setDecimals(2);
    _sdfAdaptivity->setRange(0., 1.);
    _sdfAdaptivity->setSingleStep(0.05);
    _sdfAdaptivity->setValue(kGeoVDBDisplayAdaptivity);
    _sdfAdaptivity->setKeyboardTracking(false);
    _sdfAdaptivity->setToolTip(tr("How far the isosurface an SDF is shown as merges polygons where the surface is flat, "
                                  "from 0, every voxel's polygons, to 1, the fewest. Grids of more than ten million active "
                                  "voxels are shown at least at 0.3. The same for every marker category. Only the view shows "
                                  "SDFs as surfaces: a render shows the volume, so use VDBConvert to polygons to render the surface."));
    _sdfAdaptivity->setMaximumWidth(TO_DPIX(160));
    form->addRow(tr("SDF Adaptivity"), _sdfAdaptivity);
    QObject::connect(_sdfAdaptivity, qOverload<double>(&QDoubleSpinBox::valueChanged), this, [this](double value) {
        _options.sdfAdaptivity = value;
        edited();
    });

    QLabel* visibilityTitle = new QLabel(tr("Visibility"), options);
    visibilityTitle->setToolTip(tr("Which components each marker is drawn on: all of them, the selected ones, or those near the pointer."));
    visibilities->addWidget(visibilityTitle, 0, 0, 1, 2);
    for (int m = 0; m < eViewerMarkerCount; ++m) {
        QComboBox* box = new QComboBox(options);
        box->setObjectName(QString::fromUtf8(viewerMarkerVisibilityKnobName(ViewerMarkerEnum(m), eViewerMarkerCategoryDisplayed).c_str()));
        box->addItems({ tr("Always"), tr("Selected Only"), tr("Near Pointer") });
        box->setToolTip(tr("Which components %1 are drawn on: all of them, the selected ones, or those within about %2 pixels of the pointer.")
                            .arg(toggles[m].text)
                            .arg(int(kViewerMarkerNearPointerRadius)));
        visibilities->addWidget(new QLabel(toggles[m].text, options), m + 1, 0);
        visibilities->addWidget(box, m + 1, 1);
        _visibilities[m] = box;
        QObject::connect(box, qOverload<int>(&QComboBox::activated), this, [this, m](int index) {
            editSettings([m, index](ViewerMarkerSettings& settings) { settings.visibility[m] = ViewerMarkerVisibilityEnum(index); });
        });
    }
    visibilities->setRowStretch(eViewerMarkerCount + 1, 1);

    _visualiserPanel = new GeoVisualiserPanel(options);
    columns->addWidget(_visualiserPanel);
    QObject::connect(optionsMenu, &QMenu::aboutToShow, this, [this]() { refreshVisualiserContext(); });
    _visualiserPanel->setEditCallback([this](const std::vector<GeoVisualiser>& visualisers) {
        _options.visualisers = visualisers;
        edited();
    });

    QWidgetAction* optionsAction = new QWidgetAction(optionsMenu);
    optionsAction->setDefaultWidget(options);
    optionsMenu->addAction(optionsAction);
    _displayOptions->setMenu(optionsMenu);
    _groupList = SceneBar::makeIconButton(this, "sceneGroupList", "lucide/list.svg", true);
    _groupList->setToolTip(tr("Group List: lists the groups of the geometry viewed. Click a group to select its members, "
                              "Shift-click to add them and Ctrl-click to remove them; its swatch draws it in a colour of its own."));
    QObject::connect(_groupList, &QToolButton::toggled, this, [this](bool checked) {
        if (_groupListCallback) {
            _groupListCallback(checked);
        }
    });
    _showVisualisers = SceneBar::makeIconButton(this, "sceneShowVisualisers", "natron/show-visualisers.svg", true);
    _showVisualisers->setToolTip(tr("Show Visualisers: draws the visualisers over the geometry, the colours they paint and their markers."));
    QObject::connect(_showVisualisers, &QToolButton::clicked, this, [this](bool checked) {
        _options.showVisualisers = checked;
        edited();
    });
    bar->addButton(_groupList);
    bar->addButton(_showVisualisers);
    bar->addButton(_displayOptions);
    bar->addStretch();

    QObject::connect(_category, qOverload<int>(&QComboBox::activated), this, [this](int index) {
        _editedCategory = ViewerMarkerCategoryEnum(index);
        showOptions();
        edited();
    });
    QObject::connect(_useDisplayed, &QCheckBox::toggled, this, [this](bool checked) {
        if (_editedCategory == eViewerMarkerCategoryDisplayed) {
            return;
        }
        if (!checked && _options.markers.useDisplayed[_editedCategory]) {
            _options.markers.categories[_editedCategory] = _options.markers.categories[eViewerMarkerCategoryDisplayed];
        }
        _options.markers.useDisplayed[_editedCategory] = checked;
        showOptions();
        edited();
    });

    setActive(false, false);
}

void
SceneDisplayBar::setViewport(SceneViewport* viewport)
{
    if (_viewport == viewport) {
        return;
    }
    if (_viewport) {
        QObject::disconnect(_viewport, nullptr, this, nullptr);
    }
    _viewport = viewport;
    if (_viewport) {
        QObject::connect(_viewport, &SceneViewport::displayStateChanged, this, [this]() { refreshDisplay(); });
        // setOptions() refreshes the context before the edit's sync has painted, so the open panel
        // catches up when the paint lands.
        QObject::connect(_viewport, &SceneViewport::visualiserPaintChanged, this, [this]() {
            if (_displayOptions->menu() && _displayOptions->menu()->isVisible()) {
                refreshVisualiserContext();
            }
        });
    }
    refreshDisplay();
}

void
SceneDisplayBar::setActive(bool shown,
                           bool geometry)
{
    const bool scene = shown && _viewport;
    for (QToolButton* button : { _drawMode, _purposes, _lighting, _showGrid }) {
        button->setEnabled(scene);
    }
    const bool geo = scene && geometry;
    for (QAction* action : _geometryToggles) {
        action->setEnabled(geo);
    }
    _displayOptions->setEnabled(geo);
    _groupList->setEnabled(geo);
    _showVisualisers->setEnabled(geo);
    refreshDisplay();
}

void
SceneDisplayBar::setOptions(const GeoDisplayOptions& options,
                            ViewerMarkerCategoryEnum category)
{
    _options = options;
    _editedCategory = category;
    showOptions();
    _visualiserPanel->setVisualisers(options.visualisers);
    {
        const QSignalBlocker blocker(_showVisualisers);
        _showVisualisers->setChecked(options.showVisualisers);
    }
    refreshVisualiserContext();
}

void
SceneDisplayBar::setGroupListCallback(const std::function<void(bool)>& callback)
{
    _groupListCallback = callback;
}

void
SceneDisplayBar::setGroupListShown(bool shown)
{
    const QSignalBlocker blocker(_groupList);
    _groupList->setChecked(shown);
}

void
SceneDisplayBar::setEditCallback(const std::function<void(const GeoDisplayOptions&, ViewerMarkerCategoryEnum)>& callback)
{
    _callback = callback;
}

const QList<QAction*>&
SceneDisplayBar::getGeometryToggleActions() const
{
    return _geometryToggles;
}

void
SceneDisplayBar::refreshDisplay()
{
    SceneBar::showActionChecked(_showGrid, _viewport ? _viewport->getShowGridAction() : nullptr);
    showCheckedIcon(_drawMode, _viewport ? _viewport->getDrawModeActions() : QList<QAction*>(), kDrawModeIcons, "natron/draw-shaded.svg");
    SceneBar::setIcon(_purposes, purposesIcon(_viewport ? _viewport->getPurposeActions() : QList<QAction*>()));
    showCheckedIcon(_lighting, _viewport ? _viewport->getLightingActions() : QList<QAction*>(), kLightingIcons, "natron/lighting-scene.svg");
}

void
SceneDisplayBar::showOptions()
{
    const ViewerMarkerSettings& settings = _options.markers.resolved(_editedCategory);
    for (int m = 0; m < _geometryToggles.size(); ++m) {
        const QSignalBlocker blocker(_geometryToggles[m]);
        _geometryToggles[m]->setChecked(settings.shown[m]);
    }
    const double sizes[eViewerMarkerSizeLabel] = { settings.pointSize, settings.lineSize, settings.normalScale, settings.vectorScale };
    for (int i = 0; i < eViewerMarkerSizeLabel; ++i) {
        const QSignalBlocker blocker(_sizes[i]);
        if (_sizes[i]->value() != sizes[i]) {
            _sizes[i]->setValue(sizes[i]);
        }
    }
    {
        const QSignalBlocker blocker(_labelSize);
        _labelSize->setValue(settings.labelSize);
    }
    {
        const QSignalBlocker blocker(_sdfAdaptivity);
        if (_sdfAdaptivity->value() != _options.sdfAdaptivity) {
            _sdfAdaptivity->setValue(_options.sdfAdaptivity);
        }
    }
    for (int m = 0; m < eViewerMarkerCount; ++m) {
        const QSignalBlocker blocker(_visibilities[m]);
        _visibilities[m]->setCurrentIndex(int(settings.visibility[m]));
    }
    const QSignalBlocker b0(_category), b1(_useDisplayed);
    _category->setCurrentIndex(int(_editedCategory));
    const bool displayed = (_editedCategory == eViewerMarkerCategoryDisplayed);
    _useDisplayed->setEnabled(!displayed);
    _useDisplayed->setChecked(displayed || _options.markers.useDisplayed[_editedCategory]);
}

void
SceneDisplayBar::refreshVisualiserContext()
{
    GeoVisualiserContext context;
    const GeoDetailConstPtr detail = _viewport ? _viewport->shownDetail() : GeoDetailConstPtr();
    if (detail) {
        context.hasGeometry = true;
        const struct
        {
            GeoAttribClassEnum geo;
            GeoVisualiserClassEnum visualiser;
        } classes[] = {
            { eGeoAttribClassPoint, eGeoVisualiserClassPoint },
            { eGeoAttribClassVertex, eGeoVisualiserClassVertex },
            { eGeoAttribClassPrimitive, eGeoVisualiserClassPrimitive },
            { eGeoAttribClassDetail, eGeoVisualiserClassDetail },
        };
        for (const auto& cls : classes) {
            for (std::size_t i = 0; i < detail->attributeCount(cls.geo); ++i) {
                const GeoAttribute& attribute = detail->attribute(cls.geo, i);
                if ((attribute.storage() == eGeoStorageString) || (attribute.storage() == eGeoStorageDict) || attribute.isArray()) {
                    continue;
                }
                context.attributes.push_back({ cls.visualiser, attribute.name() });
            }
        }
        context.paint = _viewport->visualiserPaint();
    }
    _visualiserPanel->setContext(context);
}

void
SceneDisplayBar::editSettings(const std::function<void(ViewerMarkerSettings&)>& edit)
{
    ViewerMarkerOptions& markers = _options.markers;
    if ((_editedCategory != eViewerMarkerCategoryDisplayed) && markers.useDisplayed[_editedCategory]) {
        markers.categories[_editedCategory] = markers.categories[eViewerMarkerCategoryDisplayed];
        markers.useDisplayed[_editedCategory] = false;
    }
    edit(markers.categories[_editedCategory]);
    showOptions();
    edited();
}

void
SceneDisplayBar::edited()
{
    if (_callback) {
        _callback(_options, _editedCategory);
    }
}

NATRON_NAMESPACE_EXIT
