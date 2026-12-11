# Gaussian splats in the Maya USD render delegate

Branch `gagnonf/EMSUSD-4297-Gaussian-Spalts-Display`. This document explains how the VP2 render delegate turns a USD scene into Maya draw calls, and where Gaussian splats plug into that path. It is written as call stacks you can follow in the code.

## The idea in one paragraph

Maya's Viewport 2.0 does not let a plugin issue draw calls. Instead, a `MPxSubSceneOverride` fills an `MSubSceneContainer` with `MRenderItem`s (geometry buffers plus a shader), and Maya draws them. Maya-usd borrows Hydra only for data preparation: a render index, a scene delegate (or scene index) and `HdEngine::Execute` sync every prim, but the render pass itself is empty. Each rprim converts USD data into VP2 vertex buffers on worker threads, then queues a commit lambda that runs on the main thread and hands the buffers to Maya.

Splats follow the same path with two differences. First, unlike `HdVP2Mesh`, which reads face topology and builds triangle, edge and selection index buffers, `HdVP2GaussianSplat` has no topology to process. It fills four vertex streams with one entry per splat: position, color and opacity, and two covariance streams. The index buffer that every draw item owns is passed to Maya but the splat code never fills it. Second, the draw is one point per splat, and a geometry shader expands each point into a screen-space ellipse. Opacity is stochastic: a pixel survives if `alpha > noise`, and survivors are written fully opaque. That makes the result order independent, so there is no blending and no depth sort.

![Gaussian splats in the Maya viewport](fly_1152pm.gif)

## Call stack 1: from Maya frame to committed render item

```
MPxSubSceneOverride::update                          (Maya, every viewport refresh)
└─ ProxyRenderDelegate::update                       proxyRenderDelegate.cpp:1365
   ├─ _InitRenderDelegate                            :729  (first frame only)
   │  ├─ new HdVP2RenderDelegate                     renderDelegate.cpp:670
   │  │    └─ registers shader fragments and fallback shaders
   │  ├─ HdRenderIndex::New
   │  └─ HdxTaskController, one dummy HdxRenderTask  :860  (only to bootstrap Sync)
   ├─ param->BeginUpdate(container, time)            gives rprims the subscene container
   ├─ _Populate                                      :874  (once)
   │  └─ HdVP2SceneIndexProducer::Populate           (or UsdImaging delegate producer)
   │     └─ HdRenderIndex inserts prims
   │        └─ HdVP2RenderDelegate::CreateRprim     :827
   │           └─ particleField → new HdVP2GaussianSplat
   ├─ _UpdateSceneDelegate                           :903  (time, root transform, visibility)
   ├─ _Execute                                       :1163
   │  ├─ _UpdateRenderTags, _UpdateSelectionStates   (selection and highlight dirty bits)
   │  ├─ ComputeCombinedDisplayStyles → reprSelector (wireframe, shaded, textured)
   │  ├─ MarkRprimDirty for display mode or color changes
   │  └─ HdEngine::Execute(renderIndex, dummyTasks)
   │     └─ HdRenderIndex::SyncAll
   │        ├─ HdVP2Material::Sync (sprims first)
   │        ├─ HdRprim::Sync per dirty rprim          see call stack 2
   │        └─ HdVP2RenderDelegate::CommitResources   renderDelegate.cpp:731
   │           └─ HdVP2ResourceRegistry::Commit       runs queued lambdas on the main thread
   │              └─ MRenderItem::setShader, enable, setMatrix
   │                 └─ ProxyRenderDelegate::setGeometryForRenderItem
   └─ param->EndUpdate
```

`HdVP2RenderPass::_Execute` is intentionally empty. Hydra never draws; Maya does, after `update` returns.

## Call stack 2: one splat prim during Sync

```
HdVP2GaussianSplat::_InitRepr                        gaussianSplat.cpp:482  (first Sync per repr)
├─ _InitReprCommon                                   creates the repr
├─ new HdVP2DrawItem
├─ _CreateSplatRenderItem                            :510  kPoints, opaque, non-indexed
│     SetWantConsolidation(false): consolidation would offset SV_PrimitiveID, the splat number
└─ _AddRenderItem → subSceneContainer.add

HdVP2GaussianSplat::Sync                             :167
├─ _SyncCommon                                       selection status, render tag, repr override
├─ if DirtyPrimvar (all splat data are primvars)
│  ├─ _UpdatePositionsShaderBuffer                   :198  positions → float3, sets _numSplats
│  ├─ _UpdateCovarianceShaderBuffers                 :325  scales + orientations → 2 × float3
│  │     (S·R)ᵀ(S·R) per splat, CPU, quaternion normalized
│  └─ _UpdateColorOpacityShaderBuffer                :224  SH0 + opacities → float4
│        runs last: shader choice needs the coherence flags of the others
├─ _SyncEndCommon → _SyncSharedData                  extent, transform, visibility, render tag
└─ _UpdateRepr → _UpdateDrawItem                     :554  (still on a worker thread)
   ├─ pick shader
   │  ├─ coherent colors → GetSplatFallbackCPVShader  (per-splat color)
   │  └─ otherwise → GetDefaultColor(particleField) → GetSplatFallbackShader(color)
   ├─ _UpdateTransform, enable flag, selection mask (kSelectParticleShapes)
   └─ EnqueueCommit(lambda)
      └─ setShader, enable, setGeometryForRenderItem(position, diffuseColorOpacity,
         splatCovarianceDiagonal, splatCovarianceBottomLeft, index buffer)
```

Rules that matter:
- **Color:** `rgb = clamp(0.5 + 0.2820948 * sh0, 0, 1)`. Only SH band 0 is used. The stride is `(degree+1)^2`, and the degree defaults to 3.
- **Coherence:** attributes of the wrong type or too short mark themselves incoherent, and the prim draws with the default particle color. Unauthored opacities, scales and orientations count as coherent.
- **Buffers:** the geometry stage always reads all four streams, so the commit needs all four even with the constant-color shader.
- **Lifetime:** the lambda captures the buffers as `shared_ptr`, because a later Sync can replace them before the commit runs.

## Call stack 3: from a point to pixels (on the GPU)

```
Maya draws the MRenderItem (one vertex per splat)
├─ Vertex stage: Maya's standard position passthrough
├─ GaussianSplatGeometry  (geometry stage, feature level 40)
│  1. cull if !(opacity >= 1/255), which also rejects NaN
│  2. project the center; cull if w <= 1e-6 or outside the depth range
│  3. 3D covariance from the two streams → 2D covariance J Σ Jᵀ (EWA)
│     clamp the linearization point to NDC ±1.3; add 0.3 px low-pass
│  4. extent = min(3, sqrt(2 ln(max(255 * opacity, 1)))) sigmas; cull if off screen
│  5. eigen-decompose the 2×2 → two screen axes → emit a 4-vertex quad
│     outputs: splatGaussianPosition (corner, in sigmas), splatOpacity
└─ SplatPixel  (pixel stage)
   1. d² = dot(g, g); discard if d² > 9
   2. alpha = opacity · exp(-0.5 d²); discard if alpha < 1/255
   3. noise = PCG4D(fragCoord.xyz, splatNumber); discard if alpha <= noise
      depth in the hash decorrelates overlapping splats
   4. mayaComputeSurfaceFinal → mayaSurfaceShaderOutput  (opaque color)
```

The splat number is `gl_PrimitiveID` in GLSL. HLSL passes it as a float varying, which is exact up to 2^24 splats.

## Data flow

```mermaid
sequenceDiagram
    participant H as Hydra (Sync)
    participant S as HdVP2GaussianSplat
    participant D as HdVP2RenderDelegate
    participant P as ProxyRenderDelegate
    participant V as VP2 (commit)
    H->>S: Sync(DirtyPrimvar, ...)
    S->>S: _UpdatePositionsShaderBuffer (sets _numSplats)
    S->>S: _UpdateCovarianceShaderBuffers (sets scale/orientation coherence)
    S->>S: _UpdateColorOpacityShaderBuffer (last: needs coherence flags)
    S->>S: _UpdateRepr -> _UpdateDrawItem
    alt hasColorOpacity and IsCoherent
        S->>D: GetSplatFallbackCPVShader()
    else
        S->>P: GetDefaultColor(particleField)
        S->>D: GetSplatFallbackShader(color)
    end
    S->>V: EnqueueCommit: setShader, setGeometryForRenderItem(4 streams + index buffer)
```

```mermaid
flowchart LR
    subgraph C++
      B1[position]
      B2[diffuseColorOpacity float4]
      B3[splatCovarianceDiagonal float3]
      B4[splatCovarianceBottomLeft float3]
    end
    B1 & B2 & B3 & B4 --> G[GaussianSplatGeometry: point to quad]
    G -- splatGaussianPosition, splatOpacity --> PX[SplatPixel: falloff and stochastic discard]
    PX --> O[mayaSurfaceShaderOutput]
```

## Registration and fallbacks

Fragment registration lives in `vp2ShaderFragments/shaderFragments.cpp`, called while `HdVP2RenderDelegate` initializes.

```
registerFragments
└─ _RegisterGaussianSplatFragments(fragmentManager, language)
   ├─ legacy OpenGL ("Cg") viewport → warning, nothing registered
   ├─ add GaussianSplatGeometry, SplatPixel (GLSL or HLSL)
   └─ add graphs SplatFallbackShader, SplatFallbackCPVShader
      both chain SplatPixel → mayaComputeSurfaceFinal → mayaSurfaceShaderOutput
```

- Splat fragments have their own token set and name lists, so a failure disables splats only. `registerFragments()` still succeeds.
- The geometry stage is not in the graph XML. C++ adds it with `addInputFragment("GaussianSplatGeometry", "GPUStage", "GPUStage")`.
- `GetSplatFallbackShader` and `GetSplatFallbackCPVShader` return null when registration failed.
- Feature gate: `PXR_VERSION >= 2605`, enforced in CMake and in `CreateRprim`.

## Testing

All tests are in `test/lib/mayaUsd/render/vp2RenderDelegate/testVP2RenderDelegateGaussianSplat.py` (integration, real viewport snapshots, no baseline images because output is stochastic). Run with `ctest -R testVP2RenderDelegateGaussianSplat`. This document does not claim they pass.

Not yet verified manually:
- [ ] DirectX 11 on Windows (`mul` order, 0..w depth cull, `SV_PrimitiveID`).
- [ ] Legacy OpenGL viewport: expect a warning and no splats. The `TF_VERIFY(shader)` in the CPV cache loop may fire when the splat graph is absent.
- [ ] Selection, picking and point snapping on a splat prim.
- [ ] Interaction with meshes, X-ray and AO, since splats write depth.
- [ ] Temporal stability under camera motion, and performance at millions of splats (CPU covariance, single-threaded).
