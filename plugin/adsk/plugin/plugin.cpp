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
#include "ProxyShape.h"
#include "ProxyShapeListener.h"
#include "adskExportCommand.h"
#include "adskExportRestMeshCommand.h"
#include "adskImportCommand.h"
#include "adskListJobContextsCommand.h"
#include "adskListShadingModesCommand.h"
#include "adskStageLoadUnloadCommands.h"
#include "base/api.h"
#include "exportTranslator.h"
#include "geomNode.h"
#include "gizmoGeometryOverride.h"
#include "gizmoShape.h"
#include "importTranslator.h"
#include "mayaUsdInfoCommand.h"

#include <mayaUsd/base/api.h>
#include <mayaUsd/base/tokens.h>
#include <mayaUsd/commands/editTargetCommand.h>
#include <mayaUsd/commands/layerEditorCommand.h>
#include <mayaUsd/commands/layerEditorWindowCommand.h>
#include <mayaUsd/commands/mayaLayerEditorDCCFunctions.h>
#include <mayaUsd/commands/schemaCommand.h>
#include <mayaUsd/fileio/shaderReaderRegistry.h>
#include <mayaUsd/fileio/shaderWriterRegistry.h>
#include <mayaUsd/listeners/notice.h>
#include <mayaUsd/nodes/layerManager.h>
#include <mayaUsd/nodes/proxyShapeBase.h>
#include <mayaUsd/nodes/proxyShapePlugin.h>
#include <mayaUsd/nodes/stageData.h>
#include <mayaUsd/render/pxrUsdMayaGL/proxyShapeUI.h>
#include <mayaUsd/render/vp2RenderDelegate/proxyRenderDelegate.h>
#include <mayaUsd/ufe/Global.h>
#include <mayaUsd/undo/MayaUsdUndoBlock.h>
#include <mayaUsd/utils/diagnosticDelegate.h>
#include <mayaUsd/utils/layerLocking.h>
#include <mayaUsd/utils/layerMuting.h>
#include <mayaUsd/utils/undoHelperCommand.h>
#include <mayaUsd/utils/util.h>

#include <pxr/base/plug/plugin.h>
#include <pxr/base/plug/registry.h>
#include <pxr/base/tf/envSetting.h>
#include <pxr/usd/ar/resolver.h>

#include <maya/MDrawRegistry.h>
#include <maya/MFnDagNode.h>
#include <maya/MFnLightDataAttribute.h>
#include <maya/MFnNumericAttribute.h>
#include <maya/MFnPlugin.h>
#include <maya/MGlobal.h>
#include <maya/MPxDrawOverride.h>
#include <maya/MPxLocatorNode.h>
#include <maya/MPxNode.h>
#include <maya/MStatus.h>
#include <maya/MTypeId.h>
#include <maya/MUserData.h>
#include <ufe/runTimeMgr.h>

#include <basePxrUsdPreviewSurface/usdPreviewSurfacePlugin.h>
#if HAS_LOOKDEVXUSD
#include <lookdevXUsd/LookdevXUsd.h>
#endif // HAS_LOOKDEVXUSD

#include <sstream>

#if defined(WANT_QT_BUILD)
#include <mayaUsdUI/ui/USDImportDialogCmd.h>
#if defined(WANT_ADSK_USD_ASSET_RESOLVER_BUILD)
#include <mayaUsdUI/ui/AssetResolverDialogCmd.h>
#include <mayaUsdUI/ui/AssetResolverProjectChangeTracker.h>
#include <mayaUsdUI/ui/AssetResolverUtils.h>
#include <mayaUsdUI/ui/PreferencesManagement.h>
#endif
#if defined(WANT_ADSK_USD_DEBUG_TOOLS_BUILD)
#include <mayaUsdUI/ui/CompositionEditorCmd.h>
#endif
#if defined(WANT_ADSK_USD_RENDER_SETUP_BUILD)
#include <mayaUsdUI/ui/mayaBatchRenderQueue.h>
#include <mayaUsdUI/ui/renderLayers.h>
#include <mayaUsdUI/ui/renderSetupWindowCmd.h>
#endif
#endif // WANT_QT_BUILD

#ifdef UFE_V3_FEATURES_AVAILABLE
#include "adskMaterialCommands.h"

#include <mayaUsd/commands/PullPushCommands.h>
#include <mayaUsd/fileio/primUpdaterManager.h>
#endif

#if defined(WANT_QT_BUILD)
#include <mayaUsdUI/ui/batchSaveLayersUIDelegate.h>
#include <mayaUsdUI/ui/initStringResources.h>
#include <mayaUsdUI/ui/mayaLayerEditorUi.h>
#endif

#if defined(MAYAUSD_VERSION)
#define STRINGIFY(x) #x
#define TOSTRING(x)  STRINGIFY(x)
#else
#error "MAYAUSD_VERSION is not defined"
#endif

#ifdef MAYA_HAS_USD_SETTINGS_NODES
#include <mayaUsd/nodes/usdSceneSettingsManager.h>
#include <mayaUsd/nodes/usdSettingsNode.h>
#endif

PXR_NAMESPACE_USING_DIRECTIVE

namespace {

const MTypeId kMayaUsdPreviewSurface_typeId(0x58000096);
const MString kMayaUsdPreviewSurface_typeName("usdPreviewSurface");
const MString kMayaUsdPreviewSurface_registrantId("mayaUsdPlugin");

const MString kMayaUsdPlugin_registrantId("mayaUsdPlugin");

template <typename T> void registerCommandCheck(MFnPlugin& plugin)
{
    auto status = plugin.registerCommand(T::commandName, T::creator, T::createSyntax);
    if (!status) {
        status.perror(MString("mayaUsdPlugin: unable to register command ") + T::commandName);
    }
}

template <typename T> void deregisterCommandCheck(MFnPlugin& plugin)
{
    auto status = plugin.deregisterCommand(T::commandName);
    if (!status) {
        status.perror(MString("mayaUsdPlugin: unable to deregister command ") + T::commandName);
    }
}

MStatus registerStringResources()
{
    MStatus status { MStatus::MStatusCode::kSuccess };
#if defined(WANT_QT_BUILD)
    status = MayaUsdUI::initStringResources();
#endif
    return status;
}

} // namespace

TF_REGISTRY_FUNCTION(UsdMayaShaderReaderRegistry)
{
    PxrMayaUsdPreviewSurfacePlugin::RegisterPreviewSurfaceReader(kMayaUsdPreviewSurface_typeName);
};
TF_REGISTRY_FUNCTION(UsdMayaShaderWriterRegistry)
{
    PxrMayaUsdPreviewSurfacePlugin::RegisterPreviewSurfaceWriter(kMayaUsdPreviewSurface_typeName);
};

MAYAUSD_PLUGIN_PUBLIC
MStatus initializePlugin(MObject obj)
{
    MStatus   status;
    MFnPlugin plugin(obj, "Autodesk", TOSTRING(MAYAUSD_VERSION), "Any");

    status = plugin.registerFileTranslator(
        "USD Import",
        "",
        UsdMayaImportTranslator::creator,
        "mayaUsdTranslatorImport", // options script name
        const_cast<char*>(UsdMayaImportTranslator::GetDefaultOptions().c_str()),
        false);
    if (!status) {
        status.perror("mayaUsdPlugin: unable to register import translator.");
    }

    status = plugin.registerFileTranslator(
        MayaUsd::UsdMayaExportTranslator::translatorName,
        "",
        MayaUsd::UsdMayaExportTranslator::creator,
        "mayaUsdTranslatorExport", // options script name
        const_cast<char*>(MayaUsd::UsdMayaExportTranslator::GetDefaultOptions().c_str()),
        false);
    if (!status) {
        status.perror("mayaUsdPlugin: unable to register export translator.");
    }

    registerCommandCheck<MayaUsd::ADSKMayaUsdStageLoadAllCommand>(plugin);
    registerCommandCheck<MayaUsd::ADSKMayaUsdStageUnloadAllCommand>(plugin);
    registerCommandCheck<MayaUsd::ADSKMayaUSDExportCommand>(plugin);
    registerCommandCheck<MayaUsd::ADSKMayaUSDImportCommand>(plugin);
    registerCommandCheck<MayaUsd::EditTargetCommand>(plugin);
    registerCommandCheck<MayaUsd::LayerEditorCommand>(plugin);
    registerCommandCheck<MayaUsd::SchemaCommand>(plugin);
    registerCommandCheck<MayaUsd::MayaUsdInfoCommand>(plugin);
#if defined(WANT_QT_BUILD)
    registerCommandCheck<MayaUsd::LayerEditorWindowCommand>(plugin);
#endif

#ifdef UFE_V3_FEATURES_AVAILABLE
    registerCommandCheck<MayaUsd::ufe::EditAsMayaCommand>(plugin);
    registerCommandCheck<MayaUsd::ufe::MergeToUsdCommand>(plugin);
    registerCommandCheck<MayaUsd::ufe::DiscardEditsCommand>(plugin);
    registerCommandCheck<MayaUsd::ufe::DuplicateCommand>(plugin);
    registerCommandCheck<MayaUsd::ADSKMayaUSDGetMaterialsForRenderersCommand>(plugin);
    registerCommandCheck<MayaUsd::ADSKMayaUSDGetMaterialsInStageCommand>(plugin);
    registerCommandCheck<MayaUsd::ADSKMayaUSDMaterialBindingsCommand>(plugin);
#endif

    status = plugin.registerCommand(
        MayaUsd::MayaUsdUndoBlockCmd::commandName, MayaUsd::MayaUsdUndoBlockCmd::creator);
    CHECK_MSTATUS(status);

    MGlobal::executePythonCommand(
        "try:\n"
        "    from ufe_ae.usd.nodes.usdschemabase import collectionMayaHost\n"
        "    collectionMayaHost.registerCommands('mayaUsdPlugin')\n"
        "except:\n"
        "    pass\n");

    status = MayaUsdProxyShapePlugin::initialize(plugin);
    CHECK_MSTATUS(status);

#ifdef MAYA_HAS_USD_SETTINGS_NODES
    // mayaUsdPlugin is the only consumer of UsdSettingsNode / UsdSceneSettingsManager;
    // register the node type and bring the manager up here, before UFE init runs
    // (UFE installs the manager's stage observer hook and sweeps live stages).
    {
        MStatus settingsStatus = plugin.registerNode(
            MayaUsd::UsdSettingsNode::typeName,
            MayaUsd::UsdSettingsNode::typeId,
            MayaUsd::UsdSettingsNode::creator,
            MayaUsd::UsdSettingsNode::initialize,
            MPxNode::kDependNode);
        // Skip onPluginInitialize() if registerNode failed: the manager would
        // otherwise try to MDGModifier::createNode() the (un-registered)
        // UsdSettingsNode type for every registered kind, log an error per kind,
        // and uninitializePlugin() would target a typeId we never owned.
        if (settingsStatus == MS::kSuccess) {
            // kAfterNew does not fire for the default scene at startup, so the
            // manager handles initial node creation inside onPluginInitialize().
            MayaUsd::UsdSceneSettingsManager::onPluginInitialize();
        } else {
            CHECK_MSTATUS(settingsStatus);
        }
    }
#endif

    // Register the Qt-free layer-editor DCC functions unconditionally for headless/batch sessions;
    // Qt builds layer the UI-dependent functions on top. This must precede the UFE initialization,
    // which reads the registered save format preference.
    UsdLayerEditor::registerLayerEditorDCCFunctions();

    status = MayaUsd::ufe::initialize();
    if (!status) {
        status.perror("mayaUsdPlugin: unable to initialize ufe.");
    }

    // Note: must come after the call to MayaUsd::ufe::initialize() which sets up DCC functions.
    // Once we've initialized UFE, we can register the UI strings.
    // Some of them require a DCC string register function to be set in UsdUfe.
    // None of the C++ code that uses GET_*_STR macros should be called before this point, or they
    // will not see the registered strings.
    status = plugin.registerUIStrings(registerStringResources, "mayaUSDRegisterStrings");
    if (!status) {
        status.perror("mayaUsdPlugin: unable to register string resources.");
    }

#if HAS_LOOKDEVXUSD
    LookdevXUsd::initialize();
#endif // HAS_LOOKDEVXUSD

    status = plugin.registerShape(
        MayaUsd::ProxyShape::typeName,
        MayaUsd::ProxyShape::typeId,
        MayaUsd::ProxyShape::creator,
        MayaUsd::ProxyShape::initialize,
        UsdMayaProxyShapeUI::creator,
        MayaUsdProxyShapePlugin::getProxyShapeClassification());
    CHECK_MSTATUS(status);

    status = plugin.registerNode(
        MayaUsd::ProxyShapeListener::typeName,
        MayaUsd::ProxyShapeListener::typeId,
        MayaUsd::ProxyShapeListener::creator,
        MayaUsd::ProxyShapeListener::initialize);
    CHECK_MSTATUS(status);

    status = plugin.registerNode(
        MayaUsd::MayaUsdGeomNode::typeName,
        MayaUsd::MayaUsdGeomNode::typeId,
        MayaUsd::MayaUsdGeomNode::creator,
        MayaUsd::MayaUsdGeomNode::initialize);
    CHECK_MSTATUS(status);

    // Maya USD Lights: Gizmos + Maya's internal light Shading

    // Using dbClassificationDefault for the time being for RectLight shading.
    status = plugin.registerShape(
        MayaUsd::GizmoShape::typeNamePrefix + "Area",
        MayaUsd::GizmoShape::idRect,
        MayaUsd::GizmoShape::creator,
        MayaUsd::GizmoShape::initialize,
        nullptr,
#if UFE_LIGHTS2_SUPPORT
        &MayaUsd::GizmoShape::dbClassificationRect);
#else
        &MayaUsd::GizmoShape::dbClassificationDefault);
#endif
    CHECK_MSTATUS(status);

    status = plugin.registerShape(
        MayaUsd::GizmoShape::typeNamePrefix + "Directional",
        MayaUsd::GizmoShape::idDistant,
        MayaUsd::GizmoShape::creator,
        MayaUsd::GizmoShape::initialize,
        nullptr,
        &MayaUsd::GizmoShape::dbClassificationDistant);
    CHECK_MSTATUS(status);

    status = plugin.registerShape(
        MayaUsd::GizmoShape::typeNamePrefix + "Default",
        MayaUsd::GizmoShape::idDefault,
        MayaUsd::GizmoShape::creator,
        MayaUsd::GizmoShape::initialize,
        nullptr,
        &MayaUsd::GizmoShape::dbClassificationDefault);
    CHECK_MSTATUS(status);

    // Using dbClassificationDefault for DomeLight shading.
    status = plugin.registerShape(
        MayaUsd::GizmoShape::typeNamePrefix + "Dome",
        MayaUsd::GizmoShape::idDomeLight,
        MayaUsd::GizmoShape::creator,
        MayaUsd::GizmoShape::initialize,
        nullptr,
        &MayaUsd::GizmoShape::dbClassificationDefault);
    CHECK_MSTATUS(status);

    // Using dbClassificationDefault for SphereLight shading.
    status = plugin.registerShape(
        MayaUsd::GizmoShape::typeNamePrefix + "Sphere",
        MayaUsd::GizmoShape::idSphere,
        MayaUsd::GizmoShape::creator,
        MayaUsd::GizmoShape::initialize,
        nullptr,
        &MayaUsd::GizmoShape::dbClassificationDefault);
    CHECK_MSTATUS(status);

    // Using dbClassificationDefault for DiskLight shading.
    status = plugin.registerShape(
        MayaUsd::GizmoShape::typeNamePrefix + "Disk",
        MayaUsd::GizmoShape::idDisk,
        MayaUsd::GizmoShape::creator,
        MayaUsd::GizmoShape::initialize,
        nullptr,
        &MayaUsd::GizmoShape::dbClassificationDefault);
    CHECK_MSTATUS(status);

    status = plugin.registerShape(
        MayaUsd::GizmoShape::typeNamePrefix + "Spot",
        MayaUsd::GizmoShape::idCone,
        MayaUsd::GizmoShape::creator,
        MayaUsd::GizmoShape::initialize,
        nullptr,
        &MayaUsd::GizmoShape::dbClassificationShapingAPICone);
    CHECK_MSTATUS(status);

    // Using dbClassificationDefault for CylinderLight shading.
    status = plugin.registerShape(
        MayaUsd::GizmoShape::typeNamePrefix + "Cylinder",
        MayaUsd::GizmoShape::idCylinder,
        MayaUsd::GizmoShape::creator,
        MayaUsd::GizmoShape::initialize,
        nullptr,
        &MayaUsd::GizmoShape::dbClassificationDefault);
    CHECK_MSTATUS(status);

    status = MHWRender::MDrawRegistry::registerGeometryOverrideCreator(
        MayaUsd::GizmoGeometryOverride::dbClassification,
        kMayaUsdPlugin_registrantId,
        MayaUsd::GizmoGeometryOverride::Creator);
    CHECK_MSTATUS(status);

    registerCommandCheck<MayaUsd::ADSKMayaUSDListJobContextsCommand>(plugin);
    registerCommandCheck<MayaUsd::ADSKMayaUSDListShadingModesCommand>(plugin);
    registerCommandCheck<MayaUsd::ADSKMayaUSDExportRestMeshCommand>(plugin);

    status = UsdMayaUndoHelperCommand::initialize(plugin);
    if (!status) {
        status.perror(
            std::string("registerCommand ").append(UsdMayaUndoHelperCommand::name()).c_str());
    }

#if defined(WANT_QT_BUILD)
    registerCommandCheck<MayaUsd::USDImportDialogCmd>(plugin);
#if defined(WANT_ADSK_USD_ASSET_RESOLVER_BUILD)
    status = MayaUsd::AssetResolverDialogCmd::initialize(plugin);
    if (!status) {
        MString err("registerCommand");
        err += MayaUsd::AssetResolverDialogCmd::name;
        status.perror(err);
    }
#endif
#if defined(WANT_ADSK_USD_RENDER_SETUP_BUILD)
    status = MayaUsd::RenderSetupWindowCmd::initialize(plugin);
    if (!status) {
        MString err("registerCommand");
        err += MayaUsd::RenderSetupWindowCmd::commandName;
        status.perror(err);
    }

    // Render layer tracking and saving are independent of the Render Setup window: render
    // layers must follow stages and be saved whether or not it is open.
    MayaUsdRenderSetup::RenderLayers::initialize();
#endif
#if defined(WANT_ADSK_USD_DEBUG_TOOLS_BUILD)
    status = MayaUsd::CompositionEditorCmd::initialize(plugin);
    if (!status) {
        MString err("registerCommand");
        err += MayaUsd::CompositionEditorCmd::name;
        status.perror(err);
    }
#endif
#endif // WANT_QT_BUILD

    status = PxrMayaUsdPreviewSurfacePlugin::initialize(
        plugin,
        kMayaUsdPreviewSurface_typeName,
        kMayaUsdPreviewSurface_typeId,
        kMayaUsdPreviewSurface_registrantId);
    CHECK_MSTATUS(status);

    // Register the UI creation and deletion callbacks for the plugin.
    // Needs to be AFTER the call to registerUIStrings() which provides CPP string translation.
    plugin.registerUI(
        "mayaUsd_pluginUICreation",
        "mayaUsd_pluginUIDeletion",
        "mayaUsd_pluginBatchLoad",
        "mayaUsd_pluginBatchUnload");

    // Register to file path editor
    status = MGlobal::executeCommand("filePathEditor -registerType \"mayaUsdProxyShape.filePath\" "
                                     "-typeLabel \"mayaUsdProxyShape.filePath\" -temporary");
    CHECK_MSTATUS(status);

    // As of 2-Aug-2019, these PlugPlugin translators are not loaded
    // automatically.  To be investigated.  A duplicate of this code is in the
    // Pixar plugin.cpp.
    const std::vector<std::string> translatorPluginNames { "mayaUsd_Schemas",
                                                           "mayaUsd_Translators" };
    const auto&                    plugRegistry = PlugRegistry::GetInstance();
    std::stringstream              msg("mayaUsdPlugin: ");
    for (const auto& pluginName : translatorPluginNames) {
        auto plugin = plugRegistry.GetPluginWithName(pluginName);
        if (!plugin) {
            status = MStatus::kFailure;
            msg << "translator " << pluginName << " not found.";
            status.perror(msg.str().c_str());
        } else {
            // Load is a no-op if already loaded.
            if (!plugin->Load()) {
                status = MStatus::kFailure;
                msg << pluginName << " translator load failed.";
                status.perror(msg.str().c_str());
            }
        }
    }

    MayaUsd::LayerManager::addSupportForNodeType(MayaUsd::ProxyShape::typeId);

#if defined(WANT_QT_BUILD)
    // Add the Qt/UI-dependent layer-editor functions.
    UsdLayerEditor::initializeUi();
    MayaUsd::LayerManager::SetBatchSaveDelegate(UsdLayerEditor::batchSaveLayersUIDelegate);
#endif

    UsdMayaSceneResetNotice::InstallListener();
    MayaUsd::registerLayerMutingSceneResetListener();
    MayaUsd::registerLayerLockingSceneResetListener();
    UsdMayaBeforeSceneResetNotice::InstallListener();
    UsdMayaExitNotice::InstallListener();
    UsdMayaDiagnosticDelegate::InstallDelegate();

#ifdef UFE_V3_FEATURES_AVAILABLE
    // Install notifications
    PrimUpdaterManager::getInstance();
#endif

#if defined(WANT_QT_BUILD) && defined(WANT_ADSK_USD_ASSET_RESOLVER_BUILD)
    // Initialize USD preferences and apply them to the Asset Resolver
    PlugRegistry& plugReg = PlugRegistry::GetInstance();
    PlugPluginPtr resolverPlugin = plugReg.GetPluginWithName("AdskUsdAssetResolver");
    if (resolverPlugin) {
        // Apply all USD preferences from option vars to the Asset Resolver
        MayaUsd::PreferencesManagement::InitializeUsdPreferences();

        // Load Maya project tokens to AdskAssetResolver if the preference is enabled
        // This needs to be done after InitializeUsdPreferences()
        auto IncludeMayaTokenInAR = UsdMayaUtil::convert(MayaUsdOptionVars->IncludeMayaTokenInAR);
        if (MGlobal::optionVarExists(IncludeMayaTokenInAR)
            && MGlobal::optionVarIntValue(IncludeMayaTokenInAR)) {
            MayaUsd::AssetResolverUtils::includeMayaProjectTokensInAdskAssetResolver();
        }
    }

    MayaUsd::AssetResolverProjectChangeTracker::startTracking();

#endif // WANT_ADSK_USD_ASSET_RESOLVER_BUILD

    return status;
}

MAYAUSD_PLUGIN_PUBLIC
MStatus uninitializePlugin(MObject obj)
{
    MFnPlugin plugin(obj);
    MStatus   status;

    MayaUsd::unregisterLayerMutingSceneResetListener();
    MayaUsd::unregisterLayerLockingSceneResetListener();
    UsdLayerEditor::deregisterLayerEditorDCCFunctions();

#if defined(WANT_QT_BUILD)
#if defined(WANT_ADSK_USD_ASSET_RESOLVER_BUILD)
    MayaUsd::AssetResolverProjectChangeTracker::stopTracking();
    status = MayaUsd::AssetResolverDialogCmd::finalize(plugin);
    if (!status) {
        MString err("deregisterCommand ");
        err += MayaUsd::AssetResolverDialogCmd::name;
        status.perror(err);
    }
    MayaUsd::PreferencesManagement::UninitializeUsdPreferences();
#endif // WANT_ADSK_USD_ASSET_RESOLVER_BUILD

#if defined(WANT_ADSK_USD_RENDER_SETUP_BUILD)
    MayaUsdRenderSetup::MayaBatchRenderQueue::instance().clear();
    MayaUsdRenderSetup::RenderLayers::finalize();

    status = MayaUsd::RenderSetupWindowCmd::finalize(plugin);
    if (!status) {
        MString err("deregisterCommand ");
        err += MayaUsd::RenderSetupWindowCmd::commandName;
        status.perror(err);
    }
#endif

#if defined(WANT_QT_BUILD) && defined(WANT_ADSK_USD_DEBUG_TOOLS_BUILD)
    status = MayaUsd::CompositionEditorCmd::finalize(plugin);
    if (!status) {
        MString err("deregisterCommand ");
        err += MayaUsd::CompositionEditorCmd::name;
        status.perror(err);
    }
#endif
#endif // WANT_QT_BUILD

    status = PxrMayaUsdPreviewSurfacePlugin::finalize(
        plugin,
        kMayaUsdPreviewSurface_typeName,
        kMayaUsdPreviewSurface_typeId,
        kMayaUsdPreviewSurface_registrantId);
    CHECK_MSTATUS(status);

    status = UsdMayaUndoHelperCommand::finalize(plugin);
    if (!status) {
        status.perror(
            std::string("deregisterCommand ").append(UsdMayaUndoHelperCommand::name()).c_str());
    }

    deregisterCommandCheck<MayaUsd::ADSKMayaUSDListShadingModesCommand>(plugin);
    deregisterCommandCheck<MayaUsd::ADSKMayaUSDExportRestMeshCommand>(plugin);
    deregisterCommandCheck<MayaUsd::ADSKMayaUSDListJobContextsCommand>(plugin);

#if defined(WANT_QT_BUILD)
    deregisterCommandCheck<MayaUsd::USDImportDialogCmd>(plugin);
#endif

    status = plugin.deregisterFileTranslator("USD Import");
    if (!status) {
        status.perror("mayaUsdPlugin: unable to deregister import translator.");
    }

    status = plugin.deregisterFileTranslator(MayaUsd::UsdMayaExportTranslator::translatorName);
    if (!status) {
        status.perror("mayaUsdPlugin: unable to deregister export translator.");
    }
    deregisterCommandCheck<MayaUsd::ADSKMayaUsdStageLoadAllCommand>(plugin);
    deregisterCommandCheck<MayaUsd::ADSKMayaUsdStageUnloadAllCommand>(plugin);
    deregisterCommandCheck<MayaUsd::ADSKMayaUSDExportCommand>(plugin);
    deregisterCommandCheck<MayaUsd::ADSKMayaUSDImportCommand>(plugin);
    deregisterCommandCheck<MayaUsd::EditTargetCommand>(plugin);
    deregisterCommandCheck<MayaUsd::LayerEditorCommand>(plugin);
    deregisterCommandCheck<MayaUsd::SchemaCommand>(plugin);
    deregisterCommandCheck<MayaUsd::MayaUsdInfoCommand>(plugin);
#if defined(WANT_QT_BUILD)
    deregisterCommandCheck<MayaUsd::LayerEditorWindowCommand>(plugin);
    MayaUsd::LayerEditorWindowCommand::cleanupOnPluginUnload();
#endif

#ifdef UFE_V3_FEATURES_AVAILABLE
    deregisterCommandCheck<MayaUsd::ufe::EditAsMayaCommand>(plugin);
    deregisterCommandCheck<MayaUsd::ufe::MergeToUsdCommand>(plugin);
    deregisterCommandCheck<MayaUsd::ufe::DiscardEditsCommand>(plugin);
    deregisterCommandCheck<MayaUsd::ufe::DuplicateCommand>(plugin);
    deregisterCommandCheck<MayaUsd::ADSKMayaUSDGetMaterialsForRenderersCommand>(plugin);
    deregisterCommandCheck<MayaUsd::ADSKMayaUSDGetMaterialsInStageCommand>(plugin);
    deregisterCommandCheck<MayaUsd::ADSKMayaUSDMaterialBindingsCommand>(plugin);
#endif

    status = plugin.deregisterNode(MayaUsd::ProxyShapeListener::typeId);
    CHECK_MSTATUS(status);

    status = plugin.deregisterNode(MayaUsd::ProxyShape::typeId);
    CHECK_MSTATUS(status);

    status = plugin.deregisterNode(MayaUsd::MayaUsdGeomNode::typeId);
    CHECK_MSTATUS(status);

    plugin.deregisterNode(MayaUsd::GizmoShape::idDefault);
    CHECK_MSTATUS(status);
    plugin.deregisterNode(MayaUsd::GizmoShape::idRect);
    CHECK_MSTATUS(status);
    plugin.deregisterNode(MayaUsd::GizmoShape::idDistant);
    CHECK_MSTATUS(status);
    plugin.deregisterNode(MayaUsd::GizmoShape::idDomeLight);
    CHECK_MSTATUS(status);
    plugin.deregisterNode(MayaUsd::GizmoShape::idSphere);
    CHECK_MSTATUS(status);
    plugin.deregisterNode(MayaUsd::GizmoShape::idDisk);
    CHECK_MSTATUS(status);
    plugin.deregisterNode(MayaUsd::GizmoShape::idCone);
    CHECK_MSTATUS(status);
    plugin.deregisterNode(MayaUsd::GizmoShape::idCylinder);
    CHECK_MSTATUS(status);

    status = MHWRender::MDrawRegistry::deregisterGeometryOverrideCreator(
        MayaUsd::GizmoGeometryOverride::dbClassification, kMayaUsdPlugin_registrantId);
    CHECK_MSTATUS(status);

#ifdef MAYA_HAS_USD_SETTINGS_NODES
    // Mirror of the initializePlugin block above: tear the manager down before
    // the underlying node type is deregistered, so any in-flight callbacks see
    // a consistent state.
    {
        MayaUsd::UsdSceneSettingsManager::onPluginFinalize();
        MStatus settingsStatus = plugin.deregisterNode(MayaUsd::UsdSettingsNode::typeId);
        CHECK_MSTATUS(settingsStatus);
    }
#endif

    status = MayaUsdProxyShapePlugin::finalize(plugin);
    CHECK_MSTATUS(status);

    status = plugin.deregisterCommand(MayaUsd::MayaUsdUndoBlockCmd::commandName);
    CHECK_MSTATUS(status);

    MGlobal::executePythonCommand(
        "try:\n"
        "    from ufe_ae.usd.nodes.usdschemabase import collectionMayaHost\n"
        "    collectionMayaHost.deregisterCommands('mayaUsdPlugin')\n"
        "except:\n"
        "    pass\n");

    // Deregister from file path editor
    status
        = MGlobal::executeCommand("filePathEditor -deregisterType \"mayaUsdProxyShape.filePath\" "
                                  "-typeLabel \"mayaUsdProxyShape.filePath\" -temporary");
    CHECK_MSTATUS(status);

    MGlobal::executeCommand("mayaUSDUnregisterStrings()");

#if HAS_LOOKDEVXUSD
    LookdevXUsd::uninitialize();
#endif // HAS_LOOKDEVXUSD

    status = MayaUsd::ufe::finalize();
    CHECK_MSTATUS(status);

    MayaUsd::LayerManager::removeSupportForNodeType(MayaUsd::ProxyShape::typeId);
#if defined(WANT_QT_BUILD)
    MayaUsd::LayerManager::SetBatchSaveDelegate(nullptr);
#endif

    UsdMayaSceneResetNotice::RemoveListener();
    UsdMayaBeforeSceneResetNotice::RemoveListener();
    UsdMayaExitNotice::RemoveListener();
    UsdMayaDiagnosticDelegate::RemoveDelegate();

    return status;
}
