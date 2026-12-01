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

#include "mayaPrimCommon.h"
#include "renderDelegate.h"

#include <pxr/imaging/hd/enums.h>
#include <pxr/imaging/hd/rprim.h>
#include <pxr/imaging/hd/sceneDelegate.h>
#include <pxr/pxr.h>

#include <maya/MHWGeometry.h>

#include <cstddef>
#include <memory>

namespace MAYAUSD_NS_DEF {

/*! \brief  HdVP2GaussianSplat-specific data shared among all its draw items.
    \class  HdVP2GaussianSplatSharedData
*/
struct HdVP2GaussianSplatSharedData
{
    //! Number of splats. Zero when there are no usable positions.
    size_t _numSplats { 0 };

    //! Position buffer.
    std::shared_ptr<MHWRender::MVertexBuffer> _positionsBuffer = nullptr;

    //! Color (SH0 rgb) and opacity buffer (float4).
    std::shared_ptr<MHWRender::MVertexBuffer> _colorOpacityBuffer = nullptr;

    //! Whether the color and opacity buffer was filled and committed.
    bool _hasColorOpacity { false };

    //! Whether the splats have a color each, from usable SH coefficients.
    bool _hasColors { false };

    //! Whether the opacities are usable, or not authored (the default then applies). Likewise for
    //! the scales and the orientations. An authored attribute that has too few values or an
    //! unsupported type is not coherent.
    bool _hasCoherentOpacities { true };
    bool _hasCoherentScales { true };
    bool _hasCoherentOrientations { true };

    //! Whether the splats are drawn with their colors: the data must be coherent, else they are
    //! drawn with the default color.
    bool IsCoherent() const
    {
        return _hasColors && _hasCoherentOpacities && _hasCoherentScales
            && _hasCoherentOrientations;
    }

    //! Diagonal of the object-space covariance matrix (float3, xx yy zz).
    std::shared_ptr<MHWRender::MVertexBuffer> _covarianceDiagonalBuffer = nullptr;

    //! Bottom left triangle of the object-space covariance matrix (float3, yx zx zy).
    std::shared_ptr<MHWRender::MVertexBuffer> _covarianceBottomLeftBuffer = nullptr;

    //! Whether both covariance buffers were filled and committed.
    bool _hasCovariance { false };

    //! Render tag of the Rprim.
    PXR_NS::TfToken _renderTag;
};

/*! \brief  VP2 representation of Hydra particleField (3D Gaussian splat) prims.
    \class  HdVP2GaussianSplat

    Splats are drawn as quads expanded by a geometry shader, with stochastic opacity.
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
    void _UpdateRepr(PXR_NS::HdSceneDelegate* sceneDelegate, const PXR_NS::TfToken& reprToken);

    void _UpdateDrawItem(PXR_NS::HdSceneDelegate* sceneDelegate, PXR_NS::HdVP2DrawItem* drawItem);

    void _UpdatePositionsShaderBuffer(PXR_NS::HdSceneDelegate* sceneDelegate);

    void _UpdateColorOpacityShaderBuffer(PXR_NS::HdSceneDelegate* sceneDelegate);

    void _UpdateCovarianceShaderBuffers(PXR_NS::HdSceneDelegate* sceneDelegate);

    MHWRender::MRenderItem* _CreateSplatRenderItem(const MString& name) const;

    enum DirtyBits : PXR_NS::HdDirtyBits
    {
        DirtySelectionHighlight = PXR_NS::MayaUsdRPrim::DirtySelectionHighlight
    };

    HdVP2GaussianSplatSharedData _splatSharedData;
};

} // namespace MAYAUSD_NS_DEF

#endif // HDVP2_GAUSSIAN_SPLAT_H
