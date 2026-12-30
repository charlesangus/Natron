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

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "AnchorDialog.h"

CLANG_DIAG_OFF(deprecated)
CLANG_DIAG_OFF(uninitialized)
#include <QColorDialog>
#include <QHBoxLayout>
#include <QPushButton>
#include <QVBoxLayout>
CLANG_DIAG_ON(deprecated)
CLANG_DIAG_ON(uninitialized)

#include "Gui/DialogButtonBox.h"
#include "Gui/Label.h"
#include "Gui/LineEdit.h"

NATRON_NAMESPACE_ENTER

struct AnchorDialogPrivate {
    AnchorDialog::NameValidator validator;
    LineEdit* nameField;
    QPushButton* colorButton;
    Label* errorLabel;
    QColor color;

    AnchorDialogPrivate(const AnchorDialog::NameValidator& validator,
                        const QColor& color)
        : validator(validator)
        , nameField(nullptr)
        , colorButton(nullptr)
        , errorLabel(nullptr)
        , color(color)
    {
    }

    void refreshColorButton()
    {
        colorButton->setStyleSheet(QString::fromUtf8("QPushButton { background-color: %1; }").arg(color.name()));
    }
};

AnchorDialog::AnchorDialog(const QString& title,
                           const QString& name,
                           const QColor& color,
                           const NameValidator& validator,
                           QWidget* parent)
    : QDialog(parent)
    , _imp(new AnchorDialogPrivate(validator, color))
{
    setWindowTitle(title);
    setWindowFlags(Qt::Dialog);

    QVBoxLayout* mainLayout = new QVBoxLayout(this);

    QHBoxLayout* nameLayout = new QHBoxLayout();
    nameLayout->addWidget(new Label(tr("Name"), this));
    _imp->nameField = new LineEdit(this);
    _imp->nameField->setText(name);
    _imp->nameField->selectAll();
    nameLayout->addWidget(_imp->nameField);
    mainLayout->addLayout(nameLayout);

    QHBoxLayout* colorLayout = new QHBoxLayout();
    colorLayout->addWidget(new Label(tr("Color"), this));
    _imp->colorButton = new QPushButton(this);
    _imp->colorButton->setFixedSize(48, 24);
    _imp->refreshColorButton();
    QObject::connect(_imp->colorButton, SIGNAL(clicked()), this, SLOT(onColorButtonClicked()));
    colorLayout->addWidget(_imp->colorButton);
    colorLayout->addStretch();
    mainLayout->addLayout(colorLayout);

    _imp->errorLabel = new Label(this);
    _imp->errorLabel->setStyleSheet(QString::fromUtf8("QLabel { color: #e05050; }"));
    _imp->errorLabel->setWordWrap(true);
    _imp->errorLabel->hide();
    mainLayout->addWidget(_imp->errorLabel);

    DialogButtonBox* buttons = new DialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, Qt::Horizontal, this);
    QObject::connect(buttons, SIGNAL(accepted()), this, SLOT(accept()));
    QObject::connect(buttons, SIGNAL(rejected()), this, SLOT(reject()));
    mainLayout->addWidget(buttons);

    _imp->nameField->setFocus(Qt::OtherFocusReason);
}

AnchorDialog::~AnchorDialog()
{
}

QString
AnchorDialog::getName() const
{
    return _imp->nameField->text();
}

QColor
AnchorDialog::getColor() const
{
    return _imp->color;
}

void
AnchorDialog::accept()
{
    const QString error = _imp->validator ? _imp->validator(getName()) : QString();

    if (!error.isEmpty()) {
        _imp->errorLabel->setText(error);
        _imp->errorLabel->show();

        return;
    }
    QDialog::accept();
}

void
AnchorDialog::onColorButtonClicked()
{
    QColorDialog* picker = new QColorDialog(_imp->color, this);

    picker->setOption(QColorDialog::DontUseNativeDialog);
    picker->setAttribute(Qt::WA_DeleteOnClose);
    QObject::connect(picker, &QColorDialog::colorSelected, this, [this](const QColor& selected) {
        _imp->color = selected;
        _imp->refreshColorButton();
    });
    picker->open();
}

NATRON_NAMESPACE_EXIT

NATRON_NAMESPACE_USING
#include "moc_AnchorDialog.cpp"
