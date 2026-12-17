//
// Copyright 2024 Pixar
//
// Licensed under the terms set forth in the LICENSE.txt file available at
// https://openusd.org/license.
//
// Modifications copyright 2026 Autodesk
//
// The change processing is derived from the hdPrman render pass scene index
// (renderPassVisibilityAndMatteSceneIndexPlugin.cpp) and from
// HdsiRenderPassPruneSceneIndex.
//
#include "renderPassSceneIndex.h"

#include "../renderPassSupport.h"

#ifdef MAYAUSD_VP2_RENDER_PASS_FILTER

#include "../debugCodes.h"

#include <pxr/base/gf/vec3f.h>
#include <pxr/base/vt/array.h>
#include <pxr/imaging/hd/dataSource.h>
#include <pxr/imaging/hd/instancedBySchema.h>
#include <pxr/imaging/hd/instancerTopologySchema.h>
#include <pxr/imaging/hd/materialBindingsSchema.h>
#include <pxr/imaging/hd/overlayContainerDataSource.h>
#include <pxr/imaging/hd/primvarSchema.h>
#include <pxr/imaging/hd/primvarsSchema.h>
#include <pxr/imaging/hd/retainedDataSource.h>
#include <pxr/imaging/hd/sceneIndexPrimView.h>
#include <pxr/imaging/hd/tokens.h>
#include <pxr/imaging/hd/visibilitySchema.h>
#include <pxr/usdImaging/usdImaging/usdPrimInfoSchema.h>

#include <algorithm>

PXR_NAMESPACE_OPEN_SCOPE

namespace {

//! Colour of the prims in the matte collection. Not a holdout preview, which the
//! viewport cannot show: it only tells which prims are matte.
const GfVec3f kMatteColor(0.0f, 1.0f, 0.0f);

bool _IsGeometryType(const TfToken& primType)
{
    // The implicit surfaces are not gprims for HdPrimTypeIsGprim, and they
    // reach this scene index before they are turned into meshes.
    return HdPrimTypeIsGprim(primType) || primType == HdPrimTypeTokens->cone
        || primType == HdPrimTypeTokens->cylinder || primType == HdPrimTypeTokens->sphere
        || primType == HdPrimTypeTokens->capsule || primType == HdPrimTypeTokens->cube
        || primType == HdPrimTypeTokens->plane || primType == HdPrimTypeTokens->nurbsPatch
        || primType == HdPrimTypeTokens->nurbsCurves;
}

//! The prim types the visibility collections apply to: the renderable contents
//! of the scene, "such as geometry and lights", as UsdRenderPass states. The
//! lights and light filters are there so that the scene is the one any Hydra
//! renderer would get: VP2 draws neither, so hiding them shows nothing.
bool _IsRenderableType(const TfToken& primType)
{
    return _IsGeometryType(primType) || HdPrimTypeIsLight(primType)
        || primType == HdPrimTypeTokens->lightFilter;
}

//! The instancer of an instanced prim. Empty if it is not instanced.
SdfPath _Instancer(const HdContainerDataSourceHandle& primSource)
{
    if (const HdInstancedBySchema instancedBy = HdInstancedBySchema::GetFromParent(primSource)) {
        if (const HdPathArrayDataSourceHandle pathsDs = instancedBy.GetPaths()) {
            const VtArray<SdfPath> paths = pathsDs->GetTypedValue(0.0f);
            if (!paths.empty()) {
                return paths[0];
            }
        }
    }
    return SdfPath();
}

//! Whether a prim of the stage scene index is a native instance.
bool _IsNativeInstancePrim(const HdContainerDataSourceHandle& primSource)
{
    const HdPathDataSourceHandle prototypeDs
        = UsdImagingUsdPrimInfoSchema::GetFromParent(primSource).GetNiPrototypePath();
    return prototypeDs && !prototypeDs->GetTypedValue(0.0f).IsEmpty();
}

//! Whether a prim has geom subsets, which are prims under it.
bool _HasGeomSubsets(const HdSceneIndexBaseRefPtr& sceneIndex, const SdfPath& primPath)
{
    for (const SdfPath& childPath : sceneIndex->GetChildPrimPaths(primPath)) {
        if (sceneIndex->GetPrim(childPath).primType == HdPrimTypeTokens->geomSubset) {
            return true;
        }
    }
    return false;
}

//! How deep instancers are followed, should they ever refer to each other.
constexpr int kMaxInstancingDepth = 16;

bool _Matches(const std::optional<HdCollectionExpressionEvaluator>& eval, const SdfPath& primPath)
{
    return eval && eval->Match(primPath);
}

void _Compile(
    const HdSceneIndexBaseRefPtr&                   sceneIndex,
    const SdfPathExpression&                        expr,
    std::optional<HdCollectionExpressionEvaluator>* eval)
{
    eval->reset();
    if (!expr.IsEmpty()) {
        *eval = HdCollectionExpressionEvaluator(sceneIndex, expr);
    }
}

const HdContainerDataSourceHandle& _InvisibleDataSource()
{
    static const HdContainerDataSourceHandle invisDs = HdRetainedContainerDataSource::New(
        HdVisibilitySchema::GetSchemaToken(),
        HdVisibilitySchema::Builder()
            .SetVisibility(HdRetainedTypedSampledDataSource<bool>::New(false))
            .Build());
    return invisDs;
}

//! A constant primvar, which also hides the indices an indexed primvar it
//! replaces would otherwise leave behind.
HdContainerDataSourceHandle
_ConstantPrimvar(const HdSampledDataSourceHandle& value, const TfToken& role)
{
    return HdRetainedContainerDataSource::New(
        HdPrimvarSchemaTokens->primvarValue,
        value,
        HdPrimvarSchemaTokens->indexedPrimvarValue,
        HdBlockDataSource::New(),
        HdPrimvarSchemaTokens->indices,
        HdBlockDataSource::New(),
        HdPrimvarSchemaTokens->interpolation,
        HdPrimvarSchema::BuildInterpolationDataSource(HdPrimvarSchemaTokens->constant),
        HdPrimvarSchemaTokens->role,
        HdPrimvarSchema::BuildRoleDataSource(role));
}

//! No material and a constant displayColor, which is what makes VP2 draw the
//! prim with its fallback shader in that colour.
const HdContainerDataSourceHandle& _MatteDataSource()
{
    static const HdContainerDataSourceHandle matteDs = HdRetainedContainerDataSource::New(
        HdMaterialBindingsSchema::GetSchemaToken(),
        HdBlockDataSource::New(),
        HdPrimvarsSchema::GetSchemaToken(),
        HdRetainedContainerDataSource::New(
            HdTokens->displayColor,
            _ConstantPrimvar(
                HdRetainedTypedSampledDataSource<VtArray<GfVec3f>>::New(
                    VtArray<GfVec3f> { kMatteColor }),
                HdPrimvarSchemaTokens->color),
            HdTokens->displayOpacity,
            _ConstantPrimvar(
                HdRetainedTypedSampledDataSource<VtArray<float>>::New(VtArray<float> { 1.0f }),
                TfToken())));
    return matteDs;
}

//! No material, for the subsets of a matte mesh: a subset draws its faces with
//! the material it binds, whatever the mesh binds, and without one its faces
//! are drawn as the rest of the mesh is.
const HdContainerDataSourceHandle& _NoMaterialDataSource()
{
    static const HdContainerDataSourceHandle noMaterialDs = HdRetainedContainerDataSource::New(
        HdMaterialBindingsSchema::GetSchemaToken(), HdBlockDataSource::New());
    return noMaterialDs;
}

//! What VP2 has to look at again when a prim becomes matte or stops being so.
//! The material binding is what makes it pick a shader again.
const HdDataSourceLocatorSet& _MatteLocators()
{
    static const HdDataSourceLocatorSet locators { HdPrimvarsSchema::GetDefaultLocator(),
                                                   HdMaterialBindingsSchema::GetDefaultLocator() };
    return locators;
}

} // namespace

void HdVP2RenderPassSceneIndex::_State::Compile(const HdSceneIndexBaseRefPtr& sceneIndex)
{
    if (!collections.active) {
        pruneEval.reset();
        renderVisibilityEval.reset();
        cameraVisibilityEval.reset();
        matteEval.reset();
        return;
    }
    _Compile(sceneIndex, collections.prune, &pruneEval);
    _Compile(sceneIndex, collections.renderVisibility, &renderVisibilityEval);
    _Compile(sceneIndex, collections.cameraVisibility, &cameraVisibilityEval);
    _Compile(sceneIndex, collections.matte, &matteEval);
}

bool HdVP2RenderPassSceneIndex::_State::_MatchesPrune(
    const SdfPath& primPath,
    bool           exemptNativeInstances) const
{
    if (!pruneEval) {
        return false;
    }
    const bool exempt = exemptNativeInstances && isNativeInstance;
    // Pruning removes a subtree, whereas an expression may only match its root.
    for (SdfPath path = primPath; path.IsPrimPath(); path = path.GetParentPath()) {
        if (pruneEval->Match(path) && !(exempt && isNativeInstance(path))) {
            return true;
        }
    }
    return false;
}

bool HdVP2RenderPassSceneIndex::_State::IsPruneRoot(const SdfPath& primPath) const
{
    return pruneEval && pruneEval->Match(primPath)
        && !(isNativeInstance && isNativeInstance(primPath));
}

bool HdVP2RenderPassSceneIndex::_State::_IsHiddenNativeInstance(
    const SdfPath&                primPath,
    const HdSceneIndexBaseRefPtr& sceneIndex) const
{
    // The path first: only prims that are not in the collections are looked up.
    return beforeInstancing && collections.active && !IsVisiblePath(primPath)
        && _IsNativeInstancePrim(sceneIndex->GetPrim(primPath).dataSource);
}

bool HdVP2RenderPassSceneIndex::_State::IsRemoved(
    const SdfPath&                primPath,
    const HdSceneIndexBaseRefPtr& sceneIndex) const
{
    // A native instance has no prim under it: only the prim itself is tested.
    return IsPruned(primPath) || _IsHiddenNativeInstance(primPath, sceneIndex);
}

bool HdVP2RenderPassSceneIndex::_State::IsRemovalRoot(
    const SdfPath&                primPath,
    const HdSceneIndexBaseRefPtr& sceneIndex) const
{
    return IsPruneRoot(primPath) || _IsHiddenNativeInstance(primPath, sceneIndex);
}

bool HdVP2RenderPassSceneIndex::_State::IsVisiblePath(const SdfPath& path) const
{
    return _Matches(renderVisibilityEval, path) && _Matches(cameraVisibilityEval, path);
}

bool HdVP2RenderPassSceneIndex::_State::_FiltersEachInstance(
    SdfPath                       instancerPath,
    const HdSceneIndexBaseRefPtr& sceneIndex) const
{
    // Through nested instancers too: what is inside an instance that is
    // filtered on its own is at no path a collection names.
    for (int depth = 0; depth < kMaxInstancingDepth && !instancerPath.IsEmpty(); ++depth) {
        if (isNativeInstance && isNativeInstance(instancerPath)) {
            return true;
        }
        const HdSceneIndexPrim instancer = sceneIndex->GetPrim(instancerPath);
        if (HdInstancerTopologySchema::GetFromParent(instancer.dataSource).GetInstanceLocations()) {
            return true;
        }
        instancerPath = _Instancer(instancer.dataSource);
    }
    return false;
}

bool HdVP2RenderPassSceneIndex::_State::IsHidden(
    const SdfPath&                primPath,
    const HdSceneIndexPrim&       prim,
    const HdSceneIndexBaseRefPtr& sceneIndex) const
{
    // Before instancing, the prims that are not visible are removed instead.
    if (!collections.active || beforeInstancing || !_IsRenderableType(prim.primType)) {
        return false;
    }
    if (IsVisiblePath(primPath)) {
        return false;
    }

    const SdfPath instancerPath = _Instancer(prim.dataSource);
    if (instancerPath.IsEmpty()) {
        return true;
    }

    // A prototype. Its instances are either filtered one by one, by the mask
    // of the instancer, or all together, as the instancer is.
    return !_FiltersEachInstance(instancerPath, sceneIndex) && !IsVisiblePath(instancerPath);
}

HdContainerDataSourceHandle HdVP2RenderPassSceneIndex::_State::InstanceMask(
    const SdfPath&          instancerPath,
    const HdSceneIndexPrim& instancer) const
{
    // An instancer that says where its instances are got them from prims that
    // a filter placed before instancing has filtered already.
    if (!collections.active || !instancePaths) {
        return nullptr;
    }

    const HdInstancerTopologySchema topology
        = HdInstancerTopologySchema::GetFromParent(instancer.dataSource);
    // The instances of a nested instancer are inside a prototype, at paths no
    // collection names: they are filtered with the instance they are in.
    if (!topology || !_Instancer(instancer.dataSource).IsEmpty()) {
        return nullptr;
    }

    // Every prototype of an instancer is drawn by the same instances.
    const HdPathArrayDataSourceHandle prototypesDs = topology.GetPrototypes();
    const VtArray<SdfPath>            prototypes
        = prototypesDs ? prototypesDs->GetTypedValue(0.0f) : VtArray<SdfPath>();
    const HdIntArrayVectorSchema indicesSchema = topology.GetInstanceIndices();
    if (prototypes.empty() || !indicesSchema || indicesSchema.GetNumElements() == 0) {
        return nullptr;
    }
    const HdIntArrayDataSourceHandle indicesDs = indicesSchema.GetElement(0);
    const VtIntArray indices = indicesDs ? indicesDs->GetTypedValue(0.0f) : VtIntArray();
    if (indices.empty()) {
        return nullptr;
    }

    const SdfPathVector paths = instancePaths(instancerPath, prototypes[0], indices.size());
    if (paths.size() != indices.size()) {
        return nullptr;
    }

    // The mask is by instance index, of which the instancer only draws some.
    VtArray<bool> mask;
    if (const HdBoolArrayDataSourceHandle maskDs = topology.GetMask()) {
        mask = maskDs->GetTypedValue(0.0f);
    }
    const int maxIndex = *std::max_element(indices.begin(), indices.end());
    if (maxIndex >= 0 && mask.size() <= size_t(maxIndex)) {
        // An instance beyond the end of a mask is not masked.
        mask.resize(size_t(maxIndex) + 1, true);
    }

    bool masked = false;
    for (size_t i = 0; i < paths.size(); ++i) {
        const int      index = indices[i];
        const SdfPath& path = paths[i];
        if (index < 0 || path.IsEmpty() || !mask[index]) {
            continue;
        }
        if (_MatchesPrune(path, false) || !IsVisiblePath(path)) {
            mask[index] = false;
            masked = true;
        }
    }
    if (!masked) {
        return nullptr;
    }

    return HdRetainedContainerDataSource::New(
        HdInstancerTopologySchema::GetSchemaToken(),
        HdRetainedContainerDataSource::New(
            HdInstancerTopologySchemaTokens->mask,
            HdRetainedTypedSampledDataSource<VtArray<bool>>::New(mask)));
}

bool HdVP2RenderPassSceneIndex::_State::IsMatte(
    const SdfPath&          primPath,
    const HdSceneIndexPrim& prim) const
{
    return matteEval && !beforeInstancing && _IsGeometryType(prim.primType)
        && matteEval->Match(primPath);
}

bool HdVP2RenderPassSceneIndex::_State::IsMatteSubset(
    const SdfPath&                primPath,
    const HdSceneIndexPrim&       prim,
    const HdSceneIndexBaseRefPtr& sceneIndex) const
{
    if (!matteEval || beforeInstancing || prim.primType != HdPrimTypeTokens->geomSubset) {
        return false;
    }
    const SdfPath parentPath = primPath.GetParentPath();
    return IsMatte(parentPath, sceneIndex->GetPrim(parentPath));
}

/* static */
HdVP2RenderPassSceneIndexRefPtr
HdVP2RenderPassSceneIndex::New(const HdSceneIndexBaseRefPtr& inputSceneIndex)
{
    return TfCreateRefPtr(new HdVP2RenderPassSceneIndex(inputSceneIndex));
}

HdVP2RenderPassSceneIndex::HdVP2RenderPassSceneIndex(const HdSceneIndexBaseRefPtr& inputSceneIndex)
    : HdSingleInputFilteringSceneIndexBase(inputSceneIndex)
{
    SetDisplayName("MayaUsd VP2: render pass");
}

HdSceneIndexPrim HdVP2RenderPassSceneIndex::GetPrim(const SdfPath& primPath) const
{
    if (!_state.collections.active) {
        return _GetInputSceneIndex()->GetPrim(primPath);
    }

    // Also done in GetChildPrimPaths; doing it here keeps a prim pruned for a
    // scene index downstream that asks for it by path.
    if (_state.IsRemoved(primPath, _GetInputSceneIndex())) {
        return HdSceneIndexPrim();
    }

    HdSceneIndexPrim prim = _GetInputSceneIndex()->GetPrim(primPath);
    if (!prim.dataSource) {
        return prim;
    }

    if (prim.primType == HdPrimTypeTokens->instancer) {
        if (const HdContainerDataSourceHandle mask = _state.InstanceMask(primPath, prim)) {
            prim.dataSource = HdOverlayContainerDataSource::New(mask, prim.dataSource);
        }
        return prim;
    }

    if (_state.IsHidden(primPath, prim, _GetInputSceneIndex())) {
        prim.dataSource
            = HdOverlayContainerDataSource::New(_InvisibleDataSource(), prim.dataSource);
    }
    if (_state.IsMatte(primPath, prim)) {
        prim.dataSource = HdOverlayContainerDataSource::New(_MatteDataSource(), prim.dataSource);
    } else if (_state.IsMatteSubset(primPath, prim, _GetInputSceneIndex())) {
        prim.dataSource
            = HdOverlayContainerDataSource::New(_NoMaterialDataSource(), prim.dataSource);
    }
    return prim;
}

SdfPathVector HdVP2RenderPassSceneIndex::GetChildPrimPaths(const SdfPath& primPath) const
{
    if (!_state.Removes()) {
        return _GetInputSceneIndex()->GetChildPrimPaths(primPath);
    }
    if (_state.IsRemoved(primPath, _GetInputSceneIndex())) {
        return {};
    }

    SdfPathVector childPaths = _GetInputSceneIndex()->GetChildPrimPaths(primPath);
    childPaths.erase(
        std::remove_if(
            childPaths.begin(),
            childPaths.end(),
            // The parent is not removed, so only the child itself has to be tested.
            [this](const SdfPath& childPath) {
                return _state.IsRemovalRoot(childPath, _GetInputSceneIndex());
            }),
        childPaths.end());
    return childPaths;
}

void HdVP2RenderPassSceneIndex::SetCollections(const HdVP2RenderPassCollections& collections)
{
    if (collections == _state.collections) {
        return;
    }

    const HdSceneIndexBaseRefPtr inputSceneIndex = _GetInputSceneIndex();

    _State priorState;
    std::swap(_state, priorState);
    _state.isNativeInstance = priorState.isNativeInstance;
    _state.instancePaths = priorState.instancePaths;
    _state.beforeInstancing = priorState.beforeInstancing;
    _state.collections = collections.active ? collections : HdVP2RenderPassCollections();
    _state.Compile(inputSceneIndex);

    TF_DEBUG(HDVP2_DEBUG_RENDER_PASS)
        .Msg(
            "Render pass filter: %s\n  prune '%s'\n  renderVisibility '%s'\n"
            "  cameraVisibility '%s'\n  matte '%s'\n",
            _state.collections.active ? "active" : "inactive",
            _state.collections.prune.GetText().c_str(),
            _state.collections.renderVisibility.GetText().c_str(),
            _state.collections.cameraVisibility.GetText().c_str(),
            _state.collections.matte.GetText().c_str());

    if (!_IsObserved()) {
        return;
    }

    HdSceneIndexObserver::AddedPrimEntries   addedEntries;
    HdSceneIndexObserver::RemovedPrimEntries removedEntries;
    HdSceneIndexObserver::DirtiedPrimEntries dirtiedEntries;

    // Compare, for every prim of the input, what the prior collections made of
    // it with what the new ones do.
    // The prim that is removed and added back, with what is under it, which is
    // visited next.
    SdfPath resyncedPath;

    HdSceneIndexPrimView view(inputSceneIndex);
    for (auto it = view.begin(); it != view.end(); ++it) {
        const SdfPath& path = *it;
        if (path.IsAbsoluteRootPath()) {
            continue;
        }
        const bool resynced = !resyncedPath.IsEmpty() && path.HasPrefix(resyncedPath);

        const bool wasRemoved = priorState.IsRemoved(path, inputSceneIndex);
        if (_state.IsRemoved(path, inputSceneIndex)) {
            // Removing a prim removes its subtree, which is now removed as a
            // whole whatever it was before.
            if (!wasRemoved) {
                removedEntries.push_back({ path });
            }
            it.SkipDescendants();
            continue;
        }

        const HdSceneIndexPrim prim = inputSceneIndex->GetPrim(path);

        if (wasRemoved || resynced) {
            // No longer pruned: add it back. Its descendants are visited next.
            addedEntries.push_back({ path, prim.primType });
            continue;
        }

        const bool matteChanged = priorState.IsMatte(path, prim) != _state.IsMatte(path, prim);
        if (matteChanged && _HasGeomSubsets(inputSceneIndex, path)) {
            // The subsets lose or get back their materials, which VP2 only
            // looks at when it first draws the prim: have it start over.
            removedEntries.push_back({ path });
            addedEntries.push_back({ path, prim.primType });
            resyncedPath = path;
            continue;
        }

        HdDataSourceLocatorSet locators;
        if (prim.primType == HdPrimTypeTokens->instancer) {
            // Which of its instances are masked is not worth comparing.
            locators.insert(HdInstancerTopologySchema::GetDefaultLocator());
        } else if (
            priorState.IsHidden(path, prim, inputSceneIndex)
            != _state.IsHidden(path, prim, inputSceneIndex)) {
            locators.insert(HdVisibilitySchema::GetDefaultLocator());
        }
        if (matteChanged) {
            locators.insert(_MatteLocators());
        }
        if (!locators.IsEmpty()) {
            dirtiedEntries.push_back({ path, locators });
        }
    }

    TF_DEBUG(HDVP2_DEBUG_RENDER_PASS)
        .Msg(
            "  %zu subtrees removed, %zu prims added back, %zu prims dirtied\n",
            removedEntries.size(),
            addedEntries.size(),
            dirtiedEntries.size());

    if (!removedEntries.empty()) {
        _SendPrimsRemoved(removedEntries);
    }
    if (!addedEntries.empty()) {
        _SendPrimsAdded(addedEntries);
    }
    if (!dirtiedEntries.empty()) {
        _SendPrimsDirtied(dirtiedEntries);
    }
}

void HdVP2RenderPassSceneIndex::_PrimsAdded(
    const HdSceneIndexBase& /* sender */,
    const HdSceneIndexObserver::AddedPrimEntries& entries)
{
    if (!_state.Removes()) {
        _SendPrimsAdded(entries);
        return;
    }

    const HdSceneIndexBaseRefPtr           inputSceneIndex = _GetInputSceneIndex();
    HdSceneIndexObserver::AddedPrimEntries keptEntries;
    keptEntries.reserve(entries.size());
    for (const HdSceneIndexObserver::AddedPrimEntry& entry : entries) {
        if (!_state.IsRemoved(entry.primPath, inputSceneIndex)) {
            keptEntries.push_back(entry);
        }
    }
    if (!keptEntries.empty()) {
        _SendPrimsAdded(keptEntries);
    }
}

void HdVP2RenderPassSceneIndex::_PrimsRemoved(
    const HdSceneIndexBase& /* sender */,
    const HdSceneIndexObserver::RemovedPrimEntries& entries)
{
    // Not filtered: removing an ancestor of a pruned prim must still go
    // through, and removing a prim that is already pruned changes nothing.
    _SendPrimsRemoved(entries);
}

void HdVP2RenderPassSceneIndex::_PrimsDirtied(
    const HdSceneIndexBase& /* sender */,
    const HdSceneIndexObserver::DirtiedPrimEntries& entries)
{
    if (!_state.Removes()) {
        _SendPrimsDirtied(entries);
        return;
    }

    const HdSceneIndexBaseRefPtr             inputSceneIndex = _GetInputSceneIndex();
    HdSceneIndexObserver::DirtiedPrimEntries keptEntries;
    keptEntries.reserve(entries.size());
    for (const HdSceneIndexObserver::DirtiedPrimEntry& entry : entries) {
        if (!_state.IsRemoved(entry.primPath, inputSceneIndex)) {
            keptEntries.push_back(entry);
        }
    }
    if (!keptEntries.empty()) {
        _SendPrimsDirtied(keptEntries);
    }
}

PXR_NAMESPACE_CLOSE_SCOPE

#endif // MAYAUSD_VP2_RENDER_PASS_FILTER
