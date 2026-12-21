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
#include <pxr/imaging/hd/renderIndex.h>
#include <pxr/imaging/hd/selection.h>
#include <pxr/imaging/hd/tokens.h>
#include <pxr/imaging/hd/unitTestNullRenderDelegate.h>
#include <pxr/imaging/hdx/pickTask.h>
#include <pxr/usd/sdf/path.h>
#include <pxr/usd/usd/stage.h>
#include <pxr/usd/usdGeom/cube.h>
#include <pxr/usd/usdGeom/pointInstancer.h>
#include <pxr/usd/usdGeom/scope.h>
#include <pxr/usd/usdGeom/xform.h>
#include <pxr/usd/usdShade/material.h>
#include <pxr/usd/usdShade/materialBindingAPI.h>
#include <pxr/usd/usdShade/shader.h>

#include <gtest/gtest.h>

#include <algorithm>
#include <cstdint>
#include <memory>
#include <ostream>
#include <set>
#include <string>
#include <tuple>
#include <vector>

PXR_NAMESPACE_OPEN_SCOPE

// The producer profiles with this category. The render delegate that defines it is not part of
// this test, so it is defined here.
const int HdVP2RenderDelegate::sProfilerCategory = 0;

PXR_NAMESPACE_CLOSE_SCOPE

PXR_NAMESPACE_USING_DIRECTIVE

namespace {

const SdfPath kMaterial("/Looks/Red");
const SdfPath kProducerId("/Producer");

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
        producer->Initialize(renderIndex.get(), kProducerId, false);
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

// Authors a native instance of prototype at path.
void addNativeInstance(const UsdStageRefPtr& stage, const SdfPath& path, const SdfPath& prototype)
{
    UsdPrim instance = stage->DefinePrim(path, TfToken("Xform"));
    instance.GetReferences().AddInternalReference(prototype);
    instance.SetInstanceable(true);
}

// Authors a point instancer at path drawing count copies of a cube, with the given ids hidden.
void addPointInstancer(
    const UsdStageRefPtr&       stage,
    const SdfPath&              path,
    int                         count,
    const std::vector<int64_t>& invisibleIds)
{
    const SdfPath prototype = path.AppendPath(SdfPath("Protos/Proto"));
    UsdGeomXform::Define(stage, prototype.GetParentPath());
    UsdGeomXform::Define(stage, prototype);
    UsdGeomCube::Define(stage, prototype.AppendChild(TfToken("Cube")));

    UsdGeomPointInstancer instancer = UsdGeomPointInstancer::Define(stage, path);
    instancer.CreatePrototypesRel().AddTarget(prototype);
    instancer.CreateProtoIndicesAttr().Set(VtIntArray(count, 0));
    VtVec3fArray positions(count);
    for (int i = 0; i < count; ++i) {
        positions[i] = GfVec3f(static_cast<float>(i), 0.0f, 0.0f);
    }
    instancer.CreatePositionsAttr().Set(positions);
    instancer.CreateInvisibleIdsAttr().Set(VtInt64Array(invisibleIds.begin(), invisibleIds.end()));
}

// Nested native instancing and point instancing:
// - /Outers/O0..O2 are native instances of /Outer, which holds a cube, a native instance of
//   /Inner (two nesting levels) and a point instancer.
// - /Trees is a point instancer with one hidden instance, so its mask matters.
UsdStageRefPtr makeInstancingStage()
{
    UsdStageRefPtr stage = UsdStage::CreateInMemory();

    stage->CreateClassPrim(SdfPath("/Inner"));
    UsdGeomCube::Define(stage, SdfPath("/Inner/Cube"));

    stage->CreateClassPrim(SdfPath("/Outer"));
    UsdGeomCube::Define(stage, SdfPath("/Outer/Body"));
    addNativeInstance(stage, SdfPath("/Outer/Nested"), SdfPath("/Inner"));
    addPointInstancer(stage, SdfPath("/Outer/Scatter"), 2, {});

    UsdGeomXform::Define(stage, SdfPath("/Outers"));
    for (int i = 0; i < 3; ++i) {
        addNativeInstance(stage, SdfPath("/Outers/O" + std::to_string(i)), SdfPath("/Outer"));
    }

    addPointInstancer(stage, SdfPath("/Trees"), 4, { 2 });
    return stage;
}

// How many instances Hydra draws the rprim with: the product, over the instancers above it, of
// the instances each draws the level below with. 1 for an rprim that is not instanced.
size_t drawnInstanceCount(const HdSceneIndexBaseRefPtr& sceneIndex, const SdfPath& rprim)
{
    size_t  count = 1;
    SdfPath path = rprim;
    for (int depth = 0; depth < 16; ++depth) {
        const HdPathArrayDataSourceHandle instancedBy
            = HdInstancedBySchema::GetFromParent(sceneIndex->GetPrim(path).dataSource).GetPaths();
        const VtArray<SdfPath> instancers
            = instancedBy ? instancedBy->GetTypedValue(0.0f) : VtArray<SdfPath>();
        if (instancers.empty()) {
            break;
        }
        const SdfPath             instancer = instancers.AsConst()[0];
        HdInstancerTopologySchema topology
            = HdInstancerTopologySchema::GetFromParent(sceneIndex->GetPrim(instancer).dataSource);
        count *= topology.ComputeInstanceIndicesForProto(path).size();
        path = instancer;
    }
    return count;
}

struct ScenePath
{
    SdfPath            path;
    HdInstancerContext instancerContext;
};

// What HdxPrimOriginInfo resolves for one instance of an rprim: the answer the producer must
// match.
ScenePath hdxScenePath(const Fixture& fixture, const SdfPath& rprim, int instanceIndex)
{
    HdxPickHit hit {};
    hit.objectId = rprim;
    hit.instanceIndex = instanceIndex;
    const HdxPrimOriginInfo info
        = HdxPrimOriginInfo::FromPickHit(fixture.renderIndex->GetTerminalSceneIndex(), hit);

    SdfPath path = info.GetFullPath();
    if (path.IsEmpty()) {
        // Without a primOrigin, the producer answers with the rprim's path in its chain.
        path = rprim.ReplacePrefix(kProducerId, SdfPath::AbsoluteRootPath());
    }
    return { path, info.ComputeInstancerContext() };
}

// What the producer resolved for all instances of all its rprims.
struct Resolved
{
    std::set<SdfPath> paths;
    std::set<SdfPath> instancers; //!< From the instancer contexts.
};

// Checks the producer against HdxPrimOriginInfo for every instance of every rprim, both one at a
// time (with the instancer context) and in one batch.
Resolved expectScenePathsMatchHdx(const Fixture& fixture)
{
    const HdSceneIndexBaseRefPtr terminal = fixture.renderIndex->GetTerminalSceneIndex();

    Resolved resolved;
    for (const SdfPath& rprim : fixture.renderIndex->GetRprimIds()) {
        if (!rprim.HasPrefix(kProducerId)) {
            continue;
        }
        SCOPED_TRACE(rprim.GetString());

        std::vector<int> instanceIndexes;
        SdfPathVector    expectedPaths;
        const int        count = static_cast<int>(drawnInstanceCount(terminal, rprim));
        for (int i = 0; i < count; ++i) {
            const ScenePath    expected = hdxScenePath(fixture, rprim, i);
            HdInstancerContext instancerContext;
            EXPECT_EQ(
                fixture.producer->GetScenePrimPath(rprim, i, &instancerContext), expected.path)
                << "instance " << i;
            EXPECT_EQ(instancerContext, expected.instancerContext) << "instance " << i;

            instanceIndexes.push_back(i);
            expectedPaths.push_back(expected.path);
            resolved.paths.insert(expected.path);
            for (const auto& entry : expected.instancerContext) {
                resolved.instancers.insert(entry.first);
            }
        }

        // In one batch, in reverse order, since callers read the result by position.
        std::reverse(instanceIndexes.begin(), instanceIndexes.end());
        std::reverse(expectedPaths.begin(), expectedPaths.end());
        EXPECT_EQ(fixture.producer->GetScenePrimPaths(rprim, instanceIndexes), expectedPaths);
    }
    return resolved;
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

// GetScenePrimPath(s) must give the same answers as HdxPrimOriginInfo (FromPickHit, GetFullPath,
// ComputeInstancerContext), with path caching off, on, and re-enabled after a stage edit. This
// catches a USD upgrade that changes HdxPrimOriginInfo's results.
TEST(HdVP2SceneIndexProducer, scenePrimPathsMatchHdxPrimOriginInfo)
{
    UsdStageRefPtr stage = makeInstancingStage();
    Fixture        fixture(stage);

    // Guards against both sides agreeing on wrong or empty answers.
    const auto expectResolves = [](const Resolved& resolved, int outerInstances) {
        for (int i = 0; i < outerInstances; ++i) {
            const SdfPath outer("/Outers/O" + std::to_string(i));
            EXPECT_EQ(resolved.paths.count(outer.AppendPath(SdfPath("Body"))), 1u) << outer;
            EXPECT_EQ(resolved.paths.count(outer.AppendPath(SdfPath("Nested/Cube"))), 1u) << outer;
            EXPECT_EQ(
                resolved.paths.count(outer.AppendPath(SdfPath("Scatter/Protos/Proto/Cube"))), 1u)
                << outer;
            EXPECT_EQ(resolved.instancers.count(outer.AppendChild(TfToken("Scatter"))), 1u)
                << outer;
        }
        EXPECT_EQ(resolved.paths.count(SdfPath("/Trees/Protos/Proto/Cube")), 1u);
        EXPECT_EQ(resolved.instancers.count(SdfPath("/Trees")), 1u);
    };

    {
        SCOPED_TRACE("caching off");
        expectResolves(expectScenePathsMatchHdx(fixture), 3);
    }

    fixture.producer->SetPathCachingEnabled(true);
    {
        SCOPED_TRACE("caching on, filling the cache");
        expectScenePathsMatchHdx(fixture);
    }
    {
        SCOPED_TRACE("caching on, reading the cache");
        expectResolves(expectScenePathsMatchHdx(fixture), 3);
    }

    // Add an outer instance and show every tree. A cache kept from before the edit would miss
    // O3 and use the old instance counts.
    addNativeInstance(stage, SdfPath("/Outers/O3"), SdfPath("/Outer"));
    UsdGeomPointInstancer(stage->GetPrimAtPath(SdfPath("/Trees")))
        .GetInvisibleIdsAttr()
        .Set(VtInt64Array());
    fixture.producer->ApplyPendingUpdates();

    fixture.producer->SetPathCachingEnabled(true);
    {
        SCOPED_TRACE("caching re-enabled after a stage edit");
        expectResolves(expectScenePathsMatchHdx(fixture), 4);
    }
    {
        SCOPED_TRACE("caching re-enabled after a stage edit, reading the cache");
        expectScenePathsMatchHdx(fixture);
    }

    fixture.producer->SetPathCachingEnabled(false);
    {
        SCOPED_TRACE("caching off after a stage edit");
        expectResolves(expectScenePathsMatchHdx(fixture), 4);
    }
}
