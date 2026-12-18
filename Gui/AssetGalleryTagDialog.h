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

#ifndef Gui_AssetGalleryTagDialog_h
#define Gui_AssetGalleryTagDialog_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <vector>

#include <QtCore/QStringList>
#include <QtWidgets/QDialog>

class QCheckBox;
class QLineEdit;
class QVBoxLayout;

NATRON_NAMESPACE_ENTER

/**
 * @brief Edits the tags of a selection of Asset Gallery assets: a word field adds tags, and one
 * checkbox per tag in use shows whether every selected asset carries it (checked), none does
 * (unchecked) or only some do (partial).
 *
 * Scripts find the widgets by object name: assetGalleryTagDialog, assetGalleryTagWord,
 * assetGalleryTagAdd, assetGalleryTagList and assetGalleryTagButtons; each checkbox is named
 * assetGalleryTag_<tag>.
 */
class AssetGalleryTagDialog
    : public QDialog {
    GCC_DIAG_SUGGEST_OVERRIDE_OFF
    Q_OBJECT
    GCC_DIAG_SUGGEST_OVERRIDE_ON

public:
    // `assetTags` holds the tags of each selected asset; `allTags` the tags in use.
    AssetGalleryTagDialog(QWidget* parent,
                          const QStringList& allTags,
                          const std::vector<QStringList>& assetTags);

    ~AssetGalleryTagDialog() override;

    // The tags to put on every selected asset: those checked, including words typed but not yet added.
    QStringList addedTags() const;

    // The tags to take off every selected asset: those that were on some and are now unchecked.
    QStringList removedTags() const;

private:
    struct TagBox {
        QString tag;
        QCheckBox* box = nullptr;
        bool onSome = false;
    };

    // Adds the words typed in the word field as checked boxes and clears the field.
    void addTypedWords();
    TagBox* addBox(const QString& tag, Qt::CheckState state, bool onSome);

    QLineEdit* _word = nullptr;
    QVBoxLayout* _listLayout = nullptr;
    std::vector<TagBox> _boxes;
};

NATRON_NAMESPACE_EXIT

#endif // Gui_AssetGalleryTagDialog_h
