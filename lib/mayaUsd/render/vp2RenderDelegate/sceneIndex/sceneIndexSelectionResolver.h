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
#ifndef HDVP2_SCENE_INDEX_SELECTION_RESOLVER_H
#define HDVP2_SCENE_INDEX_SELECTION_RESOLVER_H

#include <pxr/base/vt/array.h>
#include <pxr/imaging/hd/sceneIndex.h>
#include <pxr/imaging/hd/sceneIndexObserver.h>
#include <pxr/imaging/hd/selection.h>
#include <pxr/pxr.h>
#include <pxr/usd/sdf/path.h>

#include <functional>

PXR_NAMESPACE_OPEN_SCOPE

#if PXR_VERSION < 2608
class HdSelectionSchema;
#endif

/*! \brief  Builds the HdSelection VP2 highlights from a USD selection.

    VP2 identifies rprims to highlight by their render index paths, and
    individual instances of a shared rprim by instance ids.

    With instancing, a selected USD path can refer to geometry drawn by a
    shared prototype rprim. UsdImagingSelectionSceneIndex resolves the USD path
    and populates selection data on the affected scene index prims. This class
    records their paths and reads that data to build an HdSelection.

    For each selected USD path, the producer calls these methods in order:
    1. AddSelection(path) on the scene index. This class records the prim
       paths reported by the resulting PrimsDirtied notices.
    2. addSelected() to read the selection data at those paths and add the
       corresponding rprims and instance ids to the HdSelection.
    3. ClearSelection() on the scene index, then forgetRecorded() to discard
       the paths recorded during the clear.

    HdxSelectionSceneIndexObserver does the same, but rebuilds an instancer's
    list of drawn instances for every selected prim, and tracks every prim the
    stage adds. This class builds each list once per AddSelection and reads
    only the prims a selection changes.
*/
class HdVP2SceneIndexSelectionResolver
{
public:
    //! Converts a path in the producer's scene index chain to the render index
    //! path VP2 highlights.
    using ToIndexPathFunction = std::function<SdfPath(const SdfPath&)>;

    HdVP2SceneIndexSelectionResolver() = default;
    HdVP2SceneIndexSelectionResolver(const HdVP2SceneIndexSelectionResolver&) = delete;
    HdVP2SceneIndexSelectionResolver& operator=(const HdVP2SceneIndexSelectionResolver&) = delete;

    /*! \brief  Starts recording which prims change selection on
                \p selectionSceneIndex. Call once, before the first AddSelection.

        \param  toIndexPath  Converts the paths the selection scene index uses
                             to render index paths.
    */
    void
    observe(const HdSceneIndexBaseRefPtr& selectionSceneIndex, ToIndexPathFunction toIndexPath);

#if PXR_VERSION < 2608
    //! Computes the instance ids VP2 highlights for one selection of an
    //! instanced prim.
    using SelectedInstanceIdsFunction = std::function<VtIntArray(const HdSelectionSchema&)>;

    /*! \brief  Sets how instance ids are computed.

        From USD 26.08 this class computes them itself. Before, the producer
        supplies them, because USD 26.05 counts hidden instances that VP2 does
        not draw.
    */
    void setSelectedInstanceIdsFunction(SelectedInstanceIdsFunction selectedInstanceIds);
#endif

    /*! \brief  Adds what the last AddSelection selected to \p result.

        \param  pickedRprim  The selected path, if it is an rprim; empty
                             otherwise. AddSelection selects the whole subtree
                             under a path, but a selected gprim should highlight
                             on its own, so the gprims below it are left out,
                             unless instances of them are selected.
    */
    void addSelected(const SdfPath& pickedRprim, const HdSelectionSharedPtr& result);

    //! Drops the prims recorded since addSelected, such as those
    //! ClearSelection deselects, so the next addSelected doesn't see them.
    void forgetRecorded();

private:
    //! Collects the prims whose selection changed: those the selection scene
    //! index reports dirty selections for.
    class Recorder final : public HdSceneIndexObserver
    {
    public:
        //! Returns the prims recorded since the last call and forgets them.
        SdfPathSet takePrims() { return std::move(_prims); }

        void PrimsAdded(const HdSceneIndexBase&, const AddedPrimEntries&) override { }
        void PrimsRemoved(const HdSceneIndexBase&, const RemovedPrimEntries&) override { }
        void PrimsRenamed(const HdSceneIndexBase&, const RenamedPrimEntries&) override { }
        void PrimsDirtied(const HdSceneIndexBase&, const DirtiedPrimEntries& entries) override;

    private:
        SdfPathSet _prims;
    };

    Recorder               _recorder;
    HdSceneIndexBaseRefPtr _sceneIndex;
    ToIndexPathFunction    _toIndexPath;
#if PXR_VERSION < 2608
    SelectedInstanceIdsFunction _selectedInstanceIds;
#endif
};

PXR_NAMESPACE_CLOSE_SCOPE

#endif // HDVP2_SCENE_INDEX_SELECTION_RESOLVER_H
