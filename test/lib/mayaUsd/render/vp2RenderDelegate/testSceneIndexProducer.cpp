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
#include <mayaUsd/render/vp2RenderDelegate/renderDelegate.h>
#include <mayaUsd/render/vp2RenderDelegate/sceneIndexProducer.h>

#include <pxr/base/gf/vec3f.h>
#include <pxr/imaging/hd/instancedBySchema.h>
#include <pxr/imaging/hd/instancerTopologySchema.h>
#include <pxr/imaging/hd/materialBindingSchema.h>
#include <pxr/imaging/hd/materialBindingsSchema.h>
#include <pxr/imaging/hd/primvarSchema.h>
#include <pxr/imaging/hd/primvarsSchema.h>
#include <pxr/imaging/hd/renderIndex.h>
#include <pxr/imaging/hd/sceneIndex.h>
#include <pxr/imaging/hd/selection.h>
#include <pxr/imaging/hd/tokens.h>
#include <pxr/imaging/hd/unitTestNullRenderDelegate.h>
#include <pxr/imaging/hd/visibilitySchema.h>
#include <pxr/usd/sdf/path.h>
#include <pxr/usd/sdf/pathExpression.h>
#include <pxr/usd/usd/stage.h>
#include <pxr/usd/usdGeom/cube.h>
#include <pxr/usd/usdGeom/scope.h>
#include <pxr/usd/usdGeom/xform.h>
#include <pxr/usd/usdShade/material.h>
#include <pxr/usd/usdShade/materialBindingAPI.h>
#include <pxr/usd/usdShade/shader.h>

#include <gtest/gtest.h>

#include <memory>
#include <ostream>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

PXR_NAMESPACE_OPEN_SCOPE

// The producer profiles with this category. The render delegate that defines it is not part of
// this test, so it is defined here.
const int HdVP2RenderDelegate::sProfilerCategory = 0;

PXR_NAMESPACE_CLOSE_SCOPE

PXR_NAMESPACE_USING_DIRECTIVE

namespace {

const SdfPath kMaterial("/Looks/Red");

enum class Binding
{
    None,
    OnGprim,
    OnParent,
    InNativeInstance
};

// Authors a red material in /Looks, and a cube bound to it as requested.
UsdStageRefPtr makeStage(Binding binding)
{
    UsdStageRefPtr stage = UsdStage::CreateInMemory();

    UsdGeomScope::Define(stage, SdfPath("/Looks"));
    UsdShadeMaterial material = UsdShadeMaterial::Define(stage, kMaterial);
    UsdShadeShader   shader = UsdShadeShader::Define(stage, SdfPath("/Looks/Red/Surface"));
    shader.CreateIdAttr().Set(TfToken("UsdPreviewSurface"));
    shader.CreateInput(TfToken("diffuseColor"), SdfValueTypeNames->Color3f)
        .Set(GfVec3f(1.0f, 0.0f, 0.0f));
    material.CreateSurfaceOutput().ConnectToSource(shader.ConnectableAPI(), TfToken("surface"));

    UsdGeomXform::Define(stage, SdfPath("/Geo"));
    UsdGeomCube::Define(stage, SdfPath("/Geo/Cube"));

    switch (binding) {
    case Binding::OnGprim:
        UsdShadeMaterialBindingAPI::Apply(stage->GetPrimAtPath(SdfPath("/Geo/Cube")))
            .Bind(material);
        break;
    case Binding::OnParent:
        UsdShadeMaterialBindingAPI::Apply(stage->GetPrimAtPath(SdfPath("/Geo"))).Bind(material);
        break;
    case Binding::InNativeInstance: {
        // Only the prototype's cube binds the material, and it draws at a prototype path.
        stage->CreateClassPrim(SdfPath("/Prototype"));
        UsdGeomCube::Define(stage, SdfPath("/Prototype/Cube"));
        UsdShadeMaterialBindingAPI::Apply(stage->GetPrimAtPath(SdfPath("/Prototype/Cube")))
            .Bind(material);
        UsdPrim instance = stage->DefinePrim(SdfPath("/Instance"), TfToken("Xform"));
        instance.GetReferences().AddInternalReference(SdfPath("/Prototype"));
        instance.SetInstanceable(true);
        break;
    }
    case Binding::None: break;
    }

    return stage;
}

// A populated producer on a render index that has no renderer.
struct Fixture
{
    // The producer is destroyed first, then the render index it is in, then the delegate.
    Hd_UnitTestNullRenderDelegate            delegate;
    std::unique_ptr<HdRenderIndex>           renderIndex;
    std::unique_ptr<HdVP2SceneIndexProducer> producer;

    explicit Fixture(Binding binding)
        : Fixture(makeStage(binding))
    {
    }

    explicit Fixture(const UsdStageRefPtr& stage)
        : renderIndex(HdRenderIndex::New(&delegate, HdDriverVector()))
        , producer(new HdVP2SceneIndexProducer())
    {
        producer->Initialize(renderIndex.get(), SdfPath("/Producer"), false);
        producer->Populate(stage, SdfPath::AbsoluteRootPath(), {});
    }

    bool hasMaterial() const
    {
        return renderIndex->GetSprim(HdPrimTypeTokens->material, producer->ToIndexPath(kMaterial))
            != nullptr;
    }
};

const SdfPath kLooks("/Looks");

// What the unbound material pruning does when an exclusion is cleared depends on the path that was
// excluded. It forgets a material only when the removal notice names the material itself, so the
// tests exclude both the material and the scope above it.
//
// Excluding the path removes the material, and clearing the exclusion must bring it back.
void expectMaterialSurvivesExclusion(Binding binding, const SdfPath& excludedPath)
{
    Fixture fixture(binding);
    ASSERT_TRUE(fixture.hasMaterial());

    fixture.producer->SetExcludedPaths({ excludedPath });
    EXPECT_FALSE(fixture.hasMaterial());

    fixture.producer->SetExcludedPaths({});
    EXPECT_TRUE(fixture.hasMaterial());
}

const char* name(Binding binding)
{
    switch (binding) {
    case Binding::None: return "Unbound";
    case Binding::OnGprim: return "BoundOnGprim";
    case Binding::OnParent: return "BoundOnParent";
    case Binding::InNativeInstance: return "BoundInNativeInstance";
    }
    return "";
}

// Names the parameters of the tests in their failure messages.
void PrintTo(Binding binding, std::ostream* os) { *os << name(binding); }

class RestoredMaterial : public testing::TestWithParam<std::tuple<Binding, SdfPath>>
{
};

} // namespace

// The premise of the tests below: a material nothing binds is pruned.
TEST(HdVP2SceneIndexProducer, unboundMaterialIsPruned)
{
    Fixture fixture(Binding::None);
    EXPECT_FALSE(fixture.hasMaterial());
}

TEST_P(RestoredMaterial, isNotPruned)
{
    expectMaterialSurvivesExclusion(std::get<0>(GetParam()), std::get<1>(GetParam()));
}

INSTANTIATE_TEST_SUITE_P(
    HdVP2SceneIndexProducer,
    RestoredMaterial,
    testing::Combine(
        testing::Values(Binding::OnGprim, Binding::OnParent, Binding::InNativeInstance),
        testing::Values(kLooks, kMaterial)),
    [](const testing::TestParamInfo<RestoredMaterial::ParamType>& info) {
        return std::string(name(std::get<0>(info.param)))
            + (std::get<1>(info.param) == kMaterial ? "ExcludedItself" : "ExcludedWithScope");
    });

// Excluding the material and then the scope above it: the pruning forgot the material when it was
// excluded itself, and the scope that is cleared later is not what it was told was removed.
TEST(HdVP2SceneIndexProducer, restoredMaterialExcludedThenItsScopeIsNotPruned)
{
    Fixture fixture(Binding::OnGprim);
    ASSERT_TRUE(fixture.hasMaterial());

    fixture.producer->SetExcludedPaths({ kMaterial });
    EXPECT_FALSE(fixture.hasMaterial());

    fixture.producer->SetExcludedPaths({ kLooks });
    EXPECT_FALSE(fixture.hasMaterial());

    fixture.producer->SetExcludedPaths({});
    EXPECT_TRUE(fixture.hasMaterial());
}

// Restored in the same update as the gprim that binds it.
TEST(HdVP2SceneIndexProducer, restoredMaterialWithItsGprimIsNotPruned)
{
    Fixture fixture(Binding::OnGprim);
    ASSERT_TRUE(fixture.hasMaterial());

    fixture.producer->SetExcludedPaths({ kMaterial, SdfPath("/Geo") });
    EXPECT_FALSE(fixture.hasMaterial());

    fixture.producer->SetExcludedPaths({});
    EXPECT_TRUE(fixture.hasMaterial());
}

// A material that nothing binds must stay pruned when it is restored.
TEST(HdVP2SceneIndexProducer, restoredUnboundMaterialStaysPruned)
{
    Fixture fixture(Binding::None);

    fixture.producer->SetExcludedPaths({ kMaterial });
    fixture.producer->SetExcludedPaths({});
    EXPECT_FALSE(fixture.hasMaterial());
}

// A stage edit that removes a bound material and brings it back, as an undo does, names the
// material in its removal notice whether it was removed itself or with the scope above it.
// Deactivating and activating the prim resyncs it the same way.
void expectMaterialSurvivesStageEdit(Binding binding, const SdfPath& editedPath)
{
    UsdStageRefPtr stage = makeStage(binding);
    Fixture        fixture(stage);
    ASSERT_EQ(fixture.hasMaterial(), binding != Binding::None);

    const UsdPrim edited = stage->GetPrimAtPath(editedPath);
    edited.SetActive(false);
    fixture.producer->ApplyPendingUpdates();
    EXPECT_FALSE(fixture.hasMaterial());

    edited.SetActive(true);
    fixture.producer->ApplyPendingUpdates();
    EXPECT_EQ(fixture.hasMaterial(), binding != Binding::None);
}

class RestoredByStageEdit : public testing::TestWithParam<std::tuple<Binding, SdfPath>>
{
};

TEST_P(RestoredByStageEdit, isNotPruned)
{
    expectMaterialSurvivesStageEdit(std::get<0>(GetParam()), std::get<1>(GetParam()));
}

INSTANTIATE_TEST_SUITE_P(
    HdVP2SceneIndexProducer,
    RestoredByStageEdit,
    testing::Combine(
        testing::Values(Binding::None, Binding::OnGprim),
        testing::Values(kLooks, kMaterial)),
    [](const testing::TestParamInfo<RestoredByStageEdit::ParamType>& info) {
        return std::string(name(std::get<0>(info.param)))
            + (std::get<1>(info.param) == kMaterial ? "EditedItself" : "EditedWithScope");
    });

// Selecting a gprim highlights it alone, as with UsdImagingDelegate, even with a gprim below it.
TEST(HdVP2SceneIndexProducer, selectedGprimDoesNotSelectGprimBelowIt)
{
    const SdfPath parent("/Geo/Cube");
    const SdfPath child("/Geo/Cube/Child");

    UsdStageRefPtr stage = makeStage(Binding::None);
    UsdGeomCube::Define(stage, child);

    Fixture fixture(stage);
    ASSERT_TRUE(fixture.renderIndex->HasRprim(fixture.producer->ToIndexPath(parent)));
    ASSERT_TRUE(fixture.renderIndex->HasRprim(fixture.producer->ToIndexPath(child)));

    HdSelectionSharedPtr selection = std::make_shared<HdSelection>();
    fixture.producer->PopulateSelection(parent, -1, selection);

    const SdfPathVector selected
        = selection->GetSelectedPrimPaths(HdSelection::HighlightModeSelect);
    EXPECT_EQ(selected, SdfPathVector({ fixture.producer->ToIndexPath(parent) }));

    fixture.producer->ClearSelection();
}

// -----------------------------------------------------------------------------
// Render pass: SetRenderPassCollections gives each of the two filters of the
// producer its part of the pass, one ahead of instancing and one after it.
// -----------------------------------------------------------------------------

namespace {

const SdfPath kCube("/Geo/Cube");

const SdfPath kInstances[] = { SdfPath("/Inst_1"), SdfPath("/Inst_2"), SdfPath("/Inst_3") };

// A pass that filters nothing: the visibility collections of a render pass
// include everything unless told otherwise.
HdVP2RenderPassCollections renderPass()
{
    HdVP2RenderPassCollections collections;
    collections.active = true;
    collections.renderVisibility = SdfPathExpression::Everything();
    collections.cameraVisibility = SdfPathExpression::Everything();
    return collections;
}

HdVP2RenderPassCollections pruning(const std::string& expression)
{
    HdVP2RenderPassCollections collections = renderPass();
    collections.prune = SdfPathExpression(expression);
    return collections;
}

HdVP2RenderPassCollections showing(const std::string& expression)
{
    HdVP2RenderPassCollections collections = renderPass();
    collections.renderVisibility = SdfPathExpression(expression);
    return collections;
}

HdVP2RenderPassCollections matte(const std::string& expression)
{
    HdVP2RenderPassCollections collections = renderPass();
    collections.matte = SdfPathExpression(expression);
    return collections;
}

// Three native instances of a cube.
UsdStageRefPtr makeInstancesStage()
{
    UsdStageRefPtr stage = UsdStage::CreateInMemory();
    stage->CreateClassPrim(SdfPath("/Prototype"));
    UsdGeomCube::Define(stage, SdfPath("/Prototype/Cube"));
    for (const SdfPath& path : kInstances) {
        UsdPrim instance = stage->DefinePrim(path, TfToken("Xform"));
        instance.GetReferences().AddInternalReference(SdfPath("/Prototype"));
        instance.SetInstanceable(true);
    }
    return stage;
}

// The prim the render index is given for a prim of the stage.
HdSceneIndexPrim terminalPrim(Fixture& fixture, const SdfPath& usdPath)
{
    return fixture.renderIndex->GetTerminalSceneIndex()->GetPrim(
        fixture.producer->ToIndexPath(usdPath));
}

bool hasRprim(Fixture& fixture, const SdfPath& usdPath)
{
    return fixture.renderIndex->HasRprim(fixture.producer->ToIndexPath(usdPath));
}

bool isVisible(Fixture& fixture, const SdfPath& usdPath)
{
    HdVisibilitySchema schema
        = HdVisibilitySchema::GetFromParent(terminalPrim(fixture, usdPath).dataSource);
    const HdBoolDataSourceHandle visibility = schema ? schema.GetVisibility() : nullptr;
    return !visibility || visibility->GetTypedValue(0.0f);
}

bool bindsMaterial(Fixture& fixture, const SdfPath& usdPath)
{
    HdMaterialBindingsSchema bindings
        = HdMaterialBindingsSchema::GetFromParent(terminalPrim(fixture, usdPath).dataSource);
    if (!bindings) {
        return false;
    }
    HdMaterialBindingSchema      binding = bindings.GetMaterialBinding();
    const HdPathDataSourceHandle path = binding ? binding.GetPath() : nullptr;
    return path && !path->GetTypedValue(0.0f).IsEmpty();
}

// The constant displayColor of a prim, or black when it has none.
GfVec3f displayColor(Fixture& fixture, const SdfPath& usdPath)
{
    HdPrimvarsSchema primvars
        = HdPrimvarsSchema::GetFromParent(terminalPrim(fixture, usdPath).dataSource);
    HdPrimvarSchema primvar
        = primvars ? primvars.GetPrimvar(HdTokens->displayColor) : HdPrimvarSchema(nullptr);
    const HdSampledDataSourceHandle value = primvar ? primvar.GetPrimvarValue() : nullptr;
    const VtValue                   colors = value ? value->GetValue(0.0f) : VtValue();
    if (colors.IsHolding<VtArray<GfVec3f>>()
        && colors.UncheckedGet<VtArray<GfVec3f>>().size() == 1) {
        return colors.UncheckedGet<VtArray<GfVec3f>>()[0];
    }
    return GfVec3f(0.0f);
}

// How many instances the rprim that is instanced is drawn for.
size_t instanceCount(Fixture& fixture)
{
    HdSceneIndexBaseRefPtr terminal = fixture.renderIndex->GetTerminalSceneIndex();
    for (const SdfPath& id : fixture.renderIndex->GetRprimIds()) {
        HdInstancedBySchema instancedBy
            = HdInstancedBySchema::GetFromParent(terminal->GetPrim(id).dataSource);
        const HdPathArrayDataSourceHandle pathsSource
            = instancedBy ? instancedBy.GetPaths() : nullptr;
        const VtArray<SdfPath> paths
            = pathsSource ? pathsSource->GetTypedValue(0.0f) : VtArray<SdfPath>();
        if (paths.empty()) {
            continue;
        }
        HdInstancerTopologySchema topology
            = HdInstancerTopologySchema::GetFromParent(terminal->GetPrim(paths[0]).dataSource);
        return topology ? topology.ComputeInstanceIndicesForProto(id).size() : 0;
    }
    return 0;
}

// The numbers, among the instances that are drawn, of those that selecting a
// prim of the stage highlights.
std::vector<int> selectedInstances(Fixture& fixture, const SdfPath& usdPath)
{
    HdSelectionSharedPtr selection = std::make_shared<HdSelection>();
    fixture.producer->PopulateSelection(usdPath, -1, selection);

    std::vector<int> selected;
    for (const SdfPath& path : selection->GetSelectedPrimPaths(HdSelection::HighlightModeSelect)) {
        const HdSelection::PrimSelectionState* const state
            = selection->GetPrimSelectionState(HdSelection::HighlightModeSelect, path);
        if (!state) {
            continue;
        }
        for (const VtIntArray& ids : state->instanceIndices) {
            selected.insert(selected.end(), ids.begin(), ids.end());
        }
    }

    fixture.producer->ClearSelection();
    return selected;
}

} // namespace

TEST(HdVP2SceneIndexProducer, renderPassThatFiltersNothing)
{
    Fixture fixture(Binding::OnGprim);

    fixture.producer->SetRenderPassCollections(renderPass());
    EXPECT_TRUE(hasRprim(fixture, kCube));
    EXPECT_TRUE(isVisible(fixture, kCube));
    EXPECT_TRUE(bindsMaterial(fixture, kCube));
    EXPECT_TRUE(fixture.hasMaterial());
}

// What is pruned is removed, and comes back when the pass is no longer active.
TEST(HdVP2SceneIndexProducer, renderPassPruneRemovesAndRestoresGprim)
{
    Fixture fixture(Binding::OnGprim);
    ASSERT_TRUE(hasRprim(fixture, kCube));

    fixture.producer->SetRenderPassCollections(pruning("/Geo"));
    EXPECT_FALSE(hasRprim(fixture, kCube));

    fixture.producer->SetRenderPassCollections({});
    EXPECT_TRUE(hasRprim(fixture, kCube));
    EXPECT_TRUE(isVisible(fixture, kCube));
}

// As for exclusions: a material that a pass pruned, itself or with its scope, is not left
// pruned by the unbound material pruning when the pass is no longer active.
TEST_P(RestoredMaterial, isNotPrunedAfterRenderPass)
{
    Fixture fixture(std::get<0>(GetParam()));
    ASSERT_TRUE(fixture.hasMaterial());

    fixture.producer->SetRenderPassCollections(pruning(std::get<1>(GetParam()).GetString()));
    EXPECT_FALSE(fixture.hasMaterial());

    fixture.producer->SetRenderPassCollections({});
    EXPECT_TRUE(fixture.hasMaterial());
}

// The same when what was pruned is the only prim that binds the material.
TEST(HdVP2SceneIndexProducer, renderPassRestoredGprimKeepsItsMaterial)
{
    const std::pair<Binding, const char*> cases[] = { { Binding::OnGprim, "/Geo/Cube" },
                                                      { Binding::OnParent, "/Geo" },
                                                      { Binding::InNativeInstance, "/Instance" } };
    for (const auto& entry : cases) {
        SCOPED_TRACE(name(entry.first));
        Fixture fixture(entry.first);
        ASSERT_TRUE(fixture.hasMaterial());

        fixture.producer->SetRenderPassCollections(pruning(entry.second));
        fixture.producer->SetRenderPassCollections({});
        EXPECT_TRUE(fixture.hasMaterial());
    }
}

// Going from a pass straight to another applies the second one only.
TEST(HdVP2SceneIndexProducer, renderPassSwitchingCollections)
{
    const SdfPath other("/Other/Cube");

    UsdStageRefPtr stage = makeStage(Binding::OnGprim);
    UsdGeomXform::Define(stage, SdfPath("/Other"));
    UsdGeomCube::Define(stage, other);

    Fixture fixture(stage);
    ASSERT_TRUE(hasRprim(fixture, kCube));
    ASSERT_TRUE(hasRprim(fixture, other));

    fixture.producer->SetRenderPassCollections(pruning("/Geo"));
    EXPECT_FALSE(hasRprim(fixture, kCube));
    EXPECT_TRUE(hasRprim(fixture, other));

    fixture.producer->SetRenderPassCollections(pruning("/Other"));
    EXPECT_TRUE(hasRprim(fixture, kCube));
    EXPECT_FALSE(hasRprim(fixture, other));
    EXPECT_TRUE(fixture.hasMaterial());

    fixture.producer->SetRenderPassCollections(showing("/Other//"));
    EXPECT_TRUE(hasRprim(fixture, kCube));
    EXPECT_FALSE(isVisible(fixture, kCube));
    EXPECT_TRUE(hasRprim(fixture, other));
    EXPECT_TRUE(isVisible(fixture, other));

    fixture.producer->SetRenderPassCollections({});
    EXPECT_TRUE(isVisible(fixture, kCube));
    EXPECT_TRUE(isVisible(fixture, other));
}

// A gprim that is not in a visibility collection is hidden, not removed.
TEST(HdVP2SceneIndexProducer, renderPassHiddenGprimIsKeptInvisible)
{
    Fixture fixture(Binding::OnGprim);
    ASSERT_TRUE(isVisible(fixture, kCube));

    fixture.producer->SetRenderPassCollections(showing("/Looks//"));
    EXPECT_TRUE(hasRprim(fixture, kCube));
    EXPECT_FALSE(isVisible(fixture, kCube));
    // Hidden, it still binds its material.
    EXPECT_TRUE(fixture.hasMaterial());

    HdVP2RenderPassCollections camera = renderPass();
    camera.cameraVisibility = SdfPathExpression("/Looks//");
    fixture.producer->SetRenderPassCollections(camera);
    EXPECT_TRUE(hasRprim(fixture, kCube));
    EXPECT_FALSE(isVisible(fixture, kCube));

    fixture.producer->SetRenderPassCollections({});
    EXPECT_TRUE(isVisible(fixture, kCube));
}

// Native instances share an rprim, so the ones that are not visible are removed ahead of
// instancing: the rprim is drawn for the others only.
TEST(HdVP2SceneIndexProducer, renderPassHiddenNativeInstanceIsRemoved)
{
    Fixture fixture(makeInstancesStage());
    ASSERT_EQ(instanceCount(fixture), 3u);

    fixture.producer->SetRenderPassCollections(showing("// - /Inst_1//"));
    EXPECT_EQ(instanceCount(fixture), 2u);

    fixture.producer->SetRenderPassCollections(pruning("/Inst_2"));
    EXPECT_EQ(instanceCount(fixture), 2u);

    HdVP2RenderPassCollections camera = renderPass();
    camera.cameraVisibility = SdfPathExpression("/Inst_3//");
    fixture.producer->SetRenderPassCollections(camera);
    EXPECT_EQ(instanceCount(fixture), 1u);

    fixture.producer->SetRenderPassCollections(renderPass());
    EXPECT_EQ(instanceCount(fixture), 3u);

    fixture.producer->SetRenderPassCollections({});
    EXPECT_EQ(instanceCount(fixture), 3u);
}

// An instance is filtered by its own path: the paths of what is inside it do not count.
TEST(HdVP2SceneIndexProducer, renderPassInstanceIsFilteredByItsOwnPath)
{
    Fixture fixture(makeInstancesStage());
    ASSERT_EQ(instanceCount(fixture), 3u);

    // What is inside the instance is in the collection, the instance is not.
    fixture.producer->SetRenderPassCollections(showing("/Inst_1// + /Inst_2/Cube"));
    EXPECT_EQ(instanceCount(fixture), 1u);

    // The instance is in the collection, what is inside it is not.
    fixture.producer->SetRenderPassCollections(showing("// - /Inst_2/Cube"));
    EXPECT_EQ(instanceCount(fixture), 3u);

    fixture.producer->SetRenderPassCollections(pruning("/Inst_2/Cube"));
    EXPECT_EQ(instanceCount(fixture), 3u);
}

// The instance that is highlighted is the one that is selected, whichever of the instances
// before it a pass removes: they change its number among the instances that are drawn.
TEST(HdVP2SceneIndexProducer, renderPassSelectedInstanceAfterEarlierOneIsHidden)
{
    Fixture fixture(makeInstancesStage());
    EXPECT_EQ(selectedInstances(fixture, kInstances[0]), std::vector<int>({ 0 }));
    EXPECT_EQ(selectedInstances(fixture, kInstances[1]), std::vector<int>({ 1 }));
    EXPECT_EQ(selectedInstances(fixture, kInstances[2]), std::vector<int>({ 2 }));

    fixture.producer->SetRenderPassCollections(showing("// - /Inst_1//"));
    EXPECT_EQ(selectedInstances(fixture, kInstances[0]), std::vector<int>());
    EXPECT_EQ(selectedInstances(fixture, kInstances[1]), std::vector<int>({ 0 }));
    EXPECT_EQ(selectedInstances(fixture, kInstances[2]), std::vector<int>({ 1 }));

    fixture.producer->SetRenderPassCollections(pruning("/Inst_2"));
    EXPECT_EQ(selectedInstances(fixture, kInstances[0]), std::vector<int>({ 0 }));
    EXPECT_EQ(selectedInstances(fixture, kInstances[1]), std::vector<int>());
    EXPECT_EQ(selectedInstances(fixture, kInstances[2]), std::vector<int>({ 1 }));

    fixture.producer->SetRenderPassCollections({});
    EXPECT_EQ(selectedInstances(fixture, kInstances[0]), std::vector<int>({ 0 }));
    EXPECT_EQ(selectedInstances(fixture, kInstances[1]), std::vector<int>({ 1 }));
    EXPECT_EQ(selectedInstances(fixture, kInstances[2]), std::vector<int>({ 2 }));
}

// Matte is applied after instancing, where the gprims are what is drawn: the gprim loses its
// material and gets the matte colour, and gets its material back afterwards.
TEST(HdVP2SceneIndexProducer, renderPassMatteReplacesMaterialByColor)
{
    const SdfPath other("/Other/Cube");

    UsdStageRefPtr stage = makeStage(Binding::OnGprim);
    UsdGeomXform::Define(stage, SdfPath("/Other"));
    UsdGeomCube::Define(stage, other);
    UsdShadeMaterialBindingAPI::Apply(stage->GetPrimAtPath(other))
        .Bind(UsdShadeMaterial(stage->GetPrimAtPath(kMaterial)));

    Fixture fixture(stage);
    ASSERT_TRUE(bindsMaterial(fixture, kCube));
    ASSERT_TRUE(bindsMaterial(fixture, other));

    fixture.producer->SetRenderPassCollections(matte("/Geo//"));
    EXPECT_TRUE(hasRprim(fixture, kCube));
    EXPECT_TRUE(isVisible(fixture, kCube));
    EXPECT_FALSE(bindsMaterial(fixture, kCube));
    EXPECT_EQ(displayColor(fixture, kCube), GfVec3f(0.0f, 1.0f, 0.0f));
    // The other gprim is not matte, and still binds the material.
    EXPECT_TRUE(bindsMaterial(fixture, other));
    EXPECT_TRUE(fixture.hasMaterial());

    // Both of the gprims that bind the material are matte.
    fixture.producer->SetRenderPassCollections(matte("/Geo// + /Other//"));
    EXPECT_FALSE(bindsMaterial(fixture, kCube));
    EXPECT_FALSE(bindsMaterial(fixture, other));

    fixture.producer->SetRenderPassCollections({});
    EXPECT_TRUE(bindsMaterial(fixture, kCube));
    EXPECT_TRUE(bindsMaterial(fixture, other));
    EXPECT_NE(displayColor(fixture, kCube), GfVec3f(0.0f, 1.0f, 0.0f));
    EXPECT_TRUE(fixture.hasMaterial());
}
