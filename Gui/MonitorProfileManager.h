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

#ifndef Gui_MonitorProfileManager_h
#define Gui_MonitorProfileManager_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <map>
#include <memory>

#include <QByteArray>
#include <QObject>
#include <QString>
#include <QStringList>

#include "Engine/Icc/IccBakeService.h"
#include "Engine/Icc/IccProfile.h"
#include "Engine/ProjectColorManagement.h"
#include "Engine/Settings.h"

class QScreen;

NATRON_NAMESPACE_ENTER

class MonitorProfileColord;
class MonitorProfileX11;

/**
 * @brief Finds the monitor profile of each screen and turns it into the display tail a viewer
 * appends to its display processor.
 *
 * Monitor Profile decides where the profile comes from: Choose File takes the Monitor Profile File
 * on every screen; Automatic asks colord for the screen's device, else reads the screen's
 * _ICC_PROFILE property; None, or Automatic in a Wayland session, applies nothing.
 *
 * A matrix profile becomes an OpenColorIO FileTransform at once. A LUT or hybrid profile is baked
 * to a cube off the UI thread, and until the cube is ready the screen has no tail. A chosen file is
 * read again only by reload() or a new launch. Profiles are told apart by content, so a tail's key
 * changes exactly when the profile's bytes do.
 *
 * Lives on the UI thread.
 **/
class MonitorProfileManager
    : public QObject {
    Q_OBJECT

public:
    typedef ProjectColorManagement::DisplayTail DisplayTail;

    enum SourceEnum {
        eSourceNone,
        eSourceFile,
        eSourceColord,
        eSourceX11,
    };

    enum StateEnum {
        eStateNone, ///< nothing is applied
        eStatePreparing, ///< a LUT or hybrid profile is baking; the screen is shown uncorrected
        eStateReady, ///< tail is set
    };

    enum NoneReasonEnum {
        eNoneReasonNotFound,
        eNoneReasonModeNone,
        eNoneReasonWayland,
        eNoneReasonSearching, ///< colord has not answered yet
        eNoneReasonFailed, ///< the profile was found but could not be made into a tail
    };

    // One source's bytes.
    struct Candidate {
        SourceEnum source = eSourceNone;
        IccProfile::Bytes bytes;
        // A path or a property name.
        QString origin;
        // Why a source that should have given a profile did not; shown as a warning.
        QString error;
    };

    struct Sources {
        Settings::MonitorProfileModeEnum mode = Settings::eMonitorProfileModeAutomatic;
        bool wayland = false;
        Candidate file;
        bool colordPending = false;
        Candidate colord;
        Candidate x11;
    };

    struct Selection {
        IccProfile::Ptr profile;
        SourceEnum source = eSourceNone;
        QString origin;
        NoneReasonEnum noneReason = eNoneReasonNotFound;
        // Why a source's profile was ignored.
        QStringList warnings;
    };

    struct Resolved {
        StateEnum state = eStateNone;
        SourceEnum source = eSourceNone;
        QString origin;
        NoneReasonEnum noneReason = eNoneReasonNotFound;
        IccProfile::Ptr profile;
        // Null unless state is eStateReady.
        DisplayTail::Ptr tail;
        QStringList warnings;

        QByteArray tailKey() const { return tail ? tail->key() : QByteArray(); }

        /**
         * @brief One line for the viewer. @p displayName is the viewer's display, which the screen
         * is assumed to match when nothing is applied.
         **/
        QString statusText(const QString& displayName) const;

        // The profile, where it came from and the warnings.
        QString toolTip() const;

        bool sameAs(const Resolved& other) const;
    };

    struct Options {
        bool useX11 = true;
        bool useColord = true;
        bool followSettings = true;
        bool followScreens = true;
        // Negative detects the session; 0 or 1 forces it.
        int wayland = -1;
        // Where matrix profiles are copied; empty for MonitorProfiles in the disk cache.
        QString cacheDirectory;
        // Null for IccBakeService::global().
        IccBakeService* bakeService = nullptr;
    };

    /**
     * @brief The choice among @p sources that Monitor Profile asks for, without the tail.
     **/
    static Selection select(const Sources& sources);

    /**
     * @brief Whether @p profile can stand for a monitor: an RGB display or colour space profile
     * that lcms2 reads. Otherwise @p reason says why not.
     **/
    static bool isUsableMonitorProfile(const IccProfile& profile, QString* reason);

    static bool isWaylandSession();

    /**
     * @brief The application's manager, made on the first call, which must be on the UI thread.
     **/
    static MonitorProfileManager* instance();

    explicit MonitorProfileManager(const Options& options, QObject* parent = nullptr);

    ~MonitorProfileManager() OVERRIDE;

    /**
     * @brief What applies to the screen called @p screenName, QScreen::name(). The first call for a
     * screen resolves it without emitting monitorProfileChanged().
     **/
    const Resolved& resolved(const QString& screenName);
    const Resolved& resolved(const QScreen* screen);

    Settings::MonitorProfileModeEnum mode() const { return _mode; }

    // Used when the manager does not follow the Settings.
    void setPreferences(Settings::MonitorProfileModeEnum mode, const QString& file);

    /**
     * @brief Reads the Monitor Profile File and colord's profile files again.
     **/
    void reload();

Q_SIGNALS:
    void monitorProfileChanged(const QString& screenName);

private:
    struct Screen {
        Resolved resolved;
        IccBakeService::ClientId bakeClient = 0;
        quint64 generation = 0;
    };

    void readSettings();
    void updateAll();
    void update(const QString& screenName, bool notify);
    void forgetScreen(const QString& screenName);
    // colord rewrites a profile in place on a recalibration, so its files are read again whenever it
    // announces a change; a chosen file still waits for reload().
    void rereadColordFiles();
    Sources gatherSources(const QString& screenName);
    Candidate fileCandidate(const QString& path, SourceEnum source);
    DisplayTail::Ptr matrixTail(const IccProfile::Ptr& profile, QString* error) const;
    void requestCube(const QString& screenName, Screen& screen, const IccProfile::Ptr& profile);
    void onCubeBaked(const QString& screenName, quint64 generation, const IccBakeService::Result& result);
    void setResolved(const QString& screenName, Screen& screen, const Resolved& resolved, bool notify);

    Options _options;
    IccBakeService* _bake;
    bool _wayland;
    QString _cacheDirectory;
    Settings::MonitorProfileModeEnum _mode;
    QString _file;
    std::unique_ptr<MonitorProfileX11> _x11;
    MonitorProfileColord* _colord;
    std::map<QString, Candidate> _files;
    std::map<QString, Screen> _screens;
};

NATRON_NAMESPACE_EXIT

#endif // Gui_MonitorProfileManager_h
