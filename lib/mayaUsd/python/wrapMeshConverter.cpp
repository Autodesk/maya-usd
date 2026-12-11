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
#include <mayaUsd/fileio/jobs/jobArgs.h>
#include <mayaUsd/fileio/utils/meshConverter.h>
#include <mayaUsd/utils/util.h>

#include <pxr/base/tf/diagnostic.h>
#include <pxr/base/vt/dictionary.h>
#include <pxr/usd/sdf/path.h>
#include <pxr/usd/usd/stage.h>
#include <pxr/usd/usd/timeCode.h>
#include <pxr/usd/usdGeom/mesh.h>
#include <pxr/usd/usdGeom/metrics.h>
#include <pxr/usd/usdGeom/tokens.h>
#include <pxr_python.h>

#include <maya/MDagPath.h>
#include <maya/MGlobal.h>
#include <maya/MSelectionList.h>

#include <string>

using namespace PXR_BOOST_PYTHON_NAMESPACE;

PXR_NAMESPACE_USING_DIRECTIVE

namespace {

// Removes from the dictionary the keys whose value type does not match the
// type of the default value, so that they keep their default value. The job
// arguments would otherwise read them as false or empty.
VtDictionary _removeMistypedKeys(const VtDictionary& dict)
{
    const VtDictionary& defaults = UsdMayaJobExportArgs::GetDefaultDictionary();

    VtDictionary result;
    for (const auto& entry : dict) {
        const auto defaultIter = defaults.find(entry.first);
        if (defaultIter == defaults.end()) {
            // Unknown keys are ignored by the job arguments.
            result[entry.first] = entry.second;
            continue;
        }
        // Python callers easily pass ints for booleans and doubles, which
        // mayaUSDExport accepts too.
        if (entry.second.IsHolding<int>()) {
            const int intValue = entry.second.UncheckedGet<int>();
            if (defaultIter->second.IsHolding<double>()) {
                result[entry.first] = VtValue(static_cast<double>(intValue));
                continue;
            }
            if (defaultIter->second.IsHolding<bool>()) {
                result[entry.first] = VtValue(intValue != 0);
                continue;
            }
        }
        if (entry.second.GetType() != defaultIter->second.GetType()) {
            TF_WARN(
                "Mesh conversion option '%s' has type '%s' but '%s' was expected; using the "
                "default value.",
                entry.first.c_str(),
                entry.second.GetTypeName().c_str(),
                defaultIter->second.GetTypeName().c_str());
            continue;
        }
        result[entry.first] = entry.second;
    }
    return result;
}

// Builds the export job arguments that configure the conversion from the
// Python options dictionary (mayaUSDExport flag names).
UsdMayaJobExportArgs _createExportArgs(const VtDictionary& options)
{
    return UsdMayaJobExportArgs::CreateFromDictionary(
        _removeMistypedKeys(options), UsdMayaUtil::MDagPathSet(), MSelectionList());
}

// Note: the stage is passed by raw C++ reference and a smart pointer is created
//       on-the-fly. Otherwise, the stage you pass in Python would become invalid
//       during the call. (See wrapCopyLayerPrims.cpp.)
UsdGeomMesh _convertToUsdMesh(
    const std::string&  mayaPath,
    UsdStage&           stage,
    const SdfPath&      path,
    const VtDictionary& options,
    const UsdTimeCode&  time)
{
    const MDagPath dagPath = UsdMayaUtil::nameToDagPath(mayaPath);
    if (!dagPath.isValid()) {
        TF_RUNTIME_ERROR("Cannot convert mesh: '%s' is not a Maya DAG node.", mayaPath.c_str());
        return UsdGeomMesh();
    }

    UsdStageRefPtr stagePtr(&stage);
    return UsdMayaMeshConverter::convertToUsdMesh(
        dagPath, stagePtr, path, _createExportArgs(options), time);
}

// Authors the metersPerUnit and upAxis stage metadata matching the points
// written with the given options, as mayaUSDExport does. The up axis is not
// converted: the points use Maya's. Private: used by meshExport.exportMeshes().
void _setStageMetadata(UsdStage& stage, const VtDictionary& options)
{
    UsdStageRefPtr stagePtr(&stage);
    UsdGeomSetStageMetersPerUnit(stagePtr, _createExportArgs(options).metersPerUnit);
    UsdGeomSetStageUpAxis(stagePtr, MGlobal::isZAxisUp() ? UsdGeomTokens->z : UsdGeomTokens->y);
}

class MeshConverterScope
{
};

} // namespace

void wrapMeshConverter()
{
    class_<MeshConverterScope, noncopyable>("MeshConverter", no_init)
        .def(
            "convertToUsdMesh",
            &_convertToUsdMesh,
            (arg("mayaPath"),
             arg("stage"),
             arg("path"),
             arg("options") = VtDictionary(),
             arg("time") = UsdTimeCode::Default()))
        .staticmethod("convertToUsdMesh")
        .def(
            "_setStageMetadata",
            &_setStageMetadata,
            (arg("stage"), arg("options") = VtDictionary()))
        .staticmethod("_setStageMetadata");
}
