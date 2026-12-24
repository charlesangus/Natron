// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Link.h"

#include "Engine/Anchor.h"
#include "Engine/AppManager.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"

NATRON_NAMESPACE_ENTER

std::string
Link::getPluginDescription() const
{
    if (_local) {
        return "Carries the image of any node in the same graph level without a visible connection.";
    }

    return "Carries the image of an Anchor without a visible connection.";
}

void
Link::initializeKnobs()
{
    if (_local) {
        return;
    }

    KnobPagePtr page = AppManager::createKnob<KnobPage>(this, std::string("Controls"));

    KnobStringPtr id = AppManager::createKnob<KnobString>(this, std::string("Anchor ID"));
    id->setName(kAnchorParamAnchorId);
    KnobStringPtr name = AppManager::createKnob<KnobString>(this, std::string("Anchor Name"));
    name->setName(kLinkParamAnchorName);

    for (const KnobStringPtr& knob : { id, name }) {
        knob->setAnimationEnabled(false);
        knob->setEvaluateOnChange(false);
        knob->setHashExempt(true);
        knob->setSecretByDefault(true);
        knob->setSecret(true);
        page->addKnob(knob);
    }
}

void
Link::onInputChanged(int inputNo)
{
    EffectInstance::onInputChanged(inputNo);
    if (_local) {
        return;
    }

    NodePtr source = getNode()->getRealInput(inputNo);
    if (!source || (source->getPluginID() != PLUGINID_NATRON_ANCHOR)) {
        return;
    }

    KnobStringPtr sourceId = std::dynamic_pointer_cast<KnobString>(source->getKnobByName(kAnchorParamAnchorId));
    KnobStringPtr id = getKnobByNameAndType<KnobString>(kAnchorParamAnchorId);
    KnobStringPtr name = getKnobByNameAndType<KnobString>(kLinkParamAnchorName);
    if (!sourceId || !id || !name) {
        return;
    }
    id->setValue(sourceId->getValue());
    name->setValue(source->getLabel_mt_safe());
}

NATRON_NAMESPACE_EXIT
