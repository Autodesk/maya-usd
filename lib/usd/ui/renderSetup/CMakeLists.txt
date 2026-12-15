
add_subdirectory(rendering)

target_sources(${PROJECT_NAME}
    PRIVATE
        layerLockRelay.cpp
        mayaEditCommitter.cpp
        mayaRendererProvider.cpp
        mayaRenderSetupHost.cpp
        renderLayers.cpp
        renderSetupWindowCmd.cpp
)

mayaUsd_promoteHeaderList(
    HEADERS
        layerLockRelay.h
        mayaEditCommitter.h
        mayaRendererProvider.h
        mayaRenderSetupHost.h
        renderLayers.h
        renderSetupWindowCmd.h
    BASEDIR
        ${PROJECT_NAME}/ui
)
