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

#include "USDInline.h"

#include <algorithm>
#include <cstddef>
#include <map>
#include <string>
#include <utility>
#include <vector>

#include <QDir>
#include <QString>
#include <QStringList>

#include "Engine/AppInstance.h"
#include "Engine/ContentHasher.h"
#include "Engine/KnobTypes.h"
#include "Engine/Nodes/Scene/SceneNodeAuthoring.h"
#include "Engine/Nodes/Scene/SceneOps.h"
#include "Engine/Nodes/Scene/USDInlineParse.h"
#include "Engine/Nodes/Scene/UsdIncludes.h"
#include "Engine/Project.h"
#include "Engine/ScenePayload.h"

NATRON_NAMESPACE_ENTER

namespace {
const char* const kDefaultSource = "#usda 1.0\n\n";
const int kMaxMessageLines = 10;
// More than the few layers the memo keeps, one per evaluation context, so a reused layer finds its warnings.
const std::size_t kMaxRememberedWarnings = 8;

// USD's first diagnostic, led by the line it names, then the others, ten lines in all.
std::string
describeParseError(const std::string& error,
                   int line)
{
    QStringList lines = QString::fromStdString(error).split(QLatin1Char('\n'));

    if (lines.isEmpty()) {
        lines.push_back(QString());
    }
    if (line > 0) {
        const QString first = QString::fromStdString(USDInlineParse::withoutLocation(lines[0].toStdString()));
        lines[0] = EffectInstance::tr("line %1: %2").arg(line).arg(first);
    }
    while (lines.size() > kMaxMessageLines) {
        lines.removeLast();
    }

    return lines.join(QLatin1Char('\n')).toStdString();
}

// The text's own upAxis, metersPerUnit and timeCodesPerSecond are kept; the ones it leaves unset
// are authored as on every node's layer.
void
authorUnsetLayerMetadata(const SceneLayerEdit& edit)
{
    const PXR_NS::SdfPath& root = PXR_NS::SdfPath::AbsoluteRootPath();
    const PXR_NS::TfToken fields[] = {
        PXR_NS::UsdGeomTokens->upAxis,
        PXR_NS::UsdGeomTokens->metersPerUnit,
        PXR_NS::SdfFieldKeys->TimeCodesPerSecond,
    };
    std::vector<std::pair<PXR_NS::TfToken, PXR_NS::VtValue>> authored;

    for (const PXR_NS::TfToken& field : fields) {
        PXR_NS::VtValue value;
        if (edit.layer->HasField(root, field, &value)) {
            authored.emplace_back(field, value);
        }
    }
    SceneNodeAuthoring::authorLayerMetadata(edit);
    for (const std::pair<PXR_NS::TfToken, PXR_NS::VtValue>& field : authored) {
        edit.layer->SetField(root, field.first, field.second);
    }
}
} // anonymous namespace

USDInline::USDInline(NodePtr node)
    : NativeEffectBase(node)
{
}

USDInline::~USDInline()
{
}

const NodeSpec*
USDInline::nodeSpec() const
{
    return staticNodeSpec<kNodeSpec>();
}

void
USDInline::initializeKnobs()
{
    KnobPagePtr page = createKnob<KnobPage>(tr("Controls"));

    KnobStringPtr source = createKnob<KnobString>(tr("USD Source"));
    source->setName(kUSDInlineParamUSDSource);
    source->setHintToolTip(tr("usda text, starting with the #usda 1.0 header, added over the input as the strongest "
                              "layer at this node. Its prims, overrides, sublayers, references, payloads and variants "
                              "compose as written. Relative asset paths resolve against the project directory. Layer "
                              "metadata the text leaves unset (timeCodesPerSecond, upAxis, metersPerUnit) comes from the "
                              "input and the project, so time samples written as frame numbers land on those frames. "
                              "Text USD cannot parse fails the node with USD's message, led by the line it names. "
                              "Empty text passes the input through."));
    source->setAsMultiLine();
    source->setPreferredRows(12);
    source->setAnimationEnabled(false);
    source->setDefaultValue(kDefaultSource);
    page->addKnob(source);
    _usdSource = source;
}

std::string
USDInline::getAnchorDirectory() const
{
    QString directory;
    const AppInstancePtr app = getApp();
    const ProjectPtr project = app ? app->getProject() : ProjectPtr();

    if (project) {
        std::map<std::string, std::string> variables;
        project->getEnvironmentVariables(variables);
        const std::map<std::string, std::string>::const_iterator found = variables.find(NATRON_PROJECT_ENV_VAR_NAME);
        if (found != variables.end()) {
            directory = QString::fromStdString(found->second);
        }
    }
    if (directory.isEmpty()) {
        return QDir::currentPath().toStdString();
    }

    return QDir::cleanPath(QDir::current().absoluteFilePath(directory)).toStdString();
}

StatusEnum
USDInline::renderScene(const SceneRenderActionArgs& args,
                       ScenePayload* outputScene,
                       std::string* errorMessage)
{
    const ScenePayload upstream = args.getInputScene(0);
    KnobStringPtr sourceKnob = _usdSource.lock();
    const std::string text = sourceKnob ? sourceKnob->getValue() : std::string();

    if (USDInlineParse::isBlank(text)) {
        *outputScene = upstream;
        clearPersistentMessage(false);

        return eStatusOK;
    }
    if (aborted()) {
        return eStatusFailed;
    }

    const std::string anchor = getAnchorDirectory();
    ContentHasher facts;
    SceneNodeAuthoring::appendUpstreamMetadata(upstream, &facts);
    facts.appendString(text);
    facts.appendString(anchor);
    const U64 digest = facts.finalize();

    // The author runs inside emitSceneLayer(), on this thread, or not at all when the layer is memoized.
    bool parsed = false;
    std::vector<std::string> warnings;
    SceneLayerMemo::AuthorFunc author = [&text, &anchor, &parsed, &warnings](const SceneLayerEdit& edit,
                                                                             std::string* error) {
        parsed = true;
        int line = 0;
        if (!USDInlineParse::importUsdText(edit.layer, text, &warnings, error, &line)) {
            *error = describeParseError(*error, line);

            return false;
        }
        authorUnsetLayerMetadata(edit);
        // The node's layer is anonymous, with no directory of its own for relative paths to resolve against.
        USDInlineParse::anchorAssetPaths(edit.layer, anchor);

        return true;
    };

    SceneLayerReads reads;
    reads.upstream = SceneLayerMemo::Key::eUpstreamReadFacts;
    reads.factsDigest = digest;
    reads.frameRange = false;
    if (!emitSceneLayer(upstream, reads, author, outputScene, errorMessage)) {
        setPersistentMessage(eMessageTypeError, *errorMessage);

        return eStatusFailed;
    }
    if (aborted()) {
        return eStatusFailed;
    }
    {
        std::lock_guard<std::mutex> lock(_warningsMutex);
        std::deque<std::pair<U64, std::vector<std::string>>>::iterator found = std::find_if(_warnings.begin(), _warnings.end(), [digest](const std::pair<U64, std::vector<std::string>>& entry) {
            return entry.first == digest;
        });
        if (parsed) {
            if (found != _warnings.end()) {
                _warnings.erase(found);
            }
            _warnings.emplace_front(digest, warnings);
            while (_warnings.size() > kMaxRememberedWarnings) {
                _warnings.pop_back();
            }
        } else if (found != _warnings.end()) {
            warnings = found->second;
        }
    }
    if (warnings.empty()) {
        clearPersistentMessage(false);
    } else {
        QStringList lines;
        for (const std::string& warning : warnings) {
            lines.push_back(QString::fromStdString(warning));
        }
        setPersistentMessage(eMessageTypeWarning, lines.join(QLatin1Char('\n')).toStdString());
    }

    return eStatusOK;
} // USDInline::renderScene

NATRON_NAMESPACE_EXIT
