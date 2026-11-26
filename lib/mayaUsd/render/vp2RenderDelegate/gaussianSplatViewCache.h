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
#ifndef HDVP2_GAUSSIAN_SPLAT_VIEW_CACHE_H
#define HDVP2_GAUSSIAN_SPLAT_VIEW_CACHE_H

// The view-dependent state of one splat render item: the data it last published, its index
// buffer and the sorted order of the last few views. Every change of that state goes through one
// of the event methods below.
//
// Threading: main thread only (commit lambdas, pre-draw callback).

#include "gaussianSplatViewCore.h"

#include <mayaUsd/mayaUsd.h>

#include <pxr/base/gf/matrix4d.h>
#include <pxr/base/gf/vec2i.h>
#include <pxr/pxr.h>

#include <maya/MDrawContext.h>
#include <maya/MHWGeometry.h>

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace MAYAUSD_NS_DEF {

/*! \brief  View-dependent cache of one splat render item.
    \class  GaussianSplatViewCache

    Keeps the back-to-front order of up to kMaxSlots views, so that drawing the same view again,
    or switching between a few viewports, does not sort again. The index buffer of the item is
    only rewritten when it does not already hold the order of the view being drawn.
*/
class GaussianSplatViewCache
{
public:
    //! Inputs of one draw. An empty camera path means the camera could not be determined: such
    //! draws share one slot, sorted for their view matrix.
    struct View
    {
        std::string        cameraPath;
        PXR_NS::GfVec2i    viewportSize = PXR_NS::GfVec2i(0);
        PXR_NS::GfMatrix4d viewMatrix = PXR_NS::GfMatrix4d(1.0); //!< world to camera
        bool               hasViewMatrix = false;
    };

    //! Reads the view of a draw. A failing camera or viewport query leaves that field empty, a
    //! failing view matrix query leaves hasViewMatrix false.
    static View ReadView(const MHWRender::MDrawContext& context);

    GaussianSplatViewCache() = default;
    GaussianSplatViewCache(const GaussianSplatViewCache&) = delete;
    GaussianSplatViewCache& operator=(const GaussianSplatViewCache&) = delete;

    //! New data synced by the Rprim. Published when it is not the data already published: every
    //! slot is then stale and the index buffer holds no slot. The order of every slot but the most
    //! recently used one is released. Null is ignored.
    void OnDataSynced(std::shared_ptr<const GaussianSplatViewCore::SplatData> data);

    //! The item committed its geometry. `indexResized`: the commit sized the index buffer again
    //! (identity order), so it no longer holds any slot.
    void OnIndexBufferCommitted(MHWRender::MIndexBuffer* indexBuffer, bool indexResized);

    //! A beauty draw of the item (pre-draw callback): finds or computes the slot of the view and
    //! rewrites the index buffer when it does not hold it.
    void OnDraw(const View& view);

private:
    //! Slots kept per item, the least recently used one is dropped for a new view.
    static constexpr size_t kMaxSlots = 6;

    //! The order of one view.
    struct Slot
    {
        std::string           cameraPath;
        PXR_NS::GfVec2i       viewportSize;
        PXR_NS::GfMatrix4d    viewMatrix;
        uint64_t              dataVersion = 0; //!< 0: holds nothing valid
        uint64_t              lastUse = 0;
        uint64_t              uid = 0;
        uint64_t              revision = 0; //!< bumped at each recomputation
        std::vector<uint32_t> order;        //!< splat indices, back to front
    };

    //! The slot to draw for `view`: found or created (evicting the least recently used one),
    //! then sorted again when its data version or view matrix is stale. Without a view matrix,
    //! the most recently used slot that is valid for the current data. Null when there is nothing
    //! to draw.
    const Slot* _SlotForView(const View& view);

    //! The index buffer holds no slot: the next draw rewrites it.
    void _ForgetBufferedSlot()
    {
        _bufferUid = 0;
        _bufferRevision = 0;
    }

    //! The data last published. Never modified after it is published.
    std::shared_ptr<const GaussianSplatViewCore::SplatData> _data;
    uint64_t                                                _dataVersion = 0;

    uint64_t          _sequence = 0; //!< LRU clock, advanced by every beauty draw
    uint64_t          _nextUid = 1;
    std::vector<Slot> _slots;

    //! The slot (and its revision) that the index buffer holds. 0 uid: none.
    uint64_t _bufferUid = 0;
    uint64_t _bufferRevision = 0;

    //! The index buffer of the item (uint32, one entry per splat). Rewritten at the same size.
    MHWRender::MIndexBuffer* _indexBuffer = nullptr;
};

} // namespace MAYAUSD_NS_DEF

#endif // HDVP2_GAUSSIAN_SPLAT_VIEW_CACHE_H
