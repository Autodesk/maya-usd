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
#include <unordered_map>
#include <utility>
#include <vector>

PXR_NAMESPACE_OPEN_SCOPE

SdfPathVector HdVP2SceneIndexPathResolver::resolve(
    const HdSceneIndexBase& sceneIndex,
    const SdfPath&          chainPath,
    const std::vector<int>& instanceIndexes) const
{
    const TfToken& scenePath = HdPrimOriginSchemaTokens->scenePath;

    // Data for one instancer above the rprim. With nested instancing there is
    // one per nesting level: levels[0] is the instancer that draws the rprim,
    // levels[1] the one that draws that instancer, and so on, the order
    // FromPickHits walks them in.
    struct Level
    {
        VtIntArray       instanceIndices;   //!< Instances drawing the prototype, in order.
        VtArray<SdfPath> instanceLocations; //!< Each instance's prim path.
        std::unordered_map<int, SdfPath> originPaths; //!< Cached primOrigin of each instance.
    };
    std::vector<Level> levels;

    const HdContainerDataSourceHandle primSource = sceneIndex.GetPrim(chainPath).dataSource;
    const SdfPath                     primOriginPath
        = HdPrimOriginSchema::GetFromParent(primSource).GetOriginPath(scenePath);

    SdfPath                     path = chainPath;
    HdContainerDataSourceHandle source = primSource;

    std::vector<SdfPath> visited { chainPath };
    for (;;) {
        const HdPathArrayDataSourceHandle instancedBy
            = HdInstancedBySchema::GetFromParent(source).GetPaths();
        const VtArray<SdfPath> instancers
            = instancedBy ? instancedBy->GetTypedValue(0.0f) : VtArray<SdfPath>();
        if (instancers.empty() || instancers.AsConst()[0].IsEmpty()) {
            break;
        }
        const SdfPath instancer = instancers.AsConst()[0];
        if (std::find(visited.begin(), visited.end(), instancer) != visited.end()) {
            break;
        }
        visited.push_back(instancer);
        const HdContainerDataSourceHandle instancerSource
            = sceneIndex.GetPrim(instancer).dataSource;

        HdInstancerTopologySchema topology
            = HdInstancerTopologySchema::GetFromParent(instancerSource);
        if (!topology) {
            break;
        }

        // Like FromPickHits, stop at an instancer that doesn't draw the
        // prototype.
        Level level;
        level.instanceIndices = topology.ComputeInstanceIndicesForProto(path);
        if (level.instanceIndices.empty()) {
            break;
        }
        if (const HdPathArrayDataSourceHandle locations = topology.GetInstanceLocations()) {
            level.instanceLocations = locations->GetTypedValue(0.0f);
        }
        levels.push_back(std::move(level));

        path = instancer;
        source = instancerSource;
    }

    // For the current hit, the primOrigin path of its instance at each level,
    // innermost first. Null if the level adds no path.
    std::vector<const SdfPath*> instancePaths(levels.size());

    SdfPathVector scenePaths;
    scenePaths.reserve(instanceIndexes.size());
    for (const int hitInstanceIndex : instanceIndexes) {
        // Split the hit's instance index into one index per level, innermost
        // first. This mimics HdxPrimOriginInfo exactly.
        int instanceIndex = hitInstanceIndex;
        for (size_t d = 0; d < levels.size(); ++d) {
            Level&       level = levels[d];
            const size_t n = level.instanceIndices.size();
            const size_t i = instanceIndex % n;
            instanceIndex /= n;

            const int instanceId = level.instanceIndices.AsConst()[i];
            instancePaths[d] = nullptr;
            if (instanceId >= 0 && instanceId < static_cast<int>(level.instanceLocations.size())) {
                auto [origin, inserted] = level.originPaths.try_emplace(instanceId);
                if (inserted) {
                    origin->second
                        = HdPrimOriginSchema::GetFromParent(
                              sceneIndex.GetPrim(level.instanceLocations.AsConst()[instanceId])
                                  .dataSource)
                              .GetOriginPath(scenePath);
                }
                instancePaths[d] = &origin->second;
            }
        }

        // Build the path as HdxPrimOriginInfo::GetFullPath does: the instance
        // paths, outermost first, then the rprim's own. An absolute path
        // replaces everything before it; a relative path is appended.
        SdfPath    fullPath;
        const auto append = [&fullPath](const SdfPath& originPath) {
            if (originPath.IsEmpty()) {
                return;
            }
            fullPath = originPath.IsAbsolutePath() ? originPath : fullPath.AppendPath(originPath);
        };
        for (size_t d = levels.size(); d-- > 0;) {
            if (instancePaths[d]) {
                append(*instancePaths[d]);
            }
        }
        append(primOriginPath);

        scenePaths.push_back(fullPath.IsEmpty() ? chainPath : fullPath);
    }

    return scenePaths;
}

PXR_NAMESPACE_CLOSE_SCOPE
