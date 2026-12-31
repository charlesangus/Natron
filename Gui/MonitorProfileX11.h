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

#ifndef Gui_MonitorProfileX11_h
#define Gui_MonitorProfileX11_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <map>
#include <memory>
#include <vector>

#include <QAbstractNativeEventFilter>
#include <QByteArray>
#include <QObject>
#include <QString>
#include <QStringList>

#include <xcb/xcb.h>

NATRON_NAMESPACE_ENTER

/**
 * @brief Reads the monitor profiles X11 clients publish on the root window: `_ICC_PROFILE` for the
 * first monitor, `_ICC_PROFILE_1`, `_ICC_PROFILE_2`... for the others.
 *
 * The getters make X server round trips when their cache is stale, so call them from the UI thread
 * but never from a paint event. The caches last until the server reports a change, which
 * profileChanged() and monitorsChanged() announce.
 **/
class MonitorProfileX11
    : public QObject,
      public QAbstractNativeEventFilter {
    Q_OBJECT

public:
    struct Monitor {
        // The RandR monitor's name, which Qt uses as the QScreen's name.
        QString name;
        QStringList outputs;
        bool primary = false;
    };

    // In 32-bit units, as the protocol counts property offsets: 256 KB per request.
    static constexpr quint32 kDefaultChunkLongs = 64 * 1024;

    /**
     * @brief The property number of the screen called @p screenName: its position in @p monitors,
     * which is the RandR monitor order, matched by the monitor's name or one of its outputs. Without
     * RandR monitors there is one screen, number 0. Returns -1 for a screen not in the list.
     **/
    static int propertyIndexForScreen(const std::vector<Monitor>& monitors, const QString& screenName);

    // "_ICC_PROFILE" for 0, "_ICC_PROFILE_<n>" after.
    static QByteArray propertyName(int index);

    /**
     * @brief Reads all of an 8-bit property, @p chunkLongs 32-bit units per request, until the
     * server has nothing left. Returns false, with @p bytes empty, when the property is missing,
     * not 8-bit, or the server fails.
     **/
    static bool readProperty(xcb_connection_t* connection,
                             xcb_window_t window,
                             xcb_atom_t property,
                             quint32 chunkLongs,
                             QByteArray* bytes);

    /**
     * @brief A reader on the application's X connection, with its event filter installed. Null when
     * the application does not run on X11.
     **/
    static std::unique_ptr<MonitorProfileX11> createForApplication();

    /**
     * @brief A reader on @p connection, which it does not own, watching @p root. Adds property
     * changes to the event mask this connection already has on @p root. Events reach it through
     * handleEvent(), which the installed event filter calls for the application's connection.
     **/
    MonitorProfileX11(xcb_connection_t* connection, xcb_window_t root, QObject* parent = nullptr);

    ~MonitorProfileX11() OVERRIDE;

    void installEventFilter();

    /**
     * @brief Takes one event of the connection. Returns whether it changed a cache.
     **/
    bool handleEvent(const xcb_generic_event_t* event);

    const std::vector<Monitor>& monitors();

    /**
     * @brief The bytes of property number @p index, empty when there is none.
     **/
    const QByteArray& profile(int index);

    /**
     * @brief The EDID of the RandR output called @p outputName, empty when it has none.
     **/
    const QByteArray& outputEdid(const QString& outputName);

    void setChunkLongs(quint32 chunkLongs);

    bool nativeEventFilter(const QByteArray& eventType, void* message, qintptr* result) OVERRIDE;

Q_SIGNALS:
    void profileChanged(int index);
    void monitorsChanged();

private:
    struct CachedProfile {
        QByteArray bytes;
        bool valid = false;
    };

    xcb_atom_t atomFor(int index);
    xcb_atom_t internAtom(const char* name);
    void refreshMonitors();

    xcb_connection_t* _connection;
    xcb_window_t _root;
    quint32 _chunkLongs;
    bool _filterInstalled;
    // 0 when the server has no RandR.
    quint8 _randrFirstEvent;
    bool _monitorsValid;
    std::vector<Monitor> _monitors;
    std::map<QString, quint32> _outputIds;
    std::map<QString, QByteArray> _edids;
    std::map<int, xcb_atom_t> _atoms;
    std::map<xcb_atom_t, int> _indexOfAtom;
    std::map<int, CachedProfile> _profiles;
};

NATRON_NAMESPACE_EXIT

#endif // Gui_MonitorProfileX11_h
