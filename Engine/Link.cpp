// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Link.h"

#include "Engine/Anchor.h"
#include "Engine/AppInstance.h"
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

namespace {
const char kArrow[] = "\xE2\x86\x92";
}

void
Link::dropListeners()
{
    QObject::disconnect(_renamed);
    QObject::disconnect(_recoloured);
    QObject::disconnect(_sourceDeleted);
}

void
Link::setTileLabel(const std::string& text)
{
    KnobStringPtr label = getKnobByNameAndType<KnobString>(kUserLabelKnobName);

    if (label) {
        label->setValue(text);
    }
}

void
Link::syncColor(const Node& source)
{
    if (source.hasUserColor()) {
        double r, g, b;
        source.getUserColor(&r, &g, &b);
        getNode()->setColor(r, g, b);
    } else {
        getNode()->resetColor();
    }
}

void
Link::warnLostSource(const std::string& message)
{
    _warned = true;
    setPersistentMessage(eMessageTypeWarning, message);
}

void
Link::followSource(const NodePtr& source)
{
    _source = source;
    _sourceName = source->getLabel_mt_safe();
    if (_local) {
        setTileLabel("Local: " + _sourceName);

        return;
    }

    KnobStringPtr sourceId = std::dynamic_pointer_cast<KnobString>(source->getKnobByName(kAnchorParamAnchorId));
    KnobStringPtr id = getKnobByNameAndType<KnobString>(kAnchorParamAnchorId);
    KnobStringPtr name = getKnobByNameAndType<KnobString>(kLinkParamAnchorName);
    if (sourceId && id) {
        id->setValue(sourceId->getValue());
    }
    if (name) {
        name->setValue(_sourceName);
    }
    setTileLabel(std::string(kArrow) + " " + _sourceName);
    syncColor(*source);
}

void
Link::onInputChanged(int inputNo)
{
    EffectInstance::onInputChanged(inputNo);

    NodePtr source = getNode()->getRealInput(inputNo);
    const NodePtr previous = _source.lock();

    if (!source) {
        // Only a link that had a source has anything to report: a link loaded or created without
        // one is not an orphan.
        if (_sourceName.empty() || _warned) {
            return;
        }
        dropListeners();
        const std::string kind = _local ? "Source " : "Anchor ";
        if (!previous) {
            warnLostSource(kind + _sourceName + " no longer exists");

            return;
        }
        // A deliberate disconnect leaves the source alive, so the first message stands unless the
        // source is deleted afterwards.
        warnLostSource(kind + _sourceName + " is disconnected");
        _sourceDeleted = QObject::connect(previous.get(), &Node::deactivated, this, [this, kind](bool) {
            if (!getNode()->getRealInput(0)) {
                setPersistentMessage(eMessageTypeWarning, kind + _sourceName + " no longer exists");
            } }, Qt::SingleShotConnection);

        return;
    }
    dropListeners();
    if (!_local && (source->getPluginID() != PLUGINID_NATRON_ANCHOR)) {
        return;
    }

    if (_warned) {
        _warned = false;
        clearPersistentMessage(false);
    }
    followSource(source);

    const NodeWPtr weak = source;
    _renamed = QObject::connect(source.get(), &Node::scriptNameChanged, this, [this](const QString& newName) {
        _sourceName = newName.toStdString();
        if (_local) {
            setTileLabel("Local: " + _sourceName);

            return;
        }
        KnobStringPtr name = getKnobByNameAndType<KnobString>(kLinkParamAnchorName);
        if (name) {
            name->setValue(_sourceName);
        }
        setTileLabel(std::string(kArrow) + " " + _sourceName);
    });
    if (!_local) {
        _recoloured = QObject::connect(source.get(), &Node::userColorChanged, this, [this, weak]() {
            NodePtr anchor = weak.lock();
            if (anchor) {
                syncColor(*anchor);
            }
        });
    }
}

NATRON_NAMESPACE_EXIT
