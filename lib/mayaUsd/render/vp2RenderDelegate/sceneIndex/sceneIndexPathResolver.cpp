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
#include "sceneIndexPathResolver.h"

#include <pxr/imaging/hd/instancedBySchema.h>
#include <pxr/imaging/hd/instancerTopologySchema.h>
#include <pxr/imaging/hd/primOriginSchema.h>

#include <algorithm>
#include <utility>
#include <vector>

PXR_NAMESPACE_OPEN_SCOPE

void HdVP2SceneIndexPathResolver::setCachingEnabled(bool enabled)
{
    _cache.reset();
    if (enabled) {
        _cache.emplace();
    }
}

SdfPathVector HdVP2SceneIndexPathResolver::resolve(
    const HdSceneIndexBase& sceneIndex,
    const SdfPath&          chainPath,
    const std::vector<int>& instanceIndexes,
    HdInstancerContext*     instancerContext)
{
    const TfToken& scenePath = HdPrimOriginSchemaTokens->scenePath;

    std::optional<Cache> callCache;
    Cache&               cache = _cache ? *_cache : callCache.emplace();

    const auto readInstancedPrim = [&scenePath](const HdContainerDataSourceHandle& source) {
        InstancedPrim                     prim;
        const HdPathArrayDataSourceHandle instancedBy
            = HdInstancedBySchema::GetFromParent(source).GetPaths();
        if (instancedBy) {
            const VtArray<SdfPath> instancers = instancedBy->GetTypedValue(0.0f);
            if (!instancers.empty()) {
                prim.instancer = instancers.AsConst()[0];
            }
        }
        prim.originPath = HdPrimOriginSchema::GetFromParent(source).GetOriginPath(scenePath);
        return prim;
    };

    auto [rprimIt, rprimInserted] = cache.rprims.try_emplace(chainPath);
    if (rprimInserted) {
        rprimIt->second = readInstancedPrim(sceneIndex.GetPrim(chainPath).dataSource);
    }
    const InstancedPrim& rprim = rprimIt->second;

    // One entry per instancer above the rprim, innermost first (the order
    // FromPickHit walks them), with the instance indices it draws the level
    // below with.
    struct Level
    {
        InstancerInfo*    instancer;
        const VtIntArray* instanceIndices;
    };
    std::vector<Level> levels;

    SdfPath path = chainPath;
    SdfPath instancerPath = rprim.instancer;

    std::vector<SdfPath> visited { chainPath };
    while (!instancerPath.IsEmpty()) {
        if (std::find(visited.begin(), visited.end(), instancerPath) != visited.end()) {
            break;
        }
        visited.push_back(instancerPath);

        auto [infoIt, infoInserted] = cache.instancers.try_emplace(instancerPath);
        InstancerInfo& info = infoIt->second;
        if (infoInserted) {
            info.source = sceneIndex.GetPrim(instancerPath).dataSource;
            const HdInstancerTopologySchema topology
                = HdInstancerTopologySchema::GetFromParent(info.source);
            info.hasTopology = static_cast<bool>(topology);
            info.prim = readInstancedPrim(info.source);
            if (const HdPathArrayDataSourceHandle prototypes = topology.GetPrototypes()) {
                info.prototypes = prototypes->GetTypedValue(0.0f);
            }
            if (const HdPathArrayDataSourceHandle locations = topology.GetInstanceLocations()) {
                info.instanceLocations = locations->GetTypedValue(0.0f);
            }
        }
        if (!info.hasTopology) {
            break;
        }

        // The indices depend on the path only through the prototypes it is
        // under, so cache them by that.
        std::vector<int> matching;
        for (size_t i = 0; i < info.prototypes.size(); ++i) {
            if (path.HasPrefix(info.prototypes.AsConst()[i])) {
                matching.push_back(static_cast<int>(i));
            }
        }
        auto [indicesIt, indicesInserted] = info.instanceIndices.try_emplace(std::move(matching));
        if (indicesInserted) {
            HdInstancerTopologySchema topology
                = HdInstancerTopologySchema::GetFromParent(info.source);
            indicesIt->second = topology.ComputeInstanceIndicesForProto(path);
        }

        // Like FromPickHit, stop at an instancer that doesn't draw the
        // prototype.
        if (indicesIt->second.empty()) {
            break;
        }
        levels.push_back({ &info, &indicesIt->second });

        path = instancerPath;
        instancerPath = info.prim.instancer;
    }

    // As HdxPrimOriginInfo: an absolute origin path replaces the path, a
    // relative one is appended, an empty one is skipped.
    const auto append = [](const SdfPath& originPath, SdfPath* path) {
        if (originPath.IsEmpty()) {
            return false;
        }
        *path = originPath.IsAbsolutePath() ? originPath : path->AppendPath(originPath);
        return true;
    };

    // For the current hit, per level (innermost first): its instance id, and
    // that instance's origin path or null.
    std::vector<int>            instanceIds(levels.size());
    std::vector<const SdfPath*> instancePaths(levels.size());

    SdfPathVector paths;
    paths.reserve(instanceIndexes.size());
    for (const int hitInstanceIndex : instanceIndexes) {
        // Split the hit's instance index into one index per level, innermost
        // first. This mimics HdxPrimOriginInfo exactly.
        int instanceIndex = hitInstanceIndex;
        for (size_t d = 0; d < levels.size(); ++d) {
            const VtIntArray& indices = *levels[d].instanceIndices;
            const size_t      n = indices.size();
            const size_t      i = instanceIndex % n;
            instanceIndex /= n;

            const int      instanceId = indices.AsConst()[i];
            InstancerInfo& info = *levels[d].instancer;
            instanceIds[d] = instanceId;
            instancePaths[d] = nullptr;
            if (instanceId >= 0 && instanceId < static_cast<int>(info.instanceLocations.size())) {
                auto [origin, inserted] = info.instanceOriginPaths.try_emplace(instanceId);
                if (inserted) {
                    origin->second
                        = HdPrimOriginSchema::GetFromParent(
                              sceneIndex.GetPrim(info.instanceLocations.AsConst()[instanceId])
                                  .dataSource)
                              .GetOriginPath(scenePath);
                }
                instancePaths[d] = &origin->second;
            }
        }

        // As GetFullPath: instance paths outermost first, then the rprim's own.
        SdfPath fullPath;
        for (size_t d = levels.size(); d-- > 0;) {
            if (instancePaths[d]) {
                append(*instancePaths[d], &fullPath);
            }
        }
        append(rprim.originPath, &fullPath);

        // No primOrigin means the chain created the prim; use its chain path.
        paths.push_back(fullPath.IsEmpty() ? chainPath : fullPath);

        // As ComputeInstancerContext, for the first hit only: each instancer
        // with a primOrigin, outermost first, under the instance paths above.
        if (instancerContext && paths.size() == 1) {
            instancerContext->clear();
            SdfPath prefix;
            for (size_t d = levels.size(); d-- > 0;) {
                SdfPath instancer = prefix;
                if (append(levels[d].instancer->prim.originPath, &instancer)) {
                    instancerContext->emplace_back(instancer, instanceIds[d]);
                }
                if (instancePaths[d]) {
                    append(*instancePaths[d], &prefix);
                }
            }
        }
    }

    return paths;
}

PXR_NAMESPACE_CLOSE_SCOPE
