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

#include <vector>

PXR_NAMESPACE_OPEN_SCOPE

void HdVP2PickPassCache::clear()
{
    _rprimIds.clear();
    _outermostInstances.clear();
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
    // Climb from the prim to the nearest path with a known answer, usually its
    // parent or grandparent, so a hit costs the same however deep the prim is.
    std::vector<SdfPath> unknownPaths;
    UsdPrim              outermost;
    for (SdfPath path = instanceProxy.GetPath(); path.IsPrimPath(); path = path.GetParentPath()) {
        const auto known = _outermostInstances.find(path);
        if (known != _outermostInstances.end()) {
            outermost = known->second;
            break;
        }
        unknownPaths.push_back(path);
    }

    // Go back down. The first native instance met is the outermost one, and
    // every path below it shares it. Each path reaches the stage only once
    // per pass.
    for (auto path = unknownPaths.rbegin(); path != unknownPaths.rend(); ++path) {
        if (!outermost) {
            const UsdPrim prim = stage->GetPrimAtPath(*path);
            if (prim.IsInstance() && !prim.IsInstanceProxy()) {
                outermost = prim;
            }
        }
        _outermostInstances.emplace(*path, outermost);
    }
    if (outermost) {
        return outermost;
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
