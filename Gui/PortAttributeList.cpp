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

#include "PortAttributeList.h"

#include <algorithm>

#include <QtCore/QCoreApplication>
#include <QtGui/QFont>
#include <QtGui/QGuiApplication>
#include <QtGui/QKeyEvent>
#include <QtGui/QScreen>
#include <QtWidgets/QLabel>
#include <QtWidgets/QLineEdit>
#include <QtWidgets/QTreeWidget>
#include <QtWidgets/QVBoxLayout>

#include "Engine/EffectInstance.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Network/NetworkNode.h"
#include "Engine/Nodes/Network/PortTypes.h"

NATRON_NAMESPACE_ENTER

namespace {
const int kAttributeRole = Qt::UserRole;
const int kPageRole = Qt::UserRole + 1;
const int kListWidth = 320;
const int kListHeight = 420;

QString
pageLabel(const std::string& page)
{
    return page.empty() ? QCoreApplication::translate("PortAttributeList", "Other") : QString::fromUtf8(page.c_str());
}
} // anonymous namespace

std::vector<PortAttributeEntry>
PortAttributeList::compatibleAttributes(const NodePtr& target,
                                        const NodePtr& source,
                                        const std::string& output)
{
    std::vector<PortAttributeEntry> entries;
    const NetworkNode* to = target ? dynamic_cast<const NetworkNode*>(target->getEffectInstance().get()) : nullptr;
    const NetworkNode* from = source ? dynamic_cast<const NetworkNode*>(source->getEffectInstance().get()) : nullptr;
    const OutputPortDescriptor* out = from ? from->findOutput(output) : nullptr;

    if (!to || !out || !target->checkIfConnectingInputIsOk(source.get())) {
        return entries;
    }
    const NetworkNodeLayout& layout = to->layout();
    std::vector<std::string> pages = layout.pages;
    for (const NetworkAttribute& attribute : layout.attributes) {
        if (std::find(pages.begin(), pages.end(), attribute.page) == pages.end()) {
            pages.push_back(attribute.page);
        }
    }
    const std::vector<std::string> ports = to->getPorts();
    for (const std::string& page : pages) {
        for (const NetworkAttribute& attribute : layout.attributes) {
            if ((attribute.page != page) || !NetworkNode::canShowPort(attribute)
                || !canConnectPorts(from->layout().targets, *out, layout.targets, attribute.port)) {
                continue;
            }
            PortAttributeEntry entry;
            entry.attribute = attribute.name;
            entry.label = QString::fromUtf8((attribute.label.empty() ? attribute.name : attribute.label).c_str());
            entry.page = page;
            entry.isPort = std::find(ports.begin(), ports.end(), attribute.name) != ports.end();
            entries.push_back(entry);
        }
    }

    return entries;
}

PortAttributeList::PortAttributeList(const QString& title,
                                     const std::vector<PortAttributeEntry>& entries,
                                     QWidget* parent)
    : QFrame(parent, Qt::Popup)
    , _title(nullptr)
    , _filter(nullptr)
    , _tree(nullptr)
    , _message(nullptr)
    , _empty(entries.empty())
{
    setObjectName(QStringLiteral("portAttributeList"));
    setAttribute(Qt::WA_DeleteOnClose);
    setFrameStyle(QFrame::StyledPanel | QFrame::Raised);

    QVBoxLayout* layout = new QVBoxLayout(this);
    layout->setContentsMargins(4, 4, 4, 4);
    layout->setSpacing(2);

    _title = new QLabel(title, this);
    _title->setObjectName(QStringLiteral("portAttributeTitle"));
    QFont titleFont = _title->font();
    titleFont.setBold(true);
    _title->setFont(titleFont);
    layout->addWidget(_title);

    _filter = new QLineEdit(this);
    _filter->setObjectName(QStringLiteral("portAttributeFilter"));
    _filter->setPlaceholderText(tr("Filter"));
    _filter->setClearButtonEnabled(true);
    _filter->installEventFilter(this);
    layout->addWidget(_filter);

    _message = new QLabel(this);
    _message->setObjectName(QStringLiteral("portAttributeMessage"));
    _message->setWordWrap(true);
    layout->addWidget(_message);

    _tree = new QTreeWidget(this);
    _tree->setObjectName(QStringLiteral("portAttributeTree"));
    _tree->setHeaderHidden(true);
    _tree->setColumnCount(1);
    _tree->setRootIsDecorated(false);
    _tree->setIndentation(12);
    _tree->setUniformRowHeights(true);
    _tree->setEditTriggers(QAbstractItemView::NoEditTriggers);
    _tree->setSelectionMode(QAbstractItemView::SingleSelection);
    _tree->setFocusPolicy(Qt::NoFocus);
    layout->addWidget(_tree, 1);

    QTreeWidgetItem* heading = nullptr;
    for (const PortAttributeEntry& entry : entries) {
        if (!heading || (heading->data(0, kPageRole).toString().toStdString() != entry.page)) {
            heading = new QTreeWidgetItem(_tree);
            heading->setText(0, pageLabel(entry.page));
            heading->setData(0, kPageRole, QString::fromUtf8(entry.page.c_str()));
            heading->setFlags(Qt::ItemIsEnabled);
            QFont font = heading->font(0);
            font.setBold(true);
            heading->setFont(0, font);
        }
        QTreeWidgetItem* item = new QTreeWidgetItem(heading);
        item->setText(0, entry.label);
        item->setData(0, kAttributeRole, QString::fromUtf8(entry.attribute.c_str()));
        item->setFlags(Qt::ItemIsEnabled | Qt::ItemIsSelectable);
        item->setToolTip(0, entry.isPort ? QString::fromUtf8(entry.attribute.c_str()) : tr("%1 (not a port yet: picking it shows its port)").arg(QString::fromUtf8(entry.attribute.c_str())));
    }
    _tree->expandAll();

    if (_empty) {
        _filter->setEnabled(false);
        _tree->hide();
    }

    QObject::connect(_filter, &QLineEdit::textChanged, this, &PortAttributeList::setFilterText);
    QObject::connect(_tree, &QTreeWidget::itemClicked, this, [this](QTreeWidgetItem* item, int) {
        pickItem(item);
    });

    resize(kListWidth, _empty ? sizeHint().height() : kListHeight);
    applyFilter();
}

PortAttributeList::~PortAttributeList()
{
}

void
PortAttributeList::popupAt(const QPoint& globalPos)
{
    QPoint pos = globalPos;
    QScreen* screen = QGuiApplication::screenAt(globalPos);
    if (!screen) {
        screen = QGuiApplication::primaryScreen();
    }
    if (screen) {
        const QRect available = screen->availableGeometry();
        pos.setX(std::max(available.left(), std::min(pos.x(), available.right() - width())));
        pos.setY(std::max(available.top(), std::min(pos.y(), available.bottom() - height())));
    }
    move(pos);
    show();
    _filter->setFocus(Qt::PopupFocusReason);
}

QStringList
PortAttributeList::listedAttributes() const
{
    QStringList names;

    for (QTreeWidgetItem* item : listedItems()) {
        names.push_back(item->data(0, kAttributeRole).toString());
    }

    return names;
}

QStringList
PortAttributeList::listedPages() const
{
    QStringList pages;

    for (int i = 0; i < _tree->topLevelItemCount(); ++i) {
        QTreeWidgetItem* heading = _tree->topLevelItem(i);
        if (!heading->isHidden()) {
            pages.push_back(heading->data(0, kPageRole).toString());
        }
    }

    return pages;
}

void
PortAttributeList::pick(const QString& attribute)
{
    for (int i = 0; i < _tree->topLevelItemCount(); ++i) {
        QTreeWidgetItem* heading = _tree->topLevelItem(i);
        for (int j = 0; j < heading->childCount(); ++j) {
            if (heading->child(j)->data(0, kAttributeRole).toString() == attribute) {
                pickItem(heading->child(j));

                return;
            }
        }
    }
}

void
PortAttributeList::setFilterText(const QString& text)
{
    if (_filter->text() != text) {
        _filter->setText(text);

        return;
    }
    applyFilter();
}

void
PortAttributeList::applyFilter()
{
    if (_empty) {
        _message->setText(tr("No attribute can take this pipe."));

        return;
    }
    const QString text = _filter->text().trimmed();
    for (int i = 0; i < _tree->topLevelItemCount(); ++i) {
        QTreeWidgetItem* heading = _tree->topLevelItem(i);
        const bool pageMatches = !text.isEmpty() && heading->text(0).contains(text, Qt::CaseInsensitive);
        bool any = false;
        for (int j = 0; j < heading->childCount(); ++j) {
            QTreeWidgetItem* item = heading->child(j);
            const bool shown = text.isEmpty() || pageMatches || item->text(0).contains(text, Qt::CaseInsensitive)
                || item->data(0, kAttributeRole).toString().contains(text, Qt::CaseInsensitive);
            item->setHidden(!shown);
            any = any || shown;
        }
        heading->setHidden(!any);
    }
    QTreeWidgetItem* first = firstListed();
    QTreeWidgetItem* initial = first;
    if (!text.isEmpty()) {
        for (QTreeWidgetItem* item : listedItems()) {
            if (item->data(0, kAttributeRole).toString().compare(text, Qt::CaseInsensitive) == 0) {
                initial = item;
                break;
            }
        }
    }
    _tree->setCurrentItem(initial);
    _message->setText(first ? QString() : tr("No attribute matches \"%1\".").arg(text));
    _message->setVisible(!first);
}

std::vector<QTreeWidgetItem*>
PortAttributeList::listedItems() const
{
    std::vector<QTreeWidgetItem*> items;

    for (int i = 0; i < _tree->topLevelItemCount(); ++i) {
        QTreeWidgetItem* heading = _tree->topLevelItem(i);
        for (int j = 0; j < heading->childCount(); ++j) {
            if (!heading->child(j)->isHidden()) {
                items.push_back(heading->child(j));
            }
        }
    }

    return items;
}

QTreeWidgetItem*
PortAttributeList::firstListed() const
{
    const std::vector<QTreeWidgetItem*> items = listedItems();

    return items.empty() ? nullptr : items.front();
}

void
PortAttributeList::stepCurrent(int step)
{
    const std::vector<QTreeWidgetItem*> items = listedItems();

    if (items.empty()) {
        return;
    }
    const std::vector<QTreeWidgetItem*>::const_iterator it = std::find(items.begin(), items.end(), _tree->currentItem());
    int index = (it == items.end()) ? 0 : (int)(it - items.begin()) + step;
    index = std::max(0, std::min(index, (int)items.size() - 1));
    _tree->setCurrentItem(items[index]);
    _tree->scrollToItem(items[index]);
}

void
PortAttributeList::pickItem(QTreeWidgetItem* item)
{
    const QString attribute = item ? item->data(0, kAttributeRole).toString() : QString();

    if (attribute.isEmpty()) {
        return;
    }
    close();
    Q_EMIT attributePicked(attribute);
}

bool
PortAttributeList::eventFilter(QObject* watched,
                               QEvent* e)
{
    if ((watched == _filter) && (e->type() == QEvent::KeyPress)) {
        QKeyEvent* key = static_cast<QKeyEvent*>(e);
        switch (key->key()) {
        case Qt::Key_Up:
            stepCurrent(-1);

            return true;
        case Qt::Key_Down:
            stepCurrent(1);

            return true;
        case Qt::Key_Return:
        case Qt::Key_Enter: {
            QTreeWidgetItem* current = _tree->currentItem();
            pickItem((current && !current->isHidden() && !current->data(0, kAttributeRole).toString().isEmpty()) ? current : firstListed());

            return true;
        }
        case Qt::Key_Escape:
            close();

            return true;
        default:
            break;
        }
    }

    return QFrame::eventFilter(watched, e);
}

void
PortAttributeList::keyPressEvent(QKeyEvent* e)
{
    if (e->key() == Qt::Key_Escape) {
        close();

        return;
    }
    QFrame::keyPressEvent(e);
}

NATRON_NAMESPACE_EXIT
