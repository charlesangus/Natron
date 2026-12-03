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

#ifndef NATRON_GUI_MODALDIALOGGUARD_H
#define NATRON_GUI_MODALDIALOGGUARD_H

#include "Global/Macros.h"

#include <initializer_list>
#include <vector>

#include <QDialog>
#include <QObject>
#include <QPointer>

NATRON_NAMESPACE_ENTER

enum ModalDialogOutcomeEnum {
    eModalDialogOutcomeAccepted,
    eModalDialogOutcomeRejected,
    eModalDialogOutcomeOwnerDestroyed
};

/**
 * @brief Runs dialog.exec(), rejecting the dialog as soon as one of the non-null owners is
 * destroyed, and reports eModalDialogOutcomeOwnerDestroyed if any of them is gone when it returns.
 *
 * A live-session op or resync reload applied by the modal loop can delete the node, and with it the
 * settings panel, its knob GUIs and its widgets. The dialog must therefore not be a child of
 * anything in the panel, and after eModalDialogOutcomeOwnerDestroyed the caller must not touch any
 * owner (which may include its own this).
 **/
inline ModalDialogOutcomeEnum
runModalWhileOwnersAlive(QDialog& dialog,
                         std::initializer_list<QObject*> owners)
{
    std::vector<QPointer<QObject>> guards;

    for (QObject* owner : owners) {
        if (owner) {
            guards.emplace_back(owner);
            QObject::connect(owner, &QObject::destroyed, &dialog, &QDialog::reject);
        }
    }
    const int result = dialog.exec();
    for (const QPointer<QObject>& guard : guards) {
        if (!guard) {
            return eModalDialogOutcomeOwnerDestroyed;
        }
    }

    return result ? eModalDialogOutcomeAccepted : eModalDialogOutcomeRejected;
}

/**
 * @brief True only when runModalWhileOwnersAlive() reports eModalDialogOutcomeAccepted.
 **/
inline bool
execWhileOwnersAlive(QDialog& dialog,
                     std::initializer_list<QObject*> owners)
{
    return runModalWhileOwnersAlive(dialog, owners) == eModalDialogOutcomeAccepted;
}

NATRON_NAMESPACE_EXIT

#endif // NATRON_GUI_MODALDIALOGGUARD_H
