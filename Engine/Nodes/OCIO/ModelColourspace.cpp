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

#include "ModelColourspace.h"

#include <algorithm>
#include <memory>
#include <vector>

#include <QCoreApplication>

#include "Engine/AppManager.h"
#include "Engine/KnobTypes.h"
#include "Engine/Nodes/IO/IoColorSpace.h"
#include "Engine/ProjectColorManagement.h"
#include "Global/FloatingPointExceptions.h"

NATRON_NAMESPACE_ENTER

namespace {
// The names a space goes by in the configs Natron ships and in older ones, preferred first.
std::vector<const char*>
candidateNames(AiColourSpace space)
{
    switch (space) {
    case AiColourSpace::eSrgb:
        return { ModelColourspaceKnobs::kDefaultSpace, "srgb_tx", "sRGB - Texture", "Utility - sRGB - Texture", "sRGB" };
    case AiColourSpace::eLinearRec709:
        return { "Linear Rec.709 (sRGB)", "lin_rec709_srgb", "lin_rec709", "Utility - Linear - sRGB" };
    case AiColourSpace::eLinearRec2020:
        return { "Linear Rec.2020", "lin_rec2020", "Utility - Linear - Rec.2020" };
    case AiColourSpace::eCamera:
        break;
    }

    return {};
}

// The ACES 2.0 SDR output transform for a 100-nit Rec.709 display: a tone scale and a gamut
// compression into the display's gamut, both built to be inverted, so display light within 0 to 1
// maps back to the scene values it came from.
const char* const kToneMapBuiltin = "ACES-OUTPUT - ACES2065-1_to_CIE-XYZ-D65 - SDR-100nit-REC709_2.0";
const char* const kAcesToXyzBuiltin = "UTILITY - ACES-AP0_to_CIE-XYZ-D65_BFD";
const char* const kBuiltinAces = "ACES2065-1";

// Appends to group the conversion from space to ACES2065-1, or with toAces false the one back.
// The config's scene interchange role names ACES2065-1 when it has one; without it OpenColorIO
// identifies space against its built-in config, and throws when it cannot.
void
appendAcesConversion(const OCIO_NAMESPACE::ConstConfigRcPtr& config,
                     const std::string& space,
                     bool toAces,
                     const OCIO_NAMESPACE::GroupTransformRcPtr& group)
{
    if (config->hasRole(OCIO_NAMESPACE::ROLE_INTERCHANGE_SCENE)) {
        OCIO_NAMESPACE::ColorSpaceTransformRcPtr transform = OCIO_NAMESPACE::ColorSpaceTransform::Create();
        transform->setSrc(toAces ? space.c_str() : OCIO_NAMESPACE::ROLE_INTERCHANGE_SCENE);
        transform->setDst(toAces ? OCIO_NAMESPACE::ROLE_INTERCHANGE_SCENE : space.c_str());
        group->appendTransform(transform);

        return;
    }
    const boost_adaptbx::floating_point::FpTrapGuard fpGuard;
    const OCIO_NAMESPACE::ConstProcessorRcPtr processor = toAces ? OCIO_NAMESPACE::Config::GetProcessorToBuiltinColorSpace(config, space.c_str(), kBuiltinAces)
                                                                 : OCIO_NAMESPACE::Config::GetProcessorFromBuiltinColorSpace(kBuiltinAces, config, space.c_str());
    group->appendTransform(processor->createGroupTransform());
}
} // anonymous namespace

void
ModelColourspaceKnobs::create(KnobHolder* holder,
                              const KnobPagePtr& page,
                              const ModelSpace& modelSpace,
                              RangeEnum range)
{
    _modelSpace = modelSpace;
    _range = range;

    OcioSpaceKnobs::Description description;
    description.name = kModelColourspaceParam;
    description.label = QCoreApplication::translate("ModelColourspaceKnobs", "Model Colourspace");
    if (range == eRangeToneMapped) {
        description.hint = QCoreApplication::translate("ModelColourspaceKnobs", "The OpenColorIO colourspace the model runs in: the image is converted from the working "
                                                                                "space into it, the model runs, and its output is converted back. Pick the space the "
                                                                                "model was trained in: sRGB Encoded Rec.709 for the sRGB models. Project default follows "
                                                                                "the selected model; its label shows the colourspace it currently stands for. With Tone "
                                                                                "Map on, the tone-mapped display light is what is converted into it. Values outside 0 "
                                                                                "to 1 in it are clamped before the model runs.");
    } else {
        description.hint = QCoreApplication::translate("ModelColourspaceKnobs", "The OpenColorIO colourspace the model runs in: the image is converted from the working "
                                                                                "space into it, the model runs, and its output is converted back. Pick the space the model "
                                                                                "was trained in: sRGB Encoded Rec.709 for the sRGB models, Linear Rec.2020 for the linear "
                                                                                "ones. Project default follows the selected model; its label shows the colourspace it "
                                                                                "currently stands for. Nothing else is done to the values, so keeping them in the range "
                                                                                "the model expects is up to you.");
    }
    description.defaultHint = QCoreApplication::translate("ModelColourspaceKnobs", "The colourspace the selected model was trained in, following the model as it changes.");
    _ocio.addSpace(holder, page, description, [this]() { return automaticSpace(); });

    if (range == eRangeToneMapped) {
        KnobBoolPtr toneMap = AppManager::createKnob<KnobBool>(holder, QCoreApplication::translate("ModelColourspaceKnobs", "Tone Map").toStdString());
        toneMap->setName(kModelColourspaceParamToneMap);
        toneMap->setHintToolTip(QCoreApplication::translate("ModelColourspaceKnobs", "Compresses the image into the 0 to 1 range the models were trained on before they "
                                                                                     "run, and expands their output back. The ACES 2.0 SDR output transform for a 100-nit "
                                                                                     "Rec.709 display maps any scene-linear value, including highlights far above 1 and "
                                                                                     "colours outside Rec.709, into display light, and its exact inverse maps the result "
                                                                                     "back to the working space. Colours in range and in gamut come back as they were; "
                                                                                     "highlights brighter than about 100 and colours outside Rec.709 come back compressed. "
                                                                                     "Off, the image is converted straight into Model Colourspace. Either way, values "
                                                                                     "outside 0 to 1 in Model Colourspace are clamped: the models produce false colours "
                                                                                     "from them.")
                                    .toStdString());
        toneMap->setDefaultValue(true);
        _ocio.addKnob(page, toneMap);
        _toneMap = toneMap;
    }
}

void
ModelColourspaceKnobs::watchConfig()
{
    _ocio.refreshProjectDefaults();
    _ocio.watchConfig([this]() { _ocio.refreshMenus(); });
}

void
ModelColourspaceKnobs::unwatchConfig()
{
    _ocio.unwatchConfig();
}

void
ModelColourspaceKnobs::refreshMenus()
{
    _ocio.refreshMenus();
}

void
ModelColourspaceKnobs::modelChanged()
{
    _ocio.sourceChanged();
}

bool
ModelColourspaceKnobs::knobChanged(KnobI* k,
                                   ValueChangedReasonEnum reason)
{
    return _ocio.knobChanged(k, reason);
}

void
ModelColourspaceKnobs::appendHash(ContentHasher& h) const
{
    _ocio.appendHash(h);
}

std::string
ModelColourspaceKnobs::space() const
{
    return _ocio.space(0);
}

ModelColourspaceKnobs::Conversion
ModelColourspaceKnobs::conversion(double time) const
{
    Conversion result = toneMapped(time) ? toneMappedConversion(time) : conversionBetween(std::string(), std::string(), time);
    result.clamp = (_range == eRangeToneMapped);

    return result;
}

bool
ModelColourspaceKnobs::toneMapped(double time) const
{
    KnobBoolPtr toneMap = _toneMap.lock();

    return toneMap && toneMap->getValueAtTime(time);
}

ModelColourspaceKnobs::Conversion
ModelColourspaceKnobs::toneMappedConversion(double time) const
{
    Conversion result;
    const std::string target = _ocio.spaceOrWorking(0);
    ProjectColorManagementPtr colorManagement = _ocio.colorManagement();
    const OCIO_NAMESPACE::ConstConfigRcPtr config = colorManagement ? colorManagement->getConfig() : OCIO_NAMESPACE::ConstConfigRcPtr();
    if (!config) {
        result.error = QCoreApplication::translate("ModelColourspaceKnobs", "Tone Map: no OpenColorIO config is loaded.").toStdString();

        return result;
    }

    // The display light the output transform leaves, in CIE XYZ, is taken back to ACES2065-1 as
    // if it were scene light, so the model space receives it as any space of the config would.
    OCIO_NAMESPACE::GroupTransformRcPtr group = OCIO_NAMESPACE::GroupTransform::Create();
    try {
        appendAcesConversion(config, _ocio.workingSpace(), true, group);
        OCIO_NAMESPACE::BuiltinTransformRcPtr toneMap = OCIO_NAMESPACE::BuiltinTransform::Create();
        toneMap->setStyle(kToneMapBuiltin);
        group->appendTransform(toneMap);
        OCIO_NAMESPACE::BuiltinTransformRcPtr fromXyz = OCIO_NAMESPACE::BuiltinTransform::Create();
        fromXyz->setStyle(kAcesToXyzBuiltin);
        fromXyz->setDirection(OCIO_NAMESPACE::TRANSFORM_DIR_INVERSE);
        group->appendTransform(fromXyz);
        appendAcesConversion(config, target, false, group);
    } catch (const OCIO_NAMESPACE::Exception& e) {
        result.error = QCoreApplication::translate("ModelColourspaceKnobs", "Tone Map: cannot relate the working space and Model Colourspace \"%1\" to ACES2065-1: %2")
                           .arg(QString::fromStdString(target), QString::fromUtf8(e.what()))
                           .toStdString();

        return result;
    }

    result.toModel = _ocio.processor(group, time);
    if (result.toModel.error.empty()) {
        OCIO_NAMESPACE::GroupTransformRcPtr inverse = std::dynamic_pointer_cast<OCIO_NAMESPACE::GroupTransform>(group->createEditableCopy());
        inverse->setDirection(OCIO_NAMESPACE::TRANSFORM_DIR_INVERSE);
        result.fromModel = _ocio.processor(inverse, time);
    }
    const std::string& error = result.toModel.error.empty() ? result.fromModel.error : result.toModel.error;
    if (!error.empty()) {
        result.error = QCoreApplication::translate("ModelColourspaceKnobs", "Model Colourspace \"%1\": %2").arg(QString::fromStdString(target), QString::fromStdString(error)).toStdString();
    }

    return result;
}

ModelColourspaceKnobs::Conversion
ModelColourspaceKnobs::conversionBetween(const std::string& from,
                                         const std::string& to,
                                         double time) const
{
    Conversion result;
    const std::string source = from.empty() ? _ocio.workingSpace() : from;
    const std::string target = to.empty() ? _ocio.spaceOrWorking(0) : to;

    result.toModel = _ocio.processor(_ocio.spaceTransform(source, target), time);
    if (result.toModel.error.empty()) {
        result.fromModel = _ocio.processor(_ocio.spaceTransform(target, source), time);
    }
    const std::string& error = result.toModel.error.empty() ? result.fromModel.error : result.toModel.error;
    if (!error.empty()) {
        // The model space is the one the user picks; name it as the knob does.
        const QString named = to.empty() ? QCoreApplication::translate("ModelColourspaceKnobs", "Model Colourspace \"%1\": %2")
                                         : QCoreApplication::translate("ModelColourspaceKnobs", "Colourspace \"%1\": %2");
        result.error = named.arg(QString::fromStdString(to.empty() ? target : (from.empty() ? to : from)), QString::fromStdString(error)).toStdString();
    }

    return result;
}

std::string
ModelColourspaceKnobs::configSpace(AiColourSpace space) const
{
    ProjectColorManagementPtr colorManagement = _ocio.colorManagement();
    const OCIO_NAMESPACE::ConstConfigRcPtr config = colorManagement ? colorManagement->getConfig() : OCIO_NAMESPACE::ConstConfigRcPtr();

    return defaultSpace(config, space);
}

std::string
ModelColourspaceKnobs::defaultSpace(const OCIO_NAMESPACE::ConstConfigRcPtr& config,
                                    AiColourSpace space)
{
    for (const char* name : candidateNames(space)) {
        const std::string found = IoColorSpace::nameInConfig(config, name);
        if (!found.empty()) {
            return found;
        }
    }

    return std::string();
}

std::optional<std::string>
ModelColourspaceKnobs::automaticSpace() const
{
    const std::optional<AiColourSpace> trained = _modelSpace ? _modelSpace() : std::optional<AiColourSpace>(AiColourSpace::eSrgb);
    const std::vector<const char*> names = candidateNames(trained.value_or(AiColourSpace::eSrgb));
    if (names.empty()) {
        return std::nullopt;
    }
    ProjectColorManagementPtr colorManagement = _ocio.colorManagement();
    const OCIO_NAMESPACE::ConstConfigRcPtr config = colorManagement ? colorManagement->getConfig() : OCIO_NAMESPACE::ConstConfigRcPtr();
    const std::string found = defaultSpace(config, trained.value_or(AiColourSpace::eSrgb));

    // A config with none of the names keeps the preferred one, which the render then reports.
    return found.empty() ? std::string(names.front()) : found;
}

void
ModelColourspaceKnobs::apply(const OcioProcessor& processor,
                             float* rgb,
                             std::size_t count)
{
    if (!processor.cpu || !rgb || (count == 0)) {
        return;
    }
    const boost_adaptbx::floating_point::FpTrapGuard fpGuard;
    // One row of count pixels: PackedImageDesc takes long dimensions.
    OCIO_NAMESPACE::PackedImageDesc image(rgb, (long)count, 1, 3);
    processor.cpu->apply(image);
}

void
ModelColourspaceKnobs::toModel(const Conversion& conversion,
                               float* rgb,
                               std::size_t count)
{
    apply(conversion.toModel, rgb, count);
    if (!conversion.clamp || !rgb) {
        return;
    }
    for (float* v = rgb; v != rgb + count * 3; ++v) {
        *v = (*v > 0.f) ? std::min(*v, 1.f) : 0.f;
    }
}

NATRON_NAMESPACE_EXIT
