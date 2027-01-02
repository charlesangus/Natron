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

#include "SceneTopBar.h"

#include <utility>

#include <QAction>
#include <QComboBox>
#include <QCoreApplication>
#include <QEvent>
#include <QFrame>
#include <QHBoxLayout>
#include <QKeySequence>
#include <QMenu>
#include <QSignalBlocker>
#include <QSlider>
#include <QToolButton>
#include <QWidgetAction>

#include "Engine/AppManager.h"
#include "Engine/Node.h"
#include "Engine/Utils.h" // convertFromPlainText
#include "Engine/ViewerInstance.h"
#include "Gui/ActionShortcuts.h"
#include "Gui/Button.h"
#include "Gui/GuiApplicationManager.h"
#include "Gui/GuiDensity.h"
#include "Gui/Label.h"
#include "Gui/OverflowBar.h"
#include "Gui/SceneBarCommon.h"
#include "Gui/SceneRenderRegionEdit.h"
#include "Gui/SceneViewport.h"
#include "Gui/SpinBox.h"

NATRON_NAMESPACE_ENTER

namespace {

// The Max Samples box as the overflow menu shows it: a box of its own that edits the bar's box.
class MaxSamplesStandIn
    : public QWidgetAction {
public:
    MaxSamplesStandIn(SpinBox* box,
                      const QString& label,
                      QObject* parent)
        : QWidgetAction(parent)
        , _box(box)
    {
        setText(label);
    }

protected:
    QWidget* createWidget(QWidget* parent) override
    {
        QWidget* row = new QWidget(parent);
        QHBoxLayout* layout = new QHBoxLayout(row);
        layout->setContentsMargins(TO_DPIX(NATRON_DENSITY_TOOLBAR_SPACING * 2), TO_DPIY(1), TO_DPIX(NATRON_DENSITY_TOOLBAR_SPACING * 2), TO_DPIY(1));
        layout->setSpacing(TO_DPIX(NATRON_DENSITY_TOOLBAR_SPACING));
        layout->addWidget(new Label(text(), row));
        SpinBox* copy = new SpinBox(row, SpinBox::eSpinBoxTypeInt);
        copy->setMinimum(0);
        if (_box) {
            copy->setValue(_box->value());
            copy->setMinimumWidth(_box->minimumWidth());
            copy->setToolTip(_box->toolTip());
        }
        layout->addWidget(copy);
        QPointer<SpinBox> box(_box);
        QObject::connect(copy, &SpinBox::valueChanged, row, [box](double value) {
            if (box) {
                box->setValue(value);
                // setValue() is silent, and the viewer applies an edit only on the box's signal.
                Q_EMIT box->valueChanged(value);
            }
        });

        return row;
    }

private:
    QPointer<SpinBox> _box;
};

// The Plate Opacity slider as the overflow menu shows it: a slider of its own that drives the bar's slider.
class SliderStandIn
    : public QWidgetAction {
public:
    SliderStandIn(QSlider* slider,
                  const QString& label,
                  QObject* parent)
        : QWidgetAction(parent)
        , _slider(slider)
    {
        setText(label);
    }

protected:
    QWidget* createWidget(QWidget* parent) override
    {
        QWidget* row = new QWidget(parent);
        QHBoxLayout* layout = new QHBoxLayout(row);
        layout->setContentsMargins(TO_DPIX(NATRON_DENSITY_TOOLBAR_SPACING * 2), TO_DPIY(1), TO_DPIX(NATRON_DENSITY_TOOLBAR_SPACING * 2), TO_DPIY(1));
        layout->setSpacing(TO_DPIX(NATRON_DENSITY_TOOLBAR_SPACING));
        layout->addWidget(new Label(text(), row));
        QSlider* copy = new QSlider(Qt::Horizontal, row);
        if (_slider) {
            copy->setRange(_slider->minimum(), _slider->maximum());
            copy->setValue(_slider->value());
            copy->setFixedWidth(_slider->width());
            copy->setToolTip(_slider->toolTip());
        }
        layout->addWidget(copy);
        QPointer<QSlider> slider(_slider);
        QObject::connect(copy, &QSlider::valueChanged, row, [slider](int value) {
            if (slider) {
                slider->setValue(value);
            }
        });

        return row;
    }

private:
    QPointer<QSlider> _slider;
};

// A plain menu entry standing in for a checkable text button: it shows the button's state and clicks it.
QWidgetAction*
makeButtonStandIn(Button* button,
                  QObject* parent)
{
    QWidgetAction* item = new QWidgetAction(parent);
    item->setText(button->text());
    item->setToolTip(button->toolTip());
    item->setCheckable(true);
    QPointer<Button> target(button);
    QObject::connect(item, &QAction::triggered, button, [target]() {
        if (target) {
            target->click();
        }
    });

    return item;
}

// What the overflow menu shows for a folded tool button: its menu as a submenu, else an entry that
// clicks it. refreshUVStandIns() copies the button's state onto it.
QAction*
makeToolStandIn(QToolButton* button,
                const QString& label,
                QObject* parent)
{
    QAction* item = new QAction(button->icon(), label, parent);
    item->setToolTip(button->toolTip());
    if (button->menu()) {
        item->setMenu(button->menu());

        return item;
    }
    item->setCheckable(button->isCheckable());
    QPointer<QToolButton> target(button);
    QObject::connect(item, &QAction::triggered, button, [target]() {
        if (target) {
            target->click();
        }
    });

    return item;
}

QString
uvTearOffTip()
{
    return QCoreApplication::translate("SceneTopBar", "Tear Off: moving selected edges or faces in the UV view moves only their own corners, tearing them "
                                                      "away from the faces around them, instead of dragging the shared corners along. Hold Shift as a drag "
                                                      "starts to flip it for that drag. Acts on the GeoUVEdit whose settings panel is open.");
}
} // namespace

SceneTopBar::SceneTopBar(QWidget* parent)
    : QWidget(parent)
    , _viewport()
    , _bar(0)
    , _plate(0)
    , _plateItem(0)
    , _plateInput(0)
    , _plateInputItem(0)
    , _plateOpacity(0)
    , _plateOpacityItem(0)
    , _active(false)
    , _maxSamples(0)
    , _maxSamplesItem(0)
    , _refinementPausedItem(0)
    , _renderEverythingItem(0)
    , _renderRegionItem(0)
    , _refineSamplesItem(0)
    , _toolOptions(0)
    , _toolOptionsLayout(0)
{
    setObjectName(QString::fromUtf8("sceneTopBar"));
    setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Fixed);
    QHBoxLayout* layout = new QHBoxLayout(this);
    layout->setSpacing(TO_DPIX(NATRON_DENSITY_TOOLBAR_SPACING));
    layout->setContentsMargins(TO_DPIX(NATRON_DENSITY_TOOLBAR_SPACING * 2), TO_DPIY(1), TO_DPIX(NATRON_DENSITY_TOOLBAR_SPACING * 2), TO_DPIY(1));

    _bar = new OverflowBar(Qt::Horizontal, this);
    _bar->setObjectName(QString::fromUtf8("sceneTopBarControls"));
    _bar->setSpacing(TO_DPIX(NATRON_DENSITY_TOOLBAR_SPACING));
    layout->addWidget(_bar);

    typedef void (SceneViewport::*Populate)(QMenu*);
    const struct
    {
        const char* name;
        const char* icon;
        QString tip;
        Populate populate;
    } menus[] = {
        { "sceneRenderer", "natron/renderer.svg", tr("Renderer: the render delegate that draws the 3D view."), &SceneViewport::populateRendererMenu },
        { "sceneViewControl", "natron/view-perspective.svg", QString(), &SceneViewport::populateViewControlMenu },
        { "sceneClipping", "natron/clipping.svg", tr("Clipping: the near and far clipping planes, or ones fitted to the scene."),
          &SceneViewport::populateClippingMenu },
    };
    for (int i = 0; i < 3; ++i) {
        QToolButton* button = SceneBar::makeIconButton(_bar, menus[i].name, menus[i].icon, false);
        button->setToolTip(menus[i].tip);
        button->setPopupMode(QToolButton::InstantPopup);
        QMenu* menu = new QMenu(button);
        button->setMenu(menu);
        const Populate populate = menus[i].populate;
        QObject::connect(menu, &QMenu::aboutToShow, this, [this, menu, populate]() {
            if (_viewport) {
                (_viewport->*populate)(menu);
            }
        });
        _menus[i] = button;
        _bar->addButton(button);
    }

    _plate = new Button(tr("Plate"), _bar);
    _plate->setObjectName(QString::fromUtf8("scenePlate"));
    _plate->setFocusPolicy(Qt::NoFocus);
    _plate->setCheckable(true);
    _plate->setChecked(false);
    _plate->setDown(false);
    _plateItem = makeButtonStandIn(_plate, this);
    _bar->addWidget(_plate, _plateItem);

    _plateInput = new QComboBox(_bar);
    _plateInput->setObjectName(QString::fromUtf8("scenePlateInput"));
    _plateInput->setFocusPolicy(Qt::NoFocus);
    _plateInput->setToolTip(tr("Plate Input: the viewer input whose image is the plate."));
    QPointer<QComboBox> plateInput(_plateInput);
    _plateInputItem = makeChoiceStandIn(tr("Plate Input"), [plateInput]() {
        QStringList items;
        if (plateInput) {
            for (int i = 0; i < plateInput->count(); ++i) {
                items.push_back(plateInput->itemText(i));
            }
        }

        return items; }, [plateInput]() { return plateInput ? plateInput->currentIndex() : -1; }, [plateInput](int index) {
        if (plateInput) {
            plateInput->setCurrentIndex(index);
            // The viewer applies a pick only on activated(), which setCurrentIndex() does not emit.
            Q_EMIT plateInput->activated(index);
        } }, this);
    _bar->addWidget(_plateInput, _plateInputItem);

    _plateOpacity = new QSlider(Qt::Horizontal, _bar);
    _plateOpacity->setObjectName(QString::fromUtf8("scenePlateOpacity"));
    _plateOpacity->setRange(0, 100);
    _plateOpacity->setValue(100);
    _plateOpacity->setFixedWidth(TO_DPIX(70));
    _plateOpacity->setToolTip(tr("Plate Opacity: how opaque the plate is behind the scene, from 0 to 1."));
    _plateOpacityItem = new SliderStandIn(_plateOpacity, tr("Plate Opacity"), this);
    _bar->addWidget(_plateOpacity, _plateOpacityItem);

    _bar->addSeparator();

    const QString maxSamplesTt = NATRON_NAMESPACE::convertFromPlainText(tr("The samples per pixel the renderer refines the 3D view to; "
                                                                           "0 uses the renderer's default. MoonRay renders a square number "
                                                                           "of samples, the next one up when this is not one. A change restarts the render."),
                                                                        NATRON_NAMESPACE::WhiteSpaceNormal);
    QWidget* maxSamplesGroup = new QWidget(_bar);
    QHBoxLayout* maxSamplesLayout = new QHBoxLayout(maxSamplesGroup);
    maxSamplesLayout->setContentsMargins(0, 0, 0, 0);
    maxSamplesLayout->setSpacing(TO_DPIX(NATRON_DENSITY_TOOLBAR_SPACING));
    Label* maxSamplesLabel = new Label(tr("Max Samples"), maxSamplesGroup);
    maxSamplesLabel->setToolTip(maxSamplesTt);
    maxSamplesLayout->addWidget(maxSamplesLabel);
    _maxSamples = new SpinBox(maxSamplesGroup, SpinBox::eSpinBoxTypeInt);
    _maxSamples->setObjectName(QString::fromUtf8(kViewerParamMaxSamples));
    _maxSamples->setMinimum(0);
    _maxSamples->setValue(0);
    _maxSamples->setMinimumWidth(_maxSamples->fontMetrics().horizontalAdvance(QString::fromUtf8("1048576")) + TO_DPIX(24));
    _maxSamples->setToolTip(maxSamplesTt);
    maxSamplesLayout->addWidget(_maxSamples);
    _maxSamplesItem = new MaxSamplesStandIn(_maxSamples, maxSamplesLabel->text(), this);
    _bar->addWidget(maxSamplesGroup, _maxSamplesItem);

    _refinementPaused = new Button(tr("Pause"), _bar);
    _refinementPaused->setObjectName(QString::fromUtf8(kViewerParamRefinementPaused));
    _refinementPaused->setFocusPolicy(Qt::NoFocus);
    _refinementPaused->setCheckable(true);
    _refinementPaused->setChecked(false);
    _refinementPaused->setDown(false);
    _refinementPaused->setToolTip(NATRON_NAMESPACE::convertFromPlainText(tr("Holds the refinement at its current samples; "
                                                                            "releasing it continues from them. Edits wait until it is released."),
                                                                         NATRON_NAMESPACE::WhiteSpaceNormal));
    _refinementPausedItem = makeButtonStandIn(_refinementPaused, this);
    _bar->addWidget(_refinementPaused, _refinementPausedItem);

    _renderEverything = new Button(tr("Render Everything"), _bar);
    _renderEverything->setObjectName(QString::fromUtf8(kViewerParamRenderEverything));
    _renderEverything->setFocusPolicy(Qt::NoFocus);
    _renderEverything->setCheckable(true);
    _renderEverything->setChecked(false);
    _renderEverything->setDown(false);
    _renderEverything->setToolTip(NATRON_NAMESPACE::convertFromPlainText(tr("Renders the whole scene, ignoring the draw states, and loads every payload. "
                                                                            "Turning it off brings the draw states back and unloads nothing."),
                                                                         NATRON_NAMESPACE::WhiteSpaceNormal));
    _renderEverythingItem = makeButtonStandIn(_renderEverything, this);
    _bar->addWidget(_renderEverything, _renderEverythingItem);

    _renderRegion = new Button(tr("Render Region"), _bar);
    _renderRegion->setObjectName(QString::fromUtf8(kViewerParamEnableRenderRegion));
    _renderRegion->setFocusPolicy(Qt::NoFocus);
    _renderRegion->setCheckable(true);
    _renderRegion->setChecked(false);
    _renderRegion->setDown(false);
    QObject::connect(_renderRegion, &Button::toggled, this, [this]() { refreshRenderRegionButton(); });
    _renderRegionItem = makeButtonStandIn(_renderRegion, this);
    _bar->addWidget(_renderRegion, _renderRegionItem);

    _refineSamples = new Label(QString(), _bar);
    _refineSamples->setObjectName(QString::fromUtf8("refineSamples"));
    _refineSamples->setToolTip(NATRON_NAMESPACE::convertFromPlainText(tr("The samples per pixel of the frame shown, against the cap."),
                                                                      NATRON_NAMESPACE::WhiteSpaceNormal));
    _refineSamplesItem = new QWidgetAction(this);
    _refineSamplesItem->setEnabled(false);
    _bar->addWidget(_refineSamples, _refineSamplesItem);

    // The menu's copies of the buttons' states and of the samples text are read as it opens.
    QObject::connect(_bar->overflowMenu(), &QMenu::aboutToShow, this, [this]() {
        _plateItem->setChecked(_plate->isChecked());
        _plateItem->setEnabled(_plate->isEnabled());
        _plateItem->setToolTip(_plate->toolTip());
        _plateInputItem->setEnabled(_plateInput->isEnabled());
        _plateOpacityItem->setEnabled(_plateOpacity->isEnabled());
        _refinementPausedItem->setChecked(_refinementPaused->isChecked());
        _renderEverythingItem->setChecked(_renderEverything->isChecked());
        _renderRegionItem->setChecked(_renderRegion->isChecked());
        _renderRegionItem->setEnabled(_renderRegion->isEnabled());
        _renderRegionItem->setToolTip(_renderRegion->toolTip());
        _refineSamplesItem->setText(_refineSamples->text());
    });

    // Tool options are knob widgets the menu cannot copy, so they clip rather than fold. Ignoring
    // their width hint and holding the layout's only stretch factor gives them just the room both
    // bars leave, so they clip before either bar folds. Capped at their own width by
    // fitToolOptions(), they hand what they do not need to the trailing stretch, which keeps the
    // UV tools right after them.
    _toolOptions = new ClippingRow(this);
    _toolOptions->setObjectName(QString::fromUtf8("sceneToolOptions"));
    _toolOptions->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    _toolOptionsLayout = new QHBoxLayout(_toolOptions->content());
    _toolOptionsLayout->setContentsMargins(TO_DPIX(NATRON_DENSITY_TOOLBAR_SPACING * 2), 0, 0, 0);
    _toolOptionsLayout->setSpacing(TO_DPIX(NATRON_DENSITY_TOOLBAR_SPACING));
    _toolOptionsLayout->addStretch(1);
    layout->addWidget(_toolOptions, 1);
    _toolOptions->installEventFilter(this);
    _toolOptions->content()->installEventFilter(this);

    _uvBar = new OverflowBar(Qt::Horizontal, this);
    _uvBar->setObjectName(QString::fromUtf8("sceneUVToolOptions"));
    _uvBar->setSpacing(TO_DPIX(NATRON_DENSITY_TOOLBAR_SPACING));
    layout->addWidget(_uvBar);
    layout->addStretch();
    _uvBar->addSeparator();
    _uvToolsNode = new Label(QString(), _uvBar);
    _uvToolsNode->setObjectName(QString::fromUtf8("sceneUVToolOptionsNode"));
    _uvToolsNodeItem = new QAction(this);
    _uvToolsNodeItem->setEnabled(false);
    _uvBar->addWidget(_uvToolsNode, _uvToolsNodeItem);
    _uvTearOff = SceneBar::makeIconButton(_uvBar, "uvTearOff", "natron/uv-tear-off.svg", true);
    _uvTearOffTip = QString::fromStdString(SceneBar::tipWithShortcut(uvTearOffTip()));
    SceneBar::setShortcutTip(_uvTearOff, kShortcutGroupViewer3D, kShortcutIDActionViewer3DUVTearOff, _uvTearOffTip.toStdString());
    QObject::connect(_uvTearOff, &QToolButton::toggled, this, [this](bool on) {
        if (_viewport) {
            _viewport->setUVTearOff(on);
        }
        refreshUVTools();
    });
    _uvTearOffItem = makeToolStandIn(_uvTearOff, tr("Tear Off"), this);
    _uvBar->addWidget(_uvTearOff, _uvTearOffItem);
    const struct
    {
        QToolButton** button;
        QAction** item;
        const char* name;
        const char* icon;
        QString label;
        QString tip;
        bool straighten;
    } uvOperations[] = {
        { &_uvAlign, &_uvAlignItem, "sceneUVAlign", "natron/uv-align.svg", tr("UV Align"),
          tr("UV Align: moves the selected uvs to the smallest, the largest or the middle u or v of the selection, "
             "as one undoable edit of the GeoUVEdit whose settings panel is open. Acts in the UV view."),
          false },
        { &_uvStraighten, &_uvStraightenItem, "sceneUVStraighten", "natron/uv-straighten.svg", tr("UV Straighten"),
          tr("UV Straighten: moves the points of the selected open chain of edges, or of the edges between the selected "
             "points or vertices, onto the line fitted through them. UV Straighten keeps the length of each edge of the chain, "
             "UV Straighten Evenly spaces the points equally between the ends. A chain along a UV seam is refused. One undoable edit of the GeoUVEdit whose settings "
             "panel is open; a chain that branches or closes is refused. Acts in the UV view."),
          true },
    };
    for (const auto& entry : uvOperations) {
        QToolButton* button = SceneBar::makeIconButton(_uvBar, entry.name, entry.icon, false);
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
        *entry.item = makeToolStandIn(button, entry.label, this);
        _uvBar->addWidget(button, *entry.item);
    }

    const struct
    {
        QToolButton** button;
        QAction** item;
        const char* name;
        const char* icon;
        const char* tool;
        QString label;
        QString tip;
    } seamTools[] = {
        { &_uvSeamCut, &_uvSeamCutItem, "uvSeamCut", "natron/uv-cut.svg", "cut", tr("Cut"),
          tr("Cut: adds the edges clicked, in the 3D view or the UV view, to the Seams of the GeoUVFlatten whose settings panel is open, "
             "so that the flatten splits the surface along them. With Quick Selection off (right-click the viewer), select edges and press Enter instead. "
             "Each cut is one undoable edit of Seams.") },
        { &_uvSeamSew, &_uvSeamSewItem, "uvSeamSew", "natron/uv-sew.svg", "sew", tr("Sew"),
          tr("Sew: takes the seam edges clicked, on either side of the split in the UV view or in the 3D view, out of the Seams of the GeoUVFlatten "
             "whose settings panel is open, joining the surface there again. With Quick Selection off (right-click the viewer), select edges and press Enter instead. "
             "Each sew is one undoable edit of Seams.") },
    };
    for (const auto& entry : seamTools) {
        QToolButton* button = SceneBar::makeIconButton(_uvBar, entry.name, entry.icon, true);
        button->setToolTip(entry.tip);
        const QString tool = QString::fromLatin1(entry.tool);
        QObject::connect(button, &QToolButton::clicked, this, [this, tool](bool on) {
            if (_viewport) {
                _viewport->setUVSeamTool(on ? tool : QString());
            }
            refreshUVTools();
        });
        *entry.button = button;
        *entry.item = makeToolStandIn(button, entry.label, this);
        _uvBar->addWidget(button, *entry.item);
    }
    QObject::connect(_uvBar->overflowMenu(), &QMenu::aboutToShow, this, [this]() { refreshUVStandIns(); });
    _toolOptions->hide();
    _uvBar->hide();

    setActive(false, false);
    refreshRenderRegionButton();
}

QSize
SceneTopBar::sizeHint() const
{
    return QWidget::sizeHint().expandedTo(QSize(0, TO_DPIY(SceneBar::kBarSize + 2)));
}

QSize
SceneTopBar::minimumSizeHint() const
{
    return QWidget::minimumSizeHint().expandedTo(QSize(0, TO_DPIY(SceneBar::kBarSize + 2)));
}

void
SceneTopBar::setViewport(SceneViewport* viewport)
{
    if (_viewport == viewport) {
        return;
    }
    if (_viewport) {
        QObject::disconnect(_viewport, nullptr, this, nullptr);
    }
    _viewport = viewport;
    if (_viewport) {
        QObject::connect(_viewport, &SceneViewport::displayStateChanged, this, [this]() { refreshView(); });
        QObject::connect(_viewport, &SceneViewport::renderRegionStateChanged, this, [this]() { refreshRenderRegionButton(); });
    }
    refreshView();
    refreshRenderRegionButton();
}

void
SceneTopBar::refreshRenderRegionButton()
{
    SceneRenderRegionEdit::Inputs inputs;
    if (_viewport) {
        inputs = _viewport->getRenderRegionInputs();
    }
    inputs.enabled = _renderRegion->isChecked();
    const QString why = SceneRenderRegionEdit::reason(inputs);
    QString tip = tr("Shows the render region, the active USDRenderSettings node's Data Window, while looking "
                     "through its camera. Drag the handles to change it; the outside is dimmed.");
    if (!why.isEmpty()) {
        tip += QString::fromUtf8("\n\n") + why;
    }
    _renderRegion->setEnabled(_viewport && (SceneRenderRegionEdit::isAvailable(inputs) || inputs.enabled));
    _renderRegion->setToolTip(NATRON_NAMESPACE::convertFromPlainText(tip, NATRON_NAMESPACE::WhiteSpaceNormal));
}

void
SceneTopBar::refreshView()
{
    const char* icon = "natron/view-perspective.svg";
    QString view = tr("Free");
    if (_viewport) {
        view = _viewport->getViewDescription();
        if (_viewport->isUVMode()) {
            icon = "lucide/layout-grid.svg";
        } else if (!_viewport->getRenderer().getLookThroughCamera().empty()) {
            icon = "natron/look-through.svg";
        } else if (_viewport->getRenderer().getViewMode() != SceneViewportRenderer::eViewModePerspective) {
            icon = "natron/view-orthographic.svg";
        }
    }
    SceneBar::setIcon(_menus[1], icon);
    GuiApplicationManager* manager = dynamic_cast<GuiApplicationManager*>(AppManager::instance());
    const std::list<QKeySequence> uvKeys = manager ? manager->getKeySequenceForAction(QString::fromUtf8(kShortcutGroupViewer3D), QString::fromUtf8(kShortcutIDActionViewer3DToggleUVView))
                                                   : std::list<QKeySequence>();
    const QString uvKey = uvKeys.empty() ? QString() : uvKeys.front().toString(QKeySequence::NativeText);
    _menus[1]->setToolTip(uvKey.isEmpty() ? tr("View: %1").arg(view) : tr("View: %1. %2 switches between the 3D view and the UV view.").arg(view, uvKey));
    refreshPlateEnabled();
    refreshUVTools();
}

void
SceneTopBar::refreshUVTools()
{
    const bool live = _active && _viewport;
    const bool edit = live && _viewport->isUVMode() && _viewport->isUVEditOpen();
    const bool seams = live && _viewport->isUVSeamToolAvailable();
    const NodePtr node = (edit || seams) ? _viewport->uvToolNode() : NodePtr();
    const QString name = node ? QString::fromStdString(node->getLabel()) : QString();
    if (_uvToolsNode->text() != name) {
        _uvToolsNode->setText(name);
        _uvToolsNodeItem->setText(name);
    }
    _uvToolsNodeItem->setVisible(!name.isEmpty());
    {
        const bool tears = edit && _viewport->canUVTearOff();
        _uvTearOffItem->setVisible(edit);
        _uvTearOff->setEnabled(tears);
        const QSignalBlocker blocker(_uvTearOff);
        _uvTearOff->setChecked(tears && _viewport->getUVTearOff());
        const QString why = (edit && !tears) ? (QLatin1Char(' ') + SceneViewport::uvTearOffUnavailableReason()) : QString();
        const QString tip = QString::fromStdString(SceneBar::tipWithShortcut(uvTearOffTip() + why));
        if (tip != _uvTearOffTip) {
            _uvTearOffTip = tip;
            _uvTearOff->setToolTip(tip);
        }
    }
    _uvAlignItem->setVisible(edit);
    _uvStraightenItem->setVisible(edit);
    {
        const QString tool = _viewport ? _viewport->getUVSeamTool() : QString();
        _uvSeamCutItem->setVisible(seams);
        _uvSeamSewItem->setVisible(seams);
        const QSignalBlocker cutBlocker(_uvSeamCut);
        const QSignalBlocker sewBlocker(_uvSeamSew);
        _uvSeamCut->setChecked(seams && (tool == QLatin1String("cut")));
        _uvSeamSew->setChecked(seams && (tool == QLatin1String("sew")));
    }
    refreshUVStandIns();
    _uvBar->setVisible(edit || seams);
}

void
SceneTopBar::refreshUVStandIns()
{
    const std::pair<QToolButton*, QAction*> tools[] = {
        { _uvTearOff, _uvTearOffItem },
        { _uvAlign, _uvAlignItem },
        { _uvStraighten, _uvStraightenItem },
        { _uvSeamCut, _uvSeamCutItem },
        { _uvSeamSew, _uvSeamSewItem },
    };
    for (const auto& tool : tools) {
        tool.second->setEnabled(tool.first->isEnabled());
        tool.second->setToolTip(tool.first->toolTip());
        if (tool.second->isCheckable()) {
            tool.second->setChecked(tool.first->isChecked());
        }
    }
}

void
SceneTopBar::refreshPlateEnabled()
{
    const bool enabled = _active && _viewport && !_viewport->getRenderer().getLookThroughCamera().empty();
    const bool overridden = !_plateOverrideOwner.isEmpty();
    // The override shows its source whatever Plate Enabled and Plate Input say, so they are shown
    // as in force and left alone while it lasts.
    _plate->setEnabled(enabled && !overridden);
    _plateInput->setEnabled(enabled && !overridden);
    _plateOpacity->setEnabled(enabled);
    const QString tip = overridden ? tr("Plate: shown for %1 while its settings panel is open").arg(_plateOverrideOwner)
                                   : tr("Plate: show the plate input behind the scene while looking through a camera");
    _plate->setToolTip(NATRON_NAMESPACE::convertFromPlainText(tip, NATRON_NAMESPACE::WhiteSpaceNormal));
}

void
SceneTopBar::setPlateOverrideOwner(const QString& owner)
{
    if (owner == _plateOverrideOwner) {
        return;
    }
    _plateOverrideOwner = owner;
    refreshPlateEnabled();
}

void
SceneTopBar::setActive(bool shown,
                       bool progressive)
{
    _active = shown;
    for (QToolButton* button : _menus) {
        button->setEnabled(shown && _viewport);
    }
    refreshPlateEnabled();
    refreshUVTools();
    _maxSamplesItem->setVisible(progressive);
    _refinementPausedItem->setVisible(progressive);
    _refineSamplesItem->setVisible(progressive);
}

Button*
SceneTopBar::getPlateButton() const
{
    return _plate;
}

QComboBox*
SceneTopBar::getPlateInputBox() const
{
    return _plateInput;
}

QSlider*
SceneTopBar::getPlateOpacitySlider() const
{
    return _plateOpacity;
}

SpinBox*
SceneTopBar::getMaxSamplesBox() const
{
    return _maxSamples;
}

Button*
SceneTopBar::getRefinementPausedButton() const
{
    return _refinementPaused;
}

Button*
SceneTopBar::getRenderEverythingButton() const
{
    return _renderEverything;
}

Button*
SceneTopBar::getRenderRegionButton() const
{
    return _renderRegion;
}

Label*
SceneTopBar::getRefineSamplesLabel() const
{
    return _refineSamples;
}

void
SceneTopBar::addToolOptions(QWidget* container,
                            const NodePtr& node)
{
    if (!container || hasToolOptions(container)) {
        return;
    }
    ToolOptionsEntry entry;
    entry.container = container;
    entry.divider = SceneBar::makeSeparator(_toolOptions, false);
    entry.divider->setObjectName(QString::fromUtf8("sceneToolOptionsDivider"));
    entry.name = new Label(node ? QString::fromStdString(node->getLabel()) : QString(), _toolOptions);
    entry.name->setObjectName(QString::fromUtf8("sceneToolOptionsNode"));
    if (node) {
        Label* name = entry.name;
        QObject::connect(node.get(), &Node::scriptNameChanged, name, [name](const QString& scriptName) {
            name->setText(scriptName);
        });
    }
    const int end = _toolOptionsLayout->count() - 1;
    _toolOptionsLayout->insertWidget(end, entry.divider);
    _toolOptionsLayout->insertWidget(end + 1, entry.name);
    _toolOptionsLayout->insertWidget(end + 2, container);
    _toolOptionsEntries.push_back(entry);
    container->installEventFilter(this);
    refreshToolOptions();
}

bool
SceneTopBar::hasToolOptions(QWidget* container) const
{
    return container && (_toolOptionsLayout->indexOf(container) >= 0);
}

void
SceneTopBar::removeToolOptions(QWidget* container)
{
    if (!hasToolOptions(container)) {
        return;
    }
    container->removeEventFilter(this);
    _toolOptionsLayout->removeWidget(container);
    for (std::vector<ToolOptionsEntry>::iterator it = _toolOptionsEntries.begin(); it != _toolOptionsEntries.end(); ++it) {
        if (it->container == container) {
            _toolOptionsLayout->removeWidget(it->divider);
            _toolOptionsLayout->removeWidget(it->name);
            // deleteLater leaves them children of _toolOptions, still shown, until the event loop runs.
            it->divider->hide();
            it->name->hide();
            it->divider->deleteLater();
            it->name->deleteLater();
            _toolOptionsEntries.erase(it);
            break;
        }
    }
    refreshToolOptions();
}

bool
SceneTopBar::eventFilter(QObject* watched,
                         QEvent* event)
{
    if ((event->type() == QEvent::LayoutRequest) && ((watched == _toolOptions) || (watched == _toolOptions->content()))) {
        fitToolOptions();
    } else if ((event->type() == QEvent::ShowToParent) || (event->type() == QEvent::HideToParent)) {
        for (const ToolOptionsEntry& entry : _toolOptionsEntries) {
            if (entry.container == watched) {
                refreshToolOptions();
                break;
            }
        }
    }

    return QWidget::eventFilter(watched, event);
}

void
SceneTopBar::refreshToolOptions()
{
    bool any = false;
    for (const ToolOptionsEntry& entry : _toolOptionsEntries) {
        const bool shown = !entry.container->isHidden();
        entry.divider->setVisible(shown);
        entry.name->setVisible(shown);
        any = any || shown;
    }
    _toolOptions->setVisible(any);
    fitToolOptions();
}

void
SceneTopBar::fitToolOptions()
{
    const int width = _toolOptions->sizeHint().width();
    if (_toolOptions->maximumWidth() != width) {
        _toolOptions->setMaximumWidth(width);
    }
}

NATRON_NAMESPACE_EXIT
