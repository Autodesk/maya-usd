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

#include "renderSetupTestUtils.h"

#include <mayaUsd/base/tokens.h>
#include <mayaUsdUI/ui/childProcesses.h>
#include <mayaUsdUI/ui/mayaBatchRender.h>
#include <mayaUsdUI/ui/mayaBatchRenderAllHandler.h>
#include <mayaUsdUI/ui/mayaBatchRenderHandler.h>
#include <mayaUsdUI/ui/mayaBatchRenderQueue.h>

#include <pxr/usd/sdf/layer.h>
#include <pxr/usd/usd/stage.h>

#include <maya/MFileIO.h>
#include <maya/MGlobal.h>
#include <maya/MMessage.h>
#include <maya/MSceneMessage.h>
#include <ufe/pathString.h>

#include <AdskUsdRenderSetup/RenderLayerManager.h>
#include <gtest/gtest.h>

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

PXR_NAMESPACE_USING_DIRECTIVE

using namespace RenderSetupTest;
using AdskUsdRenderSetup::RenderDescription;
using AdskUsdRenderSetup::RenderLayerManager;
using MayaUsdRenderSetup::MayaBatchRenderAllHandler;
using MayaUsdRenderSetup::MayaBatchRenderHandler;
using MayaUsdRenderSetup::MayaBatchRenderQueue;

class MayaBatchRenderHandlerTest : public ::testing::Test
{
protected:
    void SetUp() override
    {
        resetScene();
        stage = createProxyShapeStage();
        ASSERT_TRUE(stage);
        manager().attach(stage);
    }

    void TearDown() override
    {
        manager().detach(stage);
        for (const auto& layerFile : layerFiles) {
            std::error_code ignored;
            std::filesystem::remove(layerFile, ignored);
        }
    }

    static RenderLayerManager& manager() { return RenderLayerManager::instance(); }

    //! Adds a render layer saved to a temporary file, removed on tear down.
    SdfLayerRefPtr addFileRenderLayer(const std::string& name, bool bindRenderPass = true)
    {
        layerFiles.push_back(
            std::filesystem::temp_directory_path()
            / ("testMayaBatchRenderHandler" + name + ".usda"));
        SdfLayerRefPtr layer = SdfLayer::CreateNew(layerFiles.back().string());
        if (layer) {
            EXPECT_EQ(manager().addRenderLayer(stage, layer, name, bindRenderPass), name);
        }
        return layer;
    }

    //! The -activeRenderDescription option escaped for a MEL string, in the format
    //! MayaRenderSetupHost::setActiveRenderDescription writes.
    std::string activeRenderDescriptionOption(const std::string& passPath) const
    {
        return "-activeRenderDescription \\\""
            + Ufe::PathString::string(MayaUsd::ufe::stagePath(stage)) + "," + passPath + "\\\"";
    }

    static std::string forwardSlashes(std::string path)
    {
        std::replace(path.begin(), path.end(), '\\', '/');
        return path;
    }

    UsdStageRefPtr                     stage;
    std::vector<std::filesystem::path> layerFiles;
};

TEST_F(MayaBatchRenderHandlerTest, NoActiveRenderLayerGivesNoOptions)
{
    manager().createRenderLayer(stage, "Beauty");

    EXPECT_TRUE(MayaBatchRenderHandler::sessionLayerRenderOptions(stage).empty());
}

TEST_F(MayaBatchRenderHandlerTest, AnonymousActiveRenderLayerGivesNoOptions)
{
    const std::string name = manager().createRenderLayer(stage, "Beauty");
    manager().setActiveRenderLayer(stage, name);
    ASSERT_TRUE(manager().getActiveRenderLayer(stage));

    EXPECT_TRUE(MayaBatchRenderHandler::sessionLayerRenderOptions(stage).empty());
}

TEST_F(MayaBatchRenderHandlerTest, FileActiveRenderLayerGivesSessionLayerOptions)
{
    SdfLayerRefPtr layer = addFileRenderLayer("Beauty");
    ASSERT_TRUE(layer);
    manager().setActiveRenderLayer(stage, "Beauty");
    ASSERT_TRUE(manager().getActiveRenderLayer(stage));

    const std::string expectedPath = forwardSlashes(layer->GetRealPath());
    const std::string expectedStage = Ufe::PathString::string(MayaUsd::ufe::stagePath(stage));
    ASSERT_FALSE(expectedStage.empty());

    EXPECT_EQ(
        MayaBatchRenderHandler::sessionLayerRenderOptions(stage),
        "-sessionLayer \\\"" + expectedPath + "\\\" -sessionLayerStage \\\"" + expectedStage
            + "\\\"");
}

TEST_F(MayaBatchRenderHandlerTest, NullStageGivesNoOptions)
{
    EXPECT_TRUE(MayaBatchRenderHandler::sessionLayerRenderOptions(nullptr).empty());
}

TEST_F(MayaBatchRenderHandlerTest, DisplayNameNamesTheActiveRenderLayer)
{
    const std::string name = manager().createRenderLayer(stage, "Beauty");
    manager().setActiveRenderLayer(stage, name);

    EXPECT_EQ(
        MayaBatchRenderHandler::displayNameFor(
            RenderDescription { stage, SdfPath("/Render/Settings") }),
        "Batch render Beauty");
}

TEST_F(MayaBatchRenderHandlerTest, DisplayNameKeepsANonAsciiRenderSettingName)
{
    // Render layer names are ASCII identifiers, but prim names can be UTF-8: "Beaute" with
    // U+00E9.
    const SdfPath settings("/Render/Beaut\xC3\xA9");
    ASSERT_FALSE(settings.IsEmpty());

    EXPECT_EQ(
        MayaBatchRenderHandler::displayNameFor(RenderDescription { stage, settings }),
        "Batch render Beaut\xC3\xA9");
}

TEST_F(MayaBatchRenderHandlerTest, DisplayNameNamesTheRenderSettingWithoutActiveRenderLayer)
{
    manager().createRenderLayer(stage, "Beauty");

    EXPECT_EQ(
        MayaBatchRenderHandler::displayNameFor(
            RenderDescription { stage, SdfPath("/Render/Settings") }),
        "Batch render Settings");
}

TEST_F(MayaBatchRenderHandlerTest, DisplayNameWithoutTargetIsPlain)
{
    EXPECT_EQ(MayaBatchRenderHandler::displayNameFor(RenderDescription {}), "Batch render");
}

TEST_F(MayaBatchRenderHandlerTest, RenderAllCommandsCoverRenderableLayersWithAFile)
{
    SdfLayerRefPtr first = addFileRenderLayer("First");
    SdfLayerRefPtr skipped = addFileRenderLayer("Skipped");
    SdfLayerRefPtr second = addFileRenderLayer("Second");
    SdfLayerRefPtr noPass = addFileRenderLayer("Third", false);
    ASSERT_TRUE(first && skipped && second && noPass);
    manager().setIncludedInRender(stage, "Skipped", false);
    manager().createRenderLayer(stage, "Anonymous");
    const SdfPath firstPass("/Render/FirstPass");
    manager().bindRenderPass(stage, "First", firstPass);

    const std::vector<MString> commands
        = MayaBatchRenderAllHandler::buildBatchRenderCommands(stage);

    // Third has no pass, so it would render whatever description the scene saved.
    ASSERT_EQ(commands.size(), 2u);
    const std::string firstCommand = commands[0].asChar();
    const std::string secondCommand = commands[1].asChar();
    EXPECT_EQ(firstCommand.rfind("batchRender ", 0), 0u);
    EXPECT_EQ(secondCommand.rfind("batchRender ", 0), 0u);
    const std::string firstSession
        = "-sessionLayer \\\"" + forwardSlashes(first->GetRealPath()) + "\\\"";
    const std::string secondSession
        = "-sessionLayer \\\"" + forwardSlashes(second->GetRealPath()) + "\\\"";
    EXPECT_NE(firstCommand.find(firstSession), std::string::npos);
    EXPECT_NE(secondCommand.find(secondSession), std::string::npos);

    // Each layer renders its own pass, and the flag precedes the other Render flags.
    const std::string firstActive = activeRenderDescriptionOption(firstPass.GetString());
    const std::string secondActive
        = activeRenderDescriptionOption(AdskUsdRenderSetup::kDefaultRenderPassPath);
    ASSERT_NE(firstActive, secondActive);
    ASSERT_NE(firstCommand.find(firstActive), std::string::npos);
    ASSERT_NE(secondCommand.find(secondActive), std::string::npos);
    EXPECT_LT(firstCommand.find(firstActive), firstCommand.find(firstSession));
    EXPECT_LT(secondCommand.find(secondActive), secondCommand.find(secondSession));
    EXPECT_EQ(firstCommand.find(secondActive), std::string::npos);
    EXPECT_EQ(secondCommand.find(firstActive), std::string::npos);
}

TEST_F(MayaBatchRenderHandlerTest, RenderAllCoversASavedRenderLayerThatIsNotLoaded)
{
    SdfLayerRefPtr layer = addFileRenderLayer("Unloaded");
    ASSERT_TRUE(layer);
    ASSERT_TRUE(layer->Save());
    const std::string identifier = layer->GetIdentifier();
    const std::string expectedSession
        = "-sessionLayer \\\"" + forwardSlashes(layer->GetRealPath()) + "\\\"";
    // An inactive render layer is not part of the stage, so nothing keeps it loaded.
    layer.Reset();
    ASSERT_FALSE(SdfLayer::Find(identifier));

    const std::vector<MString> commands
        = MayaBatchRenderAllHandler::buildBatchRenderCommands(stage);

    ASSERT_EQ(commands.size(), 1u);
    EXPECT_NE(std::string(commands[0].asChar()).find(expectedSession), std::string::npos);
}

TEST_F(MayaBatchRenderHandlerTest, RenderAllPassesANonAsciiRenderLayerPath)
{
    // U+6E32 in UTF-8, outside most locale code pages.
    layerFiles.push_back(
        std::filesystem::temp_directory_path()
        / std::filesystem::u8path("testMayaBatchRenderHandler\xE6\xB8\xB2.usda"));
    SdfLayerRefPtr layer = SdfLayer::CreateNew(layerFiles.back().u8string());
    ASSERT_TRUE(layer);
    ASSERT_EQ(manager().addRenderLayer(stage, layer, "NonAscii", true), "NonAscii");

    const std::vector<MString> commands
        = MayaBatchRenderAllHandler::buildBatchRenderCommands(stage);

    ASSERT_EQ(commands.size(), 1u);
    const std::string expectedSession
        = "-sessionLayer \\\"" + forwardSlashes(layer->GetRealPath()) + "\\\"";
    EXPECT_NE(std::string(commands[0].asUTF8()).find(expectedSession), std::string::npos);
}

TEST_F(MayaBatchRenderHandlerTest, RenderAllCommandsRenderTheSceneCopy)
{
    SdfLayerRefPtr first = addFileRenderLayer("First");
    SdfLayerRefPtr second = addFileRenderLayer("Second");
    ASSERT_TRUE(first && second);

    const std::vector<MString> commands
        = MayaBatchRenderAllHandler::buildBatchRenderCommands(stage, "C:/scenes/copy__1.ma");

    ASSERT_EQ(commands.size(), 2u);
    for (const MString& command : commands) {
        EXPECT_EQ(
            std::string(command.asChar())
                .rfind("batchRender -filename \"C:/scenes/copy__1.ma\" ", 0),
            0u);
    }
}

TEST_F(MayaBatchRenderHandlerTest, SceneCopyIsWrittenNextToTheScene)
{
    const std::string copyPath = MayaBatchRenderAllHandler::getSceneCopyPath();
    ASSERT_FALSE(copyPath.empty());
    const std::filesystem::path copy(copyPath);
    const std::filesystem::path scene(MFileIO::currentFile().asChar());
    EXPECT_EQ(copy.parent_path(), scene.parent_path());
    int processId = 0;
    MGlobal::executeCommand("getpid", processId);
    EXPECT_EQ(
        copy.stem().string(), scene.stem().string() + "__renderAll__" + std::to_string(processId));
    EXPECT_FALSE(copy.extension().empty());

    layerFiles.push_back(copy);
    ASSERT_TRUE(MayaBatchRenderAllHandler::exportSceneCopy(copyPath));
    EXPECT_TRUE(std::filesystem::exists(copy));
}

// The flag as Maya's export callbacks that keep Render Setup nodes and AOVs read it: they are
// Python, reading os.environ.
static std::string batchRenderExportFlag()
{
    return MGlobal::executePythonCommandStringResult(
               "__import__('os').environ.get('MAYA_BATCH_RENDER_EXPORT', '')")
        .asChar();
}

TEST_F(MayaBatchRenderHandlerTest, SceneCopyIsExportedForBatchRender)
{
    std::string       flagDuringExport;
    MStatus           status;
    const MCallbackId callbackId = MSceneMessage::addCallback(
        MSceneMessage::kBeforeExport,
        [](void* clientData) { *static_cast<std::string*>(clientData) = batchRenderExportFlag(); },
        &flagDuringExport,
        &status);
    ASSERT_TRUE(status);

    const std::string copyPath = MayaBatchRenderAllHandler::getSceneCopyPath();
    ASSERT_FALSE(copyPath.empty());
    layerFiles.push_back(copyPath);
    const bool exported = MayaBatchRenderAllHandler::exportSceneCopy(copyPath);
    MMessage::removeCallback(callbackId);

    ASSERT_TRUE(exported);
    EXPECT_EQ(flagDuringExport, "1");
    EXPECT_EQ(batchRenderExportFlag(), "");
}

TEST_F(MayaBatchRenderHandlerTest, SceneCopyOverwritesAnExistingCopy)
{
    const std::string copyPath = MayaBatchRenderAllHandler::getSceneCopyPath();
    ASSERT_FALSE(copyPath.empty());
    layerFiles.push_back(copyPath);
    ASSERT_TRUE(MayaBatchRenderAllHandler::exportSceneCopy(copyPath));

    EXPECT_TRUE(MayaBatchRenderAllHandler::exportSceneCopy(copyPath));
}

TEST_F(MayaBatchRenderHandlerTest, SceneCopyOfANonAsciiSceneIsExported)
{
    // U+00E9 in UTF-8.
    const std::string sceneName = "testMayaBatchRenderHandler\xC3\xA9";
    const std::string scenePath
        = (std::filesystem::temp_directory_path() / std::filesystem::u8path(sceneName + ".ma"))
              .generic_u8string();
    MString scene;
    scene.setUTF8(scenePath.c_str());
    ASSERT_TRUE(MFileIO::setCurrentFile(scene));
    // Maya keeps the scene name in the locale code page.
    if (MFileIO::currentFile().asUTF8() != scenePath) {
        GTEST_SKIP() << "The locale code page has no U+00E9.";
    }

    const std::string copyPath = MayaBatchRenderAllHandler::getSceneCopyPath();
    ASSERT_FALSE(copyPath.empty());
    const std::filesystem::path copy = std::filesystem::u8path(copyPath);
    layerFiles.push_back(copy);
    EXPECT_EQ(copy.stem().u8string().rfind(sceneName + "__", 0), 0u) << copyPath;

    ASSERT_TRUE(MayaBatchRenderAllHandler::exportSceneCopy(copyPath));
    EXPECT_TRUE(std::filesystem::exists(copy));
}

TEST_F(MayaBatchRenderHandlerTest, RenderAllWithNothingRenderableGivesNoCommands)
{
    manager().createRenderLayer(stage, "Anonymous");
    SdfLayerRefPtr excluded = addFileRenderLayer("Excluded");
    ASSERT_TRUE(excluded);
    manager().setIncludedInRender(stage, "Excluded", false);

    EXPECT_TRUE(MayaBatchRenderAllHandler::buildBatchRenderCommands(stage).empty());
    EXPECT_TRUE(MayaBatchRenderAllHandler::buildBatchRenderCommands(nullptr).empty());
}

// Windows file names cannot contain a quote.
#ifndef _WIN32
TEST_F(MayaBatchRenderHandlerTest, RenderLayerWithAQuoteInItsPathIsNotPassed)
{
    SdfLayerRefPtr plain = addFileRenderLayer("Plain");
    ASSERT_TRUE(plain);
    layerFiles.push_back(
        std::filesystem::temp_directory_path() / "testMayaBatchRenderHandler\"Quote.usda");
    SdfLayerRefPtr quoted = SdfLayer::CreateNew(layerFiles.back().string());
    ASSERT_TRUE(quoted);
    ASSERT_EQ(manager().addRenderLayer(stage, quoted, "Quote", true), "Quote");
    manager().setActiveRenderLayer(stage, "Quote");

    const std::vector<MString> commands
        = MayaBatchRenderAllHandler::buildBatchRenderCommands(stage);
    ASSERT_EQ(commands.size(), 1u);
    EXPECT_NE(
        std::string(commands[0].asChar()).find(forwardSlashes(plain->GetRealPath())),
        std::string::npos);
    EXPECT_TRUE(MayaBatchRenderHandler::sessionLayerRenderOptions(stage).empty());
}
#endif

namespace {

// MEL command starting a 30 second child process of this process, standing in for the
// batch process batchRender spawns.
MString spawnChildCommand()
{
#ifdef _WIN32
    const char* args = "['ping', '-n', '30', '127.0.0.1']";
#else
    const char* args = "['sleep', '30']";
#endif
    return MString("python(\"import subprocess, __main__; "
                   "vars(__main__).setdefault('batchRenderQueueTestChildren', []).append("
                   "subprocess.Popen(")
        + args + ", stdout=subprocess.DEVNULL))\")";
}

int childCount()
{
    int count = 0;
    MGlobal::executePythonCommand(
        "len(vars(__import__('__main__')).get('batchRenderQueueTestChildren', []))", count);
    return count;
}

// Whether every child spawned exits within a few seconds.
bool childrenExit()
{
    return MGlobal::executePythonCommandStringResult(
               "str(all(child.wait(10) is not None for child in "
               "vars(__import__('__main__')).get('batchRenderQueueTestChildren', [])))")
        == "True";
}

void killChildren()
{
    MGlobal::executePythonCommand(
        "import __main__\n"
        "for child in vars(__main__).pop('batchRenderQueueTestChildren', []):\n"
        "    child.kill()\n"
        "    child.wait()\n");
}

// PID of the child spawnChildCommand started last.
MayaUsdRenderSetup::ProcessId lastChildId()
{
    int id = 0;
    EXPECT_TRUE(MGlobal::executePythonCommand(
        "vars(__import__('__main__'))['batchRenderQueueTestChildren'][-1].pid", id));
    EXPECT_GT(id, 0);
    return static_cast<MayaUsdRenderSetup::ProcessId>(id);
}

} // namespace

class MayaBatchRenderQueueTest : public ::testing::Test
{
protected:
    void TearDown() override
    {
        MayaBatchRenderQueue::instance().clear();
        killChildren();
        for (const auto& sceneCopy : sceneCopies) {
            std::error_code ignored;
            std::filesystem::remove(sceneCopy, ignored);
        }
    }

    static MayaBatchRenderQueue& queue() { return MayaBatchRenderQueue::instance(); }

    //! Creates an empty scene copy in the temporary directory, removed on tear down.
    std::filesystem::path createSceneCopy(const std::string& name)
    {
        const std::filesystem::path path = std::filesystem::temp_directory_path() / name;
        std::ofstream { path };
        sceneCopies.push_back(path);
        EXPECT_TRUE(std::filesystem::exists(path));
        return path;
    }

    std::vector<std::filesystem::path> sceneCopies;
};

TEST_F(MayaBatchRenderQueueTest, OnlyCancellingOrStartingARenderStopsTheQueue)
{
    // The cancel procedure MayaHydra registers.
    EXPECT_TRUE(MayaBatchRenderQueue::stopsQueue("batchRender;\n"));
    EXPECT_TRUE(MayaBatchRenderQueue::stopsQueue(
        "batchRender \"-renderCommandOptions\" \"-interactive 1 -r HdStorm\";\n"));
    EXPECT_TRUE(MayaBatchRenderQueue::stopsQueue("batchRender -f \"C:/scene.mb\""));
    // The show procedure MayaHydra registers.
    EXPECT_FALSE(MayaBatchRenderQueue::stopsQueue("batchRender \"-showImage\" true;\n"));
    EXPECT_FALSE(
        MayaBatchRenderQueue::stopsQueue("batchRender \"-status\" \"-1111 5704 \\\"\";\n"));
    EXPECT_FALSE(MayaBatchRenderQueue::stopsQueue("print \"batchRender\""));
    // Flags inside the image path of a status report.
    EXPECT_FALSE(MayaBatchRenderQueue::stopsQueue(
        "batchRender \"-status\" \"50 5704 \\\"C:/images/shot-f 01.exr\\\"\";\n"));
    EXPECT_FALSE(MayaBatchRenderQueue::stopsQueue(
        "batchRender \"-status\" \"50 5704 \\\"C:/images/a -filename b.exr\\\"\";\n"));
}

TEST_F(MayaBatchRenderQueueTest, LaunchWithoutBatchProcessDropsPendingRenders)
{
    queue().start({ MString("print \"\""), MString("print \"\"") });
    EXPECT_EQ(queue().pendingCount(), 0u);
}

TEST_F(MayaBatchRenderQueueTest, SpawnedProcessHoldsPendingRenders)
{
    queue().start({ spawnChildCommand(), MString("print \"\"") });
    ASSERT_EQ(queue().pendingCount(), 1u);
}

TEST_F(MayaBatchRenderQueueTest, NewSceneDropsPendingRenders)
{
    queue().start({ spawnChildCommand(), MString("print \"\"") });
    ASSERT_EQ(queue().pendingCount(), 1u);

    MGlobal::executeCommand("file -force -new");
    EXPECT_EQ(queue().pendingCount(), 0u);
}

TEST_F(MayaBatchRenderQueueTest, SceneCopyLastsUntilTheQueueIsDone)
{
    const std::filesystem::path copy = createSceneCopy("testMayaBatchRenderQueueCopy.ma");

    queue().start({ spawnChildCommand() }, copy.string());
    // The last render still reads it.
    EXPECT_TRUE(std::filesystem::exists(copy));

    killChildren();
    queue().clear();
    EXPECT_FALSE(std::filesystem::exists(copy));
}

TEST_F(MayaBatchRenderQueueTest, ClearKeepsTheSceneCopyForTheRunningRender)
{
    const std::filesystem::path copy = createSceneCopy("testMayaBatchRenderQueueClearCopy.ma");

    queue().start({ spawnChildCommand(), MString("print \"\"") }, copy.string());
    queue().clear();
    EXPECT_FALSE(queue().isRunning());
    EXPECT_TRUE(std::filesystem::exists(copy));
}

TEST_F(MayaBatchRenderQueueTest, NewSceneKeepsTheSceneCopyForTheRunningRender)
{
    const std::filesystem::path copy = createSceneCopy("testMayaBatchRenderQueueNewSceneCopy.ma");

    queue().start({ spawnChildCommand(), MString("print \"\"") }, copy.string());
    ASSERT_EQ(queue().pendingCount(), 1u);

    MGlobal::executeCommand("file -force -new");
    EXPECT_EQ(queue().pendingCount(), 0u);
    // The running render still reads it.
    EXPECT_TRUE(std::filesystem::exists(copy));

    killChildren();
    queue().clear();
    EXPECT_FALSE(std::filesystem::exists(copy));
}

TEST_F(MayaBatchRenderQueueTest, CancelKillsTheRunningRenderAndDropsPendingRenders)
{
    const std::filesystem::path copy = createSceneCopy("testMayaBatchRenderQueueCancelCopy.ma");
    queue().start({ spawnChildCommand(), MString("print \"\"") }, copy.string());
    ASSERT_EQ(queue().pendingCount(), 1u);
    ASSERT_EQ(childCount(), 1);

    queue().cancel();
    EXPECT_EQ(queue().pendingCount(), 0u);
    EXPECT_TRUE(childrenExit());
    // Until the timer notices the exit, the killed render counts as running and keeps the copy.
    EXPECT_TRUE(queue().isRunning());
    EXPECT_TRUE(std::filesystem::exists(copy));

    queue().clear();
    EXPECT_FALSE(queue().isRunning());
    EXPECT_FALSE(std::filesystem::exists(copy));
}

TEST_F(MayaBatchRenderQueueTest, StartAfterCancelWaitsForTheCanceledRender)
{
    queue().start({ spawnChildCommand() });
    ASSERT_EQ(childCount(), 1);

    queue().cancel();
    queue().start({ spawnChildCommand() });
    // The timer starts it once Maya noticed the killed render exit.
    EXPECT_EQ(queue().pendingCount(), 1u);
    EXPECT_EQ(childCount(), 1);
    EXPECT_TRUE(queue().isRunning());
}

TEST_F(MayaBatchRenderQueueTest, RestartWithTheSameSceneCopyKeepsIt)
{
    const std::filesystem::path copy = createSceneCopy("testMayaBatchRenderQueueRestartCopy.ma");

    queue().start({ spawnChildCommand() }, copy.string());
    queue().start({ spawnChildCommand() }, copy.string());
    EXPECT_TRUE(std::filesystem::exists(copy));

    killChildren();
    queue().clear();
    EXPECT_FALSE(std::filesystem::exists(copy));
}

class ChildProcessesTest : public ::testing::Test
{
protected:
    void TearDown() override { killChildren(); }
};

TEST_F(ChildProcessesTest, SpawnedChildIsListed)
{
    ASSERT_TRUE(MGlobal::executeCommand(spawnChildCommand()));
    const auto ids = MayaUsdRenderSetup::getChildProcessIds();
    EXPECT_NE(std::find(ids.begin(), ids.end(), lastChildId()), ids.end());
}

TEST_F(ChildProcessesTest, TerminatedChildStopsRunning)
{
    ASSERT_TRUE(MGlobal::executeCommand(spawnChildCommand()));
    const auto process = MayaUsdRenderSetup::watchProcess(lastChildId());
    EXPECT_TRUE(MayaUsdRenderSetup::isProcessRunning(process));

    MayaUsdRenderSetup::terminateProcess(process);
    EXPECT_TRUE(childrenExit());
    EXPECT_FALSE(MayaUsdRenderSetup::isProcessRunning(process));
    MayaUsdRenderSetup::releaseProcess(process);
}

TEST_F(ChildProcessesTest, ReapedChildStopsRunning)
{
    ASSERT_TRUE(MGlobal::executeCommand(spawnChildCommand()));
    const auto process = MayaUsdRenderSetup::watchProcess(lastChildId());

    killChildren();
    EXPECT_FALSE(MayaUsdRenderSetup::isProcessRunning(process));
    MayaUsdRenderSetup::releaseProcess(process);
}

#ifdef _WIN32
// A new render all overwrites the scene copy the killed process may still hold open.
TEST_F(ChildProcessesTest, TerminatedChildHasExitedOnReturn)
{
    ASSERT_TRUE(MGlobal::executeCommand(spawnChildCommand()));
    const auto process = MayaUsdRenderSetup::watchProcess(lastChildId());

    MayaUsdRenderSetup::terminateProcess(process);
    EXPECT_FALSE(MayaUsdRenderSetup::isProcessRunning(process));
    MayaUsdRenderSetup::releaseProcess(process);
}
#endif

#ifndef _WIN32
// The batch process stays a zombie until Maya reaps it.
TEST_F(ChildProcessesTest, ZombieChildStopsRunning)
{
    ASSERT_TRUE(MGlobal::executeCommand(spawnChildCommand()));
    const auto process = MayaUsdRenderSetup::watchProcess(lastChildId());

    MGlobal::executePythonCommand(
        "import os, signal, time, __main__\n"
        "child = vars(__main__)['batchRenderQueueTestChildren'][-1]\n"
        "os.kill(child.pid, signal.SIGKILL)\n"
        "for _ in range(100):\n"
        "    with open('/proc/%d/stat' % child.pid) as stat:\n"
        "        batchRenderQueueTestState = stat.read().rsplit(')', 1)[1].split()[0]\n"
        "    if batchRenderQueueTestState == 'Z':\n"
        "        break\n"
        "    time.sleep(0.05)\n");
    ASSERT_EQ(
        std::string(
            MGlobal::executePythonCommandStringResult("batchRenderQueueTestState").asChar()),
        "Z");

    EXPECT_FALSE(MayaUsdRenderSetup::isProcessRunning(process));
    MayaUsdRenderSetup::releaseProcess(process);
}
#endif

namespace {

MStatus installSaveChangesStub()
{
    return MGlobal::executeCommand("global int $gSfbrPrompts;\n"
                                   "global string $gSfbrAnswer;\n"
                                   "$gSfbrPrompts = 0;\n"
                                   "$gSfbrAnswer = \"save\";\n"
                                   "global proc int sfbrPrompts() {\n"
                                   "    global int $gSfbrPrompts;\n"
                                   "    return $gSfbrPrompts;\n"
                                   "}\n"
                                   "global proc int saveChanges(string $action) {\n"
                                   "    global int $gSfbrPrompts;\n"
                                   "    global string $gSfbrAnswer;\n"
                                   "    if (`file -q -modified`) {\n"
                                   "        $gSfbrPrompts++;\n"
                                   "        if ($gSfbrAnswer == \"cancel\")\n"
                                   "            return 0;\n"
                                   "        if ($gSfbrAnswer == \"save\")\n"
                                   "            file -save;\n"
                                   "    }\n"
                                   "    if ($action != \"\")\n"
                                   "        eval($action);\n"
                                   "    return 1;\n"
                                   "}\n");
}

void setSaveChangesAnswer(const char* answer)
{
    MGlobal::executeCommand(
        MString("global string $gSfbrAnswer; $gSfbrAnswer = \"") + answer + "\";");
}

int sfbrPrompts()
{
    int count = 0;
    MGlobal::executeCommand("sfbrPrompts()", count);
    return count;
}

int sceneModified()
{
    int modified = 0;
    MGlobal::executeCommand("file -q -modified", modified);
    return modified;
}

} // namespace

class SaveForBatchRenderTest : public ::testing::Test
{
protected:
    void SetUp() override
    {
        previousEditsLocation
            = MGlobal::optionVarIntValue(kEditsLocationOptionVar, &hadEditsLocation);
        // kIgnoreUSDEdits (3): Maya saves write no USD files or dialogs during the test.
        MGlobal::setOptionVarValue(kEditsLocationOptionVar, 3);

        resetScene();
        stage = createProxyShapeStage();
        ASSERT_TRUE(stage);

        sceneFile = std::filesystem::temp_directory_path() / "testSaveForBatchRender.ma";
        const std::string scenePath = sceneFile.generic_u8string();
        MString           scene;
        scene.setUTF8(scenePath.c_str());
        ASSERT_TRUE(MFileIO::setCurrentFile(scene));
        ASSERT_TRUE(MGlobal::executeCommand("file -type \"mayaAscii\""));

        ASSERT_TRUE(installSaveChangesStub());

        MStatus status;
        saveCallbackId = MSceneMessage::addCallback(
            MSceneMessage::kBeforeSave,
            [](void* clientData) { ++(*static_cast<int*>(clientData)); },
            &saveCount,
            &status);
        ASSERT_TRUE(status);
    }

    void TearDown() override
    {
        if (saveCallbackId != 0) {
            MMessage::removeCallback(saveCallbackId);
        }
        if (hadEditsLocation) {
            MGlobal::setOptionVarValue(kEditsLocationOptionVar, previousEditsLocation);
        } else {
            MGlobal::removeOptionVar(kEditsLocationOptionVar);
        }
        std::error_code ignored;
        std::filesystem::remove(sceneFile, ignored);
        MGlobal::executeCommand("catchQuiet(eval(\"source \\\"saveChanges.mel\\\"\"))");
    }

    const MString kEditsLocationOptionVar {
        MayaUsdOptionVars->SerializedUsdEditsLocation.GetText()
    };
    UsdStageRefPtr        stage;
    std::filesystem::path sceneFile;
    bool                  hadEditsLocation { false };
    int                   previousEditsLocation { 0 };
    MCallbackId           saveCallbackId { 0 };
    int                   saveCount { 0 };
};

TEST_F(SaveForBatchRenderTest, SaveForBatchRenderSkipsACleanStage)
{
    ASSERT_FALSE(stage->GetRootLayer()->IsDirty());
    ASSERT_FALSE(stage->GetSessionLayer()->IsDirty());

    EXPECT_TRUE(MayaUsdRenderSetup::saveForBatchRender(stage));
    EXPECT_EQ(sfbrPrompts(), 0);
    EXPECT_EQ(saveCount, 0);
}

TEST_F(SaveForBatchRenderTest, SaveForBatchRenderIgnoresDirtySessionLayer)
{
    ASSERT_FALSE(stage->GetRootLayer()->IsDirty());
    stage->GetSessionLayer()->SetComment("edited");
    ASSERT_TRUE(stage->GetSessionLayer()->IsDirty());

    EXPECT_TRUE(MayaUsdRenderSetup::saveForBatchRender(stage));
    EXPECT_EQ(sfbrPrompts(), 0);
    EXPECT_EQ(saveCount, 0);
}

TEST_F(SaveForBatchRenderTest, SaveForBatchRenderPromptsOnDirtySessionSubLayer)
{
    ASSERT_FALSE(stage->GetRootLayer()->IsDirty());
    auto subLayer = SdfLayer::CreateAnonymous("sessionSubLayer");
    stage->GetSessionLayer()->InsertSubLayerPath(subLayer->GetIdentifier(), 0);
    subLayer->SetComment("edited");
    ASSERT_TRUE(subLayer->IsDirty());

    EXPECT_TRUE(MayaUsdRenderSetup::saveForBatchRender(stage));
    EXPECT_EQ(sfbrPrompts(), 1);
    EXPECT_EQ(saveCount, 1);
}

TEST_F(SaveForBatchRenderTest, SaveForBatchRenderSavesAtMostOnce)
{
    stage->GetRootLayer()->SetComment("edited");

    EXPECT_TRUE(MayaUsdRenderSetup::saveForBatchRender(stage));
    EXPECT_EQ(sfbrPrompts(), 1);
    EXPECT_EQ(saveCount, 1);
}

TEST_F(SaveForBatchRenderTest, SaveForBatchRenderDoesNotSaveOnDontSave)
{
    stage->GetRootLayer()->SetComment("edited");
    setSaveChangesAnswer("dontSave");

    EXPECT_TRUE(MayaUsdRenderSetup::saveForBatchRender(stage));
    EXPECT_EQ(sfbrPrompts(), 1);
    EXPECT_EQ(saveCount, 0);
    EXPECT_EQ(sceneModified(), 1);
}

TEST_F(SaveForBatchRenderTest, SaveForBatchRenderStopsOnCancel)
{
    stage->GetRootLayer()->SetComment("edited");
    setSaveChangesAnswer("cancel");

    EXPECT_FALSE(MayaUsdRenderSetup::saveForBatchRender(stage));
    EXPECT_EQ(sfbrPrompts(), 1);
    EXPECT_EQ(saveCount, 0);
    EXPECT_EQ(sceneModified(), 1);
}

TEST_F(SaveForBatchRenderTest, SaveForBatchRenderAsksWhenOnlyUsdIsModified)
{
    stage->GetRootLayer()->SetComment("edited");
    ASSERT_TRUE(MGlobal::executeCommand("file -modified 0"));

    EXPECT_TRUE(MayaUsdRenderSetup::saveForBatchRender(stage));
    EXPECT_EQ(sfbrPrompts(), 1);
    EXPECT_EQ(saveCount, 1);
}
