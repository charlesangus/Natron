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

#include "Global/Macros.h"

#include <algorithm>
#include <cstddef>
#include <memory>
#include <string>
#include <vector>

#include <QHBoxLayout>
#include <QPoint>
#include <QPointF>
#include <QRect>
#include <QString>
#include <QVBoxLayout>
#include <QWidget>

#include <gtest/gtest.h>

#include "Engine/EditModeKind.h"
#include "Engine/Nodes/Color/ColorCorrect.h"
#include "Engine/Nodes/Color/Grade.h"
#include "Engine/Nodes/Filter/Blur.h"
#include "Engine/Nodes/Transform/Transform.h"

#include "Gui/ColorTrackballTarget.h"
#include "Gui/EditModePieModel.h"
#include "Gui/KnobGuiColor.h"

#include "EditModeTestSupport.h"

NATRON_NAMESPACE_USING

namespace {

QString
utf8(const char* text)
{
    return QString::fromUtf8(text);
}

int
countKnobEntries(const EditModePieEntry& entry)
{
    int count = (entry.type == eEditModePieEntryKnob) ? 1 : 0;

    for (std::size_t i = 0; i < entry.children.size(); ++i) {
        count += countKnobEntries(entry.children[i]);
    }

    return count;
}

const EditModePieEntry*
findEntry(const EditModePieEntry& entry,
          const QString& label,
          EditModePieEntryTypeEnum type)
{
    for (std::size_t i = 0; i < entry.children.size(); ++i) {
        const EditModePieEntry& child = entry.children[i];

        if ((child.type == type) && (child.label == label)) {
            return &child;
        }

        const EditModePieEntry* found = findEntry(child, label, type);

        if (found) {
            return found;
        }
    }

    return 0;
}

const EditModePieEntry*
findKnobEntry(const EditModePieEntry& entry,
              const KnobGui* knob)
{
    for (std::size_t i = 0; i < entry.children.size(); ++i) {
        const EditModePieEntry& child = entry.children[i];

        if ((child.type == eEditModePieEntryKnob) && (child.knob.lock().get() == knob)) {
            return &child;
        }

        const EditModePieEntry* found = findKnobEntry(child, knob);

        if (found) {
            return found;
        }
    }

    return 0;
}

// Every ring keeps to the wedge limit, and no group is left holding a single entry.
void
expectWellFormed(const EditModePieEntry& entry)
{
    EXPECT_LE((int)entry.children.size(), editModePieMaxWedges());
    for (std::size_t i = 0; i < entry.children.size(); ++i) {
        const EditModePieEntry& child = entry.children[i];

        if (child.type == eEditModePieEntryKnob) {
            EXPECT_TRUE(child.children.empty());
            EXPECT_TRUE(bool(child.knob.lock()));
        } else {
            EXPECT_GE((int)child.children.size(), 2);
            expectWellFormed(child);
        }
    }
}

class EditModePieModelTest
    : public EditModeNodeTest {
protected:
    virtual void SetUp() OVERRIDE
    {
        EditModeNodeTest::SetUp();
        _page.reset(new QWidget());
        new QVBoxLayout(_page.get());
        _panel.reset(new EditModeTestContainer(_page.get()));
    }

    virtual void TearDown() OVERRIDE
    {
        _guis.clear();
        _panel.reset();
        _page.reset();
        EditModeNodeTest::TearDown();
    }

    // Builds knob's widgets on the page, the way a settings panel lays out one row.
    KnobGuiPtr buildRow(const KnobIPtr& knob)
    {
        KnobGuiPtr gui;

        if (std::dynamic_pointer_cast<KnobColor>(knob)) {
            gui = std::make_shared<KnobGuiColor>(knob, _panel.get());
        } else if (std::dynamic_pointer_cast<KnobDouble>(knob)) {
            gui = std::make_shared<KnobGuiDouble>(knob, _panel.get());
        } else if (std::dynamic_pointer_cast<KnobInt>(knob)) {
            gui = std::make_shared<KnobGuiInt>(knob, _panel.get());
        }
        if (!gui) {
            return gui;
        }
        gui->initialize();

        QWidget* label = new QWidget(_page.get());
        QWidget* field = new QWidget(_page.get());
        QHBoxLayout* fieldLayout = new QHBoxLayout(field);

        fieldLayout->setContentsMargins(0, 0, 0, 0);
        gui->createGUI(field, label, 0, 0, fieldLayout, true, 0, std::vector<KnobIPtr>());
        _page->layout()->addWidget(field);
        _panel->guis[knob.get()] = gui;
        _guis.push_back(gui);

        return gui;
    }

    // The node's Edit Mode knobs in declaration order, as a panel would list them.
    std::vector<KnobGui*> eligibleKnobs(const NodePtr& node)
    {
        std::vector<KnobGui*> result;
        const std::vector<KnobIPtr>& knobs = node->getKnobs();

        for (std::size_t i = 0; i < knobs.size(); ++i) {
            const KnobIPtr& knob = knobs[i];

            if (!std::dynamic_pointer_cast<KnobColor>(knob) && (classifyEditModeKind(knob) == eEditModeKindIneligible)) {
                continue;
            }

            KnobGuiPtr gui = buildRow(knob);

            if (gui && isEditModeKnobIgnoringFolds(gui.get())) {
                result.push_back(gui.get());
            }
        }

        return result;
    }

    KnobGui* guiOf(const NodePtr& node,
                   const char* name)
    {
        KnobIPtr knob = node->getKnobByName(name);
        KnobGuiPtr gui = knob ? _panel->getKnobGui(knob) : KnobGuiPtr();

        return gui.get();
    }

    std::unique_ptr<QWidget> _page;
    std::unique_ptr<EditModeTestContainer> _panel;
    std::vector<KnobGuiPtr> _guis;
};

TEST_F(EditModePieModelTest, TransformMergesSkewAndKeepsPanelOrder)
{
    NodePtr transform = create(PLUGINID_NATRON_TRANSFORM, PLUGIN_MAJOR_NATRON_TRANSFORM);

    ASSERT_TRUE(bool(transform));

    const std::vector<KnobGui*> knobs = eligibleKnobs(transform);
    KnobGui* translate = guiOf(transform, kTransformNodeParamTranslate);
    KnobGui* skewX = guiOf(transform, kTransformNodeParamSkewX);
    KnobGui* skewY = guiOf(transform, kTransformNodeParamSkewY);

    ASSERT_TRUE(translate != nullptr);
    ASSERT_TRUE(skewX != nullptr);
    ASSERT_TRUE(skewY != nullptr);
    ASSERT_TRUE(std::find(knobs.begin(), knobs.end(), skewX) != knobs.end());
    ASSERT_TRUE(std::find(knobs.begin(), knobs.end(), skewY) != knobs.end());

    const EditModePieEntry root = buildEditModePieTree(knobs);

    expectWellFormed(root);
    ASSERT_FALSE(root.children.empty());

    const EditModePieEntry* translateEntry = findKnobEntry(root, translate);

    ASSERT_TRUE(translateEntry != nullptr);
    EXPECT_EQ(eEditModeKindTranslate, translateEntry->editKind);

    // Top-level wedges come in the order the knobs were listed.
    std::ptrdiff_t previous = -1;

    for (std::size_t i = 0; i < root.children.size(); ++i) {
        if (root.children[i].type != eEditModePieEntryKnob) {
            continue;
        }

        const std::ptrdiff_t at = std::find(knobs.begin(), knobs.end(), root.children[i].knob.lock().get()) - knobs.begin();

        EXPECT_GT(at, previous);
        previous = at;
    }
    EXPECT_EQ((int)knobs.size() - 1, countKnobEntries(root));

    const EditModePieEntry* skew = findEntry(root, utf8("Skew"), eEditModePieEntryKnob);

    ASSERT_TRUE(skew != nullptr);
    EXPECT_EQ(skewX, skew->knob.lock().get());
    EXPECT_EQ(skewY, skew->partner.lock().get());
    EXPECT_EQ(eEditModeKindSkew, skew->editKind);
    EXPECT_TRUE(findKnobEntry(root, skewY) == nullptr);
    EXPECT_TRUE(skew->holds(skewY));

    if (countKnobEntries(root) > editModePieMaxWedges()) {
        EXPECT_EQ(eEditModePieEntryMore, root.children.back().type);
        EXPECT_EQ(utf8("More"), root.children.back().label);
    }
}

TEST_F(EditModePieModelTest, GradeColourKnobsAreColourWedges)
{
    NodePtr grade = create(PLUGINID_NATRON_GRADE, PLUGIN_MAJOR_NATRON_GRADE);

    ASSERT_TRUE(bool(grade));

    const std::vector<KnobGui*> knobs = eligibleKnobs(grade);
    const EditModePieEntry root = buildEditModePieTree(knobs);
    const char* const colours[] = { kGradeParamBlackPoint, kGradeParamWhitePoint, kGradeParamLift, kGradeParamGain, kGradeParamMultiply, kGradeParamOffset, kGradeParamGamma };

    expectWellFormed(root);
    EXPECT_EQ((int)knobs.size(), countKnobEntries(root));
    for (std::size_t i = 0; i < sizeof(colours) / sizeof(colours[0]); ++i) {
        KnobGui* gui = guiOf(grade, colours[i]);

        ASSERT_TRUE(gui != nullptr) << colours[i];

        const EditModePieEntry* entry = findKnobEntry(root, gui);

        ASSERT_TRUE(entry != nullptr) << colours[i];
        EXPECT_EQ(eEditModeKindColor, entry->editKind) << colours[i];
    }
}

TEST_F(EditModePieModelTest, ColorCorrectGroupsNest)
{
    NodePtr colorCorrect = create(PLUGINID_NATRON_COLORCORRECT, PLUGIN_MAJOR_NATRON_COLORCORRECT);

    ASSERT_TRUE(bool(colorCorrect));

    const EditModePieEntry root = buildEditModePieTree(eligibleKnobs(colorCorrect));
    const char* const groups[] = { kColorCorrectGroupMaster, kColorCorrectGroupShadows, kColorCorrectGroupMidtones, kColorCorrectGroupHighlights };
    const char* const members[] = { kColorCorrectParamSaturation, kColorCorrectParamContrast, kColorCorrectParamGamma, kColorCorrectParamGain, kColorCorrectParamOffset };

    expectWellFormed(root);
    for (std::size_t g = 0; g < sizeof(groups) / sizeof(groups[0]); ++g) {
        const EditModePieEntry* group = findEntry(root, utf8(groups[g]), eEditModePieEntryGroup);

        ASSERT_TRUE(group != nullptr) << groups[g];
        // The Enable checkbox is no Edit Mode knob, so only the five wheels are left.
        ASSERT_EQ(5u, group->children.size()) << groups[g];
        for (std::size_t m = 0; m < group->children.size(); ++m) {
            EXPECT_EQ(eEditModePieEntryKnob, group->children[m].type);
            EXPECT_EQ(utf8(members[m]), group->children[m].label);
            EXPECT_EQ(eEditModeKindColor, group->children[m].editKind);
        }
    }
}

TEST_F(EditModePieModelTest, HiddenGroupLeavesThePie)
{
    NodePtr colorCorrect = create(PLUGINID_NATRON_COLORCORRECT, PLUGIN_MAJOR_NATRON_COLORCORRECT);

    ASSERT_TRUE(bool(colorCorrect));

    KnobIPtr shadows = colorCorrect->getKnobByName(kColorCorrectGroupShadows);

    ASSERT_TRUE(bool(shadows));
    shadows->setSecret(true);

    const EditModePieEntry root = buildEditModePieTree(eligibleKnobs(colorCorrect));

    expectWellFormed(root);
    EXPECT_TRUE(findEntry(root, utf8(kColorCorrectGroupShadows), eEditModePieEntryGroup) == nullptr);
    EXPECT_TRUE(findEntry(root, utf8(kColorCorrectGroupMidtones), eEditModePieEntryGroup) != nullptr);
}

TEST_F(EditModePieModelTest, ManyKnobsSpillIntoMore)
{
    NodePtr blur = create(PLUGINID_NATRON_BLUR, PLUGIN_MAJOR_NATRON_BLUR);

    ASSERT_TRUE(bool(blur));

    std::vector<KnobGui*> knobs;

    for (int i = 1; i <= 20; ++i) {
        const std::string label = std::string("user") + std::to_string(i);
        KnobDoublePtr knob = AppManager::createKnob<KnobDouble>(blur->getEffectInstance().get(), label, 1, false);
        KnobGuiPtr gui = container().guiFor(knob);

        ASSERT_TRUE(bool(gui));
        knobs.push_back(gui.get());
    }

    const EditModePieEntry root = buildEditModePieTree(knobs);

    expectWellFormed(root);
    EXPECT_EQ(20, countKnobEntries(root));
    ASSERT_EQ(8u, root.children.size());
    for (int i = 0; i < 7; ++i) {
        EXPECT_EQ(knobs[i], root.children[i].knob.lock().get());
    }

    const EditModePieEntry& more = root.children[7];

    EXPECT_EQ(eEditModePieEntryMore, more.type);
    EXPECT_EQ(utf8("More"), more.label);
    ASSERT_EQ(8u, more.children.size());
    for (int i = 0; i < 7; ++i) {
        EXPECT_EQ(knobs[7 + i], more.children[i].knob.lock().get());
    }

    const EditModePieEntry& evenMore = more.children[7];

    EXPECT_EQ(eEditModePieEntryMore, evenMore.type);
    ASSERT_EQ(6u, evenMore.children.size());
    EXPECT_EQ(knobs[19], evenMore.children.back().knob.lock().get());
}

TEST_F(EditModePieModelTest, SingleKnobGroupShowsTheKnob)
{
    NodePtr blur = create(PLUGINID_NATRON_BLUR, PLUGIN_MAJOR_NATRON_BLUR);

    ASSERT_TRUE(bool(blur));

    KnobHolder* holder = blur->getEffectInstance().get();
    KnobGroupPtr solo = AppManager::createKnob<KnobGroup>(holder, std::string("Solo"), 1, false);
    KnobGroupPtr pair = AppManager::createKnob<KnobGroup>(holder, std::string("Pair"), 1, false);
    KnobDoublePtr alone = AppManager::createKnob<KnobDouble>(holder, std::string("alone"), 1, false);
    KnobDoublePtr first = AppManager::createKnob<KnobDouble>(holder, std::string("first"), 1, false);
    KnobDoublePtr second = AppManager::createKnob<KnobDouble>(holder, std::string("second"), 1, false);
    KnobDoublePtr loose = AppManager::createKnob<KnobDouble>(holder, std::string("loose"), 1, false);

    solo->addKnob(alone);
    pair->addKnob(first);
    pair->addKnob(second);

    std::vector<KnobGui*> knobs;

    knobs.push_back(container().guiFor(alone).get());
    knobs.push_back(container().guiFor(first).get());
    knobs.push_back(container().guiFor(second).get());
    knobs.push_back(container().guiFor(loose).get());

    const EditModePieEntry root = buildEditModePieTree(knobs);

    expectWellFormed(root);
    ASSERT_EQ(3u, root.children.size());
    EXPECT_EQ(eEditModePieEntryKnob, root.children[0].type);
    EXPECT_EQ(knobs[0], root.children[0].knob.lock().get());
    EXPECT_EQ(eEditModePieEntryGroup, root.children[1].type);
    EXPECT_EQ(utf8("Pair"), root.children[1].label);
    ASSERT_EQ(2u, root.children[1].children.size());
    EXPECT_EQ(knobs[1], root.children[1].children[0].knob.lock().get());
    EXPECT_EQ(knobs[2], root.children[1].children[1].knob.lock().get());
    EXPECT_TRUE(root.children[1].holds(knobs[2]));
    EXPECT_FALSE(root.children[1].holds(knobs[3]));
    EXPECT_EQ(knobs[3], root.children[2].knob.lock().get());

    // A page whose knobs all sit in one group opens on that group's ring.
    std::vector<KnobGui*> grouped(knobs.begin() + 1, knobs.begin() + 3);
    const EditModePieEntry lifted = buildEditModePieTree(grouped);

    ASSERT_EQ(2u, lifted.children.size());
    EXPECT_EQ(eEditModePieEntryKnob, lifted.children[0].type);
}

TEST(EditModePieLayout, WedgesStartAtTwelveAndGoClockwise)
{
    EXPECT_DOUBLE_EQ(0., editModePieWedgeAngle(0, 4));
    EXPECT_DOUBLE_EQ(90., editModePieWedgeAngle(1, 4));
    EXPECT_DOUBLE_EQ(270., editModePieWedgeAngle(3, 4));

    const QPointF right = editModePieWedgeDirection(1, 4);

    EXPECT_NEAR(1., right.x(), 1e-9);
    EXPECT_NEAR(0., right.y(), 1e-9);

    const QPointF up = editModePieWedgeDirection(0, 8);

    EXPECT_NEAR(0., up.x(), 1e-9);
    EXPECT_NEAR(-1., up.y(), 1e-9);
}

TEST(EditModePieLayout, WedgeHits)
{
    EXPECT_EQ(0, editModePieWedgeAt(QPointF(0, -50), 4, 20));
    EXPECT_EQ(1, editModePieWedgeAt(QPointF(50, 0), 4, 20));
    EXPECT_EQ(2, editModePieWedgeAt(QPointF(0, 50), 4, 20));
    EXPECT_EQ(3, editModePieWedgeAt(QPointF(-50, 0), 4, 20));

    // Either side of the border between the top and right wedges, and of the one closing the
    // circle between the last wedge and the first.
    EXPECT_EQ(0, editModePieWedgeAt(QPointF(49, -50), 4, 20));
    EXPECT_EQ(1, editModePieWedgeAt(QPointF(51, -50), 4, 20));
    EXPECT_EQ(3, editModePieWedgeAt(QPointF(-51, -50), 4, 20));
    EXPECT_EQ(0, editModePieWedgeAt(QPointF(-49, -50), 4, 20));

    EXPECT_EQ(0, editModePieWedgeAt(QPointF(1, -100), 8, 20));
    EXPECT_EQ(0, editModePieWedgeAt(QPointF(-1, -100), 8, 20));
    EXPECT_EQ(7, editModePieWedgeAt(QPointF(-50, -100), 8, 20));
    EXPECT_EQ(0, editModePieWedgeAt(QPointF(0, 100), 1, 20));
}

TEST(EditModePieLayout, CentreAndEmptyRingHitNothing)
{
    EXPECT_EQ(-1, editModePieWedgeAt(QPointF(0, 0), 4, 20));
    EXPECT_EQ(-1, editModePieWedgeAt(QPointF(5, 5), 4, 20));
    EXPECT_EQ(-1, editModePieWedgeAt(QPointF(0, -20), 4, 20));
    EXPECT_EQ(0, editModePieWedgeAt(QPointF(0, -21), 4, 20));
    EXPECT_EQ(-1, editModePieWedgeAt(QPointF(0, -50), 0, 20));
}

TEST(EditModePieLayout, PieStaysOnScreen)
{
    const QRect screen(0, 0, 800, 600);
    const QRect bounds(-100, -50, 201, 101);

    EXPECT_EQ(QPoint(400, 300), editModePieCentreOnScreen(QPoint(400, 300), bounds, screen));
    EXPECT_EQ(QPoint(100, 300), editModePieCentreOnScreen(QPoint(50, 300), bounds, screen));
    EXPECT_EQ(QPoint(699, 549), editModePieCentreOnScreen(QPoint(790, 590), bounds, screen));
    EXPECT_EQ(QPoint(100, 50), editModePieCentreOnScreen(QPoint(10, 10), bounds, screen));
    EXPECT_EQ(QPoint(10, 10), editModePieCentreOnScreen(QPoint(10, 10), bounds, QRect()));
}
} // namespace
