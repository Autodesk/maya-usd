//
// Copyright 2019 Autodesk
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
#ifndef PROXY_RENDER_DELEGATE
#define PROXY_RENDER_DELEGATE

#include "renderPassSupport.h"

#include <mayaUsd/base/api.h>
#include <mayaUsd/utils/util.h>

#include <pxr/imaging/hd/engine.h>
#include <pxr/imaging/hd/selection.h>
#include <pxr/imaging/hd/task.h>
#include <pxr/pxr.h>
#include <pxr/usd/sdf/path.h>
#include <pxr/usd/usd/prim.h>
#include <pxr/usdImaging/usdImaging/version.h>

#include <maya/MDagPath.h>
#include <maya/MDrawContext.h>
#include <maya/MFrameContext.h>
#include <maya/MGlobal.h>
#include <maya/MHWGeometryUtilities.h>
#include <maya/MMessage.h>
#include <maya/MObject.h>
#include <maya/MObjectArray.h>
#include <maya/MPxSubSceneOverride.h>
#include <ufe/observer.h>
#include <ufe/path.h>

#include <memory>
#include <set>
#include <unordered_map>
#include <unordered_set>
#include <utility>

// Use the latest MPxSubSceneOverride API
#ifndef OPENMAYA_MPXSUBSCENEOVERRIDE_LATEST_NAMESPACE
#define OPENMAYA_MPXSUBSCENEOVERRIDE_LATEST_NAMESPACE OPENMAYA_MAJOR_NAMESPACE
#endif

#if PXR_VERSION >= 2605
namespace MAYAUSD_NS_DEF {
class GaussianSplatCustomDataListener;
} // namespace MAYAUSD_NS_DEF
#endif

PXR_NAMESPACE_OPEN_SCOPE

class HdRenderDelegate;
class HdRenderIndex;
class HdRprimCollection;
class HdSceneDelegate;
#ifdef MAYAUSD_VP2_RENDER_PASS_FILTER
class HdVP2RenderPassResolver;
#endif
class HdVP2UsdProducer;
class UsdImagingDelegate;
class MayaUsdProxyShapeBase;
class HdxTaskController;

/*! \brief  Enumerations for selection status
 */
enum HdVP2SelectionStatus
{
    kUnselected,        //!< A Rprim is not selected
    kPartiallySelected, //!< A Rprim is partially selected (only applicable for instanced Rprims)
    kFullyActive,       //!< A Rprim is active (meaning fully active for instanced Rprims)
    kFullyLead          //!< A Rprim is lead (meaning fully lead for instanced Rprims)
};

//! Pick resolution behavior to use when the picked object is a point instance.
enum class UsdPointInstancesPickMode
{
    //! The PointInstancer prim that generated the point instance is picked. If
    //! multiple nested PointInstancers are involved, the top-level
    //! PointInstancer is the one picked. If a selection kind is specified, the
    //! traversal up the hierarchy looking for a kind match will begin at that
    //! PointInstancer.
    PointInstancer,
    //! The specific point instance is picked. These are represented as
    //! UsdSceneItems with UFE paths to a PointInstancer prim and a non-negative
    //! instanceIndex for the specific point instance. In this mode, any setting
    //! for selection kind is ignored.
    Instances,
    //! The prototype being instanced by the point instance is picked. If a
    //! selection kind is specified, the traversal up the hierarchy looking for
    //! a kind match will begin at the prototype prim.
    Prototypes
};

enum InstancingType
{
    kNativeInstancing,
    kPointInstancing
};

using InstancePrototypePath = std::pair<SdfPath, InstancingType>;

/*! \brief  USD Proxy rendering routine via VP2 MPxSubSceneOverride

    This drawing routine leverages HdVP2RenderDelegate for synchronization
    of data between scene delegate and VP2. Final rendering is done by VP2
    as part of subscene override mechanism.

    USD Proxy can be rendered in a number of ways and by default we use VP2RenderDelegate.
    Use MAYAUSD_DISABLE_VP2_RENDER_DELEGATE  env variable before loading USD
    plugin to switch to the legacy rendering with draw override approach.
*/
class ProxyRenderDelegate
    : public Autodesk::Maya::OPENMAYA_MPXSUBSCENEOVERRIDE_LATEST_NAMESPACE::MHWRender::
          MPxSubSceneOverride
{
    ProxyRenderDelegate(const MObject& obj);

public:
    MAYAUSD_CORE_PUBLIC
    ~ProxyRenderDelegate() override;

    MAYAUSD_CORE_PUBLIC
    static const MString drawDbClassification;

    //! Display filter (viewport "Show" menu item) controlling whether prims with unloaded
    //! payloads are drawn as their extent bounding box. The classification is deliberately
    //! not shared with any node, so toggling the filter never hides the proxy shape itself.
    MAYAUSD_CORE_PUBLIC
    static const MString payloadBoundsFilterName;
    MAYAUSD_CORE_PUBLIC
    static const MString payloadBoundsFilterLabel;
    MAYAUSD_CORE_PUBLIC
    static const MString payloadBoundsFilterClassification;

    MAYAUSD_CORE_PUBLIC
    static MHWRender::MPxSubSceneOverride* Creator(const MObject& obj);

    MAYAUSD_CORE_PUBLIC
    MHWRender::DrawAPI supportedDrawAPIs() const override;

    MAYAUSD_CORE_PUBLIC
    bool enableUpdateForSelection() const override;

    MAYAUSD_CORE_PUBLIC
    bool requiresUpdate(const MSubSceneContainer& container, const MFrameContext& frameContext)
        const override;

    MAYAUSD_CORE_PUBLIC
    void update(MSubSceneContainer& container, const MFrameContext& frameContext) override;

    MAYAUSD_CORE_PUBLIC
    void
    updateSelectionGranularity(const MDagPath& path, MSelectionContext& selectionContext) override;

    MAYAUSD_CORE_PUBLIC
    bool getInstancedSelectionPath(
        const MRenderItem&   renderItem,
        const MIntersection& intersection,
        MDagPath&            dagPath) const override;

#ifdef MAYA_UPDATE_UFE_IDENTIFIER_SUPPORT
    MAYAUSD_CORE_PUBLIC
    bool
    updateUfeIdentifiers(MHWRender::MRenderItem& renderItem, MStringArray& ufeIdentifiers) override;
#endif

#if defined(USD_IMAGING_API_VERSION) && USD_IMAGING_API_VERSION >= 14
    MAYAUSD_CORE_PUBLIC
    SdfPath GetScenePrimPath(
        const SdfPath&      rprimId,
        int                 instanceIndex,
        HdInstancerContext* instancerContext = nullptr) const;
#else
    MAYAUSD_CORE_PUBLIC
    SdfPath GetScenePrimPath(const SdfPath& rprimId, int instanceIndex) const;
#endif

    SdfPathVector GetScenePrimPaths(const SdfPath& rprimId, std::vector<int> instanceIndexes) const;
    SdfPathVector GetScenePrimPaths(const SdfPath& rprimId, unsigned int instanceCount) const;

    MAYAUSD_CORE_PUBLIC
    void SelectionChanged();

#ifdef MAYA_HAS_DISPLAY_LAYER_API
    MAYAUSD_CORE_PUBLIC
    static void DisplayLayerAdded(MObject& node, void* clientData);

    MAYAUSD_CORE_PUBLIC
    static void DisplayLayerRemoved(MObject& node, void* clientData);

    MAYAUSD_CORE_PUBLIC
    void DisplayLayerMembershipChanged(const MString& memberPath);

    MAYAUSD_CORE_PUBLIC
    void DisplayLayerDirty(MFnDisplayLayer& displayLayer);

    MAYAUSD_CORE_PUBLIC
    void DisplayLayerPathChanged(const Ufe::Path& oldPath, const Ufe::Path& newPath);

    MAYAUSD_CORE_PUBLIC
    void AddDisplayLayerToCache(MObject& displayLayerObj);

    MAYAUSD_CORE_PUBLIC
    void UpdateProxyShapeDisplayLayers();

    MAYAUSD_CORE_PUBLIC
    MObject GetDisplayLayer(const SdfPath& path);

    MAYAUSD_CORE_PUBLIC
    const MObjectArray& GetProxyShapeDisplayLayers() const { return _usdStageDisplayLayers; }
#endif

    MAYAUSD_CORE_PUBLIC
    void ColorPrefsChanged();

    MAYAUSD_CORE_PUBLIC
    void ColorManagementRefresh();

    MAYAUSD_CORE_PUBLIC
    MColor GetWireframeColor();

    MAYAUSD_CORE_PUBLIC
    GfVec3f GetDefaultColor(const TfToken& className);

    // Returns the selection highlight color for a given HdPrim type.
    // If className is empty, returns the lead highlight color.
    MAYAUSD_CORE_PUBLIC
    MColor GetSelectionHighlightColor(const TfToken& className = TfToken());

    MAYAUSD_CORE_PUBLIC
    MColor GetTemplateColor(bool active);

    MAYAUSD_CORE_PUBLIC
    MColor GetReferenceColor();

    MAYAUSD_CORE_PUBLIC
    uint64_t GetFrameCounter() const { return _frameCounter; }

    MAYAUSD_CORE_PUBLIC
    bool NeedTexturedMaterials() const { return _needTexturedMaterials; }

    MAYAUSD_CORE_PUBLIC
    const HdSelection::PrimSelectionState* GetLeadSelectionState(const SdfPath& path) const;

    MAYAUSD_CORE_PUBLIC
    const HdSelection::PrimSelectionState* GetActiveSelectionState(const SdfPath& path) const;

    MAYAUSD_CORE_PUBLIC
    HdVP2SelectionStatus GetSelectionStatus(const SdfPath& path) const;

    MAYAUSD_CORE_PUBLIC
    bool DrawRenderTag(const TfToken& renderTag) const;

    //! \brief  Should prims with unloaded payloads be drawn as their extent bounding box.
    MAYAUSD_CORE_PUBLIC
    bool DrawPayloadBoundingBoxes() const { return _drawPayloadBounds; }

    //! \brief  Returns the UsdImagingDelegate, or nullptr when VP2 is not using one.
    //!
    //! \deprecated VP2 no longer necessarily uses a UsdImagingDelegate as its USD
    //!             producer. Use GetHdSceneDelegate() instead, which works for
    //!             every producer.
    MAYAUSD_CORE_PUBLIC
    UsdImagingDelegate* GetUsdImagingDelegate() const;

    //! \brief  Returns the scene delegate feeding the USD prims of this proxy shape.
    MAYAUSD_CORE_PUBLIC
    HdSceneDelegate* GetHdSceneDelegate() const;

    /*! \brief  Invalidates a prim in the render index.

        Always prefer this over HdChangeTracker::MarkRprimDirty for prims that
        came from the USD producer. Under scene index emulation the change
        tracker cannot reach prims contributed by
        HdRenderIndex::InsertSceneIndex, and marking them is a silent no-op -
        see HdVP2DirtyingSceneIndex.
    */
    MAYAUSD_CORE_PUBLIC
    void MarkRprimDirty(const SdfPath& indexPath, HdDirtyBits bits);

    //! \brief  Sprim equivalent of MarkRprimDirty.
    MAYAUSD_CORE_PUBLIC
    void MarkSprimDirty(const SdfPath& indexPath, HdDirtyBits bits);

    //! Returns the USD prim that the given rprim was populated from (invalid if none).
    MAYAUSD_CORE_PUBLIC
    UsdPrim GetUsdPrim(const SdfPath& rprimId) const;

    MAYAUSD_CORE_PUBLIC
    MDagPath GetProxyShapeDagPath() const;

    // Takes in a path to instanced rprim and returns a path to the correspoding UsdPrim
    MAYAUSD_CORE_PUBLIC
    InstancePrototypePath GetPathInPrototype(const SdfPath& id);

    MAYAUSD_CORE_PUBLIC
    void UpdateInstancingMapEntry(
        const InstancePrototypePath& oldPathInPrototype,
        const InstancePrototypePath& newPathInPrototype,
        const SdfPath&               rprimId);

#ifdef MAYA_NEW_POINT_SNAPPING_SUPPORT
    MAYAUSD_CORE_PUBLIC
    bool SnapToSelectedObjects() const;

    MAYAUSD_CORE_PUBLIC
    bool SnapToPoints() const;
#endif

    static void setLongDurationRendering();

private:
    ProxyRenderDelegate(const ProxyRenderDelegate&) = delete;
    ProxyRenderDelegate& operator=(const ProxyRenderDelegate&) = delete;

    //! \brief The main stages of update
    void _ClearInvalidData(MSubSceneContainer& container);
    void _InitRenderDelegate();
    bool _Populate();
    void _UpdateSceneDelegate();
#ifdef MAYAUSD_VP2_RENDER_PASS_FILTER
    void _UpdateRenderPass();
#endif
    void _Execute(const MHWRender::MFrameContext& frameContext);
    void _PopulateCleanup();

    typedef std::pair<MColor, std::atomic<uint64_t>>  MColorCache;
    typedef std::pair<GfVec3f, std::atomic<uint64_t>> GfVec3fCache;

    bool   _isInitialized();
    void   _PopulateSelection();
    void   _UpdateSelectionStates(bool dirtyAllRprims = false);
    void   _UpdateRenderTags();
    void   _UpdatePayloadBoundsFlag(const MHWRender::MFrameContext& frameContext);
    void   _ClearRenderDelegate();
    MColor _GetDisplayColor(
        MColorCache&  colorCache,
        const char*   colorName,
        bool          colorCorrection,
        const MColor& defaultColor);
#ifdef MAYA_HAS_DISPLAY_LAYER_API
    bool _DirtyUfeSubtree(const Ufe::Path& rootPath);
    bool _DirtyUfeSubtree(const MString& rootStr);
    void _DirtyUsdSubtree(const UsdPrim& prim);
#endif
    void _RequestRefresh();
    SdfPathVector
    _GetFilteredRprims(HdRprimCollection const& collection, TfTokenVector const& renderTags);

    void ComputeCombinedDisplayStyles(const unsigned int newDisplayStyle);

    /*! \brief  Hold all data related to the proxy shape.

        In addition to holding data read from the proxy shape, ProxyShapeData tracks when data read
        from the proxy shape changes. For simple numeric types cache the last value read from
        _proxyShape & compare to the current value. For complicated types we keep a version number
        of the last value we read to make fast comparisons.
    */
    class ProxyShapeData
    {
        const MayaUsdProxyShapeBase* const _proxyShape { nullptr }; //!< DG proxy shape node
        const MDagPath _proxyDagPath; //!< DAG path of the proxy shape (assuming no DAG instancing)
        UsdStageRefPtr _usdStage;     //!< USD stage pointer
        size_t         _excludePrimsVersion {
            0
        }; //!< Last version of exluded prims used during render index populate
        size_t _usdStageVersion { 0 }; //!< Last version of stage used during render index populate
        bool   _drawRenderPurpose {
            false
        }; //!< Should the render delegate draw rprims with the "render" purpose
        bool _drawProxyPurpose {
            false
        }; //!< Should the render delegate draw rprims with the "proxy" purpose
        bool _drawGuidePurpose {
            false
        }; //!< Should the render delegate draw rprims with the "guide" purpose
    public:
        ProxyShapeData(const MayaUsdProxyShapeBase* proxyShape, const MDagPath& proxyDagPath);
        const MayaUsdProxyShapeBase* ProxyShape() const;
        const MDagPath&              ProxyDagPath() const;
        UsdStageRefPtr               UsdStage() const;
        void                         UpdateUsdStage();
        bool                         IsUsdStageUpToDate() const;
        void                         UsdStageUpdated();
        bool                         IsExcludePrimsUpToDate() const;
        void                         ExcludePrimsUpdated();
        void                         UpdatePurpose(
                                    bool* drawRenderPurposeChanged,
                                    bool* drawProxyPurposeChanged,
                                    bool* drawGuidePurposeChanged);
        bool DrawRenderPurpose() const;
        bool DrawProxyPurpose() const;
        bool DrawGuidePurpose() const;
    };
    std::unique_ptr<ProxyShapeData> _proxyShapeData;

    // USD & Hydra Objects
    HdEngine _engine; //!< Hydra engine responsible for running synchronization between scene
                      //!< delegate and VP2RenderDelegate
    HdTaskSharedPtrVector
        _dummyTasks; //!< Dummy task to bootstrap data preparation inside Hydra engine

    std::unique_ptr<HdRenderDelegate> _renderDelegate; //!< VP2RenderDelegate
    std::unique_ptr<HdRenderIndex> _renderIndex; //!< Flattened representation of client scene graph
    std::unique_ptr<HdxTaskController>
        _taskController; //!< Task controller necessary for execution with hydra engine (we don't
                         //!< really need it, but there doesn't seem to be a way to get
                         //!< synchronization running without it)
    std::unique_ptr<HdVP2UsdProducer> _producer; //!< Source of the USD scene data

    //! Reads the collections of the render pass the viewport previews, which is
    //! the one bound to the active render layer of the stage of this proxy
    //! shape. Lives as long as the producer it feeds.
#ifdef MAYAUSD_VP2_RENDER_PASS_FILTER
    std::unique_ptr<HdVP2RenderPassResolver> _renderPassResolver;
    //! Version of the active render pass function the resolver was last given the answer of.
    size_t _activeRenderPassVersion { 0 };
#endif

    const MHWRender::MFrameContext* _currentFrameContext = nullptr;
    std::map<TfToken, uint64_t>     _combinedDisplayStyles;
    bool                            _needTexturedMaterials = false;

    // maps from a path in USD prototype to the corresponding rprim paths
    std::multimap<InstancePrototypePath, SdfPath> _instancingMap;

    bool _isPopulated {
        false
    }; //!< If false, the producer wasn't populated yet within render index
#if PXR_VERSION >= 2605
    //! Re-syncs the Gaussian splat rprims whose customData changed. Lives while populated.
    std::unique_ptr<MAYAUSD_NS::GaussianSplatCustomDataListener> _splatCustomDataListener;
#endif
    bool _selectionChanged { true };   //!< Whether there is any selection change or not
    bool _colorPrefsChanged { false }; //!< Whether there is any color preferences change or not
    bool _refreshRequested { false };  //!< True when a refresh has been requested.

#ifdef MAYA_HAS_DISPLAY_LAYER_API
    using NodeHandleToCallbackIdMap = UsdMayaUtil::MObjectHandleUnorderedMap<MCallbackId>;

    MCallbackId               _mayaDisplayLayerAddedCallbackId { 0 };
    MCallbackId               _mayaDisplayLayerRemovedCallbackId { 0 };
    MCallbackId               _mayaDisplayLayerMembersCallbackId { 0 };
    NodeHandleToCallbackIdMap _mayaDisplayLayerDirtyCallbackIds;

    // for performace reasons we need to cache display layers' info
    bool                       _usdStageDisplayLayersDirty = false;
    MObjectArray               _usdStageDisplayLayers;
    std::map<SdfPath, MObject> _usdPathToDisplayLayerMap;
#endif

    std::vector<MCallbackId> _mayaColorPrefsCallbackIds;
    std::vector<MCallbackId> _mayaColorManagementCallbackIds;

#ifdef MAYA_NEW_POINT_SNAPPING_SUPPORT
    bool _selectionModeChanged { true }; //!< Whether the global selection mode has changed
    bool _snapToPoints { false };        //!< Whether point snapping is enabled or not
    bool _snapToSelectedObjects {
        false
    }; //!< Whether point snapping should snap to selected objects
#endif

    std::mutex _mayaCommandEngineMutex;
    uint64_t   _frameCounter { 0 };

    // The name of the currently used color space
    MString _colorTransformId;

    MColorCache  _wireframeColorCache { MColor(), 0 };
    MColorCache  _activeMeshColorCache { MColor(), 0 };
    MColorCache  _activeCurveColorCache { MColor(), 0 };
    MColorCache  _activePointsColorCache { MColor(), 0 };
    MColorCache  _leadColorCache { MColor(), 0 };
    MColorCache  _activeTemplateColorCache { MColor(), 0 };
    MColorCache  _dormantTemplateColorCache { MColor(), 0 };
    MColorCache  _referenceColorCache { MColor(), 0 };
    GfVec3fCache _dormantCurveColorCache { GfVec3f(), 0 };
    GfVec3fCache _dormantPointsColorCache { GfVec3f(), 0 };

    //! A collection of Rprims to prepare render data for specified reprs
    std::unique_ptr<HdRprimCollection> _defaultCollection;

    // Version Id values saved from the last time we queried the HdChangeTracker.
    // These values are initialized to 1 in HdChangeTracker
    struct HdChangeTrackerVersions
    {
        //! The render tag version the last time _Execute was called
        unsigned int _renderTag { 0 };
        //! The visibility change count the last time _Execute was called
        unsigned int _visibility { 0 };
        //! The combined instancer index version and instance index change count the last time
        //! _Execute was called
        unsigned int _instanceIndex { 0 };
#ifdef USD_HAS_TRACKER_INSTANCE_COUNT
        //! The instance count the last time _Execute was called
        unsigned int _instanceCount { 0 };
#endif

        void sync(const HdChangeTracker& tracker)
        {
            _renderTag = tracker.GetRenderTagVersion();
            _visibility = tracker.GetVisibilityChangeCount();
            _instanceIndex = tracker.GetInstancerIndexVersion();
#ifdef USD_HAS_TRACKER_INSTANCE_COUNT
            _instanceCount = tracker.GetInstanceIndicesChangeCount();
#endif
        }

        bool renderTagValid(const HdChangeTracker& tracker) const
        {
            return _renderTag == tracker.GetRenderTagVersion();
        }

        bool visibilityValid(const HdChangeTracker& tracker) const
        {
            return _visibility == tracker.GetVisibilityChangeCount();
        }

        bool instanceIndexValid(const HdChangeTracker& tracker) const
        {
            return _instanceIndex == tracker.GetInstancerIndexVersion()
#ifdef USD_HAS_TRACKER_INSTANCE_COUNT
                && _instanceCount == tracker.GetInstanceIndicesChangeCount()
#endif
                ;
        }

        void reset()
        {
            _renderTag = 0;
            _visibility = 0;
            _instanceIndex = 0;
#ifdef USD_HAS_TRACKER_INSTANCE_COUNT
            _instanceCount = 0;
#endif
        }
    };
    HdChangeTrackerVersions _changeVersions;
    bool                    _taskRenderTagsValid {
        false
    }; //!< If false the render tags on the dummy render task are not the minimum set of tags.

    //! Draw unloaded payloads as bounding boxes. Follows the payload bounds display filter.
    //! It can only be applied to the scene delegate before the first populate, so a change
    //! forces the render delegate to be rebuilt.
    bool _drawPayloadBounds { true };
    bool _payloadBoundsChanged { false };

    MHWRender::DisplayStatus _displayStatus {
        MHWRender::kNoStatus
    };                                     //!< The display status of the proxy shape
    HdSelectionSharedPtr _leadSelection;   //!< A collection of Rprims being lead selection
    HdSelectionSharedPtr _activeSelection; //!< A collection of Rprims being active selection

    //! Observer to listen to UFE changes
    Ufe::Observer::Ptr _observer;

    //! Adjustment mode for global selection list: ADD, REMOVE, REPLACE, XOR
    MGlobal::ListAdjustment _globalListAdjustment;

    //! Token of the Kind to be selected from viewport. If it empty, select the exact prims.
    TfToken _selectionKind;

    //! Pick resolution behavior to use when the picked object is a point instance.
    UsdPointInstancesPickMode _pointInstancesPickMode;

    //! Per-pass cache of native-instancing scene-path resolution (instance ->
    //! USD path, per Rprim). First hit caches only that instance; a 2nd distinct
    //! hit batch-resolves the rest. Point instancers use _perHitResolvedRprims.
    mutable std::unordered_map<
        PXR_NS::SdfPath,
        std::unordered_map<int, PXR_NS::SdfPath>,
        PXR_NS::SdfPath::Hash>
        _instancePathBatchCache;

    //! Rprims already fully batch-resolved this pass, so we don't batch again.
    mutable std::unordered_set<PXR_NS::SdfPath, PXR_NS::SdfPath::Hash> _fullyBatchedRprims;

    //! Rprims whose first hit reported a non-empty instancer context (point
    //! instancing); resolved per-hit so the top-level instancer path used by the
    //! "Instances"/"PointInstancer" pick modes is preserved. Cleared each pass.
    mutable std::unordered_set<PXR_NS::SdfPath, PXR_NS::SdfPath::Hash> _perHitResolvedRprims;

    //! Resolved (USD path, instance index) pairs already turned into a UFE item
    //! and appended this pass. Many pick hits resolve to the same prim, and
    //! Ufe::NamedSelection de-duplicates appends, so we skip the redundant
    //! createItem + append for repeats. Cleared each pass.
    mutable std::set<std::pair<PXR_NS::SdfPath, int>> _appendedSelectionItems;
};

/*! \brief  Is this object properly initialized and can start receiving updates. Once this is done,
 * render index needs to be populated and then we rely on change tracker.
 */
inline bool ProxyRenderDelegate::_isInitialized() { return (_producer != nullptr); }

PXR_NAMESPACE_CLOSE_SCOPE

#endif
