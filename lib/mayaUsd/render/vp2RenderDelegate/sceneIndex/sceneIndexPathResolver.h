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
#ifndef HDVP2_SCENE_INDEX_PATH_RESOLVER_H
#define HDVP2_SCENE_INDEX_PATH_RESOLVER_H

#include <pxr/base/vt/array.h>
#include <pxr/imaging/hd/dataSource.h>
#include <pxr/imaging/hd/sceneDelegate.h>
#include <pxr/imaging/hd/sceneIndex.h>
#include <pxr/pxr.h>
#include <pxr/usd/sdf/path.h>

#include <map>
#include <optional>
#include <unordered_map>
#include <vector>

PXR_NAMESPACE_OPEN_SCOPE

/*! \brief  Finds the USD prim that each instance of an rprim draws.

    When VP2 picks instances of an rprim, each hit must be turned back into the
    scene path of the USD prim it came from. This class follows the same rules
    as HdxPrimOriginInfo (FromPickHit, GetFullPath, ComputeInstancerContext),
    but handles many instances of one rprim at once.

    HdxPrimOriginInfo re-reads shared data for every hit: the instance prim at
    each nesting level, and each instancer's instance indices. With n instances
    nested d levels deep, that is about n * (d + 1) GetPrim calls. The indices
    are the costly part: since USD 26.08 they apply the instancer's mask, which
    reads every instance. This class reads each of them once per call, or once
    per selection pass while setCachingEnabled is on.
*/
class HdVP2SceneIndexPathResolver
{
public:
    /*! \brief  Finds the USD prim path of each of several instances of one
                rprim.

        \param  sceneIndex       The scene index to read the prims from.
        \param  chainPath        The rprim's path in \p sceneIndex.
        \param  instanceIndexes  The instances, as Hydra numbers them.
        \param  instancerContext If not null, receives the point instancers
                                 above the first instance, outermost first,
                                 as UsdImagingDelegate lists them.
        \return One path per entry of \p instanceIndexes, in the same order.
                An entry is \p chainPath when no USD prim is found, because the
                scene index chain created the prim.
    */
    SdfPathVector resolve(
        const HdSceneIndexBase& sceneIndex,
        const SdfPath&          chainPath,
        const std::vector<int>& instanceIndexes,
        HdInstancerContext*     instancerContext = nullptr);

    /*! \brief  Keeps instancer data between resolve calls while enabled.

        Each call clears what was kept. While enabled, the scene index must not
        change and resolve must be called from one thread at a time.
    */
    void setCachingEnabled(bool enabled);

private:
    //! An rprim or instancer: what instances it, and where it came from.
    struct InstancedPrim
    {
        SdfPath instancer;  //!< The first instancedBy path; empty if none.
        SdfPath originPath; //!< Its primOrigin scene path.
    };

    //! What resolve reads from an instancer.
    struct InstancerInfo
    {
        HdContainerDataSourceHandle source;
        bool                        hasTopology { false };
        InstancedPrim               prim;
        VtArray<SdfPath>            prototypes;
        VtArray<SdfPath>            instanceLocations;

        //! ComputeInstanceIndicesForProto results, by the prototypes the path
        //! is under; the result depends on nothing else about the path.
        std::map<std::vector<int>, VtIntArray> instanceIndices;

        //! Each instance prim's primOrigin path, by instance id.
        std::unordered_map<int, SdfPath> instanceOriginPaths;
    };

    //! Everything resolve has read, by chain path.
    struct Cache
    {
        std::unordered_map<SdfPath, InstancedPrim, SdfPath::Hash> rprims;
        std::unordered_map<SdfPath, InstancerInfo, SdfPath::Hash> instancers;
    };

    //! Set only while caching is enabled.
    std::optional<Cache> _cache;
};

PXR_NAMESPACE_CLOSE_SCOPE

#endif // HDVP2_SCENE_INDEX_PATH_RESOLVER_H
