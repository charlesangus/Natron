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

#include "GuiPrivate.h"

#include <cassert>
#include <fstream>
#include <algorithm> // min, max
#include <stdexcept>

#include <QAction>
#include <QActionGroup>
#include <QCheckBox>
#include <QCoreApplication>
#include <QDateTime>
#include <QDebug>
#include <QMutex>
#include <QSettings>
#include <QTextEdit>
#include <QTextStream>
#include <QThread>
#include <QTimer>
#include <QWaitCondition>

#include <QScreen>
GCC_DIAG_UNUSED_PRIVATE_FIELD_OFF
// /opt/local/include/QtGui/qmime.h:119:10: warning: private field 'type' is not used [-Wunused-private-field]
#include <QActionEvent>
#include <QCloseEvent>
GCC_DIAG_UNUSED_PRIVATE_FIELD_ON
#include <QApplication>
#include <QGraphicsScene>
#include <QHBoxLayout>
#include <QMenu>
#include <QMenuBar>

#include <QFontMetrics>
#include <QImage>
#include <QKeySequence>
#include <QMessageBox>
#include <QPainter>
#include <QPainterPath>
#include <QPixmap>
#include <QProgressDialog>
#include <QScrollArea>
#include <QScrollBar>
#include <QToolBar>
#include <QToolButton>

#include <cairo/cairo.h>

#include "Global/ProcInfo.h"
#include "Global/QtCompat.h"

#include "Engine/Image.h"
#include "Engine/KnobFile.h"
#include "Engine/Lut.h"
#include "Engine/Node.h"
#include "Engine/NodeGroup.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetPortTypes.h"
#include "Engine/Nodes/Network/Kernel/KernelPortTypes.h"
#include "Engine/Nodes/Network/PortTypes.h"
#include "Engine/Nodes/Scene/Shaders/ShaderParameter.h"
#include "Engine/OutputSchedulerThread.h"
#include "Engine/Plugin.h"
#include "Engine/ProcessHandler.h"
#include "Engine/Project.h"
#include "Engine/Settings.h"
#include "Engine/Utils.h" // convertFromPlainText
#include "Engine/ViewerInstance.h"

#include "Gui/AboutWindow.h"
#include "Gui/ActionShortcuts.h"
#include "Gui/AssetGalleryPanel.h"
#include "Gui/Button.h"
#include "Gui/CurveEditor.h"
#include "Gui/CurveWidget.h"
#include "Gui/DockablePanel.h"
#include "Gui/DopeSheetEditor.h"
#include "Gui/FloatingWidget.h"
#include "Gui/GeoSpreadsheetPanel.h"
#include "Gui/Gui.h"
#include "Gui/GuiAppInstance.h"
#include "Gui/GuiApplicationManager.h"
#include "Gui/GuiDensity.h"
#include "Gui/Histogram.h"
#include "Gui/LiveSessionPresenceTracker.h"
#include "Gui/LiveSessionUsersPanel.h"
#include "Gui/Menu.h"
#include "Gui/MessageBox.h"
#include "Gui/MessagesPanel.h"
#include "Gui/MultiInstancePanel.h"
#include "Gui/NodeGraph.h"
#include "Gui/NodeGui.h"
#include "Gui/NodeSettingsPanel.h"
#include "Gui/PhotoLibraryPanel.h"
#include "Gui/PreferencesPanel.h"
#include "Gui/ProgressPanel.h"
#include "Gui/ProjectGui.h"
#include "Gui/PropertiesBinWrapper.h"
#include "Gui/PythonPanels.h"
#include "Gui/QtEnumConvert.h"
#include "Gui/RenderCataloguePanel.h"
#include "Gui/RightClickableWidget.h"
#include "Gui/SceneGraphPanel.h"
#include "Gui/ScriptEditor.h"
#include "Gui/SequenceFileDialog.h"
#include "Gui/SpinBox.h"
#include "Gui/Splitter.h"
#include "Gui/TabMenuBridge.h"
#include "Gui/TabWidget.h"
#include "Gui/ThemedIcon.h"
#include "Gui/ViewerGL.h"
#include "Gui/ViewerTab.h"

NATRON_NAMESPACE_ENTER
GuiPrivate::GuiPrivate(const GuiAppInstancePtr& app,
                       Gui* gui)
    : _gui(gui)
    , _isInDraftModeMutex()
    , _isInDraftMode(false)
    , _appInstance(app)
    , _uiUsingMainThreadCond()
    , _uiUsingMainThread(false)
    , _uiUsingMainThreadMutex()
    , _lastQuestionDialogAnswer(eStandardButtonNo)
    , _lastStopAskingAnswer(false)
    , undoHistory(0)
    , actionUndo(0)
    , actionRedo(0)
    , _splittersMutex()
    , _splitters()
    , _pyPanelsMutex()
    , _userPanels()
    , _isTripleSyncEnabled(false)
    , areRenderStatsEnabledMutex()
    , areRenderStatsEnabled(false)
    , actionNew_project(0)
    , actionOpen_project(0)
    , actionClose_project(0)
    , actionReload_project(0)
    , actionSave_project(0)
    , actionSaveAs_project(0)
    , actionExportAsGroup(0)
    , actionSaveAndIncrementVersion(0)
    , actionVersionUpTake(0)
    , actionSaveAsTake(0)
    , actionHostLiveSession(0)
    , actionJoinLiveSession(0)
    , actionLeaveLiveSession(0)
    , liveSessionStatus(0)
    , leavingLiveSession(false)
    , actionPreferences(0)
    , actionExit(0)
    , actionProject_settings(0)
    , actionShowErrorLog(0)
    , actionNewViewer(0)
    , actionFullScreen(0)
#ifdef __NATRON_WIN32__
    , actionShowWindowsConsole(0)
#endif
    , actionClearDiskCache(0)
    , actionClearPlayBackCache(0)
    , actionClearNodeCache(0)
    , actionClearPluginsLoadingCache(0)
    , actionClearAllCaches(0)
    , actionFreeGpuMemory(0)
    , actionShowAboutWindow(0)
    , actionsOpenRecentFile()
    , renderAllWriters(0)
    , renderSelectedNode(0)
    , enableRenderStats(0)
    , actionToggleInteractive(0)
    , actionConnectInput()
    , actionImportLayout(0)
    , actionExportLayout(0)
    , actionRestoreDefaultLayout(0)
    , actionNextTab(0)
    , actionPrevTab(0)
    , actionCloseTab(0)
    , actionEditMode(0)
    , actionHelpWebsite(0)
    , actionHelpForum(0)
    , actionHelpIssues(0)
    , actionHelpDocumentation(0)
    , _centralWidget(0)
    , _mainLayout(0)
    , _lastLoadSequenceOpenedDir()
    , _lastLoadProjectOpenedDir()
    , _lastSaveSequenceOpenedDir()
    , _lastSaveProjectOpenedDir()
    , _lastPluginDir()
    , _nextViewerTabPlace(0)
    , _leftRightSplitter(0)
    , _viewerTabsMutex()
    , _viewerTabs()
    , _masterSyncViewer(0)
    , _activeViewer(0)
    , _histogramsMutex()
    , _histograms()
    , _nextHistogramIndex(1)
    , _nodeGraphArea(0)
    , _lastFocusedGraph(0)
    , _groups()
    , _curveEditor(0)
    , _progressPanel(0)
    , _sceneGraphPanel(0)
    , mergeConflictBadged()
    , menuUpdateFromTemplate(0)
    , graphComparison()
    , graphComparisonDescription()
    , _geoSpreadsheetPanel(0)
    , _photoLibraryPanel(0)
    , _assetGalleryPanel(0)
    , _renderCataloguePanel(0)
    , _messagesPanel(0)
    , _liveSessionPresence(0)
    , _liveSessionUsersPanel(0)
    , _dopeSheetEditor(0)
    , _toolBox(0)
    , _toolbarMode(eToolbarModeUniversal)
    , _toolbarModeButton(0)
    , _toolbarModeFallback(false)
    , _networkModeAction(0)
    , _networkModeLabel()
    , _networkModeIcon()
    , _propertiesBin(0)
    , _propertiesScrollArea(0)
    , _propertiesContainer(0)
    , _layoutPropertiesBin(0)
    , _clearAllPanelsButton(0)
    , _minimizeAllPanelsButtons(0)
    , _maxPanelsOpenedSpinBox(0)
    , _isGUIFrozenMutex()
    , _isGUIFrozen(false)
    , menubar(0)
    , menuFile(0)
    , menuRecentFiles(0)
    , menuEdit(0)
    , menuLayout(0)
    , menuDisplay(0)
    , menuRender(0)
    , viewersMenu(0)
    , viewerInputsMenu(0)
    , viewerInputsBMenu(0)
    , viewersViewMenu(0)
    , cacheMenu(0)
    , menuHelp(0)
    , _panesMutex()
    , _panes()
    , _floatingWindowMutex()
    , _floatingWindows()
    , _settingsGui(0)
    , _projectGui(0)
    , _errorLog(0)
    , _currentlyDraggedPanel(0)
    , _currentlyDraggedPanelInitialSize()
    , _aboutWindow(0)
    , openedPanelsMutex()
    , openedPanels()
    , _toolButtonMenuOpened(NULL)
    , aboutToCloseMutex()
    , _aboutToClose(false)
    , closeAfterSave(false)
    , leftToolBarDisplayedOnHoverOnly(false)
    , _scriptEditor(0)
    , _lastEnteredTabWidget(0)
    , pythonCommands()
    , statsDialog(0)
    , currentPanelFocus(0)
    , currentPanelFocusEventRecursion(0)
    , keyPressEventHasVisitedFocusWidget(false)
    , keyUpEventHasVisitedFocusWidget(false)
    , modifierKeyEventViewer(0)
    , modifierKeyEvent(0)
    , modifierKeyEventType(0)
    , modifierKeyEventKey(0)
    , applicationConsoleVisible(true)
{
}

void
GuiPrivate::refreshLeftToolBarVisibility(const QPoint & p)
{
    int toolbarW = _toolBox->sizeHint().width();

    if (p.x() <= toolbarW) {
        _toolBox->show();
    } else {
        _toolBox->hide();
    }
}

void
GuiPrivate::notifyGuiClosing()
{
    ///This is to workaround an issue that when destroying a widget it calls the focusOut() handler hence can
    ///cause bad pointer dereference to the Gui object since we're destroying it.
    std::list<TabWidget*> tabs;
    {
        QMutexLocker k(&_panesMutex);
        tabs = _panes;
    }

    for (std::list<TabWidget*>::iterator it = tabs.begin(); it != tabs.end(); ++it) {
        (*it)->discardGuiPointer();
        for (int i = 0; i < (*it)->count(); ++i) {
            (*it)->tabAt(i)->notifyGuiClosingPublic();
        }
    }

    const NodesGuiList allNodes = _nodeGraphArea->getAllActiveNodes();

    {
        // we do not need this list anymore, avoid using it
        QMutexLocker k(&this->openedPanelsMutex);
        this->openedPanels.clear();
    }

    for (NodesGuiList::const_iterator it = allNodes.begin(); it != allNodes.end(); ++it) {
        DockablePanel* panel = (*it)->getSettingPanel();
        if (panel) {
            panel->onGuiClosing();
        }
    }
    _lastFocusedGraph = 0;
}

void
GuiPrivate::createPropertiesBinGui()
{
    _propertiesBin = new PropertiesBinWrapper(_gui);
    _propertiesBin->setScriptName(kPropertiesBinName);
    _propertiesBin->setLabel( tr("Properties").toStdString() );

    QVBoxLayout* mainPropertiesLayout = new QVBoxLayout(_propertiesBin);
    mainPropertiesLayout->setContentsMargins(0, 0, 0, 0);
    mainPropertiesLayout->setSpacing(0);

    _propertiesScrollArea = new QScrollArea(_propertiesBin);

    ///Remove wheel autofocus
    _propertiesScrollArea->setFocusPolicy(Qt::StrongFocus);
    QObject::connect( _propertiesScrollArea->verticalScrollBar(), SIGNAL(valueChanged(int)), _gui, SLOT(onPropertiesScrolled()) );
    _propertiesScrollArea->setObjectName( QString::fromUtf8("Properties") );
    assert(_nodeGraphArea);

    _propertiesContainer = new QWidget(_propertiesScrollArea);
    _propertiesContainer->setObjectName( QString::fromUtf8("_propertiesContainer") );
    _layoutPropertiesBin = new QVBoxLayout(_propertiesContainer);
    _layoutPropertiesBin->setSpacing(0);
    _layoutPropertiesBin->setContentsMargins(0, 0, 0, 0);
    _propertiesContainer->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Fixed);
    _propertiesScrollArea->setWidget(_propertiesContainer);
    _propertiesScrollArea->setWidgetResizable(true);

    QWidget* propertiesAreaButtonsContainer = new QWidget(_propertiesBin);
    QHBoxLayout* propertiesAreaButtonsLayout = new QHBoxLayout(propertiesAreaButtonsContainer);
    propertiesAreaButtonsLayout->setContentsMargins(0, 0, 0, 0);
    propertiesAreaButtonsLayout->setSpacing(TO_DPIX(NATRON_DENSITY_TOOLBAR_SPACING));
    const int mediumSizeIcon = TO_DPIX(NATRON_MEDIUM_BUTTON_ICON_SIZE);
    QIcon closePanelIcon;
    appPTR->getIcon(NATRON_PIXMAP_CLOSE_PANEL, mediumSizeIcon, &closePanelIcon);
    _clearAllPanelsButton = new Button(closePanelIcon, QString(), propertiesAreaButtonsContainer);

    const QSize mediumButtonSize(TO_DPIX(NATRON_MEDIUM_BUTTON_SIZE), TO_DPIY(NATRON_MEDIUM_BUTTON_SIZE));
    const QSize mediumButtonIconSize(mediumSizeIcon, TO_DPIY(NATRON_MEDIUM_BUTTON_ICON_SIZE));

    _clearAllPanelsButton->setObjectName(QString::fromUtf8("PropertiesBinClearAllButton"));
    _clearAllPanelsButton->setFixedSize(mediumButtonSize);
    _clearAllPanelsButton->setIconSize(mediumButtonIconSize);
    _clearAllPanelsButton->setToolTip( NATRON_NAMESPACE::convertFromPlainText(tr("Clears all the panels in the properties bin pane."),
                                                                      NATRON_NAMESPACE::WhiteSpaceNormal) );
    _clearAllPanelsButton->setFocusPolicy(Qt::NoFocus);
    QObject::connect( _clearAllPanelsButton, SIGNAL(clicked(bool)), _gui, SLOT(clearAllVisiblePanels()) );
    const QIcon mIc = ThemedIcon::icon(QString::fromUtf8(NATRON_ICONS_PATH "lucide/chevrons-down-up.svg"), mediumSizeIcon);
    _minimizeAllPanelsButtons = new Button(mIc, QString(), propertiesAreaButtonsContainer);
    _minimizeAllPanelsButtons->setCheckable(true);
    _minimizeAllPanelsButtons->setChecked(false);
    _minimizeAllPanelsButtons->setObjectName(QString::fromUtf8("PropertiesBinMinimizeAllButton"));
    _minimizeAllPanelsButtons->setFixedSize(mediumButtonSize);
    _minimizeAllPanelsButtons->setIconSize(mediumButtonIconSize);
    _minimizeAllPanelsButtons->setToolTip( NATRON_NAMESPACE::convertFromPlainText(tr("Minimize / Maximize all panels."), NATRON_NAMESPACE::WhiteSpaceNormal) );
    _minimizeAllPanelsButtons->setFocusPolicy(Qt::NoFocus);
    QObject::connect( _minimizeAllPanelsButtons, SIGNAL(clicked(bool)), _gui, SLOT(minimizeMaximizeAllPanels(bool)) );

    _maxPanelsOpenedSpinBox = new SpinBox(propertiesAreaButtonsContainer);
    // Sized from the font rather than the 15 px button height, which is shorter than one
    // line of text plus the line edit's frame and padding.
    {
        const QFontMetrics fm(_maxPanelsOpenedSpinBox->font());
        const int frame = TO_DPIX(4);
        _maxPanelsOpenedSpinBox->setFixedSize(fm.horizontalAdvance(QString::fromUtf8("99")) + 2 * frame,
                                              std::max<int>(TO_DPIY(NATRON_SMALL_BUTTON_SIZE), fm.height() + frame));
    }
    _maxPanelsOpenedSpinBox->setAlignment(Qt::AlignCenter);
    _maxPanelsOpenedSpinBox->setMinimum(0);
    _maxPanelsOpenedSpinBox->setMaximum(99);
    _maxPanelsOpenedSpinBox->setToolTip( NATRON_NAMESPACE::convertFromPlainText(tr("Set the maximum of panels that can be opened at the same time "
                                                                           "in the properties bin pane. The special value of 0 indicates "
                                                                           "that an unlimited number of panels can be opened."),
                                                                        NATRON_NAMESPACE::WhiteSpaceNormal) );
    _maxPanelsOpenedSpinBox->setValue( appPTR->getCurrentSettings()->getMaxPanelsOpened() );
    QObject::connect( _maxPanelsOpenedSpinBox, SIGNAL(valueChanged(double)), _gui, SLOT(onMaxPanelsSpinBoxValueChanged(double)) );

    propertiesAreaButtonsLayout->addWidget(_maxPanelsOpenedSpinBox, 0, Qt::AlignVCenter);
    propertiesAreaButtonsLayout->addWidget(_clearAllPanelsButton, 0, Qt::AlignVCenter);
    propertiesAreaButtonsLayout->addWidget(_minimizeAllPanelsButtons, 0, Qt::AlignVCenter);
    propertiesAreaButtonsLayout->addStretch();

    mainPropertiesLayout->addWidget(propertiesAreaButtonsContainer);
    mainPropertiesLayout->addWidget(_propertiesScrollArea);

    _propertiesBin->setVisible(false);
    _gui->registerTab(_propertiesBin, _propertiesBin);
} // createPropertiesBinGui

void
GuiPrivate::createNodeGraphGui()
{
    QGraphicsScene* scene = new QGraphicsScene(_gui);

    // Panning moves the item every graph item descends from, so a BSP index would re-index the
    // whole graph on every pan step; NodeGraph::getGraphItemsMeetingViewportRect() serves hit tests.
    scene->setItemIndexMethod(QGraphicsScene::NoIndex);
    _nodeGraphArea = new NodeGraph(_gui, _appInstance.lock()->getProject(), scene, _gui);
    _nodeGraphArea->setScriptName(kNodeGraphObjectName);
    _nodeGraphArea->setLabel( tr("Node Graph").toStdString() );
    _nodeGraphArea->setVisible(false);
    _gui->registerTab(_nodeGraphArea, _nodeGraphArea);
}

void
GuiPrivate::createCurveEditorGui()
{
    _curveEditor = new CurveEditor(_gui, _appInstance.lock()->getTimeLine(), _gui);
    _curveEditor->setScriptName(kCurveEditorObjectName);
    _curveEditor->setLabel( tr("Curve Editor").toStdString() );
    _curveEditor->setVisible(false);
    _gui->registerTab(_curveEditor, _curveEditor);
}

void
GuiPrivate::createDopeSheetGui()
{
    _dopeSheetEditor = new DopeSheetEditor(_gui, _appInstance.lock()->getTimeLine(), _gui);
    _dopeSheetEditor->setScriptName(kDopeSheetEditorObjectName);
    _dopeSheetEditor->setLabel( tr("Dope Sheet").toStdString() );
    _dopeSheetEditor->setVisible(false);
    _gui->registerTab(_dopeSheetEditor, _dopeSheetEditor);
}

void
GuiPrivate::createScriptEditorGui()
{
    _scriptEditor = new ScriptEditor(_gui);
    _scriptEditor->setScriptName("scriptEditor");
    _scriptEditor->setLabel( tr("Script Editor").toStdString() );
    _scriptEditor->setVisible(false);
    _gui->registerTab(_scriptEditor, _scriptEditor);
}

void
GuiPrivate::createProgressPanelGui()
{
    _progressPanel = new ProgressPanel(_gui);
    _progressPanel->setScriptName("progress");
    _progressPanel->setLabel( tr("Progress").toStdString() );
    _progressPanel->setVisible(false);
    _gui->registerTab(_progressPanel, _progressPanel);
}

void
GuiPrivate::createSceneGraphPanelGui()
{
    _sceneGraphPanel = new SceneGraphPanel(_gui);
    _sceneGraphPanel->setScriptName("sceneGraph");
    _sceneGraphPanel->setLabel(tr("Scene Graph").toStdString());
    _sceneGraphPanel->setVisible(false);
    _gui->registerTab(_sceneGraphPanel, _sceneGraphPanel);
}

void
GuiPrivate::createPhotoLibraryPanelGui()
{
    _photoLibraryPanel = new PhotoLibraryPanel(_gui);
    _photoLibraryPanel->setScriptName("photoLibrary");
    _photoLibraryPanel->setLabel(tr("Stills Library").toStdString());
    _photoLibraryPanel->setVisible(false);
    _gui->registerTab(_photoLibraryPanel, _photoLibraryPanel);
}

void
GuiPrivate::createLiveSessionUsersPanelGui()
{
    _liveSessionPresence = new LiveSessionPresenceTracker(_gui);
    _liveSessionUsersPanel = new LiveSessionUsersPanel(_gui, _liveSessionPresence);
    _liveSessionUsersPanel->setScriptName("liveSessionUsersPanel");
    _liveSessionUsersPanel->setLabel(tr("Session Users").toStdString());
    _liveSessionUsersPanel->setVisible(false);
    _gui->registerTab(_liveSessionUsersPanel, _liveSessionUsersPanel);
}

void
GuiPrivate::createGeoSpreadsheetPanelGui()
{
    _geoSpreadsheetPanel = new GeoSpreadsheetPanel(_gui);
    _geoSpreadsheetPanel->setScriptName("geometrySpreadsheet");
    _geoSpreadsheetPanel->setLabel(tr("Geometry Spreadsheet").toStdString());
    _geoSpreadsheetPanel->setVisible(false);
    _gui->registerTab(_geoSpreadsheetPanel, _geoSpreadsheetPanel);
}

void
GuiPrivate::createAssetGalleryPanelGui()
{
    _assetGalleryPanel = new AssetGalleryPanel(_gui);
    _assetGalleryPanel->setScriptName("assetGallery");
    _assetGalleryPanel->setLabel(tr("Asset Gallery").toStdString());
    _assetGalleryPanel->setVisible(false);
    _gui->registerTab(_assetGalleryPanel, _assetGalleryPanel);
}

void
GuiPrivate::createRenderCataloguePanelGui()
{
    _renderCataloguePanel = new RenderCataloguePanel(_gui);
    _renderCataloguePanel->setScriptName("renderCatalogue");
    _renderCataloguePanel->setLabel(tr("Render Catalogue").toStdString());
    _renderCataloguePanel->setVisible(false);
    _gui->registerTab(_renderCataloguePanel, _renderCataloguePanel);
}

void
GuiPrivate::createMessagesPanelGui()
{
    _messagesPanel = new MessagesPanel(_gui);
    _messagesPanel->setScriptName("messages");
    _messagesPanel->setLabel(tr("Messages").toStdString());
    _messagesPanel->setVisible(false);
    _gui->registerTab(_messagesPanel, _messagesPanel);
}

TabWidget*
GuiPrivate::getOnly1NonFloatingPane(int & count) const
{
    assert( !_panesMutex.tryLock() );
    count = 0;
    if ( _panes.empty() ) {
        return NULL;
    }
    TabWidget* firstNonFloating = 0;
    for (std::list<TabWidget*>::const_iterator it = _panes.begin(); it != _panes.end(); ++it) {
        if ( !(*it)->isFloatingWindowChild() ) {
            if (!firstNonFloating) {
                firstNonFloating = *it;
            }
            ++count;
        }
    }
    ///there should always be at least 1 non floating window
    assert(firstNonFloating);

    return firstNonFloating;
}

NATRON_NAMESPACE_ANONYMOUS_ENTER

class AutoRaiseToolButton
    : public QToolButton
{
    Gui* _gui;
    bool _menuOpened;

public:

    AutoRaiseToolButton(Gui* gui,
                        QWidget* parent)
        : QToolButton(parent)
        , _gui(gui)
        , _menuOpened(false)
    {
        setMouseTracking(true);
        setFocusPolicy(Qt::StrongFocus);
    }

private:
    // QToolButton::setMenu adds the menu's action to the button, so every menu a toolbar button is
    // given, wherever it is built, arrives here.
    virtual void actionEvent(QActionEvent* e) OVERRIDE FINAL
    {
        if ((e->type() == QEvent::ActionAdded) && e->action()) {
            flowMenuIntoColumns(e->action()->menu());
        }
        QToolButton::actionEvent(e);
    }

    virtual void mousePressEvent(QMouseEvent* e) OVERRIDE FINAL
    {
        appPTR->setNodesMenuTarget(_gui, menu());
        _menuOpened = !_menuOpened;
        if (_menuOpened) {
            setFocus();
            _gui->setToolButtonMenuOpened(this);
        } else {
            _gui->setToolButtonMenuOpened(NULL);
        }
        QToolButton::mousePressEvent(e);
        appPTR->releaseNodesMenuTargetIfNotShown();
    }

    virtual void mouseReleaseEvent(QMouseEvent* e) OVERRIDE FINAL
    {
        _gui->setToolButtonMenuOpened(NULL);
        QToolButton::mouseReleaseEvent(e);
    }

    virtual void keyPressEvent(QKeyEvent* e) OVERRIDE FINAL
    {
        // Space and Select press the button, which pops an InstantPopup button's menu up.
        const bool mayOpenMenu = (e->key() == Qt::Key_Right) || (e->key() == Qt::Key_Space) || (e->key() == Qt::Key_Select);
        if (mayOpenMenu) {
            appPTR->setNodesMenuTarget(_gui, menu());
        }
        if (e->key() == Qt::Key_Right) {
            QMenu* m = menu();
            if (m) {
                QList<QAction*> actions = m->actions();
                if ( !actions.isEmpty() ) {
                    m->setActiveAction(actions[0]);
                }
            }
            showMenu();
        } else if (e->key() == Qt::Key_Left) {
            //This code won't work because the menu is active and modal
            //But at least it deactivate the focus tabbing when pressing the left key
            QMenu* m = menu();
            if ( m && m->isVisible() ) {
                m->hide();
            }
        } else {
            QToolButton::keyPressEvent(e);
        }
        if (mayOpenMenu) {
            appPTR->releaseNodesMenuTargetIfNotShown();
        }
    }

    virtual void enterEvent(QEnterEvent* e) OVERRIDE FINAL
    {
        AutoRaiseToolButton* btn = dynamic_cast<AutoRaiseToolButton*>( _gui->getToolButtonMenuOpened() );

        if ( btn && (btn != this) && btn->menu()->isActiveWindow() ) {
            btn->menu()->close();
            btn->_menuOpened = false;
            setFocus();
            _gui->setToolButtonMenuOpened(this);
            _menuOpened = true;
            appPTR->setNodesMenuTarget(_gui, menu());
            showMenu();
            appPTR->releaseNodesMenuTargetIfNotShown();
        }
        QToolButton::enterEvent(e);
    }
};

struct ToolbarModeDesc {
    ToolbarModeEnum mode;
    const char* name;
    // The nodes menu grouping whose submenus get the buttons, null for the Universal buttons.
    const char* grouping;
    // Further groupings the mode shows as one button each, after the grouping's own buttons.
    const char* extraGroupings[3];
    const char* lucideIcon;
    const char* shortcutID;
    const char* shortcutDescription;
};

const ToolbarModeDesc toolbarModes[] = {
    { eToolbarModeUniversal, "universal", nullptr, { nullptr, nullptr, nullptr }, "layout-grid", kShortcutIDActionGraphToolbarModeUniversal, kShortcutDescActionGraphToolbarModeUniversal },
    { eToolbarModeUSD, "usd", PLUGIN_GROUP_USD, { nullptr, nullptr, nullptr }, "box", kShortcutIDActionGraphToolbarModeUSD, kShortcutDescActionGraphToolbarModeUSD },
    { eToolbarModeGeometry, "geometry", PLUGIN_GROUP_GEOMETRY_ROOT, { PLUGIN_GROUP_VDB, PLUGIN_GROUP_PYRO, PLUGIN_GROUP_PARTICLES }, "shapes", kShortcutIDActionGraphToolbarModeGeometry, kShortcutDescActionGraphToolbarModeGeometry },
};

const ToolbarModeDesc&
toolbarModeDesc(ToolbarModeEnum mode)
{
    for (const ToolbarModeDesc& desc : toolbarModes) {
        if (desc.mode == mode) {
            return desc;
        }
    }

    return toolbarModes[0];
}

QIcon
toolbarModeIcon(ToolbarModeEnum mode)
{
    return ThemedIcon::icon(QString::fromUtf8(NATRON_ICONS_PATH "lucide/") + QString::fromUtf8(toolbarModeDesc(mode).lucideIcon) + QString::fromUtf8(".svg"),
                            TO_DPIX(NATRON_TOOL_BUTTON_ICON_SIZE));
}

// The nodes menu escapes '&' in titles so QMenu does not take it for a mnemonic marker.
QString
plainMenuTitle(const QMenu* menu)
{
    QString title = menu->title();

    title.replace(QString::fromUtf8("&&"), QString::fromUtf8("&"));

    return title;
}

NATRON_NAMESPACE_ANONYMOUS_EXIT

std::string
Gui::toolbarModeName(ToolbarModeEnum mode)
{
    return toolbarModeDesc(mode).name;
}

bool
Gui::toolbarModeFromName(const std::string& name,
                         ToolbarModeEnum* mode)
{
    for (const ToolbarModeDesc& desc : toolbarModes) {
        if (name == desc.name) {
            *mode = desc.mode;

            return true;
        }
    }

    return false;
}

void
GuiPrivate::createToolbarModeButton()
{
    _toolbarMode = eToolbarModeUniversal;

    QToolButton* button = new AutoRaiseToolButton(_gui, _toolBox);
    button->setObjectName(QString::fromUtf8("toolbarModeButton"));
    button->setFixedSize(TO_DPIX(NATRON_TOOL_BUTTON_SIZE), TO_DPIY(NATRON_TOOL_BUTTON_SIZE));
    button->setPopupMode(QToolButton::InstantPopup);

    QMenu* menu = new Menu(button);
    QActionGroup* group = new QActionGroup(menu);
    group->setExclusive(true);
    Gui* gui = _gui;
    for (const ToolbarModeDesc& desc : toolbarModes) {
        ActionWithShortcut* action = new ActionWithShortcut(kShortcutGroupNodegraph, desc.shortcutID, desc.shortcutDescription, menu);
        action->setIcon(toolbarModeIcon(desc.mode));
        action->setCheckable(true);
        action->setData((int)desc.mode);
        group->addAction(action);
        menu->addAction(action);
        // The menu is only a widget of the window while it pops up; the shortcut must work without it.
        _gui->addAction(action);
        const ToolbarModeEnum mode = desc.mode;
        QObject::connect(action, &QAction::triggered, _gui, [gui, mode]() {
            gui->setToolbarMode(mode);
        });
        _toolbarModeActions.push_back(action);
    }
    _networkModeAction = new QAction(menu);
    _networkModeAction->setCheckable(true);
    _networkModeAction->setVisible(false);
    group->addAction(_networkModeAction);
    menu->addAction(_networkModeAction);
    button->setMenu(menu);

    _toolBox->addWidget(button);
    _toolBox->addSeparator();
    _toolbarModeButton = button;
    refreshToolbarModeButton();
}

void
GuiPrivate::refreshToolbarModeButton()
{
    if (!_toolbarModeButton) {
        return;
    }
    if (_networkModeAction) {
        _networkModeAction->setVisible(!_networkModeLabel.isEmpty());
    }
    // Inside a network the toolbox lists its node types whatever the saved mode, which comes back
    // on leaving it.
    if (!_networkModeLabel.isEmpty() && _networkModeAction) {
        const QString text = tr("Toolbar Mode: %1").arg(_networkModeLabel);
        _networkModeAction->setText(text);
        _networkModeAction->setIcon(_networkModeIcon);
        _networkModeAction->setChecked(true);
        _toolbarModeButton->setIcon(_networkModeIcon);
        _toolbarModeButton->setToolTip(NATRON_NAMESPACE::convertFromPlainText(text, NATRON_NAMESPACE::WhiteSpaceNormal));

        return;
    }
    // The saved mode stays checked so that it comes back once its category has submenus.
    _toolbarModeButton->setIcon(toolbarModeIcon(_toolbarModeFallback ? eToolbarModeUniversal : _toolbarMode));
    for (QAction* action : _toolbarModeActions) {
        const bool current = action->data().toInt() == (int)_toolbarMode;
        action->setChecked(current);
        if (current) {
            QString text = action->text();
            if (_toolbarModeFallback) {
                text += tr(" (no submenus, showing every category)");
            }
            _toolbarModeButton->setToolTip(NATRON_NAMESPACE::convertFromPlainText(text, NATRON_NAMESPACE::WhiteSpaceNormal));
        }
    }
}

bool
GuiPrivate::addToolbarModeToolButtons(QMenu* nodesMenu)
{
    const ToolbarModeDesc& desc = toolbarModeDesc(_toolbarMode);
    if (!desc.grouping) {
        return false;
    }
    const QString grouping = QString::fromUtf8(desc.grouping);
    QAction* category = nullptr;
    bool anyGrouping = false;
    for (QAction* action : nodesMenu->actions()) {
        if (!action->menu() || !action->property(kNodesMenuPropPluginOwned).toBool()) {
            continue;
        }
        anyGrouping = true;
        if (action->property(kNodesMenuPropGrouping).toString() == grouping) {
            category = action;
        }
    }
    std::vector<QAction*> submenus, leaves;
    if (category) {
        for (QAction* action : category->menu()->actions()) {
            if (action->isSeparator()) {
                continue;
            }
            (action->menu() ? submenus : leaves).push_back(action);
        }
    }
    if (submenus.empty()) {
        // Before the plug-ins are loaded the nodes menu has no grouping yet: nothing is missing.
        if (anyGrouping) {
            _toolbarModeFallback = true;
            if (_toolbarModeFallbackWarned.insert(_toolbarMode).second) {
                appPTR->writeToErrorLog_mt_safe(tr("Toolbar Mode"), QDateTime::currentDateTime(),
                                                tr("The %1 node category has no submenus, so the left toolbar shows every category.").arg(grouping));
            }
        }

        return false;
    }

    const QIcon categoryIcon = category->property(kNodesMenuPropToolButtonIcon).value<QIcon>();
    for (QAction* action : submenus) {
        QIcon icon = action->menu()->icon();
        if (icon.isNull()) {
            icon = categoryIcon;
        }
        QToolButton* button = addToolButton(icon, plainMenuTitle(action->menu()));
        button->setMenu(action->menu());
    }
    if (!leaves.empty()) {
        QToolButton* button = addToolButton(categoryIcon, tr("Other"));
        QMenu* menu = new Menu(button);
        for (QAction* leaf : leaves) {
            menu->addAction(leaf);
        }
        button->setMenu(menu);
    }
    for (const char* extra : desc.extraGroupings) {
        if (!extra) {
            continue;
        }
        for (QAction* action : nodesMenu->actions()) {
            if (action->menu() && action->property(kNodesMenuPropPluginOwned).toBool()
                && action->property(kNodesMenuPropGrouping).toString() == QString::fromUtf8(extra)) {
                addToolButton(action);
                break;
            }
        }
    }

    return true;
}

void
GuiPrivate::addToolButton(QAction* groupingMenuAction)
{
    QToolButton* button = addToolButton(groupingMenuAction->property(kNodesMenuPropToolButtonIcon).value<QIcon>(),
                                        groupingMenuAction->property(kNodesMenuPropGrouping).toString());
    button->setMenu(groupingMenuAction->menu());
}

QToolButton*
GuiPrivate::addToolButton(const QIcon& icon,
                          const QString& label)
{
    QToolButton* button = new AutoRaiseToolButton(_gui, _toolBox);

    //button->setArrowType(Qt::NoArrow); // has no effect (arrow is still displayed)
    //button->setToolButtonStyle(Qt::ToolButtonIconOnly); // has no effect (arrow is still displayed)
    button->setIcon(icon);

    const QSize toolButtonSize( TO_DPIX(NATRON_TOOL_BUTTON_SIZE), TO_DPIY(NATRON_TOOL_BUTTON_SIZE) );
    button->setFixedSize(toolButtonSize);
    button->setPopupMode(QToolButton::InstantPopup);
    button->setToolTip(NATRON_NAMESPACE::convertFromPlainText(label.trimmed(), NATRON_NAMESPACE::WhiteSpaceNormal));
    _nodesToolBoxActions.push_back(_toolBox->addWidget(button));

    return button;
}

NATRON_NAMESPACE_ANONYMOUS_ENTER

QStringList
networkActionTargets(const QAction* action)
{
    return action->property(kNodesMenuPropNetworkTargets).toString().split(QLatin1Char(','), Qt::SkipEmptyParts);
}

bool
actionTextLessThan(const QAction* a,
                   const QAction* b)
{
    return a->text().compare(b->text(), Qt::CaseInsensitive) < 0;
}

// An action of the toolbox's own menu that triggers source, the nodes menu's, which creates the
// node where any other nodes menu action would.
void
addForwardingAction(QMenu* menu,
                    QAction* source)
{
    QAction* action = menu->addAction(source->icon(), source->text());

    action->setToolTip(source->toolTip());
    action->setProperty(kNodesMenuPropPluginID, source->property(kNodesMenuPropPluginID));
    QObject::connect(action, &QAction::triggered, source, &QAction::trigger);
}

void
collectNetworkActions(QMenu* menu,
                      std::vector<QAction*>* found)
{
    for (QAction* action : menu->actions()) {
        if (QMenu* submenu = action->menu()) {
            collectNetworkActions(submenu, found);
        } else if (!action->property(kNodesMenuPropPluginID).toString().isEmpty()) {
            found->push_back(action);
        }
    }
}

// The nodes menu's action creating pluginID and the top-level grouping action it is under.
QAction*
findNodesMenuAction(QMenu* menu,
                    const QString& pluginID,
                    QAction** topLevel)
{
    for (QAction* action : menu->actions()) {
        QAction* found = nullptr;
        if (QMenu* submenu = action->menu()) {
            found = findNodesMenuAction(submenu, pluginID, topLevel);
            if (found) {
                *topLevel = action;
            }
        } else if (action->property(kNodesMenuPropPluginID).toString() == pluginID) {
            found = action;
        }
        if (found) {
            return found;
        }
    }

    return nullptr;
}

// A swatch in the colour of the stripe the headers of target's nodes carry.
QIcon
networkTargetIcon(const std::string& target)
{
    QColor color(Qt::gray);
    PortColor stripe;
    if (networkTargetColor(target, &stripe)) {
        color = QColor(stripe.r, stripe.g, stripe.b);
    }
    const int size = TO_DPIX(NATRON_TOOL_BUTTON_ICON_SIZE);
    QPixmap pixmap(size, size);
    pixmap.fill(Qt::transparent);
    {
        QPainter painter(&pixmap);
        painter.setRenderHint(QPainter::Antialiasing);
        const double radius = size / 6.;
        QPainterPath path;
        path.addRoundedRect(QRectF(1., 1., size - 2., size - 2.), radius, radius);
        painter.fillPath(path, color);
    }

    return QIcon(pixmap);
}

// The actions by category, each sorted by text; the node types with none are under the empty one.
std::map<QString, std::vector<QAction*>>
networkActionsByCategory(const std::vector<QAction*>& actions)
{
    std::map<QString, std::vector<QAction*>> byCategory;
    for (QAction* action : actions) {
        byCategory[action->property(kNodesMenuPropNetworkCategory).toString()].push_back(action);
    }
    for (std::pair<const QString, std::vector<QAction*>>& entry : byCategory) {
        std::sort(entry.second.begin(), entry.second.end(), actionTextLessThan);
    }

    return byCategory;
}

// A category of target's node types with an icon of its own; null for none.
const char*
networkCategoryIconPath(const std::string& target,
                        const QString& category)
{
    static const struct
    {
        const char* target;
        const char* category;
        const char* iconPath;
    } kCategoryIcons[] = {
        { kCurveNetTarget, "Combine", NATRON_ICONS_PATH "natron/curve-combine.svg" },
        { kCurveNetTarget, "Export", NATRON_ICONS_PATH "natron/curve-export.svg" },
        { kCurveNetTarget, "Filters", NATRON_ICONS_PATH "natron/curve-filters.svg" },
        { kCurveNetTarget, "Generators", NATRON_ICONS_PATH "natron/curve-generators.svg" },
        { kCurveNetTarget, "Kernels", NATRON_ICONS_PATH "natron/curve-kernels.svg" },
        { kCurveNetTarget, "Timing", NATRON_ICONS_PATH "natron/curve-timing.svg" },
        { kKernelTarget, "Arithmetic", NATRON_ICONS_PATH "natron/kernel-arithmetic.svg" },
        { kKernelTarget, "Constant", NATRON_ICONS_PATH "natron/kernel-constant.svg" },
        { kKernelTarget, "Context", NATRON_ICONS_PATH "natron/kernel-context.svg" },
        { kKernelTarget, "Logic", NATRON_ICONS_PATH "natron/kernel-logic.svg" },
        { kKernelTarget, "Matrix", NATRON_ICONS_PATH "lucide/table.svg" },
        { kKernelTarget, "Noise", NATRON_ICONS_PATH "natron/kernel-noise.svg" },
        { kKernelTarget, "Structure", NATRON_ICONS_PATH "natron/loop.svg" },
        { kKernelTarget, "Trigonometry", NATRON_ICONS_PATH "natron/kernel-trigonometry.svg" },
        { kKernelTarget, "Vector", NATRON_ICONS_PATH "natron/kernel-vector.svg" },
    };

    for (const auto& entry : kCategoryIcons) {
        if ((target == entry.target) && (category == QLatin1String(entry.category))) {
            return entry.iconPath;
        }
    }

    return nullptr;
}

// One submenu per category, in alphabetical order, then the node types with none.
QMenu*
networkTargetMenu(QWidget* parent,
                  const QString& target,
                  const std::vector<QAction*>& actions)
{
    const std::map<QString, std::vector<QAction*>> byCategory = networkActionsByCategory(actions);
    QMenu* menu = new Menu(parent);
    menu->menuAction()->setProperty(kNodesMenuPropNetworkTargets, target);
    for (const std::pair<const QString, std::vector<QAction*>>& entry : byCategory) {
        if (entry.first.isEmpty()) {
            continue;
        }
        QMenu* submenu = new Menu(entry.first, menu);
        submenu->menuAction()->setProperty(kNodesMenuPropGrouping, entry.first);
        menu->addMenu(submenu);
        for (QAction* action : entry.second) {
            addForwardingAction(submenu, action);
        }
    }
    const std::map<QString, std::vector<QAction*>>::const_iterator uncategorised = byCategory.find(QString());
    if (uncategorised != byCategory.end()) {
        for (QAction* action : uncategorised->second) {
            addForwardingAction(menu, action);
        }
    }

    return menu;
}

NATRON_NAMESPACE_ANONYMOUS_EXIT

void
GuiPrivate::addNetworkToolButtons(const std::vector<std::string>& targets,
                                  const std::optional<std::vector<std::string>>& pluginIds,
                                  bool withInputNode)
{
    std::vector<QAction*> actions;
    if (QMenu* networkMenu = appPTR->getNetworkNodesMenu()) {
        collectNetworkActions(networkMenu, &actions);
    }
    if (pluginIds) {
        const auto refused = [&pluginIds](QAction* action) {
            const std::string pluginID = action->property(kNodesMenuPropPluginID).toString().toStdString();

            return std::find(pluginIds->begin(), pluginIds->end(), pluginID) == pluginIds->end();
        };
        actions.erase(std::remove_if(actions.begin(), actions.end(), refused), actions.end());
    }
    std::vector<std::string> listed = targets;
    // A builder without targets takes the node types of every target, as its Tab menu lists.
    if (listed.empty()) {
        for (QAction* action : actions) {
            for (const QString& target : networkActionTargets(action)) {
                if (std::find(listed.begin(), listed.end(), target.toStdString()) == listed.end()) {
                    listed.push_back(target.toStdString());
                }
            }
        }
    }
    // A Parameter feeds every renderer's network, so it is offered once, beside Input, rather
    // than under each target's button.
    const QString parameterID = QString::fromUtf8(PLUGINID_NATRON_SHADERPARAMETER);
    QAction* parameter = nullptr;
    for (const std::string& target : listed) {
        const QString name = QString::fromStdString(target);
        std::vector<QAction*> ofTarget;
        for (QAction* action : actions) {
            if (!networkActionTargets(action).contains(name)) {
                continue;
            }
            if (action->property(kNodesMenuPropPluginID).toString() == parameterID) {
                parameter = action;
            } else {
                ofTarget.push_back(action);
            }
        }
        if (ofTarget.empty()) {
            continue;
        }
        if (listed.size() > 1) {
            QToolButton* button = addToolButton(networkTargetIcon(target), QString::fromStdString(networkTargetLabel(target)));
            button->setMenu(networkTargetMenu(button, name, ofTarget));
            continue;
        }
        // With one target there is no target to pick, so its categories take the buttons.
        for (const std::pair<const QString, std::vector<QAction*>>& entry : networkActionsByCategory(ofTarget)) {
            const char* iconPath = entry.first.isEmpty() ? nullptr : networkCategoryIconPath(target, entry.first);
            const QIcon icon = iconPath ? ThemedIcon::icon(QString::fromUtf8(iconPath), TO_DPIX(NATRON_TOOL_BUTTON_ICON_SIZE))
                                        : networkTargetIcon(target);
            const QString label = entry.first.isEmpty() ? QString::fromStdString(networkTargetLabel(target)) : entry.first;
            QToolButton* button = addToolButton(icon, label);
            QMenu* menu = new Menu(button);
            menu->menuAction()->setProperty(kNodesMenuPropNetworkTargets, name);
            menu->menuAction()->setProperty(kNodesMenuPropGrouping, entry.first);
            for (QAction* action : entry.second) {
                addForwardingAction(menu, action);
            }
            button->setMenu(menu);
        }
    }
    QStringList labels;
    for (const std::string& target : listed) {
        labels.push_back(QString::fromStdString(networkTargetLabel(target)));
    }
    _networkModeLabel = labels.isEmpty() ? tr("Network") : labels.join(QString::fromUtf8(", "));
    _networkModeIcon = networkTargetIcon(listed.empty() ? std::string() : listed.front());

    QAction* topLevel = nullptr;
    std::vector<QAction*> utilities;
    if (QMenu* nodesMenu = appPTR->getNodesMenu()) {
        for (const char* pluginID : { PLUGINID_NATRON_BACKDROP, PLUGINID_NATRON_DOT, PLUGINID_NATRON_INPUT }) {
            if (!withInputNode && (std::string(pluginID) == PLUGINID_NATRON_INPUT)) {
                continue;
            }
            QAction* utilityTopLevel = nullptr;
            if (QAction* utility = findNodesMenuAction(nodesMenu, QString::fromUtf8(pluginID), &utilityTopLevel)) {
                utilities.push_back(utility);
                if (!topLevel) {
                    topLevel = utilityTopLevel;
                }
            }
        }
    }
    if (parameter) {
        utilities.push_back(parameter);
    }
    if (utilities.empty()) {
        return;
    }
    QToolButton* button = topLevel ? addToolButton(topLevel->property(kNodesMenuPropToolButtonIcon).value<QIcon>(),
                                                   topLevel->property(kNodesMenuPropGrouping).toString())
                                   : addToolButton(utilities.front()->icon(), utilities.front()->text());
    QMenu* menu = new Menu(button);
    for (QAction* utility : utilities) {
        addForwardingAction(menu, utility);
    }
    button->setMenu(menu);
}

std::string
GuiPrivate::nodesToolBoxContext(std::vector<std::string>* targets,
                                std::optional<std::vector<std::string>>* pluginIds,
                                bool* withInputNode) const
{
    NodeGraph* graph = _lastFocusedGraph ? _lastFocusedGraph : _nodeGraphArea;
    const std::optional<TabMenuBridge::NetworkFilter> filter = TabMenuBridge::networkFilterOf(graph);

    targets->clear();
    pluginIds->reset();
    *withInputNode = true;
    if (!filter) {
        return std::string();
    }
    *targets = filter->targets;
    *pluginIds = filter->pluginIds;
    *withInputNode = filter->withInputNode;
    std::string context = "network:";
    for (const std::string& target : *targets) {
        context += target + ",";
    }
    if (filter->pluginIds) {
        context += "types:";
        for (const std::string& pluginId : *filter->pluginIds) {
            context += pluginId + ",";
        }
    }

    return context;
}

void
GuiPrivate::refreshNodesToolBoxContext()
{
    std::vector<std::string> targets;
    std::optional<std::vector<std::string>> pluginIds;
    bool withInputNode = true;
    if (nodesToolBoxContext(&targets, &pluginIds, &withInputNode) != _nodesToolBoxContext) {
        rebuildNodesToolBox();
    }
}

void
GuiPrivate::rebuildNodesToolBox()
{
    if (!_toolBox) {
        return;
    }
    _toolButtonMenuOpened = 0;
    // The toolbar releases a removed action's widget, and the action it made for that widget
    // deletes the widget with it. A rebuild can be requested from inside a button's own popup,
    // hence the deferred deletion.
    for (std::size_t i = 0; i < _nodesToolBoxActions.size(); ++i) {
        _toolBox->removeAction(_nodesToolBoxActions[i]);
        _nodesToolBoxActions[i]->deleteLater();
    }
    _nodesToolBoxActions.clear();

    std::vector<std::string> targets;
    std::optional<std::vector<std::string>> pluginIds;
    bool withInputNode = true;
    _nodesToolBoxContext = nodesToolBoxContext(&targets, &pluginIds, &withInputNode);
    _toolbarModeFallback = false;
    _networkModeLabel.clear();
    _networkModeIcon = QIcon();
    if (!_nodesToolBoxContext.empty()) {
        addNetworkToolButtons(targets, pluginIds, withInputNode);
        refreshToolbarModeButton();

        return;
    }
    QMenu* nodesMenu = appPTR->getNodesMenu();
    if (!nodesMenu) {
        refreshToolbarModeButton();

        return;
    }
    const bool modeShown = addToolbarModeToolButtons(nodesMenu);
    refreshToolbarModeButton();
    if (modeShown) {
        return;
    }
    QList<QAction*> actions = nodesMenu->actions();
    for (int i = 0; i < actions.size(); ++i) {
        if (actions[i]->menu() && actions[i]->property(kNodesMenuPropPluginOwned).toBool()) {
            addToolButton(actions[i]);
        }
    }
}

bool
GuiPrivate::checkProjectLockAndWarn(const QString& projectPath,
                                    const QString& projectName)
{
    ProjectPtr project = _appInstance.lock()->getProject();
    QString author;
    QString lockCreationDate;
    QString lockHost;
    qint64 lockPID;

    if ( project->getLockFileInfos(projectPath, projectName, &author, &lockCreationDate, &lockHost, &lockPID) ) {
        qint64 curPid = (qint64)QCoreApplication::applicationPid();
        if (lockPID != curPid) {
            QString appFilePath = QCoreApplication::applicationFilePath();
            if ( ProcInfo::checkIfProcessIsRunning(appFilePath.toStdString().c_str(), lockPID) ) {
                StandardButtonEnum rep = Dialogs::questionDialog( tr("Project").toStdString(),
                                                                  tr("This project may be open in another instance of Natron "
                                                                     "running on %1 as process ID %2, "
                                                                     "and was opened by %3 on %4.\nContinue anyway?").arg(lockHost,
                                                                                                                          QString::number(lockPID),
                                                                                                                          author,
                                                                                                                          lockCreationDate).toStdString(),
                                                                  false,
                                                                  StandardButtons(eStandardButtonYes | eStandardButtonNo) );
                if (rep == eStandardButtonYes) {
                    return true;
                } else {
                    return false;
                }
            }
        }
    }

    return true;
}

void
GuiPrivate::restoreGuiGeometry()
{
    QSettings settings( QString::fromUtf8(NATRON_ORGANIZATION_NAME), QString::fromUtf8(NATRON_APPLICATION_NAME) );

    settings.beginGroup( QString::fromUtf8("MainWindow") );

    if ( settings.contains( QString::fromUtf8("pos") ) ) {
        QPoint pos = settings.value( QString::fromUtf8("pos") ).toPoint();
        _gui->move(pos);
    }
    if ( settings.contains( QString::fromUtf8("size") ) ) {
        QSize size = settings.value( QString::fromUtf8("size") ).toSize();
        _gui->resize(size);
    } else {
        ///No window size serialized, give some appropriate default value according to the screen size
        QScreen* desktop = QGuiApplication::primaryScreen();
        QRect screen = desktop->availableGeometry();
        _gui->resize( (int)( 0.93 * screen.width() ), (int)( 0.93 * screen.height() ) ); // leave some space
    }
    if ( settings.contains( QString::fromUtf8("maximized")) ) {
        bool maximized = settings.value( QString::fromUtf8("maximized") ).toBool();
        if (maximized) {
            _gui->showMaximized();
        }
    }
    if ( settings.contains( QString::fromUtf8("fullScreen") ) ) {
        bool fs = settings.value( QString::fromUtf8("fullScreen") ).toBool();
        if (fs) {
            _gui->toggleFullScreen();
        }
    }

    if ( settings.contains( QString::fromUtf8("ToolbarHidden") ) ) {
        leftToolBarDisplayedOnHoverOnly = settings.value( QString::fromUtf8("ToolbarHidden") ).toBool();
    }

    settings.endGroup();

    if ( settings.contains( QString::fromUtf8("LastOpenProjectDialogPath") ) ) {
        _lastLoadProjectOpenedDir = settings.value( QString::fromUtf8("LastOpenProjectDialogPath") ).toString();
        QDir d(_lastLoadProjectOpenedDir);
        if ( !d.exists() ) {
            _lastLoadProjectOpenedDir.clear();
        }
    }
    if ( settings.contains( QString::fromUtf8("LastSaveProjectDialogPath") ) ) {
        _lastSaveProjectOpenedDir = settings.value( QString::fromUtf8("LastSaveProjectDialogPath") ).toString();
        QDir d(_lastSaveProjectOpenedDir);
        if ( !d.exists() ) {
            _lastSaveProjectOpenedDir.clear();
        }
    }
    if ( settings.contains( QString::fromUtf8("LastLoadSequenceDialogPath") ) ) {
        _lastLoadSequenceOpenedDir = settings.value( QString::fromUtf8("LastLoadSequenceDialogPath") ).toString();
        QDir d(_lastLoadSequenceOpenedDir);
        if ( !d.exists() ) {
            _lastLoadSequenceOpenedDir.clear();
        }
    }
    if ( settings.contains( QString::fromUtf8("LastSaveSequenceDialogPath") ) ) {
        _lastSaveSequenceOpenedDir = settings.value( QString::fromUtf8("LastSaveSequenceDialogPath") ).toString();
        QDir d(_lastSaveSequenceOpenedDir);
        if ( !d.exists() ) {
            _lastSaveSequenceOpenedDir.clear();
        }
    }
    if ( settings.contains( QString::fromUtf8("LastPluginDir") ) ) {
        _lastPluginDir = settings.value( QString::fromUtf8("LastPluginDir") ).toString();
    }

#ifdef __NATRON_WIN32__
    if ( settings.contains( QString::fromUtf8("ApplicationConsoleVisible") ) ) {
        bool visible = settings.value( QString::fromUtf8("ApplicationConsoleVisible") ).toBool();
        _gui->setApplicationConsoleActionVisible(visible);
    } else {
        _gui->setApplicationConsoleActionVisible(false);
    }
#endif
} // GuiPrivate::restoreGuiGeometry

void
GuiPrivate::saveGuiGeometry()
{
    QSettings settings( QString::fromUtf8(NATRON_ORGANIZATION_NAME), QString::fromUtf8(NATRON_APPLICATION_NAME) );

    settings.beginGroup( QString::fromUtf8("MainWindow") );
    settings.setValue( QString::fromUtf8("pos"), _gui->pos() );
    settings.setValue( QString::fromUtf8("size"), _gui->size() );
    settings.setValue( QString::fromUtf8("fullScreen"), _gui->isFullScreen() );
    settings.setValue( QString::fromUtf8("maximized"), _gui->isMaximized() );
    settings.setValue( QString::fromUtf8("ToolbarHidden"), leftToolBarDisplayedOnHoverOnly);
    settings.endGroup();

    settings.setValue(QString::fromUtf8("LastOpenProjectDialogPath"), _lastLoadProjectOpenedDir);
    settings.setValue(QString::fromUtf8("LastSaveProjectDialogPath"), _lastSaveProjectOpenedDir);
    settings.setValue(QString::fromUtf8("LastLoadSequenceDialogPath"), _lastLoadSequenceOpenedDir);
    settings.setValue(QString::fromUtf8("LastSaveSequenceDialogPath"), _lastSaveSequenceOpenedDir);
    settings.setValue(QString::fromUtf8("LastPluginDir"), _lastPluginDir);
#ifdef __NATRON_WIN32__
    settings.setValue(QString::fromUtf8("ApplicationConsoleVisible"), applicationConsoleVisible);
#endif
}

QAction*
GuiPrivate::findActionRecursive(int i,
                                QWidget* widget,
                                const QStringList & grouping)
{
    assert( i < grouping.size() );
    QList<QAction*> actions = widget->actions();
    for (QList<QAction*>::iterator it = actions.begin(); it != actions.end(); ++it) {
        if ( (*it)->text() == grouping[i] ) {
            if (i == grouping.size() - 1) {
                return *it;
            } else {
                QMenu* menu = (*it)->menu();
                if (menu) {
                    return findActionRecursive(i + 1, menu, grouping);
                } else {
                    ///Error: specified the name of an already existing action
                    return 0;
                }
            }
        }
    }
    ///Create the entry
    if (i < grouping.size() - 1) {
        Menu* menu = new Menu(widget);
        menu->setTitle(grouping[i]);
        QMenu* isMenu = dynamic_cast<QMenu*>(widget);
        QMenuBar* isMenuBar = dynamic_cast<QMenuBar*>(widget);
        if (isMenu) {
            isMenu->addAction( menu->menuAction() );
        } else if (isMenuBar) {
            isMenuBar->addAction( menu->menuAction() );
        }

        return findActionRecursive(i + 1, menu, grouping);
    } else {
        ActionWithShortcut* action = new ActionWithShortcut(kShortcutGroupGlobal, grouping[i].toStdString(), grouping[i].toStdString(), widget);
        QObject::connect( action, SIGNAL(triggered()), _gui, SLOT(onUserCommandTriggered()) );
        QMenu* isMenu = dynamic_cast<QMenu*>(widget);
        if (isMenu) {
            isMenu->addAction(action);
        }

        return action;
    }

    return 0;
}

NATRON_NAMESPACE_EXIT
