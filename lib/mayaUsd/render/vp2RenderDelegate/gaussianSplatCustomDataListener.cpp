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
#include "gaussianSplatCustomDataListener.h"

#include "gaussianSplat.h"
#include "usdProducer.h"

#include <pxr/imaging/hd/changeTracker.h>
#include <pxr/imaging/hd/renderIndex.h>
#include <pxr/usd/sdf/schema.h>

#include <algorithm>
#include <iterator>
#include <utility>

namespace MAYAUSD_NS_DEF {

GaussianSplatCustomDataListener::GaussianSplatCustomDataListener(
    const PXR_NS::UsdStageWeakPtr& stage,
    PXR_NS::HdVP2UsdProducer&      producer,
    const PXR_NS::HdRenderIndex&   renderIndex,
    std::function<void()>          requestRefresh)
    : _producer(producer)
    , _renderIndex(renderIndex)
    , _requestRefresh(std::move(requestRefresh))
{
    _stageListener.SetStageObjectsChangedCallback(
        [this](const PXR_NS::UsdNotice::ObjectsChanged& notice) { _OnObjectsChanged(notice); });
    _stageListener.SetStage(stage);
}

void GaussianSplatCustomDataListener::_OnObjectsChanged(
    const PXR_NS::UsdNotice::ObjectsChanged& notice)
{
    // A resync (layer mute, reload, variant switch, removal) can change customData without an
    // info-only notice, and Hydra syncs the recreated rprims itself. Forget the cached values at
    // and below each resynced path, so a later edit back to a cached value is not skipped.
    for (const PXR_NS::SdfPath& resynced : notice.GetResyncedPaths()) {
        for (auto it = _lastValues.begin(); it != _lastValues.end();) {
            it = it->first.HasPrefix(resynced) ? _lastValues.erase(it) : std::next(it);
        }
    }

    bool marked = false;
    for (const PXR_NS::SdfPath& path : notice.GetChangedInfoOnlyPaths()) {
        if (!path.IsPrimPath()) {
            continue;
        }

        const PXR_NS::SdfPath indexPath = _producer.ToIndexPath(path);
        if (!dynamic_cast<const HdVP2GaussianSplat*>(_renderIndex.GetRprim(indexPath))) {
            continue;
        }

        const PXR_NS::TfTokenVector fields = notice.GetChangedFields(path);
        if (std::find(fields.begin(), fields.end(), PXR_NS::SdfFieldKeys->CustomData)
            == fields.end()) {
            continue;
        }

        std::vector<PXR_NS::VtValue> values
            = HdVP2GaussianSplatReadCustomData(notice.GetStage()->GetPrimAtPath(path));
        std::vector<PXR_NS::VtValue>& last = _lastValues[path];
        if (last != values) {
            last = std::move(values);
            _producer.MarkRprimDirty(indexPath, PXR_NS::HdChangeTracker::DirtyPrimvar);
            marked = true;
        }
    }

    if (marked) {
        _requestRefresh();
    }
}

} // namespace MAYAUSD_NS_DEF
