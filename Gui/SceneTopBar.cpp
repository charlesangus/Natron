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
#include <QWidgetAction>

#include "Engine/AppManager.h"
#include "Engine/Node.h"
#include "Engine/Utils.h" // convertFromPlainText
#include "Engine/ViewerInstance.h"
#include "Gui/Button.h"
#include "Gui/GuiDensity.h"
#include "Gui/Label.h"
#include "Gui/OverflowBar.h"
#include "Gui/SceneBarCommon.h"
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

        return items;
    }, [plateInput]() { return plateInput ? plateInput->currentIndex() : -1; }, [plateInput](int index) {
        if (plateInput) {
            plateInput->setCurrentIndex(index);
            // The viewer applies a pick only on activated(), which setCurrentIndex() does not emit.
            Q_EMIT plateInput->activated(index);
        }
    }, this);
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
        _refineSamplesItem->setText(_refineSamples->text());
    });

    // Tool options are knob widgets the menu cannot copy, so they clip rather than fold. Ignoring
    // their width hint gives them only the room the bar leaves, so they clip before the bar folds;
    // the content's trailing stretch keeps the options at their own widths in that room, and in place
    // of a stretch after the row, which would halve that room.
    ClippingRow* toolOptions = new ClippingRow(this);
    _toolOptions = toolOptions;
    _toolOptions->setObjectName(QString::fromUtf8("sceneToolOptions"));
    _toolOptions->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    _toolOptionsLayout = new QHBoxLayout(toolOptions->content());
    _toolOptionsLayout->setContentsMargins(TO_DPIX(NATRON_DENSITY_TOOLBAR_SPACING * 2), 0, 0, 0);
    _toolOptionsLayout->setSpacing(TO_DPIX(NATRON_DENSITY_TOOLBAR_SPACING));
    _toolOptionsLayout->addStretch(1);
    layout->addWidget(_toolOptions);
    _toolOptions->hide();

    setActive(false, false);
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
    }
    refreshView();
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
