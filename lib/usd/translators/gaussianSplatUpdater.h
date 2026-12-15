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
#ifndef MAYAUSD_TRANSLATORS_GAUSSIAN_SPLAT_UPDATER_H
#define MAYAUSD_TRANSLATORS_GAUSSIAN_SPLAT_UPDATER_H

/// \file

#include <mayaUsd/base/api.h>
#include <mayaUsd/fileio/primUpdater.h>

#include <pxr/pxr.h>
#include <pxr/usd/sdf/layer.h>
#include <pxr/usd/sdf/path.h>
#include <pxr/usd/usd/stage.h>

#include <maya/MFnDependencyNode.h>

namespace MAYAUSD_NS_DEF {

/// Merges an edited Gaussian splat prim back to USD.
///
/// Merges an edited Gaussian splat prim back to USD.
///
/// When the splats of the Maya gaussianSplatShape are the particles of the prim, as for shapes
/// created by the reader, only the changes are authored: the splats with a new position,
/// rotation, scale, opacity or color are written and the deleted ones erased, as sparse array
/// edits (VtArrayEdit) over the prim's arrays in the destination layer. The deleted splats are
/// the particles whose point index is missing, including the last ones. Otherwise, for a shape
/// loaded by a creator node (which may reorder its splats), a prim in a variant, a stage which
/// is not in centimeters, or arrays which cannot be edited, the arrays exported by the
/// GaussianSplatWriter are merged in full. The edits are found by comparing the splats read
/// with MFnGaussianSplats to the particles of the prim.
class GaussianSplatUpdater : public PXR_NS::UsdMayaPrimUpdater
{
public:
    GaussianSplatUpdater(
        const PXR_NS::UsdMayaPrimUpdaterContext& context,
        const MFnDependencyNode&                 depNodeFn,
        const Ufe::Path&                         path);

    PushCopySpecs pushCopySpecs(
        PXR_NS::UsdStageRefPtr srcStage,
        PXR_NS::SdfLayerRefPtr srcLayer,
        const PXR_NS::SdfPath& srcSdfPath,
        PXR_NS::UsdStageRefPtr dstStage,
        PXR_NS::SdfLayerRefPtr dstLayer,
        const PXR_NS::SdfPath& dstSdfPath) override;
};

} // namespace MAYAUSD_NS_DEF

#endif
