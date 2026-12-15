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
#ifndef HDVP2_PICK_PASS_CACHE_H
#define HDVP2_PICK_PASS_CACHE_H

#include <pxr/pxr.h>
#include <pxr/usd/sdf/path.h>
#include <pxr/usd/usd/prim.h>
#include <pxr/usd/usd/stage.h>

#include <maya/MApiNamespace.h>
#include <maya/MTypes.h>

#include <unordered_map>

PXR_NAMESPACE_OPEN_SCOPE

/*! \brief  Caches data shared by the pick hits of one selection pass.

    Maya calls getInstancedSelectionPath once for every pick hit. A marquee
    over instances can make thousands of hits on the same render item, and
    each one would otherwise compute the same data again.

    ProxyRenderDelegate clears the cache at the start of each selection pass.
*/
class HdVP2PickPassCache
{
public:
    //! Clears the cache for a new selection pass.
    void clear();

    /*! \brief  Returns the id of the rprim that \p renderItem draws.

        Getting the id means parsing the render item's name as an SdfPath,
        which is slow. All hits on a render item have the same rprim, so the
        id is parsed once per pass and reused.
    */
    const SdfPath& rprimIdOf(const MHWRender::MRenderItem& renderItem);

    /*! \brief  Returns the outermost native instance that \p instanceProxy is
                inside.

        The answer is cached for every path met in the pass. A hit climbs
        from its prim only to the nearest cached path, then checks the paths
        below that on the stage, stopping at the first instance. For a hit on
        /Set/Tree_042/Leaf, where Tree_042 is the instance, the first hit checks
        /Set, then /Set/Tree_042; a hit on /Set/Tree_043/Leaf then climbs to
        /Set and checks only /Set/Tree_043. So a hit costs the same however
        many groups are above the instance.

        This avoids walking up with GetParent, which creates an instance proxy
        UsdPrim at every step, for every hit.

        \param  stage  The stage \p instanceProxy is on.
    */
    UsdPrim outermostInstanceOf(const UsdStageRefPtr& stage, const UsdPrim& instanceProxy);

private:
    //! Rprim ids, by the render item's InternalObjectId.
    std::unordered_map<MUint64, SdfPath> _rprimIds;

    //! The outermost native instance at or above each path outermostInstanceOf
    //! has met, or an invalid prim if there is none.
    std::unordered_map<SdfPath, UsdPrim, SdfPath::Hash> _outermostInstances;
};

PXR_NAMESPACE_CLOSE_SCOPE

#endif // HDVP2_PICK_PASS_CACHE_H
