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
#ifndef USDUFE_USDUNDODUPLICATEINPLACESELECTIONCOMMAND_H
#define USDUFE_USDUNDODUPLICATEINPLACESELECTIONCOMMAND_H

#include <usdUfe/base/api.h>
#include <usdUfe/ufe/UfeVersionCompat.h>
#include <usdUfe/ufe/UsdSceneItem.h>
#include <usdUfe/ufe/UsdUndoDuplicateInPlaceCommand.h>
#include <usdUfe/undo/UsdUndoableItem.h>

#include <ufe/path.h>
#include <ufe/selection.h>
#include <ufe/undoableCommand.h>
#include <ufe/value.h>

#include <map>
#include <unordered_map>

namespace USDUFE_NS_DEF {

//! \brief UsdUndoDuplicateInPlaceSelectionCommand
//!
//! \details Duplicates each item of the selection in place, see UsdUndoDuplicateInPlaceCommand,
//!          then fixes up the relationships and connections between the duplicates.
class USDUFE_PUBLIC UsdUndoDuplicateInPlaceSelectionCommand : public Ufe::SelectionUndoableCommand
{
public:
    typedef std::shared_ptr<UsdUndoDuplicateInPlaceSelectionCommand> Ptr;

    UsdUndoDuplicateInPlaceSelectionCommand(
        const Ufe::Selection&       selection,
        const Ufe::ValueDictionary& duplicateOptions);

    USDUFE_DISALLOW_COPY_MOVE_AND_ASSIGNMENT(UsdUndoDuplicateInPlaceSelectionCommand);

    //! Create a UsdUndoDuplicateInPlaceSelectionCommand from a USD prim and UFE path.
    static Ptr
    create(const Ufe::Selection& selection, const Ufe::ValueDictionary& duplicateOptions);

    void execute() override;
    void undo() override;
    void redo() override;
    UFE_V4(std::string commandString() const override { return "DuplicateSelection"; })

    Ufe::SceneItem::Ptr targetItem(const Ufe::Path& sourcePath) const override;

private:
    UsdUndoableItem _undoableItem;
    const bool      _copyExternalInputs;

    // Transient list of items to duplicate. Needed by execute.
    std::vector<UsdSceneItem::Ptr> _sourceItems;

    using CommandMap = std::unordered_map<Ufe::Path, UsdUndoDuplicateInPlaceCommand::Ptr>;
    CommandMap _perItemCommands;

    // Fixup data:
    using DuplicatePathsMap = std::map<PXR_NS::SdfPath, PXR_NS::SdfPath>;
    using DuplicatesMap = std::unordered_map<Ufe::Path, DuplicatePathsMap>;
    DuplicatesMap _duplicatesMap;

    bool updateSdfPathVector(
        PXR_NS::SdfPathVector&               pathVec,
        const DuplicatePathsMap::value_type& duplicatePair,
        const DuplicatePathsMap&             otherPairs,
        const bool                           keepExternal);
}; // UsdUndoDuplicateInPlaceSelectionCommand

} // namespace USDUFE_NS_DEF

#endif
