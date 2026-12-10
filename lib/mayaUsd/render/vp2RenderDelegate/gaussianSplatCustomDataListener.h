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
#ifndef HDVP2_GAUSSIAN_SPLAT_CUSTOM_DATA_LISTENER_H
#define HDVP2_GAUSSIAN_SPLAT_CUSTOM_DATA_LISTENER_H

#include <mayaUsd/base/api.h>
#include <mayaUsd/listeners/stageNoticeListener.h>

#include <pxr/base/vt/value.h>
#include <pxr/pxr.h>
#include <pxr/usd/sdf/path.h>
#include <pxr/usd/usd/notice.h>
#include <pxr/usd/usd/stage.h>

#include <functional>
#include <unordered_map>
#include <vector>

PXR_NAMESPACE_OPEN_SCOPE
class HdRenderIndex;
class HdVP2UsdProducer;
class ProxyRenderDelegate;
PXR_NAMESPACE_CLOSE_SCOPE

namespace MAYAUSD_NS_DEF {

/*! \brief  Marks dirty the Gaussian splat rprim of every prim whose customData changed.

    The splats read their display settings from customData, which the producers ignore: a
    customData edit is a built-in field change, and the prim adapters leave it clean. This listener
    marks those rprims dirty instead. The instanced rprims that have the changed prim as their
    prototype read its customData, so they are marked too.

    Destroy it before the producer and the render index, which it references.
*/
class GaussianSplatCustomDataListener
{
public:
    GaussianSplatCustomDataListener(
        const PXR_NS::UsdStageWeakPtr&     stage,
        const PXR_NS::ProxyRenderDelegate& delegate,
        PXR_NS::HdVP2UsdProducer&          producer,
        PXR_NS::HdRenderIndex&             renderIndex,
        std::function<void()>              requestRefresh);

    GaussianSplatCustomDataListener(const GaussianSplatCustomDataListener&) = delete;
    GaussianSplatCustomDataListener& operator=(const GaussianSplatCustomDataListener&) = delete;

private:
    void _OnObjectsChanged(const PXR_NS::UsdNotice::ObjectsChanged& notice);

    const PXR_NS::ProxyRenderDelegate& _delegate;
    PXR_NS::HdVP2UsdProducer&          _producer;
    PXR_NS::HdRenderIndex&             _renderIndex;
    std::function<void()>              _requestRefresh;
    PXR_NS::UsdMayaStageNoticeListener _stageListener;

    //! The customData values last seen by the splat prims, to ignore unrelated edits.
    std::unordered_map<PXR_NS::SdfPath, std::vector<PXR_NS::VtValue>, PXR_NS::SdfPath::Hash>
        _lastValues;
};

} // namespace MAYAUSD_NS_DEF

#endif // HDVP2_GAUSSIAN_SPLAT_CUSTOM_DATA_LISTENER_H
