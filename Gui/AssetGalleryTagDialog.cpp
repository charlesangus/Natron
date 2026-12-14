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

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Gui/AssetGalleryTagDialog.h"

#include <QtCore/QRegularExpression>
#include <QtWidgets/QCheckBox>
#include <QtWidgets/QDialogButtonBox>
#include <QtWidgets/QHBoxLayout>
#include <QtWidgets/QLabel>
#include <QtWidgets/QLineEdit>
#include <QtWidgets/QPushButton>
#include <QtWidgets/QScrollArea>
#include <QtWidgets/QVBoxLayout>

#include "Engine/AssetGallerySidecar.h"

NATRON_NAMESPACE_ENTER

namespace {

QString
str(const char* text)
{
    return QString::fromUtf8(text);
}

} // anon namespace

AssetGalleryTagDialog::AssetGalleryTagDialog(QWidget* parent,
                                             const QStringList& allTags,
                                             const std::vector<QStringList>& assetTags)
    : QDialog(parent)
{
    setObjectName(str("assetGalleryTagDialog"));
    setWindowTitle(tr("Edit Tags"));
    setMinimumWidth(280);

    QVBoxLayout* layout = new QVBoxLayout(this);

    QHBoxLayout* wordLayout = new QHBoxLayout;
    _word = new QLineEdit(this);
    _word->setObjectName(str("assetGalleryTagWord"));
    _word->setPlaceholderText(tr("New tags"));
    _word->setToolTip(tr("Words to add, separated by spaces or commas."));
    wordLayout->addWidget(_word, 1);
    QPushButton* add = new QPushButton(tr("Add"), this);
    add->setObjectName(str("assetGalleryTagAdd"));
    add->setAutoDefault(false);
    wordLayout->addWidget(add);
    layout->addLayout(wordLayout);

    QScrollArea* scroll = new QScrollArea(this);
    scroll->setWidgetResizable(true);
    scroll->setMinimumHeight(120);
    QWidget* list = new QWidget(scroll);
    list->setObjectName(str("assetGalleryTagList"));
    _listLayout = new QVBoxLayout(list);
    _listLayout->setContentsMargins(4, 4, 4, 4);
    _listLayout->addStretch(1);
    scroll->setWidget(list);
    layout->addWidget(scroll, 1);

    const int selected = int(assetTags.size());
    for (const QString& tag : AssetGallerySidecar::normalizedTags(allTags)) {
        int carrying = 0;
        for (const QStringList& tags : assetTags) {
            if (tags.contains(tag)) {
                ++carrying;
            }
        }
        Qt::CheckState checkState = Qt::PartiallyChecked;
        if (carrying == 0) {
            checkState = Qt::Unchecked;
        } else if (carrying == selected) {
            checkState = Qt::Checked;
        }
        addBox(tag, checkState, carrying > 0);
    }

    QDialogButtonBox* buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, this);
    buttons->setObjectName(str("assetGalleryTagButtons"));
    layout->addWidget(buttons);

    connect(add, &QPushButton::clicked, this, [this]() { addTypedWords(); });
    connect(_word, &QLineEdit::returnPressed, this, [this]() { addTypedWords(); });
    connect(buttons, &QDialogButtonBox::accepted, this, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
}

AssetGalleryTagDialog::~AssetGalleryTagDialog()
{
}

AssetGalleryTagDialog::TagBox*
AssetGalleryTagDialog::addBox(const QString& tag,
                              Qt::CheckState state,
                              bool onSome)
{
    for (TagBox& existing : _boxes) {
        if (existing.tag == tag) {
            return &existing;
        }
    }
    QCheckBox* box = new QCheckBox(tag, _listLayout->parentWidget());
    box->setObjectName(str("assetGalleryTag_") + tag);
    if (state == Qt::PartiallyChecked) {
        box->setTristate(true);
        box->setToolTip(tr("Some of the selected assets carry this tag."));
    }
    box->setCheckState(state);
    // A partial box only ever goes back to checked or unchecked: partial is not a choice to make.
    connect(box, &QCheckBox::clicked, this, [box]() {
        if (box->checkState() == Qt::PartiallyChecked) {
            box->setCheckState(Qt::Checked);
        }
    });
    _listLayout->insertWidget(_listLayout->count() - 1, box);
    TagBox entry;
    entry.tag = tag;
    entry.box = box;
    entry.onSome = onSome;
    _boxes.push_back(entry);

    return &_boxes.back();
}

void
AssetGalleryTagDialog::addTypedWords()
{
    const QString text = _word->text();
    QStringList words = text.split(QRegularExpression(str("[\\s,]+")), Qt::SkipEmptyParts);
    for (const QString& tag : AssetGallerySidecar::normalizedTags(words)) {
        TagBox* entry = addBox(tag, Qt::Checked, false);
        entry->box->setCheckState(Qt::Checked);
    }
    _word->clear();
}

QStringList
AssetGalleryTagDialog::addedTags() const
{
    QStringList tags;
    for (const TagBox& entry : _boxes) {
        if (entry.box->checkState() == Qt::Checked) {
            tags.push_back(entry.tag);
        }
    }
    QStringList typed = _word->text().split(QRegularExpression(str("[\\s,]+")), Qt::SkipEmptyParts);
    tags += typed;

    return AssetGallerySidecar::normalizedTags(tags);
}

QStringList
AssetGalleryTagDialog::removedTags() const
{
    QStringList tags;
    for (const TagBox& entry : _boxes) {
        if (entry.onSome && (entry.box->checkState() == Qt::Unchecked)) {
            tags.push_back(entry.tag);
        }
    }

    return tags;
}

NATRON_NAMESPACE_EXIT

NATRON_NAMESPACE_USING
#include "moc_AssetGalleryTagDialog.cpp"
