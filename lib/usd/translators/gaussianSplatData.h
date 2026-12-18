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
#ifndef MAYAUSD_TRANSLATORS_GAUSSIAN_SPLAT_DATA_H
#define MAYAUSD_TRANSLATORS_GAUSSIAN_SPLAT_DATA_H

/// \file
///
/// Converts the splats between the arrays of a UsdVolParticleField3DGaussianSplat prim and the
/// arrays of MFnGaussianSplats, one attribute at a time, so that only one attribute is held in
/// both forms at once.
///
/// Translators must only use the MFn APIs: setAttr, getSetAttrCmds and the text form of the data
/// are not allowed, they are slow and not a supported way to access the data. MFnGaussianSplats
/// has no total splat count, deleted splats are not counted by numPoints().

#include <mayaUsd/base/api.h>

#include <pxr/base/gf/quatf.h>
#include <pxr/base/gf/vec3f.h>
#include <pxr/base/vt/types.h>
#include <pxr/usd/usd/attribute.h>
#include <pxr/usd/usdVol/particleField3DGaussianSplat.h>

#include <maya/MFloatArray.h>
#include <maya/MFloatPointArray.h>
#include <maya/MFloatVectorArray.h>
#include <maya/MFnGaussianSplats.h>

#include <string>
#include <vector>

namespace MAYAUSD_NS_DEF {

// Names of the Maya Gaussian splat shape and its input attribute.
namespace GaussianSplatMayaNames {
constexpr const char* kShapeNodeType = "gaussianSplatShape";
constexpr const char* kInSplatAttr = "inSplat";
} // namespace GaussianSplatMayaNames

/// \name Prim to Maya
///
/// Each function reads one attribute of the prim, at the default time, into the array that
/// MFnGaussianSplats::create() takes. The float or half attribute is read, whichever is authored.
/// An attribute that is missing or too short falls back to the schema default, and a longer one is
/// truncated. The values MFnGaussianSplats::create() rejects are replaced, so that one bad value
/// does not fail the whole prim, and the splat k is still the particle k. Each function sets the
/// entries of \p fixedSplats, of size \p count, for the splats whose values it replaced.
/// \{

/// Reads the positions, which define the splat count. A position that is not finite becomes the
/// origin and its index is added to \p hiddenSplats, sorted, so that readSplatOpacities() makes
/// the splat transparent. Resizes \p fixedSplats to the count. Returns false if there are no
/// positions.
bool readSplatPositions(
    const PXR_NS::UsdVolParticleField3DGaussianSplat& splat,
    MFloatPointArray*                                 positions,
    std::vector<bool>*                                fixedSplats,
    std::vector<unsigned int>*                        hiddenSplats);

/// Reads the orientations as (x, y, z, w), 4 floats for each splat. The default is the identity.
void readSplatOrientations(
    const PXR_NS::UsdVolParticleField3DGaussianSplat& splat,
    unsigned int                                      count,
    MFloatArray*                                      orientations,
    std::vector<bool>*                                fixedSplats);

/// Reads the scales. The default is 1.
void readSplatScales(
    const PXR_NS::UsdVolParticleField3DGaussianSplat& splat,
    unsigned int                                      count,
    MFloatVectorArray*                                scales,
    std::vector<bool>*                                fixedSplats);

/// Reads the opacities. The default is 1. The splats of \p hiddenSplats get an opacity of 0.
void readSplatOpacities(
    const PXR_NS::UsdVolParticleField3DGaussianSplat& splat,
    unsigned int                                      count,
    const std::vector<unsigned int>&                  hiddenSplats,
    MFloatArray*                                      opacities,
    std::vector<bool>*                                fixedSplats);

/// Reads the radiance coefficients in the layout of MFnGaussianSplats: for each splat, the base
/// color (red, green, blue), then the other coefficients channel major: all the red, then all the
/// green, then all the blue. Returns the degree of the spherical harmonics. \p radianceAttr
/// receives the radiance coefficients attribute, which is invalid if the default color is used:
/// a zero coefficient at degree 0.
int readSplatHarmonics(
    const PXR_NS::UsdVolParticleField3DGaussianSplat& splat,
    unsigned int                                      count,
    MFloatArray*                                      harmonics,
    PXR_NS::UsdAttribute*                             radianceAttr,
    std::vector<bool>*                                fixedSplats);

/// \}

/// \name Shape arrays
///
/// Each function reads one array of a gaussianSplatShape with MFnGaussianSplats, so with the
/// point edits and without the deleted splats, and checks that it has \p count splats. Returns
/// false, with an error message, on failure.
/// \{

bool getShapePositions(
    const MFnGaussianSplats& fn,
    unsigned int             count,
    MFloatPointArray*        positions,
    std::string*             errorMsg);

/// A shape without orientations gets the identity.
bool getShapeOrientations(
    const MFnGaussianSplats& fn,
    unsigned int             count,
    MFloatArray*             orientations,
    std::string*             errorMsg);

/// A shape without scales gets a scale of 1.
bool getShapeScales(
    const MFnGaussianSplats& fn,
    unsigned int             count,
    MFloatVectorArray*       scales,
    std::string*             errorMsg);

bool getShapeOpacities(
    const MFnGaussianSplats& fn,
    unsigned int             count,
    MFloatArray*             opacities,
    std::string*             errorMsg);

/// Reads the spherical harmonics, in the layout of MFnGaussianSplats, and the base color, which
/// is the exact one: the one of the harmonics is clamped to the display range. A shape without
/// color gets degree 0 and zero coefficients.
bool getShapeHarmonics(
    const MFnGaussianSplats& fn,
    unsigned int             count,
    int*                     shDegree,
    MFloatArray*             harmonics,
    MFloatArray*             baseColor,
    std::string*             errorMsg);

/// \}

/// \name Maya to USD
/// \{

void toUsdPositions(const MFloatPointArray& positions, PXR_NS::VtVec3fArray* out);
void toUsdOrientations(const MFloatArray& orientations, PXR_NS::VtQuatfArray* out);
void toUsdScales(const MFloatVectorArray& scales, PXR_NS::VtVec3fArray* out);
void toUsdOpacities(const MFloatArray& opacities, PXR_NS::VtFloatArray* out);

/// Converts the coefficients from the layout of MFnGaussianSplats, see readSplatHarmonics(), to
/// one GfVec3f per coefficient. The base color of each splat is taken from \p baseColor.
void toUsdCoefficients(
    const MFloatArray&    harmonics,
    const MFloatArray&    baseColor,
    unsigned int          coeffCount,
    PXR_NS::VtVec3fArray* out);

/// Reads the next quaternion, (x, y, z, w), and advances \p it by 4.
void takeQuaternion(MFloatArray::ConstIterator& it, float q[4]);

/// Converts a quaternion stored as (x, y, z, w).
PXR_NS::GfQuatf toUsdQuaternion(const float q[4]);

/// Reads the next 3 values, and advances \p it by 3.
PXR_NS::GfVec3f takeVec3(MFloatArray::ConstIterator& it);

/// Reads the coefficients of one splat in the layout of MFnGaussianSplats, see
/// readSplatHarmonics(), and advances \p harmonics by 3 * \p coeffCount. Writes them to
/// \p splat[0] to \p splat[coeffCount - 1], one GfVec3f per coefficient.
template <typename VEC3_ITERATOR>
void takeSplatCoefficients(
    MFloatArray::ConstIterator& harmonics,
    unsigned int                coeffCount,
    VEC3_ITERATOR               splat)
{
    for (unsigned int c = 0; c < 3; ++c) {
        splat[0][c] = *harmonics;
        ++harmonics;
    }
    for (unsigned int c = 0; c < 3; ++c) {
        for (unsigned int k = 1; k < coeffCount; ++k) {
            splat[k][c] = *harmonics;
            ++harmonics;
        }
    }
}

/// \}

} // namespace MAYAUSD_NS_DEF

#endif
