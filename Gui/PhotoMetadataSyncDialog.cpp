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

#include "PhotoMetadataSyncDialog.h"

#include <algorithm>
#include <vector>

#include <QtCore/QStringList>
#include <QtWidgets/QCheckBox>
#include <QtWidgets/QDialogButtonBox>
#include <QtWidgets/QGridLayout>
#include <QtWidgets/QLabel>
#include <QtWidgets/QPushButton>
#include <QtWidgets/QVBoxLayout>

NATRON_NAMESPACE_ENTER

namespace {
QString
elided(const QString& text)
{
    constexpr int kShown = 60;
    QString line = text;
    line.replace(QLatin1Char('\n'), QLatin1Char(' '));
    return line.size() > kShown ? line.left(kShown - 3) + QStringLiteral("...") : line;
}
} // namespace

struct PhotoMetadataSyncDialog::Implementation {
    std::vector<std::pair<QCheckBox*, unsigned>> boxes;
    QPushButton* apply = nullptr;
};

unsigned
PhotoMetadataSyncDialog::allFields()
{
    return PhotoCatalog::eFieldRating | PhotoCatalog::eFieldPick | PhotoCatalog::eFieldLabel | PhotoCatalog::eFieldTitle | PhotoCatalog::eFieldCaption | PhotoCatalog::eFieldKeywords;
}

PhotoMetadataSyncDialog::PhotoMetadataSyncDialog(const QString& windowTitle, const QString& intro, const QString& applyText,
                                                 const PhotoCatalog::MetadataFields& fields, unsigned checked, QWidget* parent)
    : QDialog(parent)
    , _imp(new Implementation)
{
    setObjectName(QStringLiteral("PhotoMetadataSyncDialog"));
    setWindowTitle(windowTitle);
    QVBoxLayout* layout = new QVBoxLayout(this);
    QLabel* introLabel = new QLabel(intro, this);
    introLabel->setWordWrap(true);
    layout->addWidget(introLabel);

    const char* pickNames[] = { "Rejected", "None", "Picked" };
    const char* labelNames[] = { "None", "Red", "Yellow", "Green", "Blue", "Purple" };
    const int labelIndex = static_cast<int>(fields.label);
    QStringList keywords;
    for (const std::string& path : fields.keywords) {
        keywords << QString::fromStdString(path);
    }
    const QString none = tr("(none)");
    struct Row {
        unsigned field;
        QString name;
        QString objectName;
        QString value;
    };
    const Row rows[] = {
        { PhotoCatalog::eFieldRating, tr("Rating"), QStringLiteral("photoMetadataSyncRating"),
          fields.rating > 0 ? tr("%n Star(s)", nullptr, fields.rating) : none },
        { PhotoCatalog::eFieldPick, tr("Pick"), QStringLiteral("photoMetadataSyncPick"),
          tr(pickNames[std::max(-1, std::min(1, fields.pick)) + 1]) },
        { PhotoCatalog::eFieldLabel, tr("Colour Label"), QStringLiteral("photoMetadataSyncLabel"),
          labelIndex >= 0 && labelIndex <= 5 ? tr(labelNames[labelIndex]) : none },
        { PhotoCatalog::eFieldTitle, tr("Title"), QStringLiteral("photoMetadataSyncTitle"),
          fields.title.empty() ? none : elided(QString::fromStdString(fields.title)) },
        { PhotoCatalog::eFieldCaption, tr("Caption"), QStringLiteral("photoMetadataSyncCaption"),
          fields.caption.empty() ? none : elided(QString::fromStdString(fields.caption)) },
        { PhotoCatalog::eFieldKeywords, tr("Keywords"), QStringLiteral("photoMetadataSyncKeywords"),
          keywords.isEmpty() ? none : elided(keywords.join(QStringLiteral(", "))) },
    };
    QGridLayout* grid = new QGridLayout;
    int r = 0;
    for (const Row& row : rows) {
        QCheckBox* box = new QCheckBox(row.name, this);
        box->setObjectName(row.objectName);
        box->setChecked((checked & row.field) != 0);
        QLabel* value = new QLabel(row.value, this);
        value->setToolTip(row.field == PhotoCatalog::eFieldKeywords      ? keywords.join(QLatin1Char('\n'))
                              : row.field == PhotoCatalog::eFieldCaption ? QString::fromStdString(fields.caption)
                                                                         : QString());
        grid->addWidget(box, r, 0);
        grid->addWidget(value, r, 1);
        _imp->boxes.emplace_back(box, row.field);
        ++r;
    }
    grid->setColumnStretch(1, 1);
    layout->addLayout(grid);
    QLabel* note = new QLabel(tr("Keywords replace the keywords the tiles hold. Title, caption and keywords of a take "
                                 "are its image's; rating, pick and label are the take's own."),
                              this);
    note->setWordWrap(true);
    layout->addWidget(note);

    QDialogButtonBox* buttons = new QDialogButtonBox(QDialogButtonBox::Cancel, this);
    _imp->apply = buttons->addButton(applyText, QDialogButtonBox::AcceptRole);
    _imp->apply->setObjectName(QStringLiteral("photoMetadataSyncApply"));
    QPushButton* all = buttons->addButton(tr("Check All"), QDialogButtonBox::ResetRole);
    QPushButton* nothing = buttons->addButton(tr("Check None"), QDialogButtonBox::ResetRole);
    layout->addWidget(buttons);
    QObject::connect(buttons, &QDialogButtonBox::accepted, this, &QDialog::accept);
    QObject::connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
    auto setAll = [this](bool on) {
        for (const auto& entry : _imp->boxes) {
            entry.first->setChecked(on);
        }
    };
    QObject::connect(all, &QPushButton::clicked, this, [setAll]() { setAll(true); });
    QObject::connect(nothing, &QPushButton::clicked, this, [setAll]() { setAll(false); });
    auto updateApply = [this]() { _imp->apply->setEnabled(this->fields() != 0); };
    for (const auto& entry : _imp->boxes) {
        QObject::connect(entry.first, &QCheckBox::toggled, this, updateApply);
    }
    updateApply();
}

PhotoMetadataSyncDialog::~PhotoMetadataSyncDialog() = default;

unsigned
PhotoMetadataSyncDialog::fields() const
{
    unsigned mask = 0;
    for (const auto& entry : _imp->boxes) {
        if (entry.first->isChecked()) {
            mask |= entry.second;
        }
    }
    return mask;
}

NATRON_NAMESPACE_EXIT
