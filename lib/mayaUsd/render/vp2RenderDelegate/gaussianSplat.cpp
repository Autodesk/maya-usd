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
#include <string>
#include <utility>
#include <vector>

namespace MAYAUSD_NS_DEF {

namespace {

//! SH degree of a prim whose authored degree has an unsupported type or is out of range.
constexpr short kInvalidSHDegree = -1;

} // namespace

/*! \brief  The arrays fetched by one Sync, and the splats kept for drawing.

    It lives on the stack of Sync: nothing may keep it, or any of its arrays, after Sync returns.
*/
struct HdVP2GaussianSplatUpdateData
{
    PXR_NS::VtValue _positions;
    PXR_NS::VtValue _coeffs;
    PXR_NS::VtValue _opacities;
    PXR_NS::VtValue _scales;
    PXR_NS::VtValue _orientations;

    //! SH degree of the splats: the authored one, or the schema fallback when it is not authored.
    //! It is never inferred from the number of coefficients. kInvalidSHDegree when the authored one
    //! has an unsupported type or is out of range.
    short _shDegree { kInvalidSHDegree };

    //! Number of SH coefficients of each splat, (degree + 1)^2. Zero when the degree is out of
    //! range or has an unsupported type.
    size_t _shStride { 0 };

    //! Source index of each drawn splat, in no particular order. Empty when every splat is drawn.
    std::vector<uint32_t> _kept;

    //! Number of splats of the prim (N), from the positions. Coherence is judged against it. Zero
    //! when there are no usable positions.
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

//! customData keys of the splat prims.
const PXR_NS::TfToken kDrawModeKey("AdskMayaGSplats:drawMode");
const PXR_NS::TfToken kDensityKey("AdskMayaGSplats:density");
const PXR_NS::TfToken kRadianceQualityKey("AdskMayaGSplats:radianceQuality");

//! Every display style but the bounding box, same as the one of the wireframe display layer
//! override in mayaPrimCommon.cpp.
constexpr auto kDrawModeAllButBBox = static_cast<MHWRender::MGeometry::DrawMode>(
    MHWRender::MGeometry::kAll & ~MHWRender::MGeometry::kBoundingBox);

//! Every display style, drawn only while selection highlighting is on. The display layer overrides
//! reset the draw mode of the items that include the bounding box style, _GetItemDrawMode sets it
//! back.
constexpr auto kDrawModeSelectionHighlight = static_cast<MHWRender::MGeometry::DrawMode>(
    MHWRender::MGeometry::kAll | MHWRender::MGeometry::kSelectionHighlighting);

bool _ShouldShowPoints(HdVP2GaussianSplatDrawMode mode)
{
    return mode == HdVP2GaussianSplatDrawMode::kFollowViewport
        || mode == HdVP2GaussianSplatDrawMode::kPoints
        || mode == HdVP2GaussianSplatDrawMode::kSplatsAndPoints;
}

/*! \brief  Read a string customData value of a prim.

    \return an empty string when the key is missing or does not hold a string.
 */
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

/*! \brief  Read the draw mode of a prim from its customData, following the viewport when missing
            or unknown.
 */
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

/*! \brief  Read the radiance quality of a prim from its customData, high when missing or unknown.
 */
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

/*! \brief  Read the density of a prim from its customData, a percentage in [0, 100].

    \return zero when the key is missing, not a number, or negative. Zero or at least 100 draws
            every splat.
 */
double _ReadDensity(const PXR_NS::UsdPrim& prim)
{
    if (!prim) {
        return 0.0;
    }

    const PXR_NS::VtValue value = prim.GetCustomDataByKey(kDensityKey);
    double                percentage = 0.0;
    if (value.IsHolding<double>()) {
        percentage = value.UncheckedGet<double>();
    } else if (value.IsHolding<float>()) {
        percentage = value.UncheckedGet<float>();
    } else if (value.IsHolding<int>()) {
        percentage = value.UncheckedGet<int>();
    }
    return (std::isnan(percentage) || percentage < 0.0) ? 0.0 : percentage;
}

/*! \brief  Select the numKept most important splats of numSplats (numKept < numSplats).

    The importance is the opacity (in [0,1]) times the product of the scale. A missing opacity, or
    one that has fewer than numSplats values, counts as 1, as do missing or unusable scales. A
    not-a-number score ranks last. Ties are kept in no particular order.

    \return the kept indices, in no particular order.
*/
std::vector<uint32_t> _SelectSplats(
    const PXR_NS::VtValue& opacities,
    const PXR_NS::VtValue& scales,
    size_t                 numSplats,
    size_t                 numKept)
{
    // Half precision values are cast to float. A value that cannot be cast is empty.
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
            return a.first > b.first;
        });

    std::vector<uint32_t> kept(numKept);
    for (size_t i = 0; i < numKept; ++i) {
        kept[i] = scoreIndexPairs[i].second;
    }
    return kept;
}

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

/*! \brief  Read the SH degree of the splats, the schema fallback when it is not authored.

    The schema declares an int, but nothing enforces it on the authored value, so the type and the
    range are checked here.

    \return kInvalidSHDegree, with a warning, when the authored degree has an unsupported type or
            is not in [0, kMaxSHDegree].
*/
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

/*! \brief  Check an attribute that holds one value per splat, in either precision.

    \return false, with a warning, when it has an unsupported type or fewer values than expected.
            A missing attribute is valid.
*/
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

    The SH degree must be an int in [0, 3], or not authored. The SH coefficients must be authored,
    with (degree + 1)^2 values per splat. The opacities, scales and orientations may be missing,
    their defaults then apply, but when authored they must have a value per splat. Extra values
    are ignored.

    \return true when the data is valid, or when there are no splats.
*/
bool _ValidateSplatData(const HdVP2GaussianSplatUpdateData& data, const PXR_NS::SdfPath& id)
{
    const size_t numSplats = data.NumSplats();
    if (numSplats == 0) {
        return true;
    }

    // _ReadSHDegree already warned about an invalid degree.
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

/*! \brief  Enqueue the commit of a buffer filled with data.

    The commit owns the buffer: resetting it before the commit runs is safe.
*/
void _CommitFloatStream(
    PXR_NS::HdVP2RenderDelegate*                     delegate,
    const std::shared_ptr<MHWRender::MVertexBuffer>& buffer,
    float*                                           data)
{
    delegate->GetVP2ResourceRegistry().EnqueueCommit([buffer, data]() { buffer->commit(data); });
}

/*! \brief  Write the rgb color of each drawn splat, from its first SH coefficient, in either
            precision.

    Each rgb starts 4 floats after the previous one.
*/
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

    Each splat takes ceil(3 * coefficients / 4) consecutive texels (1, 3, 7 or 12 for the degrees
    0 to 3) of a row-major 2D texture, holding the rgb triples of its coefficients up to the
    degree, one after the other.

    Four channels let the rgb triples straddle texels with no padding: each fetch reads four floats,
    so a degree 3 splat (16 coefficients) takes 12 texel fetches in the geometry stage instead of 16
    with one coefficient per texel.
*/
struct _SHTexels
{
    std::vector<float> _data;
    unsigned int       _width { 0 };
    unsigned int       _height { 0 };
    unsigned int       _texelsPerSplat { 0 };
};

/*! \brief  Pack the SH coefficients of either precision into a RGBA32F texture.

    \return false when the texture would be larger than maxWidth x maxHeight texels.
*/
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

    if (*dirtyBits & PXR_NS::HdChangeTracker::DirtyPrimvar) {
        // A draw mode or radiance quality change arrives as DirtyPrimvar, marked by the proxy's
        // stage listener. They are not Hydra primvars, so they are read from the stage.
        auto* const param = static_cast<PXR_NS::HdVP2RenderParam*>(_delegate->GetRenderParam());
        const PXR_NS::UsdPrim prim = param->GetDrawScene().GetUsdPrim(GetId());
        _splatSharedData._drawMode = _ReadDrawMode(prim);
        _splatSharedData._radianceQuality = _ReadRadianceQuality(prim);

        // Fetch each array once and rank the splats once, for all the buffers. The bundle is local:
        // nothing keeps it after Sync returns.
        const HdVP2GaussianSplatUpdateData data = _FetchUpdateData(delegate);

        // The selection highlight is drawn even when the data is invalid.
        _splatSharedData._numSplats = data.NumDrawn();

        // Without splats, the items are off and keep their buffers.
        if (data.NumSplats() > 0 && !_UpdateSplatBuffers(data)) {
            // Invalid data, or a buffer that cannot be acquired: only the bounding box is drawn.
            _splatSharedData._drawMode = HdVP2GaussianSplatDrawMode::kBoundingBox;
            _ResetSplatShaderBuffers();
        }
    }

    _SyncEndCommon(*this, delegate, dirtyBits, reprToken, _sharedData, _reprs);

    _UpdateRepr(delegate);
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

/*! \brief  Fetch the arrays of the splats, and select the ones to draw from the density.

    The positions are left empty when they are not usable, so that the counts are zero. The splats
    are ranked only when the density draws a fraction of them.
*/
HdVP2GaussianSplatUpdateData
HdVP2GaussianSplat::_FetchUpdateData(PXR_NS::HdSceneDelegate* sceneDelegate)
{
    const PXR_NS::SdfPath&       id = GetId();
    HdVP2GaussianSplatUpdateData data;

    // The positions buffer holds floats: cast half precision positions.
    data._positions = PXR_NS::VtValue::Cast<PXR_NS::VtVec3fArray>(
        sceneDelegate->Get(id, PXR_NS::UsdVolTokens->positions));
    const size_t numSplats = data._positions.GetArraySize();

    if (data._positions.IsEmpty() || numSplats == 0) {
        TF_WARN("Gaussian splat %s has no usable positions.", id.GetText());
        data._positions = PXR_NS::VtValue();
        return data;
    }

    // The arrays are not checked here: _ValidateSplatData does it.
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

    // Zero or at least 100 draws every splat.
    auto* const  param = static_cast<PXR_NS::HdVP2RenderParam*>(_delegate->GetRenderParam());
    const double density = _ReadDensity(param->GetDrawScene().GetUsdPrim(id));
    if (density <= 0.0 || density >= 100.0) {
        return data;
    }

    // Draw at least one splat. Divide last, so that a whole percentage of a multiple of 100 splats
    // is exact.
    const double count = std::floor(static_cast<double>(numSplats) * density / 100.0);
    const size_t numDrawn
        = static_cast<size_t>(std::clamp(count, 1.0, static_cast<double>(numSplats)));
    if (numDrawn < numSplats) {
        data._kept = _SelectSplats(data._opacities, data._scales, numSplats, numDrawn);
    }
    return data;
}

/*! \brief  Validate the splats, then fill their buffers, the SH texture and the points stream.

    \return false when the data is invalid, or when a buffer cannot be acquired.
*/
bool HdVP2GaussianSplat::_UpdateSplatBuffers(const HdVP2GaussianSplatUpdateData& data)
{
    if (!_ValidateSplatData(data, GetId())) {
        return false;
    }
    if (!_UpdatePositionsShaderBuffer(data)) {
        return false;
    }
    if (!_UpdateCovarianceShaderBuffers(data)) {
        return false;
    }
    if (!_UpdateColorOpacityShaderBuffer(data)) {
        return false;
    }
    if (!_UpdatePointsShaderBuffers(data)) {
        return false;
    }

    // The SH texture is only read by the per-splat color shader, above degree 0. The splats are
    // drawn with the SH degree of the radiance quality, limited by the authored degree, which the
    // file must set to match its coefficients. It is never inferred from the number of
    // coefficients.
    const size_t shDegree = std::min(
        static_cast<size_t>(_splatSharedData._radianceQuality),
        static_cast<size_t>(data._shDegree));
    if (shDegree > 0) {
        _UpdateSHTexture(data, shDegree);
    } else {
        _ReleaseSHTexture();
    }
    return true;
}

//! Reset the splat and points streams, and release the SH texture: the splats are not drawn.
void HdVP2GaussianSplat::_ResetSplatShaderBuffers()
{
    // The commits own the buffers they upload, so they can be reset before the commits run.
    _splatSharedData._positionsBuffer.reset();
    _splatSharedData._covarianceDiagonalBuffer.reset();
    _splatSharedData._covarianceBottomLeftBuffer.reset();
    _splatSharedData._colorOpacityBuffer.reset();
    _splatSharedData._pointsColorBuffer.reset();
    _ReleaseSHTexture();
}

/*! \brief  Fill the positions buffer with the drawn splats.

    \return false when the buffer cannot be acquired.
*/
bool HdVP2GaussianSplat::_UpdatePositionsShaderBuffer(const HdVP2GaussianSplatUpdateData& data)
{
    const size_t numSplats = data.NumDrawn();
    float* const out = _AcquireFloatStream(
        _splatSharedData._positionsBuffer, numSplats, 3, MHWRender::MGeometry::kPosition);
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

/*! \brief  Fill the color and opacity buffer: rgb from the SH0 coefficient, alpha from the opacity.

    The opacity defaults to 1 when it is not authored. The geometry stage reads the buffer with
    every splat shader, as a float4 stream of the kTexture semantic.

    The SH0 color is also the fallback of the splats drawn with a higher SH degree, when their SH
    texture cannot be created.

    \return false when the buffer cannot be acquired.
*/
bool HdVP2GaussianSplat::_UpdateColorOpacityShaderBuffer(const HdVP2GaussianSplatUpdateData& data)
{
    const size_t                               numSplats = data.NumDrawn();
    std::shared_ptr<MHWRender::MVertexBuffer>& buffer = _splatSharedData._colorOpacityBuffer;
    float* const bufferData = _AcquireFloatStream(buffer, numSplats, 4);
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

    _CommitFloatStream(_delegate, buffer, bufferData);
    return true;
}

/*! \brief  Update the SH texture of the splats from their SH coefficients, for a SH degree above 0.

    The coefficients up to the degree are packed here, and a commit acquires a new texture, binds
    it to the Rprim's shader with the SH parameters, then releases the old one. When the texture
    does not fit the device, it is released and the splats use the SH0 color stream.

    The geometry stage reads the texels of a splat at its primitive ID.
    This assumes that the primitive ID is the splat index of the texture: the rows follow the drawn
    splats, in the order of the vertex streams.
*/
void HdVP2GaussianSplat::_UpdateSHTexture(const HdVP2GaussianSplatUpdateData& data, size_t degree)
{
    const PXR_NS::SdfPath& id = GetId();
    if (!_shShader) {
        MHWRender::MShaderInstance* const shader = _delegate->GetSplatFallbackCPVShader();
        if (shader) {
            _shShader.reset(shader->clone());
        }
    }
    // Without the shader there is no texture to bind: the next Sync tries to get it again.
    if (!_shShader) {
        _splatSharedData._shDegree = 0;
        TF_RUNTIME_ERROR(
            "Gaussian splat %s: the SH shader is not available, using the SH0 color.",
            id.GetText());
        return;
    }

    // The output target size is the proxy of the device texture limit.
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
    _delegate->GetVP2ResourceRegistry().EnqueueCommit(
        [delegate = _delegate, shader = _shShader, shTexture = _shTexture, texels, degree, id]() {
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

                // An unnamed texture is never served from the texture cache, so a change of the
                // data never gets a stale texture.
                texture.reset(textureMgr->acquireTexture("", desc, texels->_data.data(), false));
            }
            if (!texture) {
                TF_RUNTIME_ERROR(
                    "Gaussian splat %s: could not create the SH texture, using the SH0 color.",
                    id.GetText());
            }

            // The splats keep the SH0 color stream when there is no texture: the shader reads the
            // texture only above degree 0.
            MHWRender::MTextureAssignment assignment;
            assignment.texture = texture.get();
            shader->setParameter("shTexture", assignment);
            if (texture) {
                // Point sampling: neighbouring texels belong to other coefficients or splats.
                MHWRender::MSamplerStateDesc samplerDesc;
                samplerDesc.filter = MHWRender::MSamplerState::kMinMagMipPoint;
                samplerDesc.addressU = samplerDesc.addressV = samplerDesc.addressW
                    = MHWRender::MSamplerState::kTexClamp;
                const MHWRender::MSamplerState* const sampler
                    = delegate->GetSamplerState(samplerDesc);
                if (sampler) {
                    shader->setParameter("shTextureSampler", *sampler);
                }
                shader->setParameter("shTextureWidth", static_cast<float>(texels->_width));
                shader->setParameter(
                    "shTexelsPerSplat", static_cast<float>(texels->_texelsPerSplat));
            }
            shader->setParameter("shDegree", texture ? static_cast<float>(degree) : 0.0f);

            // The shader holds its own reference to the texture it is bound to: release the old one
            // once the new one is bound.
            shTexture->_texture = std::move(texture);
        });
}

//! Release the SH texture, if there is one: the splats use the SH0 color stream.
void HdVP2GaussianSplat::_ReleaseSHTexture()
{
    _splatSharedData._shDegree = 0;
    if (!_shTexture) {
        return;
    }
    // Unbind the texture before releasing it.
    _delegate->GetVP2ResourceRegistry().EnqueueCommit(
        [shader = _shShader, shTexture = _shTexture]() {
            // The assignment is a plain struct: its texture must be set.
            MHWRender::MTextureAssignment noTexture { nullptr };
            shader->setParameter("shTexture", noTexture);
            shader->setParameter("shDegree", 0.0f);
            shTexture->_texture.reset();
        });
    _shTexture.reset();
}

/*! \brief  Build the points color stream when the draw mode shows points, else release it.

    The points reuse the positions buffer of the splats, one vertex per splat. When following the
    viewport, the points are drawn in wireframe only, in the 18% gray of untextured meshes, so
    there is no color stream. The stream is opaque: the points do not follow the opacity of the
    splats.

    The points are the drawn splats: the colors follow the kept order, as the positions do.

    \return false when the stream is needed but cannot be acquired.
*/
bool HdVP2GaussianSplat::_UpdatePointsShaderBuffers(const HdVP2GaussianSplatUpdateData& data)
{
    HdVP2GaussianSplatSharedData& shared = _splatSharedData;
    shared._pointsColorBuffer.reset();
    if (!_ShouldShowPoints(shared._drawMode)
        || shared._drawMode == HdVP2GaussianSplatDrawMode::kFollowViewport) {
        return true;
    }

    const size_t                              numSplats = data.NumDrawn();
    std::shared_ptr<MHWRender::MVertexBuffer> buffer;
    float* const out = _AcquireFloatStream(buffer, numSplats, 4, MHWRender::MGeometry::kColor);
    if (!out) {
        return false;
    }

    _WriteSH0Colors(data, out);
    for (size_t i = 0; i < numSplats; ++i) {
        out[4 * i + 3] = 1.0f;
    }
    _CommitFloatStream(_delegate, buffer, out);
    shared._pointsColorBuffer = buffer;
    return true;
}

/*! \brief  Compute the covariance buffers from the orientations and scales.

    Missing orientations or scales default to the identity and a unit scale. The i-th drawn splat
    takes the values of its source splat.

    \return false when a buffer cannot be acquired.
*/
bool HdVP2GaussianSplat::_UpdateCovarianceShaderBuffers(const HdVP2GaussianSplatUpdateData& data)
{
    const size_t numSplats = data.NumDrawn();
    float* const diagonalData
        = _AcquireFloatStream(_splatSharedData._covarianceDiagonalBuffer, numSplats, 3);
    float* const bottomLeftData
        = _AcquireFloatStream(_splatSharedData._covarianceBottomLeftBuffer, numSplats, 3);
    // The caller resets both buffers, which releases the one that was acquired.
    if (!diagonalData || !bottomLeftData) {
        return false;
    }

    // Compute the covariance of each splat and split it into its diagonal (xx, yy, zz) and
    // bottom left triangle (yx, zx, zy).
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

    // The array of the held precision, else null.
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

    // The draw items do not depend on the repr token, so a single repr owns them and the others
    // stay empty.
    for (const auto& pair : _reprs) {
        if (pair.second != repr && !pair.second->GetDrawItems().empty()) {
            return;
        }
    }

    // The order of the items is the one of DrawItemIndex.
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

/*! \brief  Create the render item used to draw the bounding box.

    The draw mode set here is replaced by _GetItemDrawMode on the first commit: the box is drawn in
    every display style, except when following the viewport, where it only follows the bounding box
    display style, unless the bounding box override is on.
*/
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

/*! \brief  Create the render item used to draw the bounding box of a selected Rprim.

    The item draws the shared unit cube, like the bounding box item, in the selection highlight
    color. It is disabled until the Rprim is selected, and it cannot be picked.
*/
MHWRender::MRenderItem*
HdVP2GaussianSplat::_CreateSelectionBBoxRenderItem(const MString& name) const
{
    MHWRender::MRenderItem* const renderItem = _CreateBoundingBoxRenderItem(
        name, kOpaqueBlue, MSelectionMask(), MHWRender::MFrameContext::kExcludeNParticles);
    renderItem->setDrawMode(kDrawModeSelectionHighlight);
    renderItem->depthPriority(MHWRender::MRenderItem::sActiveWireDepthPriority);
    renderItem->enable(false);

    // Only enabled while the Rprim is selected: consolidating it brings nothing.
    _SetWantConsolidation(*renderItem, false);

    return renderItem;
}

/*! \brief  Create the render item used to draw the points: a fat point per splat.

    The item is opaque and drawn with a stock fat point shader. It is created for every display
    style, which _GetItemDrawMode narrows when following the viewport.
*/
MHWRender::MRenderItem* HdVP2GaussianSplat::_CreateSplatPointsRenderItem(const MString& name) const
{
    return _CreateMaterialRenderItem(
        name, MHWRender::MGeometry::kPoints, _delegate->GetSplatFatPointShader(MColor()));
}

/*! \brief  Create the render item used to draw the splats.

    The item is opaque, non-indexed (the primitive ID is the splat number) and never consolidated,
    as consolidation would offset the primitive ID. It is created for every display style, which
    _GetItemDrawMode narrows when following the viewport.
*/
MHWRender::MRenderItem* HdVP2GaussianSplat::_CreateSplatRenderItem(const MString& name) const
{
    return _CreateMaterialRenderItem(
        name, MHWRender::MGeometry::kPoints, _delegate->GetSplatFallbackCPVShader());
}

/*! \brief  Create a render item with the setup shared by the splat and points items.

    The item is opaque, never consolidated, ignores the default material, and is selected as a
    particle shape. The shader may be null.
*/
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
    renderItem->setTreatAsTransparent(false);
#if MAYA_API_VERSION >= 20250000
    // The default material has no splat or point streams: keep the splat shaders.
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

//! Update the draw items of the owning repr, whichever repr token is being synced.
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

/*! \brief  The shader of a draw item, null when the item keeps the one it was created with.

    The splat item uses the per-splat color shader, or, when drawn with a SH degree above 0, the
    Rprim's own clone of it, which holds its SH texture. The points item uses the CPV fat point
    shader when it has its color stream, else the constant color one in the 18% gray of untextured
    meshes. The bounding box item keeps the solid shader it was created with. The selection
    bounding box item uses the solid shader of the selection highlight color, and keeps its shader
    while the Rprim is not selected.
*/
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
    return _splatSharedData._shDegree > 0 ? _shShader.get()
                                          : _delegate->GetSplatFallbackCPVShader();
}

/*! \brief  Whether a draw item is drawn: its visibility, the render tag, the display overrides and
    the draw mode decide.
*/
bool HdVP2GaussianSplat::_ShouldEnableItem(
    const PXR_NS::HdVP2DrawItem* drawItem,
    DrawItemIndex                itemIndex) const
{
    auto* const param = static_cast<PXR_NS::HdVP2RenderParam*>(_delegate->GetRenderParam());
    if (!drawItem->GetVisible()
        || !param->GetDrawScene().DrawRenderTag(_splatSharedData._renderTag)) {
        return false;
    }

    if (itemIndex == kSelectionBBoxItem) {
        // The highlight is drawn in every display style and draw mode, whatever the display layer
        // override. A prim with no extent gets none: the unit box of the bounding box item would
        // mislead.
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
        // The wireframe override draws nothing, not even the box, unless following the viewport.
        return false;
    }
    if (_reprOverride == kBBox) {
        // The bounding box override wins over the draw mode.
        return itemIndex == kBoundingBoxItem;
    }
    if (itemIndex == kBoundingBoxItem) {
        return followsViewport || mode == HdVP2GaussianSplatDrawMode::kBoundingBox;
    }
    if (itemIndex == kPointsItem) {
        return _splatSharedData._numSplats > 0 && _ShouldShowPoints(mode);
    }
    // The wireframe override draws the points of the followed viewport, not the splats.
    return _splatSharedData._numSplats > 0 && _reprOverride != kWire
        && (followsViewport || mode == HdVP2GaussianSplatDrawMode::kSplats
            || mode == HdVP2GaussianSplatDrawMode::kSplatsAndPoints);
}

/*! \brief  The VP2 draw mode of a draw item: the display styles it is drawn in.

    The draw modes that do not follow the viewport ignore the display style: every item is drawn in
    every style, and _ShouldEnableItem decides which ones are drawn. When following the viewport,
    each item is drawn in the display style it stands for: the splats in the shaded and textured
    styles, the points in wireframe, which the wireframe override extends to every style but the
    bounding box, and the bounding box in the bounding box style. The bounding box override draws
    the box in every style. The selection bounding box is drawn in every style, whatever the
    draw mode and the override: the overrides reset its draw mode, this one sets it back.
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

    // Both box items draw the shared unit cube, scaled by their matrix.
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

    // Each item uses its own pending dirty bits.
    if (itemDirtyBits
        & (PXR_NS::HdChangeTracker::DirtyVisibility | PXR_NS::HdChangeTracker::DirtyRenderTag
           | PXR_NS::HdChangeTracker::DirtyPrimvar | PXR_NS::HdChangeTracker::DirtyExtent
           | DirtySelectionHighlight | DirtyDisplayLayers)) {
        const bool enable = _ShouldEnableItem(drawItem, itemIndex);

        if (drawItemData._enabled != enable) {
            drawItemData._enabled = enable;
            stateToCommit._enabled = &drawItemData._enabled;
        }

        if (itemIndex == kBoundingBoxItem && enable && !hasExtent) {
            TF_WARN(
                "Gaussian splat %s has no extent: its bounding box is a unit box at the local "
                "origin.",
                GetId().GetText());
        }
    }

    // _UpdateReprOverrides sets the draw mode of the items when a display layer override starts,
    // changes or ends, and has run before this: commit the one that fits the draw mode instead.
    const bool commitDrawMode
        = (itemDirtyBits & (PXR_NS::HdChangeTracker::DirtyPrimvar | DirtyDisplayLayers)) != 0;
    const MHWRender::MGeometry::DrawMode itemDrawMode = _GetItemDrawMode(itemIndex);

    stateToCommit._geometryDirty = isBoundingBoxItem
        ? (itemDirtyBits & PXR_NS::HdChangeTracker::DirtyExtent) != 0
        : ((itemDirtyBits & PXR_NS::HdChangeTracker::DirtyPrimvar) || shaderChanged);

    // The selection bounding box item cannot be picked.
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

    // The points item draws the positions of the splats with its own color stream, which exists
    // only while the points are shown.
    const std::shared_ptr<MHWRender::MVertexBuffer> pointsColorBuffer
        = itemIndex == kPointsItem ? _splatSharedData._pointsColorBuffer : nullptr;

    // The bounding box item draws the shared unit cube, scaled by its matrix.
    MHWRender::MVertexBuffer* bboxPositionsBuffer = nullptr;
    MHWRender::MIndexBuffer*  bboxIndexBuffer = nullptr;
    if (isBoundingBoxItem) {
        const PXR_NS::HdVP2BBoxGeom& sharedBBoxGeom = _delegate->GetSharedBBoxGeom();
        bboxPositionsBuffer
            = const_cast<MHWRender::MVertexBuffer*>(sharedBBoxGeom.GetPositionBuffer());
        bboxIndexBuffer = const_cast<MHWRender::MIndexBuffer*>(sharedBBoxGeom.GetIndexBuffer());
    }

    _delegate->GetVP2ResourceRegistry().EnqueueCommit([drawItem,
                                                       stateToCommit,
                                                       param,
                                                       positionsBuffer,
                                                       colorOpacityBuffer,
                                                       covarianceDiagonalBuffer,
                                                       covarianceBottomLeftBuffer,
                                                       pointsColorBuffer,
                                                       itemIndex,
                                                       indexBuffer,
                                                       bboxPositionsBuffer,
                                                       bboxIndexBuffer,
                                                       commitDrawMode,
                                                       itemDrawMode]() {
        MHWRender::MRenderItem* renderItem = drawItem->GetRenderItem();
        if (ARCH_UNLIKELY(!renderItem)) {
            return;
        }

        if (stateToCommit._shader != nullptr) {
            renderItem->setShader(stateToCommit._shader);
            renderItem->setTreatAsTransparent(false);
        }

        if (commitDrawMode) {
            renderItem->setDrawMode(itemDrawMode);
        }

        if (stateToCommit._enabled != nullptr) {
            renderItem->enable(*stateToCommit._enabled);
        }

        if (stateToCommit._worldMatrix != nullptr) {
            renderItem->setMatrix(stateToCommit._worldMatrix);
        }

        if (!stateToCommit._geometryDirty && !stateToCommit._boundingBox) {
            return;
        }

        // Set the streams of the item. The index buffer stays null until the item has geometry:
        // the splat and points streams do not exist until the Rprim has splats, and are released
        // after.
        MHWRender::MVertexBufferArray vertexBuffers;
        switch (itemIndex) {
        case kBoundingBoxItem:
        case kSelectionBBoxItem:
            if (!bboxPositionsBuffer || !bboxIndexBuffer) {
                return;
            }
            vertexBuffers.addBuffer(kPositionsStr, bboxPositionsBuffer);
            param->GetDrawScene().setGeometryForRenderItem(
                *renderItem, vertexBuffers, *bboxIndexBuffer, stateToCommit._boundingBox);
            return;
        case kPointsItem:
            if (!positionsBuffer || !indexBuffer) {
                return;
            }
            vertexBuffers.addBuffer(kPositionsStr, positionsBuffer.get());
            if (pointsColorBuffer) {
                vertexBuffers.addBuffer(kDiffuseColorStr, pointsColorBuffer.get());
            }
            param->GetDrawScene().setGeometryForRenderItem(
                *renderItem, vertexBuffers, *indexBuffer, stateToCommit._boundingBox);
            return;
        case kSplatItem:
            if (!positionsBuffer || !colorOpacityBuffer || !covarianceDiagonalBuffer
                || !covarianceBottomLeftBuffer || !indexBuffer) {
                return;
            }
            vertexBuffers.addBuffer(kPositionsStr, positionsBuffer.get());
            vertexBuffers.addBuffer(kDiffuseColorOpacityStr, colorOpacityBuffer.get());
            vertexBuffers.addBuffer(
                kSplatCovarianceBottomLeftStr, covarianceBottomLeftBuffer.get());
            vertexBuffers.addBuffer(kSplatCovarianceDiagonalStr, covarianceDiagonalBuffer.get());
            param->GetDrawScene().setGeometryForRenderItem(
                *renderItem, vertexBuffers, *indexBuffer, stateToCommit._boundingBox);
            return;
        }
    });
}

} // namespace MAYAUSD_NS_DEF
