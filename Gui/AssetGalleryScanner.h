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

#include <functional>
#include <memory>

#include <QtCore/QObject>
#include <QtCore/QStringList>

#include "Engine/AssetGallerySidecar.h"

NATRON_NAMESPACE_ENTER

class AssetGalleryModel;

/**
 * @brief Fills an AssetGalleryModel from its roots on worker threads and keeps it current.
 *
 * One long-lived thread walks the roots, so two walks never compete for the disk; a new scan
 * replaces the one waiting to run and cancels the one under way. Changing the roots, refreshing or
 * going inactive cancels the scan under way; its rows stay until the next scan of their root diffs
 * them. A second thread does every other file access: the watcher, sidecar reads and writes, and
 * root canonicalisation, so the main thread never touches the disk. While active, the roots and
 * their sidecar files are watched: a change to a root's top level rescans that root once the scan
 * under way ends, an edit of a sidecar reloads only the tags and stars.
 */
class AssetGalleryScanner
    : public QObject {
    GCC_DIAG_SUGGEST_OVERRIDE_OFF
    Q_OBJECT
    GCC_DIAG_SUGGEST_OVERRIDE_ON

public:
    explicit AssetGalleryScanner(AssetGalleryModel* model,
                                 QObject* parent = nullptr);

    // Cancels the work under way and waits a short while for it; a thread stuck on an unresponsive
    // disk is left to finish on its own and reports nothing.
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

    // AssetGalleryScan::canonicalRoots off the main thread; done runs on the main thread, and not at
    // all once the scanner is destroyed.
    void canonicalize(const QStringList& paths,
                      const std::function<void(const QStringList&)>& done);

    // Writes the edit into the root's sidecar off the main thread and reloads the sidecar into the
    // model; done runs on the main thread, and not at all once the scanner is destroyed.
    void applySidecarEdit(const QString& root,
                          const AssetGallerySidecar::Edit& edit,
                          const std::function<void(bool ok, const QString& error)>& done);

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
