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

#include "gaussianSplatData.h"

#include <mayaUsd/base/api.h>

#include <pxr/base/gf/quatf.h>
#include <pxr/base/gf/vec3f.h>
#include <pxr/usd/sdf/layer.h>
#include <pxr/usd/sdf/path.h>
#include <pxr/usd/usd/prim.h>

#include <maya/MObject.h>

#include <string>
#include <vector>

namespace MAYAUSD_NS_DEF {

/// The changes made in Maya to the splats of a gaussianSplatShape, found by comparing the splats
/// read with MFnGaussianSplats to the particles of the prim. The indices are the ones of the
/// shape's splats, which are the particle indices of the prim when the shape was created by the
/// reader: it does not sort or move the splats, and deleting splats does not renumber the others.
struct GaussianSplatShapeEdits
{
    /// Number of particles of the prim, which the splats of the shape are compared to.
    size_t numPoints = 0;
    /// The splats with a changed position, rotation, scale, opacity or color, sorted.
    std::vector<int> indices;
    /// The final values of the edited splats, one per index. Empty if the channel isn't edited.
    std::vector<PXR_NS::GfVec3f> positions;
    std::vector<PXR_NS::GfQuatf> orientations;
    std::vector<PXR_NS::GfVec3f> scales;
    std::vector<float>           opacities;
    /// The radiance coefficients, \p coefficientsPerParticle for each index.
    std::vector<PXR_NS::GfVec3f> coefficients;
    size_t                       coefficientsPerParticle = 1;
    /// The deleted splats, sorted.
    std::vector<int> deleted;

    bool empty() const { return indices.empty() && deleted.empty(); }
};

/// Returns the gaussianSplatShape: the node itself, or its first gaussianSplatShape child if it
/// is a transform. Returns a null object if there is none.
MObject findGaussianSplatShape(const MObject& node);

/// Reads the edits of a gaussianSplatShape, compared to the particles of \p prim. MFnGaussianSplats
/// gives the current values, not the edits, so a splat is edited if it differs from its particle,
/// and deleted if its point index is not listed, including the last ones: for a shape created by
/// the reader, the point indices are the particle indices. The particles are compared after the
/// values Maya does not accept were replaced as when the shape was created, so those are not
/// edits. Returns false, with the reason, if they cannot be read or if the splats cannot be the
/// particles of the prim: the shape has a splat past the last particle, or a different degree of
/// spherical harmonics.
bool readGaussianSplatShapeEdits(
    const MObject&           shape,
    const PXR_NS::UsdPrim&   prim,
    GaussianSplatShapeEdits* edits,
    std::string*             reason);

/// Returns true if the edits can be authored sparsely over the composed arrays of \p prim: the
/// arrays must have a value for each particle, and for each edited channel. Otherwise returns
/// false, with the reason, and the arrays must be written in full.
bool canAuthorGaussianSplatEditsSparsely(
    const GaussianSplatShapeEdits& edits,
    const PXR_NS::UsdPrim&         prim,
    std::string*                   reason);

/// Authors the edits as sparse array edits (VtArrayEdit) in \p layer at \p primSpecPath, over the
/// composed arrays of \p prim: the edited splats are written with their final positions,
/// orientations, scales, opacities and coefficients, then the deleted splats are erased from all
/// the per-particle arrays. An existing opinion in the layer is kept: the new edits are composed
/// over it.
void authorGaussianSplatShapeEdits(
    const GaussianSplatShapeEdits& edits,
    const PXR_NS::UsdPrim&         prim,
    const PXR_NS::SdfLayerHandle&  layer,
    const PXR_NS::SdfPath&         primSpecPath);

} // namespace MAYAUSD_NS_DEF

#endif
