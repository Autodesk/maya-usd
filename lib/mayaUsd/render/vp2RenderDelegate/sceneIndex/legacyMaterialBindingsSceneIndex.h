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
#ifndef HD_VP2_LEGACY_MATERIAL_BINDINGS_SCENE_INDEX
#define HD_VP2_LEGACY_MATERIAL_BINDINGS_SCENE_INDEX

#include <pxr/base/tf/notice.h>
#include <pxr/imaging/hd/dataSourceLocator.h>
#include <pxr/imaging/hd/filteringSceneIndex.h>
#include <pxr/pxr.h>
#include <pxr/usd/sdf/path.h>
#include <pxr/usd/usd/common.h>
#include <pxr/usd/usd/notice.h>
#include <pxr/usdImaging/usdImaging/types.h>

#include <map>
#include <mutex>

PXR_NAMESPACE_OPEN_SCOPE

TF_DECLARE_REF_PTRS(HdVP2LegacyMaterialBindingsSceneIndex);

/*! \brief  Gives prims that bind a material without applying MaterialBindingAPI the
            materialBindings UsdImagingStageSceneIndex leaves them without.

    UsdImagingDelegate resolved bindings with UsdShadeMaterialBindingAPI::ComputeBoundMaterial,
    whose supportLegacyBindings defaults to true, so a material:binding on a prim that does not
    apply the schema was honored. UsdImagingStageSceneIndex reads bindings only through the API
    schema adapter, chosen from the applied schemas, so such a prim has none and VP2 draws its
    fallback shader.

    This scene index goes ahead of instancing, where prims are still at stage paths, and gives a
    prim that has material:binding... properties but no materialBindings the data source
    UsdImagingMaterialBindingAPIAdapter returns for a prim that applies the schema. Prims that
    apply the schema keep the data USD gave them.

    Workaround: the stage scene index does not ask the adapter to invalidate these prims, so this
    scene index listens to the stage and dirties materialBindings itself; the notices are sent
    from ApplyPendingUpdates. An API schema adapter registered without a schema name would be
    asked about every prim and make the listener unnecessary. This scene index can go once USD
    stops honoring legacy bindings or publishes them for prims that do not apply the schema.

    Collection-based bindings also need CollectionAPI applied to the collection prim; that is
    not changed here.

    \class  HdVP2LegacyMaterialBindingsSceneIndex
*/
class HdVP2LegacyMaterialBindingsSceneIndex final : public HdSingleInputFilteringSceneIndexBase
{
public:
    static HdVP2LegacyMaterialBindingsSceneIndexRefPtr
    New(const HdSceneIndexBaseRefPtr& inputSceneIndex);

    ~HdVP2LegacyMaterialBindingsSceneIndex() override;

    //! \brief  Sets the stage the bindings are read from and listened to. Call before the input
    //!         is populated.
    void SetStage(const UsdStageRefPtr& stage);

    //! \brief  Sends the dirty notices for the edits made since the last call. Call after
    //!         UsdImagingStageSceneIndex::ApplyPendingUpdates.
    void ApplyPendingUpdates();

    HdSceneIndexPrim GetPrim(const SdfPath& primPath) const override;
    SdfPathVector    GetChildPrimPaths(const SdfPath& primPath) const override;

protected:
    HdVP2LegacyMaterialBindingsSceneIndex(const HdSceneIndexBaseRefPtr& inputSceneIndex);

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
    //! The properties edited on each prim, as UsdImagingStageSceneIndex keeps them.
    using PropertyMap = std::map<SdfPath, TfTokenVector>;
    //! What to dirty on each prim.
    using LocatorMap = std::map<SdfPath, HdDataSourceLocatorSet>;

    void _OnObjectsChanged(const UsdNotice::ObjectsChanged& notice, const UsdStageWeakPtr& sender);

    //! Adds what the edits of the given kind dirty to the locators of their prims.
    void _Collect(
        const PropertyMap&                 properties,
        UsdImagingPropertyInvalidationType type,
        LocatorMap*                        locators) const;

    UsdStageWeakPtr _stage;
    TfNotice::Key   _noticeKey;

    //! The edits, collected on whichever thread edited the stage.
    std::mutex  _pendingMutex;
    PropertyMap _pendingResynced;
    PropertyMap _pendingUpdated;
};

PXR_NAMESPACE_CLOSE_SCOPE

#endif
