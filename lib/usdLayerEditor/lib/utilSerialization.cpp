////
//// Copyright 2021 Autodesk
////
//// Licensed under the Apache License, Version 2.0 (the "License");
//// you may not use this file except in compliance with the License.
//// You may obtain a copy of the License at
////
////     http://www.apache.org/licenses/LICENSE-2.0
////
//// Unless required by applicable law or agreed to in writing, software
//// distributed under the License is distributed on an "AS IS" BASIS,
//// WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
//// See the License for the specific language governing permissions and
//// limitations under the License.
////

#include "utilSerialization.h"

#include <usdLayerEditor/lib/layerEditorDCCFunctions.h>
#include <usdLayerEditor/lib/layerLocking.h>
#include <usdLayerEditor/lib/layerMuting.h>
#include <usdLayerEditor/lib/tokens.h>
#include <usdLayerEditor/lib/utilFileSystem.h>

#include <usdUfe/ufe/Utils.h>
#include <usdUfe/utils/fileSystem.h>

#include <pxr/base/tf/stringUtils.h>
#include <pxr/base/vt/dictionary.h>
#include <pxr/pxr.h>
#include <pxr/usd/sdf/layer.h>
#include <pxr/usd/sdf/layerUtils.h>
#include <pxr/usd/usd/stageCache.h>
#include <pxr/usd/usd/stageCacheContext.h>
#if PXR_VERSION >= 2508
#include <pxr/usd/sdf/usdFileFormat.h>
#include <pxr/usd/sdf/usdaFileFormat.h>
#include <pxr/usd/sdf/usdcFileFormat.h>
#else
#include <pxr/usd/usd/usdFileFormat.h>
#include <pxr/usd/usd/usdaFileFormat.h>
#include <pxr/usd/usd/usdcFileFormat.h>
#endif
#include <ufe/pathString.h>

#include <ghc/fs_std.hpp>

#include <algorithm>
#include <string>

PXR_NAMESPACE_USING_DIRECTIVE

namespace UsdLayerEditor {
namespace Serialization {

enum LayerEditorSerializationErrors
{
    NoAnonLayerProvided,
    CannotSaveNonAnonLayer,
    CannotSaveAnonLayerWhenSysLocked,
    FailedAnonLayerSave,
    FailedAnonLayerReload
};

TF_REGISTRY_FUNCTION(TfEnum)
{
    TF_ADD_ENUM_NAME(NoAnonLayerProvided, "No anonymous layer provided.");
    TF_ADD_ENUM_NAME(CannotSaveNonAnonLayer, "Cannot save non anonymous layer.");
    TF_ADD_ENUM_NAME(
        CannotSaveAnonLayerWhenSysLocked, "Cannot save non anonymous layer that is sys locked.");
    TF_ADD_ENUM_NAME(FailedAnonLayerSave, "Anonymous layer has failed.");
    TF_ADD_ENUM_NAME(FailedAnonLayerReload, "Anonymous layer reload has failed.");
};

class RecursionDetector
{
public:
    RecursionDetector() { }
    void push(const std::string& path) { _paths.push_back(path); }

    void pop() { _paths.pop_back(); }
    bool contains(const std::string& in_path) const
    {
        return !in_path.empty()
            && std::find(_paths.cbegin(), _paths.cend(), in_path) != _paths.cend();
    }

    std::vector<std::string> _paths;
};

void populateChildren(
    const std::string&           objectPath,
    const UsdStageRefPtr&        stage,
    SdfLayerRefPtr               layer,
    RecursionDetector*           recursionDetector,
    LayerInfos&                  anonLayersToSave,
    std::vector<SdfLayerRefPtr>& dirtyLayersToSave)
{
    auto subPaths = layer->GetSubLayerPaths();

    RecursionDetector defaultDetector;
    if (!recursionDetector) {
        recursionDetector = &defaultDetector;
    }
    recursionDetector->push(layer->GetRealPath());

    for (auto iter = subPaths.rbegin(); iter != subPaths.rend(); ++iter) {
        std::string path = *iter;
        std::string actualPath = PXR_NS::SdfComputeAssetPathRelativeToLayer(layer, path);
        auto        subLayer = PXR_NS::SdfLayer::FindOrOpen(actualPath);
        if (subLayer && !recursionDetector->contains(subLayer->GetRealPath())) {
            populateChildren(
                objectPath,
                stage,
                subLayer,
                recursionDetector,
                anonLayersToSave,
                dirtyLayersToSave);

            if (subLayer->IsAnonymous()) {
                LayerInfo info;
                info.stage = stage;
                info.layer = subLayer;
                info.parent._objectPath = objectPath;
                info.parent._layerParent = layer;
                anonLayersToSave.push_back(info);
            } else if (subLayer->IsDirty()) {
                dirtyLayersToSave.push_back(subLayer);
            }
        }
    }

    recursionDetector->pop();
}

void updateMutedLayers(
    const UsdStageRefPtr& stage,
    const SdfLayerRefPtr& oldLayer,
    const SdfLayerRefPtr& newLayer)
{
    if (!stage)
        return;
    if (!oldLayer)
        return;
    if (!newLayer)
        return;

    if (stage->IsLayerMuted(oldLayer->GetIdentifier())) {
        addMutedLayer(newLayer);
        stage->MuteLayer(newLayer->GetIdentifier());
    }
}

void updateLockedLayers(
    const std::string&    proxyPath,
    const SdfLayerRefPtr& oldLayer,
    const SdfLayerRefPtr& newLayer)
{
    if (!oldLayer)
        return;
    if (!newLayer)
        return;

    if (isLayerSystemLocked(oldLayer)) {
        lockLayer(proxyPath, newLayer, LayerLock_SystemLocked);
    } else if (isLayerLocked(oldLayer)) {
        lockLayer(proxyPath, newLayer, LayerLock_Locked);
    }
}

std::vector<PXR_NS::UsdStageCache*> getStageCaches() { return UsdLayerEditor::getStageCaches(); }

void updateAllCachedStageWithLayer(SdfLayerRefPtr originalLayer, const std::string& newFilePath)
{
    // Update all known stage caches managed by the Maya USD plugin that contained
    // stages using the original anonymous layer so that new stagesusing new saved
    // layer are created with the load rules and the muted layers of the original
    // stage.
    SdfLayerRefPtr newLayer = SdfLayer::FindOrOpen(newFilePath);
    if (!newLayer) {
        TF_WARN("The filename %s is an invalid file name for a layer.", newFilePath.c_str());
        return;
    }
    for (PXR_NS::UsdStageCache* cache : getStageCaches()) {
        UsdStageCacheContext        ctx(*cache);
        std::vector<UsdStageRefPtr> stages = cache->FindAllMatching(originalLayer);
        for (const auto& stage : stages) {
            auto sessionLayer = stage->GetSessionLayer();
            // Note: See comments in lib\mayaUsd\nodes\proxyShapeBase.cpp, in the
            //       function computeInStageDataCached() about requirements about
            //       matching UsdStage::Open() arguments to find a stage.
            auto newStage = UsdStage::UsdStage::Open(
                newLayer, sessionLayer, UsdStage::InitialLoadSet::LoadNone);
            newStage->SetLoadRules(stage->GetLoadRules());
            newStage->MuteAndUnmuteLayers(stage->GetMutedLayers(), {});
        }
    }
}

std::string suggestedStartFolder(PXR_NS::UsdStageRefPtr stage)
{
    PXR_NS::SdfLayerRefPtr root = stage ? stage->GetRootLayer() : nullptr;
    if (!root && !root->IsAnonymous()) {
        return root->GetRealPath();
    }

    return getDCCSceneDir();
}

std::string generateUniqueLayerFileName(const std::string& basename, const SdfLayerRefPtr& layer)
{
    std::string layerNumber("1");
    if (layer)
        layerNumber = UsdUfe::FileSystem::getNumberSuffix(layer->GetDisplayName());
#if PXR_VERSION >= 2508
    const std::string ext = PXR_NS::SdfUsdFileFormatTokens->Id.GetText();
#else
    const std::string ext = PXR_NS::UsdUsdFileFormatTokens->Id.GetText();
#endif
    std::string layerFilename;

    // Default tags contain "anonymous", which we never want in a file name.
    const std::string tag = layer ? layer->GetDisplayName() : std::string();
    if (!tag.empty() && PXR_NS::TfStringToLower(tag).find("anonymous") == std::string::npos) {
        layerFilename = tag + "." + ext;
    } else {
        layerFilename = basename + "-layer" + layerNumber + "." + ext;
    }
    const std::string dir = getSceneFolder();

    return UsdUfe::FileSystem::ensureUniqueFileName(
        UsdUfe::FileSystem::appendPaths(dir, layerFilename));
}

std::string usdFormatArgOption()
{
    const bool binary = getSaveLayerFormatBinary();
#if PXR_VERSION >= 2508
    return binary ? PXR_NS::SdfUsdcFileFormatTokens->Id.GetText()
                  : PXR_NS::SdfUsdaFileFormatTokens->Id.GetText();
#else
    return binary ? PXR_NS::UsdUsdcFileFormatTokens->Id.GetText()
                  : PXR_NS::UsdUsdaFileFormatTokens->Id.GetText();
#endif
}

/* static */
USDUnsavedEditsOption serializeUsdEditsLocationOption()
{
    // Default is to save back to .usd files, set it to that if the optionVar doesn't exist yet.
    // optionVar's are also just ints so make sure the value is a correct one.
    // If we end up initializing the value then write it back to the optionVar itself.
    int saveOption = getSerializedUsdEditsLocation();
    if (saveOption < kSaveToUSDFiles || saveOption > kIgnoreUSDEdits) {
        saveOption = kSaveToUSDFiles;
        setSerializedUsdEditsLocation(saveOption);
    }

    if (saveOption == kSaveToSceneFile) {
        return kSaveToSceneFile;
    } else if (saveOption == kIgnoreUSDEdits) {
        return kIgnoreUSDEdits;
    } else {
        return kSaveToUSDFiles;
    }
} // namespace MAYAUSD_NS_DEF

static bool isCompatibleWithSave(
    SdfLayerRefPtr     layer,
    const std::string& filePath,
    const std::string& formatArg)
{
    if (!layer)
        return false;

    // Save cannot specify the filename, so the file name must match to use save.
    if (layer->GetRealPath() != filePath)
        return false;

#if PXR_VERSION >= 2508
    const TfToken underlyingFormat = SdfUsdFileFormat::GetUnderlyingFormatForLayer(*layer);
#else
    const TfToken underlyingFormat = UsdUsdFileFormat::GetUnderlyingFormatForLayer(*layer);
#endif
    if (underlyingFormat.size()) {
        return underlyingFormat == formatArg;
    } else {
        const SdfFileFormat::FileFormatArguments currentFormatArgs
            = layer->GetFileFormatArguments();

        // If we cannot find the format argument then we cannot validate that the file format
        // match so we err to the side of safety and claim they don't match.
        const auto keyAndValue = currentFormatArgs.find("format");
        if (keyAndValue == currentFormatArgs.end())
            return false;

        return keyAndValue->second == formatArg;
    }
}

void setLayerUpAxisAndUnits(const SdfLayerRefPtr& layer)
{
    if (!layer || !layer->PermissionToEdit())
        return;
    UsdLayerEditor::setLayerUpAxisAndUnits(layer);
}

namespace {
// Writes the file paths of the render layer system relative to the file written:
// - a render layer holds asset paths, which are made relative to its own file.
// - the root layer holds the registry of the render layers, whose identifiers are made relative
//   to the root's file. This matters when the root is anonymous, as it has no file yet to be
//   relative to, and when it is written to another folder.
// Does nothing for any other layer. The paths are rolled back unless keep() is called and the
// layer ended up being the file that was written, in which case it keeps resolving the same files.
// An anonymous or moved root is replaced by the one reopened from the file, so it needs no paths.
//
// A user lock disables editing but still allows saving. Rewriting the paths and rolling them back
// are edits, so the lock is lifted meanwhile.
class ScopedRenderLayerRelativePaths
{
public:
    ScopedRenderLayerRelativePaths(const SdfLayerRefPtr& layer, const std::string& filePath)
        : _layer(layer)
        , _filePath(filePath)
    {
        if (!layer)
            return;

        _wasLocked = !layer->PermissionToEdit();
        if (_wasLocked)
            layer->SetPermissionToEdit(true);

        if (isRenderLayer(layer)) {
            _rewritten = UsdUfe::FileSystem::makeAssetPathsRelativeToFile(layer, filePath);
        } else {
            // Only the custom data may be modified, so that is all to put back.
            _customData = layer->GetCustomLayerData();
            _customDataChanged = makeRenderLayerRegistryRelative(layer, filePath);
        }
    }

    ~ScopedRenderLayerRelativePaths()
    {
        if (!_layer)
            return;

        if (!_keep || _layer->GetRealPath() != _filePath) {
            UsdUfe::FileSystem::restoreAssetPaths(_layer, _rewritten);
            if (_customDataChanged)
                _layer->SetCustomLayerData(_customData);
        }
        if (_wasLocked)
            _layer->SetPermissionToEdit(false);
    }

    // The layer was written: keep the relative paths.
    void keep() { _keep = true; }

    ScopedRenderLayerRelativePaths(const ScopedRenderLayerRelativePaths&) = delete;
    ScopedRenderLayerRelativePaths& operator=(const ScopedRenderLayerRelativePaths&) = delete;

private:
    SdfLayerHandle                          _layer;
    std::string                             _filePath;
    UsdUfe::FileSystem::RewrittenAssetPaths _rewritten;  // Set for a render layer.
    VtDictionary                            _customData; // Set for a root layer.
    bool                                    _customDataChanged = false;
    bool                                    _wasLocked = false; // Lifted, so relock on exit.
    bool                                    _keep = false;
};
} // namespace

bool saveLayerWithFormat(
    SdfLayerRefPtr     layer,
    const std::string& requestedFilePath,
    const std::string& requestedFormatArg)
{
    const std::string& filePath
        = requestedFilePath.empty() ? layer->GetRealPath() : requestedFilePath;

    const std::string& formatArg
        = requestedFormatArg.empty() ? usdFormatArgOption() : requestedFormatArg;

    UsdUfe::FileSystem::updatePostponedRelativePaths(layer, filePath);

    ScopedRenderLayerRelativePaths renderLayerPaths(layer, filePath);

    if (isCompatibleWithSave(layer, filePath, formatArg)) {
        if (!layer->Save()) {
            return false;
        }
    } else {
        PXR_NS::SdfFileFormat::FileFormatArguments args;
#if PXR_VERSION >= 2508
        args[SdfUsdFileFormatTokens->FormatArg] = formatArg;
#else
        args[UsdUsdFileFormatTokens->FormatArg] = formatArg;
#endif
        if (!layer->Export(filePath, "", args)) {
            return false;
        }
    }

    renderLayerPaths.keep();

    // Update all known stage caches if the layer was saved to a new file path.
    // Skip this step when the layer's file path hasn't changed to avoid unnecessary stage
    // recompositions.
    if (!requestedFilePath.empty()) {
        updateAllCachedStageWithLayer(layer, filePath);
    }

    return true;
}

std::string getSceneFolder()
{
    std::string fileDir = getDCCSceneDir();
    if (fileDir.empty()) {
        fileDir = getDCCWorkspaceScenesDir();
    }

    return fileDir;
}

std::string generateUniqueFileName(const std::string& basename)
{
    return UsdUfe::FileSystem::getUniqueFileName(
        getSceneFolder(),
        !basename.empty() ? basename : "anonymous",
#if PXR_VERSION >= 2508
        PXR_NS::SdfUsdFileFormatTokens->Id.GetText());
#else
        PXR_NS::UsdUsdFileFormatTokens->Id.GetText());
#endif
}

void updateTargetLayer(const UsdStageRefPtr& stage, const SdfLayerRefPtr& layer)
{
    if (stage && layer && stage->HasLocalLayer(layer)) {
        stage->SetEditTarget(layer);
    }
}

void updateTargetLayer(const std::string& ufeObjectPath, const SdfLayerRefPtr& layer)
{
    if (auto stage = UsdUfe::getStage(Ufe::PathString::path(ufeObjectPath))) {
        updateTargetLayer(UsdStageRefPtr(stage), layer);
    }
}

void updateRootLayer(
    const std::string&    proxy,
    const std::string&    layerPath,
    UsdStageRefPtr        stage,
    const SdfLayerRefPtr& layer,
    bool                  isTargetLayer)
{
    UsdLayerEditor::updateDCCObjectRootLayer(proxy, layerPath, layer, isTargetLayer);
}

SdfLayerRefPtr saveAnonymousLayer(
    UsdStageRefPtr     stage,
    SdfLayerRefPtr     anonLayer,
    LayerParent        parent,
    const std::string& basename,
    std::string        formatArg,
    std::string*       errorMsg)
{
    PathInfo pathInfo;
    pathInfo.absolutePath = generateUniqueLayerFileName(basename, anonLayer);
    return saveAnonymousLayer(stage, anonLayer, pathInfo, parent, formatArg, errorMsg);
}

SdfLayerRefPtr saveAnonymousLayer(
    UsdStageRefPtr  stage,
    SdfLayerRefPtr  anonLayer,
    const PathInfo& pathInfo,
    LayerParent     parent,
    std::string     formatArg,
    std::string*    errorMsg)
{
    UsdUfe::FileSystem::FileBackup backup(pathInfo.absolutePath);
    std::string                    filePath(pathInfo.absolutePath);

    if (!anonLayer) {
        TF_ERROR(NoAnonLayerProvided, "No layer provided to save to '%s'", filePath.c_str());
        return nullptr;
    }

    if (!anonLayer->IsAnonymous()) {
        TF_ERROR(
            CannotSaveNonAnonLayer,
            "Cannot save non-anonymous layer '%s' under a different file name",
            anonLayer->GetDisplayName().c_str());
        return nullptr;
    }

    if (isLayerSystemLocked(anonLayer)) {
        TF_ERROR(
            CannotSaveAnonLayerWhenSysLocked,
            "Cannot save layer '%s' when system-locked",
            anonLayer->GetDisplayName().c_str());
        return nullptr;
    }

    // Only set up-axis and units metadata on the root layer
    // and only if it is anonymous before being saved.
    if (stage->GetRootLayer() == anonLayer) {
        setLayerUpAxisAndUnits(anonLayer);
    }

    ensureUSDFileExtension(filePath);

    const SdfLayerRefPtr previousTarget = stage->GetEditTarget().GetLayer();
    const bool           wasTargetLayer = (previousTarget == anonLayer);

    if (!saveLayerWithFormat(anonLayer, filePath, formatArg)) {
        TF_ERROR(
            FailedAnonLayerSave,
            "Failed to save layer '%s' to '%s'",
            anonLayer->GetDisplayName().c_str(),
            filePath.c_str());
        return nullptr;
    }

    auto       parentLayer = parent._layerParent;
    const bool isSubLayer = (parentLayer != nullptr);

    if (pathInfo.savePathAsRelative) {
        if (!pathInfo.customRelativeAnchor.empty()) {
            std::string relativePathAnchor = pathInfo.customRelativeAnchor;
            filePath = UsdUfe::FileSystem::makePathRelativeTo(filePath, relativePathAnchor).first;
        } else if (isSubLayer) {
            filePath = UsdUfe::FileSystem::getPathRelativeToLayerFile(filePath, parentLayer);
            if (fs::filesystem::path(filePath).is_absolute()) {
                UsdUfe::FileSystem::markPathAsPostponedRelative(parentLayer, filePath);
            }
        } else {
            filePath = FileSystem::getPathRelativeToDCCSceneFile(filePath);
        }
    } else {
        if (isSubLayer) {
            UsdUfe::FileSystem::unmarkPathAsPostponedRelative(parentLayer, filePath);
        }
    }

    // Note: we need to open the layer with the absolute path. The relative path is only
    //       used by the parent layer to refer to the sub-layer relative to itself. When
    //       opening the layer in isolation, we need to use the absolute path. Failure to
    //       do so will make finding the layer by its own identifier fail! A symptom of
    //       this failure is that drag-and-drop in the Layer Manager UI fails immediately
    //       after saving a layer with a relative path.
    SdfLayerRefPtr newLayer = SdfLayer::FindOrOpen(pathInfo.absolutePath);

    if (!newLayer) {
        TF_ERROR(
            FailedAnonLayerReload,
            "Failed to reload layer '%s' from '%s'",
            anonLayer->GetDisplayName().c_str(),
            filePath.c_str());
        return nullptr;
    }

    const auto renderLayers = UsdLayerEditor::getRenderLayersToSave(stage);
    if (std::find(renderLayers.begin(), renderLayers.end(), anonLayer) != renderLayers.end()) {
        UsdLayerEditor::renderLayerSaved(
            stage, anonLayer->GetIdentifier(), newLayer->GetIdentifier());
        // The render layer manager swaps the session sub-layer, which drops the edit target.
        if (wasTargetLayer) {
            updateTargetLayer(stage, newLayer);
        }
    }

    // Now replace the layer in the parent, using a relative path if requested.
    if (isSubLayer) {
        updateSubLayer(parentLayer, anonLayer, filePath);
        if (wasTargetLayer) {
            updateTargetLayer(stage, newLayer);
        }
    } else if (!parent._objectPath.empty()) {
        // The DCC gets the absolute path and makes it relative itself when asked to.
        UsdLayerEditor::updateDCCObjectRootLayer(
            parent._objectPath,
            pathInfo.absolutePath,
            newLayer,
            wasTargetLayer,
            pathInfo.savePathAsRelative ? DccObjectRootLayerPathMode::ForceSceneRelative
                                        : DccObjectRootLayerPathMode::ForceAbsolute);
        if (!wasTargetLayer) {
            // The new stage starts with the root layer as target; put the user's target back.
            updateTargetLayer(parent._objectPath, previousTarget);
        }
    }

    updateMutedLayers(stage, anonLayer, newLayer);
    updateLockedLayers(parent._objectPath, anonLayer, newLayer);

    backup.commit();

    return newLayer;
}

void updateSubLayer(
    const SdfLayerRefPtr& parentLayer,
    const SdfLayerRefPtr& oldSubLayer,
    const std::string&    newSubLayerPath)
{
    if (!parentLayer)
        return;

    if (!oldSubLayer)
        return;

    // Note: we don't know if the old sub-layer was referenced with an absolute
    //       or relative path, so we try replacing both and its identifier.
    SdfSubLayerProxy subLayers = parentLayer->GetSubLayerPaths();

    subLayers.Replace(oldSubLayer->GetIdentifier(), newSubLayerPath);

    const std::string oldAbsPath = oldSubLayer->GetRealPath();
    if (oldAbsPath.length() > 0) {
        subLayers.Replace(oldAbsPath, newSubLayerPath);

        const std::string oldRelPath
            = UsdUfe::FileSystem::getPathRelativeToLayerFile(oldAbsPath, parentLayer);
        subLayers.Replace(oldRelPath, newSubLayerPath);
    }
}

void ensureUSDFileExtension(std::string& filePath)
{
    const std::string& extension = SdfFileFormat::GetFileExtension(filePath);
    const std::string  defaultExt("usd");
    const std::string  usdCrateExt("usdc");
    const std::string  usdASCIIExt("usda");
    const std::string  usdPackageExt("usdz");
    if (extension != defaultExt && extension != usdCrateExt && extension != usdASCIIExt
        && extension != usdPackageExt) {
        filePath.append(".");
        filePath.append(defaultExt.c_str());
    }
}

// Render layers are registry-owned, so a layer stack walk misses the inactive ones. The active
// one is also a session sub-layer the walk found: the registry entry replaces it, as the render
// layer manager repoints that sub-layer when the layer is saved.
void appendRenderLayers(const UsdStageRefPtr& stage, StageLayersToSave& layersInfo)
{
    auto& anonLayers = layersInfo._anonLayers;
    auto& dirtyLayers = layersInfo._dirtyFileBackedLayers;
    for (const auto& layer : getSaveableRenderLayers(stage)) {
        if (layer->IsAnonymous()) {
            anonLayers.erase(
                std::remove_if(
                    anonLayers.begin(),
                    anonLayers.end(),
                    [&layer](const LayerInfo& info) { return info.layer == layer; }),
                anonLayers.end());
            LayerInfo info;
            info.stage = stage;
            info.layer = layer;
            info.parent._layerParent = nullptr;
            // Saved before the root layer: the render layer registry is root layer metadata
            // holding the render layers' identifiers, and is updated as each one is saved.
            anonLayers.insert(anonLayers.begin(), info);
        } else if (std::find(dirtyLayers.begin(), dirtyLayers.end(), layer) == dirtyLayers.end()) {
            // Saved in place, so the registry entry stays valid.
            dirtyLayers.push_back(layer);
        }
    }
}

void getLayersToSaveFromStage(
    const PXR_NS::UsdStageRefPtr& stage,
    const std::string&            objectPath,
    StageLayersToSave&            layersInfo)
{
    if (!stage) {
        return;
    }

    // Saving a component can impact non-local layers, non-active layers, and non-dirty layers
    // that will be renamed. Only the component creator knows which ones.
    if (isStageAComponent(objectPath)) {
        appendRenderLayers(stage, layersInfo);
        for (const auto& layerId : getComponentLayersToSave(objectPath)) {
            auto layer = SdfLayer::FindOrOpen(layerId);
            if (layer && !layer->IsAnonymous()) {
                layersInfo._dirtyFileBackedLayers.push_back(layer);
            }
        }
        return;
    }

    auto root = stage->GetRootLayer();
    populateChildren(
        objectPath,
        stage,
        root,
        nullptr,
        layersInfo._anonLayers,
        layersInfo._dirtyFileBackedLayers);
    if (root->IsAnonymous()) {
        LayerInfo info;
        info.stage = stage;
        info.layer = root;
        info.parent._objectPath = objectPath;
        info.parent._layerParent = nullptr;
        layersInfo._anonLayers.push_back(info);
    } else if (root->IsDirty()) {
        layersInfo._dirtyFileBackedLayers.push_back(root);
    }

    auto session = stage->GetSessionLayer();
    populateChildren(
        objectPath,
        stage,
        session,
        nullptr,
        layersInfo._anonLayers,
        layersInfo._dirtyFileBackedLayers);

    appendRenderLayers(stage, layersInfo);
}

std::vector<SdfLayerRefPtr> getSaveableRenderLayers(const UsdStageRefPtr& stage)
{
    std::vector<SdfLayerRefPtr> layers;
    for (const auto& layer : UsdLayerEditor::getRenderLayersToSave(stage)) {
        if (!layer)
            continue;

        // Anonymous layers pass the check below even when system-locked, so check the registry.
        if (isLayerSystemLocked(layer))
            continue;

        // Anonymous layers never have save permission: they need a file name first.
        if (layer->IsAnonymous() || layer->PermissionToSave())
            layers.push_back(layer);
    }
    return layers;
}

std::vector<SdfLayerRefPtr> saveDirtyRenderLayers(const UsdStageRefPtr& stage)
{
    std::vector<SdfLayerRefPtr> failed;
    for (const auto& layer : getSaveableRenderLayers(stage)) {
        if (!layer->IsAnonymous() && !saveLayerWithFormat(layer))
            failed.push_back(layer);
    }
    return failed;
}

void getLayersToSaveFromDCCObject(const std::string& objectPath, StageLayersToSave& layersInfo)
{
    auto stage = UsdUfe::getStage(Ufe::PathString::path(objectPath));
    if (!stage) {
        return;
    }
    getLayersToSaveFromStage(stage, objectPath, layersInfo);
}

} // namespace Serialization
} // namespace UsdLayerEditor