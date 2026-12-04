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
// Render layers are owned by a registry on the stage's root layer rather than by
// composition, so the save flow has to ask the DCC about them. These tests stand in for
// the DCC with stub RenderLayerFns, so none of them needs the render setup component.
//
#include <usdLayerEditor/lib/layerEditorDCCFunctions.h>
#include <usdLayerEditor/lib/layerLocking.h>
#include <usdLayerEditor/lib/utilSerialization.h>
#include <usdLayerEditor/ui/saveLayersDialog.h>

#include <pxr/base/vt/dictionary.h>
#include <pxr/usd/sdf/layer.h>
#include <pxr/usd/sdf/primSpec.h>
#include <pxr/usd/sdf/reference.h>
#include <pxr/usd/usd/stage.h>

#include <QtWidgets/QLineEdit>
#include <ghc/fs_std.hpp>
#include <gtest/gtest.h>

#include <algorithm>
#include <fstream>
#include <set>
#include <string>
#include <vector>

#include <scopedLayerEditorDCCFunctions.h>
#include <scopedTempDir.h>
#include <testFixture.h>

namespace UsdLayerEditor {

namespace {

// Installs a getRenderLayersToSave that always reports the given layers.
void stubRenderLayers(const std::vector<PXR_NS::SdfLayerRefPtr>& renderLayers)
{
    RenderLayerFns fns;
    fns.getRenderLayersToSave
        = [renderLayers](const PXR_NS::UsdStageRefPtr&) { return renderLayers; };
    setRenderLayerFns(fns);
}

const Serialization::LayerInfo* findAnonLayer(
    const Serialization::StageLayersToSave& layersInfo,
    const PXR_NS::SdfLayerRefPtr&           layer)
{
    for (const auto& info : layersInfo._anonLayers) {
        if (info.layer == layer)
            return &info;
    }
    return nullptr;
}

size_t countAnonLayer(
    const Serialization::StageLayersToSave& layersInfo,
    const PXR_NS::SdfLayerRefPtr&           layer)
{
    return static_cast<size_t>(std::count_if(
        layersInfo._anonLayers.begin(),
        layersInfo._anonLayers.end(),
        [&layer](const Serialization::LayerInfo& info) { return info.layer == layer; }));
}

size_t countDirtyLayer(
    const Serialization::StageLayersToSave& layersInfo,
    const PXR_NS::SdfLayerRefPtr&           layer)
{
    return static_cast<size_t>(std::count(
        layersInfo._dirtyFileBackedLayers.begin(), layersInfo._dirtyFileBackedLayers.end(), layer));
}

#if PXR_VERSION >= 2408
// Composes the layer the way Render Setup does for its active render layer: through a sub-layer
// expression on the session layer, which a walk of the sub-layer paths cannot resolve.
void setActiveRenderLayerExpression(
    const PXR_NS::UsdStageRefPtr& stage,
    const std::string&            identifier)
{
    auto                 session = stage->GetSessionLayer();
    PXR_NS::VtDictionary variables;
    variables["adskActiveRenderLayer"] = PXR_NS::VtValue(identifier);
    session->SetExpressionVariables(variables);
    if (session->GetNumSubLayerPaths() == 0) {
        session->InsertSubLayerPath("`${adskActiveRenderLayer}`", 0);
    }
}
#endif

} // namespace

// --- getLayersToSaveFromStage -------------------------------------------------

TEST(RenderLayerSave, GetLayersToSaveFromStage_CollectsInactiveAnonymousRenderLayer)
{
    ScopedLayerEditorDCCFunctions guard;

    auto stage = PXR_NS::UsdStage::CreateInMemory();
    // Not a sub-layer of anything: this is what an inactive render layer looks like to
    // the composition walk.
    auto renderLayer = PXR_NS::SdfLayer::CreateAnonymous("RenderLayer_1");
    stubRenderLayers({ renderLayer });

    Serialization::StageLayersToSave layersInfo;
    Serialization::getLayersToSaveFromStage(stage, "test_obj", layersInfo);

    // The render layer and the anonymous root layer.
    EXPECT_EQ(layersInfo._anonLayers.size(), 2u);
    const auto* info = findAnonLayer(layersInfo, renderLayer);
    ASSERT_NE(info, nullptr) << "an inactive render layer must still be collected";
    EXPECT_EQ(info->parent._layerParent, nullptr);
}

TEST(RenderLayerSave, GetLayersToSaveFromStage_SavesRenderLayersBeforeTheRootLayer)
{
    ScopedLayerEditorDCCFunctions guard;

    auto stage = PXR_NS::UsdStage::CreateInMemory();
    auto renderLayer = PXR_NS::SdfLayer::CreateAnonymous("RenderLayer_1");
    stubRenderLayers({ renderLayer });

    Serialization::StageLayersToSave layersInfo;
    Serialization::getLayersToSaveFromStage(stage, "test_obj", layersInfo);

    // Anonymous layers are saved in this order, and the registry the render layer lives in
    // is metadata on the root layer. Saving the root first would drop the new identifier.
    ASSERT_FALSE(layersInfo._anonLayers.empty());
    EXPECT_EQ(layersInfo._anonLayers.front().layer, renderLayer);
    EXPECT_EQ(layersInfo._anonLayers.back().layer, stage->GetRootLayer());
}

TEST(RenderLayerSave, GetLayersToSaveFromStage_CollectsDirtyFileBackedRenderLayerOnce)
{
    ScopedLayerEditorDCCFunctions guard;
    ScopedTempDir                 tempDir("le_render_layer_save_test");

    auto stage = PXR_NS::UsdStage::CreateInMemory();
    auto renderLayer = PXR_NS::SdfLayer::CreateNew(tempDir.file("renderLayer1.usda"));
    ASSERT_TRUE(renderLayer);
    renderLayer->SetComment("dirty");
    ASSERT_TRUE(renderLayer->IsDirty());

    stubRenderLayers({ renderLayer });

    Serialization::StageLayersToSave layersInfo;
    Serialization::getLayersToSaveFromStage(stage, "test_obj", layersInfo);

    EXPECT_EQ(countDirtyLayer(layersInfo, renderLayer), 1u);
    // Saved in place, so there is nothing to re-path and no anonymous row for it.
    EXPECT_EQ(countAnonLayer(layersInfo, renderLayer), 0u);
}

TEST(RenderLayerSave, GetLayersToSaveFromStage_WithoutRenderLayerFns_IsUnchanged)
{
    ScopedLayerEditorDCCFunctions guard;
    setRenderLayerFns(RenderLayerFns {});

    auto stage = PXR_NS::UsdStage::CreateInMemory();
    auto sublayer = PXR_NS::SdfLayer::CreateAnonymous("sublayer_plain");
    stage->GetRootLayer()->InsertSubLayerPath(sublayer->GetIdentifier(), 0);

    Serialization::StageLayersToSave layersInfo;
    Serialization::getLayersToSaveFromStage(stage, "test_obj", layersInfo);

    EXPECT_EQ(layersInfo._anonLayers.size(), 2u);
}

// The active render layer as a plain session sub-layer path, which the sub-layer walk finds. It
// must be collected once, as an inactive render layer is: a second row made the save dialog list
// it twice and fail its one-stage-per-layer check.
TEST(RenderLayerSave, GetLayersToSaveFromStage_CollectsActiveSessionSubLayerRenderLayerOnce)
{
    ScopedLayerEditorDCCFunctions guard;

    auto stage = PXR_NS::UsdStage::CreateInMemory();
    auto renderLayer = PXR_NS::SdfLayer::CreateAnonymous("RenderLayer_1");
    stage->GetSessionLayer()->InsertSubLayerPath(renderLayer->GetIdentifier(), 0);
    stubRenderLayers({ renderLayer });

    Serialization::StageLayersToSave layersInfo;
    Serialization::getLayersToSaveFromStage(stage, "test_obj", layersInfo);

    // The render layer and the anonymous root layer.
    EXPECT_EQ(layersInfo._anonLayers.size(), 2u);
    EXPECT_EQ(countAnonLayer(layersInfo, renderLayer), 1u);
    ASSERT_FALSE(layersInfo._anonLayers.empty());
    EXPECT_EQ(layersInfo._anonLayers.front().layer, renderLayer);
    EXPECT_EQ(layersInfo._anonLayers.front().parent._layerParent, nullptr)
        << "saved relative to the scene, as the inactive render layers are";
}

TEST(RenderLayerSave, GetLayersToSaveFromStage_CollectsActiveDirtySessionSubLayerRenderLayerOnce)
{
    ScopedLayerEditorDCCFunctions guard;
    ScopedTempDir                 tempDir("le_active_session_render_layer_test");

    auto stage = PXR_NS::UsdStage::CreateInMemory();
    auto renderLayer = PXR_NS::SdfLayer::CreateNew(tempDir.file("renderLayer1.usda"));
    ASSERT_TRUE(renderLayer);
    stage->GetSessionLayer()->InsertSubLayerPath(renderLayer->GetIdentifier(), 0);
    renderLayer->SetComment("dirty");
    stubRenderLayers({ renderLayer });

    Serialization::StageLayersToSave layersInfo;
    Serialization::getLayersToSaveFromStage(stage, "test_obj", layersInfo);

    EXPECT_EQ(countDirtyLayer(layersInfo, renderLayer), 1u);
}

#if PXR_VERSION >= 2408
TEST(RenderLayerSave, GetLayersToSaveFromStage_CollectsActiveRenderLayerOnce)
{
    ScopedLayerEditorDCCFunctions guard;

    auto stage = PXR_NS::UsdStage::CreateInMemory();
    auto renderLayer = PXR_NS::SdfLayer::CreateAnonymous("RenderLayer_1");
    setActiveRenderLayerExpression(stage, renderLayer->GetIdentifier());
    ASSERT_TRUE(stage->HasLocalLayer(renderLayer));
    stubRenderLayers({ renderLayer });

    Serialization::StageLayersToSave layersInfo;
    Serialization::getLayersToSaveFromStage(stage, "test_obj", layersInfo);

    EXPECT_EQ(countAnonLayer(layersInfo, renderLayer), 1u);
}

TEST(RenderLayerSave, GetLayersToSaveFromStage_CollectsActiveDirtyFileBackedRenderLayerOnce)
{
    ScopedLayerEditorDCCFunctions guard;
    ScopedTempDir                 tempDir("le_active_dirty_render_layer_test");

    auto stage = PXR_NS::UsdStage::CreateInMemory();
    auto renderLayer = PXR_NS::SdfLayer::CreateNew(tempDir.file("renderLayer1.usda"));
    ASSERT_TRUE(renderLayer);
    setActiveRenderLayerExpression(stage, renderLayer->GetIdentifier());
    ASSERT_TRUE(stage->HasLocalLayer(renderLayer));
    renderLayer->SetComment("dirty");
    stubRenderLayers({ renderLayer });

    Serialization::StageLayersToSave layersInfo;
    Serialization::getLayersToSaveFromStage(stage, "test_obj", layersInfo);

    EXPECT_EQ(countDirtyLayer(layersInfo, renderLayer), 1u);
}
#endif

TEST(RenderLayerSave, GetSaveableRenderLayers_IncludesLayersInTheLayerStack)
{
    ScopedLayerEditorDCCFunctions guard;

    auto stage = PXR_NS::UsdStage::CreateInMemory();
    auto inactive = PXR_NS::SdfLayer::CreateAnonymous("RenderLayer_1");
    auto active = PXR_NS::SdfLayer::CreateAnonymous("RenderLayer_2");
    stage->GetRootLayer()->GetSubLayerPaths().push_back(active->GetIdentifier());
    stubRenderLayers({ inactive, active });

    const auto layers = Serialization::getSaveableRenderLayers(stage);

    ASSERT_EQ(layers.size(), 2u);
    EXPECT_EQ(layers[0], inactive);
    EXPECT_EQ(layers[1], active);
}

TEST(RenderLayerSave, SaveDirtyRenderLayers_SavesFileBackedAndLeavesAnonymousToTheDialog)
{
    ScopedLayerEditorDCCFunctions guard;
    ScopedTempDir                 tempDir("le_save_dirty_render_layers_test");

    auto stage = PXR_NS::UsdStage::CreateInMemory();
    auto fileLayer = PXR_NS::SdfLayer::CreateNew(tempDir.file("renderLayer1.usd"));
    fileLayer->SetComment("edited");
    auto anonLayer = PXR_NS::SdfLayer::CreateAnonymous("RenderLayer_2");
    anonLayer->SetComment("edited");
    ASSERT_TRUE(fileLayer->IsDirty());
    stubRenderLayers({ fileLayer, anonLayer });

    const auto failed = Serialization::saveDirtyRenderLayers(stage);

    EXPECT_TRUE(failed.empty());
    EXPECT_FALSE(fileLayer->IsDirty());
    EXPECT_TRUE(anonLayer->IsDirty()) << "an anonymous layer needs a file name from the dialog";
}

TEST(RenderLayerSave, SaveDirtyRenderLayers_ReportsLayersThatFailToSave)
{
    ScopedLayerEditorDCCFunctions guard;
    ScopedTempDir                 tempDir("le_save_failing_render_layer_test");

    auto stage = PXR_NS::UsdStage::CreateInMemory();
    auto layer = PXR_NS::SdfLayer::CreateNew(tempDir.file("failing.usd"));
    layer->SetComment("edited");
    stubRenderLayers({ layer });

    // A directory where the file belongs cannot be written.
    fs::filesystem::remove(tempDir.file("failing.usd"));
    fs::filesystem::create_directory(tempDir.file("failing.usd"));

    const auto failed = Serialization::saveDirtyRenderLayers(stage);

    ASSERT_EQ(failed.size(), 1u);
    EXPECT_EQ(failed[0], layer);
}

TEST(RenderLayerSave, GetSaveableRenderLayers_ExcludesSystemLockedLayer)
{
    ScopedLayerEditorDCCFunctions guard;
    struct ForgetSystemLocks
    {
        ~ForgetSystemLocks() { forgetSystemLockedLayers(); }
    } forgetLocks;

    auto stage = PXR_NS::UsdStage::CreateInMemory();
    auto layer = PXR_NS::SdfLayer::CreateAnonymous("RenderLayer_1");
    lockLayer("", layer, LayerLock_SystemLocked, /*updateDCCObjectAttr=*/false);
    stubRenderLayers({ layer });

    EXPECT_TRUE(Serialization::getSaveableRenderLayers(stage).empty());
}

TEST(RenderLayerSave, GetSaveableRenderLayers_ExcludesDirtyLayerWithoutSavePermission)
{
    ScopedLayerEditorDCCFunctions guard;
    ScopedTempDir                 tempDir("le_render_layer_no_permission_test");

    auto stage = PXR_NS::UsdStage::CreateInMemory();
    auto layer = PXR_NS::SdfLayer::CreateNew(tempDir.file("noPermission.usd"));
    layer->SetComment("edited");
    layer->SetPermissionToSave(false);
    stubRenderLayers({ layer });

    EXPECT_TRUE(Serialization::getSaveableRenderLayers(stage).empty());
}

// --- saveAnonymousLayer -------------------------------------------------------

namespace {

// Records what the save flow reported back to the DCC.
struct SaveCallRecord
{
    int         renderLayerSavedCalls { 0 };
    std::string oldIdentifier;
    std::string newIdentifier;
    int         updateRootLayerCalls { 0 };
};

void stubSaveCallRecording(
    SaveCallRecord&                            record,
    const std::vector<PXR_NS::SdfLayerRefPtr>& renderLayers)
{
    stubRenderLayers(renderLayers);
    RenderLayerFns renderLayer = layerEditorDCCFunctions().renderLayer;
    renderLayer.renderLayerSaved = [&record](
                                       const PXR_NS::UsdStageRefPtr&,
                                       const std::string& oldIdentifier,
                                       const std::string& newIdentifier) {
        ++record.renderLayerSavedCalls;
        record.oldIdentifier = oldIdentifier;
        record.newIdentifier = newIdentifier;
    };
    setRenderLayerFns(renderLayer);

    SerializationFns serialization;
    serialization.updateDCCObjectRootLayer
        = [&record](
              const std::string&,
              const std::string&,
              const PXR_NS::SdfLayerRefPtr&,
              bool,
              DccObjectRootLayerPathMode) { ++record.updateRootLayerCalls; };
    setSerializationFns(serialization);
}

} // namespace

TEST(RenderLayerSave, SaveAnonymousLayer_RenderLayer_RepointsRegistry)
{
    ScopedLayerEditorDCCFunctions guard;
    ScopedTempDir                 tempDir("le_render_layer_save_anon_test");

    auto stage = PXR_NS::UsdStage::CreateInMemory();
    auto renderLayer = PXR_NS::SdfLayer::CreateAnonymous("RenderLayer_1");

    SaveCallRecord record;
    stubSaveCallRecording(record, { renderLayer });

    Serialization::PathInfo pathInfo;
    pathInfo.absolutePath = tempDir.file("renderLayer1.usd");

    Serialization::LayerParent parent;

    Serialization::saveAnonymousLayer(stage, renderLayer, pathInfo, parent);

    EXPECT_EQ(record.renderLayerSavedCalls, 1);
    EXPECT_EQ(record.oldIdentifier, renderLayer->GetIdentifier());
    EXPECT_NE(record.newIdentifier, record.oldIdentifier)
        << "the registry must be repointed away from the anonymous identifier";
    EXPECT_NE(record.newIdentifier.find("renderLayer1.usd"), std::string::npos);
    EXPECT_EQ(record.updateRootLayerCalls, 0)
        << "a render layer is never the DCC object's root layer";
}

// --- asset paths on save ------------------------------------------------------

namespace {

// Installs an isRenderLayer that reports the given layers.
void stubIsRenderLayer(const std::vector<PXR_NS::SdfLayerHandle>& renderLayers)
{
    RenderLayerFns fns;
    fns.isRenderLayer = [renderLayers](const PXR_NS::SdfLayerHandle& layer) {
        return std::find(renderLayers.begin(), renderLayers.end(), layer) != renderLayers.end();
    };
    setRenderLayerFns(fns);
}

// A file-backed layer at <dir>/<relativeFile> with an absolute reference authored on /Prim.
PXR_NS::SdfLayerRefPtr createLayerWithReference(
    const ScopedTempDir& dir,
    const std::string&   relativeFile,
    const std::string&   asset)
{
    const auto file = dir.file(relativeFile);
    fs::filesystem::create_directories(fs::filesystem::path(file).parent_path());
    auto layer = PXR_NS::SdfLayer::CreateNew(file);
    PXR_NS::SdfCreatePrimInLayer(layer, PXR_NS::SdfPath("/Prim"))
        ->GetReferenceList()
        .Prepend(PXR_NS::SdfReference(asset));
    return layer;
}

std::string referenceOf(const PXR_NS::SdfLayerHandle& layer)
{
    const auto items
        = layer->GetPrimAtPath(PXR_NS::SdfPath("/Prim"))->GetReferenceList().GetPrependedItems();
    return items[0].GetAssetPath();
}

} // namespace

TEST(RenderLayerSave, SaveLayerWithFormat_OnlyRenderLayersAreWrittenWithRelativeAssetPaths)
{
    ScopedLayerEditorDCCFunctions guard;
    ScopedTempDir                 dir("le_render_layer_relative");
    const std::string             asset = dir.file("assets/model.usd");
    auto                          exported = createLayerWithReference(dir, "layers/rl.usda", asset);
    // A .usd layer with a known underlying format goes through Layer::Save instead of Export.
    auto inPlace = createLayerWithReference(dir, "layers/rl.usd", asset);
    auto ordinary = createLayerWithReference(dir, "layers/plain.usda", asset);
    stubIsRenderLayer({ exported, inPlace });

    ASSERT_TRUE(Serialization::saveLayerWithFormat(exported));
    ASSERT_TRUE(Serialization::saveLayerWithFormat(inPlace, "", "usdc"));
    ASSERT_TRUE(Serialization::saveLayerWithFormat(ordinary));

    for (const auto& layer : { exported, inPlace, ordinary }) {
        auto onDisk = PXR_NS::SdfLayer::OpenAsAnonymous(layer->GetRealPath());
        ASSERT_TRUE(onDisk);
        const bool isRenderLayer = layer != ordinary;
        EXPECT_EQ(referenceOf(onDisk), isRenderLayer ? "../assets/model.usd" : asset);
        // Written to its own file, a render layer is that file: its paths resolve to the same
        // assets.
        EXPECT_EQ(referenceOf(layer), isRenderLayer ? "../assets/model.usd" : asset);
    }
    EXPECT_FALSE(inPlace->IsDirty()) << "the layer must not look modified right after saving";
}

TEST(RenderLayerSave, SaveLayerWithFormat_RenderLayerWrittenElsewhereKeepsItsOwnAssetPaths)
{
    ScopedLayerEditorDCCFunctions guard;
    ScopedTempDir                 dir("le_render_layer_save_as");
    const std::string             asset = dir.file("assets/model.usd");
    auto                          layer = createLayerWithReference(dir, "layers/rl.usda", asset);
    stubIsRenderLayer({ layer });
    fs::filesystem::create_directories(dir.path() + "/copy");

    ASSERT_TRUE(Serialization::saveLayerWithFormat(layer, dir.file("copy/rl_copy.usda"), "usda"));

    auto copy = PXR_NS::SdfLayer::OpenAsAnonymous(dir.file("copy/rl_copy.usda"));
    ASSERT_TRUE(copy);
    EXPECT_EQ(referenceOf(copy), "../assets/model.usd");
    // The layer was not the file that was written, so its own paths are not touched.
    EXPECT_EQ(referenceOf(layer), asset);

    // Same when the write fails: a file where a folder is needed.
    const std::string blocker = dir.file("blocker");
    std::ofstream(blocker) << "not a folder";
    EXPECT_FALSE(Serialization::saveLayerWithFormat(layer, blocker + "/rl_copy.usda", "usda"));
    EXPECT_EQ(referenceOf(layer), asset);
}

// --- render layer registry on save --------------------------------------------

namespace {

const char* const kRegistryPath = "registryPath";

// Installs a makeRenderLayerRegistryRelative that stands in for the DCC's registry: a layer holding
// an absolute path in its custom data gets it relative to the file being written.
void stubRegistryRelative()
{
    RenderLayerFns fns;
    fns.makeRenderLayerRegistryRelative
        = [](const PXR_NS::SdfLayerHandle& layer, const std::string& targetFile) {
              PXR_NS::VtDictionary data = layer->GetCustomLayerData();
              const auto           it = data.find(kRegistryPath);
              if (it == data.end())
                  return false;
              data[kRegistryPath] = PXR_NS::VtValue(
                  fs::filesystem::relative(
                      it->second.Get<std::string>(), fs::filesystem::path(targetFile).parent_path())
                      .generic_string());
              layer->SetCustomLayerData(data);
              return true;
          };
    setRenderLayerFns(fns);
}

std::string registryPathOf(const PXR_NS::SdfLayerHandle& layer)
{
    const PXR_NS::VtDictionary data = layer->GetCustomLayerData();
    const auto                 it = data.find(kRegistryPath);
    return it == data.end() ? std::string() : it->second.Get<std::string>();
}

void setRegistryPath(const PXR_NS::SdfLayerHandle& layer, const std::string& path)
{
    PXR_NS::VtDictionary data = layer->GetCustomLayerData();
    data[kRegistryPath] = PXR_NS::VtValue(path);
    layer->SetCustomLayerData(data);
}

} // namespace

TEST(RenderLayerSave, SaveLayerWithFormat_AnonymousRootIsWrittenWithRegistryRelativeToItsFile)
{
    ScopedLayerEditorDCCFunctions guard;
    ScopedTempDir                 dir("le_render_layer_registry_anon");
    stubRegistryRelative();

    // Locked, to also check that the registry is converted anyway and the lock comes back.
    const std::string renderLayerFile = dir.file("layers/rl.usda");
    auto              root = PXR_NS::SdfLayer::CreateAnonymous("root");
    setRegistryPath(root, renderLayerFile);
    root->SetPermissionToEdit(false);

    ASSERT_TRUE(Serialization::saveLayerWithFormat(root, dir.file("main.usda"), "usda"));

    auto onDisk = PXR_NS::SdfLayer::OpenAsAnonymous(dir.file("main.usda"));
    ASSERT_TRUE(onDisk);
    EXPECT_EQ(registryPathOf(onDisk), "layers/rl.usda");
    // The anonymous root is not the file that was written, so it keeps what it resolved.
    EXPECT_EQ(registryPathOf(root), renderLayerFile);
    EXPECT_FALSE(root->PermissionToEdit()) << "the lock must be back";

    // A layer without a registry is written as is.
    auto plain = PXR_NS::SdfLayer::CreateAnonymous("plain");
    plain->SetComment("plain");
    ASSERT_TRUE(Serialization::saveLayerWithFormat(plain, dir.file("plain.usda"), "usda"));
    auto plainOnDisk = PXR_NS::SdfLayer::OpenAsAnonymous(dir.file("plain.usda"));
    ASSERT_TRUE(plainOnDisk);
    EXPECT_EQ(plainOnDisk->GetComment(), "plain");
    EXPECT_TRUE(plainOnDisk->GetCustomLayerData().empty());
}

TEST(RenderLayerSave, SaveLayerWithFormat_RootWrittenToAnotherFileIsReanchored)
{
    ScopedLayerEditorDCCFunctions guard;
    ScopedTempDir                 dir("le_render_layer_registry_save_as");
    stubRegistryRelative();
    fs::filesystem::create_directories(dir.path() + "/copy");

    auto root = PXR_NS::SdfLayer::CreateNew(dir.file("main.usda"));
    setRegistryPath(root, dir.file("layers/rl.usda"));

    ASSERT_TRUE(Serialization::saveLayerWithFormat(root, dir.file("copy/main_copy.usda"), "usda"));

    auto copy = PXR_NS::SdfLayer::OpenAsAnonymous(dir.file("copy/main_copy.usda"));
    ASSERT_TRUE(copy);
    EXPECT_EQ(registryPathOf(copy), "../layers/rl.usda");
    EXPECT_EQ(registryPathOf(root), dir.file("layers/rl.usda"));

    // Same when the write fails: a file where a folder is needed.
    const std::string blocker = dir.file("blocker");
    std::ofstream(blocker) << "not a folder";
    EXPECT_FALSE(Serialization::saveLayerWithFormat(root, blocker + "/main_copy.usda", "usda"));
    EXPECT_EQ(registryPathOf(root), dir.file("layers/rl.usda"));
}

// --- SaveLayersDialog ---------------------------------------------------------

class RenderLayerSaveDialogTest : public LayerEditorTestFixture
{
};

// Each row derives its suggested file from its own layer's number suffix, so a render
// layer and a plain anonymous layer whose names end in the same digit land on the same
// not-yet-existing path. okToSave would then reject the whole save.
TEST_F(RenderLayerSaveDialogTest, SaveLayersDialog_CollidingSuggestedPathsAreDisambiguated)
{
    auto renderLayer = PXR_NS::SdfLayer::CreateAnonymous("RenderLayer_0");
    stubRenderLayers({ renderLayer });

    SaveLayersDialog dlg(&_sessionState, _mainWindow, /*isExporting=*/false);

    std::set<std::string> paths;
    int                   rowCount = 0;
    for (auto* pathEdit : dlg.findChildren<QLineEdit*>()) {
        ++rowCount;
        paths.insert(pathEdit->text().toStdString());
    }

    EXPECT_GE(rowCount, 2) << "the stub stage's anonymous layer plus the render layer";
    EXPECT_EQ(paths.size(), static_cast<size_t>(rowCount)) << "suggested paths must be unique";
}

} // namespace UsdLayerEditor
