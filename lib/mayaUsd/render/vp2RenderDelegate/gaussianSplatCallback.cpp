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

#include <pxr/base/gf/matrix4d.h>

#include <maya/MDrawContext.h>
#include <maya/MMatrix.h>
#include <maya/MStringArray.h>
#include <maya/MViewport2Renderer.h>

#include <algorithm>
#include <unordered_map>
#include <utility>
#include <vector>

PXR_NAMESPACE_USING_DIRECTIVE

namespace MAYAUSD_NS_DEF {

namespace {

//! Fragment names of the splat shader and its geometry stage (registered by shaderFragments.cpp).
const MString kSplatShaderName = "GaussianSplatShader";
const MString kSplatGeometryName = "GaussianSplatGeometry";
const MString kSplatStructOutputName = "outSurfaceFinal";

//! Name of the geometry stage input of the splat shader, and of the stage it is connected to.
const MString kGpuStageName = "GPUStage";

//! What the callback needs for one render item: the data to sort and the index buffer to write.
//! The render item list of the callback is const, so the buffer is not read from the item.
struct ItemData
{
    std::shared_ptr<const GaussianSplatViewCore::SplatData> data;
    MHWRender::MIndexBuffer*                                indexBuffer = nullptr;
};

//! Render item (MRenderItem::InternalObjectId) to its data. Only accessed on the main thread, so
//! it needs no lock.
using ItemDataMap = std::unordered_map<MUint64, ItemData>;
ItemDataMap& _ItemData()
{
    static ItemDataMap sItemData;
    return sItemData;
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

//! Rewrites an index buffer at its existing size. Does nothing when the buffer does not have that
//! size: the commit that sizes it for the current count has not run yet.
void _RewriteIndexBuffer(MHWRender::MIndexBuffer* buffer, const std::vector<uint32_t>& order)
{
    if (!buffer || buffer->size() != order.size()) {
        return;
    }
    void* const data = buffer->acquire(static_cast<unsigned int>(order.size()), true);
    if (!data) {
        return;
    }
    std::copy(order.begin(), order.end(), static_cast<uint32_t*>(data));
    buffer->commit(data);
}

//! The pre-draw callback of the splat shader: sorts the index buffer of each item drawn with it
//! back to front for the current view. Beauty pass only, the order is kept for the other passes.
void _PreDrawCallback(
    MHWRender::MDrawContext&          context,
    const MHWRender::MRenderItemList& renderItems,
    MHWRender::MShaderInstance*)
{
    if (!_IsBeautyPass(context)) {
        return;
    }

    MStatus       status;
    const MMatrix mayaViewMatrix = context.getMatrix(MHWRender::MFrameContext::kViewMtx, &status);
    if (!status) {
        return;
    }
    GfMatrix4d viewMatrix;
    for (int row = 0; row < 4; ++row) {
        for (int col = 0; col < 4; ++col) {
            viewMatrix[row][col] = mayaViewMatrix(row, col);
        }
    }

    std::vector<uint32_t> order;
    for (int i = 0; i < renderItems.length(); ++i) {
        const MHWRender::MRenderItem* const item = renderItems.itemAt(i);
        if (!item) {
            continue;
        }
        const auto found = _ItemData().find(item->InternalObjectId());
        if (found == _ItemData().end() || !found->second.data) {
            continue;
        }
        GaussianSplatViewCore::SortBackToFront(*found->second.data, viewMatrix, order);
        _RewriteIndexBuffer(found->second.indexBuffer, order);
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

void SetSplatItemData(
    const MHWRender::MRenderItem&                           renderItem,
    std::shared_ptr<const GaussianSplatViewCore::SplatData> data,
    MHWRender::MIndexBuffer*                                indexBuffer)
{
    _ItemData()[renderItem.InternalObjectId()] = ItemData { std::move(data), indexBuffer };
}

void RemoveSplatItemData(MUint64 renderItemId) { _ItemData().erase(renderItemId); }

} // namespace MAYAUSD_NS_DEF
