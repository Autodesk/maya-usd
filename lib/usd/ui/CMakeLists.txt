#
# Copyright 2023 Autodesk
#
# Licensed under the Apache License, Version 2.0 (the "License");
# you may not use this file except in compliance with the License.
# You may obtain a copy of the License at
#
#     http://www.apache.org/licenses/LICENSE-2.0
#
# Unless required by applicable law or agreed to in writing, software
# distributed under the License is distributed on an "AS IS" BASIS,
# WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
# See the License for the specific language governing permissions and
# limitations under the License.
#
project(mayaUsdUI)

set(MAYAUSDUI_INSTALL_PATH ${CMAKE_INSTALL_PREFIX}/lib)
set(CMAKE_AUTOMOC ON)
set(CMAKE_AUTORCC ON)
set(CMAKE_AUTOUIC ON)

add_library(${PROJECT_NAME} SHARED)

add_subdirectory(layerEditor)
add_subdirectory(importDialog)
if (AdskUsdAssetResolver_FOUND)
    add_subdirectory(assetResolver)
endif()

if (AdskUsdDebugTools_FOUND)
    add_subdirectory(debugTools)
endif()
if (AdskUsdEditForward_FOUND)
    add_subdirectory(editForward)
endif()
if (AdskUsdRenderSetup_FOUND)
    add_subdirectory(renderSetup)
endif()

# -----------------------------------------------------------------------------
# sources
# -----------------------------------------------------------------------------
target_sources(${PROJECT_NAME}
    PRIVATE
        fileDialogUtils.cpp
        initStringResources.cpp
        keyEventUtils.cpp
        stringResources.cpp
)

# -----------------------------------------------------------------------------
# compiler configuration
# -----------------------------------------------------------------------------
target_compile_definitions(${PROJECT_NAME}
    PRIVATE
        # These flags are needed for Maya
        $<$<BOOL:${IS_MACOSX}>:OSMac_>
        $<$<BOOL:${IS_LINUX}>:LINUX>
        $<$<BOOL:${MAYA_HAS_USD_SETTINGS_NODES}>:MAYA_HAS_USD_SETTINGS_NODES>
        MAYAUSD_UI_EXPORT
)

# QT_NO_KEYWORDS prevents Qt from defining the foreach, signals, slots and emit macros.
# this avoids overlap between Qt macros, and enforces using Q_ macros.
get_target_property(qt_core_aliased Qt::Core ALIASED_TARGET)
if (qt_core_aliased)
    set_target_properties(${qt_core_aliased} PROPERTIES INTERFACE_COMPILE_DEFINITIONS QT_NO_KEYWORDS)
else()
    set_target_properties(Qt::Core PROPERTIES INTERFACE_COMPILE_DEFINITIONS QT_NO_KEYWORDS)
endif()

mayaUsd_compile_config(${PROJECT_NAME})

# -----------------------------------------------------------------------------
# Includes
# -----------------------------------------------------------------------------
if(AdskUsdAssetResolver_FOUND)
    target_include_directories(${PROJECT_NAME} PRIVATE ${ADSK_USD_ASSET_RESOLVER_INCLUDE_DIR})
endif()
if(AdskUsdDebugTools_FOUND)
    target_include_directories(${PROJECT_NAME} PRIVATE ${ADSK_USD_DEBUG_TOOLS_INCLUDE_DIR})
endif()
if(AdskUsdRenderSetup_FOUND)
    target_include_directories(${PROJECT_NAME} PRIVATE ${ADSK_USD_RENDER_SETUP_INCLUDE_DIR})
endif()

# -----------------------------------------------------------------------------
# link libraries
# -----------------------------------------------------------------------------
target_link_libraries(${PROJECT_NAME}
    PUBLIC
        mayaUsd
    PRIVATE
		Qt::Core
		Qt::Gui
		Qt::Widgets
        $<$<BOOL:${AdskUsdAssetResolver_FOUND}>:${ADSK_USD_ASSET_RESOLVER_LIBRARY}>
        $<$<BOOL:${AdskUsdAssetResolver_FOUND}>:${ADSK_USD_ASSET_RESOLVER_DIALOG_LIBRARY}>
        $<$<BOOL:${AdskUsdDebugTools_FOUND}>:${ADSK_USD_DEBUG_TOOLS_CORE_LIBRARY}  ${ADSK_USD_DEBUG_TOOLS_UI_LIBRARY}>
        $<$<BOOL:${AdskUsdEditForward_FOUND}>:${ADSK_USD_EDIT_FORWARD_UI_LIBRARY}>
        $<$<BOOL:${AdskUsdRenderSetup_FOUND}>:${ADSK_USD_RENDER_SETUP_LIBRARY}>
)

# -----------------------------------------------------------------------------
# run-time search paths
# -----------------------------------------------------------------------------
if(IS_MACOSX OR IS_LINUX)
    mayaUsd_init_rpath(rpath "lib")
    if(DEFINED MAYAUSD_TO_USD_RELATIVE_PATH)
        mayaUsd_add_rpath(rpath "../${MAYAUSD_TO_USD_RELATIVE_PATH}/lib")
    elseif(DEFINED PXR_USD_LOCATION)
        mayaUsd_add_rpath(rpath "${PXR_USD_LOCATION}/lib")
    endif()
    if(IS_LINUX AND DEFINED MAYAUSD_TO_USD_RELATIVE_PATH)
        mayaUsd_add_rpath(rpath "../${MAYAUSD_TO_USD_RELATIVE_PATH}/lib64")
    endif()
    if(IS_MACOSX AND DEFINED MAYAUSD_TO_USD_RELATIVE_PATH)
        mayaUsd_add_rpath(rpath "../../../Maya.app/Contents/MacOS")
        if (Qt6_FOUND)
            mayaUsd_add_rpath(rpath "@executable_path/../Frameworks")
        endif()
    endif()
    mayaUsd_add_rpath(rpath ${MAYAUSDUI_INSTALL_PATH})
    mayaUsd_install_rpath(rpath ${PROJECT_NAME})
endif()

# -----------------------------------------------------------------------------
# promoted headers
# -----------------------------------------------------------------------------
set(HEADERS
    api.h
    fileDialogUtils.h
    initStringResources.h
    keyEventUtils.h
    stringResources.h
    undoChunkUtils.h
)

mayaUsd_promoteHeaderList( 
    HEADERS
        ${HEADERS}
    BASEDIR
        ${PROJECT_NAME}/ui
)

# -----------------------------------------------------------------------------
# install
# -----------------------------------------------------------------------------
install(
    TARGETS ${PROJECT_NAME}
    LIBRARY
        DESTINATION ${MAYAUSDUI_INSTALL_PATH}
    ARCHIVE
        DESTINATION ${MAYAUSDUI_INSTALL_PATH}
    RUNTIME
        DESTINATION ${MAYAUSDUI_INSTALL_PATH}
)
if(IS_WINDOWS)
    install(FILES $<TARGET_PDB_FILE:${PROJECT_NAME}> 
        DESTINATION ${MAYAUSDUI_INSTALL_PATH} OPTIONAL
    )
endif()

install(FILES ${HEADERS}
    DESTINATION ${CMAKE_INSTALL_PREFIX}/include/${PROJECT_NAME}/ui
)

# -----------------------------------------------------------------------------
# test
# -----------------------------------------------------------------------------
if (BUILD_TESTS)
    # A simple executable used to test the import dialog.
    add_subdirectory(importDialogDemo)
endif()
