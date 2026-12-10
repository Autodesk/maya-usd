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

#include "bboxGeom.h"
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
#include <pxr/usd/usd/prim.h>
#include <pxr/usd/usdVol/tokens.h>

#include <maya/MColor.h>
#include <maya/MProfiler.h>
#include <maya/MSelectionMask.h>
#include <maya/MStateManager.h>
#include <maya/MTextureManager.h>
#include <maya/MViewport2Renderer.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <limits>
#include <memory>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

namespace MAYAUSD_NS_DEF {

namespace {

//! SH degree of a prim whose authored degree has an unsupported type or is out of range.
constexpr short kInvalidSHDegree = -1;

} // namespace

//! The arrays fetched by one Sync, and the splats kept for drawing. Nothing may keep it after Sync.
struct HdVP2GaussianSplatUpdateData
{
    PXR_NS::VtValue _positions;
    PXR_NS::VtValue _coeffs;
    PXR_NS::VtValue _opacities;
    PXR_NS::VtValue _scales;
    PXR_NS::VtValue _orientations;

    //! Authored SH degree, or the schema fallback. Never inferred from the number of coefficients.
    short _shDegree { kInvalidSHDegree };

    //! Number of SH coefficients of each splat, (degree + 1)^2.
    size_t _shStride { 0 };

    //! Source index of each drawn splat. Empty when every splat is drawn.
    std::vector<uint32_t> _kept;

    //! Number of splats of the prim (N), from the positions.
    size_t NumSplats() const { return _positions.GetArraySize(); }

    //! Number of splats to draw, K <= N.
    size_t NumDrawn() const { return _kept.empty() ? NumSplats() : _kept.size(); }

    //! The source index of the i-th drawn splat.
    size_t Source(size_t i) const { return _kept.empty() ? i : _kept[i]; }
};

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
const MString kSplatIndexStr("splatIndex");

//! customData keys of the splat prims.
const PXR_NS::TfToken kDrawModeKey("AdskMayaGSplats:drawMode");
const PXR_NS::TfToken kDensityKey("AdskMayaGSplats:density");
const PXR_NS::TfToken kRadianceQualityKey("AdskMayaGSplats:radianceQuality");

//! Every display style but the bounding box, as in the wireframe display layer override.
constexpr auto kDrawModeAllButBBox = static_cast<MHWRender::MGeometry::DrawMode>(
    MHWRender::MGeometry::kAll & ~MHWRender::MGeometry::kBoundingBox);

//! Every display style, drawn only while selection highlighting is on.
constexpr auto kDrawModeSelectionHighlight = static_cast<MHWRender::MGeometry::DrawMode>(
    MHWRender::MGeometry::kAll | MHWRender::MGeometry::kSelectionHighlighting);

bool _ShouldShowSplats(HdVP2GaussianSplatDrawMode mode)
{
    return mode == HdVP2GaussianSplatDrawMode::kFollowViewport
        || mode == HdVP2GaussianSplatDrawMode::kSplats
        || mode == HdVP2GaussianSplatDrawMode::kSplatsAndPoints;
}

bool _ShouldShowPoints(HdVP2GaussianSplatDrawMode mode)
{
    return mode == HdVP2GaussianSplatDrawMode::kFollowViewport
        || mode == HdVP2GaussianSplatDrawMode::kPoints
        || mode == HdVP2GaussianSplatDrawMode::kSplatsAndPoints;
}

//! Read a string customData value of a prim, empty when missing or not a string.
std::string _ReadCustomDataString(const PXR_NS::UsdPrim& prim, const PXR_NS::TfToken& key)
{
    if (prim) {
        const PXR_NS::VtValue value = prim.GetCustomDataByKey(key);
        if (value.IsHolding<std::string>()) {
            return value.UncheckedGet<std::string>();
        }
    }
    return std::string();
}

//! Read the draw mode of a prim from its customData, following the viewport when missing or
//! unknown.
HdVP2GaussianSplatDrawMode _ReadDrawMode(const PXR_NS::UsdPrim& prim)
{
    const std::string mode = _ReadCustomDataString(prim, kDrawModeKey);
    if (mode == "splats") {
        return HdVP2GaussianSplatDrawMode::kSplats;
    } else if (mode == "points") {
        return HdVP2GaussianSplatDrawMode::kPoints;
    } else if (mode == "splatsAndPoints") {
        return HdVP2GaussianSplatDrawMode::kSplatsAndPoints;
    } else if (mode == "boundingBox") {
        return HdVP2GaussianSplatDrawMode::kBoundingBox;
    }
    return HdVP2GaussianSplatDrawMode::kFollowViewport;
}

//! Read the radiance quality of a prim from its customData, high when missing or unknown.
HdVP2GaussianSplatRadianceQuality _ReadRadianceQuality(const PXR_NS::UsdPrim& prim)
{
    const std::string quality = _ReadCustomDataString(prim, kRadianceQualityKey);
    if (quality == "static") {
        return HdVP2GaussianSplatRadianceQuality::kStatic;
    } else if (quality == "low") {
        return HdVP2GaussianSplatRadianceQuality::kLow;
    } else if (quality == "med") {
        return HdVP2GaussianSplatRadianceQuality::kMed;
    }
    return HdVP2GaussianSplatRadianceQuality::kHigh;
}

//! Read the density of a prim from its customData, a percentage. 100% when missing
double _ReadDensity(const PXR_NS::UsdPrim& prim)
{
    if (!prim) {
        // Not expected: a splat rprim always has its prim. Draw nothing.
        return 0.0;
    }

    const PXR_NS::VtValue value = prim.GetCustomDataByKey(kDensityKey);
    double                percentage = 100.0;
    if (value.IsHolding<double>()) {
        percentage = value.UncheckedGet<double>();
    } else if (value.IsHolding<float>()) {
        percentage = value.UncheckedGet<float>();
    } else if (value.IsHolding<int>()) {
        percentage = value.UncheckedGet<int>();
    }
    return std::isnan(percentage) ? 100.0 : percentage;
}

/*! \brief  Select the numKept most important splats of numSplats (numKept < numSplats).

    The importance is the opacity times the product of the scale. A missing opacity or scale counts
    as 1, and a not-a-number score ranks last. Ties go to the lower index.
*/
std::vector<uint32_t> _SelectSplats(
    const PXR_NS::VtValue& opacities,
    const PXR_NS::VtValue& scales,
    size_t                 numSplats,
    size_t                 numKept)
{
    const PXR_NS::VtValue opacityValues = opacities.GetArraySize() >= numSplats
        ? PXR_NS::VtValue::Cast<PXR_NS::VtFloatArray>(opacities)
        : PXR_NS::VtValue();
    const PXR_NS::VtValue scaleValues = scales.GetArraySize() >= numSplats
        ? PXR_NS::VtValue::Cast<PXR_NS::VtVec3fArray>(scales)
        : PXR_NS::VtValue();
    const PXR_NS::VtFloatArray* const opacityArray = opacityValues.IsHolding<PXR_NS::VtFloatArray>()
        ? &opacityValues.UncheckedGet<PXR_NS::VtFloatArray>()
        : nullptr;
    const PXR_NS::VtVec3fArray* const scaleArray = scaleValues.IsHolding<PXR_NS::VtVec3fArray>()
        ? &scaleValues.UncheckedGet<PXR_NS::VtVec3fArray>()
        : nullptr;

    std::vector<std::pair<float, uint32_t>> scoreIndexPairs(numSplats);
    for (size_t i = 0; i < numSplats; ++i) {
        const float opacity = opacityArray ? PXR_NS::GfClamp((*opacityArray)[i], 0.0f, 1.0f) : 1.0f;
        const PXR_NS::GfVec3f scale = scaleArray ? (*scaleArray)[i] : PXR_NS::GfVec3f(1.0f);
        const float           score = opacity * (scale[0] * scale[1] * scale[2]);
        // A not-a-number score ranks last, so that the scores have a strict order.
        scoreIndexPairs[i] = { std::isnan(score) ? -std::numeric_limits<float>::infinity() : score,
                               static_cast<uint32_t>(i) };
    }

    std::nth_element(
        scoreIndexPairs.begin(),
        scoreIndexPairs.begin() + numKept,
        scoreIndexPairs.end(),
        [](const std::pair<float, uint32_t>& a, const std::pair<float, uint32_t>& b) {
            return a.first != b.first ? a.first > b.first : a.second < b.second;
        });

    std::vector<uint32_t> kept(numKept);
    for (size_t i = 0; i < numKept; ++i) {
        kept[i] = scoreIndexPairs[i].second;
    }
    return kept;
}

//! Drop the plug-in reference of a buffer on the main thread: Maya frees a buffer when its last
//! reference goes, and Sync runs on worker threads.
void _ReleaseBuffer(
    PXR_NS::HdVP2RenderDelegate*               delegate,
    std::shared_ptr<MHWRender::MVertexBuffer>& buffer)
{
    if (!buffer) {
        return;
    }
    delegate->GetVP2ResourceRegistry().EnqueueCommit([released = std::move(buffer)]() {});
}

//! Acquire numSplats values of a buffer for writing, creating it if needed. Null on failure.
float* _AcquireFloatStream(
    PXR_NS::HdVP2RenderDelegate*               delegate,
    std::shared_ptr<MHWRender::MVertexBuffer>& buffer,
    size_t                                     numSplats,
    int                                        dimension,
    MHWRender::MGeometry::Semantic             semantic = MHWRender::MGeometry::kTexture)
{
    // Maya keeps the old capacity when asked for fewer vertices: start over.
    if (buffer && buffer->vertexCount() > numSplats) {
        _ReleaseBuffer(delegate, buffer);
    }
    if (!buffer) {
        const MHWRender::MVertexBufferDescriptor desc(
            "", semantic, MHWRender::MGeometry::kFloat, dimension);
        buffer.reset(new MHWRender::MVertexBuffer(desc));
    }
    return static_cast<float*>(buffer->acquire(static_cast<unsigned int>(numSplats), true));
}

void _WarnUnsupportedType(const PXR_NS::SdfPath& id, const PXR_NS::TfToken& name)
{
    TF_WARN(
        "Gaussian splat %s: %s has an unsupported type: drawn as a bounding box.",
        id.GetText(),
        name.GetText());
}

void _WarnTooFewValues(
    const PXR_NS::SdfPath& id,
    const PXR_NS::TfToken& name,
    size_t                 size,
    size_t                 expected)
{
    TF_WARN(
        "Gaussian splat %s: %s has %zu values, %zu expected: drawn as a bounding box.",
        id.GetText(),
        name.GetText(),
        size,
        expected);
}

//! Read the SH degree, the schema fallback when not authored. kInvalidSHDegree, with a warning,
//! when the authored value has an unsupported type or is not in [0, kMaxSHDegree].
short _ReadSHDegree(PXR_NS::HdSceneDelegate* sceneDelegate, const PXR_NS::SdfPath& id)
{
    const PXR_NS::TfToken& name = PXR_NS::UsdVolTokens->radianceSphericalHarmonicsDegree;
    const PXR_NS::VtValue  value = sceneDelegate->Get(id, name);
    if (value.IsEmpty()) {
        return kDefaultSHDegree;
    }
    if (!value.IsHolding<int>()) {
        _WarnUnsupportedType(id, name);
        return kInvalidSHDegree;
    }
    const int degree = value.UncheckedGet<int>();
    if (degree < 0 || degree > kMaxSHDegree) {
        TF_WARN(
            "Gaussian splat %s: %s is %d, it must be in [0, %d]: drawn as a bounding box.",
            id.GetText(),
            name.GetText(),
            degree,
            kMaxSHDegree);
        return kInvalidSHDegree;
    }
    return static_cast<short>(degree);
}

//! Check an attribute that holds one value per splat. A missing attribute is valid.
template <class FloatArray, class HalfArray>
bool _CheckSplatAttribute(
    const PXR_NS::VtValue& value,
    const PXR_NS::SdfPath& id,
    const PXR_NS::TfToken& name,
    size_t                 expected)
{
    if (value.IsEmpty()) {
        return true;
    }
    if (!value.IsHolding<FloatArray>() && !value.IsHolding<HalfArray>()) {
        _WarnUnsupportedType(id, name);
        return false;
    }
    if (value.GetArraySize() < expected) {
        _WarnTooFewValues(id, name, value.GetArraySize(), expected);
        return false;
    }
    return true;
}

/*! \brief  Check that the splats can be drawn, warning about every problem found.

    The SH coefficients must be authored, with (degree + 1)^2 values per splat. The opacities,
    scales and orientations may be missing, but when authored they must have a value per splat.
*/
bool _ValidateSplatData(const HdVP2GaussianSplatUpdateData& data, const PXR_NS::SdfPath& id)
{
    const size_t numSplats = data.NumSplats();
    if (numSplats == 0) {
        return true;
    }

    bool valid = data._shDegree != kInvalidSHDegree;

    const PXR_NS::TfToken& coeffsName
        = PXR_NS::UsdVolTokens->radianceSphericalHarmonicsCoefficients;
    if (data._coeffs.IsEmpty()) {
        TF_WARN(
            "Gaussian splat %s: %s is missing: drawn as a bounding box.",
            id.GetText(),
            coeffsName.GetText());
        valid = false;
    } else if (!_CheckSplatAttribute<PXR_NS::VtVec3fArray, PXR_NS::VtVec3hArray>(
                   data._coeffs, id, coeffsName, numSplats * data._shStride)) {
        valid = false;
    }

    if (!_CheckSplatAttribute<PXR_NS::VtFloatArray, PXR_NS::VtHalfArray>(
            data._opacities, id, PXR_NS::UsdVolTokens->opacities, numSplats)) {
        valid = false;
    }
    if (!_CheckSplatAttribute<PXR_NS::VtVec3fArray, PXR_NS::VtVec3hArray>(
            data._scales, id, PXR_NS::UsdVolTokens->scales, numSplats)) {
        valid = false;
    }
    if (!_CheckSplatAttribute<PXR_NS::VtQuatfArray, PXR_NS::VtQuathArray>(
            data._orientations, id, PXR_NS::UsdVolTokens->orientations, numSplats)) {
        valid = false;
    }
    return valid;
}

//! Enqueue the commit of a filled buffer. The commit owns the buffer.
void _CommitFloatStream(
    PXR_NS::HdVP2RenderDelegate*                     delegate,
    const std::shared_ptr<MHWRender::MVertexBuffer>& buffer,
    float*                                           data)
{
    delegate->GetVP2ResourceRegistry().EnqueueCommit([buffer, data]() { buffer->commit(data); });
}

//! Write the rgb color of each drawn splat from its first SH coefficient, at a stride of 4 floats.
void _WriteSH0Colors(const HdVP2GaussianSplatUpdateData& data, float* out)
{
    const size_t numSplats = data.NumDrawn();

    if (data._coeffs.IsHolding<PXR_NS::VtVec3hArray>()) {
        const auto& shCoeffs = data._coeffs.UncheckedGet<PXR_NS::VtVec3hArray>();
        for (size_t i = 0; i < numSplats; ++i) {
            const auto& coeff = shCoeffs[data.Source(i) * data._shStride];
            out[0] = PXR_NS::GfClamp(0.5f + kSH_C0 * float(coeff[0]), 0.0f, 1.0f);
            out[1] = PXR_NS::GfClamp(0.5f + kSH_C0 * float(coeff[1]), 0.0f, 1.0f);
            out[2] = PXR_NS::GfClamp(0.5f + kSH_C0 * float(coeff[2]), 0.0f, 1.0f);
            out += 4;
        }
    } else if (data._coeffs.IsHolding<PXR_NS::VtVec3fArray>()) {
        const auto& shCoeffs = data._coeffs.UncheckedGet<PXR_NS::VtVec3fArray>();
        for (size_t i = 0; i < numSplats; ++i) {
            const auto& coeff = shCoeffs[data.Source(i) * data._shStride];
            out[0] = PXR_NS::GfClamp(0.5f + kSH_C0 * float(coeff[0]), 0.0f, 1.0f);
            out[1] = PXR_NS::GfClamp(0.5f + kSH_C0 * float(coeff[1]), 0.0f, 1.0f);
            out[2] = PXR_NS::GfClamp(0.5f + kSH_C0 * float(coeff[2]), 0.0f, 1.0f);
            out += 4;
        }
    }
}

/*! \brief  SH coefficients packed into the texels of a RGBA32F texture.

    Each splat takes ceil(3 * coefficients / 4) consecutive texels of a row-major 2D texture. The
    rgb triples of its coefficients straddle texels with no padding.
*/
struct _SHTexels
{
    std::vector<float> _data;
    unsigned int       _width { 0 };
    unsigned int       _height { 0 };
    unsigned int       _texelsPerSplat { 0 };
};

//! Pack the SH coefficients into a RGBA32F texture. False when larger than maxWidth x maxHeight.
bool _PackSHTexels(
    const HdVP2GaussianSplatUpdateData& data,
    size_t                              degree,
    unsigned int                        maxWidth,
    unsigned int                        maxHeight,
    _SHTexels&                          texels)
{
    const size_t numSplats = data.NumDrawn();
    const size_t numCoeffs = (degree + 1) * (degree + 1);
    const size_t texelsPerSplat = (3 * numCoeffs + 3) / 4;
    const size_t numTexels = numSplats * texelsPerSplat;
    const size_t width = std::min<size_t>(numTexels, maxWidth);
    const size_t height = width > 0 ? (numTexels + width - 1) / width : 0;
    if (width == 0 || height > maxHeight) {
        return false;
    }

    texels._width = static_cast<unsigned int>(width);
    texels._height = static_cast<unsigned int>(height);
    texels._texelsPerSplat = static_cast<unsigned int>(texelsPerSplat);
    texels._data.assign(4 * width * height, 0.0f);

    if (data._coeffs.IsHolding<PXR_NS::VtVec3hArray>()) {
        const auto& coeffs = data._coeffs.UncheckedGet<PXR_NS::VtVec3hArray>();

        for (size_t i = 0; i < numSplats; ++i) {
            float* const out = texels._data.data() + i * 4 * texels._texelsPerSplat;
            for (size_t c = 0; c < numCoeffs; ++c) {
                const auto& coeff = coeffs[data.Source(i) * data._shStride + c];
                out[3 * c] = float(coeff[0]);
                out[3 * c + 1] = float(coeff[1]);
                out[3 * c + 2] = float(coeff[2]);
            }
        }
    } else if (data._coeffs.IsHolding<PXR_NS::VtVec3fArray>()) {
        const auto& coeffs = data._coeffs.UncheckedGet<PXR_NS::VtVec3fArray>();

        for (size_t i = 0; i < numSplats; ++i) {
            float* const out = texels._data.data() + i * 4 * texels._texelsPerSplat;
            for (size_t c = 0; c < numCoeffs; ++c) {
                const auto& coeff = coeffs[data.Source(i) * data._shStride + c];
                out[3 * c] = float(coeff[0]);
                out[3 * c + 1] = float(coeff[1]);
                out[3 * c + 2] = float(coeff[2]);
            }
        }
    }
    return true;
}

//! The object-space covariance of a splat, R * S * S * transpose(R).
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

/*! \brief  Whether every instancer enclosing the prototype has instances.

    USD crashes resolving the prim of an instance otherwise. Mirrors the anonymous-namespace
    HasInstances helper in mayaPrimCommon.cpp.
*/
bool _HasInstances(
    PXR_NS::HdSceneDelegate* sceneDelegate,
    const PXR_NS::SdfPath&   prototypeId,
    const PXR_NS::SdfPath&   instancerId)
{
    if (instancerId.IsEmpty()
        || sceneDelegate->GetInstanceIndices(instancerId, prototypeId).empty()) {
        return false;
    }
    const PXR_NS::SdfPath parentInstancerId = sceneDelegate->GetInstancerId(instancerId);
    return parentInstancerId.IsEmpty()
        || _HasInstances(sceneDelegate, instancerId, parentInstancerId);
}

} // anonymous namespace

std::vector<PXR_NS::VtValue> HdVP2GaussianSplatReadCustomData(const PXR_NS::UsdPrim& prim)
{
    return { prim.GetCustomDataByKey(kDrawModeKey),
             prim.GetCustomDataByKey(kDensityKey),
             prim.GetCustomDataByKey(kRadianceQualityKey) };
}

HdVP2GaussianSplat::HdVP2GaussianSplat(
    PXR_NS::HdVP2RenderDelegate* delegate,
    const PXR_NS::SdfPath&       id)
    : PXR_NS::HdRprim(id)
    , PXR_NS::MayaUsdRPrim(delegate, id)
{
}

void HdVP2GaussianSplat::Sync(
    PXR_NS::HdSceneDelegate* delegate,
    PXR_NS::HdRenderParam*   renderParam,
    PXR_NS::HdDirtyBits*     dirtyBits,
    const PXR_NS::TfToken&   reprToken)
{
    if (!_SyncCommon(*this, delegate, renderParam, dirtyBits, _GetOwningRepr(), reprToken)) {
        return;
    }

    MProfilingScope profilingScope(
        PXR_NS::HdVP2RenderDelegate::sProfilerCategory,
        MProfiler::kColorC_L2,
        _rprimId.asChar(),
        "HdVP2GaussianSplat::Sync");

    // Sync instance topology if necessary.
    _UpdateInstancer(delegate, dirtyBits);

    // The customData of an instanced Rprim is read through its first instance. It was not read
    // while the instancer had no instance: read it with the splat inputs when the instances come,
    // as a customData change does.
    if (_customDataPending && !(*dirtyBits & PXR_NS::HdChangeTracker::DirtyPrimvar)
        && _HasInstances(delegate, GetId(), GetInstancerId())) {
        *dirtyBits |= PXR_NS::HdChangeTracker::DirtyPrimvar;
        // The items got their dirty bits before the Sync.
        RenderItemFunc setDirtyPrimvar = [](PXR_NS::HdVP2DrawItem::RenderItemData& data) {
            data.SetDirtyBits(PXR_NS::HdChangeTracker::DirtyPrimvar);
        };
        _ForEachRenderItem(_reprs, setDirtyPrimvar);
    }

    if (*dirtyBits & PXR_NS::HdChangeTracker::DirtyPrimvar) {
        // The draw mode, density and radiance quality are customData, not Hydra primvars. They
        // are left unchanged, and nothing is drawn, while an instanced Rprim has no instance to
        // read them from.
        const PXR_NS::UsdPrim prim = _GetCustomDataPrim(delegate);
        _customDataPending = !GetInstancerId().IsEmpty() && !prim;
        if (!_customDataPending) {
            _splatSharedData._drawMode = _ReadDrawMode(prim);
            _splatSharedData._radianceQuality = _ReadRadianceQuality(prim);
        }
        const double density = _ReadDensity(prim);
        if (density <= 0.0) {
            // A density of zero or less draws no splat: every buffer is released, nothing is
            // fetched.
            _splatSharedData._numSplats = 0;
            _ResetSplatShaderBuffers();
            _SyncEndCommon(*this, delegate, dirtyBits, reprToken, _sharedData, _reprs);
            _UpdateRepr(delegate);
            return;
        }

        const HdVP2GaussianSplatUpdateData data = _FetchUpdateData(delegate, density);
        _splatSharedData._numSplats = data.NumDrawn();
        const bool hasSplats = data.NumSplats() > 0;
        if (hasSplats && !_ValidateSplatData(data, GetId())) {
            // Invalid data: only the bounding box is drawn.
            _splatSharedData._drawMode = HdVP2GaussianSplatDrawMode::kBoundingBox;
        }

        // Only the buffers the draw mode draws are built: the others are released.
        const HdVP2GaussianSplatDrawMode mode = _splatSharedData._drawMode;
        const bool                       updateSplats = hasSplats && _ShouldShowSplats(mode);
        const bool                       updatePoints = hasSplats && _ShouldShowPoints(mode);

        bool built = true;
        if (updateSplats || updatePoints) {
            built = _UpdatePositionsShaderBuffer(data);
        } else {
            _ReleaseBuffer(_delegate, _splatSharedData._positionsBuffer);
        }
        if (updateSplats) {
            built &= _UpdateSplatBuffers(data);
        } else {
            _ReleaseSplatBuffers();
        }
        if (updatePoints) {
            built &= _UpdatePointsShaderBuffers(data);
        } else {
            _ReleaseBuffer(_delegate, _splatSharedData._pointsColorBuffer);
        }
        if (!built) {
            // A buffer could not be acquired: only the bounding box is drawn.
            _splatSharedData._drawMode = HdVP2GaussianSplatDrawMode::kBoundingBox;
            _ResetSplatShaderBuffers();
        }
    }

    _SyncEndCommon(*this, delegate, dirtyBits, reprToken, _sharedData, _reprs);

    _UpdateRepr(delegate);
}

/*! \brief  Get the prim that holds the customData of the Rprim: the draw mode, the density and the
    radiance quality are not Hydra primvars, so they are read from the stage.

    An instanced Rprim stands for its prototype, which has no prim at the path of the Rprim: the
    customData is read on its first instance, which has the one of the prototype.

    \return an invalid prim when the instancer has no instance, as the prim of an instance cannot
            be resolved then.
*/
PXR_NS::UsdPrim HdVP2GaussianSplat::_GetCustomDataPrim(PXR_NS::HdSceneDelegate* sceneDelegate) const
{
    auto* const param = static_cast<PXR_NS::HdVP2RenderParam*>(_delegate->GetRenderParam());
    PXR_NS::ProxyRenderDelegate& drawScene = param->GetDrawScene();
    const PXR_NS::SdfPath&       id = GetId();
    const PXR_NS::SdfPath&       instancerId = GetInstancerId();
    if (instancerId.IsEmpty()) {
        return drawScene.GetUsdPrim(id);
    }
    return _HasInstances(sceneDelegate, id, instancerId) ? drawScene.GetUsdPrim(id, 0)
                                                         : PXR_NS::UsdPrim();
}

/*! \brief  Whether the Rprim has an instancer.

    The render items are created before the first Sync sets the instancer of the Rprim, so the scene
    delegate is asked until then.
*/
bool HdVP2GaussianSplat::_HasInstancer() const
{
    if (!GetInstancerId().IsEmpty()) {
        return true;
    }
    auto* const param = static_cast<PXR_NS::HdVP2RenderParam*>(_delegate->GetRenderParam());
    PXR_NS::HdSceneDelegate* const sceneDelegate = param->GetDrawScene().GetHdSceneDelegate();
    return sceneDelegate && !sceneDelegate->GetInstancerId(GetId()).IsEmpty();
}

//! The repr that owns the draw items, null before the first repr is initialized.
PXR_NS::HdReprSharedPtr HdVP2GaussianSplat::_GetOwningRepr() const
{
    for (const auto& pair : _reprs) {
        if (pair.second && !pair.second->GetDrawItems().empty()) {
            return pair.second;
        }
    }
    return nullptr;
}

//! Fetch the arrays of the splats, and select the ones to draw from the density.
HdVP2GaussianSplatUpdateData
HdVP2GaussianSplat::_FetchUpdateData(PXR_NS::HdSceneDelegate* sceneDelegate, double density)
{
    const PXR_NS::SdfPath&       id = GetId();
    HdVP2GaussianSplatUpdateData data;

    data._positions = PXR_NS::VtValue::Cast<PXR_NS::VtVec3fArray>(
        sceneDelegate->Get(id, PXR_NS::UsdVolTokens->positions));
    const size_t numSplats = data._positions.GetArraySize();

    if (data._positions.IsEmpty() || numSplats == 0) {
        TF_WARN("Gaussian splat %s has no usable positions.", id.GetText());
        data._positions = PXR_NS::VtValue();
        return data;
    }
    if (numSplats > std::numeric_limits<unsigned int>::max()) {
        TF_WARN("Gaussian splat %s has too many splats (%zu).", id.GetText(), numSplats);
        data._positions = PXR_NS::VtValue();
        return data;
    }

    data._shDegree = _ReadSHDegree(sceneDelegate, id);
    if (data._shDegree != kInvalidSHDegree) {
        const size_t degree = static_cast<size_t>(data._shDegree);
        data._shStride = (degree + 1) * (degree + 1);
    }
    data._coeffs
        = sceneDelegate->Get(id, PXR_NS::UsdVolTokens->radianceSphericalHarmonicsCoefficients);
    data._opacities = sceneDelegate->Get(id, PXR_NS::UsdVolTokens->opacities);
    data._scales = sceneDelegate->Get(id, PXR_NS::UsdVolTokens->scales);
    data._orientations = sceneDelegate->Get(id, PXR_NS::UsdVolTokens->orientations);

    if (density >= 100.0) {
        return data;
    }

    // Divide last so that a whole percentage of a multiple of 100 splats is exact.
    const double count = std::floor(static_cast<double>(numSplats) * density / 100.0);
    const size_t numDrawn
        = static_cast<size_t>(std::clamp(count, 1.0, static_cast<double>(numSplats)));
    if (numDrawn < numSplats) {
        data._kept = _SelectSplats(data._opacities, data._scales, numSplats, numDrawn);
    }
    return data;
}

//! Fill the buffers only the splats draw with: the covariance, the color and opacity, and the SH
//! texture. False when a buffer cannot be acquired.
bool HdVP2GaussianSplat::_UpdateSplatBuffers(const HdVP2GaussianSplatUpdateData& data)
{
    if (!_UpdateCovarianceShaderBuffers(data)) {
        return false;
    }
    if (!_UpdateSplatIndexShaderBuffer(data)) {
        return false;
    }

    // The radiance quality is limited by the authored degree.
    const size_t shDegree = std::min(
        static_cast<size_t>(_splatSharedData._radianceQuality),
        static_cast<size_t>(data._shDegree));
    if (shDegree > 0) {
        _UpdateSHTexture(data, shDegree);
    } else {
        _ReleaseSHTexture();
    }

    // After the SH texture, which decides what the color stream of an instanced Rprim holds.
    return _UpdateColorOpacityShaderBuffer(data);
}

//! Release the buffers only the splats draw with.
void HdVP2GaussianSplat::_ReleaseSplatBuffers()
{
    _ReleaseBuffer(_delegate, _splatSharedData._covarianceDiagonalBuffer);
    _ReleaseBuffer(_delegate, _splatSharedData._covarianceBottomLeftBuffer);
    _ReleaseBuffer(_delegate, _splatSharedData._colorOpacityBuffer);
    _ReleaseBuffer(_delegate, _splatSharedData._splatIndexBuffer);
    _ReleaseSHTexture();
}

//! Release every buffer of the splats and of the points.
void HdVP2GaussianSplat::_ResetSplatShaderBuffers()
{
    _ReleaseBuffer(_delegate, _splatSharedData._positionsBuffer);
    _ReleaseBuffer(_delegate, _splatSharedData._pointsColorBuffer);
    _ReleaseSplatBuffers();
}

bool HdVP2GaussianSplat::_UpdatePositionsShaderBuffer(const HdVP2GaussianSplatUpdateData& data)
{
    const size_t numSplats = data.NumDrawn();
    float* const out = _AcquireFloatStream(
        _delegate,
        _splatSharedData._positionsBuffer,
        numSplats,
        3,
        MHWRender::MGeometry::kPosition);
    if (!out) {
        return false;
    }

    const auto& positions = data._positions.UncheckedGet<PXR_NS::VtVec3fArray>();
    for (size_t i = 0; i < numSplats; ++i) {
        const PXR_NS::GfVec3f& position = positions[data.Source(i)];
        out[3 * i] = position[0];
        out[3 * i + 1] = position[1];
        out[3 * i + 2] = position[2];
    }
    _CommitFloatStream(_delegate, _splatSharedData._positionsBuffer, out);
    return true;
}

/*! \brief  Fill the color and opacity buffer: rgb from the SH0 coefficient, alpha from the opacity
    (1 when not authored).

    When an instanced Rprim is drawn with the SH texture, the red channel holds the number of the
    splat instead of its color, which the texture gives: the instanced geometry stage has no vertex
    attribute slot left for the splat index stream, and the primitive ID is not the number of the
    splat in an instanced draw, as it may keep counting across the instances, and restarts when the
    driver splits a large draw. The numbers are exact up to 2^24 splats, as floats.
*/
bool HdVP2GaussianSplat::_UpdateColorOpacityShaderBuffer(const HdVP2GaussianSplatUpdateData& data)
{
    const size_t                               numSplats = data.NumDrawn();
    std::shared_ptr<MHWRender::MVertexBuffer>& buffer = _splatSharedData._colorOpacityBuffer;
    float* const bufferData = _AcquireFloatStream(_delegate, buffer, numSplats, 4);
    if (!bufferData) {
        return false;
    }

    _WriteSH0Colors(data, bufferData);

    const auto writeOpacities = [&](const auto& values) {
        for (size_t i = 0; i < numSplats; ++i) {
            bufferData[4 * i + 3] = PXR_NS::GfClamp(float(values[data.Source(i)]), 0.0f, 1.0f);
        }
    };
    const PXR_NS::VtValue& opacities = data._opacities;
    if (opacities.IsHolding<PXR_NS::VtHalfArray>()) {
        writeOpacities(opacities.UncheckedGet<PXR_NS::VtHalfArray>());
    } else if (opacities.IsHolding<PXR_NS::VtFloatArray>()) {
        writeOpacities(opacities.UncheckedGet<PXR_NS::VtFloatArray>());
    } else {
        for (size_t i = 0; i < numSplats; ++i) {
            bufferData[4 * i + 3] = 1.0f;
        }
    }

    if (_splatSharedData._shDegree > 0 && !GetInstancerId().IsEmpty()) {
        for (size_t i = 0; i < numSplats; ++i) {
            bufferData[4 * i] = static_cast<float>(i);
        }
    }

    _CommitFloatStream(_delegate, buffer, bufferData);
    return true;
}

//! Fill the splat index buffer: the index of each drawn splat, which the shaders use to read its SH
//! texels. A float holds the index exactly up to 2^24 splats.
bool HdVP2GaussianSplat::_UpdateSplatIndexShaderBuffer(const HdVP2GaussianSplatUpdateData& data)
{
    std::shared_ptr<MHWRender::MVertexBuffer>& buffer = _splatSharedData._splatIndexBuffer;
    const size_t                               numSplats = data.NumDrawn();
    float* const bufferData = _AcquireFloatStream(_delegate, buffer, numSplats, 1);
    if (!bufferData) {
        return false;
    }
    for (size_t i = 0; i < numSplats; ++i) {
        bufferData[i] = static_cast<float>(i);
    }
    _CommitFloatStream(_delegate, buffer, bufferData);
    return true;
}

/*! \brief  Update the SH texture of the splats, for a SH degree above 0.

    When the texture cannot be created, the splats use the SH0 color stream. The geometry stage
    reads the texels of a splat at its splat index stream value.
*/
void HdVP2GaussianSplat::_UpdateSHTexture(const HdVP2GaussianSplatUpdateData& data, size_t degree)
{
    const PXR_NS::SdfPath& id = GetId();
    if (!_shShader) {
        MHWRender::MShaderInstance* const shader = GetInstancerId().IsEmpty()
            ? _delegate->GetSplatFallbackCPVShader()
            : _delegate->GetSplatInstancedFallbackCPVShader();
        if (shader) {
            // Maya's shader instance API is not thread safe, and Sync runs in parallel.
            static std::mutex                 cloneMutex;
            const std::lock_guard<std::mutex> lock(cloneMutex);
            _shShader.reset(shader->clone());
        }
    }
    if (!_shShader) {
        _splatSharedData._shDegree = 0;
        TF_RUNTIME_ERROR(
            "Gaussian splat %s: the SH shader is not available, using the SH0 color.",
            id.GetText());
        return;
    }

    // The output target size stands in for the device texture limit.
    unsigned int                maxWidth = 0;
    unsigned int                maxHeight = 0;
    MHWRender::MRenderer* const renderer = MHWRender::MRenderer::theRenderer();
    if (renderer) {
        renderer->GPUmaximumOutputTargetSize(maxWidth, maxHeight);
    }

    auto texels = std::make_shared<_SHTexels>();
    if (!_PackSHTexels(data, degree, maxWidth, maxHeight, *texels)) {
        TF_RUNTIME_ERROR(
            "Gaussian splat %s: the SH data (%zu splats, degree %zu) does not fit the GPU "
            "texture limit (%u x %u), using the SH0 color.",
            id.GetText(),
            data.NumDrawn(),
            degree,
            maxWidth,
            maxHeight);
        _ReleaseSHTexture();
        return;
    }

    if (!_shTexture) {
        _shTexture = std::make_shared<HdVP2GaussianSplatSHTexture>();
    }
    _splatSharedData._shDegree = degree;
    const bool instanced = !GetInstancerId().IsEmpty();
    _delegate->GetVP2ResourceRegistry().EnqueueCommit([delegate = _delegate,
                                                       instanced,
                                                       shader = _shShader,
                                                       shTexture = _shTexture,
                                                       texels,
                                                       degree,
                                                       id]() {
        PXR_NS::HdVP2TextureUniquePtr     texture;
        MHWRender::MRenderer* const       renderer = MHWRender::MRenderer::theRenderer();
        MHWRender::MTextureManager* const textureMgr
            = renderer ? renderer->getTextureManager() : nullptr;
        if (textureMgr) {
            MHWRender::MTextureDescription desc;
            desc.setToDefault2DTexture();
            desc.fWidth = texels->_width;
            desc.fHeight = texels->_height;
            desc.fMipmaps = 1;
            desc.fFormat = MHWRender::kR32G32B32A32_FLOAT;
            desc.fBytesPerRow = 4 * sizeof(float) * texels->_width;
            desc.fBytesPerSlice = desc.fBytesPerRow * texels->_height;

            // Unnamed: never served from the texture cache.
            texture.reset(textureMgr->acquireTexture("", desc, texels->_data.data(), false));
        }
        if (!texture) {
            // An instanced Rprim cannot fall back: the red channel of its color stream holds
            // the numbers of the splats until the next change of the SH inputs.
            TF_RUNTIME_ERROR(
                instanced ? "Gaussian splat %s: could not create the SH texture, the colors "
                            "are wrong."
                          : "Gaussian splat %s: could not create the SH texture, using the SH0 "
                            "color.",
                id.GetText());
        }

        MHWRender::MTextureAssignment assignment;
        assignment.texture = texture.get();
        shader->setParameter("shTexture", assignment);
        if (texture) {
            // Point sampling: neighbouring texels belong to other coefficients or splats.
            MHWRender::MSamplerStateDesc samplerDesc;
            samplerDesc.filter = MHWRender::MSamplerState::kMinMagMipPoint;
            samplerDesc.addressU = samplerDesc.addressV = samplerDesc.addressW
                = MHWRender::MSamplerState::kTexClamp;
            const MHWRender::MSamplerState* const sampler = delegate->GetSamplerState(samplerDesc);
            if (sampler) {
                shader->setParameter("shTextureSampler", *sampler);
            }
            shader->setParameter("shTextureWidth", static_cast<float>(texels->_width));
            shader->setParameter("shTexelsPerSplat", static_cast<float>(texels->_texelsPerSplat));
        }
        shader->setParameter("shDegree", texture ? static_cast<float>(degree) : 0.0f);

        // Release the old texture once the new one is bound.
        shTexture->_texture = std::move(texture);
    });
}

void HdVP2GaussianSplat::_ReleaseSHTexture()
{
    _splatSharedData._shDegree = 0;
    if (!_shTexture) {
        return;
    }
    _delegate->GetVP2ResourceRegistry().EnqueueCommit(
        [shader = _shShader, shTexture = _shTexture]() {
            MHWRender::MTextureAssignment noTexture { nullptr };
            shader->setParameter("shTexture", noTexture);
            shader->setParameter("shDegree", 0.0f);
            shTexture->_texture.reset();
        });
    _shTexture.reset();
}

/*! \brief  Build the points color stream, for the draw modes that show points.

    The points reuse the positions buffer. When following the viewport they are drawn in a constant
    gray, so there is no color stream.
*/
bool HdVP2GaussianSplat::_UpdatePointsShaderBuffers(const HdVP2GaussianSplatUpdateData& data)
{
    HdVP2GaussianSplatSharedData& shared = _splatSharedData;
    _ReleaseBuffer(_delegate, shared._pointsColorBuffer);
    if (shared._drawMode == HdVP2GaussianSplatDrawMode::kFollowViewport) {
        return true;
    }

    // Acquire into the member, null here: a failure is cleaned up by _ResetSplatShaderBuffers.
    const size_t                               numSplats = data.NumDrawn();
    std::shared_ptr<MHWRender::MVertexBuffer>& buffer = shared._pointsColorBuffer;
    float* const                               out
        = _AcquireFloatStream(_delegate, buffer, numSplats, 4, MHWRender::MGeometry::kColor);
    if (!out) {
        return false;
    }

    _WriteSH0Colors(data, out);
    for (size_t i = 0; i < numSplats; ++i) {
        out[4 * i + 3] = 1.0f;
    }
    _CommitFloatStream(_delegate, buffer, out);
    return true;
}

bool HdVP2GaussianSplat::_UpdateCovarianceShaderBuffers(const HdVP2GaussianSplatUpdateData& data)
{
    const size_t numSplats = data.NumDrawn();
    float* const diagonalData
        = _AcquireFloatStream(_delegate, _splatSharedData._covarianceDiagonalBuffer, numSplats, 3);
    float* const bottomLeftData = _AcquireFloatStream(
        _delegate, _splatSharedData._covarianceBottomLeftBuffer, numSplats, 3);
    if (!diagonalData || !bottomLeftData) {
        return false;
    }

    // Diagonal (xx, yy, zz) and bottom left triangle (yx, zx, zy).
    const auto fillCovariances = [&](const auto& orientationsArray, const auto& scalesArray) {
        for (size_t i = 0; i < numSplats; ++i) {
            const size_t             source = data.Source(i);
            const PXR_NS::GfMatrix3f m = _ComputeCovarianceMat(
                PXR_NS::GfQuatf(orientationsArray[source]), PXR_NS::GfVec3f(scalesArray[source]));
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

    const PXR_NS::VtValue&      orientations = data._orientations;
    const PXR_NS::VtValue&      scales = data._scales;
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

    // Missing attributes default to the identity and a unit scale.
    PXR_NS::VtQuatfArray defaultOrientations;
    PXR_NS::VtVec3fArray defaultScales;
    if (!orientationsH && !orientationsF) {
        defaultOrientations
            = PXR_NS::VtQuatfArray(data.NumSplats(), PXR_NS::GfQuatf::GetIdentity());
        orientationsF = &defaultOrientations;
    }
    if (!scalesH && !scalesF) {
        defaultScales = PXR_NS::VtVec3fArray(data.NumSplats(), PXR_NS::GfVec3f(1.0f));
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

    _CommitFloatStream(_delegate, _splatSharedData._covarianceDiagonalBuffer, diagonalData);
    _CommitFloatStream(_delegate, _splatSharedData._covarianceBottomLeftBuffer, bottomLeftData);
    return true;
}

//! Returns the names of built-in primvars, i.e. primvars that are part of the core geometric
//! schema.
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

//! Returns the minimal set of dirty bits to place in the change tracker for the first sync.
PXR_NS::HdDirtyBits HdVP2GaussianSplat::GetInitialDirtyBitsMask() const
{
    constexpr PXR_NS::HdDirtyBits bits = PXR_NS::HdChangeTracker::InitRepr
        | PXR_NS::HdChangeTracker::DirtyExtent | PXR_NS::HdChangeTracker::DirtyPoints
        | PXR_NS::HdChangeTracker::DirtyPrimID | PXR_NS::HdChangeTracker::DirtyPrimvar
        | PXR_NS::HdChangeTracker::DirtyDisplayStyle | PXR_NS::HdChangeTracker::DirtyRepr
        | PXR_NS::HdChangeTracker::DirtyMaterialId | PXR_NS::HdChangeTracker::DirtyTransform
        | PXR_NS::HdChangeTracker::DirtyVisibility | PXR_NS::HdChangeTracker::DirtyRenderTag
        | PXR_NS::HdChangeTracker::DirtyInstancer | PXR_NS::HdChangeTracker::DirtyInstanceIndex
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

    // A single repr owns the draw items: they do not depend on the repr token.
    for (const auto& pair : _reprs) {
        if (pair.second != repr && !pair.second->GetDrawItems().empty()) {
            return;
        }
    }

    // In the order of DrawItemIndex.
    const auto addItem = [&](MHWRender::MRenderItem* (HdVP2GaussianSplat::*createRenderItem)(
                             const MString&) const) {
        auto drawItem = std::make_unique<PXR_NS::HdVP2DrawItem>(_delegate, &_sharedData);
        MHWRender::MRenderItem* renderItem = (this->*createRenderItem)(drawItem->GetDrawItemName());
        drawItem->AddUsage(PXR_NS::HdVP2DrawItem::kSelectionHighlight);
        _AddRenderItem(*drawItem, renderItem, *subSceneContainer);
        repr->AddDrawItem(std::move(drawItem));
    };
    addItem(&HdVP2GaussianSplat::_CreateSplatRenderItem);
    addItem(&HdVP2GaussianSplat::_CreateSplatBoundingBoxRenderItem);
    addItem(&HdVP2GaussianSplat::_CreateSplatPointsRenderItem);
    addItem(&HdVP2GaussianSplat::_CreateSelectionBBoxRenderItem);
}

//! Create the render item used to draw the bounding box. _GetItemDrawMode sets its draw mode.
MHWRender::MRenderItem*
HdVP2GaussianSplat::_CreateSplatBoundingBoxRenderItem(const MString& name) const
{
    auto* const param = static_cast<PXR_NS::HdVP2RenderParam*>(_delegate->GetRenderParam());
    const PXR_NS::GfVec3f color
        = param->GetDrawScene().GetDefaultColor(PXR_NS::HdPrimTypeTokens->particleField);

    MHWRender::MRenderItem* const renderItem = _CreateBoundingBoxRenderItem(
        name,
        MColor(color[0], color[1], color[2], 1.0f),
        MSelectionMask(MSelectionMask::kSelectParticleShapes),
        MHWRender::MFrameContext::kExcludeNParticles);
    renderItem->setDrawMode(MHWRender::MGeometry::kAll);

    return renderItem;
}

//! Create the render item used to draw the bounding box of a selected Rprim.
MHWRender::MRenderItem*
HdVP2GaussianSplat::_CreateSelectionBBoxRenderItem(const MString& name) const
{
    MHWRender::MRenderItem* const renderItem = _CreateBoundingBoxRenderItem(
        name, kOpaqueBlue, MSelectionMask(), MHWRender::MFrameContext::kExcludeNParticles);
    renderItem->setDrawMode(kDrawModeSelectionHighlight);
    renderItem->depthPriority(MHWRender::MRenderItem::sActiveWireDepthPriority);
    renderItem->enable(false);

    _SetWantConsolidation(*renderItem, false);

    return renderItem;
}

//! Create the render item used to draw the points: a fat point per splat.
MHWRender::MRenderItem* HdVP2GaussianSplat::_CreateSplatPointsRenderItem(const MString& name) const
{
    return _CreateMaterialRenderItem(
        name, MHWRender::MGeometry::kPoints, _delegate->GetSplatFatPointShader(MColor()));
}

//! Create the render item used to draw the splats. An instanced Rprim uses the instanced version
//! of the shader.
MHWRender::MRenderItem* HdVP2GaussianSplat::_CreateSplatRenderItem(const MString& name) const
{
    return _CreateMaterialRenderItem(
        name,
        MHWRender::MGeometry::kPoints,
        _HasInstancer() ? _delegate->GetSplatInstancedFallbackCPVShader()
                        : _delegate->GetSplatFallbackCPVShader());
}

//! Create a render item with the setup shared by the splat and points items. The shader may be
//! null. The item of an instanced Rprim is not marked opaque: that crashes Maya once the item is
//! instanced.
MHWRender::MRenderItem* HdVP2GaussianSplat::_CreateMaterialRenderItem(
    const MString&                  name,
    MHWRender::MGeometry::Primitive primitive,
    MHWRender::MShaderInstance*     shader) const
{
    MHWRender::MRenderItem* const renderItem = MHWRender::MRenderItem::Create(
        name, MHWRender::MRenderItem::MaterialSceneItem, primitive);

    renderItem->setDrawMode(MHWRender::MGeometry::kAll);
    renderItem->castsShadows(false);
    renderItem->receivesShadows(false);
    if (!_HasInstancer()) {
        renderItem->setTreatAsTransparent(false);
    }
#if MAYA_API_VERSION >= 20250000
    renderItem->setExcludedFromDefaultMaterialOverride(true);
#endif
    if (shader) {
        renderItem->setShader(shader);
    }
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

void HdVP2GaussianSplat::_UpdateRepr(PXR_NS::HdSceneDelegate* sceneDelegate)
{
    const PXR_NS::HdReprSharedPtr repr = _GetOwningRepr();
    if (!repr) {
        return;
    }

    const size_t numItems = std::min<size_t>(repr->GetDrawItems().size(), kSelectionBBoxItem + 1);
    for (size_t i = 0; i < numItems; ++i) {
        _UpdateDrawItem(
            sceneDelegate,
            static_cast<PXR_NS::HdVP2DrawItem*>(repr->GetDrawItem(i)),
            static_cast<DrawItemIndex>(i));
    }
}

//! The shader of a draw item, null when the item keeps the one it was created with.
MHWRender::MShaderInstance* HdVP2GaussianSplat::_GetItemShader(DrawItemIndex itemIndex)
{
    if (itemIndex == kBoundingBoxItem) {
        return nullptr;
    }
    if (itemIndex == kSelectionBBoxItem) {
        return _selectionStatus == kUnselected ? nullptr
                                               : _delegate->Get3dSolidShader(_GetHighlightColor(
                                                   PXR_NS::HdPrimTypeTokens->particleField));
    }
    if (itemIndex == kPointsItem) {
        return _splatSharedData._pointsColorBuffer ? _delegate->GetSplatCPVFatPointShader()
                                                   : _delegate->GetSplatFatPointShader(kOpaqueGray);
    }
    if (_splatSharedData._shDegree > 0) {
        return _shShader.get();
    }
    return GetInstancerId().IsEmpty() ? _delegate->GetSplatFallbackCPVShader()
                                      : _delegate->GetSplatInstancedFallbackCPVShader();
}

//! Whether a draw item is drawn, from its visibility, the render tag, the display overrides and the
//! draw mode. Nothing is drawn when the instancer of the Rprim has no instance.
bool HdVP2GaussianSplat::_ShouldEnableItem(
    const PXR_NS::HdVP2DrawItem* drawItem,
    DrawItemIndex                itemIndex,
    bool                         instancerWithNoInstances) const
{
    auto* const param = static_cast<PXR_NS::HdVP2RenderParam*>(_delegate->GetRenderParam());
    if (!drawItem->GetVisible() || instancerWithNoInstances
        || !param->GetDrawScene().DrawRenderTag(_splatSharedData._renderTag)) {
        return false;
    }

    if (itemIndex == kSelectionBBoxItem) {
        // A prim with no extent gets no highlight: the unit box would mislead.
        const bool inTemplateMode
            = _displayLayerModes._displayType == PXR_NS::MayaUsdRPrim::kTemplate;
        const bool inReferenceMode
            = _displayLayerModes._displayType == PXR_NS::MayaUsdRPrim::kReference;
        return _selectionStatus != kUnselected && _splatSharedData._numSplats > 0
            && !_sharedData.bounds.GetRange().IsEmpty() && !inTemplateMode && !inReferenceMode;
    }

    const HdVP2GaussianSplatDrawMode mode = _splatSharedData._drawMode;
    const bool followsViewport = mode == HdVP2GaussianSplatDrawMode::kFollowViewport;
    if (_reprOverride == kWire && !followsViewport) {
        return false;
    }
    if (_reprOverride == kBBox) {
        return itemIndex == kBoundingBoxItem;
    }
    if (itemIndex == kBoundingBoxItem) {
        return followsViewport || mode == HdVP2GaussianSplatDrawMode::kBoundingBox;
    }
    if (itemIndex == kPointsItem) {
        return _splatSharedData._numSplats > 0 && _ShouldShowPoints(mode);
    }
    if (itemIndex == kSplatItem) {
        // The wireframe override draws the points of the followed viewport, not the splats.
        return _splatSharedData._numSplats > 0 && _ShouldShowSplats(mode) && _reprOverride != kWire;
    }
    // Not one of the four items: never expected.
    return false;
}

/*! \brief  The VP2 draw mode of a draw item: the display styles it is drawn in.

    The draw modes that do not follow the viewport ignore the display style. When following the
    viewport, each item is drawn in the display style it stands for.
*/
MHWRender::MGeometry::DrawMode HdVP2GaussianSplat::_GetItemDrawMode(DrawItemIndex itemIndex) const
{
    if (itemIndex == kSelectionBBoxItem) {
        return kDrawModeSelectionHighlight;
    }
    if (_splatSharedData._drawMode != HdVP2GaussianSplatDrawMode::kFollowViewport) {
        return MHWRender::MGeometry::kAll;
    }

    if (itemIndex == kBoundingBoxItem) {
        return _reprOverride == kBBox ? MHWRender::MGeometry::kAll
                                      : MHWRender::MGeometry::kBoundingBox;
    }
    if (itemIndex == kPointsItem) {
        return _reprOverride == kWire ? kDrawModeAllButBBox : MHWRender::MGeometry::kWireframe;
    }
    return static_cast<MHWRender::MGeometry::DrawMode>(
        MHWRender::MGeometry::kShaded | MHWRender::MGeometry::kTextured);
}

/*! \brief  Update the draw item

    This call happens on worker threads and results of the change are collected
    in MayaUsdCommitState and enqueued for Commit on main-thread using CommitTasks
*/
void HdVP2GaussianSplat::_UpdateDrawItem(
    PXR_NS::HdSceneDelegate* sceneDelegate,
    PXR_NS::HdVP2DrawItem*   drawItem,
    DrawItemIndex            itemIndex)
{
    if (drawItem->GetRenderItems().empty()) {
        return;
    }

    MHWRender::MRenderItem* renderItem = drawItem->GetRenderItem();
    PXR_NS::HdDirtyBits     itemDirtyBits = drawItem->GetDirtyBits();

    PXR_NS::MayaUsdCommitState             stateToCommit(drawItem->GetRenderItemData());
    PXR_NS::HdVP2DrawItem::RenderItemData& drawItemData = stateToCommit._renderItemData;

    auto* const param = static_cast<PXR_NS::HdVP2RenderParam*>(_delegate->GetRenderParam());

    const bool inTemplateMode = _displayLayerModes._displayType == PXR_NS::MayaUsdRPrim::kTemplate;
    const bool inReferenceMode
        = _displayLayerModes._displayType == PXR_NS::MayaUsdRPrim::kReference;

    const bool isSelectionBBoxItem = itemIndex == kSelectionBBoxItem;
    const bool isBoundingBoxItem = itemIndex == kBoundingBoxItem || isSelectionBBoxItem;

    bool                              shaderChanged = false;
    MHWRender::MShaderInstance* const shader = _GetItemShader(itemIndex);
    if (shader != nullptr && shader != drawItemData._shader) {
        drawItemData._shader = shader;
        stateToCommit._shader = shader;
        shaderChanged = true;
    }

    _UpdateTransform(stateToCommit, _sharedData, itemDirtyBits, isBoundingBoxItem);

    // Without an extent the box has no size to apply: draw the unit box at the local origin.
    const bool hasExtent = !_sharedData.bounds.GetRange().IsEmpty();
    if (isBoundingBoxItem && !hasExtent
        && (itemDirtyBits
            & (PXR_NS::HdChangeTracker::DirtyExtent | PXR_NS::HdChangeTracker::DirtyTransform))) {
        _sharedData.bounds.GetMatrix().Get(drawItemData._worldMatrix.matrix);
        stateToCommit._worldMatrix = &drawItemData._worldMatrix;
    }

    // The instance matrices of an instanced Rprim, from the world matrix of the item.
    const HdVP2GaussianSplatInstancing instancing
        = _UpdateInstancing(sceneDelegate, stateToCommit, itemIndex);

    // Each item uses its own pending dirty bits, except that the instance count of an instanced
    // Rprim has no dirty bit.
    if (instancing._instanced
        || (itemDirtyBits
            & (PXR_NS::HdChangeTracker::DirtyVisibility | PXR_NS::HdChangeTracker::DirtyRenderTag
               | PXR_NS::HdChangeTracker::DirtyPrimvar | PXR_NS::HdChangeTracker::DirtyExtent
               | DirtySelectionHighlight | DirtyDisplayLayers))) {
        const bool enable = _ShouldEnableItem(drawItem, itemIndex, instancing._noInstances);

        if (drawItemData._enabled != enable) {
            drawItemData._enabled = enable;
            stateToCommit._enabled = &drawItemData._enabled;
        }

        if (hasExtent) {
            _warnedNoExtent = false;
        } else if (itemIndex == kBoundingBoxItem && enable && !_warnedNoExtent) {
            _warnedNoExtent = true;
            TF_WARN(
                "Gaussian splat %s has no extent: its bounding box is a unit box at the local "
                "origin.",
                GetId().GetText());
        }
    }

    // The display layer overrides reset the draw mode of the items: set it back.
    const bool commitDrawMode
        = (itemDirtyBits & (PXR_NS::HdChangeTracker::DirtyPrimvar | DirtyDisplayLayers)) != 0;
    const MHWRender::MGeometry::DrawMode itemDrawMode = _GetItemDrawMode(itemIndex);

    stateToCommit._geometryDirty = isBoundingBoxItem
        ? (itemDirtyBits & PXR_NS::HdChangeTracker::DirtyExtent) != 0
        : ((itemDirtyBits & PXR_NS::HdChangeTracker::DirtyPrimvar) || shaderChanged);

    if ((itemDirtyBits & DirtySelectionHighlight) && !isSelectionBBoxItem) {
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

    const std::shared_ptr<MHWRender::MVertexBuffer> positionsBuffer
        = _splatSharedData._positionsBuffer;
    const std::shared_ptr<MHWRender::MVertexBuffer> colorOpacityBuffer
        = _splatSharedData._colorOpacityBuffer;
    const std::shared_ptr<MHWRender::MVertexBuffer> covarianceDiagonalBuffer
        = _splatSharedData._covarianceDiagonalBuffer;
    const std::shared_ptr<MHWRender::MVertexBuffer> covarianceBottomLeftBuffer
        = _splatSharedData._covarianceBottomLeftBuffer;
    const std::shared_ptr<MHWRender::MVertexBuffer> splatIndexBuffer
        = _splatSharedData._splatIndexBuffer;
    MHWRender::MIndexBuffer* indexBuffer = drawItemData._indexBuffer.get();

    const std::shared_ptr<MHWRender::MVertexBuffer> pointsColorBuffer
        = itemIndex == kPointsItem ? _splatSharedData._pointsColorBuffer : nullptr;

    // The shared box positions also stand in for the streams of a points or splat item that has
    // none, as Maya rejects geometry without vertex buffers.
    const PXR_NS::HdVP2BBoxGeom& sharedBBoxGeom = _delegate->GetSharedBBoxGeom();
    MHWRender::MVertexBuffer*    bboxPositionsBuffer
        = const_cast<MHWRender::MVertexBuffer*>(sharedBBoxGeom.GetPositionBuffer());
    MHWRender::MIndexBuffer* bboxIndexBuffer = isBoundingBoxItem
        ? const_cast<MHWRender::MIndexBuffer*>(sharedBBoxGeom.GetIndexBuffer())
        : nullptr;

    _delegate->GetVP2ResourceRegistry().EnqueueCommit([drawItem,
                                                       stateToCommit,
                                                       param,
                                                       positionsBuffer,
                                                       colorOpacityBuffer,
                                                       covarianceDiagonalBuffer,
                                                       covarianceBottomLeftBuffer,
                                                       splatIndexBuffer,
                                                       pointsColorBuffer,
                                                       itemIndex,
                                                       indexBuffer,
                                                       bboxPositionsBuffer,
                                                       bboxIndexBuffer,
                                                       commitDrawMode,
                                                       itemDrawMode,
                                                       instancing,
                                                       id = GetId()]() {
        MHWRender::MRenderItem* renderItem = drawItem->GetRenderItem();
        if (ARCH_UNLIKELY(!renderItem)) {
            return;
        }

        if (stateToCommit._shader != nullptr) {
            renderItem->setShader(stateToCommit._shader);
            // An instanced item is not marked opaque: that crashes Maya.
            if (!instancing._instanced) {
                renderItem->setTreatAsTransparent(false);
            }
        }

        if (commitDrawMode) {
            renderItem->setDrawMode(itemDrawMode);
        }

        if (stateToCommit._enabled != nullptr) {
            renderItem->enable(*stateToCommit._enabled);
        }

        // Collect the streams of the item. The geometry index buffer stays null until the item
        // has geometry.
        MHWRender::MVertexBufferArray vertexBuffers;
        MHWRender::MIndexBuffer*      geometryIndexBuffer = nullptr;
        // Whether the item has no stream to draw: the placeholder then makes it let go of its old
        // buffers.
        bool placeholder = false;
        switch (itemIndex) {
        case kBoundingBoxItem:
        case kSelectionBBoxItem:
            if (bboxPositionsBuffer && bboxIndexBuffer) {
                vertexBuffers.addBuffer(kPositionsStr, bboxPositionsBuffer);
                geometryIndexBuffer = bboxIndexBuffer;
            }
            break;
        case kPointsItem:
            if (!indexBuffer) {
                break;
            }
            if (!positionsBuffer) {
                placeholder = true;
                break;
            }
            vertexBuffers.addBuffer(kPositionsStr, positionsBuffer.get());
            if (pointsColorBuffer) {
                vertexBuffers.addBuffer(kDiffuseColorStr, pointsColorBuffer.get());
            }
            geometryIndexBuffer = indexBuffer;
            break;
        case kSplatItem:
            if (!indexBuffer) {
                break;
            }
            if (!positionsBuffer || !colorOpacityBuffer || !covarianceDiagonalBuffer
                || !covarianceBottomLeftBuffer || !splatIndexBuffer) {
                placeholder = true;
                break;
            }
            vertexBuffers.addBuffer(kPositionsStr, positionsBuffer.get());
            vertexBuffers.addBuffer(kDiffuseColorOpacityStr, colorOpacityBuffer.get());
            vertexBuffers.addBuffer(
                kSplatCovarianceBottomLeftStr, covarianceBottomLeftBuffer.get());
            vertexBuffers.addBuffer(kSplatCovarianceDiagonalStr, covarianceDiagonalBuffer.get());
            // The instanced GLSL geometry stage does not require the splat index stream: it has
            // no vertex attribute slot left, and reads the splat number from the color stream.
            vertexBuffers.addBuffer(kSplatIndexStr, splatIndexBuffer.get());
            geometryIndexBuffer = indexBuffer;
            break;
        }

        if (stateToCommit._geometryDirty || stateToCommit._boundingBox) {
            if (geometryIndexBuffer) {
                param->GetDrawScene().setGeometryForRenderItem(
                    *renderItem, vertexBuffers, *geometryIndexBuffer, stateToCommit._boundingBox);
            } else if (placeholder && stateToCommit._geometryDirty && bboxPositionsBuffer) {
                vertexBuffers.addBuffer(kPositionsStr, bboxPositionsBuffer);
                param->GetDrawScene().setGeometryForRenderItem(
                    *renderItem, vertexBuffers, *indexBuffer, stateToCommit._boundingBox);
            }
        }

        // After the geometry: instancing needs the geometry of the item. A plain item gets its
        // world matrix.
        HdVP2GaussianSplatCommitInstancing(
            param->GetDrawScene(),
            *renderItem,
            stateToCommit,
            instancing,
            geometryIndexBuffer != nullptr,
            itemIndex == kSplatItem,
            id);
    });
}

} // namespace MAYAUSD_NS_DEF
