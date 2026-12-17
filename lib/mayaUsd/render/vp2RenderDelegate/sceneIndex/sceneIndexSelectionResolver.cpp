//
// Copyright 2026 Sony Interactive Entertainment
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.
// You may obtain a copy of the License at
//
//     http://www.apache.org/licenses/LICENSE-2.0
//
// Unless required by applicable law or agreed to in writing, software
// distributed under the License is distributed on an "AS IS" BASIS,
// WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
// See the License for the specific language governing permissions and
// limitations under the License.
//
#include "sceneIndexSelectionResolver.h"

#include <pxr/imaging/hd/instanceIndicesSchema.h>
#include <pxr/imaging/hd/instanceSchema.h>
#include <pxr/imaging/hd/instancerTopologySchema.h>
#include <pxr/imaging/hd/selectionSchema.h>
#include <pxr/imaging/hd/selectionsSchema.h>
#include <pxr/usdImaging/usdImaging/usdPrimInfoSchema.h>

#include <algorithm>

PXR_NAMESPACE_OPEN_SCOPE

void HdVP2SceneIndexSelectionResolver::Recorder::PrimsDirtied(
    const HdSceneIndexBase&,
    const DirtiedPrimEntries& entries)
{
    for (const DirtiedPrimEntry& entry : entries) {
        if (entry.dirtyLocators.Contains(HdSelectionsSchema::GetDefaultLocator())) {
            _prims.insert(entry.primPath);
        }
    }
}

#if PXR_VERSION >= 2608
namespace {

//! An instancer and the index of one of its prototypes.
using InstancerAndPrototype = std::pair<SdfPath, int>;

/*  Computes the instance ids VP2 highlights for a selected instanced prim.

    A selection says, for each instancing level above the prim, which
    instancer, which of its prototypes, and which of its instances are
    selected. VP2 doesn't use those instance numbers directly. HdVP2Mesh and
    HdVP2Instancer number only the instances the instancer actually draws:
    hidden instances are left out, and an instance's id is its position in that
    list of drawn instances. So, for an instancer that draws instances
    [0, 1, 3, 4] (instance 2 is hidden), selecting instance 3 gives id 2.

    With nested instancing, the ids of the levels are combined into one number,
    outermost level first: outer id * number of inner ids + inner id. With 10
    outer instances of 5 inner ones each, outer id 2 and inner id 1 give 11.

    Building the list of drawn instances reads every instance of the
    instancer, and every prim of a prototype needs the same list. So each list
    is built once per instancer and prototype, and kept for as long as this
    object lives: one addSelected call. Nothing has to be invalidated.
*/
class InstanceIdResolver
{
public:
    explicit InstanceIdResolver(const HdSceneIndexBaseRefPtr& sceneIndex)
        : _sceneIndex(sceneIndex)
    {
    }

    /*  The ids VP2 highlights for one selection of an instanced prim, or none
        if every selected instance is hidden.

        Only levels from first on are used. With first > 0, the ids are local
        to one instance of the level above, and stride receives how many ids
        that instance spans: its full ids are instanceId * stride + id. This
        lets one instance's result be reused for the other instances of its
        prototype.
    */
    VtIntArray resolve(
        const HdInstanceIndicesVectorSchema& nestedInstanceIndices,
        size_t                               first = 0,
        int*                                 stride = nullptr)
    {
        if (stride) {
            *stride = 1;
        }

        const size_t depth = nestedInstanceIndices.GetNumElements();
        if (depth == 0) {
            return {};
        }

        VtIntArray nestedIds({ 0 });
        for (size_t d = first; d < depth; ++d) {
            const HdInstanceIndicesSchema level = nestedInstanceIndices.GetElement(d);

            VtIntArray selected;
            if (const HdIntArrayDataSourceHandle selectedDs = level.GetInstanceIndices()) {
                selected = selectedDs->GetTypedValue(0.0f);
            }

            InstancerAndPrototype key;
            const bool            hasKey = instancerAndPrototype(level, &key);
            const VtIntArray&     drawn = hasKey ? drawnInstanceIndices(key) : _none;
            std::sort(selected.begin(), selected.end());
            VtIntArray ids;
            for (size_t i = 0; i < drawn.size(); ++i) {
                if (std::binary_search(selected.cbegin(), selected.cend(), drawn[i])) {
                    ids.push_back(static_cast<int>(i));
                }
            }
            const int count = static_cast<int>(drawn.size());
            if (stride) {
                *stride *= count;
            }

            // Every id selected so far times every id selected at this level.
            const size_t n = nestedIds.size();
            const size_t m = ids.size();
            VtIntArray   newIds(n * m);
            for (size_t i = 0; i < n; ++i) {
                const int base = count * nestedIds.AsConst()[i];
                for (size_t j = 0; j < m; ++j) {
                    newIds[i * m + j] = base + ids.AsConst()[j];
                }
            }
            nestedIds = std::move(newIds);
        }
        return nestedIds;
    }

    //! Reads a nesting level's instancer and prototype index. False if either
    //! is missing.
    static bool
    instancerAndPrototype(const HdInstanceIndicesSchema& level, InstancerAndPrototype* key)
    {
        const HdPathDataSourceHandle instancerDs = level.GetInstancer();
        const HdIntDataSourceHandle  prototypeIndexDs = level.GetPrototypeIndex();
        if (!instancerDs || !prototypeIndexDs) {
            return false;
        }
        key->first = instancerDs->GetTypedValue(0.0f);
        key->second = prototypeIndexDs->GetTypedValue(0.0f);
        return !key->first.IsEmpty();
    }

    //! The instances the instancer draws the prototype with, hidden ones left
    //! out, in id order. Built on first use, then reused.
    const VtIntArray& drawnInstanceIndices(const InstancerAndPrototype& key)
    {
        auto [drawn, inserted] = _drawn.try_emplace(key);
        if (inserted) {
            const HdInstancerTopologySchema topology = HdInstancerTopologySchema::GetFromParent(
                _sceneIndex->GetPrim(key.first).dataSource);
            if (const HdPathArrayDataSourceHandle prototypesDs = topology.GetPrototypes()) {
                const VtArray<SdfPath> prototypes = prototypesDs->GetTypedValue(0.0f);
                if (key.second >= 0 && static_cast<size_t>(key.second) < prototypes.size()) {
                    drawn->second
                        = topology.ComputeInstanceIndicesForProto(prototypes.AsConst()[key.second]);
                }
            }
        }
        return drawn->second;
    }

private:
    const VtIntArray                            _none;
    std::map<InstancerAndPrototype, VtIntArray> _drawn;
    HdSceneIndexBaseRefPtr                      _sceneIndex;
};

} // namespace
#endif // PXR_VERSION >= 2608

void HdVP2SceneIndexSelectionResolver::observe(
    const HdSceneIndexBaseRefPtr& selectionSceneIndex,
    ToIndexPathFunction           toIndexPath)
{
    _sceneIndex = selectionSceneIndex;
    _toIndexPath = std::move(toIndexPath);
    _sceneIndex->AddObserver(HdSceneIndexObserverPtr(&_recorder));
}

#if PXR_VERSION < 2608
void HdVP2SceneIndexSelectionResolver::setSelectedInstanceIdsFunction(
    SelectedInstanceIdsFunction selectedInstanceIds)
{
    _selectedInstanceIds = std::move(selectedInstanceIds);
}
#endif

bool HdVP2SceneIndexSelectionResolver::addKeptSelection(
    const SdfPath&              usdPath,
    const HdSelectionSharedPtr& result)
{
#if PXR_VERSION >= 2608
    _pendingInstance = nativeInstanceOf(usdPath);
    if (_pendingInstance) {
        const auto kept = _keptSelections.find(
            { _pendingInstance->instancer, _pendingInstance->prototypeIndex });
        if (kept != _keptSelections.end()) {
            if (kept->second) {
                addPrototypeSelection(*kept->second, _pendingInstance->instanceIndex, result);
                _pendingInstance.reset();
                return true;
            }
            _pendingInstance.reset();
        }
    }
#else
    (void)usdPath;
    (void)result;
#endif
    return false;
}

void HdVP2SceneIndexSelectionResolver::addSelected(
    const SdfPath&              pickedRprim,
    const HdSelectionSharedPtr& result)
{
#if PXR_VERSION >= 2608
    InstanceIdResolver instanceIdResolver(_sceneIndex);
#endif

    const SdfPathSet prims = _recorder.takePrims();
    for (const SdfPath& chainPath : prims) {
        const HdSelectionsSchema selections
            = HdSelectionsSchema::GetFromParent(_sceneIndex->GetPrim(chainPath).dataSource);
        if (!selections) {
            continue;
        }

        bool                    wholePrim = false;
        std::vector<VtIntArray> instanceIds;
        const size_t            count = selections.GetNumElements();
        for (size_t i = 0; i < count; ++i) {
            const HdSelectionSchema selection = selections.GetElement(i);

            // As in the observer, only whole prims are selected.
            const HdBoolDataSourceHandle fullySelected = selection.GetFullySelected();
            if (!fullySelected || !fullySelected->GetTypedValue(0.0f)) {
                continue;
            }

            const HdInstanceIndicesVectorSchema nested = selection.GetNestedInstanceIndices();
            if (nested.GetNumElements() == 0) {
                wholePrim = true;
                continue;
            }

            // Instance ids, nesting flattened outermost-first: the space
            // HdVP2Mesh and HdVP2Instancer index with.
#if PXR_VERSION >= 2608
            VtIntArray ids = instanceIdResolver.resolve(nested);
#else
            // Not the observer's: USD 26.05's computes them without the
            // instancers' masks.
            VtIntArray ids = _selectedInstanceIds(selection);
#endif
            // AddInstance reads an empty array as every instance. Selecting
            // only instances the mask hides produces one.
            if (!ids.empty()) {
                instanceIds.push_back(std::move(ids));
            }
        }

        // AddSelection selects the whole subtree, but a selected gprim
        // highlights alone, as with UsdImagingDelegate, even with gprims below
        // it. The copies of a prototype gprim it selects for the instancers
        // carry instance indices, and stay.
        if (!pickedRprim.IsEmpty() && chainPath != pickedRprim && instanceIds.empty()) {
            continue;
        }

        // The selection scene index holds chain paths, and VP2 compares
        // against rprim ids.
        const SdfPath indexPath = _toIndexPath(chainPath);
        if (wholePrim) {
            result->AddRprim(HdSelection::HighlightModeSelect, indexPath);
        }
        for (const VtIntArray& ids : instanceIds) {
            result->AddInstance(HdSelection::HighlightModeSelect, indexPath, ids);
        }
    }

#if PXR_VERSION >= 2608
    if (_pendingInstance) {
        _keptSelections.emplace(
            std::make_pair(_pendingInstance->instancer, _pendingInstance->prototypeIndex),
            readPrototypeSelection(prims, *_pendingInstance));
        _pendingInstance.reset();
    }
#endif
}

void HdVP2SceneIndexSelectionResolver::forgetRecorded() { _recorder.takePrims(); }

void HdVP2SceneIndexSelectionResolver::clearKeptSelections()
{
#if PXR_VERSION >= 2608
    _keptSelections.clear();
    _pendingInstance.reset();
#endif
}

#if PXR_VERSION >= 2608
std::optional<HdVP2SceneIndexSelectionResolver::NativeInstance>
HdVP2SceneIndexSelectionResolver::nativeInstanceOf(const SdfPath& usdPath) const
{
    // Same data UsdImagingSelectionSceneIndex reads to find the prototype.
    const HdInstanceSchema instance
        = HdInstanceSchema::GetFromParent(_sceneIndex->GetPrim(usdPath).dataSource);
    const HdPathDataSourceHandle instancerDs = instance.GetInstancer();
    const HdIntDataSourceHandle  prototypeIndexDs = instance.GetPrototypeIndex();
    const HdIntDataSourceHandle  instanceIndexDs = instance.GetInstanceIndex();
    if (!instancerDs || !prototypeIndexDs || !instanceIndexDs) {
        return std::nullopt;
    }
    const NativeInstance result { instancerDs->GetTypedValue(0.0f),
                                  prototypeIndexDs->GetTypedValue(0.0f),
                                  instanceIndexDs->GetTypedValue(0.0f) };
    if (result.instancer.IsEmpty()) {
        return std::nullopt;
    }

    // A point instancer prototype above the path adds selections that are not
    // shared between instances, so don't take the shortcut.
    for (SdfPath ancestor = usdPath.GetParentPath();
         !ancestor.IsEmpty() && !ancestor.IsAbsoluteRootPath();
         ancestor = ancestor.GetParentPath()) {
        if (UsdImagingUsdPrimInfoSchema::GetFromParent(_sceneIndex->GetPrim(ancestor).dataSource)
                .GetPiPropagatedPrototypes()) {
            return std::nullopt;
        }
    }
    return result;
}

std::optional<HdVP2SceneIndexSelectionResolver::PrototypeSelection>
HdVP2SceneIndexSelectionResolver::readPrototypeSelection(
    const SdfPathSet&     prims,
    const NativeInstance& instance) const
{
    InstanceIdResolver          instanceIds(_sceneIndex);
    const InstancerAndPrototype outerKey(instance.instancer, instance.prototypeIndex);
    const VtIntArray            outerSelected({ instance.instanceIndex });

    PrototypeSelection selection;
    for (const SdfPath& chainPath : prims) {
        const HdSelectionsSchema selections
            = HdSelectionsSchema::GetFromParent(_sceneIndex->GetPrim(chainPath).dataSource);
        if (!selections) {
            continue;
        }
        const SdfPath indexPath = _toIndexPath(chainPath);

        // Same entries, in the same order, as addSelected.
        const size_t count = selections.GetNumElements();
        for (size_t i = 0; i < count; ++i) {
            const HdSelectionSchema      entry = selections.GetElement(i);
            const HdBoolDataSourceHandle fullySelected = entry.GetFullySelected();
            if (!fullySelected || !fullySelected->GetTypedValue(0.0f)) {
                continue;
            }

            // Only shareable if the entry's outermost level is this instance.
            const HdInstanceIndicesVectorSchema nested = entry.GetNestedInstanceIndices();
            if (nested.GetNumElements() == 0) {
                return std::nullopt;
            }
            const HdInstanceIndicesSchema    outer = nested.GetElement(0);
            const HdIntArrayDataSourceHandle outerSelectedDs = outer.GetInstanceIndices();
            InstancerAndPrototype            key;
            if (!InstanceIdResolver::instancerAndPrototype(outer, &key) || key != outerKey
                || !outerSelectedDs || outerSelectedDs->GetTypedValue(0.0f) != outerSelected) {
                return std::nullopt;
            }

            PrototypeSelection::Entry shared { indexPath, {}, 1 };
            shared.innerIds = instanceIds.resolve(nested, 1, &shared.stride);
            selection.entries.push_back(std::move(shared));
        }
    }

    selection.outerInstanceIndices = instanceIds.drawnInstanceIndices(outerKey);
    return selection;
}

void HdVP2SceneIndexSelectionResolver::addPrototypeSelection(
    const PrototypeSelection&   selection,
    int                         instanceIndex,
    const HdSelectionSharedPtr& result)
{
    // The instance's ids at the outermost level.
    VtIntArray outerIds;
    for (size_t i = 0; i < selection.outerInstanceIndices.size(); ++i) {
        if (selection.outerInstanceIndices.AsConst()[i] == instanceIndex) {
            outerIds.push_back(static_cast<int>(i));
        }
    }

    for (const PrototypeSelection::Entry& entry : selection.entries) {
        const size_t n = outerIds.size();
        const size_t m = entry.innerIds.size();
        VtIntArray   ids(n * m);
        for (size_t i = 0; i < n; ++i) {
            const int base = entry.stride * outerIds.AsConst()[i];
            for (size_t j = 0; j < m; ++j) {
                ids[i * m + j] = base + entry.innerIds.AsConst()[j];
            }
        }
        // An empty array would mean "all instances" to AddInstance.
        if (ids.empty()) {
            continue;
        }
        result->AddInstance(HdSelection::HighlightModeSelect, entry.indexPath, ids);
    }
}
#endif // PXR_VERSION >= 2608

PXR_NAMESPACE_CLOSE_SCOPE
