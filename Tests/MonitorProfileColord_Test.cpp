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

#include "Global/Macros.h"

#include <chrono>
#include <thread>
#include <vector>

#include <QCoreApplication>
#include <QDBusConnection>
#include <QDBusObjectPath>
#include <QElapsedTimer>
#include <QStringList>
#include <QVariantMap>

#include <gtest/gtest.h>

#include "Gui/MonitorProfileColord.h"

NATRON_NAMESPACE_USING

namespace {

typedef MonitorProfileColord::Query Query;
typedef MonitorProfileColord::Result Result;

QString
s(const char* text)
{
    return QString::fromLatin1(text);
}

// A device as Properties.GetAll returns it once normalized, recorded from colord 1.4.
QVariantMap
deviceOf(const char* id,
         const char* xrandrName,
         const char* edidMd5,
         const QStringList& profiles,
         bool enabled = true)
{
    QVariantMap metadata;
    if (xrandrName) {
        metadata.insert(s("XRANDR_name"), s(xrandrName));
    }
    if (edidMd5) {
        metadata.insert(s("OutputEdidMd5"), s(edidMd5));
    }
    metadata.insert(s("OutputPriority"), s("primary"));

    QVariantMap device;
    device.insert(s("DeviceId"), s(id));
    device.insert(s("Kind"), s("display"));
    device.insert(s("Mode"), s("physical"));
    device.insert(s("Enabled"), enabled);
    device.insert(s("Metadata"), metadata);
    device.insert(s("Profiles"), profiles);

    return device;
}

QStringList
paths(const char* a = nullptr,
      const char* b = nullptr)
{
    QStringList list;
    if (a) {
        list.push_back(s(a));
    }
    if (b) {
        list.push_back(s(b));
    }

    return list;
}

Query
queryOf(const char* xrandrName,
        const char* edidMd5)
{
    Query query;
    query.xrandrName = s(xrandrName);
    query.edidMd5 = s(edidMd5);

    return query;
}

} // anon namespace

TEST(MonitorProfileColord, MatchesByXrandrNameFirst)
{
    std::vector<QVariantMap> devices;
    devices.push_back(deviceOf("xrandr-Dell-U2720Q", "DP-1", "9a6a1e3e0b8f4c1d2e3f405162738495", paths("/org/freedesktop/ColorManager/profiles/icc_dell")));
    devices.push_back(deviceOf("xrandr-LG-27UK", "HDMI-1", "0123456789abcdef0123456789abcdef", paths("/org/freedesktop/ColorManager/profiles/icc_lg")));

    EXPECT_EQ(1, MonitorProfileColord::matchDevice(devices, queryOf("HDMI-1", "9a6a1e3e0b8f4c1d2e3f405162738495")));
    EXPECT_EQ(0, MonitorProfileColord::matchDevice(devices, queryOf("DP-1", "")));
}

TEST(MonitorProfileColord, FallsBackToTheEdidHash)
{
    std::vector<QVariantMap> devices;
    devices.push_back(deviceOf("xrandr-Dell-U2720Q", nullptr, "9A6A1E3E0B8F4C1D2E3F405162738495", paths("/org/freedesktop/ColorManager/profiles/icc_dell")));

    EXPECT_EQ(0, MonitorProfileColord::matchDevice(devices, queryOf("DisplayPort-0", "9a6a1e3e0b8f4c1d2e3f405162738495")));
    EXPECT_EQ(-1, MonitorProfileColord::matchDevice(devices, queryOf("DisplayPort-0", "")));
    EXPECT_EQ(-1, MonitorProfileColord::matchDevice(devices, queryOf("DisplayPort-0", "ffffffffffffffffffffffffffffffff")));
}

TEST(MonitorProfileColord, DisabledDevicesNeverMatch)
{
    std::vector<QVariantMap> devices;
    devices.push_back(deviceOf("xrandr-old", "DP-1", "9a6a1e3e0b8f4c1d2e3f405162738495", paths("/p/old"), false));
    devices.push_back(deviceOf("xrandr-new", nullptr, "9a6a1e3e0b8f4c1d2e3f405162738495", paths("/p/new")));

    EXPECT_EQ(1, MonitorProfileColord::matchDevice(devices, queryOf("DP-1", "9a6a1e3e0b8f4c1d2e3f405162738495")));
    EXPECT_EQ(-1, MonitorProfileColord::matchDevice(std::vector<QVariantMap>(), queryOf("DP-1", "")));
}

TEST(MonitorProfileColord, TheDefaultProfileIsTheFirst)
{
    EXPECT_EQ(s("/p/a"), MonitorProfileColord::defaultProfilePath(deviceOf("d", "DP-1", nullptr, paths("/p/a", "/p/b"))));
    EXPECT_TRUE(MonitorProfileColord::defaultProfilePath(deviceOf("d", "DP-1", nullptr, paths())).isEmpty());
    EXPECT_TRUE(MonitorProfileColord::defaultProfilePath(QVariantMap()).isEmpty());
}

TEST(MonitorProfileColord, NormalizesObjectPathsAndVariants)
{
    QList<QDBusObjectPath> profiles;
    profiles.push_back(QDBusObjectPath(s("/org/freedesktop/ColorManager/profiles/a")));
    profiles.push_back(QDBusObjectPath(s("/org/freedesktop/ColorManager/profiles/b")));

    QVariantMap raw;
    raw.insert(s("Profiles"), QVariant::fromValue(profiles));
    raw.insert(s("Owner"), QVariant::fromValue(QDBusObjectPath(s("/org/freedesktop/ColorManager/users/1000"))));
    raw.insert(s("DeviceId"), QVariant::fromValue(QDBusVariant(s("xrandr-Dell"))));
    raw.insert(s("Enabled"), true);

    const QVariantMap normalized = MonitorProfileColord::normalizeProperties(raw);
    EXPECT_EQ(paths("/org/freedesktop/ColorManager/profiles/a", "/org/freedesktop/ColorManager/profiles/b"), normalized.value(s("Profiles")).toStringList());
    EXPECT_EQ(s("/org/freedesktop/ColorManager/users/1000"), normalized.value(s("Owner")).toString());
    EXPECT_EQ(s("xrandr-Dell"), normalized.value(s("DeviceId")).toString());
    EXPECT_TRUE(normalized.value(s("Enabled")).toBool());
}

TEST(MonitorProfileColord, WithoutABusEveryScreenHasNoneAndNothingBlocks)
{
    const QDBusConnection bus = QDBusConnection::connectToBus(s("unix:path=/nonexistent/natron-test-bus"), s("natron-monitor-profile-test"));
    ASSERT_FALSE(bus.isConnected());

    MonitorProfileColord colord(bus);
    QStringList changed;
    QObject::connect(&colord, &MonitorProfileColord::resultChanged, [&changed](const QString& key) { changed.push_back(key); });

    QElapsedTimer timer;
    timer.start();
    colord.query(s("DP-1"), queryOf("DP-1", ""));
    colord.query(s("HDMI-1"), queryOf("HDMI-1", ""));
    EXPECT_LT(timer.elapsed(), 200);
    EXPECT_TRUE(changed.isEmpty()) << "resultChanged never comes from inside query()";
    EXPECT_EQ(Result::eStatusPending, colord.result(s("DP-1")).status);

    while ((changed.size() < 2) && (timer.elapsed() < 2000)) {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 5);
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    EXPECT_TRUE(changed.contains(s("DP-1")));
    EXPECT_TRUE(changed.contains(s("HDMI-1")));
    EXPECT_EQ(Result::eStatusNone, colord.result(s("DP-1")).status);
    EXPECT_FALSE(colord.result(s("HDMI-1")).reason.isEmpty());

    // Another monitor on the same connector is unknown until colord answers for it.
    colord.query(s("HDMI-1"), queryOf("HDMI-1", "0123456789abcdef0123456789abcdef"));
    EXPECT_EQ(Result::eStatusPending, colord.result(s("HDMI-1")).status);
    colord.query(s("HDMI-1"), queryOf("HDMI-1", "0123456789abcdef0123456789abcdef"));
    EXPECT_EQ(Result::eStatusPending, colord.result(s("HDMI-1")).status);

    colord.forget(s("DP-1"));
    EXPECT_EQ(Result::eStatusPending, colord.result(s("DP-1")).status);
    QDBusConnection::disconnectFromBus(s("natron-monitor-profile-test"));
}
