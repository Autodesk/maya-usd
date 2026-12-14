# Gaussian splats display styles, view-dependent color and controls

Branch `gagnonf/EMSUSD-Gaussian-Splats-Consolidated`. This document covers the nine commits on top of `gagnonf/EMSUSD-4297-Gaussian-Spalts-Display` (base `1eef90009`). It assumes you have read `ARCHITECTURE_EMSUSD-4297_v2.md`, which explains how a splat prim becomes a Maya draw call and how the stochastic quad pipeline works. Nothing here changes that pipeline. This work changes **what is drawn and when**, **which color a splat gets**, and **how a user steers it**.

It is organized as call stacks you can follow in the code. The important changes come first, minor ones last. Names are symbols, not line numbers, because the branch is being rebased.

![Gaussian splats in the Maya viewport](doc/images/gaussianSplatsDisplay/draw_modes.png)

## The idea in one paragraph

Before this work a splat prim owned one render item: the stochastic quads. Now it owns four, and a small decision function turns each one on or off per frame. Three of them are what the viewport display style asks for (splats when shaded, fat points in wireframe, a bounding box in bounding box style). The fourth is a selection highlight box. A user can override the display style with a **draw mode** stored in the prim's `customData`, and can thin the splat set (**density**) or limit how much view-dependent color is used (**radiance quality**) the same way. Because `customData` is not a Hydra primvar, a listener owned by the proxy render delegate watches for edits and dirties the rprim. View-dependent color comes from a texture of spherical harmonics (SH) coefficients that the geometry shader samples with a per-viewport camera direction. The Attribute Editor gets a "Gaussian splat" section with three controls that write those `customData` keys to the session layer as one undoable edit.

| Change | Where it lives | One line |
|---|---|---|
| Four render items and the enable decision | `HdVP2GaussianSplat` | Display style, draw mode, selection and display layers decide what draws |
| SH color texture | `HdVP2GaussianSplat`, `GaussianSplatGeometry_*.xml` | Color changes with camera direction, per viewport |
| `customData` settings and listener | `HdVP2GaussianSplat`, `GaussianSplatCustomDataListener` | Draw mode, density and radiance quality, applied next frame |
| Attribute Editor section | `ae/usdschemabase/*` | Drop-downs and a slider, one undo step each |
| Selection highlight | `HdVP2GaussianSplat` | Fourth render item, a box in the selection color |

## 1. Goal

- A splat prim must respond to the viewport display style like any other prim: shaded shows splats, wireframe shows something cheap and readable, bounding box shows a box. Each viewport follows its own style.
- A user must be able to force a look (for example, points only) whatever the viewport does.
- Splats must be pickable and visibly selected.
- View-dependent color (SH degree above 0) must look right from each camera, including two viewports at once, without a CPU re-upload on camera move.
- Settings stay out of the USD files. They are saved in the Maya scene through the session layer.

## 2. Core changes: public surface and key signatures

### Settings (`customData` on the splat prim)

| Key | Type | Values | Default | Effect |
|---|---|---|---|---|
| `AdskMayaGSplats:drawMode` | string | `followViewport`, `splats`, `points`, `splatsAndPoints`, `boundingBox` | `followViewport` | Which render items draw. Unknown values follow the viewport |
| `AdskMayaGSplats:density` | float | 0 to 100 | 100 | Percent of splats drawn, most opaque and largest first. A value of 0 or less, 100 or more, or an invalid type draws everything |
| `AdskMayaGSplats:radianceQuality` | string | `static`, `low`, `med`, `high` | `high` | Highest SH degree used: 0, 1, 2, 3. The degree in use is `min(quality, authored degree)`. Unknown values mean `high` |

### The four render items

`HdVP2GaussianSplat` has one repr, and the repr holds four `HdVP2DrawItem`s indexed by `DrawItemIndex`.

| Item | What it draws | Shader | Shown in follow mode when |
|---|---|---|---|
| `kSplatItem` | Stochastic quads (as in the 4297 doc) | Fallback CPV shader, or a per-prim clone when SH degree is above 0 | Shaded or textured |
| `kPointsItem` | One 2 px fat point per splat | Per-splat color if a color stream exists, otherwise 18% gray | Wireframe |
| `kBoundingBoxItem` | The prim extent as a box | Default particle color | Bounding box style |
| `kSelectionBBoxItem` | The same box, in the highlight color | Solid shader, highlight color | The prim is selected (any mode, any style) |

Why the items are separate: VP2 picks render items per viewport from each item's draw mode. That is how two viewports with different display styles can show different things from one rprim, with no extra work in `Sync`.

```cpp
// gaussianSplat.h
enum DrawItemIndex { kSplatItem, kBoundingBoxItem, kPointsItem, kSelectionBBoxItem };

class HdVP2GaussianSplat final : public HdRprim, public MayaUsdRPrim {
    void Sync(HdSceneDelegate*, HdRenderParam*, HdDirtyBits*, const TfToken& reprToken) override;
    // per item, on a worker thread:
    void _UpdateDrawItem(HdSceneDelegate*, HdVP2DrawItem*, DrawItemIndex);
    bool _ShouldEnableItem(DrawItemIndex) const;          // enable decision
    MHWRender::MGeometry::DrawMode _GetItemDrawMode(DrawItemIndex) const; // per-viewport style
    ...
};
```

### The enable decision (`_ShouldEnableItem`)

Rules apply in this order. The first match wins.

1. Hidden prim or filtered render tag: all four items are off.
2. Selection box: on only if the prim is selected, has splats, has a non-empty extent, and its display layer is not template or reference. Draw mode and display style are ignored. The empty-extent rule exists because a unit box would mislead.
3. Display layer **wireframe** override with an explicit draw mode: splats, points and bounding box are off.
4. Display layer **bounding box** override: only the bounding box is on.
5. Bounding box item: on for `followViewport` and `boundingBox`. A prim with invalid data is forced to `boundingBox` during `Sync`.
6. Points item: needs splats, and a mode of `followViewport`, `points` or `splatsAndPoints`.
7. Splat item: needs splats and a mode of `followViewport`, `splats` or `splatsAndPoints`.

`_GetItemDrawMode` then sets what the item answers to in VP2: in follow mode the splat item draws when shaded or textured, the points item when wireframe, the bounding box item when bounding box. Any explicit draw mode uses `kAll`, so the display style no longer matters. The selection box uses the selection highlight mode. Wireframe on shaded therefore shows splats and points together.

![Viewport display styles](doc/images/gaussianSplatsDisplay/display_styles.png)

### Settings reader and density ranking

```cpp
// gaussianSplat.cpp (file-local helpers)
HdVP2GaussianSplatDrawMode   _ReadDrawMode(const UsdPrim&);
HdVP2GaussianSplatRadianceQuality _ReadRadianceQuality(const UsdPrim&);
double                       _ReadDensity(const UsdPrim&);          // 0 means draw everything
std::vector<uint32_t>        _SelectSplats(/* opacities, scales */, size_t count);
```

- Density keeps `count = max(1, floor(N * pct / 100))` splats. The score is `clamp(opacity, 0, 1) * scale.x * scale.y * scale.z`. A missing opacity or scale counts as 1. A NaN score ranks last. Ties go to the lower splat index. The kept set comes from `nth_element`, so it is not sorted by index.
- Every buffer (positions, covariance, color and opacity, points color) and every SH texture row is read through the same `Source(i)` mapping, so a kept splat keeps its own data.
- The bounding box and selection box ignore density.

![Density at 100, 10 and 1](doc/images/gaussianSplatsDisplay/density.png)

## 3. How it fits together

### Call stack 1: one splat prim during Sync, after this work

```
HdVP2GaussianSplat::Sync                               (worker thread)
├─ _SyncCommon                                         selection status, render tag, display layer override
├─ if DirtyPrimvar
│  ├─ read drawMode, radianceQuality, density          from the UsdPrim (customData is not a primvar)
│  ├─ _FetchUpdateData(density)                        arrays + kept indices
│  ├─ _UpdateSplatBuffers                              validate, then positions, covariance,
│  │                                                    color/opacity, points streams
│  │   └─ shDegree = min(radianceQuality, authored degree)
│  │       ├─ > 0 → _UpdateSHTexture                   pack + enqueue texture creation
│  │       └─ = 0 → _ReleaseSHTexture                  splats use the SH0 color stream
│  └─ on any failure: drawMode = boundingBox, buffers reset, TF_WARN
├─ _SyncEndCommon
└─ _UpdateRepr → _UpdateDrawItem × 4 items
   ├─ _GetItemShader, _UpdateTransform, _ShouldEnableItem, _GetItemDrawMode
   └─ EnqueueCommit(lambda)                            main thread
      └─ setShader, setDrawMode, enable, setMatrix,
         setGeometryForRenderItem (bounding boxes: shared box; points: positions
         (+ color); splats: the four streams)
```

`DirtyDisplayLayers` forces the draw mode to be committed again, because display layer overrides reset it.

### Call stack 2: a customData edit reaches the viewport

`customData` is a prim field, not a Hydra primvar, so nothing dirties the rprim by default. `GaussianSplatCustomDataListener` fills that gap.

```mermaid
sequenceDiagram
    participant AE as Attribute Editor (Python)
    participant U as USD stage (session layer)
    participant L as GaussianSplatCustomDataListener
    participant P as HdVP2UsdProducer
    participant S as HdVP2GaussianSplat
    participant V as Maya viewport
    AE->>U: SetCustomDataByKey (one undo block)
    U-->>L: ObjectsChanged (customData field)
    L->>L: prim is a splat rprim? values differ from _lastValues?
    L->>P: MarkRprimDirty(DirtyPrimvar)
    L->>V: requestRefresh
    V->>S: next frame: Sync re-reads the three keys
```

Ownership: `ProxyRenderDelegate` holds the listener as a `unique_ptr`. It creates it in `_Populate` once the producer has populated, and resets it first in `_ClearRenderDelegate`, because it holds references to the producer and render index. The whole listener is compiled only for `PXR_VERSION >= 2605`.

The listener only dirties a prim when the three setting values actually changed. An unrelated `customData` edit on a splat prim re-syncs nothing visible, and an edit on a mesh is ignored.

### Call stack 3: view-dependent color

```
Sync (worker thread)
└─ _UpdateSHTexture
   ├─ _PackSHTexels      RGBA32F, texelsPerSplat = ceil(3 * (degree+1)^2 / 4)
   │                     rgb triples packed contiguously, splat i starts at texel i * texelsPerSplat
   │                     coefficients read with the authored stride, so a lower quality truncates
   └─ EnqueueCommit → acquireTexture("", ...)     main thread, unnamed texture, bound on the
                                                  per-prim shader clone with
                                                  shTexture, shTextureWidth, shTexelsPerSplat, shDegree

GPU, per viewport (GaussianSplatGeometry, geometry stage)
├─ viewDir = normalize(mat3(worldInverse) * (Pworld - worldcameraposition))   local space
├─ splatSHColor(texel fetch at primitiveID * texelsPerSplat, viewDir)
│     real SH basis up to degree 3, rgb = clamp(0.5 + sum, 0, 1)
└─ ColorFromGS = float4(rgb, 1)  →  SplatFallbackCPVShader  →  SplatPixel
```

- The camera position and world inverse are per-viewport semantics, so each viewport and each camera gets its own color. There is no CPU work and no re-commit when the camera moves.
- If degree is 0, or the texture does not fit the device, or creation fails, the splat keeps the SH0 color from the `diffuseColorOpacity` stream and uses the shared shader.
- The texture is **not cached**. It is created with an empty name and rebuilt on every primvar sync while the degree is above 0. The commit message of the radiance quality commit mentions a cache key. The code has none.
- `ColorFromGS` is a new varying. Writing `diffuseColorOpacity` in the geometry stage did not reach `mayaCPVPassing` in the pixel stage, so the splats drew gray.
- The per-prim shader is a clone of the shared CPV shader. Cloning happens under a static mutex, because Maya's shader API is not thread-safe and `Sync` runs in parallel.

![Radiance quality: diffuse only and full](doc/images/gaussianSplatsDisplay/radiance_quality.png)

### Call stack 4: Attribute Editor write path

```
AE template (ae_template.py)
└─ createGaussianSplatSection                   shown when the schema is UsdVolParticleField3DGaussianSplat
   └─ ParametersCustomControl(prim, GAUSSIAN_SPLAT_PARAMETERS)      parameterTable.py
      ├─ drop-down pick → _onMenuChanged → onParameterChanged
      ├─ slider drag   → _onDrag    → previewCustomDataParameter  (no undo record, live)
      └─ slider release → _onChanged → restore pre-drag value, then onParameterChanged
                                         └─ setCustomDataParameter  (parametersCustomControl.py)
                                            UsdUndoBlock + trackLayerStates(sessionLayer)
                                            + EditContext(sessionLayer) + SetCustomDataByKey
```

- A drag previews on the session layer without an undo record, then the release restores the value from before the drag and writes the final value once. One Ctrl+Z returns to the value before the drag, not to a preview.
- The write goes to the session layer only. The root layer and USD files are never touched, and the value is saved in the Maya scene.
- The parameter table (`ParameterRow`) holds key, type, widget, choices or range, default and label keys. The `STORAGE_PRIMVAR` constant exists but no code handles it yet.
- `UsdNoticeListener` refreshes the controls after outside edits, undo and redo.

![Attribute Editor section](doc/images/gaussianSplatsDisplay/attribute_editor.png)

### Selection highlight

A selected splat prim draws its bounding box in the highlight color: green for the lead selection, the active particle color otherwise. The box is its own render item, so a selection change only toggles it, with no geometry rebuild. It is not pickable. It shows in every display style and draw mode, survives display layer bounding box and shading-off overrides, and is hidden in template and reference layers and when the prim has no splats or no extent. The splat and points items use the selection mask `kSelectParticleShapes`.

![Selected splat prim](doc/images/gaussianSplatsDisplay/selection_highlight.png)

## 4. Usage: what a user or integrator does

- **Pick a draw mode:** select a splat prim, open the Attribute Editor, and use Gaussian splat > Draw mode.
- **Thin a heavy scene:** drag Density down. The most opaque and largest splats stay.
- **Cheaper color:** set Radiance quality to Diffuse only, Low or Medium. Splats with degree 0 are not affected.
- **From script:**

```python
from pxr import Usd
stage = ...  # the proxy shape stage
prim = stage.GetPrimAtPath('/aiGaussianSplat1')
with Usd.EditContext(stage, stage.GetSessionLayer()):
    prim.SetCustomDataByKey('AdskMayaGSplats:drawMode', 'points')
    prim.SetCustomDataByKey('AdskMayaGSplats:density', 25.0)
    prim.SetCustomDataByKey('AdskMayaGSplats:radianceQuality', 'low')
```

- **A prim with no authored `extent`:** the bounding box falls back to a unit box with a one-time warning, and the selection box is suppressed. The screenshots in this document were taken on `eagle.usd`, which has no extent, so one was authored on the session layer for the box shots.

## 5. Test coverage

I did not run the tests for this document. All render tests are integration tests that compare real viewport snapshots. Run them with `uv run poe test-local-maya -R testVP2RenderDelegateGaussianSplat` and `-R testAttributeEditorTemplate` from the workspace root.

### Automated

| Area | Tests (type) | What they check |
|---|---|---|
| Four items per display style | `test_TP_41` to `test_TP_48` (integration, snapshot) | Shaded and textured draw splats only. Wireframe draws gray discs. Bounding box style draws only the box. Wireframe on shaded draws both. A shading-off layer draws discs and no splats. Discs follow edited positions and come back after a mode change |
| Draw modes | `test_TP_09` to `test_TP_16`, `test_TP_20`, `test_TP_21`, `test_TP_39`, `test_TP_40` (integration) | Each mode draws only its items. Box spans the authored extent and follows the transform. No extent gives a unit box and one warning. Hidden and empty prims draw nothing. Unknown mode follows the viewport |
| Points mode | `test_TP_10`, `_11`, `_24` to `_35` (integration) | One disc per projected position, constant pixel radius under dolly and splat scale, SH0 color, opaque for transparent splats, invalid data falls back to the box, edits and moves are picked up |
| Display layer overrides | `test_TP_17` to `test_TP_19` (integration) | Bounding box and wireframe overrides, and the mode returning when the override is removed |
| Explicit modes vs style and material | `test_TP_49`, `test_TP_50` (integration) | Explicit modes ignore the display style and the default material override |
| Listener and next-frame refresh | `test_TP_07`, `_08`, `_23`, `_37`, `_38`, `testCustomDataEditOnMeshChangesNothing`, `testUnrelatedCustomDataEditOnSplatPrimChangesNoPixels` (integration) | First pick creates the key, script edits and one change block show next frame, new stage on the proxy shape still works, unrelated edits change no pixels |
| SH color and radiance quality | `testSphericalHarmonics*`, `testRadiance*`, `test_TP_55`, `_56`, `_61`, `test_sh_texture_applies_in_explicit_draw_modes` (integration) | Degrees 1 to 3, fallback degree, wrong sizes, camera move recolors, two viewports show their own color, half precision, each quality is distinct, quality is capped by the authored degree, undo and redo of a pick, `static` matches the SH0 image |
| Density | `testDensity*` (integration) | Half and tiny counts, ranking by opacity and scale, ties and NaN, kept splats keep their own data and SH rows, works in points mode and with SH, invalid values draw everything, edit, undo and clear, bounding box unaffected, mesh unaffected |
| Selection highlight | `testSelectionHighlightBoundingBox*`, `testNoSelectionHighlightBoundingBoxInTemplateOrReferenceLayer`, `testInvalidDataKeepsTheSelectionHighlight` (integration) | Lead color only when selected, every display style and draw mode, display layer overrides, no box in template and reference layers, box kept for invalid data |
| Attribute Editor section | `testGaussianSplatSection*`, `testSetCustomDataParameterWritesToSessionLayerAndUndoes`, `test_TP_01`, `_03`, `_04`, `_36`, `testDrawModeMenuPick*`, `testDensitySlider*`, `testRadianceQuality*` (UI, calls the control methods directly) | Section appears for splat prims only. Labels and defaults. Writes go to the session layer, never the root layer. Undo and redo. Drag is one undo step. Bad stored values fall back to the default. Outside edits refresh the control |

### Needs manual testing

- [ ] Drag the Density slider with the mouse, release, press Ctrl+Z once and confirm it returns to the value before the drag. Type a value in the field and pick from the real drop-downs. The tests call the callbacks and never fire real widget events.
- [ ] Two viewports side by side, one shaded and one wireframe, on the same prim. Each should follow its own style. Only one style per viewport is tested.
- [ ] Save the Maya scene, reopen it, and confirm the three settings come back. Export the USD and confirm the root layer has no `AdskMayaGSplats` keys.
- [ ] Select two splat prims, then switch between them. Confirm the section follows the selection.
- [ ] DirectX 11 on Windows: SH color (`GaussianSplatGeometry_HLSL.xml`) and the `ColorFromGS` fragment. HLSL is not testable on macOS. The `ColorFromGS` fragment is referenced by `SplatFallbackCPVShader.xml` but defined nowhere in this repo, so check it on each supported Maya version.
- [ ] A splat set large enough that the SH texture exceeds the GPU limit: expect an error and SH0 color. Texture creation failure and shader clone failure are untested.
- [ ] Density on millions of splats: the `nth_element` ranking runs in `Sync`. Check for a hitch while dragging.
- [ ] Point snapping and `WantsSelectPointsForGravity` on the points item. Hiding "particles" in the show menu should hide splats.
- [ ] Remove and re-add a splat prim, then edit its draw mode. The listener keeps `_lastValues` per path and never prunes it.
- [ ] USD below 26.05: the listener is compiled out, so settings changes would not refresh. The shader fragments still build.

## 6. Secondary changes

- `SplatFallbackShader.xml` and `GetSplatFallbackShader(color)` are removed. Every splat now uses the per-splat color shader, so the constant-color fallback is dead. `GetFallbackShader` returns null for the splat type. A few now-unreachable splat branches remain in `renderDelegate.cpp`.
- New shaders in `HdVP2RenderDelegate`: `GetSplatFatPointShader(const MColor&)` and `GetSplatCPVFatPointShader()`, both 2 px (USD points use 5 px). The fat point body is now shared in a private `GetFatPointShader(MShaderMap&, color, size)`.
- `ProxyRenderDelegate::GetSelectionHighlightColor` gains a particle field branch that uses the active particle color.
- The SH0 color stream is now always a float4 texture-type stream.
- New localized strings in `mayaUsdLibRegisterStrings.py`, and `parameterTable.py` and `parametersCustomControl.py` are installed by the AE CMake file.
- Review fixes and comment cleanup in the last two commits.

## 7. Key file index

| Area | File |
|---|---|
| Render items, enable decision, Sync, SH texture, density | `lib/mayaUsd/render/vp2RenderDelegate/gaussianSplat.{h,cpp}` |
| customData listener | `lib/mayaUsd/render/vp2RenderDelegate/gaussianSplatCustomDataListener.{h,cpp}` |
| Listener ownership, selection color | `lib/mayaUsd/render/vp2RenderDelegate/proxyRenderDelegate.{h,cpp}` |
| Fat point shaders, fallback shader removal | `lib/mayaUsd/render/vp2RenderDelegate/renderDelegate.{h,cpp}` |
| SH evaluation in the geometry stage | `lib/mayaUsd/render/vp2ShaderFragments/GaussianSplatGeometry_{GLSL,HLSL}.xml` |
| CPV graph, fragment registration | `lib/mayaUsd/render/vp2ShaderFragments/SplatFallbackCPVShader.xml`, `shaderFragments.cpp` |
| Attribute Editor section | `lib/mayaUsd/resources/ae/usdschemabase/{ae_template,parameterTable,parametersCustomControl}.py` |
| Strings and install | `lib/mayaUsd/resources/scripts/mayaUsdLibRegisterStrings.py`, `lib/mayaUsd/resources/ae/CMakeLists.txt` |
| Render tests | `test/lib/mayaUsd/render/vp2RenderDelegate/testVP2RenderDelegateGaussianSplat.py` |
| Attribute Editor tests | `test/lib/testAttributeEditorTemplate.py` |
| Screenshots | `doc/images/gaussianSplatsDisplay/` |
