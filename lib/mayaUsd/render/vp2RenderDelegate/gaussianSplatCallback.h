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
#ifndef HDVP2_GAUSSIAN_SPLAT_CALLBACK_H
#define HDVP2_GAUSSIAN_SPLAT_CALLBACK_H

// The splat shader and its pre-draw callback. The shader is shared by every splat render item,
// like the points fallback shader. The callback finds the data of each item it draws through the
// item registry below, and sorts that item's index buffer back to front for the view.
// Main thread only.

#include "gaussianSplatViewCore.h"

#include <mayaUsd/mayaUsd.h>

#include <pxr/pxr.h>

#include <maya/MHWGeometry.h>
#include <maya/MShaderManager.h>

#include <memory>

namespace MAYAUSD_NS_DEF {

/*! \brief  Acquire the splat shader: the GaussianSplatShader graph with the geometry stage and
            the pre-draw callback. Called once by the shader cache of the render delegate. Returns
            null on failure.
*/
MHWRender::MShaderInstance* CreateGaussianSplatShader();

/*! \brief  Register what the pre-draw callback sorts for a render item: its data and its index
            buffer (one entry per splat). Replaces the previous entry of the item. Main thread only
            (commit lambdas).
*/
void SetSplatItemData(
    const MHWRender::MRenderItem&                           renderItem,
    std::shared_ptr<const GaussianSplatViewCore::SplatData> data,
    MHWRender::MIndexBuffer*                                indexBuffer);

//! Forget the entry of a render item, by its MRenderItem::InternalObjectId. The item itself may
//! already be destroyed. Main thread only.
void RemoveSplatItemData(MUint64 renderItemId);

} // namespace MAYAUSD_NS_DEF

#endif // HDVP2_GAUSSIAN_SPLAT_CALLBACK_H
