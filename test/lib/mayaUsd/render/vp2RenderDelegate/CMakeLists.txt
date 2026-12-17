# Unit test scripts.
set(TEST_SCRIPT_FILES_LAMBERT "")

list(APPEND TEST_SCRIPT_FILES_LAMBERT
    testVP2RenderDelegateDisplayColors.py
	testVP2RenderDelegateGeomSubset.py
    testVP2RenderDelegatePayloadBBox.py
    testVP2RenderDelegatePointInstanceOrientation.py
    testVP2RenderDelegateTextureLoading.py
    testVP2RenderDelegateDuplicateProxy.py
    testVP2RenderDelegateInteractiveWorkflows.py
    testVP2RenderDelegatePointInstanceSelection.py
    testVP2RenderDelegatePointInstancesPickMode.py
    testVP2RenderDelegatePrimPath.py
    testVP2RenderDelegateUSDPreviewSurface.py
    testVP2RenderDelegateConsolidation.py
    testVP2RenderDelegatePerInstanceInheritedData.py
    testVP2RenderDelegateBasisCurves.py
    testVP2RenderDelegatePoints.py
    testVP2RenderDelegateUsdCamera.py
    testVP2RenderDelegatePayloadBounds.py
    testVP2RenderDelegateMalformedInput.py
)

# Gaussian splats need the UsdVol particle field schema from USD 26.05.
if (PXR_VERSION GREATER_EQUAL 2605)
    list(APPEND TEST_SCRIPT_FILES_LAMBERT
        testVP2RenderDelegateGaussianSplat.py
    )
endif()

if (MAYA_APP_VERSION VERSION_GREATER 2022)
    list(APPEND TEST_SCRIPT_FILES_LAMBERT
        testVP2RenderDelegateSelection.py
        testVP2RenderDelegateUsdSkel.py
        testVP2RenderDelegateMarqueeSelection.py
    )
    # Filtering by the render pass needs USD 24.08 (see renderPassSupport.h).
    if (USD_VERSION VERSION_GREATER_EQUAL "0.24.08")
        list(APPEND TEST_SCRIPT_FILES_LAMBERT
            testVP2RenderDelegateRenderPass.py
        )
        # What only Render Setup can do with the render pass a stage previews.
        if (AdskUsdRenderSetup_FOUND)
            list(APPEND TEST_SCRIPT_FILES_LAMBERT
                testVP2RenderDelegateRenderPassRenderSetup.py
            )
        endif()
    endif()
endif()

if (MAYA_APP_VERSION VERSION_GREATER 2024)
    list(APPEND TEST_SCRIPT_FILES_LAMBERT
        testVP2RenderDelegateDrawModes.py
    )
endif()

if(MAYA_CAMERA_GIZMO_SUPPORT)
    list(APPEND TEST_SCRIPT_FILES_LAMBERT
        testVP2RenderDelegateLights.py
        testVP2RenderDelegateCameras.py
    )
endif()

if (CMAKE_WANT_MATERIALX_BUILD)
    # We want modern OCIO for the MaterialX test:
    mayaUsd_get_unittest_target(target testVP2RenderDelegateMaterialX.py)
    mayaUsd_add_test(${target}
        INTERACTIVE
        WORKING_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}
        PYTHON_SCRIPT testVP2RenderDelegateMaterialX.py
        ENV
            "MAYA_PLUG_IN_PATH=${CMAKE_INSTALL_PREFIX}/lib/maya"
            "LD_LIBRARY_PATH=${ADDITIONAL_LD_LIBRARY_PATH}"
            "MAYA_LIGHTAPI_VERSION=${MAYA_LIGHTAPI_VERSION}"
            "MATERIALX_VERSION=${MaterialX_VERSION}"
            "MAYA_HAS_COLOR_MANAGEMENT_SUPPORT_API=${MAYA_HAS_COLOR_MANAGEMENT_SUPPORT_API}"
            "MAYAUSD_EXPORT_EXPANDED_COLORSPACE_ATTRIBUTE=1"
            "USD_HAS_MX_OPENPBR_SURFACE=${USD_HAS_MX_OPENPBR_SURFACE}"
            # Maya uses a very old version of GLEW, so we need support for
            # pre-loading a newer version from elsewhere.
            "LD_PRELOAD=${ADDITIONAL_LD_PRELOAD}"

            # Legacy lambert tests will force the use of the lamber fallback shaders
            "MAYAUSD_VP2_USE_LAMBERT_FALLBACK=true"
    )

    # Assign a CTest label to these tests for easy filtering.
    set_property(TEST ${target} APPEND PROPERTY LABELS vp2RenderDelegate)

    # Test MaterialX deactivation:
    mayaUsd_get_unittest_target(target testVP2RenderDelegateNoMaterialX.py)
    mayaUsd_add_test(${target}
        INTERACTIVE
        WORKING_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}
        PYTHON_SCRIPT testVP2RenderDelegateNoMaterialX.py
        ENV
            "MAYA_PLUG_IN_PATH=${CMAKE_INSTALL_PREFIX}/lib/maya"
            "LD_LIBRARY_PATH=${ADDITIONAL_LD_LIBRARY_PATH}"
            "MAYA_LIGHTAPI_VERSION=${MAYA_LIGHTAPI_VERSION}"
            "MATERIALX_VERSION=${MaterialX_VERSION}"

            # Maya uses a very old version of GLEW, so we need support for
            # pre-loading a newer version from elsewhere.
            "LD_PRELOAD=${ADDITIONAL_LD_PRELOAD}"

            # Specify we only want preview surface rendering:
            "MAYAUSD_VP2_USE_ONLY_PREVIEWSURFACE=1"

            # Legacy lambert tests will force the use of the lamber fallback shaders
            "MAYAUSD_VP2_USE_LAMBERT_FALLBACK=true"
    )

    # Assign a CTest label to these tests for easy filtering.
    set_property(TEST ${target} APPEND PROPERTY LABELS vp2RenderDelegate)
endif()

if(MAYA_MRENDERITEM_UFE_IDENTIFIER_SUPPORT)
    list(APPEND TEST_SCRIPT_FILES_LAMBERT
        testVP2RenderDelegateIsolateSelect.py
    )
endif()

if (MAYA_HAS_DISPLAY_LAYER_API)
    list(APPEND TEST_SCRIPT_FILES_LAMBERT
        testVP2RenderDelegateDisplayLayers.py
        )
endif()

foreach(script ${TEST_SCRIPT_FILES_LAMBERT})
    mayaUsd_get_unittest_target(target ${script})
    mayaUsd_add_test(${target}
        INTERACTIVE
        WORKING_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}
        PYTHON_SCRIPT ${script}
        ENV
            "MAYA_PLUG_IN_PATH=${CMAKE_INSTALL_PREFIX}/lib/maya"
            "LD_LIBRARY_PATH=${ADDITIONAL_LD_LIBRARY_PATH}"
            "MAYA_LIGHTAPI_VERSION=${MAYA_LIGHTAPI_VERSION}"

            # Maya uses a very old version of GLEW, so we need support for
            # pre-loading a newer version from elsewhere.
            "LD_PRELOAD=${ADDITIONAL_LD_PRELOAD}"

            # Used in detecting whether there is support for volume light gizmos
            "UFE_VOLUME_LIGHTS_SUPPORT=${UFE_VOLUME_LIGHTS_SUPPORT}"

            # Legacy lambert tests will force the use of the lamber fallback shaders
            "MAYAUSD_VP2_USE_LAMBERT_FALLBACK=true"

            # Used in detecting whether there is support for UFE lights 2 API
            "UFE_LIGHTS2_SUPPORT=${UFE_LIGHTS2_SUPPORT}"

            # Used in detecting whether VP2 applies color management file rules
            "MAYA_HAS_COLOR_MANAGEMENT_SUPPORT_API=${MAYA_HAS_COLOR_MANAGEMENT_SUPPORT_API}"
    )

    # Assign a CTest label to these tests for easy filtering.
    set_property(TEST ${target} APPEND PROPERTY LABELS vp2RenderDelegate)
endforeach()


# Modern tests with maya 2024+ will use the standardSurface fallback vp2 shader fragments
set(TEST_SCRIPT_FILES_STANDARDSURFACE "")

list(APPEND TEST_SCRIPT_FILES_STANDARDSURFACE
    testVP2RenderDelegateDisplayColorsStandardSurface.py
)

foreach(script ${TEST_SCRIPT_FILES_STANDARDSURFACE})
    mayaUsd_get_unittest_target(target ${script})
    mayaUsd_add_test(${target}
        INTERACTIVE
        WORKING_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}
        PYTHON_SCRIPT ${script}
        ENV
            "MAYA_PLUG_IN_PATH=${CMAKE_INSTALL_PREFIX}/lib/maya"
            "LD_LIBRARY_PATH=${ADDITIONAL_LD_LIBRARY_PATH}"
            "MAYA_LIGHTAPI_VERSION=${MAYA_LIGHTAPI_VERSION}"

            # Maya uses a very old version of GLEW, so we need support for
            # pre-loading a newer version from elsewhere.
            "LD_PRELOAD=${ADDITIONAL_LD_PRELOAD}"

            # Used in detecting whether there is support for volume light gizmos
            "UFE_VOLUME_LIGHTS_SUPPORT=${UFE_VOLUME_LIGHTS_SUPPORT}"

            # Used in detecting whether there is support for UFE lights 2 API
            "UFE_LIGHTS2_SUPPORT=${UFE_LIGHTS2_SUPPORT}"
    )

    # Assign a CTest label to these tests for easy filtering.
    set_property(TEST ${target} APPEND PROPERTY LABELS vp2RenderDelegate)
endforeach()

# -----------------------------------------------------------------------------
# C++ unit tests
# -----------------------------------------------------------------------------
if(IS_WINDOWS AND USD_VERSION VERSION_GREATER_EQUAL "0.24.08")
    # The render pass filter is used by both USD producers, so its test does
    # not depend on the scene index build.
    add_executable(testRenderPassSceneIndex)

    target_sources(testRenderPassSceneIndex
        PRIVATE
        main.cpp
        testRenderPassSceneIndex.cpp
        # Compiled in rather than linked from mayaUsd, so the classes need no export.
        ${CMAKE_SOURCE_DIR}/lib/mayaUsd/render/vp2RenderDelegate/debugCodes.cpp
        ${CMAKE_SOURCE_DIR}/lib/mayaUsd/render/vp2RenderDelegate/renderPassResolver.cpp
        ${CMAKE_SOURCE_DIR}/lib/mayaUsd/render/vp2RenderDelegate/sceneIndex/renderPassSceneIndex.cpp
    )

    mayaUsd_compile_config(testRenderPassSceneIndex)

    target_include_directories(testRenderPassSceneIndex
        SYSTEM PRIVATE
        ${PXR_INCLUDE_DIRS}
    )
    target_include_directories(testRenderPassSceneIndex
        PRIVATE
        ${CMAKE_SOURCE_DIR}/lib
    )

    target_compile_definitions(testRenderPassSceneIndex
        PRIVATE
        $<$<STREQUAL:${CMAKE_BUILD_TYPE},Debug>:TBB_USE_DEBUG>
        # Needed by Pixar's wrap_python.hpp
        $<$<STREQUAL:${CMAKE_BUILD_TYPE},Debug>:BOOST_DEBUG_PYTHON>
        $<$<STREQUAL:${CMAKE_BUILD_TYPE},Debug>:BOOST_LINKING_PYTHON>
    )

    target_link_libraries(testRenderPassSceneIndex
        PRIVATE
        GTest::GTest
        gf
        hd
        sdf
        tf
        usd
        usdGeom
        usdImaging
        usdRender
        vt
    )

    mayaUsd_add_test(testRenderPassSceneIndex
        COMMAND $<TARGET_FILE:testRenderPassSceneIndex>
        ENV
        "LD_LIBRARY_PATH=${ADDITIONAL_LD_LIBRARY_PATH}"
        "MAYA_LOCATION=${MAYA_LOCATION}"
    )

    set_property(TEST testRenderPassSceneIndex APPEND PROPERTY LABELS vp2RenderDelegate)
endif()

if(IS_WINDOWS AND CMAKE_WANT_MAYAUSD_VP2_USE_SCENE_INDEX)
    add_executable(testSubtreeScopingSceneIndex)

    target_sources(testSubtreeScopingSceneIndex
        PRIVATE
        main.cpp
        testSubtreeScopingSceneIndex.cpp
        # Compiled in rather than linked from mayaUsd, so the class needs no export.
        ${CMAKE_SOURCE_DIR}/lib/mayaUsd/render/vp2RenderDelegate/sceneIndex/subtreeScopingSceneIndex.cpp
    )

    mayaUsd_compile_config(testSubtreeScopingSceneIndex)

    target_include_directories(testSubtreeScopingSceneIndex
        SYSTEM PRIVATE
        ${PXR_INCLUDE_DIRS}
        ${MAYA_INCLUDE_DIRS}
    )
    target_include_directories(testSubtreeScopingSceneIndex
        PRIVATE
        ${CMAKE_SOURCE_DIR}/lib
    )

    target_compile_definitions(testSubtreeScopingSceneIndex
        PRIVATE
        $<$<STREQUAL:${CMAKE_BUILD_TYPE},Debug>:TBB_USE_DEBUG>
        # Needed by Pixar's wrap_python.hpp
        $<$<STREQUAL:${CMAKE_BUILD_TYPE},Debug>:BOOST_DEBUG_PYTHON>
        $<$<STREQUAL:${CMAKE_BUILD_TYPE},Debug>:BOOST_LINKING_PYTHON>
    )

    target_link_libraries(testSubtreeScopingSceneIndex
        PRIVATE
        GTest::GTest
        ${MAYA_LIBRARIES}
        gf
        hd
        hdsi
        sdf
        tf
        usd
        usdGeom
        usdImaging
        usdShade
    )

    mayaUsd_add_test(testSubtreeScopingSceneIndex
        COMMAND $<TARGET_FILE:testSubtreeScopingSceneIndex>
        ENV
        "LD_LIBRARY_PATH=${ADDITIONAL_LD_LIBRARY_PATH}"
        "MAYA_LOCATION=${MAYA_LOCATION}"
    )

    set_property(TEST testSubtreeScopingSceneIndex APPEND PROPERTY LABELS vp2RenderDelegate)

    add_executable(testSceneIndexProducer)

    target_sources(testSceneIndexProducer
        PRIVATE
        main.cpp
        testSceneIndexProducer.cpp
        # Compiled in rather than linked from mayaUsd, so the classes need no export.
        ${CMAKE_SOURCE_DIR}/lib/mayaUsd/render/vp2RenderDelegate/debugCodes.cpp
        ${CMAKE_SOURCE_DIR}/lib/mayaUsd/render/vp2RenderDelegate/sceneIndexProducer.cpp
        ${CMAKE_SOURCE_DIR}/lib/mayaUsd/render/vp2RenderDelegate/sceneIndex/fallbackExtentSceneIndex.cpp
        ${CMAKE_SOURCE_DIR}/lib/mayaUsd/render/vp2RenderDelegate/sceneIndex/implicitDoubleSidedSceneIndex.cpp
        ${CMAKE_SOURCE_DIR}/lib/mayaUsd/render/vp2RenderDelegate/sceneIndex/legacyMaterialBindingsSceneIndex.cpp
        ${CMAKE_SOURCE_DIR}/lib/mayaUsd/render/vp2RenderDelegate/sceneIndex/polygonalNormalsSceneIndex.cpp
        ${CMAKE_SOURCE_DIR}/lib/mayaUsd/render/vp2RenderDelegate/sceneIndex/implicitDoubleSidedSceneIndex.cpp
        ${CMAKE_SOURCE_DIR}/lib/mayaUsd/render/vp2RenderDelegate/sceneIndex/renderPassSceneIndex.cpp
        ${CMAKE_SOURCE_DIR}/lib/mayaUsd/render/vp2RenderDelegate/sceneIndex/subtreeScopingSceneIndex.cpp
    )

    mayaUsd_compile_config(testSceneIndexProducer)

    target_include_directories(testSceneIndexProducer
        SYSTEM PRIVATE
        ${PXR_INCLUDE_DIRS}
        ${MAYA_INCLUDE_DIRS}
    )
    target_include_directories(testSceneIndexProducer
        PRIVATE
        ${CMAKE_SOURCE_DIR}/lib
    )

    target_compile_definitions(testSceneIndexProducer
        PRIVATE
        $<$<STREQUAL:${CMAKE_BUILD_TYPE},Debug>:TBB_USE_DEBUG>
        # Needed by Pixar's wrap_python.hpp
        $<$<STREQUAL:${CMAKE_BUILD_TYPE},Debug>:BOOST_DEBUG_PYTHON>
        $<$<STREQUAL:${CMAKE_BUILD_TYPE},Debug>:BOOST_LINKING_PYTHON>
    )

    target_link_libraries(testSceneIndexProducer
        PRIVATE
        GTest::GTest
        ${MAYA_LIBRARIES}
        gf
        hd
        hdsi
        hdx
        sdf
        tf
        usd
        usdGeom
        usdImaging
        usdShade
    )

    mayaUsd_add_test(testSceneIndexProducer
        COMMAND $<TARGET_FILE:testSceneIndexProducer>
        ENV
        "LD_LIBRARY_PATH=${ADDITIONAL_LD_LIBRARY_PATH}"
        "MAYA_LOCATION=${MAYA_LOCATION}"
    )

    set_property(TEST testSceneIndexProducer APPEND PROPERTY LABELS vp2RenderDelegate)

    add_executable(testImplicitDoubleSidedSceneIndex)

    target_sources(testImplicitDoubleSidedSceneIndex
        PRIVATE
        main.cpp
        testImplicitDoubleSidedSceneIndex.cpp
        # Compiled in rather than linked from mayaUsd, so the classes need no export.
        ${CMAKE_SOURCE_DIR}/lib/mayaUsd/render/vp2RenderDelegate/sceneIndex/implicitDoubleSidedSceneIndex.cpp
    )

    mayaUsd_compile_config(testImplicitDoubleSidedSceneIndex)

    target_include_directories(testImplicitDoubleSidedSceneIndex
        SYSTEM PRIVATE
        ${PXR_INCLUDE_DIRS}
    )
    target_include_directories(testImplicitDoubleSidedSceneIndex
        PRIVATE
        ${CMAKE_SOURCE_DIR}/lib
    )

    target_compile_definitions(testImplicitDoubleSidedSceneIndex
        PRIVATE
        $<$<STREQUAL:${CMAKE_BUILD_TYPE},Debug>:TBB_USE_DEBUG>
        # Needed by Pixar's wrap_python.hpp
        $<$<STREQUAL:${CMAKE_BUILD_TYPE},Debug>:BOOST_DEBUG_PYTHON>
        $<$<STREQUAL:${CMAKE_BUILD_TYPE},Debug>:BOOST_LINKING_PYTHON>
    )

    target_link_libraries(testImplicitDoubleSidedSceneIndex
        PRIVATE
        GTest::GTest
        gf
        hd
        hdsi
        sdf
        tf
        usd
        usdGeom
        usdImaging
        vt
    )

    mayaUsd_add_test(testImplicitDoubleSidedSceneIndex
        COMMAND $<TARGET_FILE:testImplicitDoubleSidedSceneIndex>
        ENV
        "LD_LIBRARY_PATH=${ADDITIONAL_LD_LIBRARY_PATH}"
        "MAYA_LOCATION=${MAYA_LOCATION}"
    )

    set_property(TEST testImplicitDoubleSidedSceneIndex APPEND PROPERTY LABELS vp2RenderDelegate)

    add_executable(testLegacyMaterialBindingsSceneIndex)

    target_sources(testLegacyMaterialBindingsSceneIndex
        PRIVATE
        main.cpp
        testLegacyMaterialBindingsSceneIndex.cpp
        # Compiled in rather than linked from mayaUsd, so the class needs no export.
        ${CMAKE_SOURCE_DIR}/lib/mayaUsd/render/vp2RenderDelegate/sceneIndex/legacyMaterialBindingsSceneIndex.cpp
    )

    mayaUsd_compile_config(testLegacyMaterialBindingsSceneIndex)

    target_include_directories(testLegacyMaterialBindingsSceneIndex
        SYSTEM PRIVATE
        ${PXR_INCLUDE_DIRS}
    )
    target_include_directories(testLegacyMaterialBindingsSceneIndex
        PRIVATE
        ${CMAKE_SOURCE_DIR}/lib
    )

    target_compile_definitions(testLegacyMaterialBindingsSceneIndex
        PRIVATE
        $<$<STREQUAL:${CMAKE_BUILD_TYPE},Debug>:TBB_USE_DEBUG>
        # Needed by Pixar's wrap_python.hpp
        $<$<STREQUAL:${CMAKE_BUILD_TYPE},Debug>:BOOST_DEBUG_PYTHON>
        $<$<STREQUAL:${CMAKE_BUILD_TYPE},Debug>:BOOST_LINKING_PYTHON>
    )

    target_link_libraries(testLegacyMaterialBindingsSceneIndex
        PRIVATE
        GTest::GTest
        gf
        hd
        hdsi
        sdf
        tf
        usd
        usdGeom
        usdImaging
        usdShade
        vt
    )

    mayaUsd_add_test(testLegacyMaterialBindingsSceneIndex
        COMMAND $<TARGET_FILE:testLegacyMaterialBindingsSceneIndex>
        ENV
        "LD_LIBRARY_PATH=${ADDITIONAL_LD_LIBRARY_PATH}"
        "MAYA_LOCATION=${MAYA_LOCATION}"
    )

    set_property(TEST testLegacyMaterialBindingsSceneIndex APPEND PROPERTY LABELS vp2RenderDelegate)

    add_executable(testFallbackExtentSceneIndex)

    target_sources(testFallbackExtentSceneIndex
        PRIVATE
        main.cpp
        testFallbackExtentSceneIndex.cpp
        # Compiled in rather than linked from mayaUsd, so the class needs no export.
        ${CMAKE_SOURCE_DIR}/lib/mayaUsd/render/vp2RenderDelegate/sceneIndex/fallbackExtentSceneIndex.cpp
    )

    mayaUsd_compile_config(testFallbackExtentSceneIndex)

    target_include_directories(testFallbackExtentSceneIndex
        SYSTEM PRIVATE
        ${PXR_INCLUDE_DIRS}
    )
    target_include_directories(testFallbackExtentSceneIndex
        PRIVATE
        ${CMAKE_SOURCE_DIR}/lib
    )

    target_compile_definitions(testFallbackExtentSceneIndex
        PRIVATE
        $<$<STREQUAL:${CMAKE_BUILD_TYPE},Debug>:TBB_USE_DEBUG>
        # Needed by Pixar's wrap_python.hpp
        $<$<STREQUAL:${CMAKE_BUILD_TYPE},Debug>:BOOST_DEBUG_PYTHON>
        $<$<STREQUAL:${CMAKE_BUILD_TYPE},Debug>:BOOST_LINKING_PYTHON>
    )

    target_link_libraries(testFallbackExtentSceneIndex
        PRIVATE
        GTest::GTest
        gf
        hd
        hdsi
        kind
        sdf
        tf
        usd
        usdGeom
        usdImaging
        vt
    )

    mayaUsd_add_test(testFallbackExtentSceneIndex
        COMMAND $<TARGET_FILE:testFallbackExtentSceneIndex>
        ENV
        "LD_LIBRARY_PATH=${ADDITIONAL_LD_LIBRARY_PATH}"
        "MAYA_LOCATION=${MAYA_LOCATION}"
    )

    set_property(TEST testFallbackExtentSceneIndex APPEND PROPERTY LABELS vp2RenderDelegate)

    add_executable(testPolygonalNormalsSceneIndex)

    target_sources(testPolygonalNormalsSceneIndex
        PRIVATE
        main.cpp
        testPolygonalNormalsSceneIndex.cpp
        # Compiled in rather than linked from mayaUsd, so the class needs no export.
        ${CMAKE_SOURCE_DIR}/lib/mayaUsd/render/vp2RenderDelegate/sceneIndex/polygonalNormalsSceneIndex.cpp
    )

    mayaUsd_compile_config(testPolygonalNormalsSceneIndex)

    target_include_directories(testPolygonalNormalsSceneIndex
        SYSTEM PRIVATE
        ${PXR_INCLUDE_DIRS}
    )
    target_include_directories(testPolygonalNormalsSceneIndex
        PRIVATE
        ${CMAKE_SOURCE_DIR}/lib
    )

    target_compile_definitions(testPolygonalNormalsSceneIndex
        PRIVATE
        $<$<STREQUAL:${CMAKE_BUILD_TYPE},Debug>:TBB_USE_DEBUG>
        # Needed by Pixar's wrap_python.hpp
        $<$<STREQUAL:${CMAKE_BUILD_TYPE},Debug>:BOOST_DEBUG_PYTHON>
        $<$<STREQUAL:${CMAKE_BUILD_TYPE},Debug>:BOOST_LINKING_PYTHON>
    )

    target_link_libraries(testPolygonalNormalsSceneIndex
        PRIVATE
        GTest::GTest
        gf
        hd
        hdsi
        sdf
        tf
        usd
        usdGeom
        usdImaging
        vt
    )

    mayaUsd_add_test(testPolygonalNormalsSceneIndex
        COMMAND $<TARGET_FILE:testPolygonalNormalsSceneIndex>
        ENV
        "LD_LIBRARY_PATH=${ADDITIONAL_LD_LIBRARY_PATH}"
        "MAYA_LOCATION=${MAYA_LOCATION}"
    )

    set_property(TEST testPolygonalNormalsSceneIndex APPEND PROPERTY LABELS vp2RenderDelegate)
endif()
