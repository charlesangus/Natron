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

#ifndef Gui_MonitorProfileColord_h
#define Gui_MonitorProfileColord_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <map>
#include <vector>

#include <QDBusConnection>
#include <QObject>
#include <QString>
#include <QTimer>
#include <QVariantMap>

NATRON_NAMESPACE_ENTER

/**
 * @brief Asks colord, on the system bus, which profile each screen's display device has.
 *
 * Every call is asynchronous with a short timeout, so nothing here waits on the UI thread. Results
 * follow colord's change signals. Without a bus, a colord service or a matching device a screen's
 * result is "none", and that is logged once.
 **/
class MonitorProfileColord
    : public QObject {
    Q_OBJECT

public:
    // Each D-Bus call gives up after this long.
    static constexpr int kCallTimeoutMs = 1000;

    struct Query {
        // The XRandR output's name, as QScreen::name() gives it.
        QString xrandrName;
        // The lowercase hexadecimal MD5 of the output's EDID; may be empty.
        QString edidMd5;
    };

    struct Result {
        enum Status {
            eStatusPending,
            eStatusFound,
            eStatusNone,
        };

        Status status = eStatusPending;
        // The profile's file, when found.
        QString filename;
        // colord's DeviceId of the matched device.
        QString deviceId;
        // Why there is none.
        QString reason;

        bool operator==(const Result& other) const
        {
            return (status == other.status) && (filename == other.filename) && (deviceId == other.deviceId) && (reason == other.reason);
        }

        bool operator!=(const Result& other) const { return !(*this == other); }
    };

    /**
     * @brief The device of @p devices, colord's Device properties with normalizeProperties()
     * applied, that is the screen of @p query: first by its XRANDR_name metadata, then by its
     * OutputEdidMd5. Disabled devices never match. Returns -1 when none does.
     **/
    static int matchDevice(const std::vector<QVariantMap>& devices, const Query& query);

    /**
     * @brief The object path of the device's default profile, the first of its Profiles; empty
     * when it has none.
     **/
    static QString defaultProfilePath(const QVariantMap& device);

    /**
     * @brief Turns the D-Bus containers in a Properties.GetAll reply into plain values: an array of
     * object paths or strings into a QStringList, a string dictionary into a QVariantMap.
     **/
    static QVariantMap normalizeProperties(const QVariantMap& properties);

    // The system bus.
    explicit MonitorProfileColord(QObject* parent = nullptr);

    MonitorProfileColord(const QDBusConnection& bus, QObject* parent = nullptr);

    ~MonitorProfileColord() OVERRIDE;

    /**
     * @brief Asks for the profile of the screen @p screenKey names. Replaces that screen's previous
     * query. resultChanged() follows, never from inside this call.
     **/
    void query(const QString& screenKey, const Query& request);

    void forget(const QString& screenKey);

    Result result(const QString& screenKey) const;

Q_SIGNALS:
    void resultChanged(const QString& screenKey);
    // colord announced a change. A profile file may have new content under the same name, which
    // resultChanged() cannot tell.
    void colordChanged();

private Q_SLOTS:
    void onColordChanged();

private:
    struct Device {
        QString path;
        QVariantMap properties;
    };

    void scheduleRefresh();
    void refresh();
    void onDevicePaths(quint64 generation, const QStringList& paths, const QString& error);
    void onDeviceProperties(quint64 generation);
    void resolveScreens(quint64 generation);
    void setResult(const QString& screenKey, const Result& result);
    void finishAllAsNone(const QString& reason);
    void logOnce(const QString& reason);

    QDBusConnection _bus;
    bool _subscribed;
    bool _logged;
    QTimer _refreshTimer;
    quint64 _generation;
    std::map<QString, Query> _queries;
    std::map<QString, Result> _results;
    std::vector<Device> _devices;
    int _devicesLeft;
};

NATRON_NAMESPACE_EXIT

#endif // Gui_MonitorProfileColord_h
