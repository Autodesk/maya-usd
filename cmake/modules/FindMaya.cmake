# - Maya finder module
# This module searches for a valid Maya instalation.
# It searches for Maya's devkit, libraries, executables
# and related paths (scripts)
#
# Variables that will be defined:
# Maya_FOUND          Defined if a Maya installation has been detected
# MAYA_EXECUTABLE     Path to Maya's executable
# MAYA_<lib>_FOUND    Defined if <lib> has been found
# MAYA_<lib>_LIBRARY  Path to <lib> library
# MAYA_INCLUDE_DIRS   Path to the devkit's include directories
# MAYA_API_VERSION    Maya API version (6-8 digits) - defined in MTypes.h
# MAYA_APP_VERSION    Maya app version (4 digits) - either from MTypes.h or first 4 digits of MAYA_API_VERSION
# MAYA_LIGHTAPI_VERSION Maya light API version (1 or 2 or 3)
#
# Cache variables:
# MAYA_HAS_DEFAULT_MATERIAL_API Presence of a default material API on MRenderItem.
# MAYA_HAS_COLOR_MANAGEMENT_SUPPORT_API Maya API provides color management support
# MAYA_HAS_OPENPBR_SURFACE_SHADER Maya has an OpenPBR shader
# MAYA_NEW_POINT_SNAPPING_SUPPORT Presence of point new snapping support.
# MAYA_CURRENT_UFE_CAMERA_SUPPORT Presence of MFrameContext::getCurrentUfeCameraPath.
# MAYA_HAS_CRASH_DETECTION Presence of isInCrashHandler API
# MAYA_MRENDERITEM_UFE_IDENTIFIER_SUPPORT Presence of MPxSubSceneOverride::setUfeIdentifier.
# MAYA_UPDATE_UFE_IDENTIFIER_SUPPORT Presence of MPxSubSceneOverride::updateUfeIdentifier.
# MAYA_ENABLE_NEW_PRIM_DELETE Enable new delete behaviour for delete command
# MAYA_HAS_DISPLAY_STYLE_ALL_VIEWPORTS Presence of MFrameContext::getDisplayStyleOfAllViewports.
# MAYA_ARRAY_ITERATOR_DIFFERENCE_TYPE_SUPPORT Presence of maya array iterator difference_type trait
# MAYA_HAS_GET_MEMBER_PATHS Presence of MFnSet::getMemberPaths
# MAYA_HAS_GAUSSIAN_SPLATS_API Presence of MFnGaussianSplats
# MAYA_HAS_DISPLAY_LAYER_API Presence of MFnDisplayLayer
# MAYA_HAS_NEW_DISPLAY_LAYER_MESSAGING_API Presence of MDisplayLayerMemberChangedFunction
# MAYA_HAS_RENDER_ITEM_HIDE_ON_PLAYBACK_API Presence of MRenderItem has HideOnPlayback API
# MAYA_CAMERA_GIZMO_SUPPORT Support for drawing Ufe cameras and lights in the viewport.
# MAYA_LINUX_BUILT_WITH_CXX11_ABI Maya Linux was built with new cxx11 ABI.
# MAYA_MACOSX_BUILT_WITH_UB2 Maya OSX was built with Universal Binary 2.
# MAYA_MACOSX_BUILT_WITH_ARM64 Maya OSX was built with arm64 only.

#=============================================================================
# Copyright 2011-2012 Francisco Requena <frarees@gmail.com>
#
# Distributed under the OSI-approved BSD License (the "License");
# see accompanying file Copyright.txt for details.
#
# This software is distributed WITHOUT ANY WARRANTY; without even the
# implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.
# See the License for more information.
#=============================================================================
# (To distribute this file outside of CMake, substitute the full
#  License text for the above reference.)

#=============================================================================
# Macro for setting up typical plugin properties. These include:
#  - OS-specific plugin suffix (.mll, .so, .bundle)
#  - Removal of 'lib' prefix on osx/linux
#  - OS-specific defines
#  - Post-commnad for correcting Qt library linking on osx
#  - Windows link flags for exporting initializePlugin/uninitializePlugin
macro(maya_set_plugin_properties target)
    set_target_properties(${target} PROPERTIES
                          SUFFIX ${MAYA_PLUGIN_SUFFIX})

    set(_MAYA_DEFINES REQUIRE_IOSTREAM _BOOL)

    if(IS_MACOSX)
        set(_MAYA_DEFINES "${_MAYA_DEFINES}" MAC_PLUGIN OSMac_ OSMac_MachO)
        set_target_properties(${target} PROPERTIES
                              PREFIX "")
    elseif(WIN32)
        set(_MAYA_DEFINES "${_MAYA_DEFINES}" _AFXDLL _MBCS NT_PLUGIN)
        set_target_properties( ${target} PROPERTIES
                               LINK_FLAGS "/export:initializePlugin /export:uninitializePlugin")
    else()
        set(_MAYA_DEFINES "${_MAYA_DEFINES}" LINUX LINUX_64)
        set_target_properties( ${target} PROPERTIES
                               PREFIX "")
    endif()
    target_compile_definitions(${target}
        PRIVATE
            ${_MAYA_DEFINES}
    )
endmacro()
#=============================================================================

if(IS_MACOSX)
    set(MAYA_PLUGIN_SUFFIX ".bundle")
elseif(IS_WINDOWS)
    set(MAYA_PLUGIN_SUFFIX ".mll")
else(IS_LINUX)
    set(MAYA_PLUGIN_SUFFIX ".so")
endif()

if(IS_MACOSX)
    # On OSX, setting MAYA_LOCATION to either the base installation dir (ie,
    # `/Application/Autodesk/maya202x`), or the Contents folder in the Maya.app dir
    # (ie, `/Application/Autodesk/maya202x/Maya.app/Contents`) are supported.
    find_path(MAYA_BASE_DIR
            include/maya/MFn.h
        HINTS
            "${MAYA_LOCATION}/../.."
            "$ENV{MAYA_LOCATION}/../.."
            "${MAYA_LOCATION}"
            "$ENV{MAYA_LOCATION}"
        DOC
            "Maya installation root directory"
    )
    find_path(MAYA_LIBRARY_DIR
            libOpenMaya.dylib
        HINTS
            "${MAYA_LOCATION}"
            "$ENV{MAYA_LOCATION}"
            "${MAYA_BASE_DIR}"
        PATH_SUFFIXES
            MacOS/
            Maya.app/Contents/MacOS/
        DOC
            "Maya's libraries path"
    )
elseif(IS_LINUX)
    find_path(MAYA_BASE_DIR
            include/maya/MFn.h
        HINTS
            "${MAYA_LOCATION}"
            "$ENV{MAYA_LOCATION}"
        DOC
            "Maya installation root directory"
    )
    find_path(MAYA_LIBRARY_DIR
            libOpenMaya.so
        HINTS
            "${MAYA_LOCATION}"
            "$ENV{MAYA_LOCATION}"
            "${MAYA_BASE_DIR}"
        PATH_SUFFIXES
            lib/
        DOC
            "Maya's libraries path"
    )
elseif(IS_WINDOWS)
    find_path(MAYA_BASE_DIR
            include/maya/MFn.h
        HINTS
            "${MAYA_LOCATION}"
            "$ENV{MAYA_LOCATION}"
        DOC
            "Maya installation root directory"
    )
    find_path(MAYA_LIBRARY_DIR
            OpenMaya.lib
        HINTS
            "${MAYA_LOCATION}"
            "$ENV{MAYA_LOCATION}"
            "${MAYA_BASE_DIR}"
        PATH_SUFFIXES
            lib/
        DOC
            "Maya's libraries path"
    )
endif()

find_path(MAYA_INCLUDE_DIR
        maya/MFn.h
    HINTS
        "${MAYA_LOCATION}"
        "$ENV{MAYA_LOCATION}"
        "${MAYA_BASE_DIR}"
    PATH_SUFFIXES
        ../../devkit/include/
        include/
    DOC
        "Maya's headers path"
)

find_path(MAYA_LIBRARY_DIR
        OpenMaya
    HINTS
        "${MAYA_LOCATION}"
        "$ENV{MAYA_LOCATION}"
        "${MAYA_BASE_DIR}"
    PATH_SUFFIXES
        ../../devkit/include/
        include/
    DOC
        "Maya's libraries path"
)

list(APPEND MAYA_INCLUDE_DIRS ${MAYA_INCLUDE_DIR})

find_path(MAYA_DEVKIT_INC_DIR
       GL/glext.h
    HINTS
        "${MAYA_LOCATION}"
        "$ENV{MAYA_LOCATION}"
        "${MAYA_BASE_DIR}"
    PATH_SUFFIXES
        ../../devkit/plug-ins/
    DOC
        "Maya's devkit headers path"
)
if(NOT "${MAYA_DEVKIT_INC_DIR}" STREQUAL "MAYA_DEVKIT_INC_DIR-NOTFOUND")
    list(APPEND MAYA_INCLUDE_DIRS ${MAYA_DEVKIT_INC_DIR})
endif()

set(MAYA_LIBS_TO_FIND
    OpenMaya
    OpenMayaAnim
    OpenMayaFX
    OpenMayaRender
    OpenMayaUI
    Image
    Foundation
    IMFbase
    cg
    cgGL
    clew
)

foreach(MAYA_LIB ${MAYA_LIBS_TO_FIND})
    find_library(MAYA_${MAYA_LIB}_LIBRARY
            ${MAYA_LIB}
        HINTS
            "${MAYA_LIBRARY_DIR}"
        DOC
            "Maya's ${MAYA_LIB} library path"
        # NO_CMAKE_SYSTEM_PATH needed to avoid conflicts between
        # Maya's Foundation library and OSX's framework.
        NO_CMAKE_SYSTEM_PATH
    )

    if (MAYA_${MAYA_LIB}_LIBRARY)
        list(APPEND MAYA_LIBRARIES ${MAYA_${MAYA_LIB}_LIBRARY})
    endif()
endforeach()

find_program(MAYA_EXECUTABLE
        maya
    HINTS
        "${MAYA_LOCATION}"
        "$ENV{MAYA_LOCATION}"
        "${MAYA_BASE_DIR}"
    PATH_SUFFIXES
        Maya.app/Contents/bin/
        bin/
    DOC
        "Maya's executable path"
)

if(MAYA_INCLUDE_DIRS AND EXISTS "${MAYA_INCLUDE_DIR}/maya/MTypes.h")
    # Tease the MAYA_API_VERSION numbers from the lib headers
    file(STRINGS ${MAYA_INCLUDE_DIR}/maya/MTypes.h TMP REGEX "#define MAYA_API_VERSION.*$")
    string(REGEX MATCHALL "[0-9]+" MAYA_API_VERSION ${TMP})

    # MAYA_APP_VERSION
    file(STRINGS ${MAYA_INCLUDE_DIR}/maya/MTypes.h MAYA_APP_VERSION REGEX "#define MAYA_APP_VERSION.*$")
    if(MAYA_APP_VERSION)
        string(REGEX MATCHALL "[0-9]+" MAYA_APP_VERSION ${MAYA_APP_VERSION})
    else()
        string(SUBSTRING ${MAYA_API_VERSION} "0" "4" MAYA_APP_VERSION)
    endif()
endif()

# Determine the Python version and switch between mayapy and mayapy2.
set(MAYAPY_EXE mayapy)
set(MAYA_PY_VERSION 3)
if(MAYA_APP_VERSION VERSION_EQUAL 2022)
    # check to see if we have a mayapy2 executable
    find_program(MAYA_PY_EXECUTABLE2
            mayapy2
        HINTS
            "${MAYA_LOCATION}"
            "$ENV{MAYA_LOCATION}"
            "${MAYA_BASE_DIR}"
        PATH_SUFFIXES
            Maya.app/Contents/bin/
            bin/
        DOC
            "Maya's Python executable path"
    )
    if(NOT BUILD_WITH_PYTHON_3 AND MAYA_PY_EXECUTABLE2)
        set(MAYAPY_EXE mayapy2)
        set(MAYA_PY_VERSION 2)
    endif()
endif()

find_program(MAYA_PY_EXECUTABLE
        ${MAYAPY_EXE}
    HINTS
        "${MAYA_LOCATION}"
        "$ENV{MAYA_LOCATION}"
        "${MAYA_BASE_DIR}"
    PATH_SUFFIXES
        Maya.app/Contents/bin/
        bin/
    DOC
        "Maya's Python executable path"
)

set(MAYA_LIGHTAPI_VERSION 1)
if(IS_MACOSX)
    set(MAYA_DSO_SUFFIX ".dylib")
    set(MAYA_DSO_PREFIX "lib")
elseif(IS_WINDOWS)
    set(MAYA_DSO_SUFFIX ".dll")
    set(MAYA_DSO_PREFIX "")
else(IS_LINUX)
    set(MAYA_DSO_SUFFIX ".so")
    set(MAYA_DSO_PREFIX "lib")
endif()
find_file(MAYA_OGSDEVICES_LIBRARY
        "${MAYA_DSO_PREFIX}OGSDevices${MAYA_DSO_SUFFIX}"
    HINTS
        "${MAYA_LIBRARY_DIR}"
        "${MAYA_LOCATION}"
    PATH_SUFFIXES
        lib/
        bin/
    DOC
        "Maya's ${MAYA_LIB} library path"
    # NO_CMAKE_SYSTEM_PATH needed to avoid conflicts between
    # Maya's Foundation library and OSX's framework.
    NO_CMAKE_SYSTEM_PATH
)
if (MAYA_OGSDEVICES_LIBRARY)
    # Delaying the activation of Light API V2 until the shadow and SSAO issues are fixed. The
    # update, to be found in a future PR, will contain this keyword, which is not present in 2022.1:
    file(STRINGS ${MAYA_OGSDEVICES_LIBRARY} HAS_LIGHTAPI_2 REGEX "ConnectColorInFragments")
    if (HAS_LIGHTAPI_2)
        set(MAYA_LIGHTAPI_VERSION 2)
    endif()
    # In some future Maya updates, there might also be a function to get the ambient light, very
    # useful to implement flat shading.
    file(STRINGS ${MAYA_OGSDEVICES_LIBRARY} HAS_LIGHTAPI_3 REGEX "AddAmbientLight")
    if (HAS_LIGHTAPI_3)
        set(MAYA_LIGHTAPI_VERSION 3)
    endif()
endif()
message(STATUS "Using Maya Light API Version ${MAYA_LIGHTAPI_VERSION}")

set(MAYA_HAS_DEFAULT_MATERIAL_API FALSE CACHE INTERNAL "setDefaultMaterialHandling")
if(MAYA_INCLUDE_DIRS AND EXISTS "${MAYA_INCLUDE_DIR}/maya/MHWGeometry.h")
    file(STRINGS ${MAYA_INCLUDE_DIR}/maya/MHWGeometry.h MAYA_HAS_API REGEX "setDefaultMaterialHandling")
    if(MAYA_HAS_API)
        set(MAYA_HAS_DEFAULT_MATERIAL_API TRUE CACHE INTERNAL "setDefaultMaterialHandling")
        message(STATUS "Maya has setDefaultMaterialHandling API")
    endif()
endif()

set(MAYA_HAS_COLOR_MANAGEMENT_SUPPORT_API FALSE CACHE INTERNAL "getColorManagementFragmentInfo")
if(MAYA_INCLUDE_DIRS AND EXISTS "${MAYA_INCLUDE_DIR}/maya/MFragmentManager.h")
    file(STRINGS ${MAYA_INCLUDE_DIR}/maya/MFragmentManager.h MAYA_HAS_API REGEX "getColorManagementFragmentInfo")
    if(MAYA_HAS_API)
        set(MAYA_HAS_COLOR_MANAGEMENT_SUPPORT_API TRUE CACHE INTERNAL "getColorManagementFragmentInfo")
        message(STATUS "Maya has getColorManagementFragmentInfo API")
    endif()
endif()

set(MAYA_HAS_OPENPBR_SURFACE_SHADER FALSE CACHE INTERNAL "OpenPBRSurfaceShader")
if(MAYA_INCLUDE_DIRS AND EXISTS "${MAYA_INCLUDE_DIR}/maya/MFnOpenPBRSurfaceShader.h")
    set(MAYA_HAS_OPENPBR_SURFACE_SHADER TRUE CACHE INTERNAL "OpenPBRSurfaceShader")
    message(STATUS "Maya has OpenPBR Surface Shader")
endif()

set(MAYA_NEW_POINT_SNAPPING_SUPPORT FALSE CACHE INTERNAL "snapToActive")
if (MAYA_INCLUDE_DIRS AND EXISTS "${MAYA_INCLUDE_DIR}/maya/MSelectionContext.h")
    file(STRINGS ${MAYA_INCLUDE_DIR}/maya/MSelectionContext.h MAYA_HAS_API REGEX "snapToActive")
    if(MAYA_HAS_API)
        set(MAYA_NEW_POINT_SNAPPING_SUPPORT TRUE CACHE INTERNAL "snapToActive")
        message(STATUS "Maya has new point snapping API")
    endif()
endif()

set(MAYA_CURRENT_UFE_CAMERA_SUPPORT FALSE CACHE INTERNAL "getCurrentUfeCameraPath")
if (MAYA_INCLUDE_DIRS AND EXISTS "${MAYA_INCLUDE_DIR}/maya/MFrameContext.h")
    file(STRINGS ${MAYA_INCLUDE_DIR}/maya/MFrameContext.h MAYA_HAS_API REGEX "getCurrentUfeCameraPath")
    if(MAYA_HAS_API)
        set(MAYA_CURRENT_UFE_CAMERA_SUPPORT TRUE CACHE INTERNAL "getCurrentUfeCameraPath")
        message(STATUS "Maya has getCurrentUfeCameraPath")
    endif()
endif()

set(MAYA_HAS_CRASH_DETECTION FALSE CACHE INTERNAL "isInCrashHandler")
if(MAYA_INCLUDE_DIRS AND EXISTS "${MAYA_INCLUDE_DIR}/maya/MGlobal.h")
    file(STRINGS ${MAYA_INCLUDE_DIR}/maya/MGlobal.h MAYA_HAS_API REGEX "isInCrashHandler")
    if(MAYA_HAS_API)
        set(MAYA_HAS_CRASH_DETECTION TRUE CACHE INTERNAL "isInCrashHandler")
        message(STATUS "Maya has isInCrashHandler API")
    endif()
endif()

set(MAYA_MRENDERITEM_UFE_IDENTIFIER_SUPPORT FALSE CACHE INTERNAL "setUfeIdentifiers")
if(MAYA_INCLUDE_DIRS AND EXISTS "${MAYA_INCLUDE_DIR}/maya/MPxSubSceneOverride.h")
    file(STRINGS ${MAYA_INCLUDE_DIR}/maya/MPxSubSceneOverride.h MAYA_HAS_API REGEX "setUfeIdentifiers")
    if(MAYA_HAS_API)
        set(MAYA_MRENDERITEM_UFE_IDENTIFIER_SUPPORT TRUE CACHE INTERNAL "setUfeIdentifiers")
        message(STATUS "Maya has setUfeIdentifiers API")
    endif()
endif()

set(MAYA_UPDATE_UFE_IDENTIFIER_SUPPORT FALSE CACHE INTERNAL "updateUfeIdentifiers")
if(MAYA_INCLUDE_DIRS AND EXISTS "${MAYA_INCLUDE_DIR}/maya/MPxSubSceneOverride.h")
    file(STRINGS ${MAYA_INCLUDE_DIR}/maya/MPxSubSceneOverride.h MAYA_HAS_API REGEX "updateUfeIdentifiers")
    if(MAYA_HAS_API)
        set(MAYA_UPDATE_UFE_IDENTIFIER_SUPPORT TRUE CACHE INTERNAL "updateUfeIdentifiers")
        message(STATUS "Maya has updateUfeIdentifiers API")
    endif()
endif()

set(MAYA_ENABLE_NEW_PRIM_DELETE FALSE CACHE INTERNAL "enableNewPrimDelete")
if (MAYA_API_VERSION VERSION_GREATER_EQUAL 20230000)
    set(MAYA_ENABLE_NEW_PRIM_DELETE TRUE CACHE INTERNAL "enableNewPrimDelete")
endif()

set(MAYA_HAS_DISPLAY_STYLE_ALL_VIEWPORTS FALSE CACHE INTERNAL "DisplayStyleOfAllViewports")
if(MAYA_INCLUDE_DIRS AND EXISTS "${MAYA_INCLUDE_DIR}/maya/MFrameContext.h")
    file(STRINGS ${MAYA_INCLUDE_DIR}/maya/MFrameContext.h MAYA_HAS_API REGEX "getDisplayStyleOfAllViewports")
    if(MAYA_HAS_API)
        set(MAYA_HAS_DISPLAY_STYLE_ALL_VIEWPORTS TRUE CACHE INTERNAL "DisplayStyleOfAllViewports")
        message(STATUS "Maya has getDisplayStyleOfAllViewports API")
    endif()
endif()

set(MAYA_ARRAY_ITERATOR_DIFFERENCE_TYPE_SUPPORT FALSE CACHE INTERNAL "hasArrayIteratorDifferenceType")
if(MAYA_INCLUDE_DIRS AND EXISTS "${MAYA_INCLUDE_DIR}/maya/MArrayIteratorTemplate.h")
    file(STRINGS ${MAYA_INCLUDE_DIR}/maya/MArrayIteratorTemplate.h MAYA_HAS_API REGEX "difference_type")
    if(MAYA_HAS_API)
        set(MAYA_ARRAY_ITERATOR_DIFFERENCE_TYPE_SUPPORT TRUE CACHE INTERNAL "hasArrayIteratorDifferenceType")
        message(STATUS "Maya array iterator has difference_type trait")
    endif()
endif()

set(MAYA_HAS_GET_MEMBER_PATHS FALSE CACHE INTERNAL "hasGetMemberPaths")
if(MAYA_INCLUDE_DIRS AND EXISTS "${MAYA_INCLUDE_DIR}/maya/MFnSet.h")
    file(STRINGS ${MAYA_INCLUDE_DIR}/maya/MFnSet.h MAYA_HAS_API REGEX "getMemberPaths")
    if(MAYA_HAS_API)
        set(MAYA_HAS_GET_MEMBER_PATHS TRUE CACHE INTERNAL "hasGetMemberPaths")
        message(STATUS "Maya MFnSet has getMemberPaths function")
    endif()
endif()

set(MAYA_HAS_GAUSSIAN_SPLATS_API FALSE CACHE INTERNAL "hasGaussianSplatsAPI")
if(MAYA_INCLUDE_DIRS AND EXISTS "${MAYA_INCLUDE_DIR}/maya/MFnGaussianSplats.h")
    file(STRINGS ${MAYA_INCLUDE_DIR}/maya/MFnGaussianSplats.h MAYA_HAS_API REGEX "getBaseColorCoefficients")
    if(MAYA_HAS_API)
        set(MAYA_HAS_GAUSSIAN_SPLATS_API TRUE CACHE INTERNAL "hasGaussianSplatsAPI")
        message(STATUS "Maya has MFnGaussianSplats API")
    endif()
endif()

set(MAYA_HAS_DISPLAY_LAYER_API FALSE CACHE INTERNAL "hasDisplayLayerAPI")
if(MAYA_INCLUDE_DIRS AND EXISTS "${MAYA_INCLUDE_DIR}/maya/MFnDisplayLayer.h")
    set(MAYA_HAS_DISPLAY_LAYER_API TRUE CACHE INTERNAL "hasDisplayLayerAPI")
    message(STATUS "Maya MFnDisplayLayer exists")
endif()

set(MAYA_HAS_NEW_DISPLAY_LAYER_MESSAGING_API FALSE CACHE INTERNAL "hasDisplayLayerMemberChangedFunction")
if(MAYA_INCLUDE_DIRS AND EXISTS "${MAYA_INCLUDE_DIR}/maya/MDisplayLayerMessage.h")
    file(STRINGS ${MAYA_INCLUDE_DIR}/maya/MDisplayLayerMessage.h MAYA_HAS_API REGEX "MDisplayLayerMemberChangedFunction")
    if(MAYA_HAS_API)
        set(MAYA_HAS_NEW_DISPLAY_LAYER_MESSAGING_API TRUE CACHE INTERNAL "hasDisplayLayerMemberChangedFunction")
        message(STATUS "Maya MDisplayLayerMessage has MDisplayLayerMemberChangedFunction")
    endif()
endif()

set(MAYA_HAS_RENDER_ITEM_HIDE_ON_PLAYBACK_API FALSE CACHE INTERNAL "hasRenderItemHideOnPlaybackFunction")
if(MAYA_INCLUDE_DIRS AND EXISTS "${MAYA_INCLUDE_DIR}/maya/MHWGeometry.h")
    file(STRINGS ${MAYA_INCLUDE_DIR}/maya/MHWGeometry.h MAYA_HAS_API REGEX "isHideOnPlayback")
    if(MAYA_HAS_API)
        set(MAYA_HAS_RENDER_ITEM_HIDE_ON_PLAYBACK_API TRUE CACHE INTERNAL "hasRenderItemHideOnPlaybackFunction")
        message(STATUS "Maya MRenderItem has HideOnPlayback API")
    endif()
endif()

set(MAYA_CAMERA_GIZMO_SUPPORT FALSE CACHE INTERNAL "ufeCameraGizmos")
if (MAYA_API_VERSION VERSION_GREATER_EQUAL 20230200)
    set(MAYA_CAMERA_GIZMO_SUPPORT TRUE CACHE INTERNAL "ufeCameraGizmos")
    message(STATUS "Maya has UFE gizmo drawing")
endif()

set(MAYA_HAS_USD_SETTINGS_NODES FALSE CACHE INTERNAL "usdSettingsNodes")
if (MAYA_API_VERSION VERSION_GREATER 20270100)
    set(MAYA_HAS_USD_SETTINGS_NODES TRUE CACHE INTERNAL "usdSettingsNodes")
    message(STATUS "Maya has USD settings nodes support")
endif()

set(MAYA_LINUX_BUILT_WITH_CXX11_ABI FALSE CACHE INTERNAL "MayaLinuxBuiltWithCxx11ABI")
if(IS_LINUX AND MAYA_Foundation_LIBRARY)
    # Determine if Maya (on Linux) was built using the new CXX11 ABI.
    # If yes, then MayaUsd MUST also be built with new ABI.
    execute_process(
        COMMAND
            nm -D "${MAYA_Foundation_LIBRARY}"
        COMMAND
            grep findVariableReplacement
        COMMAND
            grep " T "
        WORKING_DIRECTORY
            ${MAYA_LIBRARY_DIR}
        OUTPUT_VARIABLE
            maya_cxx11_abi)
    if (NOT ("${maya_cxx11_abi}" STREQUAL ""))
        string(FIND ${maya_cxx11_abi} "__cxx1112basic_string" maya_cxx11_abi_index)
        if(NOT (${maya_cxx11_abi_index} STREQUAL "-1"))
            set(MAYA_LINUX_BUILT_WITH_CXX11_ABI TRUE CACHE INTERNAL "MayaLinuxBuiltWithCxx11ABI")
            message(STATUS "Linux: Maya was built with new cxx11 ABI")
        endif()
    endif()
endif()

set(MAYA_MACOSX_BUILT_WITH_UB2 FALSE CACHE INTERNAL "MayaMacOSXBuiltWithUB2")
set(MAYA_MACOSX_BUILT_WITH_ARM64 FALSE CACHE INTERNAL "MayaMacOSXBuiltWithArm64")
if(IS_MACOSX AND MAYA_Foundation_LIBRARY)
    execute_process(
        COMMAND
            lipo -archs "${MAYA_Foundation_LIBRARY}"
        WORKING_DIRECTORY
            ${MAYA_LIBRARY_DIR}
        OUTPUT_VARIABLE
            maya_lipo_output)
    string(REGEX MATCHALL "(x86_64|arm64)" maya_arch_match ${maya_lipo_output})
    if (maya_arch_match)
        list(FIND maya_arch_match "x86_64" x86_index1)
        list(FIND maya_arch_match "arm64" arm64_index2)
        # Determine if Maya (on OSX) was built with Universal Binary 2 (x86_64 & arm64).
        # If yes, then MayaUsd can be built with either: Intel, Arm or both.
        if((NOT (${x86_index1} STREQUAL "-1")) AND (NOT (${arm64_index2} STREQUAL "-1")))
            set(MAYA_MACOSX_BUILT_WITH_UB2 TRUE CACHE INTERNAL "MayaMacOSXBuiltWithUB2")
            message(STATUS "MacOSX: Maya was built with Universal Binary 2 (x86_64/arm64)")
        # Determine if Maya (on OSX) was built with Arm64 only. If yes, then MayaUsd MUST be built with Arm64.
        elseif(NOT (${arm64_index2} STREQUAL "-1"))
            set(MAYA_MACOSX_BUILT_WITH_ARM64 TRUE CACHE INTERNAL "MayaMacOSXBuiltWithArm64")
            message(STATUS "MacOSX: Maya was built with Arm64 only")
        endif()
    endif()
endif()

# handle the QUIETLY and REQUIRED arguments and set Maya_FOUND to TRUE if
# all listed variables are TRUE
include(FindPackageHandleStandardArgs)

find_package_handle_standard_args(Maya
    REQUIRED_VARS
        MAYA_EXECUTABLE
        MAYA_PY_EXECUTABLE
        MAYA_PY_VERSION
        MAYA_INCLUDE_DIRS
        MAYA_LIBRARIES
        MAYA_API_VERSION
        MAYA_APP_VERSION
        MAYA_LIGHTAPI_VERSION
    VERSION_VAR
        MAYA_APP_VERSION
)
