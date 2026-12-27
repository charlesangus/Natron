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

#include "KernelFindBar.h"

#include <QApplication>
#include <QHBoxLayout>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QTextCursor>
#include <QToolButton>
#include <QVBoxLayout>

#include "Global/Macros.h"
#include "Gui/GuiMacros.h"
#include "Gui/KernelCodeEdit.h"

NATRON_NAMESPACE_ENTER

KernelFindBar::KernelFindBar(KernelCodeEdit* editor,
                             QWidget* parent)
    : QWidget(parent)
    , _editor(editor)
    , _find(0)
    , _replace(0)
    , _case(0)
    , _count(0)
    , _replaceRow(0)
{
    setObjectName(QString::fromUtf8("kernelFindBar"));
    setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Fixed);
    QVBoxLayout* layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 2, 0, 2);
    layout->setSpacing(2);

    QWidget* findRow = new QWidget(this);
    QHBoxLayout* findLayout = new QHBoxLayout(findRow);
    findLayout->setContentsMargins(0, 0, 0, 0);
    findLayout->setSpacing(2);
    _find = new QLineEdit(findRow);
    _find->setObjectName(QString::fromUtf8("kernelFindField"));
    _find->setPlaceholderText(tr("Find"));
    findLayout->addWidget(_find, 1);
    _case = new QToolButton(findRow);
    _case->setObjectName(QString::fromUtf8("kernelFindCase"));
    _case->setText(QString::fromUtf8("Aa"));
    _case->setCheckable(true);
    _case->setToolTip(tr("Match case"));
    findLayout->addWidget(_case);
    QToolButton* previous = new QToolButton(findRow);
    previous->setObjectName(QString::fromUtf8("kernelFindPrevious"));
    previous->setArrowType(Qt::UpArrow);
    previous->setToolTip(tr("Previous match (Shift+Enter, Shift+F3, Shift+Ctrl+G)"));
    findLayout->addWidget(previous);
    QToolButton* next = new QToolButton(findRow);
    next->setObjectName(QString::fromUtf8("kernelFindNext"));
    next->setArrowType(Qt::DownArrow);
    next->setToolTip(tr("Next match (Enter, F3, Ctrl+G)"));
    findLayout->addWidget(next);
    _count = new QLabel(findRow);
    _count->setObjectName(QString::fromUtf8("kernelFindCount"));
    _count->setMinimumWidth(70);
    findLayout->addWidget(_count);
    layout->addWidget(findRow);

    _replaceRow = new QWidget(this);
    QHBoxLayout* replaceLayout = new QHBoxLayout(_replaceRow);
    replaceLayout->setContentsMargins(0, 0, 0, 0);
    replaceLayout->setSpacing(2);
    _replace = new QLineEdit(_replaceRow);
    _replace->setObjectName(QString::fromUtf8("kernelReplaceField"));
    _replace->setPlaceholderText(tr("Replace"));
    replaceLayout->addWidget(_replace, 1);
    QPushButton* replaceOne = new QPushButton(tr("Replace"), _replaceRow);
    replaceOne->setObjectName(QString::fromUtf8("kernelReplaceOne"));
    replaceLayout->addWidget(replaceOne);
    QPushButton* replaceAll = new QPushButton(tr("Replace All"), _replaceRow);
    replaceAll->setObjectName(QString::fromUtf8("kernelReplaceAll"));
    replaceLayout->addWidget(replaceAll);
    layout->addWidget(_replaceRow);
    _replaceRow->hide();

    // Keep the buttons from taking focus so Esc and Ctrl+F keep landing on the two fields.
    for (QWidget* w : { static_cast<QWidget*>(_case), static_cast<QWidget*>(previous), static_cast<QWidget*>(next),
                        static_cast<QWidget*>(replaceOne), static_cast<QWidget*>(replaceAll) }) {
        w->setFocusPolicy(Qt::NoFocus);
    }
    _find->installEventFilter(this);
    _replace->installEventFilter(this);
    if (editor) {
        editor->setFindBar(this);
    }

    QObject::connect(_find, &QLineEdit::textChanged, this, [this]() { applyPattern(); });
    QObject::connect(_case, &QToolButton::toggled, this, [this]() { applyPattern(); });
    QObject::connect(_find, &QLineEdit::returnPressed, this, [this]() {
        if (_editor) {
            _editor->findNext(true);
        }
    });
    QObject::connect(next, &QToolButton::clicked, this, [this]() {
        if (_editor) {
            _editor->findNext(true);
        }
    });
    QObject::connect(previous, &QToolButton::clicked, this, [this]() {
        if (_editor) {
            _editor->findNext(false);
        }
    });
    QObject::connect(_replace, &QLineEdit::returnPressed, this, [this]() { replace(false); });
    QObject::connect(replaceOne, &QPushButton::clicked, this, [this]() { replace(false); });
    QObject::connect(replaceAll, &QPushButton::clicked, this, [this]() { replace(true); });

    QObject::connect(editor, &KernelCodeEdit::findRequested, this, [this](bool withReplace) {
        openBar(withReplace);
    });
    QObject::connect(editor, &KernelCodeEdit::findCloseRequested, this, [this]() {
        closeBar();
    });
    QObject::connect(editor, &KernelCodeEdit::findStepRequested, this, [this](bool forward) {
        findStep(forward);
    });
    QObject::connect(editor, &KernelCodeEdit::findStateChanged, this, [this]() {
        updateCount();
    });
    hide();
}

KernelFindBar::~KernelFindBar()
{
}

void
KernelFindBar::replace(bool all)
{
    if (!_editor) {
        return;
    }
    const bool replaced = all ? (_editor->replaceAll(_replace->text()) > 0) : _editor->replaceCurrent(_replace->text());
    // Focus stays in the bar, so the editor never sees the focus-out that would commit the edit.
    if (replaced) {
        _editor->commitNow();
    }
}

void
KernelFindBar::setReplaceVisible(bool visible)
{
    _replaceRow->setVisible(visible && _editor && !_editor->isReadOnly());
}

void
KernelFindBar::openBar(bool withReplace)
{
    if (!_editor) {
        return;
    }
    const QTextCursor cursor = _editor->textCursor();
    if (cursor.hasSelection()) {
        const QString selected = cursor.selectedText();
        if (!selected.contains(QChar(0x2029)) && !selected.isEmpty()) {
            _find->setText(selected);
        }
    }
    if (withReplace) {
        setReplaceVisible(true);
    }
    show();
    _find->setFocus();
    _find->selectAll();
    applyPattern();
}

void
KernelFindBar::findStep(bool forward)
{
    if (!_editor) {
        return;
    }
    if (_find->text().isEmpty()) {
        openBar(false);

        return;
    }
    // Showing the bar again reuses the last search; it does not take the focus from the editor.
    if (!isVisible()) {
        show();
    }
    _editor->findNext(forward);
    updateCount();
}

void
KernelFindBar::closeBar()
{
    if (!isVisible()) {
        return;
    }
    // Focus goes back to the editor before the hide, which would otherwise pass it on elsewhere
    // and commit the edit.
    if (_editor) {
        _editor->setFocus();
    }
    hide();
}

void
KernelFindBar::applyPattern()
{
    if (_editor && isVisible()) {
        _editor->setFindPattern(_find->text(), _case->isChecked());
    }
    updateCount();
}

void
KernelFindBar::updateCount()
{
    if (!_editor || !isVisible() || _find->text().isEmpty()) {
        _count->clear();

        return;
    }
    const int total = _editor->findMatchCount();
    if (total == 0) {
        _count->setText(tr("No matches"));
    } else {
        _count->setText(tr("%1 of %2").arg(_editor->findCurrentIndex()).arg(total));
    }
}

void
KernelFindBar::showEvent(QShowEvent* e)
{
    if (_editor) {
        _editor->setFindBarShown(true);
        _editor->setFindPattern(_find->text(), _case->isChecked());
    }
    updateCount();
    QWidget::showEvent(e);
}

void
KernelFindBar::hideEvent(QHideEvent* e)
{
    if (_editor) {
        _editor->setFindBarShown(false);
        _editor->setFindPattern(QString(), false);
    }
    QWidget::hideEvent(e);
}

bool
KernelFindBar::eventFilter(QObject* watched,
                           QEvent* e)
{
    if ((watched == _find || watched == _replace) && (e->type() == QEvent::FocusOut) && _editor) {
        QWidget* next = QApplication::focusWidget();
        if (next != _editor && next != _find && next != _replace) {
            _editor->commitNow();
        }
    }
    const bool isOverride = (e->type() == QEvent::ShortcutOverride);
    if ((watched == _find || watched == _replace) && (isOverride || e->type() == QEvent::KeyPress)) {
        QKeyEvent* key = static_cast<QKeyEvent*>(e);
        const bool escape = (key->key() == Qt::Key_Escape) && (key->modifiers() == Qt::NoModifier);
        const bool ctrlF = modCASIsControl(key) && (key->key() == Qt::Key_F || key->key() == Qt::Key_H);
        const bool shiftReturn = (watched == _find) && !isOverride && (key->key() == Qt::Key_Return || key->key() == Qt::Key_Enter)
            && (key->modifiers() & Qt::ShiftModifier);
        const int step = KernelCodeEdit::findStepOfKey(key);
        if (escape || ctrlF || shiftReturn || step != 0) {
            e->accept();
            if (!isOverride) {
                if (escape) {
                    closeBar();
                } else if (step != 0) {
                    findStep(step > 0);
                } else if (shiftReturn) {
                    if (_editor) {
                        _editor->findNext(false);
                    }
                } else {
                    openBar(key->key() == Qt::Key_H);
                }
            }

            return true;
        }
    }

    return QWidget::eventFilter(watched, e);
}

NATRON_NAMESPACE_EXIT

NATRON_NAMESPACE_USING
#include "moc_KernelFindBar.cpp"
