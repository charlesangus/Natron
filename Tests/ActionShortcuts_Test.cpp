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

#include <string>
#include <utility>
#include <vector>

#include <QDir>
#include <QFile>
#include <QRegularExpression>
#include <QSettings>
#include <QString>
#include <QStringList>
#include <QTemporaryDir>

#include <gtest/gtest.h>

#include "Engine/Settings.h"
#include "Gui/ActionShortcuts.h"

NATRON_NAMESPACE_USING

namespace {

MouseBinding
binding(Qt::KeyboardModifiers modifiers,
        Qt::MouseButton button)
{
    MouseBinding b;
    b.modifiers = modifiers;
    b.button = button;

    return b;
}

void
expectBindings(const std::vector<MouseBinding>& expected,
               const std::vector<MouseBinding>& actual)
{
    ASSERT_EQ(expected.size(), actual.size());
    for (std::size_t i = 0; i < expected.size(); ++i) {
        EXPECT_EQ(int(expected[i].modifiers), int(actual[i].modifiers)) << "binding " << i;
        EXPECT_EQ(int(expected[i].button), int(actual[i].button)) << "binding " << i;
    }
}

// The 3D viewer's mouse actions and their gestures, as GuiApplicationManager registers them.
struct Viewer3DAction {
    const char* id;
    MouseGestureEnum gesture;
};

const Viewer3DAction kViewer3DActions[] = {
    { kShortcutIDMouseViewer3DTumble, eMouseGestureDrag },
    { kShortcutIDMouseViewer3DPan, eMouseGestureDrag },
    { kShortcutIDMouseViewer3DDolly, eMouseGestureDrag },
    { kShortcutIDMouseViewer3DDollyWheel, eMouseGestureWheel },
    { kShortcutIDMouseViewer3DSelect, eMouseGestureClick },
    { kShortcutIDMouseViewer3DAddToSelection, eMouseGestureClick },
    { kShortcutIDMouseViewer3DToggleSelection, eMouseGestureClick },
    { kShortcutIDMouseViewer3DUVRemoveFromSelection, eMouseGestureClick },
    { kShortcutIDMouseViewer3DMarquee, eMouseGestureDrag },
    { kShortcutIDMouseViewer3DSetCloneSource, eMouseGestureClick },
};

class ShortcutSettingsTest
    : public ::testing::Test {
protected:
    void SetUp() override
    {
        ASSERT_TRUE(_dir.isValid());
        _path = _dir.filePath(QString::fromUtf8("shortcuts.ini"));
    }

    void write(const BoundAction& action)
    {
        QSettings settings(_path, QSettings::IniFormat);
        settings.beginGroup(QString::fromUtf8(kShortcutGroupViewer3D));
        writeShortcutSettings(settings, action.actionID, action);
        settings.endGroup();
        settings.sync();
        ASSERT_EQ(QSettings::NoError, settings.status());
    }

    void read(BoundAction* action)
    {
        QSettings settings(_path, QSettings::IniFormat);
        settings.beginGroup(QString::fromUtf8(kShortcutGroupViewer3D));
        readShortcutSettings(settings, action->actionID, action);
        settings.endGroup();
    }

    // A tumble action bound to the Nuke preset, as a fresh start makes it.
    static void makeTumble(MouseAction* action)
    {
        action->grouping = QString::fromUtf8(kShortcutGroupViewer3D);
        action->actionID = QString::fromUtf8(kShortcutIDMouseViewer3DTumble);
        action->gesture = eMouseGestureDrag;
        action->editable = true;
        std::vector<MouseBinding> bindings;
        ASSERT_TRUE(getViewer3DNavigationPresetBindings(Settings::eViewer3DNavigationNuke, action->actionID, &bindings));
        action->setBindings(bindings);
    }

    QTemporaryDir _dir;
    QString _path;
};
} // anonymous namespace

TEST_F(ShortcutSettingsTest, ReboundMouseActionRoundTrips)
{
    MouseAction rebound;
    makeTumble(&rebound);
    const std::vector<MouseBinding> bindings = {
        binding(Qt::AltModifier, Qt::LeftButton),
        binding(kShortcutModifierSpace | Qt::ShiftModifier, Qt::MiddleButton),
    };
    rebound.setBindings(bindings);
    write(rebound);

    MouseAction restored;
    makeTumble(&restored);
    expectBindings({ binding(Qt::ControlModifier, Qt::LeftButton) }, restored.getBindings());
    read(&restored);
    expectBindings(bindings, restored.getBindings());

    EXPECT_TRUE(restored.matches(Qt::AltModifier, Qt::LeftButton));
    EXPECT_FALSE(restored.matches(Qt::ControlModifier, Qt::LeftButton));
    EXPECT_FALSE(restored.matches(Qt::AltModifier, Qt::MiddleButton));
    // Space is a modifier of its own; Shift alone is not the binding.
    EXPECT_TRUE(restored.matches(mouseBindingModifiers(Qt::ShiftModifier, true), Qt::MiddleButton));
    EXPECT_FALSE(restored.matches(mouseBindingModifiers(Qt::ShiftModifier, false), Qt::MiddleButton));
    // Modifiers outside Control, Alt, Shift, Meta and Space do not count.
    EXPECT_TRUE(restored.matches(Qt::AltModifier | Qt::KeypadModifier, Qt::LeftButton));
}

TEST_F(ShortcutSettingsTest, ClearedMouseActionStaysCleared)
{
    MouseAction cleared;
    makeTumble(&cleared);
    cleared.setBindings(std::vector<MouseBinding>());
    write(cleared);

    MouseAction restored;
    makeTumble(&restored);
    read(&restored);
    EXPECT_TRUE(restored.getBindings().empty());
    EXPECT_FALSE(restored.matches(Qt::ControlModifier, Qt::LeftButton));
}

TEST_F(ShortcutSettingsTest, UnsavedMouseActionKeepsItsBindings)
{
    MouseAction restored;
    makeTumble(&restored);
    read(&restored);
    expectBindings({ binding(Qt::ControlModifier, Qt::LeftButton) }, restored.getBindings());
}

TEST_F(ShortcutSettingsTest, NonEditableMouseActionIgnoresSettings)
{
    MouseAction saved;
    saved.actionID = QString::fromUtf8("pick");
    saved.editable = true;
    saved.setBindings({ binding(Qt::ShiftModifier, Qt::RightButton) });
    write(saved);

    MouseAction pick;
    pick.actionID = saved.actionID;
    pick.editable = false;
    pick.setBindings({ binding(Qt::ControlModifier, Qt::LeftButton) });
    read(&pick);
    expectBindings({ binding(Qt::ControlModifier, Qt::LeftButton) }, pick.getBindings());

    {
        QSettings settings(_path, QSettings::IniFormat);
        settings.beginGroup(QString::fromUtf8(kShortcutGroupViewer3D));
        settings.remove(saved.actionID + QString::fromUtf8("_Button0"));
        settings.endGroup();
    }
    read(&pick);
    expectBindings({ binding(Qt::ControlModifier, Qt::LeftButton) }, pick.getBindings());
}

TEST_F(ShortcutSettingsTest, EditableMouseActionWithoutSavedButtonsKeepsDefaults)
{
    {
        QSettings settings(_path, QSettings::IniFormat);
        settings.beginGroup(QString::fromUtf8(kShortcutGroupViewer3D));
        settings.setValue(QString::fromUtf8(kShortcutIDMouseViewer3DTumble) + QString::fromUtf8("_nbShortcuts"), 1);
        settings.setValue(QString::fromUtf8(kShortcutIDMouseViewer3DTumble) + QString::fromUtf8("_Modifiers0"), int(Qt::AltModifier));
        settings.endGroup();
        settings.sync();
    }

    MouseAction restored;
    makeTumble(&restored);
    read(&restored);
    expectBindings({ binding(Qt::ControlModifier, Qt::LeftButton) }, restored.getBindings());
}

TEST_F(ShortcutSettingsTest, KeyActionRoundTrips)
{
    KeyBoundAction frame;
    frame.actionID = QString::fromUtf8(kShortcutIDActionViewer3DFrameSelection);
    frame.modifiers = { Qt::ShiftModifier };
    frame.currentShortcut = { Qt::Key_F };
    write(frame);

    KeyBoundAction restored;
    restored.actionID = frame.actionID;
    restored.modifiers = { Qt::NoModifier };
    restored.currentShortcut = { Qt::Key_A };
    read(&restored);
    ASSERT_EQ(std::size_t(1), restored.modifiers.size());
    EXPECT_EQ(int(Qt::ShiftModifier), int(restored.modifiers.front()));
    ASSERT_EQ(std::size_t(1), restored.currentShortcut.size());
    EXPECT_EQ(int(Qt::Key_F), int(restored.currentShortcut.front()));
}

TEST(Viewer3DNavigationPresetTest, WheelBindingIgnoresTheButton)
{
    MouseAction wheel;
    wheel.gesture = eMouseGestureWheel;
    wheel.setBindings({ binding(Qt::NoModifier, Qt::LeftButton) });
    // A wheel action keeps no button.
    EXPECT_EQ(int(Qt::NoButton), int(wheel.getBindings().front().button));
    EXPECT_TRUE(wheel.matches(Qt::NoModifier, Qt::NoButton));
    EXPECT_FALSE(wheel.matches(Qt::ControlModifier, Qt::NoButton));
}

TEST(Viewer3DNavigationPresetTest, PresetsAreUnambiguous)
{
    // Clone sources are set only while painting, and the UV selection only exists in the UV view.
    const auto sharesOnPurpose = [](const std::string& a, const std::string& b) {
        const std::string clone = kShortcutIDMouseViewer3DSetCloneSource;
        const std::string remove = kShortcutIDMouseViewer3DUVRemoveFromSelection;
        return ((a == clone) && (b == remove)) || ((a == remove) && (b == clone));
    };
    for (int preset = Settings::eViewer3DNavigationNuke; preset < Settings::eViewer3DNavigationCustom; ++preset) {
        std::vector<std::vector<MouseBinding>> bindings;
        for (const Viewer3DAction& action : kViewer3DActions) {
            std::vector<MouseBinding> b;
            EXPECT_TRUE(getViewer3DNavigationPresetBindings(preset, QString::fromUtf8(action.id), &b)) << "preset " << preset << ", " << action.id;
            EXPECT_FALSE(b.empty()) << "preset " << preset << ", " << action.id;
            bindings.push_back(b);
        }
        const std::size_t n = bindings.size();
        for (std::size_t i = 0; i < n; ++i) {
            for (std::size_t j = i + 1; j < n; ++j) {
                if (!mouseGesturesOverlap(kViewer3DActions[i].gesture, kViewer3DActions[j].gesture)) {
                    continue;
                }
                if (sharesOnPurpose(kViewer3DActions[i].id, kViewer3DActions[j].id)) {
                    EXPECT_EQ(bindings[i].size(), bindings[j].size()) << "preset " << preset;
                    continue;
                }
                const bool wheel = (kViewer3DActions[i].gesture == eMouseGestureWheel);
                for (const MouseBinding& a : bindings[i]) {
                    for (const MouseBinding& b : bindings[j]) {
                        EXPECT_FALSE((a.modifiers == b.modifiers) && (wheel || (a.button == b.button)))
                            << "preset " << preset << ": " << kViewer3DActions[i].id << " and " << kViewer3DActions[j].id
                            << " share " << mouseBindingToString(a, wheel).toStdString();
                    }
                }
            }
        }
    }
    // Custom is whatever the shortcut editor made of the bindings.
    std::vector<MouseBinding> custom;
    EXPECT_FALSE(getViewer3DNavigationPresetBindings(Settings::eViewer3DNavigationCustom, QString::fromUtf8(kShortcutIDMouseViewer3DTumble), &custom));
}

TEST(Viewer3DNavigationPresetTest, PresetsFollowTheirApplications)
{
    std::vector<MouseBinding> b;
    ASSERT_TRUE(getViewer3DNavigationPresetBindings(Settings::eViewer3DNavigationNuke, QString::fromUtf8(kShortcutIDMouseViewer3DTumble), &b));
    expectBindings({ binding(Qt::ControlModifier, Qt::LeftButton) }, b);
    ASSERT_TRUE(getViewer3DNavigationPresetBindings(Settings::eViewer3DNavigationMaya, QString::fromUtf8(kShortcutIDMouseViewer3DDolly), &b));
    expectBindings({ binding(Qt::AltModifier, Qt::RightButton) }, b);
    ASSERT_TRUE(getViewer3DNavigationPresetBindings(Settings::eViewer3DNavigationBlender, QString::fromUtf8(kShortcutIDMouseViewer3DTumble), &b));
    expectBindings({ binding(Qt::NoModifier, Qt::MiddleButton) }, b);
    ASSERT_TRUE(getViewer3DNavigationPresetBindings(Settings::eViewer3DNavigationHoudini, QString::fromUtf8(kShortcutIDMouseViewer3DTumble), &b));
    expectBindings({ binding(kShortcutModifierSpace, Qt::LeftButton), binding(Qt::AltModifier, Qt::LeftButton) }, b);
    EXPECT_EQ(QString::fromUtf8("Space+LeftButton"), mouseBindingToString(b.front(), false));
}

TEST(Viewer3DNavigationPresetTest, UVRemoveIsShiftCtrlLeftInEveryPreset)
{
    for (int preset = Settings::eViewer3DNavigationNuke; preset < Settings::eViewer3DNavigationCustom; ++preset) {
        std::vector<MouseBinding> b;
        ASSERT_TRUE(getViewer3DNavigationPresetBindings(preset, QString::fromUtf8(kShortcutIDMouseViewer3DUVRemoveFromSelection), &b)) << "preset " << preset;
        expectBindings({ binding(Qt::ShiftModifier | Qt::ControlModifier, Qt::LeftButton) }, b);
    }
}

TEST(Viewer3DNavigationPresetTest, CloneSourceIsShiftCtrlLeftInEveryPreset)
{
    for (int preset = Settings::eViewer3DNavigationNuke; preset < Settings::eViewer3DNavigationCustom; ++preset) {
        std::vector<MouseBinding> b;
        ASSERT_TRUE(getViewer3DNavigationPresetBindings(preset, QString::fromUtf8(kShortcutIDMouseViewer3DSetCloneSource), &b)) << "preset " << preset;
        expectBindings({ binding(Qt::ShiftModifier | Qt::ControlModifier, Qt::LeftButton) }, b);
    }
}

TEST(Viewer3DNavigationPresetTest, ResetGivesTheCurrentPresetsBinding)
{
    MouseAction tumble;
    tumble.grouping = QString::fromUtf8(kShortcutGroupViewer3D);
    tumble.actionID = QString::fromUtf8(kShortcutIDMouseViewer3DTumble);
    tumble.gesture = eMouseGestureDrag;
    tumble.editable = true;
    tumble.defaultModifiers = { Qt::ControlModifier };
    tumble.defaultButtons = { Qt::LeftButton };

    tumble.setBindings({ binding(Qt::ShiftModifier, Qt::RightButton) });
    resetMouseActionBindings(&tumble, Settings::eViewer3DNavigationBlender);
    expectBindings({ binding(Qt::NoModifier, Qt::MiddleButton) }, tumble.getBindings());

    tumble.setBindings({ binding(Qt::ShiftModifier, Qt::RightButton) });
    resetMouseActionBindings(&tumble, Settings::eViewer3DNavigationHoudini);
    expectBindings({ binding(kShortcutModifierSpace, Qt::LeftButton), binding(Qt::AltModifier, Qt::LeftButton) }, tumble.getBindings());

    // Custom follows no preset: the registered default comes back.
    tumble.setBindings({ binding(Qt::ShiftModifier, Qt::RightButton) });
    resetMouseActionBindings(&tumble, Settings::eViewer3DNavigationCustom);
    expectBindings({ binding(Qt::ControlModifier, Qt::LeftButton) }, tumble.getBindings());

    // Outside the 3D viewer the preset does not apply.
    MouseAction pick;
    pick.grouping = QString::fromUtf8("Viewer");
    pick.actionID = tumble.actionID;
    pick.defaultModifiers = { Qt::ShiftModifier };
    pick.defaultButtons = { Qt::LeftButton };
    pick.setBindings(std::vector<MouseBinding>());
    resetMouseActionBindings(&pick, Settings::eViewer3DNavigationBlender);
    expectBindings({ binding(Qt::ShiftModifier, Qt::LeftButton) }, pick.getBindings());
}

TEST(Viewer3DNavigationPresetTest, DefaultKeyBindingsAreUnambiguous)
{
    const std::vector<Viewer3DKeyBinding>& keys = getViewer3DDefaultKeyBindings();
    ASSERT_EQ(std::size_t(69), keys.size());
    std::vector<std::pair<std::string, std::pair<int, int>>> bound;
    for (std::size_t i = 0; i < keys.size(); ++i) {
        ASSERT_NE(nullptr, keys[i].description) << keys[i].actionID;
        EXPECT_NE(std::string(), std::string(keys[i].description)) << keys[i].actionID;
        for (std::size_t j = i + 1; j < keys.size(); ++j) {
            EXPECT_NE(std::string(keys[i].actionID), std::string(keys[j].actionID));
        }
        if (keys[i].key) {
            bound.push_back(std::make_pair(std::string(keys[i].actionID), std::make_pair(int(keys[i].modifiers), int(keys[i].key))));
        }
        if (keys[i].altKey) {
            bound.push_back(std::make_pair(std::string(keys[i].actionID), std::make_pair(int(keys[i].altModifiers), int(keys[i].altKey))));
        }
    }
    // The snap hold key acts while held through a drag and Perspective View on a tap, so they may
    // share one.
    const auto sharesOnPurpose = [](const std::string& a, const std::string& b) {
        const std::string hold = kShortcutIDActionViewer3DSnapHold;
        const std::string perspective = kShortcutIDActionViewer3DPerspective;
        return ((a == hold) && (b == perspective)) || ((a == perspective) && (b == hold));
    };
    for (std::size_t i = 0; i < bound.size(); ++i) {
        for (std::size_t j = i + 1; j < bound.size(); ++j) {
            if (sharesOnPurpose(bound[i].first, bound[j].first)) {
                EXPECT_EQ(bound[i].second, bound[j].second);
                continue;
            }
            // The UV view's key handler runs first, so a UV-view-only action may share a key with
            // Render Region, which the UV view never handles once a UV edit node is active. The
            // other actions apply in both views, so they stay unambiguous against it.
            const bool uvI = isViewer3DUVViewOnlyAction(bound[i].first.c_str());
            const bool uvJ = isViewer3DUVViewOnlyAction(bound[j].first.c_str());
            if (uvI != uvJ) {
                const std::string& other = uvI ? bound[j].first : bound[i].first;
                if (other == kShortcutIDActionViewer3DRenderRegion) {
                    continue;
                }
            }
            EXPECT_NE(bound[i].second, bound[j].second) << bound[i].first << " and " << bound[j].first << " share a key";
        }
    }
    EXPECT_TRUE(isViewer3DUVViewOnlyAction(kShortcutIDActionViewer3DUVStraighten));
    EXPECT_FALSE(isViewer3DUVViewOnlyAction(kShortcutIDActionViewer3DToggleUVView));
    EXPECT_FALSE(isViewer3DUVViewOnlyAction(kShortcutIDActionViewer3DRenderRegion));
    {
        // Alt+R: Straighten in the UV view, Render Region in the 3D view.
        int uvOwners = 0;
        int viewOwners = 0;
        for (const Viewer3DKeyBinding& k : keys) {
            if ((k.key == Qt::Key_R) && (k.modifiers == Qt::AltModifier)) {
                if (isViewer3DUVViewOnlyAction(k.actionID)) {
                    ++uvOwners;
                    EXPECT_EQ(std::string(kShortcutIDActionViewer3DUVStraighten), std::string(k.actionID));
                } else {
                    ++viewOwners;
                    EXPECT_EQ(std::string(kShortcutIDActionViewer3DRenderRegion), std::string(k.actionID));
                }
            }
        }
        EXPECT_EQ(1, uvOwners);
        EXPECT_EQ(1, viewOwners);
    }
    struct UVKey {
        const char* actionID;
        Qt::KeyboardModifiers modifiers;
        Qt::Key key;
    };
    const Qt::KeyboardModifiers alt = Qt::AltModifier;
    const Qt::KeyboardModifiers altShift = Qt::AltModifier | Qt::ShiftModifier;
    const UVKey uvKeys[] = {
        { kShortcutIDActionViewer3DUVTearOff, Qt::ShiftModifier, Qt::Key_T },
        { kShortcutIDActionViewer3DUVInvertSelection, Qt::ControlModifier | Qt::ShiftModifier, Qt::Key_A },
        { kShortcutIDActionViewer3DUVAlignUMin, alt, Qt::Key_Z },
        { kShortcutIDActionViewer3DUVAlignUCentre, alt, Qt::Key_X },
        { kShortcutIDActionViewer3DUVAlignUMax, alt, Qt::Key_C },
        { kShortcutIDActionViewer3DUVAlignVMin, altShift, Qt::Key_Z },
        { kShortcutIDActionViewer3DUVAlignVCentre, altShift, Qt::Key_X },
        { kShortcutIDActionViewer3DUVAlignVMax, altShift, Qt::Key_C },
        { kShortcutIDActionViewer3DUVStraighten, alt, Qt::Key_R },
        { kShortcutIDActionViewer3DUVStraightenEvenly, altShift, Qt::Key_R },
        { kShortcutIDActionViewer3DUVPickVertices, Qt::ControlModifier | Qt::AltModifier, Qt::Key_5 },
        { kShortcutIDActionViewer3DToggleUVView, alt, Qt::Key_V },
    };
    for (const UVKey& uvKey : uvKeys) {
        int found = 0;
        for (const Viewer3DKeyBinding& k : keys) {
            if (std::string(k.actionID) == uvKey.actionID) {
                ++found;
                EXPECT_EQ(int(uvKey.modifiers), int(k.modifiers)) << uvKey.actionID;
                EXPECT_EQ(int(uvKey.key), int(k.key)) << uvKey.actionID;
            }
        }
        EXPECT_EQ(1, found) << uvKey.actionID;
    }
    const UVKey pickKeys[] = {
        { kShortcutIDActionViewer3DPickObjects, Qt::ControlModifier | Qt::AltModifier, Qt::Key_1 },
        { kShortcutIDActionViewer3DPickPoints, Qt::ControlModifier | Qt::AltModifier, Qt::Key_2 },
        { kShortcutIDActionViewer3DPickEdges, Qt::ControlModifier | Qt::AltModifier, Qt::Key_3 },
        { kShortcutIDActionViewer3DPickPrimitives, Qt::ControlModifier | Qt::AltModifier, Qt::Key_4 },
    };
    for (const UVKey& pickKey : pickKeys) {
        for (const Viewer3DKeyBinding& k : keys) {
            if (std::string(k.actionID) == pickKey.actionID) {
                EXPECT_EQ(int(pickKey.modifiers), int(k.altModifiers)) << pickKey.actionID;
                EXPECT_EQ(int(pickKey.key), int(k.altKey)) << pickKey.actionID;
            }
        }
    }

    bool lockView = false;
    for (const Viewer3DKeyBinding& k : keys) {
        if (std::string(k.actionID) == kShortcutIDActionViewer3DLockView) {
            lockView = (k.modifiers == Qt::ControlModifier) && (k.key == Qt::Key_L);
        }
    }
    EXPECT_TRUE(lockView);

    struct DrawKey {
        const char* actionID;
        Qt::KeyboardModifiers modifiers;
        Qt::Key key;
    };
    const DrawKey drawKeys[] = {
        { kShortcutIDActionViewer3DDrawPassThrough, Qt::NoModifier, Qt::Key_Down },
        { kShortcutIDActionViewer3DDrawGeometry, Qt::ShiftModifier, Qt::Key_Down },
        { kShortcutIDActionViewer3DDrawGeometryLoad, Qt::ControlModifier | Qt::ShiftModifier, Qt::Key_Down },
        { kShortcutIDActionViewer3DDrawParentBBox, Qt::NoModifier, Qt::Key_Up },
    };
    for (const DrawKey& drawKey : drawKeys) {
        int found = 0;
        for (const Viewer3DKeyBinding& k : keys) {
            if (std::string(k.actionID) != drawKey.actionID) {
                continue;
            }
            ++found;
            EXPECT_EQ(int(drawKey.modifiers), int(k.modifiers)) << drawKey.actionID;
            EXPECT_EQ(int(drawKey.key), int(k.key)) << drawKey.actionID;
            EXPECT_EQ(0, int(k.altKey)) << drawKey.actionID;
        }
        EXPECT_EQ(1, found) << drawKey.actionID;
    }
    // A binding matches only with exactly its modifiers, so a non-draw action may share a
    // vertical arrow with a draw key provided the modifiers differ.
    for (const Viewer3DKeyBinding& k : keys) {
        const std::string id(k.actionID);
        for (const DrawKey& drawKey : drawKeys) {
            if (id == drawKey.actionID) {
                continue;
            }
            EXPECT_FALSE(k.key == drawKey.key && k.modifiers == drawKey.modifiers)
                << id << " collides with " << drawKey.actionID;
            EXPECT_FALSE(k.altKey == drawKey.key && k.altModifiers == drawKey.modifiers)
                << id << " collides with " << drawKey.actionID << " on its second binding";
        }
    }
}

// A bare 0 toggles the viewer between its live input and a catalogue snapshot, so no 3D viewer
// action may take it before the key reaches the viewer.
TEST(Viewer3DNavigationPresetTest, BareZeroIsLeftToTheRenderCatalogue)
{
    for (const Viewer3DKeyBinding& k : getViewer3DDefaultKeyBindings()) {
        EXPECT_FALSE((k.key == Qt::Key_0) && (k.modifiers == Qt::NoModifier)) << k.actionID;
        EXPECT_FALSE((k.altKey == Qt::Key_0) && (k.altModifiers == Qt::NoModifier)) << k.actionID;
    }
}

// The key handlers take the first action bound to a key, so a second default on a bare 0 would
// leave the toggle unreachable. The defaults are registered only by a running GUI application,
// which this binary has none of, so they are read from the registering sources.
TEST(DefaultKeybindsTest, BareZeroIsTheRenderCatalogueToggleAlone)
{
    const QDir gui(QString::fromUtf8(NATRON_TESTS_FIXTURES_DIR "/../../Gui"));
    const QStringList sources = gui.entryList(QStringList() << QString::fromUtf8("*.cpp"), QDir::Files);
    ASSERT_FALSE(sources.isEmpty()) << gui.absolutePath().toStdString();
    const QRegularExpression call(QString::fromUtf8("registerKeybind\\s*\\(([^;]*)\\)\\s*;"));
    const QRegularExpression bareZero(QString::fromUtf8("Qt::NoModifier\\s*,\\s*Qt::Key_0\\s*$"));
    std::vector<std::string> bound;
    for (const QString& name : sources) {
        QFile file(gui.filePath(name));
        ASSERT_TRUE(file.open(QIODevice::ReadOnly)) << name.toStdString();
        const QString text = QString::fromUtf8(file.readAll());
        for (QRegularExpressionMatchIterator it = call.globalMatch(text); it.hasNext();) {
            const QString arguments = it.next().captured(1).simplified();
            if (bareZero.match(arguments).hasMatch()) {
                bound.push_back(arguments.section(QLatin1Char(','), 1, 1).trimmed().toStdString());
            }
        }
    }
    ASSERT_EQ((std::size_t)1, bound.size());
    EXPECT_EQ(std::string("kShortcutIDActionRenderCatalogueToggle"), bound.front());
}
