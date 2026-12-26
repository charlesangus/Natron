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

#include <QComboBox>
#include <QEvent>
#include <QFrame>
#include <QHBoxLayout>
#include <QMenu>
#include <QSlider>
#include <QToolButton>

#include "Engine/AppManager.h"
#include "Engine/Node.h"
#include "Engine/Utils.h" // convertFromPlainText
#include "Engine/ViewerInstance.h"
#include "Gui/Button.h"
#include "Gui/GuiDensity.h"
#include "Gui/Label.h"
#include "Gui/SceneBarCommon.h"
#include "Gui/SceneRenderRegionEdit.h"
#include "Gui/SceneViewport.h"
#include "Gui/SpinBox.h"

NATRON_NAMESPACE_ENTER

SceneTopBar::SceneTopBar(QWidget* parent)
    : QWidget(parent)
    , _active(false)
{
    setObjectName(QString::fromUtf8("sceneTopBar"));
    // At least the buttons' height whatever is shown, so hiding controls never moves the view.
    setMinimumHeight(TO_DPIY(SceneBar::kBarSize + 2));
    setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Fixed);
    QHBoxLayout* layout = new QHBoxLayout(this);
    layout->setSpacing(TO_DPIX(NATRON_DENSITY_TOOLBAR_SPACING));
    layout->setContentsMargins(TO_DPIX(NATRON_DENSITY_TOOLBAR_SPACING * 2), TO_DPIY(1), TO_DPIX(NATRON_DENSITY_TOOLBAR_SPACING * 2), TO_DPIY(1));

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
        QToolButton* button = SceneBar::makeIconButton(this, menus[i].name, menus[i].icon, false);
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
        layout->addWidget(button);
    }

    _plate = new Button(tr("Plate"), this);
    _plate->setObjectName(QString::fromUtf8("scenePlate"));
    _plate->setFocusPolicy(Qt::NoFocus);
    _plate->setCheckable(true);
    _plate->setChecked(false);
    _plate->setDown(false);
    layout->addWidget(_plate);

    _plateInput = new QComboBox(this);
    _plateInput->setObjectName(QString::fromUtf8("scenePlateInput"));
    _plateInput->setFocusPolicy(Qt::NoFocus);
    _plateInput->setToolTip(tr("Plate Input: the viewer input whose image is the plate."));
    layout->addWidget(_plateInput);

    _plateOpacity = new QSlider(Qt::Horizontal, this);
    _plateOpacity->setObjectName(QString::fromUtf8("scenePlateOpacity"));
    _plateOpacity->setRange(0, 100);
    _plateOpacity->setValue(100);
    _plateOpacity->setFixedWidth(TO_DPIX(70));
    _plateOpacity->setToolTip(tr("Plate Opacity: how opaque the plate is behind the scene, from 0 to 1."));
    layout->addWidget(_plateOpacity);
    refreshPlateEnabled();

    layout->addWidget(SceneBar::makeSeparator(this, false));

    const QString maxSamplesTt = NATRON_NAMESPACE::convertFromPlainText(tr("The samples per pixel the renderer refines the 3D view to; "
                                                                           "0 uses the renderer's default. MoonRay renders a square number "
                                                                           "of samples, the next one up when this is not one. A change restarts the render."),
                                                                        NATRON_NAMESPACE::WhiteSpaceNormal);
    _maxSamplesLabel = new Label(tr("Max Samples"), this);
    _maxSamplesLabel->setToolTip(maxSamplesTt);
    layout->addWidget(_maxSamplesLabel);
    _maxSamples = new SpinBox(this, SpinBox::eSpinBoxTypeInt);
    _maxSamples->setObjectName(QString::fromUtf8(kViewerParamMaxSamples));
    _maxSamples->setMinimum(0);
    _maxSamples->setValue(0);
    _maxSamples->setMinimumWidth(_maxSamples->fontMetrics().horizontalAdvance(QString::fromUtf8("1048576")) + TO_DPIX(24));
    _maxSamples->setToolTip(maxSamplesTt);
    layout->addWidget(_maxSamples);

    _refinementPaused = new Button(tr("Pause"), this);
    _refinementPaused->setObjectName(QString::fromUtf8(kViewerParamRefinementPaused));
    _refinementPaused->setFocusPolicy(Qt::NoFocus);
    _refinementPaused->setCheckable(true);
    _refinementPaused->setChecked(false);
    _refinementPaused->setDown(false);
    _refinementPaused->setToolTip(NATRON_NAMESPACE::convertFromPlainText(tr("Holds the refinement at its current samples; "
                                                                            "releasing it continues from them. Edits wait until it is released."),
                                                                         NATRON_NAMESPACE::WhiteSpaceNormal));
    layout->addWidget(_refinementPaused);

    _renderEverything = new Button(tr("Render Everything"), this);
    _renderEverything->setObjectName(QString::fromUtf8(kViewerParamRenderEverything));
    _renderEverything->setFocusPolicy(Qt::NoFocus);
    _renderEverything->setCheckable(true);
    _renderEverything->setChecked(false);
    _renderEverything->setDown(false);
    _renderEverything->setToolTip(NATRON_NAMESPACE::convertFromPlainText(tr("Renders the whole scene, ignoring the draw states, and loads every payload. "
                                                                            "Turning it off brings the draw states back and unloads nothing."),
                                                                         NATRON_NAMESPACE::WhiteSpaceNormal));
    layout->addWidget(_renderEverything);

    _renderRegion = new Button(tr("Render Region"), this);
    _renderRegion->setObjectName(QString::fromUtf8(kViewerParamEnableRenderRegion));
    _renderRegion->setFocusPolicy(Qt::NoFocus);
    _renderRegion->setCheckable(true);
    _renderRegion->setChecked(false);
    _renderRegion->setDown(false);
    QObject::connect(_renderRegion, &Button::toggled, this, [this]() { refreshRenderRegionButton(); });
    layout->addWidget(_renderRegion);

    _refineSamples = new Label(QString(), this);
    _refineSamples->setObjectName(QString::fromUtf8("refineSamples"));
    _refineSamples->setToolTip(NATRON_NAMESPACE::convertFromPlainText(tr("The samples per pixel of the frame shown, against the cap."),
                                                                      NATRON_NAMESPACE::WhiteSpaceNormal));
    layout->addWidget(_refineSamples);

    _toolOptions = new QWidget(this);
    _toolOptions->setObjectName(QString::fromUtf8("sceneToolOptions"));
    _toolOptionsLayout = new QHBoxLayout(_toolOptions);
    _toolOptionsLayout->setContentsMargins(TO_DPIX(NATRON_DENSITY_TOOLBAR_SPACING * 2), 0, 0, 0);
    _toolOptionsLayout->setSpacing(TO_DPIX(NATRON_DENSITY_TOOLBAR_SPACING));
    layout->addWidget(_toolOptions);
    layout->addStretch();
    _toolOptions->hide();

    setActive(false, false);
    refreshRenderRegionButton();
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
        if (!_viewport->getRenderer().getLookThroughCamera().empty()) {
            icon = "natron/look-through.svg";
        } else if (_viewport->getRenderer().getViewMode() != SceneViewportRenderer::eViewModePerspective) {
            icon = "natron/view-orthographic.svg";
        }
    }
    SceneBar::setIcon(_menus[1], icon);
    _menus[1]->setToolTip(tr("View: %1").arg(view));
    refreshPlateEnabled();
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
    _maxSamplesLabel->setVisible(progressive);
    _maxSamples->setVisible(progressive);
    _refinementPaused->setVisible(progressive);
    _refineSamples->setVisible(progressive);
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
    _toolOptionsLayout->addWidget(entry.divider);
    _toolOptionsLayout->addWidget(entry.name);
    _toolOptionsLayout->addWidget(container);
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
    if ((event->type() == QEvent::ShowToParent) || (event->type() == QEvent::HideToParent)) {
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
}

NATRON_NAMESPACE_EXIT
