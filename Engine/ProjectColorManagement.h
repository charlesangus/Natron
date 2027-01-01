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

#ifndef NATRON_ENGINE_PROJECTCOLORMANAGEMENT_H
#define NATRON_ENGINE_PROJECTCOLORMANAGEMENT_H

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <cstddef>
#include <functional>
#include <list>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

CLANG_DIAG_OFF(deprecated)
#include <QByteArray>
#include <QMutex>
CLANG_DIAG_ON(deprecated)

#include <OpenColorIO/OpenColorIO.h>

#include "Engine/ChoiceOption.h"
#include "Engine/EngineFwd.h"
#include "Global/GlobalDefines.h"

NATRON_NAMESPACE_ENTER

enum FileColorCategoryEnum {
    eFileColorCategory8Bit,
    eFileColorCategory16Bit,
    eFileColorCategoryLog,
    eFileColorCategoryFloat
};

class EightBitDisplayLut;
class IccCube;
class IccProfile;

class ProjectColorManagement {
public:
    enum LoadErrorEnum {
        eLoadErrorNone,
        eLoadErrorNoSuchFile,
        eLoadErrorOCIO
    };

    /**
     * @brief What follows the display/view transform on its way to the screen: a proof cube, a
     * conversion to the monitor, or both in that order. Never changes once made, so one object can
     * go to any thread.
     **/
    class DisplayTail {
    public:
        typedef std::shared_ptr<const DisplayTail> Ptr;

        /**
         * @brief The conversion to the monitor's device values: either \p cube, or \p fromXyzD65
         * for a profile OpenColorIO reads exactly (a matrix profile's FileTransform). With neither
         * there is no monitor stage.
         **/
        struct Monitor {
            // Baked for IccTransform::wideContainer() when a proof comes first, else for the
            // tail's input encoding.
            std::shared_ptr<const IccCube> cube;
            // Takes CIE XYZ D65 with white at Y = 1. A profile's FileTransform does so in the
            // forward direction, which is the one OpenColorIO gives display profiles.
            OCIO_NAMESPACE::ConstTransformRcPtr fromXyzD65;
            // Identifies what fromXyzD65 computes by content, such as the profile's hash; a path
            // is not enough.
            QByteArray fromXyzD65Key;
        };

        /**
         * @brief \p input is the encoding the first cube was baked for, IccCube::Description::input:
         * a built-in profile or IccTransform::wideContainer(). It may be null when no cube takes
         * it. \p proof may be null. Returns null and fills \p error for an empty tail, another input
         * encoding, or a cube of the wrong content.
         **/
        static Ptr create(const std::shared_ptr<const IccProfile>& input,
                          const std::shared_ptr<const IccCube>& proof,
                          const Monitor& monitor,
                          std::string* error);

        /**
         * @brief SHA-256 over the stages' content: equal for equal tails, whatever objects hold them.
         **/
        const QByteArray& key() const { return _key; }

    private:
        friend class ProjectColorManagement;

        DisplayTail()
            : _inputEncoding(-1)
        {
        }

        // Appends the stages to \p group, whose values are CIE XYZ D65.
        void appendTo(const OCIO_NAMESPACE::GroupTransformRcPtr& group) const;

        QByteArray _key;
        int _inputEncoding;
        std::shared_ptr<const IccCube> _proof;
        Monitor _monitor;
    };

    struct DisplayProcessor {
        OCIO_NAMESPACE::ConstProcessorRcPtr processor;
        OCIO_NAMESPACE::ConstCPUProcessorRcPtr cpu;
        std::string cacheID;
        U64 cacheHash;
        // Only the built-in configs have been checked against the LUT's sampling; a custom
        // config may hide detail between the samples, so it always runs exact.
        bool eightBitLutAllowed;
        // DisplayTail::key() of the tail this processor applies; empty when it applies none.
        QByteArray tailKey;

        DisplayProcessor()
            : cacheHash(0)
            , eightBitLutAllowed(false)
        {
        }

        /**
         * @brief Applies cpu in place to \p width packed RGBA pixels whose result is quantised to
         * 8 bits. When eightBitLutAllowed, a processor too slow for the 8-bit viewer is approximated
         * by a shaper + 3D LUT, built on the first call, within a code value of cpu; pixels outside
         * the LUT's domain or in a cell where the LUT strays go through cpu. Otherwise cpu is applied
         * exactly. Alpha is untouched. May throw what cpu throws.
         **/
        void applyForEightBitOutput(float* rgba, int width) const;

    private:
        mutable std::once_flag _eightBitLutOnce;
        mutable std::shared_ptr<const EightBitDisplayLut> _eightBitLut;
    };

    typedef std::shared_ptr<const DisplayProcessor> DisplayProcessorPtr;

    struct TransformProcessor {
        OCIO_NAMESPACE::ConstProcessorRcPtr processor;
        OCIO_NAMESPACE::ConstCPUProcessorRcPtr cpu;
    };

    typedef std::shared_ptr<const TransformProcessor> TransformProcessorPtr;

    /**
     * @brief The file OpenColorIO opens for the name a FileTransform has.
     **/
    struct TransformFile {
        // Empty when there is no such file.
        std::string path;
        // Set when the file is inside the config's archive, where path is not one on disk.
        OCIO_NAMESPACE::ConstConfigIOProxyRcPtr archive;
        // Of the archived file's content.
        std::string archiveHash;

        /**
         * @brief The content of a file inside the archive; empty for one on disk or on failure.
         **/
        std::vector<unsigned char> archivedBytes() const;
    };

    /**
     * @brief How many transform processors stay cached; past it the least recently used is dropped.
     * A caller holding a dropped processor keeps it alive until it lets go.
     **/
    static constexpr std::size_t kTransformCacheCapacity = 256;

    /**
     * @brief How many display processors with a tail stay cached. Each holds its cubes, several
     * megabytes, and a changing proof setting makes a new one every time.
     **/
    static constexpr std::size_t kDisplayTailCacheCapacity = 8;
    typedef std::function<void()> ConfigChangedCallback;

    ProjectColorManagement();

    ~ProjectColorManagement();

    /**
     * @brief Loads the config named by \p source: an "ocio://" URI, or a file path that is resolved
     * against \p baseDir when relative. Never throws. On failure the previous config is kept.
     **/
    LoadErrorEnum load(const std::string& source, const std::string& baseDir, std::string* error);

    std::string getConfigSource() const;
    std::string getConfigDirectory() const;
    OCIO_NAMESPACE::ConstConfigRcPtr getConfig() const;

    std::vector<std::string> getColorSpaces() const;
    std::vector<std::string> getRoles() const;
    std::vector<std::string> getDisplays() const;
    std::vector<std::string> getViews(const std::string& display) const;
    std::vector<std::string> getLooks() const;
    std::string getDefaultDisplay() const;
    std::string getDefaultView(const std::string& display) const;

    /**
     * @brief Returns the colourspace name that \p roleOrName designates, or an empty string.
     **/
    std::string resolveRoleOrName(const std::string& roleOrName) const;

    /**
     * @brief An empty \p look applies no look override. Returns null and fills \p error on failure.
     * Gain, offset and gamma are not part of the processor.
     **/
    DisplayProcessorPtr getDisplayProcessor(const std::string& src,
                                            const std::string& display,
                                            const std::string& view,
                                            const std::string& look,
                                            std::string* error = 0) const;

    /**
     * @brief The same transform followed by \p tail, for a caller that shows it on a monitor. The
     * view's own colour space tells what its values mean: they are converted through CIE XYZ D65 to
     * the encoding the tail takes, and limited to 0-1 before a cube. A null \p tail gives the plain
     * processor.
     *
     * When the tail cannot be applied (the view's colour space is data or unknown, or the config
     * does not relate it to CIE XYZ D65) the plain processor is returned and \p error says why;
     * its tailKey is then empty. Returns null only when there is no plain processor either.
     * \p error is emptied on success.
     **/
    DisplayProcessorPtr getDisplayProcessor(const std::string& src,
                                            const std::string& display,
                                            const std::string& view,
                                            const std::string& look,
                                            const DisplayTail::Ptr& tail,
                                            std::string* error) const;

    /**
     * @brief For values already encoded for \p display and \p view: \p tail alone, after the
     * conversion from the view's colour space to CIE XYZ D65. A null \p tail gives
     * getNoOpDisplayProcessor(). When the tail cannot be applied, for the reasons the other
     * overload gives, getNoOpDisplayProcessor() is returned and \p error says why. Never null.
     **/
    DisplayProcessorPtr getDisplayEncodedProcessor(const std::string& display,
                                                   const std::string& view,
                                                   const DisplayTail::Ptr& tail,
                                                   std::string* error) const;

    /**
     * @brief How many display processors with a tail are cached, at most kDisplayTailCacheCapacity.
     **/
    std::size_t getDisplayTailCacheSize() const;

    /**
     * @brief A processor that leaves every value as it is, for an image already encoded for the
     * display. Never null.
     **/
    static DisplayProcessorPtr getNoOpDisplayProcessor();

    /**
     * @brief The processor converting \p src to \p dst. \p context lists the variables set on the
     * config's current context before the processor is built, in order; a processor is cached per
     * set of them.
     **/
    OCIO_NAMESPACE::ConstCPUProcessorRcPtr getConversionProcessor(const std::string& src,
                                                                  const std::string& dst,
                                                                  const std::vector<std::pair<std::string, std::string>>& context = std::vector<std::pair<std::string, std::string>>()) const;

    /**
     * @brief The processor of \p transform in the loaded config, with \p context's variables set
     * on the config's current context, in order. A processor is cached per description of the
     * transform and set of variables until a config loads, so a transform whose result depends
     * on more than its description (a file whose contents changed) needs reloadFile() to be read
     * again. Returns null and fills \p error on failure.
     *
     * Never pass a transform holding an in-memory table, such as IccCube::toLut3D(): its
     * description is only its size and value range, so another table's processor may come back.
     * A cube for the display goes in a DisplayTail.
     **/
    TransformProcessorPtr getTransformProcessor(const OCIO_NAMESPACE::ConstTransformRcPtr& transform,
                                                const std::vector<std::pair<std::string, std::string>>& context,
                                                std::string* error = 0) const;

    /**
     * @brief Finds the file a FileTransform named \p src opens in the loaded config, as
     * getTransformProcessor() does with the same \p context: variables in the name are expanded,
     * and a relative name is looked for along the config's search path. OpenColorIO remembers
     * which files exist until reloadFile().
     **/
    TransformFile findTransformFile(const std::string& src,
                                    const std::vector<std::pair<std::string, std::string>>& context) const;

    /**
     * @brief Makes the next processor of a transform naming the file \p path read it from disk
     * again: clears OpenColorIO's file caches and the config's processor cache, and drops the
     * cached transform processors whose description names \p path, or all of them for an empty one.
     * Every cached display processor goes too, because it does not tell which files it read.
     **/
    void reloadFile(const std::string& path);

    /**
     * @brief How many transform processors are cached, at most kTransformCacheCapacity.
     **/
    std::size_t getTransformCacheSize() const;

    void setWorkingSpace(const std::string& name);

    /**
     * @brief Converts between the working space and the "color_picking" role. Both are the
     * identity when either space is unresolved.
     **/
    void workingToColorPicking(float* r, float* g, float* b) const;
    void colorPickingToWorking(float* r, float* g, float* b) const;

    /**
     * @brief Fills \p m, row-major so that XYZ = m·rgb, with the working space's matrix to CIE XYZ
     * D65. Returns false and leaves \p m untouched when there is no project, no working space, or
     * the working-to-XYZ transform is not a pure matrix (for example a log working space): the
     * caller then has no matrix to build chromaticity from, and falls back to the linear temp/tint
     * axes instead of the Planckian locus.
     **/
    bool getWorkingToXYZ(double m[9]) const;

    /**
     * @brief Fills \p w with the working space's luma weights, renormalised to sum to 1. These are
     * the Y row of getWorkingToXYZ's matrix when it is available, otherwise the loaded config's
     * getDefaultLumaCoefs(), and Rec. 709 when neither is.
     **/
    void getWorkingLuma(double w[3]) const;

    /**
     * @brief The built-in config registry entries (ids are "ocio://" URIs) followed by "Custom config".
     **/
    static std::vector<ChoiceOption> builtinConfigOptions();

    int addConfigChangedCallback(const ConfigChangedCallback& cb);
    void removeConfigChangedCallback(int id);
    void notifyConfigChanged();

private:
    // The state a display processor is built from outside the lock.
    struct DisplaySource {
        OCIO_NAMESPACE::ConstConfigRcPtr config;
        OCIO_NAMESPACE::ConstConfigRcPtr uncachedConfig;
        bool builtinConfig;
        U64 reloadCount;
    };

    // Both need _mutex held.
    DisplaySource displaySource() const;
    bool isCurrent(const DisplaySource& source) const;

    DisplayProcessorPtr buildPlainDisplayProcessor(const DisplaySource& source,
                                                   const std::string& key,
                                                   const std::string& src,
                                                   const std::string& display,
                                                   const std::string& view,
                                                   const std::string& look,
                                                   std::string* error) const;
    // Needs _mutex held; moves a hit to the front. A refused tail gives its fallback and sets \p error.
    DisplayProcessorPtr findTailed(const std::string& key, std::string* error) const;
    // Caches \p processor unless the config changed since \p source; returns the one to use.
    DisplayProcessorPtr storeTailed(const DisplaySource& source, const std::string& key, const DisplayProcessorPtr& processor) const;
    // Remembers that the tail under \p key cannot apply, so that callers asking every paint don't
    // rebuild the whole chain to learn it again. Returns \p fallback.
    DisplayProcessorPtr storeRefusal(const DisplaySource& source,
                                     const std::string& key,
                                     const DisplayProcessorPtr& fallback,
                                     const std::string& error) const;
    void rebuildPickingProcessors();
    void rebuildWorkingColorimetry();

    mutable QMutex _mutex;
    OCIO_NAMESPACE::ConstConfigRcPtr _config;
    // A copy of _config without a processor cache: OpenColorIO keys that cache on a transform's
    // printed text, which cannot tell two in-memory cubes of equal size and value range apart.
    OCIO_NAMESPACE::ConstConfigRcPtr _uncachedConfig;
    // Counts reloadFile() calls, so that a processor built across one is not cached.
    U64 _reloadCount;
    std::string _source;
    std::string _directory;
    std::string _workingSpace;
    OCIO_NAMESPACE::ConstCPUProcessorRcPtr _workingToPicking;
    OCIO_NAMESPACE::ConstCPUProcessorRcPtr _pickingToWorking;
    mutable std::map<std::string, DisplayProcessorPtr> _displayCache;
    // Most recently used first; short enough to search.
    mutable std::list<std::pair<std::string, DisplayProcessorPtr>> _displayTailLru;
    struct TailRefusal {
        std::string key;
        DisplayProcessorPtr fallback;
        std::string error;
    };
    // Kept apart from _displayTailLru so that refusals never evict a working tail.
    mutable std::list<TailRefusal> _displayTailRefusals;
    mutable std::map<std::string, OCIO_NAMESPACE::ConstCPUProcessorRcPtr> _conversionCache;
    // Most recently used first; the map indexes the list by key.
    typedef std::list<std::pair<std::string, TransformProcessorPtr>> TransformLru;
    mutable TransformLru _transformLru;
    mutable std::unordered_map<std::string, TransformLru::iterator> _transformCache;
    bool _workingToXYZValid;
    double _workingToXYZMatrix[9];
    double _workingLuma[3];

    mutable QMutex _callbacksMutex;
    std::map<int, ConfigChangedCallback> _callbacks;
    int _nextCallbackId;
};

NATRON_NAMESPACE_EXIT

#endif // NATRON_ENGINE_PROJECTCOLORMANAGEMENT_H
