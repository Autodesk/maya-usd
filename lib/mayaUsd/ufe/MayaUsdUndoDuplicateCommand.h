//
// Copyright 2019 Autodesk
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
#ifndef MAYAUSD_MAYAUSDUNDODUPLICATECOMMAND_H
#define MAYAUSD_MAYAUSDUNDODUPLICATECOMMAND_H

#include <mayaUsd/base/api.h>

#include <usdUfe/ufe/UsdUndoDuplicateCommand.h>

namespace MAYAUSD_NS_DEF {
namespace ufe {

//! \brief Duplicates a prim next to itself and replicates its Maya extras (display layers).
class MAYAUSD_CORE_PUBLIC MayaUsdUndoDuplicateCommand : public UsdUfe::UsdUndoDuplicateCommand
{
public:
    MayaUsdUndoDuplicateCommand(const UsdUfe::UsdSceneItem::Ptr& srcItem);

    MAYAUSD_DISALLOW_COPY_MOVE_AND_ASSIGNMENT(MayaUsdUndoDuplicateCommand);

    //! Create a MayaUsdUndoDuplicateCommand from a USD scene item.
    static UsdUfe::UsdUndoDuplicateCommand::Ptr create(const UsdUfe::UsdSceneItem::Ptr& srcItem);

    void execute() override;
    void undo() override;
    void redo() override;
}; // MayaUsdUndoDuplicateCommand

} // namespace ufe
} // namespace MAYAUSD_NS_DEF

#endif // MAYAUSD_MAYAUSDUNDODUPLICATECOMMAND_H
