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

#include "MonitorProfileX11.h"

#include <algorithm>
#include <cstdlib>
#include <cstring>

#include <QCoreApplication>
#include <QGuiApplication>
#include <QtGui/qguiapplication_platform.h>

#include <xcb/randr.h>

NATRON_NAMESPACE_ENTER

namespace {

struct FreeReply {
    void operator()(void* reply) const { std::free(reply); }
};

template <typename T>
using ReplyPtr = std::unique_ptr<T, FreeReply>;

// A property replaced while it is read in chunks shows as a new type; one replaced with the same
// type sends a PropertyNotify, which reads it again.
const int kMaxRestarts = 4;

QString
atomName(xcb_connection_t* connection,
         xcb_get_atom_name_cookie_t cookie)
{
    ReplyPtr<xcb_get_atom_name_reply_t> reply(xcb_get_atom_name_reply(connection, cookie, nullptr));
    if (!reply) {
        return QString();
    }

    return QString::fromLatin1(xcb_get_atom_name_name(reply.get()), xcb_get_atom_name_name_length(reply.get()));
}

bool
readOutputProperty(xcb_connection_t* connection,
                   xcb_randr_output_t output,
                   xcb_atom_t property,
                   quint32 chunkLongs,
                   QByteArray* bytes)
{
    bytes->clear();
    quint32 offset = 0;
    for (;;) {
        const xcb_randr_get_output_property_cookie_t cookie = xcb_randr_get_output_property(connection, output, property, XCB_GET_PROPERTY_TYPE_ANY, offset, chunkLongs, 0, 0);
        ReplyPtr<xcb_randr_get_output_property_reply_t> reply(xcb_randr_get_output_property_reply(connection, cookie, nullptr));
        if (!reply || (reply->type == XCB_ATOM_NONE) || (reply->format != 8)) {
            bytes->clear();

            return false;
        }
        const int length = xcb_randr_get_output_property_data_length(reply.get());
        bytes->append(reinterpret_cast<const char*>(xcb_randr_get_output_property_data(reply.get())), length);
        if (reply->bytes_after == 0) {
            return true;
        }
        if ((length <= 0) || (length % 4 != 0)) {
            bytes->clear();

            return false;
        }
        offset += static_cast<quint32>(length / 4);
    }
}

} // anon namespace

int
MonitorProfileX11::propertyIndexForScreen(const std::vector<Monitor>& monitors,
                                          const QString& screenName)
{
    if (monitors.empty()) {
        return 0;
    }
    for (std::size_t i = 0; i < monitors.size(); ++i) {
        if ((monitors[i].name == screenName) || monitors[i].outputs.contains(screenName)) {
            return static_cast<int>(i);
        }
    }

    return -1;
}

QByteArray
MonitorProfileX11::propertyName(int index)
{
    if (index <= 0) {
        return QByteArray("_ICC_PROFILE");
    }

    return QByteArray("_ICC_PROFILE_") + QByteArray::number(index);
}

bool
MonitorProfileX11::readProperty(xcb_connection_t* connection,
                                xcb_window_t window,
                                xcb_atom_t property,
                                quint32 chunkLongs,
                                QByteArray* bytes)
{
    bytes->clear();
    if (!connection || (property == XCB_ATOM_NONE)) {
        return false;
    }
    chunkLongs = std::max<quint32>(chunkLongs, 1);
    quint32 offset = 0;
    xcb_atom_t type = XCB_ATOM_NONE;
    int restarts = 0;
    for (;;) {
        const xcb_get_property_cookie_t cookie = xcb_get_property(connection, 0, window, property, XCB_GET_PROPERTY_TYPE_ANY, offset, chunkLongs);
        ReplyPtr<xcb_get_property_reply_t> reply(xcb_get_property_reply(connection, cookie, nullptr));
        if (!reply || (reply->type == XCB_ATOM_NONE) || (reply->format != 8)) {
            bytes->clear();

            return false;
        }
        if (offset == 0) {
            type = reply->type;
        } else if (reply->type != type) {
            if (++restarts > kMaxRestarts) {
                bytes->clear();

                return false;
            }
            bytes->clear();
            offset = 0;
            continue;
        }
        const int length = xcb_get_property_value_length(reply.get());
        bytes->append(static_cast<const char*>(xcb_get_property_value(reply.get())), length);
        if (reply->bytes_after == 0) {
            return true;
        }
        if ((length <= 0) || (length % 4 != 0)) {
            bytes->clear();

            return false;
        }
        offset += static_cast<quint32>(length / 4);
    }
}

std::unique_ptr<MonitorProfileX11>
MonitorProfileX11::createForApplication()
{
    QGuiApplication* app = qobject_cast<QGuiApplication*>(QCoreApplication::instance());
    if (!app) {
        return std::unique_ptr<MonitorProfileX11>();
    }
    QNativeInterface::QX11Application* x11 = app->nativeInterface<QNativeInterface::QX11Application>();
    xcb_connection_t* connection = x11 ? x11->connection() : nullptr;
    if (!connection || xcb_connection_has_error(connection)) {
        return std::unique_ptr<MonitorProfileX11>();
    }
    const xcb_screen_iterator_t screens = xcb_setup_roots_iterator(xcb_get_setup(connection));
    if (!screens.rem) {
        return std::unique_ptr<MonitorProfileX11>();
    }
    std::unique_ptr<MonitorProfileX11> reader(new MonitorProfileX11(connection, screens.data->root));
    reader->installEventFilter();

    return reader;
}

MonitorProfileX11::MonitorProfileX11(xcb_connection_t* connection,
                                     xcb_window_t root,
                                     QObject* parent)
    : QObject(parent)
    , _connection(connection)
    , _root(root)
    , _chunkLongs(kDefaultChunkLongs)
    , _filterInstalled(false)
    , _randrFirstEvent(0)
    , _monitorsValid(false)
{
    // Event masks are per client, so this keeps the events Qt asked for on the same connection.
    const xcb_get_window_attributes_cookie_t cookie = xcb_get_window_attributes(_connection, _root);
    ReplyPtr<xcb_get_window_attributes_reply_t> attributes(xcb_get_window_attributes_reply(_connection, cookie, nullptr));
    const quint32 mask = (attributes ? attributes->your_event_mask : 0) | XCB_EVENT_MASK_PROPERTY_CHANGE;
    xcb_change_window_attributes(_connection, _root, XCB_CW_EVENT_MASK, &mask);

    const xcb_query_extension_reply_t* randr = xcb_get_extension_data(_connection, &xcb_randr_id);
    if (randr && randr->present) {
        const xcb_randr_query_version_cookie_t versionCookie = xcb_randr_query_version(_connection, 1, 5);
        ReplyPtr<xcb_randr_query_version_reply_t> version(xcb_randr_query_version_reply(_connection, versionCookie, nullptr));
        if (version && ((version->major_version > 1) || (version->minor_version >= 5))) {
            _randrFirstEvent = randr->first_event;
        }
    }
    xcb_flush(_connection);
}

MonitorProfileX11::~MonitorProfileX11()
{
    if (_filterInstalled && QCoreApplication::instance()) {
        QCoreApplication::instance()->removeNativeEventFilter(this);
    }
}

void
MonitorProfileX11::installEventFilter()
{
    if (!_filterInstalled && QCoreApplication::instance()) {
        QCoreApplication::instance()->installNativeEventFilter(this);
        _filterInstalled = true;
    }
}

void
MonitorProfileX11::setChunkLongs(quint32 chunkLongs)
{
    _chunkLongs = std::max<quint32>(chunkLongs, 1);
}

bool
MonitorProfileX11::nativeEventFilter(const QByteArray& eventType,
                                     void* message,
                                     qintptr* /*result*/)
{
    if (message && (eventType == "xcb_generic_event_t")) {
        handleEvent(static_cast<const xcb_generic_event_t*>(message));
    }

    return false;
}

bool
MonitorProfileX11::handleEvent(const xcb_generic_event_t* event)
{
    if (!event) {
        return false;
    }
    const quint8 type = event->response_type & 0x7f;
    if (type == XCB_PROPERTY_NOTIFY) {
        const xcb_property_notify_event_t* notify = reinterpret_cast<const xcb_property_notify_event_t*>(event);
        if (notify->window != _root) {
            return false;
        }
        const std::map<xcb_atom_t, int>::const_iterator found = _indexOfAtom.find(notify->atom);
        if (found == _indexOfAtom.end()) {
            return false;
        }
        _profiles.erase(found->second);
        Q_EMIT profileChanged(found->second);

        return true;
    }
    if (_randrFirstEvent && ((type == _randrFirstEvent + XCB_RANDR_SCREEN_CHANGE_NOTIFY) || (type == _randrFirstEvent + XCB_RANDR_NOTIFY))) {
        _monitorsValid = false;
        Q_EMIT monitorsChanged();

        return true;
    }

    return false;
}

xcb_atom_t
MonitorProfileX11::internAtom(const char* name)
{
    const xcb_intern_atom_cookie_t cookie = xcb_intern_atom(_connection, 0, static_cast<quint16>(std::strlen(name)), name);
    ReplyPtr<xcb_intern_atom_reply_t> reply(xcb_intern_atom_reply(_connection, cookie, nullptr));

    return reply ? reply->atom : static_cast<xcb_atom_t>(XCB_ATOM_NONE);
}

xcb_atom_t
MonitorProfileX11::atomFor(int index)
{
    const std::map<int, xcb_atom_t>::const_iterator found = _atoms.find(index);
    if (found != _atoms.end()) {
        return found->second;
    }
    const xcb_atom_t atom = internAtom(propertyName(index).constData());
    if (atom != XCB_ATOM_NONE) {
        _atoms[index] = atom;
        _indexOfAtom[atom] = index;
    }

    return atom;
}

const QByteArray&
MonitorProfileX11::profile(int index)
{
    index = std::max(index, 0);
    CachedProfile& cached = _profiles[index];
    if (!cached.valid) {
        if (!readProperty(_connection, _root, atomFor(index), _chunkLongs, &cached.bytes)) {
            cached.bytes.clear();
        }
        cached.valid = true;
    }

    return cached.bytes;
}

const std::vector<MonitorProfileX11::Monitor>&
MonitorProfileX11::monitors()
{
    if (!_monitorsValid) {
        refreshMonitors();
        _monitorsValid = true;
    }

    return _monitors;
}

void
MonitorProfileX11::refreshMonitors()
{
    _monitors.clear();
    _outputIds.clear();
    _edids.clear();
    if (!_randrFirstEvent) {
        return;
    }
    const xcb_randr_get_monitors_cookie_t cookie = xcb_randr_get_monitors(_connection, _root, 1);
    ReplyPtr<xcb_randr_get_monitors_reply_t> reply(xcb_randr_get_monitors_reply(_connection, cookie, nullptr));
    if (!reply) {
        return;
    }
    std::vector<xcb_get_atom_name_cookie_t> nameCookies;
    std::vector<std::vector<xcb_randr_output_t>> outputs;
    for (xcb_randr_monitor_info_iterator_t it = xcb_randr_get_monitors_monitors_iterator(reply.get()); it.rem; xcb_randr_monitor_info_next(&it)) {
        Monitor monitor;
        monitor.primary = it.data->primary != 0;
        _monitors.push_back(monitor);
        nameCookies.push_back(xcb_get_atom_name(_connection, it.data->name));
        const xcb_randr_output_t* ids = xcb_randr_monitor_info_outputs(it.data);
        outputs.push_back(std::vector<xcb_randr_output_t>(ids, ids + xcb_randr_monitor_info_outputs_length(it.data)));
    }
    std::vector<std::vector<xcb_randr_get_output_info_cookie_t>> outputCookies(outputs.size());
    for (std::size_t i = 0; i < outputs.size(); ++i) {
        for (xcb_randr_output_t output : outputs[i]) {
            outputCookies[i].push_back(xcb_randr_get_output_info(_connection, output, XCB_CURRENT_TIME));
        }
    }
    for (std::size_t i = 0; i < _monitors.size(); ++i) {
        _monitors[i].name = atomName(_connection, nameCookies[i]);
        for (std::size_t j = 0; j < outputCookies[i].size(); ++j) {
            ReplyPtr<xcb_randr_get_output_info_reply_t> info(xcb_randr_get_output_info_reply(_connection, outputCookies[i][j], nullptr));
            if (!info) {
                continue;
            }
            const QString name = QString::fromUtf8(reinterpret_cast<const char*>(xcb_randr_get_output_info_name(info.get())), xcb_randr_get_output_info_name_length(info.get()));
            _monitors[i].outputs.push_back(name);
            _outputIds[name] = outputs[i][j];
        }
    }
}

const QByteArray&
MonitorProfileX11::outputEdid(const QString& outputName)
{
    monitors();
    const std::map<QString, QByteArray>::const_iterator cached = _edids.find(outputName);
    if (cached != _edids.end()) {
        return cached->second;
    }
    QByteArray& edid = _edids[outputName];
    const std::map<QString, quint32>::const_iterator output = _outputIds.find(outputName);
    if (output != _outputIds.end()) {
        const xcb_atom_t atom = internAtom("EDID");
        if ((atom == XCB_ATOM_NONE) || !readOutputProperty(_connection, output->second, atom, _chunkLongs, &edid)) {
            edid.clear();
        }
    }

    return edid;
}

NATRON_NAMESPACE_EXIT
