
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

target_sources(${PROJECT_NAME}
    PRIVATE
        childProcesses.cpp
        mayaBatchRender.cpp
        mayaBatchRenderAllHandler.cpp
        mayaBatchRenderHandler.cpp
        mayaBatchRenderQueue.cpp
        mayaBatchRenderResult.cpp
)

mayaUsd_promoteHeaderList(
    HEADERS
        childProcesses.h
        mayaBatchRender.h
        mayaBatchRenderAllHandler.h
        mayaBatchRenderHandler.h
        mayaBatchRenderQueue.h
        mayaBatchRenderResult.h
    BASEDIR
        ${PROJECT_NAME}/ui
)
