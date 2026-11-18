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
/// The prim is merged as usual, then the point edits of the Maya gaussianSplat node are authored
/// as sparse array edits over the prim's arrays in the destination layer. This is done here and
/// not in the GaussianSplatWriter because the writer exports to a new stage, which does not have
/// the arrays the edits apply to.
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
