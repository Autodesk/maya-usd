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
#include "gaussianSplatData.h"

#include <mayaUsd/fileio/utils/gaussianSplatPly.h>

#include <pxr/base/gf/quath.h>
#include <pxr/base/tf/diagnostic.h>
#include <pxr/base/vt/array.h>
#include <pxr/base/vt/value.h>
#include <pxr/usd/usd/timeCode.h>

#include <maya/MFloatPoint.h>
#include <maya/MFloatVector.h>

#include <algorithm>
#include <cmath>
#include <iterator>
#include <limits>

// The TF diagnostic macros expect the pxr namespace.
PXR_NAMESPACE_USING_DIRECTIVE

namespace MAYAUSD_NS_DEF {

namespace {

// Reads per-particle data the way the UsdVol schema specifies: an array longer than expected is
// truncated, and a missing or shorter one is ignored, in which case the caller uses the default.
template <typename T>
bool fitToParticleCount(const UsdAttribute& attr, size_t expectedSize, T* array)
{
    if (array->empty()) {
        return false;
    }
    if (array->size() < expectedSize) {
        TF_WARN(
            "%s: has %zu elements but %zu are expected; using the default value instead.",
            attr.GetPath().GetText(),
            array->size(),
            expectedSize);
        return false;
    }
    array->resize(expectedSize);
    return true;
}

// Reads an attribute into a fresh array, at the default time. The result is empty if the
// attribute is invalid, has no value, or its value cannot be converted to the array type. Values
// are read as VtValue and cast, so the half arrays are converted to float.
template <typename T> T readArray(const UsdAttribute& attr)
{
    VtValue value;
    if (!attr || !attr.Get(&value, UsdTimeCode::Default())) {
        return T();
    }
    return VtValue::Cast<T>(value).template GetWithDefault<T>();
}

// The smallest scale given to a splat which has none, as Maya needs scales above 0.
constexpr float kMinScale = 1e-6f;

// MFnGaussianSplats::create() rejects a quaternion shorter than this.
constexpr double kMinQuaternionLength2 = 1e-24;

// A position that is not finite becomes the origin. The caller makes the splat transparent.
bool fixPosition(GfVec3f* p)
{
    if (std::isfinite((*p)[0]) && std::isfinite((*p)[1]) && std::isfinite((*p)[2])) {
        return false;
    }
    *p = GfVec3f(0.0f);
    return true;
}

// A rotation, (x, y, z, w), that is not finite or has no length becomes the identity.
bool fixQuaternion(float q[4])
{
    const double length2
        = double(q[0]) * q[0] + double(q[1]) * q[1] + double(q[2]) * q[2] + double(q[3]) * q[3];
    if (std::isfinite(length2) && length2 > kMinQuaternionLength2) {
        return false;
    }
    q[0] = q[1] = q[2] = 0.0f;
    q[3] = 1.0f;
    return true;
}

// A scale that is not finite becomes 1, a negative one its absolute value, and a zero one a tiny
// positive value.
bool fixScale(float* s)
{
    if (!std::isfinite(*s)) {
        *s = 1.0f;
        return true;
    }
    if (!(*s > 0.0f)) {
        *s = std::max(std::fabs(*s), kMinScale);
        return true;
    }
    return false;
}

// An opacity that is not finite becomes 1, and one outside [0, 1] is clamped.
bool fixOpacity(float* o)
{
    if (!std::isfinite(*o)) {
        *o = 1.0f;
        return true;
    }
    if (*o < 0.0f || *o > 1.0f) {
        *o = std::min(std::max(*o, 0.0f), 1.0f);
        return true;
    }
    return false;
}

// A spherical harmonics coefficient that is not finite becomes 0.
bool fixCoefficient(float* c)
{
    if (std::isfinite(*c)) {
        return false;
    }
    *c = 0.0f;
    return true;
}

// Writes the quaternions as (x, y, z, w). GfQuatf and GfQuath store (imaginary, real), which is
// the same order. The half ones are converted one by one, as VtValue has no half to float cast
// for quaternions.
template <typename QUAT_ARRAY>
void toMayaOrientations(
    const QUAT_ARRAY&  quaternions,
    MFloatArray*       out,
    std::vector<bool>* fixedSplats)
{
    out->setLength(4 * static_cast<unsigned int>(quaternions.size()));
    MFloatArray::Iterator o = out->begin();
    size_t                i = 0;
    for (typename QUAT_ARRAY::const_iterator q = quaternions.cbegin(); q != quaternions.cend();
         ++q, ++i) {
        float v[4] = { float(q->GetImaginary()[0]),
                       float(q->GetImaginary()[1]),
                       float(q->GetImaginary()[2]),
                       float(q->GetReal()) };
        if (fixQuaternion(v)) {
            (*fixedSplats)[i] = true;
        }
        o = std::copy(std::begin(v), std::end(v), o);
    }
}

// Writes one coefficient value and advances \p out. Returns true if the value was replaced.
bool putCoefficient(float value, MFloatArray::Iterator& out)
{
    const bool fixed = fixCoefficient(&value);
    *out = value;
    ++out;
    return fixed;
}

// Writes the coefficients of one splat, one GfVec3f per coefficient, in the layout of
// MFnGaussianSplats: the base color (red, green, blue), then the other coefficients channel
// major. Advances \p out by 3 * \p coeffCount. Returns true if a value was replaced.
bool toMayaCoefficients(
    VtVec3fArray::const_iterator splat,
    unsigned int                 coeffCount,
    MFloatArray::Iterator&       out)
{
    bool fixed = false;
    for (unsigned int c = 0; c < 3; ++c) {
        if (putCoefficient(splat[0][c], out)) {
            fixed = true;
        }
    }
    for (unsigned int c = 0; c < 3; ++c) {
        for (unsigned int k = 1; k < coeffCount; ++k) {
            if (putCoefficient(splat[k][c], out)) {
                fixed = true;
            }
        }
    }
    return fixed;
}

// Fills the orientations with the identity, (0, 0, 0, 1).
void fillIdentityOrientations(unsigned int count, MFloatArray* orientations)
{
    const float identity[4] = { 0.0f, 0.0f, 0.0f, 1.0f };
    orientations->setLength(4 * count);
    MFloatArray::Iterator o = orientations->begin();
    for (unsigned int i = 0; i < count; ++i) {
        o = std::copy(std::begin(identity), std::end(identity), o);
    }
}

} // namespace

bool readSplatPositions(
    const UsdVolParticleField3DGaussianSplat& splat,
    MFloatPointArray*                         out,
    std::vector<bool>*                        fixedSplats,
    std::vector<unsigned int>*                hiddenSplats)
{
    UsdAttribute attr;
    splat.UsesFloatPositions(&attr);
    const VtVec3fArray positions = readArray<VtVec3fArray>(attr);
    if (positions.empty()) {
        TF_WARN("%s: could not read the Gaussian splat positions.", splat.GetPath().GetText());
        return false;
    }
    if (positions.size() > std::numeric_limits<unsigned int>::max()) {
        TF_WARN("%s: has more Gaussian splats than Maya supports.", splat.GetPath().GetText());
        return false;
    }

    const unsigned int count = static_cast<unsigned int>(positions.size());
    out->setLength(count);
    fixedSplats->assign(count, false);
    hiddenSplats->clear();
    MFloatPointArray::Iterator o = out->begin();
    unsigned int               i = 0;
    for (VtVec3fArray::const_iterator p = positions.cbegin(); p != positions.cend();
         ++p, ++o, ++i) {
        GfVec3f value = *p;
        if (fixPosition(&value)) {
            (*fixedSplats)[i] = true;
            hiddenSplats->push_back(i);
        }
        *o = MFloatPoint(value[0], value[1], value[2]);
    }
    return true;
}

void readSplatOrientations(
    const UsdVolParticleField3DGaussianSplat& splat,
    unsigned int                              count,
    MFloatArray*                              out,
    std::vector<bool>*                        fixedSplats)
{
    UsdAttribute attr;
    if (splat.UsesFloatOrientations(&attr)) {
        VtQuatfArray orientations = readArray<VtQuatfArray>(attr);
        if (fitToParticleCount(attr, count, &orientations)) {
            toMayaOrientations(orientations, out, fixedSplats);
            return;
        }
    } else {
        VtQuathArray orientations = readArray<VtQuathArray>(attr);
        if (fitToParticleCount(attr, count, &orientations)) {
            toMayaOrientations(orientations, out, fixedSplats);
            return;
        }
    }
    fillIdentityOrientations(count, out);
}

void readSplatScales(
    const UsdVolParticleField3DGaussianSplat& splat,
    unsigned int                              count,
    MFloatVectorArray*                        out,
    std::vector<bool>*                        fixedSplats)
{
    UsdAttribute attr;
    splat.UsesFloatScales(&attr);
    VtVec3fArray scales = readArray<VtVec3fArray>(attr);
    if (!fitToParticleCount(attr, count, &scales)) {
        scales.assign(count, GfVec3f(1.0f));
    }

    out->setLength(count);
    MFloatVectorArray::Iterator o = out->begin();
    unsigned int                i = 0;
    for (VtVec3fArray::const_iterator s = scales.cbegin(); s != scales.cend(); ++s, ++o, ++i) {
        GfVec3f value = *s;
        for (size_t k = 0; k < 3; ++k) {
            if (fixScale(&value[k])) {
                (*fixedSplats)[i] = true;
            }
        }
        *o = MFloatVector(value[0], value[1], value[2]);
    }
}

void readSplatOpacities(
    const UsdVolParticleField3DGaussianSplat& splat,
    unsigned int                              count,
    const std::vector<unsigned int>&          hiddenSplats,
    MFloatArray*                              out,
    std::vector<bool>*                        fixedSplats)
{
    UsdAttribute attr;
    splat.UsesFloatOpacities(&attr);
    VtFloatArray opacities = readArray<VtFloatArray>(attr);
    if (!fitToParticleCount(attr, count, &opacities)) {
        opacities.assign(count, 1.0f);
    }

    out->setLength(count);
    MFloatArray::Iterator                     o = out->begin();
    std::vector<unsigned int>::const_iterator nextHidden = hiddenSplats.cbegin();
    unsigned int                              i = 0;
    for (VtFloatArray::const_iterator it = opacities.cbegin(); it != opacities.cend();
         ++it, ++o, ++i) {
        float value = *it;
        if (fixOpacity(&value)) {
            (*fixedSplats)[i] = true;
        }
        // A splat whose position was replaced is made transparent.
        if (nextHidden != hiddenSplats.cend() && *nextHidden == i) {
            value = 0.0f;
            ++nextHidden;
        }
        *o = value;
    }
}

int readSplatHarmonics(
    const UsdVolParticleField3DGaussianSplat& splat,
    unsigned int                              count,
    MFloatArray*                              out,
    UsdAttribute*                             radianceAttr,
    std::vector<bool>*                        fixedSplats)
{
    // The schema fallback for the degree is 3.
    int shDegree = 3;
    splat.GetRadianceSphericalHarmonicsDegreeAttr().Get(&shDegree, UsdTimeCode::Default());
    splat.UsesFloatRadianceCoefficients(radianceAttr);
    VtVec3fArray coeffs = readArray<VtVec3fArray>(*radianceAttr);
    if (shDegree < 0 || shDegree > 3) {
        TF_WARN(
            "%s: spherical harmonics degree %d is not supported; using the default color.",
            splat.GetPath().GetText(),
            shDegree);
        coeffs.clear();
    } else if (!fitToParticleCount(
                   *radianceAttr, size_t(count) * utils::splatShCoeffCount(shDegree), &coeffs)) {
        coeffs.clear();
    }
    if (coeffs.empty()) {
        // The schema default is a DC signal of (0.5, 0.5, 0.5). The color is
        // 0.5 + C0 * coefficient, so that is a zero coefficient at degree 0.
        shDegree = 0;
        coeffs.assign(count, GfVec3f(0.0f));
        *radianceAttr = UsdAttribute();
    }

    const unsigned int coeffCount = static_cast<unsigned int>(utils::splatShCoeffCount(shDegree));
    out->setLength(3 * coeffCount * count);
    MFloatArray::Iterator        o = out->begin();
    VtVec3fArray::const_iterator splatCoeffs = coeffs.cbegin();
    for (unsigned int i = 0; i < count; ++i) {
        if (toMayaCoefficients(splatCoeffs, coeffCount, o)) {
            (*fixedSplats)[i] = true;
        }
        std::advance(splatCoeffs, coeffCount);
    }
    return shDegree;
}

bool getShapePositions(
    const MFnGaussianSplats& fn,
    unsigned int             count,
    MFloatPointArray*        positions,
    std::string*             errorMsg)
{
    if (fn.getPositions(*positions) != MS::kSuccess) {
        *errorMsg = "could not read the Gaussian splat positions";
        return false;
    }
    if (positions->length() != count) {
        *errorMsg = "the Gaussian splat arrays have inconsistent sizes";
        return false;
    }
    return true;
}

bool getShapeOrientations(
    const MFnGaussianSplats& fn,
    unsigned int             count,
    MFloatArray*             orientations,
    std::string*             errorMsg)
{
    if (fn.getOrientations(*orientations) != MS::kSuccess) {
        fillIdentityOrientations(count, orientations);
    }
    if (orientations->length() != 4 * count) {
        *errorMsg = "the Gaussian splat arrays have inconsistent sizes";
        return false;
    }
    return true;
}

bool getShapeScales(
    const MFnGaussianSplats& fn,
    unsigned int             count,
    MFloatVectorArray*       scales,
    std::string*             errorMsg)
{
    if (fn.getScales(*scales) != MS::kSuccess) {
        scales->setLength(count);
        std::fill(scales->begin(), scales->end(), MFloatVector(1.0f, 1.0f, 1.0f));
    }
    if (scales->length() != count) {
        *errorMsg = "the Gaussian splat arrays have inconsistent sizes";
        return false;
    }
    return true;
}

bool getShapeOpacities(
    const MFnGaussianSplats& fn,
    unsigned int             count,
    MFloatArray*             opacities,
    std::string*             errorMsg)
{
    if (fn.getOpacities(*opacities) != MS::kSuccess) {
        *errorMsg = "could not read the Gaussian splat opacities";
        return false;
    }
    if (opacities->length() != count) {
        *errorMsg = "the Gaussian splat arrays have inconsistent sizes";
        return false;
    }
    return true;
}

bool getShapeHarmonics(
    const MFnGaussianSplats& fn,
    unsigned int             count,
    int*                     shDegree,
    MFloatArray*             harmonics,
    MFloatArray*             baseColor,
    std::string*             errorMsg)
{
    const bool hasColor = fn.getSphericalHarmonics(*harmonics) == MS::kSuccess
        && fn.getBaseColorCoefficients(*baseColor) == MS::kSuccess;
    *shDegree = hasColor ? fn.shDegree() : 0;
    const unsigned int perSplat
        = 3 * static_cast<unsigned int>(utils::splatShCoeffCount(*shDegree));
    if (!hasColor) {
        harmonics->setLength(perSplat * count);
        std::fill(harmonics->begin(), harmonics->end(), 0.0f);
        baseColor->setLength(3 * count);
        std::fill(baseColor->begin(), baseColor->end(), 0.0f);
        return true;
    }
    if (harmonics->length() != perSplat * count || baseColor->length() != 3 * count) {
        *errorMsg = "the Gaussian splat harmonics have an inconsistent size";
        return false;
    }
    return true;
}

void toUsdPositions(const MFloatPointArray& positions, VtVec3fArray* out)
{
    out->resize(positions.length());
    VtVec3fArray::iterator o = out->begin();
    for (MFloatPointArray::ConstIterator p = positions.cbegin(); p != positions.cend(); ++p, ++o) {
        const MFloatPoint& point = *p;
        *o = GfVec3f(point.x, point.y, point.z);
    }
}

void toUsdOrientations(const MFloatArray& orientations, VtQuatfArray* out)
{
    out->resize(orientations.length() / 4);
    MFloatArray::ConstIterator q = orientations.cbegin();
    for (VtQuatfArray::iterator o = out->begin(); o != out->end(); ++o) {
        float value[4];
        takeQuaternion(q, value);
        *o = toUsdQuaternion(value);
    }
}

void toUsdScales(const MFloatVectorArray& scales, VtVec3fArray* out)
{
    out->resize(scales.length());
    VtVec3fArray::iterator o = out->begin();
    for (MFloatVectorArray::ConstIterator s = scales.cbegin(); s != scales.cend(); ++s, ++o) {
        const MFloatVector& scale = *s;
        *o = GfVec3f(scale.x, scale.y, scale.z);
    }
}

void toUsdOpacities(const MFloatArray& opacities, VtFloatArray* out)
{
    out->resize(opacities.length());
    std::copy(opacities.cbegin(), opacities.cend(), out->begin());
}

void toUsdCoefficients(
    const MFloatArray& harmonics,
    const MFloatArray& baseColor,
    unsigned int       coeffCount,
    VtVec3fArray*      out)
{
    const unsigned int count = baseColor.length() / 3;
    out->resize(size_t(coeffCount) * count);
    MFloatArray::ConstIterator h = harmonics.cbegin();
    MFloatArray::ConstIterator b = baseColor.cbegin();
    VtVec3fArray::iterator     splat = out->begin();
    for (unsigned int i = 0; i < count; ++i) {
        takeSplatCoefficients(h, coeffCount, splat);
        // The base color of the harmonics is clamped, this one is not.
        *splat = takeVec3(b);
        std::advance(splat, coeffCount);
    }
}

void takeQuaternion(MFloatArray::ConstIterator& it, float q[4])
{
    for (int k = 0; k < 4; ++k) {
        q[k] = *it;
        ++it;
    }
}

GfQuatf toUsdQuaternion(const float q[4]) { return GfQuatf(q[3], q[0], q[1], q[2]); }

GfVec3f takeVec3(MFloatArray::ConstIterator& it)
{
    GfVec3f v;
    for (int k = 0; k < 3; ++k) {
        v[k] = *it;
        ++it;
    }
    return v;
}

} // namespace MAYAUSD_NS_DEF
