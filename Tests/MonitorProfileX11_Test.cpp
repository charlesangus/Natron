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
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <thread>
#include <vector>

#include <unistd.h>

#include <gtest/gtest.h>

#include <xcb/xcb.h>

#include "Gui/MonitorProfileX11.h"

NATRON_NAMESPACE_USING

namespace {

typedef MonitorProfileX11::Monitor Monitor;

Monitor
monitorOf(const char* name,
          const QStringList& outputs,
          bool primary)
{
    Monitor monitor;
    monitor.name = QString::fromLatin1(name);
    monitor.outputs = outputs;
    monitor.primary = primary;

    return monitor;
}

QStringList
outputs(const char* a,
        const char* b = nullptr)
{
    QStringList list;
    list.push_back(QString::fromLatin1(a));
    if (b) {
        list.push_back(QString::fromLatin1(b));
    }

    return list;
}

int
indexOf(const std::vector<Monitor>& monitors,
        const char* screen)
{
    return MonitorProfileX11::propertyIndexForScreen(monitors, QString::fromLatin1(screen));
}

QByteArray
patternOf(int size,
          int seed)
{
    QByteArray bytes(size, '\0');
    for (int i = 0; i < size; ++i) {
        bytes[i] = static_cast<char>((i * 31 + seed * 7 + (i >> 9)) & 0xff);
    }

    return bytes;
}

xcb_atom_t
intern(xcb_connection_t* connection,
       const QByteArray& name)
{
    const xcb_intern_atom_cookie_t cookie = xcb_intern_atom(connection, 0, static_cast<uint16_t>(name.size()), name.constData());
    xcb_intern_atom_reply_t* reply = xcb_intern_atom_reply(connection, cookie, nullptr);
    const xcb_atom_t atom = reply ? reply->atom : static_cast<xcb_atom_t>(XCB_ATOM_NONE);
    std::free(reply);

    return atom;
}

void
sync(xcb_connection_t* connection)
{
    std::free(xcb_get_input_focus_reply(connection, xcb_get_input_focus(connection), nullptr));
}

// Feeds the reader its connection's events until @p done or five seconds pass.
template <typename Done>
bool
pumpUntil(xcb_connection_t* connection,
          MonitorProfileX11& reader,
          Done done)
{
    const std::chrono::steady_clock::time_point deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (!done()) {
        if (std::chrono::steady_clock::now() > deadline) {
            return false;
        }
        xcb_generic_event_t* event = xcb_poll_for_event(connection);
        if (!event) {
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
            continue;
        }
        reader.handleEvent(event);
        std::free(event);
    }

    return true;
}

// ctest runs under xvfb-run and sets NATRON_TEST_REQUIRE_X11=1 for this suite, so a missing display
// fails there instead of passing with nothing read.
void
noDisplay()
{
    const char* require = std::getenv("NATRON_TEST_REQUIRE_X11");
    if (require && (std::strcmp(require, "1") == 0)) {
        ADD_FAILURE() << "No X display (NATRON_TEST_REQUIRE_X11=1)";

        return;
    }
    std::printf("No X display: the X11 property cases did not run.\n");
}

class XConnection {
public:
    XConnection()
        : _connection(nullptr)
        , _root(XCB_WINDOW_NONE)
    {
        const char* display = std::getenv("DISPLAY");
        if (!display || !*display) {
            return;
        }
        _connection = xcb_connect(nullptr, nullptr);
        if (xcb_connection_has_error(_connection)) {
            xcb_disconnect(_connection);
            _connection = nullptr;

            return;
        }
        _root = xcb_setup_roots_iterator(xcb_get_setup(_connection)).data->root;
    }

    ~XConnection()
    {
        if (_connection) {
            xcb_disconnect(_connection);
        }
    }

    xcb_connection_t* get() const { return _connection; }
    xcb_window_t root() const { return _root; }

private:
    xcb_connection_t* _connection;
    xcb_window_t _root;
};

} // anon namespace

TEST(MonitorProfileX11, OneScreenIsPropertyZero)
{
    std::vector<Monitor> monitors;
    EXPECT_EQ(0, indexOf(monitors, "DP-1"));

    monitors.push_back(monitorOf("DP-1", outputs("DP-1"), true));
    EXPECT_EQ(0, indexOf(monitors, "DP-1"));
    EXPECT_EQ(-1, indexOf(monitors, "HDMI-1"));
}

TEST(MonitorProfileX11, TwoScreensFollowTheMonitorOrder)
{
    std::vector<Monitor> monitors;
    monitors.push_back(monitorOf("DP-1", outputs("DP-1"), true));
    monitors.push_back(monitorOf("HDMI-1", outputs("HDMI-1"), false));
    EXPECT_EQ(0, indexOf(monitors, "DP-1"));
    EXPECT_EQ(1, indexOf(monitors, "HDMI-1"));
}

TEST(MonitorProfileX11, RearrangedScreensKeepTheirProperties)
{
    std::vector<Monitor> monitors;
    monitors.push_back(monitorOf("HDMI-1", outputs("HDMI-1"), true));
    monitors.push_back(monitorOf("DP-1", outputs("DP-1"), false));
    EXPECT_EQ(0, indexOf(monitors, "HDMI-1"));
    EXPECT_EQ(1, indexOf(monitors, "DP-1"));

    std::vector<Monitor> tiled;
    tiled.push_back(monitorOf("eDP-1", outputs("eDP-1"), true));
    tiled.push_back(monitorOf("Tiled", outputs("DP-2", "DP-3"), false));
    EXPECT_EQ(1, indexOf(tiled, "DP-3"));
    EXPECT_EQ(1, indexOf(tiled, "Tiled"));
}

TEST(MonitorProfileX11, PropertyNames)
{
    EXPECT_EQ(QByteArray("_ICC_PROFILE"), MonitorProfileX11::propertyName(0));
    EXPECT_EQ(QByteArray("_ICC_PROFILE_1"), MonitorProfileX11::propertyName(1));
    EXPECT_EQ(QByteArray("_ICC_PROFILE_12"), MonitorProfileX11::propertyName(12));
}

TEST(MonitorProfileX11, ReadsALargePropertyWholeAndFollowsChanges)
{
    XConnection writer;
    XConnection readerConnection;
    if (!writer.get() || !readerConnection.get()) {
        noDisplay();

        return;
    }
    // Other test processes may share the X server, so the property number is this process's own.
    const int index = 1000 + static_cast<int>(getpid() % 100000);
    const xcb_atom_t atom = intern(writer.get(), MonitorProfileX11::propertyName(index));
    ASSERT_NE(static_cast<xcb_atom_t>(XCB_ATOM_NONE), atom);
    xcb_delete_property(writer.get(), writer.root(), atom);
    sync(writer.get());

    MonitorProfileX11 reader(readerConnection.get(), readerConnection.root());
    int notified = 0;
    QObject::connect(&reader, &MonitorProfileX11::profileChanged, [&notified, index](int changed) {
        if (changed == index) {
            ++notified;
        }
    });
    EXPECT_TRUE(reader.profile(index).isEmpty());

    const int size = 200 * 1024;
    const QByteArray first = patternOf(size, 1);
    xcb_change_property(writer.get(), XCB_PROP_MODE_REPLACE, writer.root(), atom, XCB_ATOM_CARDINAL, 8, static_cast<uint32_t>(first.size()), first.constData());
    sync(writer.get());
    sync(readerConnection.get());
    EXPECT_TRUE(reader.profile(index).isEmpty()) << "the bytes stay cached until a notification";

    ASSERT_TRUE(pumpUntil(readerConnection.get(), reader, [&notified]() { return notified >= 1; }));
    const QByteArray readBack = reader.profile(index);
    ASSERT_EQ(first.size(), readBack.size());
    EXPECT_TRUE(readBack == first);

    QByteArray chunked;
    ASSERT_TRUE(MonitorProfileX11::readProperty(readerConnection.get(), readerConnection.root(), atom, 777, &chunked));
    EXPECT_TRUE(chunked == first);

    const QByteArray second = patternOf(size + 3, 2);
    xcb_change_property(writer.get(), XCB_PROP_MODE_REPLACE, writer.root(), atom, XCB_ATOM_CARDINAL, 8, static_cast<uint32_t>(second.size()), second.constData());
    sync(writer.get());
    ASSERT_TRUE(pumpUntil(readerConnection.get(), reader, [&notified]() { return notified >= 2; }));
    EXPECT_TRUE(reader.profile(index) == second);

    xcb_delete_property(writer.get(), writer.root(), atom);
    sync(writer.get());
    ASSERT_TRUE(pumpUntil(readerConnection.get(), reader, [&notified]() { return notified >= 3; }));
    EXPECT_TRUE(reader.profile(index).isEmpty());
}

TEST(MonitorProfileX11, AMissingOrWrongFormatPropertyReadsAsNone)
{
    XConnection connection;
    if (!connection.get()) {
        noDisplay();

        return;
    }
    const int index = 200000 + static_cast<int>(getpid() % 100000);
    const xcb_atom_t atom = intern(connection.get(), MonitorProfileX11::propertyName(index));
    xcb_delete_property(connection.get(), connection.root(), atom);
    sync(connection.get());
    QByteArray bytes("stale");
    EXPECT_FALSE(MonitorProfileX11::readProperty(connection.get(), connection.root(), atom, MonitorProfileX11::kDefaultChunkLongs, &bytes));
    EXPECT_TRUE(bytes.isEmpty());

    const uint32_t words[2] = { 1, 2 };
    xcb_change_property(connection.get(), XCB_PROP_MODE_REPLACE, connection.root(), atom, XCB_ATOM_CARDINAL, 32, 2, words);
    sync(connection.get());
    EXPECT_FALSE(MonitorProfileX11::readProperty(connection.get(), connection.root(), atom, MonitorProfileX11::kDefaultChunkLongs, &bytes));
    xcb_delete_property(connection.get(), connection.root(), atom);
    sync(connection.get());
}
