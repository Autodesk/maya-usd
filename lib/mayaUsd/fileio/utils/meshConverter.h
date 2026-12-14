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
#ifndef PXRUSDMAYA_MESH_CONVERTER_H
#define PXRUSDMAYA_MESH_CONVERTER_H

#include <mayaUsd/base/api.h>
#include <mayaUsd/fileio/flexibleSparseValueWriter.h>

#include <pxr/pxr.h>
#include <pxr/usd/sdf/path.h>
#include <pxr/usd/usd/stage.h>
#include <pxr/usd/usd/timeCode.h>
#include <pxr/usd/usdGeom/mesh.h>

#include <maya/MDagPath.h>
#include <maya/MObject.h>

#include <set>
#include <string>

PXR_NAMESPACE_OPEN_SCOPE

struct UsdMayaJobExportArgs;

/// Converts Maya meshes to UsdGeomMesh.
/// See ./lib/mayaUsd/fileio/doc/Mesh_conversion_API.md for more details.
namespace UsdMayaMeshConverter {

/// Defines a UsdGeomMesh at \p path on \p stage and writes the Maya mesh
/// \p meshDagPath (a shape or its transform) at \p time. No transform,
/// material or skinning data is written.
///
/// On failure, issues a runtime error and returns an invalid mesh. The input
/// is validated before anything is authored; there is no rollback after that.
MAYAUSD_CORE_PUBLIC
UsdGeomMesh convertToUsdMesh(
    const MDagPath&             meshDagPath,
    const UsdStagePtr&          stage,
    const SdfPath&              path,
    const UsdMayaJobExportArgs& args,
    const UsdTimeCode&          time = UsdTimeCode::Default(),
    FlexibleSparseValueWriter*  valueWriter = nullptr);

/// \name For the mesh writer
/// Use convertToUsdMesh() instead.
/// @{

/// Returns the mesh at the start of the deformer chain of \p meshDagPath, or a
/// null object when there are no deformers or no usable rest pose (a warning
/// is issued in the latter case).
MAYAUSD_CORE_PUBLIC
MObject getRestPoseMesh(const MDagPath& meshDagPath);

/// Meshes to read geometry from instead of the final mesh, for skinning and
/// blend shapes.
struct GeometrySources
{
    MObject topologyMesh; ///< Faces, indices and normals. Null: the converter decides.
    MObject pointsMesh;   ///< Points and extent. Null: same as topologyMesh.
};

/// Writes the attributes of the mesh shape \p meshDagPath onto \p usdMesh,
/// skipping the color sets in \p excludeColorSets.
MAYAUSD_CORE_PUBLIC
bool writeMeshAttrs(
    const MDagPath&              meshDagPath,
    UsdGeomMesh&                 usdMesh,
    const UsdMayaJobExportArgs&  args,
    const UsdTimeCode&           time,
    FlexibleSparseValueWriter*   valueWriter,
    const GeometrySources&       sources = GeometrySources(),
    const std::set<std::string>& excludeColorSets = std::set<std::string>());

/// @}

} // namespace UsdMayaMeshConverter

PXR_NAMESPACE_CLOSE_SCOPE

#endif
