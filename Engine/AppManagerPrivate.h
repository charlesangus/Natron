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

#ifndef Engine_AppManagerPrivate_h
#define Engine_AppManagerPrivate_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <atomic>
#include <list>
#include <map>
#include <memory>
#include <string>
#include <vector>

#include <QAtomicInt>
#include <QCoreApplication>
#include <QMutex>
#include <QString>
#include <QStringList>
#include <QtGlobal> // for Q_OS_*

#if defined(Q_OS_LINUX) || defined(Q_OS_FREEBSD)
#include "Engine/OSGLContext_wayland.h"
#include "Engine/OSGLContext_x11.h"
#endif

#include "Engine/AppManager.h"
#include "Engine/Cache.h"
#include "Engine/DeepImageCacheEntry.h"
#include "Engine/FrameEntry.h"
#include "Engine/GPUContextPool.h"
#include "Engine/GenericSchedulerThreadWatcher.h"
#include "Engine/GeoDetailCacheEntry.h"
#include "Engine/GpuContext.h"
#include "Engine/Image.h"
#include "Engine/NotificationCenter.h"
#include "Engine/TLSHolder.h"

#include "Engine/EngineFwd.h"

NATRON_NAMESPACE_ENTER

struct AppManagerPrivate
{
    Q_DECLARE_TR_FUNCTIONS(AppManagerPrivate)

public:
    typedef Cache<Image> ImageCache;
    typedef std::shared_ptr<ImageCache> ImageCachePtr;
    typedef Cache<FrameEntry> FrameEntryCache;
    typedef std::shared_ptr<FrameEntryCache> FrameEntryCachePtr;
    typedef Cache<GeoDetailCacheEntry> GeoDetailCache;
    typedef std::shared_ptr<GeoDetailCache> GeoDetailCachePtr;

    AppTLS globalTLS;
    AppManager::AppTypeEnum _appType; //< the type of app
    mutable QMutex _appInstancesMutex;
    std::vector<AppInstancePtr> _appInstances; //< the instances mapped against their ID
    int _availableID; //< the ID for the next instance
    int _topLevelInstanceID; //< the top level app ID
    SettingsPtr _settings; //< app settings
    std::vector<Format> _formats; //<a list of the "base" formats available in the application
    PluginsMap _plugins; //< list of the plugins
    // Lowercased alias -> plug-in ID; see AppManager::registerPluginAlias().
    std::map<std::string, std::string> _pluginAliases;
    std::unique_ptr<OfxHost> ofxHost; //< OpenFX host
    std::unique_ptr<KnobFactory> _knobFactory; //< knob maker
    ImageCachePtr _nodeCache; //< Images cache
    FrameEntryCachePtr _viewerCache; //< Viewer textures cache
    GeoDetailCachePtr _geoDetailCache; //< Geometry cache, own memory budget separate from _nodeCache
    mutable QMutex diskCachesLocationMutex;
    QString diskCachesLocation;
    std::unique_ptr<ProcessInputChannel> _backgroundIPC; //< object used to communicate with the main app
    //if this app is background, see the ProcessInputChannel def
    bool _loaded; //< true when the first instance is completely loaded.
    bool terminationRequested = false; //< requestTermination() has run, main thread only
    bool loadFailed = false; //< loadFromArgs() stopped on an error, main thread only
    QString _binaryPath; //< the path to the application's binary

    // Sticky: once a headless render has failed, this stays true for the
    // remainder of the process, even after the AppInstance that observed the
    // failure has been torn down (background-autorun instances are quit and
    // destroyed before AppManager::load() returns to main()).
    mutable QMutex renderFailedMutex;
    bool renderFailed;
    U64 _nodesGlobalMemoryUse; //< how much memory all the nodes are using (besides the cache)
    mutable QMutex errorLogMutex;
    std::list<LogEntry> errorLog;
    std::unique_ptr<NotificationCenter> notificationCenter;
    size_t maxCacheFiles; //< the maximum number of files the application can open for caching. This is the hard limit * 0.9
    size_t currentCacheFilesCount; //< the number of cache files currently opened in the application
    mutable QMutex currentCacheFilesCountMutex; //< protects currentCacheFilesCount
    int idealThreadCount; // return value of QThread::idealThreadCount() cached here
    int nThreadsToRender; // the value held by the corresponding Knob in the Settings, stored here for faster access (3 RW lock vs 1 mutex here)
    int nThreadsPerEffect;  // the value held by the corresponding Knob in the Settings, stored here for faster access (3 RW lock vs 1 mutex here)
    bool useThreadPool; // whether the multi-thread suite should use the global thread pool (of QtConcurrent) or not
    mutable QMutex nThreadsMutex; // protects nThreadsToRender & nThreadsPerEffect & useThreadPool

    // Created once the settings are loaded; destroyed with the private data.
    std::unique_ptr<GpuContext> gpuContext;

    // Declared after gpuContext, so that it goes first: its images return their buffers to the runtime's pool.
    std::mutex deviceTierMutex;
    CacheDeviceTierPtr deviceTier;

    //The idea here is to keep track of the number of threads launched by Natron (except the ones of the global thread pool of QtConcurrent)
    //So that we can properly have an estimation of how much the cores of the CPU are used.
    //This method has advantages and drawbacks:
    // Advantages:
    // - This is quick and fast
    // - This very well describes the render activity of Natron
    //
    // Disadvantages:
    // - This only takes into account the current Natron process and disregard completely CPU activity.
    // - We might count a thread that is actually waiting in a mutex as a running thread
    // Another method could be to analyse all cores running, but this is way more expensive and would impair performances.
    QAtomicInt runningThreadsCount;

    ///Python needs wide strings as from Python 3.x onwards everything is unicode based
#if PY_MAJOR_VERSION >= 3
    // Python 3
    std::vector<wchar_t*> commandLineArgsWideOriginal; // must be free'd on exit
    std::vector<wchar_t*> commandLineArgsWide; // a copy of the above, may be modified
#endif
    std::vector<char*> commandLineArgsUtf8Original; // must be free'd on exit
    std::vector<char*> commandLineArgsUtf8; // a copy of the above, may be modified

    //  QCoreApplication will hold a reference to that int until QCoreApplication destructor is invoked.
    //  Thus ensure that the QCoreApplication is destroyed before AppManager itself
    int nArgs;

    PyObject* mainModule;
    PyThreadState* mainThreadState;

#ifdef USE_NATRON_GIL
    QMutex natronPythonGIL;
#endif

#ifdef Q_OS_WIN32
    //On Windows only, track the UNC path we came across because the WIN32 API does not provide any function to map
    //from UNC path to path with drive letter.
    std::map<QChar, QString> uncPathMapping;
#endif

    // Copy of the setting knob for faster access from OfxImage constructor
    bool pluginsUseInputImageCopyToRender;

    // True if we can use OpenGL
    struct OpenGLRequirementsData
    {
        QString error;
        bool hasRequirements;

        OpenGLRequirementsData()
        : error()
        , hasRequirements(false)
        {

        }
    };
    std::map<OpenGLRequirementsTypeEnum, OpenGLRequirementsData> glRequirements;
    bool glHasTextureFloat;
    bool hasInitializedOpenGLFunctions;
    mutable QMutex openGLFunctionsMutex;

    bool onWayland;

#ifdef Q_OS_WIN32
    std::unique_ptr<OSGLContext_wgl_data> wglInfo;
#endif
#if defined(Q_OS_LINUX) || defined(Q_OS_FREEBSD)
    std::unique_ptr<OSGLContext_egl_data> eglInfo;

    std::unique_ptr<OSGLContext_glx_data> glxInfo;
#endif

    std::unique_ptr<GPUContextPool> renderingContextPool;
    mutable QMutex renderSchedulerMutex;
    RenderSchedulerPtr renderScheduler;
    std::list<OpenGLRendererInfo> openGLRenderers;
    bool openGLRenderersProbed = false;
    std::unique_ptr<QCoreApplication> _qApp;

    QStringList pendingInitGuiDirs;
    bool initGuiScriptsRan = false;

public:
    AppManagerPrivate();

    ~AppManagerPrivate();

    void initProcessInputChannel(const QString & mainProcessServerName);

    void loadBuiltinFormats();

    void saveCaches();

    void restoreCaches();

    void addOpenGLRequirementsString(QString& str, OpenGLRequirementsTypeEnum type);

    // Fills openGLRenderers on the first call only. Probing binds GL contexts
    // of its own, so it runs during startup, before Qt creates any context,
    // and everything later reads the cached list.
    void probeOpenGLRenderersOnce();

    bool checkForCacheDiskStructure(const QString & cachePath, bool isTiled);

    void cleanUpCacheDiskStructure(const QString & cachePath, bool isTiled);

    /**
     * @brief Called on startup to initialize the max opened files
     **/
    void setMaxCacheFiles();

    Plugin* findPluginById(const QString& oldId, int major, int minor) const;

    void declareSettingsToPython();

    void initGl(bool checkRenderingReq);

    void initGLAPISpecific();

    void tearDownGL();

    void setViewerCacheTileSize();

    // Detaches the device tier from the image cache and empties it, before the GPU context it belongs to goes.
    void dropDeviceTier();

    void handleCommandLineArgs(int argc, char** argv);
    void handleCommandLineArgsW(int argc, wchar_t** argv);

    void copyUtf8ArgsToMembers(const std::vector<std::string>& utf8Args);
};

NATRON_NAMESPACE_EXIT

#endif // Engine_AppManagerPrivate_h

