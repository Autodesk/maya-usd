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

#include "mayaRenderSetupHost.h"

#include <mayaUsd/render/vp2RenderDelegate/colorManagementPreferences.h>
#include <mayaUsd/ufe/Utils.h>
#include <mayaUsd/undo/MayaUsdUndoBlock.h>
#include <mayaUsdUI/ui/fileDialogUtils.h>
#include <mayaUsdUI/ui/undoChunkUtils.h>

#include <usdUfe/ufe/UsdSceneItem.h>
#include <usdUfe/ufe/UsdUndoDuplicateCommand.h>
#include <usdUfe/ufe/Utils.h>
#include <usdUfe/undo/UsdUndoUtils.h>
#include <usdUfe/utils/Utils.h>

#include <pxr/base/tf/diagnostic.h>
#include <pxr/base/tf/token.h>
#include <pxr/usd/sdf/layer.h>
#include <pxr/usd/usd/stage.h>

#ifdef MAYA_HAS_USD_SETTINGS_NODES
#include <mayaUsd/nodes/sceneRenderDescription.h>

#include <pxr/base/tf/weakPtr.h>
#include <pxr/usd/sdf/path.h>

#include <ufe/pathString.h>

#include <AdskUsdRenderSetup/RenderSetupUtils.h>

#include <iterator>
#endif

#include <maya/MAnimControl.h>
#include <maya/MDagPath.h>
#include <maya/MFnDagNode.h>
#include <maya/MGlobal.h>
#include <maya/MItDag.h>
#include <maya/MQtUtil.h>
#include <maya/MStringArray.h>
#include <maya/MTime.h>
#include <ufe/path.h>
#include <ufe/pathComponent.h>
#include <ufe/sceneItemOps.h>
#include <ufe/undoableCommandMgr.h>

#include <algorithm>
#include <exception>
#include <string>
#include <utility>
#include <vector>

namespace MayaUsdRenderSetup {

namespace {

// The Render Setup window also lists the Maya Settings stage owned by
// UsdSceneSettingsManager, which has no proxy shape and therefore no UFE path.
// Returning null is how the callers below decide to take the non-UFE route.
UsdUfe::UsdSceneItem::Ptr sceneItemFor(const PXR_NS::UsdPrim& prim)
{
    const Ufe::Path stageUfePath = UsdUfe::stagePath(prim.GetStage());
    if (stageUfePath.empty()) {
        return nullptr;
    }
    return UsdUfe::UsdSceneItem::create(
        prim.IsPseudoRoot() ? stageUfePath
                            : stageUfePath + UsdUfe::usdPathToUfePathSegment(prim.GetPath()),
        prim);
}

PXR_NS::UsdPrim ensureDefinedScope(const PXR_NS::UsdStageRefPtr& stage, const PXR_NS::SdfPath& path)
{
    for (const PXR_NS::SdfPath& prefix : path.GetPrefixes()) {
        const PXR_NS::UsdPrim existing = stage->GetPrimAtPath(prefix);
        if (!existing || !existing.IsDefined()) {
            stage->DefinePrim(prefix, PXR_NS::TfToken("Scope"));
        }
    }
    return stage->GetPrimAtPath(path);
}

} // namespace

std::vector<AdskUsdRenderSetup::HostStage> proxyShapeStages()
{
    std::vector<std::pair<std::string, PXR_NS::UsdStageRefPtr>> namedStages;
    for (const Ufe::Path& path : MayaUsd::ufe::getAllStagesPaths()) {
        // Null for a deleted proxy shape or one whose map entry is stale.
        const PXR_NS::UsdStageRefPtr stage = MayaUsd::ufe::getStage(path);
        if (!stage) {
            continue;
        }
        namedStages.emplace_back(path.back().string(), stage);
    }

    std::sort(namedStages.begin(), namedStages.end(), [](const auto& lhs, const auto& rhs) {
        return lhs.first < rhs.first;
    });

    std::vector<AdskUsdRenderSetup::HostStage> hostStages;
    for (const auto& entry : namedStages) {
        const auto found
            = std::find_if(hostStages.begin(), hostStages.end(), [&entry](const auto& hostStage) {
                  return hostStage.stage == entry.second;
              });
        if (found != hostStages.end()) {
            found->displayName += ", ";
            found->displayName += entry.first;
        } else {
            AdskUsdRenderSetup::HostStage hostStage;
            hostStage.stage = entry.second;
            hostStage.displayName = entry.first;
            hostStages.push_back(std::move(hostStage));
        }
    }

    std::stable_sort(hostStages.begin(), hostStages.end(), [](const auto& lhs, const auto& rhs) {
        if (lhs.displayName != rhs.displayName) {
            return lhs.displayName < rhs.displayName;
        }
        const auto lhsLayer = lhs.stage->GetRootLayer();
        const auto rhsLayer = rhs.stage->GetRootLayer();
        return (lhsLayer ? lhsLayer->GetIdentifier() : std::string())
            < (rhsLayer ? rhsLayer->GetIdentifier() : std::string());
    });
    return hostStages;
}

#ifdef MAYA_HAS_USD_SETTINGS_NODES
StageCameraCache::StageCameraCache()
{
    // Registered with no sender, so every stage's changes arrive here.
    PXR_NS::TfWeakPtr<StageCameraCache> me(this);
    _objectsChangedKey = PXR_NS::TfNotice::Register(me, &StageCameraCache::onObjectsChanged);
}

StageCameraCache::~StageCameraCache() { PXR_NS::TfNotice::Revoke(_objectsChangedKey); }

const PXR_NS::SdfPathVector& StageCameraCache::cameraPaths(const PXR_NS::UsdStageWeakPtr& stage)
{
    auto cached = _cameraPathsByStage.find(stage);
    if (cached == _cameraPathsByStage.end()) {
        cached = _cameraPathsByStage
                     .emplace(stage, AdskUsdRenderSetup::RenderSetupUtils::GetAllCameraPaths(stage))
                     .first;
    }
    return cached->second;
}

void StageCameraCache::prune(
    const PXR_NS::TfHashSet<PXR_NS::UsdStageWeakPtr, PXR_NS::TfHash>& liveStages)
{
    for (auto it = _cameraPathsByStage.begin(); it != _cameraPathsByStage.end();) {
        it = liveStages.count(it->first) ? std::next(it) : _cameraPathsByStage.erase(it);
    }
}

void StageCameraCache::onObjectsChanged(const PXR_NS::UsdNotice::ObjectsChanged& notice)
{
    // An info-only change cannot alter which prims are cameras.
    if (!notice.GetResyncedPaths().empty()) {
        _cameraPathsByStage.erase(notice.GetStage());
    }
}
#endif

double MayaRenderSetupHost::currentFrame() const
{
    return MAnimControl::currentTime().as(MTime::uiUnit());
}

AdskUsdRenderSetup::FrameRange MayaRenderSetupHost::timelineRange() const
{
    const double start = MAnimControl::minTime().as(MTime::uiUnit());
    const double end = MAnimControl::maxTime().as(MTime::uiUnit());
    return { start, end };
}

int MayaRenderSetupHost::dpiScaled(int logicalPixels) const
{
    return MQtUtil::dpiScale(logicalPixels);
}

std::string MayaRenderSetupHost::prettifyName(const std::string& name) const
{
    return UsdUfe::prettifyName(name);
}

std::string MayaRenderSetupHost::hostName() const { return "Maya"; }

std::string MayaRenderSetupHost::getUsdFileFilters(bool includeCompressed) const
{
    return MayaUsdUI::getUsdFileFilters(includeCompressed).toStdString();
}

std::vector<std::string> MayaRenderSetupHost::getOpenFileNames(
    QWidget*,
    const std::string& caption,
    const std::string& acceptLabel,
    const std::string& dir,
    const std::string& filter) const
{
    const QStringList files = MayaUsdUI::getOpenFileNames(
        QString::fromStdString(caption),
        QString::fromStdString(acceptLabel),
        QString::fromStdString(dir),
        QString::fromStdString(filter.empty() ? getUsdFileFilters() : filter),
        true);

    std::vector<std::string> result;
    result.reserve(files.size());
    for (const QString& file : files) {
        result.push_back(file.toStdString());
    }
    return result;
}

#ifdef MAYA_HAS_USD_SETTINGS_NODES

AdskUsdRenderSetup::RenderDescription MayaRenderSetupHost::activeRenderDescription() const
{
    const std::string storedPath
        = MayaUsd::SceneRenderDescription::getActiveRenderDescriptionPath();
    if (storedPath.empty()) {
        return {};
    }

    Ufe::Path ufePath;
    try {
        ufePath = Ufe::PathString::path(storedPath);
    } catch (const std::exception&) {
        return {};
    }

    const Ufe::Path::Segments& segments = ufePath.getSegments();
    if (segments.size() < 2) {
        return {};
    }

    PXR_NS::UsdStageWeakPtr stage = MayaUsd::ufe::getStage(Ufe::Path(segments[0]));
    if (!stage) {
        return {};
    }

    const std::string primPath = segments[1].string();
    if (!PXR_NS::SdfPath::IsValidPathString(primPath)) {
        return {};
    }

    return { stage, PXR_NS::SdfPath(primPath) };
}

void MayaRenderSetupHost::setActiveRenderDescription(
    const AdskUsdRenderSetup::RenderDescription& description)
{
    if (description.isEmpty()) {
        MayaUsd::SceneRenderDescription::setActiveRenderDescriptionPath({});
        return;
    }

    const Ufe::Path gatewayPath = MayaUsd::ufe::stagePath(description.stage);
    if (gatewayPath.empty()) {
        return;
    }

    const Ufe::Path primPath = gatewayPath + UsdUfe::usdPathToUfePathSegment(description.path);
    MayaUsd::SceneRenderDescription::setActiveRenderDescriptionPath(
        Ufe::PathString::string(primPath));
}

#endif

bool MayaRenderSetupHost::deletePrim(const PXR_NS::UsdPrim& prim)
{
    if (!prim.IsValid()) {
        return false;
    }

    try {
        if (const UsdUfe::UsdSceneItem::Ptr sceneItem = sceneItemFor(prim)) {
            const Ufe::SceneItemOps::Ptr    ops = Ufe::SceneItemOps::sceneItemOps(sceneItem);
            const Ufe::UndoableCommand::Ptr cmd = ops ? ops->deleteItemCmdNoExecute() : nullptr;
            if (!cmd) {
                return false;
            }
            // executeCmd is what puts the command on the undo queue; calling
            // execute() directly would edit the stage with no way back.
            Ufe::UndoableCommandMgr::instance().executeCmd(cmd);

            // A restricted delete is refused without throwing, leaving the prim.
            return !prim.IsValid();
        }

        UsdUfe::trackStagesEditTargets({ prim.GetStage() });
        const MayaUsdUI::UndoChunkGuard undoChunkGuard("Delete " + prim.GetName().GetString());
        MayaUsd::MayaUsdUndoBlock       block;
        return Host::deletePrim(prim);
    } catch (const std::exception& ex) {
        // The command throws on a locked layer or a disallowed edit, and the
        // message names the reason, which is the useful half for the user.
        MGlobal::displayError(ex.what());
        return false;
    }
}

PXR_NS::SdfPath
MayaRenderSetupHost::renamePrim(const PXR_NS::UsdPrim& prim, const std::string& newName)
{
    if (!prim.IsValid() || newName.empty()) {
        return {};
    }

    try {
        const MayaUsdUI::UndoChunkGuard undoChunkGuard("Rename " + prim.GetName().GetString());
        if (const UsdUfe::UsdSceneItem::Ptr sceneItem = sceneItemFor(prim)) {
            const Ufe::SceneItemOps::Ptr ops = Ufe::SceneItemOps::sceneItemOps(sceneItem);
            const Ufe::SceneItemResultUndoableCommand::Ptr cmd
                = ops ? ops->renameItemCmdNoExecute(Ufe::PathComponent(newName)) : nullptr;
            if (!cmd) {
                return {};
            }
            Ufe::UndoableCommandMgr::instance().executeCmd(cmd);

            // UFE sanitizes and uniquifies the name, so return the path the
            // rename actually produced.
            const UsdUfe::UsdSceneItem::Ptr renamedItem = UsdUfe::downcast(cmd->sceneItem());
            return renamedItem ? renamedItem->prim().GetPath() : PXR_NS::SdfPath();
        }

        UsdUfe::trackStagesEditTargets({ prim.GetStage() });
        MayaUsd::MayaUsdUndoBlock block;
        return Host::renamePrim(prim, newName);
    } catch (const std::exception& ex) {
        MGlobal::displayError(ex.what());
        return {};
    }
}

PXR_NS::SdfPath MayaRenderSetupHost::duplicatePrim(
    const PXR_NS::UsdPrim&        prim,
    const PXR_NS::UsdStageRefPtr& targetStage)
{
    if (!prim.IsValid() || !targetStage) {
        return {};
    }

    try {
        const UsdUfe::UsdSceneItem::Ptr srcItem = sceneItemFor(prim);
        if (!srcItem || UsdUfe::stagePath(targetStage).empty()) {
            TF_WARN("Cannot duplicate prim '%s'.", prim.GetPath().GetText());
            return {};
        }

        const MayaUsdUI::UndoChunkGuard undoChunkGuard("Duplicate " + prim.GetName().GetString());

        Ufe::SceneItemResultUndoableCommand::Ptr cmd;
        if (targetStage == prim.GetStage()) {
            const Ufe::SceneItemOps::Ptr ops = Ufe::SceneItemOps::sceneItemOps(srcItem);
            cmd = ops ? ops->duplicateItemCmdNoExecute() : nullptr;
        } else {
            // The command would author a missing parent only as an over.
            PXR_NS::UsdPrim dstParent;
            {
                UsdUfe::trackStagesEditTargets({ targetStage });
                MayaUsd::MayaUsdUndoBlock block;
                dstParent = ensureDefinedScope(targetStage, prim.GetPath().GetParentPath());
            }
            if (!dstParent) {
                return {};
            }
            cmd = UsdUfe::UsdUndoDuplicateCommand::create(srcItem, sceneItemFor(dstParent));
        }
        if (!cmd) {
            return {};
        }
        Ufe::UndoableCommandMgr::instance().executeCmd(cmd);

        const UsdUfe::UsdSceneItem::Ptr dupItem = UsdUfe::downcast(cmd->sceneItem());
        return dupItem ? dupItem->prim().GetPath() : PXR_NS::SdfPath();
    } catch (const std::exception& ex) {
        MGlobal::displayError(ex.what());
        return {};
    }
}

std::vector<AdskUsdRenderSetup::ExternalCamera>
MayaRenderSetupHost::externalCameras(const PXR_NS::UsdStageRefPtr& editedStage) const
{
    std::vector<AdskUsdRenderSetup::ExternalCamera> cameras;

    for (MItDag dagIt(MItDag::kDepthFirst, MFn::kCamera); !dagIt.isDone(); dagIt.next()) {
        MDagPath shapePath;
        dagIt.getPath(shapePath);
        if (MFnDagNode(shapePath).isIntermediateObject()) {
            continue;
        }

        // Named by transform to match SceneRenderDescription's default ("|persp").
        MDagPath transformPath(shapePath);
        transformPath.pop();
        cameras.push_back(
            { transformPath.fullPathName().asChar(), transformPath.partialPathName().asChar() });
    }

#ifdef MAYA_HAS_USD_SETTINGS_NODES
    // find() must gate getUsdStage(), which creates the node on first call.
    if (!MAYAUSD_NS_DEF::SceneRenderDescription::find().empty()
        && editedStage == MAYAUSD_NS_DEF::SceneRenderDescription::getUsdStage()) {
        PXR_NS::TfHashSet<PXR_NS::UsdStageWeakPtr, PXR_NS::TfHash> liveStages;

        // The picker heads each run of same-label cameras, and proxyShapeStages()
        // returns label order.
        for (const AdskUsdRenderSetup::HostStage& hostStage : proxyShapeStages()) {
            liveStages.insert(hostStage.stage);
            const Ufe::Path proxyShapePath = MayaUsd::ufe::stagePath(hostStage.stage);
            if (proxyShapePath.empty()) {
                continue;
            }
            for (const PXR_NS::SdfPath& primPath : _cameraCache.cameraPaths(hostStage.stage)) {
                cameras.push_back({ Ufe::PathString::string(
                                        proxyShapePath + UsdUfe::usdPathToUfePathSegment(primPath)),
                                    primPath.GetString(),
                                    hostStage.displayName });
            }
        }

        _cameraCache.prune(liveStages);
    }
#endif

    return cameras;
}

std::string MayaRenderSetupHost::renderingColorSpacePreference() const
{
    if (!MayaUsd::ColorManagementPreferences::Active()) {
        return {};
    }
    return MayaUsd::ColorManagementPreferences::RenderingSpaceName().asChar();
}

std::vector<std::string> MayaRenderSetupHost::renderingColorSpaces() const
{
    MStringArray names;
    MGlobal::executeCommand("colorManagementPrefs -q -renderingSpaceNames", names, false, false);
    std::vector<std::string> result;
    result.reserve(names.length());
    for (const MString& name : names) {
        result.emplace_back(name.asChar());
    }
    return result;
}

} // namespace MayaUsdRenderSetup
