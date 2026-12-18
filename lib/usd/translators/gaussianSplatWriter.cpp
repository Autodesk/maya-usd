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

#include <pxr/base/gf/vec3f.h>
#include <pxr/base/tf/diagnostic.h>
#include <pxr/base/vt/array.h>
#include <pxr/base/vt/types.h>
#include <pxr/usd/usd/timeCode.h>
#include <pxr/usd/usdVol/particleField3DGaussianSplat.h>

#include <maya/MDagPath.h>
#include <maya/MFloatArray.h>
#include <maya/MFloatPoint.h>
#include <maya/MFloatPointArray.h>
#include <maya/MFloatVector.h>
#include <maya/MFloatVectorArray.h>
#include <maya/MFnDependencyNode.h>
#include <maya/MFnGaussianSplats.h>
#include <maya/MObject.h>

#include <algorithm>
#include <limits>
#include <string>

namespace MAYAUSD_NS_DEF {

namespace registration {
PXR_NAMESPACE_USING_DIRECTIVE
PXRUSDMAYA_REGISTER_CUSTOM_WRITER(gaussianSplatShape, GaussianSplatWriter);
} // namespace registration

namespace {

using PXR_NS::FlexibleSparseValueWriter;
using PXR_NS::UsdMayaWriteUtil;
using PXR_NS::UsdTimeCode;
using PXR_NS::UsdVolParticleField3DGaussianSplat;
using PXR_NS::VtFloatArray;
using PXR_NS::VtQuatfArray;
using PXR_NS::VtVec3fArray;

// The extent is the bounds of the splats, each grown by 3 standard deviations: 3 times its
// largest scale. It is computed from the USD positions and scales, so it is in the USD units.
VtVec3fArray computeExtent(const VtVec3fArray& positions, const VtVec3fArray& scales)
{
    PXR_NS::GfVec3f boundsMin(std::numeric_limits<float>::max());
    PXR_NS::GfVec3f boundsMax(std::numeric_limits<float>::lowest());
    for (size_t i = 0; i < positions.size(); ++i) {
        const PXR_NS::GfVec3f& point = positions[i];
        const PXR_NS::GfVec3f& scale = scales[i];
        const float            radius = 3.0f * std::max({ scale[0], scale[1], scale[2] });
        for (size_t k = 0; k < 3; ++k) {
            boundsMin[k] = std::min(boundsMin[k], point[k] - radius);
            boundsMax[k] = std::max(boundsMax[k], point[k] + radius);
        }
    }
    VtVec3fArray extent(2);
    extent[0] = boundsMin;
    extent[1] = boundsMax;
    return extent;
}

// The positions are distances: they are converted to the USD units.
bool writePositions(
    const MFnGaussianSplats&                  fn,
    unsigned int                              count,
    const UsdVolParticleField3DGaussianSplat& splat,
    double                                    metersPerUnit,
    FlexibleSparseValueWriter*                valueWriter,
    std::string*                              errorMsg)
{
    MFloatPointArray mayaPositions;
    if (!getShapePositions(fn, count, &mayaPositions, errorMsg)) {
        return false;
    }
    VtVec3fArray positions;
    toUsdPositions(mayaPositions, &positions);
    UsdMayaWriteUtil::SetScaledAttribute(
        splat.CreatePositionsAttr(),
        &positions,
        metersPerUnit,
        UsdTimeCode::Default(),
        valueWriter);
    return true;
}

// The scales are distances: they are converted to the USD units.
bool writeScales(
    const MFnGaussianSplats&                  fn,
    unsigned int                              count,
    const UsdVolParticleField3DGaussianSplat& splat,
    double                                    metersPerUnit,
    FlexibleSparseValueWriter*                valueWriter,
    std::string*                              errorMsg)
{
    MFloatVectorArray mayaScales;
    if (!getShapeScales(fn, count, &mayaScales, errorMsg)) {
        return false;
    }
    VtVec3fArray scales;
    toUsdScales(mayaScales, &scales);
    UsdMayaWriteUtil::SetScaledAttribute(
        splat.CreateScalesAttr(), &scales, metersPerUnit, UsdTimeCode::Default(), valueWriter);
    return true;
}

// The extent is computed from the positions and scales already written to the splat, so they
// must be written first.
bool writeExtent(
    const UsdVolParticleField3DGaussianSplat& splat,
    FlexibleSparseValueWriter*                valueWriter,
    std::string*                              errorMsg)
{
    VtVec3fArray positions;
    VtVec3fArray scales;
    if (!splat.GetPositionsAttr().Get(&positions, UsdTimeCode::Default())
        || !splat.GetScalesAttr().Get(&scales, UsdTimeCode::Default())
        || positions.size() != scales.size()) {
        *errorMsg = "could not read back the positions and scales to compute the extent";
        return false;
    }
    VtVec3fArray extent = computeExtent(positions, scales);
    UsdMayaWriteUtil::SetAttribute(
        splat.CreateExtentAttr(), &extent, UsdTimeCode::Default(), valueWriter);
    return true;
}

bool writeOrientations(
    const MFnGaussianSplats&                  fn,
    unsigned int                              count,
    const UsdVolParticleField3DGaussianSplat& splat,
    FlexibleSparseValueWriter*                valueWriter,
    std::string*                              errorMsg)
{
    MFloatArray orientations;
    if (!getShapeOrientations(fn, count, &orientations, errorMsg)) {
        return false;
    }
    VtQuatfArray usdOrientations;
    toUsdOrientations(orientations, &usdOrientations);
    UsdMayaWriteUtil::SetAttribute(
        splat.CreateOrientationsAttr(), &usdOrientations, UsdTimeCode::Default(), valueWriter);
    return true;
}

bool writeOpacities(
    const MFnGaussianSplats&                  fn,
    unsigned int                              count,
    const UsdVolParticleField3DGaussianSplat& splat,
    FlexibleSparseValueWriter*                valueWriter,
    std::string*                              errorMsg)
{
    MFloatArray opacities;
    if (!getShapeOpacities(fn, count, &opacities, errorMsg)) {
        return false;
    }
    VtFloatArray usdOpacities;
    toUsdOpacities(opacities, &usdOpacities);
    UsdMayaWriteUtil::SetAttribute(
        splat.CreateOpacitiesAttr(), &usdOpacities, UsdTimeCode::Default(), valueWriter);
    return true;
}

bool writeHarmonics(
    const MFnGaussianSplats&                  fn,
    unsigned int                              count,
    const UsdVolParticleField3DGaussianSplat& splat,
    FlexibleSparseValueWriter*                valueWriter,
    std::string*                              errorMsg)
{
    int         shDegree = 0;
    MFloatArray harmonics;
    MFloatArray baseColor;
    if (!getShapeHarmonics(fn, count, &shDegree, &harmonics, &baseColor, errorMsg)) {
        return false;
    }
    VtVec3fArray coefficients;
    toUsdCoefficients(
        harmonics,
        baseColor,
        static_cast<unsigned int>(utils::splatShCoeffCount(shDegree)),
        &coefficients);
    UsdMayaWriteUtil::SetAttribute(
        splat.CreateRadianceSphericalHarmonicsDegreeAttr(),
        shDegree,
        UsdTimeCode::Default(),
        valueWriter);
    UsdMayaWriteUtil::SetAttribute(
        splat.CreateRadianceSphericalHarmonicsCoefficientsAttr(),
        &coefficients,
        UsdTimeCode::Default(),
        valueWriter);
    return true;
}

// Writes the splats of the shape, one attribute at a time, so that only one attribute is held
// in both the Maya and the USD form at once.
bool writeSplats(
    const MDagPath&                           shapePath,
    const UsdVolParticleField3DGaussianSplat& splat,
    double                                    metersPerUnit,
    FlexibleSparseValueWriter*                valueWriter,
    std::string*                              errorMsg)
{
    MStatus                 status;
    const MFnGaussianSplats fn(shapePath, &status);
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
    return writePositions(fn, count, splat, metersPerUnit, valueWriter, errorMsg)
        && writeScales(fn, count, splat, metersPerUnit, valueWriter, errorMsg)
        && writeExtent(splat, valueWriter, errorMsg)
        && writeOrientations(fn, count, splat, valueWriter, errorMsg)
        && writeOpacities(fn, count, splat, valueWriter, errorMsg)
        && writeHarmonics(fn, count, splat, valueWriter, errorMsg);
}

} // namespace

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

    std::string errorMsg;
    if (!writeSplats(
            GetDagPath(),
            PXR_NS::UsdVolParticleField3DGaussianSplat(_usdPrim),
            _metersPerUnitScalingFactor,
            _GetSparseValueWriter(),
            &errorMsg)) {
        TF_RUNTIME_ERROR(
            "%s: could not read the Gaussian splats, the remaining attributes are not exported: "
            "%s.",
            GetDagPath().fullPathName().asChar(),
            errorMsg.c_str());
    }
}

} // namespace MAYAUSD_NS_DEF
