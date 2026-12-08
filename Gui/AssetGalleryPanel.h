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

#ifndef Gui_AssetGalleryPanel_h
#define Gui_AssetGalleryPanel_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <memory>

#include <QWidget>

#include "Engine/EngineFwd.h"
#include "Gui/GuiFwd.h"
#include "Gui/PanelWidget.h"

NATRON_NAMESPACE_ENTER

/**
 * @brief Lists the USD assets of the library folders set in the preferences (assetGalleryPaths) as a
 * grid of thumbnails or a list, filtered by search text, star, tags, kind and folder. Assets drag out
 * as their absolute paths. The folders are scanned on worker threads while the panel is shown, and
 * rescanned when they change on disk; nothing is scanned while it is hidden.
 *
 * Scripts find its widgets by object name: assetGalleryPanel, assetGalleryToolbar, assetGalleryRoot,
 * assetGalleryAddFolder, assetGalleryRemoveFolder, assetGalleryRefresh, assetGallerySearch,
 * assetGalleryStarred, assetGalleryTags, assetGalleryKind, assetGalleryViewMode, assetGallerySize,
 * assetGalleryFilters (shown instead of the filter buttons when the panel is narrow),
 * assetGalleryEmpty, assetGalleryView and assetGalleryStatus. It mirrors its state into the
 * natronAssetGalleryCount (assets shown), natronAssetGalleryTotal (assets found),
 * natronAssetGalleryBusy, natronAssetGalleryErrors, natronAssetGalleryScansFinished,
 * natronAssetGalleryThumbnailRequests and natronAssetGalleryCollapsed properties.
 **/
class AssetGalleryPanel
    : public QWidget,
      public PanelWidget {
    GCC_DIAG_SUGGEST_OVERRIDE_OFF
    Q_OBJECT
    GCC_DIAG_SUGGEST_OVERRIDE_ON
    // How many thumbnail decodes were queued so far; scripts compare it with the rows in view.
    Q_PROPERTY(qulonglong natronAssetGalleryThumbnailRequests READ thumbnailRequests)

public:
    explicit AssetGalleryPanel(Gui* gui);

    ~AssetGalleryPanel() override;

    qulonglong thumbnailRequests() const;

    AssetGalleryModel* model() const;

    AssetGalleryFilter* filter() const;

    AssetGalleryScanner* scanner() const;

protected:
    void enterEvent(QEnterEvent* e) override;
    void leaveEvent(QEvent* e) override;
    void keyPressEvent(QKeyEvent* e) override;
    void keyReleaseEvent(QKeyEvent* e) override;
    void mousePressEvent(QMouseEvent* e) override;
    void showEvent(QShowEvent* e) override;
    void hideEvent(QHideEvent* e) override;
    void resizeEvent(QResizeEvent* e) override;

private:
    struct Implementation;
    std::unique_ptr<Implementation> _imp;
};

NATRON_NAMESPACE_EXIT

#endif // Gui_AssetGalleryPanel_h
