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

#include "NodeViewerContext.h"

#include <map>
#include <optional>

#include <QAction>
#include <QCoreApplication>
#include <QFile>
#include <QFrame>
#include <QHBoxLayout>
#include <QMouseEvent>
#include <QPalette>
#include <QStyle>
#include <QToolBar>
#include <QUndoCommand>
#include <QVBoxLayout>
#include <ofxKeySyms.h>

#include "Engine/EffectInstance.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Geometry/GeoAttribPaint.h"
#include "Engine/Nodes/Geometry/GeoPaintSurface.h"
#include "Engine/Nodes/Geometry/GeoPrimitive.h"
#include "Engine/Nodes/Geometry/GeoScatter.h"
#include "Engine/Nodes/Geometry/GeoTransform.h"
#include "Engine/Nodes/Geometry/GeoUVProject.h"
#include "Engine/Nodes/Scene/GeoTexturePaint.h"
#include "Engine/Nodes/Scene/USDEditTransform.h"
#include "Engine/Nodes/Scene/USDTexturePaint.h"
#include "Engine/Plugin.h"

#include "Gui/ActionShortcuts.h"
#include "Gui/ClickableLabel.h"
#include "Gui/ColoredFrame.h"
#include "Gui/Gui.h"
#include "Gui/GuiApplicationManager.h"
#include "Gui/GuiDefines.h"
#include "Gui/GuiMacros.h"
#include "Gui/KnobGui.h"
#include "Gui/NodeGui.h"
#include "Gui/NodeSettingsPanel.h"
#include "Gui/QtEnumConvert.h"
#include "Gui/ThemedIcon.h"
#include "Gui/UndoHistory.h"
#include "Gui/ViewerGL.h"
#include "Gui/ViewerTab.h"
#include "Gui/ViewerTabPrivate.h"
#include "Gui/ViewerToolButton.h"

NATRON_NAMESPACE_ENTER

namespace {

std::map<std::string, NodeHandleTool>&
handleTools()
{
    static std::map<std::string, NodeHandleTool> tools = {
        { PLUGINID_NATRON_USDEDITTRANSFORM,
          { QCoreApplication::translate("NodeViewerContext", "Transform Handle"), QString::fromUtf8("natron/handle-transform.svg"),
            QCoreApplication::translate("NodeViewerContext", "draws the node's translate arrows, rotate rings and scale boxes together on its prim, whatever is selected.") } },
        { PLUGINID_NATRON_GEOTRANSFORM,
          { QCoreApplication::translate("NodeViewerContext", "Transform Handle"), QString::fromUtf8("natron/handle-transform.svg"),
            QCoreApplication::translate("NodeViewerContext", "draws the node's translate arrows, rotate rings and scale boxes together at its pivot, whatever is selected.") } },
        { PLUGINID_NATRON_GEOUVPROJECT,
          { QCoreApplication::translate("NodeViewerContext", "Transform Handle"), QString::fromUtf8("natron/handle-transform.svg"),
            QCoreApplication::translate("NodeViewerContext", "draws the planar projection's translate arrows, rotate rings and scale boxes, with its extent.") } },
        { PLUGINID_NATRON_GEOPRIMITIVE,
          { QCoreApplication::translate("NodeViewerContext", "Transform Handle"), QString::fromUtf8("natron/handle-transform.svg"),
            QCoreApplication::translate("NodeViewerContext", "draws boxes sizing the primitive along each axis.") } },
        { PLUGINID_NATRON_GEOSCATTER,
          { QCoreApplication::translate("NodeViewerContext", "Transform Handle"), QString::fromUtf8("natron/handle-transform.svg"),
            QCoreApplication::translate("NodeViewerContext", "draws the projection plane's translate arrows, rotate rings and scale boxes, with one tile of the plane.") } },
        { PLUGINID_NATRON_USDTEXTUREPAINT,
          { QCoreApplication::translate("NodeViewerContext", "Paint"), QString::fromUtf8("lucide/brush.svg"),
            QCoreApplication::translate("NodeViewerContext", "paints the textures of the prims through the view, with the brush, the clone source and the paint-through handles; no other tool paints.") } },
        { PLUGINID_NATRON_GEOTEXTUREPAINT,
          { QCoreApplication::translate("NodeViewerContext", "Paint"), QString::fromUtf8("lucide/brush.svg"),
            QCoreApplication::translate("NodeViewerContext", "paints the geometry's texture through the view, with the brush, the clone source and the paint-through handles; no other tool paints.") } },
        { PLUGINID_NATRON_GEOATTRIBPAINT,
          { QCoreApplication::translate("NodeViewerContext", "Paint"), QString::fromUtf8("lucide/brush.svg"),
            QCoreApplication::translate("NodeViewerContext", "paints the attribute on the geometry with the brush; no other tool paints.") } },
        { PLUGINID_NATRON_GEOPAINTSURFACE,
          { QCoreApplication::translate("NodeViewerContext", "Paint"), QString::fromUtf8("lucide/brush.svg"),
            QCoreApplication::translate("NodeViewerContext", "paints the surface in the projection plane with the brush; no other tool paints.") } },
    };

    return tools;
}

} // namespace

void
NodeViewerContext::registerHandleTool(const std::string& pluginID,
                                      const NodeHandleTool& tool)
{
    handleTools()[pluginID] = tool;
}

const NodeHandleTool*
NodeViewerContext::findHandleTool(const std::string& pluginID)
{
    const std::map<std::string, NodeHandleTool>& tools = handleTools();
    const std::map<std::string, NodeHandleTool>::const_iterator found = tools.find(pluginID);

    return (found != tools.end()) ? &found->second : nullptr;
}

typedef std::map<KnobIWPtr, KnobGuiPtr, std::owner_less<KnobIWPtr>> KnobIsMap;

struct NodeViewerContextPrivate
{
    Q_DECLARE_TR_FUNCTIONS(NodeViewerContext)

public:
    NodeViewerContext* publicInterface;
    NodeGuiWPtr node;
    ViewerGL* viewer;
    ViewerTab* viewerTab;
    KnobIsMap knobsMapping;
    QString currentRole, currentTool;
    QToolBar* toolbar;
    std::map<QString, ViewerToolButton*> toolButtons;
    ColoredFrame* mainContainer;
    QHBoxLayout* mainContainerLayout;
    QWidget* widgetsContainer;
    QVBoxLayout* widgetsContainerLayout;

    NodeViewerContextPrivate(NodeViewerContext* pi,
                             const NodeGuiPtr& node,
                             ViewerTab* viewer)
        : publicInterface(pi)
        , node(node)
        , viewer(viewer->getViewer())
        , viewerTab(viewer)
        , knobsMapping()
        , currentRole()
        , currentTool()
        , toolbar(0)
        , toolButtons()
        , mainContainer(0)
        , mainContainerLayout(0)
        , widgetsContainer(0)
        , widgetsContainerLayout(0)
    {
    }

    void createKnobs(const KnobsVec& knobsUi);

    NodeGuiPtr getNode() const
    {
        return node.lock();
    }

    /**
     * @brief Add a new tool to the toolbutton corresponding to the given roleID.
     * If a ViewerToolButton for this roleID does not exist yet, it is created and the
     * given roleShortcutID is associated to it.
     * The shortcut for this button will be added to the Shorcut Editor with by default
     * the given modifiers and symbols (as defined in <ofxKeySyms.h>).
     * The tool will have the given label, and when hovering the button with the mouse, the user
     * will receive the hintToolTip help.
     * Optionnally, a path to an icon can be specified for this button.
     **/
    QAction* addToolBarTool(const std::string& toolID,
                            const std::string& roleID,
                            const std::string& roleShortcutID,
                            const std::string& label,
                            const std::string& hintToolTip,
                            const std::string& iconPath,
                            ViewerToolButton** toolButton);

    QString toolActionToolTip(const std::string& toolID,
                              const std::string& roleShortcutID,
                              const std::string& hintToolTip) const;

    void onToolActionTriggeredInternal(QAction* action, bool notifyNode);

    void notifyToolChanged(const QString& newRoleID, const QString& newToolID, const QString& oldRole, const QString& oldTool);

    void toggleToolsSelection(ViewerToolButton* selected)
    {
        for (std::map<QString, ViewerToolButton*>::iterator it = toolButtons.begin(); it != toolButtons.end(); ++it) {
            if (it->second == selected) {
                it->second->setIsSelected(true);
            } else {
                it->second->setIsSelected(false);
                if ( it->second->isDown() ) {
                    it->second->setDown(false);
                }
            }
        }
    }
};

NodeViewerContext::NodeViewerContext(const NodeGuiPtr& node,
                                     ViewerTab* viewer)
    : QObject()
    , KnobGuiContainerI()
    , _imp( new NodeViewerContextPrivate(this, node, viewer) )
{
}

NodeViewerContext::~NodeViewerContext()
{
}

void
NodeViewerContext::createGui()
{
    QObject::connect( _imp->viewer, SIGNAL(selectionRectangleChanged(bool)), this, SLOT(updateSelectionFromViewerSelectionRectangle(bool)), Qt::UniqueConnection );
    QObject::connect( _imp->viewer, SIGNAL(selectionCleared()), this, SLOT(onViewerSelectionCleared()), Qt::UniqueConnection );
    NodeGuiPtr node = _imp->getNode();
    QObject::connect( node.get(), SIGNAL(settingsPanelClosed(bool)), this, SLOT(onNodeSettingsPanelClosed(bool)), Qt::UniqueConnection );
    QObject::connect( node.get(), SIGNAL(settingsPanelMinimized()), this, SLOT(onNodeSettingsPanelMinimized()), Qt::UniqueConnection );
    QObject::connect( node.get(), SIGNAL(settingsPanelMaximized()), this, SLOT(onNodeSettingsPanelMaximized()), Qt::UniqueConnection );
    KnobsVec knobsOrdered = node->getNode()->getEffectInstance()->getViewerUIKnobs();


    if ( !knobsOrdered.empty() ) {
        _imp->mainContainer = new ColoredFrame(_imp->viewer);
        _imp->mainContainerLayout = new QHBoxLayout(_imp->mainContainer);
        _imp->mainContainerLayout->setContentsMargins(0, 0, 0, 0);
        _imp->mainContainerLayout->setSpacing(0);
        _imp->widgetsContainer = new QWidget(_imp->mainContainer);
        _imp->widgetsContainerLayout = new QVBoxLayout(_imp->widgetsContainer);
        _imp->widgetsContainerLayout->setContentsMargins(0, 0, 0, 0);
        _imp->widgetsContainerLayout->setSpacing(0);
        _imp->mainContainerLayout->addWidget(_imp->widgetsContainer);
        _imp->mainContainerLayout->addStretch();
        onNodeColorChanged( node->getCurrentColor() );
        QObject::connect( node.get(), SIGNAL(colorChanged(QColor)), this, SLOT(onNodeColorChanged(QColor)) );
        setContainerWidget(_imp->mainContainer);
        _imp->createKnobs(knobsOrdered);
    }

    const KnobsVec& allKnobs = node->getNode()->getKnobs();
    KnobPage* toolbarPage = 0;
    for (KnobsVec::const_iterator it = allKnobs.begin(); it != allKnobs.end(); ++it) {
        KnobPage* isPage = dynamic_cast<KnobPage*>( it->get() );
        if ( isPage && isPage->getIsToolBar() ) {
            toolbarPage = isPage;
            break;
        }
    }
    if (toolbarPage) {
        std::vector<KnobIPtr> pageChildren = toolbarPage->getChildren();
        if ( !pageChildren.empty() ) {
            _imp->toolbar = new QToolBar(_imp->viewer);
            _imp->toolbar->setOrientation(Qt::Vertical);

            for (std::size_t i = 0; i < pageChildren.size(); ++i) {
                KnobGroup* isGroup = dynamic_cast<KnobGroup*>( pageChildren[i].get() );
                if (isGroup) {
                    QObject::connect( isGroup->getSignalSlotHandler().get(), SIGNAL(valueChanged(ViewSpec,int,int)), this, SLOT(onToolGroupValueChanged(ViewSpec,int,int)) );
                    std::vector<KnobIPtr> toolButtonChildren = isGroup->getChildren();
                    ViewerToolButton* createdToolButton = 0;
                    QString currentActionForGroup;
                    for (std::size_t j = 0; j < toolButtonChildren.size(); ++j) {
                        KnobButton* isButton = dynamic_cast<KnobButton*>( toolButtonChildren[j].get() );
                        if (isButton) {
                            QObject::connect( isButton->getSignalSlotHandler().get(), SIGNAL(valueChanged(ViewSpec,int,int)), this, SLOT(onToolActionValueChanged(ViewSpec,int,int)) );
                            QObject::connect(isButton->getSignalSlotHandler().get(), SIGNAL(enabledChanged()), this, SLOT(onToolActionStateChanged()));
                            QObject::connect(isButton->getSignalSlotHandler().get(), SIGNAL(helpChanged()), this, SLOT(onToolActionStateChanged()));
                            const std::string& roleShortcutID = isGroup->getName();
                            QAction* act = _imp->addToolBarTool(isButton->getName(), isGroup->getName(), roleShortcutID, isButton->getLabel(), isButton->getHintToolTip(), isButton->getIconLabel(), &createdToolButton);
                            if (act) {
                                act->setEnabled(isButton->isEnabled(0));
                            }
                            if ( act && createdToolButton && isButton->getValue() ) {
                                createdToolButton->setDefaultAction(act);
                                currentActionForGroup = QString::fromUtf8( isButton->getName().c_str() );
                            }
                        }
                    }
                    if ( isGroup->getValue() ) {
                        _imp->currentTool = currentActionForGroup;
                        _imp->currentRole = QString::fromUtf8( isGroup->getName().c_str() );
                        if (createdToolButton) {
                            createdToolButton->setDown(true);
                            createdToolButton->setIsSelected(true);
                        }
                    }
                }
            }
        }
    }
} // NodeViewerContext::createGui

static void
addSpacer(QBoxLayout* layout)
{
    layout->addSpacing( TO_DPIX(5) );
    QFrame* line = new QFrame( layout->parentWidget() );
    line->setFrameShape(QFrame::VLine);
    line->setFrameShadow(QFrame::Raised);
    QPalette palette;
    palette.setColor(QPalette::WindowText, Qt::black);
    line->setPalette(palette);
    layout->addWidget(line);
    layout->addSpacing( TO_DPIX(5) );
}

void
NodeViewerContext::onNodeColorChanged(const QColor& color)
{
    _imp->mainContainer->setFrameColor(color);
}

void
NodeViewerContext::onNodeSettingsPanelClosed(bool closed)
{
    if (!_imp->viewerTab) {
        return;
    }
    NodeGuiPtr node = _imp->node.lock();
    if (closed) {
        _imp->viewerTab->removeNodeViewerInterface(node, false /*permanently*/, true /*setAnother*/);
    } else {
        // Set the viewer interface for this plug-in to be the one of this node
        _imp->viewerTab->setPluginViewerInterface(node);
    }
}

void
NodeViewerContext::onNodeSettingsPanelMinimized()
{
    return onNodeSettingsPanelClosed(true);
}

void
NodeViewerContext::onNodeSettingsPanelMaximized()
{
    return onNodeSettingsPanelClosed(false);
}

int
NodeViewerContext::getItemsSpacingOnSameLine() const
{
    return 0;
}

void
NodeViewerContextPrivate::createKnobs(const KnobsVec& knobsOrdered)
{
    NodeGuiPtr thisNode = getNode();

    assert( !knobsOrdered.empty() );


    knobsMapping.clear();


    QWidget* lastRowContainer = new QWidget(widgetsContainer);
    QHBoxLayout* lastRowLayout = new QHBoxLayout(lastRowContainer);
    lastRowLayout->setContentsMargins(TO_DPIX(3), TO_DPIY(2), 0, 0);
    lastRowLayout->setSpacing(0);
    widgetsContainerLayout->addWidget(lastRowContainer);

    KnobsVec knobsOnSameLine;
    KnobsVec::const_iterator next = knobsOrdered.begin();

    ++next;
    for (KnobsVec::const_iterator it = knobsOrdered.begin(); it != knobsOrdered.end(); ++it) {
        KnobGuiPtr ret( appPTR->createGuiForKnob(*it, publicInterface) );
        if (!ret) {
            assert(false);
            continue;
        }
        ret->initialize();

        knobsMapping.insert( std::make_pair(*it, ret) );

        bool makeNewLine = (*it)->getInViewerContextNewLineActivated();
        KnobClickableLabel* label = 0;
        std::string inViewerLabel = (*it)->getInViewerContextLabel();
        if ( !inViewerLabel.empty() ) {
            label = new KnobClickableLabel(QString::fromUtf8( inViewerLabel.c_str() ) + QLatin1String(":"), ret, widgetsContainer);
            QObject::connect( label, SIGNAL(clicked(bool)), ret.get(), SIGNAL(labelClicked(bool)) );
        }
        // Never "on a new line" to createGUI(): that would keep the label out of the row's layout, and
        // in the viewer a row's last knob carries the new line flag, so its label would float over
        // the first row.
        ret->createGUI(lastRowContainer, 0, label, 0 /*warningIndicator*/, lastRowLayout, false, 0, knobsOnSameLine);

        if (makeNewLine) {
            knobsOnSameLine.clear();
            lastRowLayout->addStretch();
            lastRowContainer = new QWidget(widgetsContainer);
            lastRowLayout = new QHBoxLayout(lastRowContainer);
            lastRowLayout->setContentsMargins(TO_DPIX(3), TO_DPIY(2), 0, 0);
            lastRowLayout->setSpacing(0);
            widgetsContainerLayout->addWidget(lastRowContainer);
        } else {
            knobsOnSameLine.push_back(*it);
            if ( next != knobsOrdered.end() ) {
                if ( (*it)->getInViewerContextAddSeparator() ) {
                    addSpacer(lastRowLayout);
                } else {
                    int spacing = (*it)->getInViewerContextItemSpacing();
                    lastRowLayout->addSpacing( TO_DPIX(spacing) );
                }
            }
        } // makeNewLine

        ret->setEnabledSlot();
        ret->setSecret();

        if ( next != knobsOrdered.end() ) {
            ++next;
        }
    }
    lastRowLayout->addStretch();
} // NodeViewerContextPrivate::createKnobs

QAction*
NodeViewerContextPrivate::addToolBarTool(const std::string& toolID,
                                         const std::string& roleID,
                                         const std::string& roleShortcutID,
                                         const std::string& label,
                                         const std::string& hintToolTip,
                                         const std::string& iconPath,
                                         ViewerToolButton** createdToolButton)
{
    QString qRoleId = QString::fromUtf8( roleID.c_str() );
    std::map<QString, ViewerToolButton*>::iterator foundToolButton = toolButtons.find(qRoleId);
    ViewerToolButton* toolButton = 0;

    if ( foundToolButton != toolButtons.end() ) {
        toolButton = foundToolButton->second;
    } else {
        toolButton = new ViewerToolButton(toolbar);
        toolbar->addWidget(toolButton);
        toolButtons.insert( std::make_pair(qRoleId, toolButton) );
        QSize rotoToolSize( TO_DPIX(NATRON_LARGE_BUTTON_SIZE), TO_DPIY(NATRON_LARGE_BUTTON_SIZE) );
        toolButton->setFixedSize(rotoToolSize);
        toolButton->setIconSize(rotoToolSize);
        toolButton->setPopupMode(QToolButton::InstantPopup);
        QObject::connect( toolButton, SIGNAL(triggered(QAction*)), publicInterface, SLOT(onToolActionTriggered(QAction*)) );
    }

    *createdToolButton = toolButton;

    QIcon icon;
    if ( !iconPath.empty() ) {
        QString iconPathStr = QString::fromUtf8( iconPath.c_str() );
        if (ThemedIcon::isSvgPath(iconPathStr)) {
            icon = ThemedIcon::icon(iconPathStr, TO_DPIX(NATRON_TOOL_BUTTON_ICON_SIZE));
        } else if (QFile::exists(iconPathStr)) {
            QPixmap pix;
            pix.load(iconPathStr);
            if ( !pix.isNull() ) {
                icon.addPixmap(pix);
            }
        }
    }

    //QString labelTouse = icon.isNull() ? QString::fromUtf8(label.c_str()) : QString();
    QAction* action = new QAction(icon, QString::fromUtf8( label.c_str() ), toolButton);
    QStringList data;
    data.push_back(qRoleId);
    data.push_back( QString::fromUtf8( toolID.c_str() ) );
    action->setData(data);
    if ( !hintToolTip.empty() ) {
        action->setToolTip(toolActionToolTip(toolID, roleShortcutID, hintToolTip));
    }
    QObject::connect( action, SIGNAL(triggered()), publicInterface, SLOT(onToolActionTriggered()) );
    toolButton->addAction(action);

    return action;
} // NodeViewerContextPrivate::addToolBarTool

QString
NodeViewerContextPrivate::toolActionToolTip(const std::string& toolID,
                                            const std::string& roleShortcutID,
                                            const std::string& hintToolTip) const
{
    QString toolTip;

    toolTip.append(QString::fromUtf8("<p>"));
    toolTip += QString::fromUtf8(hintToolTip.c_str());
    toolTip.append(QString::fromUtf8("</p>"));
    if (!roleShortcutID.empty()) {
        QString shortcutGroup = getNode()->getNode()->getPlugin()->getPluginShortcutGroup();
        std::list<QKeySequence> keybinds = getKeybind(shortcutGroup, QString::fromUtf8(toolID.c_str()));
        if (keybinds.size() >= 1) {
            toolTip += QString::fromUtf8("<p><b>");
            toolTip += tr("Keyboard shortcut: %1").arg(keybinds.front().toString(QKeySequence::NativeText));
            toolTip += QString::fromUtf8("</b></p>");
        }
    }

    return toolTip;
}

QToolBar*
NodeViewerContext::getToolBar() const
{
    return _imp->toolbar;
}

const QString&
NodeViewerContext::getCurrentRole() const
{
    return _imp->currentRole;
}

const QString&
NodeViewerContext::getCurrentTool() const
{
    return _imp->currentTool;
}

Gui*
NodeViewerContext::getGui() const
{
    return _imp->viewerTab ? _imp->viewerTab->getGui() : 0;
}

const QUndoCommand*
NodeViewerContext::getLastUndoCommand() const
{
    Gui* gui = getGui();

    return gui ? gui->getUndoHistory()->getLastCommand() : 0;
}

void
NodeViewerContext::pushUndoCommand(QUndoCommand* cmd)
{
    Gui* gui = getGui();
    NodeGuiPtr node = _imp->getNode();

    if (!gui || !node) {
        delete cmd;

        return;
    }
    gui->getUndoHistory()->push(cmd, UndoScope(UndoScope::holderForNode(node->getNode())));
}

KnobGuiPtr
NodeViewerContext::getKnobGui(const KnobIPtr& knob) const
{
    KnobIsMap::const_iterator found =  _imp->knobsMapping.find(knob);

    if ( found == _imp->knobsMapping.end() ) {
        return KnobGuiPtr();
    }

    return found->second;
}

void
NodeViewerContext::onToolButtonShortcutPressed(const QString& roleID)
{
    std::map<QString, ViewerToolButton*>::iterator found = _imp->toolButtons.find(roleID);

    if ( found == _imp->toolButtons.end() ) {
        return;
    }
    found->second->handleSelection();
}

void
NodeViewerContext::onToolActionTriggered()
{
    QAction* act = qobject_cast<QAction*>( sender() );

    if (act) {
        onToolActionTriggered(act);
    }
}

void
NodeViewerContext::onToolActionTriggered(QAction* act)
{
    _imp->onToolActionTriggeredInternal(act, true);
}

void
NodeViewerContext::setCurrentTool(const QString& toolID,
                                  bool notifyNode)
{
    QList<QAction*> actions;
    for (std::map<QString, ViewerToolButton*>::iterator it = _imp->toolButtons.begin(); it != _imp->toolButtons.end(); ++it) {
        QList<QAction*> roleActions = it->second->actions();
        actions.append(roleActions);
    }
    for (int i = 0; i < actions.size(); ++i) {
        QStringList actionData = actions[i]->data().toStringList();
        if (actionData.size() != 2) {
            continue;
        }
        if (actionData[1] == toolID) {
            _imp->onToolActionTriggeredInternal(actions[i], notifyNode);

            return;
        }
    }
}

void
NodeViewerContext::onToolGroupValueChanged(ViewSpec /*view*/,
                                           int /*dimension*/,
                                           int reason)
{
    KnobSignalSlotHandler* caller = dynamic_cast<KnobSignalSlotHandler*>( sender() );

    if (!caller) {
        return;
    }
    KnobIPtr knob = caller->getKnob();
    if (!knob) {
        return;
    }

    if ( (reason == eValueChangedReasonNatronGuiEdited) ||
         ( reason == eValueChangedReasonUserEdited) ) {
        return;
    }

    QString newRoleID = QString::fromUtf8( knob->getName().c_str() );
    std::map<QString, ViewerToolButton*>::iterator foundOldTool = _imp->toolButtons.find(newRoleID);
    assert( foundOldTool != _imp->toolButtons.end() );
    if ( foundOldTool == _imp->toolButtons.end() ) {
        return;
    }

    ViewerToolButton* newToolButton = foundOldTool->second;
    assert(newToolButton);
    _imp->toggleToolsSelection(newToolButton);
    newToolButton->setDown(true);

    _imp->currentRole = newRoleID;
}

void
NodeViewerContext::onToolActionValueChanged(ViewSpec /*view*/,
                                            int /*dimension*/,
                                            int reason)
{
    KnobSignalSlotHandler* caller = dynamic_cast<KnobSignalSlotHandler*>( sender() );

    if (!caller) {
        return;
    }
    KnobIPtr knob = caller->getKnob();
    if (!knob) {
        return;
    }

    if ( (reason == eValueChangedReasonNatronGuiEdited) ||
         ( reason == eValueChangedReasonUserEdited) ) {
        return;
    }

    QString newToolID = QString::fromUtf8( knob->getName().c_str() );
    std::map<QString, ViewerToolButton*>::iterator foundOldTool = _imp->toolButtons.find(_imp->currentRole);
    assert( foundOldTool != _imp->toolButtons.end() );
    if ( foundOldTool == _imp->toolButtons.end() ) {
        return;
    }

    ViewerToolButton* newToolButton = foundOldTool->second;
    assert(newToolButton);
    QList<QAction*> actions = newToolButton->actions();
    for (QList<QAction*>::iterator it = actions.begin(); it != actions.end(); ++it) {
        QStringList actionData = (*it)->data().toStringList();

        if (actionData.size() != 2) {
            continue;
        }
        const QString& actionRoleID = actionData[0];
        const QString& actionTool = actionData[1];
        assert(actionRoleID == _imp->currentRole);
        if ( (actionRoleID == _imp->currentRole) && (actionTool == newToolID) ) {
            newToolButton->setDefaultAction(*it);
            _imp->currentTool = newToolID;

            return;
        }
    }
}

void
NodeViewerContext::onToolActionStateChanged()
{
    KnobSignalSlotHandler* caller = dynamic_cast<KnobSignalSlotHandler*>(sender());

    if (!caller) {
        return;
    }
    KnobIPtr knob = caller->getKnob();
    KnobIPtr group = knob ? knob->getParentKnob() : KnobIPtr();
    if (!group) {
        return;
    }
    std::map<QString, ViewerToolButton*>::iterator found = _imp->toolButtons.find(QString::fromUtf8(group->getName().c_str()));
    if (found == _imp->toolButtons.end()) {
        return;
    }
    const QString toolID = QString::fromUtf8(knob->getName().c_str());
    QList<QAction*> actions = found->second->actions();
    for (QList<QAction*>::iterator it = actions.begin(); it != actions.end(); ++it) {
        QStringList actionData = (*it)->data().toStringList();
        if ((actionData.size() != 2) || (actionData[1] != toolID)) {
            continue;
        }
        (*it)->setEnabled(knob->isEnabled(0));
        const std::string hint = knob->getHintToolTip();
        (*it)->setToolTip(hint.empty() ? QString() : _imp->toolActionToolTip(knob->getName(), group->getName(), hint));
    }
}

void
NodeViewerContextPrivate::onToolActionTriggeredInternal(QAction* action,
                                                        bool notifyNode)
{
    if (!action) {
        return;
    }
    QStringList actionData = action->data().toStringList();

    if (actionData.size() != 2) {
        return;
    }


    const QString& newRoleID = actionData[0];
    const QString& newToolID = actionData[1];

    if (currentTool == newToolID && currentRole == newRoleID) {
        return;
    }

    std::map<QString, ViewerToolButton*>::iterator foundNextTool = toolButtons.find(newRoleID);
    assert( foundNextTool != toolButtons.end() );
    if ( foundNextTool == toolButtons.end() ) {
        return;
    }

    ViewerToolButton* newToolButton = foundNextTool->second;
    assert(newToolButton);
    toggleToolsSelection(newToolButton);
    newToolButton->setDown(true);
    newToolButton->setDefaultAction(action);

    QString oldRole = currentRole;
    QString oldTool = currentTool;

    currentRole = newRoleID;
    currentTool = newToolID;

    if (notifyNode) {
        publicInterface->runKnobEdit([this, &newRoleID, &newToolID, &oldRole, &oldTool]() {
            notifyToolChanged(newRoleID, newToolID, oldRole, oldTool);
        });
    }
} // NodeViewerContextPrivate::onToolActionTriggeredInternal

void
NodeViewerContextPrivate::notifyToolChanged(const QString& newRoleID,
                                            const QString& newToolID,
                                            const QString& oldRole,
                                            const QString& oldTool)
{
    // Refresh other viewers toolbars
    NodeGuiPtr n = node.lock();
    const std::list<ViewerTab*> viewers = publicInterface->getGui()->getViewersList();
    for (std::list<ViewerTab*>::const_iterator it = viewers.begin(); it != viewers.end(); ++it) {
        if (*it != viewerTab) {
            (*it)->updateSelectedToolForNode(newToolID, n);
        }
    }

    KnobIPtr oldGroupKnob = n->getNode()->getKnobByName(oldRole.toStdString());
    KnobIPtr newGroupKnob = n->getNode()->getKnobByName(newRoleID.toStdString());
    KnobIPtr oldToolKnob = n->getNode()->getKnobByName(oldTool.toStdString());
    KnobIPtr newToolKnob = n->getNode()->getKnobByName(newToolID.toStdString());
    assert(newToolKnob && newGroupKnob);
    if (newToolKnob && newGroupKnob) {

        KnobButton* oldIsButton = oldToolKnob ? dynamic_cast<KnobButton*>(oldToolKnob.get()) : 0;
        KnobButton* newIsButton = dynamic_cast<KnobButton*>(newToolKnob.get());
        assert(newIsButton);

        KnobGroup* oldIsGroup = oldGroupKnob ? dynamic_cast<KnobGroup*>(oldGroupKnob.get()) : 0;
        KnobGroup* newIsGroup = dynamic_cast<KnobGroup*>(newGroupKnob.get());
        assert(newIsGroup);
        if (newIsButton && newIsGroup) {
            EffectInstancePtr effect = n->getNode()->getEffectInstance();
            const double time = effect->getCurrentTime();

            if (oldIsGroup) {
                if (oldIsGroup->getValue() != false) {
                    oldIsGroup->onValueChanged(false, ViewSpec::all(), 0, eValueChangedReasonUserEdited, 0);
                } else {
                    // We must issue at least a knobChanged call
                    effect->onKnobValueChanged_public(oldIsGroup, eValueChangedReasonUserEdited, time, ViewSpec(0), true);
                }
            }

            if (newIsGroup->getValue() != true) {
                newIsGroup->onValueChanged(true, ViewSpec::all(), 0, eValueChangedReasonUserEdited, 0);
            } else {
                // We must issue at least a knobChanged call
                effect->onKnobValueChanged_public(newIsGroup, eValueChangedReasonUserEdited, time, ViewSpec(0), true);
            }

            // Only change the value of the button if we are in the same group
            if (oldIsButton && oldIsGroup == newIsGroup) {
                if (oldIsButton->getValue() != false) {
                    oldIsButton->onValueChanged(false, ViewSpec::all(), 0, eValueChangedReasonUserEdited, 0);
                } else {
                    // We must issue at least a knobChanged call
                    effect->onKnobValueChanged_public(oldIsButton, eValueChangedReasonUserEdited, time, ViewSpec(0), true);
                }
            }
            if (newIsButton->getValue() != true) {
                newIsButton->onValueChanged(true, ViewSpec::all(), 0, eValueChangedReasonUserEdited, 0);
            } else {
                // We must issue at least a knobChanged call
                effect->onKnobValueChanged_public(newIsButton, eValueChangedReasonUserEdited, time, ViewSpec(0), true);
            }
        }
    }
} // NodeViewerContextPrivate::notifyToolChanged

void
NodeViewerContext::runKnobEdit(const std::function<void()>& edit)
{
    NodeGuiPtr n = _imp->getNode();
    NodePtr node = n ? n->getNode() : NodePtr();
    EffectInstancePtr effect = node ? node->getEffectInstance() : EffectInstancePtr();
    double time = 0.;
    const bool held = effect && _imp->viewerTab && _imp->viewerTab->heldOverlayTimeOf(node, &time);
    HeldOverlayTimeScope heldTime(effect.get(), held, time, held ? _imp->viewerTab->getCurrentView() : ViewIdx(0));

    edit();
}

void
NodeViewerContext::updateSelectionFromViewerSelectionRectangle(bool onRelease)
{
    NodeGuiPtr n = _imp->getNode();

    if (!n) {
        return;
    }
    NodePtr node = n->getNode();
    if (!node || !node->isActivated() || !_imp->viewerTab) {
        return;
    }
    RectD rect;
    _imp->viewer->getSelectionRectangle(rect.x1, rect.x2, rect.y1, rect.y2);
    const std::optional<ViewportSelection> selection = _imp->viewerTab->overlayViewportSelection(node, rect);
    if (!selection) {
        return;
    }
    node->getEffectInstance()->onInteractViewportSelectionUpdated(*selection, onRelease);
}

void
NodeViewerContext::onViewerSelectionCleared()
{
    NodeGuiPtr n = _imp->getNode();

    if (!n) {
        return;
    }
    NodePtr node = n->getNode();
    if (!node || !node->isActivated() || !_imp->viewerTab || !_imp->viewerTab->overlayTakesPenEvents(node)) {
        return;
    }
    node->getEffectInstance()->onInteractViewportSelectionCleared();
}

void
NodeViewerContext::notifyGuiClosing()
{
    _imp->viewer = 0;
    _imp->viewerTab = 0;
}

NATRON_NAMESPACE_EXIT
NATRON_NAMESPACE_USING
#include "moc_NodeViewerContext.cpp"
