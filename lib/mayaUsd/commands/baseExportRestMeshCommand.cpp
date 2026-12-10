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
#include "baseExportRestMeshCommand.h"

#include <mayaUsd/fileio/flexibleSparseValueWriter.h>
#include <mayaUsd/fileio/utils/meshWriteUtils.h>
#include <mayaUsd/utils/util.h>

#include <pxr/base/tf/stringUtils.h>
#include <pxr/base/vt/array.h>
#include <pxr/usd/sdf/path.h>
#include <pxr/usd/usd/stage.h>
#include <pxr/usd/usdGeom/mesh.h>
#include <pxr/usd/usdGeom/metrics.h>
#include <pxr/usd/usdGeom/pointBased.h>
#include <pxr/usd/usdGeom/tokens.h>

#include <maya/MArgDatabase.h>
#include <maya/MArgList.h>
#include <maya/MDagPath.h>
#include <maya/MDistance.h>
#include <maya/MFnDagNode.h>
#include <maya/MFnMesh.h>
#include <maya/MGlobal.h>
#include <maya/MItDag.h>
#include <maya/MSelectionList.h>
#include <maya/MStringArray.h>
#include <maya/MSyntax.h>

#include <set>
#include <string>
#include <vector>

PXR_NAMESPACE_USING_DIRECTIVE

namespace MAYAUSD_NS_DEF {

namespace {

/// Adds the non-intermediate meshes at or below \p path to \p meshes, skipping duplicates.
void collectMeshes(const MDagPath& path, std::vector<MDagPath>& meshes)
{
    std::set<std::string> known;
    for (const MDagPath& mesh : meshes) {
        known.insert(mesh.fullPathName().asChar());
    }

    MItDag itDag;
    itDag.reset(path, MItDag::kDepthFirst, MFn::kMesh);
    for (; !itDag.isDone(); itDag.next()) {
        MDagPath meshPath;
        itDag.getPath(meshPath);
        if (!MFnDagNode(meshPath).isIntermediateObject()
            && known.insert(meshPath.fullPathName().asChar()).second) {
            meshes.push_back(meshPath);
        }
    }
}

/// Returns the full paths of the DAG nodes named like the last component of \p name.
MStringArray findDagNodesByName(const MString& name)
{
    MStringArray  paths;
    const MString shortName = name.substring(name.rindex('|') + 1, name.length() - 1);
    for (MItDag itDag; !itDag.isDone(); itDag.next()) {
        MDagPath path;
        itDag.getPath(path);
        if (MFnDagNode(path).name() == shortName) {
            paths.append(path.fullPathName());
        }
    }
    return paths;
}

/// Writes the rest mesh of \p path as the prim \p primPath, scaling the points by \p unitScale.
/// Returns false (after reporting the error) if the mesh has no usable rest mesh.
bool writeRestMesh(
    const UsdStagePtr&         stage,
    const SdfPath&             primPath,
    const MDagPath&            path,
    double                     unitScale,
    FlexibleSparseValueWriter& valueWriter)
{
    UsdGeomMesh primSchema = UsdGeomMesh::Define(stage, primPath);
    primSchema.CreateDoubleSidedAttr(VtValue(true), true);

    // The final mesh is the one at the end of the DAG node: it holds the sidecar data (UVs, tags).
    // The geometry comes from the start of the deformer chain.
    MFnMesh finalMesh(path);
    MObject restMesh = UsdMayaMeshWriteUtils::getRestMeshObject(path);
    if (restMesh.isNull()) {
        MGlobal::displayWarning(
            MString("No deformer found on ") + path.fullPathName() + ", exporting the mesh as is.");
    }
    const MFnMesh geomMesh(restMesh.isNull() ? finalMesh.object() : restMesh);

    // The sidecar data is indexed by the final mesh, so both must have the same topology.
    if (geomMesh.numVertices() != finalMesh.numVertices()
        || geomMesh.numPolygons() != finalMesh.numPolygons()
        || geomMesh.numFaceVertices() != finalMesh.numFaceVertices()) {
        MGlobal::displayError(
            path.fullPathName() + " changes topology after its deformers, no rest mesh to export.");
        return false;
    }

    const UsdTimeCode time = UsdTimeCode::Default();
    UsdMayaMeshWriteUtils::writePointsData(geomMesh, primSchema, time, unitScale, &valueWriter);
    UsdMayaMeshWriteUtils::writeMeshTopology(
        geomMesh, finalMesh, primSchema, UsdGeomTokens->catmullClark, time, &valueWriter);
    UsdMayaMeshWriteUtils::writeUVSetsAsVec2fPrimvars(
        finalMesh, primSchema, time, &valueWriter, false, {});
    UsdMayaMeshWriteUtils::exportComponentTags(primSchema, path.node());

    VtVec3fArray points, extent;
    primSchema.GetPointsAttr().Get(&points);
    UsdGeomPointBased::ComputeExtent(points, &extent);
    primSchema.CreateExtentAttr(VtValue(extent), true);
    return true;
}

} // namespace

MStatus MayaUSDExportRestMeshCommand::doIt(const MArgList& args)
{
    MStatus      status;
    MArgDatabase argData(syntax(), args, &status);
    CHECK_MSTATUS_AND_RETURN_IT(status);

    MString file;
    if (!argData.isFlagSet("file") || !argData.getFlagArgument("file", 0, file)) {
        MGlobal::displayError("-file is required.");
        return MS::kInvalidParameter;
    }

    // The requested meshes win over the selection.
    MSelectionList targets;
    if (argData.isFlagSet("mesh")) {
        for (unsigned int i = 0; i < argData.numberOfFlagUses("mesh"); ++i) {
            MArgList nameArgs;
            argData.getFlagArgumentList("mesh", i, nameArgs);
            const MString name = nameArgs.asString(0);
            if (!targets.add(name)) {
                // Adding fails for a name that matches no node or several: tell which.
                const MStringArray candidates = findDagNodesByName(name);
                const bool         ambiguous = candidates.length() > 1 && name.indexW('|') < 0;
                MString error = name + (ambiguous ? " is ambiguous, use one of:" : " not found.");
                for (unsigned int j = 0; ambiguous && j < candidates.length(); ++j) {
                    error += MString(" ") + candidates[j];
                }
                MGlobal::displayError(error);
                return MS::kInvalidParameter;
            }
        }
    } else {
        MGlobal::getActiveSelectionList(targets);
    }

    std::vector<MDagPath> meshes;
    for (unsigned int i = 0; i < targets.length(); ++i) {
        MDagPath path;
        if (targets.getDagPath(i, path)) {
            collectMeshes(path, meshes);
        }
    }
    if (meshes.empty()) {
        MGlobal::displayError("No mesh to export.");
        return MS::kFailure;
    }

    // Built in memory and exported at the end, so a failure leaves no file behind.
    UsdStageRefPtr stage = UsdStage::CreateInMemory();
    UsdGeomSetStageUpAxis(stage, MGlobal::isYAxisUp() ? UsdGeomTokens->y : UsdGeomTokens->z);
    // Same default as the regular export: the UI unit.
    const double metersPerUnit
        = UsdMayaUtil::ConvertMDistanceUnitToUsdGeomLinearUnit(MDistance::uiUnit());
    UsdGeomSetStageMetersPerUnit(stage, metersPerUnit);
    const double unitScale = UsdMayaUtil::GetExportDistanceConversionScalar(metersPerUnit);

    FlexibleSparseValueWriter valueWriter;
    std::set<std::string>     usedNames;
    for (const MDagPath& meshPath : meshes) {
        // Name the prim after the transform, adding a number if the name is already taken.
        MDagPath transformPath(meshPath);
        transformPath.pop();
        const std::string baseName
            = TfMakeValidIdentifier(MFnDagNode(transformPath).name().asChar());
        std::string name = baseName;
        for (int n = 1; !usedNames.insert(name).second; ++n) {
            name = baseName + std::to_string(n);
        }
        if (!writeRestMesh(
                stage,
                SdfPath::AbsoluteRootPath().AppendChild(TfToken(name)),
                meshPath,
                unitScale,
                valueWriter)) {
            return MS::kFailure;
        }
    }

    if (meshes.size() == 1) {
        stage->SetDefaultPrim(stage->GetPseudoRoot().GetChildren().front());
    }
    if (!stage->Export(file.asChar())) {
        MGlobal::displayError(MString("Unable to write ") + file);
        return MS::kFailure;
    }
    return MS::kSuccess;
}

MSyntax MayaUSDExportRestMeshCommand::createSyntax()
{
    MSyntax syntax;
    syntax.addFlag("-f", "-file", MSyntax::kString);
    syntax.addFlag("-m", "-mesh", MSyntax::kString);
    syntax.makeFlagMultiUse("-mesh");

    syntax.enableQuery(false);
    syntax.enableEdit(false);

    return syntax;
}

void* MayaUSDExportRestMeshCommand::creator() { return new MayaUSDExportRestMeshCommand(); }

} // namespace MAYAUSD_NS_DEF
