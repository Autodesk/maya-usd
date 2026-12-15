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

#include <mayaUsd/fileio/utils/gaussianSplatPly.h>

#include <pxr/usd/usd/attribute.h>
#include <pxr/usd/usdVol/particleField3DGaussianSplat.h>

#include <maya/MDagPath.h>
#include <maya/MObject.h>
#include <maya/MStatus.h>

#include <cstddef>
#include <string>
#include <vector>

namespace MAYAUSD_NS_DEF {

// Names of the Maya Gaussian splat shape and its input attribute.
namespace GaussianSplatMayaNames {
constexpr const char* kShapeNodeType = "gaussianSplatShape";
constexpr const char* kInSplatAttr = "inSplat";
} // namespace GaussianSplatMayaNames

/// Reads the particles of a Gaussian splat prim, at the default time. The positions define the
/// particle count. The other attributes are optional and fall back to the schema defaults when
/// they are missing or too short. \p radianceAttr receives the radiance coefficients attribute,
/// which is invalid if the cloud uses the default color. Returns false if there are no positions.
bool readSplatCloudFromPrim(
    const PXR_NS::UsdVolParticleField3DGaussianSplat& splat,
    utils::SplatCloud*                                cloud,
    PXR_NS::UsdAttribute*                             radianceAttr);

/// Replaces the values MFnGaussianSplats::create() rejects, so that one bad value does not fail the
/// whole prim. The splat count and order are kept, so the splat k is still the particle k:
///  - an opacity that is not finite becomes 1, and one outside [0, 1] is clamped.
///  - a scale that is not finite becomes 1, a negative one its absolute value, and a zero one a
///    tiny positive value.
///  - a rotation that is not finite or has no length becomes the identity.
///  - a spherical harmonics coefficient that is not finite becomes 0.
///  - a position that is not finite becomes the origin and the splat is made transparent.
/// Returns the number of splats that were changed.
size_t fixSplatCloudForMaya(utils::SplatCloud* cloud);

#ifdef MAYA_HAS_GAUSSIAN_SPLATS_API

/// Creates a gaussianSplatShape which stores the splats of \p cloud, with MFnGaussianSplats. The
/// splat k of the cloud is the point index k of the shape. The cloud must be valid and have
/// values accepted by MFnGaussianSplats::create(), see fixSplatCloudForMaya(). The shape is
/// parented under \p parentTransform. Returns a null object on failure.
///
/// MFnGaussianSplats::create() is not undoable. The caller must register the shape so that it is
/// deleted when the import is undone, and not use an undo item to create it.
MObject
createSplatShape(const utils::SplatCloud& cloud, const MObject& parentTransform, MStatus* status);

/// Reads the splats of a gaussianSplatShape, so with their point edits, with MFnGaussianSplats.
/// The deleted splats are skipped. \p pointIndices, if not null, receives the point index of each
/// splat of the cloud. The base color is the exact one, not clamped to the display range. Returns
/// false, with an error message, on failure.
///
/// Translators must only use the MFn APIs: setAttr, getSetAttrCmds and the text form of the data
/// are not allowed, they are slow and not a supported way to access the data. MFnGaussianSplats
/// has no total splat count, deleted splats are not counted by numPoints().
bool getSplatCloudFromShape(
    const MDagPath&            shapePath,
    utils::SplatCloud*         cloud,
    std::vector<unsigned int>* pointIndices,
    std::string*               errorMsg);

#endif

} // namespace MAYAUSD_NS_DEF

#endif
