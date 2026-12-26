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

#ifndef Gui_PhotoMetadataSyncDialog_h
#define Gui_PhotoMetadataSyncDialog_h

#include "Global/Macros.h"

#include <memory>

#include <QtCore/QString>
#include <QtWidgets/QDialog>

#include "Engine/Photo/PhotoCatalog.h"

NATRON_NAMESPACE_ENTER

/**
 * @brief Picks which of a tile's metadata fields to copy onto other tiles: rating, pick, colour
 * label, title, caption and keywords, each shown with the value it would write. Keywords
 * replace the keywords the other tiles hold.
 **/
class PhotoMetadataSyncDialog : public QDialog {
    GCC_DIAG_SUGGEST_OVERRIDE_OFF
    Q_OBJECT
    GCC_DIAG_SUGGEST_OVERRIDE_ON

public:
    /// The fields the dialog offers, as PhotoCatalog::ChangeField bits.
    static unsigned allFields();

    /// intro says what is copied where; checked is the fields ticked at first; applyText names
    /// the accept button.
    PhotoMetadataSyncDialog(const QString& windowTitle, const QString& intro, const QString& applyText,
                            const PhotoCatalog::MetadataFields& fields, unsigned checked, QWidget* parent = nullptr);
    ~PhotoMetadataSyncDialog() override;

    /// The fields ticked, as PhotoCatalog::ChangeField bits.
    unsigned fields() const;

private:
    struct Implementation;
    std::unique_ptr<Implementation> _imp;
};

NATRON_NAMESPACE_EXIT

#endif // Gui_PhotoMetadataSyncDialog_h
