//
// Copyright 2018 Pixar
// Copyright 2020 Autodesk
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
#include "basisCurves.h"

#include "bboxGeom.h"
#include "debugCodes.h"
#include "drawItem.h"
#include "instancer.h"
#include "material.h"
#include "renderDelegate.h"
#include "tokens.h"

#include <pxr/base/gf/matrix4d.h>
#include <pxr/base/gf/matrix4f.h>
#include <pxr/base/vt/value.h>
#include <pxr/imaging/hd/repr.h>
#include <pxr/imaging/hd/sceneDelegate.h>
#include <pxr/imaging/hd/tokens.h>
#include <pxr/imaging/hd/version.h>
#include <pxr/pxr.h>
#include <pxr/usd/usdGeom/modelAPI.h>
#include <pxr/usdImaging/usdImaging/delegate.h>

#include <maya/MFrameContext.h>
#include <maya/MMatrix.h>
#include <maya/MProfiler.h>
#include <maya/MSelectionMask.h>

#include <algorithm>

PXR_NAMESPACE_OPEN_SCOPE

namespace {

//! Required primvars when there is no material binding.
const TfTokenVector sFallbackShaderPrimvars
    = { HdTokens->displayColor, HdTokens->displayOpacity, HdTokens->normals, HdTokens->widths };

template <typename T>
VtArray<T> InterpolateVarying(
    size_t            numVerts,
    VtIntArray const& vertexCounts,
    TfToken           wrap,
    TfToken           basis,
    VtArray<T> const& authoredValues)
{
    VtArray<T> outputValues(numVerts);

    size_t srcIndex = 0;
    size_t dstIndex = 0;

    if (wrap == HdTokens->periodic) {
        // XXX : Add support for periodic curves
        TF_WARN("Varying data is only supported for non-periodic curves.");
    }

    TF_FOR_ALL(itVertexCount, vertexCounts)
    {
        int nVerts = *itVertexCount;

        // Handling for the case of potentially incorrect vertex counts
        if (nVerts < 1) {
            continue;
        }

        if (basis == HdTokens->catmullRom || basis == HdTokens->bSpline) {
            // For splines with a vstep of 1, we are doing linear interpolation
            // between segments, so all we do here is duplicate the first and
            // last outputValues. Since these are never acutally used during
            // drawing, it would also work just to set the to 0.
            outputValues[dstIndex] = authoredValues[srcIndex];
            ++dstIndex;
            for (int i = 1; i < nVerts - 2; ++i) {
                outputValues[dstIndex] = authoredValues[srcIndex];
                ++dstIndex;
                ++srcIndex;
            }
            outputValues[dstIndex] = authoredValues[srcIndex];
            ++dstIndex;
            outputValues[dstIndex] = authoredValues[srcIndex];
            ++dstIndex;
            ++srcIndex;
        } else if (basis == HdTokens->bezier) {
            // For bezier splines, we map the linear values to cubic values
            // the begin value gets mapped to the first two vertices and
            // the end value gets mapped to the last two vertices in a segment.
            // shaders can choose to access value[1] and value[2] when linearly
            // interpolating a value, which happens to match up with the
            // indexing to use for catmullRom and bSpline basis.
            int vStep = 3;
            outputValues[dstIndex] = authoredValues[srcIndex];
            ++dstIndex; // don't increment the srcIndex
            outputValues[dstIndex] = authoredValues[srcIndex];
            ++dstIndex;
            ++srcIndex;

            // vstep - 1 control points will have an interpolated value
            for (int i = 2; i < nVerts - 2; i += vStep) {
                outputValues[dstIndex] = authoredValues[srcIndex];
                ++dstIndex; // don't increment the srcIndex
                outputValues[dstIndex] = authoredValues[srcIndex];
                ++dstIndex; // don't increment the srcIndex
                outputValues[dstIndex] = authoredValues[srcIndex];
                ++dstIndex;
                ++srcIndex;
            }
            outputValues[dstIndex] = authoredValues[srcIndex];
            ++dstIndex; // don't increment the srcIndex
            outputValues[dstIndex] = authoredValues[srcIndex];
            ++dstIndex;
            ++srcIndex;
        } else {
            TF_WARN("Unsupported basis: '%s'", basis.GetText());
        }
    }
    TF_VERIFY(srcIndex == authoredValues.size());
    TF_VERIFY(dstIndex == numVerts);

    return outputValues;
}

VtValue _BuildCubicIndexArray(const HdBasisCurvesTopology& topology)
{
    /*
    Here's a diagram of what's happening in this code:

    For open (non periodic, wrap = false) curves:

      bezier (vStep = 3)
      0------1------2------3------4------5------6 (vertex index)
      [======= seg0 =======]
                           [======= seg1 =======]


      bspline / catmullRom (vStep = 1)
      0------1------2------3------4------5------6 (vertex index)
      [======= seg0 =======]
             [======= seg1 =======]
                    [======= seg2 =======]
                           [======= seg3 =======]


    For closed (periodic, wrap = true) curves:

       periodic bezier (vStep = 3)
       0------1------2------3------4------5------0 (vertex index)
       [======= seg0 =======]
                            [======= seg1 =======]


       periodic bspline / catmullRom (vStep = 1)
       0------1------2------3------4------5------0------1------2 (vertex index)
       [======= seg0 =======]
              [======= seg1 =======]
                     [======= seg2 =======]
                            [======= seg3 =======]
                                   [======= seg4 =======]
                                          [======= seg5 =======]
    */
    std::vector<GfVec4i> indices;

    const VtArray<int> vertexCounts = topology.GetCurveVertexCounts();
    bool               wrap = topology.GetCurveWrap() == HdTokens->periodic;
    int                vStep;
    TfToken            basis = topology.GetCurveBasis();
    if (basis == HdTokens->bezier) {
        vStep = 3;
    } else {
        vStep = 1;
    }

    int vertexIndex = 0;
    TF_FOR_ALL(itCounts, vertexCounts)
    {
        int count = *itCounts;
        // The first segment always eats up 4 verts, not just vstep, so to
        // compensate, we break at count - 3.
        int numSegs;

        // If we're closing the curve, make sure that we have enough
        // segments to wrap all the way back to the beginning.
        if (wrap) {
            numSegs = count / vStep;
        } else {
            numSegs = ((count - 4) / vStep) + 1;
        }

        for (int i = 0; i < numSegs; ++i) {

            // Set up curve segments based on curve basis
            GfVec4i seg;
            int     offset = i * vStep;
            for (int v = 0; v < 4; ++v) {
                // If there are not enough verts to round out the segment
                // just repeat the last vert.
                seg[v] = wrap ? vertexIndex + ((offset + v) % count)
                              : vertexIndex + std::min(offset + v, (count - 1));
            }
            indices.push_back(seg);
        }
        vertexIndex += count;
    }

    VtVec4iArray      finalIndices(indices.size());
    VtIntArray const& curveIndices = topology.GetCurveIndices();

    // If have topology has indices set, map the generated indices
    // with the given indices.
    if (curveIndices.empty()) {
        std::copy(indices.begin(), indices.end(), finalIndices.begin());
    } else {
        size_t lineCount = indices.size();
        int    maxIndex = curveIndices.size() - 1;

        for (size_t lineNum = 0; lineNum < lineCount; ++lineNum) {
            const GfVec4i& line = indices[lineNum];

            int i0 = std::min(line[0], maxIndex);
            int i1 = std::min(line[1], maxIndex);
            int i2 = std::min(line[2], maxIndex);
            int i3 = std::min(line[3], maxIndex);

            int v0 = curveIndices[i0];
            int v1 = curveIndices[i1];
            int v2 = curveIndices[i2];
            int v3 = curveIndices[i3];

            finalIndices[lineNum].Set(v0, v1, v2, v3);
        }
    }

    return VtValue(finalIndices);
}

VtValue _BuildLinesIndexArray(const HdBasisCurvesTopology& topology)
{
    std::vector<GfVec2i> indices;
    VtArray<int>         vertexCounts = topology.GetCurveVertexCounts();

    int vertexIndex = 0;
    TF_FOR_ALL(itCounts, vertexCounts)
    {
        for (int i = 0; i < *itCounts; i += 2) {
            indices.push_back(GfVec2i(vertexIndex, vertexIndex + 1));
            vertexIndex += 2;
        }
    }

    VtVec2iArray      finalIndices(indices.size());
    VtIntArray const& curveIndices = topology.GetCurveIndices();

    // If have topology has indices set, map the generated indices
    // with the given indices.
    if (curveIndices.empty()) {
        std::copy(indices.begin(), indices.end(), finalIndices.begin());
    } else {
        size_t lineCount = indices.size();
        int    maxIndex = curveIndices.size() - 1;

        for (size_t lineNum = 0; lineNum < lineCount; ++lineNum) {
            const GfVec2i& line = indices[lineNum];

            int i0 = std::min(line[0], maxIndex);
            int i1 = std::min(line[1], maxIndex);

            int v0 = curveIndices[i0];
            int v1 = curveIndices[i1];

            finalIndices[lineNum].Set(v0, v1);
        }
    }

    return VtValue(finalIndices);
}

VtValue _BuildLineSegmentIndexArray(const HdBasisCurvesTopology& topology)
{
    const TfToken basis = topology.GetCurveBasis();
    const bool    skipFirstAndLastSegs = (basis == HdTokens->catmullRom);

    std::vector<GfVec2i> indices;
    const VtArray<int>   vertexCounts = topology.GetCurveVertexCounts();
    bool                 wrap = topology.GetCurveWrap() == HdTokens->periodic;
    int                  vertexIndex = 0; // Index of next vertex to emit
    // For each curve
    TF_FOR_ALL(itCounts, vertexCounts)
    {
        int v0 = vertexIndex;
        int v1;
        // Store first vert index incase we are wrapping
        const int firstVert = v0;
        ++vertexIndex;
        for (int i = 1; i < *itCounts; ++i) {
            v1 = vertexIndex;
            ++vertexIndex;
            if (!skipFirstAndLastSegs || (i > 1 && i < (*itCounts) - 1)) {
                indices.push_back(GfVec2i(v0, v1));
            }
            v0 = v1;
        }
        if (wrap) {
            indices.push_back(GfVec2i(v0, firstVert));
        }
    }

    VtVec2iArray      finalIndices(indices.size());
    VtIntArray const& curveIndices = topology.GetCurveIndices();

    // If have topology has indices set, map the generated indices
    // with the given indices.
    if (curveIndices.empty()) {
        std::copy(indices.begin(), indices.end(), finalIndices.begin());
    } else {
        size_t lineCount = indices.size();
        int    maxIndex = curveIndices.size() - 1;

        for (size_t lineNum = 0; lineNum < lineCount; ++lineNum) {
            const GfVec2i& line = indices[lineNum];

            int i0 = std::min(line[0], maxIndex);
            int i1 = std::min(line[1], maxIndex);

            int v0 = curveIndices[i0];
            int v1 = curveIndices[i1];

            finalIndices[lineNum].Set(v0, v1);
        }
    }

    return VtValue(finalIndices);
}

template <typename BaseType>
VtArray<BaseType> _BuildInterpolatedArray(
    const HdBasisCurvesTopology& topology,
    const VtArray<BaseType>&     authoredData,
    const BaseType&              defaultValue)
{
    // We need to interpolate primvar depending on its type
    size_t numVerts = topology.CalculateNeededNumberOfControlPoints();

    VtArray<BaseType> result(numVerts);
    size_t            size = authoredData.size();

    if (size == 1) {
        // Uniform data
        const BaseType& elem = authoredData[0];
        for (size_t i = 0; i < numVerts; ++i) {
            result[i] = elem;
        }
    } else if (size == numVerts) {
        // Vertex data
        result = authoredData;
    } else if (size == topology.CalculateNeededNumberOfVaryingControlPoints()) {
        // Varying data
        result = InterpolateVarying<BaseType>(
            numVerts,
            topology.GetCurveVertexCounts(),
            topology.GetCurveWrap(),
            topology.GetCurveBasis(),
            authoredData);
    } else {
        // Fallback
        for (size_t i = 0; i < numVerts; ++i) {
            result[i] = defaultValue;
        }
        TF_WARN("Incorrect number of primvar data, using default value for rendering.");
    }

    return result;
}
} // anonymous namespace

//! \brief  Constructor
HdVP2BasisCurves::HdVP2BasisCurves(
    HdVP2RenderDelegate* delegate,
#if defined(HD_API_VERSION) && HD_API_VERSION >= 36
    SdfPath const& id)
    : HdBasisCurves(id)
#else
    SdfPath const& id,
    SdfPath const& instancerId)
    : HdBasisCurves(id, instancerId)
#endif
    , MayaUsdRPrim(delegate, id)
{
    const MHWRender::MVertexBufferDescriptor desc(
        "", MHWRender::MGeometry::kPosition, MHWRender::MGeometry::kFloat, 3);

    _curvesSharedData._positionsBuffer.reset(new MHWRender::MVertexBuffer(desc));
}

//! \brief  Synchronize VP2 state with scene delegate state based on dirty bits and repr
void HdVP2BasisCurves::Sync(
    HdSceneDelegate* delegate,
    HdRenderParam*   renderParam,
    HdDirtyBits*     dirtyBits,
    TfToken const&   reprToken)
{
    if (!_SyncCommon(*this, delegate, renderParam, dirtyBits, _GetRepr(reprToken), reprToken)) {
        return;
    }

    MProfilingScope profilingScope(
        HdVP2RenderDelegate::sProfilerCategory,
        MProfiler::kColorC_L2,
        _rprimId.asChar(),
        "HdVP2BasisCurves::Sync");

    HdRenderIndex& renderIndex = delegate->GetRenderIndex();
    if (*dirtyBits & HdChangeTracker::DirtyMaterialId) {
        const SdfPath materialId = _GetUpdatedMaterialId(this, delegate);
#if HD_API_VERSION < 37
        _SetMaterialId(renderIndex.GetChangeTracker(), materialId);
#else
        SetMaterialId(materialId);
#endif
    }

#if defined(HD_API_VERSION) && HD_API_VERSION >= 36
    // Sync instance topology if necessary.
    _UpdateInstancer(delegate, dirtyBits);
#endif

    const SdfPath& id = GetId();
    if (HdChangeTracker::IsPrimvarDirty(*dirtyBits, id, HdTokens->points)
        || HdChangeTracker::IsPrimvarDirty(*dirtyBits, id, HdTokens->normals)
        || HdChangeTracker::IsPrimvarDirty(*dirtyBits, id, HdTokens->primvar)) {
        TfTokenVector requiredPrimvars;
        if (!_GetMaterialPrimvars(renderIndex, GetMaterialId(), requiredPrimvars)) {
            requiredPrimvars = sFallbackShaderPrimvars;
        }

        // Points are always required. They are normally read straight from the scene
        // delegate below, but they may instead be the output of an HdExtComputation
        // (that is how UsdSkel supplies skinned points), which _UpdatePrimvarSources
        // resolves into the primvar source map.
        _RequirePrimvar(requiredPrimvars, HdTokens->points);

        _UpdatePrimvarSources(delegate, *dirtyBits, requiredPrimvars);
    }

    if (*dirtyBits & HdChangeTracker::DirtyDisplayStyle) {
        _curvesSharedData._displayStyle = GetDisplayStyle(delegate);
    }

    if (HdChangeTracker::IsTopologyDirty(*dirtyBits, id)) {
        _curvesSharedData._topology = GetBasisCurvesTopology(delegate);
    }

    // Prepare position buffer. It is shared among all draw items so it should
    // be updated only once when it gets dirty.
    if (HdChangeTracker::IsPrimvarDirty(*dirtyBits, id, HdTokens->points)) {
        _curvesSharedData._points
            = _ResolvePoints(delegate, id, _curvesSharedData._primvarSourceMap).Get<VtVec3fArray>();

        const HdBasisCurvesTopology& topology = _curvesSharedData._topology;
        const size_t numControlPoints = topology.CalculateNeededNumberOfControlPoints();

        if (!topology.HasIndices() && _curvesSharedData._points.size() != numControlPoints) {
            TF_WARN("Topology and vertices do not match for BasisCurve %s", id.GetName().c_str());
        }

        _CommitPositionsBuffer(_curvesSharedData._positionsBuffer.get(), _curvesSharedData._points);
    }

    _SyncEndCommon(*this, delegate, dirtyBits, reprToken, _sharedData, _reprs);

    // Draw item update is controlled by its own dirty bits.
    _UpdateRepr(delegate, reprToken);
}

/*! \brief  Update the draw item

    This call happens on worker threads and results of the change are collected
    in MayaUsdCommitState and enqueued for Commit on main-thread using CommitTasks
*/
void HdVP2BasisCurves::_UpdateDrawItem(
    HdSceneDelegate*             sceneDelegate,
    HdVP2DrawItem*               drawItem,
    const TfToken&               reprToken,
    HdBasisCurvesReprDesc const& desc)
{
    MHWRender::MRenderItem* renderItem = drawItem->GetRenderItem();
    if (ARCH_UNLIKELY(!renderItem)) {
        return;
    }

    HdDirtyBits itemDirtyBits = drawItem->GetDirtyBits();

    MayaUsdCommitState             stateToCommit(drawItem->GetRenderItemData());
    HdVP2DrawItem::RenderItemData& drawItemData = stateToCommit._renderItemData;

    stateToCommit._instanceTransforms = std::make_shared<MMatrixArray>();
    stateToCommit._instanceColors = std::make_shared<MFloatArray>();

    const SdfPath& id = GetId();

    auto* const          param = static_cast<HdVP2RenderParam*>(_delegate->GetRenderParam());
    ProxyRenderDelegate& drawScene = param->GetDrawScene();

    const HdRenderIndex& renderIndex = sceneDelegate->GetRenderIndex();

    const auto& primvarSourceMap = _curvesSharedData._primvarSourceMap;

    const HdBasisCurvesTopology& topology = _curvesSharedData._topology;
    const TfToken                type = topology.GetCurveType();
    const TfToken                wrap = topology.GetCurveWrap();
    const TfToken                basis = topology.GetCurveBasis();

    const int refineLevel = _curvesSharedData._displayStyle.refineLevel;

    const MHWRender::MGeometry::DrawMode drawMode = renderItem->drawMode();

    // The bounding box item uses a globally-shared geometry data therefore it
    // doesn't need to extract index data from topology. Points use non-indexed
    // draw.
    const bool isBoundingBoxItem = (drawMode & MHWRender::MGeometry::kBoundingBox) != 0;
    const bool isHighlightItem = drawItem->ContainsUsage(HdVP2DrawItem::kSelectionHighlight);
    const bool inTemplateMode = _displayLayerModes._displayType == MayaUsdRPrim::kTemplate;
    const bool inReferenceMode = _displayLayerModes._displayType == MayaUsdRPrim::kReference;

#ifdef MAYA_NEW_POINT_SNAPPING_SUPPORT
    constexpr bool isPointSnappingItem = false;
#else
    const bool isPointSnappingItem = (renderItem->primitive() == MHWRender::MGeometry::kPoints);
#endif

    const bool requiresIndexUpdate = !isBoundingBoxItem && !isPointSnappingItem;

    // Prepare index buffer.
    if (requiresIndexUpdate && (itemDirtyBits & HdChangeTracker::DirtyTopology)) {

        const bool forceLines = (refineLevel <= 0) || (drawMode & MHWRender::MGeometry::kWireframe);

        VtValue result;

        if (!forceLines && type == HdTokens->cubic) {
            result = _BuildCubicIndexArray(topology);
        } else if (wrap == HdTokens->segmented) {
            result = _BuildLinesIndexArray(topology);
        } else {
            result = _BuildLineSegmentIndexArray(topology);
        }

        const void*  indexData = nullptr;
        unsigned int numIndices = 0;

        if (result.IsHolding<VtVec2iArray>()) {
            indexData = result.UncheckedGet<VtVec2iArray>().cdata();
            numIndices = result.GetArraySize() * 2;
        } else if (result.IsHolding<VtVec4iArray>()) {
            indexData = result.UncheckedGet<VtVec4iArray>().cdata();
            numIndices = result.GetArraySize() * 4;
        }

        if (drawItemData._indexBuffer && numIndices > 0) {
            stateToCommit._indexBufferData
                = static_cast<int*>(drawItemData._indexBuffer->acquire(numIndices, true));

            if (indexData != nullptr && stateToCommit._indexBufferData != nullptr) {
                memcpy(stateToCommit._indexBufferData, indexData, numIndices * sizeof(int));
            }
        }
    }

    if (desc.geomStyle == HdBasisCurvesGeomStylePatch) {
        // Prepare normals buffer.
        if (itemDirtyBits & (HdChangeTracker::DirtyNormals | HdChangeTracker::DirtyDisplayStyle)) {
            VtVec3fArray normals;

            const auto it = primvarSourceMap.find(HdTokens->normals);
            if (it != primvarSourceMap.end()) {
                const VtValue& value = it->second.data;
                if (ARCH_LIKELY(value.IsHolding<VtVec3fArray>())) {
                    normals = value.UncheckedGet<VtVec3fArray>();
                }
            }

            // Using a zero vector to indicate requirement of camera-facing
            // normals when there is no authored normals.
            GfVec3f defaultNormal(0.0f, 0.0f, 0.0f);
            if (normals.empty()) {
                normals.push_back(defaultNormal);
            }

            normals = _BuildInterpolatedArray(topology, normals, defaultNormal);

            if (!_curvesSharedData._normalsBuffer) {
                const MHWRender::MVertexBufferDescriptor vbDesc(
                    "", MHWRender::MGeometry::kNormal, MHWRender::MGeometry::kFloat, 3);

                _curvesSharedData._normalsBuffer.reset(new MHWRender::MVertexBuffer(vbDesc));
            }

            unsigned int numNormals = normals.size();
            if (_curvesSharedData._normalsBuffer && numNormals > 0) {
                void* bufferData = _curvesSharedData._normalsBuffer->acquire(numNormals, true);
                if (bufferData) {
                    memcpy(bufferData, normals.cdata(), numNormals * sizeof(GfVec3f));
                    _CommitMVertexBuffer(_curvesSharedData._normalsBuffer.get(), bufferData);
                }
            }
        }

        // Prepare widths buffer.
        if ((refineLevel > 0)
            && (itemDirtyBits
                & (HdChangeTracker::DirtyPrimvar | HdChangeTracker::DirtyDisplayStyle))) {
            VtFloatArray widths;

            const auto it = primvarSourceMap.find(HdTokens->widths);
            if (it != primvarSourceMap.end()) {
                const VtValue& value = it->second.data;
                if (value.IsHolding<VtFloatArray>()) {
                    widths = value.UncheckedGet<VtFloatArray>();
                }
            }

            if (widths.empty()) {
                widths.push_back(1.0f);
            }

            widths = _BuildInterpolatedArray(topology, widths, 1.f);

            MHWRender::MVertexBuffer* widthsBuffer
                = _curvesSharedData._primvarBuffers[HdTokens->widths].get();

            if (!widthsBuffer) {
                const MHWRender::MVertexBufferDescriptor vbDesc(
                    "", MHWRender::MGeometry::kTexture, MHWRender::MGeometry::kFloat, 1);

                widthsBuffer = new MHWRender::MVertexBuffer(vbDesc);
                _curvesSharedData._primvarBuffers[HdTokens->widths].reset(widthsBuffer);
            }

            unsigned int numWidths = widths.size();
            if (widthsBuffer && numWidths > 0) {
                auto& bufferData = stateToCommit._primvarBufferDataMap[HdTokens->widths];
                bufferData.resize(numWidths * sizeof(float));
                memcpy(&bufferData[0], widths.cdata(), numWidths * sizeof(float));
            }
        }

        // Prepare color buffer.
        if (itemDirtyBits & (HdChangeTracker::DirtyMaterialId | DirtySelectionHighlight)) {
            const HdVP2Material* material = static_cast<const HdVP2Material*>(
                renderIndex.GetSprim(HdPrimTypeTokens->material, GetMaterialId()));

            if (material) {
                MHWRender::MShaderInstance* shader
                    = material->GetSurfaceShader(_GetMaterialNetworkToken(reprToken));
                drawItemData._shaderIsFallback = (shader == nullptr);
                if (shader != nullptr && shader != drawItemData._shader) {
                    drawItemData._shader = shader;
                    stateToCommit._shader = shader;
                    stateToCommit._isTransparent = shader->isTransparent();
                }

                auto primitiveType = MHWRender::MGeometry::kLines;
                int  primitiveStride = 0;

                if (primitiveType != drawItemData._primitiveType
                    || primitiveStride != drawItemData._primitiveStride) {

                    drawItemData._primitiveType = primitiveType;
                    stateToCommit._primitiveType = &drawItemData._primitiveType;

                    drawItemData._primitiveStride = primitiveStride;
                    stateToCommit._primitiveStride = &drawItemData._primitiveStride;
                }
            } else {
                drawItemData._shaderIsFallback = true;
            }
        }

        if (itemDirtyBits
            & (HdChangeTracker::DirtyPrimvar | HdChangeTracker::DirtyDisplayStyle
               | DirtySelectionHighlight)) {
            VtVec3fArray    colorArray;
            HdInterpolation colorInterpolation = HdInterpolationConstant;
            VtFloatArray    alphaArray;
            HdInterpolation alphaInterpolation = HdInterpolationConstant;

            auto itColor = primvarSourceMap.find(HdTokens->displayColor);
            if (itColor != primvarSourceMap.end()) {
                const VtValue& value = itColor->second.data;
                if (value.IsHolding<VtVec3fArray>() && value.GetArraySize() > 0) {
                    colorArray = value.UncheckedGet<VtVec3fArray>();
                    colorInterpolation = itColor->second.interpolation;
                }
            }

            auto itOpacity = primvarSourceMap.find(HdTokens->displayOpacity);
            if (itOpacity != primvarSourceMap.end()) {
                const VtValue& value = itOpacity->second.data;
                if (value.IsHolding<VtFloatArray>() && value.GetArraySize() > 0) {
                    alphaArray = value.UncheckedGet<VtFloatArray>();
                    alphaInterpolation = itOpacity->second.interpolation;

                    // It is possible that all elements in the opacity array are 1.
                    // Due to the performance indication about transparency, we have to
                    // traverse the array and enable transparency only when needed.
                    if (!stateToCommit._isTransparent) {
                        const size_t numAlphas = alphaArray.size();
                        for (size_t i = 0; i < numAlphas; i++) {
                            if (alphaArray[i] < 0.999f) {
                                stateToCommit._isTransparent = true;
                                break;
                            }
                        }
                    }
                }
            }

            // Prims with unloaded payloads are drawn as bounding boxes by the USD draw mode
            // adapter, whose default gray color can blend into the viewport background. Use the
            // Maya wireframe color unless the prim authors its own draw mode color.
            const UsdPrim usdPrim = drawScene.GetUsdPrim(id);
            if (drawScene.DrawPayloadBoundingBoxes() && usdPrim && !usdPrim.IsLoaded()) {
                const UsdGeomModelAPI modelAPI(usdPrim);
                const UsdAttribute    colorAttr = modelAPI.GetModelDrawModeColorAttr();
                if (!colorAttr || !colorAttr.HasAuthoredValue()) {
                    const MColor wireColor = drawScene.GetWireframeColor();
                    colorArray = VtVec3fArray(1, GfVec3f(wireColor.r, wireColor.g, wireColor.b));
                    colorInterpolation = HdInterpolationConstant;
                }
            }

            // If color/opacity is not found, the default color of Maya curves will be used
            if (colorArray.empty()) {
                colorArray.push_back(drawScene.GetDefaultColor(HdPrimTypeTokens->basisCurves));
                colorInterpolation = HdInterpolationConstant;
            }

            if (alphaArray.empty()) {
                alphaArray.push_back(1.0f);
                alphaInterpolation = HdInterpolationConstant;
            }

            bool prepareCPVBuffer = true;
            bool prepareInstanceColorBuffer = false;

            // Use fallback shader if there is no material binding or we failed to create a shader
            // instance from the material.
            if (drawItemData._shaderIsFallback) {
                MHWRender::MShaderInstance*     shader = nullptr;
                MHWRender::MGeometry::Primitive primitiveType = MHWRender::MGeometry::kLines;
                int                             primitiveStride = 0;

                bool usingCPV
                    = (colorArray.size() > 1 && colorInterpolation != HdInterpolationInstance)
                    || (alphaArray.size() > 1 && alphaInterpolation != HdInterpolationInstance);

                if (!usingCPV) {
                    prepareCPVBuffer = false;
                    prepareInstanceColorBuffer = colorInterpolation == HdInterpolationInstance
                        || alphaInterpolation == HdInterpolationInstance;

                    const GfVec3f& clr3f = colorArray[0];
                    // When the interpolation is instance the color of the material is ignored
                    const MColor color(clr3f[0], clr3f[1], clr3f[2], alphaArray[0]);

                    if (refineLevel > 0) {
                        shader = _delegate->GetBasisCurvesFallbackShader(type, basis, color);
                        primitiveType = MHWRender::MGeometry::kPatch;
                        primitiveStride = (type == HdTokens->linear ? 2 : 4);
                    } else {
                        shader = _delegate->Get3dSolidShader(color);
                    }
                } else if (refineLevel > 0) {
                    shader = _delegate->GetBasisCurvesCPVShader(type, basis);
                    primitiveType = MHWRender::MGeometry::kPatch;
                    primitiveStride = (type == HdTokens->linear ? 2 : 4);
                } else {
                    shader = _delegate->Get3dCPVSolidShader();
                }

                if (shader != nullptr && shader != drawItemData._shader) {
                    drawItemData._shader = shader;
                    stateToCommit._shader = shader;
                }

                if (primitiveType != drawItemData._primitiveType
                    || primitiveStride != drawItemData._primitiveStride) {
                    drawItemData._primitiveType = primitiveType;
                    stateToCommit._primitiveType = &drawItemData._primitiveType;

                    drawItemData._primitiveStride = primitiveStride;
                    stateToCommit._primitiveStride = &drawItemData._primitiveStride;
                }
            }

            if (prepareCPVBuffer) {
                colorArray = _BuildInterpolatedArray(topology, colorArray, GfVec3f(1.f, 0.f, 0.f));
                alphaArray = _BuildInterpolatedArray(topology, alphaArray, 1.f);

                const size_t numColors = colorArray.size();
                const size_t numAlphas = alphaArray.size();
                const size_t numVertices = std::min(numColors, numAlphas);

                if (numColors != numAlphas) {
                    TF_CODING_ERROR(
                        "color and opacity do not match for BasisCurve %s", id.GetName().c_str());
                }

                // Fill color and opacity into the float4 color stream.
                if (!_curvesSharedData._colorBuffer) {
                    const MHWRender::MVertexBufferDescriptor vbDesc(
                        "", MHWRender::MGeometry::kColor, MHWRender::MGeometry::kFloat, 4);

                    _curvesSharedData._colorBuffer.reset(new MHWRender::MVertexBuffer(vbDesc));
                }

                float* bufferData = static_cast<float*>(
                    _curvesSharedData._colorBuffer->acquire(numVertices, true));

                if (bufferData) {
                    unsigned int offset = 0;
                    for (size_t v = 0; v < numVertices; v++) {
                        const GfVec3f& color = colorArray[v];
                        bufferData[offset++] = color[0];
                        bufferData[offset++] = color[1];
                        bufferData[offset++] = color[2];

                        bufferData[offset++] = alphaArray[v];
                    }

                    _CommitMVertexBuffer(_curvesSharedData._colorBuffer.get(), bufferData);
                }
            } else if (prepareInstanceColorBuffer) {
                TF_VERIFY(
                    colorInterpolation == HdInterpolationInstance
                    || alphaInterpolation == HdInterpolationInstance);

                if (alphaInterpolation == HdInterpolationConstant) {
                    float alpha = alphaArray[0];
                    for (unsigned int i = 1; i < colorArray.size(); i++)
                        alphaArray.push_back(alpha);
                }
                if (colorInterpolation == HdInterpolationConstant) {
                    GfVec3f color = colorArray[0];
                    for (unsigned int i = 1; i < alphaArray.size(); i++)
                        colorArray.push_back(color);
                }

                unsigned int numInstances = colorArray.size();
                stateToCommit._instanceColors->setLength(numInstances * kNumColorChannels);
                float* bufferData = &(*stateToCommit._instanceColors)[0];

                if (bufferData) {
                    unsigned int offset = 0;
                    for (size_t i = 0; i < numInstances; i++) {
                        const GfVec3f& color = colorArray[i];
                        bufferData[offset++] = color[0];
                        bufferData[offset++] = color[1];
                        bufferData[offset++] = color[2];

                        bufferData[offset++] = alphaArray[i];
                    }
                }
            }
        }
    }

    // Local bounds
    const GfRange3d& range = _sharedData.bounds.GetRange();

    _UpdateTransform(stateToCommit, _sharedData, itemDirtyBits, isBoundingBoxItem);
    const MMatrix& worldMatrix = drawItemData._worldMatrix;

    // If the prim is instanced, create one new instance per transform.
    // The current instancer invalidation tracking makes it hard for
    // us to tell whether transforms will be dirty, so this code
    // pulls them every time something changes.
    // If the mesh is instanced but has 0 instance transforms remember that
    // so the render item can be hidden.

    bool instancerWithNoInstances = false;
    if (!GetInstancerId().IsEmpty()) {

        // Retrieve instance transforms from the instancer.
        HdVP2Instancer* instancer
            = static_cast<HdVP2Instancer*>(renderIndex.GetInstancer(GetInstancerId()));
        VtMatrix4dArray transforms
            = instancer ? instancer->GetInstanceTransforms(id) : VtMatrix4dArray();

        MMatrix            instanceMatrix;
        const unsigned int instanceCount = transforms.size();

        if (0 == instanceCount) {
            instancerWithNoInstances = true;
        } else {
            const SdfPathVector usdPaths = drawScene.GetScenePrimPaths(id, instanceCount);
            stateToCommit._instanceTransforms->setLength(instanceCount);
            for (unsigned int i = 0; i < instanceCount; ++i) {
                transforms[i].Get(instanceMatrix.matrix);
                (*stateToCommit._instanceTransforms)[i] = worldMatrix * instanceMatrix;
                stateToCommit._ufeIdentifiers.append(usdPaths[i].GetString().c_str());
            }

            // If the item is used for both regular draw and selection highlight,
            // it needs to display both wireframe color and selection highlight
            // with one color vertex buffer.
            if (isHighlightItem) {
                const MColor colors[]
                    = { drawScene.GetWireframeColor(),
                        drawScene.GetSelectionHighlightColor(HdPrimTypeTokens->basisCurves),
                        drawScene.GetSelectionHighlightColor() };

                // Store the indices to colors.
                std::vector<unsigned char> colorIndices;

                // Assign with the index to the dormant wireframe color by default.
                bool         hasAuthoredColor = stateToCommit._instanceColors->length() > 0;
                const size_t authoredColorIndex = sizeof(colors) / sizeof(MColor);
                colorIndices.resize(instanceCount, hasAuthoredColor ? authoredColorIndex : 0);

                // Assign with the index to the active selection highlight color.
                if (auto state = drawScene.GetActiveSelectionState(id)) {
                    for (const auto& indexArray : state->instanceIndices) {
                        for (const auto index : indexArray) {
                            // Ids are positions in the visible list, so no remapping is needed.
                            // A whole-instancer selection from the scene index also counts
                            // instances hidden by invisibleIds; skip those ids.
                            if (index >= 0 && index < (const int)instanceCount) {
                                colorIndices[index] = 1;
                            }
                        }
                    }
                }

                // Assign with the index to the lead selection highlight color.
                if (auto state = drawScene.GetLeadSelectionState(id)) {
                    for (const auto& indexArray : state->instanceIndices) {
                        for (const auto index : indexArray) {
                            // Ids are positions in the visible list, so no remapping is needed.
                            // A whole-instancer selection from the scene index also counts
                            // instances hidden by invisibleIds; skip those ids.
                            if (index >= 0 && index < (const int)instanceCount) {
                                colorIndices[index] = 2;
                            }
                        }
                    }
                }

                // Fill per-instance colors.
                stateToCommit._instanceColors->setLength(instanceCount * kNumColorChannels);
                unsigned int offset = 0;

                for (unsigned int i = 0; i < instanceCount; ++i) {
                    unsigned char colorIndex = colorIndices[i];
                    if (colorIndex == authoredColorIndex) {
                        offset += kNumColorChannels;
                        continue;
                    }
                    const MColor& color = colors[colorIndex];
                    for (unsigned int j = 0; j < kNumColorChannels; j++) {
                        (*stateToCommit._instanceColors)[offset++] = color[j];
                    }
                }
            }
        }
    } else {
        // Non-instanced Rprims.
        if (itemDirtyBits & (DirtySelectionHighlight | HdChangeTracker::DirtyDisplayStyle)) {
            if (drawItem->ContainsUsage(HdVP2DrawItem::kRegular) && isHighlightItem) {
                MHWRender::MShaderInstance* shader = nullptr;

                auto primitiveType = MHWRender::MGeometry::kLines;
                int  primitiveStride = 0;

                MColor color = _GetHighlightColor(HdPrimTypeTokens->basisCurves);
                if (desc.geomStyle == HdBasisCurvesGeomStylePatch) {
                    if (_selectionStatus != kUnselected || inTemplateMode) {
                        if (refineLevel <= 0) {
                            shader = _delegate->Get3dSolidShader(color);
                        } else {
                            shader = _delegate->GetBasisCurvesFallbackShader(type, basis, color);
                            primitiveType = MHWRender::MGeometry::kPatch;
                            primitiveStride = (type == HdTokens->linear ? 2 : 4);
                        }
                    }
                } else {
                    shader = _delegate->Get3dSolidShader(color);
                }

                if (shader != nullptr && shader != drawItemData._shader) {
                    drawItemData._shader = shader;
                    stateToCommit._shader = shader;
                    stateToCommit._isTransparent = (color.a < 0.999f);

                    if (primitiveType != drawItemData._primitiveType
                        || primitiveStride != drawItemData._primitiveStride) {
                        drawItemData._primitiveType = primitiveType;
                        stateToCommit._primitiveType = &drawItemData._primitiveType;

                        drawItemData._primitiveStride = primitiveStride;
                        stateToCommit._primitiveStride = &drawItemData._primitiveStride;
                    }
                }
            }
        }
    }

    // Determine if the render item should be enabled or not.
    if (!GetInstancerId().IsEmpty()
        || (itemDirtyBits
            & (HdChangeTracker::DirtyVisibility | HdChangeTracker::DirtyRenderTag
               | HdChangeTracker::DirtyPoints | HdChangeTracker::DirtyExtent
               | DirtySelectionHighlight))) {
        bool enable = drawItem->GetVisible() && !_curvesSharedData._points.empty()
            && !instancerWithNoInstances;

        if (isPointSnappingItem) {
            enable = enable && (_selectionStatus == kUnselected);
        } else if (isBoundingBoxItem) {
            enable = enable && !range.IsEmpty();
        }

        enable = enable && drawScene.DrawRenderTag(_curvesSharedData._renderTag);

        if (drawItemData._enabled != enable) {
            drawItemData._enabled = enable;
            stateToCommit._enabled = &drawItemData._enabled;
        }
    }

    stateToCommit._geometryDirty
        = (itemDirtyBits
           & (HdChangeTracker::DirtyPoints | HdChangeTracker::DirtyNormals
              | HdChangeTracker::DirtyPrimvar | HdChangeTracker::DirtyTopology
              | DirtySelectionHighlight));

    // update selection mask if dirty
    if (itemDirtyBits & DirtySelectionHighlight) {
        MSelectionMask selectionMask(MSelectionMask::kSelectNurbsCurves);

#ifdef MAYA_NEW_POINT_SNAPPING_SUPPORT
        if (!isBoundingBoxItem && param->WantsSelectPointsForGravity()) {
            // Only unselected Rprims can be used for point snapping.
            if (_selectionStatus == kUnselected) {
                selectionMask.addMask(MSelectionMask::kSelectPointsForGravity);
            }
        }
#endif
        // In template mode, items should have no selection
        if (inTemplateMode || inReferenceMode) {
            selectionMask = MSelectionMask();
        }

        // The function is thread-safe, thus called in place to keep simple.
        renderItem->setSelectionMask(selectionMask);
    }

    // Reset dirty bits because we've prepared commit state for this draw item.
    drawItem->ResetDirtyBits();

    // Capture the valid position buffer and index buffer
    MHWRender::MVertexBuffer* positionsBuffer = _curvesSharedData._positionsBuffer.get();
    MHWRender::MVertexBuffer* colorBuffer = _curvesSharedData._colorBuffer.get();
    MHWRender::MVertexBuffer* normalsBuffer = _curvesSharedData._normalsBuffer.get();
    const PrimvarBufferMap*   primvarBuffers = &_curvesSharedData._primvarBuffers;
    MHWRender::MIndexBuffer*  indexBuffer = drawItemData._indexBuffer.get();

    if (isBoundingBoxItem) {
        const HdVP2BBoxGeom& sharedBBoxGeom = _delegate->GetSharedBBoxGeom();
        positionsBuffer = const_cast<MHWRender::MVertexBuffer*>(sharedBBoxGeom.GetPositionBuffer());
        indexBuffer = const_cast<MHWRender::MIndexBuffer*>(sharedBBoxGeom.GetIndexBuffer());
    }

    _delegate->GetVP2ResourceRegistry().EnqueueCommit([drawItem,
                                                       stateToCommit,
                                                       param,
                                                       positionsBuffer,
                                                       normalsBuffer,
                                                       colorBuffer,
                                                       primvarBuffers,
                                                       indexBuffer]() {
        // This code executes serially, once per basisCurve updated. Keep
        // performance in mind while modifying this code.
        MHWRender::MRenderItem* renderItem = drawItem->GetRenderItem();
        if (ARCH_UNLIKELY(!renderItem))
            return;

        // If available, something changed
        for (const auto& entry : stateToCommit._primvarBufferDataMap) {
            auto& primvarBufferData = entry.second;
            if (!primvarBufferData.empty()) {
                const auto it = primvarBuffers->find(entry.first);
                if (it != primvarBuffers->end()) {
                    if (auto primvarBuffer = it->second.get()) {
                        const auto&  desc = primvarBuffer->descriptor();
                        unsigned int numElems
                            = primvarBufferData.size() / (desc.dataTypeSize() * desc.dimension());
                        primvarBuffer->update(&primvarBufferData[0], 0, numElems, true);
                    }
                }
            }
        }

        // If available, something changed
        if (stateToCommit._indexBufferData)
            indexBuffer->commit(stateToCommit._indexBufferData);

        // If available, something changed
        if (stateToCommit._shader != nullptr) {
            renderItem->setShader(stateToCommit._shader);
            renderItem->setTreatAsTransparent(stateToCommit._isTransparent);
        }

        // If the enable state is changed, then update it.
        if (stateToCommit._enabled != nullptr) {
            renderItem->enable(*stateToCommit._enabled);
        }

        // If the primitive type and stride are changed, then update them.
        if (stateToCommit._primitiveType != nullptr && stateToCommit._primitiveStride != nullptr) {
            auto primitive = *stateToCommit._primitiveType;
            int  stride = *stateToCommit._primitiveStride;
            renderItem->setPrimitive(primitive, stride);

            const bool wantConsolidation = !stateToCommit._renderItemData._usingInstancedDraw
                && primitive != MHWRender::MGeometry::kPatch;
            _SetWantConsolidation(*renderItem, wantConsolidation);
        }

        ProxyRenderDelegate& drawScene = param->GetDrawScene();

        if (stateToCommit._geometryDirty || stateToCommit._boundingBox) {
            MHWRender::MVertexBufferArray vertexBuffers;
            vertexBuffers.addBuffer(kPositionsStr, positionsBuffer);

            if (colorBuffer)
                vertexBuffers.addBuffer(kDiffuseColorStr, colorBuffer);

            if (normalsBuffer)
                vertexBuffers.addBuffer(kNormalsStr, normalsBuffer);

            for (auto& entry : *primvarBuffers) {
                const TfToken&            primvarName = entry.first;
                MHWRender::MVertexBuffer* primvarBuffer = entry.second.get();
                if (primvarBuffer) {
                    vertexBuffers.addBuffer(primvarName.GetText(), primvarBuffer);
                }
            }

            // The API call does three things:
            // - Associate geometric buffers with the render item.
            // - Update bounding box.
            // - Trigger consolidation/instancing update.
            drawScene.setGeometryForRenderItem(
                *renderItem, vertexBuffers, *indexBuffer, stateToCommit._boundingBox);
        }

        // Important, update instance transforms after setting geometry on render items!
        auto&   oldInstanceCount = stateToCommit._renderItemData._instanceCount;
        auto    newInstanceCount = stateToCommit._instanceTransforms->length();
        MString extraColorChannelName = kDiffuseColorStr;
        if (drawItem->ContainsUsage(HdVP2DrawItem::kSelectionHighlight)) {
            extraColorChannelName = kSolidColorStr;
        }

        // GPU instancing has been enabled. We cannot switch to consolidation
        // without recreating render item, so we keep using GPU instancing.
        if (stateToCommit._renderItemData._usingInstancedDraw) {
            if (oldInstanceCount == newInstanceCount) {
                for (unsigned int i = 0; i < newInstanceCount; i++) {
                    // VP2 defines instance ID of the first instance to be 1.
                    drawScene.updateInstanceTransform(
                        *renderItem, i + 1, (*stateToCommit._instanceTransforms)[i]);
                }
            } else {
                drawScene.setInstanceTransformArray(
                    *renderItem, *stateToCommit._instanceTransforms);
            }

            if (stateToCommit._instanceColors->length() == newInstanceCount * kNumColorChannels) {
                drawScene.setExtraInstanceData(
                    *renderItem, extraColorChannelName, *stateToCommit._instanceColors);
            }
        } else if (newInstanceCount >= 1) {
            drawScene.setInstanceTransformArray(*renderItem, *stateToCommit._instanceTransforms);

            if (stateToCommit._instanceColors->length() == newInstanceCount * kNumColorChannels) {
                drawScene.setExtraInstanceData(
                    *renderItem, extraColorChannelName, *stateToCommit._instanceColors);
            }

            stateToCommit._renderItemData._usingInstancedDraw = true;
        } else if (stateToCommit._worldMatrix != nullptr) {
            // Regular non-instanced prims. Consolidation has been turned on by
            // default and will be kept enabled on this case.
            renderItem->setMatrix(stateToCommit._worldMatrix);
        }

        oldInstanceCount = newInstanceCount;
#ifdef MAYA_MRENDERITEM_UFE_IDENTIFIER_SUPPORT
        if (stateToCommit._ufeIdentifiers.length() > 0) {
            drawScene.setUfeIdentifiers(*renderItem, stateToCommit._ufeIdentifiers);
        }
#endif
    });
}

/*! \brief  Add additional dirty bits

    This callback from Rprim gives the prim an opportunity to set
    additional dirty bits based on those already set.  This is done
    before the dirty bits are passed to the scene delegate, so can be
    used to communicate that extra information is needed by the prim to
    process the changes.

    The return value is the new set of dirty bits, which replaces the bits
    passed in.

    See HdRprim::PropagateRprimDirtyBits()
*/
HdDirtyBits HdVP2BasisCurves::_PropagateDirtyBits(HdDirtyBits bits) const
{
    _PropagateDirtyBitsCommon(bits, _reprs);
    return bits;
}

/*! \brief  Initialize the given representation of this Rprim.

    This is called prior to syncing the prim, the first time the repr
    is used.

    \param  reprToken   the name of the repr to initalize.  HdRprim has already
                        resolved the reprName to its final value.

    \param  dirtyBits   an in/out value.  It is initialized to the dirty bits
                        from the change tracker.  InitRepr can then set additional
                        dirty bits if additional data is required from the scene
                        delegate when this repr is synced.

    InitRepr occurs before dirty bit propagation.

    See HdRprim::InitRepr()
*/
void HdVP2BasisCurves::_InitRepr(TfToken const& reprToken, HdDirtyBits* dirtyBits)
{
    auto* const         param = static_cast<HdVP2RenderParam*>(_delegate->GetRenderParam());
    MSubSceneContainer* subSceneContainer = param->GetContainer();
    if (ARCH_UNLIKELY(!subSceneContainer))
        return;

    HdReprSharedPtr repr = _InitReprCommon(*this, reprToken, _reprs, dirtyBits, GetId());
    if (!repr)
        return;

    _BasisCurvesReprConfig::DescArray descs = _GetReprDesc(reprToken);

    for (size_t descIdx = 0; descIdx < descs.size(); ++descIdx) {
        const HdBasisCurvesReprDesc& desc = descs[descIdx];
        if (desc.geomStyle == HdBasisCurvesGeomStyleInvalid) {
            continue;
        }

#if HD_API_VERSION < 35
        auto* drawItem = new HdVP2DrawItem(_delegate, &_sharedData);
#else
        std::unique_ptr<HdVP2DrawItem> drawItem
            = std::make_unique<HdVP2DrawItem>(_delegate, &_sharedData);
#endif

        const MString& renderItemName = drawItem->GetDrawItemName();

        MHWRender::MRenderItem* renderItem = nullptr;

        switch (desc.geomStyle) {
        case HdBasisCurvesGeomStylePatch:
            renderItem = _CreatePatchRenderItem(renderItemName, reprToken);
            drawItem->AddUsage(HdVP2DrawItem::kSelectionHighlight);
#ifdef HAS_DEFAULT_MATERIAL_SUPPORT_API
            renderItem->setDefaultMaterialHandling(MRenderItem::SkipWhenDefaultMaterialActive);
#endif
            break;
        case HdBasisCurvesGeomStyleWire:
            // The item is used for wireframe display and selection highlight.
            if (reprToken == HdReprTokens->wire) {
                renderItem = _CreateWireframeRenderItem(
                    renderItemName,
                    kOpaqueGray,
                    MSelectionMask::kSelectNurbsCurves,
                    MHWRender::MFrameContext::kExcludeNurbsCurves);
                drawItem->AddUsage(HdVP2DrawItem::kSelectionHighlight);
#ifdef HAS_DEFAULT_MATERIAL_SUPPORT_API
                renderItem->setDefaultMaterialHandling(MRenderItem::SkipWhenDefaultMaterialActive);
#endif
            }
            // The item is used for bbox display and selection highlight.
            else if (reprToken == HdVP2ReprTokens->bbox) {
                renderItem = _CreateBoundingBoxRenderItem(
                    renderItemName,
                    kOpaqueGray,
                    MSelectionMask::kSelectNurbsCurves,
                    MHWRender::MFrameContext::kExcludeNurbsCurves);
                drawItem->AddUsage(HdVP2DrawItem::kSelectionHighlight);
#ifdef HAS_DEFAULT_MATERIAL_SUPPORT_API
                renderItem->setDefaultMaterialHandling(MRenderItem::SkipWhenDefaultMaterialActive);
#endif
            }
#ifdef HAS_DEFAULT_MATERIAL_SUPPORT_API
            else if (reprToken == HdVP2ReprTokens->defaultMaterial) {
                renderItem = _CreateWireframeRenderItem(
                    renderItemName,
                    kOpaqueGray,
                    MSelectionMask::kSelectNurbsCurves,
                    MHWRender::MFrameContext::kExcludeNurbsCurves);
                renderItem->setDrawMode(static_cast<MHWRender::MGeometry::DrawMode>(
                    MHWRender::MGeometry::kShaded | MHWRender::MGeometry::kTextured));
                drawItem->AddUsage(HdVP2DrawItem::kSelectionHighlight);
                renderItem->setDefaultMaterialHandling(
                    MRenderItem::DrawOnlyWhenDefaultMaterialActive);
            }
#endif
            break;
#ifndef MAYA_NEW_POINT_SNAPPING_SUPPORT
        case HdBasisCurvesGeomStylePoints:
            renderItem = _CreatePointsRenderItem(
                renderItemName,
                MSelectionMask::kSelectNurbsCurves,
                MHWRender::MFrameContext::kExcludeNurbsCurves);
            break;
#endif
        default: TF_WARN("Unsupported geomStyle"); break;
        }

        if (renderItem) {
            _AddRenderItem(*drawItem, renderItem, *subSceneContainer);
        }
#if HD_API_VERSION < 35
        repr->AddDrawItem(drawItem);
#else
        repr->AddDrawItem(std::move(drawItem));
#endif
    }
}

/*! \brief  Update the named repr object for this Rprim.

    Repr objects are created to support specific reprName tokens, and contain a list of
    HdVP2DrawItems and corresponding RenderItems.
*/
void HdVP2BasisCurves::_UpdateRepr(HdSceneDelegate* sceneDelegate, TfToken const& reprToken)
{
    HdReprSharedPtr const& repr = _GetRepr(reprToken);
    if (!repr) {
        return;
    }

    const _BasisCurvesReprConfig::DescArray& descs = _GetReprDesc(reprToken);
    const size_t                             numDescs = descs.size();
    int                                      drawItemIndex = 0;

    for (size_t i = 0; i < numDescs; ++i) {
        const HdBasisCurvesReprDesc& desc = descs[i];
        if (desc.geomStyle != HdBasisCurvesGeomStyleInvalid) {
            HdVP2DrawItem* drawItem
                = static_cast<HdVP2DrawItem*>(repr->GetDrawItem(drawItemIndex++));
            if (drawItem) {
                _UpdateDrawItem(sceneDelegate, drawItem, reprToken, desc);
            }
        }
    }
}

/*! \brief  Returns the minimal set of dirty bits to place in the
            change tracker for use in the first sync of this prim.
*/
HdDirtyBits HdVP2BasisCurves::GetInitialDirtyBitsMask() const
{
    constexpr HdDirtyBits bits = HdChangeTracker::InitRepr | HdChangeTracker::DirtyExtent
        | HdChangeTracker::DirtyInstancer | HdChangeTracker::DirtyNormals
        | HdChangeTracker::DirtyPoints | HdChangeTracker::DirtyPrimID
        | HdChangeTracker::DirtyPrimvar | HdChangeTracker::DirtyDisplayStyle
        | HdChangeTracker::DirtyRepr | HdChangeTracker::DirtyMaterialId
        | HdChangeTracker::DirtyTopology | HdChangeTracker::DirtyTransform
        | HdChangeTracker::DirtyVisibility | HdChangeTracker::DirtyWidths
        | HdChangeTracker::DirtyComputationPrimvarDesc | HdChangeTracker::DirtyRenderTag
        | DirtySelectionHighlight;

    return bits;
}

/*! \brief  Update _primvarSourceMap, our local cache of raw primvar data.

    This function pulls data from the scene delegate, but defers processing.

    While iterating primvars, we skip "points" (vertex positions) because
    the points primvar is processed separately for direct access later. We
    only call GetPrimvar on primvars that have been marked dirty.
*/
void HdVP2BasisCurves::_UpdatePrimvarSources(
    HdSceneDelegate*     sceneDelegate,
    HdDirtyBits          dirtyBits,
    const TfTokenVector& requiredPrimvars)
{
    ErasePrimvarInfoFunc erasePrimvarInfo
        = [this](const TfToken& name) { _curvesSharedData._primvarSourceMap.erase(name); };

    bool displayColorUpdated = false;
    bool displayOpacityUpdated = false;

    UpdatePrimvarInfoFunc updatePrimvarInfo
        = [&](const TfToken& name, const VtValue& value, const HdInterpolation interpolation) {
              if (name == HdTokens->displayColor) {
                  displayColorUpdated = true;
              } else if (name == HdTokens->displayOpacity) {
                  displayOpacityUpdated = true;
              }
              _curvesSharedData._primvarSourceMap[name] = { value, interpolation };
          };

    _UpdatePrimvarSourcesGeneric(
        sceneDelegate, dirtyBits, requiredPrimvars, *this, updatePrimvarInfo, erasePrimvarInfo);

    // At this point we've searched for the required primvars. Check to see if
    // there are any HdExtComputation which should replace primvar data or fill in for a
    // missing primvar. This is what makes UsdSkel-skinned curves deform.
    _UpdateComputedPrimvarSourcesGeneric(sceneDelegate, requiredPrimvars, *this, updatePrimvarInfo);

    // Only the primvars the prim has are looked at above, so a colour or an opacity it no
    // longer has would be kept, and the curves would stay drawn with it. Without it, the
    // default is used again.
    const auto forgetIfRemoved = [&](const TfToken& name, bool updated) {
        if (!updated && HdChangeTracker::IsPrimvarDirty(dirtyBits, GetId(), name)
            && _curvesSharedData._primvarSourceMap.count(name) != 0
            && !_HasPrimvar(sceneDelegate, *this, name)) {
            erasePrimvarInfo(name);
        }
    };
    forgetIfRemoved(HdTokens->displayColor, displayColorUpdated);
    forgetIfRemoved(HdTokens->displayOpacity, displayOpacityUpdated);
}

/*! \brief  Create render item for smoothHull repr.
 */
MHWRender::MRenderItem*
HdVP2BasisCurves::_CreatePatchRenderItem(const MString& name, const TfToken& reprToken) const
{
    MHWRender::MRenderItem* const renderItem = MHWRender::MRenderItem::Create(
        name, MHWRender::MRenderItem::MaterialSceneItem, MHWRender::MGeometry::kLines);

    MHWRender::MGeometry::DrawMode drawMode = static_cast<MHWRender::MGeometry::DrawMode>(
        MHWRender::MGeometry::kShaded | MHWRender::MGeometry::kTextured);
    if (reprToken == HdVP2ReprTokens->smoothHull) {
        drawMode = MHWRender::MGeometry::kTextured;
    } else if (reprToken == HdVP2ReprTokens->smoothHullUntextured) {
        drawMode = MHWRender::MGeometry::kShaded;
    }

    renderItem->setDrawMode(drawMode);
    renderItem->castsShadows(false);
    renderItem->receivesShadows(false);
    renderItem->setShader(_delegate->Get3dSolidShader(kOpaqueGray));
    _InitRenderItemCommon(renderItem);

#ifdef MAYA_NEW_POINT_SNAPPING_SUPPORT
    MSelectionMask selectionMask(MSelectionMask::kSelectNurbsCurves);
    selectionMask.addMask(MSelectionMask::kSelectPointsForGravity);
    renderItem->setSelectionMask(selectionMask);
#else
    renderItem->setSelectionMask(MSelectionMask::kSelectNurbsCurves);
#endif

    renderItem->setObjectTypeExclusionFlag(MHWRender::MFrameContext::kExcludeNurbsCurves);

    return renderItem;
}

PXR_NAMESPACE_CLOSE_SCOPE
