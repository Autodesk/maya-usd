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
#include <pxr/imaging/hd/renderIndex.h>
#include <pxr/imaging/hd/selection.h>
#include <pxr/imaging/hd/tokens.h>
#include <pxr/imaging/hd/unitTestNullRenderDelegate.h>
#include <pxr/usd/sdf/path.h>
#include <pxr/usd/usd/stage.h>
#include <pxr/usd/usdGeom/cube.h>
#include <pxr/usd/usdGeom/imageable.h>
#include <pxr/usd/usdGeom/scope.h>
#include <pxr/usd/usdGeom/xform.h>
#include <pxr/usd/usdShade/material.h>
#include <pxr/usd/usdShade/materialBindingAPI.h>
#include <pxr/usd/usdShade/shader.h>

#include <gtest/gtest.h>

#include <map>
#include <memory>
#include <ostream>
#include <set>
#include <string>
#include <tuple>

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

// Instances of one prototype with two cubes and a nested instance (two nesting
// levels). Instance 2 is invisible, so the instancer's mask hides it.
const int kInstanceCount = 4;

SdfPath instancePath(int i) { return SdfPath("/Instance_" + std::to_string(i)); }

UsdStageRefPtr makeInstancedStage()
{
    UsdStageRefPtr stage = UsdStage::CreateInMemory();

    stage->CreateClassPrim(SdfPath("/Inner"));
    UsdGeomCube::Define(stage, SdfPath("/Inner/Cube"));

    stage->CreateClassPrim(SdfPath("/Prototype"));
    UsdGeomCube::Define(stage, SdfPath("/Prototype/A"));
    UsdGeomCube::Define(stage, SdfPath("/Prototype/B"));
    for (const char* name : { "/Prototype/Nested_0", "/Prototype/Nested_1" }) {
        UsdPrim nested = stage->DefinePrim(SdfPath(name), TfToken("Xform"));
        nested.GetReferences().AddInternalReference(SdfPath("/Inner"));
        nested.SetInstanceable(true);
    }

    for (int i = 0; i < kInstanceCount; ++i) {
        UsdPrim instance = stage->DefinePrim(instancePath(i), TfToken("Xform"));
        instance.GetReferences().AddInternalReference(SdfPath("/Prototype"));
        instance.SetInstanceable(true);
    }
    UsdGeomImageable(stage->GetPrimAtPath(instancePath(2))).MakeInvisible();

    return stage;
}

// Per rprim: whether it is fully selected, and which instance ids are.
using Highlight = std::map<SdfPath, std::pair<bool, std::set<int>>>;

void addHighlight(const HdSelectionSharedPtr& selection, Highlight* highlight)
{
    for (const SdfPath& path : selection->GetSelectedPrimPaths(HdSelection::HighlightModeSelect)) {
        const HdSelection::PrimSelectionState* const state
            = selection->GetPrimSelectionState(HdSelection::HighlightModeSelect, path);
        auto& entry = (*highlight)[path];
        entry.first = entry.first || state->fullySelected;
        for (const VtIntArray& ids : state->instanceIndices) {
            entry.second.insert(ids.begin(), ids.end());
        }
    }
}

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

// Instances selected together in one pass reuse the first one's selection.
// Each must highlight the same as when selected alone.
TEST(HdVP2SceneIndexProducer, instancesOfOnePrototypeSelectTheirOwnInstances)
{
    Fixture fixture(makeInstancedStage());

    Highlight alone;
    for (int i = 0; i < kInstanceCount; ++i) {
        const auto selection = std::make_shared<HdSelection>();
        fixture.producer->ClearSelection();
        fixture.producer->PopulateSelection(instancePath(i), -1, selection);
        addHighlight(selection, &alone);
    }
    // A, B and the inner cube.
    ASSERT_EQ(alone.size(), 3u);

    for (const int first : { 0, 2 }) {
        const auto selection = std::make_shared<HdSelection>();
        fixture.producer->ClearSelection();
        for (int i = first; i < first + kInstanceCount; ++i) {
            fixture.producer->PopulateSelection(instancePath(i % kInstanceCount), -1, selection);
        }

        Highlight together;
        addHighlight(selection, &together);
        EXPECT_EQ(together, alone) << "starting with " << instancePath(first);
    }
}
