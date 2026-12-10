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

#include "gaussianSplatInstancing.h"
#include "material.h"
#include "mayaPrimCommon.h"
#include "renderDelegate.h"
#include "shader.h"

#include <pxr/imaging/hd/enums.h>
#include <pxr/imaging/hd/rprim.h>
#include <pxr/imaging/hd/sceneDelegate.h>
#include <pxr/pxr.h>
#include <pxr/usd/usd/prim.h>

#include <maya/MHWGeometry.h>

#include <cstddef>
#include <memory>
#include <vector>

namespace MAYAUSD_NS_DEF {

//! The customData values the splat prims read, to tell whether an edit concerns them.
std::vector<PXR_NS::VtValue> HdVP2GaussianSplatReadCustomData(const PXR_NS::UsdPrim& prim);

//! The arrays fetched by one Sync, and the splats kept for drawing. Defined in the source file.
struct HdVP2GaussianSplatUpdateData;

//! What a splat prim draws, from its draw mode customData.
enum class HdVP2GaussianSplatDrawMode
{
    kFollowViewport,
    kSplats,
    kPoints,
    kSplatsAndPoints,
    kBoundingBox
};

//! SH texture of a splat prim, only touched in commits.
struct HdVP2GaussianSplatSHTexture
{
    PXR_NS::HdVP2TextureUniquePtr _texture;
};

//! Highest SH degree the splats are drawn with. The value of each quality is its SH degree.
enum class HdVP2GaussianSplatRadianceQuality
{
    kStatic = 0,
    kLow = 1,
    kMed = 2,
    kHigh = 3
};

/*! \brief  HdVP2GaussianSplat-specific data shared among all its draw items.
    \class  HdVP2GaussianSplatSharedData
*/
struct HdVP2GaussianSplatSharedData
{
    //! Number of drawn splats. Zero when there are no usable positions.
    size_t _numSplats { 0 };

    //! Position buffer.
    std::shared_ptr<MHWRender::MVertexBuffer> _positionsBuffer = nullptr;

    //! Color (SH0 rgb) and opacity buffer (float4).
    std::shared_ptr<MHWRender::MVertexBuffer> _colorOpacityBuffer = nullptr;

    //! Diagonal of the object-space covariance matrix (float3, xx yy zz).
    std::shared_ptr<MHWRender::MVertexBuffer> _covarianceDiagonalBuffer = nullptr;

    //! Bottom left triangle of the object-space covariance matrix (float3, yx zx zy).
    std::shared_ptr<MHWRender::MVertexBuffer> _covarianceBottomLeftBuffer = nullptr;

    //! Index of each drawn splat (float), to read its SH texels.
    std::shared_ptr<MHWRender::MVertexBuffer> _splatIndexBuffer = nullptr;

    //! Opaque SH0 color (float4) of each point. Null when the points use the constant color shader.
    std::shared_ptr<MHWRender::MVertexBuffer> _pointsColorBuffer = nullptr;

    //! Effective draw mode: the authored one, or the bounding box when the data is invalid.
    HdVP2GaussianSplatDrawMode _drawMode { HdVP2GaussianSplatDrawMode::kFollowViewport };

    HdVP2GaussianSplatRadianceQuality _radianceQuality { HdVP2GaussianSplatRadianceQuality::kHigh };

    //! SH degree the splats are drawn with. Above 0 the splat item uses the Rprim's own shader,
    //! which evaluates the SH texture.
    size_t _shDegree { 0 };

    PXR_NS::TfToken _renderTag;
};

/*! \brief  VP2 representation of Hydra particleField (3D Gaussian splat) prims.
    \class  HdVP2GaussianSplat

    Splats are drawn as quads expanded by a geometry shader, with stochastic opacity.

    One repr owns the draw items: the splat item, the bounding box item, the points item and the
    selection bounding box item. The draw mode customData decides which of the first three are
    enabled. When it follows the viewport, each item is drawn in the display style it stands for.

    An instanced Rprim keeps the same items, hardware instanced: each item draws with the identity
    matrix and one instance matrix per instance, and the splat item uses the instanced version of
    the splat shader. The splat data is shared by all the instances, and the customData (draw mode,
    density, radiance quality) is the one of the prototype. The selection bounding box item has one
    box per selected instance.
*/
class HdVP2GaussianSplat final
    : public PXR_NS::HdRprim
    , public PXR_NS::MayaUsdRPrim
{
public:
    HdVP2GaussianSplat(PXR_NS::HdVP2RenderDelegate* delegate, const PXR_NS::SdfPath& id);

    ~HdVP2GaussianSplat() override = default;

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
    enum DrawItemIndex : size_t
    {
        kSplatItem = 0,
        kBoundingBoxItem = 1,
        kPointsItem = 2,
        kSelectionBBoxItem = 3
    };

    PXR_NS::HdReprSharedPtr _GetOwningRepr() const;

    void _UpdateRepr(PXR_NS::HdSceneDelegate* sceneDelegate);

    void _UpdateDrawItem(
        PXR_NS::HdSceneDelegate* sceneDelegate,
        PXR_NS::HdVP2DrawItem*   drawItem,
        DrawItemIndex            itemIndex);

    MHWRender::MShaderInstance* _GetItemShader(DrawItemIndex itemIndex);

    bool _ShouldEnableItem(
        const PXR_NS::HdVP2DrawItem* drawItem,
        DrawItemIndex                itemIndex,
        bool                         instancerWithNoInstances) const;

    MHWRender::MGeometry::DrawMode _GetItemDrawMode(DrawItemIndex itemIndex) const;

    PXR_NS::UsdPrim _GetCustomDataPrim(PXR_NS::HdSceneDelegate* sceneDelegate) const;

    HdVP2GaussianSplatInstancing _UpdateInstancing(
        PXR_NS::HdSceneDelegate*    sceneDelegate,
        PXR_NS::MayaUsdCommitState& stateToCommit,
        DrawItemIndex               itemIndex) const;

    bool _HasInstancer() const;

    HdVP2GaussianSplatUpdateData
    _FetchUpdateData(PXR_NS::HdSceneDelegate* sceneDelegate, double density);

    bool _UpdateSplatBuffers(const HdVP2GaussianSplatUpdateData& data);

    void _ReleaseSplatBuffers();

    void _ResetSplatShaderBuffers();

    bool _UpdatePositionsShaderBuffer(const HdVP2GaussianSplatUpdateData& data);

    bool _UpdateColorOpacityShaderBuffer(const HdVP2GaussianSplatUpdateData& data);

    bool _UpdateSplatIndexShaderBuffer(const HdVP2GaussianSplatUpdateData& data);

    void _UpdateSHTexture(const HdVP2GaussianSplatUpdateData& data, size_t degree);

    void _ReleaseSHTexture();

    bool _UpdateCovarianceShaderBuffers(const HdVP2GaussianSplatUpdateData& data);

    bool _UpdatePointsShaderBuffers(const HdVP2GaussianSplatUpdateData& data);

    MHWRender::MRenderItem* _CreateSplatRenderItem(const MString& name) const;

    MHWRender::MRenderItem* _CreateSplatBoundingBoxRenderItem(const MString& name) const;

    MHWRender::MRenderItem* _CreateSplatPointsRenderItem(const MString& name) const;

    MHWRender::MRenderItem* _CreateSelectionBBoxRenderItem(const MString& name) const;

    MHWRender::MRenderItem* _CreateMaterialRenderItem(
        const MString&                  name,
        MHWRender::MGeometry::Primitive primitive,
        MHWRender::MShaderInstance*     shader) const;

    enum DirtyBits : PXR_NS::HdDirtyBits
    {
        DirtySelectionHighlight = PXR_NS::MayaUsdRPrim::DirtySelectionHighlight,
        DirtyDisplayLayers = PXR_NS::MayaUsdRPrim::DirtyDisplayLayers
    };

    HdVP2GaussianSplatSharedData _splatSharedData;

    //! Whether the missing extent was already warned about.
    bool _warnedNoExtent { false };

    //! Whether the customData could not be read because the instancer of the Rprim had no instance,
    //! so that it is read again, with the splat inputs, when the instances come.
    bool _customDataPending { false };

    //! Clone of the per-splat color shader, which holds the SH texture.
    PXR_NS::HdVP2ShaderUniquePtr _shShader;

    //! SH texture bound to _shShader, null when there is none.
    std::shared_ptr<HdVP2GaussianSplatSHTexture> _shTexture;
};

} // namespace MAYAUSD_NS_DEF

#endif // HDVP2_GAUSSIAN_SPLAT_H
