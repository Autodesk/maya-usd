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

#include <maya/MApiNamespace.h>

#include <unordered_map>

PXR_NAMESPACE_OPEN_SCOPE

/*! \brief  Caches data that the pick hits of one selection pass share.

    Maya calls getInstancedSelectionPath once per pick hit, and a marquee hits
    an instanced render item once per drawn instance. Without a cache, every
    hit on the same render item would recompute the same data.

    ProxyRenderDelegate clears the cache at the start of every selection pass.
*/
class HdVP2PickPassCache
{
public:
    //! Clears the cache for a new selection pass.
    void clear();

    /*! \brief  Returns the id of the rprim that \p renderItem draws.

        The id comes from the render item's name, and parsing it is a full
        SdfPath parse. Every hit on a render item has the same rprim, so the
        id is parsed once per pass and cached by the item's InternalObjectId.
    */
    const SdfPath& rprimIdOf(const MHWRender::MRenderItem& renderItem);

private:
    std::unordered_map<int, SdfPath> _rprimIds;
};

PXR_NAMESPACE_CLOSE_SCOPE

#endif // HDVP2_PICK_PASS_CACHE_H
