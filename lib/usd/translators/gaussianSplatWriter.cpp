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
#include "gaussianSplatWriter.h"

#include "gaussianSplatData.h"

#include <mayaUsd/fileio/primWriterRegistry.h>
#include <mayaUsd/fileio/utils/gaussianSplatPly.h>
#include <mayaUsd/fileio/utils/writeUtil.h>

#include <pxr/base/gf/quatf.h>
#include <pxr/base/gf/vec3f.h>
#include <pxr/base/tf/diagnostic.h>
#include <pxr/base/vt/array.h>
#include <pxr/usd/usdVol/particleField3DGaussianSplat.h>

#include <maya/MDagPath.h>
#include <maya/MFnDependencyNode.h>
#include <maya/MObject.h>

#include <algorithm>
#include <limits>
#include <string>

namespace MAYAUSD_NS_DEF {

namespace registration {
PXR_NAMESPACE_USING_DIRECTIVE
PXRUSDMAYA_REGISTER_CUSTOM_WRITER(gaussianSplatShape, GaussianSplatWriter);
} // namespace registration

/* static */
PXR_NS::UsdMayaPrimWriter::ContextSupport GaussianSplatWriter::CanExport(
    const PXR_NS::UsdMayaJobExportArgs& /*exportArgs*/,
    const MObject& /*exportObj*/)
{
    return ContextSupport::Supported;
}

GaussianSplatWriter::GaussianSplatWriter(
    const MFnDependencyNode&        depNodeFn,
    const PXR_NS::SdfPath&          usdPath,
    PXR_NS::UsdMayaWriteJobContext& jobCtx)
    : PXR_NS::UsdMayaPrimWriter(depNodeFn, usdPath, jobCtx)
{
    if (!TF_VERIFY(GetDagPath().isValid())) {
        return;
    }

    PXR_NS::UsdVolParticleField3DGaussianSplat primSchema
        = PXR_NS::UsdVolParticleField3DGaussianSplat::Define(GetUsdStage(), GetUsdPath());
    if (!TF_VERIFY(
            primSchema,
            "Could not define UsdVolParticleField3DGaussianSplat at path <%s>\n",
            GetUsdPath().GetText())) {
        return;
    }

    _usdPrim = primSchema.GetPrim();
    TF_VERIFY(
        _usdPrim,
        "Could not get UsdPrim for UsdVolParticleField3DGaussianSplat at path <%s>\n",
        primSchema.GetPath().GetText());
}

/* virtual */
void GaussianSplatWriter::Write(const PXR_NS::UsdTimeCode& usdTime)
{
    PXR_NS::UsdMayaPrimWriter::Write(usdTime);

    // The splats are not animated, so they are only written at the default time, which the
    // write job always visits first.
    if (!usdTime.IsDefault()) {
        return;
    }

    utils::SplatCloud cloud;
    std::string       errorMsg;
    if (!getSplatCloudFromShape(GetDagPath(), &cloud, nullptr, &errorMsg)) {
        TF_RUNTIME_ERROR(
            "%s: could not read the Gaussian splats, only the prim is exported: %s.",
            GetDagPath().fullPathName().asChar(),
            errorMsg.c_str());
        return;
    }
    const size_t count = cloud.count();
    if (count == 0) {
        return;
    }

    PXR_NS::UsdVolParticleField3DGaussianSplat splat(_usdPrim);

    // The extent is the bounds of the splats, each grown by 3 standard deviations: 3 times its
    // largest scale. It is computed in Maya units, like the arrays, and scaled with them below.
    PXR_NS::GfVec3f boundsMin(std::numeric_limits<float>::max());
    PXR_NS::GfVec3f boundsMax(std::numeric_limits<float>::lowest());
    for (size_t i = 0; i < count; ++i) {
        const float* p = &cloud._positions[3 * i];
        const float* s = &cloud._scales[3 * i];
        const float  radius = 3.0f * std::max({ s[0], s[1], s[2] });
        for (size_t k = 0; k < 3; ++k) {
            boundsMin[k] = std::min(boundsMin[k], p[k] - radius);
            boundsMax[k] = std::max(boundsMax[k], p[k] + radius);
        }
    }
    PXR_NS::VtVec3fArray extent(2);
    extent[0] = boundsMin;
    extent[1] = boundsMax;

    PXR_NS::VtVec3fArray positions(count);
    PXR_NS::VtVec3fArray scales(count);
    PXR_NS::VtQuatfArray orientations(count);
    PXR_NS::VtFloatArray opacities(cloud._opacities.begin(), cloud._opacities.end());
    for (size_t i = 0; i < count; ++i) {
        positions[i] = PXR_NS::GfVec3f(&cloud._positions[3 * i]);
        scales[i] = PXR_NS::GfVec3f(&cloud._scales[3 * i]);
        // SplatCloud stores the rotations as (w, x, y, z).
        const float* q = &cloud._rotations[4 * i];
        orientations[i] = PXR_NS::GfQuatf(q[0], q[1], q[2], q[3]);
    }
    const size_t         coeffCount = size_t(cloud.shCoeffCount()) * count;
    PXR_NS::VtVec3fArray coefficients(coeffCount);
    for (size_t i = 0; i < coeffCount; ++i) {
        coefficients[i] = PXR_NS::GfVec3f(&cloud._shCoeffs[3 * i]);
    }

    // The positions, scales and extent are distances: they are converted to the USD units.
    PXR_NS::UsdMayaWriteUtil::SetScaledAttribute(
        splat.CreatePositionsAttr(),
        &positions,
        _metersPerUnitScalingFactor,
        usdTime,
        _GetSparseValueWriter());
    PXR_NS::UsdMayaWriteUtil::SetScaledAttribute(
        splat.CreateScalesAttr(),
        &scales,
        _metersPerUnitScalingFactor,
        usdTime,
        _GetSparseValueWriter());
    PXR_NS::UsdMayaWriteUtil::SetAttribute(
        splat.CreateOrientationsAttr(), &orientations, usdTime, _GetSparseValueWriter());
    PXR_NS::UsdMayaWriteUtil::SetAttribute(
        splat.CreateOpacitiesAttr(), &opacities, usdTime, _GetSparseValueWriter());
    PXR_NS::UsdMayaWriteUtil::SetAttribute(
        splat.CreateRadianceSphericalHarmonicsDegreeAttr(),
        cloud._shDegree,
        usdTime,
        _GetSparseValueWriter());
    PXR_NS::UsdMayaWriteUtil::SetAttribute(
        splat.CreateRadianceSphericalHarmonicsCoefficientsAttr(),
        &coefficients,
        usdTime,
        _GetSparseValueWriter());
    PXR_NS::UsdMayaWriteUtil::SetScaledAttribute(
        splat.CreateExtentAttr(),
        &extent,
        _metersPerUnitScalingFactor,
        usdTime,
        _GetSparseValueWriter());
}

} // namespace MAYAUSD_NS_DEF
