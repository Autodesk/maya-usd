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
#ifndef MAYAUSD_ACTIVE_RENDER_PASS_H
#define MAYAUSD_ACTIVE_RENDER_PASS_H

#include <mayaUsd/base/api.h>

#include <pxr/usd/sdf/path.h>
#include <pxr/usd/usd/stage.h>

#include <cstddef>
#include <functional>

namespace MAYAUSD_NS_DEF {

/*! \brief  How the viewport learns which render pass a stage is previewing.

    The pass is the one bound to the active render layer of the stage. Render
    layers belong to Render Setup, which mayaUsd cannot link: it brings in Qt
    widgets. So whoever does link it registers a function that answers for it,
    as it does for the render layer functions of the layer editor.

    Called on the main thread only.
*/
using ActiveRenderPassFn = std::function<PXR_NS::SdfPath(const PXR_NS::UsdStageRefPtr&)>;

//! \brief  Registers the function that gives the render pass a stage previews:
//!         an empty path for none. Pass an empty function to unregister.
MAYAUSD_CORE_PUBLIC
void setActiveRenderPassFn(ActiveRenderPassFn fn);

//! \brief  Path of the render pass the stage previews. Empty when there is
//!         none, or no function is registered. The prim is not looked up.
MAYAUSD_CORE_PUBLIC
PXR_NS::SdfPath getActiveRenderPass(const PXR_NS::UsdStageRefPtr& stage);

//! \brief  Changes each time a function is registered or unregistered, after
//!         which getActiveRenderPass can answer differently for every stage.
//!         What changes on a stage is told by the notices of the stage.
MAYAUSD_CORE_PUBLIC
size_t getActiveRenderPassFnVersion();

} // namespace MAYAUSD_NS_DEF

#endif
