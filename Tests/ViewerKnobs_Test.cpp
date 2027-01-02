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
#include <cctype>
#include <cmath>
#include <exception>
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include <QFile>
#include <QString>
#include <QTemporaryDir>

#include "BaseTest.h"

#include "Engine/AppInstance.h"
#include "Engine/AppManager.h"
#include "Engine/CreateNodeArgs.h"
#include "Engine/EffectInstance.h"
#include "Engine/ImageLayerDesc.h"
#include "Engine/KnobChannelSelect.h"
#include "Engine/KnobLayerSelect.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Nodes/IO/OcioSpaceKnobs.h"
#include "Engine/Project.h"
#include "Engine/Settings.h"
#include "Engine/ViewerInstance.h"

NATRON_NAMESPACE_USING

namespace {

class ViewerKnobsTest
    : public BaseTest {
protected:
    virtual void SetUp() OVERRIDE
    {
        BaseTest::SetUp();
        getApp()->getProject()->reset(false, true);
    }

    NodePtr createViewer()
    {
        return createNode(QString::fromUtf8(PLUGINID_NATRON_VIEWER));
    }
};

ViewerInstance*
viewerOf(const NodePtr& node)
{
    return node ? dynamic_cast<ViewerInstance*>(node->getEffectInstance().get()) : 0;
}

template <class K>
std::shared_ptr<K>
knobOf(const NodePtr& node,
       const char* name)
{
    return std::dynamic_pointer_cast<K>(node->getKnobByName(name));
}

std::string
swappedCase(std::string s)
{
    for (char& c : s) {
        const unsigned char u = (unsigned char)c;
        c = std::isupper(u) ? (char)std::tolower(u) : (char)std::toupper(u);
    }

    return s;
}

} // namespace

TEST_F(ViewerKnobsTest, GettersReadTheKnobs)
{
    NodePtr node = createViewer();
    ASSERT_TRUE(bool(node));
    ViewerInstance* viewer = viewerOf(node);
    ASSERT_TRUE(viewer != 0);

    KnobBoolPtr enableGain = knobOf<KnobBool>(node, kViewerParamEnableGain);
    KnobDoublePtr gain = knobOf<KnobDouble>(node, kViewerParamGain);
    KnobBoolPtr enableGamma = knobOf<KnobBool>(node, kViewerParamEnableGamma);
    KnobDoublePtr gamma = knobOf<KnobDouble>(node, kViewerParamGamma);
    KnobChoicePtr channels = knobOf<KnobChoice>(node, kViewerParamDisplayChannels);
    KnobChoicePtr channelsB = knobOf<KnobChoice>(node, kViewerParamDisplayChannelsB);
    KnobBoolPtr enableDownscale = knobOf<KnobBool>(node, kViewerParamEnableDownscale);
    KnobChoicePtr downscaleLevel = knobOf<KnobChoice>(node, kViewerParamDownscaleLevel);
    KnobBoolPtr fullFrame = knobOf<KnobBool>(node, kViewerParamFullFrame);
    ASSERT_TRUE(bool(enableGain) && bool(gain) && bool(enableGamma) && bool(gamma));
    ASSERT_TRUE(bool(channels) && bool(channelsB) && bool(enableDownscale) && bool(downscaleLevel));
    ASSERT_TRUE(bool(fullFrame));

    EXPECT_DOUBLE_EQ(1., viewer->getGain());
    EXPECT_DOUBLE_EQ(1., viewer->getGamma());
    EXPECT_EQ(eDisplayChannelsRGB, viewer->getChannels(0));
    EXPECT_EQ(0u, viewer->getMipmapLevel());

    // Off ignores the stored value.
    gain->setValue(1.);
    EXPECT_DOUBLE_EQ(1., viewer->getGain());
    enableGain->setValue(true);
    EXPECT_DOUBLE_EQ(2., viewer->getGain());

    gamma->setValue(2.2);
    enableGamma->setValue(true);
    EXPECT_DOUBLE_EQ(2.2, viewer->getGamma());

    channels->setValue(5);
    EXPECT_EQ(eDisplayChannelsA, viewer->getChannels(0));
    EXPECT_EQ(eDisplayChannelsRGB, viewer->getChannels(1));
    channelsB->setValue(0);
    EXPECT_EQ(eDisplayChannelsY, viewer->getChannels(1));

    downscaleLevel->setValue(2);
    EXPECT_EQ(0u, viewer->getMipmapLevel());
    enableDownscale->setValue(true);
    EXPECT_EQ(3u, viewer->getMipmapLevel());

    fullFrame->setValue(true);
    EXPECT_TRUE(viewer->isFullFrameProcessingEnabled());
}

TEST_F(ViewerKnobsTest, SettersWriteTheKnobs)
{
    NodePtr node = createViewer();
    ASSERT_TRUE(bool(node));
    ViewerInstance* viewer = viewerOf(node);
    ASSERT_TRUE(viewer != 0);

    KnobBoolPtr enableGain = knobOf<KnobBool>(node, kViewerParamEnableGain);
    KnobDoublePtr gain = knobOf<KnobDouble>(node, kViewerParamGain);
    KnobChoicePtr channels = knobOf<KnobChoice>(node, kViewerParamDisplayChannels);
    KnobChoicePtr channelsB = knobOf<KnobChoice>(node, kViewerParamDisplayChannelsB);
    KnobBoolPtr enableDownscale = knobOf<KnobBool>(node, kViewerParamEnableDownscale);
    KnobChoicePtr downscaleLevel = knobOf<KnobChoice>(node, kViewerParamDownscaleLevel);
    KnobChoicePtr display = knobOf<KnobChoice>(node, kViewerParamDisplay);
    ASSERT_TRUE(bool(enableGain) && bool(gain) && bool(channels) && bool(channelsB));
    ASSERT_TRUE(bool(enableDownscale) && bool(downscaleLevel) && bool(display));

    // The toolbar hands a linear multiplier; the knob keeps f-stops.
    viewer->onGainChanged(4.);
    EXPECT_TRUE(enableGain->getValue());
    EXPECT_DOUBLE_EQ(2., gain->getValue());
    viewer->onGainChanged(1.);
    EXPECT_FALSE(enableGain->getValue());
    EXPECT_DOUBLE_EQ(2., gain->getValue());
    EXPECT_DOUBLE_EQ(1., viewer->getGain());

    viewer->setDisplayChannels(eDisplayChannelsY, true);
    EXPECT_EQ(0, channels->getValue());
    EXPECT_EQ(0, channelsB->getValue());

    viewer->onMipmapLevelChanged(2);
    EXPECT_TRUE(enableDownscale->getValue());
    EXPECT_EQ(1, downscaleLevel->getValue());
    viewer->onMipmapLevelChanged(0);
    EXPECT_FALSE(enableDownscale->getValue());
    EXPECT_EQ(1, downscaleLevel->getValue());

    viewer->setDisplayTransform("Some Display", "Some View", "");
    EXPECT_EQ(std::string("Some Display"), display->getActiveEntry().id);
    std::string gotDisplay, gotView, gotLook;
    viewer->getDisplayTransform(&gotDisplay, &gotView, &gotLook);
    EXPECT_EQ(std::string("Some Display"), gotDisplay);
    EXPECT_EQ(std::string("Some View"), gotView);
    EXPECT_EQ(std::string(), gotLook);
    viewer->setDisplayTransform("", "", "");
    viewer->getDisplayTransform(&gotDisplay, &gotView, &gotLook);
    EXPECT_EQ(std::string(), gotDisplay);
    EXPECT_EQ(std::string(), gotView);
    EXPECT_EQ(0, display->getValue());
}

// The panel's display, view and look are the toolbar's menus: the config's displays, the chosen
// display's views and the config's looks, after Project default or None.
TEST_F(ViewerKnobsTest, DisplayTransformKnobsListTheConfig)
{
    NodePtr node = createViewer();
    ASSERT_TRUE(bool(node));
    ViewerInstance* viewer = viewerOf(node);
    ASSERT_TRUE(viewer != 0);
    ProjectColorManagementPtr colorManagement = getApp()->getProject()->getColorManagement();
    ASSERT_TRUE(bool(colorManagement));
    KnobChoicePtr display = knobOf<KnobChoice>(node, kViewerParamDisplay);
    KnobChoicePtr view = knobOf<KnobChoice>(node, kViewerParamView);
    KnobChoicePtr look = knobOf<KnobChoice>(node, kViewerParamLook);
    ASSERT_TRUE(bool(display) && bool(view) && bool(look));

    const std::vector<std::string> displays = colorManagement->getDisplays();
    ASSERT_FALSE(displays.empty());
    const std::vector<ChoiceOption> displayEntries = display->getEntries_mt_safe();
    ASSERT_EQ(displays.size() + 1, displayEntries.size());
    EXPECT_EQ(std::string(OcioSpaceKnobs::projectDefaultID()), displayEntries[0].id);
    for (std::size_t i = 0; i < displays.size(); ++i) {
        EXPECT_EQ(displays[i], displayEntries[i + 1].id);
    }
    EXPECT_EQ(colorManagement->getLooks().size() + 1, look->getEntries_mt_safe().size());
    EXPECT_EQ(std::string("none"), look->getEntry(0).id);

    // Choosing a display in the menu lists its views.
    const std::string chosen = displays.back();
    display->setValue((int)displays.size());
    std::string resolvedDisplay;
    viewer->getResolvedDisplayTransform(&resolvedDisplay, NULL, NULL);
    EXPECT_EQ(chosen, resolvedDisplay);
    const std::vector<std::string> views = colorManagement->getViews(chosen);
    const std::vector<ChoiceOption> viewEntries = view->getEntries_mt_safe();
    ASSERT_EQ(views.size() + 1, viewEntries.size());
    for (std::size_t i = 0; i < views.size(); ++i) {
        EXPECT_EQ(views[i], viewEntries[i + 1].id);
    }

    // A view the new display lacks falls back to Project default.
    viewer->setDisplayTransform(chosen, "NoSuchView", "");
    EXPECT_TRUE(view->isActiveEntryUnmatchedByEntries());
    display->setValue(0);
    std::string gotView;
    viewer->getDisplayTransform(NULL, &gotView, NULL);
    EXPECT_EQ(std::string(), gotView);
    EXPECT_EQ(0, view->getValue());
}

// Turning the RoI on gives knobs that hold no RoI the centre half of the project format, in the
// one render the toggle asks for.
TEST_F(ViewerKnobsTest, EnablingTheRoIFillsUnsetRoIKnobs)
{
    NodePtr node = createViewer();
    ASSERT_TRUE(bool(node));
    ViewerInstance* viewer = viewerOf(node);
    ASSERT_TRUE(viewer != 0);
    KnobDoublePtr bottomLeft = knobOf<KnobDouble>(node, kViewerParamUserRoIBottomLeft);
    KnobDoublePtr size = knobOf<KnobDouble>(node, kViewerParamUserRoISize);
    ASSERT_TRUE(bool(bottomLeft) && bool(size));
    ASSERT_DOUBLE_EQ(0., size->getValue(0));

    Format format;
    getApp()->getProject()->getProjectDefaultFormat(&format);
    const RectD canonical = format.toCanonicalFormat();
    ASSERT_GT(canonical.width(), 0.);

    const unsigned int start = viewer->getKnobRenderRequestCount();
    knobOf<KnobBool>(node, kViewerParamEnableUserRoI)->setValue(true);
    EXPECT_EQ(start + 1, viewer->getKnobRenderRequestCount());
    EXPECT_DOUBLE_EQ(canonical.x1 + canonical.width() / 4., bottomLeft->getValue(0));
    EXPECT_DOUBLE_EQ(canonical.y1 + canonical.height() / 4., bottomLeft->getValue(1));
    EXPECT_DOUBLE_EQ(canonical.width() / 2., size->getValue(0));
    EXPECT_DOUBLE_EQ(canonical.height() / 2., size->getValue(1));

    // An RoI already set is kept.
    knobOf<KnobBool>(node, kViewerParamEnableUserRoI)->setValue(false);
    bottomLeft->setValue(5., ViewSpec::all(), 0);
    size->setValue(7., ViewSpec::all(), 0);
    knobOf<KnobBool>(node, kViewerParamEnableUserRoI)->setValue(true);
    EXPECT_DOUBLE_EQ(5., bottomLeft->getValue(0));
    EXPECT_DOUBLE_EQ(7., size->getValue(0));
}

// A size of zero is an RoI that shows nothing, not one never set, so turning the RoI on keeps it.
TEST_F(ViewerKnobsTest, EnablingTheRoIKeepsAZeroSizedRoI)
{
    NodePtr node = createViewer();
    ASSERT_TRUE(bool(node));
    KnobBoolPtr enable = knobOf<KnobBool>(node, kViewerParamEnableUserRoI);
    KnobDoublePtr bottomLeft = knobOf<KnobDouble>(node, kViewerParamUserRoIBottomLeft);
    KnobDoublePtr size = knobOf<KnobDouble>(node, kViewerParamUserRoISize);
    ASSERT_TRUE(bool(enable) && bool(bottomLeft) && bool(size));

    size->setValue(5., ViewSpec::all(), 1);
    enable->setValue(true);
    EXPECT_DOUBLE_EQ(0., bottomLeft->getValue(0));
    EXPECT_DOUBLE_EQ(0., bottomLeft->getValue(1));
    EXPECT_DOUBLE_EQ(0., size->getValue(0));
    EXPECT_DOUBLE_EQ(5., size->getValue(1));

    enable->setValue(false);
    size->setValue(0., ViewSpec::all(), 1);
    bottomLeft->setValue(10., ViewSpec::all(), 0);
    enable->setValue(true);
    EXPECT_DOUBLE_EQ(10., bottomLeft->getValue(0));
    EXPECT_DOUBLE_EQ(0., size->getValue(0));
    EXPECT_DOUBLE_EQ(0., size->getValue(1));
}

// Selecting a display the menu lacks, as an undo restores one, reports the change with that
// display already active, and the view menu follows it.
TEST_F(ViewerKnobsTest, AnUnlistedDisplayIsActiveWhenItsChangeIsReported)
{
    NodePtr node = createViewer();
    ASSERT_TRUE(bool(node));
    ViewerInstance* viewer = viewerOf(node);
    ASSERT_TRUE(viewer != 0);
    ProjectColorManagementPtr colorManagement = getApp()->getProject()->getColorManagement();
    ASSERT_TRUE(bool(colorManagement));
    KnobChoicePtr display = knobOf<KnobChoice>(node, kViewerParamDisplay);
    KnobChoicePtr view = knobOf<KnobChoice>(node, kViewerParamView);
    ASSERT_TRUE(bool(display) && bool(view) && bool(display->getSignalSlotHandler()));
    ASSERT_GT(display->getNumEntries(), 1);

    const int listedIndex = display->getNumEntries() - 1;
    const std::string listed = display->getEntry(listedIndex).id;
    display->setValue(listedIndex);

    std::vector<std::string> reported;
    QMetaObject::Connection observer = QObject::connect(display->getSignalSlotHandler().get(), &KnobSignalSlotHandler::valueChanged,
                                                        [&reported, display](ViewSpec, int, int) {
                                                            reported.push_back(display->getActiveEntry().id);
                                                        });
    ViewerInstance::selectDisplayTransformEntry(display, "NoSuchDisplay");
    const std::vector<std::string> reportedUnlisted = reported;
    reported.clear();
    std::string resolvedDisplay;
    viewer->getResolvedDisplayTransform(&resolvedDisplay, NULL, NULL);
    const std::vector<ChoiceOption> viewEntries = view->getEntries_mt_safe();
    ViewerInstance::selectDisplayTransformEntry(display, listed);
    QObject::disconnect(observer);

    ASSERT_FALSE(reportedUnlisted.empty());
    for (const std::string& id : reportedUnlisted) {
        EXPECT_EQ(std::string("NoSuchDisplay"), id);
    }
    ASSERT_FALSE(reported.empty());
    for (const std::string& id : reported) {
        EXPECT_EQ(listed, id);
    }
    EXPECT_EQ(listedIndex, display->getValue());
    EXPECT_EQ(listed, display->getActiveEntry().id);

    const std::vector<std::string> views = colorManagement->getViews(resolvedDisplay);
    ASSERT_EQ(views.size() + 1, viewEntries.size());
    for (std::size_t i = 0; i < views.size(); ++i) {
        EXPECT_EQ(views[i], viewEntries[i + 1].id);
    }
}

// OpenColorIO names that differ only in case are different names: a name the config lacks stays
// as it is when chosen, when the menus are listed again and when the project is loaded.
TEST_F(ViewerKnobsTest, DisplayTransformNamesMatchOnlyExactly)
{
    ProjectPtr project = getApp()->getProject();
    NodePtr node = createViewer();
    ASSERT_TRUE(bool(node));
    const std::string nodeName = node->getScriptName();
    ViewerInstance* viewer = viewerOf(node);
    ASSERT_TRUE(viewer != 0);
    ProjectColorManagementPtr colorManagement = project->getColorManagement();
    ASSERT_TRUE(bool(colorManagement));
    KnobChoicePtr display = knobOf<KnobChoice>(node, kViewerParamDisplay);
    ASSERT_TRUE(bool(display));

    const std::vector<std::string> displays = colorManagement->getDisplays();
    ASSERT_FALSE(displays.empty());
    const std::string nearDisplay = swappedCase(displays.front());
    ASSERT_TRUE(std::find(displays.begin(), displays.end(), nearDisplay) == displays.end());

    std::string got;
    viewer->setDisplayTransform(nearDisplay, "", "");
    viewer->getDisplayTransform(&got, NULL, NULL);
    EXPECT_EQ(nearDisplay, got);
    EXPECT_TRUE(display->isActiveEntryUnmatchedByEntries());

    viewer->refreshDisplayTransformChoices();
    viewer->getDisplayTransform(&got, NULL, NULL);
    EXPECT_EQ(nearDisplay, got);

    ViewerInstance::selectDisplayTransformEntry(display, nearDisplay);
    viewer->getDisplayTransform(&got, NULL, NULL);
    EXPECT_EQ(nearDisplay, got);
    ViewerInstance::selectDisplayTransformEntry(display, displays.front());
    EXPECT_EQ(displays.front(), display->getActiveEntry().id);
    EXPECT_EQ(1, display->getValue());
    viewer->setDisplayTransform(nearDisplay, "", "");

    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString dirPath = tmp.path() + QLatin1Char('/');
    const QString fileName = QString::fromUtf8("viewer-near-display.ntp");
    QString savedFilePath;
    ASSERT_TRUE(project->saveProject(dirPath, fileName, &savedFilePath));
    project->reset(false, true);
    node.reset();
    display.reset();

    ASSERT_TRUE(project->loadProject(dirPath, fileName));
    NodePtr loaded = project->getNodeByName(nodeName);
    ASSERT_TRUE(bool(loaded));
    viewerOf(loaded)->getDisplayTransform(&got, NULL, NULL);
    EXPECT_EQ(nearDisplay, got);
}

// The viewer's hash is the tree version of every frame it caches, and its knobs only change how
// a frame is shown: no edit may move it, or the hash of anything upstream.
TEST_F(ViewerKnobsTest, KnobEditsLeaveHashesUnchanged)
{
    NodePtr node = createViewer();
    NodePtr dot = createNode(QString::fromUtf8(PLUGINID_NATRON_DOT));
    ASSERT_TRUE(bool(node) && bool(dot));
    connectNodes(dot, node, 0, true);

    const U64 viewerHash = node->getHashValue();
    const U64 dotHash = dot->getHashValue();

    knobOf<KnobBool>(node, kViewerParamEnableGain)->setValue(true);
    knobOf<KnobDouble>(node, kViewerParamGain)->setValue(1.5);
    knobOf<KnobBool>(node, kViewerParamEnableGamma)->setValue(true);
    knobOf<KnobDouble>(node, kViewerParamGamma)->setValue(0.5);
    knobOf<KnobBool>(node, kViewerParamCheckerboard)->setValue(true);
    viewerOf(node)->setDisplayTransform("Some Display", "Some View", "Some Look");
    knobOf<KnobChoice>(node, kViewerParamDisplayChannels)->setValue(2);
    knobOf<KnobChoice>(node, kViewerParamOperation)->setValue(1);
    knobOf<KnobDouble>(node, kViewerParamWipeAmount)->setValue(0.25);
    knobOf<KnobDouble>(node, kViewerParamWipeAngle)->setValue(0.5);
    knobOf<KnobBool>(node, kViewerParamFullFrame)->setValue(true);
    knobOf<KnobBool>(node, kViewerParamEnableDownscale)->setValue(true);
    knobOf<KnobBool>(node, kViewerParamEnableUserRoI)->setValue(true);
    knobOf<KnobBool>(node, kViewerParamClipToFormat)->setValue(false);
    knobOf<KnobDouble>(node, kViewerParamFps)->setValue(12.);
    knobOf<KnobInt>(node, kViewerParamMaxSamples)->setValue(64);
    knobOf<KnobBool>(node, kViewerParamRefinementPaused)->setValue(true);
    knobOf<KnobBool>(node, kViewerParamMapSiblingOverlays)->setValue(false);
    knobOf<KnobBool>(node, kViewerParamEnableRenderRegion)->setValue(true);

    EXPECT_EQ(viewerHash, node->getHashValue());
    EXPECT_EQ(dotHash, dot->getHashValue());
}

TEST_F(ViewerKnobsTest, RenderRequestedOnlyByProcessingKnobs)
{
    NodePtr node = createViewer();
    ASSERT_TRUE(bool(node));
    ViewerInstance* viewer = viewerOf(node);
    ASSERT_TRUE(viewer != 0);

    const unsigned int start = viewer->getKnobRenderRequestCount();

    knobOf<KnobBool>(node, kViewerParamEnableFps)->setValue(true);
    knobOf<KnobDouble>(node, kViewerParamFps)->setValue(12.);
    knobOf<KnobInt>(node, kViewerParamInPoint)->setValue(5);
    knobOf<KnobInt>(node, kViewerParamOutPoint)->setValue(50);
    knobOf<KnobBool>(node, kViewerParamCheckerboard)->setValue(true);
    knobOf<KnobChoice>(node, kViewerParamOperation)->setValue(2);
    knobOf<KnobDouble>(node, kViewerParamWipeCenter)->setValue(10.);
    knobOf<KnobDouble>(node, kViewerParamWipeAmount)->setValue(0.5);
    knobOf<KnobDouble>(node, kViewerParamWipeAngle)->setValue(1.);
    knobOf<KnobInt>(node, kViewerParamActiveView)->setValue(1);
    // The scene view's progressive render follows these itself.
    knobOf<KnobInt>(node, kViewerParamMaxSamples)->setValue(64);
    knobOf<KnobBool>(node, kViewerParamRefinementPaused)->setValue(true);
    // Overlays are drawn over the frame, so mapping them only redraws.
    knobOf<KnobBool>(node, kViewerParamMapSiblingOverlays)->setValue(false);
    // The render region edits the render settings node's knob, never the viewer's render.
    knobOf<KnobBool>(node, kViewerParamEnableRenderRegion)->setValue(true);
    EXPECT_EQ(start, viewer->getKnobRenderRequestCount());

    knobOf<KnobBool>(node, kViewerParamFullFrame)->setValue(true);
    EXPECT_EQ(start + 1, viewer->getKnobRenderRequestCount());
    knobOf<KnobBool>(node, kViewerParamEnableDownscale)->setValue(true);
    EXPECT_EQ(start + 2, viewer->getKnobRenderRequestCount());
    knobOf<KnobChoice>(node, kViewerParamDownscaleLevel)->setValue(3);
    EXPECT_EQ(start + 3, viewer->getKnobRenderRequestCount());
    knobOf<KnobBool>(node, kViewerParamEnableUserRoI)->setValue(true);
    EXPECT_EQ(start + 4, viewer->getKnobRenderRequestCount());
    knobOf<KnobDouble>(node, kViewerParamUserRoIBottomLeft)->setValue(10.);
    EXPECT_EQ(start + 5, viewer->getKnobRenderRequestCount());
    knobOf<KnobDouble>(node, kViewerParamUserRoISize)->setValue(100.);
    EXPECT_EQ(start + 6, viewer->getKnobRenderRequestCount());
    knobOf<KnobBool>(node, kViewerParamClipToFormat)->setValue(false);
    EXPECT_EQ(start + 7, viewer->getKnobRenderRequestCount());
}

// The viewer has a settings panel like any node, but outputs no image, so of the knobs every node
// gets it only takes the label.
TEST_F(ViewerKnobsTest, HasASettingsPanelWithALabelAndNoImageKnobs)
{
    NodePtr node = createViewer();
    ASSERT_TRUE(bool(node));
    EXPECT_TRUE(node->getEffectInstance()->getMakeSettingsPanel());
    EXPECT_TRUE(bool(knobOf<KnobString>(node, kUserLabelKnobName)));
    EXPECT_FALSE(bool(node->getKnobByName(kDisableNodeKnobName)));
    EXPECT_FALSE(bool(node->getKnobByName(kEnableLifeTimeNodeKnobName)));
    EXPECT_TRUE(bool(knobOf<KnobBool>(node, kViewerParamEnableFps)));
    EXPECT_TRUE(bool(knobOf<KnobDouble>(node, kViewerParamFps)));
}

// The scene view's progressive render: 0 samples is the render delegate's own count, and a new
// viewer refines.
TEST_F(ViewerKnobsTest, RefinementKnobsDefaultToTheDelegatesCountUnpaused)
{
    NodePtr node = createViewer();
    ASSERT_TRUE(bool(node));
    KnobIntPtr maxSamples = knobOf<KnobInt>(node, kViewerParamMaxSamples);
    KnobBoolPtr paused = knobOf<KnobBool>(node, kViewerParamRefinementPaused);
    ASSERT_TRUE(bool(maxSamples) && bool(paused));

    EXPECT_EQ(std::string("Max Samples"), maxSamples->getLabel());
    EXPECT_EQ(std::string("Refinement Paused"), paused->getLabel());
    EXPECT_EQ(0, maxSamples->getValue());
    EXPECT_EQ(0, maxSamples->getMinimum());
    EXPECT_FALSE(paused->getValue());
    EXPECT_FALSE(maxSamples->isAnimationEnabled());
    EXPECT_FALSE(paused->isAnimationEnabled());
}

// A new viewer maps sibling overlays through the input they share with the viewed node.
TEST_F(ViewerKnobsTest, MapSiblingOverlaysDefaultsOn)
{
    NodePtr node = createViewer();
    ASSERT_TRUE(bool(node));
    KnobBoolPtr mapSiblings = knobOf<KnobBool>(node, kViewerParamMapSiblingOverlays);
    ASSERT_TRUE(bool(mapSiblings));

    EXPECT_EQ(std::string("Map Sibling Overlays"), mapSiblings->getLabel());
    EXPECT_TRUE(mapSiblings->getValue());
    EXPECT_FALSE(mapSiblings->isAnimationEnabled());
}

TEST_F(ViewerKnobsTest, ConnectingAnInputSetsTheInputKnobs)
{
    NodePtr node = createViewer();
    NodePtr dot = createNode(QString::fromUtf8(PLUGINID_NATRON_DOT));
    ASSERT_TRUE(bool(node) && bool(dot));
    KnobIntPtr aInput = knobOf<KnobInt>(node, kViewerParamAInput);
    ASSERT_TRUE(bool(aInput));
    EXPECT_EQ(-1, aInput->getValue());

    connectNodes(dot, node, 0, true);
    EXPECT_EQ(0, aInput->getValue());
}

// Every knob comes back from project.yaml, and a layer, alpha channel or display the project
// lacks keeps its saved ID.
TEST_F(ViewerKnobsTest, ValuesSurviveSaveAndLoad)
{
    ProjectPtr project = getApp()->getProject();
    NodePtr node = createViewer();
    ASSERT_TRUE(bool(node));
    const std::string name = node->getScriptName();

    KnobLayerSelectPtr layer = knobOf<KnobLayerSelect>(node, kViewerParamLayer);
    KnobChannelSelectPtr alpha = knobOf<KnobChannelSelect>(node, kViewerParamAlphaChannel);
    ASSERT_TRUE(bool(layer) && bool(alpha));

    knobOf<KnobBool>(node, kViewerParamEnableGain)->setValue(true);
    knobOf<KnobDouble>(node, kViewerParamGain)->setValue(1.5);
    knobOf<KnobBool>(node, kViewerParamEnableGamma)->setValue(true);
    knobOf<KnobDouble>(node, kViewerParamGamma)->setValue(0.5);
    knobOf<KnobBool>(node, kViewerParamCheckerboard)->setValue(true);
    viewerOf(node)->setDisplayTransform("NoSuchDisplay", "NoSuchView", "NoSuchLook");
    knobOf<KnobChoice>(node, kViewerParamDisplayChannels)->setValue(3);
    knobOf<KnobChoice>(node, kViewerParamDisplayChannelsB)->setValue(4);
    layer->setLayer("NoSuchLayer");
    alpha->set("NoSuchLayer.A");
    knobOf<KnobInt>(node, kViewerParamBInput)->setValue(2);
    knobOf<KnobChoice>(node, kViewerParamOperation)->setValue(6);
    knobOf<KnobDouble>(node, kViewerParamWipeCenter)->setValue(10., ViewSpec::all(), 0);
    knobOf<KnobDouble>(node, kViewerParamWipeCenter)->setValue(20., ViewSpec::all(), 1);
    knobOf<KnobDouble>(node, kViewerParamWipeAmount)->setValue(0.25);
    knobOf<KnobDouble>(node, kViewerParamWipeAngle)->setValue(0.5);
    knobOf<KnobInt>(node, kViewerParamActiveView)->setValue(1);
    knobOf<KnobBool>(node, kViewerParamEnableFps)->setValue(true);
    knobOf<KnobDouble>(node, kViewerParamFps)->setValue(12.);
    knobOf<KnobInt>(node, kViewerParamInPoint)->setValue(5);
    knobOf<KnobInt>(node, kViewerParamOutPoint)->setValue(50);
    knobOf<KnobBool>(node, kViewerParamEnableUserRoI)->setValue(true);
    knobOf<KnobDouble>(node, kViewerParamUserRoIBottomLeft)->setValue(30., ViewSpec::all(), 1);
    knobOf<KnobDouble>(node, kViewerParamUserRoISize)->setValue(40., ViewSpec::all(), 0);
    knobOf<KnobBool>(node, kViewerParamClipToFormat)->setValue(false);
    knobOf<KnobBool>(node, kViewerParamFullFrame)->setValue(true);
    knobOf<KnobBool>(node, kViewerParamEnableDownscale)->setValue(true);
    knobOf<KnobChoice>(node, kViewerParamDownscaleLevel)->setValue(4);
    knobOf<KnobInt>(node, kViewerParamMaxSamples)->setValue(64);
    knobOf<KnobBool>(node, kViewerParamRefinementPaused)->setValue(true);
    knobOf<KnobBool>(node, kViewerParamMapSiblingOverlays)->setValue(false);

    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString dirPath = tmp.path() + QLatin1Char('/');
    const QString fileName = QString::fromUtf8("viewer-knobs.ntp");
    QString savedFilePath;
    ASSERT_TRUE(project->saveProject(dirPath, fileName, &savedFilePath));
    ASSERT_TRUE(QFile::exists(savedFilePath));

    project->reset(false, true);
    node.reset();
    layer.reset();
    alpha.reset();

    ASSERT_TRUE(project->loadProject(dirPath, fileName));
    NodePtr loaded = project->getNodeByName(name);
    ASSERT_TRUE(bool(loaded));
    ViewerInstance* viewer = viewerOf(loaded);
    ASSERT_TRUE(viewer != 0);

    EXPECT_TRUE(knobOf<KnobBool>(loaded, kViewerParamEnableGain)->getValue());
    EXPECT_DOUBLE_EQ(1.5, knobOf<KnobDouble>(loaded, kViewerParamGain)->getValue());
    EXPECT_DOUBLE_EQ(std::pow(2., 1.5), viewer->getGain());
    EXPECT_TRUE(knobOf<KnobBool>(loaded, kViewerParamEnableGamma)->getValue());
    EXPECT_DOUBLE_EQ(0.5, viewer->getGamma());
    EXPECT_TRUE(knobOf<KnobBool>(loaded, kViewerParamCheckerboard)->getValue());
    std::string loadedDisplay, loadedView, loadedLook;
    viewerOf(loaded)->getDisplayTransform(&loadedDisplay, &loadedView, &loadedLook);
    EXPECT_EQ(std::string("NoSuchDisplay"), loadedDisplay);
    EXPECT_EQ(std::string("NoSuchView"), loadedView);
    EXPECT_EQ(std::string("NoSuchLook"), loadedLook);
    EXPECT_EQ(eDisplayChannelsG, viewer->getChannels(0));
    EXPECT_EQ(eDisplayChannelsB, viewer->getChannels(1));

    KnobLayerSelectPtr loadedLayer = knobOf<KnobLayerSelect>(loaded, kViewerParamLayer);
    KnobChannelSelectPtr loadedAlpha = knobOf<KnobChannelSelect>(loaded, kViewerParamAlphaChannel);
    ASSERT_TRUE(bool(loadedLayer) && bool(loadedAlpha));
    EXPECT_EQ(std::string("NoSuchLayer"), loadedLayer->getLayer());
    EXPECT_EQ(std::string("NoSuchLayer.A"), loadedAlpha->get());
    // Rendering falls back to colour while the saved selection stays.
    EXPECT_TRUE(viewer->getActiveLayer().isColorLayer());

    EXPECT_EQ(2, knobOf<KnobInt>(loaded, kViewerParamBInput)->getValue());
    EXPECT_EQ(6, knobOf<KnobChoice>(loaded, kViewerParamOperation)->getValue());
    KnobDoublePtr wipeCenter = knobOf<KnobDouble>(loaded, kViewerParamWipeCenter);
    EXPECT_DOUBLE_EQ(10., wipeCenter->getValue(0));
    EXPECT_DOUBLE_EQ(20., wipeCenter->getValue(1));
    EXPECT_DOUBLE_EQ(0.25, knobOf<KnobDouble>(loaded, kViewerParamWipeAmount)->getValue());
    EXPECT_DOUBLE_EQ(0.5, knobOf<KnobDouble>(loaded, kViewerParamWipeAngle)->getValue());
    EXPECT_EQ(1, knobOf<KnobInt>(loaded, kViewerParamActiveView)->getValue());
    EXPECT_TRUE(knobOf<KnobBool>(loaded, kViewerParamEnableFps)->getValue());
    EXPECT_DOUBLE_EQ(12., knobOf<KnobDouble>(loaded, kViewerParamFps)->getValue());
    EXPECT_EQ(5, knobOf<KnobInt>(loaded, kViewerParamInPoint)->getValue());
    EXPECT_EQ(50, knobOf<KnobInt>(loaded, kViewerParamOutPoint)->getValue());
    EXPECT_TRUE(knobOf<KnobBool>(loaded, kViewerParamEnableUserRoI)->getValue());
    EXPECT_DOUBLE_EQ(30., knobOf<KnobDouble>(loaded, kViewerParamUserRoIBottomLeft)->getValue(1));
    EXPECT_DOUBLE_EQ(40., knobOf<KnobDouble>(loaded, kViewerParamUserRoISize)->getValue(0));
    EXPECT_FALSE(knobOf<KnobBool>(loaded, kViewerParamClipToFormat)->getValue());
    EXPECT_TRUE(viewer->isFullFrameProcessingEnabled());
    EXPECT_EQ(5u, viewer->getMipmapLevel());
    EXPECT_EQ(64, knobOf<KnobInt>(loaded, kViewerParamMaxSamples)->getValue());
    EXPECT_TRUE(knobOf<KnobBool>(loaded, kViewerParamRefinementPaused)->getValue());
    EXPECT_FALSE(knobOf<KnobBool>(loaded, kViewerParamMapSiblingOverlays)->getValue());
}

// A script run without the GUI that opens a project and saves it again keeps every viewer, its
// knobs and its input.
TEST_F(ViewerKnobsTest, ViewersSurviveALoadAndResaveWithoutTheGui)
{
    ASSERT_TRUE(appPTR->isBackground());
    ProjectPtr project = getApp()->getProject();
    NodePtr dot = createNode(QString::fromUtf8(PLUGINID_NATRON_DOT));
    NodePtr first = createViewer();
    NodePtr second = createViewer();
    ASSERT_TRUE(bool(dot) && bool(first) && bool(second));
    const std::string dotName = dot->getScriptName();
    const std::string firstName = first->getScriptName();
    const std::string secondName = second->getScriptName();
    ASSERT_NE(firstName, secondName);
    connectNodes(dot, first, 0, true);

    knobOf<KnobBool>(first, kViewerParamEnableFps)->setValue(true);
    knobOf<KnobDouble>(first, kViewerParamFps)->setValue(12.);
    knobOf<KnobBool>(first, kViewerParamEnableGain)->setValue(true);
    knobOf<KnobDouble>(first, kViewerParamGain)->setValue(1.5);
    knobOf<KnobDouble>(second, kViewerParamFps)->setValue(48.);
    knobOf<KnobBool>(second, kViewerParamCheckerboard)->setValue(true);
    knobOf<KnobInt>(second, kViewerParamInPoint)->setValue(7);

    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString dirPath = tmp.path() + QLatin1Char('/');
    const QString fileName = QString::fromUtf8("viewers-original.ntp");
    const QString resavedName = QString::fromUtf8("viewers-resaved.ntp");
    ASSERT_TRUE(project->saveProject(dirPath, fileName, 0));

    project->reset(false, true);
    dot.reset();
    first.reset();
    second.reset();

    ASSERT_TRUE(project->loadProject(dirPath, fileName));
    ASSERT_TRUE(bool(project->getNodeByName(firstName)));
    ASSERT_TRUE(bool(project->getNodeByName(secondName)));
    ASSERT_TRUE(project->saveProject(dirPath, resavedName, 0));

    project->reset(false, true);
    ASSERT_TRUE(project->loadProject(dirPath, resavedName));

    NodePtr loadedDot = project->getNodeByName(dotName);
    NodePtr loadedFirst = project->getNodeByName(firstName);
    NodePtr loadedSecond = project->getNodeByName(secondName);
    ASSERT_TRUE(bool(loadedDot));
    ASSERT_TRUE(bool(loadedFirst));
    ASSERT_TRUE(bool(loadedSecond));
    ASSERT_TRUE(viewerOf(loadedFirst) != 0);
    ASSERT_TRUE(viewerOf(loadedSecond) != 0);

    EXPECT_EQ(loadedDot, loadedFirst->getInput(0));
    EXPECT_EQ(0, knobOf<KnobInt>(loadedFirst, kViewerParamAInput)->getValue());
    EXPECT_FALSE(bool(loadedSecond->getInput(0)));

    EXPECT_TRUE(knobOf<KnobBool>(loadedFirst, kViewerParamEnableFps)->getValue());
    EXPECT_DOUBLE_EQ(12., knobOf<KnobDouble>(loadedFirst, kViewerParamFps)->getValue());
    EXPECT_TRUE(knobOf<KnobBool>(loadedFirst, kViewerParamEnableGain)->getValue());
    EXPECT_DOUBLE_EQ(1.5, knobOf<KnobDouble>(loadedFirst, kViewerParamGain)->getValue());
    EXPECT_FALSE(knobOf<KnobBool>(loadedFirst, kViewerParamCheckerboard)->getValue());

    EXPECT_DOUBLE_EQ(48., knobOf<KnobDouble>(loadedSecond, kViewerParamFps)->getValue());
    EXPECT_TRUE(knobOf<KnobBool>(loadedSecond, kViewerParamCheckerboard)->getValue());
    EXPECT_EQ(7, knobOf<KnobInt>(loadedSecond, kViewerParamInPoint)->getValue());
    EXPECT_FALSE(knobOf<KnobBool>(loadedSecond, kViewerParamEnableGain)->getValue());
}

TEST_F(ViewerKnobsTest, KnobEditsBatchedIntoOneRenderRequest)
{
    NodePtr node = createViewer();
    ASSERT_TRUE(bool(node));
    ViewerInstance* viewer = viewerOf(node);
    ASSERT_TRUE(viewer != 0);
    KnobDoublePtr bottomLeft = knobOf<KnobDouble>(node, kViewerParamUserRoIBottomLeft);
    KnobDoublePtr size = knobOf<KnobDouble>(node, kViewerParamUserRoISize);
    ASSERT_TRUE(bool(bottomLeft) && bool(size));

    const unsigned int start = viewer->getKnobRenderRequestCount();
    viewer->beginKnobEdits();
    bottomLeft->setValue(10., ViewSpec::all(), 0);
    bottomLeft->setValue(20., ViewSpec::all(), 1);
    viewer->beginKnobEdits();
    size->setValue(100., ViewSpec::all(), 0);
    size->setValue(200., ViewSpec::all(), 1);
    viewer->endKnobEdits();
    EXPECT_EQ(start, viewer->getKnobRenderRequestCount());
    viewer->endKnobEdits();
    EXPECT_EQ(start + 1, viewer->getKnobRenderRequestCount());

    viewer->beginKnobEdits();
    knobOf<KnobBool>(node, kViewerParamCheckerboard)->setValue(true);
    viewer->endKnobEdits();
    EXPECT_EQ(start + 1, viewer->getKnobRenderRequestCount());
}

TEST_F(ViewerKnobsTest, DesiredFpsStaysAboveZero)
{
    NodePtr node = createViewer();
    ASSERT_TRUE(bool(node));
    KnobDoublePtr fps = knobOf<KnobDouble>(node, kViewerParamFps);
    ASSERT_TRUE(bool(fps));
    EXPECT_GT(fps->getMinimum(), 0.);
    EXPECT_GE(fps->getValue(), fps->getMinimum());
}

// The inputs reconnect in index order during a load, and each connection moves the inspector's
// active inputs, so a saved input that reconnects late or not at all must still win.
TEST_F(ViewerKnobsTest, SavedInputsWinWhicheverOrderTheInputsReconnect)
{
    ProjectPtr project = getApp()->getProject();
    NodePtr node = createViewer();
    NodePtr dot0 = createNode(QString::fromUtf8(PLUGINID_NATRON_DOT));
    NodePtr dot1 = createNode(QString::fromUtf8(PLUGINID_NATRON_DOT));
    ASSERT_TRUE(bool(node) && bool(dot0) && bool(dot1));
    const std::string name = node->getScriptName();
    connectNodes(dot0, node, 0, true);
    connectNodes(dot1, node, 1, true);
    knobOf<KnobInt>(node, kViewerParamAInput)->setValue(1);
    knobOf<KnobInt>(node, kViewerParamBInput)->setValue(3);

    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString dirPath = tmp.path() + QLatin1Char('/');
    const QString fileName = QString::fromUtf8("viewer-inputs.ntp");
    ASSERT_TRUE(project->saveProject(dirPath, fileName, 0));

    project->reset(false, true);
    node.reset();
    dot0.reset();
    dot1.reset();

    ASSERT_TRUE(project->loadProject(dirPath, fileName));
    NodePtr loaded = project->getNodeByName(name);
    ASSERT_TRUE(bool(loaded));
    ViewerInstance* viewer = viewerOf(loaded);
    ASSERT_TRUE(viewer != 0);
    ASSERT_TRUE(bool(loaded->getInput(0)) && bool(loaded->getInput(1)));

    int active[2] = { -1, -1 };
    viewer->getActiveInputs(active[0], active[1]);
    EXPECT_EQ(1, knobOf<KnobInt>(loaded, kViewerParamAInput)->getValue());
    EXPECT_EQ(3, knobOf<KnobInt>(loaded, kViewerParamBInput)->getValue());
    EXPECT_EQ(1, active[0]);
    EXPECT_EQ(3, active[1]);
}

TEST_F(ViewerKnobsTest, LockedInputKnobsAreHiddenAndHoldNodeNames)
{
    NodePtr node = createViewer();
    NodePtr dot = createNode(QString::fromUtf8(PLUGINID_NATRON_DOT));
    ASSERT_TRUE(bool(node) && bool(dot));
    ViewerInstance* viewer = viewerOf(node);
    ASSERT_TRUE(viewer != 0);
    connectNodes(dot, node, 0, true);

    for (int i = 0; i < node->getNInputs(); ++i) {
        const std::string name = std::string(kViewerParamLockedInputPrefix) + std::to_string(i + 1);
        KnobStringPtr knob = knobOf<KnobString>(node, name.c_str());
        ASSERT_TRUE(bool(knob)) << name;
        EXPECT_TRUE(knob->getIsSecret()) << name;
        EXPECT_FALSE(knob->isAnimationEnabled()) << name;
        EXPECT_EQ("Locked Input " + std::to_string(i + 1), knob->getLabel());
        EXPECT_EQ(std::string(), viewer->getLockedInput(i));
    }

    const U64 viewerHash = node->getHashValue();
    const U64 dotHash = dot->getHashValue();
    const unsigned int renderRequests = viewer->getKnobRenderRequestCount();

    viewer->setLockedInput(2, "Blur1");
    EXPECT_EQ(std::string("Blur1"), viewer->getLockedInput(2));
    EXPECT_EQ(std::string("Blur1"), knobOf<KnobString>(node, "lockedInput3")->getValue());
    EXPECT_EQ(std::string(), viewer->getLockedInput(1));

    viewer->setLockedInput(-1, "Ignored");
    viewer->setLockedInput(node->getNInputs(), "Ignored");
    EXPECT_EQ(std::string(), viewer->getLockedInput(-1));
    EXPECT_EQ(std::string(), viewer->getLockedInput(node->getNInputs()));

    EXPECT_EQ(viewerHash, node->getHashValue());
    EXPECT_EQ(dotHash, dot->getHashValue());
    EXPECT_EQ(renderRequests, viewer->getKnobRenderRequestCount());
}

TEST_F(ViewerKnobsTest, LockedInputsSurviveSaveAndLoad)
{
    ProjectPtr project = getApp()->getProject();
    NodePtr node = createViewer();
    ASSERT_TRUE(bool(node));
    const std::string name = node->getScriptName();
    viewerOf(node)->setLockedInput(0, "Plate");
    viewerOf(node)->setLockedInput(9, "Grade2");

    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString dirPath = tmp.path() + QLatin1Char('/');
    const QString fileName = QString::fromUtf8("viewer-locks.ntp");
    ASSERT_TRUE(project->saveProject(dirPath, fileName, 0));

    project->reset(false, true);
    node.reset();

    ASSERT_TRUE(project->loadProject(dirPath, fileName));
    NodePtr loaded = project->getNodeByName(name);
    ASSERT_TRUE(bool(loaded));
    ViewerInstance* viewer = viewerOf(loaded);
    ASSERT_TRUE(viewer != 0);
    EXPECT_EQ(std::string("Plate"), viewer->getLockedInput(0));
    EXPECT_EQ(std::string("Grade2"), viewer->getLockedInput(9));
    EXPECT_EQ(std::string(), viewer->getLockedInput(1));
    EXPECT_EQ(std::string("Locked input 1 to Plate\nLocked input 10 to Grade2"),
              knobOf<KnobString>(loaded, kUserLabelKnobName)->getValue());
    EXPECT_TRUE(loaded->hasUserColor());

    viewer->setLockedInput(0, std::string());
    viewer->setLockedInput(9, std::string());
    EXPECT_EQ(std::string(), knobOf<KnobString>(loaded, kUserLabelKnobName)->getValue());
    EXPECT_FALSE(loaded->hasUserColor());
}

TEST_F(ViewerKnobsTest, LockLinesLeaveTheRestOfTheLabelAlone)
{
    NodePtr node = createViewer();
    ASSERT_TRUE(bool(node));
    ViewerInstance* viewer = viewerOf(node);
    ASSERT_TRUE(viewer != 0);
    KnobStringPtr label = knobOf<KnobString>(node, kUserLabelKnobName);
    ASSERT_TRUE(bool(label));

    label->setValue("Hero shot\nLocked input for review");
    viewer->setLockedInput(2, "Blur1");
    EXPECT_EQ(std::string("Hero shot\nLocked input for review\nLocked input 3 to Blur1"), label->getValue());
    viewer->setLockedInput(0, "Plate");
    EXPECT_EQ(std::string("Hero shot\nLocked input for review\nLocked input 1 to Plate\nLocked input 3 to Blur1"), label->getValue());
    viewer->setLockedInput(2, "Grade1");
    EXPECT_EQ(std::string("Hero shot\nLocked input for review\nLocked input 1 to Plate\nLocked input 3 to Grade1"), label->getValue());
    viewer->setLockedInput(0, std::string());
    viewer->setLockedInput(2, std::string());
    EXPECT_EQ(std::string("Hero shot\nLocked input for review"), label->getValue());

    const std::string richLabel = "<font size=\"6\" color=\"#000000\" face=\"Droid Sans\">Hero shot</font>";
    label->setValue(richLabel);
    viewer->setLockedInput(1, "Plate");
    EXPECT_EQ(std::string("<font size=\"6\" color=\"#000000\" face=\"Droid Sans\">Hero shot\nLocked input 2 to Plate</font>"), label->getValue());
    viewer->setLockedInput(1, std::string());
    EXPECT_EQ(richLabel, label->getValue());

    const std::string emptyRichLabel = "<font size=\"6\" color=\"#000000\" face=\"Droid Sans\"></font>";
    label->setValue(emptyRichLabel);
    viewer->setLockedInput(1, "Plate");
    EXPECT_EQ(std::string("<font size=\"6\" color=\"#000000\" face=\"Droid Sans\">Locked input 2 to Plate</font>"), label->getValue());
    viewer->setLockedInput(1, std::string());
    EXPECT_EQ(emptyRichLabel, label->getValue());
}

TEST_F(ViewerKnobsTest, OneNodeCanFeedSeveralInputs)
{
    ProjectPtr project = getApp()->getProject();
    NodePtr node = createViewer();
    NodePtr dot = createNode(QString::fromUtf8(PLUGINID_NATRON_DOT));
    ASSERT_TRUE(bool(node) && bool(dot));
    const std::string name = node->getScriptName();
    const std::string dotName = dot->getScriptName();
    ViewerInstance* viewer = viewerOf(node);
    ASSERT_TRUE(viewer != 0);

    connectNodes(dot, node, 0, true);
    connectNodes(dot, node, 2, true);
    EXPECT_EQ(dot, node->getInput(0));
    EXPECT_EQ(dot, node->getInput(2));

    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString dirPath = tmp.path() + QLatin1Char('/');
    const QString fileName = QString::fromUtf8("viewer-multi-pipe.ntp");
    ASSERT_TRUE(project->saveProject(dirPath, fileName, 0));

    project->reset(false, true);
    node.reset();
    dot.reset();

    ASSERT_TRUE(project->loadProject(dirPath, fileName));
    NodePtr loaded = project->getNodeByName(name);
    NodePtr loadedDot = project->getNodeByName(dotName);
    ASSERT_TRUE(bool(loaded) && bool(loadedDot));
    EXPECT_EQ(loadedDot, loaded->getInput(0));
    EXPECT_EQ(loadedDot, loaded->getInput(2));

    loadedDot->deactivate();
    EXPECT_FALSE(bool(loaded->getInput(0)));
    EXPECT_FALSE(bool(loaded->getInput(2)));
    loadedDot->activate();
    EXPECT_EQ(loadedDot, loaded->getInput(0));
    EXPECT_EQ(loadedDot, loaded->getInput(2));
}

namespace {

// Sets Preferences knobs for one test and puts their values back after it.
class PreferencesOverride {
public:
    ~PreferencesOverride()
    {
        for (auto it = _restores.rbegin(); it != _restores.rend(); ++it) {
            (*it)();
        }
    }

    template <class K, typename T>
    void set(const char* name,
             const T& value)
    {
        std::shared_ptr<K> knob = appPTR->getCurrentSettings()->getKnobByNameAndType<K>(name);
        ASSERT_TRUE(knob != nullptr) << name;
        const auto saved = knob->getValue();
        _restores.push_back([knob, saved]() { knob->setValue(saved); });
        knob->setValue(value);
    }

private:
    std::vector<std::function<void()>> _restores;
};

} // namespace

TEST_F(ViewerKnobsTest, PolygonBudgetKnobsStartFromThePreferences)
{
    PreferencesOverride preferences;
    preferences.set<KnobBool>("viewer3DPolygonBudget", false);
    preferences.set<KnobDouble>("viewer3DPolygonLimit", 1234567.);
    preferences.set<KnobBool>("viewer3DLoadBudget", true);
    preferences.set<KnobDouble>("viewer3DLoadLimit", 13800000000.);
    preferences.set<KnobBool>("viewer3DCountWholeScene", true);
    preferences.set<KnobDouble>("viewer3DCullDistance", 500.);
    preferences.set<KnobDouble>("viewer3DFractionDistance", 80.);
    preferences.set<KnobDouble>("viewer3DFractionPercent", 40.);
    preferences.set<KnobChoice>("viewer3DBudgetBoxes", int(ViewerInstance::eBudgetBoxesMarker));

    NodePtr node = createViewer();
    ASSERT_TRUE(bool(node));
    EXPECT_FALSE(knobOf<KnobBool>(node, kViewerParamPolygonBudget)->getValue());
    EXPECT_DOUBLE_EQ(1234567., knobOf<KnobDouble>(node, kViewerParamPolygonLimit)->getValue());
    EXPECT_TRUE(knobOf<KnobBool>(node, kViewerParamLoadBudget)->getValue());
    EXPECT_DOUBLE_EQ(13800000000., knobOf<KnobDouble>(node, kViewerParamLoadLimit)->getValue());
    EXPECT_TRUE(knobOf<KnobBool>(node, kViewerParamCountWholeScene)->getValue());
    EXPECT_DOUBLE_EQ(500., knobOf<KnobDouble>(node, kViewerParamCullDistance)->getValue());
    EXPECT_DOUBLE_EQ(80., knobOf<KnobDouble>(node, kViewerParamFractionDistance)->getValue());
    EXPECT_DOUBLE_EQ(40., knobOf<KnobDouble>(node, kViewerParamFractionPercent)->getValue());
    EXPECT_EQ(int(ViewerInstance::eBudgetBoxesMarker), knobOf<KnobChoice>(node, kViewerParamBudgetBoxes)->getValue());
}

TEST_F(ViewerKnobsTest, PolygonBudgetKnobsDefault)
{
    NodePtr node = createViewer();
    ASSERT_TRUE(bool(node));
    KnobBoolPtr budget = knobOf<KnobBool>(node, kViewerParamPolygonBudget);
    KnobDoublePtr limit = knobOf<KnobDouble>(node, kViewerParamPolygonLimit);
    KnobChoicePtr budgetBoxes = knobOf<KnobChoice>(node, kViewerParamBudgetBoxes);
    ASSERT_TRUE(budget != nullptr && limit != nullptr && budgetBoxes != nullptr);
    EXPECT_TRUE(budget->getDefaultValue(0));
    EXPECT_DOUBLE_EQ(20000000., limit->getDefaultValue(0));
    // Loading is not limited unless asked; its limit is ten times the draw limit.
    EXPECT_FALSE(knobOf<KnobBool>(node, kViewerParamLoadBudget)->getDefaultValue(0));
    EXPECT_DOUBLE_EQ(200000000., knobOf<KnobDouble>(node, kViewerParamLoadLimit)->getDefaultValue(0));
    EXPECT_FALSE(knobOf<KnobBool>(node, kViewerParamCountWholeScene)->getDefaultValue(0));
    EXPECT_DOUBLE_EQ(0., knobOf<KnobDouble>(node, kViewerParamCullDistance)->getDefaultValue(0));
    EXPECT_DOUBLE_EQ(0., knobOf<KnobDouble>(node, kViewerParamFractionDistance)->getDefaultValue(0));
    EXPECT_DOUBLE_EQ(25., knobOf<KnobDouble>(node, kViewerParamFractionPercent)->getDefaultValue(0));
    EXPECT_EQ(int(ViewerInstance::eBudgetBoxesBoxWire), budgetBoxes->getDefaultValue(0));
    EXPECT_EQ(std::string("Polygon Limit"), limit->getLabel());
    EXPECT_EQ(std::string("Budget Boxes"), budgetBoxes->getLabel());
}

// A loaded Viewer keeps its saved values whatever the Preferences say, and a second Viewer
// keeps its own.
TEST_F(ViewerKnobsTest, PolygonBudgetKnobsSurviveSaveAndLoad)
{
    ProjectPtr project = getApp()->getProject();
    NodePtr node = createViewer();
    NodePtr other = createViewer();
    ASSERT_TRUE(bool(node) && bool(other));
    const std::string name = node->getScriptName();
    const std::string otherName = other->getScriptName();

    knobOf<KnobDouble>(node, kViewerParamPolygonLimit)->setValue(4321.);
    knobOf<KnobDouble>(node, kViewerParamCullDistance)->setValue(75.);
    knobOf<KnobChoice>(node, kViewerParamBudgetBoxes)->setValue(int(ViewerInstance::eBudgetBoxesBoxShaded));
    EXPECT_DOUBLE_EQ(20000000., knobOf<KnobDouble>(other, kViewerParamPolygonLimit)->getValue());
    EXPECT_DOUBLE_EQ(0., knobOf<KnobDouble>(other, kViewerParamCullDistance)->getValue());

    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString dirPath = tmp.path() + QLatin1Char('/');
    const QString fileName = QString::fromUtf8("viewer-budget.ntp");
    ASSERT_TRUE(project->saveProject(dirPath, fileName, 0));

    project->reset(false, true);
    node.reset();
    other.reset();

    PreferencesOverride preferences;
    preferences.set<KnobDouble>("viewer3DPolygonLimit", 99.);
    preferences.set<KnobDouble>("viewer3DCullDistance", 3.);

    ASSERT_TRUE(project->loadProject(dirPath, fileName));
    NodePtr loaded = project->getNodeByName(name);
    NodePtr loadedOther = project->getNodeByName(otherName);
    ASSERT_TRUE(bool(loaded) && bool(loadedOther));
    EXPECT_DOUBLE_EQ(4321., knobOf<KnobDouble>(loaded, kViewerParamPolygonLimit)->getValue());
    EXPECT_DOUBLE_EQ(75., knobOf<KnobDouble>(loaded, kViewerParamCullDistance)->getValue());
    EXPECT_EQ(int(ViewerInstance::eBudgetBoxesBoxShaded), knobOf<KnobChoice>(loaded, kViewerParamBudgetBoxes)->getValue());
    EXPECT_DOUBLE_EQ(20000000., knobOf<KnobDouble>(loadedOther, kViewerParamPolygonLimit)->getValue());
    EXPECT_DOUBLE_EQ(0., knobOf<KnobDouble>(loadedOther, kViewerParamCullDistance)->getValue());
}

TEST_F(ViewerKnobsTest, EnableRenderRegionDefaultsOffAndSurvivesSaveAndLoad)
{
    ProjectPtr project = getApp()->getProject();
    NodePtr node = createViewer();
    NodePtr other = createViewer();
    ASSERT_TRUE(bool(node) && bool(other));
    const std::string name = node->getScriptName();
    const std::string otherName = other->getScriptName();
    KnobBoolPtr enable = knobOf<KnobBool>(node, kViewerParamEnableRenderRegion);
    ASSERT_TRUE(bool(enable));

    EXPECT_EQ(std::string("Enable Render Region"), enable->getLabel());
    EXPECT_FALSE(enable->getValue());
    EXPECT_FALSE(enable->isAnimationEnabled());

    enable->setValue(true);

    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString dirPath = tmp.path() + QLatin1Char('/');
    const QString fileName = QString::fromUtf8("viewer-render-region.ntp");
    ASSERT_TRUE(project->saveProject(dirPath, fileName, 0));

    project->reset(false, true);
    node.reset();
    other.reset();
    enable.reset();

    ASSERT_TRUE(project->loadProject(dirPath, fileName));
    NodePtr loaded = project->getNodeByName(name);
    NodePtr loadedOther = project->getNodeByName(otherName);
    ASSERT_TRUE(bool(loaded) && bool(loadedOther));
    EXPECT_TRUE(knobOf<KnobBool>(loaded, kViewerParamEnableRenderRegion)->getValue());
    EXPECT_FALSE(knobOf<KnobBool>(loadedOther, kViewerParamEnableRenderRegion)->getValue());
}

TEST_F(ViewerKnobsTest, PlateKnobsAndSourceOverride)
{
    NodePtr node = createViewer();
    NodePtr dot0 = createNode(QString::fromUtf8(PLUGINID_NATRON_DOT));
    NodePtr dot1 = createNode(QString::fromUtf8(PLUGINID_NATRON_DOT));
    NodePtr owner = createNode(QString::fromUtf8(PLUGINID_NATRON_DOT));
    ASSERT_TRUE(bool(node) && bool(dot0) && bool(dot1) && bool(owner));
    ViewerInstance* viewer = viewerOf(node);
    ASSERT_TRUE(viewer != 0);
    connectNodes(dot0, node, 0, true);
    connectNodes(dot1, node, 2, true);

    KnobBoolPtr enabled = knobOf<KnobBool>(node, kViewerParamPlateEnabled);
    KnobChoicePtr input = knobOf<KnobChoice>(node, kViewerParamPlateInput);
    KnobDoublePtr opacity = knobOf<KnobDouble>(node, kViewerParamPlateOpacity);
    ASSERT_TRUE(bool(enabled) && bool(input) && bool(opacity));
    EXPECT_EQ(std::string("Plate Enabled"), enabled->getLabel());
    EXPECT_EQ(std::string("Plate Input"), input->getLabel());
    EXPECT_EQ(std::string("Plate Opacity"), opacity->getLabel());
    EXPECT_FALSE(enabled->getValue());
    EXPECT_EQ(0, input->getValue());
    EXPECT_EQ(node->getNInputs(), input->getNumEntries());
    EXPECT_DOUBLE_EQ(1., opacity->getValue());
    EXPECT_DOUBLE_EQ(1., viewer->getPlateOpacity());

    int changes = 0;
    QObject::connect(viewer, &ViewerInstance::plateChanged, [&changes]() { ++changes; });

    EXPECT_FALSE(bool(viewer->getPlateSourceNode()));
    enabled->setValue(true);
    EXPECT_TRUE(viewer->getPlateSourceNode() == dot0);
    input->setValue(2);
    EXPECT_TRUE(viewer->getPlateSourceNode() == dot1);
    input->setValue(1);
    EXPECT_FALSE(bool(viewer->getPlateSourceNode()));
    EXPECT_GE(changes, 3);
    // An opacity change needs no new plate image.
    int opacityChanges = 0;
    QObject::connect(viewer, &ViewerInstance::plateOpacityChanged, [&opacityChanges]() { ++opacityChanges; });
    opacity->setValue(0.25);
    EXPECT_DOUBLE_EQ(0.25, viewer->getPlateOpacity());
    EXPECT_GE(opacityChanges, 1);

    // The override wins over the knobs, even with Plate Enabled off.
    enabled->setValue(false);
    changes = 0;
    int overrideChanges = 0;
    QObject::connect(viewer, &ViewerInstance::plateOverrideChanged, [&overrideChanges]() { ++overrideChanges; });
    viewer->setPlateSourceOverride(owner, dot1);
    EXPECT_EQ(1, changes);
    EXPECT_EQ(1, overrideChanges);
    EXPECT_TRUE(viewer->getPlateOverrideOwner() == owner);
    EXPECT_TRUE(viewer->getPlateSourceNode() == dot1);

    // Another owner's clear leaves it.
    viewer->clearPlateSourceOverride(dot0);
    EXPECT_TRUE(viewer->getPlateSourceNode() == dot1);
    viewer->clearPlateSourceOverride(owner);
    EXPECT_FALSE(bool(viewer->getPlateOverrideOwner()));
    EXPECT_FALSE(bool(viewer->getPlateSourceNode()));

    // Closing the owner's panel ends it.
    viewer->setPlateSourceOverride(owner, dot0);
    EXPECT_TRUE(viewer->getPlateSourceNode() == dot0);
    owner->notifySettingsPanelClosed(false);
    EXPECT_TRUE(viewer->getPlateSourceNode() == dot0);
    owner->notifySettingsPanelClosed(true);
    EXPECT_FALSE(bool(viewer->getPlateOverrideOwner()));
    EXPECT_FALSE(bool(viewer->getPlateSourceNode()));

    // Deleting the source ends it.
    viewer->setPlateSourceOverride(owner, dot1);
    EXPECT_TRUE(viewer->getPlateSourceNode() == dot1);
    dot1->deactivate(NodesList(), true, false, true, false);
    EXPECT_FALSE(bool(viewer->getPlateOverrideOwner()));
    EXPECT_FALSE(bool(viewer->getPlateSourceNode()));

    // Deleting the owner ends it.
    viewer->setPlateSourceOverride(owner, dot0);
    EXPECT_TRUE(viewer->getPlateOverrideOwner() == owner);
    owner->deactivate(NodesList(), true, false, true, false);
    EXPECT_FALSE(bool(viewer->getPlateOverrideOwner()));
    EXPECT_FALSE(bool(viewer->getPlateSourceNode()));
}
