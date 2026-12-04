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
// Tests of the generic usdUfe BatchOps handler and of the selection duplicate
// it creates, without any DCC specific handler.
//
#include "testUfeHost.h"

#include <usdUfe/ufe/Global.h>
#include <usdUfe/ufe/UsdBatchOpsHandler.h>
#include <usdUfe/ufe/UsdSceneItemOps.h>
#include <usdUfe/ufe/UsdUndoDuplicateCommand.h>
#include <usdUfe/ufe/UsdUndoDuplicateSiblingSelectionCommand.h>
#include <usdUfe/ufe/Utils.h>

#ifdef UFE_BATCH_OPS_HAS_DUPLICATE_TO_TARGET
#include <usdUfe/ufe/UsdUndoDuplicateSelectionCommand.h>
#endif

#include <pxr/usd/usd/attribute.h>
#include <pxr/usd/usd/prim.h>
#include <pxr/usd/usd/relationship.h>
#include <pxr/usd/usd/stage.h>

#include <ufe/batchOpsHandler.h>
#include <ufe/pathString.h>
#include <ufe/runTimeMgr.h>
#include <ufe/sceneItemOpsHandler.h>
#include <ufe/selection.h>
#include <ufe/undoableCommand.h>
#include <ufe/value.h>

#include <gtest/gtest.h>

#include <initializer_list>
#include <memory>

PXR_NAMESPACE_USING_DIRECTIVE

using UsdUfeTest::usdItem;
using UsdUfeTest::usdPath;

namespace {

Ufe::Selection makeSelection(std::initializer_list<const char*> primPaths)
{
    Ufe::Selection selection;
    for (const char* primPath : primPaths)
        selection.append(usdItem(primPath));
    return selection;
}

Ufe::SelectionUndoableCommand::Ptr
duplicateCmd(const Ufe::Selection& selection, const Ufe::ValueDictionary& options = {})
{
    return Ufe::BatchOpsHandler::duplicateSelectionCmd(selection, options);
}

SdfPath targetPrimPath(const Ufe::SelectionUndoableCommand& cmd, const char* srcPrimPath)
{
    const auto target = UsdUfe::downcast(cmd.targetItem(usdPath(srcPrimPath)));
    return target ? target->prim().GetPath() : SdfPath();
}

SdfPathVector connections(const UsdPrim& prim, const char* attrName)
{
    SdfPathVector sources;
    prim.GetAttribute(TfToken(attrName)).GetConnections(&sources);
    return sources;
}

SdfPathVector targets(const UsdPrim& prim, const char* relName)
{
    SdfPathVector result;
    prim.GetRelationship(TfToken(relName)).GetTargets(&result);
    return result;
}

const char* kExternalConnectionScene = "def \"Ext\" {\n"
                                       "    float outputs:out = 1\n"
                                       "}\n"
                                       "def \"N\" {\n"
                                       "    float inputs:in.connect = </Ext.outputs:out>\n"
                                       "    float inputs:valued = 3\n"
                                       "    float inputs:valued.connect = </Ext.outputs:out>\n"
                                       "    rel target = </Ext>\n"
                                       "}\n";

struct HostCmdCalls
{
    int execute = 0;
    int undo = 0;
    int redo = 0;
};

// A host duplicate command that is not a UsdUndoDuplicateCommand, as a DCC with its own
// (non-USD) duplicate state would return.
class HostDuplicateCmd : public Ufe::SceneItemResultUndoableCommand
{
public:
    HostDuplicateCmd(const UsdUfe::UsdSceneItem::Ptr& srcItem, HostCmdCalls& calls)
        : _cmd(UsdUfe::UsdUndoDuplicateCommand::create(srcItem))
        , _calls(calls)
    {
    }

    void execute() override
    {
        ++_calls.execute;
        _cmd->execute();
    }
    void undo() override
    {
        ++_calls.undo;
        _cmd->undo();
    }
    void redo() override
    {
        ++_calls.redo;
        _cmd->redo();
    }
    Ufe::SceneItem::Ptr sceneItem() const override { return _cmd->sceneItem(); }

private:
    UsdUfe::UsdUndoDuplicateCommand::Ptr _cmd;
    HostCmdCalls&                        _calls;
};

class HostSceneItemOps : public UsdUfe::UsdSceneItemOps
{
public:
    HostSceneItemOps(const UsdUfe::UsdSceneItem::Ptr& item, HostCmdCalls* calls)
        : UsdUfe::UsdSceneItemOps(item)
        , _calls(calls)
    {
    }

    // A null calls pointer makes the host refuse to duplicate.
    Ufe::SceneItemResultUndoableCommand::Ptr duplicateItemCmdNoExecute() override
    {
        if (!_calls)
            return nullptr;
        return std::make_shared<HostDuplicateCmd>(usdSceneItem(), *_calls);
    }

private:
    HostCmdCalls* _calls;
};

class HostSceneItemOpsHandler : public Ufe::SceneItemOpsHandler
{
public:
    explicit HostSceneItemOpsHandler(HostCmdCalls* calls)
        : _calls(calls)
    {
    }

    Ufe::SceneItemOps::Ptr sceneItemOps(const Ufe::SceneItem::Ptr& item) const override
    {
        auto usdItem = UsdUfe::downcast(item);
        return usdItem ? std::make_shared<HostSceneItemOps>(usdItem, _calls) : nullptr;
    }

private:
    HostCmdCalls* _calls;
};

// Replaces the USD SceneItemOps handler for the lifetime of the object.
class ScopedHostSceneItemOpsHandler
{
public:
    explicit ScopedHostSceneItemOpsHandler(HostCmdCalls* calls)
        : _previous(Ufe::RunTimeMgr::instance().sceneItemOpsHandler(UsdUfe::getUsdRunTimeId()))
    {
        Ufe::RunTimeMgr::instance().setSceneItemOpsHandler(
            UsdUfe::getUsdRunTimeId(), std::make_shared<HostSceneItemOpsHandler>(calls));
    }
    ~ScopedHostSceneItemOpsHandler()
    {
        Ufe::RunTimeMgr::instance().setSceneItemOpsHandler(UsdUfe::getUsdRunTimeId(), _previous);
    }

private:
    Ufe::SceneItemOpsHandler::Ptr _previous;
};

} // namespace

class UfeBatchOpsDuplicate : public UsdUfeTest::UfeHostTest
{
};

TEST_F(UfeBatchOpsDuplicate, handlerIsRegisteredByUsdUfe)
{
    auto handler = Ufe::RunTimeMgr::instance().batchOpsHandler(UsdUfe::getUsdRunTimeId());
    ASSERT_TRUE(handler);
    EXPECT_TRUE(std::dynamic_pointer_cast<UsdUfe::UsdBatchOpsHandler>(handler));
}

TEST_F(UfeBatchOpsDuplicate, emptySelectionGivesNoCommand)
{
    makeStage("def Xform \"A\" {}\n");

    auto handler = UsdUfe::UsdBatchOpsHandler::create();
    EXPECT_FALSE(handler->duplicateSelectionCmd_(Ufe::Selection(), {}));
}

TEST_F(UfeBatchOpsDuplicate, duplicatesEachItemNextToItselfWithUniqueNames)
{
    auto stage = makeStage("def Xform \"A1\" {}\n"
                           "def Xform \"A2\" {}\n"
                           "def Xform \"P\" {\n"
                           "    def Xform \"B\" {}\n"
                           "}\n");

    const auto selection = makeSelection({ "/A1", "/A2", "/P/B" });

    // The usdUfe handler duplicates next to the source. Ufe's static entry point,
    // used for the rest of the test, wraps the command of the handler.
    auto handler = UsdUfe::UsdBatchOpsHandler::create();
    EXPECT_TRUE(std::dynamic_pointer_cast<UsdUfe::UsdUndoDuplicateSiblingSelectionCommand>(
        handler->duplicateSelectionCmd_(selection, {})));

    auto cmd = duplicateCmd(selection);
    ASSERT_TRUE(cmd);

    UsdUfeTest::ScopedObjectAddRecorder recorder;
    cmd->execute();

    // Each duplicate is created before the next one is named, so the names do not collide.
    EXPECT_EQ(targetPrimPath(*cmd, "/A1"), SdfPath("/A3"));
    EXPECT_EQ(targetPrimPath(*cmd, "/A2"), SdfPath("/A4"));
    EXPECT_EQ(targetPrimPath(*cmd, "/P/B"), SdfPath("/P/B1"));
    ASSERT_TRUE(cmd->targetItem(usdPath("/P/B")));
    EXPECT_EQ(cmd->targetItem(usdPath("/P/B"))->path(), usdPath("/P/B1"));
    EXPECT_EQ(recorder.added().size(), 3U);

    cmd->undo();
    EXPECT_FALSE(stage->GetPrimAtPath(SdfPath("/A3")));
    EXPECT_FALSE(stage->GetPrimAtPath(SdfPath("/A4")));
    EXPECT_FALSE(stage->GetPrimAtPath(SdfPath("/P/B1")));
    EXPECT_TRUE(stage->GetPrimAtPath(SdfPath("/A1")));

    cmd->redo();
    EXPECT_TRUE(stage->GetPrimAtPath(SdfPath("/A3")));
    EXPECT_TRUE(stage->GetPrimAtPath(SdfPath("/A4")));
    EXPECT_TRUE(stage->GetPrimAtPath(SdfPath("/P/B1")));
}

// MAYA-125854: a descendant of a selected item is duplicated with its ancestor
// only, and its target is found under the duplicated ancestor.
TEST_F(UfeBatchOpsDuplicate, descendantIsDuplicatedWithItsAncestor)
{
    auto stage = makeStage("def Xform \"P\" {\n"
                           "    def Xform \"C\" {}\n"
                           "}\n");

    auto cmd = duplicateCmd(makeSelection({ "/P", "/P/C" }));
    ASSERT_TRUE(cmd);
    cmd->execute();

    EXPECT_TRUE(stage->GetPrimAtPath(SdfPath("/P1/C")));
    EXPECT_FALSE(stage->GetPrimAtPath(SdfPath("/P/C1")));
    EXPECT_EQ(targetPrimPath(*cmd, "/P"), SdfPath("/P1"));

    auto childTarget = cmd->targetItem(usdPath("/P/C"));
    ASSERT_TRUE(childTarget);
    EXPECT_EQ(childTarget->path(), usdPath("/P1/C"));
}

TEST_F(UfeBatchOpsDuplicate, targetItemOfUnrelatedPathIsNull)
{
    makeStage("def Xform \"A\" {}\n"
              "def Xform \"B\" {}\n");

    auto cmd = duplicateCmd(makeSelection({ "/A" }));
    ASSERT_TRUE(cmd);
    cmd->execute();

    EXPECT_FALSE(cmd->targetItem(usdPath("/B")));
    EXPECT_FALSE(cmd->targetItem(Ufe::Path()));
}

// Connections and relationships between duplicated items point to the duplicates.
TEST_F(UfeBatchOpsDuplicate, connectionsBetweenDuplicatesAreRemapped)
{
    auto stage = makeStage("def \"N1\" {\n"
                           "    float outputs:out = 1\n"
                           "}\n"
                           "def \"N2\" {\n"
                           "    float inputs:in.connect = </N1.outputs:out>\n"
                           "    rel target = </N1>\n"
                           "}\n");

    auto cmd = duplicateCmd(makeSelection({ "/N1", "/N2" }));
    ASSERT_TRUE(cmd);
    cmd->execute();

    const SdfPath dupN1 = targetPrimPath(*cmd, "/N1");
    const SdfPath dupN2 = targetPrimPath(*cmd, "/N2");
    ASSERT_FALSE(dupN1.IsEmpty());
    ASSERT_FALSE(dupN2.IsEmpty());

    UsdPrim dupN2Prim = stage->GetPrimAtPath(dupN2);
    EXPECT_EQ(
        connections(dupN2Prim, "inputs:in"),
        SdfPathVector({ dupN1.AppendProperty(TfToken("outputs:out")) }));
    EXPECT_EQ(targets(dupN2Prim, "target"), SdfPathVector({ dupN1 }));

    // The sources are left untouched.
    UsdPrim n2 = stage->GetPrimAtPath(SdfPath("/N2"));
    EXPECT_EQ(connections(n2, "inputs:in"), SdfPathVector({ SdfPath("/N1.outputs:out") }));
}

// By default, input connections to items outside of the selection are removed,
// and so are the inputs left without a value. Relationships are kept.
TEST_F(UfeBatchOpsDuplicate, externalInputConnectionsAreRemovedByDefault)
{
    auto stage = makeStage(kExternalConnectionScene);

    auto cmd = duplicateCmd(makeSelection({ "/N" }));
    ASSERT_TRUE(cmd);
    cmd->execute();

    UsdPrim dup = stage->GetPrimAtPath(targetPrimPath(*cmd, "/N"));
    ASSERT_TRUE(dup);
    EXPECT_FALSE(dup.GetAttribute(TfToken("inputs:in")));

    UsdAttribute valued = dup.GetAttribute(TfToken("inputs:valued"));
    ASSERT_TRUE(valued);
    EXPECT_FALSE(valued.HasAuthoredConnections());
    float value = 0.f;
    EXPECT_TRUE(valued.Get(&value));
    EXPECT_EQ(value, 3.f);

    EXPECT_EQ(targets(dup, "target"), SdfPathVector({ SdfPath("/Ext") }));
}

TEST_F(UfeBatchOpsDuplicate, externalInputConnectionsAreKeptOnRequest)
{
    auto stage = makeStage(kExternalConnectionScene);

    // Literal key: Ufe::BatchOpsHandler::kInputConnections is not in older UFE versions.
    Ufe::ValueDictionary options;
    options["inputConnections"] = Ufe::Value(true);
    auto cmd = duplicateCmd(makeSelection({ "/N" }), options);
    ASSERT_TRUE(cmd);
    cmd->execute();

    UsdPrim dup = stage->GetPrimAtPath(targetPrimPath(*cmd, "/N"));
    ASSERT_TRUE(dup);
    EXPECT_EQ(connections(dup, "inputs:in"), SdfPathVector({ SdfPath("/Ext.outputs:out") }));
    EXPECT_EQ(connections(dup, "inputs:valued"), SdfPathVector({ SdfPath("/Ext.outputs:out") }));
    EXPECT_EQ(targets(dup, "target"), SdfPathVector({ SdfPath("/Ext") }));
}

// The command the host returns for each item is used as is, and its undo and redo are
// called along with the reversal of the connection fixups.
TEST_F(UfeBatchOpsDuplicate, hostItemCommandsAreExecutedUndoneAndRedone)
{
    auto stage = makeStage("def \"N1\" {\n"
                           "    float outputs:out = 1\n"
                           "}\n"
                           "def \"N2\" {\n"
                           "    float inputs:in.connect = </N1.outputs:out>\n"
                           "}\n");

    HostCmdCalls                  calls;
    ScopedHostSceneItemOpsHandler hostHandler(&calls);

    auto cmd = duplicateCmd(makeSelection({ "/N1", "/N2" }));
    ASSERT_TRUE(cmd);
    cmd->execute();
    EXPECT_EQ(calls.execute, 2);

    const SdfPath dupN1 = targetPrimPath(*cmd, "/N1");
    const SdfPath dupN2 = targetPrimPath(*cmd, "/N2");
    ASSERT_FALSE(dupN1.IsEmpty());
    ASSERT_FALSE(dupN2.IsEmpty());
    const SdfPathVector remapped { dupN1.AppendProperty(TfToken("outputs:out")) };
    EXPECT_EQ(connections(stage->GetPrimAtPath(dupN2), "inputs:in"), remapped);

    cmd->undo();
    EXPECT_EQ(calls.undo, 2);
    EXPECT_FALSE(stage->GetPrimAtPath(dupN1));
    EXPECT_FALSE(stage->GetPrimAtPath(dupN2));
    EXPECT_FALSE(stage->GetRootLayer()->GetPrimAtPath(dupN2));

    cmd->redo();
    EXPECT_EQ(calls.redo, 2);
    ASSERT_TRUE(stage->GetPrimAtPath(dupN2));
    EXPECT_EQ(connections(stage->GetPrimAtPath(dupN2), "inputs:in"), remapped);

    cmd->undo();
    EXPECT_EQ(calls.undo, 4);
    EXPECT_FALSE(stage->GetPrimAtPath(dupN1));
    EXPECT_FALSE(stage->GetPrimAtPath(dupN2));
}

// A null command from the host refuses the duplicate, no generic USD duplicate is made.
TEST_F(UfeBatchOpsDuplicate, hostRefusalIsHonored)
{
    auto stage = makeStage("def Xform \"A\" {}\n");

    ScopedHostSceneItemOpsHandler hostHandler(nullptr);

    auto cmd = duplicateCmd(makeSelection({ "/A" }));
    ASSERT_TRUE(cmd);
    cmd->execute();

    EXPECT_FALSE(stage->GetPrimAtPath(SdfPath("/A1")));
    EXPECT_FALSE(cmd->targetItem(usdPath("/A")));

    cmd->undo();
    cmd->redo();
    EXPECT_FALSE(stage->GetPrimAtPath(SdfPath("/A1")));
    EXPECT_TRUE(stage->GetPrimAtPath(SdfPath("/A")));
}

#ifdef UFE_BATCH_OPS_HAS_DUPLICATE_TO_TARGET
TEST_F(UfeBatchOpsDuplicate, dstParentPathMustBeAnExistingItem)
{
    makeStage("def Xform \"A\" {}\n"
              "def Scope \"Target\" {}\n");
    const auto selection = makeSelection({ "/A" });

    Ufe::ValueDictionary notAString;
    notAString[Ufe::BatchOpsHandler::kDstParentPath] = Ufe::Value(true);
    EXPECT_FALSE(duplicateCmd(selection, notAString));

    Ufe::ValueDictionary missingParent;
    missingParent[Ufe::BatchOpsHandler::kDstParentPath]
        = Ufe::Value(Ufe::PathString::string(usdPath("/Missing")));
    EXPECT_FALSE(duplicateCmd(selection, missingParent));
}

TEST_F(UfeBatchOpsDuplicate, dstParentPathDuplicatesUnderTheParent)
{
    auto stage = makeStage("def Xform \"A\" {}\n"
                           "def Scope \"Target\" {}\n");

    Ufe::ValueDictionary options;
    options[Ufe::BatchOpsHandler::kDstParentPath]
        = Ufe::Value(Ufe::PathString::string(usdPath("/Target")));
    const auto selection = makeSelection({ "/A" });

    auto handler = UsdUfe::UsdBatchOpsHandler::create();
    EXPECT_TRUE(std::dynamic_pointer_cast<UsdUfe::UsdUndoDuplicateSelectionCommand>(
        handler->duplicateSelectionCmd_(selection, options)));

    auto cmd = duplicateCmd(selection, options);
    ASSERT_TRUE(cmd);
    cmd->execute();

    EXPECT_TRUE(stage->GetPrimAtPath(SdfPath("/Target/A")));
    EXPECT_FALSE(stage->GetPrimAtPath(SdfPath("/A1")));
    EXPECT_EQ(targetPrimPath(*cmd, "/A"), SdfPath("/Target/A"));

    cmd->undo();
    EXPECT_FALSE(stage->GetPrimAtPath(SdfPath("/Target/A")));
}
#endif
