#
# Copyright 2020 Autodesk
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
include(CMakeParseArguments)

# The name of the operating system for which CMake is to build
if (${CMAKE_SYSTEM_NAME} MATCHES "Windows")
    set(IS_WINDOWS TRUE)
elseif (${CMAKE_SYSTEM_NAME} MATCHES "Linux")
    set(IS_LINUX TRUE)
elseif (${CMAKE_SYSTEM_NAME} MATCHES "Darwin")
    set(IS_MACOSX TRUE)
endif()

# compiler type
if (CMAKE_COMPILER_IS_GNUCXX)
    set(IS_GNU TRUE)
elseif ("${CMAKE_CXX_COMPILER_ID}" STREQUAL "AppleClang")
    set(IS_CLANG TRUE)
elseif(MSVC)
    set(IS_MSVC TRUE)
endif()

# Appends a path to an environment variable.
# Note: if you want to append multiple paths either call this multiple
#       times, or send in the paths with the proper platform separator.
#
#   envVar         The environment variable to modify
#   pathToAppend   The path to append
#
function(mayaUsd_append_path_to_env_var envVar pathToAppend)
    file(TO_NATIVE_PATH "${pathToAppend}" nativePathToAppend)
    if(DEFINED ENV{${envVar}})
        if(IS_WINDOWS)
            set(NEWPATH "$ENV{${envVar}};${nativePathToAppend}")
        else()
            set(NEWPATH "$ENV{${envVar}}:${nativePathToAppend}")
        endif()
        set(ENV{${envVar}} "${NEWPATH}")
    else()
        set(ENV{${envVar}} "${nativePathToAppend}")
    endif()
    message("Updated ${envVar}: $ENV{${envVar}}")
endfunction()

# Finds if a specific Python module is installed in the current Python.
# <module>_FOUND will be set to indicate whether the module was found.
#
# module           The python module to find
#
function(mayaUsd_find_python_module module)
    string(TOUPPER ${module} module_upper)
    set(MODULE_FOUND "${module_upper}_FOUND")
    if(NOT ${MODULE_FOUND})
        # Check for Python Executable
        if(NOT DEFINED Python_EXECUTABLE OR Python_EXECUTABLE STREQUAL "")
            MESSAGE(FATAL_ERROR "Python_EXECUTABLE is not set")
        endif()

        if(ARGC GREATER 1 AND ARGV1 STREQUAL "REQUIRED")
            set(${module}_FIND_REQUIRED TRUE)
        endif()
        execute_process(COMMAND "${Python_EXECUTABLE}" "-c"
            "from __future__ import print_function; import re, ${module}; print(re.compile('/__init__.py.*').sub('',${module}.__file__))"
            RESULT_VARIABLE _${module}_status
            OUTPUT_VARIABLE _${module}_location
            ERROR_QUIET OUTPUT_STRIP_TRAILING_WHITESPACE)
        if(NOT _${module}_status)
            set(${MODULE_FOUND} ${_${module}_location} CACHE STRING
                "Location of Python module ${module}")
        endif(NOT _${module}_status)
    endif()
endfunction()

# In USD v26.08 Pixar moved the location of the python bindings from lib/python to:
# - Windows: lib/site-packages
# - Linux/Mac: lib/pythonX.Y/site-packages
#
# This helper function returns the correct location of the USD python bindings based on the current USD version.
function(get_pxr_usd_python_module_location out_var)
    set(pxr_usd_python_location "lib/python")
    if (USD_VERSION VERSION_GREATER_EQUAL "0.26.8")
        if(IS_WINDOWS)
            set(pxr_usd_python_location "lib/site-packages")
        else()
            # Get the python version from the python executable
            execute_process(COMMAND "${Python_EXECUTABLE}" -c "import sys; print('.'.join(map(str, sys.version_info[:2])))"
                OUTPUT_VARIABLE PYTHON_VERSION
                OUTPUT_STRIP_TRAILING_WHITESPACE)
            set(pxr_usd_python_location "lib/python${PYTHON_VERSION}/site-packages")
        endif()
    endif()
    set(${out_var} "${pxr_usd_python_location}" PARENT_SCOPE)
endfunction()

# Generate C++ schema class code from a USD file.
#
#   schemaPath            The source USD file where schema classes are defined. [Default: ./schema.usda]
#   codeGenPath           The target directory where the code should be generated. [Default: .]
function(mayaUsd_gen_schema schemaPath codeGenPath)
    if(NOT schemaPath)
        set(schemaPath "${CMAKE_CURRENT_BINARY_DIR}/schema.usda")
    endif()
    if(NOT codeGenPath)
        set(codeGenPath "${CMAKE_CURRENT_BINARY_DIR}")
    endif()

    # Adjust PYTHONPATH
    get_pxr_usd_python_module_location(pxr_usd_python_location)
    set(pxr_usd_python_location "${PXR_USD_LOCATION}/${pxr_usd_python_location}")

    # Normalize path for the platform.
    file(TO_NATIVE_PATH "${pxr_usd_python_location}" pxr_usd_python_location)

    # Append existing pythonpath value, and use proper path separator for the platform.
    if(DEFINED ENV{PYTHONPATH})
        if(IS_WINDOWS)
            set(pxr_usd_python_location "${pxr_usd_python_location};$ENV{PYTHONPATH}")
        else()
            set(pxr_usd_python_location "${pxr_usd_python_location}:$ENV{PYTHONPATH}")
        endif()
    endif()

    # Adjust PATH
    # For windows, we need to add the bin and lib directories to the PATH so that the USD python
    # module can find the required DLLs.
    set(gen_schema_updated_path "$ENV{PATH}")
    if(IS_WINDOWS)
        set(gen_schema_updated_path "${PXR_USD_LOCATION}/bin;${PXR_USD_LOCATION}/lib;$ENV{PATH}")
        file(TO_NATIVE_PATH "${gen_schema_updated_path}" gen_schema_updated_path)
    endif()

    execute_process(
        COMMAND
            ${CMAKE_COMMAND}
                -E env "PYTHONPATH=${pxr_usd_python_location}" "PATH=${gen_schema_updated_path}"
            ${Python_EXECUTABLE}
            ${USD_GENSCHEMA}
            ${schemaPath}
            ${codeGenPath}
        WORKING_DIRECTORY
            ${CMAKE_CURRENT_BINARY_DIR}
        RESULT_VARIABLE
            usdgen_res
    )
    if(NOT usdgen_res EQUAL 0)
        message(FATAL_ERROR "Schema generation failed with error code ${usdgen_res} for ${schemaPath}")
    endif()
endfunction()

# Initialize a variable to accumulate an rpath.  The origin is the
# RUNTIME DESTINATION of the target.  If not absolute it's appended
# to CMAKE_INSTALL_PREFIX.
function(mayaUsd_init_rpath rpathRef origin)
    if(NOT IS_ABSOLUTE ${origin})
        if(DEFINED INSTALL_DIR_SUFFIX)
            set(origin "${CMAKE_INSTALL_PREFIX}/${INSTALL_DIR_SUFFIX}/${origin}")
        else()
            set(origin "${CMAKE_INSTALL_PREFIX}/${origin}")
        endif()
    endif()
    # mayaUsd_add_rpath uses REALPATH, so we must make sure we always
    # do so here too, to get the right relative path
    get_filename_component(origin "${origin}" REALPATH)
    set(${rpathRef} "${origin}" PARENT_SCOPE)
endfunction()

# Add a relative target path to the rpath.  If target is absolute compute
# and add a relative path from the origin to the target.
function(mayaUsd_add_rpath rpathRef target)
    if(IS_ABSOLUTE "${target}")
        # init_rpath calls get_filename_component([...] REALPATH), which does
        # symlink resolution, so we must do the same, otherwise relative path
        # determination below will fail.
        get_filename_component(target "${target}" REALPATH)
        # Make target relative to $ORIGIN (which is the first element in
        # rpath when initialized with mayaUsd_init_rpath()).
        list(GET ${rpathRef} 0 origin)
        file(RELATIVE_PATH
            target
            "${origin}"
            "${target}"
        )
        if("x${target}" STREQUAL "x")
            set(target ".")
        endif()
    endif()
    file(TO_CMAKE_PATH "${target}" target)
    set(NEW_RPATH "${${rpathRef}}")
    if("${target}" MATCHES "^\@")
        list(APPEND NEW_RPATH "${target}")
    else()
        list(APPEND NEW_RPATH "$ORIGIN/${target}")
    endif()
    set(${rpathRef} "${NEW_RPATH}" PARENT_SCOPE)
endfunction()

function(mayaUsd_install_rpath rpathRef NAME)
    # Get and remove the origin.
    list(GET ${rpathRef} 0 origin)
    set(RPATH ${${rpathRef}})
    list(REMOVE_AT RPATH 0)

    # Canonicalize and uniquify paths.
    set(FINAL "")
    foreach(path ${RPATH})
        # Replace $ORIGIN with @loader_path
        if(IS_MACOSX)
            if("${path}/" MATCHES "^[$]ORIGIN/")
                # Replace with origin path.
                string(REPLACE "$ORIGIN/" "@loader_path/" path "${path}/")
            endif()
        endif()

        # Strip trailing slashes.
        string(REGEX REPLACE "/+$" "" path "${path}")

        # Ignore paths we already have.
        if (NOT ";${FINAL};" MATCHES ";${path};")
            list(APPEND FINAL "${path}")
        endif()
    endforeach()

    set_target_properties(${NAME}
        PROPERTIES
            INSTALL_RPATH_USE_LINK_PATH TRUE
            INSTALL_RPATH "${FINAL}"
    )
endfunction()

#
# mayaUsd_promoteHeaderList(
#                        [HEADERS <list of header files>]
#                        [BASEDIR <sub-directory name>])
#                        [SUBDIR  <sub-directory name>]
#
#   HEADERS    - list of header files to promote.
#   BASEDIR    - base directory where promoted headers are installed into.
#                If not defined, mayaUsd subdirectory is used by default.
#                Unless special keyword "NONE" is used, in which case no
#                basedir is set.
#   SUBDIR     - sub-directory in which to promote header files.
#
#
function(mayaUsd_promoteHeaderList)
    cmake_parse_arguments(PREFIX
        ""
        "SUBDIR;BASEDIR" # one_value keywords
        "HEADERS" # multi_value keywords
        ${ARGN}
    )

    if (PREFIX_HEADERS)
        set(HEADERFILES ${PREFIX_HEADERS})
    else()
        message(FATAL_ERROR "HEADERS keyword is not specified.")
    endif()

    set(BASEDIR ${CMAKE_BINARY_DIR}/include)
    if (PREFIX_BASEDIR)
        if(NOT ${PREFIX_BASEDIR} MATCHES "NONE")
            set(BASEDIR ${BASEDIR}/${PREFIX_BASEDIR})
        endif()
    else()
        set(BASEDIR ${BASEDIR}/mayaUsd)
    endif()

    if (PREFIX_SUBDIR)
        set(BASEDIR ${BASEDIR}/${PREFIX_SUBDIR})
    endif()

    foreach(header ${HEADERFILES})
        set(SRCFILE ${CMAKE_CURRENT_SOURCE_DIR}/${header})
        set(DSTFILE ${BASEDIR}/${header})

        set(CONTENT "#pragma once\n#include \"${SRCFILE}\"\n")

        if (NOT EXISTS ${DSTFILE})
            message(STATUS "promoting: " ${SRCFILE})
            file(WRITE ${DSTFILE} "${CONTENT}")
        else()
            file(READ ${DSTFILE} oldContent)
            if (NOT "${CONTENT}" STREQUAL "${oldContent}")
                message(STATUS "Promoting ${SRCFILE}")
                file(WRITE ${DSTFILE} "${CONTENT}")
            endif()
        endif()
    endforeach()
endfunction()

function(mayaUsd_split_head_tail input_string split_string var_head var_tail)
    string(FIND "${input_string}" "${split_string}" head_end)
    if("${head_end}" EQUAL -1)
        message(FATAL_ERROR "input_string '${input_string}' did not contain "
            "split_string '${split_string}'")
    endif()

    string(LENGTH "${split_string}" split_string_len)
    math(EXPR tail_start "${head_end} + ${split_string_len}")

    string(SUBSTRING "${input_string}" 0 "${head_end}" "${var_head}")
    string(SUBSTRING "${input_string}" "${tail_start}" -1 "${var_tail}")
    set("${var_head}" "${${var_head}}" PARENT_SCOPE)
    set("${var_tail}" "${${var_tail}}" PARENT_SCOPE)
endfunction()

function(mayaUsd_indent outvar lines)
    string(REPLACE "\n" "\n    " lines "${lines}")
    set("${outvar}" "    ${lines}" PARENT_SCOPE)
endfunction()

# parse list arguments into a new list separated by ";" or ":"
function(separate_argument_list listName)
    if(IS_WINDOWS)
        string(REPLACE ";" "\;" ${listName} "${${listName}}")
    else(IS_LINUX OR IS_MACOSX)
        string(REPLACE ";" ":" ${listName} "${${listName}}")
    endif()
    set(${listName} "${${listName}}" PARENT_SCOPE)
endfunction()

# python extension module suffix
function(set_python_module_property target)
    if(IS_WINDOWS)
        set_target_properties(${target}
            PROPERTIES
                PREFIX ""
                SUFFIX ".pyd"
        )
    elseif(IS_LINUX OR IS_MACOSX)
        set_target_properties(${target}
            PROPERTIES
                PREFIX ""
                SUFFIX ".so"
        )
    endif()
endfunction()

# This fuction will populate "out_var" with the default values external
# projects are expected to need.
# It can take an optional argument that will replace the list separator
# in CMake values. For instance, if an external project uses a different
# list separator, the values in here must be changed to reflect this.
function(get_external_project_default_values out_var)
    # Some of these variables might end up not being used by some projects
    # Therefore avoid useless warnings in the log.
    list(APPEND setting_list --no-warn-unused-cli)

    if(ARGN)
        list(GET ARGN 0 custom_sep)
    endif()

    # Macro to add the value only if it's present.
    macro(external_project_conditional_define option)
        if (${option})
            if(custom_sep)
                # This will change the list separator to the desired one.
                # i.e. -DCMAKE_OSX_ARCHITECTURES=x86_64;arm64 -> -DCMAKE_OSX_ARCHITECTURES=x86_64|arm64
                string(REPLACE ";" ${custom_sep} ${option} "${${option}}")
            endif()
            list(APPEND setting_list -D${option}=${${option}})
        endif()
    endmacro(external_project_conditional_define)

    external_project_conditional_define(CMAKE_INSTALL_MESSAGE)
    external_project_conditional_define(CMAKE_BUILD_TYPE)
    external_project_conditional_define(CMAKE_MAKE_PROGRAM)

    if(APPLE)
        # OSX builds require these flags
        external_project_conditional_define(CMAKE_OSX_ARCHITECTURES)
        external_project_conditional_define(CMAKE_OSX_DEPLOYMENT_TARGET)
    endif()

    # Debugging informations for external projects
    external_project_conditional_define(CMAKE_VERBOSE_MAKEFILE)
    external_project_conditional_define(CMAKE_FIND_DEBUG_MODE)

    set(${out_var} ${setting_list} PARENT_SCOPE)
endfunction(get_external_project_default_values)

# Create one for all the project using the default list separator
get_external_project_default_values(MAYAUSD_EXTERNAL_PROJECT_GENERAL_SETTINGS "$<SEMICOLON>")

function(mayaUsd_compute_timestamp)
    # The date is formated the same way Maya formats its date.
    # weekday month/day/fullyear, CONCAT(fullyear + month + day + fullhour + minute)
    string(TIMESTAMP WEEKDAY "%w")
    set(MH_WEEK_DAYS "Sun" "Mon" "Tue" "Wed" "Thu" "Fri" "Sat")
    list(GET MH_WEEK_DAYS ${WEEKDAY} WEEKDAY)
    string(TIMESTAMP BUILD_DATE "\"${WEEKDAY} %m/%d/%Y, %Y%m%d%H%M\"")

    set(MAYAUSD_BUILD_DATE "${BUILD_DATE}" CACHE STRING "Build Date")

    # For build pipeline builds, force a new timestamp.  For developer builds,
    # resetting the timestamps is annoying as it causes all the version file to
    # be regenerated and thus all libraries and executable to be relinked.
    # Therefore, don't reset the timestamps unless a clean build is made.
    if (NOT MAYAUSD_BUILD_NUMBER EQUAL 0)
        set(MAYAUSD_BUILD_DATE "${BUILD_DATE}" CACHE STRING "Build Date" FORCE)
    endif()
endfunction(mayaUsd_compute_timestamp)

# Compute the build timestamp.
mayaUsd_compute_timestamp()
