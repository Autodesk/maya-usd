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
#include "sceneIndexProducer.h"

#include "renderDelegate.h"
#include "sceneIndex/polygonalNormalsSceneIndex.h"

#include <pxr/base/tf/diagnostic.h>
#include <pxr/base/tf/getenv.h>
#include <pxr/imaging/hd/dependencyForwardingSceneIndex.h>
#include <pxr/imaging/hd/dirtyBitsTranslator.h>
#include <pxr/imaging/hd/instanceIndicesSchema.h>
#include <pxr/imaging/hd/instancedBySchema.h>
#include <pxr/imaging/hd/instancerTopologySchema.h>
#include <pxr/imaging/hd/materialBindingsSchema.h>
#include <pxr/imaging/hd/renderDelegate.h>
#include <pxr/imaging/hd/renderIndex.h>
#include <pxr/imaging/hd/retainedDataSource.h>
#include <pxr/imaging/hd/sceneIndexPrimView.h>
#include <pxr/imaging/hd/selectionSchema.h>
#include <pxr/imaging/hd/selectionsSchema.h>
#include <pxr/imaging/hd/tokens.h>
#include <pxr/imaging/hdsi/implicitSurfaceSceneIndex.h>
#include <pxr/imaging/hdsi/materialBindingResolvingSceneIndex.h>
#include <pxr/imaging/hdsi/nurbsApproximatingSceneIndex.h>
#include <pxr/imaging/hdsi/unboundMaterialPruningSceneIndex.h>
#include <pxr/imaging/hdx/pickTask.h>
#include <pxr/usd/usd/stage.h>
#include <pxr/usdImaging/usdImaging/delegate.h>
#include <pxr/usdImaging/usdImaging/sceneIndices.h>

#include <maya/MProfiler.h>

#include <numeric>
#include <unordered_set>
#include <vector>

PXR_NAMESPACE_OPEN_SCOPE

namespace {

/*! \brief  Configures HdsiImplicitSurfaceSceneIndex to generate a mesh for
            every implicit primitive.

    Mirrors HdSt_ImplicitSurfaceSceneIndexPlugin. The alternative
    axisToTransform mode only suits renderers that draw cones, capsules and
    cylinders natively; HdVP2RenderDelegate::GetSupportedRprimTypes is limited
    to basisCurves, mesh and points, so everything has to become a mesh.
*/
HdContainerDataSourceHandle _ImplicitSurfaceArgs()
{
    static const HdDataSourceBaseHandle toMesh = HdRetainedTypedSampledDataSource<TfToken>::New(
        HdsiImplicitSurfaceSceneIndexTokens->toMesh);

    static const HdContainerDataSourceHandle args = HdRetainedContainerDataSource::New(
        HdPrimTypeTokens->sphere,
        toMesh,
        HdPrimTypeTokens->cube,
        toMesh,
        HdPrimTypeTokens->cone,
        toMesh,
        HdPrimTypeTokens->cylinder,
        toMesh,
        HdPrimTypeTokens->capsule,
        toMesh,
        HdPrimTypeTokens->plane,
        toMesh);

    return args;
}

/*! \brief  Escape hatch for the material pruning pair.

    Mirrors Storm's HDST_ENABLE_UNBOUND_MATERIAL_PRUNING_SCENE_INDEX, which is
    also on by default, using the HDVP2_ TfGetenvInt convention the rest of this
    render delegate uses. Set to 0 if a scene loses materials. One known cause:
    HdsiUnboundMaterialPruningSceneIndex forgets that a material is bound when
    a removal notice names the material prim itself, and on re-add only counts
    bindings from gprims in that same batch. So a material deleted and then
    restored, by an undo for instance, stays pruned until a gprim binding it is
    re-added or has its binding dirtied.

    It erases only the exact path a removal notice names, not the paths below
    it. SetExcludedPaths therefore runs into it when an excluded path is the
    material prim itself and the exclusion is cleared later, and it does not
    when the excluded path is a scope above the material. A stage edit does,
    even for a scope, as the stage scene index names every prim it removes.
    _ResyncPrunedMaterials dirties the bindings, from SetExcludedPaths and
    from ApplyPendingUpdates. testSceneIndexProducer.cpp covers them.
*/
bool _IsUnboundMaterialPruningEnabled()
{
    static const bool enabled = TfGetenvInt("HDVP2_ENABLE_UNBOUND_MATERIAL_PRUNING", 1) != 0;
    return enabled;
}

//! Matches the range UsdImagingDelegate accepts.
constexpr int kMaxRefineLevel = 8;

} // namespace

void HdVP2SceneIndexProducer::_MaterialAddedObserver::PrimsAdded(
    const HdSceneIndexBase&,
    const AddedPrimEntries& entries)
{
    for (const AddedPrimEntry& entry : entries) {
        if (entry.primType == HdPrimTypeTokens->material) {
            addedMaterials.push_back(entry.primPath);
        }
    }
}

HdVP2SceneIndexProducer::~HdVP2SceneIndexProducer()
{

    // ProxyRenderDelegate destroys the producer before the render index, both in
    // _ClearRenderDelegate and by member declaration order, so the render index
    // is still alive here. Removing the chain sends PrimsRemoved through
    // emulation, which drops our rprims - the same effect ~UsdImagingDelegate
    // has through RemoveSubtree.
    if (_dirtyingSceneIndex) {
        _renderIndex->RemoveSceneIndex(_dirtyingSceneIndex);
    }
}

void HdVP2SceneIndexProducer::Initialize(
    HdRenderIndex* renderIndex,
    const SdfPath& producerId,
    bool           displayUnloadedPrimsWithBounds)
{
    MProfilingScope profilingScope(
        HdVP2RenderDelegate::sProfilerCategory, MProfiler::kColorD_L2, "SceneIndex:Initialize");

    _renderIndex = renderIndex;
    _producerId = producerId;

    // Mirrors UsdImagingGLEngine::_CreateUsdImagingSceneIndices and
    // _AppendOverridesSceneIndices. The chain built by
    // UsdImagingCreateSceneIndices contains no subtree scoping, exclusion
    // pruning, root overrides or display style scene index: the first three are
    // installed through overridesSceneIndexCallback, the last goes on top of the
    // terminal index.
    UsdImagingCreateSceneIndicesInfo info;
    // Includes unloaded prims in the stage scene index and draws them with the
    // bounds draw mode, as UsdImagingDelegate::SetDisplayUnloadedPrimsWithBounds.
    info.displayUnloadedPrimsWithBounds = displayUnloadedPrimsWithBounds;
    info.overridesSceneIndexCallback
        = [this](const HdSceneIndexBaseRefPtr& inputScene) -> HdSceneIndexBaseRefPtr {
        // Both filters work on stage paths and ahead of instancing, as in
        // UsdImagingGLEngine: applied any later, a native instance outside the
        // scope, or excluded, would still be drawn by the instancer the NI
        // prototype propagating scene index aggregates it into. It also keeps
        // filtered gprims out of material binding resolution, so materials only
        // they bind are pruned too. Neither renames a prim, so ToIndexPath is
        // unaffected. The root path and exclusions arrive in Populate; until
        // then neither filters anything.
        _subtreeScoping = HdVP2SubtreeScopingSceneIndex::New(inputScene);
        _exclusionPruning = HdsiPrefixPathPruningSceneIndex::New(_subtreeScoping, nullptr);
        _rootOverrides = UsdImagingRootOverridesSceneIndex::New(_exclusionPruning);

        // What the render pass prunes, and the native instances it hides, for
        // the same reason as the exclusions: here a native instance is still a
        // prim at its own path, which a pass can name. See _renderPassFilter
        // for the rest.
        _renderPassPruning = HdVP2RenderPassSceneIndex::New(_rootOverrides);
        _renderPassPruning->SetFiltersBeforeInstancing(true);

        // Also on stage paths, ahead of instancing, so that what it tags travels with the prim
        // through native and point instancing. After the scope and the exclusions, so it sees
        // only what is in scope. See the restoring scene index after the implicit surface
        // conversion further down.
        _doubleSidedTagging = HdVP2DoubleSidedTaggingSceneIndex::New(_renderPassPruning);

        // UsdImagingDelegate honored a material:binding on a prim that does not apply
        // MaterialBindingAPI; UsdImagingStageSceneIndex does not. This restores what it would
        // publish if the schema were applied, at stage paths, so that native instancing, the
        // flattening of bindings and their resolution further down treat it like USD's own.
        // Last, for the same reason as the tagging.
        _legacyMaterialBindings = HdVP2LegacyMaterialBindingsSceneIndex::New(_doubleSidedTagging);

        // UsdImagingDelegate gave an implicit surface the extent its schema declares, and a model
        // drawn as cards or bounds the box of its children; UsdImagingStageSceneIndex publishes
        // an extent only where one is authored, so VP2 would have no bounding box for the first
        // and the draw mode scene index would collapse the second to the origin. Also on stage
        // paths, ahead of the extent resolution, instancing and the draw mode scene index,
        // which read the extent there.
        _fallbackExtent = HdVP2FallbackExtentSceneIndex::New(_legacyMaterialBindings);
        return _fallbackExtent;
    };

    const UsdImagingSceneIndices sceneIndices = UsdImagingCreateSceneIndices(info);
    _stageSceneIndex = sceneIndices.stageSceneIndex;
    _noticeBatchingSceneIndex = sceneIndices.postInstancingNoticeBatchingSceneIndex;
    _selectionSceneIndex = sceneIndices.selectionSceneIndex;

    // Observing the selection scene index directly, rather than the chain
    // terminal, keeps the paths it reports chain-local, which is what
    // ToIndexPath expects.
    //
    // Attaching before the stage is set only makes the traversal SetSceneIndex
    // performs trivial. The observer still queues every prim SetStage adds,
    // and every prim a later resync re-adds, and the next GetSelection queries
    // each of them. See PopulateSelection.
    _selectionObserver.SetSceneIndex(_selectionSceneIndex);

    // Both of the scene indices below, like the implicit surface one further
    // down, are ones Storm receives from the renderer plugin chain. VP2 gets
    // none of that chain (see the comment on the implicit surface scene index),
    // so they are inserted by hand, in the order Storm registers them:
    // HdSt_MaterialBindingResolvingSceneIndexPlugin at insertion phase 0 and
    // HdSt_UnboundMaterialPruningSceneIndexPlugin at phase 900.
    // The render pass filter comes first: on stage paths, which is what the
    // expressions of the collections of a render pass are written on, and ahead
    // of the material scene indices, which have to see the bindings it removes
    // for the matte collection. It applies every collection but prune, which
    // _renderPassPruning applies ahead of instancing along with what the
    // visibility collections hide of native instances, and filters nothing
    // until SetRenderPassCollections.
    _renderPassFilter = HdVP2RenderPassSceneIndex::New(sceneIndices.finalSceneIndex);

    HdSceneIndexBaseRefPtr materials = _renderPassFilter;

    if (_IsUnboundMaterialPruningEnabled()) {
        // The material binding purposes VP2 renders, in priority order: the
        // render delegate's, then allPurpose, the fallback UsdShade applies.
        //
        // UsdImagingDelegate resolved a gprim's binding for the render
        // delegate's GetMaterialBindingPurpose and populated only the material
        // that won, so a material bound solely under another purpose never
        // became an sprim. UsdImagingStageSceneIndex has no such notion: every
        // UsdShadeMaterial prim on the stage becomes an hdMaterial prim, the
        // render index turns each into an sprim and SyncAll syncs them all. On
        // ALab that is 1110 usd_full materials nothing draws, whose UDIM
        // textures cost 387 of the 409 seconds spent loading textures.
        const TfTokenVector purposes {
            renderIndex->GetRenderDelegate()->GetMaterialBindingPurpose(),
            HdMaterialBindingsSchemaTokens->allPurpose
        };

        // A pass-through that lets SetExcludedPaths dirty bindings from above the resolver. That
        // is where the resolved materialBindings exist, at the paths the pruner sees, which
        // further upstream they do not: the stage scene index only has usdMaterialBindings,
        // and native instance prototypes only get their paths after the instancing.
        _bindingsDirtying = HdVP2DirtyingSceneIndex::New(materials);
        _bindingsDirtying->AddObserver(HdSceneIndexObserverPtr(&_materialAddedObserver));
        materials = _bindingsDirtying;

        // The resolver has to come first. The pruner treats its purpose list as
        // a union - a material is bound if any listed purpose points at it -
        // whereas UsdImagingDelegate resolved by priority. A gprim binding
        // usd_full under allPurpose and usd_preview under preview would keep
        // both. Collapsing the bindings first leaves only the priority winner
        // visible, so the pruner sees what the legacy producer would have.
        //
        // Safe for bound materials: the emulation delegate's GetMaterialId asks
        // for GetMaterialBindingPurpose, and
        // HdMaterialBindingsSchema::GetMaterialBinding falls back to allPurpose
        // when that purpose is absent. Storm relies on the same fallback.
        materials = HdsiMaterialBindingResolvingSceneIndex::New(
            materials, purposes, HdMaterialBindingsSchemaTokens->allPurpose);

        // Clears the prim type and data source of every material no gprim
        // binds, which stops the render index creating an sprim for it.
        materials = HdsiUnboundMaterialPruningSceneIndex::New(
            materials,
            HdRetainedContainerDataSource::New(
                HdsiUnboundMaterialPruningSceneIndexTokens->materialBindingPurposes,
                HdRetainedTypedSampledDataSource<VtArray<TfToken>>::New(
                    VtArray<TfToken>(purposes.begin(), purposes.end()))));
    }

    // UsdImagingMeshAdapter gave a mesh its authored normals only if it is polygonal: UsdGeom
    // says a subdivided mesh defines its own, and VP2 computed smooth normals for it. The stage
    // scene index publishes them for every mesh, and VP2 computes normals only for a mesh
    // that has none, so a mesh that authors normals and no subdivisionScheme, which is then
    // catmullClark, would be shaded by them. Applied to the meshes USD publishes, as the
    // adapter was, before the implicit surfaces become meshes below.
    const HdSceneIndexBaseRefPtr polygonalNormals = HdVP2PolygonalNormalsSceneIndex::New(materials);

    // VP2 draws only basisCurves, mesh and points, so implicit surfaces have to
    // be turned into meshes. Storm gets this from
    // HdSt_ImplicitSurfaceSceneIndexPlugin, which HdRenderIndex appends on its
    // behalf because HdSceneIndexPluginRegistry is keyed on the render
    // delegate's display name. HdVP2RenderDelegate is constructed directly
    // rather than through HdRendererPluginRegistry, so that name is empty and
    // the renderer plugin chain is skipped entirely. Inserting the scene index
    // here puts the conversion at the same point in the chain. Its points
    // invalidation relies on the dependency forwarding scene index below.
    const HdSceneIndexBaseRefPtr implicitSurfaces
        = HdsiImplicitSurfaceSceneIndex::New(polygonalNormals, _ImplicitSurfaceArgs());

    // The conversion hard-codes doubleSided to false for the meshes it generates,
    // and UsdImaging publishes none for implicit surfaces, so a Cube authored
    // double-sided, which UsdImagingDelegate drew with both faces, would lose its
    // back faces. _doubleSidedTagging tagged the prims with the authored value
    // before they were converted; this publishes it as the mesh's.
    const HdSceneIndexBaseRefPtr doubleSided
        = HdVP2DoubleSidedRestoringSceneIndex::New(implicitSurfaces);

    // For the same reason, NurbsCurves and NurbsPatch would otherwise reach the
    // render index as nurbsCurves and nurbsPatch, which VP2 has no rprims for,
    // and be dropped. UsdImagingDelegate drew them as linear basisCurves and
    // meshes; this does the same, as HdSt_NurbsApproximatingSceneIndexPlugin
    // does for Storm.
    const HdSceneIndexBaseRefPtr nurbs = HdsiNurbsApproximatingSceneIndex::New(doubleSided);

    _displayStyle = HdsiLegacyDisplayStyleOverrideSceneIndex::New(nurbs);

    // The implicit surface and NURBS scene indices above, and the UsdSkelImaging
    // ones UsdImagingCreateSceneIndices appends, state what their generated data
    // depends on only as __dependencies: a capsule's height edit arrives dirtying
    // capsule/height, which means nothing for the mesh it became. This scene
    // index turns those declarations into the derived invalidation - here
    // primvars/points - so the emulation delegate can map it to dirty bits. Storm
    // gets it from HdSt_DependencyForwardingSceneIndexPlugin, last in its chain
    // at phase 1000; it is placed last here for the same reason, so it sees every
    // declaration. It stays below _dirtying, whose marks already name the exact
    // rprim and locators and need no forwarding.
    const HdSceneIndexBaseRefPtr dependencies
        = HdDependencyForwardingSceneIndex::New(_displayStyle);

    // Terminal, so that a PrimsDirtied it emits reaches every downstream
    // observer including the back-end emulation delegate.
    _dirtyingSceneIndex = HdVP2DirtyingSceneIndex::New(dependencies);

    // needsPrefixing defaults to true, so the chain is wrapped in an
    // HdPrefixingSceneIndex rooted at producerId. ToIndexPath must agree with it.
    renderIndex->InsertSceneIndex(_dirtyingSceneIndex, producerId);
}

bool HdVP2SceneIndexProducer::Populate(
    const UsdStageRefPtr& stage,
    const SdfPath&        rootPath,
    const SdfPathVector&  excludedPaths)
{
    if (!TF_VERIFY(stage, "Cannot populate the VP2 scene index producer without a stage")) {
        return false;
    }

    // ProxyRenderDelegate::_Populate guards on _isPopulated, so these warnings
    // fire once per stage load rather than once per frame.
    if (rootPath.IsEmpty()) {
        // A malformed primPath attribute. Match UsdImagingDelegate, which
        // populates nothing for an invalid root prim, but report success, so
        // the caller latches instead of retrying every frame.
        TF_WARN("The proxy shape's primPath is not a valid prim path; nothing will be drawn.");
        return true;
    }

    const UsdPrim rootPrim = stage->GetPrimAtPath(rootPath);
    if (!rootPrim) {
        // Unlike UsdImagingDelegate, the scope picks the prim up if it is
        // created later.
        TF_WARN(
            "The proxy shape's primPath <%s> does not name a valid prim; nothing will be "
            "drawn until it exists.",
            rootPath.GetText());
    } else if (rootPrim.IsInstanceProxy()) {
        // The stage scene index holds nothing below a native instance, so the
        // scope cannot reach into one; UsdImagingDelegate could.
        TF_WARN(
            "The proxy shape's primPath <%s> is inside a native instance; the whole instance "
            "is drawn, offset by the primPath's transform within it.",
            rootPath.GetText());
    }

    // UsdImagingDelegate never visited the root prim's ancestors, so it ignored
    // an exclusion of one of them, where the pruner would remove the whole
    // scope. Excluding the root prim itself still draws nothing, as it did.
    _rootPath = rootPath;
    const SdfPathVector effectiveExcludedPaths = _EffectiveExcludedPaths(excludedPaths);
    _excludedPaths = effectiveExcludedPaths;

    // SetStage populates internally, and ending the batch flushes it, so the
    // rprims exist when Populate returns.
    _noticeBatchingSceneIndex->SetBatchingEnabled(true);

    // Both before SetStage, so prims out of scope or excluded are never added in
    // the first place. SetRootPath sends no notices, so it relies on running on
    // a fresh chain: ProxyRenderDelegate rebuilds the producer whenever primPath
    // changes (_ClearInvalidData). Later excludePrimPaths changes go through
    // SetExcludedPaths.
    _subtreeScoping->SetRootPath(rootPath);
    _exclusionPruning->SetExcludePathPrefixes(effectiveExcludedPaths);

    {
        MProfilingScope subProfilingScope(
            HdVP2RenderDelegate::sProfilerCategory, MProfiler::kColorD_L2, "SceneIndex:SetStage");
        // Before SetStage too, so the first prim populated already carries its tag, its bindings
        // and its extent.
        _doubleSidedTagging->SetStage(stage);
        _legacyMaterialBindings->SetStage(stage);
        _fallbackExtent->SetStage(stage);
        _stageSceneIndex->SetStage(stage);
    }
    {
        // Ending the batch is what pushes the notices SetStage held through the
        // rest of the chain and into the render index.
        MProfilingScope subProfilingScope(
            HdVP2RenderDelegate::sProfilerCategory,
            MProfiler::kColorD_L2,
            "SceneIndex:SetStageFlush");
        _noticeBatchingSceneIndex->SetBatchingEnabled(false);
    }

    return true;
}

SdfPathVector
HdVP2SceneIndexProducer::_EffectiveExcludedPaths(const SdfPathVector& excludedPaths) const
{
    SdfPathVector effectiveExcludedPaths;
    effectiveExcludedPaths.reserve(excludedPaths.size());
    for (const SdfPath& excludedPath : excludedPaths) {
        if (excludedPath == _rootPath || !_rootPath.HasPrefix(excludedPath)) {
            effectiveExcludedPaths.push_back(excludedPath);
        }
    }
    return effectiveExcludedPaths;
}

void HdVP2SceneIndexProducer::_ResyncPrunedMaterials(const SdfPathVector& restoredRoots)
{
    // The materials that came back and the pruning left pruned. Most come back bound, as the
    // pruning keeps what it knows of a material whose scope was excluded, and need nothing.
    std::unordered_set<SdfPath, SdfPath::Hash> prunedMaterials;
    for (const SdfPath& root : restoredRoots) {
        for (const SdfPath& path : HdSceneIndexPrimView(_exclusionPruning, root)) {
            if (_exclusionPruning->GetPrim(path).primType == HdPrimTypeTokens->material
                && _dirtyingSceneIndex->GetPrim(path).primType.IsEmpty()) {
                prunedMaterials.insert(path);
            }
        }
    }
    if (prunedMaterials.empty()) {
        return;
    }

    // Whatever binds one of them, which can be anywhere on the stage, and is told apart from
    // the materials that nothing binds, which stay pruned.
    HdSceneIndexObserver::DirtiedPrimEntries entries;
    for (const SdfPath& path : HdSceneIndexPrimView(_bindingsDirtying)) {
        const HdSceneIndexPrim         prim = _bindingsDirtying->GetPrim(path);
        const HdMaterialBindingsSchema bindings
            = HdMaterialBindingsSchema::GetFromParent(prim.dataSource);
        const HdContainerDataSourceHandle container = bindings.GetContainer();
        if (prim.primType.IsEmpty() || !container) {
            continue;
        }
        for (const TfToken& purpose : container->GetNames()) {
            const HdPathDataSourceHandle boundPath = bindings.GetMaterialBinding(purpose).GetPath();
            if (boundPath && prunedMaterials.count(boundPath->GetTypedValue(0.0f))) {
                entries.emplace_back(path, HdMaterialBindingsSchema::GetDefaultLocator());
                break;
            }
        }
    }

    // The pruning counts the binding of a prim it is told changed, and re-adds the material.
    _bindingsDirtying->DirtyPrims(entries);
}

void HdVP2SceneIndexProducer::SetExcludedPaths(const SdfPathVector& excludedPaths)
{
    const SdfPathVector newExcludedPaths = _EffectiveExcludedPaths(excludedPaths);

    // The exclusions that no longer apply: neither they nor a prim above them are excluded now.
    SdfPathVector restoredRoots;
    if (_bindingsDirtying && !_excludedPaths.empty()) {
        const std::unordered_set<SdfPath, SdfPath::Hash> stillExcluded(
            newExcludedPaths.begin(), newExcludedPaths.end());
        for (const SdfPath& oldPath : _excludedPaths) {
            bool excluded = false;
            for (SdfPath path = oldPath; !excluded && !path.IsEmpty();
                 path = path.GetParentPath()) {
                excluded = stillExcluded.count(path) != 0;
            }
            if (!excluded) {
                restoredRoots.push_back(oldPath);
            }
        }
        SdfPath::RemoveDescendentPaths(&restoredRoots);
    }
    _excludedPaths = newExcludedPaths;

    // The pruning scene index sends the added and removed notices itself, so
    // batch them as ApplyPendingUpdates does.
    _noticeBatchingSceneIndex->SetBatchingEnabled(true);
    _exclusionPruning->SetExcludePathPrefixes(newExcludedPaths);
    _noticeBatchingSceneIndex->SetBatchingEnabled(false);

    // Once the restored prims have been flushed through, so the pruning has seen the materials.
    if (!restoredRoots.empty()) {
        _ResyncPrunedMaterials(restoredRoots);
    }
}

void HdVP2SceneIndexProducer::SetRenderPassCollections(
    const HdVP2RenderPassCollections& collections)
{
    // It removes prims for any of its collections: pruned ones, and native
    // instances that are not in the visibility collections.
    const bool wasPruning = _renderPassPruning->GetCollections().active;

    // Pruning, and removing the native instances that are not visible, is done
    // ahead of instancing, and the rest after it, by two filters that are each
    // given their part of the pass.
    HdVP2RenderPassCollections pruning = collections;
    pruning.matte = SdfPathExpression();

    HdVP2RenderPassCollections others = collections;
    others.prune = SdfPathExpression();

    // The filter ahead of instancing sends the added and removed notices
    // itself, so batch them as SetExcludedPaths does.
    _noticeBatchingSceneIndex->SetBatchingEnabled(true);
    _renderPassPruning->SetCollections(pruning);
    _noticeBatchingSceneIndex->SetBatchingEnabled(false);

    _renderPassFilter->SetCollections(others);

    // Prims the filter no longer prunes are added back, materials included,
    // which the unbound material pruning can leave pruned, as for exclusions.
    if (wasPruning && _bindingsDirtying) {
        _ResyncPrunedMaterials({ SdfPath::AbsoluteRootPath() });
    }
}

void HdVP2SceneIndexProducer::ApplyPendingUpdates()
{
    // Upstream notices pass through _dirtyingSceneIndex, so they would be held
    // if marks from the last sync were still waiting for a flush.
    TF_VERIFY(
        !_dirtyingSceneIndex->IsBatchingEnabled(),
        "Dirty marks deferred during SyncAll were not flushed before the next update");

    // What was recorded so far came from Populate or SetExcludedPaths, which handle their own.
    _materialAddedObserver.addedMaterials.clear();

    // Batched like the initial SetStage, as UsdImagingGLEngine does.
    _noticeBatchingSceneIndex->SetBatchingEnabled(true);
    {
        MProfilingScope subProfilingScope(
            HdVP2RenderDelegate::sProfilerCategory,
            MProfiler::kColorC_L2,
            "SceneIndex:ApplyPendingUpdates");
        _stageSceneIndex->ApplyPendingUpdates();
        // After the stage scene index, so that a prim it resynced in the same batch exists when
        // the dirty notice for it is sent.
        _doubleSidedTagging->ApplyPendingUpdates();
        _legacyMaterialBindings->ApplyPendingUpdates();
    }
    {
        MProfilingScope subProfilingScope(
            HdVP2RenderDelegate::sProfilerCategory,
            MProfiler::kColorC_L2,
            "SceneIndex:ApplyPendingUpdatesFlush");
        _noticeBatchingSceneIndex->SetBatchingEnabled(false);
    }

    // A material a stage edit brought back, by an undo for instance, is pruned again unless a
    // gprim in the same batch binds it, as the pruning forgot its binding on removal. Once the
    // flush, so the pruning has seen the materials.
    // shortcut: a pruned material costs one stage-wide scan, upgrade if undo or reload stalls.
    if (!_materialAddedObserver.addedMaterials.empty()) {
        _ResyncPrunedMaterials(_materialAddedObserver.addedMaterials);
    }
}

void HdVP2SceneIndexProducer::SetTime(const UsdTimeCode& timeCode)
{
    _stageSceneIndex->SetTime(timeCode);
}

UsdTimeCode HdVP2SceneIndexProducer::GetTime() const { return _stageSceneIndex->GetTime(); }

void HdVP2SceneIndexProducer::SetRootTransform(const GfMatrix4d& transform)
{
    _rootOverrides->SetRootTransform(transform);
}

GfMatrix4d HdVP2SceneIndexProducer::GetRootTransform() const
{
    return _rootOverrides->GetRootTransform();
}

void HdVP2SceneIndexProducer::SetRootVisibility(bool visible)
{
    _rootOverrides->SetRootVisibility(visible);
}

bool HdVP2SceneIndexProducer::GetRootVisibility() const
{
    return _rootOverrides->GetRootVisibility();
}

void HdVP2SceneIndexProducer::SetRefineLevelFallback(int level)
{
    if (level < 0 || level > kMaxRefineLevel) {
        TF_CODING_ERROR(
            "Invalid refinement level(%d), expected range is [0,%d].", level, kMaxRefineLevel);
        return;
    }

    _refineLevelFallback = level;

    // UsdImagingStageSceneIndex has no complexity opinion, so this supplies the
    // fallback for every prim.
    _displayStyle->SetRefineLevelFallback(level);
}

int HdVP2SceneIndexProducer::GetRefineLevelFallback() const { return _refineLevelFallback; }

SdfPath HdVP2SceneIndexProducer::ToIndexPath(const SdfPath& usdPath) const
{
    // The call HdPrefixingSceneIndex::AddPrefix makes, so it matches the
    // prefixing scene index InsertSceneIndex wrapped the chain in.
    return usdPath.ReplacePrefix(
        SdfPath::AbsoluteRootPath(), _producerId, /* fixTargetPaths = */ false);
}

/*  The exact inverse of ToIndexPath: the HdPrefixingSceneIndex that
    InsertSceneIndex wrapped the chain in is the only thing standing between a
    chain path and an rprim id.

    Deliberately separate from GetScenePrimPath, which answers a different
    question - where on the USD stage a prim came from. The two agree for
    non-instanced prims, which is why they used to be one function, but
    instancing pulls them apart. Callers that need a path they can hand back to
    the chain, rather than to the stage, want this one.
*/
SdfPath HdVP2SceneIndexProducer::_ToChainPath(const SdfPath& indexPath) const
{
    // As in HdPrefixingSceneIndex::GetPrim, only paths under producerId map
    // into the chain.
    return indexPath.HasPrefix(_producerId) ? indexPath.ReplacePrefix(
               _producerId, SdfPath::AbsoluteRootPath(), /* fixTargetPaths = */ false)
                                            : SdfPath();
}

/*  Resolves an rprim, and optionally one of its instances, back to the USD prim
    it was generated from.

    An instanced prim's rprim does not sit at its USD path. The propagating scene
    indices in UsdImagingCreateSceneIndices move it under a synthesized prototype
    root, and a single rprim then stands in for every instance, so stripping
    producerId no longer produces a path that exists on the stage. The scene path
    has to be reassembled from the primOrigin data sources of the prim itself and
    of each instancer above it, which is what HdxPrimOriginInfo does. It reads
    the chain at _displayStyle, below the dependency forwarding scene index,
    whose GetPrim records dependencies HdxPrimOriginInfo never reads.

    This is not only a picking entry point. MayaUsdRPrim's constructor uses it to
    build the _PrimSegmentString that tags every MRenderItem with its UFE
    identifier, and _SyncDisplayLayerModes walks the returned path's ancestors to
    resolve display layer membership. Returning an empty path breaks drawing, not
    just selection.
*/
SdfPath HdVP2SceneIndexProducer::GetScenePrimPath(
    const SdfPath&      rprimId,
    int                 instanceIndex,
    HdInstancerContext* instancerContext) const
{
    const SdfPath chainPath = _ToChainPath(rprimId);

    // As in HdVP2UsdImagingDelegateProducer, ALL_INSTANCES asks for the rprim
    // itself, so instancing is not resolved: an instanced rprim reports its
    // prototype path, not a stage path. _SyncDisplayLayerModes relies on this
    // to skip resolution for an rprim whose instancer has no instances.
    if (chainPath.IsEmpty() || instanceIndex == UsdImagingDelegate::ALL_INSTANCES) {
        return chainPath;
    }

    HdxPickHit hit {};
    hit.objectId = chainPath;
    hit.instanceIndex = instanceIndex;

    // Resolves the stage path by joining the primOrigin scene paths of each
    // native instance above the rprim with the rprim's own. Point instancer
    // levels contribute nothing, so their prims resolve to the prototype path.
    // Nothing was picked: HdxPrimOriginInfo sits with the picking code because
    // picking is its main client, but it is Hydra's helper for this resolution,
    // and a pick hit is just the (rprim, instance index) pair it takes as input.
    const HdxPrimOriginInfo info = HdxPrimOriginInfo::FromPickHit(_displayStyle, hit);

    if (instancerContext) {
        // Lists only point instancers, outermost first, as UsdImagingDelegate
        // does. Callers rely on this: an instanced prim with an empty context
        // is natively instanced.
        //
        // Native instancers are created by Hydra, not read from the stage, so
        // they have no primOrigin and ComputeInstancerContext skips them.
        *instancerContext = info.ComputeInstancerContext();
    }

    const SdfPath scenePath = info.GetFullPath();

    // No primOrigin means the prim did not come from the stage - the chain
    // synthesized it. Its chain path is the only answer available.
    return scenePath.IsEmpty() ? chainPath : scenePath;
}

// The result is indexed positionally by the caller, so it must carry one entry
// per requested instance.
//
// FromPickHits rather than a loop over FromPickHit: it caches the instance index
// and location arrays it computes per instancer across the whole batch, and
// every caller here asks about many instances of one prim at once.
SdfPathVector HdVP2SceneIndexProducer::GetScenePrimPaths(
    const SdfPath&          rprimId,
    const std::vector<int>& instanceIndexes) const
{
    MProfilingScope profilingScope(
        HdVP2RenderDelegate::sProfilerCategory,
        MProfiler::kColorC_L2,
        "SceneIndex:GetScenePrimPaths");

    const SdfPath chainPath = _ToChainPath(rprimId);
    if (chainPath.IsEmpty()) {
        return SdfPathVector(instanceIndexes.size(), chainPath);
    }

    std::vector<HdxPickHit> hits(instanceIndexes.size());
    for (size_t i = 0; i < instanceIndexes.size(); ++i) {
        hits[i].objectId = chainPath;
        hits[i].instanceIndex = instanceIndexes[i];
    }

    const std::vector<HdxPrimOriginInfo> infos
        = HdxPrimOriginInfo::FromPickHits(_displayStyle, hits);

    SdfPathVector scenePaths;
    scenePaths.reserve(infos.size());
    for (const HdxPrimOriginInfo& info : infos) {
        const SdfPath scenePath = info.GetFullPath();
        scenePaths.push_back(scenePath.IsEmpty() ? chainPath : scenePath);
    }

    return scenePaths;
}

/*  Collects the rprims a point instancer draws, so a single point instance can
    be selected without UsdImagingSelectionSceneIndex::AddSelection, which takes
    only a path and would select every instance.

    The walk starts at the instancer's prototype roots. A nested point
    instancer's prototypes are propagated below its USD prototypes
    (<prototype>/ForInstancer<hash>), outside the root being walked, so they are
    walked too. Every rprim found reaches the
    picked instancer through instancedBy, possibly via native or nested point
    instancers; each of those levels multiplies the instances drawn per point
    instance, as HdVP2Instancer nests them and HdxPrimOriginInfo decodes them.
*/
const HdVP2SceneIndexProducer::_PointInstanceRprims*
HdVP2SceneIndexProducer::_PointInstanceRprimsOf(const SdfPath& instancer)
{
    auto [cached, inserted] = _pointInstanceRprims.try_emplace(instancer);
    if (!inserted) {
        return cached->second ? &*cached->second : nullptr;
    }

    // Cache misses only: a hit returns above.
    MProfilingScope profilingScope(
        HdVP2RenderDelegate::sProfilerCategory,
        MProfiler::kColorC_L2,
        "SceneIndex:PointInstanceRprims");

    // A top-level UsdGeomPointInstancer keeps its scene path through the
    // propagating scene indices, so the USD path doubles as its chain path and
    // the chain draws it as an instancer. One the chain does not draw as an
    // instancer - inside a native instance, inside another point instancer's
    // prototype, or above the proxy's primPath - is left to AddSelection.
    const HdSceneIndexPrim prim = _selectionSceneIndex->GetPrim(instancer);
    if (prim.primType != HdPrimTypeTokens->instancer) {
        return nullptr;
    }
    const HdPathArrayDataSourceHandle prototypes
        = HdInstancerTopologySchema::GetFromParent(prim.dataSource).GetPrototypes();
    if (!prototypes) {
        return nullptr;
    }

    const auto first = [](const HdPathArrayDataSourceHandle& paths) -> SdfPath {
        if (paths) {
            const VtArray<SdfPath> values = paths->GetTypedValue(0.0f);
            if (!values.empty()) {
                return values[0];
            }
        }
        return SdfPath();
    };

    _PointInstanceRprims&  rprims = cached->second.emplace();
    const VtArray<SdfPath> instancerRoots = prototypes->GetTypedValue(0.0f);
    SdfPathVector          roots(instancerRoots.begin(), instancerRoots.end());
    for (size_t index = 0; index < roots.size(); ++index) {
        const SdfPath root = roots[index];
        for (const SdfPath& path : HdSceneIndexPrimView(_selectionSceneIndex, root)) {
            const HdSceneIndexPrim prim = _selectionSceneIndex->GetPrim(path);

            if (prim.primType == HdPrimTypeTokens->instancer) {
                // Native instancing keeps its prototypes below the instancer.
                if (const HdPathArrayDataSourceHandle nested
                    = HdInstancerTopologySchema::GetFromParent(prim.dataSource).GetPrototypes()) {
                    const VtArray<SdfPath> nestedRoots = nested->GetTypedValue(0.0f);
                    for (const SdfPath& nestedRoot : nestedRoots) {
                        if (!nestedRoot.HasPrefix(root)) {
                            roots.push_back(nestedRoot);
                        }
                    }
                }
                continue;
            }

            // Materials, among others, carry instancedBy too; only rprims are
            // highlighted.
            const SdfPath indexPath = ToIndexPath(path);
            if (!_renderIndex->HasRprim(indexPath)) {
                continue;
            }

            int                         stride = 1;
            HdContainerDataSourceHandle dataSource = prim.dataSource;
            for (;;) {
                const HdInstancedBySchema instancedBy
                    = HdInstancedBySchema::GetFromParent(dataSource);
                const SdfPath parent = first(instancedBy.GetPaths());
                const SdfPath parentRoot = first(instancedBy.GetPrototypeRoots());
                if (parent.IsEmpty()) {
                    break;
                }
                if (parent == instancer) {
                    // A level with no visible instances draws nothing.
                    if (stride > 0) {
                        rprims.push_back({ indexPath, parentRoot, stride });
                    }
                    break;
                }
                stride *= static_cast<int>(_InstanceIds(parent, parentRoot).size());
                dataSource = _selectionSceneIndex->GetPrim(parent).dataSource;
            }
        }
    }

    return &rprims;
}

/*  ComputeInstanceIndicesForProto is the call the emulation delegate's
    GetInstanceIndices makes for HdVP2Instancer, so its positions are the ids
    the rprims draw with. It also applies the instancer's mask, which the raw
    instancerTopology/instanceIndices array does not.
*/
const std::unordered_map<int, int>&
HdVP2SceneIndexProducer::_InstanceIds(const SdfPath& instancer, const SdfPath& prototypeRoot)
{
    // Keyed by prototype root alone: every propagated prototype root belongs to
    // one instancer.
    auto [ids, inserted] = _instanceIds.try_emplace(prototypeRoot);
    if (inserted) {
        MProfilingScope profilingScope(
            HdVP2RenderDelegate::sProfilerCategory,
            MProfiler::kColorC_L2,
            "SceneIndex:InstanceIds");

        // TODO: Make this const once the minimum USD version reaches 26.08.
        // Not const until then: ComputeInstanceIndicesForProto is non-const
        // before USD 26.08.
        HdInstancerTopologySchema topology = HdInstancerTopologySchema::GetFromParent(
            _selectionSceneIndex->GetPrim(instancer).dataSource);
        const VtIntArray indices = topology.ComputeInstanceIndicesForProto(prototypeRoot);
        ids->second.reserve(indices.size());
        for (size_t id = 0; id < indices.size(); ++id) {
            ids->second.emplace(indices[id], static_cast<int>(id));
        }
    }
    return ids->second;
}

#if PXR_VERSION < 2608
/*  The instance ids one selection of an instanced rprim covers, nesting
    flattened outermost-first as HdVP2Instancer nests the instances: an outer
    id times the instances drawn per outer instance, plus the inner id.

    The selection lists, per nesting level, positions in the prototype's
    instances as instancerTopology/instanceIndices has them, without the
    instancer's mask. Each is turned into an id through _InstanceIds, which
    applies the mask, and an instance the mask hides is dropped. USD 26.05's
    HdxSelectionSceneIndexObserver uses the positions as ids, so an instance
    after a hidden one highlighted its neighbor. USD 26.08's observer applies
    the mask itself, so this is compiled out from there.

    \return No ids for a selection without instancing, or one whose instances
            are all hidden.
*/
VtIntArray HdVP2SceneIndexProducer::_SelectedInstanceIds(
    const HdSelectionSchema& selection,
    const SdfPath&           selectedPath)
{
    const HdInstanceIndicesVectorSchema levels = selection.GetNestedInstanceIndices();
    if (levels.GetNumElements() == 0) {
        return {};
    }

    VtIntArray ids = { 0 };
    for (size_t l = 0; l < levels.GetNumElements(); ++l) {
        const HdInstanceIndicesSchema    level = levels.GetElement(l);
        const HdPathDataSourceHandle     instancerSource = level.GetInstancer();
        const HdIntDataSourceHandle      prototypeSource = level.GetPrototypeIndex();
        const HdIntArrayDataSourceHandle indicesSource = level.GetInstanceIndices();
        if (!instancerSource || !prototypeSource || !indicesSource) {
            return {};
        }

        const SdfPath                   instancer = instancerSource->GetTypedValue(0.0f);
        const HdInstancerTopologySchema topology = HdInstancerTopologySchema::GetFromParent(
            _selectionSceneIndex->GetPrim(instancer).dataSource);
        const HdPathArrayDataSourceHandle prototypesSource = topology.GetPrototypes();
        const VtArray<SdfPath>            prototypes
            = prototypesSource ? prototypesSource->GetTypedValue(0.0f) : VtArray<SdfPath>();
        const int prototype = prototypeSource->GetTypedValue(0.0f);
        if (prototype < 0 || static_cast<size_t>(prototype) >= prototypes.size()) {
            return {};
        }
        const HdIntArrayDataSourceHandle instancesSource
            = topology.GetInstanceIndices().GetElement(prototype);
        if (!instancesSource) {
            return {};
        }

        // The selection gives positions in the prototype's unmasked instances.
        const VtIntArray unmaskedInstanceIndices = instancesSource->GetTypedValue(0.0f);
        const VtIntArray selectedPositions = indicesSource->GetTypedValue(0.0f);
        const std::unordered_map<int, int>& drawIdByInstanceIndex
            = _InstanceIds(instancer, prototypes[prototype]);
        const int idsPerOuterInstance = static_cast<int>(drawIdByInstanceIndex.size());

        // The instance indices selected: position -> instance index (unmasked).
        VtIntArray selectedInstanceIndices;

        // An instancer of native instances says where its instances are, and
        // that is where the selected ones are looked for: once an instance
        // prim has been removed, as by an exclusion or by a render pass, the
        // positions the selection gives for the instances that are left are
        // still the ones they had, whereas the instancer has renumbered them.
        if (const HdPathArrayDataSourceHandle locationsSource = topology.GetInstanceLocations()) {
            const VtArray<SdfPath> locations = locationsSource->GetTypedValue(0.0f);
            for (size_t i = 0; i < locations.size(); ++i) {
                // The instance, a prim above it, or a prim inside it is selected.
                if (locations[i].HasPrefix(selectedPath) || selectedPath.HasPrefix(locations[i])) {
                    selectedInstanceIndices.push_back(static_cast<int>(i));
                }
            }
        }
        if (selectedInstanceIndices.empty()) {
            for (const int position : selectedPositions) {
                if (position >= 0
                    && static_cast<size_t>(position) < unmaskedInstanceIndices.size()) {
                    selectedInstanceIndices.push_back(unmaskedInstanceIndices[position]);
                }
            }
        }

        VtIntArray nested;
        for (const int outer : ids) {
            for (const int instanceIndex : selectedInstanceIndices) {
                // instance index (unmasked) -> draw id (masked, hidden dropped)
                const auto entry = drawIdByInstanceIndex.find(instanceIndex);
                if (entry != drawIdByInstanceIndex.end()) {
                    nested.push_back(outer * idsPerOuterInstance + entry->second);
                }
            }
        }
        ids = std::move(nested);
    }
    return ids;
}
#endif // PXR_VERSION < 2608

/*  Populates the HdSelection object VP2 highlights from, via
    ProxyRenderDelegate::GetSelectionStatus.

    The reverse of GetScenePrimPath, and there is no single call for it. An
    instanced prim has no rprim at its USD path, so the path has to be resolved
    to the prototype prims standing in for it, plus the indices of the instances
    the selection covers. UsdImagingSelectionSceneIndex::AddSelection does that
    resolution and records it as an HdSelectionsSchema on the affected prims;
    HdxSelectionSceneIndexObserver reads those back out as an HdSelection.

    The scene index keeps one flat selection state with no notion of lead versus
    active, and VP2 wants those in separate HdSelection objects, so each path is
    resolved on its own and the state is cleared again afterwards.

    Each GetSelection queries the prims the observer queued since the previous
    call, plus those in its previous result. Selection edits queue only the
    prims whose selection changed, but the observer also queues every prim
    added to the scene. So the first call after SetStage, or after a resync
    that re-adds a subtree, visits every added prim: its cost is proportional to
    the size of the stage. After that, the cost tracks what is selected.

    AddSelection takes only a path, so a single point instance - what the
    "Instances" pick mode produces - is resolved by _PointInstanceRprimsOf
    instead.
*/
void HdVP2SceneIndexProducer::PopulateSelection(
    const SdfPath&              usdPath,
    int                         instanceIndex,
    const HdSelectionSharedPtr& result)
{
    // An expired UFE item has no path. AddSelection would treat the empty path
    // as the root and select the whole stage.
    if (usdPath.IsEmpty()) {
        return;
    }

    MProfilingScope profilingScope(
        HdVP2RenderDelegate::sProfilerCategory,
        MProfiler::kColorC_L2,
        "SceneIndex:PopulateSelection");

    if (instanceIndex >= 0) {
        if (const _PointInstanceRprims* const rprims = _PointInstanceRprimsOf(usdPath)) {
            for (const _PointInstanceRprim& rprim : *rprims) {
                const std::unordered_map<int, int>& ids
                    = _InstanceIds(usdPath, rprim.prototypeRoot);
                const auto id = ids.find(instanceIndex);
                if (id == ids.end()) {
                    // This prototype does not instantiate the picked index.
                    continue;
                }
                VtIntArray instanceIds(rprim.stride);
                std::iota(instanceIds.begin(), instanceIds.end(), id->second * rprim.stride);
                result->AddInstance(HdSelection::HighlightModeSelect, rprim.indexPath, instanceIds);
            }
            return;
        }
    }

    {
        MProfilingScope subProfilingScope(
            HdVP2RenderDelegate::sProfilerCategory,
            MProfiler::kColorC_L2,
            "SceneIndex:AddSelection");
        _selectionSceneIndex->AddSelection(usdPath);
    }

    // AddSelection selects the whole subtree, but a selected gprim highlights
    // alone, as with UsdImagingDelegate, even with gprims below it. The copies
    // of a prototype gprim it selects for the instancers carry instance
    // indices, and stay.
    const bool selectsRprim = _renderIndex->HasRprim(ToIndexPath(usdPath));

    HdSelectionSharedPtr resolved;
    {
        MProfilingScope subProfilingScope(
            HdVP2RenderDelegate::sProfilerCategory,
            MProfiler::kColorC_L2,
            "SceneIndex:GetSelection");
        resolved = _selectionObserver.GetSelection();
    }

    if (resolved) {
        const SdfPathVector chainPaths
            = resolved->GetSelectedPrimPaths(HdSelection::HighlightModeSelect);

        for (const SdfPath& chainPath : chainPaths) {
            const HdSelection::PrimSelectionState* const state
                = resolved->GetPrimSelectionState(HdSelection::HighlightModeSelect, chainPath);
            if (!state) {
                continue;
            }

            if (selectsRprim && chainPath != usdPath && state->instanceIndices.empty()) {
                continue;
            }

            // The observer reports chain paths, and VP2 compares these against
            // rprim ids.
            const SdfPath indexPath = ToIndexPath(chainPath);

            if (state->fullySelected) {
                result->AddRprim(HdSelection::HighlightModeSelect, indexPath);
            }

            // Instance ids, nesting flattened outermost-first: the space HdVP2Mesh
            // and HdVP2Instancer index with.
#if PXR_VERSION < 2608
            // Not state->instanceIndices: USD 26.05's observer computes those
            // without the instancers' masks; see _SelectedInstanceIds.
            const HdSelectionsSchema selections = HdSelectionsSchema::GetFromParent(
                _selectionSceneIndex->GetPrim(chainPath).dataSource);
            for (size_t i = 0; i < selections.GetNumElements(); ++i) {
                const VtIntArray instanceIds
                    = _SelectedInstanceIds(selections.GetElement(i), usdPath);
                // An empty array would select every instance.
                if (!instanceIds.empty()) {
                    result->AddInstance(HdSelection::HighlightModeSelect, indexPath, instanceIds);
                }
            }
#else
            for (const VtIntArray& instanceIds : state->instanceIndices) {
                result->AddInstance(HdSelection::HighlightModeSelect, indexPath, instanceIds);
            }
#endif
        }
    }

    // UsdImagingSelectionSceneIndex only selects the prim types on its internal whitelist, which
    // has no particleField, so the splats under the selected path are added here.
    for (const SdfPath& path : HdSceneIndexPrimView(_selectionSceneIndex, usdPath)) {
        if (_selectionSceneIndex->GetPrim(path).primType == HdPrimTypeTokens->particleField) {
            result->AddRprim(HdSelection::HighlightModeSelect, ToIndexPath(path));
        }
    }

    _selectionSceneIndex->ClearSelection();
}

void HdVP2SceneIndexProducer::ClearSelection()
{
    // ProxyRenderDelegate::_PopulateSelection calls this once before rebuilding
    // the selection, which makes it the point at which the point instance caches
    // may safely go stale. The selection scene index needs no clearing here:
    // PopulateSelection clears it after every item.
    _pointInstanceRprims.clear();
    _instanceIds.clear();
}

/*  Emits the invalidation from inside our own chain rather than through
    HdChangeTracker, which cannot reach prims contributed by
    HdRenderIndex::InsertSceneIndex - see HdVP2DirtyingSceneIndex.

    Notices carry chain-local paths: HdPrefixingSceneIndex adds producerId on the
    way out, mirroring ToIndexPath. From there the notice reaches
    HdSceneIndexAdapterSceneDelegate, which runs the locators back through
    HdDirtyBitsTranslator and marks the rprim for real. Custom bits survive the
    round trip as __customBits locators.
*/
void HdVP2SceneIndexProducer::MarkRprimDirty(const SdfPath& indexPath, HdDirtyBits bits)
{
    _MarkDirty(indexPath, bits, &HdDirtyBitsTranslator::RprimDirtyBitsToLocatorSet);
}

void HdVP2SceneIndexProducer::MarkSprimDirty(const SdfPath& indexPath, HdDirtyBits bits)
{
    _MarkDirty(indexPath, bits, &HdDirtyBitsTranslator::SprimDirtyBitsToLocatorSet);
}

void HdVP2SceneIndexProducer::_MarkDirty(
    const SdfPath& indexPath,
    HdDirtyBits    bits,
    _ToLocators    toLocators)
{
    if (bits == HdChangeTracker::Clean) {
        return;
    }

    // _ToChainPath, not GetScenePrimPath: the notice has to name a prim the
    // chain holds. An instanced prim's stage path is not one of those, so
    // resolving to it here would drop the invalidation on the floor.
    const SdfPath chainPath = _ToChainPath(indexPath);
    if (chainPath.IsEmpty()) {
        return;
    }

    HdDataSourceLocatorSet locators;
    toLocators(_displayStyle->GetPrim(chainPath).primType, bits, &locators);
    if (locators.IsEmpty()) {
        return;
    }

    // Batching is only switched on here, right before a notice is held, so it
    // being on means something is held. Switching it off flushes that first, so
    // notices leave in the order the marks were made.
    _dirtyingSceneIndex->SetBatchingEnabled(_renderIndex->IsSyncAllInProgress());
    _dirtyingSceneIndex->DirtyPrims({ { chainPath, locators } });
}

bool HdVP2SceneIndexProducer::FlushDeferredUpdates()
{
    const bool syncAllInProgress = _renderIndex->IsSyncAllInProgress();
    if (!TF_VERIFY(!syncAllInProgress, "Deferred dirty marks cannot be flushed during SyncAll")) {
        return false;
    }

    const bool hasDeferredUpdates = _dirtyingSceneIndex->IsBatchingEnabled();
    if (!hasDeferredUpdates) {
        return false;
    }

    MProfilingScope profilingScope(
        HdVP2RenderDelegate::sProfilerCategory,
        MProfiler::kColorC_L2,
        "SceneIndex:FlushDeferredUpdates");
    _dirtyingSceneIndex->SetBatchingEnabled(false);
    return true;
}

HdSceneDelegate* HdVP2SceneIndexProducer::GetSceneDelegate() const
{
    // No legacy scene delegate inserted producerId, so this resolves to the
    // render index's back-end emulation delegate, which owns every prim the
    // chain contributes.
    return _renderIndex->GetSceneDelegateForRprim(_producerId);
}

UsdImagingDelegate* HdVP2SceneIndexProducer::GetUsdImagingDelegate() const
{
    // Once per session. A function-local static initializes thread-safely.
    static const bool warned = [] {
        TF_CODING_ERROR(
            "ProxyRenderDelegate::GetUsdImagingDelegate() returns nullptr in a build with "
            "CMAKE_WANT_MAYAUSD_VP2_USE_SCENE_INDEX=ON, because VP2 draws USD through a "
            "Hydra 2.0 scene index instead. Use GetHdSceneDelegate().");
        return true;
    }();
    (void)warned;
    return nullptr;
}

PXR_NAMESPACE_CLOSE_SCOPE
