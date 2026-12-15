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

#include <pxr/base/gf/quatf.h>
#include <pxr/base/gf/quath.h>
#include <pxr/base/gf/vec3f.h>
#include <pxr/base/tf/diagnostic.h>
#include <pxr/base/vt/array.h>
#include <pxr/base/vt/types.h>
#include <pxr/base/vt/value.h>
#include <pxr/usd/usd/timeCode.h>

#include <maya/MDagPath.h>
#ifdef MAYA_HAS_GAUSSIAN_SPLATS_API
#include <maya/MFloatArray.h>
#include <maya/MFloatPointArray.h>
#include <maya/MFloatVectorArray.h>
#include <maya/MFnGaussianSplats.h>
#include <maya/MUintArray.h>
#endif

#include <algorithm>
#include <cmath>
#include <string>
#include <vector>

// The TF diagnostic macros expect the pxr namespace.
PXR_NAMESPACE_USING_DIRECTIVE

namespace MAYAUSD_NS_DEF {

namespace {

// Reads per-particle data the way the UsdVol schema specifies: an array longer than expected is
// truncated, and a missing or shorter one is ignored, in which case the caller uses the default.
template <typename T>
bool fitToParticleCount(const PXR_NS::UsdAttribute& attr, size_t expectedSize, T* array)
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

// Reads an attribute into a fresh array. The result is empty if the attribute is invalid, has no
// value, or its value cannot be converted to the array type.
template <typename T> T readArray(const PXR_NS::UsdAttribute& attr, const PXR_NS::UsdTimeCode& time)
{
    PXR_NS::VtValue value;
    if (!attr || !attr.Get(&value, time)) {
        return T();
    }
    return PXR_NS::VtValue::Cast<T>(value).template GetWithDefault<T>();
}

void fill(const PXR_NS::VtVec3fArray& array, std::vector<float>* out)
{
    static_assert(
        sizeof(PXR_NS::GfVec3f) == 3 * sizeof(float), "PXR_NS::GfVec3f must be tightly packed");
    const float* data = array.empty() ? nullptr : array.cdata()->data();
    out->assign(data, data + 3 * array.size());
}

// GfQuat stores (imaginary, real); SplatCloud stores (w, x, y, z).
void fill(const PXR_NS::VtQuatfArray& array, std::vector<float>* out)
{
    out->clear();
    out->reserve(4 * array.size());
    for (const PXR_NS::GfQuatf& q : array) {
        const PXR_NS::GfVec3f& im = q.GetImaginary();
        out->push_back(q.GetReal());
        out->insert(out->end(), im.data(), im.data() + 3);
    }
}

// The smallest scale given to a splat which has none, as Maya needs scales above 0.
constexpr float kMinScale = 1e-6f;

// MFnGaussianSplats::create() rejects a quaternion shorter than this.
constexpr double kMinQuaternionLength2 = 1e-24;

#ifdef MAYA_HAS_GAUSSIAN_SPLATS_API

// Converts the coefficients of a splat from the SplatCloud layout, where each coefficient has its
// red, green and blue, to the one of MFnGaussianSplats: the base color (red, green, blue), then
// the other coefficients channel major: all the red, then all the green, then all the blue.
void toMayaCoefficients(const float* cloud, unsigned int coeffCount, float* maya)
{
    for (unsigned int c = 0; c < 3; ++c) {
        maya[c] = cloud[c];
        for (unsigned int k = 1; k < coeffCount; ++k) {
            maya[3 + c * (coeffCount - 1) + (k - 1)] = cloud[3 * k + c];
        }
    }
}

// The reverse of toMayaCoefficients.
void fromMayaCoefficients(const float* maya, unsigned int coeffCount, float* cloud)
{
    for (unsigned int c = 0; c < 3; ++c) {
        cloud[c] = maya[c];
        for (unsigned int k = 1; k < coeffCount; ++k) {
            cloud[3 * k + c] = maya[3 + c * (coeffCount - 1) + (k - 1)];
        }
    }
}

#endif

} // namespace

size_t fixSplatCloudForMaya(utils::SplatCloud* cloud)
{
    size_t       changed = 0;
    const size_t count = cloud->count();
    const size_t perSplat = 3 * size_t(cloud->shCoeffCount());
    for (size_t i = 0; i < count; ++i) {
        bool fixed = false;

        float& opacity = cloud->_opacities[i];
        if (!std::isfinite(opacity)) {
            opacity = 1.0f;
            fixed = true;
        } else if (opacity < 0.0f || opacity > 1.0f) {
            opacity = std::min(std::max(opacity, 0.0f), 1.0f);
            fixed = true;
        }

        for (size_t k = 0; k < 3; ++k) {
            float& scale = cloud->_scales[3 * i + k];
            if (!std::isfinite(scale)) {
                scale = 1.0f;
                fixed = true;
            } else if (!(scale > 0.0f)) {
                scale = std::max(std::fabs(scale), kMinScale);
                fixed = true;
            }
        }

        float*       q = &cloud->_rotations[4 * i];
        const double length2
            = double(q[0]) * q[0] + double(q[1]) * q[1] + double(q[2]) * q[2] + double(q[3]) * q[3];
        if (!std::isfinite(length2) || !(length2 > kMinQuaternionLength2)) {
            q[0] = 1.0f;
            q[1] = q[2] = q[3] = 0.0f;
            fixed = true;
        }

        for (size_t k = 0; k < perSplat; ++k) {
            float& coeff = cloud->_shCoeffs[perSplat * i + k];
            if (!std::isfinite(coeff)) {
                coeff = 0.0f;
                fixed = true;
            }
        }

        float* p = &cloud->_positions[3 * i];
        if (!std::isfinite(p[0]) || !std::isfinite(p[1]) || !std::isfinite(p[2])) {
            p[0] = p[1] = p[2] = 0.0f;
            opacity = 0.0f;
            fixed = true;
        }

        if (fixed) {
            ++changed;
        }
    }
    return changed;
}

bool readSplatCloudFromPrim(
    const PXR_NS::UsdVolParticleField3DGaussianSplat& splat,
    utils::SplatCloud*                                cloud,
    PXR_NS::UsdAttribute*                             radianceAttr)
{
    // The UsesFloat* methods pick the float or half attribute, whichever is authored. Values
    // are read as PXR_NS::VtValue and cast, so the half arrays are converted to float.
    const PXR_NS::UsdTimeCode time = PXR_NS::UsdTimeCode::Default();
    PXR_NS::UsdAttribute      attr;

    splat.UsesFloatPositions(&attr);
    const PXR_NS::VtVec3fArray positions = readArray<PXR_NS::VtVec3fArray>(attr, time);
    if (positions.empty()) {
        TF_WARN("%s: could not read the Gaussian splat positions.", splat.GetPath().GetText());
        return false;
    }
    const size_t count = positions.size();
    fill(positions, &cloud->_positions);

    splat.UsesFloatScales(&attr);
    PXR_NS::VtVec3fArray scales = readArray<PXR_NS::VtVec3fArray>(attr, time);
    if (!fitToParticleCount(attr, count, &scales)) {
        scales.assign(count, PXR_NS::GfVec3f(1.0f));
    }
    fill(scales, &cloud->_scales);

    // PXR_NS::VtValue has no half to float cast for quaternions, so convert them here.
    PXR_NS::VtQuatfArray orientations;
    if (splat.UsesFloatOrientations(&attr)) {
        orientations = readArray<PXR_NS::VtQuatfArray>(attr, time);
    } else {
        const PXR_NS::VtQuathArray halfOrientations = readArray<PXR_NS::VtQuathArray>(attr, time);
        orientations.assign(halfOrientations.cbegin(), halfOrientations.cend());
    }
    if (!fitToParticleCount(attr, count, &orientations)) {
        orientations.assign(count, PXR_NS::GfQuatf::GetIdentity());
    }
    fill(orientations, &cloud->_rotations);

    splat.UsesFloatOpacities(&attr);
    PXR_NS::VtFloatArray opacities = readArray<PXR_NS::VtFloatArray>(attr, time);
    if (!fitToParticleCount(attr, count, &opacities)) {
        opacities.assign(count, 1.0f);
    }
    cloud->_opacities.assign(opacities.cbegin(), opacities.cend());

    // The schema fallback for the degree is 3.
    int shDegree = 3;
    splat.GetRadianceSphericalHarmonicsDegreeAttr().Get(&shDegree, time);
    splat.UsesFloatRadianceCoefficients(radianceAttr);
    PXR_NS::VtVec3fArray coeffs = readArray<PXR_NS::VtVec3fArray>(*radianceAttr, time);
    if (shDegree < 0 || shDegree > 3) {
        TF_WARN(
            "%s: spherical harmonics degree %d is not supported; using the default color.",
            splat.GetPath().GetText(),
            shDegree);
        coeffs.clear();
    } else if (!fitToParticleCount(
                   *radianceAttr, count * utils::splatShCoeffCount(shDegree), &coeffs)) {
        coeffs.clear();
    }
    if (coeffs.empty()) {
        // The schema default is a DC signal of (0.5, 0.5, 0.5). The color is
        // 0.5 + C0 * coefficient, so that is a zero coefficient at degree 0.
        shDegree = 0;
        coeffs.assign(count, PXR_NS::GfVec3f(0.0f));
        *radianceAttr = PXR_NS::UsdAttribute();
    }
    cloud->_shDegree = shDegree;
    fill(coeffs, &cloud->_shCoeffs);
    return true;
}

#ifdef MAYA_HAS_GAUSSIAN_SPLATS_API

MObject
createSplatShape(const utils::SplatCloud& cloud, const MObject& parentTransform, MStatus* status)
{
    const unsigned int count = static_cast<unsigned int>(cloud.count());
    const unsigned int coeffCount = static_cast<unsigned int>(cloud.shCoeffCount());
    const unsigned int perSplat = 3 * coeffCount;

    MFloatPointArray  positions(count);
    MFloatArray       orientations(4 * count);
    MFloatVectorArray scales(count);
    MFloatArray       opacities(count);
    MFloatArray       harmonics(perSplat * count);
    for (unsigned int i = 0; i < count; ++i) {
        const float* p = &cloud._positions[3 * i];
        positions[i] = MFloatPoint(p[0], p[1], p[2]);

        // SplatCloud stores the rotations as (w, x, y, z), Maya as (x, y, z, w).
        const float* q = &cloud._rotations[4 * i];
        orientations[4 * i] = q[1];
        orientations[4 * i + 1] = q[2];
        orientations[4 * i + 2] = q[3];
        orientations[4 * i + 3] = q[0];

        const float* s = &cloud._scales[3 * i];
        scales[i] = MFloatVector(s[0], s[1], s[2]);
        opacities[i] = cloud._opacities[i];

        toMayaCoefficients(
            &cloud._shCoeffs[size_t(perSplat) * i], coeffCount, &harmonics[perSplat * i]);
    }

    MFnGaussianSplats fn;
    return fn.create(
        positions, orientations, scales, opacities, harmonics, parentTransform, status);
}

bool getSplatCloudFromShape(
    const MDagPath&            shapePath,
    utils::SplatCloud*         cloud,
    std::vector<unsigned int>* pointIndices,
    std::string*               errorMsg)
{
    *cloud = utils::SplatCloud();

    MStatus           status;
    MFnGaussianSplats fn(shapePath, &status);
    if (status != MS::kSuccess) {
        *errorMsg = "not a Gaussian splat shape";
        return false;
    }
    const unsigned int count = fn.numPoints(&status);
    if (status != MS::kSuccess) {
        *errorMsg = "could not count the Gaussian splats";
        return false;
    }
    if (count == 0) {
        return true;
    }

    MUintArray        indices;
    MFloatPointArray  positions;
    MFloatArray       orientations;
    MFloatVectorArray scales;
    MFloatArray       opacities;
    MFloatArray       harmonics;
    MFloatArray       baseColor;
    if (fn.getPointIndices(indices) != MS::kSuccess || fn.getPositions(positions) != MS::kSuccess) {
        *errorMsg = "could not read the Gaussian splat positions";
        return false;
    }
    if (fn.getOpacities(opacities) != MS::kSuccess) {
        *errorMsg = "could not read the Gaussian splat opacities";
        return false;
    }
    // A shape without orientations or scales gets the identity or a scale of 1.
    const bool hasOrientations = fn.getOrientations(orientations) == MS::kSuccess;
    const bool hasScales = fn.getScales(scales) == MS::kSuccess;
    const int  shDegree = fn.shDegree();
    const bool hasColor = fn.getSphericalHarmonics(harmonics) == MS::kSuccess
        && fn.getBaseColorCoefficients(baseColor) == MS::kSuccess;
    if (indices.length() != count || positions.length() != count || opacities.length() != count
        || (hasOrientations && orientations.length() != 4 * count)
        || (hasScales && scales.length() != count)) {
        *errorMsg = "the Gaussian splat arrays have inconsistent sizes";
        return false;
    }

    cloud->_shDegree = hasColor ? shDegree : 0;
    const unsigned int coeffCount = static_cast<unsigned int>(cloud->shCoeffCount());
    const unsigned int perSplat = 3 * coeffCount;
    if (hasColor && (harmonics.length() != perSplat * count || baseColor.length() != 3 * count)) {
        *errorMsg = "the Gaussian splat harmonics have an inconsistent size";
        return false;
    }

    cloud->_positions.reserve(3 * count);
    cloud->_rotations.reserve(4 * count);
    cloud->_scales.reserve(3 * count);
    cloud->_opacities.reserve(count);
    cloud->_shCoeffs.assign(static_cast<size_t>(perSplat) * count, 0.0f);
    for (unsigned int i = 0; i < count; ++i) {
        const MFloatPoint& p = positions[i];
        cloud->_positions.insert(cloud->_positions.end(), { p.x, p.y, p.z });

        // Maya stores the rotations as (x, y, z, w), SplatCloud as (w, x, y, z).
        if (hasOrientations) {
            const float* q = &orientations[4 * i];
            cloud->_rotations.insert(cloud->_rotations.end(), { q[3], q[0], q[1], q[2] });
        } else {
            cloud->_rotations.insert(cloud->_rotations.end(), { 1.0f, 0.0f, 0.0f, 0.0f });
        }

        if (hasScales) {
            const MFloatVector& s = scales[i];
            cloud->_scales.insert(cloud->_scales.end(), { s.x, s.y, s.z });
        } else {
            cloud->_scales.insert(cloud->_scales.end(), { 1.0f, 1.0f, 1.0f });
        }

        cloud->_opacities.push_back(opacities[i]);

        if (hasColor) {
            float* out = &cloud->_shCoeffs[static_cast<size_t>(perSplat) * i];
            fromMayaCoefficients(&harmonics[perSplat * i], coeffCount, out);
            // The base color of getSphericalHarmonics is clamped, this one is not.
            for (unsigned int c = 0; c < 3; ++c) {
                out[c] = baseColor[3 * i + c];
            }
        }
    }

    if (pointIndices) {
        pointIndices->assign(&indices[0], &indices[0] + count);
    }
    return true;
}

#endif

} // namespace MAYAUSD_NS_DEF
