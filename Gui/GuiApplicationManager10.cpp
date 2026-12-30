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

#include "GuiApplicationManager.h"
#include "GuiApplicationManagerPrivate.h"

#include <iostream>
#include <stdexcept> // runtime_error

#ifdef Q_OS_DARWIN
// for Application::Application()
#include <objc/message.h>
#endif

///gui
CLANG_DIAG_OFF(deprecated)
CLANG_DIAG_OFF(uninitialized)
#include <QAbstractButton>
#include <QApplication>
#include <QDebug>
#include <QDialog>
#include <QFileInfo>
#include <QFileOpenEvent>
#include <QGuiApplication>
#include <QMessageBox>
#include <QPixmapCache>
#include <QScreen>
#include <QSettings>
#include <QThread>
#include <QTimer>
#include <QWidget>
#include <QtGlobal> // for Q_OS_*
#include <ofxImageEffect.h>
CLANG_DIAG_ON(deprecated)
CLANG_DIAG_ON(uninitialized)

#ifdef DEBUG
#include "Global/FloatingPointExceptions.h"
#endif

#include "Engine/CreateNodeArgs.h"
#include "Engine/LibraryBinary.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Scene/RenderDelegates.h"
#include "Engine/OSGLContext.h"
#include "Engine/Project.h"
#include "Engine/Settings.h"
#include "Engine/ViewerInstance.h"

#include "Global/QtCompat.h"

#include "Gui/CurveWidget.h"
#include "Gui/Gui.h"
#include "Gui/GuiAppInstance.h"
#include "Gui/GuiGLRequirements.h"
#include "Gui/HydraGLContextQt.h"
#include "Gui/KnobGuiFactory.h"
#include "Gui/MainThreadEventProbe.h"
#include "Gui/NodeCreationTrace.h"
#include "Gui/SceneViewport.h"
#include "Gui/SplashScreen.h"
#include "Gui/TabMenuBridge.h"
#include "Gui/ViewerTab.h"
#include "Gui/WindowPresentPace.h"

/**
 * @macro Registers a keybind to the application.
 * @param group The name of the group under which the shortcut should be (e.g: Global, Viewer,NodeGraph...)
 * @param id The ID of the shortcut within the group so that we can find it later. The shorter the better, it isn't visible by the user.
 * @param description The label of the shortcut and the action visible in the GUI. This is what describes the action and what is visible in
 * the application's menus.
 * @param modifiers The modifiers of the keybind. This is of type Qt::KeyboardModifiers. Use Qt::NoModifier to indicate no modifier should
 * be held.
 * @param symbol The key symbol. This is of type Qt::Key. Use (Qt::Key)0 to indicate there's no keybind for this action.
 *
 * Note: Even actions that don't have a default shortcut should be registered this way so that the user can add its own shortcut
 * on them later. If you don't register an action with that macro, its shortcut won't be editable.
 * To register an action without a keybind use Qt::NoModifier and (Qt::Key)0
 **/
#define registerKeybind(group, id, description, modifiers, symbol) ( _imp->addKeybind(group, id, description, modifiers, symbol) )
#define registerKeybind2(group, id, description, modifiers1, symbol1, modifiers2, symbol2) ( _imp->addKeybind(group, id, description, modifiers1, symbol1, modifiers2, symbol2) )
#define registerKeybindWithMask(group, id, description, modifiers, symbol, modifiersMask) ( _imp->addKeybind(group, id, description, modifiers, symbol, modifiersMask) )

/**
 * @brief Performs the same that the registerKeybind macro, except that it takes a QKeySequence::StandardKey in parameter.
 * This way the keybind will be standard and will adapt bery well across all platforms supporting the standard.
 * If the standard parameter has no shortcut associated, the fallbackmodifiers and fallbacksymbol will be used instead.
 **/
#define registerStandardKeybind(group, id, description, key, fallbackmodifiers, fallbacksymbol) ( _imp->addStandardKeybind(group, id, description, key, fallbackmodifiers, fallbacksymbol) )

/**
 * @brief Performs the same that the registerKeybind macro, except that it works for shortcuts using mouse buttons instead of key symbols.
 * Such a shortcut is NOT editable, since it may rely on the three-button mouse emulation of matchesMouseShortcut; it is
 * registered so that the shortcut view shows it. The 3D viewer's editable mouse actions use addViewer3DMouseShortcut.
 **/
#define registerMouseShortcut(group, id, description, modifiers, button) ( _imp->addMouseShortcut(group, id, description, modifiers, button) )

inline void initGuiResource() {
    Q_INIT_RESOURCE(GuiResources);
}

NATRON_NAMESPACE_ENTER


void
GuiApplicationManager::updateAllRecentFileMenus()
{
    const AppInstanceVec& instances = getAppInstances();

    for (AppInstanceVec::const_iterator it = instances.begin(); it != instances.end(); ++it) {
        GuiAppInstance* appInstance = dynamic_cast<GuiAppInstance*>( it->get() );
        if (appInstance) {
            Gui* gui = appInstance->getGui();
            assert(gui);
            gui->updateRecentFileActions();
        }
    }
}

void
GuiApplicationManager::setLoadingStatus(const QString & str)
{
    if ( isLoaded() ) {
        return;
    }
    if (_imp->_splashScreen) {
        _imp->_splashScreen->updateText(str);
    }
}

void
GuiApplicationManager::loadBuiltinNodePlugins()
{
    // Nothing special, load base class implementation
    AppManager::loadBuiltinNodePlugins();
}

AppInstancePtr
GuiApplicationManager::makeNewInstance(int appID) const
{
    return AppInstancePtr( new GuiAppInstance(appID) );
}

KnobGui*
GuiApplicationManager::createGuiForKnob(KnobIPtr knob,
                                        KnobGuiContainerI *container) const
{
    return _imp->_knobGuiFactory->createGuiForKnob(knob, container);
}

void
GuiApplicationManager::registerGuiMetaTypes() const
{
    qRegisterMetaType<CurveWidget*>();
}

#ifdef Q_OS_DARWIN
static bool
dockClickHandler(id self,SEL _cmd,...)
{
    Q_UNUSED(self)
    Q_UNUSED(_cmd)
    // Do something fun here!
    //qDebug() << "Dock icon clicked!";
    appPTR->onClickOnDock();

    // Return NO (false) to suppress the default OS X actions
    return false;
}

void
GuiApplicationManager::onClickOnDock()
{
    //qDebug() << "Dock icon clicked!";
    // do something...
    Q_EMIT dockClicked();
}
#endif

class Application
    : public QApplication
{
    GuiApplicationManager* _app;

public:

    Application(GuiApplicationManager* app,
                int &argc,
                char** argv)                                      ///< qapplication needs to be subclasses with reference otherwise lots of crashes will happen.
        : QApplication(argc, argv)
        , _app(app)
    {
        //setAttribute(Qt::AA_UseHighDpiPixmaps); // Qt 5

#ifdef Q_OS_DARWIN
        // see http://stackoverflow.com/questions/15143369/qt-on-os-x-how-to-detect-clicking-the-app-dock-icon

        // Starting from Qt5.4.0 you can handle QEvent, that related to click on dock: QEvent::ApplicationActivate.
        // https://bugreports.qt.io/browse/QTBUG-10899
        // https://doc.qt.io/qt-5/qevent.html

#  if OBJC_OLD_DISPATCH_PROTOTYPES != 1
        // Pure ObjC solution for macOS 10.15 Catalina and later.
        QtMac::setupDockClickHandler((void (*)(void))dockClickHandler);
#  else
        id cls = (id)objc_getClass("NSApplication");
        id appInst = objc_msgSend(cls, sel_registerName("sharedApplication"));

        if(appInst != NULL) {
            objc_object* delegate = objc_msgSend(appInst, sel_registerName("delegate"));
            Class delClass = (Class)objc_msgSend(delegate,  sel_registerName("class"));
            SEL shouldHandle = sel_registerName("applicationShouldHandleReopen:hasVisibleWindows:");
            if (class_getInstanceMethod(delClass, shouldHandle)) {
                if (class_replaceMethod(delClass, shouldHandle, (IMP)dockClickHandler, "B@:"))
                    qDebug() << "Registered dock click handler (replaced original method)";
                else
                    qWarning() << "Failed to replace method for dock click handler";
            }
            else {
                if (class_addMethod(delClass, shouldHandle, (IMP)dockClickHandler,"B@:"))
                    qDebug() << "Registered dock click handler";
                else
                    qWarning() << "Failed to register dock click handler";
            }
        }
#  endif
#endif
    }

    bool notify(QObject* receiver, QEvent* e) OVERRIDE
    {
        NodeCreationTrace::EventScope trace(receiver, e);
        MainThreadEventProbe::Scope probe(receiver, e);

        return QApplication::notify(receiver, e);
    }

protected:
    bool event(QEvent* e);
};

bool
Application::event(QEvent* e)
{
    switch ( e->type() ) {
#if defined(Q_OS_DARWIN) || defined(Q_OS_SYMBIAN)
    case QEvent::FileOpen: {
        // This class is currently supported for Mac OS X and Symbian only
        // http://doc.qt.io/qt-4.8/qfileopenevent.html
        // Linux and MSWindows use command-line arguments instead.
        // File associations are done using a registry database entry on MSWindows:
        // https://wiki.qt.io/Assigning_a_file_type_to_an_Application_on_Windows
        // and a mime entry on most Linux destops (KDE, GNOME):
        // http://www.freedesktop.org/wiki/Specifications/AddingMIMETutor/
        // http://www.freedesktop.org/wiki/Specifications/shared-mime-info-spec/
        // The MIME types for Natron documents are:
        // *.ntpz: application/vnd.natron.project
        // *.nps: application/vnd.natron.nodepresets
        // *.nl: application/vnd.natron.layout
        assert(_app);
        QFileOpenEvent* foe = dynamic_cast<QFileOpenEvent*>(e);
        assert(foe);
        if (foe) {
            QString file =  foe->file();
#ifdef Q_OS_UNIX
            if ( !file.isEmpty() ) {
                file = AppManager::qt_tildeExpansion(file);
                QFileInfo fi(file);
                if ( fi.exists() ) {
                    file = fi.canonicalFilePath();
                }
            }
#endif
            _app->setFileToOpen(file);
        }

        return true;
    }
#endif

    default:

        return QApplication::event(e);
    }
}

void
GuiApplicationManager::initializeQApp(int &argc,
                                      char** argv)
{
    QApplication* app;
    {
#ifdef DEBUG
        // division_by_zero happens here - don't trap it
        boost_adaptbx::floating_point::exception_trapping trap(boost_adaptbx::floating_point::exception_trapping::overflow);
#endif
        // The default format must be in place before the QApplication exists for contexts to share.
        GuiGLRequirements::installDefaultFormat();
        app = new Application(this, argc, argv);
    }
    // QDesktopWidget is gone in Qt6; QScreen carries the same values and exists
    // in Qt 5.15. Keep the int truncation the QDesktopWidget accessors did.
    QScreen* screen = QGuiApplication::primaryScreen();
    int dpiX = screen->logicalDotsPerInchX();
    int dpiY = screen->logicalDotsPerInchY();

    setCurrentLogicalDPI(dpiX, dpiY);

    app->setQuitOnLastWindowClosed(true);

    // use namespace workaround
    // https://doc.qt.io/qt-5/qdir.html#Q_INIT_RESOURCE
    initGuiResource();

#ifdef DEBUG
    QLocale loc = QGuiApplication::inputMethod()->locale();

    qDebug() << "keyboard input locale:" << loc.bcp47Name();
#endif

    ///Register all the shortcuts.
    populateShortcuts();
}

bool
GuiApplicationManager::checkGLContextRequirements()
{
    const GuiGLRequirements::ContextInfo info = GuiGLRequirements::probe();
    // Qt makes the GUI's contexts lazily inside window events, and a software rasterizer compiles shaders
    // in each, so on one no guard can be scoped to the driver calls.
    if (OSGLContext::noteSoftwareRenderer(info.renderer.toStdString())) {
        WindowPresentPace::enableFor(info.renderer.toUtf8().constData());
#ifdef DEBUG
        qDebug().noquote() << "Float traps are off: the GL renderer" << info.renderer << "is software.";
#endif
    }
    const GuiGLRequirements::Verdict verdict = GuiGLRequirements::judge(info);
    if (verdict.accepted) {
        HydraGLContextQt::install();

        return true;
    }
    _imp->glContextRefused = true;
    std::cerr << verdict.message.toStdString() << std::endl;

    const QString platform = QGuiApplication::platformName();
    const bool canShowDialog = platform != QLatin1String("offscreen") && platform != QLatin1String("minimal");
    if (canShowDialog && !GuiGLRequirements::isRefusalDialogSuppressed()) {
        QMessageBox::critical(nullptr, QString::fromUtf8(NATRON_APPLICATION_NAME), verdict.message);
    }

    return false;
}

bool
GuiApplicationManager::hasRefusedGLContext() const
{
    return _imp->glContextRefused;
}

QString
GuiApplicationManager::getAppFont() const
{
    return _imp->_fontFamily;
}

int
GuiApplicationManager::getAppFontSize() const
{
    return _imp->_fontSize;
}

void
GuiApplicationManager::onAllPluginsLoaded()
{
    ///Restore user shortcuts only when all plug-ins are populated.
    loadShortcuts();
    AppManager::onAllPluginsLoaded();
    rebuildNodesMenu();
    TabMenuBridge::bootstrap();
}

void
GuiApplicationManager::setUndoRedoStackLimit(int limit)
{
    const AppInstanceVec & apps = getAppInstances();

    for (AppInstanceVec::const_iterator it = apps.begin(); it != apps.end(); ++it) {
        GuiAppInstance* guiApp = dynamic_cast<GuiAppInstance*>( it->get() );
        if (guiApp) {
            guiApp->setUndoRedoStackLimit(limit);
        }
    }
}

void
GuiApplicationManager::debugImage(const Image* image,
                                  const RectI& roi,
                                  const QString & filename) const
{
    Gui::debugImage(image, roi, filename);
}

void
GuiApplicationManager::setFileToOpen(const QString & str)
{
    _imp->_openFileRequest = str;
    if ( isLoaded() && !_imp->_openFileRequest.isEmpty() ) {
        handleOpenFileRequest();
    }
}

bool
GuiApplicationManager::handleImageFileOpenRequest(const std::string& filename)
{
    AppInstancePtr mainInstance = appPTR->getTopLevelInstance();
    bool instanceCreated = false;

    if ( !mainInstance || !mainInstance->getProject()->isGraphWorthLess() ) {
        CLArgs cl;
        mainInstance = appPTR->newAppInstance(cl, false);
        instanceCreated = true;
    }
    if (!mainInstance) {
        return false;
    }

    const std::string readerFileType = appPTR->getReaderPluginIDForFile(filename, mainInstance->getProject());
    CreateNodeArgs args(readerFileType, mainInstance->getProject() );
    args.addParamDefaultValue<std::string>(kOfxImageEffectFileParamName, filename);
    args.setProperty<bool>(kCreateNodeArgsPropAddUndoRedoCommand, false);
    args.setProperty<bool>(kCreateNodeArgsPropAutoConnect, false);
    args.setProperty<bool>(kCreateNodeArgsPropNewFileReader, true);
    NodePtr readerNode = mainInstance->createNode(args);
    if (!readerNode && instanceCreated) {
        mainInstance->quit();

        return false;
    }

    ///Find and connect the viewer
    NodesList allNodes = mainInstance->getProject()->getNodes();
    NodePtr viewerFound;
    for (NodesList::iterator it = allNodes.begin(); it != allNodes.end(); ++it) {
        if ( (*it)->isEffectViewer() ) {
            viewerFound = *it;
            break;
        }
    }

    ///If no viewer is found, create it
    if (!viewerFound) {
        CreateNodeArgs args(PLUGINID_NATRON_VIEWER, mainInstance->getProject() );
        args.setProperty<bool>(kCreateNodeArgsPropAddUndoRedoCommand, false);
        args.setProperty<bool>(kCreateNodeArgsPropAutoConnect, false);
        viewerFound = mainInstance->createNode(args);
    }
    if (viewerFound) {
        viewerFound->connectInput(readerNode, 0);
    } else {
        return false;
    }

    return true;
}

void
GuiApplicationManager::handleOpenFileRequest()
{
    AppInstancePtr mainApp = getAppInstance(0);
    GuiAppInstance* guiApp = dynamic_cast<GuiAppInstance*>( mainApp.get() );

    assert(guiApp);
    if (guiApp) {
        ///Called when double-clicking a file from desktop
        std::string filename = _imp->_openFileRequest.toStdString();
        _imp->_openFileRequest.clear();
        guiApp->handleFileOpenEvent(filename);
    }
}

void
GuiApplicationManager::onLoadCompleted()
{
    if ( !_imp->_openFileRequest.isEmpty() ) {
        handleOpenFileRequest();
    }
}

void
GuiApplicationManager::exitApp(bool warnUserForSave)
{
    ///make a copy of the map because it will be modified when closing projects
    AppInstanceVec instances = getAppInstances();
    std::list<GuiAppInstancePtr> guiApps;

    for (AppInstanceVec::const_iterator it = instances.begin(); it != instances.end(); ++it) {
        GuiAppInstancePtr app = std::dynamic_pointer_cast<GuiAppInstance>(*it);
        if (app) {
            guiApps.push_back(app);
        }
    }

    std::set<GuiAppInstancePtr> triedInstances;
    while ( !guiApps.empty() ) {
        GuiAppInstancePtr app = guiApps.front();
        if (app) {
            triedInstances.insert(app);
            app->getGui()->abortProject(true, warnUserForSave, true);
        }
        if (_imp->terminationRequested) {
            // A termination signal dismissed this quit's save question; its own pass closes the rest without asking.
            return;
        }

        //refreshg ui instances
        instances = getAppInstances();
        guiApps.clear();
        for (AppInstanceVec::const_iterator it = instances.begin(); it != instances.end(); ++it) {
            GuiAppInstancePtr ga = std::dynamic_pointer_cast<GuiAppInstance>(*it);
            if ( ga && ( triedInstances.find(ga) == triedInstances.end() ) ) {
                guiApps.push_back(ga);
            }
        }
    }
}

void
GuiApplicationManager::requestTermination()
{
    if (_imp->terminationRequested) {
        return;
    }
    _imp->terminationRequested = true;
    continueTermination();
}

void
GuiApplicationManager::scheduleTerminationRetry()
{
    if (_imp->terminationRetryScheduled) {
        return;
    }
    _imp->terminationRetryScheduled = true;
    // Not zero: while a nested loop that is no dialog runs its course, the retry would spin the main thread.
    QTimer::singleShot(20, this, [this]() {
        _imp->terminationRetryScheduled = false;
        continueTermination();
    });
}

void
GuiApplicationManager::continueTermination()
{
    if (!_imp->terminationRequested || isTearingDown()) {
        return;
    }
    if (_imp->terminationRunning) {
        scheduleTerminationRetry();

        return;
    }

    // Closing a project under a modal dialog or a nested event loop would delete the Gui while the code that opened
    // them is still on the stack. Dismiss them and come back once the stack has unwound to the main event loop.
    bool mustWait = QThread::currentThread()->loopLevel() > 1;
    if (QWidget* popup = QApplication::activePopupWidget()) {
        popup->close();
        mustWait = true;
    }
    if (QWidget* modal = QApplication::activeModalWidget()) {
        QMessageBox* box = qobject_cast<QMessageBox*>(modal);
        QAbstractButton* cancel = nullptr;
        if (box) {
            for (QAbstractButton* button : box->buttons()) {
                if (box->buttonRole(button) == QMessageBox::RejectRole) {
                    cancel = button;
                    break;
                }
            }
        }
        if (cancel) {
            // The save question's Cancel: the quit it belongs to gives up, and the pass after it closes unasked.
            cancel->click();
        } else if (QDialog* dialog = qobject_cast<QDialog*>(modal)) {
            dialog->reject();
        } else {
            modal->close();
        }
        mustWait = true;
    }
    if (mustWait) {
        scheduleTerminationRetry();

        return;
    }

    _imp->terminationRunning = true;
    bool waitingForSave = false;
    const AppInstanceVec instances = getAppInstances();
    for (const AppInstancePtr& instance : instances) {
        GuiAppInstancePtr app = std::dynamic_pointer_cast<GuiAppInstance>(instance);
        // An instance whose quit already started, from File > Quit or an earlier pass, closes on its own.
        if (!app || app->isClosing() || app->isQuitRequested() || !app->getGui()) {
            continue;
        }
        // A project that refuses is not closed: the request stays, and is retried when its save ends.
        if (!app->getGui()->abortProject(true, false, true)) {
            waitingForSave = true;
            ProjectPtr project = app->getProject();
            if (project && project->isSavingOnMainThread()) {
                QObject::connect(project.get(), &Project::mainThreadSavesEnded, this, [this]() { continueTermination(); }, Qt::ConnectionType(Qt::QueuedConnection | Qt::SingleShotConnection));
            } else {
                scheduleTerminationRetry();
            }
        }
    }
    _imp->terminationRunning = false;

    // The last closed project ends the event loop; this is for a request that arrives before any project exists.
    if (!waitingForSave && qApp && (getNumInstances() == 0)) {
        qApp->quit();
    }
}

static bool
matchesModifers(const Qt::KeyboardModifiers & lhs,
                const Qt::KeyboardModifiers & rhs,
                const Qt::KeyboardModifiers& ignoreMask)
{
    bool hasMask = ignoreMask != Qt::NoModifier;

    return (!hasMask && lhs == rhs) ||
           (hasMask && (lhs & ~ignoreMask) == rhs);
}

static bool
matchesKey(Qt::Key lhs,
           Qt::Key rhs)
{
    if (lhs == rhs) {
        return true;
    }
    ///special case for the backspace and delete keys that mean the same thing generally
    else if ( ( (lhs == Qt::Key_Backspace) && (rhs == Qt::Key_Delete) ) ||
              ( ( lhs == Qt::Key_Delete) && ( rhs == Qt::Key_Backspace) ) ) {
        return true;
    }
    ///special case for the return and enter keys that mean the same thing generally
    else if ( ( (lhs == Qt::Key_Return) && (rhs == Qt::Key_Enter) ) ||
              ( ( lhs == Qt::Key_Enter) && ( rhs == Qt::Key_Return) ) ) {
        return true;
    }

    return false;
}

bool
GuiApplicationManager::matchesKeybind(const std::string & stdgroup,
                                      const std::string & stdactionID,
                                      const Qt::KeyboardModifiers & modifiers,
                                      int symbol) const
{
    QString actionID = QString::fromUtf8( stdactionID.c_str() );
    QString group = QString::fromUtf8( stdgroup.c_str() );
    AppShortcuts::const_iterator it = _imp->_actionShortcuts.find(group);

    if ( it == _imp->_actionShortcuts.end() ) {
        // we didn't find the group
        return false;
    }

    GroupShortcuts::const_iterator it2 = it->second.find(actionID);
    if ( it2 == it->second.end() ) {
        // we didn't find the action
        return false;
    }

    const KeyBoundAction* keybind = dynamic_cast<const KeyBoundAction*>(it2->second);
    if (!keybind) {
        return false;
    }

    // the following macro only tests the Control, Alt, and Shift modifiers, and discards the others
    Qt::KeyboardModifiers onlyCAS = modifiers & (Qt::ControlModifier | Qt::AltModifier | Qt::ShiftModifier);

    assert( keybind->modifiers.size() == keybind->currentShortcut.size() );
    std::list<Qt::Key>::const_iterator kit = keybind->currentShortcut.begin();


    for (std::list<Qt::KeyboardModifiers>::const_iterator it = keybind->modifiers.begin(); it != keybind->modifiers.end(); ++it, ++kit) {
        if ( matchesModifers(onlyCAS, *it, keybind->ignoreMask) ) {
            // modifiers are equal, now test symbol; other bindings of the same action may still match
            if (matchesKey((Qt::Key)symbol, *kit)) {
                return true;
            }
        }
    }

    return false;
}

bool
GuiApplicationManager::matchesMouseShortcut(const std::string & stdgroup,
                                            const std::string & stdactionID,
                                            const Qt::KeyboardModifiers & modifiers,
                                            int button) const
{
    QString actionID = QString::fromUtf8( stdactionID.c_str() );
    QString group = QString::fromUtf8( stdgroup.c_str() );
    AppShortcuts::const_iterator it = _imp->_actionShortcuts.find(group);

    if ( it == _imp->_actionShortcuts.end() ) {
        // we didn't find the group
        return false;
    }

    GroupShortcuts::const_iterator it2 = it->second.find(actionID);
    if ( it2 == it->second.end() ) {
        // we didn't find the action
        return false;
    }

    const MouseAction* mAction = dynamic_cast<const MouseAction*>(it2->second);
    if (!mAction) {
        return false;
    }

    // The 3D view binds Alt and Meta drags itself, so the emulation below would hide them.
    if (group == QString::fromUtf8(kShortcutGroupViewer3D)) {
        return mAction->matches(modifiers, (Qt::MouseButton)button);
    }

    // the following macro only tests the Control, Alt, and Shift (and cmd an mac) modifiers, and discards the others
    Qt::KeyboardModifiers onlyMCAS = modifiers & (Qt::ControlModifier | Qt::AltModifier | Qt::ShiftModifier | Qt::MetaModifier);

    /*Note that the default configuration of Apple's X11 (see X11 menu:Preferences:Input tab) is to "emulate three button mouse". This sets a single button mouse or laptop trackpad to behave as follows:
       X11 left mouse button click
       X11 middle mouse button Option-click
       X11 right mouse button Ctrl-click
       (Command=clover=apple key)*/

    if ( (onlyMCAS == Qt::AltModifier) && ( (Qt::MouseButton)button == Qt::LeftButton ) ) {
        onlyMCAS = Qt::NoModifier;
        button = Qt::MiddleButton;
    } else if ( (onlyMCAS == Qt::MetaModifier) && ( (Qt::MouseButton)button == Qt::LeftButton ) ) {
        onlyMCAS = Qt::NoModifier;
        button = Qt::RightButton;
    }

    return mAction->matches(onlyMCAS, (Qt::MouseButton)button);
}

void
GuiApplicationManager::saveShortcuts() const
{
    QSettings settings( QString::fromUtf8(NATRON_ORGANIZATION_NAME), QString::fromUtf8(NATRON_APPLICATION_NAME) );

    for (AppShortcuts::const_iterator it = _imp->_actionShortcuts.begin(); it != _imp->_actionShortcuts.end(); ++it) {
        settings.beginGroup(it->first);
        for (GroupShortcuts::const_iterator it2 = it->second.begin(); it2 != it->second.end(); ++it2) {
            writeShortcutSettings(settings, it2->first, *it2->second);
        }
        settings.endGroup();
    }
}

// Reads the user's saved shortcut for one action; settings must already be inside the action's group.
static void
restoreSavedShortcut(QSettings& settings,
                     const QString& groupID,
                     const QString& actionID,
                     BoundAction* action)
{
    bool hasNonNullKeybind = readShortcutSettings(settings, actionID, action);

    // If this is a node shortcut, notify the Plugin object that it has a shortcut.
    if (hasNonNullKeybind && groupID.startsWith(QString::fromUtf8(kShortcutGroupNodes))) {
        const PluginsMap& allPlugins = appPTR->getPluginsList();
        PluginsMap::const_iterator found = allPlugins.find(actionID.toStdString());
        if (found != allPlugins.end()) {
            assert(found->second.size() > 0);
            (*found->second.rbegin())->setHasShortcut(true);
        }
    }
}

void
GuiApplicationManager::loadShortcuts()
{
    QSettings settings(QString::fromUtf8(NATRON_ORGANIZATION_NAME), QString::fromUtf8(NATRON_APPLICATION_NAME));

    for (AppShortcuts::iterator it = _imp->_actionShortcuts.begin(); it != _imp->_actionShortcuts.end(); ++it) {
        settings.beginGroup(it->first);
        for (GroupShortcuts::iterator it2 = it->second.begin(); it2 != it->second.end(); ++it2) {
            restoreSavedShortcut(settings, it->first, it2->first, it2->second);
        }
        settings.endGroup();
    }

    // The preference names the 3D bindings unless the user customised them.
    Settings::Viewer3DNavigationEnum navigation = getCurrentSettings()->getViewer3DNavigation();
    if (navigation != Settings::eViewer3DNavigationCustom) {
        onViewer3DNavigationChanged((int)navigation);
    }
} // GuiApplicationManager::loadShortcuts

void
GuiApplicationManager::onViewer3DNavigationChanged(int navigation)
{
    AppShortcuts::iterator group = _imp->_actionShortcuts.find(QString::fromUtf8(kShortcutGroupViewer3D));

    if (group == _imp->_actionShortcuts.end()) {
        return;
    }
    for (GroupShortcuts::iterator it = group->second.begin(); it != group->second.end(); ++it) {
        MouseAction* mAction = dynamic_cast<MouseAction*>(it->second);
        std::vector<MouseBinding> bindings;
        if (mAction && getViewer3DNavigationPresetBindings(navigation, it->first, &bindings)) {
            mAction->setBindings(bindings);
        }
    }
}

void
GuiApplicationManager::restoreDefaultShortcuts()
{
    for (AppShortcuts::iterator it = _imp->_actionShortcuts.begin(); it != _imp->_actionShortcuts.end(); ++it) {
        for (GroupShortcuts::iterator it2 = it->second.begin(); it2 != it->second.end(); ++it2) {
            KeyBoundAction* kAction = dynamic_cast<KeyBoundAction*>(it2->second);
            MouseAction* mAction = dynamic_cast<MouseAction*>(it2->second);
            it2->second->modifiers = it2->second->defaultModifiers;
            if (kAction) {
                kAction->currentShortcut = kAction->defaultShortcut;
                notifyShortcutChanged(kAction);
            } else if (mAction) {
                mAction->buttons = mAction->defaultButtons;
            }
        }
    }
    // The defaults are the Nuke preset's bindings.
    getCurrentSettings()->setViewer3DNavigation(Settings::eViewer3DNavigationNuke);
}

void
GuiApplicationManager::populateShortcuts()
{
    ///General
    registerStandardKeybind(kShortcutGroupGlobal, kShortcutIDActionNewProject, kShortcutDescActionNewProject, QKeySequence::New, Qt::ControlModifier, Qt::Key_N);
    registerStandardKeybind(kShortcutGroupGlobal, kShortcutIDActionOpenProject, kShortcutDescActionOpenProject, QKeySequence::Open, Qt::ControlModifier, Qt::Key_O);
    registerStandardKeybind(kShortcutGroupGlobal, kShortcutIDActionSaveProject, kShortcutDescActionSaveProject, QKeySequence::Save, Qt::ControlModifier, Qt::Key_S);
    registerStandardKeybind(kShortcutGroupGlobal, kShortcutIDActionSaveAsProject, kShortcutDescActionSaveAsProject, QKeySequence::SaveAs, Qt::ControlModifier | Qt::ShiftModifier, Qt::Key_S);
    registerStandardKeybind(kShortcutGroupGlobal, kShortcutIDActionCloseProject, kShortcutDescActionCloseProject, QKeySequence::Close, Qt::ControlModifier, Qt::Key_W);
    registerStandardKeybind(kShortcutGroupGlobal, kShortcutIDActionPreferences, kShortcutDescActionPreferences, QKeySequence::Preferences, Qt::ShiftModifier, Qt::Key_S);
    registerStandardKeybind(kShortcutGroupGlobal, kShortcutIDActionQuit, kShortcutDescActionQuit, QKeySequence::Quit, Qt::ControlModifier, Qt::Key_Q);

    registerKeybind(kShortcutGroupGlobal, kShortcutIDActionSaveAndIncrVersion, kShortcutDescActionSaveAndIncrVersion, Qt::ControlModifier | Qt::ShiftModifier |
                    Qt::AltModifier, Qt::Key_S);
    registerKeybind(kShortcutGroupGlobal, kShortcutIDActionVersionUpTake, kShortcutDescActionVersionUpTake, Qt::NoModifier, (Qt::Key)0);
    registerKeybind(kShortcutGroupGlobal, kShortcutIDActionSaveAsTake, kShortcutDescActionSaveAsTake, Qt::NoModifier, (Qt::Key)0);
    registerKeybind(kShortcutGroupGlobal, kShortcutIDActionReloadProject, kShortcutDescActionReloadProject, Qt::ControlModifier | Qt::ShiftModifier, Qt::Key_R);
    registerKeybind(kShortcutGroupGlobal, kShortcutIDActionExportProject, kShortcutDescActionExportProject, Qt::NoModifier, (Qt::Key)0);
    registerKeybind(kShortcutGroupGlobal, kShortcutIDActionShowAbout, kShortcutDescActionShowAbout, Qt::NoModifier, (Qt::Key)0);

    registerKeybind(kShortcutGroupGlobal, kShortcutIDActionImportLayout, kShortcutDescActionImportLayout, Qt::NoModifier, (Qt::Key)0);
    registerKeybind(kShortcutGroupGlobal, kShortcutIDActionExportLayout, kShortcutDescActionExportLayout, Qt::NoModifier, (Qt::Key)0);
    registerKeybind(kShortcutGroupGlobal, kShortcutIDActionDefaultLayout, kShortcutDescActionDefaultLayout, Qt::NoModifier, (Qt::Key)0);

    registerKeybind(kShortcutGroupGlobal, kShortcutIDActionProjectSettings, kShortcutDescActionProjectSettings, Qt::NoModifier, Qt::Key_S);
    registerKeybind(kShortcutGroupGlobal, kShortcutIDActionShowErrorLog, kShortcutDescActionShowErrorLog, Qt::NoModifier, (Qt::Key)0);

    registerKeybind(kShortcutGroupGlobal, kShortcutIDActionNewViewer, kShortcutDescActionNewViewer, Qt::ControlModifier, Qt::Key_I);
    registerKeybind(kShortcutGroupGlobal, kShortcutIDActionFullscreen, kShortcutDescActionFullscreen, Qt::AltModifier, Qt::Key_S); // as in Nuke
    //registerKeybind(kShortcutGroupGlobal, kShortcutIDActionFullscreen, kShortcutDescActionFullscreen, Qt::ControlModifier | Qt::AltModifier, Qt::Key_F);

    registerKeybind(kShortcutGroupGlobal, kShortcutIDActionClearDiskCache, kShortcutDescActionClearDiskCache, Qt::NoModifier, (Qt::Key)0);
    registerKeybind(kShortcutGroupGlobal, kShortcutIDActionClearPlaybackCache, kShortcutDescActionClearPlaybackCache, Qt::NoModifier, (Qt::Key)0);
    registerKeybind(kShortcutGroupGlobal, kShortcutIDActionClearNodeCache, kShortcutDescActionClearNodeCache, Qt::NoModifier, (Qt::Key)0);
    registerKeybind(kShortcutGroupGlobal, kShortcutIDActionClearPluginsLoadCache, kShortcutDescActionClearPluginsLoadCache, Qt::NoModifier, (Qt::Key)0);
    registerKeybind(kShortcutGroupGlobal, kShortcutIDActionClearAllCaches, kShortcutDescActionClearAllCaches, Qt::ControlModifier | Qt::ShiftModifier, Qt::Key_K);
    registerKeybind(kShortcutGroupGlobal, kShortcutIDActionFreeGpuMemory, kShortcutDescActionFreeGpuMemory, Qt::NoModifier, (Qt::Key)0);
    registerKeybind(kShortcutGroupGlobal, kShortcutIDActionRenderSelected, kShortcutDescActionRenderSelected, Qt::NoModifier, Qt::Key_F7);

    registerKeybind(kShortcutGroupGlobal, kShortcutIDActionRenderAll, kShortcutDescActionRenderAll, Qt::NoModifier, Qt::Key_F5);

    registerKeybind(kShortcutGroupGlobal, kShortcutIDActionEnableRenderStats, kShortcutDescActionEnableRenderStats, Qt::NoModifier, Qt::Key_F2);
    registerKeybind(kShortcutGroupGlobal, kShortcutIDActionToggleInteractive, kShortcutDescActionToggleInteractive, Qt::AltModifier, Qt::Key_U);

    // Note: keys 0-1 are handled by Gui::handleNativeKeys(), and should thus work even on international keyboards
    registerKeybind(kShortcutGroupGlobal, kShortcutIDActionConnectViewerToInput1, kShortcutDescActionConnectViewerToInput1, Qt::NoModifier, Qt::Key_1);
    registerKeybind(kShortcutGroupGlobal, kShortcutIDActionConnectViewerToInput2, kShortcutDescActionConnectViewerToInput2, Qt::NoModifier, Qt::Key_2);
    registerKeybind(kShortcutGroupGlobal, kShortcutIDActionConnectViewerToInput3, kShortcutDescActionConnectViewerToInput3, Qt::NoModifier, Qt::Key_3);
    registerKeybind(kShortcutGroupGlobal, kShortcutIDActionConnectViewerToInput4, kShortcutDescActionConnectViewerToInput4, Qt::NoModifier, Qt::Key_4);
    registerKeybind(kShortcutGroupGlobal, kShortcutIDActionConnectViewerToInput5, kShortcutDescActionConnectViewerToInput5, Qt::NoModifier, Qt::Key_5);
    registerKeybind(kShortcutGroupGlobal, kShortcutIDActionConnectViewerToInput6, kShortcutDescActionConnectViewerToInput6, Qt::NoModifier, Qt::Key_6);
    registerKeybind(kShortcutGroupGlobal, kShortcutIDActionConnectViewerToInput7, kShortcutDescActionConnectViewerToInput7, Qt::NoModifier, Qt::Key_7);
    registerKeybind(kShortcutGroupGlobal, kShortcutIDActionConnectViewerToInput8, kShortcutDescActionConnectViewerToInput8, Qt::NoModifier, Qt::Key_8);
    registerKeybind(kShortcutGroupGlobal, kShortcutIDActionConnectViewerToInput9, kShortcutDescActionConnectViewerToInput9, Qt::NoModifier, Qt::Key_9);
    // 0 belongs to the render catalogue, so input 10 has no key until a user gives it one.
    registerKeybind(kShortcutGroupGlobal, kShortcutIDActionConnectViewerToInput10, kShortcutDescActionConnectViewerToInput10, Qt::NoModifier, (Qt::Key)0);
    registerKeybind(kShortcutGroupGlobal, kShortcutIDActionConnectViewerBToInput1, kShortcutDescActionConnectViewerBToInput1, Qt::ShiftModifier, Qt::Key_1);
    registerKeybind(kShortcutGroupGlobal, kShortcutIDActionConnectViewerBToInput2, kShortcutDescActionConnectViewerBToInput2, Qt::ShiftModifier, Qt::Key_2);
    registerKeybind(kShortcutGroupGlobal, kShortcutIDActionConnectViewerBToInput3, kShortcutDescActionConnectViewerBToInput3, Qt::ShiftModifier, Qt::Key_3);
    registerKeybind(kShortcutGroupGlobal, kShortcutIDActionConnectViewerBToInput4, kShortcutDescActionConnectViewerBToInput4, Qt::ShiftModifier, Qt::Key_4);
    registerKeybind(kShortcutGroupGlobal, kShortcutIDActionConnectViewerBToInput5, kShortcutDescActionConnectViewerBToInput5, Qt::ShiftModifier, Qt::Key_5);
    registerKeybind(kShortcutGroupGlobal, kShortcutIDActionConnectViewerBToInput6, kShortcutDescActionConnectViewerBToInput6, Qt::ShiftModifier, Qt::Key_6);
    registerKeybind(kShortcutGroupGlobal, kShortcutIDActionConnectViewerBToInput7, kShortcutDescActionConnectViewerBToInput7, Qt::ShiftModifier, Qt::Key_7);
    registerKeybind(kShortcutGroupGlobal, kShortcutIDActionConnectViewerBToInput8, kShortcutDescActionConnectViewerBToInput8, Qt::ShiftModifier, Qt::Key_8);
    registerKeybind(kShortcutGroupGlobal, kShortcutIDActionConnectViewerBToInput9, kShortcutDescActionConnectViewerBToInput9, Qt::ShiftModifier, Qt::Key_9);
    registerKeybind(kShortcutGroupGlobal, kShortcutIDActionConnectViewerBToInput10, kShortcutDescActionConnectViewerBToInput10, Qt::ShiftModifier, Qt::Key_0);

    registerKeybind(kShortcutGroupGlobal, kShortcutIDActionShowPaneFullScreen, kShortcutDescActionShowPaneFullScreen, Qt::NoModifier, Qt::Key_Space);
    registerKeybind(kShortcutGroupGlobal, kShortcutIDActionNextTab, kShortcutDescActionNextTab, Qt::ControlModifier, Qt::Key_T);
    registerKeybind(kShortcutGroupGlobal, kShortcutIDActionPrevTab, kShortcutDescActionPrevTab, Qt::ShiftModifier | Qt::ControlModifier, Qt::Key_T);
    registerKeybind(kShortcutGroupGlobal, kShortcutIDActionCloseTab, kShortcutDescActionCloseTab, Qt::ShiftModifier, Qt::Key_Escape);

    registerKeybind(kShortcutGroupGlobal, kShortcutIDActionEditMode, kShortcutDescActionEditMode, Qt::ControlModifier, Qt::Key_E);
    registerKeybind(kShortcutGroupGlobal, kShortcutIDActionRenderCatalogueSnap, kShortcutDescActionRenderCatalogueSnap, Qt::ControlModifier | Qt::AltModifier, Qt::Key_S);
    registerKeybind(kShortcutGroupGlobal, kShortcutIDActionRenderCatalogueToggle, kShortcutDescActionRenderCatalogueToggle, Qt::NoModifier, Qt::Key_0);

    ///Viewer
    registerKeybindWithMask(kShortcutGroupViewer, kShortcutIDActionZoomIn, kShortcutDescActionZoomIn, Qt::NoModifier, Qt::Key_Plus,
                            Qt::ShiftModifier);
    registerKeybindWithMask(kShortcutGroupViewer, kShortcutIDActionZoomOut, kShortcutDescActionZoomOut, Qt::NoModifier, Qt::Key_Minus,
                            Qt::ShiftModifier);
    registerKeybind(kShortcutGroupViewer, kShortcutIDActionFitViewer, kShortcutDescActionFitViewer, Qt::NoModifier, Qt::Key_F);

    registerKeybind(kShortcutGroupViewer, kShortcutIDActionLuminance, kShortcutDescActionLuminance, Qt::NoModifier, Qt::Key_Y);
    registerKeybind(kShortcutGroupViewer, kShortcutIDActionRed, kShortcutDescActionRed, Qt::NoModifier, Qt::Key_R);
    registerKeybind(kShortcutGroupViewer, kShortcutIDActionGreen, kShortcutDescActionGreen, Qt::NoModifier, Qt::Key_G);
    registerKeybind(kShortcutGroupViewer, kShortcutIDActionBlue, kShortcutDescActionBlue, Qt::NoModifier, Qt::Key_B);
    registerKeybind(kShortcutGroupViewer, kShortcutIDActionAlpha, kShortcutDescActionAlpha, Qt::NoModifier, Qt::Key_A);
    registerKeybind(kShortcutGroupViewer, kShortcutIDActionMatteOverlay, kShortcutDescActionMatteOverlay, Qt::NoModifier, Qt::Key_M);

    registerKeybind(kShortcutGroupViewer, kShortcutIDActionLuminanceA, kShortcutDescActionLuminanceA, Qt::ShiftModifier, Qt::Key_Y);
    registerKeybind(kShortcutGroupNodegraph, kShortcutIDActionGraphFeedFirstIntoLater, kShortcutDescActionGraphFeedFirstIntoLater, Qt::NoModifier, Qt::Key_U);
    registerKeybind(kShortcutGroupNodegraph, kShortcutIDActionGraphFeedLastIntoOthers, kShortcutDescActionGraphFeedLastIntoOthers, Qt::ShiftModifier, Qt::Key_U);
    registerKeybind(kShortcutGroupNodegraph, kShortcutIDActionGraphLockViewerInput1, kShortcutDescActionGraphLockViewerInput1, Qt::AltModifier, Qt::Key_1);
    registerKeybind(kShortcutGroupNodegraph, kShortcutIDActionGraphLockViewerInput2, kShortcutDescActionGraphLockViewerInput2, Qt::AltModifier, Qt::Key_2);
    registerKeybind(kShortcutGroupNodegraph, kShortcutIDActionGraphLockViewerInput3, kShortcutDescActionGraphLockViewerInput3, Qt::AltModifier, Qt::Key_3);
    registerKeybind(kShortcutGroupNodegraph, kShortcutIDActionGraphLockViewerInput4, kShortcutDescActionGraphLockViewerInput4, Qt::AltModifier, Qt::Key_4);
    registerKeybind(kShortcutGroupNodegraph, kShortcutIDActionGraphLockViewerInput5, kShortcutDescActionGraphLockViewerInput5, Qt::AltModifier, Qt::Key_5);
    registerKeybind(kShortcutGroupNodegraph, kShortcutIDActionGraphLockViewerInput6, kShortcutDescActionGraphLockViewerInput6, Qt::AltModifier, Qt::Key_6);
    registerKeybind(kShortcutGroupNodegraph, kShortcutIDActionGraphLockViewerInput7, kShortcutDescActionGraphLockViewerInput7, Qt::AltModifier, Qt::Key_7);
    registerKeybind(kShortcutGroupNodegraph, kShortcutIDActionGraphLockViewerInput8, kShortcutDescActionGraphLockViewerInput8, Qt::AltModifier, Qt::Key_8);
    registerKeybind(kShortcutGroupNodegraph, kShortcutIDActionGraphLockViewerInput9, kShortcutDescActionGraphLockViewerInput9, Qt::AltModifier, Qt::Key_9);
    registerKeybind(kShortcutGroupNodegraph, kShortcutIDActionGraphLockViewerInput10, kShortcutDescActionGraphLockViewerInput10, Qt::AltModifier, Qt::Key_0);
    registerKeybind(kShortcutGroupNodegraph, kShortcutIDActionGraphUnlockViewerInput1, kShortcutDescActionGraphUnlockViewerInput1, Qt::AltModifier | Qt::ShiftModifier, Qt::Key_1);
    registerKeybind(kShortcutGroupNodegraph, kShortcutIDActionGraphUnlockViewerInput2, kShortcutDescActionGraphUnlockViewerInput2, Qt::AltModifier | Qt::ShiftModifier, Qt::Key_2);
    registerKeybind(kShortcutGroupNodegraph, kShortcutIDActionGraphUnlockViewerInput3, kShortcutDescActionGraphUnlockViewerInput3, Qt::AltModifier | Qt::ShiftModifier, Qt::Key_3);
    registerKeybind(kShortcutGroupNodegraph, kShortcutIDActionGraphUnlockViewerInput4, kShortcutDescActionGraphUnlockViewerInput4, Qt::AltModifier | Qt::ShiftModifier, Qt::Key_4);
    registerKeybind(kShortcutGroupNodegraph, kShortcutIDActionGraphUnlockViewerInput5, kShortcutDescActionGraphUnlockViewerInput5, Qt::AltModifier | Qt::ShiftModifier, Qt::Key_5);
    registerKeybind(kShortcutGroupNodegraph, kShortcutIDActionGraphUnlockViewerInput6, kShortcutDescActionGraphUnlockViewerInput6, Qt::AltModifier | Qt::ShiftModifier, Qt::Key_6);
    registerKeybind(kShortcutGroupNodegraph, kShortcutIDActionGraphUnlockViewerInput7, kShortcutDescActionGraphUnlockViewerInput7, Qt::AltModifier | Qt::ShiftModifier, Qt::Key_7);
    registerKeybind(kShortcutGroupNodegraph, kShortcutIDActionGraphUnlockViewerInput8, kShortcutDescActionGraphUnlockViewerInput8, Qt::AltModifier | Qt::ShiftModifier, Qt::Key_8);
    registerKeybind(kShortcutGroupNodegraph, kShortcutIDActionGraphUnlockViewerInput9, kShortcutDescActionGraphUnlockViewerInput9, Qt::AltModifier | Qt::ShiftModifier, Qt::Key_9);
    registerKeybind(kShortcutGroupNodegraph, kShortcutIDActionGraphUnlockViewerInput10, kShortcutDescActionGraphUnlockViewerInput10, Qt::AltModifier | Qt::ShiftModifier, Qt::Key_0);
    registerKeybind(kShortcutGroupViewer, kShortcutIDActionRedA, kShortcutDescActionRedA, Qt::ShiftModifier, Qt::Key_R);
    registerKeybind(kShortcutGroupViewer, kShortcutIDActionGreenA, kShortcutDescActionGreenA, Qt::ShiftModifier, Qt::Key_G);
    registerKeybind(kShortcutGroupViewer, kShortcutIDActionBlueA, kShortcutDescActionBlueA, Qt::ShiftModifier, Qt::Key_B);
    registerKeybind(kShortcutGroupViewer, kShortcutIDActionAlphaA, kShortcutDescActionAlphaA, Qt::ShiftModifier, Qt::Key_A);

    registerKeybind(kShortcutGroupViewer, kShortcutIDActionClipEnabled, kShortcutDescActionClipEnabled, Qt::ShiftModifier, Qt::Key_C);
    registerKeybind(kShortcutGroupViewer, kShortcutIDActionFullFrameProc, kShortcutDescActionFullFrameProc, Qt::NoModifier, (Qt::Key)0);

    registerKeybind(kShortcutGroupViewer, kShortcutIDActionRefresh, kShortcutDescActionRefresh, Qt::NoModifier, Qt::Key_U);
    registerKeybind(kShortcutGroupViewer, kShortcutIDActionRefreshWithStats, kShortcutDescActionRefreshWithStats, Qt::ShiftModifier | Qt::ControlModifier, Qt::Key_U);
    registerKeybind(kShortcutGroupViewer, kShortcutIDActionROIEnabled, kShortcutDescActionROIEnabled, Qt::ShiftModifier, Qt::Key_W);
    registerKeybind(kShortcutGroupViewer, kShortcutIDActionNewROI, kShortcutDescActionNewROI, Qt::AltModifier, Qt::Key_W);
    registerKeybind(kShortcutGroupViewer, kShortcutIDActionPauseViewer, kShortcutDescActionPauseViewer, Qt::ShiftModifier, Qt::Key_P);
    registerKeybind(kShortcutGroupViewer, kShortcutIDActionPauseViewerInputA, kShortcutDescActionPauseViewerInputA, Qt::NoModifier, Qt::Key_P);

    registerKeybind(kShortcutGroupViewer, kShortcutIDActionProxyEnabled, kShortcutDescActionProxyEnabled, Qt::ControlModifier, Qt::Key_P);
    registerKeybind(kShortcutGroupViewer, kShortcutIDActionAutoProxyScrubbing, kShortcutDescActionAutoProxyScrubbing, Qt::ControlModifier | Qt::ShiftModifier, Qt::Key_P);
    registerKeybindWithMask(kShortcutGroupViewer, kShortcutIDActionProxyLevel2, kShortcutDescActionProxyLevel2, Qt::AltModifier, Qt::Key_1,
                            Qt::ShiftModifier);
    registerKeybindWithMask(kShortcutGroupViewer, kShortcutIDActionProxyLevel4, kShortcutDescActionProxyLevel4, Qt::AltModifier, Qt::Key_2,
                            Qt::ShiftModifier);
    registerKeybindWithMask(kShortcutGroupViewer, kShortcutIDActionProxyLevel8, kShortcutDescActionProxyLevel8, Qt::AltModifier, Qt::Key_3,
                            Qt::ShiftModifier);
    registerKeybindWithMask(kShortcutGroupViewer, kShortcutIDActionProxyLevel16, kShortcutDescActionProxyLevel16, Qt::AltModifier, Qt::Key_4,
                            Qt::ShiftModifier);
    registerKeybindWithMask(kShortcutGroupViewer, kShortcutIDActionProxyLevel32, kShortcutDescActionProxyLevel32, Qt::AltModifier, Qt::Key_5,
                            Qt::ShiftModifier);

    registerKeybind(kShortcutGroupViewer, kShortcutIDActionHideOverlays, kShortcutDescActionHideOverlays, Qt::NoModifier, Qt::Key_O);
    registerKeybind(kShortcutGroupViewer, kShortcutIDActionMapSiblingOverlays, kShortcutDescActionMapSiblingOverlays, Qt::ShiftModifier, Qt::Key_O);
    registerKeybind(kShortcutGroupViewer, kShortcutIDActionHidePlayer, kShortcutDescActionHidePlayer, Qt::NoModifier, (Qt::Key)0);
    registerKeybind(kShortcutGroupViewer, kShortcutIDActionHideTimeline, kShortcutDescActionHideTimeline, Qt::NoModifier, (Qt::Key)0);
    registerKeybind(kShortcutGroupViewer, kShortcutIDActionHideLeft, kShortcutDescActionHideLeft, Qt::NoModifier, (Qt::Key)0);
    registerKeybind(kShortcutGroupViewer, kShortcutIDActionHideRight, kShortcutDescActionHideRight, Qt::NoModifier, (Qt::Key)0);
    registerKeybind(kShortcutGroupViewer, kShortcutIDActionHideTop, kShortcutDescActionHideTop, Qt::NoModifier, (Qt::Key)0);
    registerKeybind(kShortcutGroupViewer, kShortcutIDActionHideInfobar, kShortcutDescActionHideInfobar, Qt::NoModifier, (Qt::Key)0);
    registerKeybind(kShortcutGroupViewer, kShortcutIDActionHideAll, kShortcutDescActionHideAll, Qt::NoModifier, (Qt::Key)0);
    registerKeybind(kShortcutGroupViewer, kShortcutIDActionShowAll, kShortcutDescActionShowAll, Qt::NoModifier, (Qt::Key)0);
    registerKeybindWithMask(kShortcutGroupViewer, kShortcutIDActionZoomLevel100, kShortcutDescActionZoomLevel100, Qt::ControlModifier, Qt::Key_1,
                            Qt::ShiftModifier);
    registerKeybind(kShortcutGroupViewer, kShortcutIDToggleWipe, kShortcutDescToggleWipe, Qt::NoModifier, Qt::Key_W);
    registerKeybind(kShortcutGroupViewer, kShortcutIDCenterWipe, kShortcutDescCenterWipe, Qt::ShiftModifier, Qt::Key_F);

    registerKeybind(kShortcutGroupViewer, kShortcutIDNextLayer, kShortcutDescNextLayer, Qt::NoModifier, Qt::Key_PageDown);
    registerKeybind(kShortcutGroupViewer, kShortcutIDPrevLayer, kShortcutDescPrevLayer, Qt::NoModifier, Qt::Key_PageUp);
    registerKeybind(kShortcutGroupViewer, kShortcutIDSwitchInputAAndB, kShortcutDescSwitchInputAAndB, Qt::NoModifier, Qt::Key_Return);

    registerKeybind(kShortcutGroupViewer, kShortcutIDPrevView, kShortcutDescPrevView, Qt::NoModifier, Qt::Key_Semicolon);
    registerKeybind(kShortcutGroupViewer, kShortcutIDNextView, kShortcutDescNextView, Qt::NoModifier, Qt::Key_Apostrophe);

    registerMouseShortcut(kShortcutGroupViewer, kShortcutIDMousePickColor, kShortcutDescMousePickColor, Qt::ControlModifier, Qt::LeftButton);
    registerMouseShortcut(kShortcutGroupViewer, kShortcutIDMouseRectanglePick, kShortcutDescMouseRectanglePick, Qt::ShiftModifier | Qt::ControlModifier, Qt::LeftButton);
    registerMouseShortcut(kShortcutGroupViewer, kShortcutIDMousePickAlternateColor, kShortcutDescMousePickAlternateColor, Qt::ControlModifier | Qt::AltModifier, Qt::LeftButton);
    registerMouseShortcut(kShortcutGroupViewer, kShortcutIDMouseRectanglePickAlternate, kShortcutDescMouseRectanglePickAlternate, Qt::ShiftModifier | Qt::ControlModifier | Qt::AltModifier, Qt::LeftButton);

    // 3D viewer: the defaults are the Nuke preset, the default of the Viewer 3D Navigation preference.
    {
        const int preset = (int)Settings::eViewer3DNavigationNuke;
        _imp->addViewer3DMouseShortcut(kShortcutIDMouseViewer3DTumble, kShortcutDescMouseViewer3DTumble, eMouseGestureDrag, preset);
        _imp->addViewer3DMouseShortcut(kShortcutIDMouseViewer3DPan, kShortcutDescMouseViewer3DPan, eMouseGestureDrag, preset);
        _imp->addViewer3DMouseShortcut(kShortcutIDMouseViewer3DDolly, kShortcutDescMouseViewer3DDolly, eMouseGestureDrag, preset);
        _imp->addViewer3DMouseShortcut(kShortcutIDMouseViewer3DDollyWheel, kShortcutDescMouseViewer3DDollyWheel, eMouseGestureWheel, preset);
        _imp->addViewer3DMouseShortcut(kShortcutIDMouseViewer3DSelect, kShortcutDescMouseViewer3DSelect, eMouseGestureClick, preset);
        _imp->addViewer3DMouseShortcut(kShortcutIDMouseViewer3DAddToSelection, kShortcutDescMouseViewer3DAddToSelection, eMouseGestureClick, preset);
        _imp->addViewer3DMouseShortcut(kShortcutIDMouseViewer3DToggleSelection, kShortcutDescMouseViewer3DToggleSelection, eMouseGestureClick, preset);
        _imp->addViewer3DMouseShortcut(kShortcutIDMouseViewer3DUVRemoveFromSelection, kShortcutDescMouseViewer3DUVRemoveFromSelection, eMouseGestureClick, preset);
        _imp->addViewer3DMouseShortcut(kShortcutIDMouseViewer3DMarquee, kShortcutDescMouseViewer3DMarquee, eMouseGestureDrag, preset);
        _imp->addViewer3DMouseShortcut(kShortcutIDMouseViewer3DSetCloneSource, kShortcutDescMouseViewer3DSetCloneSource, eMouseGestureClick, preset);
        for (const Viewer3DKeyBinding& b : getViewer3DDefaultKeyBindings()) {
            if (b.altKey) {
                registerKeybind2(kShortcutGroupViewer3D, b.actionID, b.description, b.modifiers, b.key, b.altModifiers, b.altKey);
            } else {
                registerKeybind(kShortcutGroupViewer3D, b.actionID, b.description, b.modifiers, b.key);
            }
        }
        for (const SceneGraphBulkKeyBinding& b : getSceneGraphBulkKeyBindings()) {
            registerKeybind(kShortcutGroupViewer3D, b.actionID, b.description, Qt::NoModifier, Qt::Key(0));
        }
        for (const SceneGraphBulkKeyBinding& b : getSceneGraphFoldKeyBindings()) {
            registerKeybind(kShortcutGroupViewer3D, b.actionID, b.description, Qt::NoModifier, Qt::Key(0));
        }
    }

    ///Player
    registerKeybind(kShortcutGroupPlayer, kShortcutIDActionPlayerPrevious, kShortcutDescActionPlayerPrevious, Qt::NoModifier, Qt::Key_Left);
    registerKeybind(kShortcutGroupPlayer, kShortcutIDActionPlayerNext, kShortcutDescActionPlayerNext, Qt::NoModifier, Qt::Key_Right);
    registerKeybind(kShortcutGroupPlayer, kShortcutIDActionPlayerBackward, kShortcutDescActionPlayerBackward, Qt::NoModifier, Qt::Key_J);
    registerKeybind(kShortcutGroupPlayer, kShortcutIDActionPlayerForward, kShortcutDescActionPlayerForward, Qt::NoModifier, Qt::Key_L);
    registerKeybind(kShortcutGroupPlayer, kShortcutIDActionPlayerStop, kShortcutDescActionPlayerStop, Qt::NoModifier, Qt::Key_K);
    registerKeybind(kShortcutGroupPlayer, kShortcutIDActionPlayerPrevIncr, kShortcutDescActionPlayerPrevIncr, Qt::ShiftModifier, Qt::Key_Left);
    registerKeybind(kShortcutGroupPlayer, kShortcutIDActionPlayerNextIncr, kShortcutDescActionPlayerNextIncr, Qt::ShiftModifier, Qt::Key_Right);
    registerKeybind(kShortcutGroupPlayer, kShortcutIDActionPlayerPrevKF, kShortcutDescActionPlayerPrevKF, Qt::ShiftModifier | Qt::ControlModifier, Qt::Key_Left);
    registerKeybind(kShortcutGroupPlayer, kShortcutIDActionPlayerNextKF, kShortcutDescActionPlayerNextKF, Qt::ShiftModifier | Qt::ControlModifier, Qt::Key_Right);
    registerKeybind(kShortcutGroupPlayer, kShortcutIDActionPlayerFirst, kShortcutDescActionPlayerFirst, Qt::ControlModifier, Qt::Key_Left);
    registerKeybind(kShortcutGroupPlayer, kShortcutIDActionPlayerLast, kShortcutDescActionPlayerLast, Qt::ControlModifier, Qt::Key_Right);

    registerKeybind(kShortcutGroupPlayer, kShortcutIDActionPlayerPlaybackIn, kShortcutDescActionPlayerPlaybackIn, Qt::AltModifier, Qt::Key_I);
    registerKeybind(kShortcutGroupPlayer, kShortcutIDActionPlayerPlaybackOut, kShortcutDescActionPlayerPlaybackOut, Qt::AltModifier, Qt::Key_O);

    /// Nodegraph
    registerKeybind(kShortcutGroupNodegraph, kShortcutIDActionGraphRearrangeNodes, kShortcutDescActionGraphRearrangeNodes, Qt::NoModifier, Qt::Key_L);
    registerKeybind(kShortcutGroupNodegraph, kShortcutIDActionGraphDisableNodes, kShortcutDescActionGraphDisableNodes, Qt::NoModifier, Qt::Key_D);
    registerKeybind(kShortcutGroupNodegraph, kShortcutIDActionGraphRemoveNodes, kShortcutDescActionGraphRemoveNodes, Qt::NoModifier, Qt::Key_Backspace);
    registerKeybind(kShortcutGroupNodegraph, kShortcutIDActionGraphShowLinkLines, kShortcutDescActionGraphShowLinkLines, Qt::ShiftModifier, Qt::Key_E);
    registerKeybind(kShortcutGroupNodegraph, kShortcutIDActionGraphShowGpuRegions, kShortcutDescActionGraphShowGpuRegions, Qt::ShiftModifier, Qt::Key_G);
    registerKeybind(kShortcutGroupNodegraph, kShortcutIDActionGraphNavigateDownstream, kShortcutDescActionGraphNavigateDownstram, Qt::NoModifier, Qt::Key_Down);
    registerKeybind(kShortcutGroupNodegraph, kShortcutIDActionGraphNavigateUpstream, kShortcutDescActionGraphNavigateUpstream, Qt::NoModifier, Qt::Key_Up);
    registerKeybind(kShortcutGroupNodegraph, kShortcutIDActionGraphSelectUp, kShortcutDescActionGraphSelectUp, Qt::ShiftModifier, Qt::Key_Up);
    registerKeybind(kShortcutGroupNodegraph, kShortcutIDActionGraphSelectAllUpstream, kShortcutDescActionGraphSelectAllUpstream, Qt::NoModifier, Qt::Key_E);
    registerKeybind(kShortcutGroupNodegraph, kShortcutIDActionGraphSelectDown, kShortcutDescActionGraphSelectDown, Qt::ShiftModifier, Qt::Key_Down);
    registerKeybind(kShortcutGroupNodegraph, kShortcutIDActionGraphSelectAll, kShortcutDescActionGraphSelectAll, Qt::ControlModifier, Qt::Key_A);
    registerKeybind(kShortcutGroupNodegraph, kShortcutIDActionGraphSelectAllVisible, kShortcutDescActionGraphSelectAllVisible, Qt::ShiftModifier | Qt::ControlModifier, Qt::Key_A);
    registerKeybind(kShortcutGroupNodegraph, kShortcutIDActionGraphHideInputs, kShortcutDescActionGraphHideInputs, Qt::AltModifier, Qt::Key_H);
    registerKeybind(kShortcutGroupNodegraph, kShortcutIDActionGraphSwitchInputs, kShortcutDescActionGraphSwitchInputs, Qt::ShiftModifier, Qt::Key_X);
    registerKeybind(kShortcutGroupNodegraph, kShortcutIDActionGraphCopy, kShortcutDescActionGraphCopy, Qt::ControlModifier, Qt::Key_C);
    registerKeybind(kShortcutGroupNodegraph, kShortcutIDActionGraphPaste, kShortcutDescActionGraphPaste, Qt::ControlModifier, Qt::Key_V);
    registerKeybind(kShortcutGroupNodegraph, kShortcutIDActionGraphCut, kShortcutDescActionGraphCut, Qt::ControlModifier, Qt::Key_X);
    registerKeybind(kShortcutGroupNodegraph, kShortcutIDActionGraphCreateLinkedNode, kShortcutDescActionGraphCreateLinkedNode, Qt::AltModifier, Qt::Key_K);
    registerKeybind(kShortcutGroupNodegraph, kShortcutIDActionGraphUnlinkNode, kShortcutDescActionGraphUnlinkNode, Qt::AltModifier | Qt::ShiftModifier, Qt::Key_K);
    registerKeybind(kShortcutGroupNodegraph, kShortcutIDActionGraphDuplicate, kShortcutDescActionGraphDuplicate, Qt::AltModifier, Qt::Key_C);
    registerKeybind(kShortcutGroupNodegraph, kShortcutIDActionGraphForcePreview, kShortcutDescActionGraphForcePreview, Qt::ShiftModifier, Qt::Key_P);
    registerKeybind(kShortcutGroupNodegraph, kShortcutIDActionGraphTogglePreview, kShortcutDescActionGraphToggleAutoPreview, Qt::AltModifier, Qt::Key_P);
    registerKeybind(kShortcutGroupNodes, kShortcutIDActionMergeMask, kShortcutDescActionMergeMask, Qt::NoModifier, Qt::Key_Semicolon);
    registerKeybind(kShortcutGroupNodes, kShortcutIDActionMergeStencil, kShortcutDescActionMergeStencil, Qt::NoModifier, Qt::Key_Apostrophe);
    registerKeybind(kShortcutGroupNodes, kShortcutIDActionMergeMaskAllLayers, kShortcutDescActionMergeMaskAllLayers, Qt::ShiftModifier, Qt::Key_Semicolon);
    registerKeybind(kShortcutGroupNodes, kShortcutIDActionMergeStencilAllLayers, kShortcutDescActionMergeStencilAllLayers, Qt::ShiftModifier, Qt::Key_Apostrophe);
    registerKeybind(kShortcutGroupNodegraph, kShortcutIDActionGraphToggleAutoPreview, kShortcutDescActionGraphToggleAutoPreview, Qt::NoModifier, (Qt::Key)0);
    registerKeybind(kShortcutGroupNodegraph, kShortcutIDActionGraphToggleAutoTurbo, kShortcutDescActionGraphToggleAutoTurbo, Qt::NoModifier, (Qt::Key)0);
    registerKeybind(kShortcutGroupNodegraph, kShortcutIDActionGraphTemplateDisplay, kShortcutDescActionGraphTemplateDisplay, Qt::NoModifier, (Qt::Key)0);
    registerKeybind(kShortcutGroupNodegraph, kShortcutIDActionGraphToolbarModeUniversal, kShortcutDescActionGraphToolbarModeUniversal, Qt::NoModifier, (Qt::Key)0);
    registerKeybind(kShortcutGroupNodegraph, kShortcutIDActionGraphToolbarModeUSD, kShortcutDescActionGraphToolbarModeUSD, Qt::NoModifier, (Qt::Key)0);
    registerKeybind(kShortcutGroupNodegraph, kShortcutIDActionGraphToolbarModeGeometry, kShortcutDescActionGraphToolbarModeGeometry, Qt::NoModifier, (Qt::Key)0);
    registerKeybind(kShortcutGroupNodegraph, kShortcutIDActionGraphFrameNodes, kShortcutDescActionGraphFrameNodes, Qt::NoModifier, Qt::Key_F);
    registerKeybind(kShortcutGroupNodegraph, kShortcutIDActionGraphNextMergeConflict, kShortcutDescActionGraphNextMergeConflict, Qt::AltModifier, Qt::Key_Down);
    registerKeybind(kShortcutGroupNodegraph, kShortcutIDActionGraphPreviousMergeConflict, kShortcutDescActionGraphPreviousMergeConflict, Qt::AltModifier, Qt::Key_Up);
    registerKeybind(kShortcutGroupNodegraph, kShortcutIDActionGraphNextComparisonChange, kShortcutDescActionGraphNextComparisonChange, Qt::AltModifier | Qt::ShiftModifier, Qt::Key_Down);
    registerKeybind(kShortcutGroupNodegraph, kShortcutIDActionGraphPreviousComparisonChange, kShortcutDescActionGraphPreviousComparisonChange, Qt::AltModifier | Qt::ShiftModifier, Qt::Key_Up);
    registerKeybind(kShortcutGroupNodegraph, kShortcutIDActionGraphShowCacheSize, kShortcutDescActionGraphShowCacheSize, Qt::NoModifier, (Qt::Key)0);
    registerKeybind(kShortcutGroupNodegraph, kShortcutIDActionGraphFindNode, kShortcutDescActionGraphFindNode, Qt::ControlModifier, Qt::Key_F);
    registerKeybind(kShortcutGroupNodegraph, kShortcutIDActionGraphCreateNode, kShortcutDescActionGraphCreateNode, Qt::NoModifier, Qt::Key_Tab);
    registerKeybind(kShortcutGroupNodegraph, kShortcutIDActionGraphRenameNode, kShortcutDescActionGraphRenameNode, Qt::NoModifier, Qt::Key_N);
    registerKeybind(kShortcutGroupNodegraph, kShortcutIDActionGraphExtractNode, kShortcutDescActionGraphExtractNode, Qt::ControlModifier | Qt::ShiftModifier,
                    Qt::Key_X);
    registerKeybind(kShortcutGroupNodegraph, kShortcutIDActionGraphMakeGroup, kShortcutDescActionGraphMakeGroup, Qt::ControlModifier,
                    Qt::Key_G);
    registerKeybind(kShortcutGroupNodegraph, kShortcutIDActionGraphExpandGroup, kShortcutDescActionGraphExpandGroup, Qt::ControlModifier | Qt::AltModifier,
                    Qt::Key_G);
    registerKeybind(kShortcutGroupNodegraph, kShortcutIDActionGraphAnchor, kShortcutDescActionGraphAnchor, Qt::NoModifier, Qt::Key_A);
    registerKeybind(kShortcutGroupNodegraph, kShortcutIDActionGraphCreateAnchor, kShortcutDescActionGraphCreateAnchor, Qt::NoModifier, (Qt::Key)0);
    registerKeybind(kShortcutGroupNodegraph, kShortcutIDActionGraphCreateAnchorLink, kShortcutDescActionGraphCreateAnchorLink, Qt::NoModifier, (Qt::Key)0);
    registerKeybind(kShortcutGroupNodegraph, kShortcutIDActionGraphCreateLocalLink, kShortcutDescActionGraphCreateLocalLink, Qt::AltModifier | Qt::ShiftModifier, Qt::Key_L);

    registerKeybind(kShortcutGroupNodegraph, kShortcutIDActionGraphJumpToAnchor, kShortcutDescActionGraphJumpToAnchor, Qt::AltModifier, Qt::Key_J);
    registerKeybind(kShortcutGroupNodegraph, kShortcutIDActionGraphCycleAnchorLinks, kShortcutDescActionGraphCycleAnchorLinks, Qt::AltModifier, Qt::Key_L);
    registerKeybind(kShortcutGroupNodegraph, kShortcutIDActionGraphFindAnchor, kShortcutDescActionGraphFindAnchor, Qt::AltModifier, Qt::Key_A);
    registerKeybind(kShortcutGroupNodegraph, kShortcutIDActionGraphLinkToAnchor, kShortcutDescActionGraphLinkToAnchor, Qt::AltModifier | Qt::ShiftModifier, Qt::Key_A);
    registerKeybind(kShortcutGroupNodegraph, kShortcutIDActionGraphLabelLarge, kShortcutDescActionGraphLabelLarge, Qt::ShiftModifier, Qt::Key_M);
    registerKeybind(kShortcutGroupNodegraph, kShortcutIDActionGraphLabelMedium, kShortcutDescActionGraphLabelMedium, Qt::ShiftModifier, Qt::Key_N);
    registerKeybind(kShortcutGroupNodegraph, kShortcutIDActionGraphLabelSmall, kShortcutDescActionGraphLabelSmall, Qt::ShiftModifier, Qt::Key_B);
    registerKeybind(kShortcutGroupNodegraph, kShortcutIDActionGraphAppendToLabel, kShortcutDescActionGraphAppendToLabel, Qt::ControlModifier, Qt::Key_M);
    registerKeybind(kShortcutGroupNodegraph, kShortcutIDActionGraphNavigateBack, kShortcutDescActionGraphNavigateBack, Qt::AltModifier, Qt::Key_Z);
    registerKeybind(kShortcutGroupNodegraph, kShortcutIDActionGraphNavigateForward, kShortcutDescActionGraphNavigateForward, Qt::AltModifier | Qt::ShiftModifier, Qt::Key_Z);
    registerKeybind(kShortcutGroupNodegraph, kShortcutIDActionGraphConnectSelectedToLast, kShortcutDescActionGraphConnectSelectedToLast, Qt::NoModifier, Qt::Key_Y);
    registerKeybind(kShortcutGroupNodegraph, kShortcutIDActionGraphConnectLastToSelected, kShortcutDescActionGraphConnectLastToSelected, Qt::ShiftModifier, Qt::Key_Y);
    registerKeybind(kShortcutGroupNodegraph, kShortcutIDActionGraphFeedFirstIntoLater, kShortcutDescActionGraphFeedFirstIntoLater, Qt::NoModifier, Qt::Key_U);
    registerKeybind(kShortcutGroupNodegraph, kShortcutIDActionGraphFeedLastIntoOthers, kShortcutDescActionGraphFeedLastIntoOthers, Qt::ShiftModifier, Qt::Key_U);

    registerKeybind(kShortcutGroupNodegraph, kShortcutIDActionGraphOpenNodePanel, kShortcutDescActionGraphOpenNodePanel, Qt::NoModifier, Qt::Key_Return);


    ///CurveEditor
    registerKeybind(kShortcutGroupCurveEditor, kShortcutIDActionCurveEditorRemoveKeys, kShortcutDescActionCurveEditorRemoveKeys, Qt::NoModifier, Qt::Key_Backspace);
    registerKeybind(kShortcutGroupCurveEditor, kShortcutIDActionCurveEditorConstant, kShortcutDescActionCurveEditorConstant, Qt::NoModifier, Qt::Key_K);
    registerKeybind(kShortcutGroupCurveEditor, kShortcutIDActionCurveEditorSmooth, kShortcutDescActionCurveEditorSmooth, Qt::NoModifier, Qt::Key_Z);
    registerKeybind(kShortcutGroupCurveEditor, kShortcutIDActionCurveEditorLinear, kShortcutDescActionCurveEditorLinear, Qt::NoModifier, Qt::Key_L);
    registerKeybind(kShortcutGroupCurveEditor, kShortcutIDActionCurveEditorCatmullrom, kShortcutDescActionCurveEditorCatmullrom, Qt::NoModifier, Qt::Key_R);
    registerKeybind(kShortcutGroupCurveEditor, kShortcutIDActionCurveEditorCubic, kShortcutDescActionCurveEditorCubic, Qt::NoModifier, Qt::Key_C);
    registerKeybind(kShortcutGroupCurveEditor, kShortcutIDActionCurveEditorHorizontal, kShortcutDescActionCurveEditorHorizontal, Qt::NoModifier, Qt::Key_H);
    registerKeybind(kShortcutGroupCurveEditor, kShortcutIDActionCurveEditorBreak, kShortcutDescActionCurveEditorBreak, Qt::NoModifier, Qt::Key_X);
    registerKeybind(kShortcutGroupCurveEditor, kShortcutIDActionCurveEditorFree, kShortcutDescActionCurveEditorFree, Qt::NoModifier, (Qt::Key)0);
    registerKeybind(kShortcutGroupCurveEditor, kShortcutIDActionCurveEditorJoin, kShortcutDescActionCurveEditorJoin, Qt::ShiftModifier, Qt::Key_X);
    registerKeybind(kShortcutGroupCurveEditor, kShortcutIDActionCurveEditorSelectAll, kShortcutDescActionCurveEditorSelectAll, Qt::ControlModifier, Qt::Key_A);
    registerKeybind(kShortcutGroupCurveEditor, kShortcutIDActionCurveEditorCenterAll, kShortcutDescActionCurveEditorCenterAll
                    , Qt::NoModifier, Qt::Key_A);
    registerKeybind(kShortcutGroupCurveEditor, kShortcutIDActionCurveEditorCenter, kShortcutDescActionCurveEditorCenter
                    , Qt::NoModifier, Qt::Key_F);
    registerKeybind(kShortcutGroupCurveEditor, kShortcutIDActionCurveEditorCopy, kShortcutDescActionCurveEditorCopy, Qt::ControlModifier, Qt::Key_C);
    registerKeybind(kShortcutGroupCurveEditor, kShortcutIDActionCurveEditorPaste, kShortcutDescActionCurveEditorPaste, Qt::ControlModifier, Qt::Key_V);

    // Dope Sheet Editor
    registerKeybind(kShortcutGroupDopeSheetEditor, kShortcutIDActionDopeSheetEditorDeleteKeys, kShortcutDescActionDopeSheetEditorDeleteKeys, Qt::NoModifier, Qt::Key_Backspace);
    registerKeybind(kShortcutGroupDopeSheetEditor, kShortcutIDActionDopeSheetEditorFrameSelection, kShortcutDescActionDopeSheetEditorFrameSelection, Qt::NoModifier, Qt::Key_F);
    registerKeybind(kShortcutGroupDopeSheetEditor, kShortcutIDActionDopeSheetEditorSelectAllKeyframes, kShortcutDescActionDopeSheetEditorSelectAllKeyframes, Qt::ControlModifier, Qt::Key_A);

    registerKeybind(kShortcutGroupDopeSheetEditor, kShortcutIDActionCurveEditorConstant, kShortcutDescActionCurveEditorConstant, Qt::NoModifier, Qt::Key_K);
    registerKeybind(kShortcutGroupDopeSheetEditor, kShortcutIDActionCurveEditorSmooth, kShortcutDescActionCurveEditorSmooth, Qt::NoModifier, Qt::Key_Z);
    registerKeybind(kShortcutGroupDopeSheetEditor, kShortcutIDActionCurveEditorLinear, kShortcutDescActionCurveEditorLinear, Qt::NoModifier, Qt::Key_L);
    registerKeybind(kShortcutGroupDopeSheetEditor, kShortcutIDActionCurveEditorCatmullrom, kShortcutDescActionCurveEditorCatmullrom, Qt::NoModifier, Qt::Key_R);
    registerKeybind(kShortcutGroupDopeSheetEditor, kShortcutIDActionCurveEditorCubic, kShortcutDescActionCurveEditorCubic, Qt::NoModifier, Qt::Key_C);
    registerKeybind(kShortcutGroupDopeSheetEditor, kShortcutIDActionCurveEditorHorizontal, kShortcutDescActionCurveEditorHorizontal, Qt::NoModifier, Qt::Key_H);
    registerKeybind(kShortcutGroupDopeSheetEditor, kShortcutIDActionCurveEditorBreak, kShortcutDescActionCurveEditorBreak, Qt::NoModifier, Qt::Key_X);
    registerKeybind(kShortcutGroupDopeSheetEditor, kShortcutIDActionCurveEditorFree, kShortcutDescActionCurveEditorFree, Qt::NoModifier, (Qt::Key)0);

    registerKeybind(kShortcutGroupDopeSheetEditor, kShortcutIDActionDopeSheetEditorCopySelectedKeyframes, kShortcutDescActionDopeSheetEditorCopySelectedKeyframes, Qt::ControlModifier, Qt::Key_C);
    registerKeybind(kShortcutGroupDopeSheetEditor, kShortcutIDActionDopeSheetEditorPasteKeyframes, kShortcutDescActionDopeSheetEditorPasteKeyframes, Qt::ControlModifier, Qt::Key_V);
    registerKeybind(kShortcutGroupDopeSheetEditor, kShortcutIDActionDopeSheetEditorPasteKeyframesAbsolute, kShortcutDescActionDopeSheetEditorPasteKeyframesAbsolute, Qt::ControlModifier | Qt::ShiftModifier, Qt::Key_V);

    //Script editor
    registerKeybindWithMask(kShortcutGroupScriptEditor, kShortcutIDActionScriptEditorPrevScript, kShortcutDescActionScriptEditorPrevScript, Qt::ControlModifier, Qt::Key_BracketLeft, Qt::ShiftModifier | Qt::AltModifier);
    registerKeybindWithMask(kShortcutGroupScriptEditor, kShortcutIDActionScriptEditorNextScript, kShortcutDescActionScriptEditorNextScript, Qt::ControlModifier, Qt::Key_BracketRight, Qt::ShiftModifier | Qt::AltModifier);
    registerKeybind(kShortcutGroupScriptEditor, kShortcutIDActionScriptEditorClearHistory, kShortcutDescActionScriptEditorClearHistory, Qt::NoModifier, (Qt::Key)0);
    registerKeybind(kShortcutGroupScriptEditor, kShortcutIDActionScriptExecScript, kShortcutDescActionScriptExecScript, Qt::ControlModifier, Qt::Key_Return);
    registerKeybind(kShortcutGroupScriptEditor, kShortcutIDActionScriptClearOutput, kShortcutDescActionScriptClearOutput, Qt::ControlModifier, Qt::Key_Backspace);
    registerKeybind(kShortcutGroupScriptEditor, kShortcutIDActionScriptShowOutput, kShortcutDescActionScriptShowOutput, Qt::NoModifier, (Qt::Key)0);
} // populateShortcuts

std::list<QKeySequence>
GuiApplicationManager::getKeySequenceForAction(const QString & group,
                                               const QString & actionID) const
{
    std::list<QKeySequence> ret;
    AppShortcuts::const_iterator foundGroup = _imp->_actionShortcuts.find(group);

    if ( foundGroup != _imp->_actionShortcuts.end() ) {
        GroupShortcuts::const_iterator found = foundGroup->second.find(actionID);
        if ( found != foundGroup->second.end() ) {
            const KeyBoundAction* ka = dynamic_cast<const KeyBoundAction*>(found->second);
            if (ka) {
                assert( ka->modifiers.size() == ka->currentShortcut.size() );

                std::list<Qt::Key>::const_iterator sit = ka->currentShortcut.begin();
                for (std::list<Qt::KeyboardModifiers>::const_iterator it = ka->modifiers.begin(); it != ka->modifiers.end(); ++it, ++sit) {
                    ret.push_back( makeKeySequence(*it, *sit) );
                }
            }
        }
    }

    return ret;
}

const std::map<QString, std::map<QString, BoundAction*> > &
GuiApplicationManager::getAllShortcuts() const
{
    return _imp->_actionShortcuts;
}

void
GuiApplicationManager::addShortcutAction(const QString & group,
                                         const QString & actionID,
                                         ActionWithShortcut* action)
{
    AppShortcuts::iterator foundGroup = _imp->_actionShortcuts.find(group);

    if ( foundGroup != _imp->_actionShortcuts.end() ) {
        GroupShortcuts::iterator found = foundGroup->second.find(actionID);
        if ( found != foundGroup->second.end() ) {
            KeyBoundAction* ka = dynamic_cast<KeyBoundAction*>(found->second);
            if (ka) {
                ka->actions.push_back(action);

                return;
            }
        }
    }
}

void
GuiApplicationManager::removeShortcutAction(const QString & group,
                                            const QString & actionID,
                                            QAction* action)
{
    AppShortcuts::iterator foundGroup = _imp->_actionShortcuts.find(group);

    if ( foundGroup != _imp->_actionShortcuts.end() ) {
        GroupShortcuts::iterator found = foundGroup->second.find(actionID);
        if ( found != foundGroup->second.end() ) {
            KeyBoundAction* ka = dynamic_cast<KeyBoundAction*>(found->second);
            if (ka) {
                std::list<ActionWithShortcut*>::iterator foundAction = std::find(ka->actions.begin(), ka->actions.end(), action);
                if ( foundAction != ka->actions.end() ) {
                    ka->actions.erase(foundAction);

                    return;
                }
            }
        }
    }
}

void
GuiApplicationManager::notifyShortcutChanged(KeyBoundAction* action)
{
    action->updateActionsShortcut();
    for (AppShortcuts::iterator it = _imp->_actionShortcuts.begin(); it != _imp->_actionShortcuts.end(); ++it) {
        if ( it->first.startsWith( QString::fromUtf8(kShortcutGroupNodes) ) ) {
            for (GroupShortcuts::iterator it2 = it->second.begin(); it2 != it->second.end(); ++it2) {
                if (it2->second == action) {
                    const PluginsMap & allPlugins = getPluginsList();
                    PluginsMap::const_iterator found = allPlugins.find( it2->first.toStdString() );
                    if ( found != allPlugins.end() ) {
                        assert(found->second.size() > 0);
                        ( *found->second.rbegin() )->setHasShortcut( !action->currentShortcut.empty() );
                    }
                    refreshNodesMenuPluginProperties(it2->first);
                    break;
                }
            }
        }
    }
}

void
GuiApplicationManager::showErrorLog()
{
    hideSplashScreen();
    GuiAppInstance* app = dynamic_cast<GuiAppInstance*>( getTopLevelInstance().get() );
    if (app) {
        app->getGui()->showErrorLog();
    }
}

void
GuiApplicationManager::clearLastRenderedTextures()
{
    const AppInstanceVec& instances = getAppInstances();

    for (AppInstanceVec::const_iterator it = instances.begin(); it != instances.end(); ++it) {
        GuiAppInstance* guiApp = dynamic_cast<GuiAppInstance*>( it->get() );
        if (guiApp) {
            guiApp->clearAllLastRenderedImages();
        }
    }
}

void
GuiApplicationManager::releaseSceneViewEngines(bool keptOnly)
{
    const AppInstanceVec& instances = getAppInstances();

    for (AppInstanceVec::const_iterator it = instances.begin(); it != instances.end(); ++it) {
        GuiAppInstance* guiApp = dynamic_cast<GuiAppInstance*>(it->get());
        Gui* gui = guiApp ? guiApp->getGui() : nullptr;
        if (!gui) {
            continue;
        }
        const std::list<ViewerTab*> viewers = gui->getViewersList_mt_safe();
        for (ViewerTab* viewer : viewers) {
            SceneViewport* view = viewer->getSceneViewport();
            if (!view) {
                continue;
            }
            const std::string renderer = view->getRenderer().getActiveRendererId();
            // The delegates other than Storm and Natron Utility hold host memory, not the GPU's, but
            // the Storm engine kept behind one does.
            const bool storm = RenderDelegates::isStorm(renderer);
            if ((!storm || !keptOnly) && (storm || view->getRenderer().hasEngine())) {
                view->releaseEngine();
            }
            if (!keptOnly && (renderer == kRenderDelegateUtilityId)) {
                // Its engine gives its GPU memory back on its own worker; the hand-off lives in this view's context.
                view->releaseDeviceUpload();
            }
        }
    }
}

bool
GuiApplicationManager::isNodeClipBoardEmpty() const
{
    return _imp->_nodeCB.isEmpty();
}

NodeClipBoard&
GuiApplicationManager::getNodeClipBoard()
{
    return _imp->_nodeCB;
}

void
GuiApplicationManager::clearNodeClipBoard()
{
    _imp->_nodeCB.nodes.clear();
    _imp->_nodeCB.sourceNodes.clear();
    _imp->_nodeCB.sourceProject.clear();
}

///The symbol has been generated by Shiboken in  Engine/NatronEngine/natronengine_module_wrapper.cpp
extern "C"
{
PyObject* PyInit_NatronGui();
}


void
GuiApplicationManager::initBuiltinPythonModules()
{
    AppManager::initBuiltinPythonModules();

    int ret = PyImport_AppendInittab(NATRON_GUI_PYTHON_MODULE_NAME, &PyInit_NatronGui);
    if (ret == -1) {
        throw std::runtime_error("Failed to initialize built-in Python module.");
    }
}

void
GuiApplicationManager::addCommand(const QString& grouping,
                                  const std::string& pythonFunction,
                                  Qt::Key key,
                                  const Qt::KeyboardModifiers& modifiers)
{
    QStringList split = grouping.split( QLatin1Char('/') );

    if ( grouping.isEmpty() || split.isEmpty() ) {
        return;
    }
    PythonUserCommand c;
    c.grouping = grouping;
    c.pythonFunction = pythonFunction;
    c.key = key;
    c.modifiers = modifiers;
    _imp->pythonCommands.push_back(c);

    const QString groupID = QString::fromUtf8(kShortcutGroupGlobal);
    const QString actionID = split[split.size() - 1];
    BoundAction* existing = 0;
    {
        AppShortcuts::iterator foundGroup = _imp->_actionShortcuts.find(groupID);
        if (foundGroup != _imp->_actionShortcuts.end()) {
            GroupShortcuts::iterator foundAction = foundGroup->second.find(actionID);
            if (foundAction != foundGroup->second.end()) {
                existing = foundAction->second;
            }
        }
    }
    registerKeybind(kShortcutGroupGlobal, actionID.toStdString(), actionID.toStdString(), modifiers, key);

    std::list<Gui*> guis;
    const AppInstanceVec& instances = getAppInstances();
    for (AppInstanceVec::const_iterator it = instances.begin(); it != instances.end(); ++it) {
        GuiAppInstance* guiApp = dynamic_cast<GuiAppInstance*>(it->get());
        if (guiApp && guiApp->getGui()) {
            guis.push_back(guiApp->getGui());
        }
    }
    if (guis.empty()) {
        // Windows built later pick the command up from pythonCommands.
        return;
    }

    // loadShortcuts() ran before any window existed, so a keybind registered now must read
    // its saved user override itself.
    if (!existing) {
        AppShortcuts::iterator foundGroup = _imp->_actionShortcuts.find(groupID);
        GroupShortcuts::iterator foundAction = foundGroup->second.find(actionID);
        QSettings settings(QString::fromUtf8(NATRON_ORGANIZATION_NAME), QString::fromUtf8(NATRON_APPLICATION_NAME));
        settings.beginGroup(groupID);
        restoreSavedShortcut(settings, groupID, actionID, foundAction->second);
        settings.endGroup();
        KeyBoundAction* kAction = dynamic_cast<KeyBoundAction*>(foundAction->second);
        if (kAction) {
            notifyShortcutChanged(kAction);
        }
    }

    for (std::list<Gui*>::const_iterator it = guis.begin(); it != guis.end(); ++it) {
        (*it)->addMenuEntry(grouping, pythonFunction, key, modifiers);
    }
}

const std::list<PythonUserCommand>&
GuiApplicationManager::getUserPythonCommands() const
{
    return _imp->pythonCommands;
}

void
GuiApplicationManager::reloadStylesheets()
{
    _imp->themeReloadTimer.start();
}

void
GuiApplicationManager::onThemeReloadTimerTriggered()
{
    // Themed pixmaps are keyed by colour, so the old theme's entries would never be hit again.
    QPixmapCache::clear();
    _imp->createColorPickerCursor();
    _imp->createLinkToCursor();
    _imp->createLinkMultCursor();

    const AppInstanceVec& instances = getAppInstances();

    for (AppInstanceVec::const_iterator it = instances.begin(); it != instances.end(); ++it) {
        GuiAppInstance* guiApp = dynamic_cast<GuiAppInstance*>( it->get() );
        if (guiApp) {
            guiApp->reloadStylesheet();
        }
    }

    Q_EMIT themeChanged();

    // Colours that are not in the stylesheet (curve editor, timeline, script editor) and
    // ThemedIcon icons are read at paint time; when the stylesheet itself did not change,
    // nothing else would repaint them.
    const QWidgetList widgets = QApplication::allWidgets();
    for (QWidgetList::const_iterator it = widgets.begin(); it != widgets.end(); ++it) {
        (*it)->update();
    }
}

void
GuiApplicationManager::reloadScriptEditorFonts()
{
    const AppInstanceVec& instances = getAppInstances();

    for (AppInstanceVec::const_iterator it = instances.begin(); it != instances.end(); ++it) {
        GuiAppInstance* guiApp = dynamic_cast<GuiAppInstance*>( it->get() );
        if (guiApp) {
            guiApp->reloadScriptEditorFonts();
        }
    }
}

NATRON_NAMESPACE_EXIT
