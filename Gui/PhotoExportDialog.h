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

#ifndef Gui_PhotoExportDialog_h
#define Gui_PhotoExportDialog_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <memory>
#include <string>
#include <vector>

#include <QtWidgets/QDialog>
#include <QtWidgets/QWidget>

#include "Engine/Photo/PhotoExport.h"
#include "Gui/GuiFwd.h"

NATRON_NAMESPACE_ENTER

/**
 * @brief Picks and edits the preset the selected tiles are exported with. Presets can be saved
 * under a new name or deleted (built-ins excepted). While open, the dialog counts the files the
 * export would write, and lists the tiles that cannot be exported. Each image's project is read
 * once, one per event loop turn; each edit then replans on a worker thread, cancelling the plan
 * it replaces.
 *
 * Publishes for scripts: natronPhotoExportPlanned (the count is current) and
 * natronPhotoExportPlannedFiles.
 **/
class PhotoExportDialog : public QDialog {
    GCC_DIAG_SUGGEST_OVERRIDE_OFF
    Q_OBJECT
    GCC_DIAG_SUGGEST_OVERRIDE_ON

public:
    /// skipped lists the selected tiles left out of items, with the reason.
    PhotoExportDialog(const std::vector<PhotoExportItem>& items, const std::vector<std::string>& skipped, QWidget* parent = nullptr);
    ~PhotoExportDialog() override;

    /// The preset as edited.
    PhotoExportPreset preset() const;

private:
    struct Implementation;
    std::unique_ptr<Implementation> _imp;
};

/**
 * @brief The Library's export queue: runs the exports handed to it one after the other, and lists
 * every image that failed or was skipped until cleared. Each render of the running export is a
 * task of the Progress panel, where cancelling it cancels the export. An export matching the
 * viewer writes through the display and view the active viewer shows when it is queued. Hidden
 * while it has nothing to show.
 *
 * Publishes for scripts: natronPhotoExportRunning (bool), natronPhotoExportFinished (exports
 * ended), natronPhotoExportFiles (files written, all exports) and natronPhotoExportErrors.
 **/
class PhotoExportQueue : public QWidget {
    GCC_DIAG_SUGGEST_OVERRIDE_OFF
    Q_OBJECT
    GCC_DIAG_SUGGEST_OVERRIDE_ON

public:
    explicit PhotoExportQueue(Gui* gui, QWidget* parent = nullptr);
    ~PhotoExportQueue() override;

    /// Queues an export; skipped are the selected tiles left out of items, listed as errors.
    void enqueue(const std::vector<PhotoExportItem>& items, const PhotoExportPreset& preset, const std::vector<std::string>& skipped);

    bool isRunning() const;

    /// Cancels the running export and drops the queued ones.
    void cancelAll();

Q_SIGNALS:
    void runningChanged(bool running);

private:
    struct Implementation;
    std::unique_ptr<Implementation> _imp;
};

NATRON_NAMESPACE_EXIT

#endif // Gui_PhotoExportDialog_h
