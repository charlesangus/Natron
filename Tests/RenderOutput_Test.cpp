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

#include <cstdint>
#include <cstring>
#include <fstream>
#include <set>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include <QFile>
#include <QString>
#include <QTemporaryDir>

#include "BaseTest.h"
#include "DataKindTestEffect.h"
#include "ImageFileTestUtils.h"

#include "Engine/AppInstance.h"
#include "Engine/AppManager.h"
#include "Engine/EffectInstance.h"
#include "Engine/Format.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/NodeGroup.h"
#include "Engine/Nodes/IO/OiioWriteSupport.h"
#include "Engine/Nodes/IO/RenderOutput.h"
#include "Engine/OutputEffectInstance.h"
#include "Engine/Photo/RenderOutputAttach.h"
#include "Engine/Plugin.h"
#include "Engine/Project.h"
#include "Engine/ViewIdx.h"

NATRON_NAMESPACE_USING

namespace {
KnobChoice*
choiceKnob(const NodePtr& node,
           const char* name)
{
    return dynamic_cast<KnobChoice*>(node->getKnobByName(name).get());
}

bool
isEnabled(const NodePtr& node,
          const char* name)
{
    KnobIPtr knob = node->getKnobByName(name);

    return knob && knob->isEnabled(0);
}
} // namespace

TEST_F(BaseTest, RenderOutputIsRegisteredAndInstantiable)
{
    Plugin* p = appPTR->getPluginBinary(QString::fromUtf8(PLUGINID_NATRON_RENDEROUTPUT), -1, -1, false);

    ASSERT_TRUE(p != NULL);

    NodePtr node = createNode(QString::fromUtf8(PLUGINID_NATRON_RENDEROUTPUT));

    ASSERT_TRUE(bool(node));
    EXPECT_EQ(std::string(PLUGINID_NATRON_RENDEROUTPUT), node->getPluginID());
}

TEST_F(BaseTest, RenderOutputKnobDefaults)
{
    NodePtr node = createNode(QString::fromUtf8(PLUGINID_NATRON_RENDEROUTPUT));
    ASSERT_TRUE(bool(node));

    KnobString* purpose = dynamic_cast<KnobString*>(node->getKnobByName(kRenderOutputParamPurpose).get());
    KnobBool* use = dynamic_cast<KnobBool*>(node->getKnobByName(kRenderOutputParamUseOutputSettings).get());
    KnobChoice* resize = choiceKnob(node, kRenderOutputParamResize);
    KnobChoice* fileType = choiceKnob(node, kRenderOutputParamFileType);
    KnobChoice* bitDepth = choiceKnob(node, kRenderOutputParamBitDepth);
    KnobString* fileNameTemplate = dynamic_cast<KnobString*>(node->getKnobByName(kRenderOutputParamFileNameTemplate).get());

    ASSERT_TRUE(purpose != NULL);
    ASSERT_TRUE(use != NULL);
    ASSERT_TRUE(resize != NULL);
    ASSERT_TRUE(fileType != NULL);
    ASSERT_TRUE(bitDepth != NULL);
    ASSERT_TRUE(fileNameTemplate != NULL);
    ASSERT_TRUE(node->getKnobByName(kRenderOutputParamResizeValue) != NULL);
    ASSERT_TRUE(node->getKnobByName(kRenderOutputParamQuality) != NULL);
    ASSERT_TRUE(node->getKnobByName(kRenderOutputParamOutputColourspace) != NULL);

    EXPECT_EQ(std::string(), purpose->getValue());
    EXPECT_FALSE(use->getValue());
    EXPECT_EQ(std::string(kRenderOutputResizeNone), resize->getActiveEntry().id);
    EXPECT_EQ(std::string("auto"), bitDepth->getActiveEntry().id);
    EXPECT_EQ(std::string(kRenderOutputDefaultFileNameTemplate), fileNameTemplate->getValue());

    const std::vector<std::string>& extensions = OiioWriteSupport::writableExtensions();
    ASSERT_FALSE(extensions.empty());
    const std::vector<ChoiceOption> entries = fileType->getEntries_mt_safe();
    ASSERT_EQ(extensions.size(), entries.size());
    for (std::size_t i = 0; i < extensions.size(); ++i) {
        EXPECT_EQ(extensions[i], entries[i].id);
    }
}

TEST_F(BaseTest, RenderOutputSettingsFollowUseOutputSettings)
{
    NodePtr node = createNode(QString::fromUtf8(PLUGINID_NATRON_RENDEROUTPUT));
    ASSERT_TRUE(bool(node));

    KnobBool* use = dynamic_cast<KnobBool*>(node->getKnobByName(kRenderOutputParamUseOutputSettings).get());
    KnobChoice* resize = choiceKnob(node, kRenderOutputParamResize);
    ASSERT_TRUE(use != NULL);
    ASSERT_TRUE(resize != NULL);

    static const char* const kSettings[] = {
        kRenderOutputParamFileType, kRenderOutputParamResize, kRenderOutputParamOutputColourspace,
        kRenderOutputParamBitDepth, kRenderOutputParamQuality, kRenderOutputParamFileNameTemplate
    };
    for (std::size_t i = 0; i < sizeof(kSettings) / sizeof(kSettings[0]); ++i) {
        EXPECT_FALSE(isEnabled(node, kSettings[i])) << kSettings[i];
    }
    EXPECT_FALSE(isEnabled(node, kRenderOutputParamResizeValue));

    use->setValue(true);
    for (std::size_t i = 0; i < sizeof(kSettings) / sizeof(kSettings[0]); ++i) {
        EXPECT_TRUE(isEnabled(node, kSettings[i])) << kSettings[i];
    }
    EXPECT_FALSE(isEnabled(node, kRenderOutputParamResizeValue));

    resize->setValueFromID(kRenderOutputResizeLongEdge, 0);
    EXPECT_TRUE(isEnabled(node, kRenderOutputParamResizeValue));

    use->setValue(false);
    EXPECT_FALSE(isEnabled(node, kRenderOutputParamFileType));
    EXPECT_FALSE(isEnabled(node, kRenderOutputParamResizeValue));
}

TEST_F(BaseTest, RenderOutputShowsPurposeInSublabel)
{
    NodePtr node = createNode(QString::fromUtf8(PLUGINID_NATRON_RENDEROUTPUT));
    ASSERT_TRUE(bool(node));

    KnobString* purpose = dynamic_cast<KnobString*>(node->getKnobByName(kRenderOutputParamPurpose).get());
    ASSERT_TRUE(purpose != NULL);
    purpose->setValue("web");

    NativeEffectBase* effect = dynamic_cast<NativeEffectBase*>(node->getEffectInstance().get());
    ASSERT_TRUE(effect != NULL);
    EXPECT_EQ(std::string("web"), effect->getSublabel());
}

TEST_F(BaseTest, RenderOutputPassesPixelsThrough)
{
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());

    const std::string directPath = (tmp.path() + QLatin1String("/direct.exr")).toStdString();
    const std::string throughPath = (tmp.path() + QLatin1String("/through.exr")).toStdString();

    Format f(0, 0, 16, 16, "renderOutputRenderFormat", 1.);
    getApp()->getProject()->setOrAddProjectFormat(f);

    for (int pass = 0; pass < 2; ++pass) {
        const std::string& path = pass == 0 ? directPath : throughPath;
        NodePtr generator = createNode(_generatorPluginID);
        NodePtr marker = pass == 0 ? NodePtr() : createNode(QString::fromUtf8(PLUGINID_NATRON_RENDEROUTPUT));
        NodePtr writer = createNativeWriter(path);
        ASSERT_TRUE(generator && writer);
        ASSERT_TRUE(pass == 0 || bool(marker));

        KnobChoice* bitDepth = choiceKnob(writer, "bitDepth");
        ASSERT_TRUE(bitDepth != NULL);
        bitDepth->setValueFromID("32f", 0);
        KnobChoice* compression = choiceKnob(writer, "compression");
        ASSERT_TRUE(compression != NULL);
        compression->setValueFromID("none", 0);

        writer->setOutputFilesForWriter(path);
        if (marker) {
            connectNodes(generator, marker, 0, true);
            connectNodes(marker, writer, 0, true);
        } else {
            connectNodes(generator, writer, 0, true);
        }

        OutputEffectInstance* writerEffect = dynamic_cast<OutputEffectInstance*>(writer->getEffectInstance().get());
        ASSERT_TRUE(writerEffect != NULL);

        std::list<AppInstance::RenderWork> works;
        works.push_back(AppInstance::RenderWork(writerEffect, 1, 1, 1, false));
        getApp()->startWritersRendering(eRenderModeBlocking, works);
    }

    ASSERT_TRUE(QFile::exists(QString::fromStdString(directPath)));
    ASSERT_TRUE(QFile::exists(QString::fromStdString(throughPath)));

    static const char* const kChannels[] = { "R", "G", "B", "A" };
    for (size_t c = 0; c < sizeof(kChannels) / sizeof(kChannels[0]); ++c) {
        std::vector<float> direct, through;
        int directWidth = 0, directHeight = 0, throughWidth = 0, throughHeight = 0;
        std::string error;

        ASSERT_TRUE(readExrChannel(directPath, kChannels[c], &direct, &directWidth, &directHeight, &error)) << error;
        ASSERT_TRUE(readExrChannel(throughPath, kChannels[c], &through, &throughWidth, &throughHeight, &error)) << error;

        ASSERT_EQ(directWidth, throughWidth);
        ASSERT_EQ(directHeight, throughHeight);
        ASSERT_EQ(direct.size(), through.size());
        for (size_t i = 0; i < direct.size(); ++i) {
            EXPECT_EQ(direct[i], through[i]) << "channel " << kChannels[c] << " pixel " << i << " differs";
        }
        if (std::string(kChannels[c]) == "R") {
            std::set<float> distinctValues(direct.begin(), direct.end());
            EXPECT_GT(distinctValues.size(), (size_t)1) << "generator produced a uniform image; this test would pass vacuously";
        }
    }

    QFile::remove(QString::fromStdString(directPath));
    QFile::remove(QString::fromStdString(throughPath));
}

namespace {
bool
markOutput(const NodePtr& output,
           const NodePtr& source,
           const std::string& purpose)
{
    KnobString* knob = dynamic_cast<KnobString*>(output->getKnobByName(kRenderOutputParamPurpose).get());
    if (!knob) {
        return false;
    }
    knob->setValue(purpose);

    return NodeCollection::connectNodes(0, source, output);
}

void
renderWriters(const AppInstancePtr& app,
              const std::vector<NodePtr>& writers)
{
    std::list<AppInstance::RenderWork> works;
    for (std::size_t i = 0; i < writers.size(); ++i) {
        OutputEffectInstance* effect = dynamic_cast<OutputEffectInstance*>(writers[i]->getEffectInstance().get());
        ASSERT_TRUE(effect != NULL);
        works.push_back(AppInstance::RenderWork(effect, 1, 1, 1, false));
    }
    app->startWritersRendering(eRenderModeBlocking, works);
}
} // namespace

TEST_F(BaseTest, RenderOutputAttachWritesEachPurposeWithItsSettings)
{
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const std::string folder = tmp.path().toStdString();

    Format f(0, 0, 400, 200, "renderOutputAttachFormat", 1.);
    getApp()->getProject()->setOrAddProjectFormat(f);

    NodePtr generator = createNode(_generatorPluginID);
    ASSERT_TRUE(bool(generator));

    NodePtr web = createNode(QString::fromUtf8(PLUGINID_NATRON_RENDEROUTPUT));
    NodePtr print = createNode(QString::fromUtf8(PLUGINID_NATRON_RENDEROUTPUT));
    ASSERT_TRUE(web && print);
    ASSERT_TRUE(markOutput(web, generator, "web"));
    ASSERT_TRUE(markOutput(print, generator, "print"));

    dynamic_cast<KnobBool*>(web->getKnobByName(kRenderOutputParamUseOutputSettings).get())->setValue(true);
    choiceKnob(web, kRenderOutputParamFileType)->setValueFromID("jpg", 0);
    choiceKnob(web, kRenderOutputParamResize)->setValueFromID(kRenderOutputResizeLongEdge, 0);
    dynamic_cast<KnobInt*>(web->getKnobByName(kRenderOutputParamResizeValue).get())->setValue(200);

    // The print output takes everything from the caller.
    RenderOutputOverrides overrides;
    overrides.folder = folder;
    overrides.stem = "photo";
    overrides.fileType = std::string("tif");
    overrides.bitDepth = std::string("16i");

    {
        RenderOutputAttachResult both = attachOutputs(getApp()->getProject(), std::vector<std::string>(), overrides);
        ASSERT_TRUE(both.ok()) << both.error;
        ASSERT_EQ((std::size_t)2, both.writers.size());
        renderWriters(getApp(), both.writers);
    }

    ImageFileInfo webInfo, printInfo;
    std::string error;
    ASSERT_TRUE(readImageFileInfo(folder + "/photo_web.jpg", &webInfo, &error)) << error;
    ASSERT_TRUE(readImageFileInfo(folder + "/photo_print.tif", &printInfo, &error)) << error;
    EXPECT_EQ(std::string("jpeg"), webInfo.format);
    EXPECT_EQ(200, webInfo.width);
    EXPECT_EQ(100, webInfo.height);
    EXPECT_EQ(8, webInfo.bitsPerSample);
    EXPECT_EQ(std::string("tiff"), printInfo.format);
    EXPECT_EQ(400, printInfo.width);
    EXPECT_EQ(200, printInfo.height);
    EXPECT_EQ(16, printInfo.bitsPerSample);
}

TEST_F(BaseTest, RenderOutputAttachRendersOnlyTheRequestedPurpose)
{
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());

    Format f(0, 0, 64, 32, "renderOutputAttachOnlyFormat", 1.);
    getApp()->getProject()->setOrAddProjectFormat(f);

    NodePtr generator = createNode(_generatorPluginID);
    ASSERT_TRUE(bool(generator));
    NodePtr web = createNode(QString::fromUtf8(PLUGINID_NATRON_RENDEROUTPUT));
    NodePtr print = createNode(QString::fromUtf8(PLUGINID_NATRON_RENDEROUTPUT));
    ASSERT_TRUE(web && print);
    ASSERT_TRUE(markOutput(web, generator, "web"));
    ASSERT_TRUE(markOutput(print, generator, "print"));

    RenderOutputOverrides overrides;
    overrides.folder = tmp.path().toStdString();
    overrides.stem = "photo";
    overrides.fileType = std::string("png");

    RenderOutputAttachResult only = attachOutputs(getApp()->getProject(), std::vector<std::string>(1, "web"), overrides);
    ASSERT_TRUE(only.ok()) << only.error;
    ASSERT_EQ((std::size_t)1, only.writers.size());
    renderWriters(getApp(), only.writers);

    EXPECT_TRUE(QFile::exists(tmp.path() + QLatin1String("/photo_web.png")));
    EXPECT_FALSE(QFile::exists(tmp.path() + QLatin1String("/photo_print.png")));
}

TEST_F(BaseTest, RenderOutputAttachDisambiguatesSamePurposeAndReportsNoMatch)
{
    NodePtr generator = createNode(_generatorPluginID);
    ASSERT_TRUE(bool(generator));
    NodePtr a = createNode(QString::fromUtf8(PLUGINID_NATRON_RENDEROUTPUT));
    NodePtr b = createNode(QString::fromUtf8(PLUGINID_NATRON_RENDEROUTPUT));
    ASSERT_TRUE(a && b);
    ASSERT_TRUE(markOutput(a, generator, "web"));
    ASSERT_TRUE(markOutput(b, generator, "web"));

    RenderOutputOverrides overrides;
    overrides.folder = "/tmp/renderOutputAttachNames";
    overrides.stem = "photo";

    RenderOutputAttachResult same = attachOutputs(getApp()->getProject(), std::vector<std::string>(1, "web"), overrides);
    ASSERT_TRUE(same.ok()) << same.error;
    ASSERT_EQ((std::size_t)2, same.files.size());
    EXPECT_NE(same.files[0], same.files[1]);

    RenderOutputAttachResult none = attachOutputs(getApp()->getProject(), std::vector<std::string>(1, "client"), overrides);
    EXPECT_FALSE(none.ok());
    EXPECT_FALSE(none.error.empty());
    EXPECT_TRUE(none.writers.empty());
}
