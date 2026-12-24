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

#include "GeoGroupList.h"

#include <algorithm>
#include <iterator>

#include <QColor>
#include <QCoreApplication>
#include <QEvent>
#include <QHeaderView>
#include <QMenu>
#include <QMouseEvent>
#include <QPainter>
#include <QPixmap>
#include <QScrollBar>
#include <QSignalBlocker>
#include <QTimer>
#include <QToolButton>
#include <QTreeWidget>
#include <QVBoxLayout>
#include <QWidgetAction>

#include "Engine/AppManager.h"
#include "Engine/Geo/GeoGroupSummary.h"
#include "Gui/ColorSelectorWidget.h"
#include "Gui/SceneViewport.h"
#include "Serialization/NodeSerialization.h"

NATRON_NAMESPACE_ENTER

namespace {

QString
tr(const char* text)
{
    return QCoreApplication::translate("GeoGroupList", text);
}

const int kTypeRole = Qt::UserRole;
const int kNameRole = Qt::UserRole + 1;

// Apart from each other and from the selection's colour.
const std::array<float, 3> kColours[] = {
    { 1.f, 0.4f, 0.1f },
    { 0.2f, 0.8f, 1.f },
    { 0.95f, 0.3f, 0.85f },
    { 0.45f, 1.f, 0.3f },
    { 1.f, 0.9f, 0.2f },
    { 0.55f, 0.45f, 1.f },
    { 1.f, 0.3f, 0.35f },
    { 0.2f, 1.f, 0.75f },
};

// Filled with colour, or an empty outline when the group is not coloured.
QIcon
swatchIcon(const std::array<float, 3>* colour)
{
    const int side = TO_DPIX(12);
    QPixmap pixmap(side, side);
    pixmap.fill(Qt::transparent);
    QPainter painter(&pixmap);
    painter.setPen(QColor(150, 150, 150));
    if (colour) {
        painter.setBrush(QColor::fromRgbF((*colour)[0], (*colour)[1], (*colour)[2]));
    }
    painter.drawRect(0, 0, side - 1, side - 1);
    painter.end();

    return QIcon(pixmap);
}

void
mergeInto(GeoComponentSelection* selection,
          const GeoComponentSelection& members,
          bool remove)
{
    if (selection->type == eGeoComponentEdges) {
        std::vector<GeoEdge> out;
        if (remove) {
            std::set_difference(selection->edges.begin(), selection->edges.end(), members.edges.begin(), members.edges.end(), std::back_inserter(out));
        } else {
            std::set_union(selection->edges.begin(), selection->edges.end(), members.edges.begin(), members.edges.end(), std::back_inserter(out));
        }
        selection->edges.swap(out);
    } else {
        std::vector<GeoIndex> out;
        if (remove) {
            std::set_difference(selection->elements.begin(), selection->elements.end(), members.elements.begin(), members.elements.end(), std::back_inserter(out));
        } else {
            std::set_union(selection->elements.begin(), selection->elements.end(), members.elements.begin(), members.elements.end(), std::back_inserter(out));
        }
        selection->elements.swap(out);
    }
}

} // anonymous namespace

GeoGroupList::GeoGroupList(SceneViewport* viewport)
    : QFrame(viewport->overlayParent())
    , _viewport(viewport)
    , _tree(nullptr)
    , _poll(nullptr)
    , _clickModifiers(Qt::NoModifier)
    , _requested(false)
    , _active(false)
    , _listsDetail(false)
{
    setObjectName(QString::fromUtf8("geoGroupList"));
    setFrameShape(QFrame::StyledPanel);
    setAutoFillBackground(true);
    QVBoxLayout* layout = new QVBoxLayout(this);
    layout->setContentsMargins(TO_DPIX(2), TO_DPIY(2), TO_DPIX(2), TO_DPIY(2));
    _tree = new QTreeWidget(this);
    _tree->setObjectName(QString::fromUtf8("geoGroupListTree"));
    _tree->setColumnCount(3);
    _tree->setHeaderHidden(true);
    _tree->setRootIsDecorated(false);
    _tree->setSelectionMode(QAbstractItemView::NoSelection);
    _tree->setFocusPolicy(Qt::NoFocus);
    _tree->header()->setStretchLastSection(false);
    _tree->header()->setSectionResizeMode(0, QHeaderView::ResizeToContents);
    _tree->header()->setSectionResizeMode(1, QHeaderView::Stretch);
    _tree->header()->setSectionResizeMode(2, QHeaderView::ResizeToContents);
    _tree->viewport()->installEventFilter(this);
    layout->addWidget(_tree);

    QObject::connect(_tree, &QTreeWidget::itemClicked, this, [this](QTreeWidgetItem* item, int column) {
        if (!item || (column == 0) || !item->data(0, kNameRole).isValid()) {
            return;
        }
        selectGroup(GeoComponentEnum(item->data(0, kTypeRole).toInt()), item->data(0, kNameRole).toString().toStdString(), _clickModifiers);
    });

    _poll = new QTimer(this);
    _poll->setInterval(250);
    QObject::connect(_poll, &QTimer::timeout, this, [this]() { poll(); });

    viewport->installEventFilter(this);
    hide();
}

void
GeoGroupList::setRequested(bool requested)
{
    _requested = requested;
    refreshVisibility();
}

bool
GeoGroupList::isRequested() const
{
    return _requested;
}

void
GeoGroupList::setActive(bool active)
{
    _active = active;
    refreshVisibility();
}

const std::vector<GeoHighlightGroup>&
GeoGroupList::highlightGroups() const
{
    return _highlights;
}

void
GeoGroupList::setHighlightCallback(const std::function<void()>& callback)
{
    _highlightCallback = callback;
}

bool
GeoGroupList::eventFilter(QObject* watched,
                          QEvent* e)
{
    if ((watched == _viewport) && (e->type() == QEvent::Resize)) {
        place();
    } else if ((watched == _tree->viewport()) && ((e->type() == QEvent::MouseButtonPress) || (e->type() == QEvent::MouseButtonRelease))) {
        // itemClicked carries no modifiers; the release that emits it is seen here first.
        _clickModifiers = static_cast<QMouseEvent*>(e)->modifiers();
    }

    return QFrame::eventFilter(watched, e);
}

void
GeoGroupList::refreshVisibility()
{
    const bool shown = _requested && _active && _viewport;
    if (shown) {
        poll();
        place();
        show();
        raise();
        _poll->start();
    } else {
        _poll->stop();
        hide();
    }
}

void
GeoGroupList::place()
{
    if (!_viewport) {
        return;
    }
    const int margin = TO_DPIX(6);
    const int width = TO_DPIX(240);
    const int height = std::max(TO_DPIY(60), std::min(TO_DPIY(420), _viewport->height() - 2 * margin));
    setGeometry(margin, margin, width, height);
}

void
GeoGroupList::poll()
{
    const GeoDetailConstPtr detail = _viewport ? _viewport->shownDetail() : GeoDetailConstPtr();
    if (detail == _listed.lock() && (detail || (_tree->topLevelItemCount() > 0))) {
        return;
    }
    _listed = detail;
    GeoGroupSummary summary;
    if (detail) {
        summary = geoSummarizeGroups(*detail, false);
    }
    // Playback shows a new detail every frame, mostly with the same groups: rebuilding then
    // would reset the scroll and drop the item under a click between press and release.
    if (detail && _listsDetail && sameGroups(summary, _summary)) {
        _summary = std::move(summary);
        updateCounts();

        return;
    }
    _summary = std::move(summary);
    _listsDetail = bool(detail);
    rebuild(_listsDetail);
}

bool
GeoGroupList::sameGroups(const GeoGroupSummary& a,
                         const GeoGroupSummary& b)
{
    const auto sameNames = [](const std::vector<GeoGroupSummaryEntry>& x, const std::vector<GeoGroupSummaryEntry>& y) {
        return std::equal(x.begin(), x.end(), y.begin(), y.end(), [](const GeoGroupSummaryEntry& l, const GeoGroupSummaryEntry& r) { return l.name == r.name; });
    };

    return sameNames(a.points, b.points) && sameNames(a.primitives, b.primitives) && sameNames(a.edges, b.edges);
}

void
GeoGroupList::updateCounts()
{
    for (int i = 0; i < _tree->topLevelItemCount(); ++i) {
        QTreeWidgetItem* item = _tree->topLevelItem(i);
        if (!item->data(0, kNameRole).isValid()) {
            continue;
        }
        const GeoComponentEnum type = GeoComponentEnum(item->data(0, kTypeRole).toInt());
        const std::vector<GeoGroupSummaryEntry>* entries = &_summary.edges;
        if (type == eGeoComponentPoints) {
            entries = &_summary.points;
        } else if (type == eGeoComponentPrimitives) {
            entries = &_summary.primitives;
        }
        const std::string name = item->data(0, kNameRole).toString().toStdString();
        for (const GeoGroupSummaryEntry& entry : *entries) {
            if (entry.name == name) {
                item->setText(2, QString::number(qulonglong(entry.count)));
                break;
            }
        }
    }
}

void
GeoGroupList::rebuild(bool hasDetail)
{
    const int scroll = _tree->verticalScrollBar()->value();
    _tree->clear();
    if (!hasDetail) {
        QTreeWidgetItem* empty = new QTreeWidgetItem(_tree);
        empty->setText(1, tr("No geometry viewed"));
        empty->setDisabled(true);

        return;
    }
    const GeoGroupSummary& summary = _summary;
    const struct
    {
        GeoComponentEnum type;
        QString title;
        const std::vector<GeoGroupSummaryEntry>* entries;
    } sections[] = {
        { eGeoComponentPoints, tr("Points"), &summary.points },
        { eGeoComponentPrimitives, tr("Primitives"), &summary.primitives },
        { eGeoComponentEdges, tr("Edges"), &summary.edges },
    };
    bool any = false;
    for (const auto& section : sections) {
        if (section.entries->empty()) {
            continue;
        }
        any = true;
        QTreeWidgetItem* header = new QTreeWidgetItem(_tree);
        header->setText(1, section.title);
        header->setFirstColumnSpanned(true);
        QFont bold = header->font(1);
        bold.setBold(true);
        header->setFont(1, bold);
        for (const GeoGroupSummaryEntry& entry : *section.entries) {
            QTreeWidgetItem* item = new QTreeWidgetItem(_tree);
            const QString name = QString::fromStdString(entry.name);
            item->setData(0, kTypeRole, int(section.type));
            item->setData(0, kNameRole, name);
            item->setText(1, name);
            item->setText(2, QString::number(qulonglong(entry.count)));
            item->setToolTip(1, tr("Click to select the members of %1, Shift-click to add them, Ctrl-click to remove them.").arg(name));

            QToolButton* swatch = new QToolButton(_tree);
            swatch->setObjectName(QString::fromUtf8("geoGroupListColour"));
            swatch->setProperty("groupName", name);
            swatch->setProperty("groupType", int(section.type));
            swatch->setAutoRaise(true);
            swatch->setToolTip(tr("Click to draw %1 in a colour of its own or stop, right-click to pick the colour.").arg(name));
            swatch->setContextMenuPolicy(Qt::CustomContextMenu);
            const GeoComponentEnum type = section.type;
            const std::string stdName = entry.name;
            const auto found = std::find_if(_highlights.begin(), _highlights.end(), [&](const GeoHighlightGroup& h) {
                return (h.type == type) && (h.name == stdName);
            });
            const bool coloured = (found != _highlights.end());
            swatch->setProperty("coloured", coloured);
            swatch->setIcon(swatchIcon(coloured ? &found->colour : nullptr));
            QObject::connect(swatch, &QToolButton::clicked, this, [this, swatch]() { toggleGroupColour(swatch); });
            QObject::connect(swatch, &QToolButton::customContextMenuRequested, this, [this, swatch](const QPoint& pos) {
                openColourMenu(swatch, pos);
            });
            _tree->setItemWidget(item, 0, swatch);
        }
    }
    if (!any) {
        QTreeWidgetItem* empty = new QTreeWidgetItem(_tree);
        empty->setText(1, tr("No groups"));
        empty->setDisabled(true);
    }
    _tree->verticalScrollBar()->setValue(scroll);
}

void
GeoGroupList::selectGroup(GeoComponentEnum type,
                          const std::string& name,
                          Qt::KeyboardModifiers modifiers)
{
    const GeoDetailConstPtr detail = _viewport ? _viewport->shownDetail() : GeoDetailConstPtr();
    if (!detail) {
        return;
    }
    GeoComponentSelection members;
    std::string error;
    if (!SceneViewport::componentSelectionFromPattern(*detail, type, name, &members, &error)) {
        return;
    }
    const GeoComponentEnum mode = _viewport->getGeoPickMode();
    const GeoComponentEnum target = (mode == eGeoComponentObjects) ? type : mode;
    if (target != type) {
        members = SceneViewport::convertedComponentSelection(*detail, members, target);
    }
    const bool add = modifiers.testFlag(Qt::ShiftModifier);
    const bool remove = modifiers.testFlag(Qt::ControlModifier);
    GeoComponentSelection selection = _viewport->getComponentSelection();
    if ((add || remove) && (selection.type == target)) {
        mergeInto(&selection, members, remove);
    } else if (remove) {
        return;
    } else {
        selection = members;
    }
    if (mode == target) {
        _viewport->setComponentSelection(selection);
    } else {
        _viewport->setPickedComponents(selection);
    }
}

std::array<float, 3>
GeoGroupList::nextColour() const
{
    for (const std::array<float, 3>& colour : kColours) {
        const bool used = std::any_of(_highlights.begin(), _highlights.end(), [&](const GeoHighlightGroup& h) { return h.colour == colour; });
        if (!used) {
            return colour;
        }
    }

    return kColours[_highlights.size() % (sizeof(kColours) / sizeof(kColours[0]))];
}

std::array<float, 3>
GeoGroupList::colourFor(GeoComponentEnum type,
                        const std::string& name) const
{
    const auto found = std::find_if(_highlights.begin(), _highlights.end(), [&](const GeoHighlightGroup& h) {
        return (h.type == type) && (h.name == name);
    });
    if (found != _highlights.end()) {
        return found->colour;
    }
    const auto picked = _pickedColours.find(std::make_pair(int(type), name));
    if (picked != _pickedColours.end()) {
        return picked->second;
    }

    return nextColour();
}

void
GeoGroupList::toggleGroupColour(QToolButton* swatch)
{
    const GeoComponentEnum type = GeoComponentEnum(swatch->property("groupType").toInt());
    const std::string name = swatch->property("groupName").toString().toStdString();
    const bool coloured = std::any_of(_highlights.begin(), _highlights.end(), [&](const GeoHighlightGroup& h) {
        return (h.type == type) && (h.name == name);
    });
    if (coloured) {
        clearGroupColour(type, name);
    } else {
        setGroupColour(type, name, colourFor(type, name));
    }
}

void
GeoGroupList::openColourMenu(QToolButton* swatch,
                             const QPoint& pos)
{
    const GeoComponentEnum type = GeoComponentEnum(swatch->property("groupType").toInt());
    const std::string name = swatch->property("groupName").toString().toStdString();
    const bool coloured = std::any_of(_highlights.begin(), _highlights.end(), [&](const GeoHighlightGroup& h) {
        return (h.type == type) && (h.name == name);
    });
    const std::array<float, 3> colour = colourFor(type, name);

    QMenu* menu = new QMenu(this);
    menu->setObjectName(QString::fromUtf8("geoGroupListColourMenu"));
    menu->setAttribute(Qt::WA_DeleteOnClose);
    menu->setToolTipsVisible(true);
    QAction* shown = menu->addAction(tr("Coloured"));
    shown->setObjectName(QString::fromUtf8("geoGroupListColourShown"));
    shown->setCheckable(true);
    shown->setChecked(coloured);
    shown->setToolTip(tr("Draws %1 in the colour below. Picking a colour turns this on.").arg(QString::fromStdString(name)));

    ColorSelectorWidget* selector = new ColorSelectorWidget(false, ProjectColorManagementPtr(), menu);
    selector->setColor(colour[0], colour[1], colour[2], 1.f);
    QWidgetAction* selectorAction = new QWidgetAction(menu);
    selectorAction->setDefaultWidget(selector);
    menu->addAction(selectorAction);

    QObject::connect(shown, &QAction::toggled, this, [this, type, name, selector](bool on) {
        if (on) {
            float r, g, b, a;
            selector->getColor(&r, &g, &b, &a);
            setGroupColour(type, name, { r, g, b });
        } else {
            clearGroupColour(type, name);
        }
    });
    QObject::connect(selector, &ColorSelectorWidget::colorChanged, this, [this, type, name, shown](float r, float g, float b, float) {
        setGroupColour(type, name, { r, g, b });
        const QSignalBlocker blocker(shown);
        shown->setChecked(true);
    });
    menu->popup(swatch->mapToGlobal(pos));
}

void
GeoGroupList::setGroupColour(GeoComponentEnum type,
                             const std::string& name,
                             const std::array<float, 3>& colour)
{
    const auto found = std::find_if(_highlights.begin(), _highlights.end(), [&](const GeoHighlightGroup& h) {
        return (h.type == type) && (h.name == name);
    });
    if (found == _highlights.end()) {
        GeoHighlightGroup group;
        group.type = type;
        group.name = name;
        group.colour = colour;
        _highlights.push_back(group);
    } else if (found->colour == colour) {
        return;
    } else {
        found->colour = colour;
    }
    refreshSwatches();
    if (_highlightCallback) {
        _highlightCallback();
    }
}

void
GeoGroupList::clearGroupColour(GeoComponentEnum type,
                               const std::string& name)
{
    const auto found = std::find_if(_highlights.begin(), _highlights.end(), [&](const GeoHighlightGroup& h) {
        return (h.type == type) && (h.name == name);
    });
    if (found == _highlights.end()) {
        return;
    }
    _pickedColours[std::make_pair(int(type), name)] = found->colour;
    _highlights.erase(found);
    refreshSwatches();
    if (_highlightCallback) {
        _highlightCallback();
    }
}

void
GeoGroupList::refreshSwatches()
{
    for (QToolButton* swatch : _tree->findChildren<QToolButton*>(QString::fromUtf8("geoGroupListColour"))) {
        const GeoComponentEnum type = GeoComponentEnum(swatch->property("groupType").toInt());
        const std::string name = swatch->property("groupName").toString().toStdString();
        const auto found = std::find_if(_highlights.begin(), _highlights.end(), [&](const GeoHighlightGroup& h) {
            return (h.type == type) && (h.name == name);
        });
        const bool coloured = (found != _highlights.end());
        swatch->setProperty("coloured", coloured);
        swatch->setIcon(swatchIcon(coloured ? &found->colour : nullptr));
    }
}

namespace {
const struct
{
    GeoComponentEnum type;
    const char* id;
} kHighlightClasses[] = {
    { eGeoComponentPoints, "points" },
    { eGeoComponentEdges, "edges" },
    { eGeoComponentPrimitives, "primitives" },
};
} // anonymous namespace

std::vector<Serialization::ViewerGroupColourSerialization>
GeoGroupList::highlightColours() const
{
    std::vector<Serialization::ViewerGroupColourSerialization> colours;
    for (const GeoHighlightGroup& group : _highlights) {
        for (const auto& c : kHighlightClasses) {
            if (c.type == group.type) {
                Serialization::ViewerGroupColourSerialization colour;
                colour.group = std::string(c.id) + ":" + group.name;
                colour.r = group.colour[0];
                colour.g = group.colour[1];
                colour.b = group.colour[2];
                colours.push_back(colour);
            }
        }
    }

    return colours;
}

void
GeoGroupList::setHighlightColours(const std::vector<Serialization::ViewerGroupColourSerialization>& colours)
{
    _highlights.clear();
    for (const Serialization::ViewerGroupColourSerialization& colour : colours) {
        const std::size_t colon = colour.group.find(':');
        if (colon == std::string::npos) {
            continue;
        }
        const std::string id = colour.group.substr(0, colon);
        for (const auto& c : kHighlightClasses) {
            if (id == c.id) {
                GeoHighlightGroup group;
                group.type = c.type;
                group.name = colour.group.substr(colon + 1);
                group.colour = { colour.r, colour.g, colour.b };
                _highlights.push_back(group);
            }
        }
    }
    refreshSwatches();
}

NATRON_NAMESPACE_EXIT
