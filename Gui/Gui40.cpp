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

#include <cassert>
#include <algorithm> // min, max
#include <map>
#include <limits>
#include <list>
#include <utility>
#include <stdexcept>

#include <QDebug>
#include <QDir>
#include <QFileInfo>
#include <QSettings>

#include <QScreen>

#include <QAction>
#include <QApplication> // qApp

#include <filesystem>

#include "Engine/CLArgs.h"
#include "Engine/CreateNodeArgs.h"
#include "Engine/Image.h"
#include "Engine/Lut.h" // floatToInt
#include "Engine/Node.h"
#include "Engine/OutputEffectInstance.h"
#include "Engine/Photo/PhotoTakes.h"
#include "Engine/ProcessHandler.h"
#include "Engine/Project.h"
#include "Engine/Settings.h"
#include "Engine/ViewIdx.h"
#include "Engine/ViewerInstance.h"

#include "Gui/AboutWindow.h"
#include "Gui/ActionShortcuts.h"
#include "Gui/FloatingWidget.h"
#include "Gui/GuiAppInstance.h"
#include "Gui/GuiApplicationManager.h" // appPTR
#include "Gui/GuiPrivate.h"
#include "Gui/LiveSessionPresenceTracker.h"
#include "Gui/MessagesPanel.h"
#include "Gui/NodeGraph.h"
#include "Gui/NodeGui.h"
#include "Gui/NodeSettingsPanel.h"
#include "Gui/PhotoLibraryPanel.h"
#include "Gui/ProgressPanel.h"
#include "Gui/ProjectGui.h"
#include "Gui/PropertiesBinWrapper.h"
#include "Gui/RenderCataloguePanel.h"
#include "Gui/RenderDialog.h"
#include "Gui/RenderStatsDialog.h"
#include "Gui/ScriptEditor.h"
#include "Gui/Splitter.h"
#include "Gui/TabWidget.h"
#include "Gui/UndoHistory.h"
#include "Gui/ViewerGL.h"
#include "Gui/ViewerTab.h"

NATRON_NAMESPACE_ENTER


void
Gui::refreshAllPreviews()
{
    getApp()->getProject()->refreshPreviews();
}

void
Gui::forceRefreshAllPreviews()
{
    getApp()->getProject()->forceRefreshPreviews();
}

void
Gui::startDragPanel(PanelWidget* panel)
{
    assert(!_imp->_currentlyDraggedPanel);
    _imp->_currentlyDraggedPanel = panel;
    if (panel) {
        _imp->_currentlyDraggedPanelInitialSize = panel->getWidget()->size();
    }
}

PanelWidget*
Gui::stopDragPanel(QSize* initialSize)
{
    assert(_imp->_currentlyDraggedPanel);
    PanelWidget* ret = _imp->_currentlyDraggedPanel;
    _imp->_currentlyDraggedPanel = 0;
    *initialSize = _imp->_currentlyDraggedPanelInitialSize;

    return ret;
}

void
Gui::showAbout()
{
    _imp->_aboutWindow->show();
    _imp->_aboutWindow->raise();
    _imp->_aboutWindow->activateWindow();
    ignore_result( _imp->_aboutWindow->exec() );
}

void
Gui::openRecentFile()
{
    QAction *action = qobject_cast<QAction *>( sender() );

    if (action) {
        AppInstancePtr appInstance = openProjectInternal(action->data().toString().toStdString(), true);
        Q_UNUSED(appInstance);
    }
}

void
Gui::updateRecentFileActions()
{
    // if there are two files with the same filename, give the dirname too
    QStringList files;
    QStringList fileNames;
    QStringList dirNames;
    std::map<QString,QStringList> allDirNames;

    {
        QSettings settings;
        QStringList allfiles = settings.value( QString::fromUtf8("recentFileList") ).toStringList();
        int numFiles = allfiles.size();
        int iTotal = 0;

        for (int i = 0; i < numFiles && iTotal < NATRON_MAX_RECENT_FILES; ++i) {
            QFileInfo fi(allfiles[i]);
            if ( fi.exists() ) {
                files.push_back(allfiles[i]);
                fileNames.push_back(fi.fileName());
                QString dirName = fi.dir().canonicalPath();
                dirNames.push_back(dirName);
                allDirNames[fi.fileName()] << dirName;
                ++iTotal;
            }
        }
    }

    assert(files.size() <= qsizetype(NATRON_MAX_RECENT_FILES));
    assert(files.size() == fileNames.size());
    assert(dirNames.size() == fileNames.size());
    int numRecentFiles = std::min(qsizetype(fileNames.size()), qsizetype(NATRON_MAX_RECENT_FILES));

    // the dirname can be the same too. for each fileName with count > 1, collect the indices of the identical filenames. if dirname and directory up-level is the same for at least two files, raise the directory level up until the two dirnames are different
    for (std::map<QString,QStringList>::const_iterator it = allDirNames.begin(); it != allDirNames.end(); ++it) {
        // dirs contains the list of dirs for that dirname
        const QStringList& dirs = it->second;
        if (dirs.size() > 1) {
            // split each dir, and find the common part of all dirs.
            std::vector<QStringList> dirParts(dirs.size());
            for (int i = 0; i < dirs.size(); ++i) {
                dirParts[i] = QDir::toNativeSeparators(dirs.at(i)).split(QDir::separator(), Qt::SkipEmptyParts);
            }
            qsizetype minComps = dirParts[0].size();
            for (int i = 1; i < dirs.size(); ++i) {
                minComps = std::min(minComps, qsizetype(dirParts[i].size()));
            }
            // count the number of elements to remove
            int commonComps = 0;
            for (int i = 0; i < minComps; ++i) {
                bool compIsCommon = true;
                for (int j = 1; j < dirs.size(); ++j) {
                    if (dirParts[j].at(i) != dirParts[0].at(i)) {
                        compIsCommon = false;
                        break;
                    }
                }
                if (compIsCommon) {
                    commonComps = i + 1;
                } else {
                    break;
                }
            }
            if (commonComps > 0) {
            // remove the n first element to each dirName corresponding to this filename, and recompose
                for (int i = 0; i < numRecentFiles; ++i) {
                    if (fileNames[i] == it->first) {
                        dirNames[i] = QStringList(QDir::toNativeSeparators(dirNames.at(i)).split(QDir::separator(), Qt::SkipEmptyParts).mid(commonComps)).join(QDir::separator());
                    }
                }
            }
        }
    }

    for (int i = 0; i < numRecentFiles; ++i) {
        QString text;
        if (allDirNames[fileNames[i]].size() > 1) {
            text = QString::fromUtf8("%1 - %2").arg(fileNames[i]).arg(dirNames[i]);
        } else {
            text = fileNames[i];
        }
        _imp->actionsOpenRecentFile[i]->setText(text);
        _imp->actionsOpenRecentFile[i]->setData(files[i]);
        _imp->actionsOpenRecentFile[i]->setVisible(true);
    }
    for (int j = numRecentFiles; j < NATRON_MAX_RECENT_FILES; ++j) {
        _imp->actionsOpenRecentFile[j]->setVisible(false);
    }
}

QPixmap
Gui::screenShot(QWidget* w)
{
    return QApplication::primaryScreen()->grabWindow( w->winId() );
}

void
Gui::onProjectNameChanged(const QString & filePath,
                          bool modified)
{
    // handles window title and appearance formatting
    // http://doc.qt.io/qt-4.8/qwidget.html#windowModified-prop
    setWindowModified(modified);
    // http://doc.qt.io/qt-4.8/qwidget.html#windowFilePath-prop
    setWindowFilePath(filePath.isEmpty() ? QString::fromUtf8(NATRON_PROJECT_UNTITLED) : filePath);
    updateTakeUi();
}

void
Gui::updateTakeUi()
{
    if (!_imp->actionVersionUpTake || !_imp->actionSaveAsTake) {
        return;
    }
    TakeName take;
    const AppInstancePtr app = getApp();
    const bool isTake = app && app->getCurrentTake(&take);
    _imp->actionVersionUpTake->setVisible(isTake);
    _imp->actionVersionUpTake->setEnabled(isTake);
    _imp->actionSaveAsTake->setVisible(isTake);
    _imp->actionSaveAsTake->setEnabled(isTake);
    if (!isTake) {
        setWindowTitle(QString());
        return;
    }
    const QString image = QString::fromStdString(std::filesystem::path(take.imagePath).filename().string());
    const QString takeLabel = take.take.empty() ? tr("main") : QString::fromStdString(take.take);
    setWindowTitle(QString::fromUtf8("%1 - %2 - v%3[*]").arg(image).arg(takeLabel).arg(take.version, 3, 10, QLatin1Char('0')));
}

void
Gui::setColorPickersColor(double r,
                          double g,
                          double b,
                          double a)
{
    assert(_imp->_projectGui);
    _imp->_projectGui->setPickersColor(r, g, b, a);
}

void
Gui::registerNewColorPicker(KnobColorPtr knob)
{
    assert(_imp->_projectGui);
    const std::list<ViewerTab*> &viewers = getViewersList();
    for (std::list<ViewerTab*>::const_iterator it = viewers.begin(); it != viewers.end(); ++it) {
        if ( !(*it)->isPickerEnabled() ) {
            (*it)->setPickerEnabled(true);
        }
    }
    _imp->_projectGui->registerNewColorPicker(knob);
}

void
Gui::removeColorPicker(KnobColorPtr knob)
{
    assert(_imp->_projectGui);
    _imp->_projectGui->removeColorPicker(knob);
}

void
Gui::clearColorPickers()
{
    assert(_imp->_projectGui);
    _imp->_projectGui->clearColorPickers();
}

void
Gui::registerNewPositionPicker(KnobDoublePtr knob)
{
    assert(_imp->_projectGui);
    const std::list<ViewerTab*>& viewers = getViewersList();
    for (std::list<ViewerTab*>::const_iterator it = viewers.begin(); it != viewers.end(); ++it) {
        if (!(*it)->isPickerEnabled()) {
            (*it)->setPickerEnabled(true);
        }
    }
    _imp->_projectGui->registerNewPositionPicker(knob);
}

void
Gui::removePositionPicker(KnobDoublePtr knob)
{
    assert(_imp->_projectGui);
    _imp->_projectGui->removePositionPicker(knob);
}

void
Gui::setPositionPickersPosition(double x,
                                double y)
{
    assert(_imp->_projectGui);
    _imp->_projectGui->setPickersPosition(x, y);
}

bool
Gui::hasPickers() const
{
    assert(_imp->_projectGui);

    return _imp->_projectGui->hasPickers();
}

void
Gui::updateViewersViewsMenu(const std::vector<std::string>& viewNames)
{
    QMutexLocker l(&_imp->_viewerTabsMutex);

    for (std::list<ViewerTab*>::iterator it = _imp->_viewerTabs.begin(); it != _imp->_viewerTabs.end(); ++it) {
        (*it)->updateViewsMenu(viewNames);
    }
}

void
Gui::setViewersCurrentView(ViewIdx view)
{
    QMutexLocker l(&_imp->_viewerTabsMutex);

    for (std::list<ViewerTab*>::iterator it = _imp->_viewerTabs.begin(); it != _imp->_viewerTabs.end(); ++it) {
        (*it)->setCurrentView(view);
    }
}

const std::list<ViewerTab*> &
Gui::getViewersList() const
{
    return _imp->_viewerTabs;
}

std::list<ViewerTab*>
Gui::getViewersList_mt_safe() const
{
    QMutexLocker l(&_imp->_viewerTabsMutex);

    return _imp->_viewerTabs;
}

void
Gui::setMasterSyncViewer(ViewerTab* master)
{
    QMutexLocker l(&_imp->_viewerTabsMutex);

    _imp->_masterSyncViewer = master;
}

ViewerTab*
Gui::getMasterSyncViewer() const
{
    QMutexLocker l(&_imp->_viewerTabsMutex);

    return _imp->_masterSyncViewer;
}

void
Gui::activateViewerTab(ViewerInstance* viewer)
{
    OpenGLViewerI* viewport = viewer->getUiContext();

    {
        QMutexLocker l(&_imp->_viewerTabsMutex);
        for (std::list<ViewerTab*>::iterator it = _imp->_viewerTabs.begin(); it != _imp->_viewerTabs.end(); ++it) {
            if ( (*it)->getViewer() == viewport ) {
                TabWidget* viewerAnchor = getAnchor();
                assert(viewerAnchor);
                viewerAnchor->appendTab(*it, *it);
                (*it)->show();
            }
        }
    }
    Q_EMIT viewersChanged();
}

void
Gui::deactivateViewerTab(ViewerInstance* viewer)
{
    OpenGLViewerI* viewport = viewer->getUiContext();
    ViewerTab* v = 0;
    {
        QMutexLocker l(&_imp->_viewerTabsMutex);
        for (std::list<ViewerTab*>::iterator it = _imp->_viewerTabs.begin(); it != _imp->_viewerTabs.end(); ++it) {
            if ( (*it)->getViewer() == viewport ) {
                v = *it;
                break;
            }
        }

        if ( v && (v == _imp->_masterSyncViewer) ) {
            _imp->_masterSyncViewer = 0;
        }
    }

    if (v) {
        removeViewerTab(v, true, false);
    }
}

ViewerTab*
Gui::getViewerTabForInstance(ViewerInstance* node) const
{
    QMutexLocker l(&_imp->_viewerTabsMutex);

    for (std::list<ViewerTab*>::const_iterator it = _imp->_viewerTabs.begin(); it != _imp->_viewerTabs.end(); ++it) {
        if ( (*it)->getInternalNode() == node ) {
            return *it;
        }
    }

    return NULL;
}

const NodesGuiList &
Gui::getVisibleNodes() const
{
    return _imp->_nodeGraphArea->getAllActiveNodes();
}

NodesGuiList
Gui::getVisibleNodes_mt_safe() const
{
    return _imp->_nodeGraphArea->getAllActiveNodes_mt_safe();
}

void
Gui::deselectAllNodes() const
{
    _imp->_nodeGraphArea->deselect();
}

void
Gui::setNextViewerAnchor(TabWidget* where)
{
    _imp->_nextViewerTabPlace = where;
}

GuiAppInstancePtr
Gui::getApp() const
{
    return _imp->_appInstance.lock();
}

const std::list<TabWidget*> &
Gui::getPanes() const
{
    return _imp->_panes;
}

std::list<TabWidget*>
Gui::getPanes_mt_safe() const
{
    QMutexLocker l(&_imp->_panesMutex);

    return _imp->_panes;
}

int
Gui::getPanesCount() const
{
    QMutexLocker l(&_imp->_panesMutex);

    return (int)_imp->_panes.size();
}

QString
Gui::getAvailablePaneName(const QString & baseName) const
{
    QString name = baseName;
    QMutexLocker l(&_imp->_panesMutex);
    int baseNumber = _imp->_panes.size();

    if ( name.isEmpty() ) {
        name.append( QString::fromUtf8("pane") );
        name.append( QString::number(baseNumber) );
    }

    for (;; ) {
        bool foundName = false;
        for (std::list<TabWidget*>::const_iterator it = _imp->_panes.begin(); it != _imp->_panes.end(); ++it) {
            if ( (*it)->objectName_mt_safe() == name ) {
                foundName = true;
                break;
            }
        }
        if (foundName) {
            ++baseNumber;
            name = QString::fromUtf8("pane%1").arg(baseNumber);
        } else {
            break;
        }
    }

    return name;
}

void
Gui::setDraftRenderEnabled(bool b)
{
    bool changed;
    {
        QMutexLocker k(&_imp->_isInDraftModeMutex);

        changed = _imp->_isInDraftMode != b;
        _imp->_isInDraftMode = b;
    }
    // Some callers re-enable draft on every move of a drag, which must not forget what the drag edits.
    if (changed) {
        if (const GuiAppInstancePtr app = getApp()) {
            app->clearDraftEdits();
        }
    }
    if (!b) {
        refreshAllTimeEvaluationParams(false);
    }
}

bool
Gui::isDraftRenderEnabled() const
{
    QMutexLocker k(&_imp->_isInDraftModeMutex);

    return _imp->_isInDraftMode;
}

bool
Gui::isDraggingPanel() const
{
    return _imp->_currentlyDraggedPanel != NULL;
}

NodeGraph*
Gui::getNodeGraph() const
{
    if (!_imp) {
        return nullptr;
    }
    return _imp->_nodeGraphArea;
}

CurveEditor*
Gui::getCurveEditor() const
{
    return _imp->_curveEditor;
}

DopeSheetEditor *
Gui::getDopeSheetEditor() const
{
    return _imp->_dopeSheetEditor;
}

ScriptEditor*
Gui::getScriptEditor() const
{
    return _imp->_scriptEditor;
}

ProgressPanel*
Gui::getProgressPanel() const
{
    return _imp->_progressPanel;
}

SceneGraphPanel*
Gui::getSceneGraphPanel() const
{
    return _imp->_sceneGraphPanel;
}

PhotoLibraryPanel*
Gui::getPhotoLibraryPanel() const
{
    return _imp->_photoLibraryPanel;
}

void
Gui::ensurePhotoLibraryVisible()
{
    TabWidget* pane = _imp->_photoLibraryPanel->getParentPane();

    if (!pane) {
        // The loupe drives the Viewer, so the grid goes beside it: the node graph's pane first, then
        // any pane without a Viewer, and the Viewer's own pane only when it is the sole pane.
        std::list<TabWidget*> viewerPanes;
        {
            QMutexLocker l(&_imp->_viewerTabsMutex);
            for (ViewerTab* viewer : _imp->_viewerTabs) {
                if (viewer->getParentPane()) {
                    viewerPanes.push_back(viewer->getParentPane());
                }
            }
        }
        const auto holdsViewer = [&viewerPanes](TabWidget* candidate) {
            return std::find(viewerPanes.begin(), viewerPanes.end(), candidate) != viewerPanes.end();
        };
        if (_imp->_nodeGraphArea) {
            pane = _imp->_nodeGraphArea->getParentPane();
        }
        if (!pane) {
            QMutexLocker k(&_imp->_panesMutex);
            for (TabWidget* candidate : _imp->_panes) {
                if (!holdsViewer(candidate)) {
                    pane = candidate;
                    break;
                }
            }
            if (!pane && !_imp->_panes.empty()) {
                pane = viewerPanes.empty() ? _imp->_panes.front() : viewerPanes.front();
            }
        }
        if (!pane) {
            return;
        }
        TabWidget::moveTab(_imp->_photoLibraryPanel, _imp->_photoLibraryPanel, pane);
    }
    pane->setCurrentWidget(_imp->_photoLibraryPanel);
}

LiveSessionUsersPanel*
Gui::getLiveSessionUsersPanel() const
{
    return _imp->_liveSessionUsersPanel;
}

LiveSessionPresenceTracker*
Gui::getLiveSessionPresenceTracker() const
{
    return _imp->_liveSessionPresence;
}

void
Gui::notifyLocalPresenceChanged()
{
    if (_imp && _imp->_liveSessionPresence) {
        _imp->_liveSessionPresence->scheduleLocalUpdate();
    }
}

GeoSpreadsheetPanel*
Gui::getGeoSpreadsheetPanel() const
{
    return _imp->_geoSpreadsheetPanel;
}

AssetGalleryPanel*
Gui::getAssetGalleryPanel() const
{
    return _imp->_assetGalleryPanel;
}

RenderCataloguePanel*
Gui::getRenderCataloguePanel() const
{
    return _imp->_renderCataloguePanel;
}

void
Gui::toggleRenderCatalogueView(ViewerTab* tab)
{
    if (_imp->_renderCataloguePanel) {
        _imp->_renderCataloguePanel->toggleViewer(tab);

        return;
    }
    if (!tab) {
        tab = getActiveViewer();
    }
    ViewerInstance* viewer = tab ? tab->getInternalNode() : nullptr;
    if (viewer && !viewer->getSideSnapshot(0).empty()) {
        tab->showLiveInput(0);
    }
}

MessagesPanel*
Gui::getMessagesPanel() const
{
    return _imp->_messagesPanel;
}

PropertiesBinWrapper*
Gui::getPropertiesBin() const
{
    return _imp->_propertiesBin;
}

namespace {
TabWidget*
findParentTabWidget(QWidget* w)
{
    for (QWidget* p = w->parentWidget(); p; p = p->parentWidget()) {
        TabWidget* tab = dynamic_cast<TabWidget*>(p);
        if (tab) {
            return tab;
        }
    }

    return nullptr;
}
}

Gui::PropertiesPaneStateEnum
Gui::getPropertiesPaneState() const
{
    PropertiesBinWrapper* bin = _imp->_propertiesBin;
    if (!bin) {
        return eNotInLayout;
    }
    TabWidget* tab = findParentTabWidget(bin);
    if (!tab) {
        return eNotInLayout;
    }

    return tab->currentWidget() == bin ? eShown : eHiddenTab;
}

static FloatingWidget*
showFloatingWindowOf(TabWidget* pane)
{
    for (QWidget* p = pane->parentWidget(); p; p = p->parentWidget()) {
        FloatingWidget* floating = dynamic_cast<FloatingWidget*>(p);
        if (floating) {
            if (floating->isMinimized()) {
                floating->showNormal();
            } else {
                floating->show();
            }
            floating->raise();

            return floating;
        }
    }

    return 0;
}

void
Gui::revealPropertiesPane()
{
    PropertiesBinWrapper* bin = _imp->_propertiesBin;
    if (!bin) {
        return;
    }
    TabWidget* tab = findParentTabWidget(bin);
    if (!tab) {
        return;
    }
    tab->setCurrentWidget(bin);
    if (FloatingWidget* floating = showFloatingWindowOf(tab)) {
        floating->activateWindow();
    }
}

QVBoxLayout*
Gui::getPropertiesLayout() const
{
    return _imp->_layoutPropertiesBin;
}

void
Gui::appendTabToDefaultViewerPane(PanelWidget* tab,
                                  ScriptObject* obj)
{
    TabWidget* viewerAnchor = getAnchor();

    assert(viewerAnchor);
    viewerAnchor->appendTab(tab, obj);
}

QWidget*
Gui::getCentralWidget() const
{
    std::list<QWidget*> children;

    _imp->_leftRightSplitter->getChildren_mt_safe(children);
    if (children.size() != 2) {
        ///something is wrong
        return NULL;
    }
    for (std::list<QWidget*>::iterator it = children.begin(); it != children.end(); ++it) {
        if (*it == _imp->_toolBox) {
            continue;
        }

        return *it;
    }

    return NULL;
}

const RegisteredTabs &
Gui::getRegisteredTabs() const
{
    return _imp->_registeredTabs;
}

void
Gui::debugImage(const Image* image,
                const RectI& roi,
                const QString & filename )
{
    if (image->getBitDepth() != eImageBitDepthFloat) {
        qDebug() << "Debug image only works on float images.";

        return;
    }
    RectI renderWindow;
    RectI bounds = image->getBounds();
    if ( roi.isNull() ) {
        renderWindow = bounds;
    } else {
        renderWindow = roi.intersect(bounds);
        if ( renderWindow.isNull() ) {
            qDebug() << "The RoI does not intersect the bounds of the image.";

            return;
        }
    }
    QImage output(renderWindow.width(), renderWindow.height(), QImage::Format_ARGB32);
    ProjectColorManagementPtr colorManagement;
    {
        AppInstancePtr app = appPTR->getTopLevelInstance();
        ProjectPtr project = app ? app->getProject() : ProjectPtr();
        if (project) {
            colorManagement = project->getColorManagement();
        }
    }
    Image::ReadAccess acc = image->getReadRights();
    const float* from = (const float*)acc.pixelAt( renderWindow.left(), renderWindow.bottom() );
    assert(from);
    int srcNComps = (int)image->getComponentsCount();
    int srcRowElements = srcNComps * bounds.width();

    for ( int y = renderWindow.height() - 1; y >= 0; --y,
          from += ( srcRowElements - srcNComps * renderWindow.width() ) ) {
        QRgb* dstPixels = (QRgb*)output.scanLine(y);
        assert(dstPixels);

        for (int x = 0; x < renderWindow.width(); ++x, from += srcNComps, ++dstPixels) {
            float r, g, b, a;
            switch (srcNComps) {
            case 1:
                r = g = b = *from;
                a = 1;
                break;
            case 2:
                r = *from;
                g = *(from + 1);
                b = 0;
                a = 1;
                break;
            case 3:
                r = *from;
                g = *(from + 1);
                b = *(from + 2);
                a = 1;
                break;
            case 4:
                r = *from;
                g = *(from + 1);
                b = *(from + 2);
                a = *(from + 3);
                break;
            default:
                assert(false);

                return;
            }
            if (colorManagement) {
                colorManagement->workingToColorPicking(&r, &g, &b);
            }
            *dstPixels = qRgba(U8(Color::floatToInt<256>(r)),
                               U8(Color::floatToInt<256>(g)),
                               U8(Color::floatToInt<256>(b)),
                               U8(a * 255));
        }
    }

    U64 hashKey = image->getHashKey();
    QString hashKeyStr = QString::number(hashKey);
    QString realFileName = filename.isEmpty() ? QString( hashKeyStr + QString::fromUtf8(".png") ) : filename;
#ifdef DEBUG
    qDebug() << "Writing image: " << realFileName;
    renderWindow.debug();
#endif
    output.save(realFileName);
} // Gui::debugImage

void
Gui::updateLastSequenceOpenedPath(const QString & path)
{
    _imp->_lastLoadSequenceOpenedDir = path;
}

void
Gui::updateLastSequenceSavedPath(const QString & path)
{
    _imp->_lastSaveSequenceOpenedDir = path;
}

void
Gui::updateLastSavedProjectPath(const QString & project)
{
    _imp->_lastSaveProjectOpenedDir = project;
}

void
Gui::updateLastOpenedProjectPath(const QString & project)
{
    _imp->_lastLoadProjectOpenedDir = project;
}

void
Gui::onRenderStarted(const QString & sequenceName,
                     int firstFrame,
                     int lastFrame,
                     int frameStep,
                     bool canPause,
                     OutputEffectInstance* writer,
                     const ProcessHandlerPtr & process)
{
    assert( QThread::currentThread() == qApp->thread() );
    _imp->_progressPanel->startTask(writer->getNode(), firstFrame, lastFrame, frameStep, canPause, true, sequenceName, process);
}

void
Gui::onRenderRestarted(OutputEffectInstance* writer,
                       const ProcessHandlerPtr & process)
{
    assert( QThread::currentThread() == qApp->thread() );
    _imp->_progressPanel->onTaskRestarted(writer->getNode(), process);
}

void
Gui::ensureScriptEditorVisible()
{
    // Ensure that the script editor is visible
    TabWidget* pane = _imp->_scriptEditor->getParentPane();

    if (pane != 0) {
        pane->setCurrentWidget(_imp->_scriptEditor);
    } else {
        pane = _imp->_nodeGraphArea->getParentPane();
        if (!pane) {
            std::list<TabWidget*> tabs;
            {
                QMutexLocker k(&_imp->_panesMutex);
                tabs = _imp->_panes;
            }
            if ( tabs.empty() ) {
                return;
            }
            pane = tabs.front();
        }
        assert(pane);
        pane->moveScriptEditorHere();
    }
}

PanelWidget*
Gui::ensureProgressPanelVisible()
{
    TabWidget* pane = _imp->_progressPanel->getParentPane();

    if (pane != 0) {
        PanelWidget* ret = pane->currentWidget();
        pane->setCurrentWidget(_imp->_progressPanel);
        return ret;
    } else {
        pane = _imp->_nodeGraphArea->getParentPane();
        if (!pane) {
            std::list<TabWidget*> tabs;
            {
                QMutexLocker k(&_imp->_panesMutex);
                tabs = _imp->_panes;
            }
            if ( tabs.empty() ) {
                return 0;
            }
            pane = tabs.front();
        }
        assert(pane);
        PanelWidget* ret = pane->currentWidget();
        pane->moveProgressPanelHere();
        return ret;
    }
}

void
Gui::showMessagesPanel()
{
    MessagesPanel* panel = _imp->_messagesPanel;
    if (!panel) {
        return;
    }
    TabWidget* pane = panel->getParentPane();
    if (pane) {
        pane->setCurrentWidget(panel);
        showFloatingWindowOf(pane);

        return;
    }
    pane = _imp->_nodeGraphArea->getParentPane();
    if (!pane) {
        std::list<TabWidget*> tabs;
        {
            QMutexLocker k(&_imp->_panesMutex);
            tabs = _imp->_panes;
        }
        if (tabs.empty()) {
            return;
        }
        pane = tabs.front();
    }
    pane->moveMessagesPanelHere();
}

void
Gui::onNodeNameChanged(const QString & /*name*/)
{
    Node* node = qobject_cast<Node*>( sender() );

    if (!node) {
        return;
    }
    ViewerInstance* isViewer = node->isEffectViewer();
    if (isViewer) {
        Q_EMIT viewersChanged();
    }
}

void
Gui::renderAllWriters()
{
    std::list<OutputEffectInstance*> projectWriters;
    getApp()->getProject()->getWriters(&projectWriters);

    std::list<NodePtr> writers;
    for (std::list<OutputEffectInstance*>::const_iterator it = projectWriters.begin(); it != projectWriters.end(); ++it) {
        if (!*it) {
            continue;
        }
        NodePtr node = (*it)->getNode();
        if (!node || node->isNodeDisabledAtAllTimes()) {
            continue;
        }
        writers.push_back(node);
    }

    if (writers.empty()) {
        Notifications::warning(tr("Render").toStdString(), tr("Project file is missing a writer node. This project cannot render anything.").toStdString());

        return;
    }

    showRenderDialog(this, writers);
}

void
Gui::renderSelectedNode()
{
    NodeGraph* graph = getLastSelectedGraph();

    if (!graph) {
        return;
    }

    NodesGuiList selectedNodes = graph->getSelectedNodes();

    if ( selectedNodes.empty() ) {
        Notifications::warning(tr("Render").toStdString(), tr("You must select a node to render first!").toStdString());

        return;
    }
    std::list<NodePtr> writers;
    NodePtr createdWriter;
    for (NodesGuiList::const_iterator it = selectedNodes.begin();
         it != selectedNodes.end(); ++it) {
        NodePtr internalNode = (*it)->getNode();
        if (!internalNode) {
            continue;
        }
        EffectInstancePtr effect = internalNode->getEffectInstance();
        if (!effect) {
            continue;
        }
        if ( effect->isWriter() ) {
            if (!effect->areKnobsFrozen()) {
                ///if the node is a writer, just use it to render!
                writers.push_back(internalNode);
            }
        } else {
            if (selectedNodes.size() == 1) {
                /// create a node and connect it to the node and use it to render
                NodeGraph* graph = selectedNodes.front()->getDagGui();
                CreateNodeArgs args(PLUGINID_NATRON_WRITE, graph->getGroup());
                args.setProperty<bool>(kCreateNodeArgsPropAddUndoRedoCommand, false);
                args.setProperty<bool>(kCreateNodeArgsPropSettingsOpened, false);
                args.setProperty<bool>(kCreateNodeArgsPropAutoConnect, false);
                NodePtr writer = getApp()->createWriterFor(internalNode, args);
                if (writer) {
                    writers.push_back(writer);
                    createdWriter = writer;
                }
            }
        }
    }
    // The dialog lists each writer's own name, file and frame range, so the Write node has to
    // exist before it opens; one made only for this render goes away again if it is cancelled.
    if (!showRenderDialog(this, writers) && createdWriter) {
        createdWriter->destroyNode(false, false);
    }
} // Gui::renderSelectedNode

void
Gui::setRenderStatsEnabled(bool enabled)
{
    {
        QMutexLocker k(&_imp->areRenderStatsEnabledMutex);
        _imp->areRenderStatsEnabled = enabled;
    }
    _imp->enableRenderStats->setChecked(enabled);
}

bool
Gui::areRenderStatsEnabled() const
{
    QMutexLocker k(&_imp->areRenderStatsEnabledMutex);

    return _imp->areRenderStatsEnabled;
}

RenderStatsDialog*
Gui::getRenderStatsDialog() const
{
    return _imp->statsDialog;
}

RenderStatsDialog*
Gui::getOrCreateRenderStatsDialog()
{
    if (_imp->statsDialog) {
        return _imp->statsDialog;
    }
    _imp->statsDialog = new RenderStatsDialog(this);

    return _imp->statsDialog;
}

void
Gui::onEnableRenderStatsActionTriggered()
{
    assert( QThread::currentThread() == qApp->thread() );

    bool checked = _imp->enableRenderStats->isChecked();
    setRenderStatsEnabled(checked);
    if (!checked) {
        if (_imp->statsDialog) {
            _imp->statsDialog->hide();
        }
    } else {
        if (!_imp->statsDialog) {
            _imp->statsDialog = new RenderStatsDialog(this);
        }
        _imp->statsDialog->show();
    }
}

void
Gui::onToggleInteractiveActionTriggered()
{
    assert(QThread::currentThread() == qApp->thread());
    appPTR->getCurrentSettings()->setRenderOnEditingFinishedOnly(!_imp->actionToggleInteractive->isChecked());
}

void
Gui::syncInteractiveActionWithSettings()
{
    if (_imp->actionToggleInteractive) {
        _imp->actionToggleInteractive->setChecked(!appPTR->getCurrentSettings()->getRenderOnEditingFinishedOnly());
    }
}

void
Gui::onTimelineTimeAboutToChange()
{
    assert( QThread::currentThread() == qApp->thread() );
    const std::list<ViewerTab*>& viewers = getViewersList();
    for (std::list<ViewerTab*>::const_iterator it = viewers.begin(); it != viewers.end(); ++it) {
        RenderEnginePtr engine = (*it)->getInternalNode()->getRenderEngine();
        engine->abortRenderingAutoRestart();
    }
}

void
Gui::renderViewersAndRefreshKnobsAfterTimelineTimeChange(SequenceTime time,
                                                         int reason)
{
    TimeLine* timeline = qobject_cast<TimeLine*>( sender() );

    if ( timeline != getApp()->getTimeLine().get() ) {
        return;
    }

    assert(QThread::currentThread() == qApp->thread());
    AppInstancePtr app = appPTR->getTopLevelInstance();
    ProjectPtr project = app ? app->getProject() : ProjectPtr();
    bool isPlayback = reason == eTimelineChangeReasonPlaybackSeek;

    ///Refresh all visible knobs at the current time
    if ( !getApp()->isGuiFrozen() ) {
        for (std::list<DockablePanel*>::const_iterator it = _imp->openedPanels.begin(); it != _imp->openedPanels.end(); ++it) {
            NodeSettingsPanel* nodePanel = dynamic_cast<NodeSettingsPanel*>(*it);
            if (nodePanel) {
                NodePtr node = nodePanel->getNode()->getNode();
                node->getEffectInstance()->refreshAfterTimeChange(isPlayback, time);

                NodesList children;
                node->getChildrenMultiInstance(&children);
                for (NodesList::iterator it2 = children.begin(); it2 != children.end(); ++it2) {
                    (*it2)->getEffectInstance()->refreshAfterTimeChange(isPlayback, time);
                }
            }
        }

        // The node graph shows every node's stream warnings, panel open or not. Not during
        // playback: it would derive each frame's metadata for nodes the viewer does not render.
        if (!isPlayback) {
            NodesList nodes;
            getApp()->getProject()->getNodes_recursive(nodes, true);
            for (NodesList::const_iterator it = nodes.begin(); it != nodes.end(); ++it) {
                if ((*it)->isNodeCreated()) {
                    (*it)->getEffectInstance()->refreshCurrentFrameMetadata(time, false);
                }
            }
        }

        // The project settings panel is not a node's: its variables, the only project knobs that
        // animate, are refreshed whether or not it is open.
        getApp()->getProject()->refreshVariablesAfterTimeChange(isPlayback, time);
    }

    // Before the viewers render: a cached frame renders nothing, so it would never retire the
    // missing-channel error of the frame just left.
    {
        NodesList owners;
        Node::getNodesOwningChannelSelectorMessage(&owners);
        if (!owners.empty()) {
            // The error stays while any displayed view still lacks the channel.
            std::list<ViewIdx> views;
            const std::list<ViewerTab*>& viewerTabs = getViewersList();
            for (std::list<ViewerTab*>::const_iterator it = viewerTabs.begin(); it != viewerTabs.end(); ++it) {
                const ViewIdx view = (*it)->getInternalNode()->getViewerCurrentView();
                bool listed = false;
                for (std::list<ViewIdx>::const_iterator v = views.begin(); v != views.end(); ++v) {
                    if (v->value() == view.value()) {
                        listed = true;
                        break;
                    }
                }
                if (!listed) {
                    views.push_back(view);
                }
            }
            if (views.empty()) {
                for (int i = 0; i < project->getProjectViewsCount(); ++i) {
                    views.push_back(ViewIdx(i));
                }
            }
            if (views.empty()) {
                views.push_back(ViewIdx(0));
            }
            AppInstancePtr app = getApp();
            for (NodesList::iterator it = owners.begin(); it != owners.end(); ++it) {
                if (((*it)->getApp() == app) && (*it)->isActivated()) {
                    (*it)->refreshChannelSelectorMessageAtTime(time, views);
                }
            }
        }
    }

    ViewerInstance* leadViewer = getApp()->getLastViewerUsingTimeline();
    const std::list<ViewerTab*>& viewers = getViewersList();
    ///Syncrhronize viewers
    for (std::list<ViewerTab*>::const_iterator it = viewers.begin(); it != viewers.end(); ++it) {
        if ( ( (*it)->getInternalNode() == leadViewer ) && isPlayback ) {
            continue;
        }
        if ( (*it)->getInternalNode()->isDoingPartialUpdates() ) {
            //When tracking, we handle rendering separately
            continue;
        }
        (*it)->getInternalNode()->renderCurrentFrame(!isPlayback);
    }
} // Gui::renderViewersAndRefreshKnobsAfterTimelineTimeChange

NATRON_NAMESPACE_EXIT
