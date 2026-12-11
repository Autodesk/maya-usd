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

/// Converts Maya meshes to UsdGeomMesh prims.
///
/// The same code is used by the mayaUSDExport mesh writer, so a converted mesh
/// carries the same geometry data as an exported one with the same arguments.
///
/// The conversion is configured with export job arguments. Only those that
/// affect a single mesh are used: exportUVs, preserveUVSetNames, remapUVSetsTo,
/// exportColorSets, exportDisplayColor, exportComponentTags, defaultMeshScheme,
/// referenceObjectMode, geomSidedness, restPose, writeDefaults, and unit /
/// metersPerUnit. Build them with UsdMayaJobExportArgs::CreateFromDictionary(),
/// using the mayaUSDExport flag names as keys.
///
/// The converter writes no transforms, no material bindings and no skinning or
/// blend shape data.
namespace UsdMayaMeshConverter {

/// Converts the Maya mesh at \p meshDagPath (a mesh shape or its transform)
/// into a UsdGeomMesh defined at \p path in the current edit target of
/// \p stage, at time \p time.
///
/// With the restPose argument on, the same rest points are written at every
/// time.
///
/// Returns an invalid UsdGeomMesh and issues a runtime error on failure. If
/// the edit target had no prim spec at \p path before the call, the prim
/// spec created by the call is removed on failure.
MAYAUSD_CORE_PUBLIC
UsdGeomMesh convertToUsdMesh(
    const MDagPath&             meshDagPath,
    const UsdStagePtr&          stage,
    const SdfPath&              path,
    const UsdMayaJobExportArgs& args,
    const UsdTimeCode&          time = UsdTimeCode::Default(),
    FlexibleSparseValueWriter*  valueWriter = nullptr);

/// \name For prim writers
/// Used by the export mesh writer. Not meant to be called directly: use
/// convertToUsdMesh() instead.
/// @{

/// Geometry sources that override what the converter would pick itself, for
/// skinning and blend shapes.
struct GeometrySources
{
    /// Faces, face-vertex indices and normals. Null: decided by the converter.
    MObject topologyMesh;
    /// Points and extents. Null: same as topologyMesh.
    MObject pointsMesh;
};

/// Writes the mesh attributes of the Maya mesh shape \p meshDagPath onto
/// the existing \p usdMesh at time \p time. The color sets named in
/// \p excludeColorSets are not written.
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
