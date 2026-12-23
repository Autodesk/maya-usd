//
// Copyright 2024 Pixar
//
// Licensed under the terms set forth in the LICENSE.txt file available at
// https://openusd.org/license.
//
// Modifications copyright 2026 Autodesk
//
// The change processing is derived from the hdPrman render pass scene index
// (renderPassVisibilityAndMatteSceneIndexPlugin.cpp) and from
// HdsiRenderPassPruneSceneIndex.
//
#ifndef HD_VP2_RENDER_PASS_SCENE_INDEX
#define HD_VP2_RENDER_PASS_SCENE_INDEX

#include "../renderPassSupport.h"

#ifdef MAYAUSD_VP2_RENDER_PASS_FILTER

// Needs USD 24.05; the filter is only built for 24.08+ (see renderPassSupport.h).
#include <pxr/imaging/hd/collectionExpressionEvaluator.h>
#include <pxr/imaging/hd/filteringSceneIndex.h>
#include <pxr/pxr.h>
#include <pxr/usd/sdf/path.h>
#include <pxr/usd/sdf/pathExpression.h>

#include <functional>
#include <optional>

PXR_NAMESPACE_OPEN_SCOPE

TF_DECLARE_REF_PTRS(HdVP2RenderPassSceneIndex);

/*! \brief  The collections of a UsdRenderPass, as path expressions over the
            paths of the scene index the filter reads.

    A default-constructed value means no render pass: nothing is filtered.
*/
struct HdVP2RenderPassCollections
{
    //! Whether a render pass applies at all. When false, the expressions are ignored.
    bool active { false };

    //! Prims matching it, and their descendants, are removed.
    SdfPathExpression prune;

    //! Renderable prims that do not match are hidden. Since the default of a
    //! UsdRenderPass includes everything, an empty expression hides everything.
    SdfPathExpression renderVisibility;

    //! Renderable prims that do not match are hidden. The viewport is the
    //! camera's view, so it has the same effect as renderVisibility.
    SdfPathExpression cameraVisibility;

    //! Geometry matching it is drawn with a constant matte colour.
    SdfPathExpression matte;

    bool operator==(const HdVP2RenderPassCollections& other) const
    {
        if (!active && !other.active) {
            return true;
        }
        return active == other.active && prune == other.prune
            && renderVisibility == other.renderVisibility
            && cameraVisibility == other.cameraVisibility && matte == other.matte;
    }
    bool operator!=(const HdVP2RenderPassCollections& other) const { return !(*this == other); }
};

/*! \brief  Applies the collections of a UsdRenderPass to what VP2 draws.

    OpenUSD only ships a public scene index for the prune collection
    (HdsiRenderPassPruneSceneIndex); the ones for the other collections are
    private to Storm and hdPrman, and all of them are added through the
    renderer plugin chain, which HdVP2RenderDelegate does not get. They also
    read the pass from the scene, where UsdImagingDelegate puts none. So this
    one is given the collections directly, by HdVP2RenderPassResolver, and works
    the same wherever it is placed: in the scene index chain of
    HdVP2SceneIndexProducer, or over the emulated prims of
    HdVP2UsdImagingDelegateProducer.

    - prune: matching prims and their descendants are removed.
    - renderVisibility and cameraVisibility: gprims and lights that do not
      match are made invisible. A render pass can only hide.
    - matte: matching geometry loses its material and gets a constant
      displayColor, so the fallback shader draws it in the matte colour. Its
      geom subsets lose their material too, as they would draw their faces
      with it whatever the prim itself binds.

    The expressions are matched against the paths of the input scene, which
    the prototypes instances are drawn from are not at. Instances are filtered
    by the path of the instance instead, each as a whole:

    - Native instances are filtered one by one. Where they are still prims of
      their own, ahead of the scene indices that turn them into instancers,
      the filter removes those prims (see SetFiltersBeforeInstancing).
      Where they are not, and the scene can tell where the instances of an
      instancer are, it masks them in the instancer (see SetNativeInstanceFns).
    - The prototypes of any other instancer (a point instancer) are hidden
      when neither they nor their instancer are in the visibility collections.

    An instance draws a prototype it shares, so a part of one instance cannot
    be shown or hidden alone: only the path of the instance counts, not the
    paths under it. With an instance at /foo/bar, a visibility collection that
    has /foo/bar/baz but not /foo/bar hides the whole instance, and one that
    has /foo/bar but not /foo/bar/baz shows all of it.

    The matte collection does not apply to instances.

    \class  HdVP2RenderPassSceneIndex
*/
class HdVP2RenderPassSceneIndex final : public HdSingleInputFilteringSceneIndexBase
{
public:
    static HdVP2RenderPassSceneIndexRefPtr New(const HdSceneIndexBaseRefPtr& inputSceneIndex);

    /*! \brief  Replaces the collections, and notifies of every prim this adds,
                removes or changes.

        Removing prims destroys their rprims, so call it outside
        HdRenderIndex::SyncAll. Does nothing if the collections are unchanged.
    */
    void SetCollections(const HdVP2RenderPassCollections& collections);

    const HdVP2RenderPassCollections& GetCollections() const { return _state.collections; }

    using PathPredicate = std::function<bool(const SdfPath&)>;

    //! Gives the path of each of the instances an instancer draws, in the order
    //! of the instance indices of one of its prototypes, given how many they
    //! are. Empty if the instancer has no path for its instances.
    using InstancePathsFn = std::function<
        SdfPathVector(const SdfPath& instancerPath, const SdfPath& prototypePath, size_t count)>;

    /*! \brief  For an input scene whose instancers do not say where their
                instances are (instancerTopology.instanceLocations), as the
                ones of UsdImagingDelegate, which also puts the instancer of
                native instances at the path of the first of them.

        \param  isNativeInstance True for the path of a native instance, of its
                instancer, and of the prims under them. Such a prim is only
                pruned as a prim when one of the ancestors of the instance is:
                otherwise pruning the first instance would remove them all.
        \param  instancePaths The paths of the instances of an instancer.

        Set them before the first collections: it sends no notice.
    */
    void SetNativeInstanceFns(PathPredicate isNativeInstance, InstancePathsFn instancePaths)
    {
        _state.isNativeInstance = std::move(isNativeInstance);
        _state.instancePaths = std::move(instancePaths);
    }

    /*! \brief  For a filter placed ahead of the scene indices that turn native
                instances into instancers, where each is still a prim at its own
                path. It then only filters what cannot be once they are: it
                prunes, and it removes the native instances that are not in the
                visibility collections, as nothing of a prim that draws nothing
                is left to hide. Everything else is left to a filter placed
                after instancing.

        Set it before the first collections: it sends no notice.
    */
    void SetFiltersBeforeInstancing(bool beforeInstancing)
    {
        _state.beforeInstancing = beforeInstancing;
    }

    HdSceneIndexPrim GetPrim(const SdfPath& primPath) const override;
    SdfPathVector    GetChildPrimPaths(const SdfPath& primPath) const override;

protected:
    HdVP2RenderPassSceneIndex(const HdSceneIndexBaseRefPtr& inputSceneIndex);

    void _PrimsAdded(
        const HdSceneIndexBase&                       sender,
        const HdSceneIndexObserver::AddedPrimEntries& entries) override;

    void _PrimsRemoved(
        const HdSceneIndexBase&                         sender,
        const HdSceneIndexObserver::RemovedPrimEntries& entries) override;

    void _PrimsDirtied(
        const HdSceneIndexBase&                         sender,
        const HdSceneIndexObserver::DirtiedPrimEntries& entries) override;

private:
    struct _State
    {
        HdVP2RenderPassCollections collections;

        // An expression without an evaluator matches nothing.
        std::optional<HdCollectionExpressionEvaluator> pruneEval;
        std::optional<HdCollectionExpressionEvaluator> renderVisibilityEval;
        std::optional<HdCollectionExpressionEvaluator> cameraVisibilityEval;
        std::optional<HdCollectionExpressionEvaluator> matteEval;

        // See SetNativeInstanceFns and SetFiltersBeforeInstancing.
        PathPredicate   isNativeInstance;
        InstancePathsFn instancePaths;
        bool            beforeInstancing { false };

        void Compile(const HdSceneIndexBaseRefPtr& sceneIndex);

        //! Whether the prim is removed: it or one of its ancestors is in the
        //! prune collection.
        bool IsPruned(const SdfPath& primPath) const { return _MatchesPrune(primPath, true); }
        //! Whether the prim is in the prune collection itself, and removed for it.
        bool IsPruneRoot(const SdfPath& primPath) const;
        //! Whether the filter can remove prims at all.
        bool Removes() const { return pruneEval || (beforeInstancing && collections.active); }
        //! Whether the prim is removed: pruned, or, before instancing, a
        //! native instance that is not in the visibility collections.
        bool IsRemoved(const SdfPath& primPath, const HdSceneIndexBaseRefPtr& sceneIndex) const;
        //! The same for a prim none of whose ancestors is removed.
        bool IsRemovalRoot(const SdfPath& primPath, const HdSceneIndexBaseRefPtr& sceneIndex) const;
        bool _IsHiddenNativeInstance(
            const SdfPath&                primPath,
            const HdSceneIndexBaseRefPtr& sceneIndex) const;
        bool IsHidden(
            const SdfPath&                primPath,
            const HdSceneIndexPrim&       prim,
            const HdSceneIndexBaseRefPtr& sceneIndex) const;
        //! Whether a path is in both visibility collections.
        bool IsVisiblePath(const SdfPath& path) const;
        //! The instancer topology to lay over the one of an instancer, to mask
        //! its filtered instances. Null if none is.
        HdContainerDataSourceHandle
        InstanceMask(const SdfPath& instancerPath, const HdSceneIndexPrim& instancer) const;

        bool _MatchesPrune(const SdfPath& path, bool exemptNativeInstances) const;
        bool
             _FiltersEachInstance(SdfPath instancerPath, const HdSceneIndexBaseRefPtr& sceneIndex) const;
        bool IsMatte(const SdfPath& primPath, const HdSceneIndexPrim& prim) const;
        //! A geom subset of a matte prim, which must not keep its own material.
        bool IsMatteSubset(
            const SdfPath&                primPath,
            const HdSceneIndexPrim&       prim,
            const HdSceneIndexBaseRefPtr& sceneIndex) const;
    };

    _State _state;
};

PXR_NAMESPACE_CLOSE_SCOPE

#endif // MAYAUSD_VP2_RENDER_PASS_FILTER

#endif
