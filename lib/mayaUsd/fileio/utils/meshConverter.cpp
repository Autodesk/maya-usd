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
#include "meshConverter.h"

#include <mayaUsd/fileio/jobs/jobArgs.h>
#include <mayaUsd/fileio/translators/translatorGprim.h>
#include <mayaUsd/fileio/utils/meshReadUtils.h>
#include <mayaUsd/fileio/utils/meshWriteUtils.h>
#include <mayaUsd/utils/util.h>

#include <pxr/base/gf/vec3f.h>
#include <pxr/base/tf/diagnostic.h>
#include <pxr/base/vt/array.h>

#include <maya/MFnDagNode.h>
#include <maya/MFnMesh.h>
#include <maya/MStatus.h>
#include <maya/MStringArray.h>

#include <set>
#include <string>
#include <vector>

PXR_NAMESPACE_OPEN_SCOPE

namespace {

// Finds the single non-intermediate mesh shape at or below the given DAG path.
// Returns false (and issues a runtime error) if there are zero or several.
bool _ResolveMeshShape(const MDagPath& inputPath, MDagPath* meshPath)
{
    if (inputPath.hasFn(MFn::kMesh) && inputPath.node().hasFn(MFn::kMesh)) {
        *meshPath = inputPath;
        return true;
    }

    unsigned int numShapes = 0;
    inputPath.numberOfShapesDirectlyBelow(numShapes);

    std::vector<MDagPath> meshShapes;
    for (unsigned int i = 0; i < numShapes; ++i) {
        MDagPath shapePath = inputPath;
        if (shapePath.extendToShapeDirectlyBelow(i) != MS::kSuccess)
            continue;
        if (!shapePath.node().hasFn(MFn::kMesh))
            continue;
        MFnDagNode shapeFn(shapePath);
        if (shapeFn.isIntermediateObject())
            continue;
        meshShapes.push_back(shapePath);
    }

    if (meshShapes.size() != 1) {
        TF_RUNTIME_ERROR(
            "Expected exactly one mesh shape under '%s', found %zu.",
            inputPath.fullPathName().asChar(),
            meshShapes.size());
        return false;
    }

    *meshPath = meshShapes[0];
    return true;
}

// Returns the mesh at the start of the deformer chain, or a null object to use
// the final mesh. Warns when a full rest pose cannot be found.
MObject _GetRestPoseMesh(const MDagPath& meshDagPath, const MFnMesh& finalMesh)
{
    bool          deformersRemain = false;
    const MObject restMesh = UsdMayaMeshWriteUtils::getRestPoseMesh(meshDagPath, &deformersRemain);
    if (deformersRemain) {
        TF_WARN(
            "Mesh '%s': mesh-editing history after deformers prevents a full rest pose; some "
            "deformation remains in the exported points.",
            meshDagPath.fullPathName().asChar());
    }
    if (restMesh.isNull()) {
        return MObject();
    }

    // UVs, color sets and component tags come from the final mesh, so the rest
    // mesh must have the same topology.
    MStatus       status;
    const MFnMesh restFn(restMesh, &status);
    if (!status || restFn.numVertices() != finalMesh.numVertices()
        || restFn.numPolygons() != finalMesh.numPolygons()
        || restFn.numFaceVertices() != finalMesh.numFaceVertices()) {
        TF_WARN(
            "Mesh '%s': the rest pose mesh does not have the same topology as the final mesh; "
            "exporting the deformed mesh instead.",
            meshDagPath.fullPathName().asChar());
        return MObject();
    }
    return restMesh;
}

} // namespace

UsdGeomMesh UsdMayaMeshConverter::convertToUsdMesh(
    const MDagPath&             meshDagPath,
    const UsdStagePtr&          stage,
    const SdfPath&              path,
    const UsdMayaJobExportArgs& args,
    const UsdTimeCode&          time,
    FlexibleSparseValueWriter*  valueWriter)
{
    if (!stage) {
        TF_RUNTIME_ERROR("Cannot convert mesh: invalid stage.");
        return UsdGeomMesh();
    }
    if (!path.IsPrimPath()) {
        TF_RUNTIME_ERROR("Cannot convert mesh: '%s' is not a prim path.", path.GetText());
        return UsdGeomMesh();
    }

    MDagPath meshPath;
    if (!_ResolveMeshShape(meshDagPath, &meshPath))
        return UsdGeomMesh();

    if (!UsdMayaMeshWriteUtils::isMeshValid(meshPath)) {
        TF_RUNTIME_ERROR("Cannot convert invalid mesh '%s'.", meshPath.fullPathName().asChar());
        return UsdGeomMesh();
    }

    // Remove what this call authored if the conversion fails, but never a prim
    // spec that was there before.
    const bool hadPrimSpec = bool(stage->GetEditTarget().GetPrimSpecForScenePath(path));
    const auto fail = [&]() {
        if (!hadPrimSpec) {
            stage->RemovePrim(path);
        }
        return UsdGeomMesh();
    };

    UsdGeomMesh usdMesh = UsdGeomMesh::Define(stage, path);
    if (!usdMesh) {
        TF_RUNTIME_ERROR("Could not define UsdGeomMesh at path '%s'.", path.GetText());
        return UsdGeomMesh();
    }

    if (time.IsDefault()) {
        // Gprim attributes (doubleSided, orientation), as the export prim writer
        // writes them.
        UsdMayaTranslatorGprim::Write(
            meshPath.node(),
            usdMesh,
            nullptr,
            UsdMayaTranslatorGprim::GetSidedness(args.geomSidedness));

        // Exporting the reference object only once, at the default time.
        if (args.referenceObjectMode != UsdMayaJobExportArgsTokens->none) {
            UsdMayaMeshWriteUtils::exportReferenceMesh(
                usdMesh,
                meshPath.node(),
                args.referenceObjectMode == UsdMayaJobExportArgsTokens->defaultToMesh);
        }
    }

    FlexibleSparseValueWriter localValueWriter(args.writeDefaults);
    if (!valueWriter)
        valueWriter = &localValueWriter;

    if (!writeMeshAttrs(meshPath, usdMesh, args, time, valueWriter)) {
        TF_RUNTIME_ERROR("Failed to convert mesh '%s'.", meshPath.fullPathName().asChar());
        return fail();
    }

    return usdMesh;
}

bool UsdMayaMeshConverter::writeMeshAttrs(
    const MDagPath&              meshDagPath,
    UsdGeomMesh&                 primSchema,
    const UsdMayaJobExportArgs&  args,
    const UsdTimeCode&           usdTime,
    FlexibleSparseValueWriter*   valueWriter,
    const GeometrySources&       sources,
    const std::set<std::string>& excludeColorSets)
{
    MStatus status { MS::kSuccess };

    // This is the mesh that "lives" at the end of this dag node. We should
    // always pull user-editable "sidecar" data like color sets and tags from
    // this mesh.
    MFnMesh finalMesh(meshDagPath, &status);
    if (!status) {
        TF_RUNTIME_ERROR(
            "Failed to get final mesh at DAG path: %s", meshDagPath.fullPathName().asChar());
        return false;
    }

    // The geometry mesh is used only for geometric data such as vertices,
    // faces and normals, while the final mesh is used for UVs, color sets
    // and user-defined tagging (e.g. subdiv tags). They differ when exporting
    // skinning, blend shapes or the rest pose.
    MObject topologyObj = sources.topologyMesh;
    if (topologyObj.isNull() && args.restPose) {
        topologyObj = _GetRestPoseMesh(meshDagPath, finalMesh);
    }
    if (topologyObj.isNull()) {
        topologyObj = finalMesh.object();
    }
    const MObject pointsObj = sources.pointsMesh.isNull() ? topologyObj : sources.pointsMesh;

    MFnMesh geomMesh(topologyObj, &status);
    if (!status) {
        TF_RUNTIME_ERROR(
            "Failed to get geom mesh at DAG path: %s", meshDagPath.fullPathName().asChar());
        return false;
    }

    MFnMesh pointsMesh(pointsObj, &status);
    if (!status) {
        TF_RUNTIME_ERROR(
            "Failed to get points mesh at DAG path: %s", meshDagPath.fullPathName().asChar());
        return false;
    }

    // Write points
    UsdMayaMeshWriteUtils::writePointsData(
        pointsMesh,
        primSchema,
        usdTime,
        UsdMayaUtil::GetExportDistanceConversionScalar(args.metersPerUnit),
        valueWriter);

    // Write faceVertexIndices
    UsdMayaMeshWriteUtils::writeFaceVertexIndicesData(geomMesh, primSchema, usdTime, valueWriter);

    // Read subdiv scheme tagging. If not set, we default to defaultMeshScheme
    // flag (this is specified by the job args but defaults to catmullClark).
    TfToken sdScheme = UsdMayaMeshWriteUtils::getSubdivScheme(finalMesh);
    if (sdScheme.IsEmpty()) {
        sdScheme = args.defaultMeshScheme;
    }
    primSchema.CreateSubdivisionSchemeAttr(VtValue(sdScheme), true);

    if (sdScheme == UsdGeomTokens->none) {
        // Polygonal mesh - export normals.
        bool emitNormals = true; // Write mesh normals if USD_EmitNormals is not present
        UsdMayaMeshReadUtils::getEmitNormalsTag(finalMesh, &emitNormals);
        if (emitNormals) {
            UsdMayaMeshWriteUtils::writeNormalsData(geomMesh, primSchema, usdTime, valueWriter);
        }
    } else {
        // Subdivision surface - export subdiv-specific attributes.
        UsdMayaMeshWriteUtils::writeSubdivInterpBound(finalMesh, primSchema, valueWriter);

        UsdMayaMeshWriteUtils::writeSubdivFVLinearInterpolation(finalMesh, primSchema, valueWriter);

        UsdMayaMeshWriteUtils::assignSubDivTagsToUSDPrim(finalMesh, primSchema, valueWriter);
    }

    // Holes - we treat InvisibleFaces as holes
    UsdMayaMeshWriteUtils::writeInvisibleFacesData(finalMesh, primSchema, valueWriter);

    // == Write UVSets as Vec2f Primvars
    if (args.exportMeshUVs) {
        UsdMayaMeshWriteUtils::writeUVSetsAsVec2fPrimvars(
            finalMesh,
            primSchema,
            usdTime,
            valueWriter,
            args.preserveUVSetNames,
            args.remapUVSetsTo);
    }

    // == Gather ColorSets
    std::vector<std::string> colorSetNames;
    if (args.exportColorSets) {
        MStringArray mayaColorSetNames;
        status = finalMesh.getColorSetNames(mayaColorSetNames);
        colorSetNames.reserve(mayaColorSetNames.length());
        for (unsigned int i = 0; i < mayaColorSetNames.length(); i++) {
            colorSetNames.emplace_back(mayaColorSetNames[i].asChar());
        }
    }

    std::set<std::string> colorSetNamesSet(colorSetNames.begin(), colorSetNames.end());

    VtArray<GfVec3f> shadersRGBData;
    VtArray<float>   shadersAlphaData;
    TfToken          shadersInterpolation;
    VtArray<int>     shadersAssignmentIndices;
    // check if its safe to export display opacity
    bool exportDisplayOpacity = false;

    // If we're exporting displayColor or we have color sets, gather colors and
    // opacities from the shaders assigned to the mesh and/or its faces.
    // If we find a displayColor color set, the shader colors and opacities
    // will be used to fill in unauthored/unpainted faces in the color set.
    if (args.exportDisplayColor || !colorSetNames.empty()) {
        UsdMayaUtil::GetLinearShaderColor(
            finalMesh,
            &shadersRGBData,
            &shadersAlphaData,
            &shadersInterpolation,
            &shadersAssignmentIndices);
    }

    for (const std::string& colorSetName : colorSetNames) {

        if (excludeColorSets.count(colorSetName) > 0)
            continue;

        bool isDisplayColor = false;

        if (colorSetName == UsdMayaMeshPrimvarTokens->DisplayColorColorSetName.GetString()) {
            if (!args.exportDisplayColor) {
                continue;
            }
            isDisplayColor = true;
        }

        if (colorSetName == UsdMayaMeshPrimvarTokens->DisplayOpacityColorSetName.GetString()) {
            // We only export opacity when we are exporting display color
            // and the color is float3
            // if its float4 it will split to color and alpha
            if (!exportDisplayOpacity) {
                TF_WARN(
                    "Mesh \"%s\" has a color set named \"%s\", "
                    "which is a reserved Primvar name in USD. Skipping...",
                    finalMesh.fullPathName().asChar(),
                    UsdMayaMeshPrimvarTokens->DisplayOpacityColorSetName.GetText());
                continue;
            }
        }
        VtArray<GfVec3f>              RGBData;
        VtArray<float>                AlphaData;
        TfToken                       interpolation;
        VtArray<int>                  assignmentIndices;
        MFnMesh::MColorRepresentation colorSetRep;
        bool                          clamped = false;

        if (!UsdMayaMeshWriteUtils::getMeshColorSetData(
                finalMesh,
                MString(colorSetName.c_str()),
                isDisplayColor,
                shadersRGBData,
                shadersAlphaData,
                shadersAssignmentIndices,
                &RGBData,
                &AlphaData,
                &interpolation,
                &assignmentIndices,
                &colorSetRep,
                &clamped)) {
            TF_WARN(
                "Unable to retrieve colorSet data: %s on mesh: %s. "
                "Skipping...",
                colorSetName.c_str(),
                finalMesh.fullPathName().asChar());
            continue;
        }

        if (isDisplayColor) {
            // We tag the resulting displayColor/displayOpacity primvar as
            // authored to make sure we reconstruct the color set on import.
            UsdMayaMeshWriteUtils::addDisplayPrimvars(
                primSchema,
                usdTime,
                colorSetRep,
                RGBData,
                AlphaData,
                interpolation,
                assignmentIndices,
                clamped,
                true,
                valueWriter);

            // We can only export display opacity separately if display color doesn't contain alpha
            // data
            if (colorSetRep == MFnMesh::kRGB) {
                exportDisplayOpacity = true;
            }
        } else {
            const std::string sanitizedName = UsdMayaUtil::SanitizeColorSetName(colorSetName);
            // if our sanitized name is different than our current one and the
            // sanitized name already exists, it means 2 things are trying to
            // write to the same primvar.  warn and continue.
            if (colorSetName != sanitizedName && colorSetNamesSet.count(sanitizedName) > 0) {
                TF_WARN(
                    "Skipping colorSet '%s' as the colorSet '%s' exists as "
                    "well.",
                    colorSetName.c_str(),
                    sanitizedName.c_str());
                continue;
            }

            TfToken colorSetNameToken = TfToken(sanitizedName);
            if (colorSetRep == MFnMesh::kAlpha) {
                UsdMayaMeshWriteUtils::createAlphaPrimVar(
                    primSchema,
                    colorSetNameToken,
                    usdTime,
                    AlphaData,
                    interpolation,
                    assignmentIndices,
                    clamped,
                    valueWriter);
            } else if (colorSetRep == MFnMesh::kRGB) {
                UsdMayaMeshWriteUtils::createRGBPrimVar(
                    primSchema,
                    colorSetNameToken,
                    usdTime,
                    RGBData,
                    interpolation,
                    assignmentIndices,
                    clamped,
                    valueWriter);
            } else if (colorSetRep == MFnMesh::kRGBA) {
                UsdMayaMeshWriteUtils::createRGBAPrimVar(
                    primSchema,
                    colorSetNameToken,
                    usdTime,
                    RGBData,
                    AlphaData,
                    interpolation,
                    assignmentIndices,
                    clamped,
                    valueWriter);
            }
        }
    }

    // UsdMayaMeshWriteUtils::addDisplayPrimvars() will only author displayColor and displayOpacity
    // if no authored opinions exist, so the code below only has an effect if
    // we did NOT find a displayColor color set above.
    if (args.exportDisplayColor) {
        // Using the shader default values (an alpha of zero, in particular)
        // results in Gprims rendering the same way in usdview as they do in
        // Maya (i.e. unassigned components are invisible).
        //
        // Since these colors come from the shaders and not a colorset, we are
        // not adding the clamp attribute as custom data. We also don't need to
        // reconstruct a color set from them on import since they originated
        // from the bound shader(s), so the authored flag is set to false.
        UsdMayaMeshWriteUtils::addDisplayPrimvars(
            primSchema,
            usdTime,
            MFnMesh::kRGBA,
            shadersRGBData,
            shadersAlphaData,
            shadersInterpolation,
            shadersAssignmentIndices,
            false,
            false,
            valueWriter);
    }

    if (args.exportComponentTags) {
        UsdMayaMeshWriteUtils::exportComponentTags(primSchema, meshDagPath.node());
    }

    return true;
}

PXR_NAMESPACE_CLOSE_SCOPE
