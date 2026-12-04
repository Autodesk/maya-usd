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
#include "testUfeHost.h"

#include <usdUfe/ufe/Global.h>
#include <usdUfe/ufe/Utils.h>
#include <usdUfe/undo/UsdUndoManager.h>

#include <pxr/base/tf/notice.h>
#include <pxr/usd/sdf/layer.h>
#include <pxr/usd/sdf/path.h>

#include <ufe/globalSelection.h>
#include <ufe/hierarchy.h>
#include <ufe/observableSelection.h>
#include <ufe/pathString.h>
#include <ufe/runTimeMgr.h>
#include <ufe/scene.h>
#include <ufe/sceneNotification.h>

PXR_NAMESPACE_USING_DIRECTIVE

namespace {

class TestScene : public Ufe::Scene
{
public:
    TestScene() = default;
};

Ufe::Rtid      g_hostRtid = 0;
UsdStageRefPtr g_stage;
TfNotice::Key  g_stageKey;
const char     kHostSeparator = '|';
const char     kUsdSeparator = '/';
constexpr char kHostRunTimeName[] = "UsdUfeTestHost";

Ufe::PathSegment gatewaySegment()
{
    return Ufe::PathSegment("|host|stage", g_hostRtid, kHostSeparator);
}

// Same stage, for a host whose path strings start with '/', like USD-only paths.
Ufe::PathSegment slashGatewaySegment()
{
    return Ufe::PathSegment("/host/stage", g_hostRtid, kUsdSeparator);
}

bool isHostStage(const UsdStageWeakPtr& stage)
{
    return g_stage && stage && get_pointer(stage) == get_pointer(g_stage);
}

UsdStageWeakPtr hostGetStage(const Ufe::Path& path)
{
    const auto& segments = path.getSegments();
    if (!g_stage || segments.empty())
        return {};
    if (!(segments[0] == gatewaySegment()) && !(segments[0] == slashGatewaySegment()))
        return {};
    return g_stage;
}

Ufe::Path hostStagePath(UsdStageWeakPtr stage)
{
    return isHostStage(stage) ? UsdUfeTest::gatewayPath() : Ufe::Path();
}

UsdPrim hostUfePathToPrim(const Ufe::Path& path)
{
    const auto stage = hostGetStage(path);
    if (!stage)
        return {};

    const auto& segments = path.getSegments();
    return segments.size() == 1U
        ? stage->GetPseudoRoot()
        : stage->GetPrimAtPath(SdfPath(segments[1].string()).GetPrimPath());
}

UsdTimeCode hostTime(const Ufe::Path&) { return UsdTimeCode::Default(); }

} // namespace

namespace UsdUfeTest {

void initializeHost()
{
    if (g_hostRtid != 0)
        return;

    Ufe::Scene::initializeInstance(std::make_shared<TestScene>());
    Ufe::GlobalSelection::initializeInstance(std::make_shared<Ufe::ObservableSelection>());

    g_hostRtid = Ufe::RunTimeMgr::instance().register_(kHostRunTimeName, {});
    Ufe::PathString::registerPathComponentSeparator(g_hostRtid, kHostSeparator);

    UsdUfe::DCCFunctions dccFunctions;
    dccFunctions.stageAccessorFn = hostGetStage;
    dccFunctions.stagePathAccessorFn = hostStagePath;
    dccFunctions.ufePathToPrimFn = hostUfePathToPrim;
    dccFunctions.timeAccessorFn = hostTime;

    const auto usdRtid = UsdUfe::initialize(dccFunctions, UsdUfe::Handlers());
    Ufe::PathString::registerPathComponentSeparator(usdRtid, kUsdSeparator);
}

void setStage(const UsdStageRefPtr& stage)
{
    if (g_stage)
        TfNotice::Revoke(g_stageKey);

    g_stage = stage;

    if (!g_stage)
        return;

    for (const SdfLayerHandle& layer : g_stage->GetLayerStack(/*includeSessionLayers=*/true))
        UsdUfe::UsdUndoManager::instance().trackLayerStates(layer);

    // Listen to the stage so that the USD-driven UFE notifications are sent,
    // as they would be in a DCC.
    g_stageKey = UsdUfe::registerStage(g_stage);
}

Ufe::Path gatewayPath() { return Ufe::Path(gatewaySegment()); }

Ufe::Path slashGatewayPath() { return Ufe::Path(slashGatewaySegment()); }

Ufe::Path usdPath(const std::string& primPath)
{
    return gatewayPath() + Ufe::PathSegment(primPath, UsdUfe::getUsdRunTimeId(), kUsdSeparator);
}

UsdUfe::UsdSceneItem::Ptr usdItem(const std::string& primPath)
{
    return UsdUfe::downcast(Ufe::Hierarchy::createItem(usdPath(primPath)));
}

void ObjectAddRecorder::operator()(const Ufe::Notification& notification)
{
    const auto objectAdd = dynamic_cast<const Ufe::ObjectAdd*>(&notification);
    if (!objectAdd)
        return;

    added.push_back(objectAdd->changedPath());
    const auto usdItem = UsdUfe::downcast(objectAdd->item());
    addedTypes.push_back(usdItem ? usdItem->prim().GetTypeName().GetString() : std::string());
}

ScopedObjectAddRecorder::ScopedObjectAddRecorder()
    : _recorder(std::make_shared<ObjectAddRecorder>())
{
    Ufe::Scene::instance().addObserver(_recorder);
}

ScopedObjectAddRecorder::~ScopedObjectAddRecorder()
{
    Ufe::Scene::instance().removeObserver(_recorder);
}

UsdStageRefPtr UfeHostTest::makeStage(const std::string& rootUsda, const std::string& sessionUsda)
{
    UsdStageRefPtr stage = UsdStage::CreateInMemory();
    EXPECT_TRUE(stage->GetRootLayer()->ImportFromString("#usda 1.0\n" + rootUsda));
    if (!sessionUsda.empty()) {
        EXPECT_TRUE(stage->GetSessionLayer()->ImportFromString("#usda 1.0\n" + sessionUsda));
    }
    setStage(stage);
    return stage;
}

} // namespace UsdUfeTest
