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

#ifndef Gui_PhotoLibraryPanel_h
#define Gui_PhotoLibraryPanel_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <memory>
#include <string>

#include <QtCore/QString>
#include <QtWidgets/QWidget>

#include "Engine/EngineFwd.h"
#include "Gui/GuiFwd.h"
#include "Gui/PanelWidget.h"

NATRON_NAMESPACE_ENTER

class PhotoCatalog;
class PhotoLibraryModel;

/**
 * @brief The photo library panel. It owns the catalog.
 *
 * An import or a rescan runs on a worker while the panel's own catalog calls (folder tree, culling,
 * metadata actions) are disabled. This is safe because the catalog refuses every other call with
 * busyError() while an import or rescan holds it (the connection is opened with SQLite's
 * serialized mode), and the model, the only GUI-thread reader left running, treats that refusal as
 * "try later" and is refreshed when the job ends. Neither job notifies from the GUI thread, so
 * refresh() after the job is what updates the grid. A job waits to start until the metadata
 * pane's queued edits have landed, and the pane is read-only while one waits or runs.
 *
 * Scripts read its state from the natronPhotoLibraryCatalog, natronPhotoLibraryRows,
 * natronPhotoLibraryBusy, natronPhotoLibraryMessage, natronPhotoLibraryThumbsRequested and
 * natronPhotoLibraryThumbsLoaded properties, and the Viewer loupe's from natronPhotoLibraryLoupe
 * (photos shown, 0 when closed), natronPhotoLibraryLoupeSources, natronPhotoLibraryLoupeInputs
 * (the Viewer inputs they are on), natronPhotoLibraryLoupeSizes and natronPhotoLibraryLoupeError.
 *
 * The grid lists what the filter bar above it matches within the sidebar's selection: a folder
 * subtree, a manual collection or a smart collection (whose own filter applies too). Scripts read
 * natronPhotoLibraryFilter (the bar's filter as JSON), natronPhotoLibraryScope ("catalog",
 * "folder:<id>" or "collection:<id>"), natronPhotoLibraryUnknownKeywords (keyword paths the shown
 * filters name that the catalog lacks), natronPhotoLibraryFilterBarOpen,
 * natronPhotoLibraryCollections (one "<set|manual|smart> <id> <parent id> <name>" per collection)
 * and natronPhotoLibraryCollectionWarnings (smart collections naming a deleted keyword). Tiles
 * dragged onto a manual collection join it.
 *
 * Selecting one tile shows it in the active Viewer, two tiles compare in its A/B wipe, and Esc or
 * an empty selection puts the Viewer back (see PhotoLoupe).
 **/
class PhotoLibraryPanel
    : public QWidget,
      public PanelWidget {
    GCC_DIAG_SUGGEST_OVERRIDE_OFF
    Q_OBJECT
    GCC_DIAG_SUGGEST_OVERRIDE_ON

public:
    explicit PhotoLibraryPanel(Gui* gui);

    ~PhotoLibraryPanel() override;

    PhotoCatalog* getCatalog() const;

    PhotoLibraryModel* getModel() const;

    /// Creates (create) or opens the catalog file and shows it, replacing the open one. Returns
    /// the error, empty on success, and leaves the open catalog as it was on failure.
    std::string openCatalogFile(const QString& path, bool create);

    /// A job (import, rescan, paste or sync) is running or waiting to start.
    bool isBusy() const;

    /// Puts the Viewer back as the loupe found it. Runs before the project is reset or another is
    /// loaded, so the loupe's hidden nodes and loaned Viewer state never outlive the project.
    /// rerender is false there: a render started then would race the viewers' shutdown.
    void closeLoupe(bool rerender = true);

public Q_SLOTS:

    void newCatalog();
    void openCatalog();
    void importPhotos();
    void rescan();
    void findMissingFolder();
    void saveMetadataToFile();
    void readMetadataFromFile();

    /// Keeps the current tile's rating, pick, label, title, caption and keywords for pasteMetadata().
    void copyMetadata();
    /// Applies fields picked from the copied metadata to the selected tiles, in one transaction.
    void pasteMetadata();
    /// Applies fields picked from the current tile to the rest of the selection, in one transaction.
    void syncMetadata();

    /// Keeps the latest version of the current tile's take for pasteDevelop().
    void copyDevelop();
    /// Saves the copied develop as the next version of each selected tile's take.
    void pasteDevelop();
    /// Takes back the files and catalog rows of the last pasteDevelop().
    void undoPasteDevelop();

protected:
    void notifyGuiClosing() override;
    void enterEvent(QEnterEvent* e) override;
    void leaveEvent(QEvent* e) override;
    void keyPressEvent(QKeyEvent* e) override;
    void keyReleaseEvent(QKeyEvent* e) override;
    void mousePressEvent(QMouseEvent* e) override;
    bool eventFilter(QObject* watched, QEvent* e) override;

private:
    struct Implementation;
    std::unique_ptr<Implementation> _imp;
};

NATRON_NAMESPACE_EXIT

#endif // Gui_PhotoLibraryPanel_h
