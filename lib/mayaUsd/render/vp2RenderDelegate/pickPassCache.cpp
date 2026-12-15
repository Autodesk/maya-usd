//
// Copyright 2026 Sony Interactive Entertainment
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
#include "pickPassCache.h"

#include "drawItem.h"

#include <maya/MHWGeometry.h>

PXR_NAMESPACE_OPEN_SCOPE

void HdVP2PickPassCache::clear()
{
    _rprimIds.clear();
    _instancesOnPaths.clear();
}

const SdfPath& HdVP2PickPassCache::rprimIdOf(const MHWRender::MRenderItem& renderItem)
{
    SdfPath& rprimId = _rprimIds[renderItem.InternalObjectId()];
    if (rprimId.IsEmpty()) {
        rprimId = HdVP2DrawItem::RenderItemToPrimPath(renderItem);
    }
    return rprimId;
}

UsdPrim
HdVP2PickPassCache::outermostInstanceOf(const UsdStageRefPtr& stage, const UsdPrim& instanceProxy)
{
    // Check the prim's path from the root down; the first native instance is
    // the outermost one. Each path is looked up on the stage only once per
    // pass.
    for (const SdfPath& prefix : instanceProxy.GetPath().GetPrefixes()) {
        auto instance = _instancesOnPaths.find(prefix);
        if (instance == _instancesOnPaths.end()) {
            UsdPrim prim = stage->GetPrimAtPath(prefix);
            if (!prim.IsInstance() || prim.IsInstanceProxy()) {
                prim = UsdPrim();
            }
            instance = _instancesOnPaths.emplace(prefix, std::move(prim)).first;
        }
        if (instance->second) {
            return instance->second;
        }
    }

    // An instance proxy always has an instance on its path, so this shouldn't
    // be reached. Just in case, fall back to walking up.
    UsdPrim prim = instanceProxy;
    while (prim.IsInstanceProxy()) {
        prim = prim.GetParent();
    }
    return prim;
}

PXR_NAMESPACE_CLOSE_SCOPE
