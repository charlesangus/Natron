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


#include "KnobGui.h"

#include <algorithm>
#include <cassert>
#include <memory>
#include <stdexcept>

#include <QCoreApplication>
#include <QStatusBar>
#include <QTimer>
#include <QUndoCommand>

#include "Engine/AppInstance.h"
#include "Engine/AppManager.h"
#include "Engine/EffectInstance.h"
#include "Engine/KnobTypes.h"
#include "Engine/KnobValueOverride.h"
#include "Engine/Node.h"
#include "Engine/NodeGroup.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetKnobDrivers.h"
#include "Engine/Nodes/Network/NetworkBuilder.h"
#include "Engine/Nodes/Network/NetworkNode.h"
#include "Engine/Nodes/Scene/Shaders/ShaderParameter.h"
#include "Engine/Project.h"
#include "Engine/PythonUndoCommands.h"
#include "Engine/RFV.h"
#include "Engine/TrackMarker.h"
#include "Engine/TrackerContext.h"
#include "Engine/UndoKnobRef.h"
#include "Engine/UndoRecorder.h"
#include "Engine/ViewIdx.h"

#include "Gui/ClickableLabel.h"
#include "Gui/Gui.h"
#include "Gui/GuiApplicationManager.h"
#include "Gui/GuiDefines.h"
#include "Gui/KnobDriverRow.h"
#include "Gui/KnobGuiPrivate.h"
#include "Gui/NodeGraph.h"
#include "Gui/NodeGui.h"
#include "Gui/NodeSettingsPanel.h"
#include "Gui/TabWidget.h"
#include "Gui/UndoHistory.h"

NATRON_NAMESPACE_ENTER

// How long the status bar keeps the message of a refused hide, as in the node graph.
static const int kHidePortRefusedTimeoutMs = 5000;

/////////////// KnobGui
KnobGui::KnobGui(const KnobIPtr& /*knob*/,
                 KnobGuiContainerI* container)
    : QObject()
    , KnobGuiI()
    , std::enable_shared_from_this<KnobGui>()
    , _imp( new KnobGuiPrivate(container) )
{
}

KnobGui::~KnobGui()
{
}

void
KnobGui::initialize()
{
    KnobIPtr knob = getKnob();
    KnobGuiPtr thisShared = shared_from_this();

    assert(thisShared);
    if (!_imp->isInViewerUIKnob) {
        knob->setKnobGuiPointer(thisShared);
    }
    KnobHelper* helper = dynamic_cast<KnobHelper*>( knob.get() );
    assert(helper);
    if (helper) {
        KnobSignalSlotHandler* handler = helper->getSignalSlotHandler().get();
        // Pointer-to-member connects skip the signature parsing that string connects pay for
        // every knob of every panel build.
        QObject::connect(handler, &KnobSignalSlotHandler::redrawGuiCurve, this, &KnobGui::onRedrawGuiCurve);
        QObject::connect(handler, &KnobSignalSlotHandler::valueChanged, this, &KnobGui::onInternalValueChanged);
        QObject::connect(handler, &KnobSignalSlotHandler::keyFrameSet, this, &KnobGui::onInternalKeySet);
        QObject::connect(handler, &KnobSignalSlotHandler::keyFrameRemoved, this, &KnobGui::onInternalKeyRemoved);
        QObject::connect(handler, &KnobSignalSlotHandler::multipleKeyFramesSet, this, &KnobGui::onMultipleKeySet);
        QObject::connect(handler, &KnobSignalSlotHandler::multipleKeyFramesRemoved, this, &KnobGui::onMultipleKeyRemoved);
        QObject::connect(handler, &KnobSignalSlotHandler::secretChanged, this, &KnobGui::setSecret);
        QObject::connect(handler, &KnobSignalSlotHandler::enabledChanged, this, &KnobGui::setEnabledSlot);
        QObject::connect(handler, &KnobSignalSlotHandler::knobSlaved, this, &KnobGui::onKnobSlavedChanged);
        QObject::connect(handler, &KnobSignalSlotHandler::animationRemoved, this, &KnobGui::onInternalAnimationRemoved);
        QObject::connect(handler, &KnobSignalSlotHandler::setValueWithUndoStack, this, &KnobGui::onSetValueUsingUndoStack);
        QObject::connect(handler, &KnobSignalSlotHandler::dirty, this, &KnobGui::onSetDirty);
        QObject::connect(handler, &KnobSignalSlotHandler::animationLevelChanged, this, &KnobGui::onAnimationLevelChanged);
        QObject::connect(handler, &KnobSignalSlotHandler::appendParamEditChange, this, &KnobGui::onAppendParamEditChanged);
        QObject::connect(handler, &KnobSignalSlotHandler::frozenChanged, this, &KnobGui::onFrozenChanged);
        QObject::connect(handler, &KnobSignalSlotHandler::helpChanged, this, &KnobGui::onHelpChanged);
        QObject::connect(handler, &KnobSignalSlotHandler::expressionChanged, this, &KnobGui::onExprChanged);
        QObject::connect(handler, &KnobSignalSlotHandler::hasModificationsChanged, this, &KnobGui::onHasModificationsChanged);
        QObject::connect(handler, &KnobSignalSlotHandler::labelChanged, this, &KnobGui::onLabelChanged);
        QObject::connect(handler, &KnobSignalSlotHandler::dimensionNameChanged, this, &KnobGui::onDimensionNameChanged);
        QObject::connect(handler, &KnobSignalSlotHandler::viewerContextSecretChanged, this, &KnobGui::onViewerContextSecretChanged);
        QObject::connect(handler, &KnobSignalSlotHandler::linkChanged, this, &KnobGui::onLinkStateChanged);
        QObject::connect(handler, &KnobSignalSlotHandler::valueOverrideChanged, this, &KnobGui::onValueOverrideChanged);
    }
    // A linked node being deactivated or reactivated changes whether the knob reads as linked.
    EffectInstance* effect = dynamic_cast<EffectInstance*>(knob->getHolder());
    NodePtr node = effect ? effect->getNode() : NodePtr();
    if (node && !_imp->isInViewerUIKnob) {
        QObject::connect(node.get(), &Node::linksChanged, this, &KnobGui::onLinkStateChanged);
    }
    if (!_imp->isInViewerUIKnob) {
        _imp->guiCurves.resize( knob->getDimension() );
        if ( knob->canAnimate() ) {
            for (int i = 0; i < knob->getDimension(); ++i) {
                _imp->guiCurves[i].reset( new Curve( *( knob->getCurve(ViewIdx(0), i) ) ) );
            }
        }
    }
}

KnobGuiContainerI*
KnobGui::getContainer()
{
    return _imp->container;
}

void
KnobGui::removeGui()
{
    assert(!_imp->guiRemoved);
    for (std::vector<KnobIWPtr>::iterator it = _imp->knobsOnSameLine.begin(); it != _imp->knobsOnSameLine.end(); ++it) {
        KnobGuiPtr kg = _imp->container->getKnobGui( it->lock() );
        if (kg) {
            kg->_imp->removeFromKnobsOnSameLineVector( getKnob() );
        }
    }

    if ( _imp->knobsOnSameLine.empty() ) {
        if (_imp->isOnNewLine) {
            if (_imp->labelContainer) {
                _imp->labelContainer->deleteLater();
                _imp->labelContainer = 0;
            }
        }
        if (_imp->field) {
            _imp->field->deleteLater();
            _imp->field = 0;
        }
    } else {
        if (_imp->descriptionLabel) {
            _imp->descriptionLabel->deleteLater();
            _imp->descriptionLabel = 0;
        }
    }
    if (_imp->widgetCreated) {
        removeSpecificGui();
    }
    _imp->deferredRowBuild = std::function<void()>();
    _imp->guiRemoved = true;
}

void
KnobGui::setGuiRemoved()
{
    _imp->guiRemoved = true;
}

Gui*
KnobGui::getGui() const
{
    return _imp->container->getGui();
}

const QUndoCommand*
KnobGui::getLastUndoCommand() const
{
    return _imp->container->getLastUndoCommand();
}

bool
KnobGui::isUndoableEdit(const KnobIPtr& knob)
{
    if (!knob || !knob->getCanUndo()) {
        return false;
    }
    if (knob->getEvaluateOnChange()) {
        return true;
    }

    // A label, a note or a font size does not render but is still part of the project.
    return knob->getIsPersistent() && !dynamic_cast<KnobButton*>(knob.get());
}

void
KnobGui::pushUndoCommand(QUndoCommand* cmd)
{
    if (isUndoableEdit(getKnob())) {
        _imp->container->pushUndoCommand(cmd);
    } else {
        // The edit itself is not undoable, but what its callbacks change in the project is.
        KnobIPtr knob = getKnob();
        AppInstancePtr app = (knob && knob->getHolder()) ? knob->getHolder()->getApp() : AppInstancePtr();
        UndoStepGuard undoStep(app, cmd->text().toStdString());
        cmd->redo();
        delete cmd;
    }
}

void
KnobGui::createGUI(QWidget* fieldContainer,
                   QWidget* labelContainer,
                   KnobClickableLabel* label,
                   int warningIconSize,
                   QHBoxLayout* layout,
                   bool isOnNewLine,
                   int lastKnobSpacing,
                   const std::vector<KnobIPtr>& knobsOnSameLine)
{
    _imp->guiRemoved = false;
    _imp->buildingWidgets = true;
    _imp->deferredRowBuild = std::function<void()>();
    _imp->deferredRowPage.reset();
    _imp->deferredRowIndex = -1;
    _imp->hiddenWhileUnbuilt = false;
    KnobIPtr knob = getKnob();

    _imp->fieldLayout = layout;
    for (std::vector<KnobIPtr>::const_iterator it = knobsOnSameLine.begin(); it != knobsOnSameLine.end(); ++it) {
        _imp->knobsOnSameLine.push_back(*it);
    }
    _imp->field = fieldContainer;
    _imp->labelContainer = labelContainer;
    _imp->descriptionLabel = label;
    if (label) {
        label->setEditModeSelected(_imp->editModeSelected);
    }
    _imp->warningIndicator = 0;
    _imp->warningIconSize = label ? warningIconSize : 0;
    _imp->isOnNewLine = isOnNewLine;
    if (!isOnNewLine) {
        //layout->addStretch();
        int spacing;
        bool isViewerParam = _imp->container->isInViewerUIKnob();
        if (isViewerParam) {
            spacing = _imp->container->getItemsSpacingOnSameLine();
        } else {
            spacing = lastKnobSpacing;//knob->getSpacingBetweenitems();
            // Default sapcing is 0 on knobs, but use the default for the widget container so the UI doesn't appear cluttered
            // The minimum allowed spacing should be 1px
            if (spacing == 0) {
                spacing = _imp->container->getItemsSpacingOnSameLine();;
            }
        }
        if (spacing > 0) {
            layout->addSpacing( TO_DPIX(spacing) );
        }
        if (label) {
            layout->addWidget(label);
        }
    }


    if (label) {
        label->setToolTip( toolTip() );
    }

    // Parmetric knobs use the customInteract to actually draw something on top of the background
    KnobParametric* isParametric = dynamic_cast<KnobParametric*>( knob.get() );
    OfxParamOverlayInteractPtr customInteract = knob->getCustomInteract();
    if (customInteract && !isParametric) {
        _imp->customInteract = new CustomParamInteract(shared_from_this(), knob->getOfxParamHandle(), customInteract);
        layout->addWidget(_imp->customInteract);
    } else {
        createWidget(layout);
        onHasModificationsChanged();
        updateToolTip();
        if (!_imp->isInViewerUIKnob && LoopDriverEdit::canDrive(knob)) {
            _imp->driverRow = new KnobDriverRow(shared_from_this(), fieldContainer);
            layout->addWidget(_imp->driverRow);
            _imp->driverRow->refresh();
        }
        if (!_imp->isInViewerUIKnob) {
            createNetworkPortButton(layout, fieldContainer);
        }
    }

    // A linked knob's name takes the link colour, and its tool tip says what it is linked to.
    if (!_imp->isInViewerUIKnob) {
        onLinkStateChanged();
    }

    _imp->widgetCreated = true;
    _imp->buildingWidgets = false;

    refreshDrivenLabel();
    for (int i = 0; i < knob->getDimension(); ++i) {
        onExprChanged(i);

        /*updateGuiInternal(i);
           std::string exp = knob->getExpression(i);
           reflectExpressionState(i,!exp.empty());
           if (exp.empty()) {
            onAnimationLevelChanged(ViewSpec::all(), i);
           }*/
    }
} // KnobGui::createGUI

namespace {
NetworkNode*
networkNodeOf(const KnobIPtr& knob)
{
    return knob ? dynamic_cast<NetworkNode*>(knob->getHolder()) : nullptr;
}

// Ramp attributes share one knob, so a knob holding several attributes has no single port to toggle.
std::string
portAttributeOf(const NetworkNode& network,
                const KnobIPtr& knob)
{
    const std::string found = network.findKnobAttribute(knob.get());
    const NetworkAttribute* attribute = found.empty() ? nullptr : network.findAttribute(found);

    return (attribute && NetworkNode::canHidePort(*attribute)) ? found : std::string();
}

int
portIndexOf(const NetworkNode& network,
            const std::string& attribute)
{
    const std::vector<std::string> ports = network.getPorts();
    const std::vector<std::string>::const_iterator it = std::find(ports.begin(), ports.end(), attribute);

    return (it == ports.end()) ? -1 : (int)(it - ports.begin());
}
} // anonymous namespace

void
KnobGui::createNetworkPortButton(QHBoxLayout* layout,
                                 QWidget* parent)
{
    KnobIPtr knob = getKnob();
    NetworkNode* network = networkNodeOf(knob);

    if (!network) {
        return;
    }
    const std::string attribute = portAttributeOf(*network, knob);
    NodePtr node = network->getNode();
    if (attribute.empty() || !node) {
        return;
    }
    _imp->networkPortAttribute = attribute;
    QPushButton* button = new QPushButton(parent);
    button->setObjectName(QString::fromUtf8("networkPort:%1.%2").arg(QString::fromUtf8(node->getFullyQualifiedName().c_str()), QString::fromUtf8(knob->getName().c_str())));
    button->setCheckable(true);
    button->setFocusPolicy(Qt::NoFocus);
    button->setFixedSize(TO_DPIX(NATRON_SMALL_BUTTON_SIZE), TO_DPIY(NATRON_SMALL_BUTTON_SIZE));
    _imp->networkPortButton = button;
    layout->addWidget(button);
    QObject::connect(button, &QPushButton::clicked, this, [this]() { toggleNetworkPort(); });
    // Showing, hiding and their undo all rebuild the node's inputs.
    QObject::connect(node.get(), &Node::inputsInitialized, this, [this]() { refreshNetworkPortButton(); });
    refreshNetworkPortButton();
}

void
KnobGui::refreshNetworkPortButton()
{
    QPushButton* button = _imp->networkPortButton.data();
    NetworkNode* network = networkNodeOf(getKnob());

    if (!button || !network) {
        return;
    }
    const bool shown = portIndexOf(*network, _imp->networkPortAttribute) >= 0;
    button->blockSignals(true);
    button->setChecked(shown);
    button->blockSignals(false);
    button->setText(shown ? QString(QChar(0x25CF)) : QString(QChar(0x25CB)));
    button->setToolTip(shown ? tr("Hide Port: the parameter is no longer an input of the node.")
                             : tr("Show Port: the parameter becomes an input of the node, which a connection can drive."));
}

void
KnobGui::toggleNetworkPort()
{
    KnobIPtr knob = getKnob();
    NetworkNode* network = networkNodeOf(knob);
    NodePtr node = network ? network->getNode() : NodePtr();

    if (!node || _imp->networkPortAttribute.empty()) {
        refreshNetworkPortButton();

        return;
    }
    const int index = portIndexOf(*network, _imp->networkPortAttribute);
    if (index < 0) {
        showNetworkPort(node, _imp->networkPortAttribute);
    } else {
        if (node->getInput(index)) {
            Gui* gui = getGui();
            if (gui) {
                gui->statusBar()->showMessage(tr("Cannot hide %1: it is connected. Disconnect it first.").arg(QString::fromUtf8(_imp->networkPortAttribute.c_str())),
                                              kHidePortRefusedTimeoutMs);
            }
            refreshNetworkPortButton();

            return;
        }
        hideNetworkPort(node, _imp->networkPortAttribute);
    }
    refreshNetworkPortButton();
}

void
KnobGui::updateGuiInternal(int dimension)
{
    if (!_imp->customInteract) {
        updateGUI(dimension);
    } else {
        _imp->customInteract->update();
    }
}

void
KnobGui::onRightClickClicked(const QPoint & pos)
{
    QWidget *widget = qobject_cast<QWidget *>( sender() );

    if (widget) {
        QString objName = widget->objectName();
        objName = objName.remove( QString::fromUtf8("dim-") );
        showRightClickMenuForDimension( pos, objName.toInt() );
    }
}

void
KnobGui::enableRightClickMenu(QWidget* widget,
                              int dimension)
{
    QString name = QString::fromUtf8("dim-");

    name.append( QString::number(dimension) );
    widget->setContextMenuPolicy(Qt::CustomContextMenu);
    widget->setObjectName(name);
    QObject::connect( widget, SIGNAL(customContextMenuRequested(QPoint)), this, SLOT(onRightClickClicked(QPoint)) );
}

bool
KnobGui::shouldCreateLabel() const
{
    return true;
}

bool
KnobGui::isLabelOnSameColumn() const
{
    return false;
}

bool
KnobGui::isLabelBold() const
{
    return false;
}

bool
KnobGui::wantsTopAlignedLabel() const
{
    return false;
}

std::string
KnobGui::getDescriptionLabel() const
{
    return getKnob()->getLabel();
}

void
KnobGui::showRightClickMenuForDimension(const QPoint &,
                                        int dimension)
{
    KnobIPtr knob = getKnob();

    if ( knob->getIsSecret() ) {
        return;
    }

    createAnimationMenu(_imp->copyRightClickMenu, dimension);
    addRightClickMenuEntries(_imp->copyRightClickMenu);
    _imp->copyRightClickMenu->exec( QCursor::pos() );
} // showRightClickMenuForDimension

Menu*
KnobGui::createInterpolationMenu(QMenu* menu,
                                 int dimension,
                                 bool isEnabled)
{
    Menu* interpolationMenu = new Menu(menu);
    QString title;

    if (dimension == -1) {
        title = tr("Interpolation (all dimensions)");
    } else {
        title = tr("Interpolation");
    }
    interpolationMenu->setTitle(title);
    if (!isEnabled) {
        interpolationMenu->menuAction()->setEnabled(false);
    }

    QAction* constantInterpAction = new QAction(tr("Constant"), interpolationMenu);
    constantInterpAction->setData( QVariant(dimension) );
    QObject::connect( constantInterpAction, SIGNAL(triggered()), this, SLOT(onConstantInterpActionTriggered()) );
    interpolationMenu->addAction(constantInterpAction);

    QAction* linearInterpAction = new QAction(tr("Linear"), interpolationMenu);
    linearInterpAction->setData( QVariant(dimension) );
    QObject::connect( linearInterpAction, SIGNAL(triggered()), this, SLOT(onLinearInterpActionTriggered()) );
    interpolationMenu->addAction(linearInterpAction);

    QAction* smoothInterpAction = new QAction(tr("Smooth"), interpolationMenu);
    smoothInterpAction->setData( QVariant(dimension) );
    QObject::connect( smoothInterpAction, SIGNAL(triggered()), this, SLOT(onSmoothInterpActionTriggered()) );
    interpolationMenu->addAction(smoothInterpAction);

    QAction* catmullRomInterpAction = new QAction(tr("Catmull-Rom"), interpolationMenu);
    catmullRomInterpAction->setData( QVariant(dimension) );
    QObject::connect( catmullRomInterpAction, SIGNAL(triggered()), this, SLOT(onCatmullromInterpActionTriggered()) );
    interpolationMenu->addAction(catmullRomInterpAction);

    QAction* cubicInterpAction = new QAction(tr("Cubic"), interpolationMenu);
    cubicInterpAction->setData( QVariant(dimension) );
    QObject::connect( cubicInterpAction, SIGNAL(triggered()), this, SLOT(onCubicInterpActionTriggered()) );
    interpolationMenu->addAction(cubicInterpAction);

    QAction* horizInterpAction = new QAction(tr("Horizontal"), interpolationMenu);
    horizInterpAction->setData( QVariant(dimension) );
    QObject::connect( horizInterpAction, SIGNAL(triggered()), this, SLOT(onHorizontalInterpActionTriggered()) );
    interpolationMenu->addAction(horizInterpAction);

    menu->addAction( interpolationMenu->menuAction() );

    return interpolationMenu;
}

void
KnobGui::createAnimationMenu(QMenu* menu,
                             int dimension)
{
    if ( (dimension == 0) && !getAllDimensionsVisible() ) {
        dimension = -1;
    }

    KnobIPtr knob = getKnob();
    assert( dimension >= -1 && dimension < knob->getDimension() );
    menu->clear();
    bool dimensionHasKeyframeAtTime = false;
    bool hasAllKeyframesAtTime = true;
    int nDims = knob->getDimension();


    if (dimension == -1 && nDims == 1) {
        dimension = 0;
    }


    for (int i = 0; i < nDims; ++i) {
        AnimationLevelEnum lvl = knob->getAnimationLevel(i);
        if (lvl != eAnimationLevelOnKeyframe) {
            hasAllKeyframesAtTime = false;
        } else if ( dimension == i && (lvl == eAnimationLevelOnKeyframe) ) {
            dimensionHasKeyframeAtTime = true;
        }
    }

    bool hasDimensionSlaved = false;
    bool hasAnimation = false;
    bool dimensionHasAnimation = false;
    bool isEnabled = true;
    bool dimensionIsSlaved = false;

    for (int i = 0; i < nDims; ++i) {
        if ( knob->isSlave(i) ) {
            hasDimensionSlaved = true;

            if (i == dimension) {
                dimensionIsSlaved = true;
            }
        }
        if (knob->getKeyFramesCount(ViewIdx(0), i) > 0) {
            hasAnimation = true;
            if (dimension == i) {
                dimensionHasAnimation = true;
            }
        }

        if (hasDimensionSlaved && hasAnimation) {
            break;
        }
        if ( !knob->isEnabled(i) ) {
            isEnabled = false;
        }
    }

    bool isAppKnob = knob->getHolder() && knob->getHolder()->getApp();

    int drivenDimension = -1;
    bool anyTargetUndriven = false;
    for (int i = 0; i < nDims; ++i) {
        if ((dimension != -1) && (dimension != i)) {
            continue;
        }
        if (!isDimensionLockedByDriver(knob, i)) {
            anyTargetUndriven = true;
        } else if (drivenDimension == -1) {
            drivenDimension = i;
        }
    }
    const bool everyTargetDriven = (drivenDimension != -1) && !anyTargetUndriven;
    // The engine refuses these edits per driven dimension: one aimed at all dimensions still
    // reaches the undriven ones, so only a menu with nothing left to edit offers none.
    const bool knobEnabled = isEnabled;
    if (everyTargetDriven) {
        isEnabled = false;
    }

    if ( (knob->getDimension() > 1) && knob->isAnimationEnabled() && !hasDimensionSlaved && isAppKnob ) {
        ///Multi-dim actions
        if (!hasAllKeyframesAtTime) {
            QAction* setKeyAction = new QAction(tr("Set Key") + QLatin1Char(' ') + tr("(all dimensions)"), menu);
            setKeyAction->setData(-1);
            QObject::connect( setKeyAction, SIGNAL(triggered()), this, SLOT(onSetKeyActionTriggered()) );
            menu->addAction(setKeyAction);
            if (!isEnabled) {
                setKeyAction->setEnabled(false);
            }
        } else {
            QAction* removeKeyAction = new QAction(tr("Remove Key") + QLatin1Char(' ') + tr("(all dimensions)"), menu);
            removeKeyAction->setData(-1);
            QObject::connect( removeKeyAction, SIGNAL(triggered()), this, SLOT(onRemoveKeyActionTriggered()) );
            menu->addAction(removeKeyAction);
            if (!isEnabled) {
                removeKeyAction->setEnabled(false);
            }
        }

        if (hasAnimation) {
            QAction* removeAnyAnimationAction = new QAction(tr("Remove animation") + QLatin1Char(' ') + tr("(all dimensions)"), menu);
            removeAnyAnimationAction->setData(-1);
            QObject::connect( removeAnyAnimationAction, SIGNAL(triggered()), this, SLOT(onRemoveAnimationActionTriggered()) );
            if (!isEnabled) {
                removeAnyAnimationAction->setEnabled(false);
            }
            menu->addAction(removeAnyAnimationAction);
        }
    }
    if ( ( (dimension != -1) || (knob->getDimension() == 1) ) && knob->isAnimationEnabled() && !dimensionIsSlaved && isAppKnob ) {
        if ( !menu->isEmpty() ) {
            menu->addSeparator();
        }
        {
            ///Single dim action
            if (!dimensionHasKeyframeAtTime) {
                QAction* setKeyAction = new QAction(tr("Set Key"), menu);
                setKeyAction->setData(dimension);
                QObject::connect( setKeyAction, SIGNAL(triggered()), this, SLOT(onSetKeyActionTriggered()) );
                menu->addAction(setKeyAction);
                if (!isEnabled) {
                    setKeyAction->setEnabled(false);
                }
            } else {
                QAction* removeKeyAction = new QAction(tr("Remove Key"), menu);
                removeKeyAction->setData(dimension);
                QObject::connect( removeKeyAction, SIGNAL(triggered()), this, SLOT(onRemoveKeyActionTriggered()) );
                menu->addAction(removeKeyAction);
                if (!isEnabled) {
                    removeKeyAction->setEnabled(false);
                }
            }

            if (dimensionHasAnimation) {
                QAction* removeAnyAnimationAction = new QAction(tr("Remove animation"), menu);
                removeAnyAnimationAction->setData(dimension);
                QObject::connect( removeAnyAnimationAction, SIGNAL(triggered()), this, SLOT(onRemoveAnimationActionTriggered()) );
                menu->addAction(removeAnyAnimationAction);
                if (!isEnabled) {
                    removeAnyAnimationAction->setEnabled(false);
                }
            }
        }
    }
    if ( !menu->isEmpty() ) {
        menu->addSeparator();
    }

    if ((drivenDimension != -1) && isAppKnob) {
        addGoToCurveNetworkAction(menu, drivenDimension);
    }

    if ((hasAnimation || (drivenDimension != -1)) && isAppKnob) {
        QAction* showInCurveEditorAction = new QAction(tr("Show in curve editor"), menu);
        QObject::connect( showInCurveEditorAction, SIGNAL(triggered()), this, SLOT(onShowInCurveEditorActionTriggered()) );
        menu->addAction(showInCurveEditorAction);
        if (!knobEnabled) {
            showInCurveEditorAction->setEnabled(false);
        }
    }

    if (hasAnimation && isAppKnob) {

        if ( (knob->getDimension() > 1) && !hasDimensionSlaved ) {
            Menu* interpMenu = createInterpolationMenu(menu, -1, isEnabled);
            Q_UNUSED(interpMenu);
        }
        if (dimensionHasAnimation && !dimensionIsSlaved) {
            if ( (dimension != -1) || (knob->getDimension() == 1) ) {
                Menu* interpMenu = createInterpolationMenu(menu, dimension != -1 ? dimension : 0, isEnabled);
                Q_UNUSED(interpMenu);
            }
        }
    }

    {
        Menu* copyMenu = new Menu(menu);
        copyMenu->setTitle( tr("Copy") );

        if (dimension != -1 || nDims == 1) {
            if (hasAnimation && isAppKnob) {
                QAction* copyAnimationAction = new QAction(tr("Copy Animation"), copyMenu);
                copyAnimationAction->setData(dimension);
                QObject::connect( copyAnimationAction, SIGNAL(triggered()), this, SLOT(onCopyAnimationActionTriggered()) );
                copyMenu->addAction(copyAnimationAction);
            }


            QAction* copyValuesAction = new QAction(tr("Copy Value"), copyMenu);
            copyValuesAction->setData( QVariant(dimension) );
            copyMenu->addAction(copyValuesAction);
            QObject::connect( copyValuesAction, SIGNAL(triggered()), this, SLOT(onCopyValuesActionTriggered()) );


            if (isAppKnob) {
                QAction* copyLinkAction = new QAction(tr("Copy Link"), copyMenu);
                copyLinkAction->setData( QVariant(dimension) );
                copyMenu->addAction(copyLinkAction);
                QObject::connect( copyLinkAction, SIGNAL(triggered()), this, SLOT(onCopyLinksActionTriggered()) );
            }
        }

        if (knob->getDimension() > 1) {
            if (hasAnimation && isAppKnob) {
                QString title = tr("Copy Animation");
                title += QLatin1Char(' ');
                title += tr("(all dimensions)");
                QAction* copyAnimationAction = new QAction(title, copyMenu);
                copyAnimationAction->setData(-1);
                QObject::connect( copyAnimationAction, SIGNAL(triggered()), this, SLOT(onCopyAnimationActionTriggered()) );
                copyMenu->addAction(copyAnimationAction);
            }
            {
                QString title = tr("Copy Values");
                title += QLatin1Char(' ');
                title += tr("(all dimensions)");
                QAction* copyValuesAction = new QAction(title, copyMenu);
                copyValuesAction->setData(-1);
                copyMenu->addAction(copyValuesAction);
                QObject::connect( copyValuesAction, SIGNAL(triggered()), this, SLOT(onCopyValuesActionTriggered()) );
            }

            if (isAppKnob) {
                QString title = tr("Copy Link");
                title += QLatin1Char(' ');
                title += tr("(all dimensions)");
                QAction* copyLinkAction = new QAction(title, copyMenu);
                copyLinkAction->setData(-1);
                copyMenu->addAction(copyLinkAction);
                QObject::connect( copyLinkAction, SIGNAL(triggered()), this, SLOT(onCopyLinksActionTriggered()) );
            }

        }

        menu->addAction( copyMenu->menuAction() );
    }

    ///If the clipboard is either empty or has no animation, disable the Paste animation action.
    KnobIPtr fromKnob;
    KnobClipBoardType type;

    //cbDim is ignored for now
    int cbDim;
    appPTR->getKnobClipBoard(&type, &fromKnob, &cbDim);

    // Knobs of different dimensions paste per component: see KnobI::getPasteSourceDimension().
    if (fromKnob && (fromKnob != knob) && isAppKnob) {
        if (KnobI::areTypesCompatibleForSlave(fromKnob.get(), knob.get())) {
            QString titlebase;
            if (type == eKnobClipBoardTypeCopyValue) {
                titlebase = tr("Paste Value");
            } else if (type == eKnobClipBoardTypeCopyAnim) {
                titlebase = tr("Paste Animation");
            } else if (type == eKnobClipBoardTypeCopyLink) {
                titlebase = tr("Paste Link");
            }

            const bool linkRefused = (type == eKnobClipBoardTypeCopyLink) && KnobI::isAliasKnob(fromKnob.get());
            const QString linkRefusedTip = tr("Cannot paste a link from an alias parameter: the target would join its permanent link group and could never be unlinked.");
            bool ignorePaste = (!knob->isAnimationEnabled() && type == eKnobClipBoardTypeCopyAnim);
            if (!ignorePaste) {
                if ((knob->getDimension() > 1) && !hasDimensionSlaved) {
                    QString title = titlebase;
                    title += QLatin1Char(' ');
                    title += tr("(all dimensions)");
                    QAction* pasteAction = new QAction(title, menu);
                    pasteAction->setData(-1);
                    QObject::connect( pasteAction, SIGNAL(triggered()), this, SLOT(onPasteActionTriggered()) );
                    menu->addAction(pasteAction);
                    if (!isEnabled) {
                        pasteAction->setEnabled(false);
                    }
                    if (linkRefused) {
                        pasteAction->setEnabled(false);
                        pasteAction->setToolTip(linkRefusedTip);
                    }
                }

                if ( ( (dimension != -1) || (knob->getDimension() == 1) ) && !dimensionIsSlaved ) {
                    QAction* pasteAction = new QAction(titlebase, menu);
                    pasteAction->setData(dimension != -1 ? dimension : 0);
                    QObject::connect( pasteAction, SIGNAL(triggered()), this, SLOT(onPasteActionTriggered()) );
                    menu->addAction(pasteAction);
                    if (!isEnabled) {
                        pasteAction->setEnabled(false);
                    }
                    if (linkRefused) {
                        pasteAction->setEnabled(false);
                        pasteAction->setToolTip(linkRefusedTip);
                    }
                }
            }
        }
    }

    if ( (knob->getDimension() > 1) && !hasDimensionSlaved ) {
        QAction* resetDefaultAction = new QAction(tr("Reset to default") + QLatin1Char(' ') + tr("(all dimensions)"), _imp->copyRightClickMenu);
        resetDefaultAction->setData( QVariant(-1) );
        QObject::connect( resetDefaultAction, SIGNAL(triggered()), this, SLOT(onResetDefaultValuesActionTriggered()) );
        menu->addAction(resetDefaultAction);
        if (!isEnabled) {
            resetDefaultAction->setEnabled(false);
        }
    }
    if ( ( (dimension != -1) || (knob->getDimension() == 1) ) && !dimensionIsSlaved ) {
        QAction* resetDefaultAction = new QAction(tr("Reset to default"), _imp->copyRightClickMenu);
        resetDefaultAction->setData( QVariant(dimension) );
        QObject::connect( resetDefaultAction, SIGNAL(triggered()), this, SLOT(onResetDefaultValuesActionTriggered()) );
        menu->addAction(resetDefaultAction);
        if (!isEnabled) {
            resetDefaultAction->setEnabled(false);
        }
    }

    if ( !menu->isEmpty() ) {
        menu->addSeparator();
    }


    bool dimensionHasExpression = false;
    bool hasExpression = false;
    for (int i = 0; i < knob->getDimension(); ++i) {
        std::string dimExpr = knob->getExpression(i);
        if (i == dimension) {
            dimensionHasExpression = !dimExpr.empty();
        }
        hasExpression |= !dimExpr.empty();
    }
    const bool canSetExpression = isAppKnob && knob->supportsExpressions();
    if ((knob->getDimension() > 1) && !hasDimensionSlaved && canSetExpression) {
        QAction* setExprsAction = new QAction( ( hasExpression ? tr("Edit expression") :
                                                 tr("Set expression") ) + QLatin1Char(' ') + tr("(all dimensions)"), menu );
        setExprsAction->setData(-1);
        QObject::connect( setExprsAction, SIGNAL(triggered()), this, SLOT(onSetExprActionTriggered()) );
        if (!isEnabled) {
            setExprsAction->setEnabled(false);
        }
        menu->addAction(setExprsAction);

        if (hasExpression) {
            QAction* clearExprAction = new QAction(tr("Clear expression") + QLatin1Char(' ') + tr("(all dimensions)"), menu);
            QObject::connect( clearExprAction, SIGNAL(triggered()), this, SLOT(onClearExprActionTriggered()) );
            clearExprAction->setData(-1);
            if (!isEnabled) {
                clearExprAction->setEnabled(false);
            }
            menu->addAction(clearExprAction);
        }
    }
    if (((dimension != -1) || (knob->getDimension() == 1)) && !dimensionIsSlaved && canSetExpression) {
        QAction* setExprAction = new QAction(dimensionHasExpression ? tr("Edit expression...") : tr("Set expression..."), menu);
        QObject::connect( setExprAction, SIGNAL(triggered()), this, SLOT(onSetExprActionTriggered()) );
        setExprAction->setData(dimension);
        if (!isEnabled) {
            setExprAction->setEnabled(false);
        }
        menu->addAction(setExprAction);

        if (dimensionHasExpression) {
            QAction* clearExprAction = new QAction(tr("Clear expression"), menu);
            QObject::connect( clearExprAction, SIGNAL(triggered()), this, SLOT(onClearExprActionTriggered()) );
            clearExprAction->setData(dimension);
            if (!isEnabled) {
                clearExprAction->setEnabled(false);
            }
            menu->addAction(clearExprAction);
        }
    }

    ///find-out to which node that master knob belongs to
    KnobHolder* holder = knob->getHolder();
    EffectInstance* isEffect = dynamic_cast<EffectInstance*>(holder);
    NodeCollectionPtr collec;
    NodeGroup* isCollecGroup = 0;
    if (isEffect) {
        collec = isEffect->getNode()->getGroup();
        isCollecGroup = dynamic_cast<NodeGroup*>( collec.get() );
    }

    // Link groups: the knob unlinks or re-links as a whole. Alias links are permanent and offer neither.
    if (isAppKnob && hasLinkPartners()) {
        menu->addSeparator();
        bool isLinked = false;
        for (int i = 0; i < knob->getDimension(); ++i) {
            isLinked |= knob->isLinked(i) && !knob->isLinkPermanent(i);
        }
        if (isLinked) {
            QAction* unlinkAction = new QAction(tr("Unlink"), menu);
            QObject::connect(unlinkAction, SIGNAL(triggered()), this, SLOT(onUnlinkFromGroupsActionTriggered()));
            menu->addAction(unlinkAction);
        }
        if (knob->hasRelinkableGroups()) {
            QAction* relinkAction = new QAction(tr("Re-link (discards local values)"), menu);
            QObject::connect(relinkAction, SIGNAL(triggered()), this, SLOT(onRelinkToGroupsActionTriggered()));
            menu->addAction(relinkAction);
        }
    }

    // Internal slave links are not link groups: the Tracker's linked CornerPin/Transform export and track markers
    // still slave knobs, and keep this "Unlink from" item.
    if ( isAppKnob && ( ( hasDimensionSlaved && (dimension == -1) ) || dimensionIsSlaved ) ) {
        menu->addSeparator();

        std::string knobName;
        if ((dimension != -1 || knob->getDimension() == 1) && dimensionIsSlaved) {
            std::pair<int, KnobIPtr> master = knob->getMaster(dimension);
            KnobIPtr masterKnob = master.second;

            KnobHolder* masterHolder = masterKnob->getHolder();
            if (masterHolder) {
                TrackMarker* isTrackMarker = dynamic_cast<TrackMarker*>(masterHolder);
                EffectInstance* isEffect = dynamic_cast<EffectInstance*>(masterHolder);
                if (isTrackMarker) {
                    knobName.append( isTrackMarker->getContext()->getNode()->getScriptName() );
                    knobName += '.';
                    knobName += isTrackMarker->getScriptName_mt_safe();
                } else if (isEffect) {
                    knobName += isEffect->getScriptName_mt_safe();
                }

            }


            knobName.append(".");
            knobName.append( masterKnob->getName() );
            if (masterKnob->getDimension() > 1) {
                knobName.append(".");
                knobName.append( masterKnob->getDimensionName(master.first) );
            }
        }
        QString actionText = tr("Unlink");
        if ( !knobName.empty() ) {
            actionText.append( QString::fromUtf8(" from ") );
            actionText.append( QString::fromUtf8( knobName.c_str() ) );
        }
        QAction* unlinkAction = new QAction(actionText, menu);
        unlinkAction->setData( QVariant(dimension) );
        QObject::connect( unlinkAction, SIGNAL(triggered()), this, SLOT(onUnlinkActionTriggered()) );
        menu->addAction(unlinkAction);
    }
    ShaderParameter* parameter = dynamic_cast<ShaderParameter*>(holder);
    const KnobBoolPtr parameterShow = (parameter && parameter->isValueKnob(knob.get())) ? parameter->getShowOnBuilderPanelKnob() : KnobBoolPtr();
    if (isCollecGroup && !knob->getAliasMaster() && parameterShow) {
        // The Parameter owns its control: promoting through Show lets Show and deletion remove it.
        QAction* promoteParameter = new QAction(tr("Promote to builder"), menu);
        const KnobIWPtr weakShow = parameterShow;
        QObject::connect(promoteParameter, &QAction::triggered, this, [this, weakShow]() {
            const KnobBoolPtr show = std::dynamic_pointer_cast<KnobBool>(weakShow.lock());
            if (!show) {
                return;
            }
            UndoHistory* history = getGui() ? getGui()->getUndoHistory() : nullptr;
            if (history) {
                history->openStep(tr("Promote to builder"));
            }
            recordKnobEdit(show);
            show->setValue(true);
            if (history) {
                history->closeStep();
            }
            if (show->getHolder() && show->getHolder()->getApp()) {
                show->getHolder()->getApp()->triggerAutoSave();
            }
        });
        menu->addAction(promoteParameter);
    } else if (isCollecGroup && !knob->getAliasMaster()) {
        const NetworkBuilder* builder = dynamic_cast<NetworkBuilder*>(isCollecGroup);
        QAction* createMasterOnGroup = new QAction(builder ? tr("Promote to builder") : tr("Create alias on group"), menu);
        QObject::connect( createMasterOnGroup, SIGNAL(triggered()), this, SLOT(onCreateAliasOnGroupActionTriggered()) );
        menu->addAction(createMasterOnGroup);
        // Several shaders' parameters can read one promoted parameter of the builder.
        const std::vector<KnobIPtr> promoted = builder ? builder->getConnectableParameters(knob) : std::vector<KnobIPtr>();
        if (!promoted.empty()) {
            QMenu* connectMenu = menu->addMenu(tr("Connect to builder parameter"));
            for (const KnobIPtr& candidate : promoted) {
                const QString label = QString::fromStdString(candidate->getLabel() + " (" + candidate->getName() + ")");
                QAction* connectAction = connectMenu->addAction(label);
                const KnobIWPtr weakCandidate = candidate;
                const KnobIWPtr weakKnob = knob;
                QObject::connect(connectAction, &QAction::triggered, this, [this, weakCandidate, weakKnob, label]() {
                    const KnobIPtr target = weakCandidate.lock();
                    const KnobIPtr alias = weakKnob.lock();
                    if (!target || !alias) {
                        return;
                    }
                    UndoHistory* history = getGui() ? getGui()->getUndoHistory() : nullptr;
                    if (history) {
                        history->openStep(tr("Connect to %1").arg(label));
                    }
                    recordKnobEdit(alias);
                    const bool connected = alias->setKnobAsAliasOfThis(target, true);
                    if (history) {
                        history->closeStep();
                    }
                    if (connected && alias->getHolder() && alias->getHolder()->getApp()) {
                        alias->getHolder()->getApp()->triggerAutoSave();
                    }
                });
            }
        }
    }
    if (isAppKnob && RFV::isNodeVariable(knob)) {
        menu->addSeparator();
        QAction* promoteAction = new QAction(tr("Add to project variables"), menu);
        std::string reason;
        if (!RFV::canPromoteToProject(knob, &reason)) {
            promoteAction->setEnabled(false);
            promoteAction->setToolTip(QString::fromUtf8(reason.c_str()));
            menu->setToolTipsVisible(true);
        }
        QObject::connect(promoteAction, SIGNAL(triggered()), this, SLOT(onPromoteToProjectActionTriggered()));
        menu->addAction(promoteAction);
    }
    if (_imp->driverRow) {
        menu->addSeparator();
        // Unfolded fields scope the menu to one dimension; every dimension stays reachable too.
        std::vector<int> scopes;
        if ((dimension >= 0) && (knob->getDimension() > 1)) {
            scopes.push_back(-1);
        }
        scopes.push_back(dimension);
        const bool outsideLoops = LoopDriverEdit::loopVariables(LoopDriverEdit::nodeOf(knob)).empty();
        for (int scope : scopes) {
            QString suffix;
            if ((scope < 0) && (dimension >= 0)) {
                suffix = QLatin1Char(' ') + tr("(all dimensions)");
            }
            if (LoopDriverEdit::isDriven(knob, scope)) {
                QAction* removeAction = new QAction(tr("Remove loop driver") + suffix, menu);
                removeAction->setData(scope);
                QObject::connect(removeAction, SIGNAL(triggered()), this, SLOT(onRemoveLoopDriverActionTriggered()));
                menu->addAction(removeAction);
            } else {
                QAction* driveAction = new QAction(tr("Drive from loop") + suffix, menu);
                driveAction->setData(scope);
                if (outsideLoops) {
                    driveAction->setEnabled(false);
                    driveAction->setToolTip(tr("The node is not inside a loop: no loop, for-each or solver end below it pairs with a begin above it."));
                    menu->setToolTipsVisible(true);
                }
                QObject::connect(driveAction, SIGNAL(triggered()), this, SLOT(onDriveFromLoopActionTriggered()));
                menu->addAction(driveAction);
            }
        }
    }
} // createAnimationMenu

void
KnobGui::reflectDriverState(bool driven)
{
    if (_imp->customInteract || _imp->guiRemoved || !_imp->hasWidgets()) {
        return;
    }
    if (driven) {
        _hide();
    } else {
        _show();
    }
}

void
KnobGui::onDriveFromLoopActionTriggered()
{
    QAction* action = qobject_cast<QAction*>(sender());

    LoopDriverEdit::driveFromLoop(getGui(), getKnob(), action ? action->data().toInt() : -1);
}

void
KnobGui::onRemoveLoopDriverActionTriggered()
{
    QAction* action = qobject_cast<QAction*>(sender());

    LoopDriverEdit::removeLoopDriver(getGui(), getKnob(), action ? action->data().toInt() : -1);
}

namespace {

// The history's entry for a promote. A promote that made no copy leaves no entry.
class PromoteToProjectUndoCommand
    : public QUndoCommand {
public:
    explicit PromoteToProjectUndoCommand(const std::shared_ptr<RFV::PromoteToProjectCommand>& command)
        : QUndoCommand()
        , _command(command)
    {
        setText(QString::fromUtf8(command->getText().c_str()));
    }

    virtual void undo() OVERRIDE FINAL
    {
        _command->undo();
    }

    virtual void redo() OVERRIDE FINAL
    {
        _command->redo();
        if (!_command->getProjectVariable()) {
            setObsolete(true);
        }
    }

private:
    std::shared_ptr<RFV::PromoteToProjectCommand> _command;
};

// Runs once the right-click menu and the slot that queued it have returned: promoting rebuilds
// the node's user knobs, and with them the GUI of the knob whose menu asked for it.
void
promoteToProjectNow(const KnobIPtr& knob,
                    Gui* gui)
{
    std::string error;
    if (!RFV::canPromoteToProject(knob, &error)) {
        Notifications::error(KnobGui::tr("Add to project variables").toStdString(), error);

        return;
    }
    std::shared_ptr<RFV::PromoteToProjectCommand> command = std::make_shared<RFV::PromoteToProjectCommand>(knob);
    UndoHistory* history = gui ? gui->getUndoHistory() : 0;
    ProjectPtr project = knob->getHolder()->getApp()->getProject();
    if (history) {
        history->push(new PromoteToProjectUndoCommand(command), UndoScope(project.get()));
    } else {
        command->redo();
    }
    if (!command->getProjectVariable()) {
        Notifications::error(KnobGui::tr("Add to project variables").toStdString(), command->getError());
    }
}

} // namespace

void
KnobGui::onPromoteToProjectActionTriggered()
{
    KnobIWPtr knob = getKnob();
    Gui* gui = _imp->container ? _imp->container->getGui() : 0;
    // The window outlives the panels; were it to go first, the queued call would go with it.
    QObject* context = gui ? static_cast<QObject*>(gui) : QCoreApplication::instance();
    QMetaObject::invokeMethod(context, [knob, gui]() {
        KnobIPtr variable = lockUndoKnob(knob);
        if (variable) {
            promoteToProjectNow(variable, gui);
        } }, Qt::QueuedConnection);
}

KnobIPtr
KnobGui::createDuplicateOnNode(EffectInstance* effect,
                               bool makeAlias,
                               const KnobPagePtr& page,
                               const KnobGroupPtr& group,
                               int indexInParent)
{
    ///find-out to which node that master knob belongs to
    assert( getKnob()->getHolder()->getApp() );
    KnobIPtr knob = getKnob();

    if (!makeAlias) {
        for (int i = 0; i < knob->getDimension(); ++i) {
            std::string expr = knob->getExpression(i);
            if ( !expr.empty() ) {
                StandardButtonEnum rep = Dialogs::questionDialog( tr("Expression").toStdString(), tr("This operation will create "
                                                                                                     "an expression link between this parameter and the new parameter on the group"
                                                                                                     " which will wipe the current expression(s).\n"
                                                                                                     "Continue anyway?").toStdString(), false,
                                                                  StandardButtons(eStandardButtonOk | eStandardButtonCancel) );
                if (rep != eStandardButtonYes) {
                    return KnobIPtr();
                }
            }
        }
    }

    EffectInstance* isEffect = dynamic_cast<EffectInstance*>( knob->getHolder() );
    if (!isEffect) {
        return KnobIPtr();
    }
    const std::string& nodeScriptName = isEffect->getNode()->getScriptName();
    std::string newKnobName = nodeScriptName +  knob->getName();
    KnobIPtr ret;
    try {
        ret = knob->createDuplicateOnHolder(effect,
                                            page,
                                            group,
                                            indexInParent,
                                            makeAlias,
                                            newKnobName,
                                            knob->getLabel(),
                                            knob->getHintToolTip(),
                                            true,
                                            true);
    } catch (const std::exception& e) {
        Dialogs::errorDialog( tr("Error while creating parameter").toStdString(), e.what() );

        return KnobIPtr();
    }

    if (ret) {
        NodeGuiIPtr groupNodeGuiI = effect->getNode()->getNodeGui();
        NodeGui* groupNodeGui = dynamic_cast<NodeGui*>( groupNodeGuiI.get() );
        assert(groupNodeGui);
        if (groupNodeGui) {
            groupNodeGui->ensurePanelCreated();
        }
    }
    effect->getApp()->triggerAutoSave();

    return ret;
} // KnobGui::createDuplicateOnNode

bool
KnobGui::isDimensionDriven(const KnobIPtr& knob,
                           int dimension)
{
    KnobHelper* helper = dynamic_cast<KnobHelper*>(knob.get());

    return helper && helper->hasValueOverrides() && bool(helper->getValueOverride(dimension));
}

bool
KnobGui::isDimensionLockedByDriver(const KnobIPtr& knob,
                                   int dimension)
{
    KnobHelper* helper = dynamic_cast<KnobHelper*>(knob.get());
    if (!helper || !helper->hasValueOverrides()) {
        return false;
    }
    const KnobValueOverridePtr valueOverride = helper->getValueOverride(dimension);

    return valueOverride && !valueOverride->isAdditive();
}

NodePtr
KnobGui::getDimensionDriver(const KnobIPtr& knob,
                            int dimension)
{
    if (!isDimensionDriven(knob, dimension)) {
        return NodePtr();
    }
    KnobHolder* holder = knob->getHolder();
    AppInstancePtr app = holder ? holder->getApp() : AppInstancePtr();
    CurveNetKnobDrivers* drivers = app ? app->getCurveNetKnobDrivers() : 0;

    return drivers ? drivers->getDriver(*knob, dimension) : NodePtr();
}

QString
KnobGui::getDriverPath(const NodePtr& driver)
{
    if (!driver) {
        return QString();
    }
    NodeGroupPtr network = std::dynamic_pointer_cast<NodeGroup>(driver->getGroup());
    NodePtr networkNode = network ? network->getNode() : NodePtr();
    if (!networkNode) {
        return QString::fromUtf8(driver->getFullyQualifiedName().c_str());
    }

    return QString::fromUtf8((networkNode->getFullyQualifiedName() + "/" + driver->getScriptName_mt_safe()).c_str());
}

NodePtr
KnobGui::goToCurveNetwork(int dimension)
{
    KnobIPtr knob = getKnob();
    NodePtr driver = knob ? getDimensionDriver(knob, dimension) : NodePtr();
    Gui* gui = getGui();
    if (!driver || !gui) {
        return driver;
    }
    NodeGroupPtr network = std::dynamic_pointer_cast<NodeGroup>(driver->getGroup());
    NodeGraph* graph = network ? dynamic_cast<NodeGraph*>(network->getNodeGraph()) : 0;
    if (graph) {
        TabWidget* parentTab = dynamic_cast<TabWidget*>(graph->parentWidget());
        if (parentTab) {
            parentTab->setCurrentWidget(graph);
        } else {
            NodeGraph* lastSelectedGraph = gui->getLastSelectedGraph();
            if (lastSelectedGraph) {
                parentTab = dynamic_cast<TabWidget*>(lastSelectedGraph->parentWidget());
            }
            if (!parentTab && !gui->getPanes().empty()) {
                parentTab = gui->getPanes().front();
            }
            if (parentTab) {
                parentTab->appendTab(graph, graph);
            }
        }
    }
    NodeGuiPtr driverGui = std::dynamic_pointer_cast<NodeGui>(driver->getNodeGui());
    if (!driverGui) {
        return driver;
    }
    if (graph) {
        graph->selectNode(driverGui, false);
        graph->centerOnItem(driverGui.get());
    }
    driverGui->setVisibleSettingsPanel(true);
    if (DockablePanel* panel = driverGui->getSettingPanel()) {
        gui->putSettingsPanelFirst(panel);
        if (gui->getPropertiesPaneState() == Gui::eHiddenTab) {
            gui->revealPropertiesPane();
        }
    }

    return driver;
}

QAction*
KnobGui::addGoToCurveNetworkAction(QMenu* menu,
                                   int dimension)
{
    KnobIPtr knob = getKnob();
    if (!menu || !knob || !getDimensionDriver(knob, dimension)) {
        return 0;
    }
    QAction* goToNetworkAction = new QAction(tr("Go To Curve Network"), menu);
    goToNetworkAction->setObjectName(QString::fromUtf8("goToCurveNetwork"));
    goToNetworkAction->setData(dimension);
    goToNetworkAction->setToolTip(tr("Shows the node driving this parameter inside its curve network."));
    QObject::connect(goToNetworkAction, &QAction::triggered, this, &KnobGui::onGoToCurveNetworkActionTriggered);
    menu->addAction(goToNetworkAction);

    return goToNetworkAction;
}

void
KnobGui::onGoToCurveNetworkActionTriggered()
{
    QAction* action = qobject_cast<QAction*>(sender());
    if (!action) {
        return;
    }
    goToCurveNetwork(action->data().toInt());
}

void
KnobGui::refreshDrivenLabel()
{
    if (!_imp->descriptionLabel) {
        return;
    }
    KnobIPtr knob = getKnob();
    bool driven = false;
    for (int i = 0; knob && (i < knob->getDimension()) && !driven; ++i) {
        driven = isDimensionDriven(knob, i);
    }
    _imp->descriptionLabel->setAnimation(driven ? 4 : 0);
}

void
KnobGui::onValueOverrideChanged(int dimension)
{
    if (_imp->guiRemoved || _imp->customInteract) {
        return;
    }
    KnobIPtr knob = getKnob();
    if (!knob || (dimension < 0) || (dimension >= knob->getDimension())) {
        return;
    }
    if (_imp->hasWidgets()) {
        const bool hasExpr = !knob->getExpression(dimension).empty();
        reflectExpressionState(dimension, hasExpr);
        if (!hasExpr) {
            reflectAnimationLevel(dimension, knob->getAnimationLevel(dimension));
        }
        refreshDrivenLabel();
        onHelpChanged();
        updateGUI(dimension);
    }
    Q_EMIT refreshCurveEditor();
    Q_EMIT refreshDopeSheet();
}

NATRON_NAMESPACE_EXIT

NATRON_NAMESPACE_USING
#include "moc_KnobGui.cpp"
