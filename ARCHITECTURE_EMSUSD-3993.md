# Viewport preview of the active render layer's render pass - Architecture

Branch `bailp/EMSUSD-3993/viewport-preview-render-layer` (base `dev` @ `3d52d93e3`). The VP2 viewport now filters a stage by the `UsdRenderPass` bound to the active Render Setup render layer. The document leads with the filter, then the resolver and registration, then the producer wiring. Secondary changes come last.

## 1. Goal

Before this change the viewport drew the whole stage and ignored the render pass. Now it applies the pass's four collections:

| Collection | Viewport effect |
|---|---|
| `prune` | Prims and descendants are removed from the scene |
| `renderVisibility`, `cameraVisibility` | Renderable prims outside the collections are hidden. The viewport is the camera's view, so both are treated alike |
| `matte` | Material binding is blocked and a constant green display colour is applied. This is a colour hint, not a holdout preview |

Design principles:

- **Own scene index.** OpenUSD's scene indices for these collections are private to Storm and hdPrman, and the renderer plugin chain isn't used by `HdVP2RenderDelegate`. The one public one (`HdsiRenderPassPruneSceneIndex`) only does prune.
- **The filter never reads USD.** A resolver turns the pass prim into `SdfPathExpression`s and hands them to the filter.
- **Both producers are supported:** the scene index producer and the `UsdImagingDelegate` producer.
- **mayaUsd core can't link Render Setup** (it pulls in Qt), so the plugin that does registers a callback.

## 2. Core changes

### The filter: `HdVP2RenderPassSceneIndex`

`lib/mayaUsd/render/vp2RenderDelegate/sceneIndex/renderPassSceneIndex.{h,cpp}`

```cpp
struct HdVP2RenderPassCollections {
    bool active{false};
    SdfPathExpression prune, renderVisibility, cameraVisibility, matte;
};

class HdVP2RenderPassSceneIndex final : public HdSingleInputFilteringSceneIndexBase {
    static HdVP2RenderPassSceneIndexRefPtr New(const HdSceneIndexBaseRefPtr&);
    void SetCollections(const HdVP2RenderPassCollections&);      // call outside SyncAll
    void SetNativeInstanceFns(PathPredicate isNativeInstance,
                              InstancePathsFn instancePaths);    // before first collections
    void SetFiltersBeforeInstancing(bool);                       // before first collections
};
```

Inactive collections are ignored. An empty visibility expression hides everything, because the pass default ("include everything") is resolved by the resolver, not the filter.

| Feature | Implementation |
|---|---|
| prune | Removal, not an overlay. `GetPrim` returns an empty prim and `GetChildPrimPaths` skips removed prims. The prim and each ancestor are tested, since an expression may only match the subtree root. Native instances are exempt as ancestors, otherwise pruning the first instance would remove the shared instancer |
| renderVisibility, cameraVisibility | Overlay setting `visibility=false`. Only renderable types are touched (gprims, implicit surfaces, nurbs, lights, light filters). Groups are left alone because children would inherit the hidden state |
| matte | Overlay blocking `materialBindings` and setting constant `displayColor` (0,1,0). The geom subsets of a matte mesh have their `materialBindings` blocked too, and such a mesh is removed and re-added when its matte state changes. Not applied to instances |
| native instances, after instancing | `InstanceMask` computes `instancerTopology.mask` per instance using `instancePaths(instancer, prototype, count)`. It returns null for nested instancers, instancers that already have `instanceLocations`, or a count mismatch |
| native instances, before instancing | The filter removes instances outside the visibility collections, so the instancer never includes them |
| point instancers | Filtered as a whole. Prototypes are hidden when neither they nor their instancer match |

`SetCollections` diffs old against new state over `HdSceneIndexPrimView` and sends removed, then added, then dirtied entries. It sends nothing when the collections are unchanged.

### Resolver and registration

```cpp
// activeRenderPass.h (namespace MayaUsd, exported)
using ActiveRenderPassFn = std::function<SdfPath(const UsdStageRefPtr&)>;
void   setActiveRenderPassFn(ActiveRenderPassFn);   // bumps version, scheduleRefreshAllViews()
SdfPath getActiveRenderPass(const UsdStageRefPtr&);
size_t getActiveRenderPassFnVersion();              // starts at 1

// renderPassResolver.h
class HdVP2RenderPassResolver : public TfWeakBase {
    void SetRenderPass(const UsdStageRefPtr&, const SdfPath&);
    bool IsDirty();
    bool ConsumeRenderPassChange();                 // atomic exchange
    HdVP2RenderPassCollections Resolve();           // clears dirty
    static HdVP2RenderPassCollections ComputeCollections(const UsdPrim&);
    static HdVP2RenderPassCollections Rebase(const HdVP2RenderPassCollections&, const SdfPath& prefix);
};
```

- **Collections to expressions.** `_CollectionExpression` mirrors `UsdImagingCollectionAPIAdapter`. Rule-based collections go through `UsdComputePathExpressionFromCollectionMembershipQueryRuleMap`. Collections authored with `membershipExpression` use `ResolveCompleteMembershipExpression()`. A prim that isn't a `UsdRenderPass` gives an inactive result.
- **Change detection.** `_OnObjectsChanged` (a `UsdNotice::ObjectsChanged` listener on the stage) writes only atomics.
  - Pseudo-root resync or info change (layer-stack or root-layer metadata) sets `_renderPassChanged`, so the consumer asks for the active pass again.
  - Resync of the pass or an ancestor, or an edit of one of the collections the pass is made of, sets `_dirty`. Those are its own four and the ones they include, directly or through others, wherever they are on the stage; `Resolve()` records them in `_dependencies`. An edit of any other collection is ignored.
- **Python.** `mayaUsd.lib.setActiveRenderPassFn(callable or None)` and `mayaUsd.lib.getActiveRenderPass(stage)` wrap the two functions (`lib/mayaUsd/python/wrapActiveRenderPass.cpp`). The viewport test uses them to stand in for Render Setup.
- **Registration.** `lib/usd/ui/renderSetup/renderLayers.cpp` registers a lambda returning `RenderLayerManager::instance().getActiveRenderLayer(stage)->renderPassPath`. The `RenderLayers` destructor registers `nullptr`, which also refreshes the views so the filter clears.

### Producer wiring

New pure virtual in `usdProducer.h`:

```cpp
virtual void SetRenderPassCollections(const HdVP2RenderPassCollections&) = 0;  // stage paths
```

**Scene index producer** (`sceneIndexProducer.cpp`). Both filters see stage paths, so no rebasing.

1. `_renderPassPruning`, created over `_rootOverrides` with `SetFiltersBeforeInstancing(true)`, runs before double-sided tagging and instancing. A native instance is still a prim at its own path, so a pass can name it.
2. `_renderPassFilter`, created over `finalSceneIndex`, runs after instancing and before `_bindingsDirtying` and the material scene indices. They must see the matte binding removal so a material used only by matte or pruned prims is pruned.
3. `SetRenderPassCollections` (`:469-493`) clears `matte` for the first filter and `prune` for the second. It calls `_ResyncPrunedMaterials({AbsoluteRoot})` if pruning was active, to restore un-pruned materials.

**UsdImagingDelegate producer** (`usdImagingDelegateProducer.cpp`).

- `_InsertRenderPassFilter()` (`:162-199`): finds the `HdMergingSceneIndex` above the terminal, and requires exactly one input (the emulation scene index). It wraps that input in the filter, calls `RemoveSceneIndex(emulation)`, then `InsertSceneIndex(filter, AbsoluteRootPath())`. Inserting the filter alone would leave it seeing no prims. If emulation is off or the layout is unexpected it logs `TF_WARN` and the filter stays null (no filtering).
- Expressions are rebased with `Rebase(collections, _producerId)`, since the delegate places all prims under its id.
- `Populate` installs `isNativeInstance` (stage prim `IsInstance() || IsInstanceProxy()` after stripping the id) and `instancePaths` (calls `_delegate->GetScenePrimPaths`, re-prefixes). The destructor clears them, since the render index can outlive the producer.
- **Index renumbering.** The filter drops masked instances, so VP2's drawn indices differ from the delegate's. `_GetMaskedInstanceIndices` compares `drawn` (from the filter's `instancerTopology`) with `given` (from `_delegate->GetInstanceIndices`). `_RenumberInstances(from, to, numbers)` maps by value. It is used in `GetScenePrimPath` and `GetScenePrimPaths` (drawn to given) and in `PopulateSelection` (given to drawn, dropping undrawn instances).

## 3. How it fits together

```mermaid
flowchart LR
  RS[Render Setup plugin<br/>renderLayers.cpp] -- setActiveRenderPassFn --> AR[activeRenderPass<br/>version + fn]
  AR -- version bump --> PRD
  subgraph PRD[ProxyRenderDelegate::_UpdateSceneDelegate]
    direction TB
    UR[_UpdateRenderPass] --> AP[ApplyPendingUpdates]
  end
  UR -- SetRenderPass --> RES[HdVP2RenderPassResolver]
  STAGE[UsdStage notices] --> RES
  RES -- Resolve: collections --> UR
  UR -- SetRenderPassCollections --> PROD{Producer}
  PROD --> SIP[Scene index producer<br/>2 filters]
  PROD --> DEL[Delegate producer<br/>1 filter + Rebase]
```

```mermaid
flowchart LR
  A[UsdImagingStageSceneIndex] --> B[subtree scoping, exclusion, root overrides]
  B --> C[_renderPassPruning<br/>prune + hidden native instances]
  C --> D[double-sided, NI/PI instancing, selection, batching]
  D --> E[_renderPassFilter<br/>visibility, matte, instance masks]
  E --> F[bindingsDirtying, material resolve, unbound-material pruning]
  F --> G[implicit surfaces ... dirtying, prefixing]
```

Sequencing and ownership:

- `_UpdateRenderPass()` runs at `proxyRenderDelegate.cpp:924`, right after `SetExcludedPaths` and before `ApplyPendingUpdates()`. Pruning destroys rprims, so it needs a render param with a subscene container.
- It creates the resolver lazily and resets `_activeRenderPassVersion` to 0, so a new producer always receives collections. When the version changes or `ConsumeRenderPassChange()` is true it calls `SetRenderPass(stage, getActiveRenderPass(stage))`. When `IsDirty()` it calls `_producer->SetRenderPassCollections(resolver->Resolve())`.
- `Populate()` always runs before the first collections, which `SetNativeInstanceFns` relies on.
- Each proxy shape owns its resolver, so each stage follows its own active layer. `_ClearRenderDelegate` resets the resolver before the producer. Each producer owns its filter ref pointers.

## 4. Usage

1. Create a render layer in Render Setup and bind a `UsdRenderPass` that has the collections.
2. Make that layer active (or targeted). The viewport filters immediately.
3. Edit a collection, switch layers or deactivate. The viewport follows.
4. Debug with `TF_DEBUG=HDVP2_DEBUG_RENDER_PASS`.

## 5. Test coverage

### Automated

| Area | Tests (type) | What they check |
|---|---|---|
| Filter: prune | `testRenderPassSceneIndex.cpp` (C++ unit, Windows only): `pruneRemovesSubtree`, `pruneFiltersNotices`, `pruneExemption`, `inactiveFiltersNothing` | Removal and re-add notices, notices for pruned prims are dropped, native-instance exemption, inactive does nothing |
| Filter: visibility | `renderVisibilityHidesWhatIsNotIncluded`, `cameraVisibilityHidesWhatIsNotIncluded`, `emptyVisibilityCollectionHidesEverything` | Overlay on meshes only, groups untouched, dirty notices only for changed prims |
| Filter: instancing | `instancesAreMaskedOneByOne`, `instancerWithInstanceLocationsIsLeftAlone`, `beforeInstancingRemovesNativeInstances`, `pointInstancerIsFilteredAsAWhole` | Per-instance mask for prune, render and camera visibility (using stub callbacks), before-instancing removal, point instancer as a whole |
| Filter: matte, switching | `matteReplacesMaterialByColor`, `matteAlsoUnbindsGeomSubsets`, `switchingPasses` | Binding removed and green colour, direct pass-to-pass switch, no notices when unchanged |
| Resolver | `notARenderPass`, `defaultPassShowsEverything`, `includesAndExcludes`, `pruneAndMatte`, `membershipExpression`, `rebaseOnPrefix`, `dirtyTracking`, `includedCollections`, `collectionThePrimDoesNotHave` (C++ unit) | Collections to expressions, `Rebase`, dirty and change flags across stage and layer edits |
| End to end | `testVP2RenderDelegateRenderPass.py` (Maya integration, Maya > 2022, does not need `AdskUsdRenderSetup`: the test registers the active render pass function itself) | Marquee selection of the whole viewport is used as "what is drawn". Covers no active pass, each collection (15 passes, including membership expressions), per-instance filtering, instances added while active, switching passes, not-a-pass, pass created late, live collection edits, prims added while active, two proxies filtered independently, a stage filtered from the moment it loads, picking, selection and highlighting while instances are hidden, 2,000 instances, and image comparisons of matte on meshes, on meshes with subsets, and on curves and points |
| End to end with Render Setup | `testVP2RenderDelegateRenderPassRenderSetup.py` (Maya integration, only when `AdskUsdRenderSetup` is found) | Activation through `RenderLayerManager`: no active pass, switching, pass created late, two proxies, targeted layers, bind or delete while active, restore on file load |
| Scene index producer | `testSceneIndexProducer.cpp` (C++ unit, Windows and scene index build only): the `renderPass...` tests and `RestoredMaterial.isNotPrunedAfterRenderPass` | `SetRenderPassCollections`: prune and restore, materials restored after a prune, hidden gprims kept invisible, native instances removed ahead of instancing and filtered by their own path, instance ids of the selection after an earlier instance is hidden, matte after instancing, switching collections |
| Delegate producer | The Python tests, indirectly | Filter insertion, `Rebase`, the callbacks, and drawn-to-given renumbering in `GetScenePrimPath(s)` through picking and marquee selection |

No C++ test constructs the delegate producer.

### Needs manual testing

- [ ] Run the Python test with and without `CMAKE_WANT_MAYAUSD_VP2_USE_SCENE_INDEX` - the build selects one producer
- [ ] Select a hidden instance in the outliner and check nothing highlights - highlighting of a drawn instance while another is hidden is now covered by image tests in both builds
- [ ] Point snapping on masked instances - single-click picking and marquee selection are tested
- [ ] Nested instancing (native in native, point instancer in native) with a pass - renumbering handles one level and `InstanceMask` skips nested instancers
- [ ] Emulation disabled and unexpected merging layout in the delegate producer - expect `TF_WARN`, no filtering, no crash
- [ ] Delete the proxy or swap the stage while a pass is active - destructor clears the callbacks
- [ ] Render Setup UI layer switching, undo/redo, plugin unload and reload - tests call `RenderLayerManager` directly
- [ ] A build without `AdskUsdRenderSetup` - the main viewport test is written to run there, but was only run in a build that has it
- [ ] Layer-stack changes (edit target, muting the sublayer that defines the pass) and stage reload
- [ ] Switching passes on a large stage (for example ALab) - `SetCollections` walks the whole input and the producer resyncs from the root
- [ ] Lights and light filters, and nurbs or implicit surfaces under visibility - only meshes are unit tested

## 6. Secondary changes

- `proxyRenderDelegate.{h,cpp}`: `_UpdateRenderPass()`, the resolver member, the version member and a profiler scope.
- `debugCodes.{h,cpp}`: new `HDVP2_DEBUG_RENDER_PASS`.
- `vp2RenderDelegate/CMakeLists.txt`: new sources and `activeRenderPass.h`.
- Test CMake: a Windows-only `testRenderPassSceneIndex` target, the Python tests added to the Lambert list (the Render Setup one only when it is found), and extra sources for `testSceneIndexProducer`.
- `mayaPrimCommon.{h,cpp}`, `mesh.cpp`, `basisCurves.cpp`, `points.cpp`: a `displayColor` (and, for curves and points, a `displayOpacity`) the prim no longer has is forgotten, so that a prim without a colour of its own is not left in the matte colour.
- `lib/mayaUsd/python`: `wrapActiveRenderPass.cpp`.

## 7. Review notes

- `GetScenePrimPaths` renumbering can turn an unmapped index into -1, which equals `UsdImagingDelegate::ALL_INSTANCES`. This only happens for out-of-range indices.
- The "exactly one merged input" check in `_InsertRenderPassFilter` holds only because `Initialize` runs before the task controller is created.

## 8. Key file index

| Area | Files (under `lib/mayaUsd/render/vp2RenderDelegate/` unless noted) |
|---|---|
| Filter | `sceneIndex/renderPassSceneIndex.{h,cpp}` |
| Resolver | `renderPassResolver.{h,cpp}` |
| Registration | `activeRenderPass.{h,cpp}`, `lib/usd/ui/renderSetup/renderLayers.cpp` |
| Producer interface | `usdProducer.h` |
| Scene index producer | `sceneIndexProducer.{h,cpp}` |
| Delegate producer | `usdImagingDelegateProducer.{h,cpp}` |
| Driver | `proxyRenderDelegate.{h,cpp}` |
| Tests | `test/lib/mayaUsd/render/vp2RenderDelegate/testRenderPassSceneIndex.cpp`, `testSceneIndexProducer.cpp`, `testVP2RenderDelegateRenderPass.py`, `testVP2RenderDelegateRenderPassRenderSetup.py`, `CMakeLists.txt`, `test/testUtils/renderPassTestUtils.py` |
