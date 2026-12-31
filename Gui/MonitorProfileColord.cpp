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

#include "MonitorProfileColord.h"

#include <QDBusArgument>
#include <QDBusError>
#include <QDBusMessage>
#include <QDBusMetaType>
#include <QDBusObjectPath>
#include <QDBusPendingCallWatcher>
#include <QDBusPendingReply>
#include <QDBusVariant>
#include <QDebug>
#include <QList>
#include <QStringList>

NATRON_NAMESPACE_ENTER

namespace {

const char kService[] = "org.freedesktop.ColorManager";
const char kManagerPath[] = "/org/freedesktop/ColorManager";
const char kManagerInterface[] = "org.freedesktop.ColorManager";
const char kDeviceInterface[] = "org.freedesktop.ColorManager.Device";
const char kProfileInterface[] = "org.freedesktop.ColorManager.Profile";
const char kPropertiesInterface[] = "org.freedesktop.DBus.Properties";

// Several change signals arrive together when colord adds a device and its profile.
const int kRefreshDelayMs = 50;

QString
str(const char* text)
{
    return QString::fromLatin1(text);
}

QVariant
normalizeArgument(const QDBusArgument& argument)
{
    const QString signature = argument.currentSignature();
    if (argument.currentType() == QDBusArgument::ArrayType) {
        if ((signature != QLatin1String("ao")) && (signature != QLatin1String("as"))) {
            return QVariant();
        }
        QStringList list;
        argument.beginArray();
        while (!argument.atEnd()) {
            if (signature == QLatin1String("ao")) {
                QDBusObjectPath path;
                argument >> path;
                list.push_back(path.path());
            } else {
                QString value;
                argument >> value;
                list.push_back(value);
            }
        }
        argument.endArray();

        return list;
    }
    if (argument.currentType() == QDBusArgument::MapType) {
        const bool variants = signature == QLatin1String("a{sv}");
        if (!variants && (signature != QLatin1String("a{ss}"))) {
            return QVariant();
        }
        QVariantMap map;
        argument.beginMap();
        while (!argument.atEnd()) {
            QString key;
            argument.beginMapEntry();
            argument >> key;
            if (variants) {
                QDBusVariant value;
                argument >> value;
                map.insert(key, value.variant());
            } else {
                QString value;
                argument >> value;
                map.insert(key, value);
            }
            argument.endMapEntry();
        }
        argument.endMap();

        return map;
    }

    return QVariant();
}

QVariant
normalizeValue(const QVariant& value)
{
    if (value.userType() == qMetaTypeId<QDBusArgument>()) {
        return normalizeArgument(value.value<QDBusArgument>());
    }
    if (value.userType() == qMetaTypeId<QDBusObjectPath>()) {
        return value.value<QDBusObjectPath>().path();
    }
    if (value.userType() == qMetaTypeId<QList<QDBusObjectPath>>()) {
        QStringList list;
        for (const QDBusObjectPath& path : value.value<QList<QDBusObjectPath>>()) {
            list.push_back(path.path());
        }

        return list;
    }
    if (value.userType() == qMetaTypeId<QDBusVariant>()) {
        return normalizeValue(value.value<QDBusVariant>().variant());
    }

    return value;
}

bool
isEnabled(const QVariantMap& device)
{
    const QVariantMap::const_iterator enabled = device.find(str("Enabled"));

    return (enabled == device.end()) || enabled->toBool();
}

QString
metadata(const QVariantMap& device,
         const char* key)
{
    return device.value(str("Metadata")).toMap().value(str(key)).toString();
}

QString
reasonOf(const QDBusError& error)
{
    switch (error.type()) {
    case QDBusError::ServiceUnknown:
        return MonitorProfileColord::tr("colord is not running");
    case QDBusError::NoReply:
    case QDBusError::Timeout:
    case QDBusError::TimedOut:
        return MonitorProfileColord::tr("colord did not answer");
    default:
        return MonitorProfileColord::tr("colord failed: %1").arg(error.message());
    }
}

} // anon namespace

int
MonitorProfileColord::matchDevice(const std::vector<QVariantMap>& devices,
                                  const Query& query)
{
    if (!query.xrandrName.isEmpty()) {
        for (std::size_t i = 0; i < devices.size(); ++i) {
            if (isEnabled(devices[i]) && (metadata(devices[i], "XRANDR_name") == query.xrandrName)) {
                return static_cast<int>(i);
            }
        }
    }
    if (!query.edidMd5.isEmpty()) {
        for (std::size_t i = 0; i < devices.size(); ++i) {
            const QString md5 = metadata(devices[i], "OutputEdidMd5");
            if (isEnabled(devices[i]) && !md5.isEmpty() && (md5.compare(query.edidMd5, Qt::CaseInsensitive) == 0)) {
                return static_cast<int>(i);
            }
        }
    }

    return -1;
}

QString
MonitorProfileColord::defaultProfilePath(const QVariantMap& device)
{
    const QStringList profiles = device.value(str("Profiles")).toStringList();

    return profiles.isEmpty() ? QString() : profiles.front();
}

QVariantMap
MonitorProfileColord::normalizeProperties(const QVariantMap& properties)
{
    QVariantMap normalized;
    for (QVariantMap::const_iterator it = properties.begin(); it != properties.end(); ++it) {
        normalized.insert(it.key(), normalizeValue(it.value()));
    }

    return normalized;
}

MonitorProfileColord::MonitorProfileColord(QObject* parent)
    : MonitorProfileColord(QDBusConnection::systemBus(), parent)
{
}

MonitorProfileColord::MonitorProfileColord(const QDBusConnection& bus,
                                           QObject* parent)
    : QObject(parent)
    , _bus(bus)
    , _subscribed(false)
    , _logged(false)
    , _generation(0)
    , _devicesLeft(0)
{
    _refreshTimer.setSingleShot(true);
    _refreshTimer.setInterval(0);
    connect(&_refreshTimer, &QTimer::timeout, this, &MonitorProfileColord::refresh);
}

MonitorProfileColord::~MonitorProfileColord()
{
}

void
MonitorProfileColord::query(const QString& screenKey,
                            const Query& request)
{
    const std::map<QString, Query>::const_iterator previous = _queries.find(screenKey);
    const bool same = (previous != _queries.end()) && (previous->second.xrandrName == request.xrandrName) && (previous->second.edidMd5 == request.edidMd5);
    _queries[screenKey] = request;
    if (same && (_results.find(screenKey) != _results.end())) {
        return;
    }
    // Another device on the same connector must not show the previous one's profile while colord
    // answers.
    _results[screenKey] = Result();
    _refreshTimer.start(0);
}

void
MonitorProfileColord::forget(const QString& screenKey)
{
    _queries.erase(screenKey);
    _results.erase(screenKey);
}

MonitorProfileColord::Result
MonitorProfileColord::result(const QString& screenKey) const
{
    const std::map<QString, Result>::const_iterator found = _results.find(screenKey);

    return (found == _results.end()) ? Result() : found->second;
}

void
MonitorProfileColord::onColordChanged()
{
    scheduleRefresh();
    Q_EMIT colordChanged();
}

void
MonitorProfileColord::scheduleRefresh()
{
    if (!_refreshTimer.isActive()) {
        _refreshTimer.start(kRefreshDelayMs);
    }
}

void
MonitorProfileColord::refresh()
{
    ++_generation;
    _devices.clear();
    _devicesLeft = 0;
    if (_queries.empty()) {
        return;
    }
    if (!_bus.isConnected()) {
        finishAllAsNone(tr("There is no system bus"));

        return;
    }
    if (!_subscribed) {
        _subscribed = true;
        const char* const managerSignals[] = { "Changed", "DeviceAdded", "DeviceRemoved", "DeviceChanged", "ProfileChanged" };
        for (const char* name : managerSignals) {
            _bus.connect(str(kService), str(kManagerPath), str(kManagerInterface), str(name), this, SLOT(onColordChanged()));
        }
        _bus.connect(str(kService), QString(), str(kDeviceInterface), str("Changed"), this, SLOT(onColordChanged()));
        _bus.connect(str(kService), QString(), str(kProfileInterface), str("Changed"), this, SLOT(onColordChanged()));
    }

    QDBusMessage call = QDBusMessage::createMethodCall(str(kService), str(kManagerPath), str(kManagerInterface), str("GetDevicesByKind"));
    call << str("display");
    QDBusPendingCallWatcher* watcher = new QDBusPendingCallWatcher(_bus.asyncCall(call, kCallTimeoutMs), this);
    const quint64 generation = _generation;
    connect(watcher, &QDBusPendingCallWatcher::finished, this, [this, generation](QDBusPendingCallWatcher* finished) {
        finished->deleteLater();
        const QDBusPendingReply<QList<QDBusObjectPath>> reply = *finished;
        if (reply.isError()) {
            onDevicePaths(generation, QStringList(), reasonOf(reply.error()));

            return;
        }
        QStringList paths;
        for (const QDBusObjectPath& path : reply.value()) {
            paths.push_back(path.path());
        }
        onDevicePaths(generation, paths, QString());
    });
}

void
MonitorProfileColord::onDevicePaths(quint64 generation,
                                    const QStringList& paths,
                                    const QString& error)
{
    if (generation != _generation) {
        return;
    }
    if (!error.isEmpty()) {
        finishAllAsNone(error);

        return;
    }
    if (paths.isEmpty()) {
        finishAllAsNone(tr("colord knows no display"));

        return;
    }
    _devices.clear();
    _devicesLeft = static_cast<int>(paths.size());
    for (int i = 0; i < paths.size(); ++i) {
        Device device;
        device.path = paths[i];
        _devices.push_back(device);
        QDBusMessage call = QDBusMessage::createMethodCall(str(kService), paths[i], str(kPropertiesInterface), str("GetAll"));
        call << str(kDeviceInterface);
        QDBusPendingCallWatcher* watcher = new QDBusPendingCallWatcher(_bus.asyncCall(call, kCallTimeoutMs), this);
        connect(watcher, &QDBusPendingCallWatcher::finished, this, [this, generation, i](QDBusPendingCallWatcher* finished) {
            finished->deleteLater();
            if (generation != _generation) {
                return;
            }
            const QDBusPendingReply<QVariantMap> reply = *finished;
            if (!reply.isError() && (i < static_cast<int>(_devices.size()))) {
                _devices[i].properties = normalizeProperties(reply.value());
            }
            onDeviceProperties(generation);
        });
    }
}

void
MonitorProfileColord::onDeviceProperties(quint64 generation)
{
    if ((generation != _generation) || (--_devicesLeft > 0)) {
        return;
    }
    resolveScreens(generation);
}

void
MonitorProfileColord::resolveScreens(quint64 generation)
{
    std::vector<QVariantMap> properties;
    for (const Device& device : _devices) {
        properties.push_back(device.properties);
    }
    for (std::map<QString, Query>::const_iterator it = _queries.begin(); it != _queries.end(); ++it) {
        const QString screenKey = it->first;
        const int index = matchDevice(properties, it->second);
        if (index < 0) {
            Result none;
            none.status = Result::eStatusNone;
            none.reason = tr("colord has no device for this screen");
            setResult(screenKey, none);
            continue;
        }
        const QString deviceId = properties[index].value(str("DeviceId")).toString();
        const QString profilePath = defaultProfilePath(properties[index]);
        if (profilePath.isEmpty()) {
            Result none;
            none.status = Result::eStatusNone;
            none.deviceId = deviceId;
            none.reason = tr("colord's device %1 has no profile").arg(deviceId);
            setResult(screenKey, none);
            continue;
        }
        QDBusMessage call = QDBusMessage::createMethodCall(str(kService), profilePath, str(kPropertiesInterface), str("Get"));
        call << str(kProfileInterface) << str("Filename");
        QDBusPendingCallWatcher* watcher = new QDBusPendingCallWatcher(_bus.asyncCall(call, kCallTimeoutMs), this);
        connect(watcher, &QDBusPendingCallWatcher::finished, this, [this, generation, screenKey, deviceId](QDBusPendingCallWatcher* finished) {
            finished->deleteLater();
            if ((generation != _generation) || (_queries.find(screenKey) == _queries.end())) {
                return;
            }
            const QDBusPendingReply<QDBusVariant> reply = *finished;
            Result result;
            result.deviceId = deviceId;
            const QString filename = reply.isError() ? QString() : reply.value().variant().toString();
            if (reply.isError()) {
                result.status = Result::eStatusNone;
                result.reason = reasonOf(reply.error());
            } else if (filename.isEmpty()) {
                result.status = Result::eStatusNone;
                result.reason = tr("colord's profile for device %1 has no file").arg(deviceId);
            } else {
                result.status = Result::eStatusFound;
                result.filename = filename;
            }
            setResult(screenKey, result);
        });
    }
}

void
MonitorProfileColord::finishAllAsNone(const QString& reason)
{
    logOnce(reason);
    for (std::map<QString, Query>::const_iterator it = _queries.begin(); it != _queries.end(); ++it) {
        Result none;
        none.status = Result::eStatusNone;
        none.reason = reason;
        setResult(it->first, none);
    }
}

void
MonitorProfileColord::logOnce(const QString& reason)
{
    if (!_logged) {
        _logged = true;
        qDebug().noquote() << "Monitor profile: no answer from colord:" << reason;
    }
}

void
MonitorProfileColord::setResult(const QString& screenKey,
                                const Result& result)
{
    Result& current = _results[screenKey];
    if (current == result) {
        return;
    }
    current = result;
    Q_EMIT resultChanged(screenKey);
}

NATRON_NAMESPACE_EXIT
