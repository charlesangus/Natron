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

#ifndef Gui_PhotoMetadataPane_h
#define Gui_PhotoMetadataPane_h

#include "Global/Macros.h"

#include <cstdint>
#include <functional>
#include <memory>
#include <vector>

#include <QtCore/QString>
#include <QtWidgets/QWidget>

NATRON_NAMESPACE_ENTER

class PhotoCatalog;

/**
 * @brief The Library's metadata pane for the selected tiles: a read-only EXIF summary (camera,
 * lens, exposure, capture date, size), the editable rating, pick, colour label, title and
 * caption, and the keyword tree with a type-ahead entry. A field whose value differs across the
 * selection reads "<mixed>"; leaving it untouched leaves every value as it is.
 *
 * Edits go to the catalog through its setters and never to a sidecar. Rating, pick and label of
 * a selected take are the take's own; title, caption and keywords of a take are its image's.
 * Rating, pick and label are set on the GUI thread, in step with the Library's cull keys. Title,
 * caption, keyword and keyword tree edits, which can touch every image of the selection, are
 * queued in order on one worker thread through PhotoCatalog::runQueuedWrite, so they wait for
 * the catalog instead of being refused and give way to any GUI-thread call. A failure is
 * reported through editFailed and the pane reads again.
 *
 * What the pane shows is read on a worker thread under PhotoCatalog::PreemptibleReads, so a
 * large selection never stalls the GUI thread; a newer selection or a catalog change cancels a
 * running read and starts another. Until a read for the selection lands, the fields are
 * read-only; a failed read clears them and leaves them so.
 *
 * Scripts read natronPhotoMetadataItems (tiles selected), natronPhotoMetadataLoading (isReading()),
 * natronPhotoMetadataTitle, natronPhotoMetadataCaption, natronPhotoMetadataRating,
 * natronPhotoMetadataPick, natronPhotoMetadataLabel (each its text, or "<mixed>"),
 * natronPhotoMetadataExif ("<field>: <value>" per summary line), natronPhotoMetadataExifTags
 * ("<key>: <value>" per EXIF tag) and natronPhotoKeywordTree (PhotoKeywordTree::describe()).
 *
 * For a selection of one image, or of takes of one image, the EXIF list shows every EXIF tag of
 * the image file under the metadata keys a Read node gives them (PhotoMetadata::exifMetadata()).
 **/
class PhotoMetadataPane : public QWidget {
    GCC_DIAG_SUGGEST_OVERRIDE_OFF
    Q_OBJECT
    GCC_DIAG_SUGGEST_OVERRIDE_ON

public:
    static const char* mixedText();

    explicit PhotoMetadataPane(QWidget* parent = nullptr);
    ~PhotoMetadataPane() override;

    /// Switches to another catalog or none, cancelling and waiting for a running read. Edits
    /// still queued for the previous catalog land in it without holding up the GUI thread; they
    /// keep it alive until then.
    void setCatalog(const std::shared_ptr<PhotoCatalog>& catalog);

    /// The tiles to show and edit; a read follows shortly after.
    void setSelection(const std::vector<std::int64_t>& imageIds, const std::vector<std::int64_t>& takeIds);

    /// Reads the selection again, as after an edit made elsewhere.
    void refresh();

    /// A read for the current selection is running or queued, typed caption text is waiting to
    /// be saved, or an edit is queued or being written.
    bool isReading() const;

    /// Saves typed text not yet saved, then runs next on the GUI thread once every edit queued so
    /// far has landed: at once when none is pending. Dropped if the pane goes away first.
    void whenWritten(const std::function<void()>& next);

    /// While locked (a Library job runs), typed text is saved first and the fields are read-only;
    /// an edit tried then is reported through editFailed as the busy error.
    void setLocked(bool locked);

Q_SIGNALS:
    /// An edit or a read failed with error (PhotoCatalog's message).
    void editFailed(const QString& error);

protected:
    bool eventFilter(QObject* watched, QEvent* e) override;

private:
    struct Implementation;
    std::unique_ptr<Implementation> _imp;
};

NATRON_NAMESPACE_EXIT

#endif // Gui_PhotoMetadataPane_h
