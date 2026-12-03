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

#ifndef Engine_Nodes_Scene_Mtlx_MtlxSceneIndex_h
#define Engine_Nodes_Scene_Mtlx_MtlxSceneIndex_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "Engine/Nodes/Scene/Mtlx/MtlxBackend.h"
#include "Engine/Nodes/Scene/Mtlx/MtlxColour.h"
#include "Engine/Nodes/Scene/Mtlx/MtlxLibrary.h"
#include "Engine/Nodes/Scene/Mtlx/MtlxTranslator.h"
#include "Engine/Nodes/Scene/UsdIncludes.h"

#ifdef emit
#define NATRON_MTLXSCENEINDEX_RESTORE_EMIT
#undef emit
#endif
#include <pxr/base/tf/weakPtr.h>
#include <pxr/imaging/hd/filteringSceneIndex.h>
#include <pxr/usd/sdf/path.h>
#ifdef NATRON_MTLXSCENEINDEX_RESTORE_EMIT
#undef NATRON_MTLXSCENEINDEX_RESTORE_EMIT
#define emit
#endif

NATRON_NAMESPACE_ENTER

/**
 * @brief Makes the backend for one renderer. Called once for each scene index built for it, so each
 * render index has a backend of its own.
 **/
using MtlxBackendFactory = std::function<std::shared_ptr<const MtlxBackend>()>;

/**
 * @brief What one material's last translation reported.
 **/
struct MtlxMaterialReport {
    PXR_NS::SdfPath material;
    std::vector<MtlxUntranslatable> untranslatable;
    std::vector<MtlxApproximation> approximations;
};

/**
 * @brief Receives each material's diagnostics from an MtlxSceneIndex. translated() is called after
 * every translation, from whichever sync thread ran it, and a clean translation reports empty lists,
 * so it replaces whatever the material reported before. removed() is called from the thread sending
 * scene notices when the material's prim, or an ancestor's, is removed. Both may run concurrently.
 **/
class MtlxDiagnosticsSink {
public:
    virtual ~MtlxDiagnosticsSink() = default;

    virtual void translated(const MtlxMaterialReport& report) = 0;

    virtual void removed(const PXR_NS::SdfPath& material) = 0;
};

class MtlxSceneIndex;
struct MtlxSceneIndexState;
using MtlxSceneIndexRefPtr = PXR_NS::TfRefPtr<MtlxSceneIndex>;
using MtlxSceneIndexPtr = PXR_NS::TfWeakPtr<MtlxSceneIndex>;

/**
 * @brief Serves each MaterialX material to one renderer in the renderer's own material context.
 *
 * A material prim whose material container holds an mtlx network and not the backend's context gets
 * that context added to its names, and the context's network is the mtlx network translated through
 * the backend, or the backend's fallback when it cannot be translated whole. A material that already
 * holds the backend's context keeps it untouched: an authored native network wins. The universal ""
 * context is not native and does not stop translation. Every other context passes through as is.
 *
 * Each material is translated at most once for its prim path, this index's backend and the colour's
 * cacheKey() (and, for a material with frame or time nodes, the frame), until a notice dirties material/mtlx (or anything containing it, the whole prim
 * included), adds the prim again or removes it or an ancestor. A dirty of material/mtlx is also
 * sent as a dirty of material/<context>.
 *
 * Translation runs on whichever thread asks for the network, several at once on different materials;
 * threads asking for the same material wait for one translation. No lock is held across a
 * translation other than that material's own.
 **/
class MtlxSceneIndex
    : public PXR_NS::HdSingleInputFilteringSceneIndexBase {
public:
    /**
     * @brief Makes factory the backend of the renderer whose display name is rendererDisplayName,
     * replacing any earlier one. Takes effect for renderers registered by registerForRenderers()
     * afterwards. MT-safe.
     **/
    static void registerBackend(const std::string& rendererDisplayName, MtlxBackendFactory factory);

    /**
     * @brief The display names of every renderer with a backend factory, sorted. MT-safe.
     **/
    static std::vector<std::string> registeredRenderers();

    /**
     * @brief A new backend of the renderer, or null when none is registered for it. MT-safe.
     **/
    static std::shared_ptr<const MtlxBackend> makeBackend(const std::string& rendererDisplayName);

    /**
     * @brief Puts an MtlxSceneIndex on every render index made from now on for each renderer with a
     * backend, once per renderer however often it is called. Must run before those render indices
     * are made and, as every scene index registration, not while one is being made
     * (EngineLifecycle::addSceneIndexRegistration() serialises it).
     **/
    static void registerForRenderers();

    /**
     * @brief The colour of every MtlxSceneIndex the registry builds on this thread while one of these
     * lives, the innermost when nested. A scene index built with none converts no colour. Scopes are
     * per thread because the registry callback learns only the renderInstanceId, which names the
     * engine and so cannot be known before the engine that runs the callback is constructed.
     **/
    class EngineScope {
    public:
        explicit EngineScope(std::shared_ptr<const MtlxColour> colour);
        ~EngineScope();
        EngineScope(const EngineScope&) = delete;
        EngineScope& operator=(const EngineScope&) = delete;

        const std::shared_ptr<const MtlxColour>& colour() const
        {
            return _colour;
        }

        /**
         * @brief The renderInstanceIds of the scene indices built under this scope, in order.
         **/
        const std::vector<std::string>& instanceIds() const
        {
            return _instanceIds;
        }

    private:
        friend class MtlxSceneIndex;

        EngineScope* _previous;
        std::shared_ptr<const MtlxColour> _colour;
        std::vector<std::string> _instanceIds;
    };

    /**
     * @brief The live scene index built for renderInstanceId, or null. MT-safe.
     **/
    static MtlxSceneIndexPtr find(const std::string& renderInstanceId);

    /**
     * @brief library defaults to MtlxLibrary::standard() and, when given, must outlive every data
     * source the index hands out. colour may be null, leaving colour values as authored.
     **/
    static MtlxSceneIndexRefPtr New(const PXR_NS::HdSceneIndexBaseRefPtr& input,
                                    std::shared_ptr<const MtlxBackend> backend,
                                    std::shared_ptr<const MtlxColour> colour,
                                    const std::string& renderInstanceId = std::string(),
                                    const MtlxLibrary* library = nullptr);

    ~MtlxSceneIndex() override;

    PXR_NS::HdSceneIndexPrim GetPrim(const PXR_NS::SdfPath& primPath) const override;

    PXR_NS::SdfPathVector GetChildPrimPaths(const PXR_NS::SdfPath& primPath) const override;

    const std::string& renderInstanceId() const
    {
        return _renderInstanceId;
    }

    const MtlxBackend& backend() const;

    std::shared_ptr<const MtlxColour> colour() const;

    /**
     * @brief Converts from now on into colour's working space. When its cacheKey() differs from the
     * current one, every material translated so far is dirtied on material/<context>, so this must be
     * called where scene notices may be sent, not during a sync.
     **/
    void setColour(std::shared_ptr<const MtlxColour> colour);

    double frame() const;

    /**
     * @brief The frame the frame and time nodes translate to from now on. Only materials whose
     * translation read the frame are translated again and dirtied on material/<context> when it
     * changes; the rest keep their cached translation. Like setColour(), call it where scene notices
     * may be sent, not during a sync.
     **/
    void setFrame(double frame);

    /**
     * @brief Where each translation's diagnostics go from now on; null for nowhere. MT-safe.
     **/
    void setDiagnosticsSink(std::shared_ptr<MtlxDiagnosticsSink> sink);

    /**
     * @brief The last report of every material translated and not evicted since. MT-safe.
     **/
    std::vector<MtlxMaterialReport> reports() const;

    /**
     * @brief How many translations this index has run.
     **/
    std::uint64_t translationCount() const;

protected:
    void _PrimsAdded(const PXR_NS::HdSceneIndexBase& sender,
                     const PXR_NS::HdSceneIndexObserver::AddedPrimEntries& entries) override;

    void _PrimsRemoved(const PXR_NS::HdSceneIndexBase& sender,
                       const PXR_NS::HdSceneIndexObserver::RemovedPrimEntries& entries) override;

    void _PrimsDirtied(const PXR_NS::HdSceneIndexBase& sender,
                       const PXR_NS::HdSceneIndexObserver::DirtiedPrimEntries& entries) override;

private:
    MtlxSceneIndex(const PXR_NS::HdSceneIndexBaseRefPtr& input,
                   std::shared_ptr<MtlxSceneIndexState> state,
                   const std::string& renderInstanceId);

    std::shared_ptr<MtlxSceneIndexState> _state;
    std::string _renderInstanceId;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Scene_Mtlx_MtlxSceneIndex_h
