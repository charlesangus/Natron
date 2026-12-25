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

#ifndef Engine_Nodes_Scene_PointInstanceEdit_h
#define Engine_Nodes_Scene_PointInstanceEdit_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <span>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include <pxr/base/gf/quatd.h>

#include "Engine/Nodes/Scene/UsdIncludes.h"
#include "Global/GlobalDefines.h"

NATRON_NAMESPACE_ENTER

/**
 * @brief Editing the instances of a point instancer as plain arrays: read every per-instance
 * attribute at one time, change, delete or duplicate instances, and collect the results over
 * time into what a layer authors. Nothing here holds a stage, a layer or a prim.
 *
 * Instances are named by key: their id when the instancer authors `ids`, else their index.
 *
 * A numeric element reads and writes as doubles: one per scalar, one per vector component, a
 * matrix row by row, and a quaternion as (x, y, z, w), its imaginary part first, as geometry's
 * orient holds it.
 **/
namespace PointInstanceEdit {
/**
 * @brief One per-instance attribute: a built-in one (positions, orientations, orientationsf,
 * scales, velocities, accelerations, angularVelocities, protoIndices, ids), a primvar of vertex
 * or varying interpolation, or any other array attribute with one element per instance.
 **/
struct InstanceArray {
    PXR_NS::TfToken name;
    // The array type.
    PXR_NS::SdfValueTypeName typeName;
    bool primvar = false;
    PXR_NS::TfToken interpolation;
    // Elements per instance.
    int elementSize = 1;
    // An indexed primvar, read flattened: its indices are blocked wherever values are authored.
    bool indexed = false;
    // Not on the instancer: authored with its type, and its interpolation for a primvar.
    bool created = false;
    bool modified = false;
    // A VtArray of count * elementSize elements.
    PXR_NS::VtValue values;
};

struct InstanceArrays {
    std::size_t count = 0;
    std::vector<InstanceArray> arrays;
    // Not one per instance: the keys of the hidden instances.
    PXR_NS::VtInt64Array invisibleIds;
    bool invisibleIdsModified = false;

    InstanceArray* find(const PXR_NS::TfToken& name);
    const InstanceArray* find(const PXR_NS::TfToken& name) const;

    // Whether the instancer authors one id per instance, which then are the keys.
    bool hasIds() const;

    // The key of every instance, in index order.
    std::vector<std::int64_t> getKeys() const;

    // Whether any array or invisibleIds changed since it was read.
    bool isModified() const;
};

/**
 * @brief Finds instances by key in one hash lookup each. Built once per arrays and rebuilt after
 * a delete or a duplicate.
 **/
class KeyIndex {
public:
    static constexpr std::size_t npos = static_cast<std::size_t>(-1);

    explicit KeyIndex(const InstanceArrays& arrays);

    // The index of the instance with key, or npos.
    std::size_t find(std::int64_t key) const;

private:
    bool _byIndex = true;
    std::size_t _count = 0;
    std::unordered_map<std::int64_t, std::size_t> _indices;
};

/**
 * @brief Reads every per-instance attribute of instancer at time. The instance count is that of
 * protoIndices. An array whose length does not match it is left out, with a warning, so that the
 * arrays edited together always stay in step.
 **/
void read(const PXR_NS::UsdPrim& instancer,
          PXR_NS::UsdTimeCode time,
          InstanceArrays* arrays,
          std::vector<std::string>* warnings);

/**
 * @brief The time samples inside interval of every attribute read() reads, with ids, invisibleIds
 * and primvar indices: sorted, each once. Empty when none varies.
 **/
std::vector<double> getAuthoredTimes(const PXR_NS::UsdPrim& instancer,
                                     const PXR_NS::GfInterval& interval);

// How many doubles one element of typeName (scalar or array) reads as; 0 for text types.
int getComponentCount(const PXR_NS::SdfValueTypeName& typeName);

// Whether one element of typeName is a string, token or asset path.
bool isTextType(const PXR_NS::SdfValueTypeName& typeName);

/**
 * @brief The array name names, added when missing with every element at its type's zero (identity
 * for quaternions and matrices). typeName may be the scalar or array type; a primvar gets vertex
 * interpolation. Null when typeName is not a type this edits, or names an array of another type.
 **/
InstanceArray* findOrAdd(InstanceArrays* arrays,
                         const PXR_NS::TfToken& name,
                         const PXR_NS::SdfValueTypeName& typeName,
                         std::string* errorMessage);

// Every element of array as doubles, getComponentCount() of them per element.
std::vector<double> getComponents(const InstanceArray& array);

// The elementSize elements of instance as doubles; empty when array has no such instance.
std::vector<double> getComponents(const InstanceArray& array,
                                  std::size_t instance);

/**
 * @brief Writes the elements of instances from values, getComponentCount() doubles per element
 * and elementSize elements per instance, or the same element to every slot when broadcast holds
 * one element's worth. Marks array modified only when a value changes. False for a text array.
 **/
bool setComponents(InstanceArray* array,
                   std::span<const std::size_t> instances,
                   std::span<const double> values,
                   bool broadcast);

// setComponents() for a string, token or asset path array, one text for every slot of instances.
bool setText(InstanceArray* array,
             std::span<const std::size_t> instances,
             const std::string& text);

// An instance's transform, as a row-vector matrix: scaled, then turned, then moved.
PXR_NS::GfMatrix4d getTransform(const InstanceArrays& arrays,
                                std::size_t index);

/**
 * @brief Moves each of instances by delta, after its own transform: its position moves as a point
 * and its rotation and scale are those of the combined matrix. A delta with shear or scale
 * off the instance's axes keeps the nearest rotation and the scale along the instance's axes.
 *
 * Velocities and accelerations change by delta's linear part, as positions' derivatives do;
 * angular velocities, axes in the instancer's space, turn with delta's rotation alone.
 * Orientations and scales the instancer lacks are added when a result needs them.
 **/
void transformInstances(InstanceArrays* arrays,
                        std::span<const std::size_t> instances,
                        const PXR_NS::GfMatrix4d& delta);

// As above, with deltas[i] for instances[i].
void transformInstances(InstanceArrays* arrays,
                        std::span<const std::size_t> instances,
                        std::span<const PXR_NS::GfMatrix4d> deltas);

// Absolute values for an instance's transform; what is unset is kept.
struct InstanceTransform {
    std::optional<PXR_NS::GfVec3d> position;
    std::optional<PXR_NS::GfQuatd> orientation;
    std::optional<PXR_NS::GfVec3d> scale;
};

// Sets transforms[i] on instances[i]; velocities are left as they are.
void setTransforms(InstanceArrays* arrays,
                   std::span<const std::size_t> instances,
                   std::span<const InstanceTransform> transforms);

// Adds the keys of instances to invisibleIds, or removes them when hidden is false.
void setHidden(InstanceArrays* arrays,
               std::span<const std::size_t> instances,
               bool hidden);

/**
 * @brief Removes the instances erased flags (count of them, non-zero to remove) from every array.
 * invisibleIds drops removed ids, or keeps indices following their instances when there are no ids.
 **/
void erase(InstanceArrays* arrays,
           const std::vector<char>& erased);

/**
 * @brief Appends a copy of each of sources, in order, to every array, and returns the index of the
 * first copy. A copy gets a new id, above every id, when there are ids, and is visible.
 **/
std::size_t duplicate(InstanceArrays* arrays,
                      std::span<const std::size_t> sources);

// One attribute as a layer authors it.
struct TimedAttribute {
    PXR_NS::TfToken name;
    PXR_NS::SdfValueTypeName typeName;
    bool primvar = false;
    PXR_NS::TfToken interpolation;
    int elementSize = 1;
    bool created = false;
    bool blocksIndices = false;
    // A single sample is authored as the default, which outweighs the input's time samples.
    std::vector<std::pair<double, PXR_NS::VtValue>> samples;
};

// What a layer authors on one instancer.
struct InstancerEdit {
    PXR_NS::SdfPath instancer;
    std::vector<TimedAttribute> attributes;
    bool authorsInvisibleIds = false;
    std::vector<std::pair<double, PXR_NS::VtInt64Array>> invisibleIds;
    // A moved or resized instancer's extent would be stale, so it is blocked.
    bool blocksExtent = false;
};

/**
 * @brief Gathers the edited arrays of one instancer at successive times into an InstancerEdit:
 * only attributes edited at some time are authored, at every time added, a sample equal to the
 * one before it dropped.
 **/
class EditCollector {
public:
    void add(double time,
             const InstanceArrays& arrays);

    // blocksExtent is set when the instancer authors an extent and positions, orientations,
    // scales or the count changed.
    InstancerEdit finish(const PXR_NS::SdfPath& instancer,
                         bool hasExtent) const;

private:
    struct Entry {
        TimedAttribute attribute;
        bool modified = false;
    };

    std::vector<Entry> _entries;
    std::unordered_map<PXR_NS::TfToken, std::size_t, PXR_NS::TfToken::HashFunctor> _byName;
    std::vector<std::pair<double, PXR_NS::VtInt64Array>> _invisibleIds;
    bool _invisibleIdsModified = false;
    bool _moved = false;
};

// All author() depends on.
U64 computeDigest(const InstancerEdit& edit);

// Authors edit into layer. False with *errorMessage set when USD refuses a spec.
bool author(const PXR_NS::SdfLayerHandle& layer,
            const InstancerEdit& edit,
            std::string* errorMessage);
} // namespace PointInstanceEdit

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Scene_PointInstanceEdit_h
