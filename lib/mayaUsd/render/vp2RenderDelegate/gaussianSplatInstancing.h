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
#ifndef HDVP2_GAUSSIAN_SPLAT_INSTANCING_H
#define HDVP2_GAUSSIAN_SPLAT_INSTANCING_H

#include "mayaPrimCommon.h"

#include <pxr/usd/sdf/path.h>

#include <maya/MHWGeometry.h>

namespace MAYAUSD_NS_DEF {

/*! \brief  Instancing state of one splat draw item, built on a worker thread for its commit.

    The instance matrices, which include the world matrix of the prim, and the UFE identifiers of
    the instances are in the commit state of the item.
*/
struct HdVP2GaussianSplatInstancing
{
    //! Whether the Rprim has an instancer. It never changes during the life of the Rprim: Hydra
    //! replaces the Rprim when a prim starts or stops being instanced.
    bool _instanced { false };

    //! Whether the instancer draws no instance: the item is then disabled.
    bool _noInstances { false };
};

/*! \brief  Apply the instancing state to a render item. Main thread only.

    Run after the geometry of the item is set. An instanced item draws with the identity matrix
    and gets its instance array, set once and then updated in place while the count does not
    change. A plain item gets its world matrix.

    \param hasGeometry whether the item has its streams. An instanced item without them, such as
           the points item while the points are not built, gets its instances once it has them.
    \param allowTransparentInstances whether VP2 draws the instances of the item in one hardware
           instanced draw even when it is transparent, instead of one clone per instance.
*/
void HdVP2GaussianSplatCommitInstancing(
    PXR_NS::ProxyRenderDelegate&        drawScene,
    MHWRender::MRenderItem&             renderItem,
    const PXR_NS::MayaUsdCommitState&   stateToCommit,
    const HdVP2GaussianSplatInstancing& instancing,
    bool                                hasGeometry,
    bool                                allowTransparentInstances,
    const PXR_NS::SdfPath&              id);

} // namespace MAYAUSD_NS_DEF

#endif // HDVP2_GAUSSIAN_SPLAT_INSTANCING_H
