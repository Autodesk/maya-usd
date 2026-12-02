#
# Copyright 2026 Autodesk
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

# -----------------------------------------------------------------------------
# C++ unit tests for usdUfe. These do not need Maya, Qt or a UI.
# -----------------------------------------------------------------------------
function(add_usdUfe_test TARGET_NAME)
    add_executable(${TARGET_NAME})

    target_sources(${TARGET_NAME}
        PRIVATE
            main.cpp
            ${ARGN}
    )

    mayaUsd_compile_config(${TARGET_NAME})

    target_compile_definitions(${TARGET_NAME}
        PRIVATE
            $<$<STREQUAL:${CMAKE_BUILD_TYPE},Debug>:TBB_USE_DEBUG>
            # Needed by Pixar's wrap_python.hpp
            $<$<STREQUAL:${CMAKE_BUILD_TYPE},Debug>:BOOST_DEBUG_PYTHON>
            $<$<STREQUAL:${CMAKE_BUILD_TYPE},Debug>:BOOST_LINKING_PYTHON>
            # Must match the usdUfe library definitions, which change its public
            # headers (for example the layout of UsdUfe::Handlers).
            $<$<BOOL:${UFE_CLIPBOARD_SUPPORT}>:UFE_CLIPBOARD_SUPPORT=1>
            $<$<BOOL:${UFE_SCENEITEM_HAS_METADATA}>:UFE_SCENEITEM_HAS_METADATA=1>
    )

    target_link_libraries(${TARGET_NAME}
        PRIVATE
            GTest::GTest
            usdUfe
    )

    mayaUsd_add_test(${TARGET_NAME}
        COMMAND $<TARGET_FILE:${TARGET_NAME}>
        ENV
            "LD_LIBRARY_PATH=${ADDITIONAL_LD_LIBRARY_PATH}"
    )

    # Add a ctest label to these tests for easy filtering.
    set_property(TEST ${TARGET_NAME} APPEND PROPERTY LABELS UsdUfe)
endfunction()

if(IS_MACOSX AND NOT EXISTS ${CMAKE_CURRENT_BINARY_DIR}/../Frameworks)
    # Create symbolic link to python framework
    file(CREATE_LINK ${MAYA_LOCATION}/Frameworks ${CMAKE_CURRENT_BINARY_DIR}/../Frameworks SYMBOLIC)
endif()

add_usdUfe_test(
    testCrossRootOverrides
    testCrossRootOverrides.cpp
)

add_usdUfe_test(
    testDuplicateCommand
    testDuplicateCommand.cpp
)

# Duplicate through UFE, with a minimal host exposing a stage to UFE.
set(UFE_DUPLICATE_TEST_SOURCES
    testUfeHost.cpp
    testUfeDuplicateCommand.cpp
)
if (v4_BatchOps IN_LIST UFE_PREVIEW_FEATURES)
    list(APPEND UFE_DUPLICATE_TEST_SOURCES testUfeBatchOpsHandler.cpp)
endif()
add_usdUfe_test(
    testUfeDuplicate
    ${UFE_DUPLICATE_TEST_SOURCES}
)
# Must match the usdUfe library definitions, which change the classes under test.
if (v4_BatchOps IN_LIST UFE_PREVIEW_FEATURES)
    target_compile_definitions(testUfeDuplicate PRIVATE UFE_PREVIEW_BATCHOPS_SUPPORT=1)
endif()
if (CodeWrapperHandler IN_LIST UFE_PREVIEW_FEATURES)
    target_compile_definitions(testUfeDuplicate PRIVATE UFE_PREVIEW_CODE_WRAPPER_HANDLER_SUPPORT=1)
endif()
if (UFE_BATCH_OPS_HAS_DUPLICATE_TO_TARGET)
    target_compile_definitions(testUfeDuplicate PRIVATE UFE_BATCH_OPS_HAS_DUPLICATE_TO_TARGET=1)
endif()

add_usdUfe_test(
    testUsdUfeStringResources
    testUsdUfeStringResources.cpp
    testStringResourceBase.cpp
)
set_property(TEST testUsdUfeStringResources APPEND PROPERTY LABELS StringResource)
