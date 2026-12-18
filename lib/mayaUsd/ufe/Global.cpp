//
// Copyright 2019 Autodesk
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
#include "Global.h"

#include <mayaUsd/base/stringResources.h>
#include <mayaUsd/fileio/jobs/jobArgs.h>
#include <mayaUsd/nodes/proxyShapeStageExtraData.h>
#include <mayaUsd/render/vp2RenderDelegate/proxyRenderDelegate.h>
#include <mayaUsd/ufe/GatewayHierarchyHandler.h>
#include <mayaUsd/ufe/MayaStagesSubject.h>
#include <mayaUsd/ufe/MayaUsdContextOpsHandler.h>
#include <mayaUsd/ufe/MayaUsdObject3dHandler.h>
#include <mayaUsd/ufe/MayaUsdSceneItemOpsHandler.h>
#include <mayaUsd/ufe/MayaUsdUIInfoHandler.h>
#include <mayaUsd/ufe/ProxyShapeContextOpsHandler.h>
#include <mayaUsd/ufe/ProxyShapeHandler.h>
#include <mayaUsd/ufe/UsdUIUfeObserver.h>
#include <mayaUsd/ufe/Utils.h>
#include <mayaUsd/ufe/trf/UsdTransform3dFallbackMayaXformStack.h>
#include <mayaUsd/ufe/trf/UsdTransform3dMayaXformStack.h>
#include <mayaUsd/ufe/trf/XformOpUtils.h>

#include <usdUfe/ufe/UfeNotifGuard.h>
#include <usdUfe/ufe/trf/UsdTransform3dCommonAPI.h>
#include <usdUfe/ufe/trf/UsdTransform3dMatrixOp.h>
#include <usdUfe/ufe/trf/UsdTransform3dPointInstance.h>

#ifdef MAYA_HAS_USD_SETTINGS_NODES
#include <mayaUsd/nodes/usdSceneSettingsManager.h>
#endif

#ifdef UFE_V3_FEATURES_AVAILABLE
#define HAVE_PATH_MAPPING
#include <mayaUsd/ufe/MayaUIInfoHandler.h>
#include <mayaUsd/ufe/MayaUsdHierarchyHandler.h>
#include <mayaUsd/ufe/PulledObjectHierarchyHandler.h>
#include <mayaUsd/ufe/UsdPathMappingHandler.h>
#endif

#if UFE_LIGHTS_SUPPORT
#include <mayaUsd/ufe/UsdLightHandler.h>
#endif

#if UFE_LIGHTS2_SUPPORT
#include <mayaUsd/ufe/UsdLight2Handler.h>
#endif

#if defined(UFE_V4_FEATURES_AVAILABLE) || (UFE_MAJOR_VERSION == 3 && UFE_CAMERAHANDLER_HAS_FINDALL)
#include <mayaUsd/ufe/ProxyShapeCameraHandler.h>
#endif

#ifdef UFE_V4_FEATURES_AVAILABLE
#include <usdUfe/ufe/trf/UsdTransform3dRead.h>

#if UFE_PREVIEW_BATCHOPS_SUPPORT
#include <usdUfe/ufe/UsdBatchOpsHandler.h>
#endif

#endif

#ifdef UFE_PREVIEW_CODE_WRAPPER_HANDLER_SUPPORT
#include <mayaUsd/ufe/UsdCodeWrapperHandler.h>
#endif

#if UFE_SCENE_SEGMENT_SUPPORT
#include <mayaUsd/ufe/ProxyShapeSceneSegmentHandler.h>
#endif
#include <mayaUsd/utils/mayaEditRouter.h>
#include <mayaUsd/utils/utilComponentCreator.h>

#include <usdUfe/ufe/Global.h>
#include <usdUfe/ufe/UfeVersionCompat.h>
#include <usdUfe/utils/editRouter.h>

#if UFE_CLIPBOARD_SUPPORT
#include <usdLayerEditor/lib/utilSerialization.h>

#include <usdUfe/ufe/UsdClipboardHandler.h>
#endif

#ifdef WANT_ADSKUSDEDITFORWARD_BUILD
#include <AdskUsdEditForward/Host.h>
#endif

#include <maya/MFileIO.h>
#include <maya/MGlobal.h>
#include <maya/MSceneMessage.h>
#include <ufe/hierarchy.h>
#include <ufe/hierarchyHandler.h>
#include <ufe/pathString.h>
#include <ufe/runTimeMgr.h>

#include <cassert>
#include <cstdlib>
#include <string>
#if UFE_CLIPBOARD_SUPPORT
#include <ghc/fs_std.hpp>
#endif

namespace {

void exitingCallback(void* /* unusedData */)
{
    // Maya does not unload plugins on exit.  Make sure we perform an orderly
    // cleanup, otherwise on program exit UFE static data structures may be
    // cleaned up when this plugin is no longer alive.
    MayaUsd::ufe::finalize(/* exiting = */ true);
}

//------------------------------------------------------------------------------
// Global variables
//------------------------------------------------------------------------------

int gRegistrationCount = 0;

MCallbackId gExitingCbId = 0;

// Subject singleton for observation of all USD stages.
MayaUsd::ufe::MayaStagesSubject::RefPtr g_StagesSubject;

void mayaStartWaitCursor()
{
    ProxyRenderDelegate::setLongDurationRendering();
    MGlobal::executeCommand("waitCursor -state 1");
}

void mayaStopWaitCursor() { MGlobal::executeCommand("waitCursor -state 0"); }

bool mayaIsSceneLoading()
{
    return MFileIO::isReadingFile() || MFileIO::isOpeningFile() || MFileIO::isNewingFile()
        || MFileIO::isImportingFile() || MFileIO::isReferencingFile();
}

bool mayaIsUndoing() { return MGlobal::isUndoing(); }

bool mayaIsRedoing() { return MGlobal::isRedoing(); }

// Note: MayaUsd::ufe::getStage takes two parameters, so wrap it in a function taking only one.
PXR_NS::UsdStageWeakPtr mayaGetStage(const Ufe::Path& path) { return MayaUsd::ufe::getStage(path); }

// Wrapped to return std::string from static function returning const std::string.
std::string defaultMaterialsScopeName()
{
    return UsdMayaJobExportArgs::GetDefaultMaterialsScopeName();
}

const char* getTransform3dMatrixOpName() { return std::getenv("MAYA_USD_MATRIX_XFORM_OP_NAME"); }

bool mayaRegisterString(const std::string& key, const std::string& value)
{
    return MayaUsd::StringResources::registerString({ "", key, value });
}

std::string mayaTranslateString(const std::string& key, const std::string& sourceText)
{
    return MayaUsd::StringResources::getAsString({ "", key, sourceText });
}

void displayInfoMessage(const std::string& msg) { MGlobal::displayInfo(msg.c_str()); }
void displayWarningMessage(const std::string& msg) { MGlobal::displayWarning(msg.c_str()); }
void displayErrorMessage(const std::string& msg) { MGlobal::displayError(msg.c_str()); }

#ifdef WANT_ADSKUSDEDITFORWARD_BUILD
void mayaPauseEditForwarding(bool pause)
{
    AdskUsdEditForward::Host::GetInstance()->PauseEditForwarding(pause);
}
#endif

bool mayaIsComponentStage(const Ufe::Path& path)
{
    return MayaUsd::ComponentUtils::isAdskUsdComponent(Ufe::PathString::string(path));
}

std::string mayaGetComponentMaterialScopeName(const PXR_NS::UsdStageRefPtr& stage)
{
    if (!stage) {
        return {};
    }

    // Convert stage to proxy path
    Ufe::Path ufePath = MayaUsd::ufe::stagePath(stage);
    if (ufePath.empty()) {
        return {};
    }

    std::string proxyPath = Ufe::PathString::string(ufePath);
    return MayaUsd::ComponentUtils::getMaterialScopeName(proxyPath);
}

std::string mayaGetComponentMeshScopeName(const PXR_NS::UsdStageRefPtr& stage)
{
    if (!stage) {
        return {};
    }

    // Convert stage to proxy path
    Ufe::Path ufePath = MayaUsd::ufe::stagePath(stage);
    if (ufePath.empty()) {
        return {};
    }

    std::string proxyPath = Ufe::PathString::string(ufePath);
    return MayaUsd::ComponentUtils::getMeshScopeName(proxyPath);
}

bool mayaSetComponentVariantSelection(
    const PXR_NS::UsdStageRefPtr& stage,
    const std::string&            variantSetName,
    const std::string&            variantSelection)
{
    if (!stage) {
        return false;
    }

    Ufe::Path ufePath = MayaUsd::ufe::stagePath(stage);
    if (ufePath.empty()) {
        return false;
    }

    std::string proxyPath = Ufe::PathString::string(ufePath);
    return MayaUsd::ComponentUtils::setComponentVariantSelection(
        proxyPath, variantSetName, variantSelection);
}

// Copy the Maya data that is not stored in USD, like the display layer membership,
// from the duplicated USD item (and its descendants) to the duplicate.
void mayaDuplicateExtras(const Ufe::Path& srcPath, const Ufe::Path& dstPath)
{
    const auto srcItem = Ufe::Hierarchy::createItem(srcPath);
    const auto usdSrcItem = MayaUsd::ufe::downcast(srcItem);
    const auto usdDstItem = MayaUsd::ufe::downcast(Ufe::Hierarchy::createItem(dstPath));
    if (!usdSrcItem || !usdDstItem)
        return;

    MayaUsd::ufe::ReplicateExtrasToUSD extras;
    extras.initRecursive(srcItem);

    MayaUsd::ufe::ReplicateExtrasToUSD::RenamedPaths renamed;
    renamed[usdSrcItem->prim().GetPath()] = usdDstItem->prim().GetPath();
    extras.finalize(MayaUsd::ufe::stagePath(usdDstItem->prim().GetStage()), renamed);
}

} // namespace

namespace MAYAUSD_NS_DEF {
namespace ufe {

//------------------------------------------------------------------------------
// Global variables
//------------------------------------------------------------------------------

// Maya's UFE run-time name and ID.
static const std::string kMayaRunTimeName("Maya-DG");
Ufe::Rtid                g_MayaRtid = 0;

// The normal Maya hierarchy handler, which we decorate for ProxyShape support.
// Keep a reference to it to restore on finalization.
Ufe::HierarchyHandler::Ptr g_MayaHierarchyHandler;

// The normal Maya context ops handler, which we decorate for ProxyShape support.
// Keep a reference to it to restore on finalization.
Ufe::ContextOpsHandler::Ptr g_MayaContextOpsHandler;

#if UFE_SCENE_SEGMENT_SUPPORT
// The normal Maya scene segment handler, which we decorate for ProxyShape support.
// Keep a reference to it to restore on finalization.
Ufe::SceneSegmentHandler::Ptr g_MayaSceneSegmentHandler;

// The normal Maya camera handler, which we decorate for ProxyShape support.
// Keep a reference to it to restore on finalization.
Ufe::CameraHandler::Ptr g_MayaCameraHandler;
#endif

#ifdef HAVE_PATH_MAPPING
Ufe::PathMappingHandler::Ptr g_MayaPathMappingHandler;

Ufe::UIInfoHandler::Ptr g_MayaUIInfoHandler;
#endif

//------------------------------------------------------------------------------
// Functions
//------------------------------------------------------------------------------

// Only intended to be called by the plugin initialization, to
// initialize the stage model.
MStatus initialize()
{
    // If we're already registered, do nothing.
    if (gRegistrationCount++ > 0)
        return MS::kSuccess;

    // Set the Maya specific functions required for the UsdUfe plugin to work correctly.
    UsdUfe::DCCFunctions dccFunctions;
    dccFunctions.stageAccessorFn = mayaGetStage;
    dccFunctions.stagePathAccessorFn = MayaUsd::ufe::stagePath;
    dccFunctions.ufePathToPrimFn = MayaUsd::ufe::ufePathToPrim;
    dccFunctions.timeAccessorFn = MayaUsd::ufe::getTime;
    dccFunctions.saveStageLoadRulesFn = MayaUsd::MayaUsdProxyShapeStageExtraData::saveLoadRules;
    dccFunctions.uniqueChildNameFn = MayaUsd::ufe::uniqueChildNameMayaStandard;
    dccFunctions.registerStringFn = mayaRegisterString;
    dccFunctions.translateStringFn = mayaTranslateString;
    dccFunctions.displayMessageFn[static_cast<int>(UsdUfe::MessageType::kInfo)]
        = displayInfoMessage;
    dccFunctions.displayMessageFn[static_cast<int>(UsdUfe::MessageType::kWarning)]
        = displayWarningMessage;
    dccFunctions.displayMessageFn[static_cast<int>(UsdUfe::MessageType::kError)]
        = displayErrorMessage;
    dccFunctions.startWaitCursorFn = mayaStartWaitCursor;
    dccFunctions.stopWaitCursorFn = mayaStopWaitCursor;
    dccFunctions.defaultMaterialScopeNameFn = defaultMaterialsScopeName;
    dccFunctions.extractTRSFn = MayaUsd::ufe::extractTRS;
    dccFunctions.transform3dMatrixOpNameFn = getTransform3dMatrixOpName;
    dccFunctions.isLoadingSceneFn = mayaIsSceneLoading;
    dccFunctions.isUndoingFn = mayaIsUndoing;
    dccFunctions.isRedoingFn = mayaIsRedoing;
#ifdef WANT_ADSKUSDEDITFORWARD_BUILD
    dccFunctions.pauseEditForwardingFn = mayaPauseEditForwarding;
#endif
    dccFunctions.isComponentStageFn = mayaIsComponentStage;
    dccFunctions.getComponentMaterialScopeNameFn = mayaGetComponentMaterialScopeName;
    dccFunctions.getComponentMeshScopeNameFn = mayaGetComponentMeshScopeName;
    dccFunctions.setComponentVariantSelectionFn = mayaSetComponentVariantSelection;
    dccFunctions.duplicateExtrasFn = mayaDuplicateExtras;

    // Replace the Maya hierarchy handler with ours.
    auto& runTimeMgr = Ufe::RunTimeMgr::instance();
    g_MayaRtid = runTimeMgr.getId(kMayaRunTimeName);
#if !defined(NDEBUG)
    assert(g_MayaRtid != 0);
#endif
    if (g_MayaRtid == 0)
        return MS::kFailure;

    const std::string kUSDRunTimeName = UsdUfe::getUsdRunTimeName();

    g_MayaHierarchyHandler = runTimeMgr.hierarchyHandler(g_MayaRtid);
    auto gatewayHierHandler = GatewayHierarchyHandler::create(g_MayaHierarchyHandler);
#ifdef UFE_V3_FEATURES_AVAILABLE
    auto pulledObjectHierHandler = PulledObjectHierarchyHandler::create(gatewayHierHandler);
    runTimeMgr.setHierarchyHandler(g_MayaRtid, pulledObjectHierHandler);
#else
    runTimeMgr.setHierarchyHandler(g_MayaRtid, gatewayHierHandler);
#endif

    g_MayaContextOpsHandler = runTimeMgr.contextOpsHandler(g_MayaRtid);
    auto proxyShapeContextOpsHandler = ProxyShapeContextOpsHandler::create(g_MayaContextOpsHandler);
    runTimeMgr.setContextOpsHandler(g_MayaRtid, proxyShapeContextOpsHandler);

    UsdUfe::Handlers          usdUfeHandlers;
    Ufe::RunTimeMgr::Handlers handlers;
#ifdef UFE_V3_FEATURES_AVAILABLE
    usdUfeHandlers.hierarchyHandler = MayaUsdHierarchyHandler::create();
#endif
    usdUfeHandlers.sceneItemOpsHandler = MayaUsdSceneItemOpsHandler::create();
    usdUfeHandlers.object3dHandler = MayaUsdObject3dHandler::create();
    usdUfeHandlers.contextOpsHandler = MayaUsdContextOpsHandler::create();
    usdUfeHandlers.uiInfoHandler = MayaUsdUIInfoHandler::create();

#ifdef UFE_V4_FEATURES_AVAILABLE

#if UFE_LIGHTS_SUPPORT
    handlers.lightHandler = UsdLightHandler::create();
#endif

#ifdef UFE_PREVIEW_CODE_WRAPPER_HANDLER_SUPPORT
    handlers.batchOpsHandler = UsdCodeWrapperHandler::create();
#elif UFE_PREVIEW_BATCHOPS_SUPPORT
    handlers.batchOpsHandler = UsdUfe::UsdBatchOpsHandler::create();
#endif

#endif /* UFE_V4_FEATURES_AVAILABLE */

#if UFE_SCENE_SEGMENT_SUPPORT
    // set up the SceneSegmentHandler
    g_MayaSceneSegmentHandler = runTimeMgr.sceneSegmentHandler(g_MayaRtid);
    auto proxyShapeSceneSegmentHandler
        = ProxyShapeSceneSegmentHandler::create(g_MayaSceneSegmentHandler);
    runTimeMgr.setSceneSegmentHandler(g_MayaRtid, proxyShapeSceneSegmentHandler);
#endif

#if defined(UFE_V4_FEATURES_AVAILABLE) || (UFE_MAJOR_VERSION == 3 && UFE_CAMERAHANDLER_HAS_FINDALL)
    // set up the ProxyShapeCameraHandler
    g_MayaCameraHandler = runTimeMgr.cameraHandler(g_MayaRtid);
    auto proxyShapeCameraHandler = ProxyShapeCameraHandler::create(g_MayaCameraHandler);
    runTimeMgr.setCameraHandler(g_MayaRtid, proxyShapeCameraHandler);
#endif

    // Note: see UsdUfe::initialize() method lib/usdUfe/ufe/Global.cpp
    //
    // In MayaUsd we add in two extra Maya transform handlers:
    //
    // - Perform operations on a Maya transform stack appended to the existing
    //   transform stack (fallback).
    // - Perform operations on a 4x4 matrix transform op.
    // - Perform operations using the USD common transform API.
    // - Perform operations using a Maya transform stack.
    // - If the object is a point instance, use the point instance handler.
    Ufe::Transform3dHandler::Ptr lastHandler
        = MayaUsd::ufe::UsdTransform3dFallbackMayaXformStackHandler::create();
    lastHandler = UsdUfe::UsdTransform3dMatrixOpHandler::create(lastHandler);
    lastHandler = UsdUfe::UsdTransform3dCommonAPIHandler::create(lastHandler);
    lastHandler = MayaUsd::ufe::UsdTransform3dMayaXformStackHandler::create(lastHandler);
    lastHandler = UsdUfe::UsdTransform3dPointInstanceHandler::create(lastHandler);
#ifdef UFE_V4_FEATURES_AVAILABLE
    lastHandler = UsdUfe::UsdTransform3dReadHandler::create(lastHandler);
#endif
    usdUfeHandlers.transform3dHandler = lastHandler;

    // Initialize UsdUfe which will register all the default handlers
    // and the overrides we provide.
    // Subject singleton for observation of all USD stages.
    g_StagesSubject = MayaStagesSubject::create();
    auto usdRtid = UsdUfe::initialize(dccFunctions, usdUfeHandlers, g_StagesSubject);

#ifdef MAYA_HAS_USD_SETTINGS_NODES
    // Plug settings-node stages into the UFE notification flow at the
    // moment they are materialized. Keeping the hook out of Utils::getStage
    // avoids paying registration cost on every UFE traversal and closes the
    // observation gap that exists between clearListeners() and the next
    // UI-driven getStage() call.
    UsdSceneSettingsManager::setStageObserverHook([](const PXR_NS::UsdStageRefPtr& stage) {
        if (auto subject = getStagesSubject()) {
            subject->observeStage(stage);
        }
    });

    // Catch up on any stage that materialized before this point (e.g. if
    // plugin init order ever materializes a stage prior to UFE wiring).
    // setupListeners() also covers settings-node stages on every rebuild,
    // so this is a safety net rather than the primary mechanism.
    for (const auto& settingsStage : UsdSceneSettingsManager::getAllLiveStages()) {
        g_StagesSubject->observeStage(settingsStage);
    }
#endif

    // Can only call Ufe::RunTimeMgr::register_() once for a given runtime name.
    // UsdUfe does that (in the call to initialize), so we must individually
    // register all the other handlers.
    if (handlers.sceneItemOpsHandler)
        runTimeMgr.setSceneItemOpsHandler(usdRtid, handlers.sceneItemOpsHandler);
    if (handlers.object3dHandler)
        runTimeMgr.setObject3dHandler(usdRtid, handlers.object3dHandler);
    if (handlers.contextOpsHandler)
        runTimeMgr.setContextOpsHandler(usdRtid, handlers.contextOpsHandler);
    if (handlers.uiInfoHandler)
        runTimeMgr.setUIInfoHandler(usdRtid, handlers.uiInfoHandler);
#ifdef UFE_V4_FEATURES_AVAILABLE
    if (handlers.lightHandler)
        runTimeMgr.setLightHandler(usdRtid, handlers.lightHandler);
#if UFE_LIGHTS2_SUPPORT
    auto light2Handler = UsdLight2Handler::create();
    if (light2Handler)
        runTimeMgr.setLight2Handler(usdRtid, light2Handler);
#endif
    if (handlers.materialHandler)
        runTimeMgr.setMaterialHandler(usdRtid, handlers.materialHandler);
    if (handlers.nodeDefHandler)
        runTimeMgr.setNodeDefHandler(usdRtid, handlers.nodeDefHandler);
    if (handlers.connectionHandler)
        runTimeMgr.setConnectionHandler(usdRtid, handlers.connectionHandler);
    if (handlers.uiNodeGraphNodeHandler)
        runTimeMgr.setUINodeGraphNodeHandler(usdRtid, handlers.uiNodeGraphNodeHandler);
    if (handlers.batchOpsHandler)
        runTimeMgr.setBatchOpsHandler(usdRtid, handlers.batchOpsHandler);
#endif

#if UFE_CLIPBOARD_SUPPORT
    // Get the clipboard handler registered by UsdUfe and set a MayaUsd clipboard path.
    auto clipboardHandler = std::dynamic_pointer_cast<UsdUfe::UsdClipboardHandler>(
        runTimeMgr.clipboardHandler(usdRtid));
    if (clipboardHandler) {
        auto clipboardFilePath = fs::filesystem::temp_directory_path();
        clipboardFilePath.append("MayaUsdClipboard.usd");
        clipboardHandler->setClipboardFilePath(clipboardFilePath.string());
        clipboardHandler->setClipboardFileFormat(
            UsdLayerEditor::Serialization::usdFormatArgOption());
    }
#endif

    MayaUsd::ufe::UsdUIUfeObserver::create();

#ifndef UFE_V4_FEATURES_AVAILABLE

#if UFE_LIGHTS_SUPPORT
    runTimeMgr.setLightHandler(usdRtid, UsdLightHandler::create());
#endif

#endif /* UFE_V4_FEATURES_AVAILABLE */

#ifdef HAVE_PATH_MAPPING
    g_MayaPathMappingHandler = runTimeMgr.pathMappingHandler(g_MayaRtid);
    auto pathMappingHndlr = UsdPathMappingHandler::create();
    runTimeMgr.setPathMappingHandler(g_MayaRtid, pathMappingHndlr);

    // Replace any existing info handler with our own.
    g_MayaUIInfoHandler = runTimeMgr.uiInfoHandler(g_MayaRtid);
    auto uiInfoHandler = MayaUIInfoHandler::create();
    runTimeMgr.setUIInfoHandler(g_MayaRtid, uiInfoHandler);
#endif

#if !defined(NDEBUG)
    assert(usdRtid != 0);
#endif
    if (usdRtid == 0)
        return MS::kFailure;

    // Register for UFE string to path service using path component separator '/'
    Ufe::PathString::registerPathComponentSeparator(usdRtid, '/');

    // Initialize edit router registry with default routers.
    MayaUsd::registerMayaEditRouters();
    UsdUfe::restoreAllDefaultEditRouters();

    gExitingCbId = MSceneMessage::addCallback(MSceneMessage::kMayaExiting, exitingCallback);

    return MS::kSuccess;
}

MStatus finalize(bool exiting)
{
    auto& runTimeMgr = Ufe::RunTimeMgr::instance();

    // If more than one plugin still has us registered, do nothing.
    if (gRegistrationCount-- > 1 && !exiting)
        return MS::kSuccess;

    // Restore the normal Maya hierarchy handler, and unregister.
    runTimeMgr.setHierarchyHandler(g_MayaRtid, g_MayaHierarchyHandler);
    // Restore the normal Maya context ops handler (can be empty).
    if (g_MayaContextOpsHandler)
        runTimeMgr.setContextOpsHandler(g_MayaRtid, g_MayaContextOpsHandler);
    g_MayaContextOpsHandler.reset();

    MayaUsd::ufe::UsdUIUfeObserver::destroy();

#ifdef MAYA_HAS_USD_SETTINGS_NODES
    // Drop the stage observer hook before tearing down the subject so
    // any late stage materialization (during teardown) cannot dereference
    // a half-destroyed g_StagesSubject.
    UsdSceneSettingsManager::setStageObserverHook(nullptr);
#endif

    UsdUfe::finalize(exiting);
    g_MayaHierarchyHandler.reset();

    // Destroy our stages subject.
    g_StagesSubject.Reset();

#if UFE_SCENE_SEGMENT_SUPPORT
    runTimeMgr.setSceneSegmentHandler(g_MayaRtid, g_MayaSceneSegmentHandler);
    g_MayaSceneSegmentHandler.reset();

    runTimeMgr.setCameraHandler(g_MayaRtid, g_MayaCameraHandler);
    g_MayaCameraHandler.reset();
#endif

#ifdef HAVE_PATH_MAPPING
    // Remove the Maya path mapping handler that we added above.
    runTimeMgr.setPathMappingHandler(g_MayaRtid, g_MayaPathMappingHandler);
    g_MayaPathMappingHandler.reset();

    // Remove the Maya path mapping handler that we added above.
    runTimeMgr.setUIInfoHandler(g_MayaRtid, g_MayaUIInfoHandler);
    g_MayaUIInfoHandler.reset();
#endif

    UsdUfe::clearAllEditRouters();

    MMessage::removeCallback(gExitingCbId);

    return MS::kSuccess;
}

Ufe::Rtid getMayaRunTimeId() { return g_MayaRtid; }

PXR_NS::TfRefPtr<MayaStagesSubject> getStagesSubject() { return g_StagesSubject; }

} // namespace ufe
} // namespace MAYAUSD_NS_DEF
