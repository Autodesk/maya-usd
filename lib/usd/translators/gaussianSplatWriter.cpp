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

#include <mayaUsd/fileio/primWriterRegistry.h>

#include <pxr/base/tf/diagnostic.h>
#include <pxr/usd/usdVol/particleField3DGaussianSplat.h>

#include <maya/MDagPath.h>
#include <maya/MObject.h>

namespace MAYAUSD_NS_DEF {

namespace registration {
PXR_NAMESPACE_USING_DIRECTIVE
PXRUSDMAYA_REGISTER_CUSTOM_WRITER(gaussianSplat, GaussianSplatWriter);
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

    // The splats are only in the node's .ply file, which is not read: only the prim type is
    // exported. The point edits are authored by the GaussianSplatUpdater on merge.
}

} // namespace MAYAUSD_NS_DEF
