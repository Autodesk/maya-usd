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
#ifndef MAYAUSD_TRANSLATORS_GAUSSIAN_SPLAT_WRITER_H
#define MAYAUSD_TRANSLATORS_GAUSSIAN_SPLAT_WRITER_H

/// \file

#include <mayaUsd/base/api.h>
#include <mayaUsd/fileio/primWriter.h>
#include <mayaUsd/fileio/writeJobContext.h>

#include <pxr/pxr.h>
#include <pxr/usd/sdf/path.h>
#include <pxr/usd/usd/timeCode.h>

#include <maya/MFnDependencyNode.h>

namespace MAYAUSD_NS_DEF {

/// Exports a Maya gaussianSplatShape as a UsdVolParticleField3DGaussianSplat prim.
///
/// The splats are read with MFnGaussianSplats, so with their point edits and without the deleted
/// splats, and written in the order of their point index. They are read and written one
/// attribute at a time: positions, scales and extent, orientations, opacities, then the spherical
/// harmonics (with the exact base color). The positions, scales and extent are converted to the
/// units of the USD stage. If an attribute cannot be read, an error is reported and it and the
/// attributes after it are not exported.
class GaussianSplatWriter : public PXR_NS::UsdMayaPrimWriter
{
public:
    GaussianSplatWriter(
        const MFnDependencyNode&        depNodeFn,
        const PXR_NS::SdfPath&          usdPath,
        PXR_NS::UsdMayaWriteJobContext& jobCtx);

    void Write(const PXR_NS::UsdTimeCode& usdTime) override;

    bool ExportsGprims() const override { return true; }

    // Claims Supported so that this writer wins over any fallback writer registered for the same
    // Maya type, instead of depending on registration order.
    static ContextSupport
    CanExport(const PXR_NS::UsdMayaJobExportArgs& exportArgs, const MObject& exportObj);
};

} // namespace MAYAUSD_NS_DEF

#endif
