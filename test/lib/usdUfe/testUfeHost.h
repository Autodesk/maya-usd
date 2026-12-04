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
#ifndef USDUFE_TEST_UFE_HOST_H
#define USDUFE_TEST_UFE_HOST_H

#include <usdUfe/ufe/UsdSceneItem.h>

#include <pxr/usd/usd/stage.h>

#include <ufe/observer.h>
#include <ufe/path.h>

#include <gtest/gtest.h>

#include <memory>
#include <string>
#include <vector>

// Minimal DCC host to exercise usdUfe through UFE without Maya: a single USD
// stage is exposed to UFE under the "|host|stage" gateway path, the same way a
// DCC (Maya proxy shape, 3ds Max USD stage object) exposes its stages. Unlike
// the other usdUfe tests, the UFE scene exists, so notifications can be checked.
namespace UsdUfeTest {

//! Initialize UFE and usdUfe for the test host. Safe to call more than once.
void initializeHost();

//! Make the argument stage the one exposed by the host (nullptr to clear).
//! Its local layer stack (root, session and their sub-layers) is made undoable,
//! as a DCC does, so add sub-layers before calling this.
void setStage(const PXR_NS::UsdStageRefPtr& stage);

//! UFE path of the host gateway item holding the stage.
Ufe::Path gatewayPath();

//! Alternate gateway path to the same stage, whose string starts with '/'.
Ufe::Path slashGatewayPath();

//! UFE path of the USD prim at the argument path in the host stage.
Ufe::Path usdPath(const std::string& primPath);

//! Create the USD scene item for the argument prim path in the host stage.
UsdUfe::UsdSceneItem::Ptr usdItem(const std::string& primPath);

//! Records the UFE ObjectAdd notifications it receives.
class ObjectAddRecorder : public Ufe::Observer
{
public:
    void operator()(const Ufe::Notification& notification) override;

    std::vector<Ufe::Path> added;
    //! USD type of each added prim when it was notified, empty if not a USD prim.
    std::vector<std::string> addedTypes;
};

//! Observes the UFE scene for the lifetime of the object.
class ScopedObjectAddRecorder
{
public:
    ScopedObjectAddRecorder();
    ~ScopedObjectAddRecorder();

    const std::vector<Ufe::Path>&   added() const { return _recorder->added; }
    const std::vector<std::string>& addedTypes() const { return _recorder->addedTypes; }

private:
    std::shared_ptr<ObjectAddRecorder> _recorder;
};

//! Fixture giving each test a fresh host stage built from usda content.
class UfeHostTest : public ::testing::Test
{
protected:
    static void SetUpTestSuite() { initializeHost(); }
    void        TearDown() override { setStage(nullptr); }

    //! Create an in-memory stage from the given root and session layer content,
    //! and expose it through the host.
    PXR_NS::UsdStageRefPtr
    makeStage(const std::string& rootUsda, const std::string& sessionUsda = std::string());
};

} // namespace UsdUfeTest

#endif // USDUFE_TEST_UFE_HOST_H
