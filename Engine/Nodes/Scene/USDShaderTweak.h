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

#ifndef Engine_Nodes_Scene_USDShaderTweak_h
#define Engine_Nodes_Scene_USDShaderTweak_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <atomic>
#include <functional>
#include <mutex>
#include <string>
#include <vector>

#include "Engine/EngineFwd.h"
#include "Engine/Nodes/NativeEffectBase.h"
#include "Engine/Nodes/Scene/PrimSelector.h"
#include "Serialization/SerializationFwd.h"

// Free of USD, like every node header.

#define PLUGINID_NATRON_USDSHADERTWEAK "USDShaderTweak"

#define kUSDShaderTweakParamMaterialPattern "materialPattern"
#define kUSDShaderTweakParamIgnoreMissing "ignoreMissing"
#define kUSDShaderTweakParamTweaks "tweaks"
#define kUSDShaderTweakParamTweakList "tweakList"
#define kUSDShaderTweakParamAddTweak "addTweak"
#define kUSDShaderTweakParamPickInput "pickInput"

// A row's knobs are named tweak<id><suffix>.
#define kUSDShaderTweakRowPrefix "tweak"
#define kUSDShaderTweakRowEnabled "Enabled"
#define kUSDShaderTweakRowShader "Shader"
#define kUSDShaderTweakRowInput "Input"
#define kUSDShaderTweakRowMode "Mode"
#define kUSDShaderTweakRowValue "Value"
#define kUSDShaderTweakRowRemove "Remove"
#define kUSDShaderTweakRowImage "Image"

#define kUSDShaderTweakInputScene 0
// The Image inputs follow the Scene input: Image 1 is input 1.
#define kUSDShaderTweakImageInputCount 4

NATRON_NAMESPACE_ENTER

class USDShaderTweakRowCommand;

/**
 * @brief Edits the inputs of the shaders of the materials a pattern matches, as overs in the
 * node's layer: one row per input, replacing its value, adding to it or multiplying it, rows on
 * the same input applying in list order.
 **/
class USDShaderTweak
    : public NativeEffectBase {
public:
    static constexpr InputSpec kInputs[] = {
        InputSpec { .label = "Scene", .kind = eDataKindScene, .optional = true },
        InputSpec { .label = "Image 1", .kind = eDataKindImage, .role = InputRole::Aux, .optional = true, .time = InputTime::Any },
        InputSpec { .label = "Image 2", .kind = eDataKindImage, .role = InputRole::Aux, .optional = true, .time = InputTime::Any },
        InputSpec { .label = "Image 3", .kind = eDataKindImage, .role = InputRole::Aux, .optional = true, .time = InputTime::Any },
        InputSpec { .label = "Image 4", .kind = eDataKindImage, .role = InputRole::Aux, .optional = true, .time = InputTime::Any },
    };

    static constexpr NodeSpec kNodeSpec = {
        .id = PLUGINID_NATRON_USDSHADERTWEAK,
        .label = "USDShaderTweak",
        .description = "Replace, add to or multiply the inputs of the shaders of the materials a pattern matches, or point "
                       "their texture files at the images on the Image inputs.",
        .grouping = PLUGIN_GROUP_USD_MATERIALS,
        .majorVersion = 1,
        .minorVersion = 0,
        .icon = NATRON_IMAGES_PATH "NativeNodes/USDShaderTweak.png",
        .isWriter = false,
        .outputKind = eDataKindScene,
        .inputs = kInputs,
    };

    static EffectInstance* BuildEffect(NodePtr node)
    {
        return new USDShaderTweak(node);
    }

    enum ModeEnum {
        eModeReplace = 0,
        eModeAdd,
        eModeMultiply,
        // The input, a texture file, reads the image on the row's Image input instead.
        eModeSwapImage
    };

    // Opens the input picker for the node; the GUI installs it so the engine has no GUI dependency.
    using PickHandler = std::function<void(const NodePtr& node)>;

    static void setPickHandler(const PickHandler& handler);

    explicit USDShaderTweak(NodePtr node);

    virtual ~USDShaderTweak();

    /**
     * @brief Appends a row for the input named input (without "inputs:") of the shader at shader,
     * relative to the material, empty for the material's own interface inputs. The row's Value
     * knob is of the Sdf value type typeName, a float one when no knob maps typeName. An empty
     * typeName gives a float row that takes the input's type once a render finds the input.
     * numbers (one per dimension) or, for a string or asset type, text set its value. Returns the
     * row's id. Main thread only.
     **/
    int addTweak(const std::string& shader,
                 const std::string& input,
                 const std::string& typeName,
                 const std::vector<double>& numbers = std::vector<double>(),
                 const std::string& text = std::string());

    /**
     * @brief Appends a row swapping the texture file input named input of the shader at shader for
     * the image on Image input image (1 for Image 1). Returns the row's id. Main thread only.
     **/
    int addImageSwap(const std::string& shader,
                     const std::string& input,
                     int image);

    /**
     * @brief Whether a swap row can put an image on the input named input, without "inputs:", of
     * type typeName (an Sdf value type name) on a shader whose info:id is shaderId: an asset input,
     * or a string input the shader's manifest says is an image file. Any thread.
     **/
    static bool acceptsImageSwap(const std::string& shaderId,
                                 const std::string& typeName,
                                 const std::string& input);

    // Main thread only.
    void removeTweak(int id);

    // Main thread only: pushes the undo step of the row id just added, which removes it on undo.
    void pushAddTweakUndo(int id);

    // Main thread only: rebuilds the row's Value knob for typeName, keeping its place.
    bool setTweakType(int id,
                      const std::string& typeName);

    // The rows' ids, in list order.
    std::vector<int> getTweakIds() const;

    // The Sdf value type the row's Value knob is built for, empty for no such row.
    std::string getTweakType(int id) const;

    static std::string getRowKnobName(int id,
                                      const char* suffix);

    /**
     * @brief For tests: called on the evaluating thread once a render has read the rows' knobs and
     * before it authors its layer. An empty hook removes it.
     **/
    static void setRowsReadHookForTesting(const std::function<void()>& hook);

private:
    friend class USDShaderTweakRowCommand;

    struct Row {
        int id = 0;
        std::string typeName;
        // Whether the type follows the input's: its Shader or Input changed since its type was set.
        bool typePending = false;
        // Moves on each Shader or Input edit, so that a type found for an earlier input is dropped.
        int typeGeneration = 0;
        KnobSeparatorWPtr header;
        KnobBoolWPtr enabled;
        KnobStringWPtr shader;
        KnobStringWPtr input;
        KnobChoiceWPtr mode;
        KnobButtonWPtr remove;
        KnobIWPtr value;
        KnobChoiceWPtr image;
    };

    struct RowSpec {
        int id = 0;
        std::string typeName;
    };

    // A row's place in the list and its knobs' values, for undo.
    struct RowSnapshot;

    virtual const NodeSpec* nodeSpec() const OVERRIDE FINAL WARN_UNUSED_RETURN;

    virtual void initializeKnobs() OVERRIDE FINAL;

    virtual bool knobChanged(KnobI* k,
                             ValueChangedReasonEnum reason,
                             ViewSpec view,
                             double time,
                             bool originatedFromMainThread) OVERRIDE FINAL;

    virtual void onKnobsAboutToBeLoaded(const Serialization::NodeSerializationPtr& serialization) OVERRIDE FINAL;

    virtual void onKnobsLoaded() OVERRIDE FINAL;

    virtual void onInputChanged(int inputNo) OVERRIDE FINAL;

    virtual void onInputSourceDeleted(int inputNo,
                                      const std::string& sourceName) OVERRIDE FINAL;

    virtual StatusEnum renderScene(const SceneRenderActionArgs& args,
                                   ScenePayload* outputScene,
                                   std::string* errorMessage) OVERRIDE FINAL WARN_UNUSED_RETURN;

    static std::vector<RowSpec> decodeTweakList(const std::string& text);

    static std::string encodeTweakList(const std::vector<RowSpec>& rows);

    // Makes the rows those of specs, keeping the knobs (and values) of rows whose id and type stay.
    void applyTweakList(const std::vector<RowSpec>& specs);

    // Places the row's knobs before the knob before, at the end of the Tweaks group when null.
    Row createRow(int id,
                  const std::string& typeName,
                  const KnobIPtr& before);

    KnobIPtr createValueKnob(int id,
                             const std::string& typeName,
                             std::string* builtType);

    void deleteRow(const Row& row);

    // Shows the Image knob of a swap row in place of its Value knob.
    void refreshRowVisibility(const Row& row);

    void scheduleGuiRefresh();

    // Any thread: retypes the row id to typeName on the main thread, unless its input changed since.
    void postTweakType(int id,
                       int generation,
                       const std::string& typeName);

    bool captureRow(int id,
                    RowSnapshot* snapshot);

    void restoreRow(const RowSnapshot& snapshot);

    void removeTweakWithUndo(int id);

    PrimSelector _materialPattern;
    KnobBoolWPtr _ignoreMissing;
    KnobGroupWPtr _tweaksGroup;
    KnobStringWPtr _tweakList;
    KnobButtonWPtr _addTweak;
    KnobButtonWPtr _pickInput;
    PrimPatternCache _matches;

    mutable std::mutex _rowsLock;
    // Under _rowsLock: renders read them while the main thread edits the list.
    std::vector<Row> _rows;
    int _nextId;
    bool _applying;
    std::atomic<bool> _guiRefreshPending;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Scene_USDShaderTweak_h
