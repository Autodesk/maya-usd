//
// Copyright 2022 Autodesk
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
#include "UsdUndoDuplicateSiblingSelectionCommand.h"

#include <usdUfe/ufe/UsdUndoableCommand.h>
#include <usdUfe/ufe/Utils.h>
#include <usdUfe/utils/usdUtils.h>

#include <pxr/base/tf/token.h>
#include <pxr/usd/sdf/path.h>
#include <pxr/usd/usd/attribute.h>
#include <pxr/usd/usd/prim.h>
#include <pxr/usd/usd/primRange.h>
#include <pxr/usd/usd/property.h>
#include <pxr/usd/usd/relationship.h>
#include <pxr/usd/usd/stage.h>
#include <pxr/usd/usdShade/nodeGraph.h>

#include <ufe/hierarchy.h>
#include <ufe/path.h>
#include <ufe/sceneItemOps.h>

#include <list>

namespace USDUFE_NS_DEF {

USDUFE_VERIFY_CLASS_SETUP(Ufe::SelectionUndoableCommand, UsdUndoDuplicateSiblingSelectionCommand);

namespace {

bool shouldConnectExternalInputs(const Ufe::ValueDictionary& duplicateOptions)
{
    const auto itInputConnections = duplicateOptions.find("inputConnections");
    return itInputConnections != duplicateOptions.end() && itInputConnections->second.get<bool>();
}

// Go through the runtime SceneItemOps so that DCC-specific duplicate data is also handled.
// A null command means the runtime refuses to duplicate the item.
Ufe::SceneItemResultUndoableCommand::Ptr createItemDuplicateCmd(const UsdSceneItem::Ptr& srcItem)
{
    auto ops = Ufe::SceneItemOps::sceneItemOps(srcItem);
    return ops ? ops->duplicateItemCmdNoExecute() : nullptr;
}

} // namespace

UsdUndoDuplicateSiblingSelectionCommand::UsdUndoDuplicateSiblingSelectionCommand(
    const Ufe::Selection&       selection,
    const Ufe::ValueDictionary& duplicateOptions)
    : Ufe::SelectionUndoableCommand()
    , _copyExternalInputs(shouldConnectExternalInputs(duplicateOptions))
    , _cmds(std::make_shared<Ufe::CompositeUndoableCommand>())
{
    _sourceItems.reserve(selection.size());
    for (auto&& item : selection) {
        if (selection.containsAncestor(item->path())) {
            // MAYA-125854: Skip the descendant, it will get duplicated with the ancestor.
            continue;
        }
        auto usdItem = downcast(item);
        if (!usdItem) {
            continue;
        }
        _sourceItems.push_back(usdItem);
    }
}

UsdUndoDuplicateSiblingSelectionCommand::Ptr UsdUndoDuplicateSiblingSelectionCommand::create(
    const Ufe::Selection&       selection,
    const Ufe::ValueDictionary& duplicateOptions)
{
    UsdUndoDuplicateSiblingSelectionCommand::Ptr retVal
        = std::make_shared<UsdUndoDuplicateSiblingSelectionCommand>(selection, duplicateOptions);

    if (retVal->_sourceItems.empty()) {
        return {};
    }

    return retVal;
}

void UsdUndoDuplicateSiblingSelectionCommand::execute()
{
    for (auto&& usdItem : _sourceItems) {
        // Need to create and execute. If we create all before executing any, then the collision
        // resolution on names will merge bob1 and bob2 into a single bob3 instead of creating a
        // bob3 and a bob4.
        auto duplicateCmd = createItemDuplicateCmd(usdItem);
        if (!duplicateCmd) {
            continue;
        }
        duplicateCmd->execute();
        _cmds->append(duplicateCmd);

        // Currently unordered_map since we need to streamline the targetItem override.
        _perItemCommands[usdItem->path()] = duplicateCmd;

        // Fixups only apply to a USD duplicate.
        auto dstItem = downcast(duplicateCmd->sceneItem());
        if (!dstItem || !dstItem->prim()) {
            continue;
        }

        PXR_NS::UsdPrim srcPrim = usdItem->prim();
        PXR_NS::UsdPrim dstPrim = dstItem->prim();

        Ufe::Path stgPath = stagePath(dstPrim.GetStage());
        auto      stageIt = _duplicatesMap.find(stgPath);
        if (stageIt == _duplicatesMap.end()) {
            stageIt = _duplicatesMap.insert({ stgPath, DuplicatePathsMap() }).first;
        }

        // Make sure we are not tracking more than one duplicate per source.
        TF_VERIFY(stageIt->second.count(srcPrim.GetPath()) == 0);
        stageIt->second.insert({ srcPrim.GetPath(), dstPrim.GetPath() });
    }

    // We no longer require the source selection:
    _sourceItems.clear();

    if (_duplicatesMap.empty()) {
        return;
    }

    // Recorded in their own command, so they are undone before the item duplicates.
    auto fixupsCmd = std::make_shared<UsdFunctionUndoableCommand<Ufe::UndoableCommand>>(
        [this]() { fixupDuplicates(); });
    fixupsCmd->execute();
    _cmds->append(fixupsCmd);
}

void UsdUndoDuplicateSiblingSelectionCommand::fixupDuplicates()
{
    // Fixups were grouped by stage.
    for (const auto& stageData : _duplicatesMap) {
        PXR_NS::UsdStageWeakPtr stage(getStage(stageData.first));
        if (!stage) {
            continue;
        }
        for (const auto& duplicatePair : stageData.second) {
            // Cleanup relationships and connections on the duplicate.
            for (auto p : UsdPrimRange(stage->GetPrimAtPath(duplicatePair.second))) {
                for (auto& prop : p.GetProperties()) {
                    if (prop.Is<PXR_NS::UsdAttribute>()) {
                        PXR_NS::UsdAttribute  attr = prop.As<PXR_NS::UsdAttribute>();
                        PXR_NS::SdfPathVector sources;
                        attr.GetConnections(&sources);
                        if (updateSdfPathVector(
                                sources, duplicatePair, stageData.second, _copyExternalInputs)) {
                            if (sources.empty()) {
                                attr.ClearConnections();
                                if (!attr.HasValue() && !UsdShadeNodeGraph(attr.GetPrim())) {
                                    p.RemoveProperty(prop.GetName());
                                }
                            } else {
                                attr.SetConnections(sources);
                            }
                        }
                    } else if (prop.Is<PXR_NS::UsdRelationship>()) {
                        PXR_NS::UsdRelationship rel = prop.As<PXR_NS::UsdRelationship>();
                        PXR_NS::SdfPathVector   targets;
                        rel.GetTargets(&targets);
                        // Currently always copying external relationships is the right move since
                        // duplicated geometries will keep their currently assigned material. We
                        // might need a case by case basis later as we deal with more complex
                        // relationships.
                        if (updateSdfPathVector(targets, duplicatePair, stageData.second, true)) {
                            if (targets.empty()) {
                                rel.ClearTargets(true);
                            } else {
                                rel.SetTargets(targets);
                            }
                        }
                    }
                }
            }
        }
    }
}

Ufe::SceneItem::Ptr
UsdUndoDuplicateSiblingSelectionCommand::targetItem(const Ufe::Path& sourcePath) const
{
    // Perfect match:
    CommandMap::const_iterator it = _perItemCommands.find(sourcePath);
    if (it != _perItemCommands.cend()) {
        return it->second->sceneItem();
    }

    // MAYA-125854: If we do not find that exact path, see if it is a descendant of a duplicated
    // ancestor. We will stop at the segment boundary.
    Ufe::Path path = sourcePath;
    size_t    numSegments = sourcePath.getSegments().size();
    if (!numSegments) {
        return {};
    }

    while (numSegments == path.getSegments().size()) {
        it = _perItemCommands.find(path);
        if (it != _perItemCommands.cend()) {
            const auto duplicatedItem = it->second->sceneItem();
            if (!duplicatedItem) {
                return {};
            }
            Ufe::Path duplicatedChildPath = sourcePath.reparent(path, duplicatedItem->path());
            return Ufe::Hierarchy::createItem(duplicatedChildPath);
        }
        path = path.pop();
    }
    return {};
}

bool UsdUndoDuplicateSiblingSelectionCommand::updateSdfPathVector(
    PXR_NS::SdfPathVector&               pathVec,
    const DuplicatePathsMap::value_type& duplicatePair,
    const DuplicatePathsMap&             otherPairs,
    const bool                           keepExternal)
{
    bool              hasChanged = false;
    std::list<size_t> indicesToRemove;
    for (size_t i = 0; i < pathVec.size(); ++i) {
        const PXR_NS::SdfPath& path = pathVec[i];
        PXR_NS::SdfPath        finalPath = path;
        auto                   itPath = otherPairs.begin();
        const auto             endPath = otherPairs.end();
        bool                   isExternalPath = true;
        for (; itPath != endPath; ++itPath) {
            if (*itPath == duplicatePair) {
                // That one was correctly processed by USD when duplicating.
                isExternalPath
                    = !finalPath.HasPrefix(itPath->first) && !finalPath.HasPrefix(itPath->second);
                continue;
            }
            finalPath = finalPath.ReplacePrefix(itPath->first, itPath->second);
            if (path != finalPath) {
                pathVec[i] = finalPath;
                hasChanged = true;
                isExternalPath = false;
                break;
            }
        }
        if (!keepExternal && isExternalPath) {
            hasChanged = true;
            indicesToRemove.push_front(i);
        }
    }
    for (size_t toRemove : indicesToRemove) {
        pathVec.erase(pathVec.cbegin() + toRemove);
    }
    return hasChanged;
}

void UsdUndoDuplicateSiblingSelectionCommand::undo() { _cmds->undo(); }

void UsdUndoDuplicateSiblingSelectionCommand::redo() { _cmds->redo(); }

} // namespace USDUFE_NS_DEF
