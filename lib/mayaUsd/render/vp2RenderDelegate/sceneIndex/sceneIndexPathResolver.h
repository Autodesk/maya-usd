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

#include <pxr/imaging/hd/sceneIndex.h>
#include <pxr/pxr.h>
#include <pxr/usd/sdf/path.h>

#include <vector>

PXR_NAMESPACE_OPEN_SCOPE

/*! \brief  Finds the USD prim that each instance of an rprim draws.

    When VP2 picks instances of an rprim, each hit must be turned back into the
    scene path of the USD prim it came from. This class does that the same way
    HdxPrimOriginInfo does, but for many instances of one rprim at once.

    HdxPrimOriginInfo::FromPickHits handles each hit separately. It caches the
    rprim's instancers, but for every hit it reads the instance prim at each
    nesting level again, even though many hits share them. For n instances
    nested d levels deep, that is about n * (d + 1) GetPrim calls: 1,000,000
    calls and ~11 s for the 200,000 instances of StressTest_HierarchyRefs.usda.

    This class reads the rprim, its instancers and each instance prim only once
    per call.
*/
class HdVP2SceneIndexPathResolver
{
public:
    /*! \brief  Finds the USD prim path of each of several instances of one
                rprim.

        \param  sceneIndex       The scene index to read the prims from.
        \param  chainPath        The rprim's path in \p sceneIndex.
        \param  instanceIndexes  The instances, as Hydra numbers them.
        \return One path per entry of \p instanceIndexes, in the same order.
                An entry is \p chainPath when no USD prim is found, because the
                scene index chain created the prim.
    */
    SdfPathVector resolve(
        const HdSceneIndexBase& sceneIndex,
        const SdfPath&          chainPath,
        const std::vector<int>& instanceIndexes) const;
};

PXR_NAMESPACE_CLOSE_SCOPE

#endif // HDVP2_SCENE_INDEX_PATH_RESOLVER_H
