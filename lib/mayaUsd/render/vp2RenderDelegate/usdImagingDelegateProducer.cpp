//
// Copyright 2026 Autodesk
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
#include "usdImagingDelegateProducer.h"

#include "debugCodes.h"
#include "renderPassSupport.h"

#ifdef MAYAUSD_VP2_RENDER_PASS_FILTER
#include "renderPassResolver.h"
#endif

#include <pxr/base/tf/diagnostic.h>
#include <pxr/imaging/hd/filteringSceneIndex.h>
#include <pxr/imaging/hd/instancerTopologySchema.h>
#include <pxr/imaging/hd/mergingSceneIndex.h>
#include <pxr/imaging/hd/renderIndex.h>
#include <pxr/usd/usd/prim.h>
#include <pxr/usd/usd/stage.h>
#include <pxr/usdImaging/usdImaging/version.h>

#include <algorithm>
#include <unordered_map>

PXR_NAMESPACE_OPEN_SCOPE

HdVP2UsdImagingDelegateProducer::~HdVP2UsdImagingDelegateProducer()
{
#ifdef MAYAUSD_VP2_RENDER_PASS_FILTER
    // The render index holds the filter too, and can outlive this producer,
    // which one of its functions calls.
    if (_renderPassFilter) {
        _renderPassFilter->SetNativeInstanceFns(nullptr, nullptr);
    }
#endif
}

#ifdef MAYAUSD_VP2_RENDER_PASS_FILTER
namespace {

//! The first merging scene index found going up from a scene index, which from
//! the terminal scene index of a render index is the one that merges the
//! emulated prims with the inserted scene indices.
HdMergingSceneIndexRefPtr _FindMergingSceneIndex(const HdSceneIndexBaseRefPtr& sceneIndex)
{
    if (!sceneIndex) {
        return nullptr;
    }
    if (const auto merging = TfDynamic_cast<HdMergingSceneIndexRefPtr>(sceneIndex)) {
        return merging;
    }
    if (const auto filtering = TfDynamic_cast<HdFilteringSceneIndexBaseRefPtr>(sceneIndex)) {
        for (const HdSceneIndexBaseRefPtr& input : filtering->GetInputScenes()) {
            if (const auto found = _FindMergingSceneIndex(input)) {
                return found;
            }
        }
    }
    return nullptr;
}

} // namespace
#endif // MAYAUSD_VP2_RENDER_PASS_FILTER

void HdVP2UsdImagingDelegateProducer::Initialize(
    HdRenderIndex* renderIndex,
    const SdfPath& producerId,
    bool           displayUnloadedPrimsWithBounds)
{
    _renderIndex = renderIndex;
    _producerId = producerId;

#ifdef MAYAUSD_VP2_RENDER_PASS_FILTER
    // Before the delegate exists, so that the filter sees every prim it inserts.
    _InsertRenderPassFilter();
#endif

    _delegate.reset(new UsdImagingDelegate(renderIndex, producerId));

    // Must be set before the first Populate(), otherwise USD reports a coding
    // error and ignores it.
    _delegate->SetDisplayUnloadedPrimsWithBounds(displayUnloadedPrimsWithBounds);
}

bool HdVP2UsdImagingDelegateProducer::Populate(
    const UsdStageRefPtr& stage,
    const SdfPath&        rootPath,
    const SdfPathVector&  excludedPaths)
{
    if (!TF_VERIFY(_delegate) || !TF_VERIFY(stage)) {
        return false;
    }

    // Remove any excluded prims before populating.
    for (const auto& excludePrim : excludedPaths) {
        const SdfPath indexPath = ToIndexPath(excludePrim);
        if (_renderIndex->HasRprim(indexPath)) {
            _renderIndex->RemoveRprim(indexPath);
        }
    }

#ifdef MAYAUSD_VP2_RENDER_PASS_FILTER
    if (_renderPassFilter) {
        // The delegate draws the native instances that share a prototype with
        // one instancer, at the path of the first of them, with the geometry
        // of the prototype under it, and its instancers do not say where their
        // instances are. So the filter is told which paths those are, to leave
        // them to the instances, and where each instance is, to filter them
        // one by one.
        const UsdStageWeakPtr weakStage(stage);
        const SdfPath         producerId = _producerId;

        auto isNativeInstance = [weakStage, producerId](const SdfPath& path) {
            const UsdStageRefPtr usdStage = weakStage;
            if (!usdStage) {
                return false;
            }
            // The prims under the instancer are at paths the stage has no
            // prim at: the closest one tells.
            SdfPath usdPath = path.ReplacePrefix(producerId, SdfPath::AbsoluteRootPath());
            UsdPrim prim;
            for (; usdPath.IsPrimPath() && !prim; usdPath = usdPath.GetParentPath()) {
                prim = usdStage->GetPrimAtPath(usdPath);
            }
            return prim && (prim.IsInstance() || prim.IsInstanceProxy());
        };

        auto instancePaths
            = [this, isNativeInstance, weakStage, producerId](
                  const SdfPath& instancerPath, const SdfPath& prototypePath, size_t count) {
                  SdfPathVector        paths;
                  const UsdStageRefPtr usdStage = weakStage;
                  // A point instancer has no path for its instances.
                  if (!_delegate || !usdStage || !isNativeInstance(instancerPath)) {
                      return paths;
                  }
                  std::vector<int> indices(count);
                  for (size_t i = 0; i < count; ++i) {
                      indices[i] = int(i);
                  }
                  // Asked of the scene delegate itself: GetScenePrimPaths asks the filter.
                  paths = _delegate->GetScenePrimPaths(prototypePath, indices);
                  for (SdfPath& path : paths) {
                      if (path.IsEmpty()) {
                          continue;
                      }
                      // What it gives is the path of the geometry inside the
                      // instance. The instance is the outermost one it is in: it is
                      // filtered as one thing, as it is where instances are prims.
                      for (const SdfPath& prefix : path.GetPrefixes()) {
                          const UsdPrim prim = usdStage->GetPrimAtPath(prefix);
                          if (prim && prim.IsInstance()) {
                              path = prefix;
                              break;
                          }
                      }
                      path = path.ReplacePrefix(SdfPath::AbsoluteRootPath(), producerId);
                  }
                  return paths;
              };

        _renderPassFilter->SetNativeInstanceFns(isNativeInstance, instancePaths);
    }
#endif

    // The same prim ProxyShape()->usdPrim() resolves. An invalid prim is passed
    // through on purpose: UsdImagingDelegate reports it and populates nothing,
    // and Populate can only be called once per delegate, so returning false
    // here would retry, and report, on every frame.
    _delegate->Populate(stage->GetPrimAtPath(rootPath), excludedPaths);
    return true;
}

#ifdef MAYAUSD_VP2_RENDER_PASS_FILTER
void HdVP2UsdImagingDelegateProducer::_InsertRenderPassFilter()
{
    // A scene delegate has no scene index chain to put a filter in. But the
    // render index emulates the prims of its scene delegates as a scene index,
    // which it merges with the scene indices given to InsertSceneIndex. So the
    // emulated prims are taken out of that merge and put back in filtered.
    // Removing them first is what makes the filter wrap them: inserting it
    // alone would make it another input of the merge, which sees none of them.
    //
    // HdSceneIndexPluginRegistry would be the documented way in, but
    // HdRenderIndex only runs it for a render delegate with a display name,
    // which HdVP2RenderDelegate, constructed directly, does not have.
    if (!HdRenderIndex::IsSceneIndexEmulationEnabled()) {
        TF_WARN("Scene index emulation is disabled: the viewport does not preview render passes.");
        return;
    }

    const HdMergingSceneIndexRefPtr merging
        = _FindMergingSceneIndex(_renderIndex->GetTerminalSceneIndex());
    const std::vector<HdSceneIndexBaseRefPtr> inputs
        = merging ? merging->GetInputScenes() : std::vector<HdSceneIndexBaseRefPtr>();
    if (inputs.size() != 1) {
        TF_WARN(
            "Unexpected scene index layout in the render index (%zu merged scenes): the viewport "
            "does not preview render passes.",
            inputs.size());
        return;
    }

    const HdSceneIndexBaseRefPtr emulation = inputs.front();
    _renderPassFilter = HdVP2RenderPassSceneIndex::New(emulation);

    _renderIndex->RemoveSceneIndex(emulation);
    _renderIndex->InsertSceneIndex(_renderPassFilter, SdfPath::AbsoluteRootPath());

    TF_DEBUG(HDVP2_DEBUG_RENDER_PASS)
        .Msg("Inserted the render pass filter over '%s'\n", emulation->GetDisplayName().c_str());
}

void HdVP2UsdImagingDelegateProducer::SetRenderPassCollections(
    const HdVP2RenderPassCollections& collections)
{
    if (!_renderPassFilter) {
        return;
    }

    // The delegate puts every prim under its id, which the expressions, on
    // stage paths, would never match.
    _renderPassFilter->SetCollections(HdVP2RenderPassResolver::Rebase(collections, _producerId));
}
#endif // MAYAUSD_VP2_RENDER_PASS_FILTER

void HdVP2UsdImagingDelegateProducer::ApplyPendingUpdates()
{
    // The scene delegate applies stage edits through its own notice handling.
}

bool HdVP2UsdImagingDelegateProducer::FlushDeferredUpdates()
{
    // Marks go straight to HdChangeTracker, which syncs them within the same
    // SyncAll when raised during sprim sync, so nothing is ever withheld.
    return false;
}

void HdVP2UsdImagingDelegateProducer::SetTime(const UsdTimeCode& timeCode)
{
    _delegate->SetTime(timeCode);
}

UsdTimeCode HdVP2UsdImagingDelegateProducer::GetTime() const { return _delegate->GetTime(); }

void HdVP2UsdImagingDelegateProducer::SetRootTransform(const GfMatrix4d& transform)
{
    _delegate->SetRootTransform(transform);
}

GfMatrix4d HdVP2UsdImagingDelegateProducer::GetRootTransform() const
{
    return _delegate->GetRootTransform();
}

void HdVP2UsdImagingDelegateProducer::SetRootVisibility(bool visible)
{
    _delegate->SetRootVisibility(visible);
}

bool HdVP2UsdImagingDelegateProducer::GetRootVisibility() const
{
    return _delegate->GetRootVisibility();
}

void HdVP2UsdImagingDelegateProducer::SetRefineLevelFallback(int level)
{
    _delegate->SetRefineLevelFallback(level);
}

int HdVP2UsdImagingDelegateProducer::GetRefineLevelFallback() const
{
    return _delegate->GetRefineLevelFallback();
}

SdfPath HdVP2UsdImagingDelegateProducer::ToIndexPath(const SdfPath& usdPath) const
{
    return _delegate->ConvertCachePathToIndexPath(usdPath);
}

bool HdVP2UsdImagingDelegateProducer::_GetMaskedInstanceIndices(
    const SdfPath& rprimId,
    VtIntArray*    drawn,
    VtIntArray*    given) const
{
#ifndef MAYAUSD_VP2_RENDER_PASS_FILTER
    // Nothing masks instances: the scene delegate numbers what is drawn.
    (void)rprimId;
    (void)drawn;
    (void)given;
    return false;
#else
    if (!_renderPassFilter || !_renderPassFilter->GetCollections().active) {
        return false;
    }
    const SdfPath instancerId = _delegate->GetInstancerId(rprimId);
    if (instancerId.IsEmpty()) {
        return false;
    }
    // What is drawn is what the filter leaves of what the scene delegate
    // gives: nothing after the filter masks instances.
    HdInstancerTopologySchema topology = HdInstancerTopologySchema::GetFromParent(
        _renderPassFilter->GetPrim(instancerId).dataSource);
    if (!topology) {
        return false;
    }
    *drawn = topology.ComputeInstanceIndicesForProto(rprimId);
    *given = _delegate->GetInstanceIndices(instancerId, rprimId);
    return drawn->size() != given->size();
#endif // MAYAUSD_VP2_RENDER_PASS_FILTER
}

namespace {

//! Turns the numbers of instances among those of one list into their numbers
//! among those of the other. An instance that is not in the other list gets -1.
void _RenumberInstances(const VtIntArray& from, const VtIntArray& to, std::vector<int>& numbers)
{
    // One number is not worth a table.
    if (numbers.size() == 1) {
        int& number = numbers[0];
        if (number >= 0 && size_t(number) < from.size()) {
            const auto found = std::find(to.begin(), to.end(), from[number]);
            number = (found == to.end()) ? -1 : int(found - to.begin());
        }
        return;
    }

    // The rprims ask for all their instances at once: where each instance is
    // in the other list is looked up, not searched for, so that the cost stays
    // proportional to the number of instances.
    std::unordered_map<int, int> positions;
    positions.reserve(to.size());
    for (size_t i = 0; i < to.size(); ++i) {
        positions.emplace(to[i], int(i));
    }
    for (int& number : numbers) {
        if (number < 0 || size_t(number) >= from.size()) {
            continue;
        }
        const auto found = positions.find(from[number]);
        number = (found == positions.end()) ? -1 : found->second;
    }
}

} // namespace

// Resolves an rprimId and instanceIndex back to the original USD gprim and instance index.
// see UsdImagingDelegate::GetScenePrimPath.
// This version works against all the older versions of USD we care about. Once those old
// versions go away, and we only support USD_IMAGING_API_VERSION >= 14 then we can remove
// this function.
SdfPath HdVP2UsdImagingDelegateProducer::GetScenePrimPath(
    const SdfPath&      rprimId,
    int                 drawnInstanceIndex,
    HdInstancerContext* instancerContext) const
{
    int instanceIndex = drawnInstanceIndex;
    if (instanceIndex >= 0) {
        VtIntArray drawn, given;
        if (_GetMaskedInstanceIndices(rprimId, &drawn, &given)) {
            std::vector<int> numbers { instanceIndex };
            _RenumberInstances(drawn, given, numbers);
            if (numbers[0] >= 0) {
                instanceIndex = numbers[0];
            }
        }
    }

#if defined(USD_IMAGING_API_VERSION) && USD_IMAGING_API_VERSION >= 16
    // Can no longer pass ALL_INSTANCES as the instanceIndex
    SdfPath usdPath = (instanceIndex == UsdImagingDelegate::ALL_INSTANCES)
        ? rprimId.ReplacePrefix(_delegate->GetDelegateID(), SdfPath::AbsoluteRootPath())
        : _delegate->GetScenePrimPath(rprimId, instanceIndex, instancerContext);
#elif defined(USD_IMAGING_API_VERSION) && USD_IMAGING_API_VERSION >= 14
    SdfPath       usdPath = _delegate->GetScenePrimPath(rprimId, instanceIndex, instancerContext);
#elif defined(USD_IMAGING_API_VERSION) && USD_IMAGING_API_VERSION >= 13
    SdfPath usdPath = _delegate->GetScenePrimPath(rprimId, instanceIndex);
#else
    SdfPath indexPath;
    if (drawInstID > 0) {
        indexPath = _delegate->GetPathForInstanceIndex(rprimId, instanceIndex, nullptr);
    } else {
        indexPath = rprimId;
    }

    SdfPath usdPath = _delegate->ConvertIndexPathToCachePath(indexPath);

    // Examine the USD path. If it is not a valid prim path, the selection hit is from a single
    // instance Rprim and indexPath is actually its instancer Rprim id. In this case we should
    // call GetPathForInstanceIndex() using 0 as the instance index.
    if (!usdPath.IsPrimPath()) {
        indexPath = _delegate->GetPathForInstanceIndex(rprimId, 0, nullptr);
        usdPath = _delegate->ConvertIndexPathToCachePath(indexPath);
    }

    // The "Instances" point instances pick mode is not supported for
    // USD_IMAGING_API_VERSION < 14 (core USD versions earlier than 20.08), so
    // no using instancerContext here.
#endif

    return usdPath;
}

SdfPathVector HdVP2UsdImagingDelegateProducer::GetScenePrimPaths(
    const SdfPath&          rprimId,
    const std::vector<int>& instanceIndexes) const
{
#if defined(USD_IMAGING_API_VERSION) && USD_IMAGING_API_VERSION >= 17
    VtIntArray drawn, given;
    if (_GetMaskedInstanceIndices(rprimId, &drawn, &given)) {
        std::vector<int> numbers = instanceIndexes;
        _RenumberInstances(drawn, given, numbers);
        return _delegate->GetScenePrimPaths(rprimId, numbers);
    }
    return _delegate->GetScenePrimPaths(rprimId, instanceIndexes);
#else
    SdfPathVector usdPaths;
    usdPaths.reserve(instanceIndexes.size());
    for (int instanceIndex : instanceIndexes) {
        usdPaths.emplace_back(GetScenePrimPath(rprimId, instanceIndex, nullptr));
    }
    return usdPaths;
#endif
}

void HdVP2UsdImagingDelegateProducer::PopulateSelection(
    const SdfPath&              usdPath,
    int                         instanceIndex,
    const HdSelectionSharedPtr& result)
{
    SdfPath path = usdPath;

#if !defined(USD_IMAGING_API_VERSION) || USD_IMAGING_API_VERSION < 11
    path = _delegate->ConvertCachePathToIndexPath(path);
#endif

#ifdef MAYAUSD_VP2_RENDER_PASS_FILTER
    if (!_renderPassFilter || !_renderPassFilter->GetCollections().active) {
#endif
        _delegate->PopulateSelection(HdSelection::HighlightModeSelect, path, instanceIndex, result);
        return;
#ifdef MAYAUSD_VP2_RENDER_PASS_FILTER
    }
#endif

#ifdef MAYAUSD_VP2_RENDER_PASS_FILTER

    // The scene delegate numbers the instances it gives, and VP2 the ones it
    // draws, of which the render pass filter can have masked some.
    const HdSelection::HighlightMode mode = HdSelection::HighlightModeSelect;
    const HdSelectionSharedPtr       found = std::make_shared<HdSelection>();
    _delegate->PopulateSelection(mode, path, instanceIndex, found);

    for (const SdfPath& rprimId : found->GetSelectedPrimPaths(mode)) {
        const HdSelection::PrimSelectionState* state = found->GetPrimSelectionState(mode, rprimId);
        if (!state) {
            continue;
        }

        VtIntArray drawn, given;
        const bool masked = _GetMaskedInstanceIndices(rprimId, &drawn, &given);

        bool added = false;
        for (const VtIntArray& instanceIndices : state->instanceIndices) {
            if (!masked) {
                result->AddInstance(mode, rprimId, instanceIndices);
                added = true;
                continue;
            }
            std::vector<int> numbers(instanceIndices.begin(), instanceIndices.end());
            _RenumberInstances(given, drawn, numbers);
            VtIntArray drawnIndices;
            for (int number : numbers) {
                if (number >= 0) {
                    drawnIndices.push_back(number);
                }
            }
            // An instance that is not drawn has nothing to highlight.
            if (!drawnIndices.empty()) {
                result->AddInstance(mode, rprimId, drawnIndices);
                added = true;
            }
        }
        for (const VtIntArray& elementIndices : state->elementIndices) {
            result->AddElements(mode, rprimId, elementIndices);
            added = true;
        }
        for (const VtIntArray& edgeIndices : state->edgeIndices) {
            result->AddEdges(mode, rprimId, edgeIndices);
            added = true;
        }
        for (const VtIntArray& pointIndices : state->pointIndices) {
            result->AddPoints(mode, rprimId, pointIndices);
            added = true;
        }
        if (state->fullySelected || (!added && state->instanceIndices.empty())) {
            result->AddRprim(mode, rprimId);
        }
    }
#endif // MAYAUSD_VP2_RENDER_PASS_FILTER
}

void HdVP2UsdImagingDelegateProducer::ClearSelection()
{
    // The Hydra 1.0 delegate manages selection internally through PopulateSelection.
    // No explicit clearing needed.
}

// UsdImagingDelegate is a legacy scene delegate, so its prims are in the render
// index's HdLegacyPrimSceneIndex whether or not emulation is on. The change
// tracker reaches them either way.
void HdVP2UsdImagingDelegateProducer::MarkRprimDirty(const SdfPath& indexPath, HdDirtyBits bits)
{
    if (_renderIndex && _renderIndex->HasRprim(indexPath)) {
        _renderIndex->GetChangeTracker().MarkRprimDirty(indexPath, bits);
    }
}

void HdVP2UsdImagingDelegateProducer::MarkSprimDirty(const SdfPath& indexPath, HdDirtyBits bits)
{
    if (_renderIndex) {
        _renderIndex->GetChangeTracker().MarkSprimDirty(indexPath, bits);
    }
}

HdSceneDelegate* HdVP2UsdImagingDelegateProducer::GetSceneDelegate() const
{
    return _delegate.get();
}

UsdImagingDelegate* HdVP2UsdImagingDelegateProducer::GetUsdImagingDelegate() const
{
    return _delegate.get();
}

PXR_NAMESPACE_CLOSE_SCOPE
