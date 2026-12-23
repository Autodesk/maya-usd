# -----------------------------------------------------------------------------
# sources
# -----------------------------------------------------------------------------
target_sources(${PROJECT_NAME} 
    PRIVATE
        basisCurves.cpp
        bboxGeom.cpp
        debugCodes.cpp
        drawItem.cpp
        extComputation.cpp
        instancer.cpp
        material.cpp
        mayaPrimCommon.cpp
        mesh.cpp
        meshViewportCompute.cpp
        points.cpp
        activeRenderPass.cpp
        proxyRenderDelegate.cpp
        colorManagementPreferences.cpp
        renderDelegate.cpp
        renderParam.cpp
        sampler.cpp
        selectionProfiler.cpp
        shader.cpp
        tokens.cpp
        usdImagingDelegateProducer.cpp
        usdProducer.cpp
)

# Gaussian splats need the UsdVol particle field schema from USD 26.05.
if(PXR_VERSION GREATER_EQUAL 2605)
    target_sources(${PROJECT_NAME}
        PRIVATE
            gaussianSplat.cpp
            gaussianSplatCustomDataListener.cpp
    )
endif()

# Filtering by the active render pass needs USD 24.08 (see renderPassSupport.h).
if(USD_VERSION VERSION_GREATER_EQUAL "0.24.08")
    target_sources(${PROJECT_NAME}
        PRIVATE
            renderPassResolver.cpp
            sceneIndex/renderPassSceneIndex.cpp
    )
endif()

if(CMAKE_WANT_MAYAUSD_VP2_USE_SCENE_INDEX)
    target_sources(${PROJECT_NAME}
        PRIVATE
            sceneIndexProducer.cpp
            sceneIndex/fallbackExtentSceneIndex.cpp
            sceneIndex/implicitDoubleSidedSceneIndex.cpp
            sceneIndex/legacyMaterialBindingsSceneIndex.cpp
            sceneIndex/polygonalNormalsSceneIndex.cpp
            sceneIndex/subtreeScopingSceneIndex.cpp
    )
endif()

set(HEADERS
    activeRenderPass.h
    proxyRenderDelegate.h
    renderPassSupport.h
    colorManagementPreferences.h
)

# -----------------------------------------------------------------------------
# promote headers
# -----------------------------------------------------------------------------
mayaUsd_promoteHeaderList(HEADERS ${HEADERS} SUBDIR render/vp2RenderDelegate)

# -----------------------------------------------------------------------------
# install
# -----------------------------------------------------------------------------
install(FILES ${HEADERS}
    DESTINATION ${CMAKE_INSTALL_PREFIX}/include/${PROJECT_NAME}/render/vp2RenderDelegate
)

set(PYTHON_INSTALL_PREFIX ${CMAKE_INSTALL_PREFIX}/lib/python/${PROJECT_NAME})
install(FILES analyticMayaUsdPerformance.py DESTINATION ${PYTHON_INSTALL_PREFIX})
