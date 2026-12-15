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
cmake_minimum_required(VERSION 3.13...3.17)

project(maya-usd)

#------------------------------------------------------------------------------
# options
#------------------------------------------------------------------------------
option(BUILD_MAYAUSD_LIBRARY "Build Core USD libraries." ON)
option(BUILD_MAYAUSDAPI_LIBRARY "Build the mayaUsdAPI subset library that provides a stable versioned interface to mayaUsd for external plugins." ON)
option(BUILD_LOOKDEVXUSD_LIBRARY "Build LookdevXUsd library using LookdevXUfe." ON)
option(BUILD_STANDALONE_LAYEREDITOR_LIBRARY "Build the usdLayerEditor library using the Qt found via Qt6_DIR or Qt5_DIR (standalone, without MayaUsd)." OFF)
option(BUILD_ADSK_PLUGIN "Build Autodesk USD plugin." ON)
# Oct 2026: both the PXR/AL plugins are no longer supported by Autodesk.
option(BUILD_PXR_PLUGIN "Build the Pixar USD plugin and libraries." OFF)
option(BUILD_AL_PLUGIN "Build the Animal Logic USD plugin and libraries." OFF)
option(BUILD_HDMAYA "Build the legacy Maya-To-Hydra plugin and scene delegate." OFF)
option(BUILD_RFM_TRANSLATORS "Build translators for RenderMan for Maya shaders." ON)
option(BUILD_TESTS "Build tests." ON)
option(BUILD_STRICT_MODE "Enforce all warnings as errors." ON)
option(BUILD_SHARED_LIBS "Build libraries as shared or static." ON)
option(BUILD_WITH_PYTHON_3 "Build with python 3." OFF)
if(APPLE)
    option(BUILD_UB2 "Build Universal Binary 2 (UB2) Intel64+arm64" ON) # Min Maya supported is 2024 which is UB2
    option(BUILD_ARM64 "Build arm64 only" OFF)                          # Either arm or UB2 can be built, but not both.
endif()
set(BUILD_WITH_PYTHON_3_VERSION 3.7 CACHE STRING "The version of Python 3 to build with")
option(CMAKE_WANT_MATERIALX_BUILD "Enable building with MaterialX." ON)
option(CMAKE_WANT_VALIDATE_UNDO_ITEM "Enable validating undo items list." OFF)
option(BUILD_OUTPUT_INFO "Print build and dependency version information during configuration." ON)

if(DEFINED ENV{CMAKE_WANT_MAYAUSD_VP2_USE_SCENE_INDEX})
    set(CMAKE_WANT_MAYAUSD_VP2_USE_SCENE_INDEX_DEFAULT $ENV{CMAKE_WANT_MAYAUSD_VP2_USE_SCENE_INDEX})
    set(MAYAUSD_VP2_SCENE_INDEX_EXPLICIT TRUE)
elseif(DEFINED CMAKE_WANT_MAYAUSD_VP2_USE_SCENE_INDEX)
    set(MAYAUSD_VP2_SCENE_INDEX_EXPLICIT TRUE)
else()
    # Default ON; downgraded to OFF below if the USD version is too old.
    set(CMAKE_WANT_MAYAUSD_VP2_USE_SCENE_INDEX_DEFAULT ON)
endif()
option(CMAKE_WANT_MAYAUSD_VP2_USE_SCENE_INDEX "Use a Hydra 2.0 scene index as the VP2 USD producer." ${CMAKE_WANT_MAYAUSD_VP2_USE_SCENE_INDEX_DEFAULT})

set(PXR_OVERRIDE_PLUGINPATH_NAME PXR_PLUGINPATH_NAME
    CACHE STRING "Name of env var USD searches to find plugins")

# Build-related information, expected to be passed in by the parent build.

# Build number corresponding to this build
#
# This is used to report version information about the build number that
# has produced this binary. When unset, the default value "0" is used
# instead as this usually corresponds to developers local builds.
set(MAYAUSD_BUILD_NUMBER "0" CACHE STRING "Build number corresponding to this build.")

# Git commit hash corresponding to this build
#
# This is used to report version information of the Git commit has that
# corresponds to a build. When unset, the default value DEVBLD is used
# instead as this usually corresponds to a developers local build.
set(MAYAUSD_GIT_COMMIT "DEVBLD" CACHE STRING "Git commit hash corresponding to this build.")

# Git branch corresponding to this build
#
# This is used to report version information about the Git branch of a
# build. When unset, the default value DEVBR is used instead as this
# usually corresponds to developers local builds.
set(MAYAUSD_GIT_BRANCH "DEVBR" CACHE STRING "Change set identifier corresponding to this build.")

# MayaUsd cut-id

# This is used to distinguish daily builds from one another. It is a
# usually a combination of the date & git commit hash.
set(MAYAUSD_CUT_ID "DEVBLD" CACHE STRING "MayaUsd cut-id corresponding to this build.")

#------------------------------------------------------------------------------
# internal flags to control build
#------------------------------------------------------------------------------
# MAYAUSD_TO_USD_RELATIVE_PATH : Set this variable to any relative path from install
#                                folder to USD location. If defined will set relative
#                                rpaths for USD libraries.

#------------------------------------------------------------------------------
# global options
#------------------------------------------------------------------------------
# Avoid noisy install messages
set(CMAKE_INSTALL_MESSAGE "NEVER")

#------------------------------------------------------------------------------
# Apple architectures and deployment targets
#------------------------------------------------------------------------------
if(APPLE)
    # If both BUILD_UB2 and BUILD_ARM64 were specified, throw error.
    if(BUILD_UB2 AND BUILD_ARM64)
        message(FATAL_ERROR "BUILD_UB2 and BUILD_ARM64 are mutually exclusive, specify either one or neither.")
    endif()

    if(BUILD_UB2)
        message(STATUS "Building with Universal Binary 2")
        set(CMAKE_OSX_ARCHITECTURES "x86_64;arm64")
        set(DEFAULT_OSX_DEPLOYMENT_TARGET 11.0)
    elseif(BUILD_ARM64)
        set(CMAKE_OSX_ARCHITECTURES "arm64")
        set(DEFAULT_OSX_DEPLOYMENT_TARGET 14.0)
    else()
        set(CMAKE_OSX_ARCHITECTURES "x86_64")
        set(DEFAULT_OSX_DEPLOYMENT_TARGET 10.14)
    endif()
    if(NOT DEFINED CMAKE_OSX_DEPLOYMENT_TARGET)
        set(CMAKE_OSX_DEPLOYMENT_TARGET ${DEFAULT_OSX_DEPLOYMENT_TARGET})
    endif()
endif()

set(CMAKE_MODULE_PATH
    ${CMAKE_MODULE_PATH}
    ${CMAKE_CURRENT_SOURCE_DIR}/cmake/modules
)

# Use RUNPATH instead of RPATH for all shared libs, executables and modules on Linux
if(${CMAKE_SYSTEM_NAME} MATCHES "Linux") # IS_LINUX not yet defined
    set(CMAKE_EXE_LINKER_FLAGS "${CMAKE_SHARED_LINKER_FLAGS} -Wl,--enable-new-dtags")
    set(CMAKE_SHARED_LINKER_FLAGS "${CMAKE_SHARED_LINKER_FLAGS} -Wl,--enable-new-dtags")
    set(CMAKE_MODULE_LINKER_FLAGS "${CMAKE_SHARED_LINKER_FLAGS} -Wl,--enable-new-dtags")
endif()

#------------------------------------------------------------------------------
# modules and definitions
#------------------------------------------------------------------------------
include(cmake/utils.cmake)
if (BUILD_MAYAUSD_LIBRARY)
    find_package(Maya 2022 REQUIRED)
endif()

if(Maya_FOUND AND APPLE)
    if(BUILD_ARM64 AND NOT (MAYA_MACOSX_BUILT_WITH_ARM64 OR MAYA_MACOSX_BUILT_WITH_UB2))
        # When forcing arm64 only build, Maya can be either arm64 or UB2.
        message(FATAL_ERROR "Building MayaUsd with arm64, but Maya was NOT built with arm64 (or UB2)")
    elseif(BUILD_UB2 AND NOT MAYA_MACOSX_BUILT_WITH_UB2)
        message(FATAL_ERROR "Building MayaUsd with UB2, but Maya was NOT built with UB2")
    endif()
endif()

if (BUILD_MAYAUSD_LIBRARY)
    include(cmake/mayausd_version.info)
    set(MAYAUSD_VERSION "${MAYAUSD_MAJOR_VERSION}.${MAYAUSD_MINOR_VERSION}.${MAYAUSD_PATCH_LEVEL}")
endif()

if (BUILD_MAYAUSDAPI_LIBRARY)
    include(cmake/mayausdapi_version.info)
    set(MAYAUSDAPI_VERSION "${MAYAUSDAPI_MAJOR_VERSION}.${MAYAUSDAPI_MINOR_VERSION}.${MAYAUSDAPI_PATCH_LEVEL}")
endif()

if (BUILD_MAYAUSDAPI_LIBRARY)
    if (NOT BUILD_MAYAUSD_LIBRARY)
        message(FATAL_ERROR "Building mayaUsdAPI library requires MayaUsd core libraries to be built, please enable BUILD_MAYAUSD_LIBRARY.")
    endif()
endif()

if (DEFINED PYTHON_INCLUDE_DIR AND DEFINED PYTHON_LIBRARIES AND DEFINED Python_EXECUTABLE)
    SET(PYTHON_INCLUDE_DIRS "${PYTHON_INCLUDE_DIR}")
    SET(PYTHONLIBS_FOUND TRUE)
    # Use the Python module to find the python lib.
    if(BUILD_WITH_PYTHON_3)
        find_package(Python ${BUILD_WITH_PYTHON_3_VERSION} EXACT REQUIRED COMPONENTS Interpreter)
    else()
        find_package(Python 2.7 EXACT REQUIRED COMPONENTS Interpreter)
    endif()
    if(NOT Python_Interpreter_FOUND)
        set(PYTHONLIBS_FOUND FALSE)
    endif()
endif()
if (NOT PYTHONLIBS_FOUND)
    include(cmake/python.cmake)
endif()
message(STATUS "Building with Python3 = " ${BUILD_WITH_PYTHON_3})
message(STATUS "   PYTHON_INCLUDE_DIRS = ${PYTHON_INCLUDE_DIRS}")
message(STATUS "   PYTHON_LIBRARIES    = ${PYTHON_LIBRARIES}")
message(STATUS "   Python_EXECUTABLE   = ${Python_EXECUTABLE}")

if (BUILD_MAYAUSD_LIBRARY)
    include(cmake/jinja.cmake)
endif()

find_package(USD 0.21.11 REQUIRED)
if (BUILD_MAYAUSD_LIBRARY OR BUILD_AL_PLUGIN OR BUILD_TESTS)
    if(NOT USD_GENSCHEMA)
        message(FATAL_ERROR "Building MayaUsd requires usdGenSchema (from USD)")
    endif()
endif()
if (CMAKE_WANT_MATERIALX_BUILD)
    # Requires at least USD 21.08 for hdMtlx module and USD must have been built with MaterialX:
    if(NOT TARGET hdMtlx)
        set(CMAKE_WANT_MATERIALX_BUILD OFF)
        message(WARNING "Disabling MaterialX VP2 rendering: it is not supported by this USD package.")
    endif()
endif()
if (CMAKE_WANT_MAYAUSD_VP2_USE_SCENE_INDEX AND USD_VERSION VERSION_LESS "0.26.05"
    AND NOT MAYAUSD_VP2_SCENE_INDEX_EXPLICIT)
    # Not requested explicitly: silently fall back to the legacy producer.
    set(CMAKE_WANT_MAYAUSD_VP2_USE_SCENE_INDEX OFF CACHE BOOL
        "Use a Hydra 2.0 scene index as the VP2 USD producer." FORCE)
    message(STATUS "USD ${USD_VERSION} is older than 26.05: disabling the VP2 scene index producer.")
endif()
if (CMAKE_WANT_MAYAUSD_VP2_USE_SCENE_INDEX AND USD_VERSION VERSION_LESS "0.26.05")
    message(FATAL_ERROR
        "CMAKE_WANT_MAYAUSD_VP2_USE_SCENE_INDEX requires USD 26.05 or later for "
        "HdRenderIndex::IsSyncAllInProgress and "
        "HdsiLegacyDisplayStyleOverrideSceneIndex::SetRefineLevelFallback, "
        "but USD ${USD_VERSION} was found. "
        "Reconfigure with -DCMAKE_WANT_MAYAUSD_VP2_USE_SCENE_INDEX=OFF.")
endif()

find_package(UFE 0.2.0 REQUIRED)

if(CMAKE_WANT_MATERIALX_BUILD AND MAYA_LIGHTAPI_VERSION LESS 2)
    set(CMAKE_WANT_MATERIALX_BUILD OFF)
    message(WARNING "Disabling MaterialX VP2 rendering: it is not supported by this version of Maya.")
endif()

if(TARGET hdMtlx)
    # MaterialX was built into USD. We need to know where to find MaterialX targets.
    find_package(MaterialX REQUIRED)
    if(TARGET MaterialXCore)
        message(STATUS "Found MaterialX")
    endif()
endif()

# Only need Qt when building MayaUsd (i.e. Qt not needed for UsdUfe standalone build).
if(BUILD_MAYAUSD_LIBRARY)
    if(MAYA_APP_VERSION VERSION_GREATER 2024)
        # First look for Qt6 in the Maya devkit.
        # The Qt6 archive in the Maya devkit contains everything needed for the normal cmake find_package.
        set(CMAKE_PREFIX_PATH "${MAYA_DEVKIT_LOCATION}/Qt")
        find_package(Qt6 6.5 COMPONENTS Core Gui Widgets QUIET)
    endif()
    if (Qt6_FOUND)
        message(STATUS "Found Qt6 in Maya devkit, building with Qt ${Qt6_VERSION} features enabled.")
        set(Qt_FOUND TRUE)
    else()
        # If we didn't find Qt6 in Maya devkit, search again, but for Qt5 this time.
        # Minimum version required is 5.15 (Maya 2022/2023/2024).
        # This will find Qt in the Maya devkit using a custom find package.
        # So the version will match Maya we are building for.
        find_package(Maya_Qt 5.15 COMPONENTS Core Gui Widgets QUIET)
        if (Maya_Qt_FOUND)
            message(STATUS "Found Qt5 in Maya devkit, building with Qt ${MAYA_QT_VERSION} features enabled.")
            set(Qt_FOUND TRUE)
        endif()
    endif()

    if(NOT Qt_FOUND)
        message(SEND_ERROR "Could not find Qt in Maya devkit directory: ${MAYA_DEVKIT_LOCATION}.")
        if(MAYA_APP_VERSION VERSION_GREATER 2024)
            message(STATUS "  You must extract Qt.tar.gz")
        else()
            if (IS_WINDOWS)
                message(STATUS "  In Maya devkit you must extract include/qt_5.15.2_vc14-include.zip")
            else()
                message(STATUS "  In Maya devkit you must extract include/qt_5.15.2-include.tar.gz")
            endif()
        endif()
        message(FATAL_ERROR "Cannot build MayaUsd without Qt.")
    endif()
elseif(BUILD_STANDALONE_LAYEREDITOR_LIBRARY)
    find_package(Qt6 6.5 COMPONENTS Core Gui Widgets QUIET)
    if(Qt6_FOUND)
        message(STATUS "Found Qt ${Qt6_VERSION}, building usdLayerEditor.")
    else()
        find_package(Qt5 5.15 COMPONENTS Core Gui Widgets QUIET)
        if(NOT Qt5_FOUND)
            message(FATAL_ERROR "Cannot build the standalone usdLayerEditor without Qt, set Qt6_DIR or Qt5_DIR.")
        endif()
        message(STATUS "Found Qt ${Qt5_VERSION}, building usdLayerEditor.")
    endif()
    set(Qt_FOUND TRUE)
endif()

#------------------------------------------------------------------------------
# Build information output
#------------------------------------------------------------------------------
if(BUILD_OUTPUT_INFO)
    if(Qt6_FOUND)
        set(_BUILD_INFO_QT_VERSION "${Qt6_VERSION}")
    elseif(Qt5_FOUND)
        set(_BUILD_INFO_QT_VERSION "${Qt5_VERSION}")
    elseif(MAYA_QT_VERSION)
        set(_BUILD_INFO_QT_VERSION "${MAYA_QT_VERSION}")
    else()
        set(_BUILD_INFO_QT_VERSION "not found")
    endif()

    if(Python_VERSION)
        set(_BUILD_INFO_PYTHON_VERSION "${Python_VERSION}")
    elseif(PYTHON_VERSION_MAJOR)
        set(_BUILD_INFO_PYTHON_VERSION "${PYTHON_VERSION_MAJOR}.${PYTHON_VERSION_MINOR}.${PYTHON_VERSION_PATCH}")
    else()
        set(_BUILD_INFO_PYTHON_VERSION "unknown")
    endif()

    message(STATUS "---------------- Build information ----------------")
    message(STATUS "MAYAUSD_BUILD_NUMBER    = ${MAYAUSD_BUILD_NUMBER}")
    message(STATUS "MAYAUSD_GIT_COMMIT      = ${MAYAUSD_GIT_COMMIT}")
    message(STATUS "MAYAUSD_GIT_BRANCH      = ${MAYAUSD_GIT_BRANCH}")
    message(STATUS "MAYAUSD_CUT_ID          = ${MAYAUSD_CUT_ID}")
    message(STATUS "Build platform          = ${CMAKE_SYSTEM_NAME}")
    if(APPLE)
        message(STATUS "CMAKE_OSX_ARCHITECTURES        = ${CMAKE_OSX_ARCHITECTURES}")
        message(STATUS "DEFAULT_OSX_DEPLOYMENT_TARGET  = ${DEFAULT_OSX_DEPLOYMENT_TARGET}")
    endif()
    message(STATUS "Maya version            = ${MAYA_API_VERSION}")
    message(STATUS "MayaUsd version         = ${MAYAUSD_VERSION}")
    message(STATUS "MayaUsdAPI version      = ${MAYAUSDAPI_VERSION}")
    message(STATUS "Python version          = ${_BUILD_INFO_PYTHON_VERSION}")
    message(STATUS "USD version             = ${USD_VERSION}")
    message(STATUS "Ufe version             = ${UFE_VERSION}")
    message(STATUS "Maya app version        = ${MAYA_APP_VERSION}")
    message(STATUS "Qt version              = ${_BUILD_INFO_QT_VERSION}")
    message(STATUS "----------------------------------------------------")
endif()

# Need LookdevXUfe when building LookdevXUsd.
if(BUILD_LOOKDEVXUSD_LIBRARY)
    if (Maya_FOUND)
        if(MAYA_APP_VERSION VERSION_GREATER 2025)
            find_package(LookdevXUfe) # Optional component - if not found, disable LookdevXUsd.
        else()
            set(BUILD_LOOKDEVXUSD_LIBRARY OFF)
            message(WARNING "Disabling LookdevXUsd: it is not supported by Maya ${MAYA_APP_VERSION}.")
        endif()
    else()
        find_package(LookdevXUfe) # Optional component - if not found, disable LookdevXUsd.
    endif()
    if (NOT LookdevXUfe_FOUND)
        set(BUILD_LOOKDEVXUSD_LIBRARY OFF)
        if (Maya_FOUND)
            message(WARNING "Disabling LookdevXUsd as LookdevXUfe was not found (in Maya devkit).")
        else()
            message(WARNING "Disabling LookdevXUsd as LookdevXUfe was not found (set LOOKDEVXUFE_INCLUDE_ROOT/LOOKDEVXUFE_LIB_ROOT).")
        endif()
    endif()
endif()

if(BUILD_MAYAUSD_LIBRARY)
    find_package(AdskUsdComponentCreator)
    find_package(AdskUsdAssetResolver)
    find_package(AdskUsdDebugTools)
    find_package(AdskUsdEditForward)
    find_package(AdskUsdRenderSetup)
endif()

#------------------------------------------------------------------------------
# compiler configuration
#------------------------------------------------------------------------------
include(cmake/compiler_config.cmake)

#------------------------------------------------------------------------------
# C++17 support
#------------------------------------------------------------------------------
# In cmake/compiler_config.cmake we set the C++ version to 17 when building with
# USD 23.11 or greater to match USD.
# Some features also require C++17 so disable them if they were enabled.
if (USD_VERSION VERSION_LESS "0.23.11")
    # The clipboard support was added in Ufe v6 and backported to Ufe v5.
    # Compiling UsdUfe standalone with Ufe v5 will result in clipboard being
    # enabled, but we must disable it here if USD version doesn't match C++ version.
    if (UFE_CLIPBOARD_SUPPORT)
        message(WARNING "Disabling Ufe clipboard support since it requires USD v23.11 and C++17")
        set(UFE_CLIPBOARD_SUPPORT FALSE)
    endif()
endif()

#------------------------------------------------------------------------------
# test
#------------------------------------------------------------------------------
if (BUILD_TESTS)
    include(cmake/googletest.cmake)
    include(cmake/test.cmake)
    fetch_googletest()
    enable_testing()
    add_subdirectory(test)
    set(MAYAUSD_GTEST_PATH "PATH+:=lib/gtest")
endif()

#------------------------------------------------------------------------------
# lib
#------------------------------------------------------------------------------
add_subdirectory(lib)
add_subdirectory(include)

#------------------------------------------------------------------------------
# tutorials
#------------------------------------------------------------------------------
if (BUILD_MAYAUSD_LIBRARY)
    add_subdirectory(tutorials/import-export-plugin-c++)
endif()

#------------------------------------------------------------------------------
# plugins
#------------------------------------------------------------------------------
if (BUILD_PXR_PLUGIN OR BUILD_AL_PLUGIN OR BUILD_ADSK_PLUGIN)
    if (NOT BUILD_MAYAUSD_LIBRARY)
        message(FATAL_ERROR "Building plugins requires MayaUsd core libraries.")
    endif()
endif()

if (BUILD_PXR_PLUGIN)
    message(DEPRECATION "The Pixar plugin is only being maintined by Pixar and no longer supported by Autodesk.")
    add_subdirectory(plugin/pxr)
endif()

if (BUILD_AL_PLUGIN)
    message(DEPRECATION "The AL plugin is deprecated and no longer supported. Please use the Autodesk plugin instead.")
    if(BUILD_USDMAYA_PXR_TRANSLATORS AND NOT BUILD_PXR_PLUGIN)
        message(FATAL_ERROR "Animal logic's pixar translator depends on pixar plugin!")
    endif()

    add_subdirectory(plugin/al)
endif()

if (BUILD_ADSK_PLUGIN)
    add_subdirectory(plugin/adsk)
endif()

#------------------------------------------------------------------------------
# install
#------------------------------------------------------------------------------
if (DEFINED MAYAUSD_TO_USD_RELATIVE_PATH)
    set(USD_INSTALL_LOCATION "${CMAKE_INSTALL_PREFIX}/${MAYAUSD_TO_USD_RELATIVE_PATH}")
else()
    set(USD_INSTALL_LOCATION ${PXR_USD_LOCATION})
endif()

#------------------------------------------------------------------------------
# Maya module files
#------------------------------------------------------------------------------
add_subdirectory(modules)
