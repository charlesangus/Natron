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

#ifndef NATRON_GUI_ANCHORDIALOG_H
#define NATRON_GUI_ANCHORDIALOG_H

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <functional>
#include <memory>

CLANG_DIAG_OFF(deprecated)
CLANG_DIAG_OFF(uninitialized)
#include <QColor>
#include <QDialog>
#include <QString>
CLANG_DIAG_ON(deprecated)
CLANG_DIAG_ON(uninitialized)

#include "Gui/GuiFwd.h"

NATRON_NAMESPACE_ENTER

struct AnchorDialogPrivate;

/**
 * @brief A small non-modal dialog for an anchor's name and colour. The name is checked when the
 * user accepts, and a refusal is shown in the dialog, which stays open.
 **/
class AnchorDialog
    : public QDialog {
    GCC_DIAG_SUGGEST_OVERRIDE_OFF
    Q_OBJECT
    GCC_DIAG_SUGGEST_OVERRIDE_ON

public:
    /**
     * Returns the reason the name is refused, or an empty string when it is accepted.
     **/
    typedef std::function<QString(const QString& name)> NameValidator;

    AnchorDialog(const QString& title,
                 const QString& name,
                 const QColor& color,
                 const NameValidator& validator,
                 QWidget* parent);

    virtual ~AnchorDialog();

    QString getName() const;

    QColor getColor() const;

    virtual void accept() OVERRIDE FINAL;

private Q_SLOTS:

    void onColorButtonClicked();

private:
    std::unique_ptr<AnchorDialogPrivate> _imp;
};

NATRON_NAMESPACE_EXIT

#endif // NATRON_GUI_ANCHORDIALOG_H
