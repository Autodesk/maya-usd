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
#include "gaussianSplat.h"

#include "drawItem.h"
#include "gaussianSplatCallback.h"
#include "renderDelegate.h"
#include "tokens.h"

#include <pxr/base/arch/hints.h>
#include <pxr/base/gf/half.h>
#include <pxr/base/gf/math.h>
#include <pxr/base/gf/quatf.h>
#include <pxr/base/gf/quath.h>
#include <pxr/base/gf/vec3h.h>
#include <pxr/base/trace/trace.h>
#include <pxr/base/vt/types.h>
#include <pxr/base/vt/value.h>
#include <pxr/imaging/hd/repr.h>
#include <pxr/imaging/hd/sceneDelegate.h>
#include <pxr/imaging/hd/tokens.h>
#include <pxr/usd/usd/attribute.h>
#include <pxr/usd/usd/prim.h>
#include <pxr/usd/usdVol/tokens.h>

#include <maya/MColor.h>
#include <maya/MProfiler.h>
#include <maya/MSelectionMask.h>

#include <algorithm>
#include <numeric>

namespace MAYAUSD_NS_DEF {

namespace {

//! Default shape of a splat: unit scale, identity orientation (x, y, z, w) and full opacity. These
//! are the schema fallbacks, and apply when the attribute is missing or too short.
constexpr float kDefaultScale = 1.0f;
constexpr float kDefaultOpacity = 1.0f;

//! Band 0 spherical harmonics constant (3DGS reference implementation).
constexpr float kSH_C0 = 0.28209479177387814f;

//! Highlight colors with alpha below this make the splats translucent (alpha multiplies the
//! opacity of each splat).
constexpr float kOpaqueAlphaThreshold = 0.999f;

//! Names of the per-splat vertex streams bound to the render item (consumed by the shader
//! fragments).
constexpr const char* kSplatScaleStream = "splatScale";
constexpr const char* kSplatColorStream = "splatColor";
constexpr const char* kSplatOrientationStream = "splatOrientation";
constexpr const char* kSplatOpacityStream = "splatOpacity";

//! Positions and colors can be authored in float or half precision.
bool _GetVec3fArray(const PXR_NS::VtValue& value, PXR_NS::VtVec3fArray& result)
{
    const PXR_NS::VtValue cast = PXR_NS::VtValue::Cast<PXR_NS::VtVec3fArray>(value);
    if (cast.IsEmpty()) {
        return false;
    }
    result = cast.UncheckedGet<PXR_NS::VtVec3fArray>();
    return true;
}

//! Opacities can be authored in float or half precision.
bool _GetFloatArray(const PXR_NS::VtValue& value, PXR_NS::VtFloatArray& result)
{
    const PXR_NS::VtValue cast = PXR_NS::VtValue::Cast<PXR_NS::VtFloatArray>(value);
    if (cast.IsEmpty()) {
        return false;
    }
    result = cast.UncheckedGet<PXR_NS::VtFloatArray>();
    return true;
}

//! Orientations can be authored in float or half precision. Vt has no cast from quath to quatf,
//! so each component is converted here. The result is stored x, y, z, w.
bool _GetOrientationArray(const PXR_NS::VtValue& value, PXR_NS::VtArray<PXR_NS::GfVec4f>& result)
{
    if (value.IsHolding<PXR_NS::VtQuatfArray>()) {
        const PXR_NS::VtQuatfArray& quats = value.UncheckedGet<PXR_NS::VtQuatfArray>();
        result.resize(quats.size());
        for (size_t i = 0; i < quats.size(); ++i) {
            const PXR_NS::GfVec3f& im = quats[i].GetImaginary();
            result[i] = PXR_NS::GfVec4f(im[0], im[1], im[2], quats[i].GetReal());
        }
        return true;
    }
    if (value.IsHolding<PXR_NS::VtQuathArray>()) {
        const PXR_NS::VtQuathArray& quats = value.UncheckedGet<PXR_NS::VtQuathArray>();
        result.resize(quats.size());
        for (size_t i = 0; i < quats.size(); ++i) {
            const PXR_NS::GfVec3h& im = quats[i].GetImaginary();
            result[i] = PXR_NS::GfVec4f(
                static_cast<float>(im[0]),
                static_cast<float>(im[1]),
                static_cast<float>(im[2]),
                static_cast<float>(quats[i].GetReal()));
        }
        return true;
    }
    return false;
}

/*! \brief  Acquire a float vertex buffer of numSplats entries, creating it when needed.

    VP2 pairs the streams of a shader with its fields by type, dimension and the order the buffers
    are bound in, not by name, so the descriptors have no name. Worker thread: the buffer is
    committed later, on the main thread.
*/
float* _AcquireStream(
    std::unique_ptr<MHWRender::MVertexBuffer>& buffer,
    MHWRender::MGeometry::Semantic             semantic,
    unsigned int                               dimension,
    size_t                                     numSplats)
{
    if (!buffer) {
        const MHWRender::MVertexBufferDescriptor desc(
            "", semantic, MHWRender::MGeometry::kFloat, dimension);
        buffer.reset(new MHWRender::MVertexBuffer(desc));
    }
    return static_cast<float*>(buffer->acquire(static_cast<unsigned int>(numSplats), true));
}

} // anonymous namespace

//! \brief  Constructor
HdVP2GaussianSplat::HdVP2GaussianSplat(
    PXR_NS::HdVP2RenderDelegate* delegate,
    const PXR_NS::SdfPath&       id
#if defined(HD_API_VERSION) && HD_API_VERSION >= 36
    )
    : PXR_NS::HdRprim(id)
#else
    ,
    const PXR_NS::SdfPath& instancerId)
    : PXR_NS::HdRprim(id, instancerId)
#endif
    , PXR_NS::MayaUsdRPrim(delegate, id)
{
    const MHWRender::MVertexBufferDescriptor desc(
        "", MHWRender::MGeometry::kPosition, MHWRender::MGeometry::kFloat, 3);

    _splatSharedData._positionsBuffer.reset(new MHWRender::MVertexBuffer(desc));
}

/*! \brief  Destructor

    Removes the splat items from the registry of the pre-draw callback, by id: the items
    themselves can already be destroyed (file new destroys the container first). No commit lambda
    of this Rprim is pending: Rprims are removed before the sync, and the commits are all run at
    the end of the previous one.
*/
HdVP2GaussianSplat::~HdVP2GaussianSplat()
{
    for (const MUint64 id : _splatItemIds) {
        RemoveSplatItemData(id);
    }
}

//! \brief  Synchronize VP2 state with scene delegate state based on dirty bits and repr
void HdVP2GaussianSplat::Sync(
    PXR_NS::HdSceneDelegate* delegate,
    PXR_NS::HdRenderParam*   renderParam,
    PXR_NS::HdDirtyBits*     dirtyBits,
    const PXR_NS::TfToken&   reprToken)
{
    if (!_SyncCommon(*this, delegate, renderParam, dirtyBits, _GetRepr(reprToken), reprToken)) {
        return;
    }

    MProfilingScope profilingScope(
        PXR_NS::HdVP2RenderDelegate::sProfilerCategory,
        MProfiler::kColorC_L2,
        _rprimId.asChar(),
        "HdVP2GaussianSplat::Sync");

    // The sorting mode hint has no dirty bit of its own (UsdImaging reports no change for it): a
    // change is seen at the next Sync caused by something else, so it is read every time.
    _splatSharedData._sortMode = GaussianSplatViewCore::SortModeFromHint(
        delegate->Get(GetId(), PXR_NS::UsdVolTokens->sortingModeHint)
            .GetWithDefault<PXR_NS::TfToken>());

    // All splat attributes (positions, shape, opacity, SH coefficients) are primvars.
    const bool primvarDirty = (*dirtyBits & PXR_NS::HdChangeTracker::DirtyPrimvar) != 0;
    if (primvarDirty) {
        _ReadSplatData(delegate);
        _UpdateColorBuffer();
        _UpdateShapeBuffers();
    }

    _SyncEndCommon(*this, delegate, dirtyBits, reprToken, _sharedData, _reprs);

    // After _SyncEndCommon: it stores the local-to-world matrix that the sort uses. Before it, the
    // first Sync would see an identity matrix.
    _UpdateSplatData(primvarDirty);

    // Draw item update is controlled by its own dirty bits.
    _UpdateRepr(delegate, reprToken);
}

//! \brief  Read the splat attributes through the scene delegate. Missing attributes stay empty.
void HdVP2GaussianSplat::_ReadSplatData(PXR_NS::HdSceneDelegate* sceneDelegate)
{
    const PXR_NS::SdfPath&        id = GetId();
    HdVP2GaussianSplatSharedData& data = _splatSharedData;

    if (_GetVec3fArray(sceneDelegate->Get(id, PXR_NS::UsdVolTokens->positions), data._points)) {
        _CommitPositionsBuffer(data._positionsBuffer.get(), data._points);
    } else {
        TF_WARN("Gaussian splat %s has no positions.", id.GetText());
        data._points.clear();
    }

    // The plain names are requested: the scene delegate maps them to the half precision forms
    // when only those are authored.
    data._scales.clear();
    _GetVec3fArray(sceneDelegate->Get(id, PXR_NS::UsdVolTokens->scales), data._scales);

    data._orientations.clear();
    _GetOrientationArray(
        sceneDelegate->Get(id, PXR_NS::UsdVolTokens->orientations), data._orientations);

    data._opacities.clear();
    _GetFloatArray(sceneDelegate->Get(id, PXR_NS::UsdVolTokens->opacities), data._opacities);

    data._shCoeffs.clear();
    _GetVec3fArray(
        sceneDelegate->Get(id, PXR_NS::UsdVolTokens->radianceSphericalHarmonicsCoefficients),
        data._shCoeffs);

    // The color space is metadata of the coefficients attribute, not a primvar value: it is read
    // from the USD prim, as basisCurves.cpp does. It is re-read whenever the primvars are.
    data._colorSpace.clear();
    auto* const param = static_cast<PXR_NS::HdVP2RenderParam*>(_delegate->GetRenderParam());
    const PXR_NS::UsdPrim usdPrim = param->GetDrawScene().GetUsdPrim(id);
    if (usdPrim) {
        const PXR_NS::UsdAttribute attr
            = usdPrim.GetAttribute(PXR_NS::UsdVolTokens->radianceSphericalHarmonicsCoefficients);
        if (attr) {
            data._colorSpace = attr.GetColorSpace().GetString();
        }
    }
}

/*! \brief  Fill the color buffer from band 0 of the spherical harmonics (view independent).

    Each splat has (degree + 1)^2 coefficients, and its color is 0.5 + C0 * sh0, clamped to
    [0, 1]. When the coefficients are missing or do not match the splat count, every splat gets the
    default points color. The opacity is not part of the color, it has its own stream, so alpha is
    zeroed.
*/
void HdVP2GaussianSplat::_UpdateColorBuffer()
{
    const HdVP2GaussianSplatSharedData& data = _splatSharedData;
    const size_t                        numSplats = data._points.size();
    if (numSplats == 0) {
        return;
    }

    // The geometry shader reads this stream with the orientation stream. Both are float4, so
    // VP2 pairs them in the order they are bound in (see _UpdateDrawItem).
    float* bufferData = _AcquireStream(
        _splatSharedData._colorBuffer, MHWRender::MGeometry::kTexture, 4, numSplats);
    if (!bufferData) {
        return;
    }

    const size_t shStride = data._shCoeffs.size() / numSplats;
    const bool   usable = shStride > 0 && data._shCoeffs.size() == shStride * numSplats;
    if (!usable) {
        TF_WARN(
            "Gaussian splat %s: missing or mismatched SH coefficients (%zu for %zu splats), "
            "using default color.",
            GetId().GetText(),
            data._shCoeffs.size(),
            numSplats);
    }

    auto* const param = static_cast<PXR_NS::HdVP2RenderParam*>(_delegate->GetRenderParam());
    const PXR_NS::GfVec3f defaultColor
        = param->GetDrawScene().GetDefaultColor(PXR_NS::HdPrimTypeTokens->points);
    for (size_t i = 0; i < numSplats; ++i) {
        const PXR_NS::GfVec3f color
            = usable ? kSH_C0 * data._shCoeffs[i * shStride] + PXR_NS::GfVec3f(0.5f) : defaultColor;
        for (size_t c = 0; c < 3; ++c) {
            bufferData[i * 4 + c] = PXR_NS::GfClamp(color[c], 0.0f, 1.0f);
        }
        bufferData[i * 4 + 3] = 0.0f;
    }

    _CommitMVertexBuffer(_splatSharedData._colorBuffer.get(), bufferData);
}

/*! \brief  Build the immutable data sorted by the pre-draw callback.

    A new version is built when the positions, the sorting mode hint or the local-to-world matrix
    changed. Each commit lambda registers the latest one on the main thread.
*/
void HdVP2GaussianSplat::_UpdateSplatData(bool primvarDirty)
{
    using GaussianSplatViewCore::SplatData;

    const PXR_NS::GfMatrix4d&               matrix = _sharedData.bounds.GetMatrix();
    const std::shared_ptr<const SplatData>& previous = _latestSplatData;

    if (!primvarDirty && previous && previous->localToWorld == matrix
        && previous->sortMode == _splatSharedData._sortMode) {
        return;
    }

    auto splat = std::make_shared<SplatData>();
    splat->points = _splatSharedData._points; // shares the array (copy-on-write)
    splat->sortMode = _splatSharedData._sortMode;
    splat->localToWorld = matrix;
    _latestSplatData = std::move(splat);
}

/*! \brief  Fill the scale, orientation and opacity streams of the geometry shader.

    Each stream has one entry per splat. An array that is too long is truncated and one that is too
    short is ignored (USD schema rule). A missing stream is filled with the default value (unit
    scale, identity orientation, full opacity). It is not an error.
*/
void HdVP2GaussianSplat::_UpdateShapeBuffers()
{
    HdVP2GaussianSplatSharedData& data = _splatSharedData;
    const size_t                  numSplats = data._points.size();
    if (numSplats == 0) {
        return;
    }

    constexpr auto kTexture = MHWRender::MGeometry::kTexture;

    if (float* out = _AcquireStream(data._scaleBuffer, kTexture, 3, numSplats)) {
        const bool usable = data._scales.size() >= numSplats;
        for (size_t i = 0; i < numSplats; ++i) {
            for (size_t c = 0; c < 3; ++c) {
                out[i * 3 + c] = usable ? data._scales[i][c] : kDefaultScale;
            }
        }
        _CommitMVertexBuffer(data._scaleBuffer.get(), out);
    }

    if (float* out = _AcquireStream(data._orientationBuffer, kTexture, 4, numSplats)) {
        const bool usable = data._orientations.size() >= numSplats;
        for (size_t i = 0; i < numSplats; ++i) {
            const PXR_NS::GfVec4f q = usable ? data._orientations[i] : PXR_NS::GfVec4f(0, 0, 0, 1);
            std::copy_n(q.data(), 4, out + i * 4);
        }
        _CommitMVertexBuffer(data._orientationBuffer.get(), out);
    }

    if (float* out = _AcquireStream(data._opacityBuffer, kTexture, 1, numSplats)) {
        const bool usable = data._opacities.size() >= numSplats;
        for (size_t i = 0; i < numSplats; ++i) {
            out[i] = usable ? PXR_NS::GfClamp(data._opacities[i], 0.0f, 1.0f) : kDefaultOpacity;
        }
        _CommitMVertexBuffer(data._opacityBuffer.get(), out);
    }
}

/*! \brief  Returns the names of built-in primvars, i.e. primvars that are part of the core
            geometric schema for this prim.
*/
const PXR_NS::TfTokenVector& HdVP2GaussianSplat::GetBuiltinPrimvarNames() const
{
    static const PXR_NS::TfTokenVector primvarNames
        = { PXR_NS::UsdVolTokens->positions,
            PXR_NS::UsdVolTokens->scales,
            PXR_NS::UsdVolTokens->orientations,
            PXR_NS::UsdVolTokens->opacities,
            PXR_NS::UsdVolTokens->radianceSphericalHarmonicsCoefficients };
    return primvarNames;
}

/*! \brief  Returns the minimal set of dirty bits to place in the
            change tracker for use in the first sync of this prim.
*/
PXR_NS::HdDirtyBits HdVP2GaussianSplat::GetInitialDirtyBitsMask() const
{
    constexpr PXR_NS::HdDirtyBits bits = PXR_NS::HdChangeTracker::InitRepr
        | PXR_NS::HdChangeTracker::DirtyExtent | PXR_NS::HdChangeTracker::DirtyPoints
        | PXR_NS::HdChangeTracker::DirtyPrimID | PXR_NS::HdChangeTracker::DirtyPrimvar
        | PXR_NS::HdChangeTracker::DirtyDisplayStyle | PXR_NS::HdChangeTracker::DirtyRepr
        | PXR_NS::HdChangeTracker::DirtyMaterialId | PXR_NS::HdChangeTracker::DirtyTransform
        | PXR_NS::HdChangeTracker::DirtyVisibility | PXR_NS::HdChangeTracker::DirtyRenderTag
        | DirtySelectionHighlight;

    return bits;
}

//! \brief  Add additional dirty bits
PXR_NS::HdDirtyBits HdVP2GaussianSplat::_PropagateDirtyBits(PXR_NS::HdDirtyBits bits) const
{
    _PropagateDirtyBitsCommon(bits, _reprs);
    return bits;
}

//! \brief  Initialize the given representation of this Rprim.
void HdVP2GaussianSplat::_InitRepr(const PXR_NS::TfToken& reprToken, PXR_NS::HdDirtyBits* dirtyBits)
{
    auto* const         param = static_cast<PXR_NS::HdVP2RenderParam*>(_delegate->GetRenderParam());
    MSubSceneContainer* subSceneContainer = param->GetContainer();
    if (ARCH_UNLIKELY(!subSceneContainer)) {
        return;
    }

    PXR_NS::HdReprSharedPtr repr = _InitReprCommon(*this, reprToken, _reprs, dirtyBits, GetId());
    if (!repr) {
        return;
    }

#if HD_API_VERSION < 35
    auto* drawItem = new PXR_NS::HdVP2DrawItem(_delegate, &_sharedData);
#else
    std::unique_ptr<PXR_NS::HdVP2DrawItem> drawItem
        = std::make_unique<PXR_NS::HdVP2DrawItem>(_delegate, &_sharedData);
#endif

    const MString&          name = drawItem->GetDrawItemName();
    MHWRender::MRenderItem* renderItem = nullptr;

    // One splat item per shaded style. The textured and untextured reprs can both be alive for a
    // few frames after a style switch: their draw modes do not overlap, so the splats are drawn
    // once. The other reprs draw nothing.
    if (reprToken == PXR_NS::HdVP2ReprTokens->smoothHull) {
        renderItem = _CreateSplatRenderItem(name, MHWRender::MGeometry::kTextured);
    } else if (reprToken == PXR_NS::HdVP2ReprTokens->smoothHullUntextured) {
        renderItem = _CreateSplatRenderItem(name, MHWRender::MGeometry::kShaded);
    }

    if (renderItem) {
#ifdef HAS_DEFAULT_MATERIAL_SUPPORT_API
        // As points.cpp: the shaded items are skipped when the default material is active.
        renderItem->setDefaultMaterialHandling(
            MHWRender::MRenderItem::SkipWhenDefaultMaterialActive);
#endif
        drawItem->AddUsage(PXR_NS::HdVP2DrawItem::kSelectionHighlight);
        _AddRenderItem(*drawItem, renderItem, *subSceneContainer);
        _splatItemIds.push_back(renderItem->InternalObjectId());
    }

#if HD_API_VERSION < 35
    repr->AddDrawItem(drawItem);
#else
    repr->AddDrawItem(std::move(drawItem));
#endif
}

//! \brief  Create the render item used to draw the splats, visible in the given draw modes.
MHWRender::MRenderItem* HdVP2GaussianSplat::_CreateSplatRenderItem(
    const MString&                 name,
    MHWRender::MGeometry::DrawMode drawMode) const
{
    MHWRender::MRenderItem* const renderItem = MHWRender::MRenderItem::Create(
        name, MHWRender::MRenderItem::MaterialSceneItem, MHWRender::MGeometry::kPoints);

    renderItem->setDrawMode(drawMode);
    renderItem->castsShadows(false);
    renderItem->receivesShadows(false);
    // Every splat item shares the splat shader. VP2 must not consolidate them: the pre-draw
    // callback sorts the index buffer of each item, and the items of different Rprims are drawn
    // in the order of the transparent pass.
    MHWRender::MShaderInstance* const shader = _delegate->GetGaussianSplatShader();
    renderItem->setShader(shader ? shader : _delegate->GetPointsFallbackShader(MColor()));
    // The shader outputs per-pixel transparency, which Maya can't detect statically. Flag the
    // item so it is drawn in the transparent pass with blending.
    renderItem->setTreatAsTransparent(true);
    _InitRenderItemCommon(renderItem);
    _SetWantConsolidation(*renderItem, false);

#ifdef MAYA_NEW_POINT_SNAPPING_SUPPORT
    MSelectionMask selectionMask(MSelectionMask::kSelectParticleShapes);
    selectionMask.addMask(MSelectionMask::kSelectPointsForGravity);
    renderItem->setSelectionMask(selectionMask);
#else
    renderItem->setSelectionMask(MSelectionMask::kSelectParticleShapes);
#endif

    renderItem->setObjectTypeExclusionFlag(MHWRender::MFrameContext::kExcludeNParticles);

    return renderItem;
}

//! \brief  Update the named repr object for this Rprim.
void HdVP2GaussianSplat::_UpdateRepr(
    PXR_NS::HdSceneDelegate* sceneDelegate,
    const PXR_NS::TfToken&   reprToken)
{
    PXR_NS::HdReprSharedPtr const& repr = _GetRepr(reprToken);
    if (!repr) {
        return;
    }

    const size_t numDrawItems = repr->GetDrawItems().size();
    for (size_t i = 0; i < numDrawItems; ++i) {
        PXR_NS::HdVP2DrawItem* drawItem = static_cast<PXR_NS::HdVP2DrawItem*>(repr->GetDrawItem(i));
        if (drawItem) {
            _UpdateDrawItem(sceneDelegate, drawItem);
        }
    }
}

/*! \brief  Update the draw item

    This call happens on worker threads and results of the change are collected
    in MayaUsdCommitState and enqueued for Commit on main-thread using CommitTasks
*/
void HdVP2GaussianSplat::_UpdateDrawItem(
    PXR_NS::HdSceneDelegate* sceneDelegate,
    PXR_NS::HdVP2DrawItem*   drawItem)
{
    if (drawItem->GetRenderItems().empty()) {
        return;
    }

    MHWRender::MRenderItem* renderItem = drawItem->GetRenderItem();
    PXR_NS::HdDirtyBits     itemDirtyBits = drawItem->GetDirtyBits();

    PXR_NS::MayaUsdCommitState             stateToCommit(drawItem->GetRenderItemData());
    PXR_NS::HdVP2DrawItem::RenderItemData& drawItemData = stateToCommit._renderItemData;

    auto* const param = static_cast<PXR_NS::HdVP2RenderParam*>(_delegate->GetRenderParam());
    PXR_NS::ProxyRenderDelegate& drawScene = param->GetDrawScene();

    const bool inTemplateMode = _displayLayerModes._displayType == PXR_NS::MayaUsdRPrim::kTemplate;
    const bool inReferenceMode
        = _displayLayerModes._displayType == PXR_NS::MayaUsdRPrim::kReference;

    _UpdateTransform(stateToCommit, _sharedData, itemDirtyBits, /*isBoundingBoxItem*/ false);

    // Determine if the render item should be enabled or not.
    if (itemDirtyBits
        & (PXR_NS::HdChangeTracker::DirtyVisibility | PXR_NS::HdChangeTracker::DirtyRenderTag
           | PXR_NS::HdChangeTracker::DirtyPoints | PXR_NS::HdChangeTracker::DirtyPrimvar
           | PXR_NS::HdChangeTracker::DirtyExtent | DirtySelectionHighlight)) {
        // Hide the item when there are no splats.
        bool enable = drawItem->GetVisible() && !_splatSharedData._points.empty();
        enable = enable && drawScene.DrawRenderTag(_splatSharedData._renderTag);

        if (drawItemData._enabled != enable) {
            drawItemData._enabled = enable;
            stateToCommit._enabled = &drawItemData._enabled;
        }
    }

    stateToCommit._geometryDirty
        = (itemDirtyBits
           & (PXR_NS::HdChangeTracker::DirtyPoints | PXR_NS::HdChangeTracker::DirtyPrimvar
              | DirtySelectionHighlight));

    // update selection mask if dirty
    if (itemDirtyBits & DirtySelectionHighlight) {
        MSelectionMask selectionMask(MSelectionMask::kSelectParticleShapes);

#ifdef MAYA_NEW_POINT_SNAPPING_SUPPORT
        // Only unselected Rprims can be used for point snapping.
        if (param->WantsSelectPointsForGravity() && _selectionStatus == kUnselected) {
            selectionMask.addMask(MSelectionMask::kSelectPointsForGravity);
        }
#endif
        // In template and reference mode, items should have no selection
        if (inTemplateMode || inReferenceMode) {
            selectionMask = MSelectionMask();
        }

        // The function is thread-safe, thus called in place to keep simple.
        renderItem->setSelectionMask(selectionMask);
    }

    // The shader: the shared splat shader of the color space of the splats and, for selected
    // splats and splats in template mode, of the highlight color they mix their color with (the
    // mix strength is a constant of the shader). Read here, the commit looks the shader up: a new
    // color space builds its color transform, which is done on the main thread.
    const bool updateShader
        = (itemDirtyBits & (PXR_NS::HdChangeTracker::DirtyPrimvar | DirtySelectionHighlight)) != 0;
    bool        tintEnabled = false;
    MColor      tintColor(0.0f, 0.0f, 0.0f, 1.0f);
    std::string colorSpace;
    if (updateShader) {
        colorSpace = _splatSharedData._colorSpace;
        tintEnabled = _selectionStatus != kUnselected || inTemplateMode;
        if (tintEnabled) {
            tintColor = _GetHighlightColor(PXR_NS::HdPrimTypeTokens->points);
            if (tintColor.a >= kOpaqueAlphaThreshold) {
                tintColor.a = 1.0f;
            }
        }
    }

    // Reset dirty bits because we've prepared commit state for this draw item.
    drawItem->ResetDirtyBits();

    MHWRender::MVertexBuffer* positionsBuffer = _splatSharedData._positionsBuffer.get();
    MHWRender::MVertexBuffer* colorBuffer = _splatSharedData._colorBuffer.get();
    MHWRender::MVertexBuffer* scaleBuffer = _splatSharedData._scaleBuffer.get();
    MHWRender::MVertexBuffer* orientationBuffer = _splatSharedData._orientationBuffer.get();
    MHWRender::MVertexBuffer* opacityBuffer = _splatSharedData._opacityBuffer.get();
    MHWRender::MIndexBuffer*  indexBuffer = drawItemData._indexBuffer.get();
    const std::shared_ptr<const GaussianSplatViewCore::SplatData> splatData = _latestSplatData;
    const unsigned int numSplats = static_cast<unsigned int>(_splatSharedData._points.size());
    PXR_NS::HdVP2RenderDelegate* const delegate = _delegate;

    _delegate->GetVP2ResourceRegistry().EnqueueCommit([drawItem,
                                                       stateToCommit,
                                                       param,
                                                       positionsBuffer,
                                                       colorBuffer,
                                                       scaleBuffer,
                                                       orientationBuffer,
                                                       opacityBuffer,
                                                       indexBuffer,
                                                       splatData,
                                                       numSplats,
                                                       delegate,
                                                       updateShader,
                                                       tintEnabled,
                                                       tintColor,
                                                       colorSpace]() {
        MHWRender::MRenderItem* renderItem = drawItem->GetRenderItem();
        if (ARCH_UNLIKELY(!renderItem)) {
            return;
        }

        if (stateToCommit._enabled != nullptr) {
            renderItem->enable(*stateToCommit._enabled);
        }

        if (updateShader) {
            MHWRender::MShaderInstance* const shader = tintEnabled
                ? delegate->GetGaussianSplatShader(colorSpace, tintColor)
                : delegate->GetGaussianSplatShader(colorSpace);
            if (shader && shader != renderItem->getShader()) {
                renderItem->setShader(shader);
            }
        }

        PXR_NS::ProxyRenderDelegate& drawScene = param->GetDrawScene();

        bool indexResized = false;
        if (numSplats > 0 && (stateToCommit._geometryDirty || stateToCommit._boundingBox)) {
            // The geometry shader pairs the streams with its fields by type, dimension and
            // the order they are bound in, not by name. The two float4 streams are paired in
            // the alphabetical order of their semantic names (splatColor before
            // splatOrientation), so the order is fixed: position, scale, color, orientation,
            // opacity. A failed bind silently shifts the pairing, so it is reported.
            MHWRender::MVertexBufferArray vertexBuffers;
            vertexBuffers.addBuffer(kPositionsStr, positionsBuffer);

            // The index buffer has one entry per splat, in drawing order. It is sized here, once
            // per count (identity order until the callback writes the sorted one). The callback
            // only rewrites it at this size.
            if (indexBuffer->size() != numSplats) {
                if (auto* const indices
                    = static_cast<uint32_t*>(indexBuffer->acquire(numSplats, true))) {
                    std::iota(indices, indices + numSplats, 0u);
                    indexBuffer->commit(indices);
                    indexResized = true;
                }
            }

            if (scaleBuffer && colorBuffer && orientationBuffer && opacityBuffer) {
                bool added = true;
                added
                    &= vertexBuffers.addBuffer(kSplatScaleStream, scaleBuffer) == MStatus::kSuccess;
                added
                    &= vertexBuffers.addBuffer(kSplatColorStream, colorBuffer) == MStatus::kSuccess;
                added &= vertexBuffers.addBuffer(kSplatOrientationStream, orientationBuffer)
                    == MStatus::kSuccess;
                added &= vertexBuffers.addBuffer(kSplatOpacityStream, opacityBuffer)
                    == MStatus::kSuccess;
                if (!added) {
                    TF_WARN("Gaussian splat streams could not be bound.");
                }
            }

            drawScene.setGeometryForRenderItem(
                *renderItem, vertexBuffers, *indexBuffer, stateToCommit._boundingBox);
        }

        if (stateToCommit._worldMatrix != nullptr) {
            renderItem->setMatrix(stateToCommit._worldMatrix);
        }

        // Register the data of the Rprim for the pre-draw callback, on the main thread, after the
        // index buffer is sized. The draw only reads it, and it runs during a draw, never during
        // a commit.
        SetSplatItemData(*renderItem, splatData, indexBuffer, indexResized);
    });
}

} // namespace MAYAUSD_NS_DEF
