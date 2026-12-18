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
#ifndef HD_VP2_RENDER_PASS_RESOLVER
#define HD_VP2_RENDER_PASS_RESOLVER

#include "renderPassSupport.h"

#ifdef MAYAUSD_VP2_RENDER_PASS_FILTER

#include "sceneIndex/renderPassSceneIndex.h"

#include <pxr/base/tf/notice.h>
#include <pxr/base/tf/weakBase.h>
#include <pxr/pxr.h>
#include <pxr/usd/sdf/path.h>
#include <pxr/usd/usd/notice.h>
#include <pxr/usd/usd/prim.h>
#include <pxr/usd/usd/stage.h>

#include <atomic>

PXR_NAMESPACE_OPEN_SCOPE

/*! \brief  Reads the collections of the render pass a proxy shape previews, and
            tells when they have to be read again.

    HdVP2RenderPassSceneIndex filters on path expressions. This turns the four
    collections of a UsdRenderPass into such expressions, the way
    UsdImagingCollectionAPIAdapter does for Hydra, so a collection authored with
    includes, excludes and includeRoot works as well as one authored with a
    membership expression. It reads the stage rather than the scene index,
    because UsdImagingDelegate publishes no prim for a render pass.

    The resolver is dirty whenever the stage changes in a way that could change
    the result: the pass prim appears, disappears or is resynced, or one of the
    collections the pass is made of is edited. Those are its own four, and the
    ones they include, directly or through others, wherever they are on the
    stage. An edit of any other collection is ignored.

    \class  HdVP2RenderPassResolver
*/
class HdVP2RenderPassResolver : public TfWeakBase
{
public:
    HdVP2RenderPassResolver() = default;
    ~HdVP2RenderPassResolver();

    HdVP2RenderPassResolver(const HdVP2RenderPassResolver&) = delete;
    HdVP2RenderPassResolver& operator=(const HdVP2RenderPassResolver&) = delete;

    /*! \brief  Sets the render pass to resolve.

        \param  stage The stage of the proxy shape. May be null.
        \param  passPath Path of the render pass on that stage. Empty for none.
                The prim need not exist yet, nor be a render pass: nothing is
                filtered until it is one.
    */
    void SetRenderPass(const UsdStageRefPtr& stage, const SdfPath& passPath);

    //! \brief  Whether Resolve would return something else than it last did.
    bool IsDirty() const { return _dirty; }

    /*! \brief  Whether the stage changed, since last asked, in a way that can
                change which render pass it previews: its layers or the
                metadata of its root layer, where the render layers and the
                active one are kept. The caller then sets the render pass again.
    */
    bool ConsumeRenderPassChange() { return _renderPassChanged.exchange(false); }

    /*! \brief  Reads the collections of the render pass, and clears the dirty state.

        \param  changed If given, set to whether the collections are not the
                ones it last returned. They are not on the first call only if
                there is a render pass.
    */
    HdVP2RenderPassCollections Resolve(bool* changed = nullptr);

    //! \brief  The collections of a render pass prim, on the paths of its stage.
    //!         Inactive if the prim is not a valid UsdRenderPass.
    static HdVP2RenderPassCollections ComputeCollections(const UsdPrim& passPrim);

    /*! \brief  The expression of one of the collections of a render pass.

        A collection the prim does not have, as the versions of UsdRenderPass
        that lack some of them, is one nobody authored: a visibility collection
        (renderVisibility, cameraVisibility) then includes everything, and
        the others nothing. One it has and that includes nothing is empty.
    */
    static SdfPathExpression ComputeCollectionExpression(const UsdPrim& prim, const TfToken& name);

    //! \brief  The same collections for a scene whose prims are all under a
    //!         prefix, as the ones of a UsdImagingDelegate are.
    static HdVP2RenderPassCollections
    Rebase(const HdVP2RenderPassCollections& collections, const SdfPath& prefix);

private:
    void _OnObjectsChanged(const UsdNotice::ObjectsChanged& notice);

    UsdStageWeakPtr _stage;
    SdfPath         _passPath;

    //! The collections the last result was made of: the four of the pass, and
    //! the ones they include. Like _passPath, written by the viewport update
    //! and read when the stage notifies, both on the main thread.
    SdfPathSet _dependencies;

    //! What Resolve last returned.
    HdVP2RenderPassCollections _resolved;

    TfNotice::Key     _objectsChangedKey;
    std::atomic<bool> _dirty { false };
    std::atomic<bool> _renderPassChanged { false };
};

PXR_NAMESPACE_CLOSE_SCOPE

#endif // MAYAUSD_VP2_RENDER_PASS_FILTER

#endif
