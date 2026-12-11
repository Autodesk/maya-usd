//
// Copyright 2024 Autodesk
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

#include "UsdUndoDuplicateCommand.h"

#include <usdUfe/base/tokens.h>
#include <usdUfe/ufe/Global.h>
#include <usdUfe/ufe/UfeNotifGuard.h>
#include <usdUfe/ufe/Utils.h>
#include <usdUfe/undo/UsdUndoBlock.h>
#include <usdUfe/utils/editRouter.h>
#include <usdUfe/utils/editRouterContext.h>
#include <usdUfe/utils/layers.h>
#include <usdUfe/utils/loadRules.h>
#include <usdUfe/utils/mergePrims.h>

#include <pxr/base/tf/token.h>
#include <pxr/usd/sdf/copyUtils.h>
#include <pxr/usd/usd/prim.h>
#include <pxr/usd/usd/stage.h>

#include <memory>
#include <optional>

namespace USDUFE_NS_DEF {

// Ensure that UsdUndoDuplicateCommand is properly setup.
#ifdef UFE_V4_FEATURES_AVAILABLE
USDUFE_VERIFY_CLASS_SETUP(Ufe::SceneItemResultUndoableCommand, UsdUndoDuplicateCommand);
#else
USDUFE_VERIFY_CLASS_SETUP(Ufe::UndoableCommand, UsdUndoDuplicateCommand);
#endif

namespace {

// Local ufePathToPrim that uses input stage instead of getStage function.
UsdPrim ufePathToPrim(const Ufe::Path& path, const PXR_NS::UsdStageWeakPtr& stage)
{
    if (!stage)
        return {};

    const Ufe::Path            ufePrimPath = stripInstanceIndexFromUfePath(path);
    const Ufe::Path::Segments& segments = ufePrimPath.getSegments();
    if (segments.empty())
        return {};

    // Anonymous layer.
    if (path.string().at(0) == '/') {
        return stage->GetPrimAtPath(SdfPath(path.string()).GetPrimPath());
    }

    // If there is only a single segment in the path, it must point to the
    // proxy shape, otherwise we would not have retrieved a valid stage.
    // The second path segment is the USD path.
    return (segments.size() == 1U)
        ? stage->GetPseudoRoot()
        : stage->GetPrimAtPath(SdfPath(segments[1].string()).GetPrimPath());
}

} // namespace

UsdUndoDuplicateCommand::UsdUndoDuplicateCommand(
    const UsdSceneItem::Ptr& srcItem,
    const UsdSceneItem::Ptr& dstParentItem)
    : _ufeDstPath(dstParentItem->path())
    , _ufeSrcPath(srcItem->path())
    , _dstStage(dstParentItem->prim().GetStage())
    , _srcStage(srcItem->prim().GetStage())
{
    auto srcPrim = srcItem->prim();
    auto newName = uniqueChildName(dstParentItem->prim(), srcPrim.GetName());
    _usdDstPath = dstParentItem->prim().GetPath().AppendChild(TfToken(newName));
}

UsdUndoDuplicateCommand::UsdUndoDuplicateCommand(const UsdSceneItem::Ptr& srcItem)
    : _ufeDstPath(srcItem->path().pop())
    , _ufeSrcPath(srcItem->path())
    , _dstStage(srcItem->prim().GetStage())
    , _srcStage(srcItem->prim().GetStage())
    , _inPlace(true)
{
    // The parent prim is used, not the parent item: the parent of a root prim is
    // the DCC item holding the stage, not a USD item.
    auto parentPrim = srcItem->prim().GetParent();
    auto newName = uniqueChildName(parentPrim, srcItem->prim().GetName());
    _usdDstPath = parentPrim.GetPath().AppendChild(TfToken(newName));
}

UsdUndoDuplicateCommand::Ptr UsdUndoDuplicateCommand::create(
    const UsdSceneItem::Ptr& srcItem,
    const UsdSceneItem::Ptr& dstParentItem)
{
    return std::make_shared<UsdUndoDuplicateCommand>(srcItem, dstParentItem);
}

UsdUndoDuplicateCommand::Ptr UsdUndoDuplicateCommand::create(const UsdSceneItem::Ptr& srcItem)
{
    return std::make_shared<UsdUndoDuplicateCommand>(srcItem);
}

UsdSceneItem::Ptr UsdUndoDuplicateCommand::duplicatedItem() const
{
    Ufe::Path ufeSrcPath;

    if (!_ufeDstPath.getSegments().empty()) {
        ufeSrcPath = appendToUsdPath(_ufeDstPath, _usdDstPath.GetElementString());
    } else {
        // Temporary USD stage case.
        const auto ufePathAsString = "/" + _usdDstPath.GetElementString();
        ufeSrcPath = Ufe::PathSegment(ufePathAsString, getUsdRunTimeId(), '/');
    }

    UsdPrim prim = ufePathToPrim(ufeSrcPath, _dstStage);
    return UsdSceneItem::create(ufeSrcPath, prim);
}

void UsdUndoDuplicateCommand::execute()
{
    // Only the in place duplicate tells the notifications it is adding a prim, as the
    // Maya duplicate command did, so that undoing a paste still cleans up the selection.
    std::optional<InAddOrDeleteOperation> ad;
    if (_inPlace)
        ad.emplace();

    UsdUndoBlock undoBlock(&_undoableItem);

    UsdPrim prim = ufePathToPrim(_ufeSrcPath, _srcStage);

    auto path = prim.GetPath();
    auto stage = prim.GetStage();

    OperationEditRouterContext ctx(EditRoutingTokens->RouteDuplicate, prim);

    // The loaded state of a model is controlled by the load rules of the stage.
    // When duplicating a node, we want the new node to be in the same loaded
    // state.
    duplicateLoadRules(*stage, path, _usdDstPath);

    const auto dstLayer = _dstStage->GetEditTarget().GetLayer();

    // Make sure all necessary parent exists in the target layer, at least as over,
    // otherwise SdfCopySepc will fail.
    SdfJustCreatePrimInLayer(dstLayer, _usdDstPath.GetParentPath());

    // Retrieve the local layers around where the prim is defined and order them
    // from weak to strong. That weak-to-strong order allows us to copy the weakest
    // opinions first, so that they will get over-written by the stronger opinions.
    SdfPrimSpecHandleVector authLayerAndPaths = getDefiningPrimStack(prim);
    std::reverse(authLayerAndPaths.begin(), authLayerAndPaths.end());

    const bool includeTopLayer = true;
    const auto sessionLayers
        = UsdUfe::getAllSublayerRefs(stage->GetSessionLayer(), includeTopLayer);

    UsdUfe::MergePrimsOptions options;
    options.verbosity = UsdUfe::MergeVerbosity::None;
    options.mergeChildren = true;

    // The destination is built layer by layer, and the merge needs the stage to see the layers
    // already copied, so we cannot hide the individual USD changes. Instead, hold back the UFE
    // notifications until the destination prim is complete. Otherwise observers (the Maya
    // outliner) are told about a prim with only the specs of the first layers copied, for
    // example without its type if that is only authored in a stronger layer.
    auto notifGuard = std::make_unique<InPathChange>();

    bool isFirst = true;

    for (const SdfPrimSpecHandle& layerAndPath : authLayerAndPaths) {
        const auto layer = layerAndPath->GetLayer();
        const auto localPath = layerAndPath->GetPath();

        // We want to leave session data in the session layers.
        // If a layer is a session layer then we set the target to be that same layer.
        const bool isInSession = UsdUfe::isSessionLayer(layer, sessionLayers);
        const auto targetLayer = isInSession ? layer : dstLayer;

        // Only create the parents: the copy below creates the prim itself, with its type.
        // Creating the prim here would notify observers of a prim without a type.
        if (isInSession)
            SdfJustCreatePrimInLayer(targetLayer, _usdDstPath.GetParentPath());

        // If it's the first layer processed, or if a session layer, we want a basic copy of the
        // specs on this layer. For session layers we want to keep changes in the same layers.
        // However, if the target itself is the session layer, then we need a merge, otherwise we
        // would overwrite previously written specs to that layer.
        const bool simpleCopy = isFirst || (isInSession && dstLayer != layer);

        const bool result = simpleCopy
            ? SdfCopySpec(layer, localPath, targetLayer, _usdDstPath)
            : UsdUfe::mergePrims(
                stage, layer, localPath, _dstStage, targetLayer, _usdDstPath, options);

        TF_VERIFY(
            result,
            "Failed to copy the USD prim at '%s' in layer '%s' to '%s'",
            localPath.GetText(),
            layer->GetDisplayName().c_str(),
            _usdDstPath.GetText());

        // We only set the first-layer flag to false once we have processed a non-session layer.
        if (!isInSession)
            isFirst = false;
    }

    // Now that the destination is complete, tell UFE about it, once. When there is no
    // destination path, this is a temporary stage that UFE does not know about.
    notifGuard.reset();
    if (!_ufeDstPath.getSegments().empty())
        sendObjectAddNotification(duplicatedItem());

    if (_inPlace)
        duplicateExtras(_ufeSrcPath, duplicatedItem()->path());
}

void UsdUndoDuplicateCommand::undo()
{
    std::optional<InAddOrDeleteOperation> ad;
    if (_inPlace)
        ad.emplace();

    _undoableItem.undo();
}

void UsdUndoDuplicateCommand::redo()
{
    std::optional<InAddOrDeleteOperation> ad;
    if (_inPlace)
        ad.emplace();

    _undoableItem.redo();
}

} // namespace USDUFE_NS_DEF
