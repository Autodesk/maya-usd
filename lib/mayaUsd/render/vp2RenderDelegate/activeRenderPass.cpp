//
// Copyright 2026 Autodesk
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.
// You may obtain a copy of the License at
//
//     http://www.apache.org/licenses/LICENSE-2.0
//
// Unless required by applicable law or agreed to in writing, software
// distributed under the License is distributed on an "AS IS" BASIS,
// WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
// See the License for the specific language governing permissions and
// limitations under the License.
//
#include "activeRenderPass.h"

#include <maya/M3dView.h>

namespace MAYAUSD_NS_DEF {

namespace {

ActiveRenderPassFn& _fn()
{
    static ActiveRenderPassFn fn;
    return fn;
}

// Starts at 1 so that a client whose last seen version is 0 always asks once.
size_t _version = 1;

} // namespace

void setActiveRenderPassFn(ActiveRenderPassFn fn)
{
    _fn() = std::move(fn);
    ++_version;

    // No stage changed, so nothing else would make the viewport ask again.
    M3dView::scheduleRefreshAllViews();
}

PXR_NS::SdfPath getActiveRenderPass(const PXR_NS::UsdStageRefPtr& stage)
{
    return (stage && _fn()) ? _fn()(stage) : PXR_NS::SdfPath();
}

size_t getActiveRenderPassFnVersion() { return _version; }

} // namespace MAYAUSD_NS_DEF
