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

#include "material.h"
#include "mayaPrimCommon.h"
#include "renderDelegate.h"
#include "shader.h"

#include <pxr/imaging/hd/enums.h>
#include <pxr/imaging/hd/rprim.h>
#include <pxr/imaging/hd/sceneDelegate.h>
#include <pxr/pxr.h>

#include <maya/MHWGeometry.h>

#include <cstddef>
#include <memory>

namespace MAYAUSD_NS_DEF {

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

//! SH texture of a splat prim, bound to its shader. Shared with the commits, and only touched in
//! commits, on the main thread.
struct HdVP2GaussianSplatSHTexture
{
    PXR_NS::HdVP2TextureUniquePtr _texture;
};

//! Highest SH degree the splats are drawn with, from the radiance quality customData. The value of
//! each quality is its SH degree.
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
    //! Number of drawn splats (K, not the prim's N when a density reduces them).
    //! Zero when there are no usable positions.
    size_t _numSplats { 0 };

    //! Position buffer. Null until the first splats, or when it cannot be acquired.
    std::shared_ptr<MHWRender::MVertexBuffer> _positionsBuffer = nullptr;

    //! Color (SH0 rgb) and opacity buffer (float4). Null when it cannot be acquired.
    std::shared_ptr<MHWRender::MVertexBuffer> _colorOpacityBuffer = nullptr;

    //! Diagonal of the object-space covariance matrix (float3, xx yy zz). Null when it cannot be
    //! acquired.
    std::shared_ptr<MHWRender::MVertexBuffer> _covarianceDiagonalBuffer = nullptr;

    //! Bottom left triangle of the object-space covariance matrix (float3, yx zx zy). Null when it
    //! cannot be acquired.
    std::shared_ptr<MHWRender::MVertexBuffer> _covarianceBottomLeftBuffer = nullptr;

    //! Points color stream, built only while the draw mode shows points, other than following the
    //! viewport: the opaque SH0 color (float4) of each splat. The points use the positions buffer,
    //! and the constant color shader when this stream is missing.
    std::shared_ptr<MHWRender::MVertexBuffer> _pointsColorBuffer = nullptr;

    //! Effective draw mode: the authored one, or the bounding box when the data is invalid. Set in
    //! Sync, and kept here because later reprs see cleared dirty bits.
    HdVP2GaussianSplatDrawMode _drawMode { HdVP2GaussianSplatDrawMode::kFollowViewport };

    //! Radiance quality read in Sync, with the draw mode.
    HdVP2GaussianSplatRadianceQuality _radianceQuality { HdVP2GaussianSplatRadianceQuality::kHigh };

    //! SH degree the splats are drawn with: the radiance quality, limited by the authored degree.
    //! Above 0 the splat item uses the Rprim's own shader, which evaluates the SH texture, else the
    //! SH0 color stream.
    size_t _shDegree { 0 };

    //! Render tag of the Rprim.
    PXR_NS::TfToken _renderTag;
};

/*! \brief  VP2 representation of Hydra particleField (3D Gaussian splat) prims.
    \class  HdVP2GaussianSplat

    Splats are drawn as quads expanded by a geometry shader, with stochastic opacity.

    One repr owns the draw items: the splat item (0), the bounding box item (1), the points item
    (2) and the selection bounding box item (3). Which of the first three are enabled depends on the
    draw mode customData of the prim.

    When the draw mode follows the viewport, the three items are enabled and each one has the VP2
    draw mode of the display style it stands for: the splats are drawn when shaded or textured, the
    points when in wireframe, and the bounding box when in bounding box style. VP2 then chooses the
    items of each viewport. The other draw modes ignore the display style: the enabled items are
    drawn in every style.

    The selection bounding box item draws the box in the selection highlight color, in every
    display style. It is enabled only while the Rprim is selected, and it cannot be picked.

    The splats are colored with SH up to the degree of the radiance quality customData of the prim,
    limited by the authored degree. Above degree 0 the geometry stage evaluates the SH from a
    texture, for the direction of the camera of each viewport.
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

    //! The render tag storage of MayaUsdRPrim: _SyncEndCommon writes the Hydra render tag of the
    //! Rprim to it on each Sync, and _ShouldEnableItem hides the items when the tag is not drawn.
    PXR_NS::TfToken& _RenderTag() override { return _splatSharedData._renderTag; }

private:
    //! Indices of the draw items of the repr that owns them.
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

    bool _ShouldEnableItem(const PXR_NS::HdVP2DrawItem* drawItem, DrawItemIndex itemIndex) const;

    MHWRender::MGeometry::DrawMode _GetItemDrawMode(DrawItemIndex itemIndex) const;

    HdVP2GaussianSplatUpdateData _FetchUpdateData(PXR_NS::HdSceneDelegate* sceneDelegate);

    bool _UpdateSplatBuffers(const HdVP2GaussianSplatUpdateData& data);

    void _ResetSplatShaderBuffers();

    bool _UpdatePositionsShaderBuffer(const HdVP2GaussianSplatUpdateData& data);

    bool _UpdateColorOpacityShaderBuffer(const HdVP2GaussianSplatUpdateData& data);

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

    //! Clone of the per-splat color shader, which holds the SH texture of the Rprim. Created the
    //! first time the splats are drawn with a SH degree above 0.
    PXR_NS::HdVP2ShaderUniquePtr _shShader;

    //! SH texture bound to _shShader, null when there is none. The commits that change it share
    //! its ownership.
    std::shared_ptr<HdVP2GaussianSplatSHTexture> _shTexture;
};

} // namespace MAYAUSD_NS_DEF

#endif // HDVP2_GAUSSIAN_SPLAT_H
