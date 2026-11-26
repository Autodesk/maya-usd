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
#include "gaussianSplatCallback.h"

#include "gaussianSplatViewCache.h"

#include <pxr/base/tf/diagnostic.h>

#include <maya/MDrawContext.h>
#include <maya/MStringArray.h>
#include <maya/MViewport2Renderer.h>

#include <unordered_map>
#include <utility>

PXR_NAMESPACE_USING_DIRECTIVE

namespace MAYAUSD_NS_DEF {

namespace {

//! Fragment names of the splat shader and its geometry stage (registered by shaderFragments.cpp).
const MString kSplatShaderName = "GaussianSplatShader";
const MString kSplatGeometryName = "GaussianSplatGeometry";
const MString kSplatStructOutputName = "outSurfaceFinal";

//! Name of the geometry stage input of the splat shader, and of the stage it is connected to.
const MString kGpuStageName = "GPUStage";

//! Parameters of the splat shader that tint a selected or highlighted splat.
const MString kHighlightEnabledParam = "highlightEnabled";
const MString kHighlightColorParam = "highlightColor";

//! Render item (MRenderItem::InternalObjectId) to its view cache. The cache holds the index
//! buffer: the render item list of the callback is const, so the buffer is not read from the
//! item. Only accessed on the main thread, so it needs no lock.
using ItemCacheMap = std::unordered_map<MUint64, GaussianSplatViewCache>;
ItemCacheMap& _ItemCaches()
{
    static ItemCacheMap sItemCaches;
    return sItemCaches;
}

//! True for the beauty pass of a view: a color pass. Shadow, depth and normal-depth passes carry
//! other semantics.
bool _IsBeautyPass(const MHWRender::MDrawContext& context)
{
    const MStringArray& semantics = context.getPassContext().passSemantics();
    for (unsigned int i = 0; i < semantics.length(); ++i) {
        if (semantics[i] == MHWRender::MPassContext::kColorPassSemantic) {
            return true;
        }
    }
    return false;
}

//! The pre-draw callback of the splat shader: gives the index buffer of each item drawn with it
//! the back-to-front order of the current view, from the view cache of the item. Beauty pass
//! only, the order is kept for the other passes.
void _PreDrawCallback(
    MHWRender::MDrawContext&          context,
    const MHWRender::MRenderItemList& renderItems,
    MHWRender::MShaderInstance*)
{
    if (!_IsBeautyPass(context)) {
        return;
    }

    const GaussianSplatViewCache::View view = GaussianSplatViewCache::ReadView(context);
    for (int i = 0; i < renderItems.length(); ++i) {
        const MHWRender::MRenderItem* const item = renderItems.itemAt(i);
        if (!item) {
            continue;
        }
        const auto found = _ItemCaches().find(item->InternalObjectId());
        if (found != _ItemCaches().end()) {
            found->second.OnDraw(view);
        }
    }
}

} // anonymous namespace

MHWRender::MShaderInstance* CreateGaussianSplatShader()
{
    MHWRender::MRenderer* const            renderer = MHWRender::MRenderer::theRenderer();
    const MHWRender::MShaderManager* const shaderMgr
        = renderer ? renderer->getShaderManager() : nullptr;
    if (!shaderMgr) {
        return nullptr;
    }

    MHWRender::MShaderInstance* const shader = shaderMgr->getFragmentShader(
        kSplatShaderName, kSplatStructOutputName, true, _PreDrawCallback, nullptr);
    if (shader) {
        shader->addInputFragment(kSplatGeometryName, kGpuStageName, kGpuStageName);
    }
    return shader;
}

MHWRender::MShaderInstance* CreateGaussianSplatHighlightShader(
    const MHWRender::MShaderInstance& splatShader,
    const MColor&                     highlightColor)
{
    MHWRender::MShaderInstance* const shader = splatShader.clone();
    if (!shader) {
        return nullptr;
    }
    const float color[4]
        = { highlightColor.r, highlightColor.g, highlightColor.b, highlightColor.a };
    if (shader->setParameter(kHighlightEnabledParam, 1.0f) != MStatus::kSuccess
        || shader->setParameter(kHighlightColorParam, color) != MStatus::kSuccess) {
        TF_WARN("The Gaussian splat highlight could not be set.");
    }
    return shader;
}

void SetSplatItemData(
    const MHWRender::MRenderItem&                           renderItem,
    std::shared_ptr<const GaussianSplatViewCore::SplatData> data,
    MHWRender::MIndexBuffer*                                indexBuffer,
    bool                                                    indexResized)
{
    GaussianSplatViewCache& cache = _ItemCaches()[renderItem.InternalObjectId()];
    cache.OnDataSynced(std::move(data));
    cache.OnIndexBufferCommitted(indexBuffer, indexResized);
}

void RemoveSplatItemData(MUint64 renderItemId) { _ItemCaches().erase(renderItemId); }

} // namespace MAYAUSD_NS_DEF
