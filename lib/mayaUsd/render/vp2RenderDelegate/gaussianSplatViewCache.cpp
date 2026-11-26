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
#include "gaussianSplatViewCache.h"

#include <maya/MDagPath.h>
#include <maya/MFrameContext.h>
#include <maya/MMatrix.h>

#include <algorithm>
#include <utility>

PXR_NAMESPACE_USING_DIRECTIVE

namespace MAYAUSD_NS_DEF {

namespace {

//! Rewrites an index buffer at its existing size. Returns false when the buffer does not have
//! that size (nothing is touched then).
bool _RewriteIndexBuffer(MHWRender::MIndexBuffer* buffer, const std::vector<uint32_t>& order)
{
    if (!buffer || buffer->size() != order.size()) {
        return false;
    }
    void* const data = buffer->acquire(static_cast<unsigned int>(order.size()), true);
    if (!data) {
        return false;
    }
    std::copy(order.begin(), order.end(), static_cast<uint32_t*>(data));
    buffer->commit(data);
    return true;
}

} // anonymous namespace

GaussianSplatViewCache::View
GaussianSplatViewCache::ReadView(const MHWRender::MDrawContext& context)
{
    View view;

    // The sort only needs the view matrix. The camera and the viewport only pick the slot.
    MStatus       status;
    const MMatrix viewMatrix = context.getMatrix(MHWRender::MFrameContext::kViewMtx, &status);
    if (!status) {
        return view;
    }
    view.hasViewMatrix = true;
    for (int row = 0; row < 4; ++row) {
        for (int col = 0; col < 4; ++col) {
            view.viewMatrix[row][col] = viewMatrix(row, col);
        }
    }

    const MDagPath cameraPath = context.getCurrentCameraPath(&status);
    if (status && cameraPath.isValid()) {
        view.cameraPath = cameraPath.fullPathName().asChar();
    }

    int originX = 0, originY = 0, width = 0, height = 0;
    if (context.getViewportDimensions(originX, originY, width, height)) {
        view.viewportSize = GfVec2i(width, height);
    }
    return view;
}

void GaussianSplatViewCache::OnDataSynced(
    std::shared_ptr<const GaussianSplatViewCore::SplatData> data)
{
    if (!data || data == _data) {
        return;
    }
    // The version bump makes every slot stale. Their order is only read again after a new sort,
    // which sizes it for the new count. The most recently used slot is likely drawn next: it keeps
    // its memory for that sort. The others may never be drawn again, they release theirs.
    _data = std::move(data);
    ++_dataVersion;
    _ForgetBufferedSlot();

    const Slot* mostRecent = nullptr;
    for (const Slot& s : _slots) {
        if (!mostRecent || s.lastUse > mostRecent->lastUse) {
            mostRecent = &s;
        }
    }
    for (Slot& s : _slots) {
        if (&s != mostRecent) {
            std::vector<uint32_t>().swap(s.order);
        }
    }
}

void GaussianSplatViewCache::OnIndexBufferCommitted(
    MHWRender::MIndexBuffer* indexBuffer,
    bool                     indexResized)
{
    if (indexBuffer != _indexBuffer || indexResized) {
        _indexBuffer = indexBuffer;
        _ForgetBufferedSlot();
    }
}

const GaussianSplatViewCache::Slot* GaussianSplatViewCache::_SlotForView(const View& view)
{
    ++_sequence;
    if (!_data) {
        return nullptr;
    }

    if (!view.hasViewMatrix) {
        // Nothing to sort for: reuse the most recently used slot that is valid for this data.
        Slot* best = nullptr;
        for (Slot& s : _slots) {
            if (s.dataVersion == _dataVersion && (!best || s.lastUse > best->lastUse)) {
                best = &s;
            }
        }
        if (best) {
            best->lastUse = _sequence;
        }
        return best;
    }

    Slot* slot = nullptr;
    for (Slot& s : _slots) {
        if (s.cameraPath == view.cameraPath && s.viewportSize == view.viewportSize) {
            slot = &s;
            break;
        }
    }
    if (!slot) {
        if (_slots.size() < kMaxSlots) {
            _slots.emplace_back();
            slot = &_slots.back();
        } else {
            slot = &*std::min_element(
                _slots.begin(), _slots.end(), [](const Slot& a, const Slot& b) {
                    return a.lastUse < b.lastUse;
                });
            // Reset, but keep the memory of the order: the sort below needs it again.
            std::vector<uint32_t> order = std::move(slot->order);
            *slot = Slot();
            slot->order = std::move(order);
        }
        slot->cameraPath = view.cameraPath;
        slot->viewportSize = view.viewportSize;
        // A new uid: the buffer can never be taken as holding a recycled slot.
        slot->uid = _nextUid++;
    }

    if (slot->dataVersion != _dataVersion || !(slot->viewMatrix == view.viewMatrix)) {
        GaussianSplatViewCore::SortBackToFront(*_data, view.viewMatrix, slot->order);
        slot->viewMatrix = view.viewMatrix;
        slot->dataVersion = _dataVersion;
        ++slot->revision;
    }
    slot->lastUse = _sequence;
    return slot;
}

void GaussianSplatViewCache::OnDraw(const View& view)
{
    const Slot* const slot = _SlotForView(view);
    if (!slot || slot->order.empty()) {
        return;
    }
    if (_bufferUid == slot->uid && _bufferRevision == slot->revision) {
        return;
    }

    // The buffer must have the size of the data: the commit lambda sizes it, the draw never does.
    // A buffer of another size was not committed yet for the current count. That commit reports
    // it through OnIndexBufferCommitted, so the next draw rewrites it with the sorted order.
    if (_RewriteIndexBuffer(_indexBuffer, slot->order)) {
        _bufferUid = slot->uid;
        _bufferRevision = slot->revision;
    } else {
        _ForgetBufferedSlot();
    }
}

} // namespace MAYAUSD_NS_DEF
