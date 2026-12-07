/* ***** BEGIN LICENSE BLOCK *****
 * This file is part of Natron <https://natrongithub.github.io/>,
 * (C) 2018-2023 The Natron developers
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

#ifndef Gui_AssetGalleryScanner_h
#define Gui_AssetGalleryScanner_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <memory>

#include <QtCore/QObject>
#include <QtCore/QStringList>

NATRON_NAMESPACE_ENTER

class AssetGalleryModel;

/**
 * @brief Fills an AssetGalleryModel from its roots on worker threads and keeps it current.
 *
 * Each scan runs on its own thread, which first joins the one it replaces, so the main thread never
 * waits on a walk and two walks never compete for the disk. Changing the roots, refreshing or going
 * inactive cancels the scan under way; its rows stay until the next scan of their root diffs them.
 * While active, the roots and their sidecar files are watched: a change to a root's top level
 * rescans that root, an edit of a sidecar reloads only the tags and stars.
 */
class AssetGalleryScanner
    : public QObject {
    GCC_DIAG_SUGGEST_OVERRIDE_OFF
    Q_OBJECT
    GCC_DIAG_SUGGEST_OVERRIDE_ON

public:
    explicit AssetGalleryScanner(AssetGalleryModel* model,
                                 QObject* parent = nullptr);

    // Cancels and joins the scans under way.
    ~AssetGalleryScanner() override;

    // Canonical roots (AssetGalleryScan::canonicalRoots); the model drops the rows of the others at
    // once, and an active scanner rescans.
    void setRoots(const QStringList& roots);

    QStringList roots() const;

    void setActive(bool active);

    bool isActive() const;

    // Rescans every root, keeping the rows that did not change.
    void refresh();

    bool isBusy() const;

    // The problems of the last scan of each root and of its sidecar, one readable line each.
    QStringList errors() const;

    // Folders that could not be listed, over every root.
    int unreadableFolderCount() const;

    quint64 scansStarted() const;

    quint64 scansFinished() const;

    // Scans cancelled before they finished.
    quint64 scansCancelled() const;

    quint64 sidecarReloads() const;

Q_SIGNALS:

    void busyChanged(bool busy);

    void errorsChanged();

    // A scan went through every root it was given.
    void scanFinished();

private:
    struct Implementation;
    std::unique_ptr<Implementation> _imp;
};

NATRON_NAMESPACE_EXIT

#endif // Gui_AssetGalleryScanner_h
