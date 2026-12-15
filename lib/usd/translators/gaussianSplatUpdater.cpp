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
#include "gaussianSplatUpdater.h"

#include "gaussianSplatPointEdits.h"

#include <mayaUsd/fileio/primUpdaterContext.h>
#include <mayaUsd/fileio/primUpdaterRegistry.h>

#include <pxr/base/gf/math.h>
#include <pxr/base/tf/diagnostic.h>
#include <pxr/base/vt/value.h>
#include <pxr/usd/sdf/attributeSpec.h>
#include <pxr/usd/usd/attribute.h>
#include <pxr/usd/usd/prim.h>
#include <pxr/usd/usd/timeCode.h>
#include <pxr/usd/usd/variantSets.h>
#include <pxr/usd/usdGeom/metrics.h>
#include <pxr/usd/usdVol/particleField3DGaussianSplat.h>

#include <maya/MFnDependencyNode.h>
#include <maya/MObject.h>
#include <maya/MPlug.h>

#include <string>

namespace MAYAUSD_NS_DEF {

namespace registration {
PXR_NAMESPACE_USING_DIRECTIVE
PXRUSDMAYA_REGISTER_UPDATER(
    UsdVolParticleField3DGaussianSplat,
    gaussianSplatShape,
    GaussianSplatUpdater,
    UsdMayaPrimUpdater::Supports::All);
} // namespace registration

namespace {

// Gives the per-particle arrays of the exported prim the composed values of the destination prim,
// so that the merge sees them unchanged and leaves the destination's opinions alone. The splat
// edits are then authored over them. The extent is kept only if the splats are unchanged.
void keepDestinationArrays(
    const PXR_NS::SdfLayerHandle& srcLayer,
    const PXR_NS::SdfPath&        srcPath,
    const PXR_NS::UsdPrim&        dstPrim,
    bool                          keepExtent)
{
    const PXR_NS::UsdVolParticleField3DGaussianSplat splat(dstPrim);
    std::vector<PXR_NS::UsdAttribute>                attrs = {
        splat.GetPositionsAttr(),
        splat.GetPositionshAttr(),
        splat.GetOrientationsAttr(),
        splat.GetOrientationshAttr(),
        splat.GetScalesAttr(),
        splat.GetScaleshAttr(),
        splat.GetOpacitiesAttr(),
        splat.GetOpacitieshAttr(),
        splat.GetRadianceSphericalHarmonicsCoefficientsAttr(),
        splat.GetRadianceSphericalHarmonicsCoefficientshAttr(),
        splat.GetRadianceSphericalHarmonicsDegreeAttr(),
    };
    if (keepExtent) {
        attrs.push_back(splat.GetExtentAttr());
    }
    for (const PXR_NS::UsdAttribute& dstAttr : attrs) {
        const PXR_NS::SdfAttributeSpecHandle srcSpec
            = srcLayer->GetAttributeAtPath(srcPath.AppendProperty(dstAttr.GetName()));
        if (!srcSpec) {
            continue;
        }
        PXR_NS::VtValue value;
        if (dstAttr.Get(&value, PXR_NS::UsdTimeCode::Default())) {
            srcSpec->SetDefaultValue(value);
        } else {
            srcSpec->ClearDefaultValue();
        }
    }
}

// True if the prim or an ancestor has a variant selection. The merge then writes into the
// selected variants, so the sparse edits would have to be authored there too.
bool isUnderVariantSelection(PXR_NS::UsdPrim prim)
{
    for (; prim && !prim.IsPseudoRoot(); prim = prim.GetParent()) {
        PXR_NS::UsdVariantSets variantSets = prim.GetVariantSets();
        for (const std::string& name : variantSets.GetNames()) {
            if (!variantSets.GetVariantSelection(name).empty()) {
                return true;
            }
        }
    }
    return false;
}

} // namespace

GaussianSplatUpdater::GaussianSplatUpdater(
    const PXR_NS::UsdMayaPrimUpdaterContext& context,
    const MFnDependencyNode&                 depNodeFn,
    const Ufe::Path&                         path)
    : PXR_NS::UsdMayaPrimUpdater(context, depNodeFn, path)
{
}

GaussianSplatUpdater::PushCopySpecs GaussianSplatUpdater::pushCopySpecs(
    PXR_NS::UsdStageRefPtr srcStage,
    PXR_NS::SdfLayerRefPtr srcLayer,
    const PXR_NS::SdfPath& srcSdfPath,
    PXR_NS::UsdStageRefPtr dstStage,
    PXR_NS::SdfLayerRefPtr dstLayer,
    const PXR_NS::SdfPath& dstSdfPath)
{
    // The Maya object is the transform or the shape, depending on how the export mapped them.
    const MObject         shape = findGaussianSplatShape(getMayaObject());
    const PXR_NS::UsdPrim dstPrim = dstStage->GetPrimAtPath(dstSdfPath.StripAllVariantSelections());

    // The edits are sparse when the splats of the shape are the particles of the prim, which is
    // not known for a shape fed by a creator node. Otherwise the arrays the writer exported are
    // merged in full.
    GaussianSplatShapeEdits edits;
    bool                    sparse = false;
    if (!shape.isNull() && dstPrim && !getContext()->GetArgs()._copyOperation) {
        MStatus                 status;
        const MFnDependencyNode depFn(shape, &status);
        const MPlug             inSplatPlug
            = depFn.findPlug(GaussianSplatMayaNames::kInSplatAttr, true, &status);
        std::string reason;
        if (status != MS::kSuccess || inSplatPlug.isDestination()) {
            reason = "its splats are loaded by a node, which may reorder them";
        } else if (!getContext()->GetArgs()._ignoreVariants && isUnderVariantSelection(dstPrim)) {
            reason = "the prim is in a variant";
        } else if (!PXR_NS::GfIsClose(
                       PXR_NS::UsdGeomGetStageMetersPerUnit(srcStage),
                       PXR_NS::UsdGeomLinearUnits::centimeters,
                       1e-9)) {
            // The writer scales the exported arrays to the stage units, the edits are in Maya
            // units (centimeters).
            reason = "the stage units are not centimeters";
        } else if (readGaussianSplatShapeEdits(shape, dstPrim, &edits, &reason)) {
            sparse = canAuthorGaussianSplatEditsSparsely(edits, dstPrim, &reason);
        }
        if (!sparse) {
            TF_STATUS(
                "%s: %s; the splats are merged in full.", depFn.name().asChar(), reason.c_str());
        }
    }
    if (sparse) {
        keepDestinationArrays(srcLayer, srcSdfPath, dstPrim, edits.empty());
    }

    const PushCopySpecs result = PXR_NS::UsdMayaPrimUpdater::pushCopySpecs(
        srcStage, srcLayer, srcSdfPath, dstStage, dstLayer, dstSdfPath);
    if (result != PushCopySpecs::Failed && sparse) {
        authorGaussianSplatShapeEdits(edits, dstPrim, dstLayer, dstSdfPath);
    }
    return result;
}

} // namespace MAYAUSD_NS_DEF
