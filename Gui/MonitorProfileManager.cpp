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

#include "MonitorProfileManager.h"

#include <string>

#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QGuiApplication>
#include <QSaveFile>
#include <QScreen>
#include <QThread>

#include "Engine/AppManager.h"
#include "Engine/Icc/IccCube.h"
#include "Engine/Icc/IccTransform.h"
#include "Engine/KnobFile.h"
#include "Engine/KnobTypes.h"
#include "Engine/StandardPaths.h"

#include "Gui/MonitorProfileColord.h"
#include "Gui/MonitorProfileX11.h"

NATRON_NAMESPACE_ENTER

namespace {

QString
titleOf(const MonitorProfileManager::Resolved& resolved)
{
    if (resolved.profile && !resolved.profile->description().isEmpty()) {
        return resolved.profile->description();
    }

    return QFileInfo(resolved.origin).fileName();
}

QString
sourceText(MonitorProfileManager::SourceEnum source,
           const QString& origin)
{
    switch (source) {
    case MonitorProfileManager::eSourceFile:
        return MonitorProfileManager::tr("the Monitor Profile File %1").arg(origin);
    case MonitorProfileManager::eSourceColord:
        return MonitorProfileManager::tr("colord, %1").arg(origin);
    case MonitorProfileManager::eSourceX11:
        return MonitorProfileManager::tr("the screen's %1 property").arg(origin);
    case MonitorProfileManager::eSourceNone:
        break;
    }

    return QString();
}

bool
tryCandidate(const MonitorProfileManager::Candidate& candidate,
             MonitorProfileManager::Selection* selection)
{
    if (candidate.bytes.empty()) {
        if (!candidate.error.isEmpty()) {
            selection->warnings.push_back(candidate.error);
        }

        return false;
    }
    QString error;
    const IccProfile::Ptr profile = IccProfile::fromBytes(candidate.bytes, candidate.origin, &error);
    if (!profile) {
        selection->warnings.push_back(error);

        return false;
    }
    if (!MonitorProfileManager::isUsableMonitorProfile(*profile, &error)) {
        selection->warnings.push_back(MonitorProfileManager::tr("%1 is ignored: %2").arg(candidate.origin).arg(error));

        return false;
    }
    selection->profile = profile;
    selection->source = candidate.source;
    selection->origin = candidate.origin;

    return true;
}

QString
edidMd5(const QByteArray& edid)
{
    if (edid.isEmpty()) {
        return QString();
    }

    return QString::fromLatin1(QCryptographicHash::hash(edid, QCryptographicHash::Md5).toHex());
}

} // anon namespace

QString
MonitorProfileManager::Resolved::statusText(const QString& displayName) const
{
    switch (state) {
    case eStateReady:
        return tr("Monitor: %1").arg(titleOf(*this));
    case eStatePreparing:
        return tr("Monitor: %1 (preparing)").arg(titleOf(*this));
    case eStateNone:
        break;
    }
    switch (noneReason) {
    case eNoneReasonModeNone:
        return tr("Monitor profile off, assuming the screen matches %1").arg(displayName);
    case eNoneReasonWayland:
        return tr("No monitor profile: the desktop manages the monitor, assuming the screen matches %1").arg(displayName);
    case eNoneReasonSearching:
        return tr("Looking for the monitor profile, assuming the screen matches %1").arg(displayName);
    case eNoneReasonNotFound:
    case eNoneReasonFailed:
        break;
    }

    return tr("No monitor profile, assuming the screen matches %1").arg(displayName);
}

QString
MonitorProfileManager::Resolved::toolTip() const
{
    QStringList lines;
    if (profile) {
        lines.push_back(tr("Monitor profile: %1").arg(titleOf(*this)));
        lines.push_back(tr("From %1").arg(sourceText(source, origin)));
        if (state == eStatePreparing) {
            lines.push_back(tr("The profile is being prepared; the screen is shown uncorrected until it is ready."));
        }
    } else {
        switch (noneReason) {
        case eNoneReasonModeNone:
            lines.push_back(tr("Monitor Profile is set to None."));
            break;
        case eNoneReasonWayland:
            lines.push_back(tr("In a Wayland session the desktop corrects the monitor, so Automatic applies nothing."));
            break;
        case eNoneReasonSearching:
            lines.push_back(tr("Waiting for colord."));
            break;
        case eNoneReasonNotFound:
            lines.push_back(tr("Neither colord nor the screen's _ICC_PROFILE property has a profile for this screen."));
            break;
        case eNoneReasonFailed:
            lines.push_back(tr("The monitor profile could not be applied."));
            break;
        }
    }
    for (const QString& warning : warnings) {
        lines.push_back(warning);
    }

    return lines.join(QLatin1Char('\n'));
}

bool
MonitorProfileManager::Resolved::sameAs(const Resolved& other) const
{
    const QByteArray hash = profile ? profile->sha256() : QByteArray();
    const QByteArray otherHash = other.profile ? other.profile->sha256() : QByteArray();

    return (state == other.state) && (source == other.source) && (origin == other.origin) && (noneReason == other.noneReason) && (hash == otherHash) && (tailKey() == other.tailKey()) && (warnings == other.warnings);
}

MonitorProfileManager::Selection
MonitorProfileManager::select(const Sources& sources)
{
    Selection selection;
    switch (sources.mode) {
    case Settings::eMonitorProfileModeNone:
        selection.noneReason = eNoneReasonModeNone;

        return selection;
    case Settings::eMonitorProfileModeChooseFile:
        tryCandidate(sources.file, &selection);

        return selection;
    case Settings::eMonitorProfileModeAutomatic:
        break;
    }
    if (sources.wayland) {
        selection.noneReason = eNoneReasonWayland;

        return selection;
    }
    if (sources.colordPending) {
        selection.noneReason = eNoneReasonSearching;

        return selection;
    }
    if (!tryCandidate(sources.colord, &selection)) {
        tryCandidate(sources.x11, &selection);
    }

    return selection;
}

bool
MonitorProfileManager::isUsableMonitorProfile(const IccProfile& profile,
                                              QString* reason)
{
    if (profile.kind() == IccProfile::eKindUnsupported) {
        *reason = profile.unsupportedReason();

        return false;
    }
    if (profile.colorSpace() != IccProfile::eSpaceRgb) {
        *reason = (profile.colorSpace() == IccProfile::eSpaceCmyk) ? tr("a CMYK profile cannot describe a monitor") : tr("a monitor profile must be RGB");

        return false;
    }
    if ((profile.deviceClass() != IccProfile::eClassDisplay) && (profile.deviceClass() != IccProfile::eClassColorSpace)) {
        *reason = (profile.deviceClass() == IccProfile::eClassOutput) ? tr("a printer profile cannot describe a monitor") : tr("not a display profile");

        return false;
    }

    return true;
}

bool
MonitorProfileManager::isWaylandSession()
{
    return (qEnvironmentVariable("XDG_SESSION_TYPE").compare(QLatin1String("wayland"), Qt::CaseInsensitive) == 0) || !qEnvironmentVariableIsEmpty("WAYLAND_DISPLAY");
}

MonitorProfileManager*
MonitorProfileManager::instance()
{
    static MonitorProfileManager* manager = nullptr;
    if (!manager) {
        manager = new MonitorProfileManager(Options(), QCoreApplication::instance());
    }

    return manager;
}

MonitorProfileManager::MonitorProfileManager(const Options& options,
                                             QObject* parent)
    : QObject(parent)
    , _options(options)
    , _bake(options.bakeService ? options.bakeService : &IccBakeService::global())
    , _wayland((options.wayland < 0) ? isWaylandSession() : (options.wayland != 0))
    , _cacheDirectory(options.cacheDirectory)
    , _mode(Settings::eMonitorProfileModeAutomatic)
    , _colord(nullptr)
{
    if (_cacheDirectory.isEmpty()) {
        const QString base = appPTR ? appPTR->getDiskCacheLocation() : StandardPaths::writableLocation(StandardPaths::eStandardLocationCache);
        _cacheDirectory = QDir(base).filePath(QString::fromUtf8("MonitorProfiles"));
    }
    if (options.useX11 && !_wayland) {
        _x11 = MonitorProfileX11::createForApplication();
        if (_x11) {
            connect(_x11.get(), &MonitorProfileX11::profileChanged, this, &MonitorProfileManager::updateAll, Qt::QueuedConnection);
            connect(_x11.get(), &MonitorProfileX11::monitorsChanged, this, &MonitorProfileManager::updateAll, Qt::QueuedConnection);
        }
    }
    if (options.useColord && !_wayland) {
        _colord = new MonitorProfileColord(this);
        connect(_colord, &MonitorProfileColord::resultChanged, this, [this](const QString& screenName) {
            update(screenName, true);
        });
        connect(_colord, &MonitorProfileColord::colordChanged, this, &MonitorProfileManager::rereadColordFiles);
    }
    if (options.followSettings && appPTR) {
        const SettingsPtr settings = appPTR->getCurrentSettings();
        if (settings) {
            connect(settings.get(), &Settings::settingChanged, this, [this](KnobI* knob) {
                const SettingsPtr current = appPTR->getCurrentSettings();
                if (current && ((knob == current->getMonitorProfileModeKnob().get()) || (knob == current->getMonitorProfileFileKnob().get()))) {
                    readSettings();
                    updateAll();
                }
            });
            readSettings();
        }
    }
    QGuiApplication* app = qobject_cast<QGuiApplication*>(QCoreApplication::instance());
    if (options.followScreens && app) {
        connect(app, &QGuiApplication::screenAdded, this, [this](QScreen* screen) {
            update(screen->name(), true);
        });
        connect(app, &QGuiApplication::screenRemoved, this, [this](QScreen* screen) {
            forgetScreen(screen->name());
        });
    }
}

MonitorProfileManager::~MonitorProfileManager()
{
    for (std::map<QString, Screen>::iterator it = _screens.begin(); it != _screens.end(); ++it) {
        if (it->second.bakeClient) {
            _bake->withdraw(it->second.bakeClient);
        }
    }
}

void
MonitorProfileManager::readSettings()
{
    const SettingsPtr settings = appPTR ? appPTR->getCurrentSettings() : SettingsPtr();
    if (!settings) {
        return;
    }
    _mode = settings->getMonitorProfileMode();
    _file = QString::fromUtf8(settings->getMonitorProfileFile().c_str());
}

void
MonitorProfileManager::setPreferences(Settings::MonitorProfileModeEnum mode,
                                      const QString& file)
{
    _mode = mode;
    _file = file;
    updateAll();
}

void
MonitorProfileManager::reload()
{
    _files.clear();
    updateAll();
}

const MonitorProfileManager::Resolved&
MonitorProfileManager::resolved(const QString& screenName)
{
    // A widget without a screen yet asks again once it has one; nothing would ever forget an
    // entry made for it.
    if (screenName.isEmpty()) {
        static const Resolved none;

        return none;
    }
    std::map<QString, Screen>::iterator found = _screens.find(screenName);
    if (found == _screens.end()) {
        update(screenName, false);
        found = _screens.find(screenName);
    }

    return found->second.resolved;
}

const MonitorProfileManager::Resolved&
MonitorProfileManager::resolved(const QScreen* screen)
{
    return resolved(screen ? screen->name() : QString());
}

void
MonitorProfileManager::updateAll()
{
    std::vector<QString> names;
    for (std::map<QString, Screen>::const_iterator it = _screens.begin(); it != _screens.end(); ++it) {
        names.push_back(it->first);
    }
    for (const QString& name : names) {
        update(name, true);
    }
}

void
MonitorProfileManager::forgetScreen(const QString& screenName)
{
    const std::map<QString, Screen>::iterator found = _screens.find(screenName);
    if (found == _screens.end()) {
        return;
    }
    if (found->second.bakeClient) {
        _bake->withdraw(found->second.bakeClient);
    }
    _screens.erase(found);
    if (_colord) {
        _colord->forget(screenName);
    }
}

void
MonitorProfileManager::rereadColordFiles()
{
    if (!_colord) {
        return;
    }
    bool dropped = false;
    for (std::map<QString, Screen>::const_iterator it = _screens.begin(); it != _screens.end(); ++it) {
        const MonitorProfileColord::Result result = _colord->result(it->first);
        if ((result.status == MonitorProfileColord::Result::eStatusFound) && (_files.erase(result.filename) > 0)) {
            dropped = true;
        }
    }
    if (dropped) {
        updateAll();
    }
}

MonitorProfileManager::Candidate
MonitorProfileManager::fileCandidate(const QString& path,
                                     SourceEnum source)
{
    const std::map<QString, Candidate>::const_iterator cached = _files.find(path);
    if (cached != _files.end()) {
        Candidate candidate = cached->second;
        candidate.source = source;

        return candidate;
    }
    Candidate candidate;
    candidate.source = source;
    candidate.origin = path;
    if (path.isEmpty()) {
        candidate.error = tr("No Monitor Profile File is set");
    } else {
        QFile file(path);
        if (!file.open(QIODevice::ReadOnly)) {
            candidate.error = tr("Cannot read %1: %2").arg(path).arg(file.errorString());
        } else {
            const QByteArray bytes = file.readAll();
            candidate.bytes.assign(bytes.constData(), bytes.constData() + bytes.size());
            if (candidate.bytes.empty()) {
                candidate.error = tr("%1 is empty").arg(path);
            }
        }
    }
    _files[path] = candidate;

    return candidate;
}

MonitorProfileManager::Sources
MonitorProfileManager::gatherSources(const QString& screenName)
{
    Sources sources;
    sources.mode = _mode;
    sources.wayland = _wayland;
    if (_mode == Settings::eMonitorProfileModeChooseFile) {
        sources.file = fileCandidate(_file, eSourceFile);

        return sources;
    }
    if ((_mode != Settings::eMonitorProfileModeAutomatic) || _wayland) {
        return sources;
    }
    int index = 0;
    QString output = screenName;
    if (_x11) {
        const std::vector<MonitorProfileX11::Monitor>& monitors = _x11->monitors();
        index = MonitorProfileX11::propertyIndexForScreen(monitors, screenName);
        if ((index >= 0) && (index < static_cast<int>(monitors.size())) && !monitors[index].outputs.isEmpty()) {
            output = monitors[index].outputs.front();
        }
    }
    if (_colord) {
        MonitorProfileColord::Query query;
        query.xrandrName = output;
        query.edidMd5 = _x11 ? edidMd5(_x11->outputEdid(output)) : QString();
        _colord->query(screenName, query);
        const MonitorProfileColord::Result result = _colord->result(screenName);
        if (result.status == MonitorProfileColord::Result::eStatusPending) {
            sources.colordPending = true;
        } else if (result.status == MonitorProfileColord::Result::eStatusFound) {
            sources.colord = fileCandidate(result.filename, eSourceColord);
        }
    }
    if (_x11 && (index >= 0)) {
        const QByteArray& bytes = _x11->profile(index);
        sources.x11.source = eSourceX11;
        sources.x11.origin = QString::fromLatin1(MonitorProfileX11::propertyName(index));
        sources.x11.bytes.assign(bytes.constData(), bytes.constData() + bytes.size());
    }

    return sources;
}

MonitorProfileManager::DisplayTail::Ptr
MonitorProfileManager::matrixTail(const IccProfile::Ptr& profile,
                                  QString* error) const
{
    // OpenColorIO caches what it read by path, so a path names one content for good.
    const QString path = QDir(_cacheDirectory).filePath(profile->sha256Hex() + QString::fromUtf8(".icc"));
    if (!QFileInfo::exists(path)) {
        if (!QDir().mkpath(_cacheDirectory)) {
            *error = tr("Cannot create %1").arg(_cacheDirectory);

            return DisplayTail::Ptr();
        }
        QSaveFile file(path);
        if (!file.open(QIODevice::WriteOnly) || (file.write(reinterpret_cast<const char*>(profile->bytes().data()), static_cast<qint64>(profile->bytes().size())) != static_cast<qint64>(profile->bytes().size())) || !file.commit()) {
            *error = tr("Cannot write %1: %2").arg(path).arg(file.errorString());

            return DisplayTail::Ptr();
        }
    }
    OCIO_NAMESPACE::FileTransformRcPtr transform = OCIO_NAMESPACE::FileTransform::Create();
    transform->setSrc(QFile::encodeName(path).constData());
    DisplayTail::Monitor monitor;
    monitor.fromXyzD65 = transform;
    monitor.fromXyzD65Key = profile->sha256();
    std::string message;
    const DisplayTail::Ptr tail = DisplayTail::create(IccProfile::Ptr(), IccCube::Ptr(), monitor, &message);
    if (!tail) {
        *error = QString::fromUtf8(message.c_str());
    }

    return tail;
}

void
MonitorProfileManager::update(const QString& screenName,
                              bool notify)
{
    Screen& screen = _screens[screenName];
    const Selection selection = select(gatherSources(screenName));

    Resolved next;
    next.source = selection.source;
    next.origin = selection.origin;
    next.noneReason = selection.noneReason;
    next.profile = selection.profile;
    next.warnings = selection.warnings;
    if (!selection.profile) {
        if (screen.bakeClient) {
            _bake->withdraw(screen.bakeClient);
        }
        ++screen.generation;
        setResolved(screenName, screen, next, notify);

        return;
    }

    const Resolved& current = screen.resolved;
    if (current.profile && (current.profile->sha256() == selection.profile->sha256()) && (current.state != eStateNone)) {
        next.state = current.state;
        next.tail = current.tail;
        setResolved(screenName, screen, next, notify);

        return;
    }

    if (selection.profile->kind() == IccProfile::eKindMatrix) {
        if (screen.bakeClient) {
            _bake->withdraw(screen.bakeClient);
        }
        ++screen.generation;
        QString error;
        next.tail = matrixTail(selection.profile, &error);
        if (next.tail) {
            next.state = eStateReady;
        } else {
            next.noneReason = eNoneReasonFailed;
            next.warnings.push_back(error);
        }
        setResolved(screenName, screen, next, notify);

        return;
    }

    next.state = eStatePreparing;
    setResolved(screenName, screen, next, notify);
    requestCube(screenName, screen, selection.profile);
}

void
MonitorProfileManager::requestCube(const QString& screenName,
                                   Screen& screen,
                                   const IccProfile::Ptr& profile)
{
    if (!screen.bakeClient) {
        screen.bakeClient = IccBakeService::newClient();
    }
    const quint64 generation = ++screen.generation;
    IccCube::Description description;
    description.content = IccCube::eContentMonitor;
    description.input = IccTransform::wideContainer();
    description.monitor.profile = profile;
    // The service waits for a running callback in withdraw(), which the destructor calls, so this
    // object outlives every callback.
    _bake->request(screen.bakeClient, description, [this, screenName, generation](const IccBakeService::Result& result) {
        QMetaObject::invokeMethod(this, [this, screenName, generation, result]() { onCubeBaked(screenName, generation, result); }, Qt::QueuedConnection);
    });
}

void
MonitorProfileManager::onCubeBaked(const QString& screenName,
                                   quint64 generation,
                                   const IccBakeService::Result& result)
{
    const std::map<QString, Screen>::iterator found = _screens.find(screenName);
    if ((found == _screens.end()) || (found->second.generation != generation) || !found->second.resolved.profile) {
        return;
    }
    Screen& screen = found->second;
    Resolved next = screen.resolved;
    if (result.cube) {
        DisplayTail::Monitor monitor;
        monitor.cube = result.cube;
        std::string message;
        const DisplayTail::Ptr tail = DisplayTail::create(IccTransform::wideContainer(), IccCube::Ptr(), monitor, &message);
        if (tail) {
            next.state = eStateReady;
            next.tail = tail;
        } else if (screen.resolved.state != eStateReady) {
            next.state = eStateNone;
            next.noneReason = eNoneReasonFailed;
            next.warnings.push_back(QString::fromUtf8(message.c_str()));
        }
    } else if (result.isFinal && (screen.resolved.state != eStateReady)) {
        next.state = eStateNone;
        next.noneReason = eNoneReasonFailed;
        next.warnings.push_back(result.error);
    }
    setResolved(screenName, screen, next, true);
}

void
MonitorProfileManager::setResolved(const QString& screenName,
                                   Screen& screen,
                                   const Resolved& resolved,
                                   bool notify)
{
    if (screen.resolved.sameAs(resolved)) {
        return;
    }
    screen.resolved = resolved;
    if (notify) {
        Q_EMIT monitorProfileChanged(screenName);
    }
}

NATRON_NAMESPACE_EXIT
