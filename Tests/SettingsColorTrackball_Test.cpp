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
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <string>
#include <vector>

#include <QObject>

#include <gtest/gtest.h>

#include "BaseTest.h"

#include "Engine/AppManager.h"
#include "Engine/KnobTypes.h"
#include "Engine/Settings.h"

NATRON_NAMESPACE_USING

namespace {

struct ChangeCounter {
    int feedback = 0;
    int size = 0;
};

} // anon namespace

TEST_F(BaseTest, ColorTrackballSettingsDefaultToCrosshairRevealAndAThird)
{
    SettingsPtr settings = appPTR->getCurrentSettings();
    KnobChoicePtr feedback = settings->getKnobByNameAndType<KnobChoice>("editModeFeedback");
    KnobChoicePtr size = settings->getKnobByNameAndType<KnobChoice>("colorTrackballWheelWidth");

    ASSERT_TRUE(bool(feedback));
    ASSERT_TRUE(bool(size));
    EXPECT_EQ(0, feedback->getDefaultValue(0));
    EXPECT_EQ((int)Settings::eColorTrackballWheelWidthThird, size->getDefaultValue(0));
    EXPECT_EQ(3u, feedback->getEntries_mt_safe().size());
    EXPECT_EQ(4u, size->getEntries_mt_safe().size());
    EXPECT_EQ(Settings::eEditModeFeedbackCrosshairReveal, settings->getEditModeFeedback());
    EXPECT_EQ(Settings::eColorTrackballWheelWidthThird, settings->getColorTrackballWheelWidth());
    EXPECT_DOUBLE_EQ(1. / 3., settings->getColorTrackballWheelFraction());
}

TEST_F(BaseTest, ColorTrackballWheelWidthMapsToItsFraction)
{
    SettingsPtr settings = appPTR->getCurrentSettings();
    KnobChoicePtr size = settings->getKnobByNameAndType<KnobChoice>("colorTrackballWheelWidth");
    ASSERT_TRUE(bool(size));
    const int saved = size->getValue();

    const double fractions[4] = { 1. / 2., 1. / 3., 1. / 4., 1. / 5. };
    for (int i = 0; i < 4; ++i) {
        size->setValue(i);
        EXPECT_DOUBLE_EQ(fractions[i], settings->getColorTrackballWheelFraction());
    }
    size->setValue(saved);
}

TEST_F(BaseTest, ColorTrackballSettingsEmitSettingChangedOncePerChange)
{
    SettingsPtr settings = appPTR->getCurrentSettings();
    KnobChoicePtr feedback = settings->getKnobByNameAndType<KnobChoice>("editModeFeedback");
    KnobChoicePtr size = settings->getKnobByNameAndType<KnobChoice>("colorTrackballWheelWidth");
    ASSERT_TRUE(bool(feedback));
    ASSERT_TRUE(bool(size));

    ChangeCounter counter;
    const KnobI* feedbackKnob = feedback.get();
    const KnobI* sizeKnob = size.get();
    QMetaObject::Connection connection = QObject::connect(settings.get(), &Settings::settingChanged, settings.get(), [&](KnobI* knob) {
        if (knob == feedbackKnob) {
            ++counter.feedback;
        } else if (knob == sizeKnob) {
            ++counter.size;
        }
    });

    feedback->setValue(Settings::eEditModeFeedbackWidgetCursor);
    EXPECT_EQ(1, counter.feedback);
    EXPECT_EQ(0, counter.size);
    EXPECT_EQ(Settings::eEditModeFeedbackWidgetCursor, settings->getEditModeFeedback());

    size->setValue(Settings::eColorTrackballWheelWidthHalf);
    EXPECT_EQ(1, counter.feedback);
    EXPECT_EQ(1, counter.size);
    EXPECT_EQ(Settings::eColorTrackballWheelWidthHalf, settings->getColorTrackballWheelWidth());

    QObject::disconnect(connection);
    feedback->setValue(Settings::eEditModeFeedbackCrosshairReveal);
    size->setValue(Settings::eColorTrackballWheelWidthThird);
}

TEST_F(BaseTest, ColorTrackballSettingsRoundTripThroughSaveAndRestore)
{
    SettingsPtr settings = appPTR->getCurrentSettings();
    KnobChoicePtr feedback = settings->getKnobByNameAndType<KnobChoice>("editModeFeedback");
    KnobChoicePtr size = settings->getKnobByNameAndType<KnobChoice>("colorTrackballWheelWidth");
    KnobBoolPtr saveEnabled = settings->getKnobByNameAndType<KnobBool>("saveSettings");
    ASSERT_TRUE(bool(feedback));
    ASSERT_TRUE(bool(size));
    ASSERT_TRUE(bool(saveEnabled));
    const bool savedEnabled = saveEnabled->getValue();
    saveEnabled->setValue(true);

    feedback->setValue(Settings::eEditModeFeedbackWidgetCursor);
    size->setValue(Settings::eColorTrackballWheelWidthFifth);
    std::vector<KnobI*> knobs;
    knobs.push_back(feedback.get());
    knobs.push_back(size.get());
    settings->saveSettings(knobs, false, false);

    feedback->setValue(Settings::eEditModeFeedbackCrosshairReveal);
    size->setValue(Settings::eColorTrackballWheelWidthThird);
    settings->restoreKnobsFromSettings(knobs);

    EXPECT_EQ(Settings::eEditModeFeedbackWidgetCursor, settings->getEditModeFeedback());
    EXPECT_EQ(Settings::eColorTrackballWheelWidthFifth, settings->getColorTrackballWheelWidth());

    feedback->setValue(Settings::eEditModeFeedbackCrosshairReveal);
    size->setValue(Settings::eColorTrackballWheelWidthThird);
    settings->saveSettings(knobs, false, false);
    saveEnabled->setValue(savedEnabled);
}

TEST_F(BaseTest, ColorTrackballCrosshairOnlyIsOffByDefaultAndPersists)
{
    SettingsPtr settings = appPTR->getCurrentSettings();
    KnobChoicePtr feedback = settings->getKnobByNameAndType<KnobChoice>("editModeFeedback");
    KnobBoolPtr saveEnabled = settings->getKnobByNameAndType<KnobBool>("saveSettings");
    ASSERT_TRUE(bool(feedback));
    ASSERT_TRUE(bool(saveEnabled));

    const std::vector<ChoiceOption> entries = feedback->getEntries_mt_safe();
    ASSERT_EQ(3u, entries.size());
    EXPECT_EQ(std::string("crosshairOnly"), entries[Settings::eEditModeFeedbackCrosshairOnly].id);
    EXPECT_EQ(std::string("Crosshair only"), entries[Settings::eEditModeFeedbackCrosshairOnly].label);
    EXPECT_NE((int)Settings::eEditModeFeedbackCrosshairOnly, feedback->getDefaultValue(0));

    const bool savedEnabled = saveEnabled->getValue();
    saveEnabled->setValue(true);

    feedback->setValue(Settings::eEditModeFeedbackCrosshairOnly);
    std::vector<KnobI*> knobs;
    knobs.push_back(feedback.get());
    settings->saveSettings(knobs, false, false);

    feedback->setValue(Settings::eEditModeFeedbackCrosshairReveal);
    settings->restoreKnobsFromSettings(knobs);
    EXPECT_EQ(Settings::eEditModeFeedbackCrosshairOnly, settings->getEditModeFeedback());

    feedback->setValue(Settings::eEditModeFeedbackCrosshairReveal);
    settings->saveSettings(knobs, false, false);
    saveEnabled->setValue(savedEnabled);
}

TEST_F(BaseTest, EditModeHintDisplayDefaultsToBasicAndPersists)
{
    SettingsPtr settings = appPTR->getCurrentSettings();
    KnobChoicePtr hints = settings->getKnobByNameAndType<KnobChoice>("editModeHintDisplay");
    KnobBoolPtr saveEnabled = settings->getKnobByNameAndType<KnobBool>("saveSettings");
    ASSERT_TRUE(bool(hints));
    ASSERT_TRUE(bool(saveEnabled));

    EXPECT_EQ(std::string("Edit Mode Hint Display"), hints->getLabel());
    const std::vector<ChoiceOption> entries = hints->getEntries_mt_safe();
    ASSERT_EQ(3u, entries.size());
    EXPECT_EQ(std::string("basic"), entries[Settings::eEditModeHintDisplayBasic].id);
    EXPECT_EQ(std::string("advanced"), entries[Settings::eEditModeHintDisplayAdvanced].id);
    EXPECT_EQ(std::string("expert"), entries[Settings::eEditModeHintDisplayExpert].id);
    EXPECT_EQ((int)Settings::eEditModeHintDisplayBasic, hints->getDefaultValue(0));
    EXPECT_EQ(Settings::eEditModeHintDisplayBasic, settings->getEditModeHintDisplay());

    const bool savedEnabled = saveEnabled->getValue();
    saveEnabled->setValue(true);

    std::vector<KnobI*> knobs;
    knobs.push_back(hints.get());
    for (Settings::EditModeHintDisplayEnum level : { Settings::eEditModeHintDisplayAdvanced, Settings::eEditModeHintDisplayExpert }) {
        hints->setValue(level);
        settings->saveSettings(knobs, false, false);
        hints->setValue(Settings::eEditModeHintDisplayBasic);
        settings->restoreKnobsFromSettings(knobs);
        EXPECT_EQ(level, settings->getEditModeHintDisplay());
    }

    hints->setValue(Settings::eEditModeHintDisplayBasic);
    settings->saveSettings(knobs, false, false);
    saveEnabled->setValue(savedEnabled);
}

TEST_F(BaseTest, EditModeRotateClockwiseDefaultsOnAndPersists)
{
    SettingsPtr settings = appPTR->getCurrentSettings();
    KnobBoolPtr clockwise = settings->getKnobByNameAndType<KnobBool>("editModeRotateClockwise");
    KnobBoolPtr saveEnabled = settings->getKnobByNameAndType<KnobBool>("saveSettings");
    ASSERT_TRUE(bool(clockwise));
    ASSERT_TRUE(bool(saveEnabled));

    EXPECT_EQ(std::string("Edit Mode Rotate Clockwise"), clockwise->getLabel());
    EXPECT_TRUE(clockwise->getDefaultValue(0));
    EXPECT_TRUE(settings->getEditModeRotateClockwise());

    const bool savedEnabled = saveEnabled->getValue();
    saveEnabled->setValue(true);

    std::vector<KnobI*> knobs;
    knobs.push_back(clockwise.get());
    for (bool value : { false, true }) {
        clockwise->setValue(value);
        settings->saveSettings(knobs, false, false);
        clockwise->setValue(!value);
        settings->restoreKnobsFromSettings(knobs);
        EXPECT_EQ(value, settings->getEditModeRotateClockwise());
    }

    clockwise->setValue(true);
    settings->saveSettings(knobs, false, false);
    saveEnabled->setValue(savedEnabled);
}
