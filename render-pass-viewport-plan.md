# Preview the active render pass in the VP2 viewport

## Context

Lighting artists configure render layers in Render Setup by choosing which prims belong to a
layer through four collections on its `UsdRenderPass` prim. Today the viewport ignores those
collections, so the artist cannot see whether the selection is right without rendering.

Goal: when a render layer is active on a stage, VP2 draws that stage filtered by the collections of
the `UsdRenderPass` bound to the layer. Other stages and Maya objects are untouched. It must
work in both the Hydra 1 (`UsdImagingDelegate`) and Hydra 2 (`MAYAUSD_VP2_USE_SCENE_INDEX`) builds.

Decisions taken (after review):
- Filtering is done by a **Hydra scene index filter**, not at the rprim level.
- The **same filter class** serves both builds: appended to the scene index chain in Hydra 2,
  spliced over the emulation input of the render index in Hydra 1.
- The pass is the one bound to the **active render layer of the stage** (design decision, replacing
  the scene-wide active render description path used at first). Each stage is filtered by its own
  active render layer, so several stages can be filtered at once. A scene loaded with a render
  layer already active is filtered, and activating a layer by script updates the viewport.

## Semantics

Collections are `UsdCollectionAPI` instances on the pass prim. Rules follow Storm/hdPrman:

| Collection | Viewport effect | Unauthored default | Mechanism in the filter |
|---|---|---|---|
| `prune` | Removed | Includes nothing | Prim dropped from `GetPrim`/`GetChildPrimPaths` (ancestor match counts) |
| `renderVisibility` | Hidden when **not** included | `includeRoot=1` (all shown) | Overlay `HdVisibilitySchema` = false |
| `cameraVisibility` | Hidden when **not** included | `includeRoot=1` (all shown) | Same overlay (the viewport is the camera view) |
| `matte` (last step) | Green when included | Includes nothing | Overlay constant `displayColor`, clear material binding |

A pass can only hide; it never re-shows a prim hidden by USD visibility or purpose. The visibility
collections apply to gprims and lights only. No active render layer, a layer with no render pass
bound, or a bound prim that is not a `UsdRenderPass` means no filtering.

## Architecture

```
Render Setup: active render layer of the stage (session sublayer) and the pass bound to it
        | (registry in the root layer metadata)
        | MayaUsd::getActiveRenderPass(stage), answered by a function mayaUsdUI registers
        v
ProxyRenderDelegate::_UpdateRenderPass  -- asks again when the stage's layers or root metadata change
        | stage + pass path                      ^ dirty flags
        v                                        |
HdVP2RenderPassResolver (USD side) -- UsdNotice::ObjectsChanged on root / pass prim / its collections
        | four SdfPathExpression (USD paths)
        v
HdVP2UsdProducer::SetRenderPassCollections
   Hydra 2: prune ahead of instancing: ... -> [HdVP2RenderPassSceneIndex] -> instancing ...
            the rest: ... finalSceneIndex -> [HdVP2RenderPassSceneIndex] -> material resolve -> ...
   Hydra 1: emulation input -> [HdVP2RenderPassSceneIndex] -> render index merging (expressions rebased)
```

### 1. Trigger: the active render layer of the stage
**What:** `vp2RenderDelegate/activeRenderPass.{h,cpp}` in mayaUsd holds a registered function,
`MayaUsd::getActiveRenderPass(stage)`, that returns the path of the render pass the stage previews.
`MayaUsdRenderSetup::RenderLayers` (mayaUsdUI) registers it, answering with the `renderPassPath` of
`RenderLayerManager::getActiveRenderLayer(stage)`. The delegate asks on its first frame, whenever
the function is registered or unregistered (a version number), and whenever the resolver has seen
the stage's pseudo-root resynced or its metadata changed.
**Why:** Render Setup owns render layers, so its API is the only place that should decide which
layer is active and which pass is bound to it. mayaUsd cannot link Render Setup (it brings in Qt
widgets), hence the registered function, the same arrangement as the render layer functions of the
layer editor. The active layer is stage data: the registry is `customLayerData` of the root layer,
and the active layer is a sublayer of the session layer. Both surface as changes of the
pseudo-root, so load, undo/redo, scripting, and the Render Setup UI are all caught by the stage
notice the resolver already listens to, with no dependency on Render Setup's own notice or on the
stage being attached to its manager.

### 2. `HdVP2RenderPassSceneIndex`: the filter
**What:** One `HdSingleInputFilteringSceneIndexBase` in `vp2RenderDelegate/sceneIndex/`, compiled in
both builds, with a direct setter taking the four expressions. Its change handling (compare old and
new state, scan input prims, send removed/added/dirtied) is ported from the prototype's fork of
hdPrman's filter, keeping the Pixar copyright.
**Why:** A scene index is the reviewers' chosen mechanism and what Storm and hdPrman do, and the
ported invalidation logic is already proven. OpenUSD 0.26.5 offers only prune as a public class
(`HdsiRenderPassPruneSceneIndex`); visibility and matte are private to Storm/hdPrman, and scene
index plugins never run for VP2 (the render delegate has no display name), so a VP2-owned class is
required. A direct setter replaces the prototype's retained scene index, merging scene index, scene
globals, and synthetic pass prim: fewer parts, and nothing that can silently read as "no pass".

Corrections relative to the prototype and to Storm:
- A visibility collection that is restrictive but empty (`includeRoot=0`, no includes) hides
  everything, instead of being ignored because its expression is empty.
- Instances are filtered by the path of the instance, not of the prototype it is drawn from:
  prototype prims never match expressions written on USD paths, so filtering them by their own path
  would hide all instanced geometry. See "Instances" below.

### 2b. Instances
**What:** An instance is filtered as a whole, by its own path, for the prune and visibility
collections.
- **Native instances, Hydra 2:** a second instance of the filter sits ahead of instancing
  (`SetFiltersBeforeInstancing`), where each native instance is still a prim at its own path. It
  prunes, and it removes the instances that are not in the visibility collections, so they are
  never aggregated into an instancer.
- **Native instances, Hydra 1:** `UsdImagingDelegate` draws the instances that share a prototype
  with one instancer at the path of the first instance, and does not say where the instances are.
  The producer gives the filter two functions (`SetNativeInstanceFns`): one that recognises those
  paths, so they are not pruned as prims, and one that returns the USD path of each instance. The
  filter overlays the instancer's mask with the instances that are pruned or not visible.
- **Point instancers, both builds:** instances have no path, so the instancer is the unit. Its
  prototypes are hidden when neither they nor the instancer are in the visibility collections, and
  pruning the instancer removes it.
- **Instance numbering, Hydra 1:** VP2 numbers the instances it draws, and the scene delegate the
  ones it gives. Once the filter masks some, the two differ, so the producer translates between
  them in `GetScenePrimPath(s)` (picking, display layers) and `PopulateSelection` (highlighting).
**Why:** In Hydra 1 the mask is the mechanism Hydra already has for dropping individual instances,
and VP2 reads instance indices through the path that honours it. In Hydra 2 the scene index
producer numbers instances from a scene index upstream of the filter, so a mask added after
instancing would not be seen by it; removing the instance prims ahead of instancing is the same
mechanism the exclusions already use. Making those prims invisible instead, for USD's aggregation
to turn into a mask, was tried and had no effect on what VP2 drew.

### 3. `HdVP2RenderPassResolver`: collections to expressions, on the USD side
**What:** Reads the four collections from the pass prim and converts each to an `SdfPathExpression`
the way `UsdImagingCollectionAPIAdapter` does: `ComputeMembershipQuery()`, then
`UsdComputePathExpressionFromCollectionMembershipQueryRuleMap` in relationship mode or
`ResolveCompleteMembershipExpression()` in expression mode. It also listens to
`UsdNotice::ObjectsChanged` and sets a dirty flag when the pass prim or one of the collections the
pass is made of changes. Those collections are recorded each time the pass is resolved: its own
four, and the ones they include, directly or through others, by an `includes` target or by a
reference in a membership expression. They are recorded whether or not they exist yet. An edit of
any other collection on the stage is ignored.
**Why:** Hydra 1 does not image a `UsdRenderPass`, so the data must be read from the stage; doing the
same in Hydra 2 keeps one code path. Converting includes/excludes/`includeRoot` is essential because
that is what Render Setup authors (the prototype read only `membershipExpression`). The listener is
what makes live collection editing update the viewport, which the prototype lacked.

### 4. Producer integration: where the filter sits
**What:** New virtual `HdVP2UsdProducer::SetRenderPassCollections(...)`.
- **Hydra 2** (`HdVP2SceneIndexProducer::Initialize`): insert the filter right after
  `sceneIndices.finalSceneIndex`, before material binding resolution. Paths there are stage paths,
  so expressions are used as authored.
- **Hydra 1** (`HdVP2UsdImagingDelegateProducer::Initialize`, before the delegate is created): find
  the render index's `HdMergingSceneIndex` from `GetTerminalSceneIndex()`, remove its single
  emulation input, and re-insert that input wrapped by the filter at `/`. Expressions are rebased
  onto `producerId` with `SdfPathExpression::ReplacePrefix`, because the delegate prefixes every prim.
  If the expected layout is not found, warn once and leave the stage unfiltered.
**Why:** In Hydra 2, placing the filter ahead of material resolution lets the existing unbound
material pruning drop materials that only pruned prims bind. In Hydra 1, wrapping the emulation
input is the only way to put a scene index in front of delegate-produced prims (inserting without
removing makes the filter a sibling that sees nothing); the same layout still holds in USD 0.26.5
(`renderIndex.cpp`). Keeping it behind the producer interface means `ProxyRenderDelegate` has one
code path.

### 5. `ProxyRenderDelegate::_UpdateRenderPass`
**What:** Called from `_UpdateSceneDelegate`, next to `SetExcludedPaths`. When the path version
changed or the resolver is dirty: resolve this shape's pass path, check `IsA<UsdRenderPass>`,
compute the expressions, and call the producer. The filter ignores unchanged expressions.
**Why:** Pruning destroys rprims, which must happen where exclusions are already applied (subscene
container available, outside `SyncAll`).

### 6. Matte (final step)
**What:** For matte gprims the filter overlays a constant green `displayColor`, opaque
`displayOpacity`, and an empty material binding, so VP2's existing fallback shader draws them.
**Why:** Pure data, so it works for every rprim type in both builds with no rprim code. The look is
lit green rather than flat; if a flat look is required, fall back to the prototype's approach
(flag primvar read in `mesh.cpp`, `Get3dSolidShader`).

### 7. Debug tracing
**What:** `HDVP2_DEBUG_RENDER_PASS` in `debugCodes.{h,cpp}`: path resolution, authored and rebased
expressions, splice result, and counts of prims removed, re-added, and dirtied.
**Why:** Every failure mode found in the prototype was silent.

## What is reused from the July prototype (`deboisj/render_pass_spike`)

Reused: the filter's invalidation logic, the Hydra 1 splice, prefix rebasing, the debug code, and
the demo stage. Changed: the trigger (active render layer instead of a scene-wide path),
includes/excludes support, reaction to collection edits, direct setter instead of a synthetic pass
prim, Hydra 2 integration through the producer, camera visibility as plain hiding, data-only
matte, instanced-prim handling, and automated tests. Not taken: the shadow-only shader node
(optional follow-up) and the unrelated edits on that branch.

## Invalidation

| Event | Detection | Action |
|---|---|---|
| Render layer activated, deactivated, targeted, or deleted, by Render Setup or a script; undo/redo | `ObjectsChanged` resyncing the pseudo-root | Ask for the pass again, re-resolve |
| Another render pass bound to the active layer | `ObjectsChanged` on the pseudo-root (root layer metadata) | Ask for the pass again, re-resolve |
| Scene loaded with a render layer active | New delegate starts with a stale version | First frame resolves |
| Render Setup bridge loaded or unloaded | Version of the registered function | Ask for the pass again |
| Pass prim appears later (render layer activated) or is resynced | `ObjectsChanged` at/above pass path | Re-resolve |
| Collection of the pass edited, or one it includes, wherever it is on the stage | `ObjectsChanged` on a property of a recorded collection, or a resync of its prim | Re-resolve |
| Any other collection edited | Ignored | None |
| Prims added, removed, dirtied | Filter's `_PrimsAdded/_PrimsRemoved/_PrimsDirtied` | Filtered as they pass |
| Stage replaced, `primPath` changed | Existing producer rebuild | New filter, first frame resolves |

## Implementation steps (one PR each)

Before step 1, write this plan to `render-pass-viewport-plan.md` at the repo root, as requested.

1. **Trigger.** `vp2RenderDelegate/activeRenderPass.{h,cpp}` (registered function and its version),
   `lib/usd/ui/renderSetup/renderLayers.cpp` (registers it from the render layer manager).
2. **Filter.** Add `vp2RenderDelegate/sceneIndex/renderPassSceneIndex.{h,cpp}` (prune and both
   visibility collections), compiled unconditionally in `vp2RenderDelegate/CMakeLists.txt`; add
   `HDVP2_DEBUG_RENDER_PASS`. Gtest beside `testSubtreeScopingSceneIndex.cpp`, built in both modes.
3. **Resolver.** Add `vp2RenderDelegate/renderPassResolver.{h,cpp}`. Gtest: `includeRoot` defaults,
   includes/excludes, expression mode, empty restrictive collection, prefix rebasing including `//`.
4. **Delegate and Hydra 1 wiring.** `usdProducer.h` (new virtual),
   `usdImagingDelegateProducer.{h,cpp}` (splice, rebase), `proxyRenderDelegate.{h,cpp}`
   (`_UpdateRenderPass`, `ProxyShapeData` version). Viewport tests run in the default build.
5. **Hydra 2 wiring.** `sceneIndexProducer.{h,cpp}`: insert the filter, implement the virtual.
   Same viewport tests in the scene index build; extend `testSceneIndexProducer.cpp`.
6. **Matte.** Overlay in the filter; verify that clearing matte restores the material in both
   builds, in particular with `HdsiUnboundMaterialPruningSceneIndex` in Hydra 2.

Optional follow-ups:
- **Shadow-casting camera visibility.** The prototype's shadow-only render item with an
  `MPxShaderOverride` (`handlesDraw`). Costs: an extra render item per mesh, a new node type and a DG
  node in the scene, meshes only, and no effect unless VP2 shadows are on.

## Known limitations
- An instance is filtered as a whole, by the path of the instance. A collection that names only
  prims inside an instance (instance proxies) does not filter them, and a restrictive visibility
  collection that includes only such prims hides the instance.
- Instances inside a native instance (nested instancing), and point instancers inside one, are
  filtered with the instance they are in, not on their own.
- The instances of a point instancer cannot be filtered individually.
- The matte collection does not apply to instances.
- A matte mesh that has geom subsets is removed and added back when it becomes matte or stops
  being so, because VP2 only reads the materials of subsets when it first draws the mesh.
- Expression predicates are evaluated by Hydra's predicate library, so USD-only predicates
  (`isa`, `kind`, `variant`) are not supported.
- The Hydra 1 splice depends on the render index's internal layout; it disables itself with a
  warning if a USD update changes that layout.
- Each pass or collection change scans every prim, and prune changes destroy and rebuild the
  affected rprims.
- Without the Render Setup bridge (mayaUsdUI not loaded), nothing is filtered, unless a
  function is registered some other way (`mayaUsd.lib.setActiveRenderPassFn` in Python).
- The scene-wide active render description path no longer has any effect on the viewport.
- Frame-all still includes hidden or pruned prims (bounding boxes come from USD).

## Changes after code review
- **Matte and geom subsets.** The subsets of a matte mesh lose their material too. Without this
  the faces of a subset that binds a material kept that material.
- **Colour after matte.** `HdVP2Mesh` now drops a `displayColor` the prim no longer has
  (`mesh.cpp`, `_UpdatePrimvarSources`). A mesh with neither colour nor material stayed green
  after it stopped being matte.
- **Instances are filtered by their own path in both builds.** In Hydra 1 the path given for an
  instance was the path of the geometry inside it; it is now the outermost instance, as in
  Hydra 2.
- **Selection.** The selection is built again when the collections of the pass change
  (`ProxyRenderDelegate::_UpdateRenderPass`). In Hydra 2, the selected native instances are looked
  up in the instance locations of their instancer (`_SelectedInstanceIds`): after an instance prim
  is removed, the positions the selection scene index gives for the others are stale.
- **Collections a `UsdRenderPass` does not have.** A visibility collection that is not applied
  resolves to everything, for the USD versions whose schema lacks some of the collections.
- **Batching.** `HdVP2SceneIndexProducer::SetRenderPassCollections` batches the notices of the
  filter placed ahead of instancing, as `SetExcludedPaths` does.
- **Instance renumbering.** `_RenumberInstances` uses a lookup table, so translating all the
  instances of an rprim is linear.
- **Tests added.** Unit: subsets of a matte mesh, instances and what is inside them, collections
  the prim does not have. Viewport: picking and selection while instances are hidden, 2,000
  instances with two hidden, and image comparisons of highlighting, matte, and matte with subsets
  (baselines in `VP2RenderDelegateRenderPassTest/baseline`).

## Changes after the second code review
- **Curves and points after matte.** `HdVP2BasisCurves` and `HdVP2Points` now drop a
  `displayColor` or `displayOpacity` the prim no longer has, as `HdVP2Mesh` does: curves and
  points without a colour of their own stayed green after they stopped being matte. The check is
  shared (`MayaUsdRPrim::_HasPrimvar`). Geom subsets are not concerned: only meshes draw them.
- **Python binding of the hook.** `mayaUsd.lib.setActiveRenderPassFn(callable or None)` and
  `mayaUsd.lib.getActiveRenderPass(stage)` (`lib/mayaUsd/python/wrapActiveRenderPass.cpp`).
- **Viewport tests without Render Setup.** `testVP2RenderDelegateRenderPass.py` no longer needs
  `AdskUsdRenderSetup`: it registers the function that tells which pass a stage previews, and
  registers it again to activate another pass. What is about Render Setup itself (targeted layer,
  binding while active, a scene saved with an active layer) is in
  `testVP2RenderDelegateRenderPassRenderSetup.py`, which is only added when Render Setup is found.
  Both share `test/testUtils/renderPassTestUtils.py`, and the tests of activation run in both.
- **Producer tests.** `testSceneIndexProducer.cpp` now tests `SetRenderPassCollections` on the
  Hydra 2 producer: prune and restore, materials restored after a prune, hidden gprims kept
  invisible, native instances removed ahead of instancing and filtered by their own path, the
  instance selected after an earlier one is hidden, matte, and switching collections.

## Verification

Build and run with `mk.sh build` and `mk.sh test --name <test>`.

- **Unit (steps 2-3):** gtests for the filter (each collection applied, cleared, switched; prims
  added while a pass is active; native instances masked or hidden one by one; point instancers
  filtered as a whole) and for the resolver.
- **Viewport (steps 4-5):** `test/lib/mayaUsd/render/vp2RenderDelegate/testVP2RenderDelegateRenderPass.py`,
  query-based like `testMarqueeSkipsExcludedPrimPaths` (hidden prims cannot be marquee-picked),
  registered in `TEST_SCRIPT_FILES_LAMBERT`, driven with `AdskUsdRenderSetup.RenderLayerManager`
  (create, bind, activate, target, delete) at first, and since the second review with a function
  the test registers itself (see above). Stage: port the prototype's
  `scripts/renderPassSpikeDemo.py` stage (nine cubes, three groups, five passes), extended with
  includes/excludes-authored collections and a native instance. Cases: each collection applied;
  **each collection cleared again**; **switching directly between two layers**; deactivating;
  collection edited while active; targeting a layer and editing its collections as overrides;
  binding another pass to the active layer; pass prim created after activation; a layer bound to a
  `UsdRenderSettings` prim (no filtering); two stages each filtered by their own layer; **save,
  reopen, and check the stage is filtered on load**.
- **Matte (step 6):** image-baseline test, including clearing matte.
- **Both builds:** run the suite in the default build and in one configured with
  `CMAKE_WANT_MAYAUSD_VP2_USE_SCENE_INDEX=ON`.
- **Manual:** enable `HDVP2_DEBUG_RENDER_PASS`, load the demo stage, target a layer in Render Setup,
  edit each collection, and watch the viewport; then activate a layer from the script editor.

## To verify during implementation
- `SdfPathExpression::ReplacePrefix` on expressions produced from rule maps (the prototype checked
  this by hand only).
