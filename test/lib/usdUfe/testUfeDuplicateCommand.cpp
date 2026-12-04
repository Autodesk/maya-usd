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
// Duplicate tests that go through UFE, with a host exposing the stage: the
// duplicate next to its source, its UFE notification, undo/redo, and the
// SceneItemOps entry points. See testDuplicateCommand.cpp for the tests of the
// layer copy logic that do not need UFE.
//
#include "testUfeHost.h"

#include <usdUfe/ufe/Global.h>
#include <usdUfe/ufe/UsdUndoDuplicateCommand.h>
#include <usdUfe/ufe/Utils.h>

#include <pxr/usd/sdf/layer.h>
#include <pxr/usd/sdf/primSpec.h>
#include <pxr/usd/usd/attribute.h>
#include <pxr/usd/usd/prim.h>
#include <pxr/usd/usd/stage.h>

#include <ufe/globalSelection.h>
#include <ufe/hierarchy.h>
#include <ufe/observableSelection.h>
#include <ufe/sceneItemOps.h>
#include <ufe/undoableCommand.h>

#include <gtest/gtest.h>

#include <vector>

PXR_NAMESPACE_USING_DIRECTIVE

using UsdUfeTest::usdItem;
using UsdUfeTest::usdPath;

namespace {

int intValue(const UsdPrim& prim, const char* attrName)
{
    int value = 0;
    prim.GetAttribute(TfToken(attrName)).Get(&value);
    return value;
}

int intValue(const SdfLayerHandle& layer, const char* attrPath)
{
    const auto attr = layer->GetAttributeAtPath(SdfPath(attrPath));
    return attr ? attr->GetDefaultValue().GetWithDefault<int>(0) : 0;
}

} // namespace

class UfeDuplicate : public UsdUfeTest::UfeHostTest
{
};

TEST_F(UfeDuplicate, nextToSourceDuplicatesRootPrim)
{
    auto stage = makeStage("def Xform \"A\" {\n"
                           "    int value = 7\n"
                           "    def Scope \"Child\" {}\n"
                           "}\n");

    auto cmd = UsdUfe::UsdUndoDuplicateCommand::create(usdItem("/A"));
    ASSERT_TRUE(cmd);
    cmd->execute();

    UsdPrim dup = stage->GetPrimAtPath(SdfPath("/A1"));
    ASSERT_TRUE(dup);
    EXPECT_EQ(dup.GetTypeName(), TfToken("Xform"));
    EXPECT_EQ(intValue(dup, "value"), 7);
    EXPECT_TRUE(stage->GetPrimAtPath(SdfPath("/A1/Child")));
    EXPECT_TRUE(stage->GetPrimAtPath(SdfPath("/A")));

    // The duplicate is a sibling of the source, in the same UFE scene segment.
    auto dupItem = cmd->duplicatedItem();
    ASSERT_TRUE(dupItem);
    EXPECT_EQ(dupItem->path(), usdPath("/A1"));
    EXPECT_EQ(dupItem->prim(), dup);
#ifdef UFE_V4_FEATURES_AVAILABLE
    ASSERT_TRUE(cmd->sceneItem());
    EXPECT_EQ(cmd->sceneItem()->path(), usdPath("/A1"));
#endif

    cmd->undo();
    EXPECT_FALSE(stage->GetPrimAtPath(SdfPath("/A1")));
    EXPECT_FALSE(stage->GetRootLayer()->GetPrimAtPath(SdfPath("/A1")));
    EXPECT_TRUE(stage->GetPrimAtPath(SdfPath("/A")));

    cmd->redo();
    dup = stage->GetPrimAtPath(SdfPath("/A1"));
    ASSERT_TRUE(dup);
    EXPECT_EQ(intValue(dup, "value"), 7);
    EXPECT_TRUE(stage->GetPrimAtPath(SdfPath("/A1/Child")));
}

TEST_F(UfeDuplicate, nextToSourceKeepsNestedPrimUnderItsParent)
{
    auto stage = makeStage("def Xform \"P\" {\n"
                           "    def Xform \"A\" {}\n"
                           "}\n");

    auto cmd = UsdUfe::UsdUndoDuplicateCommand::create(usdItem("/P/A"));
    ASSERT_TRUE(cmd);
    cmd->execute();

    EXPECT_TRUE(stage->GetPrimAtPath(SdfPath("/P/A1")));
    EXPECT_FALSE(stage->GetPrimAtPath(SdfPath("/A1")));
    ASSERT_TRUE(cmd->duplicatedItem());
    EXPECT_EQ(cmd->duplicatedItem()->path(), usdPath("/P/A1"));
}

TEST_F(UfeDuplicate, nextToSourcePicksUniqueSiblingName)
{
    auto stage = makeStage("def Xform \"A\" {}\n"
                           "def Xform \"A1\" {}\n");

    auto cmd = UsdUfe::UsdUndoDuplicateCommand::create(usdItem("/A"));
    ASSERT_TRUE(cmd);
    cmd->execute();

    EXPECT_TRUE(stage->GetPrimAtPath(SdfPath("/A2")));
    ASSERT_TRUE(cmd->duplicatedItem());
    EXPECT_EQ(cmd->duplicatedItem()->path(), usdPath("/A2"));
}

// A hosted path whose string starts with '/' is resolved by the host, not as a USD-only path.
TEST_F(UfeDuplicate, nextToSourceResolvesHostedPathStartingWithSlash)
{
    auto stage = makeStage("def Xform \"A\" {}\n");

    const Ufe::Path srcPath
        = UsdUfeTest::slashGatewayPath() + Ufe::PathSegment("/A", UsdUfe::getUsdRunTimeId(), '/');
    ASSERT_EQ(srcPath.string().at(0), '/');
    auto srcItem = UsdUfe::downcast(Ufe::Hierarchy::createItem(srcPath));
    ASSERT_TRUE(srcItem);

    auto cmd = UsdUfe::UsdUndoDuplicateCommand::create(srcItem);
    ASSERT_TRUE(cmd);
    cmd->execute();

    EXPECT_TRUE(stage->GetPrimAtPath(SdfPath("/A1")));
    auto dupItem = cmd->duplicatedItem();
    ASSERT_TRUE(dupItem);
    EXPECT_EQ(dupItem->path(), srcPath.sibling(Ufe::PathComponent("A1")));
    EXPECT_EQ(dupItem->prim(), stage->GetPrimAtPath(SdfPath("/A1")));

    cmd->undo();
    EXPECT_FALSE(stage->GetPrimAtPath(SdfPath("/A1")));
}

// Undoing a standalone duplicate removes it from the global selection.
TEST_F(UfeDuplicate, undoRemovesDuplicateFromGlobalSelection)
{
    auto stage = makeStage("def Xform \"A\" {}\n"
                           "def Scope \"Target\" {}\n");

    const std::vector<UsdUfe::UsdUndoDuplicateCommand::Ptr> cmds {
        UsdUfe::UsdUndoDuplicateCommand::create(usdItem("/A")),
        UsdUfe::UsdUndoDuplicateCommand::create(usdItem("/A"), usdItem("/Target"))
    };

    auto globalSn = Ufe::GlobalSelection::get();
    for (const auto& cmd : cmds) {
        ASSERT_TRUE(cmd);
        cmd->execute();
        auto dupItem = cmd->duplicatedItem();
        ASSERT_TRUE(dupItem);
        const SdfPath dupPrimPath = dupItem->prim().GetPath();

        Ufe::Selection selection;
        selection.append(dupItem);
        globalSn->replaceWith(selection);
        ASSERT_TRUE(globalSn->contains(dupItem->path()));

        cmd->undo();
        EXPECT_FALSE(stage->GetPrimAtPath(dupPrimPath));
        EXPECT_FALSE(globalSn->contains(dupItem->path()));
    }
    globalSn->clear();
}

// The duplicate is announced to UFE once, when it is complete, and not once per
// prim or layer copied. Before the fix, the duplicate next to its source had no
// destination UFE path and was not announced at all.
TEST_F(UfeDuplicate, nextToSourceSendsOneObjectAddWhenComplete)
{
    makeStage(
        "over \"A\" {\n"
        "    int rootValue = 1\n"
        "    def Scope \"Child\" {}\n"
        "}\n",
        "def Xform \"A\" {}\n");

    UsdUfeTest::ScopedObjectAddRecorder recorder;

    auto cmd = UsdUfe::UsdUndoDuplicateCommand::create(usdItem("/A"));
    ASSERT_TRUE(cmd);
    cmd->execute();

    ASSERT_EQ(recorder.added().size(), 1U);
    EXPECT_EQ(recorder.added()[0], usdPath("/A1"));
    // The type is only authored in the session layer, copied after the root layer.
    EXPECT_EQ(recorder.addedTypes()[0], "Xform");
}

TEST_F(UfeDuplicate, explicitParentDuplicatesUnderTargetAndNotifies)
{
    auto stage = makeStage("def Xform \"A\" {}\n"
                           "def Scope \"Target\" {}\n");

    UsdUfeTest::ScopedObjectAddRecorder recorder;

    auto cmd = UsdUfe::UsdUndoDuplicateCommand::create(usdItem("/A"), usdItem("/Target"));
    ASSERT_TRUE(cmd);
    cmd->execute();

    EXPECT_TRUE(stage->GetPrimAtPath(SdfPath("/Target/A")));
    EXPECT_FALSE(stage->GetPrimAtPath(SdfPath("/A1")));
    ASSERT_TRUE(cmd->duplicatedItem());
    EXPECT_EQ(cmd->duplicatedItem()->path(), usdPath("/Target/A"));

    ASSERT_EQ(recorder.added().size(), 1U);
    EXPECT_EQ(recorder.added()[0], usdPath("/Target/A"));
}

// Duplicating into the root layer: the session layer opinions are copied to the
// session layer, not baked into the root layer, and undo removes both copies.
TEST_F(UfeDuplicate, sessionOpinionsStayInSessionLayer)
{
    auto stage = makeStage(
        "def Xform \"A\" {\n    int value = 1\n}\n", "over \"A\" {\n    int value = 5\n}\n");
    const SdfLayerHandle rootLayer = stage->GetRootLayer();
    const SdfLayerHandle sessionLayer = stage->GetSessionLayer();

    auto cmd = UsdUfe::UsdUndoDuplicateCommand::create(usdItem("/A"));
    ASSERT_TRUE(cmd);
    cmd->execute();

    UsdPrim dup = stage->GetPrimAtPath(SdfPath("/A1"));
    ASSERT_TRUE(dup);
    EXPECT_EQ(intValue(dup, "value"), 5);

    SdfPrimSpecHandle rootSpec = rootLayer->GetPrimAtPath(SdfPath("/A1"));
    ASSERT_TRUE(rootSpec);
    EXPECT_EQ(rootSpec->GetSpecifier(), SdfSpecifierDef);
    EXPECT_EQ(intValue(rootLayer, "/A1.value"), 1);

    SdfPrimSpecHandle sessionSpec = sessionLayer->GetPrimAtPath(SdfPath("/A1"));
    ASSERT_TRUE(sessionSpec);
    EXPECT_EQ(sessionSpec->GetSpecifier(), SdfSpecifierOver);
    EXPECT_EQ(intValue(sessionLayer, "/A1.value"), 5);

    cmd->undo();
    EXPECT_FALSE(rootLayer->GetPrimAtPath(SdfPath("/A1")));
    EXPECT_FALSE(sessionLayer->GetPrimAtPath(SdfPath("/A1")));
}

// A prim spread over a sub-layer and the root layer: the stronger layer is
// merged onto the copy of the weaker one, children included (mergeChildren).
TEST_F(UfeDuplicate, strongerLayerIsMergedWithItsChildren)
{
    SdfLayerRefPtr subLayer = SdfLayer::CreateAnonymous(".usda");
    ASSERT_TRUE(subLayer->ImportFromString("#usda 1.0\n"
                                           "def Xform \"A\" {\n"
                                           "    int weakValue = 1\n"
                                           "    def Scope \"WeakChild\" {}\n"
                                           "}\n"));
    SdfLayerRefPtr rootLayer = SdfLayer::CreateAnonymous(".usda");
    ASSERT_TRUE(rootLayer->ImportFromString("#usda 1.0\n"
                                            "over \"A\" {\n"
                                            "    int strongValue = 2\n"
                                            "    def Scope \"StrongChild\" {}\n"
                                            "}\n"));
    rootLayer->GetSubLayerPaths().push_back(subLayer->GetIdentifier());
    UsdStageRefPtr stage = UsdStage::Open(rootLayer);
    UsdUfeTest::setStage(stage);

    auto cmd = UsdUfe::UsdUndoDuplicateCommand::create(usdItem("/A"));
    ASSERT_TRUE(cmd);
    cmd->execute();

    UsdPrim dup = stage->GetPrimAtPath(SdfPath("/A1"));
    ASSERT_TRUE(dup);
    EXPECT_TRUE(dup.IsDefined());
    EXPECT_EQ(dup.GetTypeName(), TfToken("Xform"));
    EXPECT_EQ(intValue(dup, "weakValue"), 1);
    EXPECT_EQ(intValue(dup, "strongValue"), 2);
    EXPECT_TRUE(stage->GetPrimAtPath(SdfPath("/A1/WeakChild")));
    EXPECT_TRUE(stage->GetPrimAtPath(SdfPath("/A1/StrongChild")));

    // Everything goes to the edit target, the source layers are left alone.
    EXPECT_TRUE(rootLayer->GetPrimAtPath(SdfPath("/A1/StrongChild")));
    EXPECT_TRUE(rootLayer->GetPrimAtPath(SdfPath("/A1/WeakChild")));
    EXPECT_FALSE(subLayer->GetPrimAtPath(SdfPath("/A1")));
}

TEST_F(UfeDuplicate, sceneItemOpsDuplicateItemCmdDuplicatesNextToSource)
{
    auto stage = makeStage("def Xform \"P\" {\n"
                           "    def Xform \"A\" {}\n"
                           "}\n");

    auto ops = Ufe::SceneItemOps::sceneItemOps(usdItem("/P/A"));
    ASSERT_TRUE(ops);

    Ufe::Duplicate duplicate = ops->duplicateItemCmd();
    ASSERT_TRUE(duplicate.item);
    ASSERT_TRUE(duplicate.undoableCommand);
    EXPECT_EQ(duplicate.item->path(), usdPath("/P/A1"));
    EXPECT_TRUE(stage->GetPrimAtPath(SdfPath("/P/A1")));

    duplicate.undoableCommand->undo();
    EXPECT_FALSE(stage->GetPrimAtPath(SdfPath("/P/A1")));
}

#ifdef UFE_V4_FEATURES_AVAILABLE
TEST_F(UfeDuplicate, sceneItemOpsDuplicateItemCmdNoExecuteWaitsForExecute)
{
    auto stage = makeStage("def Xform \"A\" {}\n");

    auto ops = Ufe::SceneItemOps::sceneItemOps(usdItem("/A"));
    ASSERT_TRUE(ops);

    auto cmd = ops->duplicateItemCmdNoExecute();
    ASSERT_TRUE(cmd);
    EXPECT_FALSE(stage->GetPrimAtPath(SdfPath("/A1")));

    cmd->execute();
    EXPECT_TRUE(stage->GetPrimAtPath(SdfPath("/A1")));
    ASSERT_TRUE(cmd->sceneItem());
    EXPECT_EQ(cmd->sceneItem()->path(), usdPath("/A1"));
}
#endif
