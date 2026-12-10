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
#include "exportStageEdits.h"

#include <mayaUsd/base/tokens.h>

#include <usdUfe/utils/stageEdits.h>

#include <pxr/base/tf/fileUtils.h>
#include <pxr/base/tf/pathUtils.h>
#include <pxr/base/tf/stringUtils.h>
#include <pxr/usd/sdf/changeBlock.h>
#include <pxr/usd/sdf/layer.h>
#include <pxr/usd/sdf/primSpec.h>
#include <pxr/usd/sdf/schema.h>

namespace MAYAUSD_NS_DEF {

namespace {

// Opinions that Maya-USD authors in the session layer for its own needs. They only
// make sense in the Maya scene, so they are not exported:
//   - on prims edited as Maya: the pull information, and the deactivation of the prim
//     (so that only the Maya data shows), see fileio/pullInformation.cpp,
//   - on MayaReference prims: the name of the Maya reference node, see
//     fileio/translators/translatorMayaReference.cpp,
//   - the text color of the prims in the Outliner, see displayCustomControl.py.
const char* const     kPullPrimMetadataKey = "Maya:Pull:DagPath";
const PXR_NS::TfToken kMayaReferenceNodeName("MayaReferenceNodeName");
const char* const     kOutlinerColorKeys[] = { "Autodesk:Use Text Color", "Autodesk:Text Color" };

// Removes the value at the key path, and the dictionaries it leaves empty.
void removeValueAtPath(PXR_NS::VtDictionary& dict, const std::string& keyPath)
{
    dict.EraseValueAtPath(keyPath);

    std::vector<std::string> keys = PXR_NS::TfStringTokenize(keyPath, ":");
    while (keys.size() > 1) {
        keys.pop_back();
        const PXR_NS::VtValue* parent = dict.GetValueAtPath(keys);
        if (!parent || !parent->IsHolding<PXR_NS::VtDictionary>()
            || !parent->UncheckedGet<PXR_NS::VtDictionary>().empty())
            break;
        dict.EraseValueAtPath(keys);
    }
}

// Removes the Maya-USD bookkeeping (see above) from a copy of the session layer.
void removeMayaUsdBookkeeping(const PXR_NS::SdfLayerHandle& layer)
{
    PXR_NS::SdfChangeBlock changeBlock;

    std::vector<PXR_NS::SdfPath> primPaths;
    layer->Traverse(PXR_NS::SdfPath::AbsoluteRootPath(), [&](const PXR_NS::SdfPath& path) {
        if (layer->GetSpecType(path) == PXR_NS::SdfSpecTypePrim)
            primPaths.push_back(path);
    });

    for (const PXR_NS::SdfPath& path : primPaths) {
        const PXR_NS::SdfPrimSpecHandle prim = layer->GetPrimAtPath(path);
        if (PXR_NS::SdfPropertySpecHandle property
            = layer->GetPropertyAtPath(path.AppendProperty(kMayaReferenceNodeName)))
            prim->RemoveProperty(property);

        PXR_NS::VtValue customData;
        if (!layer->HasField(path, PXR_NS::SdfFieldKeys->CustomData, &customData)
            || !customData.IsHolding<PXR_NS::VtDictionary>())
            continue;

        PXR_NS::VtDictionary dict = customData.UncheckedGet<PXR_NS::VtDictionary>();
        if (dict.GetValueAtPath(kPullPrimMetadataKey))
            layer->EraseField(path, PXR_NS::SdfFieldKeys->Active);

        removeValueAtPath(dict, kPullPrimMetadataKey);
        for (const char* key : kOutlinerColorKeys)
            removeValueAtPath(dict, key);

        if (dict.empty())
            layer->EraseField(path, PXR_NS::SdfFieldKeys->CustomData);
        else
            layer->SetField(path, PXR_NS::SdfFieldKeys->CustomData, PXR_NS::VtValue(dict));
    }
}

} // namespace

bool hasSessionLayerEdits(const PXR_NS::UsdStageRefPtr& stage)
{
    const PXR_NS::SdfLayerHandle session
        = stage ? stage->GetSessionLayer() : PXR_NS::SdfLayerHandle();
    if (!session || session->IsEmpty())
        return false;

    PXR_NS::SdfLayerRefPtr copy = PXR_NS::SdfLayer::CreateAnonymous("session");
    copy->TransferContent(session);
    removeMayaUsdBookkeeping(copy);

    // Overs and the specs of their children don't change anything by themselves.
    bool hasEdits = copy->GetNumSubLayerPaths() > 0;
    copy->Traverse(PXR_NS::SdfPath::AbsoluteRootPath(), [&](const PXR_NS::SdfPath& path) {
        if (hasEdits || path.IsAbsoluteRootPath())
            return;
        for (const PXR_NS::TfToken& field : copy->ListFields(path)) {
            if (PXR_NS::SdfSchema::GetInstance().HoldsChildren(field))
                continue;
            if (field == PXR_NS::SdfFieldKeys->Specifier
                && copy->GetFieldAs<PXR_NS::SdfSpecifier>(path, field, PXR_NS::SdfSpecifierOver)
                    == PXR_NS::SdfSpecifierOver)
                continue;
            hasEdits = true;
            return;
        }
    });
    return hasEdits;
}

std::string getStageEditsFolder(const std::string& exportFilePath)
{
    const std::string baseName
        = PXR_NS::TfStringGetBeforeSuffix(PXR_NS::TfGetBaseName(exportFilePath));
    return PXR_NS::TfStringCatPaths(PXR_NS::TfGetPathName(exportFilePath), baseName + "_edits");
}

ExportedStageEdits exportStageEdits(
    const PXR_NS::UsdStageRefPtr& stage,
    const std::string&            destFolder,
    const std::string&            fileFormat,
    bool                          relativeOriginalPaths)
{
    ExportedStageEdits result;
    if (!stage)
        return result;

    const std::string path = PXR_NS::TfStringCatPaths(
        destFolder, std::string("edits.") + (fileFormat == "usda" ? "usda" : "usdc"));

    UsdUfe::StageEditsOptions options;
    options.layerPath = path;
    options.relativeOriginalPaths = relativeOriginalPaths;
    options.sessionLayerFilter = removeMayaUsdBookkeeping;

    UsdUfe::StageEdits edits = UsdUfe::extractStageEdits(stage, options);
    result.warnings = std::move(edits.warnings);
    if (!edits.layer
        || (edits.layer->GetRootPrims().empty() && edits.layer->GetNumSubLayerPaths() == 0))
        return result;

    // Don't export the bookkeeping of the unshared stages of Maya-USD.
    PXR_NS::VtDictionary customData = edits.layer->GetCustomLayerData();
    if (customData.erase(PXR_NS::MayaUsdMetadata->ReferencedLayers.GetString()) > 0) {
        if (customData.empty())
            edits.layer->ClearCustomLayerData();
        else
            edits.layer->SetCustomLayerData(customData);
    }

    // Never overwrite a layer that is open, e.g. the edits of a previous export opened
    // in a stage: the stage would be changed under its feet.
    if (PXR_NS::SdfLayer::Find(path)) {
        result.warnings.push_back(PXR_NS::TfStringPrintf(
            "Could not write the file '%s': it is open in Maya. Close the stages using it, or "
            "export to another file.",
            path.c_str()));
        return result;
    }

    if (!PXR_NS::TfIsDir(destFolder) && !PXR_NS::TfMakeDirs(destFolder, -1, true)) {
        result.warnings.push_back(
            PXR_NS::TfStringPrintf("Could not create the folder '%s'.", destFolder.c_str()));
        return result;
    }

    if (!edits.layer->Export(path)) {
        result.warnings.push_back(
            PXR_NS::TfStringPrintf("Could not write the file '%s'.", path.c_str()));
        return result;
    }

    result.referencedLayer = path;
    return result;
}

} // namespace MAYAUSD_NS_DEF
