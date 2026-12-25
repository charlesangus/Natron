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

#include "KernelCodeWindow.h"

#include <QCloseEvent>
#include <QGuiApplication>
#include <QLabel>
#include <QScreen>
#include <QSettings>
#include <QVBoxLayout>

#include "Global/Macros.h"
#include "Gui/KernelCodeEdit.h"
#include "Gui/KernelFindBar.h"

NATRON_NAMESPACE_ENTER

namespace {
const int kDefaultWidth = 1000;
const int kDefaultHeight = 700;

QString
geometryKey()
{
    return QString::fromUtf8("KernelCodeWindow/geometry");
}
}

KernelCodeWindow::KernelCodeWindow(const KnobGuiPtr& knob,
                                   QWidget* watchedPanel,
                                   QWidget* parent)
    : QWidget(parent, Qt::Window)
    , _editor(0)
    , _status(0)
    , _watchedPanel(watchedPanel)
{
    setObjectName(QString::fromUtf8("kernelCodeWindow"));
    setAttribute(Qt::WA_DeleteOnClose);

    QVBoxLayout* layout = new QVBoxLayout(this);
    layout->setContentsMargins(4, 4, 4, 4);
    layout->setSpacing(2);
    _editor = new KernelCodeEdit(knob, this);
    layout->addWidget(_editor, 1);
    layout->addWidget(new KernelFindBar(_editor, this));
    _status = new QLabel(this);
    _status->setObjectName(QString::fromUtf8("kernelCodeStatus"));
    _status->setStyleSheet(QString::fromUtf8("color: rgb(235, 60, 60);"));
    _status->setTextInteractionFlags(Qt::TextSelectableByMouse);
    _status->hide();
    layout->addWidget(_status);
    QObject::connect(_editor, &KernelCodeEdit::diagnosticStatusChanged, _status, [this](const QString& text) {
        _status->setText(text);
        _status->setVisible(!text.isEmpty());
    });

    QSettings settings(QString::fromUtf8(NATRON_ORGANIZATION_NAME), QString::fromUtf8(NATRON_APPLICATION_NAME));
    if (!restoreGeometry(settings.value(geometryKey()).toByteArray())) {
        resize(kDefaultWidth, kDefaultHeight);
    }
    if (const QScreen* screen = QGuiApplication::primaryScreen()) {
        const QRect available = screen->availableGeometry();
        resize(qMin(width(), available.width()), qMin(height(), available.height()));
    }

    if (_watchedPanel) {
        _watchedPanel->installEventFilter(this);
    }
}

KernelCodeWindow::~KernelCodeWindow()
{
    if (_watchedPanel) {
        _watchedPanel->removeEventFilter(this);
    }
}

void
KernelCodeWindow::closeEvent(QCloseEvent* e)
{
    _editor->commitNow();
    QSettings settings(QString::fromUtf8(NATRON_ORGANIZATION_NAME), QString::fromUtf8(NATRON_APPLICATION_NAME));
    settings.setValue(geometryKey(), saveGeometry());
    QWidget::closeEvent(e);
}

bool
KernelCodeWindow::eventFilter(QObject* watched,
                              QEvent* e)
{
    if ((watched == _watchedPanel) && (e->type() == QEvent::Hide) && !e->spontaneous()) {
        close();
    }

    return QWidget::eventFilter(watched, e);
}

NATRON_NAMESPACE_EXIT

NATRON_NAMESPACE_USING
#include "moc_KernelCodeWindow.cpp"
