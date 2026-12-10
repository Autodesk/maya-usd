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
#include "proxyRenderDelegate.h"
#include "usdProducer.h"

#include <pxr/imaging/hd/changeTracker.h>
#include <pxr/imaging/hd/renderIndex.h>
#include <pxr/usd/sdf/primSpec.h>
#include <pxr/usd/sdf/schema.h>
#include <pxr/usd/usd/prim.h>

#include <algorithm>
#include <functional>
#include <iterator>
#include <utility>

namespace MAYAUSD_NS_DEF {

GaussianSplatCustomDataListener::GaussianSplatCustomDataListener(
    const PXR_NS::UsdStageWeakPtr&     stage,
    const PXR_NS::ProxyRenderDelegate& delegate,
    PXR_NS::HdVP2UsdProducer&          producer,
    PXR_NS::HdRenderIndex&             renderIndex,
    std::function<void()>              requestRefresh)
    : _delegate(delegate)
    , _producer(producer)
    , _renderIndex(renderIndex)
    , _requestRefresh(std::move(requestRefresh))
{
    _stageListener.SetStageObjectsChangedCallback(
        [this](const PXR_NS::UsdNotice::ObjectsChanged& notice) { _OnObjectsChanged(notice); });
    _stageListener.SetStage(stage);
}

/*! \brief  Mark dirty the Gaussian splat rprim of every prim whose customData changed.

    The notice does not name the customData key, and the splats read theirs themselves, so any
    splat rprim is marked. Other rprims do not read customData and are left alone. The instanced
    rprims that have the changed prim as their prototype read its customData, so they are marked
    too.
*/
void GaussianSplatCustomDataListener::_OnObjectsChanged(
    const PXR_NS::UsdNotice::ObjectsChanged& notice)
{
    using namespace PXR_NS;

    // A resync (layer mute, reload, variant switch, removal) can change customData without an
    // info-only notice, and Hydra syncs the recreated rprims itself. Forget the cached values at
    // and below each resynced path, so a later edit back to a cached value is not skipped.
    for (const SdfPath& resynced : notice.GetResyncedPaths()) {
        for (auto it = _lastValues.begin(); it != _lastValues.end();) {
            it = it->first.HasPrefix(resynced) ? _lastValues.erase(it) : std::next(it);
        }
    }

    const auto isSplat = [this](const SdfPath& rprimId) {
        return dynamic_cast<const HdVP2GaussianSplat*>(_renderIndex.GetRprim(rprimId)) != nullptr;
    };

    // Whether every instancer enclosing the rprim has instances: USD crashes resolving the prim of
    // an instance otherwise.
    const std::function<bool(HdSceneDelegate*, const SdfPath&)> hasInstances
        = [&hasInstances](HdSceneDelegate* delegate, const SdfPath& prototypeId) {
              const SdfPath instancerId = delegate->GetInstancerId(prototypeId);
              if (instancerId.IsEmpty()
                  || delegate->GetInstanceIndices(instancerId, prototypeId).empty()) {
                  return false;
              }
              return delegate->GetInstancerId(instancerId).IsEmpty()
                  || hasInstances(delegate, instancerId);
          };

    // The instanced splat rprims, listed once for all the changed paths when the first customData
    // change comes.
    SdfPathVector instancedSplatIds;
    bool          instancedSplatIdsListed = false;

    bool marked = false;
    for (const SdfPath& path : notice.GetChangedInfoOnlyPaths()) {
        if (!path.IsPrimPath()) {
            continue;
        }

        const TfTokenVector fields = notice.GetChangedFields(path);
        if (std::find(fields.begin(), fields.end(), SdfFieldKeys->CustomData) == fields.end()) {
            continue;
        }

        // The rprims to mark: the one of the prim, and the instanced ones whose prototype it is.
        // A prim that is the source of native instances may have its own rprim too, so both are
        // marked. The instanced rprims are found through the prim of their first instance, as
        // they read their customData there: it is the changed prim (point instancing), or composed
        // from it (native instancing, the prim stack has a spec at the changed path).
        SdfPathVector splatIds;
        const SdfPath indexPath = _producer.ToIndexPath(path);
        if (isSplat(indexPath)) {
            splatIds.push_back(indexPath);
        }
        HdSceneDelegate* const sceneDelegate = _delegate.GetHdSceneDelegate();
        if (!instancedSplatIdsListed && sceneDelegate) {
            instancedSplatIdsListed = true;
            for (const SdfPath& rprimId :
                 _renderIndex.GetRprimSubtree(SdfPath::AbsoluteRootPath())) {
                if (isSplat(rprimId) && !sceneDelegate->GetInstancerId(rprimId).IsEmpty()) {
                    instancedSplatIds.push_back(rprimId);
                }
            }
        }
        for (const SdfPath& rprimId : instancedSplatIds) {
            if (rprimId == indexPath) {
                continue;
            }
            // The instancer of an instance that is being removed by the same change may be
            // expired, and USD throws when an expired prim is used.
            bool isPrototype = false;
            try {
                if (!hasInstances(sceneDelegate, rprimId)) {
                    // Whose prototype it is cannot be told without an instance, and the instances
                    // may be about to come (the visibility of the instances, or their count,
                    // changed in the same frame): mark it, its Sync waits for the instances to read
                    // the customData.
                    splatIds.push_back(rprimId);
                    continue;
                }
                const UsdPrim prim = _delegate.GetUsdPrim(rprimId, 0);
                isPrototype = prim && prim.GetPath() == path;
                if (prim && !isPrototype) {
                    // Native instance: the prim stack of the prim of the instance has a spec at
                    // the path of its source.
                    for (const SdfPrimSpecHandle& spec : prim.GetPrimStack()) {
                        isPrototype = isPrototype || spec->GetPath() == path;
                    }
                }
            } catch (...) {
                isPrototype = false;
            }
            if (isPrototype) {
                splatIds.push_back(rprimId);
            }
        }

        if (splatIds.empty()) {
            continue;
        }

        // Unrelated customData edits are ignored: only a change of the values the splats read
        // marks them.
        std::vector<VtValue> values
            = HdVP2GaussianSplatReadCustomData(notice.GetStage()->GetPrimAtPath(path));
        std::vector<VtValue>& last = _lastValues[path];
        if (last == values) {
            continue;
        }
        last = std::move(values);

        for (const SdfPath& splatId : splatIds) {
            _producer.MarkRprimDirty(splatId, HdChangeTracker::DirtyPrimvar);
            marked = true;
        }
    }

    if (marked) {
        _requestRefresh();
    }
}

} // namespace MAYAUSD_NS_DEF
