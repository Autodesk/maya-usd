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
#ifndef HDVP2_GAUSSIAN_SPLAT_H
#define HDVP2_GAUSSIAN_SPLAT_H

#include "gaussianSplatViewCore.h"
#include "mayaPrimCommon.h"
#include "renderDelegate.h"
#include "shader.h"

#include <pxr/base/gf/vec4f.h>
#include <pxr/base/tf/token.h>
#include <pxr/base/vt/array.h>
#include <pxr/imaging/hd/enums.h>
#include <pxr/imaging/hd/rprim.h>
#include <pxr/imaging/hd/sceneDelegate.h>
#include <pxr/pxr.h>

#include <maya/MHWGeometry.h>

#include <memory>
#include <string>
#include <vector>

namespace MAYAUSD_NS_DEF {

/*! \brief  HdVP2GaussianSplat-specific data shared among all its draw items.
    \class  HdVP2GaussianSplatSharedData
*/
struct HdVP2GaussianSplatSharedData
{
    //! Splat centers in local space.
    PXR_NS::VtVec3fArray _points;

    //! Linear scales, one per splat. Empty when not authored or shorter than the splat count.
    PXR_NS::VtVec3fArray _scales;

    //! Orientation quaternions stored x, y, z, w, one per splat. Same rule as the scales.
    PXR_NS::VtArray<PXR_NS::GfVec4f> _orientations;

    //! Opacities in 0..1, one per splat. Same rule as the scales.
    PXR_NS::VtFloatArray _opacities;

    //! Spherical harmonics coefficients, (degree + 1)^2 per splat. Empty when not authored. Only
    //! the first coefficient of each splat (band 0) is used.
    PXR_NS::VtVec3fArray _shCoeffs;

    //! The colorSpace metadata of the coefficients attribute. Empty when not authored (sRGB).
    std::string _colorSpace;

    //! Sort metric from the UsdVol sortingModeHint. It has no dirty bit, so it is read on every
    //! Sync.
    GaussianSplatViewCore::SortMode _sortMode = GaussianSplatViewCore::SortMode::ZDepth;

    //! Position buffer of the Rprim to be shared among all its draw items.
    std::unique_ptr<MHWRender::MVertexBuffer> _positionsBuffer;

    //! Render item color buffer - use when updating data
    std::unique_ptr<MHWRender::MVertexBuffer> _colorBuffer;

    //! Scale stream (float3), orientation stream (float4) and opacity stream (float1) of the
    //! geometry shader. All are sized to the splat count.
    std::unique_ptr<MHWRender::MVertexBuffer> _scaleBuffer;
    std::unique_ptr<MHWRender::MVertexBuffer> _orientationBuffer;
    std::unique_ptr<MHWRender::MVertexBuffer> _opacityBuffer;

    //! Render tag of the Rprim.
    PXR_NS::TfToken _renderTag;
};

/*! \brief  VP2 representation of Hydra particleField (3D Gaussian splat) prims.
    \class  HdVP2GaussianSplat

    Each splat is drawn as a screen-aligned Gaussian footprint shaped by its scale, orientation
    and opacity, colored from the first spherical harmonics coefficient. The pre-draw callback of
    the shared splat shader sorts the splats back to front for each view.
*/
class HdVP2GaussianSplat final
    : public PXR_NS::HdRprim
    , public PXR_NS::MayaUsdRPrim
{
public:
    HdVP2GaussianSplat(
        PXR_NS::HdVP2RenderDelegate* delegate,
        const PXR_NS::SdfPath&       id
#if defined(HD_API_VERSION) && HD_API_VERSION >= 36
    );
#else
        ,
        const PXR_NS::SdfPath& instancerId = PXR_NS::SdfPath());
#endif

    //! Destructor. Removes the render items from the registry of the pre-draw callback.
    ~HdVP2GaussianSplat() override;

    void Sync(
        PXR_NS::HdSceneDelegate* delegate,
        PXR_NS::HdRenderParam*   renderParam,
        PXR_NS::HdDirtyBits*     dirtyBits,
        const PXR_NS::TfToken&   reprToken) override;

    PXR_NS::HdDirtyBits GetInitialDirtyBitsMask() const override;

    const PXR_NS::TfTokenVector& GetBuiltinPrimvarNames() const override;

protected:
    PXR_NS::HdDirtyBits _PropagateDirtyBits(PXR_NS::HdDirtyBits bits) const override;

    void _InitRepr(const PXR_NS::TfToken& reprToken, PXR_NS::HdDirtyBits* dirtyBits) override;

    PXR_NS::TfToken& _RenderTag() override { return _splatSharedData._renderTag; }

private:
    void _UpdateRepr(PXR_NS::HdSceneDelegate* sceneDelegate, const PXR_NS::TfToken& reprToken);

    void _UpdateDrawItem(PXR_NS::HdSceneDelegate* sceneDelegate, PXR_NS::HdVP2DrawItem* drawItem);

    void _ReadSplatData(PXR_NS::HdSceneDelegate* sceneDelegate);

    void _UpdateColorBuffer();

    void _UpdateShapeBuffers();

    void _UpdateSplatData(bool primvarDirty);

    MHWRender::MRenderItem*
    _CreateSplatRenderItem(const MString& name, MHWRender::MGeometry::DrawMode drawMode) const;

    enum DirtyBits : PXR_NS::HdDirtyBits
    {
        DirtySelectionHighlight = PXR_NS::MayaUsdRPrim::DirtySelectionHighlight
    };

    //! Shared data for all draw items of the Rprim
    HdVP2GaussianSplatSharedData _splatSharedData;

    //! The immutable data last built by Sync (worker). Commit lambdas capture it and register it
    //! for the pre-draw callback on the main thread.
    std::shared_ptr<const GaussianSplatViewCore::SplatData> _latestSplatData;

    //! MRenderItem::InternalObjectId of the splat items, recorded when they are created. The
    //! destructor removes them from the registry of the pre-draw callback without touching the
    //! items, which can be destroyed before the Rprim (file new).
    std::vector<MUint64> _splatItemIds;
};

} // namespace MAYAUSD_NS_DEF

#endif // HDVP2_GAUSSIAN_SPLAT_H
