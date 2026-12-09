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
#include <mayaUsd/render/vp2RenderDelegate/activeRenderPass.h>

#include <pxr/base/tf/pyFunction.h>
#include <pxr/usd/sdf/path.h>
#include <pxr/usd/usd/stage.h>
#include <pxr_python.h>

#include <functional>

using namespace PXR_BOOST_PYTHON_NAMESPACE;

namespace {

using _ActiveRenderPassFn = PXR_NS::SdfPath(const PXR_NS::UsdStageRefPtr&);

// None unregisters: it is converted to an empty function.
void _setActiveRenderPassFn(const std::function<_ActiveRenderPassFn>& fn)
{
    MayaUsd::setActiveRenderPassFn(fn);
}

PXR_NS::SdfPath _getActiveRenderPass(const PXR_NS::UsdStageRefPtr& stage)
{
    return MayaUsd::getActiveRenderPass(stage);
}

} // namespace

void wrapActiveRenderPass()
{
    PXR_NS::TfPyFunctionFromPython<_ActiveRenderPassFn>();

    def("setActiveRenderPassFn", _setActiveRenderPassFn);
    def("getActiveRenderPass", _getActiveRenderPass);
}
