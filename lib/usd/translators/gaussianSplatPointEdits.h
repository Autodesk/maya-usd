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
#ifndef MAYAUSD_TRANSLATORS_GAUSSIAN_SPLAT_POINT_EDITS_H
#define MAYAUSD_TRANSLATORS_GAUSSIAN_SPLAT_POINT_EDITS_H

/// \file

#include <mayaUsd/base/api.h>

#include <pxr/base/gf/vec3f.h>
#include <pxr/usd/sdf/layer.h>
#include <pxr/usd/sdf/path.h>
#include <pxr/usd/usd/prim.h>

#include <maya/MObject.h>

#include <vector>

namespace MAYAUSD_NS_DEF {

// Names of the Maya gaussianSplat node and attributes.
namespace GaussianSplatMayaNames {
constexpr const char* kNodeType = "gaussianSplat";
constexpr const char* kFileNameAttr = "fileName";
constexpr const char* kPresetAttr = "preset";
constexpr const char* kSourceUpAxisAttr = "sourceUpAxis";
constexpr const char* kFileUnitsAttr = "fileUnits";
constexpr const char* kInSplatAttr = "inSplat";
constexpr const char* kPointEditIndicesAttr = "pointEditIndices";
constexpr const char* kPointEditOffsetsAttr = "pointEditOffsets";
constexpr const char* kPointEditRotationsAttr = "pointEditRotations";
constexpr const char* kPointEditScalesAttr = "pointEditScales";
} // namespace GaussianSplatMayaNames

/// The point edits of a gaussianSplat node. They are relative to the splats the node loaded:
///     position    += offsets[i]
///     orientation  = quat(rotations[i]) * orientation   (axis * angle in radians)
///     scale       *= scales[i]                          (per axis)
/// for the splat at indices[i]. The other arrays can be shorter than the indices, the missing
/// entries leave the channel unchanged.
struct GaussianSplatPointEdits
{
    std::vector<int>             indices;
    std::vector<PXR_NS::GfVec3f> offsets;
    std::vector<PXR_NS::GfVec3f> rotations;
    std::vector<PXR_NS::GfVec3f> scales;
};

/// Returns the gaussianSplat shape: the node itself, or its first gaussianSplat child shape if
/// it is a transform. Returns a null object if there is none.
MObject findGaussianSplatShape(const MObject& node);

/// Reads the point edits of a gaussianSplat shape. Returns false if a plug cannot be read.
bool readGaussianSplatPointEdits(const MObject& shape, GaussianSplatPointEdits* edits);

/// Authors the point edits as sparse array edits (VtArrayEdit) on the positions, orientations
/// and scales of the splat prim, in \p layer at \p primSpecPath. The edits write the final
/// values, computed from the composed values of \p prim, which must be the values the node
/// loaded. An existing opinion in the layer is kept: the new edits are composed over it.
///
/// Nothing is authored for a channel without edits, so an existing opinion is left alone.
void authorGaussianSplatPointEdits(
    const GaussianSplatPointEdits& edits,
    const PXR_NS::UsdPrim&         prim,
    const PXR_NS::SdfLayerHandle&  layer,
    const PXR_NS::SdfPath&         primSpecPath);

} // namespace MAYAUSD_NS_DEF

#endif
