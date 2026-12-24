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

#ifndef Gui_ApplicationManagerPrivate_h
#define Gui_ApplicationManagerPrivate_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <list>
#include <map>
#include <string>

CLANG_DIAG_OFF(deprecated)
CLANG_DIAG_OFF(uninitialized)
#include <QCursor>
#include <QFutureWatcher>
#include <QMenu>
#include <QPointer>
#include <QString>
#include <QTimer>
#include <vector>
CLANG_DIAG_ON(deprecated)
CLANG_DIAG_ON(uninitialized)

#include "Engine/Variant.h"
#include "Engine/CLArgs.h"
#include "Engine/EngineFwd.h"

#include "Gui/ActionShortcuts.h" // AppShortcuts
#include "Gui/GuiApplicationManager.h" // PythonUserCommand
#include "Gui/GuiFwd.h"
#include "Gui/NodeClipBoard.h"
#include "Gui/PreviewThread.h"
#include "Gui/StallMonitor.h"

NATRON_NAMESPACE_ENTER

struct KnobsClipBoard
{
    KnobClipBoardType type;
    int dimension;
    KnobIPtr serialization;
};

struct GuiApplicationManagerPrivate
{
    GuiApplicationManager* _publicInterface;
    std::list<PluginGroupNodePtr> _topLevelToolButtons;
    QMenu* nodesMenu;
    QMenu* networkNodesMenu;
    QPointer<Gui> nodesMenuTarget;
    QPointer<QMenu> nodesMenuPopup;
    bool nodesMenuPopupShown;
    quint64 nodesMenuTargetGeneration;
    // The actions hidden for a network builder's graph while its popup is open.
    std::vector<QPointer<QAction>> nodesMenuHidden;
    GuiApplicationManager::NodesMenuArgsDecorator nodesMenuArgsDecorator;
    std::unique_ptr<KnobsClipBoard> _knobsClipBoard;
    std::unique_ptr<KnobGuiFactory> _knobGuiFactory;
    QCursor _colorPickerCursor, _linkToCursor, _linkMultCursor;
    SplashScreen* _splashScreen;

    ///We store here the file open request that was made on startup but that
    ///we couldn't handle at that time
    QString _openFileRequest;
    AppShortcuts _actionShortcuts;
    QString _fontFamily;
    int _fontSize;
    NodeClipBoard _nodeCB;
    std::list<PythonUserCommand> pythonCommands;

    ///Used temporarily to store startup args while we load fonts
    CLArgs startupArgs;
    bool glContextRefused = false;
    // A termination signal asked to quit; set once, main thread only.
    bool terminationRequested = false;
    // continueTermination() is closing projects, whose close can pump events that would re-enter it.
    bool terminationRunning = false;
    bool terminationRetryScheduled = false;
    std::shared_ptr<QFutureWatcher<void> > fontconfigUpdateWatcher;
    QTimer updateSplashscreenTimer;
    QTimer themeReloadTimer;
    int fontconfigMessageDots;
    PreviewThread previewRenderThread;
    int dpiX, dpiY;
    std::unique_ptr<DocumentationManager> documentation;
    std::unique_ptr<StallMonitor> stallMonitor;

    GuiApplicationManagerPrivate(GuiApplicationManager* publicInterface);

    void createColorPickerCursor();

    void createLinkToCursor();

    void createLinkMultCursor();

    void removePluginToolButtonInternal(const PluginGroupNodePtr& n, const QStringList& grouping);
    void removePluginToolButton(const QStringList& grouping);

    void addStandardKeybind(const std::string & grouping, const std::string & id,
                            const std::string & description, QKeySequence::StandardKey key,
                            const Qt::KeyboardModifiers & fallbackmodifiers, Qt::Key fallbacksymbol);

    void addKeybind(const std::string & grouping, const std::string & id,
                    const std::string & description,
                    const Qt::KeyboardModifiers & modifiers, Qt::Key symbol);

    void addKeybind(const std::string & grouping, const std::string & id,
                    const std::string & description,
                    const Qt::KeyboardModifiers & modifiers, Qt::Key symbol,
                    const Qt::KeyboardModifiers & modifiersMask);

    void addKeybind(const std::string & grouping, const std::string & id,
                    const std::string & description,
                    const Qt::KeyboardModifiers & modifiers1, Qt::Key symbol1,
                    const Qt::KeyboardModifiers & modifiers2, Qt::Key symbol2);

    void addKeybindInternal(const QString & grouping, const QString & id,
                            const QString & description,
                            const std::list<Qt::KeyboardModifiers>& modifiersList,
                            const std::list<Qt::Key>& symbolsList,
                            const Qt::KeyboardModifiers& modifiersMask);

    void removeKeybind(const QString& grouping, const QString& id);

    void addMouseShortcut(const std::string & grouping, const std::string & id,
                          const std::string & description,
                          const Qt::KeyboardModifiers & modifiers, Qt::MouseButton button);

    // An editable mouse action of the 3D viewer, bound to the given preset's bindings.
    void addViewer3DMouseShortcut(const std::string& id, const std::string& description,
                                  MouseGestureEnum gesture, int preset);

    PluginGroupNodePtr  findPluginToolButtonInternal(const std::list<PluginGroupNodePtr>& children,
                                                                     const PluginGroupNodePtr& parent,
                                                                     const QStringList & grouping,
                                                                     const QString & name,
                                                                     const QStringList & groupingIcon,
                                                                     const QString & iconPath,
                                                                     int major,
                                                                     int minor,
                                                                     bool isUserCreatable);

    void updateFontConfigCache();

    // Adds the grouping's plug-ins to its submenu of parent, creating the submenu if needed.
    void populateNodesMenuGroup(QMenu* parent, const PluginGroupNode& group, const std::list<PluginGroupNodePtr>& children);

    void addNodesMenuPluginAction(QMenu* menu, const PluginGroupNode& leaf);

    // Under a loop grouping's submenu, an action per loop pair whose begin and end plug-ins exist.
    void addNodesMenuLoopPairActions(QMenu* menu,
                                     const QString& groupPath);

    // The window and the group a node created from the nodes menu goes into; false for none.
    bool getNodesMenuCreationTarget(GuiAppInstancePtr* app, NodeCollectionPtr* group);

    void makeNodesMenuCreateNodeArgs(CreateNodeArgs& args, const NodeCollectionPtr& group) const;

    void createNodeFromNodesMenu(const QString& pluginID, int major, int minor);

    void createLoopPairFromNodesMenu(const QString& kindName);

    void clearNodesMenuTarget();

    // Hides the compositing nodes of popup's plug-in owned actions, Dots, Backdrops and Inputs staying; true if one stays.
    bool hideCompositingNodes(QMenu* popup);

    void restoreHiddenNodes();
};

NATRON_NAMESPACE_EXIT

#endif // ifndef Gui_ApplicationManagerPrivate_h
