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
#include "gaussianSplatInstancing.h"

#include "gaussianSplat.h"
#include "instancer.h"
#include "proxyRenderDelegate.h"
#include "renderParam.h"

#include <pxr/base/tf/diagnostic.h>
#include <pxr/imaging/hd/renderIndex.h>
#include <pxr/imaging/hd/selection.h>

#include <maya/MMatrixArray.h>

#include <memory>
#include <vector>

namespace MAYAUSD_NS_DEF {

/*! \brief  Build the instancing state of a draw item. Worker thread.

    The instancer gives one matrix per instance. They are pulled at each update, as the instancer
    dirty bits do not tell what changed. Each instance matrix is the world matrix of the item
    followed by the instance matrix, as for the points.

    The selection bounding box item has the instances that are selected: none while the Rprim is not
    selected, all when it is fully selected.
*/
HdVP2GaussianSplatInstancing HdVP2GaussianSplat::_UpdateInstancing(
    PXR_NS::HdSceneDelegate*    sceneDelegate,
    PXR_NS::MayaUsdCommitState& stateToCommit,
    DrawItemIndex               itemIndex) const
{
    HdVP2GaussianSplatInstancing instancing;
    instancing._instanced = !GetInstancerId().IsEmpty();
    if (!instancing._instanced) {
        return instancing;
    }

    const PXR_NS::SdfPath& id = GetId();
    auto* const param = static_cast<PXR_NS::HdVP2RenderParam*>(_delegate->GetRenderParam());
    PXR_NS::ProxyRenderDelegate& drawScene = param->GetDrawScene();

    stateToCommit._instanceTransforms = std::make_shared<MMatrixArray>();
    if (itemIndex == kSelectionBBoxItem && _selectionStatus == kUnselected) {
        instancing._noInstances = true;
        return instancing;
    }

    PXR_NS::HdRenderIndex&  renderIndex = sceneDelegate->GetRenderIndex();
    PXR_NS::HdVP2Instancer* instancer
        = static_cast<PXR_NS::HdVP2Instancer*>(renderIndex.GetInstancer(GetInstancerId()));
    const PXR_NS::VtMatrix4dArray transforms
        = instancer ? instancer->GetInstanceTransforms(id) : PXR_NS::VtMatrix4dArray();
    const unsigned int instanceCount = static_cast<unsigned int>(transforms.size());

    // The instances of a partial selection that are selected. Ids are positions in the visible
    // list, as for the points.
    std::vector<bool> selected;
    if (itemIndex == kSelectionBBoxItem && _selectionStatus == kPartiallySelected) {
        selected.assign(instanceCount, false);
        const auto markSelected = [&](const PXR_NS::HdSelection::PrimSelectionState* state) {
            if (!state) {
                return;
            }
            for (const auto& indexArray : state->instanceIndices) {
                for (const int index : indexArray) {
                    if (index >= 0 && index < static_cast<int>(instanceCount)) {
                        selected[index] = true;
                    }
                }
            }
        };
        markSelected(drawScene.GetActiveSelectionState(id));
        markSelected(drawScene.GetLeadSelectionState(id));
    }

    const MMatrix&              worldMatrix = stateToCommit._renderItemData._worldMatrix;
    const PXR_NS::SdfPathVector usdPaths = instanceCount > 0
        ? drawScene.GetScenePrimPaths(id, instanceCount)
        : PXR_NS::SdfPathVector();

    MMatrix instanceMatrix;
    for (unsigned int i = 0; i < instanceCount; ++i) {
        if (!selected.empty() && !selected[i]) {
            continue;
        }
        transforms[i].Get(instanceMatrix.matrix);
        stateToCommit._instanceTransforms->append(worldMatrix * instanceMatrix);
        stateToCommit._ufeIdentifiers.append(usdPaths[i].GetString().c_str());
    }
    instancing._noInstances = stateToCommit._instanceTransforms->length() == 0;
    return instancing;
}

void HdVP2GaussianSplatCommitInstancing(
    PXR_NS::ProxyRenderDelegate&        drawScene,
    MHWRender::MRenderItem&             renderItem,
    const PXR_NS::MayaUsdCommitState&   stateToCommit,
    const HdVP2GaussianSplatInstancing& instancing,
    const bool                          hasGeometry,
    const bool                          allowTransparentInstances,
    const PXR_NS::SdfPath&              id)
{
    if (!instancing._instanced) {
        if (stateToCommit._worldMatrix != nullptr) {
            renderItem.setMatrix(stateToCommit._worldMatrix);
        }
        return;
    }

    const std::shared_ptr<MMatrixArray>& transforms = stateToCommit._instanceTransforms;
    if (!transforms || !hasGeometry) {
        return;
    }

    PXR_NS::HdVP2DrawItem::RenderItemData& itemData = stateToCommit._renderItemData;
    const unsigned int                     newInstanceCount = transforms->length();

    if (!itemData._usingInstancedDraw) {
        if (newInstanceCount == 0) {
            return;
        }
        // The instance matrices include the world matrix of the prim.
        const MMatrix identity;
        renderItem.setMatrix(&identity);
        if (!drawScene.setInstanceTransformArray(renderItem, *transforms)) {
            // Tried again at the next update.
            TF_WARN(
                "Gaussian splat %s: could not set %u instance transforms.",
                id.GetText(),
                newInstanceCount);
            return;
        }
        itemData._usingInstancedDraw = true;
    } else if (newInstanceCount == 0) {
        // The item is disabled: drop the stale instances.
        drawScene.removeAllInstances(renderItem);
    } else if (itemData._instanceCount == newInstanceCount) {
        for (unsigned int i = 0; i < newInstanceCount; ++i) {
            // VP2 defines instance ID of the first instance to be 1.
            drawScene.updateInstanceTransform(renderItem, i + 1, (*transforms)[i]);
        }
    } else {
        drawScene.setInstanceTransformArray(renderItem, *transforms);
    }
    itemData._instanceCount = newInstanceCount;

    // Without it, VP2 draws a transparent instanced item as one clone per instance, each clone
    // drawing every instance again: translucent splats would thicken with the instance count.
    if (allowTransparentInstances && newInstanceCount > 0) {
        drawScene.setAllowTransparentInstances(renderItem, true);
    }

#ifdef MAYA_MRENDERITEM_UFE_IDENTIFIER_SUPPORT
    if (stateToCommit._ufeIdentifiers.length() > 0) {
        drawScene.setUfeIdentifiers(renderItem, stateToCommit._ufeIdentifiers);
    }
#endif
}

} // namespace MAYAUSD_NS_DEF
