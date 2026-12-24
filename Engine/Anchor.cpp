// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Anchor.h"

#include <QUuid>

#include "Engine/AppManager.h"
#include "Engine/KnobTypes.h"

NATRON_NAMESPACE_ENTER

std::string
Anchor::getPluginDescription() const
{
    return "Names a point in the graph. Links to this anchor carry its image elsewhere without a visible connection.";
}

void
Anchor::initializeKnobs()
{
    KnobPagePtr page = AppManager::createKnob<KnobPage>(this, std::string("Controls"));
    KnobStringPtr id = AppManager::createKnob<KnobString>(this, std::string("Anchor ID"));

    id->setName(kAnchorParamAnchorId);
    id->setAnimationEnabled(false);
    id->setEvaluateOnChange(false);
    id->setHashExempt(true);
    id->setSecretByDefault(true);
    id->setSecret(true);
    page->addKnob(id);
}

void
Anchor::onEffectCreated(bool /*mayCreateFileDialog*/,
                        const CreateNodeArgs& /*args*/)
{
    // Loading and undoing a delete restore the saved value before this runs, so only an anchor
    // that never had an ID gets one.
    KnobStringPtr id = getKnobByNameAndType<KnobString>(kAnchorParamAnchorId);

    if (id && id->getValue().empty()) {
        id->setValue(QUuid::createUuid().toString(QUuid::WithoutBraces).toStdString());
    }
}

NATRON_NAMESPACE_EXIT
