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

#include "Gui.h"

#include <algorithm> // min, max
#include <cassert>
#include <list>
#include <map>
#include <set>
#include <sstream> // stringstream
#include <stdexcept>
#include <utility>

#include <QTextStream>
#include <QSettings>
#include <QFile>
#include <QFileInfo>

#include <QAction>
#include <QApplication>
#include <QInputDialog>
#include <QMessageBox>
#include <QStatusBar>
#include <QTimer>

#include "Engine/CLArgs.h"
#include "Engine/CreateNodeArgs.h"
#include "Engine/Lut.h" // Color, floatToInt
#include "Engine/Node.h"
#include "Engine/NodeGroup.h" // NodeGroup, NodeCollection, NodesList
#include "Engine/Nodes/Network/NetworkBuilder.h"
#include "Engine/Photo/PhotoTakes.h"
#include "Engine/Project.h"
#include "Engine/Settings.h"
#include "Engine/ViewerInstance.h"

#include "Gui/ActionShortcuts.h"
#include "Gui/ChannelColor.h"
#include "Gui/CurveEditor.h"
#include "Gui/FloatingWidget.h"
#include "Gui/GuiAppInstance.h"
#include "Gui/GuiApplicationManager.h" // appPTR
#include "Gui/GuiPrivate.h"
#include "Gui/Histogram.h"
#include "Gui/LiveSessionDialogs.h"
#include "Gui/Menu.h"
#include "Gui/NodeGraph.h"
#include "Gui/NodeGui.h"
#include "Gui/ProjectGui.h"
#include "Gui/SceneGraphPanel.h"
#include "Gui/ScriptEditor.h"
#include "Gui/SequenceFileDialog.h"
#include "Gui/Splitter.h"
#include "Gui/TabWidget.h"
#include "Gui/ThemedIcon.h"
#include "Gui/UndoHistory.h"
#include "Gui/ViewerGL.h"
#include "Gui/ViewerTab.h"

#include "Global/QtCompat.h" // removeFileExtension
#ifdef DEBUG
#include "Global/FloatingPointExceptions.h"
#endif

#include <SequenceParsing.h> // for removePath

NATRON_NAMESPACE_ENTER

void
Gui::reloadStylesheet()
{
    Gui::loadStyleSheet();

    if (_imp->_scriptEditor) {
        _imp->_scriptEditor->reloadHighlighter();
    }
}

static
QString
qcolor_to_qstring(const QColor& col)
{
    return QString::fromUtf8("rgb(%1,%2,%3)").arg( col.red() ).arg( col.green() ).arg( col.blue() );
}

static inline
QColor
to_qcolor(double r,
          double g,
          double b)
{
    return QColor( Color::floatToInt<256>(r), Color::floatToInt<256>(g), Color::floatToInt<256>(b) );
}

void
Gui::loadStyleSheet()
{
    SettingsPtr settings = appPTR->getCurrentSettings();
    QColor selCol, sunkCol, baseCol, raisedCol, txtCol, intCol, kfCol, disCol, eCol, altCol, lightSelCol, disabledTxtCol, linkCol, drivenCol;

    //settings->
    selCol = ThemedIcon::themeSelectionColor();
    {
        double r, g, b;
        r = 1;
        g = 0.75;
        b = 0.47;
        lightSelCol = to_qcolor(r, g, b);
    }
    {
        double r, g, b;
        settings->getBaseColor(&r, &g, &b);
        baseCol = to_qcolor(r, g, b);
    }
    {
        double r, g, b;
        settings->getRaisedColor(&r, &g, &b);
        raisedCol = to_qcolor(r, g, b);
    }
    {
        double r, g, b;
        settings->getSunkenColor(&r, &g, &b);
        sunkCol = to_qcolor(r, g, b);
    }
    txtCol = ThemedIcon::themeTextColor();
    disabledTxtCol = ThemedIcon::themeDisabledColor();
    {
        double r, g, b;
        settings->getInterpolatedColor(&r, &g, &b);
        intCol = to_qcolor(r, g, b);
    }
    {
        double r, g, b;
        settings->getKeyframeColor(&r, &g, &b);
        kfCol = to_qcolor(r, g, b);
    }
    {
        double r, g, b;
        r = g = b = 0.;
        disCol = to_qcolor(r, g, b);
    }
    {
        double r, g, b;
        settings->getExprColor(&r, &g, &b);
        eCol = to_qcolor(r, g, b);
    }
    {
        double r, g, b;
        settings->getDrivenColor(&r, &g, &b);
        drivenCol = to_qcolor(r, g, b);
    }
    {
        double r, g, b;
        settings->getAltTextColor(&r, &g, &b);
        altCol = to_qcolor(r, g, b);
    }
    {
        float r, g, b;
        settings->getLinkLineColor(&r, &g, &b);
        linkCol = to_qcolor(r, g, b);
    }

    // First, set the global palette colors
    // Note: the following colors may be wrong, please test and fix these on Linux with an empty mainstyle.css
    QPalette p = qApp->palette();

    p.setBrush( QPalette::Window, sunkCol );
    p.setBrush( QPalette::WindowText, txtCol );
    p.setBrush( QPalette::Base, baseCol );
    //p.setBrush( QPalette::ToolTipBase, baseCol );
    //p.setBrush( QPalette::ToolTipText, txtCol );
    p.setBrush( QPalette::Text, txtCol );
    p.setBrush( QPalette::Button, baseCol );
    p.setBrush( QPalette::ButtonText, txtCol );
    p.setBrush( QPalette::Light, raisedCol );
    p.setBrush( QPalette::Dark, sunkCol );
    p.setBrush( QPalette::Mid, baseCol );
    //p.setBrush( QPalette::Shadow, sunkCol );
    p.setBrush( QPalette::BrightText, txtCol );
    p.setBrush( QPalette::Link, selCol ); // can only be set via palette
    p.setBrush( QPalette::LinkVisited, selCol ); // can only be set via palette
    if (qApp->palette() != p) {
#ifdef DEBUG
        boost_adaptbx::floating_point::exception_trapping trap(0);
#endif
        qApp->setPalette( p );
    }

    QFile qss;
    std::string userQss = settings->getUserStyleSheetFilePath();
    if ( !userQss.empty() ) {
        qss.setFileName( QString::fromUtf8( userQss.c_str() ) );
    } else {
        qss.setFileName( QString::fromUtf8(":/Resources/Stylesheets/mainstyle.qss") );
    }

    if ( qss.open(QIODevice::ReadOnly
                  | QIODevice::Text) ) {
        QTextStream in(&qss);
        QString content = QString::fromUtf8("QWidget { font-family: \"%1\"; font-size: %2pt; }\n"
                                            "QListView { font-family: \"%1\"; font-size: %2pt; }\n" // .. or the items in the QListView get the wrong font
                                            "QComboBox::drop-down { font-family: \"%1\"; font-size: %2pt; }\n" // ... or the drop-down doesn't get the right font
                                            "QInputDialog { font-family: \"%1\"; font-size: %2pt; }\n" // ... or the label doesn't get the right font
                                            ).arg(appFont).arg(appFontSize);
        content += in.readAll();
        content = content.arg(qcolor_to_qstring(selCol)) // %1: selection-color
                      .arg(qcolor_to_qstring(baseCol)) // %2: medium background
                      .arg(qcolor_to_qstring(raisedCol)) // %3: soft background
                      .arg(qcolor_to_qstring(sunkCol)) // %4: strong background
                      .arg(qcolor_to_qstring(txtCol)) // %5: text colour
                      .arg(qcolor_to_qstring(intCol)) // %6: interpolated value color
                      .arg(qcolor_to_qstring(kfCol)) // %7: keyframe value color
                      .arg(qcolor_to_qstring(disCol)) // %8: disabled editable text
                      .arg(qcolor_to_qstring(eCol)) // %9: expression background color
                      .arg(qcolor_to_qstring(altCol)) // %10 = altered text color
                      .arg(qcolor_to_qstring(lightSelCol)) // %11 = mouse over selection color
                      .arg(qcolor_to_qstring(disabledTxtCol)) // %12 = disabled text colour
                      .arg(qcolor_to_qstring(linkCol)) // %13 = link colour, for linked parameter names
                      .arg(qcolor_to_qstring(drivenCol)); // %14 = driven parameter colour
        content += getChannelButtonStyleRules();
        // Every GUI instance reloads on a theme change, and applying a stylesheet repolishes
        // every widget even when nothing in it changed.
        if (qApp->styleSheet() != content) {
#ifdef DEBUG
            boost_adaptbx::floating_point::exception_trapping trap(0);
#endif
            qApp->setStyleSheet(content);
        }
    } else {
        Notifications::error(tr("Stylesheet").toStdString(), tr("Failure to load stylesheet file ").toStdString() + qss.fileName().toStdString());
    }
} // Gui::loadStyleSheet

void
Gui::maximize(TabWidget* what)
{
    assert(what);
    if ( what->isFloatingWindowChild() ) {
        return;
    }

    QMutexLocker l(&_imp->_panesMutex);
    for (std::list<TabWidget*>::iterator it = _imp->_panes.begin(); it != _imp->_panes.end(); ++it) {
        //if the widget is not what we want to maximize and it is not floating , hide it
        if ( (*it != what) && !(*it)->isFloatingWindowChild() ) {
            // also if we want to maximize the workshop pane, don't hide the properties pane

            bool hasProperties = false;
            for (int i = 0; i < (*it)->count(); ++i) {
                QString tabName = (*it)->tabAt(i)->getWidget()->objectName();
                if ( tabName == QString::fromUtf8(kPropertiesBinName) ) {
                    hasProperties = true;
                    break;
                }
            }

            bool hasNodeGraphOrCurveEditor = false;
            for (int i = 0; i < what->count(); ++i) {
                QWidget* tab = what->tabAt(i)->getWidget();
                assert(tab);
                NodeGraph* isGraph = dynamic_cast<NodeGraph*>(tab);
                CurveEditor* isEditor = dynamic_cast<CurveEditor*>(tab);
                if (isGraph || isEditor) {
                    hasNodeGraphOrCurveEditor = true;
                    break;
                }
            }

            if (hasProperties && hasNodeGraphOrCurveEditor) {
                continue;
            }
            (*it)->hide();
        }
    }
}

void
Gui::minimize()
{
    QMutexLocker l(&_imp->_panesMutex);

    for (std::list<TabWidget*>::iterator it = _imp->_panes.begin(); it != _imp->_panes.end(); ++it) {
        (*it)->show();
    }
}

ViewerTab*
Gui::addNewViewerTab(ViewerInstance* viewer,
                     TabWidget* where,
                     bool makeCurrent)
{
    if (!viewer) {
        return 0;
    }

    NodesGuiList activeNodeViewerUi, nodeViewerUi;

    //Don't create tracker & roto interface for file dialog preview viewer
    NodeCollectionPtr group = viewer->getNode()->getGroup();
    if (group) {
        if ( !_imp->_viewerTabs.empty() ) {
            ( *_imp->_viewerTabs.begin() )->getNodesViewerInterface(&nodeViewerUi, &activeNodeViewerUi);
        } else {
            NodeGraph* graph = dynamic_cast<NodeGraph*>( group->getNodeGraph() );
            if (!graph) {
                graph = _imp->_nodeGraphArea;
            }

            if (graph) {
                const NodesGuiList & allNodes = graph->getAllActiveNodes();
                std::set<std::string> activeNodesPluginID;

                for (NodesGuiList::const_iterator it = allNodes.begin(); it != allNodes.end(); ++it) {
                    nodeViewerUi.push_back( *it );
                    std::string pluginID = (*it)->getNode()->getPluginID();
                    std::set<std::string>::iterator found = activeNodesPluginID.find(pluginID);
                    if ( found == activeNodesPluginID.end() ) {
                        activeNodesPluginID.insert(pluginID);
                        activeNodeViewerUi.push_back(*it);
                    }
                }
            }
        }
    }

    QWidget* parent = where;
    if (!parent) {
        parent = this;
    }
    ViewerTab* tab = new ViewerTab(nodeViewerUi, activeNodeViewerUi, this, viewer, parent);
    QObject::connect( tab->getViewer(), SIGNAL(imageChanged(int,bool)), this, SLOT(onViewerImageChanged(int,bool)) );
    {
        QMutexLocker l(&_imp->_viewerTabsMutex);
        _imp->_viewerTabs.push_back(tab);
    }
    if (where) {
        where->appendTab(tab, tab, makeCurrent);
    } else {
        // Out of every pane, as TabWidget::removeTab() leaves a tab: hidden, so it renders nothing.
        tab->hide();
    }
    Q_EMIT viewersChanged();

    return tab;
} // Gui::addNewViewerTab

void
Gui::onViewerImageChanged(int texIndex,
                          bool hasImageBackend)
{
    ///notify all histograms a viewer image changed
    ViewerGL* viewer = qobject_cast<ViewerGL*>( sender() );

    if (viewer) {
        QMutexLocker l(&_imp->_histogramsMutex);
        for (std::list<Histogram*>::iterator it = _imp->_histograms.begin(); it != _imp->_histograms.end(); ++it) {
            (*it)->onViewerImageChanged(viewer, texIndex, hasImageBackend);
        }
    }
}

void
Gui::addViewerTab(ViewerTab* tab,
                  TabWidget* where)
{
    assert(tab);
    assert(where);
    {
        QMutexLocker l(&_imp->_viewerTabsMutex);
        std::list<ViewerTab*>::iterator it = std::find(_imp->_viewerTabs.begin(), _imp->_viewerTabs.end(), tab);
        if ( it == _imp->_viewerTabs.end() ) {
            _imp->_viewerTabs.push_back(tab);
        }
    }
    where->appendTab(tab, tab);
    Q_EMIT viewersChanged();
}

void
Gui::registerTab(PanelWidget* tab,
                 ScriptObject* obj)
{
    std::string name = obj->getScriptName();
    RegisteredTabs::iterator registeredTab = _imp->_registeredTabs.find(name);

    if ( registeredTab == _imp->_registeredTabs.end() ) {
        _imp->_registeredTabs.insert( std::make_pair( name, std::make_pair(tab, obj) ) );
    }
}

void
Gui::unregisterTab(PanelWidget* tab)
{
    if (getCurrentPanelFocus() == tab) {
        tab->removeClickFocus();
    }
    for (RegisteredTabs::iterator it = _imp->_registeredTabs.begin(); it != _imp->_registeredTabs.end(); ++it) {
        if (it->second.first == tab) {
            _imp->_registeredTabs.erase(it);
            break;
        }
    }
}

void
Gui::registerFloatingWindow(FloatingWidget* window)
{
    QMutexLocker k(&_imp->_floatingWindowMutex);
    std::list<FloatingWidget*>::iterator found = std::find(_imp->_floatingWindows.begin(), _imp->_floatingWindows.end(), window);

    if ( found == _imp->_floatingWindows.end() ) {
        _imp->_floatingWindows.push_back(window);
    }
    k.unlock();
    if (window && _imp->actionEditMode) {
        window->addAction(_imp->actionEditMode);
    }
    if (window && _imp->actionToggleInteractive) {
        window->addAction(_imp->actionToggleInteractive);
    }
    if (window && _imp->actionUndo && _imp->actionRedo) {
        window->addAction(_imp->actionUndo);
        window->addAction(_imp->actionRedo);
    }
}

void
Gui::unregisterFloatingWindow(FloatingWidget* window)
{
    QMutexLocker k(&_imp->_floatingWindowMutex);
    std::list<FloatingWidget*>::iterator found = std::find(_imp->_floatingWindows.begin(), _imp->_floatingWindows.end(), window);

    if ( found != _imp->_floatingWindows.end() ) {
        _imp->_floatingWindows.erase(found);
    }
    k.unlock();
    if (window && _imp->actionEditMode) {
        window->removeAction(_imp->actionEditMode);
    }
    if (window && _imp->actionToggleInteractive) {
        window->removeAction(_imp->actionToggleInteractive);
    }
    if (window && _imp->actionUndo && _imp->actionRedo) {
        window->removeAction(_imp->actionUndo);
        window->removeAction(_imp->actionRedo);
    }
}

std::list<FloatingWidget*>
Gui::getFloatingWindows() const
{
    QMutexLocker l(&_imp->_floatingWindowMutex);

    return _imp->_floatingWindows;
}

void
Gui::removeViewerTab(ViewerTab* tab,
                     bool initiatedFromNode,
                     bool deleteData)
{
    assert(tab);
    if (!tab) {
        throw std::logic_error("");
    }
    unregisterTab(tab);

    if (tab == _imp->_activeViewer) {
        _imp->_activeViewer = 0;
        getApp()->setViewerActiveForRenders(NULL);
    }
    tab->abortRendering(false);
    NodeGraph* graph = 0;
    NodeGroup* isGrp = 0;
    NodeCollectionPtr collection;
    if ( tab->getInternalNode() && tab->getInternalNode()->getNode() ) {
        collection = tab->getInternalNode()->getNode()->getGroup();
        isGrp = dynamic_cast<NodeGroup*>( collection.get() );
    }


    if (isGrp) {
        NodeGraphI* graph_i = isGrp->getNodeGraph();
        assert(graph_i);
        graph = dynamic_cast<NodeGraph*>(graph_i);
    } else {
        graph = getNodeGraph();
    }
    assert(graph);
    if (!graph) {
        throw std::logic_error("");
    }

    ViewerTab* lastSelectedViewer = graph->getLastSelectedViewer();

    ViewerTab* recentViewer = (lastSelectedViewer == tab) ? graph->mostRecentlyFocusedViewer(tab) : 0;
    if (recentViewer) {
        graph->setLastSelectedViewer(recentViewer);
    } else if (lastSelectedViewer == tab) {
        bool foundOne = false;
        NodesList nodes;
        if (collection) {
            nodes = collection->getNodes();
        }
        for (NodesList::iterator it = nodes.begin(); it != nodes.end(); ++it) {
            ViewerInstance* isViewer = (*it)->isEffectViewer();
            if ( !isViewer || ( isViewer == tab->getInternalNode() ) || !(*it)->isActivated() ) {
                continue;
            }
            OpenGLViewerI* viewerI = isViewer->getUiContext();
            assert(viewerI);
            ViewerGL* glViewer = dynamic_cast<ViewerGL*>(viewerI);
            assert(glViewer);
            if (glViewer) {
                graph->setLastSelectedViewer( glViewer->getViewerTab() );
            }
            foundOne = true;
            break;
        }
        if (!foundOne) {
            graph->setLastSelectedViewer(0);
        }
    }

    ViewerInstance* internalViewer = tab->getInternalNode();
    if (internalViewer) {
        if (getApp()->getLastViewerUsingTimeline() == internalViewer) {
            getApp()->discardLastViewerUsingTimeline();
        }
    }

    if (!initiatedFromNode) {
        assert(_imp->_nodeGraphArea);
        ///call the deleteNode which will call this function again when the node will be deactivated.
        NodePtr internalNode = tab->getInternalNode()->getNode();
        NodeGuiIPtr guiI = internalNode->getNodeGui();
        NodeGuiPtr gui = std::dynamic_pointer_cast<NodeGui>(guiI);
        assert(gui);
        NodeGraphI* graph_i = internalNode->getGroup()->getNodeGraph();
        assert(graph_i);
        NodeGraph* graph = dynamic_cast<NodeGraph*>(graph_i);
        assert(graph);
        if (graph) {
            graph->removeNode(gui);
        }
    } else {
        tab->hide();


        TabWidget* container = dynamic_cast<TabWidget*>( tab->parentWidget() );
        if (container) {
            container->removeTab(tab, false);
        }

        if (deleteData) {
            QMutexLocker l(&_imp->_viewerTabsMutex);
            std::list<ViewerTab*>::iterator it = std::find(_imp->_viewerTabs.begin(), _imp->_viewerTabs.end(), tab);
            if ( it != _imp->_viewerTabs.end() ) {
                _imp->_viewerTabs.erase(it);
            }
            _imp->graphViewerTabsWithOpenGraph.erase(tab);
            _imp->graphViewerTabPreviousCurrent.erase(tab);
            tab->notifyGuiClosingPublic();
            tab->deleteLater();
        }
    }
    Q_EMIT viewersChanged();
    if (!_imp->_activeViewer) {
        Q_EMIT activeViewerChanged();
    }
} // Gui::removeViewerTab

namespace {

// A tab taken out of its pane may keep it as its Qt parent, so only the pane's tabs tell.
bool
paneHoldsPanel(TabWidget* pane,
               const PanelWidget* panel)
{
    if (!pane || !panel) {
        return false;
    }
    for (int i = 0; i < pane->count(); ++i) {
        if (pane->tabAt(i) == panel) {
            return true;
        }
    }

    return false;
}

class GraphViewerTabWatcher
    : public QObject {
public:
    explicit GraphViewerTabWatcher(Gui* gui)
        : QObject(gui)
        , _gui(gui)
    {
    }

    bool eventFilter(QObject* watched,
                     QEvent* event) override
    {
        if (event->type() == QEvent::ParentChange) {
            _gui->scheduleGraphViewerTabSync();
        }

        return QObject::eventFilter(watched, event);
    }

private:
    Gui* _gui;
};
} // anon namespace

NodeGraph*
Gui::getGraphOfGraphViewer(const ViewerTab* tab) const
{
    ViewerInstance* viewer = tab ? tab->getInternalNode() : 0;
    NodePtr node = viewer ? viewer->getNode() : NodePtr();
    NodeCollectionPtr group = node ? node->getGroup() : NodeCollectionPtr();
    if (!group || !dynamic_cast<NetworkBuilder*>(group.get())) {
        return 0;
    }
    // Matched against the live graphs, not cast: a builder being destroyed may still point at the
    // graph removeGroupGui() has deleted.
    const NodeGraphI* graph = group->getNodeGraph();
    for (NodeGraph* live : _imp->_groups) {
        if (static_cast<const NodeGraphI*>(live) == graph) {
            return live;
        }
    }

    return 0;
}

void
Gui::watchGraphViewerTab(QWidget* widget)
{
    if (!widget) {
        return;
    }
    if (!_imp->graphViewerTabWatcher) {
        _imp->graphViewerTabWatcher = new GraphViewerTabWatcher(this);
    }
    widget->installEventFilter(_imp->graphViewerTabWatcher);
    scheduleGraphViewerTabSync();
}

void
Gui::scheduleGraphViewerTabSync()
{
    if (_imp->graphViewerTabSyncQueued || _imp->_aboutToClose) {
        return;
    }
    _imp->graphViewerTabSyncQueued = true;
    // Queued, as the pane moving a tab is still updating its own state when the tab's parent changes.
    QTimer::singleShot(0, this, [this]() { syncGraphViewerTabs(); });
}

void
Gui::syncGraphViewerTabs()
{
    _imp->graphViewerTabSyncQueued = false;
    if (_imp->_aboutToClose) {
        return;
    }
    if (isDraggingPanel() || isRebuildingLayout()) {
        // A dragged or re-laid-out tab is between panes; it is judged once it has landed.
        _imp->graphViewerTabSyncQueued = true;
        QTimer::singleShot(100, this, [this]() { syncGraphViewerTabs(); });

        return;
    }

    std::list<ViewerTab*> tabs;
    {
        QMutexLocker l(&_imp->_viewerTabsMutex);
        tabs = _imp->_viewerTabs;
    }
    for (std::set<ViewerTab*>::iterator it = _imp->graphViewerTabsWithOpenGraph.begin(); it != _imp->graphViewerTabsWithOpenGraph.end();) {
        if (std::find(tabs.begin(), tabs.end(), *it) == tabs.end()) {
            it = _imp->graphViewerTabsWithOpenGraph.erase(it);
        } else {
            ++it;
        }
    }

    for (ViewerTab* tab : tabs) {
        ViewerInstance* viewer = tab->getInternalNode();
        NodePtr node = viewer ? viewer->getNode() : NodePtr();
        NodeCollectionPtr group = node ? node->getGroup() : NodeCollectionPtr();
        if (!group || !dynamic_cast<NetworkBuilder*>(group.get())) {
            continue;
        }
        NodeGraph* graph = getGraphOfGraphViewer(tab);
        const bool graphOpen = graph && node->isActivated() && paneHoldsPanel(graph->getParentPane(), graph);
        const bool placed = paneHoldsPanel(tab->getParentPane(), tab);
        if (graphOpen) {
            if (_imp->graphViewerTabsWithOpenGraph.insert(tab).second && !placed) {
                showGraphViewerTab(tab);
            }
        } else {
            _imp->graphViewerTabsWithOpenGraph.erase(tab);
            if (placed) {
                hideGraphViewerTab(tab);
            }
        }
    }
} // Gui::syncGraphViewerTabs

void
Gui::showGraphViewerTab(ViewerTab* tab)
{
    std::list<ViewerTab*> candidates;
    candidates.push_back(_imp->_activeViewer);
    if (_imp->_nodeGraphArea) {
        candidates.push_back(_imp->_nodeGraphArea->getLastSelectedViewer());
    }
    {
        QMutexLocker l(&_imp->_viewerTabsMutex);
        for (ViewerTab* other : _imp->_viewerTabs) {
            ViewerInstance* viewer = other->getInternalNode();
            NodePtr node = viewer ? viewer->getNode() : NodePtr();
            if (node && !dynamic_cast<NetworkBuilder*>(node->getGroup().get())) {
                candidates.push_back(other);
            }
        }
    }
    TabWidget* where = 0;
    for (ViewerTab* candidate : candidates) {
        if (candidate && (candidate != tab) && paneHoldsPanel(candidate->getParentPane(), candidate)) {
            where = candidate->getParentPane();
            break;
        }
    }
    if (!where) {
        where = getAnchor();
    }
    if (!where) {
        return;
    }

    PanelWidget* previous = where->currentWidget();
    int index = where->count();
    for (int i = 0; i < where->count(); ++i) {
        if (where->tabAt(i) == previous) {
            index = i + 1;
            break;
        }
    }
    _imp->graphViewerTabPreviousCurrent[tab] = std::make_pair(QPointer<QWidget>(previous ? previous->getWidget() : 0), previous);
    where->insertTab(index, tab, tab);
    where->setCurrentWidget(tab);
    if (ViewerInstance* viewer = tab->getInternalNode()) {
        viewer->renderCurrentFrame(true);
    }
}

void
Gui::hideGraphViewerTab(ViewerTab* tab)
{
    // Removing the last tab of a floating pane closes it.
    QPointer<TabWidget> pane = tab->getParentPane();
    if (pane) {
        pane->removeTab(tab, false);
    }
    // Out of its pane the viewer starts no render; the ones under way stop here.
    tab->abortRendering(false);
    if (tab == _imp->_activeViewer) {
        _imp->_activeViewer = 0;
        getApp()->setViewerActiveForRenders(NULL);
        Q_EMIT activeViewerChanged();
    }

    std::map<ViewerTab*, std::pair<QPointer<QWidget>, PanelWidget*>>::iterator previous = _imp->graphViewerTabPreviousCurrent.find(tab);
    if (previous != _imp->graphViewerTabPreviousCurrent.end()) {
        if (pane && previous->second.first && paneHoldsPanel(pane.data(), previous->second.second)) {
            pane->setCurrentWidget(previous->second.second);
        }
        _imp->graphViewerTabPreviousCurrent.erase(previous);
    }
}

Histogram*
Gui::addNewHistogram()
{
    Histogram* h = new Histogram(this);
    QMutexLocker l(&_imp->_histogramsMutex);
    std::stringstream ss;

    ss << _imp->_nextHistogramIndex;

    h->setScriptName( "histogram" + ss.str() );
    h->setLabel( "Histogram" + ss.str() );
    ++_imp->_nextHistogramIndex;
    _imp->_histograms.push_back(h);

    return h;
}

void
Gui::removeHistogram(Histogram* h)
{
    unregisterTab(h);
    QMutexLocker l(&_imp->_histogramsMutex);
    std::list<Histogram*>::iterator it = std::find(_imp->_histograms.begin(), _imp->_histograms.end(), h);

    assert( it != _imp->_histograms.end() );
    delete *it;
    _imp->_histograms.erase(it);
}

NATRON_NAMESPACE_ANONYMOUS_ENTER

const char sceneGraphScriptName[] = "sceneGraph";

// N of a further Scene Graph panel's script name sceneGraph<N>, else 0.
int
extraSceneGraphIndex(const std::string& name)
{
    const std::string base(sceneGraphScriptName);
    if ((name.size() <= base.size()) || (name.compare(0, base.size(), base) != 0) || (name[base.size()] == '0')) {
        return 0;
    }
    int index = 0;
    for (std::size_t i = base.size(); i < name.size(); ++i) {
        if ((name[i] < '0') || (name[i] > '9') || (index > 100000)) {
            return 0;
        }
        index = index * 10 + (name[i] - '0');
    }
    return (index >= 2) ? index : 0;
}

NATRON_NAMESPACE_ANONYMOUS_EXIT

SceneGraphPanel*
Gui::addNewSceneGraphPanel(const std::string& scriptName)
{
    int index = extraSceneGraphIndex(scriptName);
    if (!index || findExistingTab(scriptName)) {
        index = 2;
        while (findExistingTab(sceneGraphScriptName + std::to_string(index))) {
            ++index;
        }
    }
    const std::string name = sceneGraphScriptName + std::to_string(index);
    SceneGraphPanel* panel = new SceneGraphPanel(this);
    panel->setObjectName(QString::fromStdString(name));
    panel->setScriptName(name);
    panel->setLabel(tr("Scene Graph %1").arg(index).toStdString());
    panel->setVisible(false);
    registerTab(panel, panel);
    _imp->_extraSceneGraphPanels.push_back(panel);

    return panel;
}

void
Gui::removeSceneGraphPanel(SceneGraphPanel* panel)
{
    std::list<SceneGraphPanel*>::iterator it = std::find(_imp->_extraSceneGraphPanels.begin(), _imp->_extraSceneGraphPanels.end(), panel);
    if (it == _imp->_extraSceneGraphPanels.end()) {
        return;
    }
    _imp->_extraSceneGraphPanels.erase(it);
    unregisterTab(panel);
    delete panel;
}

bool
Gui::isExtraSceneGraphScriptName(const std::string& name)
{
    return extraSceneGraphIndex(name) != 0;
}

bool
Gui::isExtraSceneGraphPanel(const PanelWidget* panel) const
{
    for (SceneGraphPanel* extra : _imp->_extraSceneGraphPanels) {
        if (static_cast<const PanelWidget*>(extra) == panel) {
            return true;
        }
    }
    return false;
}

std::list<SceneGraphPanel*>
Gui::getSceneGraphPanels() const
{
    std::list<SceneGraphPanel*> panels = _imp->_extraSceneGraphPanels;
    if (_imp->_sceneGraphPanel) {
        panels.push_front(_imp->_sceneGraphPanel);
    }
    return panels;
}

SceneGraphPanel*
Gui::showPrimsInSceneGraph(ViewerTab* viewer, const QStringList& paths)
{
    if (!viewer || paths.isEmpty()) {
        return nullptr;
    }
    if (getActiveViewer() != viewer) {
        setActiveViewer(viewer);
    }
    const std::list<SceneGraphPanel*> panels = getSceneGraphPanels();
    SceneGraphPanel* target = nullptr;
    for (SceneGraphPanel* panel : panels) {
        if (panel->followsViewer(viewer) && panel->getParentPane()) {
            target = panel;
            break;
        }
    }
    if (!target) {
        // A closed panel that follows the viewer is brought back rather than adding another.
        for (SceneGraphPanel* panel : panels) {
            if (panel->followsViewer(viewer) && !panel->getParentPane()) {
                target = panel;
                break;
            }
        }
    }
    TabWidget* pane = target ? target->getParentPane() : nullptr;
    // Raised in the viewer's own pane, the panel would hide the viewer and the bar that asked.
    TabWidget* viewerPane = viewer->getParentPane();
    if (!pane) {
        for (TabWidget* other : getPanes()) {
            if (other && (other != viewerPane)) {
                pane = other;
                break;
            }
        }
    }
    if (!pane) {
        pane = viewerPane;
    }
    if (!pane) {
        return nullptr;
    }
    if (!target) {
        target = addNewSceneGraphPanel();
    }
    if (!target->getParentPane()) {
        pane->appendTab(target, target);
        getApp()->triggerAutoSave();
    }
    if (pane != viewerPane) {
        pane->setCurrentWidget(target);
    }
    target->revealPaths(paths);

    return target;
}

void
Gui::removeSceneGraphPanelsOutsidePanes()
{
    std::set<PanelWidget*> inPanes;
    const std::list<TabWidget*> panes = getPanes();
    for (TabWidget* pane : panes) {
        for (int i = 0; i < pane->count(); ++i) {
            inPanes.insert(pane->tabAt(i));
        }
    }
    const std::list<SceneGraphPanel*> extras = _imp->_extraSceneGraphPanels;
    for (SceneGraphPanel* panel : extras) {
        if (!inPanes.count(panel)) {
            removeSceneGraphPanel(panel);
        }
    }
}

const std::list<Histogram*> &
Gui::getHistograms() const
{
    QMutexLocker l(&_imp->_histogramsMutex);

    return _imp->_histograms;
}

std::list<Histogram*>
Gui::getHistograms_mt_safe() const
{
    QMutexLocker l(&_imp->_histogramsMutex);

    return _imp->_histograms;
}

void
Gui::unregisterPane(TabWidget* pane)
{
    {
        QMutexLocker l(&_imp->_panesMutex);
        std::list<TabWidget*>::iterator found = std::find(_imp->_panes.begin(), _imp->_panes.end(), pane);

        if ( found != _imp->_panes.end() ) {
            if (_imp->_lastEnteredTabWidget == pane) {
                _imp->_lastEnteredTabWidget = 0;
            }
            _imp->_panes.erase(found);
        }

        if ( ( pane->isAnchor() ) && !_imp->_panes.empty() ) {
            _imp->_panes.front()->setAsAnchor(true);
        }
    }
    checkNumberOfNonFloatingPanes();
}

void
Gui::checkNumberOfNonFloatingPanes()
{
    QMutexLocker l(&_imp->_panesMutex);
    ///If dropping to 1 non floating pane, make it non closable:floatable
    int nbNonFloatingPanes;
    TabWidget* nonFloatingPane = _imp->getOnly1NonFloatingPane(nbNonFloatingPanes);

    ///When there's only 1 tab left make it closable/floatable again
    if (nbNonFloatingPanes == 1) {
        assert(nonFloatingPane);
        nonFloatingPane->setClosable(false);
    } else {
        for (std::list<TabWidget*>::iterator it = _imp->_panes.begin(); it != _imp->_panes.end(); ++it) {
            (*it)->setClosable(true);
        }
    }
}

void
Gui::registerPane(TabWidget* pane)
{
    {
        QMutexLocker l(&_imp->_panesMutex);
        bool hasAnchor = false;

        for (std::list<TabWidget*>::iterator it = _imp->_panes.begin(); it != _imp->_panes.end(); ++it) {
            if ( (*it)->isAnchor() ) {
                hasAnchor = true;
                break;
            }
        }
        std::list<TabWidget*>::iterator found = std::find(_imp->_panes.begin(), _imp->_panes.end(), pane);

        if ( found == _imp->_panes.end() ) {
            if ( _imp->_panes.empty() ) {
                _imp->_leftRightSplitter->addWidget(pane);
                pane->setClosable(false);
            }
            _imp->_panes.push_back(pane);

            if (!hasAnchor) {
                pane->setAsAnchor(true);
            }
        }
    }
    checkNumberOfNonFloatingPanes();
}

void
Gui::registerSplitter(Splitter* s)
{
    QMutexLocker l(&_imp->_splittersMutex);
    std::list<Splitter*>::iterator found = std::find(_imp->_splitters.begin(), _imp->_splitters.end(), s);

    if ( found == _imp->_splitters.end() ) {
        _imp->_splitters.push_back(s);
    }
}

void
Gui::unregisterSplitter(Splitter* s)
{
    QMutexLocker l(&_imp->_splittersMutex);
    std::list<Splitter*>::iterator found = std::find(_imp->_splitters.begin(), _imp->_splitters.end(), s);

    if ( found != _imp->_splitters.end() ) {
        _imp->_splitters.erase(found);
    }
}

void
Gui::registerPyPanel(NATRON_PYTHON_NAMESPACE::PyPanel* panel,
                     const std::string & pythonFunction)
{
    QMutexLocker l(&_imp->_pyPanelsMutex);
    std::map<NATRON_PYTHON_NAMESPACE::PyPanel*, std::string>::iterator found = _imp->_userPanels.find(panel);

    if ( found == _imp->_userPanels.end() ) {
        _imp->_userPanels.insert( std::make_pair(panel, pythonFunction) );
    }
}

void
Gui::unregisterPyPanel(NATRON_PYTHON_NAMESPACE::PyPanel* panel)
{
    QMutexLocker l(&_imp->_pyPanelsMutex);
    std::map<NATRON_PYTHON_NAMESPACE::PyPanel*, std::string>::iterator found = _imp->_userPanels.find(panel);

    if ( found != _imp->_userPanels.end() ) {
        _imp->_userPanels.erase(found);
    }
}

std::map<NATRON_PYTHON_NAMESPACE::PyPanel*, std::string>
Gui::getPythonPanels() const
{
    QMutexLocker l(&_imp->_pyPanelsMutex);

    return _imp->_userPanels;
}

PanelWidget*
Gui::findExistingTab(const std::string & name) const
{
    RegisteredTabs::const_iterator it = _imp->_registeredTabs.find(name);

    if ( it != _imp->_registeredTabs.end() ) {
        return it->second.first;
    } else {
        return NULL;
    }
}

void
Gui::findExistingTab(const std::string & name,
                     PanelWidget** w,
                     ScriptObject** o) const
{
    RegisteredTabs::const_iterator it = _imp->_registeredTabs.find(name);

    if ( it != _imp->_registeredTabs.end() ) {
        *w = it->second.first;
        *o = it->second.second;
    } else {
        *w = 0;
        *o = 0;
    }
}

void
Gui::rebuildNodesToolBox()
{
    _imp->rebuildNodesToolBox();
}

void
Gui::setToolbarMode(ToolbarModeEnum mode)
{
    _imp->_toolbarMode = mode;
    _imp->refreshToolbarModeButton();
    _imp->rebuildNodesToolBox();
}

ToolbarModeEnum
Gui::getToolbarMode() const
{
    return _imp->_toolbarMode;
}

void
Gui::refreshNodesToolBoxContext()
{
    _imp->refreshNodesToolBoxContext();
}

void
Gui::refreshNodesToolBoxContextLater(NodeGraph* graph)
{
    if (!graph || (graph != _imp->_lastFocusedGraph)) {
        return;
    }
    QMetaObject::invokeMethod(this, [this]() { _imp->refreshNodesToolBoxContext(); }, Qt::QueuedConnection);
}

void
Gui::setToolButtonMenuOpened(QToolButton* button)
{
    _imp->_toolButtonMenuOpened = button;
}

QToolButton*
Gui::getToolButtonMenuOpened() const
{
    return _imp->_toolButtonMenuOpened;
}

AppInstancePtr
Gui::createNewProject()
{
    CLArgs cl;
    AppInstancePtr app = appPTR->newAppInstance(cl, false);

    app->execOnProjectCreatedCallback();

    return app;
}

void
Gui::newProject()
{
    createNewProject();
}

static void
updateRecentFiles(const QString& filename)
{
    QSettings settings;
    QStringList recentFiles = settings.value(QString::fromUtf8("recentFileList")).toStringList();

    recentFiles.removeAll(filename);
    recentFiles.prepend(filename);
    while (recentFiles.size() > NATRON_MAX_RECENT_FILES) {
        recentFiles.removeLast();
    }

    settings.setValue(QString::fromUtf8("recentFileList"), recentFiles);
    appPTR->updateAllRecentFileMenus();
}

void
Gui::openProject()
{
    std::vector<std::string> filters;

    filters.push_back(NATRON_PROJECT_FILE_EXT);
    filters.push_back(Project::folderProjectFileName().toStdString());
    std::string selectedFile =  popOpenFileDialog( false, filters, _imp->_lastLoadProjectOpenedDir.toStdString(), false );

    if ( !selectedFile.empty() ) {
        std::string patternCpy = selectedFile;
        std::string path = SequenceParsing::removePath(patternCpy);
        _imp->_lastLoadProjectOpenedDir = QString::fromUtf8( path.c_str() );
        AppInstancePtr appInstance = openProjectInternal(selectedFile, true);
        Q_UNUSED(appInstance);
    }
}

AppInstancePtr
Gui::openProject(const std::string & filename)
{
    return openProjectInternal(filename, true);
}

AppInstancePtr
Gui::openProjectInternal(const std::string & absoluteFileName,
                         bool attemptToLoadAutosave)
{
    // Refused before anything else: a refused path must not reset this project or open a window.
    Project::OpenTarget target;
    QString refusal;
    if (!Project::classifyOpenTarget(QString::fromUtf8(absoluteFileName.c_str()), &target, &refusal)) {
        Notifications::error(tr("Open Project").toStdString(), refusal.toStdString());

        return AppInstancePtr();
    }

    // A folder is known by the bundle it saves to, which may be another project, so a window
    // only matches when it was opened the same way.
    int openedProject = appPTR->isProjectAlreadyOpened((target.path + target.name).toStdString());
    if (openedProject != -1) {
        AppInstancePtr instance = appPTR->getAppInstance(openedProject);
        if (instance && (instance->getProject()->isLoadedFromFolder() == target.isFolder)) {
            GuiAppInstance* guiApp = dynamic_cast<GuiAppInstance*>( instance.get() );
            if (guiApp) {
                guiApp->getGui()->activateWindow();

                return instance;
            }
        }
    }

    AppInstancePtr ret;
    ProjectPtr project = getApp()->getProject();
    ///if the current graph has no value, just load the project in the same window
    if ( project->isGraphWorthLess() ) {
        // The file replaces the shared project in this window, so it must not stay bound to the
        // session: its saves would go to the host and a resync would wipe it.
        FlagSetter leaving(true, &_imp->leavingLiveSession);
        getApp()->leaveLiveSession(tr("Opening another project ended your part in the live session."));
        _imp->undoHistory->clear();
        bool ok = project->loadProject(QString(), target.source, false, attemptToLoadAutosave);
        if (ok) {
            ret = _imp->_appInstance.lock();
        }
    } else {
        CLArgs cl;
        AppInstancePtr newApp = appPTR->newAppInstance(cl, false);
        bool ok = newApp->getProject()->loadProject(QString(), target.source, false, attemptToLoadAutosave);
        if (ok) {
            ret = newApp;
        }
    }

    if (ret) {
        updateRecentFiles(target.isFolder ? target.source : target.path + target.name);
    }

    return ret;
} // Gui::openProjectInternal

bool
Gui::saveProject()
{
    if (getApp()->getLiveSessionState() == AppInstance::LiveSessionState::eJoined) {
        getApp()->requestLiveSessionSave();
        statusBar()->showMessage(tr("Asked the host to save the project."), 5000);

        return true;
    }
    ProjectPtr project = getApp()->getProject();

    if ( project->hasProjectBeenSavedByUser() ) {
        QString projectFilename = project->getProjectFilename();
        QString projectPath = project->getProjectPath();

        if (project->isLoadedFromFolder()) {
            QString existing = projectPath;
            if (!existing.endsWith(QLatin1Char('/'))) {
                existing.append(QLatin1Char('/'));
            }
            if (QFileInfo::exists(existing + projectFilename)) {
                const StandardButtonEnum answer = Dialogs::questionDialog(NATRON_APPLICATION_NAME,
                                                                          tr("Replace %1?").arg(projectFilename).toStdString() + "\n" + tr("%1 already exists next to the project folder. Yes replaces it, No lets you choose another file.").arg(projectFilename).toStdString(),
                                                                          false,
                                                                          StandardButtons(eStandardButtonYes | eStandardButtonNo | eStandardButtonCancel),
                                                                          eStandardButtonCancel);
                if (answer == eStandardButtonNo) {
                    return saveProjectAs();
                }
                if (answer != eStandardButtonYes) {
                    return false;
                }
            }
        }

        if ( !_imp->checkProjectLockAndWarn(projectPath, projectFilename) ) {
            return false;
        }

        bool ret = project->saveProject(projectPath, projectFilename, 0, false);

        ///update the open recents
        if ( !projectPath.endsWith( QLatin1Char('/') ) ) {
            projectPath.append( QLatin1Char('/') );
        }
        if (ret) {
            TakeName take;
            if (getApp()->getCurrentTake(&take)) {
                const std::string error = recordTakeSaved(getApp(), take);
                if (!error.empty()) {
                    Notifications::warning(tr("Save Take").toStdString(), error);
                }
            }
            QString file = projectPath + projectFilename;
            updateRecentFiles(file);
        }

        return ret;
    } else {
        return saveProjectAs();
    }
}

bool
Gui::saveProjectAs(const std::string& filename)
{
    if (getApp()->getLiveSessionClient()) {
        FlagSetter leaving(true, &_imp->leavingLiveSession);
        getApp()->leaveLiveSession(tr("You left the live session to save your own copy of the project."));
    }
    std::string fileCopy = filename;

    if (fileCopy.find("." NATRON_PROJECT_FILE_EXT) == std::string::npos) {
        fileCopy.append("." NATRON_PROJECT_FILE_EXT);
    }
    std::string path = SequenceParsing::removePath(fileCopy);

    if ( !_imp->checkProjectLockAndWarn( QString::fromUtf8( path.c_str() ), QString::fromUtf8( fileCopy.c_str() ) ) ) {
        return false;
    }
    _imp->_lastSaveProjectOpenedDir = QString::fromUtf8( path.c_str() );

    bool ret = getApp()->getProject()->saveProject(QString::fromUtf8(path.c_str()), QString::fromUtf8(fileCopy.c_str()), 0, false);

    if (ret) {
        QString filePath = QString::fromUtf8( path.c_str() ) + QString::fromUtf8( fileCopy.c_str() );
        updateRecentFiles(filePath);
    }

    return ret;
}

bool
Gui::saveProjectAs()
{
    std::vector<std::string> filter;

    filter.push_back(NATRON_PROJECT_FILE_EXT);
    ProjectPtr project = getApp()->getProject();
    std::string initialDir = _imp->_lastSaveProjectOpenedDir.toStdString();
    std::string suggestedFile;
    if (project->isLoadedFromFolder()) {
        initialDir = project->getProjectPath().toStdString();
        suggestedFile = project->getProjectFilename().toStdString();
    }
    std::string outFile = popSaveFileDialog(false, filter, initialDir, false, suggestedFile);
    if (outFile.size() > 0) {
        return saveProjectAs(outFile);
    }

    return false;
}

void
Gui::saveAndIncrVersion()
{
    // A client's copy has no file of its own to take a version number from.
    if (getApp()->getLiveSessionClient()) {
        saveProjectAs();

        return;
    }
    ProjectPtr project = getApp()->getProject();
    QString path = project->getProjectPath();
    QString name = project->getProjectFilename();
    int currentVersion = 0;
    int positionToInsertVersion;
    bool mustAppendFileExtension = false;

    // extension is everything after the last '.'
    int lastDotPos = name.lastIndexOf( QLatin1Char('.') );

    if (lastDotPos == -1) {
        positionToInsertVersion = name.size();
        mustAppendFileExtension = true;
    } else {
        //Extract the current version number if any
        QString versionStr;
        int i = lastDotPos - 1;
        while ( i >= 0 && name.at(i).isDigit() ) {
            versionStr.prepend( name.at(i) );
            --i;
        }

        ++i; //move back the head to the first digit

        if ( !versionStr.isEmpty() ) {
            name.remove( i, versionStr.size() );
            --i; //move 1 char backward, if the char is a '_' remove it
            if ( (i >= 0) && ( name.at(i) == QLatin1Char('_') ) ) {
                name.remove(i, 1);
            }
            currentVersion = versionStr.toInt();
        }

        positionToInsertVersion = i;
    }

    //Incr version
    ++currentVersion;

    QString newVersionStr = QString::number(currentVersion);

    //Add enough 0s in the beginning of the version number to have at least 3 digits
    int nb0s = 3 - newVersionStr.size();
    nb0s = std::max(0, nb0s);

    QString toInsert( QLatin1Char('_') );
    for (int c = 0; c < nb0s; ++c) {
        toInsert.append( QLatin1Char('0') );
    }
    toInsert.append(newVersionStr);
    if (mustAppendFileExtension) {
        toInsert.append( QString::fromUtf8("." NATRON_PROJECT_FILE_EXT) );
    }

    if ( positionToInsertVersion >= name.size() ) {
        name.append(toInsert);
    } else {
        name.insert(positionToInsertVersion, toInsert);
    }

    project->saveProject(path, name, 0, false);

    QString filename = path + QLatin1Char('/') + name;
    updateRecentFiles(filename);
} // Gui::saveAndIncrVersion

void
Gui::versionUpTake()
{
    TakeName saved;
    const std::string error = NATRON_NAMESPACE::versionUpTake(getApp(), &saved);

    if (!error.empty()) {
        Notifications::error(tr("Version Up").toStdString(), error);

        return;
    }
    updateRecentFiles(QString::fromStdString(saved.format()));
    updateTakeUi();
}

void
Gui::saveAsTake()
{
    QInputDialog dialog(this);

    dialog.setObjectName(QString::fromUtf8("SaveAsTakeDialog"));
    dialog.setWindowTitle(tr("Save As Take"));
    const QString prompt = tr("Take name (letters, digits, _ and -):");
    dialog.setLabelText(prompt);
    while (dialog.exec() == QDialog::Accepted) {
        TakeName saved;
        const std::string error = NATRON_NAMESPACE::saveAsTake(getApp(), dialog.textValue().trimmed().toStdString(), &saved);
        if (error.empty()) {
            updateRecentFiles(QString::fromStdString(saved.format()));
            updateTakeUi();

            return;
        }
        // The dialog reopens at once, so the error goes in its label where it stays in view.
        dialog.setLabelText(QString::fromStdString(error) + QLatin1String("\n\n") + prompt);
    }
}

void
Gui::hostLiveSession()
{
    GuiAppInstancePtr app = getApp();
    if (app->getLiveSessionState() != AppInstance::LiveSessionState::eNone) {
        return;
    }
    HostLiveSessionDialog dialog(this);
    if (dialog.exec() != QDialog::Accepted) {
        return;
    }
    dialog.rememberChoices();
    QString error;
    if (!app->hostLiveSession(dialog.getBindAddress(), dialog.getPort(), dialog.getDisplayName(), &error)) {
        Notifications::error(tr("Host Live Session").toStdString(), error.toStdString());
    }
}

void
Gui::joinLiveSession()
{
    GuiAppInstancePtr app = getApp();
    if (app->getLiveSessionState() != AppInstance::LiveSessionState::eNone) {
        return;
    }
    JoinLiveSessionDialog dialog(this);
    if (dialog.exec() != QDialog::Accepted) {
        return;
    }
    dialog.rememberChoices();
    // The host's project replaces the one joining, so a project with work in it stays in this
    // window and the session gets a new one, as opening a file does.
    AppInstancePtr target = app;
    if (!app->getProject()->isGraphWorthLess()) {
        target = createNewProject();
        if (!target) {
            return;
        }
    }
    target->joinLiveSession(dialog.getHost(), dialog.getPort(), dialog.getDisplayName());
}

void
Gui::leaveLiveSession()
{
    FlagSetter leaving(true, &_imp->leavingLiveSession);
    getApp()->leaveLiveSession();
}

void
Gui::onLiveSessionChanged()
{
    GuiAppInstancePtr app = getApp();
    if (!app) {
        return;
    }
    const bool inSession = (app->getLiveSessionState() != AppInstance::LiveSessionState::eNone);
    _imp->actionHostLiveSession->setEnabled(!inSession);
    _imp->actionJoinLiveSession->setEnabled(!inSession);
    _imp->actionLeaveLiveSession->setEnabled(inSession);
    _imp->actionLeaveLiveSession->setText((app->getLiveSessionState() == AppInstance::LiveSessionState::eHosting) ? tr("Stop Hosting Session") : tr("Leave Session"));
    if (inSession && !_imp->liveSessionStatus) {
        _imp->liveSessionStatus = new LiveSessionStatus(app, statusBar());
        statusBar()->addPermanentWidget(_imp->liveSessionStatus);
    }
}

void
Gui::onLiveSessionMessage(const QString& message)
{
    statusBar()->showMessage(message, 8000);
}

void
Gui::onLiveSessionEnded(const QString& reason)
{
    if (reason.isEmpty()) {
        return;
    }
    if (_imp->leavingLiveSession) {
        statusBar()->showMessage(reason, 8000);

        return;
    }
    // Not modal: the session can end at any moment, in the middle of whatever the user is doing.
    QMessageBox* box = new QMessageBox(QMessageBox::Information, tr("Live Session"), reason, QMessageBox::Ok, this);
    box->setObjectName(QString::fromUtf8("liveSessionEndedMessage"));
    box->setAttribute(Qt::WA_DeleteOnClose);
    box->setModal(false);
    box->show();
}

void
Gui::createNewViewer()
{
    NodeGraph* graph = _imp->_lastFocusedGraph ? _imp->_lastFocusedGraph : _imp->_nodeGraphArea;

    assert(graph);
    if (!graph) {
        throw std::logic_error("");
    }
    CreateNodeArgs args(PLUGINID_NATRON_VIEWER, graph->getGroup() );
    ignore_result( getApp()->createNode(args) );
}

std::string
Gui::popOpenFileDialog(bool sequenceDialog,
                       const std::vector<std::string>& initialfilters,
                       const std::string& initialDir,
                       bool allowRelativePaths,
                       std::optional<std::pair<int, int>>* frameRange)
{
    SequenceFileDialog dialog(this, initialfilters, sequenceDialog, SequenceFileDialog::eFileDialogModeOpen, initialDir, this, allowRelativePaths);

    if (frameRange) {
        frameRange->reset();
    }
    if ( dialog.exec() ) {
        if (frameRange) {
            *frameRange = dialog.selectedSequenceRange();
        }
        if (sequenceDialog) {
            _imp->_lastLoadSequenceOpenedDir = dialog.currentDirectory().absolutePath();
        } else {
            _imp->_lastLoadProjectOpenedDir = dialog.currentDirectory().absolutePath();
        }
        return dialog.selectedFiles();
    } else {
        return std::string();
    }
}

std::string
Gui::openImageSequenceDialog(std::optional<std::pair<int, int>>* frameRange)
{
    std::vector<std::string> filters;

    appPTR->getSupportedReaderFileFormats(&filters);

    return popOpenFileDialog(true, filters, _imp->_lastLoadSequenceOpenedDir.toStdString(), true, frameRange);
}

std::string
Gui::saveImageSequenceDialog()
{
    std::vector<std::string> filters;

    appPTR->getSupportedWriterFileFormats(&filters);

    return popSaveFileDialog(true, filters, _imp->_lastSaveSequenceOpenedDir.toStdString(), true);
}

std::string
Gui::popSaveFileDialog(bool sequenceDialog,
                       const std::vector<std::string>& initialfilters,
                       const std::string& initialDir,
                       bool allowRelativePaths,
                       const std::string& suggestedFileName)
{
    SequenceFileDialog dialog(this, initialfilters, sequenceDialog, SequenceFileDialog::eFileDialogModeSave, initialDir, this, allowRelativePaths);

    if (!suggestedFileName.empty()) {
        dialog.setSuggestedFileName(QString::fromStdString(suggestedFileName));
    }

    if ( dialog.exec() ) {
        if (sequenceDialog) {
            _imp->_lastSaveSequenceOpenedDir = dialog.currentDirectory().absolutePath();
        } else {
            _imp->_lastSaveProjectOpenedDir = dialog.currentDirectory().absolutePath();
        }

        return dialog.filesToSave();
    } else {
        return "";
    }
}

void
Gui::autoSave()
{
    getApp()->getProject()->autoSave();
}

int
Gui::saveWarning()
{
    if ( !getApp()->getProject()->isSaveUpToDate() ) {
        StandardButtonEnum ret =  Dialogs::questionDialog(NATRON_APPLICATION_NAME, tr("Save changes to %1?").arg( getApp()->getProject()->getProjectFilename() ).toStdString(),
                                                          false,
                                                          StandardButtons(eStandardButtonSave | eStandardButtonDiscard | eStandardButtonCancel), eStandardButtonSave);
        if ( (ret == eStandardButtonEscape) || (ret == eStandardButtonCancel) ) {
            return 2;
        } else if (ret == eStandardButtonDiscard) {
            return 1;
        } else {
            return 0;
        }
    }

    return -1;
}

bool
Gui::isAboutToClose() const
{
    QMutexLocker l(&_imp->aboutToCloseMutex);

    return _imp->_aboutToClose;
}

NATRON_NAMESPACE_EXIT

