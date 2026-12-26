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

#include "RenderOutput.h"

#include <algorithm>
#include <optional>
#include <string>
#include <vector>

#include "Engine/ChoiceOption.h"
#include "Engine/KnobTypes.h"
#include "Engine/Nodes/IO/NativeWrite.h"
#include "Engine/Nodes/IO/OiioWriteSupport.h"

NATRON_NAMESPACE_ENTER

namespace {
const char*
dataTypeLabel(OiioWriteSupport::DataType type)
{
    switch (type) {
    case OiioWriteSupport::DataType::UInt8:
        return "8 bits integer";
    case OiioWriteSupport::DataType::UInt10:
        return "10 bits integer";
    case OiioWriteSupport::DataType::UInt12:
        return "12 bits integer";
    case OiioWriteSupport::DataType::UInt16:
        return "16 bits integer";
    case OiioWriteSupport::DataType::Half:
        return "16 bits floating point";
    case OiioWriteSupport::DataType::UInt32:
        return "32 bits integer";
    case OiioWriteSupport::DataType::Float:
        return "32 bits floating point";
    case OiioWriteSupport::DataType::UInt64:
        return "64 bits integer";
    case OiioWriteSupport::DataType::Double:
        return "64 bits floating point";
    }

    return "";
}

void
setUsable(const KnobIPtr& knob,
          bool usable)
{
    if (knob) {
        knob->setAllDimensionsEnabled(usable);
    }
}
} // anonymous namespace

void
RenderOutput::initializeKnobs()
{
    KnobPagePtr page = createKnob<KnobPage>(tr("Controls"));

    KnobStringPtr purpose = createKnob<KnobString>(tr("Purpose"));
    purpose->setName(kRenderOutputParamPurpose);
    purpose->setHintToolTip(tr("What this output is for, such as web, print or client. Outputs with the same purpose are rendered together, and the purpose is shown on the node."));
    purpose->setAnimationEnabled(false);
    purpose->setEvaluateOnChange(false);
    page->addKnob(purpose);
    _purpose = purpose;

    KnobBoolPtr useOutputSettings = createKnob<KnobBool>(tr("Use Output Settings"));
    useOutputSettings->setName(kRenderOutputParamUseOutputSettings);
    useOutputSettings->setHintToolTip(tr("Set the file written for this output here. A setting here applies only where whatever renders this output (such as a preset) leaves it unset; a setting that renders sets wins. A setting left at its neutral value (Resize None, Bit Depth Auto, Output Colourspace Project default) is unset, and the Write's own behaviour applies when nothing sets it. When off, every setting comes from whatever renders it."));
    useOutputSettings->setDefaultValue(false);
    useOutputSettings->setAnimationEnabled(false);
    useOutputSettings->setEvaluateOnChange(false);
    page->addKnob(useOutputSettings);
    _useOutputSettings = useOutputSettings;

    KnobChoicePtr fileType = createKnob<KnobChoice>(tr("File Type"));
    fileType->setName(kRenderOutputParamFileType);
    fileType->setHintToolTip(tr("The file format to write, by file extension. The list is the formats the Write node can write."));
    {
        const std::vector<std::string>& extensions = OiioWriteSupport::writableExtensions();
        std::vector<ChoiceOption> options;
        options.reserve(extensions.size());
        for (std::size_t i = 0; i < extensions.size(); ++i) {
            options.push_back(ChoiceOption(extensions[i]));
        }
        fileType->populateChoices(options);
        const std::vector<std::string>::const_iterator jpg = std::find(extensions.begin(), extensions.end(), "jpg");
        fileType->setDefaultValue(jpg == extensions.end() ? 0 : (int)(jpg - extensions.begin()));
    }
    fileType->setAnimationEnabled(false);
    fileType->setEvaluateOnChange(false);
    page->addKnob(fileType);
    _fileType = fileType;

    KnobChoicePtr resize = createKnob<KnobChoice>(tr("Resize"));
    resize->setName(kRenderOutputParamResize);
    resize->setHintToolTip(tr("How the image is scaled before it is written, by the Resize Value."));
    {
        std::vector<ChoiceOption> options;
        options.push_back(ChoiceOption(kRenderOutputResizeNone, tr("None").toStdString(), tr("Keep the image size, unless whatever renders this output sets a resize.").toStdString()));
        options.push_back(ChoiceOption(kRenderOutputResizeLongEdge, tr("Long Edge").toStdString(), tr("Scale so the longer side is Resize Value pixels.").toStdString()));
        options.push_back(ChoiceOption(kRenderOutputResizeShortEdge, tr("Short Edge").toStdString(), tr("Scale so the shorter side is Resize Value pixels.").toStdString()));
        options.push_back(ChoiceOption(kRenderOutputResizeWidth, tr("Width").toStdString(), tr("Scale so the width is Resize Value pixels.").toStdString()));
        options.push_back(ChoiceOption(kRenderOutputResizeHeight, tr("Height").toStdString(), tr("Scale so the height is Resize Value pixels.").toStdString()));
        options.push_back(ChoiceOption(kRenderOutputResizePercent, tr("Percent").toStdString(), tr("Scale to Resize Value percent of the image size.").toStdString()));
        resize->populateChoices(options);
    }
    resize->setDefaultValue(0);
    resize->setAnimationEnabled(false);
    resize->setEvaluateOnChange(false);
    page->addKnob(resize);
    _resize = resize;

    KnobIntPtr resizeValue = createKnob<KnobInt>(tr("Resize Value"));
    resizeValue->setName(kRenderOutputParamResizeValue);
    resizeValue->setHintToolTip(tr("The size in pixels for the edge, width or height chosen by Resize, or the percentage for Percent."));
    resizeValue->setMinimum(1);
    resizeValue->setDisplayMinimum(1);
    resizeValue->setDisplayMaximum(8192);
    resizeValue->setDefaultValue(2048);
    resizeValue->setAnimationEnabled(false);
    resizeValue->setEvaluateOnChange(false);
    page->addKnob(resizeValue);
    _resizeValue = resizeValue;

    OcioSpaceKnobs::Description outputSpace;
    outputSpace.name = kRenderOutputParamOutputColourspace;
    outputSpace.label = tr("Output Colourspace");
    outputSpace.hint = tr("The OpenColorIO colourspace of the file. Project default is unset: the colourspace whatever renders this output sets, else the file's own rules. A colourspace that renders sets wins over this one. The OCIO Context below is passed to the Write with it.");
    outputSpace.defaultHint = tr("Take the colourspace of whatever renders this output, or the file's own rules when that sets none.");
    _outputSpace.create(this, page, outputSpace, []() -> std::optional<std::string> { return std::string(); });
    {
        std::vector<KnobIPtr> colourKnobs;
        colourKnobs.push_back(getKnobByName(kRenderOutputParamOutputColourspace));
        colourKnobs.push_back(getKnobByName(kNatronOcioParamContext));
        for (int i = 1; i <= 4; ++i) {
            colourKnobs.push_back(getKnobByName("contextKey" + std::to_string(i)));
            colourKnobs.push_back(getKnobByName("contextValue" + std::to_string(i)));
        }
        for (std::size_t i = 0; i < colourKnobs.size(); ++i) {
            if (colourKnobs[i]) {
                colourKnobs[i]->setEvaluateOnChange(false);
            }
        }
    }

    KnobChoicePtr bitDepth = createKnob<KnobChoice>(tr("Bit Depth"));
    bitDepth->setName(kRenderOutputParamBitDepth);
    bitDepth->setHintToolTip(tr("Number of bits per sample in the file. Auto is unset: the depth whatever renders this output sets, else the depth the file type suits. A depth that renders sets wins over this one."));
    {
        std::vector<ChoiceOption> options;
        options.push_back(ChoiceOption(kNatronWriteBitDepthAuto, std::string(), "Take the depth of whatever renders this output, or guess from the output format"));
        const OiioWriteSupport::DataType types[] = {
            OiioWriteSupport::DataType::UInt8, OiioWriteSupport::DataType::UInt10, OiioWriteSupport::DataType::UInt12,
            OiioWriteSupport::DataType::UInt16, OiioWriteSupport::DataType::Half, OiioWriteSupport::DataType::UInt32,
            OiioWriteSupport::DataType::Float, OiioWriteSupport::DataType::UInt64, OiioWriteSupport::DataType::Double
        };
        for (const OiioWriteSupport::DataType type : types) {
            options.push_back(ChoiceOption(OiioWriteSupport::dataTypeId(type), dataTypeLabel(type), std::string()));
        }
        bitDepth->populateChoices(options);
    }
    bitDepth->setDefaultValue(0);
    bitDepth->setAnimationEnabled(false);
    bitDepth->setEvaluateOnChange(false);
    page->addKnob(bitDepth);
    _bitDepth = bitDepth;

    KnobIntPtr quality = createKnob<KnobInt>(tr("Quality"));
    quality->setName(kRenderOutputParamQuality);
    quality->setHintToolTip(tr("Compression quality from 0 to 100, for the formats that have a variable amount of compression. Higher is closer to the original and makes bigger files."));
    quality->setMinimum(0);
    quality->setMaximum(100);
    quality->setDisplayMinimum(0);
    quality->setDisplayMaximum(100);
    quality->setDefaultValue(90);
    quality->setAnimationEnabled(false);
    quality->setEvaluateOnChange(false);
    page->addKnob(quality);
    _quality = quality;

    KnobStringPtr fileNameTemplate = createKnob<KnobString>(tr("File Name Template"));
    fileNameTemplate->setName(kRenderOutputParamFileNameTemplate);
    fileNameTemplate->setHintToolTip(tr("The name of the file written, without the extension. {stem} is the source file's name, {ext} its extension, "
                                        "{purpose} the purpose, {take} the take, {version} the version and {date} today's date. A token with no value removes one adjacent underscore only where it would leave two underscores touching or one at the start or end of the name, "
                                        "and the name cannot contain a path separator."));
    fileNameTemplate->setDefaultValue(kRenderOutputDefaultFileNameTemplate);
    fileNameTemplate->setAnimationEnabled(false);
    fileNameTemplate->setEvaluateOnChange(false);
    page->addKnob(fileNameTemplate);
    _fileNameTemplate = fileNameTemplate;

    refreshEnabled();
}

Route
RenderOutput::route(double time,
                    ViewIdx /*view*/)
{
    return Route::input(0, time);
}

void
RenderOutput::refreshSublabel()
{
    KnobStringPtr purpose = _purpose.lock();

    setSublabel(purpose ? purpose->getValue() : std::string());
}

void
RenderOutput::refreshEnabled()
{
    KnobBoolPtr useOutputSettings = _useOutputSettings.lock();
    KnobChoicePtr resize = _resize.lock();
    const bool settings = useOutputSettings && useOutputSettings->getValue();
    const bool resized = settings && resize && (resize->getActiveEntry().id != kRenderOutputResizeNone);

    setUsable(_fileType.lock(), settings);
    setUsable(resize, settings);
    setUsable(_resizeValue.lock(), resized);
    setUsable(_bitDepth.lock(), settings);
    setUsable(_quality.lock(), settings);
    setUsable(_fileNameTemplate.lock(), settings);
    setUsable(getKnobByName(kRenderOutputParamOutputColourspace), settings);
    setUsable(getKnobByName(kNatronOcioParamContext), settings);
    for (int i = 1; i <= 4; ++i) {
        setUsable(getKnobByName("contextKey" + std::to_string(i)), settings);
        setUsable(getKnobByName("contextValue" + std::to_string(i)), settings);
    }
}

bool
RenderOutput::knobChanged(KnobI* k,
                          ValueChangedReasonEnum reason,
                          ViewSpec /*view*/,
                          double /*time*/,
                          bool /*originatedFromMainThread*/)
{
    if (_outputSpace.knobChanged(k, reason)) {
        return true;
    }
    KnobStringPtr purpose = _purpose.lock();
    if (purpose && (k == purpose.get())) {
        refreshSublabel();

        return true;
    }
    KnobBoolPtr useOutputSettings = _useOutputSettings.lock();
    KnobChoicePtr resize = _resize.lock();
    if ((useOutputSettings && (k == useOutputSettings.get())) || (resize && (k == resize.get()))) {
        refreshEnabled();

        return true;
    }

    return false;
}

void
RenderOutput::onKnobsLoaded()
{
    _outputSpace.refreshMenu();
    _outputSpace.refreshProjectDefault();
    refreshSublabel();
    refreshEnabled();
}

NATRON_NAMESPACE_EXIT
