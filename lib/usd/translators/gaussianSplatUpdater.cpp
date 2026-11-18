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

#include <pxr/base/tf/diagnostic.h>
#include <pxr/usd/usd/prim.h>
#include <pxr/usd/usdVol/particleField3DGaussianSplat.h>

#include <maya/MFnDependencyNode.h>
#include <maya/MObject.h>
#include <maya/MPlug.h>

namespace MAYAUSD_NS_DEF {

namespace registration {
PXR_NAMESPACE_USING_DIRECTIVE
PXRUSDMAYA_REGISTER_UPDATER(
    UsdVolParticleField3DGaussianSplat,
    gaussianSplat,
    GaussianSplatUpdater,
    UsdMayaPrimUpdater::Supports::All);
} // namespace registration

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
    const PushCopySpecs result = PXR_NS::UsdMayaPrimUpdater::pushCopySpecs(
        srcStage, srcLayer, srcSdfPath, dstStage, dstLayer, dstSdfPath);
    if (result == PushCopySpecs::Failed) {
        return result;
    }

    // The Maya object is the transform or the shape, depending on how the export mapped them.
    const MObject shape = findGaussianSplatShape(getMayaObject());
    if (shape.isNull()) {
        return result;
    }

    MStatus                 status;
    const MFnDependencyNode depFn(shape, &status);
    const MPlug inSplatPlug = depFn.findPlug(GaussianSplatMayaNames::kInSplatAttr, true, &status);
    if (status == MS::kSuccess && inSplatPlug.isDestination()) {
        TF_WARN(
            "%s: the %s input is connected; deleted points and deformations are not exported.",
            depFn.name().asChar(),
            GaussianSplatMayaNames::kInSplatAttr);
    }

    GaussianSplatPointEdits edits;
    if (!readGaussianSplatPointEdits(shape, &edits)) {
        TF_WARN(
            "%s: could not read the point edits; they are not exported.", depFn.name().asChar());
        return result;
    }
    if (edits.indices.empty()) {
        return result;
    }

    // A copy creates a new prim, which has no arrays for the edits to apply to.
    const PXR_NS::UsdPrim dstPrim = dstStage->GetPrimAtPath(dstSdfPath.StripAllVariantSelections());
    if (getContext()->GetArgs()._copyOperation || !dstPrim) {
        TF_WARN(
            "%s: the point edits are only exported when merging back to the original prim.",
            depFn.name().asChar());
        return result;
    }

    authorGaussianSplatPointEdits(edits, dstPrim, dstLayer, dstSdfPath);
    return result;
}

} // namespace MAYAUSD_NS_DEF
