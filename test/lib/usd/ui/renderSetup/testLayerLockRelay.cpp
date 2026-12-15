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

#include <mayaUsdUI/ui/layerLockRelay.h>
#include <usdLayerEditor/lib/layerLocking.h>

#include <pxr/usd/sdf/layer.h>

#include <QtCore/QCoreApplication>
#include <gtest/gtest.h>

#include <memory>

PXR_NAMESPACE_USING_DIRECTIVE

using MayaUsdRenderSetup::LayerLockRelay;

class LayerLockRelayTest : public ::testing::Test
{
protected:
    static void SetUpTestSuite()
    {
        if (!QCoreApplication::instance()) {
            static int   argc = 1;
            static char  arg0[] = "testLayerLockRelay";
            static char* argv[] = { arg0, nullptr };
            _ownedApp = std::make_unique<QCoreApplication>(argc, argv);
        }
    }

    static void TearDownTestSuite() { _ownedApp.reset(); }

    void SetUp() override
    {
        QObject::connect(&relay, &LayerLockRelay::layerLockChanged, [this]() { ++count; });
    }

    void TearDown() override
    {
        UsdLayerEditor::forgetLockedLayers();
        UsdLayerEditor::forgetSystemLockedLayers();
    }

    LayerLockRelay relay;
    int            count = 0;

private:
    static std::unique_ptr<QCoreApplication> _ownedApp;
};

std::unique_ptr<QCoreApplication> LayerLockRelayTest::_ownedApp;

TEST_F(LayerLockRelayTest, LockNoticeEmitsAfterEventLoop)
{
    const SdfLayerRefPtr layer = SdfLayer::CreateAnonymous();

    UsdLayerEditor::lockLayer("", layer, UsdLayerEditor::LayerLock_Locked, false);
    EXPECT_EQ(count, 0);

    QCoreApplication::processEvents();
    EXPECT_EQ(count, 1);

    UsdLayerEditor::lockLayer("", layer, UsdLayerEditor::LayerLock_Unlocked, false);
    EXPECT_EQ(count, 1);

    QCoreApplication::processEvents();
    EXPECT_EQ(count, 2);
}

TEST_F(LayerLockRelayTest, CoalescesNoticesInOnePass)
{
    const SdfLayerRefPtr layerA = SdfLayer::CreateAnonymous();
    const SdfLayerRefPtr layerB = SdfLayer::CreateAnonymous();

    UsdLayerEditor::lockLayer("", layerA, UsdLayerEditor::LayerLock_Locked, false);
    UsdLayerEditor::lockLayer("", layerB, UsdLayerEditor::LayerLock_Locked, false);
    UsdLayerEditor::lockLayer("", layerA, UsdLayerEditor::LayerLock_SystemLocked, false);
    EXPECT_EQ(count, 0);

    QCoreApplication::processEvents();
    EXPECT_EQ(count, 1);

    QCoreApplication::processEvents();
    EXPECT_EQ(count, 1);
}

TEST_F(LayerLockRelayTest, NoSignalWithoutRealTransition)
{
    const SdfLayerRefPtr layer = SdfLayer::CreateAnonymous();

    UsdLayerEditor::lockLayer("", layer, UsdLayerEditor::LayerLock_Unlocked, false);
    QCoreApplication::processEvents();
    EXPECT_EQ(count, 0);

    UsdLayerEditor::lockLayer("", layer, UsdLayerEditor::LayerLock_Locked, false);
    QCoreApplication::processEvents();
    ASSERT_EQ(count, 1);

    count = 0;
    UsdLayerEditor::lockLayer("", layer, UsdLayerEditor::LayerLock_Locked, false);
    QCoreApplication::processEvents();
    EXPECT_EQ(count, 0);
}

TEST_F(LayerLockRelayTest, DestroyedRelayIgnoresNotices)
{
    const SdfLayerRefPtr layer = SdfLayer::CreateAnonymous();

    int  destroyedCount = 0;
    auto temporary = std::make_unique<LayerLockRelay>();
    QObject::connect(temporary.get(), &LayerLockRelay::layerLockChanged, [&destroyedCount]() {
        ++destroyedCount;
    });

    UsdLayerEditor::lockLayer("", layer, UsdLayerEditor::LayerLock_Locked, false);
    temporary.reset();
    QCoreApplication::processEvents();
    EXPECT_EQ(destroyedCount, 0);
}
