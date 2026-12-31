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

#include "StormDomeLightFilter.h"

#include <filesystem>
#include <mutex>
#include <string>
#include <system_error>
#include <vector>

#include <pxr/imaging/hd/containerDataSourceEditor.h>
#include <pxr/imaging/hd/dataSourceLocator.h>
#include <pxr/imaging/hd/dataSourceTypeDefs.h>
#include <pxr/imaging/hd/filteringSceneIndex.h>
#include <pxr/imaging/hd/light.h>
#include <pxr/imaging/hd/lightSchema.h>
#include <pxr/imaging/hd/sceneIndexPluginRegistry.h>
#include <pxr/imaging/hd/tokens.h>
#include <pxr/usd/sdf/assetPath.h>

#include <QtCore/QtGlobal>

PXR_NAMESPACE_USING_DIRECTIVE

NATRON_NAMESPACE_ENTER

namespace StormDomeLightFilter {
namespace {
    // The plugInfo displayName of HdStormRendererPlugin, which is what the registry keys renderers by.
    const char kStormDisplayName[] = "GL";

    const HdDataSourceLocator&
    textureFileLocator()
    {
        static const HdDataSourceLocator locator(HdLightSchemaTokens->light, HdLightTokens->textureFile);

        return locator;
    }

    // Storm only reads the resolved path, so a file that is named but not found is no texture to it
    // either.
    bool
    resolves(const VtValue& value)
    {
        return value.IsHolding<SdfAssetPath>() && !value.UncheckedGet<SdfAssetPath>().GetResolvedPath().empty();
    }

    // Reads the dome's own file whenever it is asked, so a file set or cleared on the stage takes
    // over without the prim being read again.
    class FallbackTextureDataSource
        : public HdAssetPathDataSource {
    public:
        HD_DECLARE_DATASOURCE(FallbackTextureDataSource);

        VtValue GetValue(Time shutterOffset) override
        {
            return VtValue(GetTypedValue(shutterOffset));
        }

        SdfAssetPath GetTypedValue(Time shutterOffset) override
        {
            if (_input) {
                const VtValue value = _input->GetValue(shutterOffset);
                if (resolves(value)) {
                    return value.UncheckedGet<SdfAssetPath>();
                }
            }

            return _environment;
        }

        bool GetContributingSampleTimesForInterval(Time startTime,
                                                   Time endTime,
                                                   std::vector<Time>* outSampleTimes) override
        {
            return _input && _input->GetContributingSampleTimesForInterval(startTime, endTime, outSampleTimes);
        }

    private:
        FallbackTextureDataSource(const HdSampledDataSourceHandle& input,
                                  const SdfAssetPath& environment)
            : _input(input)
            , _environment(environment)
        {
        }

        HdSampledDataSourceHandle _input;
        SdfAssetPath _environment;
    };

    class DomeLightFilter;
    typedef TfRefPtr<DomeLightFilter> DomeLightFilterRefPtr;

    class DomeLightFilter
        : public HdSingleInputFilteringSceneIndexBase {
    public:
        static DomeLightFilterRefPtr New(const HdSceneIndexBaseRefPtr& input,
                                         const std::string& environment)
        {
            return TfCreateRefPtr(new DomeLightFilter(input, environment));
        }

        HdSceneIndexPrim GetPrim(const SdfPath& path) const override
        {
            HdSceneIndexPrim prim = _GetInputSceneIndex()->GetPrim(path);
            if (!prim.dataSource || (prim.primType != HdPrimTypeTokens->domeLight)) {
                return prim;
            }
            const HdContainerDataSourceHandle light = HdLightSchema::GetFromParent(prim.dataSource).GetContainer();
            const HdSampledDataSourceHandle textureFile = light ? HdSampledDataSource::Cast(light->Get(HdLightTokens->textureFile)) : HdSampledDataSourceHandle();
            HdContainerDataSourceEditor editor(prim.dataSource);
            editor.Set(textureFileLocator(), FallbackTextureDataSource::New(textureFile, _environment));
            prim.dataSource = editor.Finish();

            return prim;
        }

        SdfPathVector GetChildPrimPaths(const SdfPath& path) const override
        {
            return _GetInputSceneIndex()->GetChildPrimPaths(path);
        }

    protected:
        void _PrimsAdded(const HdSceneIndexBase& /*sender*/,
                         const HdSceneIndexObserver::AddedPrimEntries& entries) override
        {
            _SendPrimsAdded(entries);
        }

        void
        _PrimsRemoved(const HdSceneIndexBase& /*sender*/,
                      const HdSceneIndexObserver::RemovedPrimEntries& entries) override
        {
            _SendPrimsRemoved(entries);
        }

        // The fallback sits at the dome's own texture file, so the dirtying of that file, or of the
        // light around it, already names what changed.
        void
        _PrimsDirtied(const HdSceneIndexBase& /*sender*/,
                      const HdSceneIndexObserver::DirtiedPrimEntries& entries) override
        {
            _SendPrimsDirtied(entries);
        }

    private:
        DomeLightFilter(const HdSceneIndexBaseRefPtr& input,
                        const std::string& environment)
            : HdSingleInputFilteringSceneIndexBase(input)
            , _environment(environment, environment)
        {
        }

        SdfAssetPath _environment;
    };
} // anonymous namespace

const std::string&
whiteEnvironmentPath()
{
    static const std::string path = []() -> std::string {
        std::error_code ec;
        const std::filesystem::path exe = std::filesystem::read_symlink("/proc/self/exe", ec);
        if (ec) {
            return std::string();
        }
        const std::filesystem::path file = (exe.parent_path() / ".." / "Resources" / "storm" / "whiteDome.hdr").lexically_normal();
        if (!std::filesystem::is_regular_file(file, ec)) {
            return std::string();
        }

        return file.string();
    }();

    return path;
}

void
registerForStorm()
{
    static std::once_flag once;
    std::call_once(once, []() {
        if (whiteEnvironmentPath().empty()) {
            qWarning("Resources/storm/whiteDome.hdr is missing beside the executable: Storm renders dome lights without a texture file black.");
        }
        HdSceneIndexPluginRegistry::GetInstance().RegisterSceneIndexForRenderer(
            kStormDisplayName,
            [](const std::string& /*renderInstanceId*/, const HdSceneIndexBaseRefPtr& input, const HdContainerDataSourceHandle& /*args*/) -> HdSceneIndexBaseRefPtr {
                return New(input, whiteEnvironmentPath());
            },
            HdContainerDataSourceHandle(),
            0,
            HdSceneIndexPluginRegistry::InsertionOrderAtStart);
    });
}

HdSceneIndexBaseRefPtr
New(const HdSceneIndexBaseRefPtr& input,
    const std::string& environment)
{
    if (environment.empty()) {
        return input;
    }

    return DomeLightFilter::New(input, environment);
}
} // namespace StormDomeLightFilter

NATRON_NAMESPACE_EXIT
