# -----------------------------------------------------------------------------
# sources
# -----------------------------------------------------------------------------
target_sources(${PROJECT_NAME} 
    PRIVATE
        baseExportCommand.cpp
        baseExportRestMeshCommand.cpp
        baseImportCommand.cpp
        baseListJobContextsCommand.cpp
        baseListShadingModesCommand.cpp
        editTargetCommand.cpp
        layerEditorCommand.cpp
        layerEditorWindowCommand.cpp
        mayaLayerEditorDCCFunctions.cpp
        schemaCommand.cpp
)

set(HEADERS
        baseExportCommand.h
        baseExportRestMeshCommand.h
        baseImportCommand.h
        baseListJobContextsCommand.h
        baseListShadingModesCommand.h
        editTargetCommand.h
        layerEditorCommand.h
        layerEditorWindowCommand.h
        mayaLayerEditorDCCFunctions.h
        schemaCommand.h
    )

if(CMAKE_UFE_V3_FEATURES_AVAILABLE)
    target_sources(${PROJECT_NAME}
        PRIVATE
            PullPushCommands.cpp
    )
    list(APPEND HEADERS
        PullPushCommands.h
    )
endif()

# -----------------------------------------------------------------------------
# promoted headers
# -----------------------------------------------------------------------------
mayaUsd_promoteHeaderList(HEADERS ${HEADERS} SUBDIR commands)

# -----------------------------------------------------------------------------
# install
# -----------------------------------------------------------------------------
install(FILES ${HEADERS}
     DESTINATION ${CMAKE_INSTALL_PREFIX}/include/${PROJECT_NAME}/commands/
)
