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
#include "renderDelegate.h"

#include <pxr/base/arch/hints.h>
#include <pxr/base/gf/math.h>
#include <pxr/base/gf/matrix3f.h>
#include <pxr/base/gf/quatf.h>
#include <pxr/base/gf/quath.h>
#include <pxr/base/gf/vec3f.h>
#include <pxr/base/gf/vec3h.h>
#include <pxr/base/tf/diagnostic.h>
#include <pxr/base/vt/array.h>
#include <pxr/base/vt/types.h>
#include <pxr/base/vt/value.h>
#include <pxr/imaging/hd/repr.h>
#include <pxr/imaging/hd/sceneDelegate.h>
#include <pxr/imaging/hd/tokens.h>
#include <pxr/usd/usdVol/tokens.h>

#include <maya/MColor.h>
#include <maya/MProfiler.h>
#include <maya/MSelectionMask.h>

#include <algorithm>
#include <limits>

namespace MAYAUSD_NS_DEF {

namespace {

//! Factor converting the first SH coefficient to a color: rgb = 0.5 + kSH_C0 * coeff.
constexpr float kSH_C0 = 0.28209479177387814f;

//! SH degree used when the prim does not author it (schema fallback).
constexpr int kDefaultSHDegree = 3;

//! Highest SH degree supported by the schema.
constexpr int kMaxSHDegree = 3;

//! Quaternions shorter than this are replaced with the identity.
constexpr float kMinQuaternionLength = 1.0e-6f;

const MString kDiffuseColorOpacityStr("diffuseColorOpacity");
const MString kSplatCovarianceBottomLeftStr("splatCovarianceBottomLeft");
const MString kSplatCovarianceDiagonalStr("splatCovarianceDiagonal");

/*! \brief  Acquire numSplats values of a buffer for writing, creating it if needed.

    \return null when the buffer cannot be acquired.
*/
float* _AcquireFloatStream(
    std::shared_ptr<MHWRender::MVertexBuffer>& buffer,
    size_t                                     numSplats,
    int                                        dimension,
    MHWRender::MGeometry::Semantic             semantic = MHWRender::MGeometry::kTexture)
{
    if (!buffer) {
        const MHWRender::MVertexBufferDescriptor desc(
            "", semantic, MHWRender::MGeometry::kFloat, dimension);
        buffer.reset(new MHWRender::MVertexBuffer(desc));
    }
    return static_cast<float*>(buffer->acquire(static_cast<unsigned int>(numSplats), true));
}

//! Warn that a splat attribute has an unsupported type and that its default is used.
void _WarnUnsupportedType(const PXR_NS::SdfPath& id, const PXR_NS::TfToken& name)
{
    TF_WARN(
        "Gaussian splat %s: %s has an unsupported type, using the default.",
        id.GetText(),
        name.GetText());
}

//! Warn that a splat attribute has too few values and that its default is used.
void _WarnTooFewValues(
    const PXR_NS::SdfPath& id,
    const PXR_NS::TfToken& name,
    size_t                 size,
    size_t                 expected)
{
    TF_WARN(
        "Gaussian splat %s: %s has %zu values, %zu expected, using the default.",
        id.GetText(),
        name.GetText(),
        size,
        expected);
}

/*! \brief  Get the number of SH coefficients of each splat, (degree + 1)^2.

    \return zero when the degree is out of range.
*/
size_t _GetSHStride(PXR_NS::HdSceneDelegate* sceneDelegate, const PXR_NS::SdfPath& id)
{
    const PXR_NS::TfToken& name = PXR_NS::UsdVolTokens->radianceSphericalHarmonicsDegree;
    const PXR_NS::VtValue  value = sceneDelegate->Get(id, name);

    int degree = kDefaultSHDegree;
    if (value.IsHolding<int>()) {
        degree = value.UncheckedGet<int>();
    } else if (!value.IsEmpty()) {
        _WarnUnsupportedType(id, name);
    }

    if (degree < 0 || degree > kMaxSHDegree) {
        TF_WARN(
            "Gaussian splat %s: %s is %d, it must be in [0, %d].",
            id.GetText(),
            name.GetText(),
            degree,
            kMaxSHDegree);
        return 0;
    }
    return static_cast<size_t>(degree + 1) * static_cast<size_t>(degree + 1);
}

/*! \brief  The object-space covariance of a splat, R * S * S * transpose(R).

    The orientation is normalized, or replaced with the identity when degenerate.
*/
PXR_NS::GfMatrix3f
_ComputeCovarianceMat(const PXR_NS::GfQuatf& orientation, const PXR_NS::GfVec3f& scale)
{
    PXR_NS::GfQuatf rotation = PXR_NS::GfQuatf::GetIdentity();
    const float     length = orientation.GetLength();
    if (length > kMinQuaternionLength) {
        rotation = orientation / length;
    }

    const PXR_NS::GfMatrix3f scaledRotation
        = PXR_NS::GfMatrix3f(scale) * PXR_NS::GfMatrix3f(rotation);
    return scaledRotation.GetTranspose() * scaledRotation;
}

} // anonymous namespace

HdVP2GaussianSplat::HdVP2GaussianSplat(
    PXR_NS::HdVP2RenderDelegate* delegate,
    const PXR_NS::SdfPath&       id)
    : PXR_NS::HdRprim(id)
    , PXR_NS::MayaUsdRPrim(delegate, id)
{
    const MHWRender::MVertexBufferDescriptor desc(
        "", MHWRender::MGeometry::kPosition, MHWRender::MGeometry::kFloat, 3);

    _splatSharedData._positionsBuffer.reset(new MHWRender::MVertexBuffer(desc));
}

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

    // All splat attributes are primvars, including the positions.
    if (*dirtyBits & PXR_NS::HdChangeTracker::DirtyPrimvar) {
        const size_t numSplats = _UpdatePositionsShaderBuffer(delegate);
        const bool   validCovariance = _UpdateCovarianceShaderBuffers(delegate, numSplats);
        // The color buffer semantic depends on the covariance: update the colors last.
        const bool validColorOpacity
            = _UpdateColorOpacityShaderBuffer(delegate, numSplats, validCovariance);

        _splatSharedData._numSplats = numSplats;
        _splatSharedData._hasSplatColors = validCovariance && validColorOpacity;
    }

    _SyncEndCommon(*this, delegate, dirtyBits, reprToken, _sharedData, _reprs);

    // Draw item update is controlled by its own dirty bits.
    _UpdateRepr(delegate, reprToken);
}

/*! \brief  Fill the positions buffer.

    \return the number of splats, zero when there are no usable positions.
*/
size_t HdVP2GaussianSplat::_UpdatePositionsShaderBuffer(PXR_NS::HdSceneDelegate* sceneDelegate)
{
    const PXR_NS::SdfPath& id = GetId();

    // _CommitPositionsBuffer only deals with float points: cast half precision positions.
    const PXR_NS::VtValue positions = PXR_NS::VtValue::Cast<PXR_NS::VtVec3fArray>(
        sceneDelegate->Get(id, PXR_NS::UsdVolTokens->positions));
    const size_t numSplats = positions.GetArraySize();

    if (positions.IsEmpty() || numSplats == 0
        || numSplats > std::numeric_limits<unsigned int>::max()) {
        TF_WARN("Gaussian splat %s has no usable positions.", id.GetText());
        return 0;
    }

    _CommitPositionsBuffer(
        _splatSharedData._positionsBuffer.get(), positions.UncheckedGet<PXR_NS::VtVec3fArray>());
    return numSplats;
}

/*! \brief  Fill the color and opacity buffer: rgb from the SH0 coefficient, alpha from the opacity.

    Without usable coefficients the splats are drawn with a constant color and the opacity
    defaults to 1. The buffer is recreated when the semantic expected by the shader changes, and
    reset when it cannot be acquired.

    \param validCovariance whether the scales and orientations are coherent, so that the per-splat
           color shader can be used.
    \return true when the buffer was filled from usable coefficients and coherent opacities.
*/
bool HdVP2GaussianSplat::_UpdateColorOpacityShaderBuffer(
    PXR_NS::HdSceneDelegate* sceneDelegate,
    size_t                   numSplats,
    bool                     validCovariance)
{
    if (numSplats == 0) {
        return false;
    }

    const PXR_NS::SdfPath& id = GetId();

    // An attribute with too few values or an unsupported type is not used, and is not coherent.
    PXR_NS::VtValue coeffs;
    const size_t    shStride = _GetSHStride(sceneDelegate, id);
    if (shStride != 0) {
        const PXR_NS::TfToken& name = PXR_NS::UsdVolTokens->radianceSphericalHarmonicsCoefficients;
        coeffs = sceneDelegate->Get(id, name);
        if (!coeffs.IsEmpty() && coeffs.GetArraySize() < numSplats * shStride) {
            _WarnTooFewValues(id, name, coeffs.GetArraySize(), numSplats * shStride);
            coeffs = PXR_NS::VtValue();
        } else if (
            !coeffs.IsEmpty() && !coeffs.IsHolding<PXR_NS::VtVec3fArray>()
            && !coeffs.IsHolding<PXR_NS::VtVec3hArray>()) {
            _WarnUnsupportedType(id, name);
            coeffs = PXR_NS::VtValue();
        }
    }

    bool                   coherentOpacities = true;
    const PXR_NS::TfToken& opacitiesName = PXR_NS::UsdVolTokens->opacities;
    PXR_NS::VtValue        opacities = sceneDelegate->Get(id, opacitiesName);
    if (!opacities.IsEmpty() && opacities.GetArraySize() < numSplats) {
        _WarnTooFewValues(id, opacitiesName, opacities.GetArraySize(), numSplats);
        opacities = PXR_NS::VtValue();
        coherentOpacities = false;
    } else if (
        !opacities.IsEmpty() && !opacities.IsHolding<PXR_NS::VtFloatArray>()
        && !opacities.IsHolding<PXR_NS::VtHalfArray>()) {
        _WarnUnsupportedType(id, opacitiesName);
        opacities = PXR_NS::VtValue();
        coherentOpacities = false;
    }

    // The buffer is filled whenever the colors and opacities are valid, even if another attribute
    // prevents the per-splat color shader from being used. Its semantic follows the shader: only
    // the per-splat color shader reads it as a color.
    const bool valid = !coeffs.IsEmpty() && coherentOpacities;

    const MHWRender::MGeometry::Semantic       semantic = (valid && validCovariance)
        ? MHWRender::MGeometry::kColor
        : MHWRender::MGeometry::kTexture;
    std::shared_ptr<MHWRender::MVertexBuffer>& buffer = _splatSharedData._colorOpacityBuffer;
    if (buffer && buffer->descriptor().semantic() != semantic) {
        buffer.reset();
    }

    float* const bufferData = _AcquireFloatStream(buffer, numSplats, 4, semantic);
    if (!bufferData) {
        buffer.reset();
        return false;
    }

    const auto writeColors = [&](const auto& shCoeffs) {
        float* out = bufferData;
        for (size_t i = 0; i < numSplats; ++i, out += 4) {
            const auto& coeff = shCoeffs[i * shStride];
            out[0] = PXR_NS::GfClamp(0.5f + kSH_C0 * float(coeff[0]), 0.0f, 1.0f);
            out[1] = PXR_NS::GfClamp(0.5f + kSH_C0 * float(coeff[1]), 0.0f, 1.0f);
            out[2] = PXR_NS::GfClamp(0.5f + kSH_C0 * float(coeff[2]), 0.0f, 1.0f);
        }
    };
    if (!valid) {
        for (size_t i = 0; i < numSplats; ++i) {
            bufferData[4 * i] = bufferData[4 * i + 1] = bufferData[4 * i + 2] = 0.0f;
        }
    } else if (coeffs.IsHolding<PXR_NS::VtVec3hArray>()) {
        writeColors(coeffs.UncheckedGet<PXR_NS::VtVec3hArray>());
    } else if (coeffs.IsHolding<PXR_NS::VtVec3fArray>()) {
        writeColors(coeffs.UncheckedGet<PXR_NS::VtVec3fArray>());
    }

    const auto writeOpacities = [&](const auto& values) {
        for (size_t i = 0; i < numSplats; ++i) {
            bufferData[4 * i + 3] = PXR_NS::GfClamp(float(values[i]), 0.0f, 1.0f);
        }
    };
    if (opacities.IsHolding<PXR_NS::VtHalfArray>()) {
        writeOpacities(opacities.UncheckedGet<PXR_NS::VtHalfArray>());
    } else if (opacities.IsHolding<PXR_NS::VtFloatArray>()) {
        writeOpacities(opacities.UncheckedGet<PXR_NS::VtFloatArray>());
    } else {
        for (size_t i = 0; i < numSplats; ++i) {
            bufferData[4 * i + 3] = 1.0f;
        }
    }

    _CommitMVertexBuffer(buffer.get(), bufferData);
    return valid;
}

/*! \brief  Compute the covariance buffers from the orientations and scales.

    Missing orientations or scales default to the identity and a unit scale. A buffer that cannot
    be acquired is reset.

    \return true when both buffers were filled from coherent scales and orientations.
*/
bool HdVP2GaussianSplat::_UpdateCovarianceShaderBuffers(
    PXR_NS::HdSceneDelegate* sceneDelegate,
    size_t                   numSplats)
{
    if (numSplats == 0) {
        return false;
    }

    const PXR_NS::SdfPath& id = GetId();

    float* const diagonalData
        = _AcquireFloatStream(_splatSharedData._covarianceDiagonalBuffer, numSplats, 3);
    float* const bottomLeftData
        = _AcquireFloatStream(_splatSharedData._covarianceBottomLeftBuffer, numSplats, 3);
    bool valid = false;
    if (diagonalData && bottomLeftData) {
        bool                   coherentScales = true;
        bool                   coherentOrientations = true;
        const PXR_NS::TfToken& scalesName = PXR_NS::UsdVolTokens->scales;
        const PXR_NS::TfToken& orientationsName = PXR_NS::UsdVolTokens->orientations;
        PXR_NS::VtValue        scales = sceneDelegate->Get(id, scalesName);
        PXR_NS::VtValue        orientations = sceneDelegate->Get(id, orientationsName);

        // An attribute with too few values or an unsupported type is not used, and is not coherent.
        if (!scales.IsEmpty() && scales.GetArraySize() < numSplats) {
            _WarnTooFewValues(id, scalesName, scales.GetArraySize(), numSplats);
            scales = PXR_NS::VtValue();
            coherentScales = false;
        }
        if (!orientations.IsEmpty() && orientations.GetArraySize() < numSplats) {
            _WarnTooFewValues(id, orientationsName, orientations.GetArraySize(), numSplats);
            orientations = PXR_NS::VtValue();
            coherentOrientations = false;
        }

        // Compute the covariance of each splat and split it into its diagonal (xx, yy, zz) and
        // bottom left triangle (yx, zx, zy).
        const auto fillCovariances = [&](const auto& orientationsArray, const auto& scalesArray) {
            for (size_t i = 0; i < numSplats; ++i) {
                const PXR_NS::GfMatrix3f m = _ComputeCovarianceMat(
                    PXR_NS::GfQuatf(orientationsArray[i]), PXR_NS::GfVec3f(scalesArray[i]));
                float* const diagonal = diagonalData + 3 * i;
                float* const bottomLeft = bottomLeftData + 3 * i;
                diagonal[0] = m[0][0];
                diagonal[1] = m[1][1];
                diagonal[2] = m[2][2];
                bottomLeft[0] = m[1][0];
                bottomLeft[1] = m[2][0];
                bottomLeft[2] = m[2][1];
            }
        };

        // The array of the held precision, else null.
        const PXR_NS::VtQuathArray* orientationsH = orientations.IsHolding<PXR_NS::VtQuathArray>()
            ? &orientations.UncheckedGet<PXR_NS::VtQuathArray>()
            : nullptr;
        const PXR_NS::VtQuatfArray* orientationsF = orientations.IsHolding<PXR_NS::VtQuatfArray>()
            ? &orientations.UncheckedGet<PXR_NS::VtQuatfArray>()
            : nullptr;
        const PXR_NS::VtVec3hArray* scalesH = scales.IsHolding<PXR_NS::VtVec3hArray>()
            ? &scales.UncheckedGet<PXR_NS::VtVec3hArray>()
            : nullptr;
        const PXR_NS::VtVec3fArray* scalesF = scales.IsHolding<PXR_NS::VtVec3fArray>()
            ? &scales.UncheckedGet<PXR_NS::VtVec3fArray>()
            : nullptr;

        if (!orientations.IsEmpty() && !orientationsH && !orientationsF) {
            _WarnUnsupportedType(id, orientationsName);
            coherentOrientations = false;
        }
        if (!scales.IsEmpty() && !scalesH && !scalesF) {
            _WarnUnsupportedType(id, scalesName);
            coherentScales = false;
        }

        // Missing or unusable attributes default to the identity and a unit scale.
        PXR_NS::VtQuatfArray defaultOrientations;
        PXR_NS::VtVec3fArray defaultScales;
        if (!orientationsH && !orientationsF) {
            defaultOrientations = PXR_NS::VtQuatfArray(numSplats, PXR_NS::GfQuatf::GetIdentity());
            orientationsF = &defaultOrientations;
        }
        if (!scalesH && !scalesF) {
            defaultScales = PXR_NS::VtVec3fArray(numSplats, PXR_NS::GfVec3f(1.0f));
            scalesF = &defaultScales;
        }

        if (orientationsH && scalesH) {
            fillCovariances(*orientationsH, *scalesH);
        } else if (orientationsH && scalesF) {
            fillCovariances(*orientationsH, *scalesF);
        } else if (scalesH && orientationsF) {
            fillCovariances(*orientationsF, *scalesH);
        } else if (orientationsF && scalesF) {
            fillCovariances(*orientationsF, *scalesF);
        }

        valid = coherentScales && coherentOrientations;
    }
    // Commit an acquired buffer even if the other failed, to release it. It was not filled then:
    // zero it rather than upload whatever it held. Reset the buffer that failed.
    if (diagonalData) {
        if (!bottomLeftData) {
            std::fill_n(diagonalData, 3 * numSplats, 0.0f);
        }
        _CommitMVertexBuffer(_splatSharedData._covarianceDiagonalBuffer.get(), diagonalData);
    } else {
        _splatSharedData._covarianceDiagonalBuffer.reset();
    }
    if (bottomLeftData) {
        if (!diagonalData) {
            std::fill_n(bottomLeftData, 3 * numSplats, 0.0f);
        }
        _CommitMVertexBuffer(_splatSharedData._covarianceBottomLeftBuffer.get(), bottomLeftData);
    } else {
        _splatSharedData._covarianceBottomLeftBuffer.reset();
    }

    return valid;
}

/*! \brief  Returns the names of built-in primvars, i.e. primvars that are part of the core
            geometric schema for this prim.
*/
const PXR_NS::TfTokenVector& HdVP2GaussianSplat::GetBuiltinPrimvarNames() const
{
    static const PXR_NS::TfTokenVector primvarNames
        = { PXR_NS::UsdVolTokens->positions,
            PXR_NS::UsdVolTokens->opacities,
            PXR_NS::UsdVolTokens->scales,
            PXR_NS::UsdVolTokens->orientations,
            PXR_NS::UsdVolTokens->radianceSphericalHarmonicsDegree,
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

PXR_NS::HdDirtyBits HdVP2GaussianSplat::_PropagateDirtyBits(PXR_NS::HdDirtyBits bits) const
{
    _PropagateDirtyBitsCommon(bits, _reprs);
    return bits;
}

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

    std::unique_ptr<PXR_NS::HdVP2DrawItem> drawItem
        = std::make_unique<PXR_NS::HdVP2DrawItem>(_delegate, &_sharedData);

    MHWRender::MRenderItem* renderItem = _CreateSplatRenderItem(drawItem->GetDrawItemName());
    drawItem->AddUsage(PXR_NS::HdVP2DrawItem::kSelectionHighlight);
    _AddRenderItem(*drawItem, renderItem, *subSceneContainer);

    repr->AddDrawItem(std::move(drawItem));
}

/*! \brief  Create the render item used to draw the splats.

    The item is opaque, non-indexed (the primitive ID is the splat number) and never consolidated,
    as consolidation would offset the primitive ID.
*/
MHWRender::MRenderItem* HdVP2GaussianSplat::_CreateSplatRenderItem(const MString& name) const
{
    MHWRender::MRenderItem* const renderItem = MHWRender::MRenderItem::Create(
        name, MHWRender::MRenderItem::MaterialSceneItem, MHWRender::MGeometry::kPoints);

    renderItem->setDrawMode(
        static_cast<MHWRender::MGeometry::DrawMode>(
            MHWRender::MGeometry::kShaded | MHWRender::MGeometry::kTextured));
    renderItem->castsShadows(false);
    renderItem->receivesShadows(false);
    renderItem->setTreatAsTransparent(false);
    renderItem->setShader(_delegate->GetSplatFallbackShader(MColor()));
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

void HdVP2GaussianSplat::_UpdateRepr(
    PXR_NS::HdSceneDelegate* sceneDelegate,
    const PXR_NS::TfToken&   reprToken)
{
    PXR_NS::HdReprSharedPtr const& repr = _GetRepr(reprToken);
    if (!repr) {
        return;
    }

    _UpdateDrawItem(sceneDelegate, static_cast<PXR_NS::HdVP2DrawItem*>(repr->GetDrawItem(0)));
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

    // Use the per-splat color shader when the prim has colors, else the constant color shader.
    bool                        shaderChanged = false;
    MHWRender::MShaderInstance* shader = nullptr;
    if (_splatSharedData._hasSplatColors) {
        shader = _delegate->GetSplatFallbackCPVShader();
    } else {
        const PXR_NS::GfVec3f defaultColor
            = drawScene.GetDefaultColor(PXR_NS::HdPrimTypeTokens->particleField);
        shader = _delegate->GetSplatFallbackShader(
            MColor(defaultColor[0], defaultColor[1], defaultColor[2], 1.0f));
    }
    if (shader != nullptr && shader != drawItemData._shader) {
        drawItemData._shader = shader;
        stateToCommit._shader = shader;
        shaderChanged = true;
    }

    _UpdateTransform(stateToCommit, _sharedData, itemDirtyBits, /*isBoundingBoxItem*/ false);

    if (itemDirtyBits
        & (PXR_NS::HdChangeTracker::DirtyVisibility | PXR_NS::HdChangeTracker::DirtyRenderTag
           | PXR_NS::HdChangeTracker::DirtyPrimvar | PXR_NS::HdChangeTracker::DirtyExtent
           | DirtySelectionHighlight)) {
        bool enable = drawItem->GetVisible() && _splatSharedData._numSplats > 0;
        enable = enable && drawScene.DrawRenderTag(_splatSharedData._renderTag);

        if (drawItemData._enabled != enable) {
            drawItemData._enabled = enable;
            stateToCommit._enabled = &drawItemData._enabled;
        }
    }

    stateToCommit._geometryDirty
        = (itemDirtyBits & PXR_NS::HdChangeTracker::DirtyPrimvar) || shaderChanged;

    if (itemDirtyBits & DirtySelectionHighlight) {
        MSelectionMask selectionMask(MSelectionMask::kSelectParticleShapes);

#ifdef MAYA_NEW_POINT_SNAPPING_SUPPORT
        // Only unselected Rprims can be used for point snapping.
        if (param->WantsSelectPointsForGravity() && _selectionStatus == kUnselected) {
            selectionMask.addMask(MSelectionMask::kSelectPointsForGravity);
        }
#endif
        if (inTemplateMode || inReferenceMode) {
            selectionMask = MSelectionMask();
        }

        renderItem->setSelectionMask(selectionMask);
    }

    drawItem->ResetDirtyBits();

    // The commit owns the buffers: a later Sync can replace them before it runs.
    const std::shared_ptr<MHWRender::MVertexBuffer> positionsBuffer
        = _splatSharedData._positionsBuffer;
    const std::shared_ptr<MHWRender::MVertexBuffer> colorOpacityBuffer
        = _splatSharedData._colorOpacityBuffer;
    const std::shared_ptr<MHWRender::MVertexBuffer> covarianceDiagonalBuffer
        = _splatSharedData._covarianceDiagonalBuffer;
    const std::shared_ptr<MHWRender::MVertexBuffer> covarianceBottomLeftBuffer
        = _splatSharedData._covarianceBottomLeftBuffer;
    MHWRender::MIndexBuffer* indexBuffer = drawItemData._indexBuffer.get();

    _delegate->GetVP2ResourceRegistry().EnqueueCommit([drawItem,
                                                       stateToCommit,
                                                       param,
                                                       positionsBuffer,
                                                       colorOpacityBuffer,
                                                       covarianceDiagonalBuffer,
                                                       covarianceBottomLeftBuffer,
                                                       indexBuffer]() {
        MHWRender::MRenderItem* renderItem = drawItem->GetRenderItem();
        if (ARCH_UNLIKELY(!renderItem)) {
            return;
        }

        if (stateToCommit._shader != nullptr) {
            renderItem->setShader(stateToCommit._shader);
            renderItem->setTreatAsTransparent(false);
        }

        if (stateToCommit._enabled != nullptr) {
            renderItem->enable(*stateToCommit._enabled);
        }

        PXR_NS::ProxyRenderDelegate& drawScene = param->GetDrawScene();

        // The buffers do not exist until the Rprim has splats.
        if ((stateToCommit._geometryDirty || stateToCommit._boundingBox) && positionsBuffer
            && colorOpacityBuffer && covarianceDiagonalBuffer && covarianceBottomLeftBuffer
            && indexBuffer) {
            MHWRender::MVertexBufferArray vertexBuffers;
            vertexBuffers.addBuffer(kPositionsStr, positionsBuffer.get());
            vertexBuffers.addBuffer(kDiffuseColorOpacityStr, colorOpacityBuffer.get());
            vertexBuffers.addBuffer(
                kSplatCovarianceBottomLeftStr, covarianceBottomLeftBuffer.get());
            vertexBuffers.addBuffer(kSplatCovarianceDiagonalStr, covarianceDiagonalBuffer.get());

            drawScene.setGeometryForRenderItem(
                *renderItem, vertexBuffers, *indexBuffer, stateToCommit._boundingBox);
        }

        if (stateToCommit._worldMatrix != nullptr) {
            renderItem->setMatrix(stateToCommit._worldMatrix);
        }
    });
}

} // namespace MAYAUSD_NS_DEF
