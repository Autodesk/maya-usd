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
#include <mayaUsd/render/vp2RenderDelegate/renderPassResolver.h>
#include <mayaUsd/render/vp2RenderDelegate/sceneIndex/renderPassSceneIndex.h>

#include <pxr/base/gf/vec3f.h>
#include <pxr/base/vt/array.h>
#include <pxr/base/vt/dictionary.h>
#include <pxr/imaging/hd/instancedBySchema.h>
#include <pxr/imaging/hd/instancerTopologySchema.h>
#include <pxr/imaging/hd/materialBindingsSchema.h>
#include <pxr/imaging/hd/overlayContainerDataSource.h>
#include <pxr/imaging/hd/primvarsSchema.h>
#include <pxr/imaging/hd/retainedDataSource.h>
#include <pxr/imaging/hd/retainedSceneIndex.h>
#include <pxr/imaging/hd/sceneIndexObserver.h>
#include <pxr/imaging/hd/tokens.h>
#include <pxr/imaging/hd/visibilitySchema.h>
#include <pxr/usd/sdf/layer.h>
#include <pxr/usd/sdf/path.h>
#include <pxr/usd/sdf/pathExpression.h>
#include <pxr/usd/usd/collectionAPI.h>
#include <pxr/usd/usd/stage.h>
#include <pxr/usd/usdGeom/scope.h>
#include <pxr/usd/usdRender/pass.h>
#include <pxr/usd/usdRender/settings.h>
#include <pxr/usdImaging/usdImaging/usdPrimInfoSchema.h>

#include <gtest/gtest.h>

#include <algorithm>
#include <set>

PXR_NAMESPACE_USING_DIRECTIVE

namespace {

const SdfPath kWorld("/World");
const SdfPath kGroupA("/World/A");
const SdfPath kGroupB("/World/B");
const SdfPath kGroupC("/World/C");
const SdfPath kMeshA("/World/A/Mesh");
const SdfPath kMeshB("/World/B/Mesh");
const SdfPath kMeshC("/World/C/Mesh");
const SdfPath kMaterial("/World/Looks/Red");
const SdfPath kPass("/Render/Pass");
const SdfPath kPrefix("/Proxy_shape_0x1234");

const TfToken kPrune("prune");
const TfToken kRenderVisibility("renderVisibility");
const TfToken kCameraVisibility("cameraVisibility");
const TfToken kMatte("matte");

// Records the notices the filter sends.
class Recorder : public HdSceneIndexObserver
{
public:
    void PrimsAdded(const HdSceneIndexBase&, const AddedPrimEntries& entries) override
    {
        for (const AddedPrimEntry& entry : entries) {
            added.insert(entry.primPath);
        }
    }
    void PrimsRemoved(const HdSceneIndexBase&, const RemovedPrimEntries& entries) override
    {
        for (const RemovedPrimEntry& entry : entries) {
            removed.insert(entry.primPath);
        }
    }
    void PrimsDirtied(const HdSceneIndexBase&, const DirtiedPrimEntries& entries) override
    {
        for (const DirtiedPrimEntry& entry : entries) {
            dirtied[entry.primPath].insert(entry.dirtyLocators);
        }
    }
    void PrimsRenamed(const HdSceneIndexBase&, const RenamedPrimEntries&) override { }

    void Clear()
    {
        added.clear();
        removed.clear();
        dirtied.clear();
    }

    bool Dirtied(const SdfPath& path, const HdDataSourceLocator& locator) const
    {
        const auto it = dirtied.find(path);
        return it != dirtied.end() && it->second.Intersects(locator);
    }

    std::set<SdfPath>                         added;
    std::set<SdfPath>                         removed;
    std::map<SdfPath, HdDataSourceLocatorSet> dirtied;
};

HdContainerDataSourceHandle meshDataSource(bool instanced = false)
{
    HdContainerDataSourceHandle bindings = HdRetainedContainerDataSource::New(
        HdMaterialBindingsSchemaTokens->allPurpose,
        HdMaterialBindingSchema::Builder()
            .SetPath(HdRetainedTypedSampledDataSource<SdfPath>::New(kMaterial))
            .Build());

    HdContainerDataSourceHandle primvars = HdRetainedContainerDataSource::New(
        HdTokens->displayColor,
        HdPrimvarSchema::Builder()
            .SetPrimvarValue(HdRetainedTypedSampledDataSource<VtArray<GfVec3f>>::New(
                VtArray<GfVec3f> { GfVec3f(1.0f, 0.0f, 0.0f) }))
            .SetInterpolation(
                HdPrimvarSchema::BuildInterpolationDataSource(HdPrimvarSchemaTokens->constant))
            .Build());

    if (!instanced) {
        return HdRetainedContainerDataSource::New(
            HdMaterialBindingsSchema::GetSchemaToken(),
            bindings,
            HdPrimvarsSchema::GetSchemaToken(),
            primvars);
    }
    return HdRetainedContainerDataSource::New(
        HdMaterialBindingsSchema::GetSchemaToken(),
        bindings,
        HdPrimvarsSchema::GetSchemaToken(),
        primvars,
        HdInstancedBySchema::GetSchemaToken(),
        HdInstancedBySchema::Builder()
            .SetPaths(HdRetainedTypedSampledDataSource<VtArray<SdfPath>>::New(
                VtArray<SdfPath> { SdfPath("/World/Instancer") }))
            .Build());
}

HdContainerDataSourceHandle emptyDataSource() { return HdRetainedContainerDataSource::New(); }

// /World/{A,B,C}/Mesh, the scene the collections are applied to, under a prefix
// as the prims of a UsdImagingDelegate are.
HdRetainedSceneIndexRefPtr makeScene(const SdfPath& prefix = SdfPath::AbsoluteRootPath())
{
    auto at = [&](const SdfPath& path) {
        return path.ReplacePrefix(SdfPath::AbsoluteRootPath(), prefix);
    };

    HdRetainedSceneIndexRefPtr scene = HdRetainedSceneIndex::New();
    scene->AddPrims({ { at(kWorld), TfToken(), emptyDataSource() },
                      { at(kGroupA), TfToken(), emptyDataSource() },
                      { at(kGroupB), TfToken(), emptyDataSource() },
                      { at(kGroupC), TfToken(), emptyDataSource() },
                      { at(kMeshA), HdPrimTypeTokens->mesh, meshDataSource() },
                      { at(kMeshB), HdPrimTypeTokens->mesh, meshDataSource() },
                      { at(kMeshC), HdPrimTypeTokens->mesh, meshDataSource() } });
    return scene;
}

bool isVisible(const HdSceneIndexBaseRefPtr& scene, const SdfPath& path)
{
    const HdSceneIndexPrim prim = scene->GetPrim(path);
    if (const HdBoolDataSourceHandle vis
        = HdVisibilitySchema::GetFromParent(prim.dataSource).GetVisibility()) {
        return vis->GetTypedValue(0.0f);
    }
    return true;
}

bool exists(const HdSceneIndexBaseRefPtr& scene, const SdfPath& path)
{
    return scene->GetPrim(path).dataSource != nullptr;
}

bool hasMaterial(const HdSceneIndexBaseRefPtr& scene, const SdfPath& path)
{
    const HdSceneIndexPrim prim = scene->GetPrim(path);
    return static_cast<bool>(
        HdMaterialBindingsSchema::GetFromParent(prim.dataSource).GetMaterialBinding().GetPath());
}

GfVec3f displayColor(const HdSceneIndexBaseRefPtr& scene, const SdfPath& path)
{
    const HdSceneIndexPrim          prim = scene->GetPrim(path);
    const HdSampledDataSourceHandle value = HdPrimvarsSchema::GetFromParent(prim.dataSource)
                                                .GetPrimvar(HdTokens->displayColor)
                                                .GetPrimvarValue();
    const VtValue colors = value ? value->GetValue(0.0f) : VtValue();
    if (colors.IsHolding<VtArray<GfVec3f>>() && !colors.UncheckedGet<VtArray<GfVec3f>>().empty()) {
        return colors.UncheckedGet<VtArray<GfVec3f>>()[0];
    }
    return GfVec3f(-1.0f);
}

HdVP2RenderPassCollections everythingVisible()
{
    HdVP2RenderPassCollections collections;
    collections.active = true;
    collections.renderVisibility = SdfPathExpression("//");
    collections.cameraVisibility = SdfPathExpression("//");
    return collections;
}

// A stage with the prims of makeScene as scopes, and a render pass.
UsdStageRefPtr makeStage(bool withPass = true)
{
    UsdStageRefPtr stage = UsdStage::CreateInMemory();
    for (const SdfPath& path : { kWorld, kGroupA, kGroupB, kGroupC, kMeshA, kMeshB, kMeshC }) {
        UsdGeomScope::Define(stage, path);
    }
    if (withPass) {
        UsdRenderPass::Define(stage, kPass);
    }
    return stage;
}

UsdCollectionAPI collection(const UsdStageRefPtr& stage, const TfToken& name)
{
    return UsdCollectionAPI(stage->GetPrimAtPath(kPass), name);
}

// The filter over makeScene, with the collections of the pass of a stage.
HdVP2RenderPassSceneIndexRefPtr filtered(const UsdStageRefPtr& stage)
{
    HdVP2RenderPassSceneIndexRefPtr filter = HdVP2RenderPassSceneIndex::New(makeScene());
    filter->SetCollections(
        HdVP2RenderPassResolver::ComputeCollections(stage->GetPrimAtPath(kPass)));
    return filter;
}

} // namespace

// ---------------------------------------------------------------------------
// The filter
// ---------------------------------------------------------------------------

TEST(HdVP2RenderPassSceneIndex, inactiveFiltersNothing)
{
    HdVP2RenderPassSceneIndexRefPtr filter = HdVP2RenderPassSceneIndex::New(makeScene());

    // Expressions are ignored without a pass, however restrictive.
    HdVP2RenderPassCollections collections;
    collections.prune = SdfPathExpression("//");
    filter->SetCollections(collections);

    for (const SdfPath& path : { kMeshA, kMeshB, kMeshC }) {
        EXPECT_TRUE(exists(filter, path));
        EXPECT_TRUE(isVisible(filter, path));
        EXPECT_TRUE(hasMaterial(filter, path));
    }
}

TEST(HdVP2RenderPassSceneIndex, pruneRemovesSubtree)
{
    HdVP2RenderPassSceneIndexRefPtr filter = HdVP2RenderPassSceneIndex::New(makeScene());
    Recorder                        recorder;
    filter->AddObserver(HdSceneIndexObserverPtr(&recorder));

    // The expression only matches the group: its mesh goes with it.
    HdVP2RenderPassCollections collections = everythingVisible();
    collections.prune = SdfPathExpression("/World/B");
    filter->SetCollections(collections);

    EXPECT_FALSE(exists(filter, kGroupB));
    EXPECT_FALSE(exists(filter, kMeshB));
    EXPECT_TRUE(exists(filter, kMeshA));
    EXPECT_TRUE(exists(filter, kMeshC));
    EXPECT_EQ(recorder.removed, std::set<SdfPath> { kGroupB });
    EXPECT_TRUE(recorder.added.empty());

    const SdfPathVector children = filter->GetChildPrimPaths(kWorld);
    EXPECT_EQ(std::count(children.begin(), children.end(), kGroupB), 0);
    EXPECT_EQ(std::count(children.begin(), children.end(), kGroupA), 1);
    EXPECT_TRUE(filter->GetChildPrimPaths(kGroupB).empty());

    // Clearing the collection adds back every prim of the subtree.
    recorder.Clear();
    filter->SetCollections(everythingVisible());

    EXPECT_TRUE(exists(filter, kMeshB));
    EXPECT_EQ(recorder.added, (std::set<SdfPath> { kGroupB, kMeshB }));
    EXPECT_TRUE(recorder.removed.empty());

    filter->RemoveObserver(HdSceneIndexObserverPtr(&recorder));
}

TEST(HdVP2RenderPassSceneIndex, pruneFiltersNotices)
{
    HdRetainedSceneIndexRefPtr      scene = makeScene();
    HdVP2RenderPassSceneIndexRefPtr filter = HdVP2RenderPassSceneIndex::New(scene);

    HdVP2RenderPassCollections collections = everythingVisible();
    collections.prune = SdfPathExpression("/World/B");
    filter->SetCollections(collections);

    Recorder recorder;
    filter->AddObserver(HdSceneIndexObserverPtr(&recorder));

    // Prims that appear under a pruned prim are never announced.
    scene->AddPrims({ { SdfPath("/World/B/Other"), HdPrimTypeTokens->mesh, meshDataSource() },
                      { SdfPath("/World/A/Other"), HdPrimTypeTokens->mesh, meshDataSource() } });
    EXPECT_EQ(recorder.added, std::set<SdfPath> { SdfPath("/World/A/Other") });

    scene->DirtyPrims({ { kMeshB, HdPrimvarsSchema::GetDefaultLocator() },
                        { kMeshA, HdPrimvarsSchema::GetDefaultLocator() } });
    EXPECT_EQ(recorder.dirtied.count(kMeshB), 0u);
    EXPECT_EQ(recorder.dirtied.count(kMeshA), 1u);

    filter->RemoveObserver(HdSceneIndexObserverPtr(&recorder));
}

TEST(HdVP2RenderPassSceneIndex, pruneExemption)
{
    HdVP2RenderPassSceneIndexRefPtr filter = HdVP2RenderPassSceneIndex::New(makeScene());
    filter->SetNativeInstanceFns([](const SdfPath& path) { return path == kGroupB; }, nullptr);

    // An exempt prim is not pruned for being in the collection itself...
    HdVP2RenderPassCollections collections = everythingVisible();
    collections.prune = SdfPathExpression("/World/B /World/C");
    filter->SetCollections(collections);

    EXPECT_TRUE(exists(filter, kGroupB));
    EXPECT_TRUE(exists(filter, kMeshB));
    EXPECT_FALSE(exists(filter, kMeshC));

    // ...only for being under a prim that is, and still after other collections.
    collections.prune = SdfPathExpression("/World");
    filter->SetCollections(collections);

    EXPECT_FALSE(exists(filter, kGroupB));
    EXPECT_FALSE(exists(filter, kMeshB));
}

TEST(HdVP2RenderPassSceneIndex, renderVisibilityHidesWhatIsNotIncluded)
{
    HdVP2RenderPassSceneIndexRefPtr filter = HdVP2RenderPassSceneIndex::New(makeScene());
    Recorder                        recorder;
    filter->AddObserver(HdSceneIndexObserverPtr(&recorder));

    HdVP2RenderPassCollections collections = everythingVisible();
    collections.renderVisibility = SdfPathExpression("/World/A//");
    filter->SetCollections(collections);

    EXPECT_TRUE(isVisible(filter, kMeshA));
    EXPECT_FALSE(isVisible(filter, kMeshB));
    EXPECT_FALSE(isVisible(filter, kMeshC));
    // Hidden, not removed, and only what renders: the groups are left alone,
    // or everything under them would inherit their invisibility.
    EXPECT_TRUE(exists(filter, kMeshB));
    EXPECT_TRUE(isVisible(filter, kGroupB));
    EXPECT_TRUE(isVisible(filter, kWorld));

    EXPECT_TRUE(recorder.Dirtied(kMeshB, HdVisibilitySchema::GetDefaultLocator()));
    EXPECT_TRUE(recorder.Dirtied(kMeshC, HdVisibilitySchema::GetDefaultLocator()));
    EXPECT_EQ(recorder.dirtied.count(kMeshA), 0u);
    EXPECT_TRUE(recorder.removed.empty());

    // Clearing has to tell about the prims that come back.
    recorder.Clear();
    filter->SetCollections(HdVP2RenderPassCollections());

    EXPECT_TRUE(isVisible(filter, kMeshB));
    EXPECT_TRUE(recorder.Dirtied(kMeshB, HdVisibilitySchema::GetDefaultLocator()));
    EXPECT_TRUE(recorder.Dirtied(kMeshC, HdVisibilitySchema::GetDefaultLocator()));

    filter->RemoveObserver(HdSceneIndexObserverPtr(&recorder));
}

TEST(HdVP2RenderPassSceneIndex, cameraVisibilityHidesWhatIsNotIncluded)
{
    HdVP2RenderPassSceneIndexRefPtr filter = HdVP2RenderPassSceneIndex::New(makeScene());

    HdVP2RenderPassCollections collections = everythingVisible();
    collections.cameraVisibility = SdfPathExpression("/World/C//");
    filter->SetCollections(collections);

    EXPECT_FALSE(isVisible(filter, kMeshA));
    EXPECT_FALSE(isVisible(filter, kMeshB));
    EXPECT_TRUE(isVisible(filter, kMeshC));
}

TEST(HdVP2RenderPassSceneIndex, emptyVisibilityCollectionHidesEverything)
{
    HdVP2RenderPassSceneIndexRefPtr filter = HdVP2RenderPassSceneIndex::New(makeScene());

    // What a render pass with includeRoot off and nothing included resolves to.
    HdVP2RenderPassCollections collections = everythingVisible();
    collections.renderVisibility = SdfPathExpression();
    filter->SetCollections(collections);

    for (const SdfPath& path : { kMeshA, kMeshB, kMeshC }) {
        EXPECT_FALSE(isVisible(filter, path));
    }
}

namespace {

const SdfPath kNativeInstancer("/World/Instancer");
const SdfPath kNativePrototype("/World/Instancer/Prototype/Mesh");
const SdfPath kPointInstancer("/World/C/Points");
const SdfPath kPointPrototype("/World/C/Points/Prototypes/Mesh");
const SdfPath kInstanceA("/World/A/Instance");
const SdfPath kInstanceB("/World/B/Instance");
const SdfPath kInstanceC("/World/C/Instance");

HdContainerDataSourceHandle
instancerDataSource(const SdfPath& prototype, const VtArray<SdfPath>& instanceLocations)
{
    VtIntArray indices;
    for (size_t i = 0; i < 3; ++i) {
        indices.push_back(int(i));
    }
    HdDataSourceBaseHandle indicesDs = HdRetainedTypedSampledDataSource<VtIntArray>::New(indices);

    HdInstancerTopologySchema::Builder topology;
    topology.SetPrototypes(
        HdRetainedTypedSampledDataSource<VtArray<SdfPath>>::New(VtArray<SdfPath> { prototype }));
    topology.SetInstanceIndices(HdRetainedSmallVectorDataSource::New(1, &indicesDs));
    if (!instanceLocations.empty()) {
        topology.SetInstanceLocations(
            HdRetainedTypedSampledDataSource<VtArray<SdfPath>>::New(instanceLocations));
    }
    return HdRetainedContainerDataSource::New(
        HdInstancerTopologySchema::GetSchemaToken(), topology.Build());
}

HdContainerDataSourceHandle prototypeDataSource(const SdfPath& instancer)
{
    return HdOverlayContainerDataSource::New(
        HdRetainedContainerDataSource::New(
            HdInstancedBySchema::GetSchemaToken(),
            HdInstancedBySchema::Builder()
                .SetPaths(HdRetainedTypedSampledDataSource<VtArray<SdfPath>>::New(
                    VtArray<SdfPath> { instancer }))
                .Build()),
        meshDataSource());
}

// An instancer that tells where its three instances are, as the one of native
// instances, and one that does not, as a point instancer.
HdRetainedSceneIndexRefPtr makeInstancedScene(bool withInstanceLocations = true)
{
    HdRetainedSceneIndexRefPtr scene = makeScene();
    scene->AddPrims(
        { { kNativeInstancer,
            HdPrimTypeTokens->instancer,
            instancerDataSource(
                kNativePrototype,
                withInstanceLocations ? VtArray<SdfPath> { kInstanceA, kInstanceB, kInstanceC }
                                      : VtArray<SdfPath>()) },
          { kNativePrototype, HdPrimTypeTokens->mesh, prototypeDataSource(kNativeInstancer) },
          { kPointInstancer,
            HdPrimTypeTokens->instancer,
            instancerDataSource(kPointPrototype, {}) },
          { kPointPrototype, HdPrimTypeTokens->mesh, prototypeDataSource(kPointInstancer) } });
    return scene;
}

// Which of the three instances of an instancer are drawn.
std::vector<bool> drawnInstances(const HdSceneIndexBaseRefPtr& scene, const SdfPath& instancer)
{
    const HdSceneIndexPrim          prim = scene->GetPrim(instancer);
    const HdInstancerTopologySchema topology
        = HdInstancerTopologySchema::GetFromParent(prim.dataSource);
    std::vector<bool> drawn(3, true);
    if (const HdBoolArrayDataSourceHandle maskDs = topology.GetMask()) {
        const VtArray<bool> mask = maskDs->GetTypedValue(0.0f);
        for (size_t i = 0; i < mask.size() && i < drawn.size(); ++i) {
            drawn[i] = mask[i];
        }
    }
    return drawn;
}

} // namespace

TEST(HdVP2RenderPassSceneIndex, instancesAreMaskedOneByOne)
{
    // An instancer that does not say where its instances are: the scene is
    // asked instead, and the instances the pass filters are masked.
    HdVP2RenderPassSceneIndexRefPtr filter
        = HdVP2RenderPassSceneIndex::New(makeInstancedScene(false));
    filter->SetNativeInstanceFns(
        [](const SdfPath& path) { return path.HasPrefix(kNativeInstancer); },
        [](const SdfPath& instancer, const SdfPath& prototype, size_t count) {
            if (instancer != kNativeInstancer) {
                return SdfPathVector();
            }
            EXPECT_EQ(prototype, kNativePrototype);
            EXPECT_EQ(count, 3u);
            return SdfPathVector { kInstanceA, kInstanceB, kInstanceC };
        });
    Recorder recorder;
    filter->AddObserver(HdSceneIndexObserverPtr(&recorder));

    EXPECT_EQ(drawnInstances(filter, kNativeInstancer), (std::vector<bool> { true, true, true }));

    // The prototype is at a path the collection does not name: it stays, and
    // the instances that are not in the collection are masked.
    HdVP2RenderPassCollections collections = everythingVisible();
    collections.renderVisibility = SdfPathExpression("/World/A//");
    filter->SetCollections(collections);

    EXPECT_TRUE(isVisible(filter, kNativePrototype));
    EXPECT_EQ(drawnInstances(filter, kNativeInstancer), (std::vector<bool> { true, false, false }));
    EXPECT_TRUE(recorder.Dirtied(kNativeInstancer, HdInstancerTopologySchema::GetDefaultLocator()));

    collections = everythingVisible();
    collections.cameraVisibility = SdfPathExpression("/World/B// /World/C//");
    filter->SetCollections(collections);
    EXPECT_EQ(drawnInstances(filter, kNativeInstancer), (std::vector<bool> { false, true, true }));

    // Pruned by the path of the instance, or of a prim above it. The instancer
    // itself, which stands for all the instances, stays.
    collections = everythingVisible();
    collections.prune = SdfPathExpression("/World/B /World/C/Instance /World/Instancer");
    filter->SetCollections(collections);
    EXPECT_TRUE(exists(filter, kNativeInstancer));
    EXPECT_TRUE(exists(filter, kNativePrototype));
    EXPECT_EQ(drawnInstances(filter, kNativeInstancer), (std::vector<bool> { true, false, false }));

    recorder.Clear();
    filter->SetCollections(HdVP2RenderPassCollections());
    EXPECT_EQ(drawnInstances(filter, kNativeInstancer), (std::vector<bool> { true, true, true }));
    EXPECT_TRUE(recorder.Dirtied(kNativeInstancer, HdInstancerTopologySchema::GetDefaultLocator()));

    filter->RemoveObserver(HdSceneIndexObserverPtr(&recorder));
}

TEST(HdVP2RenderPassSceneIndex, instancerWithInstanceLocationsIsLeftAlone)
{
    // Its instances were prims, which a filter placed before instancing has
    // filtered: neither its prototypes nor its instances are filtered again.
    HdVP2RenderPassSceneIndexRefPtr filter = HdVP2RenderPassSceneIndex::New(makeInstancedScene());

    HdVP2RenderPassCollections collections = everythingVisible();
    collections.renderVisibility = SdfPathExpression("/World/A//");
    filter->SetCollections(collections);

    EXPECT_TRUE(isVisible(filter, kNativePrototype));
    EXPECT_EQ(drawnInstances(filter, kNativeInstancer), (std::vector<bool> { true, true, true }));
}

TEST(HdVP2RenderPassSceneIndex, beforeInstancingRemovesNativeInstances)
{
    // As in the stage scene index: a native instance is a prim that names its
    // prototype.
    HdRetainedSceneIndexRefPtr scene = makeScene();
    scene->AddPrims({ { kInstanceA,
                        TfToken(),
                        HdRetainedContainerDataSource::New(
                            UsdImagingUsdPrimInfoSchema::GetSchemaToken(),
                            UsdImagingUsdPrimInfoSchema::Builder()
                                .SetNiPrototypePath(HdRetainedTypedSampledDataSource<SdfPath>::New(
                                    SdfPath("/__Prototype_1")))
                                .Build()) },
                      { kInstanceB,
                        TfToken(),
                        HdRetainedContainerDataSource::New(
                            UsdImagingUsdPrimInfoSchema::GetSchemaToken(),
                            UsdImagingUsdPrimInfoSchema::Builder()
                                .SetNiPrototypePath(HdRetainedTypedSampledDataSource<SdfPath>::New(
                                    SdfPath("/__Prototype_1")))
                                .Build()) } });

    HdVP2RenderPassSceneIndexRefPtr filter = HdVP2RenderPassSceneIndex::New(scene);
    filter->SetFiltersBeforeInstancing(true);
    Recorder recorder;
    filter->AddObserver(HdSceneIndexObserverPtr(&recorder));

    HdVP2RenderPassCollections collections = everythingVisible();
    collections.renderVisibility = SdfPathExpression("/World/A//");
    collections.matte = SdfPathExpression("/World/A//");
    filter->SetCollections(collections);

    // The instance that is not in the collection is removed, so that it is not
    // in the instancer the others become.
    EXPECT_TRUE(exists(filter, kInstanceA));
    EXPECT_FALSE(exists(filter, kInstanceB));
    EXPECT_EQ(recorder.removed, std::set<SdfPath> { kInstanceB });
    const SdfPathVector children = filter->GetChildPrimPaths(kGroupB);
    EXPECT_EQ(std::count(children.begin(), children.end(), kInstanceB), 0);
    EXPECT_EQ(std::count(children.begin(), children.end(), kMeshB), 1);

    // Everything else is left to the filter placed after instancing.
    EXPECT_TRUE(isVisible(filter, kMeshB));
    EXPECT_TRUE(hasMaterial(filter, kMeshA));

    // It comes back with the collection.
    recorder.Clear();
    filter->SetCollections(everythingVisible());
    EXPECT_TRUE(exists(filter, kInstanceB));
    EXPECT_EQ(recorder.added, std::set<SdfPath> { kInstanceB });

    // Pruning is done here too.
    collections = everythingVisible();
    collections.prune = SdfPathExpression("/World/B");
    filter->SetCollections(collections);
    EXPECT_FALSE(exists(filter, kInstanceB));
    EXPECT_FALSE(exists(filter, kMeshB));
    EXPECT_TRUE(exists(filter, kInstanceA));

    filter->RemoveObserver(HdSceneIndexObserverPtr(&recorder));
}

TEST(HdVP2RenderPassSceneIndex, pointInstancerIsFilteredAsAWhole)
{
    HdVP2RenderPassSceneIndexRefPtr filter = HdVP2RenderPassSceneIndex::New(makeInstancedScene());

    // Its instances have no path: its prototypes are hidden with it.
    HdVP2RenderPassCollections collections = everythingVisible();
    collections.renderVisibility = SdfPathExpression("/World/A//");
    filter->SetCollections(collections);

    EXPECT_FALSE(isVisible(filter, kPointPrototype));
    EXPECT_EQ(drawnInstances(filter, kPointInstancer), (std::vector<bool> { true, true, true }));

    collections.renderVisibility = SdfPathExpression("/World/C//");
    filter->SetCollections(collections);
    EXPECT_TRUE(isVisible(filter, kPointPrototype));

    // Naming the instancer alone is enough.
    collections.renderVisibility = SdfPathExpression("/World/C/Points");
    filter->SetCollections(collections);
    EXPECT_TRUE(isVisible(filter, kPointPrototype));

    collections = everythingVisible();
    collections.prune = SdfPathExpression("/World/C/Points");
    filter->SetCollections(collections);
    EXPECT_FALSE(exists(filter, kPointInstancer));
    EXPECT_FALSE(exists(filter, kPointPrototype));
}

TEST(HdVP2RenderPassSceneIndex, matteReplacesMaterialByColor)
{
    HdVP2RenderPassSceneIndexRefPtr filter = HdVP2RenderPassSceneIndex::New(makeScene());
    Recorder                        recorder;
    filter->AddObserver(HdSceneIndexObserverPtr(&recorder));

    HdVP2RenderPassCollections collections = everythingVisible();
    collections.matte = SdfPathExpression("/World/B//");
    filter->SetCollections(collections);

    EXPECT_FALSE(hasMaterial(filter, kMeshB));
    EXPECT_EQ(displayColor(filter, kMeshB), GfVec3f(0.0f, 1.0f, 0.0f));
    EXPECT_TRUE(isVisible(filter, kMeshB));
    EXPECT_TRUE(hasMaterial(filter, kMeshA));
    EXPECT_EQ(displayColor(filter, kMeshA), GfVec3f(1.0f, 0.0f, 0.0f));

    EXPECT_TRUE(recorder.Dirtied(kMeshB, HdMaterialBindingsSchema::GetDefaultLocator()));
    EXPECT_TRUE(recorder.Dirtied(kMeshB, HdPrimvarsSchema::GetDefaultLocator()));
    EXPECT_EQ(recorder.dirtied.count(kMeshA), 0u);

    // Clearing gives the material and the colour back, and says so.
    recorder.Clear();
    filter->SetCollections(everythingVisible());

    EXPECT_TRUE(hasMaterial(filter, kMeshB));
    EXPECT_EQ(displayColor(filter, kMeshB), GfVec3f(1.0f, 0.0f, 0.0f));
    EXPECT_TRUE(recorder.Dirtied(kMeshB, HdMaterialBindingsSchema::GetDefaultLocator()));
    EXPECT_TRUE(recorder.Dirtied(kMeshB, HdPrimvarsSchema::GetDefaultLocator()));

    filter->RemoveObserver(HdSceneIndexObserverPtr(&recorder));
}

TEST(HdVP2RenderPassSceneIndex, switchingPasses)
{
    HdVP2RenderPassSceneIndexRefPtr filter = HdVP2RenderPassSceneIndex::New(makeScene());
    Recorder                        recorder;
    filter->AddObserver(HdSceneIndexObserverPtr(&recorder));

    HdVP2RenderPassCollections first = everythingVisible();
    first.prune = SdfPathExpression("/World/A");
    first.renderVisibility = SdfPathExpression("/World/B//");
    filter->SetCollections(first);

    EXPECT_FALSE(exists(filter, kMeshA));
    EXPECT_TRUE(isVisible(filter, kMeshB));
    EXPECT_FALSE(isVisible(filter, kMeshC));

    // Straight to another pass, without clearing in between.
    recorder.Clear();
    HdVP2RenderPassCollections second = everythingVisible();
    second.prune = SdfPathExpression("/World/C");
    second.renderVisibility = SdfPathExpression("/World/A//");
    filter->SetCollections(second);

    EXPECT_TRUE(exists(filter, kMeshA));
    EXPECT_TRUE(isVisible(filter, kMeshA));
    EXPECT_FALSE(isVisible(filter, kMeshB));
    EXPECT_FALSE(exists(filter, kMeshC));

    EXPECT_EQ(recorder.removed, std::set<SdfPath> { kGroupC });
    EXPECT_EQ(recorder.added, (std::set<SdfPath> { kGroupA, kMeshA }));
    EXPECT_TRUE(recorder.Dirtied(kMeshB, HdVisibilitySchema::GetDefaultLocator()));

    // The same collections again change nothing.
    recorder.Clear();
    filter->SetCollections(second);
    EXPECT_TRUE(recorder.added.empty());
    EXPECT_TRUE(recorder.removed.empty());
    EXPECT_TRUE(recorder.dirtied.empty());

    filter->RemoveObserver(HdSceneIndexObserverPtr(&recorder));
}

// ---------------------------------------------------------------------------
// The resolver
// ---------------------------------------------------------------------------

TEST(HdVP2RenderPassResolver, notARenderPass)
{
    UsdStageRefPtr stage = makeStage(false);
    UsdRenderSettings::Define(stage, SdfPath("/Render/Settings"));

    EXPECT_FALSE(HdVP2RenderPassResolver::ComputeCollections(UsdPrim()).active);
    EXPECT_FALSE(HdVP2RenderPassResolver::ComputeCollections(stage->GetPrimAtPath(kPass)).active);
    EXPECT_FALSE(HdVP2RenderPassResolver::ComputeCollections(
                     stage->GetPrimAtPath(SdfPath("/Render/Settings")))
                     .active);
}

TEST(HdVP2RenderPassResolver, defaultPassShowsEverything)
{
    UsdStageRefPtr stage = makeStage();

    const HdVP2RenderPassCollections collections
        = HdVP2RenderPassResolver::ComputeCollections(stage->GetPrimAtPath(kPass));
    EXPECT_TRUE(collections.active);
    EXPECT_TRUE(collections.prune.IsEmpty());
    EXPECT_TRUE(collections.matte.IsEmpty());

    HdVP2RenderPassSceneIndexRefPtr filter = filtered(stage);
    for (const SdfPath& path : { kMeshA, kMeshB, kMeshC }) {
        EXPECT_TRUE(exists(filter, path));
        EXPECT_TRUE(isVisible(filter, path));
        EXPECT_TRUE(hasMaterial(filter, path));
    }
}

TEST(HdVP2RenderPassResolver, includesAndExcludes)
{
    // Include only A.
    {
        UsdStageRefPtr stage = makeStage();
        collection(stage, kRenderVisibility).CreateIncludeRootAttr().Set(false);
        collection(stage, kRenderVisibility).CreateIncludesRel().AddTarget(kGroupA);

        HdVP2RenderPassSceneIndexRefPtr filter = filtered(stage);
        EXPECT_TRUE(isVisible(filter, kMeshA));
        EXPECT_FALSE(isVisible(filter, kMeshB));
        EXPECT_FALSE(isVisible(filter, kMeshC));
    }
    // Everything but C.
    {
        UsdStageRefPtr stage = makeStage();
        collection(stage, kRenderVisibility).CreateExcludesRel().AddTarget(kGroupC);

        HdVP2RenderPassSceneIndexRefPtr filter = filtered(stage);
        EXPECT_TRUE(isVisible(filter, kMeshA));
        EXPECT_TRUE(isVisible(filter, kMeshB));
        EXPECT_FALSE(isVisible(filter, kMeshC));
    }
    // The same on the camera visibility.
    {
        UsdStageRefPtr stage = makeStage();
        collection(stage, kCameraVisibility).CreateExcludesRel().AddTarget(kMeshB);

        HdVP2RenderPassSceneIndexRefPtr filter = filtered(stage);
        EXPECT_TRUE(isVisible(filter, kMeshA));
        EXPECT_FALSE(isVisible(filter, kMeshB));
    }
    // Nothing included at all.
    {
        UsdStageRefPtr stage = makeStage();
        collection(stage, kRenderVisibility).CreateIncludeRootAttr().Set(false);

        HdVP2RenderPassSceneIndexRefPtr filter = filtered(stage);
        for (const SdfPath& path : { kMeshA, kMeshB, kMeshC }) {
            EXPECT_FALSE(isVisible(filter, path));
        }
    }
}

TEST(HdVP2RenderPassResolver, pruneAndMatte)
{
    UsdStageRefPtr stage = makeStage();
    collection(stage, kPrune).CreateIncludesRel().AddTarget(kGroupB);
    collection(stage, kMatte).CreateIncludesRel().AddTarget(kGroupC);

    HdVP2RenderPassSceneIndexRefPtr filter = filtered(stage);
    EXPECT_TRUE(exists(filter, kMeshA));
    EXPECT_FALSE(exists(filter, kMeshB));
    EXPECT_TRUE(hasMaterial(filter, kMeshA));
    EXPECT_FALSE(hasMaterial(filter, kMeshC));
}

TEST(HdVP2RenderPassResolver, membershipExpression)
{
    UsdStageRefPtr stage = makeStage();
    collection(stage, kPrune).CreateMembershipExpressionAttr().Set(SdfPathExpression("/World/B"));
    // An expression is only used with includeRoot off, as UsdRenderPass documents.
    collection(stage, kRenderVisibility).CreateIncludeRootAttr().Set(false);
    collection(stage, kRenderVisibility)
        .CreateMembershipExpressionAttr()
        .Set(SdfPathExpression("//A//"));

    HdVP2RenderPassSceneIndexRefPtr filter = filtered(stage);
    EXPECT_TRUE(isVisible(filter, kMeshA));
    EXPECT_FALSE(exists(filter, kMeshB));
    EXPECT_FALSE(isVisible(filter, kMeshC));
}

TEST(HdVP2RenderPassResolver, rebaseOnPrefix)
{
    UsdStageRefPtr stage = makeStage();
    collection(stage, kPrune).CreateIncludesRel().AddTarget(kGroupB);
    collection(stage, kRenderVisibility).CreateExcludesRel().AddTarget(kGroupC);
    collection(stage, kMatte).CreateMembershipExpressionAttr().Set(SdfPathExpression("//A//"));

    const HdVP2RenderPassCollections collections
        = HdVP2RenderPassResolver::ComputeCollections(stage->GetPrimAtPath(kPass));

    auto at = [](const SdfPath& path) {
        return path.ReplacePrefix(SdfPath::AbsoluteRootPath(), kPrefix);
    };

    // Unrebased, the expressions miss the prims of a scene under a prefix:
    // nothing is pruned, and nothing is in the render visibility.
    {
        HdVP2RenderPassSceneIndexRefPtr filter = HdVP2RenderPassSceneIndex::New(makeScene(kPrefix));
        filter->SetCollections(collections);
        EXPECT_TRUE(exists(filter, at(kMeshB)));
    }

    HdVP2RenderPassSceneIndexRefPtr filter = HdVP2RenderPassSceneIndex::New(makeScene(kPrefix));
    filter->SetCollections(HdVP2RenderPassResolver::Rebase(collections, kPrefix));

    EXPECT_TRUE(exists(filter, at(kMeshA)));
    EXPECT_TRUE(isVisible(filter, at(kMeshA)));
    EXPECT_FALSE(hasMaterial(filter, at(kMeshA)));
    EXPECT_FALSE(exists(filter, at(kMeshB)));
    EXPECT_FALSE(isVisible(filter, at(kMeshC)));
    EXPECT_TRUE(hasMaterial(filter, at(kMeshC)));

    // No prefix, no change.
    EXPECT_EQ(
        HdVP2RenderPassResolver::Rebase(collections, SdfPath::AbsoluteRootPath()), collections);
}

TEST(HdVP2RenderPassResolver, dirtyTracking)
{
    UsdStageRefPtr          stage = makeStage(false);
    HdVP2RenderPassResolver resolver;
    EXPECT_FALSE(resolver.IsDirty());

    // The pass does not exist yet: resolved, but to nothing.
    resolver.SetRenderPass(stage, kPass);
    EXPECT_TRUE(resolver.IsDirty());
    EXPECT_FALSE(resolver.Resolve().active);
    EXPECT_FALSE(resolver.IsDirty());

    // The same pass again is not a change.
    resolver.SetRenderPass(stage, kPass);
    EXPECT_FALSE(resolver.IsDirty());

    // An edit that has nothing to do with it either.
    UsdGeomScope::Define(stage, SdfPath("/World/D"));
    EXPECT_FALSE(resolver.IsDirty());

    // The pass appears.
    UsdRenderPass::Define(stage, kPass);
    EXPECT_TRUE(resolver.IsDirty());
    EXPECT_TRUE(resolver.Resolve().active);
    EXPECT_FALSE(resolver.IsDirty());

    // One of its collections is edited.
    collection(stage, kPrune).CreateIncludesRel().AddTarget(kGroupB);
    EXPECT_TRUE(resolver.IsDirty());
    EXPECT_FALSE(resolver.Resolve().prune.IsEmpty());

    collection(stage, kRenderVisibility).CreateIncludeRootAttr().Set(false);
    EXPECT_TRUE(resolver.IsDirty());
    resolver.Resolve();

    // A collection elsewhere, which none of the pass includes.
    UsdCollectionAPI other
        = UsdCollectionAPI::Apply(stage->GetPrimAtPath(kWorld), TfToken("others"));
    other.CreateIncludesRel().AddTarget(kGroupC);
    EXPECT_FALSE(resolver.IsDirty());

    // The pass goes away.
    stage->RemovePrim(kPass);
    EXPECT_TRUE(resolver.IsDirty());
    EXPECT_FALSE(resolver.Resolve().active);

    // Which pass a stage previews depends on its layers and on the metadata of
    // its root layer, not on its prims.
    resolver.ConsumeRenderPassChange();
    UsdGeomScope::Define(stage, SdfPath("/World/E"));
    EXPECT_FALSE(resolver.ConsumeRenderPassChange());

    VtDictionary data;
    data["renderLayers"] = VtValue(std::string("one"));
    stage->GetRootLayer()->SetCustomLayerData(data);
    EXPECT_TRUE(resolver.ConsumeRenderPassChange());
    EXPECT_FALSE(resolver.ConsumeRenderPassChange());

    stage->GetSessionLayer()->InsertSubLayerPath(SdfLayer::CreateAnonymous()->GetIdentifier());
    EXPECT_TRUE(resolver.ConsumeRenderPassChange());

    // No pass at all.
    resolver.SetRenderPass(stage, SdfPath());
    EXPECT_TRUE(resolver.IsDirty());
    EXPECT_FALSE(resolver.Resolve().active);
}

TEST(HdVP2RenderPassResolver, includedCollections)
{
    UsdStageRefPtr          stage = makeStage();
    HdVP2RenderPassResolver resolver;
    resolver.SetRenderPass(stage, kPass);

    const UsdPrim    world = stage->GetPrimAtPath(kWorld);
    UsdCollectionAPI others = UsdCollectionAPI::Apply(world, TfToken("others"));
    UsdCollectionAPI unrelated = UsdCollectionAPI::Apply(world, TfToken("unrelated"));
    others.CreateIncludesRel().AddTarget(kGroupB);
    resolver.Resolve();

    // A collection of the pass includes another: from then on, it counts.
    collection(stage, kPrune).CreateIncludesRel().AddTarget(others.GetCollectionPath());
    EXPECT_TRUE(resolver.IsDirty());
    const SdfPathExpression onlyB = resolver.Resolve().prune;
    EXPECT_FALSE(onlyB.IsEmpty());

    others.GetIncludesRel().AddTarget(kGroupC);
    EXPECT_TRUE(resolver.IsDirty());
    EXPECT_NE(resolver.Resolve().prune, onlyB);

    // The other collection of the same prim still does not.
    unrelated.CreateIncludesRel().AddTarget(kGroupA);
    EXPECT_FALSE(resolver.IsDirty());

    // A collection included by the included one, which only exists later.
    const SdfPath kThird = kGroupA.AppendProperty(TfToken("collection:third"));
    others.GetIncludesRel().AddTarget(kThird);
    EXPECT_TRUE(resolver.IsDirty());
    resolver.Resolve();

    UsdCollectionAPI third
        = UsdCollectionAPI::Apply(stage->GetPrimAtPath(kGroupA), TfToken("third"));
    third.CreateIncludesRel().AddTarget(kMeshA);
    EXPECT_TRUE(resolver.IsDirty());
    resolver.Resolve();

    third.GetIncludesRel().AddTarget(kMaterial);
    EXPECT_TRUE(resolver.IsDirty());
    resolver.Resolve();

    // Its prim goes away.
    stage->RemovePrim(kGroupA);
    EXPECT_TRUE(resolver.IsDirty());
    resolver.Resolve();

    // A collection referenced by an expression, which also only exists later.
    collection(stage, kMatte)
        .CreateMembershipExpressionAttr()
        .Set(SdfPathExpression("%/World:byExpression"));
    EXPECT_TRUE(resolver.IsDirty());
    EXPECT_TRUE(resolver.Resolve().matte.IsEmpty());

    UsdCollectionAPI byExpression = UsdCollectionAPI::Apply(world, TfToken("byExpression"));
    byExpression.CreateMembershipExpressionAttr().Set(SdfPathExpression("/World/C"));
    EXPECT_TRUE(resolver.IsDirty());
    EXPECT_FALSE(resolver.Resolve().matte.IsEmpty());

    unrelated.GetIncludesRel().AddTarget(kGroupB);
    EXPECT_FALSE(resolver.IsDirty());

    // Collections that include each other are followed only once.
    others.GetIncludesRel().AddTarget(collection(stage, kPrune).GetCollectionPath());
    EXPECT_TRUE(resolver.IsDirty());
    resolver.Resolve();
    EXPECT_FALSE(resolver.IsDirty());
}

// ---------------------------------------------------------------------------
// Review follow-ups
// ---------------------------------------------------------------------------

TEST(HdVP2RenderPassSceneIndex, matteAlsoUnbindsGeomSubsets)
{
    // A subset draws its faces with the material it binds, whatever the mesh
    // binds: the ones of a matte mesh must lose theirs too.
    const SdfPath kSubsetA = kMeshA.AppendChild(TfToken("Subset"));
    const SdfPath kSubsetB = kMeshB.AppendChild(TfToken("Subset"));

    HdRetainedSceneIndexRefPtr scene = makeScene();
    scene->AddPrims({ { kSubsetA, HdPrimTypeTokens->geomSubset, meshDataSource() },
                      { kSubsetB, HdPrimTypeTokens->geomSubset, meshDataSource() } });

    HdVP2RenderPassSceneIndexRefPtr filter = HdVP2RenderPassSceneIndex::New(scene);
    Recorder                        recorder;
    filter->AddObserver(HdSceneIndexObserverPtr(&recorder));

    EXPECT_TRUE(hasMaterial(filter, kSubsetA));
    EXPECT_TRUE(hasMaterial(filter, kSubsetB));

    // Naming the mesh is enough: the subset need not be in the collection.
    HdVP2RenderPassCollections collections = everythingVisible();
    collections.matte = SdfPathExpression("/World/B/Mesh");
    filter->SetCollections(collections);

    EXPECT_FALSE(hasMaterial(filter, kMeshB));
    EXPECT_FALSE(hasMaterial(filter, kSubsetB));
    EXPECT_TRUE(hasMaterial(filter, kMeshA));
    EXPECT_TRUE(hasMaterial(filter, kSubsetA));
    // VP2 only looks at the materials of subsets when it first draws the mesh:
    // the mesh is removed and added back with its subsets.
    EXPECT_EQ(recorder.removed, std::set<SdfPath> { kMeshB });
    EXPECT_EQ(recorder.added, (std::set<SdfPath> { kMeshB, kSubsetB }));
    EXPECT_EQ(recorder.dirtied.count(kMeshA), 0u);
    EXPECT_EQ(recorder.dirtied.count(kSubsetA), 0u);

    // The subset is not itself drawn in the matte colour: the mesh is.
    EXPECT_EQ(displayColor(filter, kSubsetB), GfVec3f(1.0f, 0.0f, 0.0f));

    // Clearing gives the material back, and says so.
    recorder.Clear();
    filter->SetCollections(everythingVisible());
    EXPECT_TRUE(hasMaterial(filter, kSubsetB));
    EXPECT_EQ(recorder.removed, std::set<SdfPath> { kMeshB });
    EXPECT_EQ(recorder.added, (std::set<SdfPath> { kMeshB, kSubsetB }));

    // A mesh without subsets is only told to look again.
    recorder.Clear();
    collections.matte = SdfPathExpression("/World/C/Mesh");
    filter->SetCollections(collections);
    EXPECT_TRUE(recorder.removed.empty());
    EXPECT_TRUE(recorder.added.empty());
    EXPECT_TRUE(recorder.Dirtied(kMeshC, HdMaterialBindingsSchema::GetDefaultLocator()));

    filter->RemoveObserver(HdSceneIndexObserverPtr(&recorder));
}

TEST(HdVP2RenderPassSceneIndex, maskedInstanceIsFilteredByItsOwnPath)
{
    // An instance is one thing: only its own path counts, not the paths of
    // what is inside it.
    HdVP2RenderPassSceneIndexRefPtr filter
        = HdVP2RenderPassSceneIndex::New(makeInstancedScene(false));
    filter->SetNativeInstanceFns(
        [](const SdfPath& path) { return path.HasPrefix(kNativeInstancer); },
        [](const SdfPath& instancer, const SdfPath&, size_t) {
            return instancer == kNativeInstancer
                ? SdfPathVector { kInstanceA, kInstanceB, kInstanceC }
                : SdfPathVector();
        });

    // Something inside the instance is in the collection, the instance is not:
    // the whole instance is hidden.
    HdVP2RenderPassCollections collections = everythingVisible();
    collections.renderVisibility = SdfPathExpression("/World/A// /World/B/Instance/Geom//");
    filter->SetCollections(collections);
    EXPECT_EQ(drawnInstances(filter, kNativeInstancer), (std::vector<bool> { true, false, false }));

    // The instance is in the collection, something inside it is not: the whole
    // instance is shown.
    collections.renderVisibility = SdfPathExpression("// - /World/B/Instance/Geom//");
    filter->SetCollections(collections);
    EXPECT_EQ(drawnInstances(filter, kNativeInstancer), (std::vector<bool> { true, true, true }));
}

TEST(HdVP2RenderPassSceneIndex, removedInstanceIsFilteredByItsOwnPath)
{
    // The same ahead of instancing, where the instance is a prim.
    HdRetainedSceneIndexRefPtr scene = makeScene();
    scene->AddPrims({ { kInstanceB,
                        TfToken(),
                        HdRetainedContainerDataSource::New(
                            UsdImagingUsdPrimInfoSchema::GetSchemaToken(),
                            UsdImagingUsdPrimInfoSchema::Builder()
                                .SetNiPrototypePath(HdRetainedTypedSampledDataSource<SdfPath>::New(
                                    SdfPath("/__Prototype_1")))
                                .Build()) } });

    HdVP2RenderPassSceneIndexRefPtr filter = HdVP2RenderPassSceneIndex::New(scene);
    filter->SetFiltersBeforeInstancing(true);

    HdVP2RenderPassCollections collections = everythingVisible();
    collections.renderVisibility = SdfPathExpression("/World/A// /World/B/Instance/Geom//");
    filter->SetCollections(collections);
    EXPECT_FALSE(exists(filter, kInstanceB));

    collections.renderVisibility = SdfPathExpression("// - /World/B/Instance/Geom//");
    filter->SetCollections(collections);
    EXPECT_TRUE(exists(filter, kInstanceB));
}

TEST(HdVP2RenderPassResolver, collectionThePrimDoesNotHave)
{
    // Not every version of UsdRenderPass has the four collections. A prim
    // without them stands for a pass of such a version.
    UsdStageRefPtr stage = makeStage();
    const UsdPrim  bare = stage->GetPrimAtPath(kWorld);
    ASSERT_FALSE(UsdCollectionAPI(bare, kCameraVisibility));

    // Nobody authored it: what it defaults to where it exists.
    EXPECT_EQ(
        HdVP2RenderPassResolver::ComputeCollectionExpression(bare, kRenderVisibility),
        SdfPathExpression::Everything());
    EXPECT_EQ(
        HdVP2RenderPassResolver::ComputeCollectionExpression(bare, kCameraVisibility),
        SdfPathExpression::Everything());
    EXPECT_TRUE(HdVP2RenderPassResolver::ComputeCollectionExpression(bare, kPrune).IsEmpty());
    EXPECT_TRUE(HdVP2RenderPassResolver::ComputeCollectionExpression(bare, kMatte).IsEmpty());

    // Everything is then shown.
    HdVP2RenderPassSceneIndexRefPtr filter = HdVP2RenderPassSceneIndex::New(makeScene());
    HdVP2RenderPassCollections      collections;
    collections.active = true;
    collections.renderVisibility
        = HdVP2RenderPassResolver::ComputeCollectionExpression(bare, kRenderVisibility);
    collections.cameraVisibility
        = HdVP2RenderPassResolver::ComputeCollectionExpression(bare, kCameraVisibility);
    filter->SetCollections(collections);
    for (const SdfPath& path : { kMeshA, kMeshB, kMeshC }) {
        EXPECT_TRUE(isVisible(filter, path));
    }

    // One the prim has, and that includes nothing, still hides everything.
    const UsdPrim pass = stage->GetPrimAtPath(kPass);
    collection(stage, kCameraVisibility).CreateIncludeRootAttr().Set(false);
    EXPECT_TRUE(
        HdVP2RenderPassResolver::ComputeCollectionExpression(pass, kCameraVisibility).IsEmpty());
}
