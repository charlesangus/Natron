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

class QMenu;

NATRON_NAMESPACE_ENTER

class PhotoCatalog;
class PhotoLibraryModel;

/**
 * @brief The photo library: a thumbnail grid (PhotoLibraryModel, drawn by PhotoLibraryTileDelegate)
 * over the open catalog, a folder tree beside it that filters the grid to a folder and its
 * subfolders, and a thumbnail size slider. With no catalog open it offers New Catalog and Open
 * Catalog. The panel owns the catalog, and every catalog call runs on the GUI thread except an
 * import or a rescan, which run on a worker holding the catalog while a progress bar and a Cancel
 * button show; the folder tree is disabled meanwhile and the grid is refreshed when the work ends.
 *
 * The File menu's catalog actions (populateFileMenu) live here: New Catalog, Open Catalog, Open
 * Recent Catalog, Import Photos, Rescan, Find Missing Folder, Save Metadata to File and Read
 * Metadata from File (these two act on the selected tiles). Recent catalogs are the
 * photoRecentCatalogs setting and the last one, photoLastCatalog, reopens when the Gui starts.
 *
 * Culling works on the selected tiles while the grid has focus, so the node graph's keys are
 * untouched: 0-5 rate, P picks, X rejects, U clears the pick, 6-9 set the red, yellow, green and
 * blue label (purple and "no label" are in the grid's context menu), Space expands or collapses the
 * current image's take stack (so does a click on its take badge), and the arrows, Home and End move
 * as the list view does. A take tile edits the take, an image tile the image; each kind goes through
 * one catalog call over all its ids. With the "Auto-advance" box checked, the current tile moves to
 * the next one after each edit.
 *
 * Scripts find its widgets by object name: photoLibraryPanel, photoLibraryView, photoLibraryFolders,
 * photoLibraryTileSize, photoLibraryAutoAdvance, photoLibraryProgress, photoLibraryCancel, photoLibraryStatus,
 * photoLibraryNewButton and photoLibraryOpenButton; the dialogs by PhotoCatalogDialog,
 * PhotoFolderDialog and PhotoImportDialog (widgets photoImportSources, photoImportRecursive,
 * photoImportMode, photoImportDestination and photoImportTemplate). It mirrors its state into the
 * natronPhotoLibraryCatalog (path, empty when none), natronPhotoLibraryRows, natronPhotoLibraryBusy
 * and natronPhotoLibraryMessage (the last job's summary or error) properties.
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

    /// Adds the catalog actions at the end of menu.
    void populateFileMenu(QMenu* menu);

    /// An import or a rescan is running.
    bool isBusy() const;

public Q_SLOTS:

    void newCatalog();
    void openCatalog();
    void importPhotos();
    void rescan();
    void findMissingFolder();
    void saveMetadataToFile();
    void readMetadataFromFile();

protected:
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
