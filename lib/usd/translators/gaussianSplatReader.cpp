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

#include <mayaUsd/fileio/primReaderRegistry.h>
#include <mayaUsd/fileio/translators/translatorUtil.h>

#include <pxr/base/tf/diagnostic.h>
#include <pxr/base/tf/token.h>
#include <pxr/pxr.h>
#include <pxr/usd/sdf/path.h>
#include <pxr/usd/usd/attribute.h>
#include <pxr/usd/usd/prim.h>
#include <pxr/usd/usdVol/particleField3DGaussianSplat.h>

#include <maya/MFloatArray.h>
#include <maya/MFloatPointArray.h>
#include <maya/MFloatVectorArray.h>
#include <maya/MFnDependencyNode.h>
#include <maya/MFnGaussianSplats.h>
#include <maya/MObject.h>

#include <algorithm>
#include <string>
#include <vector>

namespace MAYAUSD_NS_DEF {

namespace {

const char* const _kShapeNameSuffix = "Shape";

// Warns about the splats whose values were replaced, each counted once.
void warnFixedSplats(const PXR_NS::SdfPath& primPath, const std::vector<bool>& fixedSplats)
{
    const size_t fixedCount = size_t(std::count(fixedSplats.begin(), fixedSplats.end(), true));
    if (fixedCount == 0) {
        return;
    }
    TF_WARN(
        "%s: %zu splats had values Maya does not accept (an opacity outside 0 to 1, a scale "
        "that is not above 0, a rotation without length, or a value that is not finite); the "
        "values were clamped or replaced.",
        primPath.GetText(),
        fixedCount);
}

} // namespace

} // namespace MAYAUSD_NS_DEF

PXR_NAMESPACE_OPEN_SCOPE

PXRUSDMAYA_DEFINE_READER(UsdVolParticleField3DGaussianSplat, args, context)
{
    const UsdPrim& prim = args.GetUsdPrim();
    const SdfPath  primPath = prim.GetPath();

    const UsdVolParticleField3DGaussianSplat splat(prim);

    // Maya rejects the whole shape if a single value is out of range, so the read functions
    // replace such values rather than skipping the prim. The splats keep their index.
    MFloatPointArray          positions;
    std::vector<bool>         fixedSplats;
    std::vector<unsigned int> hiddenSplats;
    if (!MayaUsd::readSplatPositions(splat, &positions, &fixedSplats, &hiddenSplats)) {
        TF_WARN("%s: could not read the Gaussian splat data; skipping.", primPath.GetText());
        return false;
    }
    const unsigned int count = positions.length();

    MFloatArray orientations;
    MayaUsd::readSplatOrientations(splat, count, &orientations, &fixedSplats);
    MFloatVectorArray scales;
    MayaUsd::readSplatScales(splat, count, &scales, &fixedSplats);
    MFloatArray opacities;
    MayaUsd::readSplatOpacities(splat, count, hiddenSplats, &opacities, &fixedSplats);
    MFloatArray  harmonics;
    UsdAttribute radianceAttr;
    MayaUsd::readSplatHarmonics(splat, count, &harmonics, &radianceAttr, &fixedSplats);
    MayaUsd::warnFixedSplats(primPath, fixedSplats);

    MStatus status;
    MObject parentNode = context.GetMayaNode(primPath.GetParentPath(), true);
    MObject transformObj;
    if (!UsdMayaTranslatorUtil::CreateTransformNode(
            prim, parentNode, args, &context, &status, &transformObj)) {
        return false;
    }

    // MFnGaussianSplats::create() is not undoable, so no undo item is recorded for it. The read
    // job does not use the undo items anyway: it deletes the nodes registered with the context
    // on undo, and brings them back on redo, so the shape only has to be registered below.
    // The splat k is the point index k of the shape.
    MFnGaussianSplats splatsFn;
    MObject           shapeObj = splatsFn.create(
        positions, orientations, scales, opacities, harmonics, transformObj, &status);
    CHECK_MSTATUS_AND_RETURN(status, false);
    if (shapeObj.isNull()) {
        TF_RUNTIME_ERROR("%s: could not create the Gaussian splat shape.", primPath.GetText());
        return false;
    }

    MFnDependencyNode depFn(shapeObj, &status);
    CHECK_MSTATUS_AND_RETURN(status, false);
    const std::string shapeName = prim.GetName().GetString() + MayaUsd::_kShapeNameSuffix;
    depFn.setName(shapeName.c_str(), false, &status);
    CHECK_MSTATUS_AND_RETURN(status, false);
    context.RegisterNewMayaNode(primPath.AppendChild(TfToken(shapeName)).GetString(), shapeObj);

    // The node has no color space attribute, so the color space of the radiance is lost.
    if (radianceAttr && radianceAttr.HasColorSpace()) {
        TF_WARN(
            "%s: the color space of the radiance is not supported by the %s node and is ignored.",
            primPath.GetText(),
            MayaUsd::GaussianSplatMayaNames::kShapeNodeType);
    }

    return true;
}

PXR_NAMESPACE_CLOSE_SCOPE
